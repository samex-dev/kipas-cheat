// language: C++17, file: traits.cpp, target: iOS arm64 (own-process memory, write side)
//
// The module that CHANGES something rather than reading it, so the rules are strict:
//   - never write unless the entry shape is proven (name is a real trait, level pointer readable)
//   - never write to a page that is not writable
//   - never write a value outside 0..9 (a level, not a pointer)
//   - re-validate on every apply, because the array is rebuilt between matches
//
// v20: the scan used to run on the calling thread (the menu's tick, i.e. the main thread)
// every 0.5 s. Walking all writable memory that way blocks the screen thread and iOS kills
// the app (0x8badf00d watchdog) — that is what crashed v17 on launch. Now the scan runs once
// on a background queue, the arrays are cached, and each apply only re-validates and writes.
//
// v21 (log 8) proved the mechanism and exposed two blind spots:
//   1. The label read "traits 0". In v20 that was only reachable from the path "cache
//      validated, nothing written" — so the scan DID find the array, but FANCY_FEET /
//      SPEED_DRIBBLER / PHYSICAL_ACCELERATOR were already 4, and writing 4 is a no-op.
//      The level is now a menu control.
//   2. The probe dumps also revealed a SECOND trait block, and it is the interesting one:
//      PASSING_TIKI_TAKA=4, FINISHING_CLINICAL_FINISHER=2, BALL_CONTROL_TRICKSTER=1,
//      HARD_TACKLE=1 at 0x170b5a6d0. Those are NOT maxed, so they are the real target.
//      v21's bootstrap only knew three names and required two of them per run, so it
//      would have skipped that block entirely.
//   3. There was no logging here at all, so one label digit was the only signal.
//
// v22 detection: all trait names sit in ONE contiguous __cstring run in the binary,
// 0x56f0737 (FINISHING_FINESSE_SHOT) .. 0x56f0b34 (EXTRA_4), verified by dumping every
// string in that range. Three bare aliases live elsewhere: FANCY_FEET 0x572ee3d,
// SPEED_DRIBBLER 0x572ed88, HARD_TACKLE 0x5715749. So instead of hunting three magic
// pointers, the scan now accepts any word that falls inside the trait-name range and grows
// a run while every entry is {trait name, pointer to a small int}. One big vm_read per
// region was also fragile — an unmapped subrange fails the whole call — so regions are
// read in 64 KiB chunks and only the bad chunk is skipped.
#include "traits.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "klog.hpp"

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/vm_region.h>
#include <dispatch/dispatch.h>
#endif

namespace {

// The trait enum name block in __cstring (file offsets, verified against the binary).
const uint64_t kTraitNameLo = 0x56f0737;   // "FINISHING_FINESSE_SHOT"
const uint64_t kTraitNameHi = 0x56f0b35;   // just past "EXTRA_4"

// Bare aliases that live outside that block.
const uint64_t kTraitAlias[] = {
    0x572ee3d,   // FANCY_FEET
    0x572ed88,   // SPEED_DRIBBLER
    0x5715749,   // HARD_TACKLE
};
const size_t kAliasCount = sizeof(kTraitAlias) / sizeof(kTraitAlias[0]);

const int kMaxEntries = 16;    // trait blocks are 4-5 entries long; this is headroom
const int kMinRunLength = 3;   // a single node is a coincidence, a run is an array
const int kMaxArrays = 64;     // one block per player, plus copies we do not understand yet
const size_t kChunk = 64 * 1024;

struct Slot {
    uint64_t name_ptr;
    uint64_t level_ptr;
    int32_t level;
};

struct Array {
    uint64_t base;
    int count;
    Slot slots[kMaxEntries];
};

// Cache of the arrays found by the last scan. Guarded by g_lock: the background scan writes
// it once, the main thread reads it on every apply.
Array g_arrays[kMaxArrays];
int g_num_arrays = 0;
int g_total_slots = 0;
bool g_reported = false;   // log the contents only once per cached set
std::mutex g_lock;
std::atomic<bool> g_scanning{false};

#if defined(__APPLE__)

uint64_t image_base(void) {
    return (uint64_t)(_dyld_get_image_vmaddr_slide(0) + 0x100000000ULL);
}

bool read_mem(uint64_t addr, void* dst, size_t len) {
    vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), (vm_address_t)addr, len, (vm_address_t)dst, &got) ==
               KERN_SUCCESS && got == len;
}

bool read_cstr(uint64_t addr, char* out, size_t max) {
    if (!addr || max < 2) return false;
    uint8_t buf[48];
    const size_t want = max < sizeof(buf) ? max : sizeof(buf);
    if (!read_mem(addr, buf, want)) return false;
    size_t i = 0;
    for (; i + 1 < want && buf[i]; ++i) out[i] = (char)buf[i];
    out[i] = 0;
    return i >= 3;
}

bool name_is_trait(uint64_t ptr, uint64_t lo, uint64_t hi) {
    if (ptr >= lo && ptr < hi) return true;
    for (size_t i = 0; i < kAliasCount; ++i) {
        if (ptr == lo - kTraitNameLo + kTraitAlias[i]) return true;
    }
    return false;
}

// An entry is believed only when the name is a known trait and the value pointer holds a
// small integer. Note this does NOT trust the name text — the address alone proves it is one
// of the game's own trait strings.
bool read_entry(uint64_t at, uint64_t lo, uint64_t hi, Slot* out) {
    uint64_t pair[2] = {0, 0};
    if (!read_mem(at, pair, sizeof(pair))) return false;
    if (!name_is_trait(pair[0], lo, hi)) return false;

    int32_t level = 0;
    if (!pair[1] || !read_mem(pair[1], &level, sizeof(level))) return false;
    if (level < 0 || level > 9) return false;   // a level, not an address

    out->name_ptr = pair[0];
    out->level_ptr = pair[1];
    out->level = level;
    return true;
}

bool region_writable(uint64_t addr) {
    vm_address_t region = (vm_address_t)addr;
    vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    const kern_return_t kr = vm_region_64(mach_task_self(), &region, &size, VM_REGION_BASIC_INFO_64,
                                          (vm_region_info_t)&info, &count, &object);
    if (kr != KERN_SUCCESS) return false;
    return (info.protection & VM_PROT_WRITE) != 0;
}

void record(Array* arrays, int* n, const Array& cand) {
    for (int i = 0; i < *n; ++i) {
        if (arrays[i].base == cand.base) return;
    }
    if (*n < kMaxArrays) arrays[(*n)++] = cand;
}

// Walks writable memory looking for pointers into the trait-name range, then grows each hit
// into a full run. Builds into locals and publishes under the lock at the end, so the main
// thread never sees a half-written cache. Runs on a background queue.
void scan_locked(void) {
    const uint64_t base = image_base();
    const uint64_t lo = base + kTraitNameLo;
    const uint64_t hi = base + kTraitNameHi;

    Array found[kMaxArrays];
    int found_count = 0;

    uint8_t* data = (uint8_t*)malloc(kChunk);
    if (!data) return;

    vm_address_t addr = 0;
    while (true) {
        vm_size_t size = 0;
        vm_region_basic_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
        mach_port_t object = MACH_PORT_NULL;
        const kern_return_t kr = vm_region_64(mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64,
                                              (vm_region_info_t)&info, &count, &object);
        if (kr != KERN_SUCCESS) break;
        const uint64_t region_size = size;

        if ((info.protection & VM_PROT_WRITE) && region_size >= 32 && region_size <= (256ull << 20)) {
            for (uint64_t roff = 0; roff + 8 <= region_size; roff += kChunk) {
                const uint64_t want = (region_size - roff) < kChunk ? (region_size - roff) : kChunk;
                if (want < 16) break;
                vm_size_t got = 0;
                if (vm_read_overwrite(mach_task_self(), addr + (vm_address_t)roff, (vm_size_t)want,
                                      (vm_address_t)data, &got) != KERN_SUCCESS || got < 16) {
                    continue;   // unmapped subrange or guard page: skip this chunk only
                }
                for (uint64_t off = 0; off + 16 <= got; off += 8) {
                    uint64_t word = 0;
                    memcpy(&word, data + off, 8);
                    if (!name_is_trait(word, lo, hi)) continue;

                    uint64_t entry = (uint64_t)addr + roff + off;
                    Slot probe;
                    int back = 0;
                    while (back < 32) {
                        const uint64_t prev = entry - 16;
                        if (!read_entry(prev, lo, hi, &probe)) break;
                        entry = prev;
                        ++back;
                    }
                    Array cand;
                    cand.base = entry;
                    cand.count = 0;
                    while (cand.count < kMaxEntries &&
                           read_entry(entry + (uint64_t)(cand.count * 16), lo, hi,
                                      &cand.slots[cand.count])) {
                        ++cand.count;
                    }
                    if (cand.count >= kMinRunLength) record(found, &found_count, cand);
                }
            }
        }

        const vm_address_t next = addr + (vm_address_t)region_size;
        if (next <= addr) break;
        addr = next;
    }
    free(data);

    int slots = 0;
    for (int i = 0; i < found_count; ++i) slots += found[i].count;
    {
        std::lock_guard<std::mutex> lk(g_lock);
        memcpy(g_arrays, found, sizeof(Array) * (size_t)found_count);
        g_num_arrays = found_count;
        g_total_slots = slots;
        g_reported = false;
    }
    kipas_log("traits: scan base=0x%llx found %d array(s), %d entries", (unsigned long long)base,
              found_count, slots);
}

// Rebuilds every cached run straight from its base address and drops the ones that no longer
// look like trait blocks. Cheap — a few reads per entry — so it is safe on the main thread
// every tick.
bool validate_all(void) {
    std::lock_guard<std::mutex> lk(g_lock);
    const uint64_t base = image_base();
    const uint64_t lo = base + kTraitNameLo;
    const uint64_t hi = base + kTraitNameHi;

    int keep = 0;
    int slots = 0;
    for (int a = 0; a < g_num_arrays; ++a) {
        Array cand;
        cand.base = g_arrays[a].base;
        cand.count = 0;
        while (cand.count < kMaxEntries &&
               read_entry(cand.base + 16ull * (uint64_t)cand.count, lo, hi, &cand.slots[cand.count])) {
            if (!region_writable(cand.slots[cand.count].level_ptr)) break;
            ++cand.count;
        }
        if (cand.count >= kMinRunLength) {
            g_arrays[keep++] = cand;
            slots += cand.count;
        }
    }
    g_num_arrays = keep;
    g_total_slots = slots;
    return keep > 0;
}

// Kicks off one background scan. If a scan is already running, does nothing.
void scan_async(void) {
    bool expected = false;
    if (!g_scanning.compare_exchange_strong(expected, true)) return;
    dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
        scan_locked();
        g_scanning.store(false);
    });
}

#endif  // __APPLE__

}  // namespace

extern "C" void kipas_traits_reset(void) {
#if defined(__APPLE__)
    std::lock_guard<std::mutex> lk(g_lock);
    g_num_arrays = 0;
    g_total_slots = 0;
    g_reported = false;
#endif
}

extern "C" int kipas_traits_count(void) {
#if defined(__APPLE__)
    std::lock_guard<std::mutex> lk(g_lock);
    return g_total_slots;
#else
    return 0;
#endif
}

extern "C" int kipas_traits_arrays(void) {
#if defined(__APPLE__)
    std::lock_guard<std::mutex> lk(g_lock);
    return g_num_arrays;
#else
    return 0;
#endif
}

extern "C" int kipas_traits_apply(int level) {
    if (level < 0) level = 0;
    if (level > 9) level = 9;

#if defined(__APPLE__)
    // Fast path: cached arrays still valid -> just write. Slow path: cache is stale, so
    // start one background scan and report "not yet" — the next tick picks it up.
    if (!validate_all()) {
        scan_async();
        return -1;
    }

    Array targets[kMaxArrays];
    int n_arrays = 0;
    bool report = false;
    {
        std::lock_guard<std::mutex> lk(g_lock);
        n_arrays = g_num_arrays;
        memcpy(targets, g_arrays, sizeof(Array) * (size_t)n_arrays);
        report = !g_reported;
        g_reported = true;
    }

    if (report) {
        char name[48];
        for (int a = 0; a < n_arrays && a < 8; ++a) {
            kipas_log("traits: array %d @0x%llx  %d entries", a,
                      (unsigned long long)targets[a].base, targets[a].count);
            for (int i = 0; i < targets[a].count && i < 10; ++i) {
                read_cstr(targets[a].slots[i].name_ptr, name, sizeof(name));
                kipas_log("traits:   [%d] %-30s lvl=%d  value@0x%llx", i, name,
                          targets[a].slots[i].level,
                          (unsigned long long)targets[a].slots[i].level_ptr);
            }
        }
    }

    int written = 0;
    for (int a = 0; a < n_arrays; ++a) {
        for (int i = 0; i < targets[a].count; ++i) {
            const uint64_t where = targets[a].slots[i].level_ptr;
            int32_t cur = 0;
            // re-read every time: the arrays are rebuilt between matches and a stale pointer
            // would write into whatever now lives at that address
            if (!read_mem(where, &cur, sizeof(cur))) continue;
            if (cur < 0 || cur > 9) continue;
            if (!region_writable(where)) continue;
            if (cur == level) continue;
            char name[48];
            read_cstr(targets[a].slots[i].name_ptr, name, sizeof(name));
            int32_t v = level;
            // vm_write reports an error instead of faulting if the address went bad.
            if (vm_write(mach_task_self(), (vm_address_t)where, (vm_address_t)&v, sizeof(v)) ==
                KERN_SUCCESS) {
                ++written;
                kipas_log("traits: %s %d -> %d @0x%llx", name, cur, level,
                          (unsigned long long)where);
            }
        }
    }
    return written;
#else
    kipas_log("traits: host build — nothing to write (%d entries cached)", kipas_traits_count());
    return -1;
#endif
}
