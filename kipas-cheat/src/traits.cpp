// language: C++17, file: traits.cpp, target: iOS arm64 (own-process memory, write side)
//
// The first module in this project that CHANGES something rather than reading it, so the
// rules are strict:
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
// Any one of them is enough to find the array; three make it much less likely that a
// stray pointer gets mistaken for an entry.
const uint64_t kBootstrapOffsets[] = {
    0x572ee3d,   // FANCY_FEET
    0x572ed88,   // SPEED_DRIBBLER
    0x56f090e,   // PHYSICAL_ACCELERATOR
};
const size_t kBootstrapCount = sizeof(kBootstrapOffsets) / sizeof(kBootstrapOffsets[0]);

const int kMaxEntries = 64;
const int kMinRunLength = 3;   // a single node is a coincidence, a run is an array

struct Slot {
    uint64_t level_ptr;
    int32_t level;
};

// Cache of the last array found. Guarded by g_lock: the background scan writes it once,
// the main thread reads it on every apply.
Slot g_slots[kMaxEntries];
int g_count = 0;
uint64_t g_array_base = 0;   // address of entry 0, used to re-validate the cache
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

// Walks writable memory looking for pointers to the bootstrap names, then grows each hit
// into a full run of entries. Builds into locals and publishes under the lock at the end,
// so the main thread never sees a half-written cache. Runs on a background queue.
void scan_locked(void) {
    uint64_t boot[kBootstrapCount];
    for (size_t i = 0; i < kBootstrapCount; ++i) boot[i] = image_base() + kBootstrapOffsets[i];

    int best_count = 0;
    Slot best[kMaxEntries];
    uint64_t best_base = 0;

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
        if ((info.protection & VM_PROT_WRITE) && region_size >= 32 && region_size <= (64ull << 20)) {
            // vm_read_overwrite copies into a caller buffer — it does not allocate one.
            uint8_t* data = (uint8_t*)malloc((size_t)region_size);
            vm_size_t got = 0;
            if (data && vm_read_overwrite(mach_task_self(), addr, region_size, (vm_address_t)data,
                                          &got) == KERN_SUCCESS && got) {
                for (uint64_t off = 0; off + 16 <= got; off += 8) {
                    uint64_t word = 0;
                    memcpy(&word, data + off, 8);
                    bool matched = false;
                    for (size_t b = 0; b < kBootstrapCount; ++b) {
                        if (word == boot[b]) { matched = true; break; }
                    }
                    if (!matched) continue;

                    // grow backwards then forwards over a contiguous run
                    uint64_t entry = (uint64_t)addr + off;
                    Slot probe_slot;
                    int back = 0;
                    while (back < 32) {
                        uint64_t prev = entry - 16;
                        if (!read_entry(prev, &probe_slot)) break;
                        entry = prev;
                        ++back;
                    }
                    Slot run[kMaxEntries];
                    int n = 0;
                    while (n < kMaxEntries && read_entry(entry + (uint64_t)(n * 16), &run[n])) ++n;
                    if (n >= kMinRunLength && n > best_count) {
                        best_count = n;
                        best_base = entry;
                        memcpy(best, run, sizeof(Slot) * (size_t)n);
                    }
                }
            }
            free(data);
        }
        const vm_address_t next = addr + (vm_address_t)region_size;
        if (next <= addr) break;
        addr = next;
    }

    std::lock_guard<std::mutex> lk(g_lock);
    if (best_count >= kMinRunLength) {
        memcpy(g_slots, best, sizeof(Slot) * (size_t)best_count);
        g_count = best_count;
        g_array_base = best_base;
    }
}

// True when the cached array still looks like a trait array: entry 0's name still resolves
// and every level pointer still reads a small integer in writable memory. Cheap — a handful
// of reads — so it is safe on the main thread every tick.
bool validate_cache(void) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (g_count < kMinRunLength || !g_array_base) return false;

    uint64_t pair[2] = {0, 0};
    if (!read_mem(g_array_base, pair, sizeof(pair))) return false;
    char name[48];
    if (!read_cstr(pair[0], name, sizeof(name))) return false;
    const size_t n = strlen(name);
    if (n < 4 || n > 40) return false;
    for (size_t i = 0; i < n; ++i) {
        const char c = name[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }

    for (int i = 0; i < g_count; ++i) {
        int32_t lv = 0;
        if (!read_mem(g_slots[i].level_ptr, &lv, sizeof(lv))) return false;
        if (lv < 0 || lv > 9) return false;
        if (!region_writable(g_slots[i].level_ptr)) return false;
    }
    return true;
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
    std::lock_guard<std::mutex> lk(g_lock);
    g_count = 0;
    g_array_base = 0;
}

extern "C" int kipas_traits_count(void) {
    std::lock_guard<std::mutex> lk(g_lock);
    return g_count;
}

extern "C" int kipas_traits_apply(int level) {
    if (level < 0) level = 0;
    if (level > 9) level = 9;

#if defined(__APPLE__)
    // Fast path: cached array still valid -> just write. Slow path: cache is stale, so
    // start one background scan and report "not yet" — the next tick will pick it up.
    if (!validate_cache()) {
        {
            std::lock_guard<std::mutex> lk(g_lock);
            g_count = 0;
            g_array_base = 0;
        }
        scan_async();
        return -1;
    }

    // Copy the pointers out under the lock, then write without holding it.
    Slot targets[kMaxEntries];
    int count = 0;
    {
        std::lock_guard<std::mutex> lk(g_lock);
        count = g_count;
        memcpy(targets, g_slots, sizeof(Slot) * (size_t)count);
    }

    int written = 0;
    for (int i = 0; i < count; ++i) {
        int32_t cur = 0;
        // re-read every time: the array is rebuilt between matches and a stale pointer
        // would write into whatever now lives at that address
        if (!read_mem(targets[i].level_ptr, &cur, sizeof(cur))) continue;
        if (cur < 0 || cur > 9) continue;
        if (!region_writable(targets[i].level_ptr)) continue;
        if (cur == level) continue;
        int32_t v = level;
        // vm_write reports an error instead of faulting if the address went bad.
        if (vm_write(mach_task_self(), (vm_address_t)targets[i].level_ptr, (vm_address_t)&v,
                     sizeof(v)) == KERN_SUCCESS) {
            ++written;
        }
    }
    return written;
#else
    kipas_log("traits: host build — nothing to write (%d entries cached)", kipas_traits_count());
    return -1;
#endif
}
