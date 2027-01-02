// language: C++17, file: traits.cpp, target: iOS arm64 (own-process memory, write side)
//
// The module that CHANGES something rather than reading it, so the rules are strict:
//   - never write unless the entry shape is proven (name is a real trait, value is a small int)
//   - never write a value outside 0..9 (a level, not a pointer)
//   - re-validate on every apply, because the arrays are rebuilt between matches
//
// History of what each build proved:
//   v17  scanned on the main thread -> iOS watchdog kill (0x8badf00d). Never again.
//   v20  background scan + cache. Log 8 label read "traits 0", which I read as "array found,
//        values already 4". That reading was WRONG: apply() also returns 0 when it finds the
//        array but every write is refused by the vm_region_64 writability gate. Same digit,
//        opposite meaning, and this build cannot tell them apart. Fixed below.
//   v22  log 9 shows why it found nothing: "scan base=0x102b20000 found 0 array(s)" on every
//        pass, while the probe in the SAME session dumped a trait block at 0x17bba26a8.
//
// v23 fixes the two real bugs that explain all of that:
//   1. Region enumeration. traits.cpp used vm_region_64(), which on iOS returns the TOP-LEVEL
//      mapping — the libmalloc arena is a submap, so the call reports one huge region (and a
//      protection mask that does not describe the committed pages inside it). v20's arena
//      happened to be small enough to pass the <=64 MB cap; v22's arena at 0x17b... did not,
//      so the entire heap was skipped. probe.cpp already uses the correct
//      vm_region_recurse_64() with vm_region_submap_info_data_64_t and walks 2.6 GB in ~2 s
//      (log 9: "walked 2590 regions (2639 MB readable)"). traits.cpp now uses the same walk.
//   2. Writability. The vm_region_64-based region_writable() gate is submap-blind for the same
//      reason, so it was refusing legitimate heap writes. Own-process writes are checked by
//      the kernel anyway: vm_write() returns an error instead of faulting. So the gate is gone
//      and the write result is the authority, with a read-back to confirm it landed.
//
// Detection: every trait name sits in one contiguous __cstring run, 0x56f0737 (FINISHING_FINESSE_SHOT)
// to 0x56f0b34 (EXTRA_4), verified by dumping the strings in that range; three bare aliases live
// elsewhere (FANCY_FEET 0x572ee3d, SPEED_DRIBBLER 0x572ed88, HARD_TACKLE 0x5715749). A word that
// points inside that range is a trait name pointer, and a run of {name*, value*} whose values are
// all 0..9 is a trait block. One pass is time-budgeted and resumes on the next call, so a slow
// device never blocks anything.
#include "traits.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "cheat.hpp"   // kipas::now_ms()
#include "klog.hpp"

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/vm_region.h>
#include <dispatch/dispatch.h>
#endif

namespace {

// File offsets of the trait-name block in __cstring (verified against the extracted binary).
const uint64_t kTraitNameLo = 0x56f0737;   // "FINISHING_FINESSE_SHOT"
const uint64_t kTraitNameHi = 0x56f0b35;   // just past "EXTRA_4"

// Trait names that live outside that block.
const uint64_t kTraitAlias[] = {
    0x572ee3d,   // FANCY_FEET
    0x572ed88,   // SPEED_DRIBBLER
    0x5715749,   // HARD_TACKLE
};
const size_t kAliasCount = sizeof(kTraitAlias) / sizeof(kTraitAlias[0]);

const int kMaxEntries = 16;       // trait blocks are 4-5 entries long; this is headroom
const int kMinRunLength = 3;      // a single node is a coincidence, a run is an array
const int kMaxArrays = 96;        // one block per player, plus the copies we do not get yet
const size_t kChunk = 64 * 1024;
const uint64_t kPassBudgetMs = 3000;      // one background slice per call
const uint64_t kRetryDelayMs = 4000;      // after a completed pass that found nothing
const int kWriteLogCap = 12;              // log at most this many writes per level change
const uint64_t kImageSpan = 0x8000000ull;   // generous: covers the whole 110 MB image

struct Slot {
    uint64_t name_ptr;
    uint64_t level_ptr;
    int32_t level;
    int log_left;      // write-log budget for this slot
    uint32_t prot;     // protection of the page holding level_ptr
};

struct Array {
    uint64_t base;
    int count;
    Slot slots[kMaxEntries];
};

// Cached blocks. Guarded by g_lock: the background walk merges into it, the main thread
// reads it on every apply.
Array g_arrays[kMaxArrays];
int g_num_arrays = 0;
int g_total_slots = 0;
bool g_reported = false;      // dump the blocks once per cached set
int g_contest = 0;            // consecutive applies that had to write (the game is overwriting us)

// Walk state (background thread only, read by the UI under the lock).
uint64_t g_walk_addr = 1;
uint64_t g_next_allowed_ms = 0;
int g_sweeps = 0;
std::atomic<bool> g_widen{false};   // after empty sweeps, include the image's own data segments
size_t g_scanned_mb = 0;
size_t g_sweep_mb = 0;     // accumulates across slices until the sweep completes
int g_matches = 0;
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

// The protection bits of the page holding `addr`, from the SUBMAP-AWARE call. Reported with
// every cached block: a block in r-- pages can be found but never written, and that is a
// different problem (chase the writer / find the writable copy) from "the game ignores it".
uint32_t region_prot_at(uint64_t addr) {
    vm_address_t a = (vm_address_t)addr;
    vm_size_t size = 0;
    vm_region_submap_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
    natural_t depth = 0;
    if (vm_region_recurse_64(mach_task_self(), &a, &size, &depth,
                             reinterpret_cast<vm_region_recurse_info_t>(&info), &count) !=
        KERN_SUCCESS) {
        return 0;
    }
    return info.protection;
}

bool name_is_trait(uint64_t ptr, uint64_t lo, uint64_t hi) {
    if (ptr >= lo && ptr < hi) return true;
    const uint64_t base = lo - kTraitNameLo;
    for (size_t i = 0; i < kAliasCount; ++i) {
        if (ptr == base + kTraitAlias[i]) return true;
    }
    return false;
}

// An entry is believed only when the name pointer lands inside the trait-name block (the
// address itself is the proof — no string parsing needed) and the value pointer holds a
// small integer.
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
    out->log_left = kWriteLogCap;
    out->prot = region_prot_at(pair[1]);
    return true;
}

// Merges a found block into the cache, keeping the per-slot log budget across rebuilds.
void merge(Array* arrays, int* n, Array& cand) {
    for (int i = 0; i < *n; ++i) {
        if (arrays[i].base == cand.base) {
            int keep = 0;
            while (keep < cand.count && keep < kMaxEntries) {
                for (int j = 0; j < arrays[i].count; ++j) {
                    if (arrays[i].slots[j].level_ptr == cand.slots[keep].level_ptr) {
                        cand.slots[keep].log_left = arrays[i].slots[j].log_left;
                        break;
                    }
                }
                ++keep;
            }
            arrays[i] = cand;
            return;
        }
    }
    if (*n < kMaxArrays) arrays[(*n)++] = cand;
}

// One time-budgeted slice of one sweep. Resumes from g_walk_addr, merges whatever it finds
// immediately (so the UI can start writing before the sweep is over), and records where it
// stopped. Uses the same recursive walk as probe.cpp — vm_region_64() would only show the
// top-level arena mapping and skip the heap inside it.
void scan_slice(void) {
    const uint64_t base = image_base();
    const uint64_t lo = base + kTraitNameLo;
    const uint64_t hi = base + kTraitNameHi;
    const uint64_t deadline = kipas::now_ms() + kPassBudgetMs;

    Array found[kMaxArrays];
    int found_count = 0;
    int matches = 0;
    size_t bytes = 0;
    size_t regions = 0;
    uint64_t cursor = g_walk_addr;
    bool finished = false;

    uint8_t* data = (uint8_t*)malloc(kChunk);
    if (!data) return;

    while (true) {
        vm_address_t addr = (vm_address_t)cursor;
        vm_size_t region_size = 0;
        vm_region_submap_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        natural_t depth = 0;
        const kern_return_t kr = vm_region_recurse_64(
            mach_task_self(), &addr, &region_size, &depth,
            reinterpret_cast<vm_region_recurse_info_t>(&info), &count);
        if (kr != KERN_SUCCESS || region_size == 0) {
            finished = true;
            break;
        }
        cursor = (uint64_t)addr;
        ++regions;

        // READ only, deliberately. v23 also required WRITE and found 0 arrays while the probe
        // — same walk, READ only — dumped the blocks at 0x16bba2540 and 0x16b7426d0, so those
        // pages are mapped without a write bit (file-backed copy). Detection and writing are
        // separate questions now: the shape test (trait name + value in 0..9) decides whether
        // something is a block, and vm_write's return value decides whether it is our block.
        // The image itself is still skipped: its tables map names to NAMES, not to levels.
        const bool overlaps_image =
            (uint64_t)addr < base + kImageSpan && (uint64_t)addr + region_size > base;
        const bool usable = (info.protection & VM_PROT_READ) && region_size < (2ull << 30) &&
                            (!overlaps_image || g_widen);

        if (usable) {
            const vm_address_t end = addr + region_size;
            bool stopped_mid = false;
            for (vm_address_t cur = addr; cur < end; cur += kChunk) {
                if (kipas::now_ms() > deadline) { stopped_mid = true; cursor = (uint64_t)cur; break; }
                const size_t left = (size_t)(end - cur);
                const vm_size_t want = (vm_size_t)(left < kChunk ? left : kChunk);
                vm_size_t got = 0;
                if (vm_read_overwrite(mach_task_self(), cur, want, (vm_address_t)data, &got) !=
                        KERN_SUCCESS || got < 16) {
                    continue;   // guard page or unmapped subrange: skip this chunk only
                }
                bytes += got;
                for (uint64_t off = 0; off + 16 <= got; off += 8) {
                    uint64_t word = 0;
                    memcpy(&word, data + off, 8);
                    if (!name_is_trait(word, lo, hi)) continue;
                    ++matches;

                    uint64_t entry = (uint64_t)cur + off;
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
                           read_entry(entry + 16ull * (uint64_t)cand.count, lo, hi,
                                      &cand.slots[cand.count])) {
                        ++cand.count;
                    }
                    if (cand.count >= kMinRunLength) merge(found, &found_count, cand);
                }
            }
            if (stopped_mid) break;   // resume inside this region on the next slice
        }

        const uint64_t region_end = (uint64_t)addr + (uint64_t)region_size;
        if (region_end <= (uint64_t)addr) { finished = true; break; }
        cursor = region_end;
        if (kipas::now_ms() > deadline) break;
    }
    free(data);

    const uint64_t now = kipas::now_ms();
    std::lock_guard<std::mutex> lk(g_lock);
    if (g_sweeps >= 3 && g_num_arrays == 0 && !g_widen) {
        g_widen = true;
        kipas_log("traits: 3 heap sweeps found nothing — widening to the image's own data segments");
    }
    for (int i = 0; i < found_count; ++i) merge(g_arrays, &g_num_arrays, found[i]);
    int slots = 0;
    for (int i = 0; i < g_num_arrays; ++i) slots += g_arrays[i].count;
    g_total_slots = slots;
    g_sweep_mb += bytes / (1024 * 1024);
    g_scanned_mb = g_sweep_mb;   // cumulative for the sweep in progress, so the UI can watch it
    g_matches = matches;

    if (finished) {
        ++g_sweeps;
        g_walk_addr = 1;   // next sweep starts over (the game moves the blocks around)
        g_matches = 0;
        g_sweep_mb = 0;
        if (g_num_arrays == 0) g_next_allowed_ms = now + kRetryDelayMs;
        kipas_log("traits: sweep %d done — %zu regions, %zu MB, %d name ptrs, %d array(s), %d entries",
                  g_sweeps, regions, bytes / (1024 * 1024), matches, g_num_arrays, slots);
    } else {
        g_walk_addr = cursor;   // resume on the next call
        kipas_log("traits: slice — %zu MB so far, %d name ptrs, %d array(s) (resume @0x%llx)",
                  bytes / (1024 * 1024), matches, g_num_arrays, (unsigned long long)cursor);
    }
    if (g_num_arrays > 0) g_reported = false;
}

// Rebuilds every cached block from its base address; drops blocks that no longer parse.
// No vm_region calls here any more: the value pointers are only trusted by being readable,
// and the write itself is what the kernel authorises.
bool validate_all(void) {
    std::lock_guard<std::mutex> lk(g_lock);
    if (g_num_arrays == 0) return false;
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
            cand.slots[cand.count].log_left = cand.count < g_arrays[a].count
                                                  ? g_arrays[a].slots[cand.count].log_left
                                                  : kWriteLogCap;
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

// Starts a background slice unless one is running or we are in the retry cooldown.
// dispatch_async_f rather than dispatch_async with a block: a C function pointer can be
// stubbed by the host test (test/traits_scan.cpp) without clang's -fblocks, so this module
// is executable off-device instead of only compile-checked.
void scan_trampoline(void*) {
    scan_slice();
    g_scanning.store(false);
}

void scan_async(void) {
    const uint64_t now = kipas::now_ms();
    if (now < g_next_allowed_ms) return;
    bool expected = false;
    if (!g_scanning.compare_exchange_strong(expected, true)) return;
    g_scanning.store(true);
    dispatch_async_f(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), nullptr,
                     &scan_trampoline);
}

#endif  // __APPLE__

}  // namespace

extern "C" void kipas_traits_reset(void) {
#if defined(__APPLE__)
    std::lock_guard<std::mutex> lk(g_lock);
    g_num_arrays = 0;
    g_total_slots = 0;
    g_reported = false;
    g_widen = false;
    g_walk_addr = 1;
    g_sweeps = 0;
    g_scanned_mb = 0;
    g_sweep_mb = 0;
    g_next_allowed_ms = 0;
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

extern "C" long kipas_traits_scanned_mb(void) {
#if defined(__APPLE__)
    std::lock_guard<std::mutex> lk(g_lock);
    return (long)g_scanned_mb;
#else
    return 0;
#endif
}

extern "C" int kipas_traits_sweeps(void) {
#if defined(__APPLE__)
    std::lock_guard<std::mutex> lk(g_lock);
    return g_sweeps;
#else
    return 0;
#endif
}

extern "C" int kipas_traits_contest(void) {
#if defined(__APPLE__)
    std::lock_guard<std::mutex> lk(g_lock);
    return g_contest;
#else
    return 0;
#endif
}

extern "C" int kipas_traits_apply(int level) {
    if (level < 0) level = 0;
    if (level > 9) level = 9;

#if defined(__APPLE__)
    if (!validate_all()) {
        scan_async();
        // On device the scan is asynchronous, so this second validate fails and we report
        // "not yet"; the next tick writes. In the host test dispatch runs inline, so the same
        // call must go on and write — a module that needs two calls the first time would make
        // the test prove nothing.
        if (!validate_all()) return -1;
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
        for (int a = 0; a < n_arrays && a < 12; ++a) {
            read_cstr(targets[a].slots[0].name_ptr, name, sizeof(name));
            kipas_log("traits: array %d @0x%llx  %d entries  starts with %s  namepage prot=%x "
                      "(w=%d r=%d)",
                      a, (unsigned long long)targets[a].base, targets[a].count, name,
                      (unsigned)targets[a].slots[0].prot,
                      (targets[a].slots[0].prot & 2) ? 1 : 0,
                      (targets[a].slots[0].prot & 1) ? 1 : 0);
            for (int i = 0; i < targets[a].count && i < 10; ++i) {
                read_cstr(targets[a].slots[i].name_ptr, name, sizeof(name));
                int32_t live = -1;
                read_mem(targets[a].slots[i].level_ptr, &live, sizeof(live));
                kipas_log("traits:   [%d] %-30s lvl=%d live=%d  value@0x%llx prot=%x", i, name,
                          targets[a].slots[i].level, live,
                          (unsigned long long)targets[a].slots[i].level_ptr,
                          (unsigned)targets[a].slots[i].prot);
            }
        }
    }

    int written = 0;
    int refused = 0;
    int logs = 0;
    for (int a = 0; a < n_arrays; ++a) {
        for (int i = 0; i < targets[a].count; ++i) {
            const uint64_t where = targets[a].slots[i].level_ptr;
            int32_t cur = 0;
            // re-read every time: the blocks are rebuilt between matches, and a stale address
            // may now hold something else entirely
            if (!read_mem(where, &cur, sizeof(cur))) continue;
            if (cur < 0 || cur > 9) continue;
            if (cur == level) continue;
            const bool will_log = targets[a].slots[i].log_left > 0 && logs < kWriteLogCap;
            char name[48];
            name[0] = 0;
            if (will_log) read_cstr(targets[a].slots[i].name_ptr, name, sizeof(name));
            int32_t v = level;
            // vm_write is the authority: it fails cleanly on a page we may not write.
            const kern_return_t kr = vm_write(mach_task_self(), (vm_address_t)where,
                                              (vm_address_t)&v, sizeof(v));
            int32_t back = -1;
            read_mem(where, &back, sizeof(back));
            if (kr == KERN_SUCCESS && back == level) {
                ++written;
                if (will_log) {
                    --targets[a].slots[i].log_left;
                    ++logs;
                    kipas_log("traits: %s %d -> %d @0x%llx  (read back %d)", name[0] ? name : "?",
                              cur, level, (unsigned long long)where, back);
                }
            } else {
                ++refused;
                if (refused <= 4) {
                    kipas_log("traits: REFUSED %s (%d -> %d) @0x%llx kr=%d read back %d", name, cur,
                              level, (unsigned long long)where, (int)kr, back);
                }
            }
        }
    }

    {
        std::lock_guard<std::mutex> lk(g_lock);
        if (written > 0) {
            if (++g_contest == 6) {
                kipas_log("traits: the game keeps resetting these values (6 applies in a row "
                          "changed something) — it reads them");
            }
        } else {
            g_contest = 0;
        }
        // Persist the log budget so the write lines do not repeat forever.
        for (int a = 0; a < n_arrays && a < g_num_arrays; ++a) {
            for (int i = 0; i < targets[a].count && i < g_arrays[a].count; ++i) {
                g_arrays[a].slots[i].log_left = targets[a].slots[i].log_left;
            }
        }
    }
    static int last_reported = -1;
    if (refused > 0 && refused != last_reported) {
        last_reported = refused;
        kipas_log("traits: %d entries REFUSED the write (read-only pages) and %d were accepted — "
                  "found blocks include a display copy, need the writable one", refused, written);
    }
    return written;
#else
    kipas_log("traits: host build — nothing to write (%d entries cached)", kipas_traits_count());
    return -1;
#endif
}
