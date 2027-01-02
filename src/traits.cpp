// language: C++17, file: traits.cpp, target: iOS arm64 (own-process memory, write side)
//
// The module that CHANGES something rather than reading it, so the rules are strict:
//   - never write unless the entry shape is proven (name resolves, level pointer readable)
//   - never write to a page that is not writable
//   - never write a value outside 0..9 (a level, not a pointer)
//   - re-validate on every apply, because the array is rebuilt between matches
//
// v20: the scan used to run on the calling thread (the menu's tick, i.e. the main thread)
// every 0.5 s. Walking all writable memory that way blocks the screen thread and iOS kills
// the app (0x8badf00d watchdog) — that is what crashed v17 on launch. Now the scan runs once
// on a background queue, the array address is cached, and each apply only re-validates the
// cached entries and writes. The main thread never waits on a scan.
//
// v21 findings that changed the design:
//   1. The cache really is found in a live match — log 8 showed the UI reporting "traits 0",
//      which in v20 could only come from the "validated, but every level already equalled
//      the target" path. The player's traits were ALREADY 4/4/4, so writing 4 was a no-op
//      and the experiment proved nothing. The level is now driven from the menu slider.
//   2. The probe dumps several shifted copies of the same tables, so there is probably one
//      trait block per player, not one for the whole game. v20 kept only the longest run;
//      v21 collects every distinct run and writes all of them.
//   3. One big vm_read_overwrite per region is fragile: a single unmapped subrange inside a
//      region makes the whole call fail and the region is skipped. Scanning now reads in
//      64 KiB chunks and just skips the chunk that fails.
//   4. There was no logging at all in this module, so the only signal was one label digit.
//      It now logs the scan result and every actual write (never on a no-op tick, so the
//      log stays small).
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

// __cstring offsets of three trait names (verified against the extracted binary).
// Any one of them is enough to find an array; three make it much less likely that a
// stray pointer gets mistaken for an entry.
const uint64_t kBootstrapOffsets[] = {
    0x572ee3d,   // FANCY_FEET
    0x572ed88,   // SPEED_DRIBBLER
    0x56f090e,   // PHYSICAL_ACCELERATOR
};
const size_t kBootstrapCount = sizeof(kBootstrapOffsets) / sizeof(kBootstrapOffsets[0]);

const int kMaxEntries = 16;    // trait blocks are 4-ish entries long; this is headroom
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
    return i >= 2;
}

// An entry is believed only when the name is a plausible identifier and the level pointer
// points at a small integer.
bool read_entry(uint64_t at, Slot* out) {
    uint64_t pair[2] = {0, 0};
    if (!read_mem(at, pair, sizeof(pair))) return false;

    char name[48];
    if (!read_cstr(pair[0], name, sizeof(name))) return false;
    const size_t n = strlen(name);
    if (n < 4 || n > 40) return false;
    for (size_t i = 0; i < n; ++i) {
        const char c = name[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    if (!pair[1]) return false;

    int32_t level = 0;
    if (!read_mem(pair[1], &level, sizeof(level))) return false;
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

// Records a run if it is long enough and not already known.
bool record(Array* arrays, int* n, const Array& cand) {
    for (int i = 0; i < *n; ++i) {
        if (arrays[i].base == cand.base) return false;
    }
    if (*n >= kMaxArrays) return false;
    arrays[*n] = cand;
    ++*n;
    return true;
}

// Walks writable memory looking for pointers to the bootstrap names, then grows each hit
// into a full run of entries. Builds into locals and publishes under the lock at the end,
// so the main thread never sees a half-written cache. Runs on a background queue.
void scan_locked(void) {
    uint64_t boot[kBootstrapCount];
    for (size_t i = 0; i < kBootstrapCount; ++i) boot[i] = image_base() + kBootstrapOffsets[i];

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
                    continue;   // unmapped subrange or guard: skip this chunk only
                }
                for (uint64_t off = 0; off + 16 <= got; off += 8) {
                    uint64_t word = 0;
                    memcpy(&word, data + off, 8);
                    bool matched = false;
                    for (size_t b = 0; b < kBootstrapCount; ++b) {
                        if (word == boot[b]) { matched = true; break; }
                    }
                    if (!matched) continue;

                    // grow backwards then forwards over a contiguous run
                    uint64_t entry = (uint64_t)addr + roff + off;
                    Slot probe_slot;
                    int back = 0;
                    while (back < 32) {
                        uint64_t prev = entry - 16;
                        if (!read_entry(prev, &probe_slot)) break;
                        entry = prev;
                        ++back;
                    }
                    Array cand;
                    cand.base = entry;
                    cand.count = 0;
                    while (cand.count < kMaxEntries &&
                           read_entry(entry + (uint64_t)(cand.count * 16), &cand.slots[cand.count])) {
                        ++cand.count;
                    }
                    // A run only counts if at least two of its names are bootstrap names —
                    // that is what separates a trait block from a table that merely touches
                    // one of these strings.
                    if (cand.count >= kMinRunLength) {
                        int boot_hits = 0;
                        for (int i = 0; i < cand.count; ++i) {
                            for (size_t b = 0; b < kBootstrapCount; ++b) {
                                if (cand.slots[i].name_ptr == boot[b]) { ++boot_hits; break; }
                            }
                        }
                        if (boot_hits >= 2) record(found, &found_count, cand);
                    }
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
    kipas_log("traits: scan found %d array(s), %d entries", found_count, slots);
}

// True when a cached array still looks like a trait array: every name resolves, every level
// pointer still reads a small integer in writable memory. Cheap — a handful of reads — so it
// is safe on the main thread every tick. Invalid arrays are dropped from the cache in place.
bool validate_all(void) {
    std::lock_guard<std::mutex> lk(g_lock);
    int keep = 0;
    int slots = 0;
    for (int a = 0; a < g_num_arrays; ++a) {
        Array src = g_arrays[a];
        int good = 0;
        for (int i = 0; i < src.count; ++i) {
            char name[48];
            if (!read_cstr(src.slots[i].name_ptr, name, sizeof(name))) continue;
            const size_t n = strlen(name);
            if (n < 4 || n > 40) continue;
            bool name_ok = true;
            for (size_t c = 0; c < n; ++c) {
                const char ch = name[c];
                if (!((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_')) {
                    name_ok = false;
                    break;
                }
            }
            if (!name_ok) continue;
            int32_t lv = 0;
            if (!read_mem(src.slots[i].level_ptr, &lv, sizeof(lv))) continue;
            if (lv < 0 || lv > 9) continue;
            if (!region_writable(src.slots[i].level_ptr)) continue;
            src.slots[good] = src.slots[i];
            src.slots[good].level = lv;
            ++good;
        }
        if (good >= kMinRunLength) {
            src.count = good;
            g_arrays[keep++] = src;
            slots += good;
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
    // start one background scan and report "not yet" — the next tick will pick it up.
    if (!validate_all()) {
        scan_async();
        return -1;
    }

    // Copy the targets out under the lock, then write without holding it.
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
        for (int a = 0; a < n_arrays && a < 6; ++a) {
            read_cstr(targets[a].slots[0].name_ptr, name, sizeof(name));
            kipas_log("traits: array %d @0x%llx  %d entries  first=%s", a,
                      (unsigned long long)targets[a].base, targets[a].count, name);
            for (int i = 0; i < targets[a].count && i < 8; ++i) {
                read_cstr(targets[a].slots[i].name_ptr, name, sizeof(name));
                kipas_log("traits:   [%d] %-28s lvl=%d @0x%llx", i, name, targets[a].slots[i].level,
                          (unsigned long long)targets[a].slots[i].level_ptr);
            }
        }
    }

    int written = 0;
    int total = 0;
    for (int a = 0; a < n_arrays; ++a) {
        for (int i = 0; i < targets[a].count; ++i) {
            ++total;
            const uint64_t where = targets[a].slots[i].level_ptr;
            int32_t cur = 0;
            // re-read every time: the array is rebuilt between matches and a stale pointer
            // would write into whatever now lives at that address
            if (!read_mem(where, &cur, sizeof(cur))) continue;
            if (cur < 0 || cur > 9) continue;
            if (!region_writable(where)) continue;
            if (cur == level) continue;
            int32_t v = level;
            // vm_write reports an error instead of faulting if the address went bad.
            if (vm_write(mach_task_self(), (vm_address_t)where, (vm_address_t)&v, sizeof(v)) ==
                KERN_SUCCESS) {
                ++written;
                char name[48];
                read_cstr(targets[a].slots[i].name_ptr, name, sizeof(name));
                kipas_log("traits: write %s %d -> %d @0x%llx", name, cur, level,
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
