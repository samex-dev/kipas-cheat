// language: C++17, file: probe.cpp, target: iOS arm64 (own-process memory)
// The KIPAS engine is Glu/C++ — no IL2CPP, no managed objects. What it does have is a tuning
// table keyed by plain strings ("DRIBBLE_TRAP", "BALL_CONTROL_SPEED_DRIBBLER", ...) that the
// binary builds into a std::map at load. This probe finds those keys in the RUNNING process and
// dumps the bytes around them, so the patcher can be written against the real layout.
//
// v2 of the probe, after the first one hung: single-flight, a hard global time budget, progress
// breadcrumbs, and a small hit cap. A probe that never returns is worse than no probe.
#include "probe.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "cheat.hpp"   // kipas::now_ms()
#include "klog.hpp"

#if defined(__APPLE__)
#include <mach-o/dyld.h>   // _dyld_get_image_vmaddr_slide — the stub provides it for host builds
#include <mach/mach.h>
#include <mach/vm_region.h>
#endif

namespace {

// Keys straight out of __cstring of FIFAMobile (verified by static xref analysis).
const char* const kKeys[] = {
    "DRIBBLE_TRAP",
    "DRIBBLE_KNOCK_ON",
    "BALL_CONTROL_SPEED_DRIBBLER",
    "FAKESHOT",
    "DEFENDING_STAND_TACKLE_MASTER",
    "mType",
    "BALL",
    "PLAYER",
};

const size_t kMaxHitsPerKey = 4;
const uint64_t kGlobalBudgetMs = 20000;
const size_t kChunk = 4 * 1024 * 1024;

std::atomic<bool> g_running{false};

struct Hit {
    uint64_t addr;
    uint32_t prot;
};

#if defined(__APPLE__)

// libc++ keeps short std::string contents inline (SSO, <=22 chars), so a map node holds the key
// bytes itself — no pointer to chase:
//   +0 left  +8 right  +16 parent(+colour)  +24 std::string{size byte, chars}  +48 value
const int kNodeKeyOffset = 25;

const char* prot_name(uint32_t prot) {
    static thread_local char buf[4];
    buf[0] = (prot & VM_PROT_READ) ? 'r' : '-';
    buf[1] = (prot & VM_PROT_WRITE) ? 'w' : '-';
    buf[2] = (prot & VM_PROT_EXECUTE) ? 'x' : '-';
    buf[3] = '\0';
    return buf;
}

void hex_dump(const char* label, uint64_t addr, const uint8_t* data, size_t len) {
    char line[200];
    for (size_t pos = 0; pos < len; pos += 16) {
        size_t n = len - pos < 16 ? len - pos : 16;
        int w = snprintf(line, sizeof(line), "probe:   %s 0x%llx:", label,
                         (unsigned long long)(addr + pos));
        for (size_t i = 0; i < n && w > 0 && w < (int)sizeof(line) - 5; ++i)
            w += snprintf(line + w, sizeof(line) - w, " %02x", data[pos + i]);
        kipas_log("%s", line);
    }
}

void dump_numbers(uint64_t addr, const uint8_t* data, size_t len) {
    int printed = 0;
    for (size_t pos = 0; pos + 4 <= len && printed < 10; pos += 4) {
        float f;
        int32_t i;
        memcpy(&f, data + pos, 4);
        memcpy(&i, data + pos, 4);
        if (!(f > -100000.0f && f < 100000.0f) || f == 0.0f) continue;
        kipas_log("probe:   value+%02zu f32=%.4f  i32=%d", pos, f, i);
        ++printed;
    }
}

// Walks every readable region of our own process. `fn` returns true to abort the walk.
template <typename Fn>
void for_each_region(uint64_t deadline, bool writable_only, Fn&& fn) {
    vm_address_t addr = 1;
    std::vector<uint8_t> buf(kChunk);
    size_t regions = 0, scanned_mb = 0;

    while (true) {
        vm_size_t region_size = 0;
        vm_region_submap_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        natural_t depth = 0;
        kern_return_t kr = vm_region_recurse_64(mach_task_self(), &addr, &region_size, &depth,
                                                reinterpret_cast<vm_region_recurse_info_t>(&info),
                                                &count);
        if (kr != KERN_SUCCESS || region_size == 0) break;
        ++regions;

        // Only writable memory can hold a live table. The first run spent its whole budget
        // re-reading the 110 MB image to find strings we already know are there.
        const bool usable = (info.protection & VM_PROT_READ) &&
                            (!writable_only || (info.protection & VM_PROT_WRITE)) &&
                            region_size < (2ull << 30);
        if (usable) {
            const vm_address_t end = addr + region_size;
            for (vm_address_t cur = addr; cur < end; cur += kChunk) {
                if (kipas::now_ms() > deadline) {
                    kipas_log("probe: budget hit after %zu regions / %zu MB", regions, scanned_mb);
                    return;
                }
                const size_t left = static_cast<size_t>(end - cur);
                const vm_size_t want = static_cast<vm_size_t>(left < kChunk ? left : kChunk);
                vm_size_t got = 0;
                kern_return_t rd = vm_read_overwrite(mach_task_self(), cur, want,
                                                     reinterpret_cast<vm_address_t>(buf.data()), &got);
                if (rd != KERN_SUCCESS || got < 8) continue;
                scanned_mb += got / (1024 * 1024);
                if (fn(cur, buf.data(), static_cast<size_t>(got), info.protection)) return;
            }
        }
        addr += region_size;
        if (addr < region_size) break;   // top-of-space overflow guard
        if (regions % 400 == 0) kipas_log("probe: ... %zu regions, %zu MB in", regions, scanned_mb);
    }
    kipas_log("probe: walked %zu regions (%zu MB readable)", regions, scanned_mb);
}

size_t find_key(const char* key, Hit* out, size_t max_hits, uint64_t deadline) {
    size_t n = 0;
    const size_t klen = strlen(key);
    for_each_region(deadline, true, [&](vm_address_t base, const uint8_t* data, size_t len, uint32_t prot) -> bool {
        if (len < klen + 1) return false;
        const uint8_t* p = data;
        const uint8_t* end = data + len - klen;
        while (p <= end) {
            const uint8_t* m = static_cast<const uint8_t*>(
                memchr(p, key[0], static_cast<size_t>(end - p) + 1));
            if (!m) break;
            if (memcmp(m, key, klen) == 0 && m[klen] == '\0') {
                if (n < max_hits) out[n] = {(uint64_t)(base + (size_t)(m - data)), prot};
                if (++n >= max_hits) return true;
            }
            p = m + 1;
        }
        return false;
    });
    return n;
}

void probe_key(const char* key, uint64_t deadline) {
    Hit hits[kMaxHitsPerKey] = {};
    const size_t n = find_key(key, hits, kMaxHitsPerKey, deadline);
    kipas_log("probe: %-30s hits=%zu%s", key, n > kMaxHitsPerKey ? kMaxHitsPerKey : n,
              n > kMaxHitsPerKey ? " (capped)" : "");
    for (size_t i = 0; i < n && i < kMaxHitsPerKey; ++i) {
        const Hit& h = hits[i];
        const bool writable = (h.prot & VM_PROT_WRITE) != 0;
        kipas_log("probe:   @0x%llx [%s]%s", (unsigned long long)h.addr, prot_name(h.prot),
                  writable ? "  heap copy (candidate map node)" : "  image / read-only");
        if (!writable || h.addr <= (uint64_t)kNodeKeyOffset) continue;

        const uint64_t node = h.addr - kNodeKeyOffset;
        uint8_t dump[160];
        vm_size_t got = 0;
        kern_return_t kr = vm_read_overwrite(mach_task_self(), (vm_address_t)node, sizeof(dump),
                                             (vm_address_t)dump, &got);
        if (kr != KERN_SUCCESS || got < 64) {
            kipas_log("probe:   node read failed (kr=%d)", (int)kr);
            continue;
        }
        uint64_t left, right, parent;
        memcpy(&left, dump, 8);
        memcpy(&right, dump + 8, 8);
        memcpy(&parent, dump + 16, 8);
        kipas_log("probe:   node 0x%llx L=0x%llx R=0x%llx P=0x%llx", (unsigned long long)node,
                  (unsigned long long)(left & ~1ull), (unsigned long long)(right & ~1ull),
                  (unsigned long long)(parent & ~1ull));
        hex_dump("node", node, dump, 80);
        dump_numbers(node + 48, dump + 48, 96);
    }
}


// ---------------------------------------------------------------------------
// v12: the entry-array scan.
//
// Log 4 finally gave us a caller: `name == BALL_CONTROL_SPEED from 0x2067c50 via
// 0x2dd5148`. Disassembling that pair settles the layout:
//
//   0x2067c18  lookup(this=x0, wanted=x1)
//        ldp x8,x9,[x0,#0x158]      begin/end of a 16-byte-stride array
//        ...
//        bl  0x4e793d4              strcmp(entry->name, wanted)
//        cbz w0  ->  mov x0,x0 ; ldr x0,[x21]  ; ret    // x21 = entry+8
//
// So an entry is { char* name; void* value; } and the resolver RETURNS entry->value.
// The name strings themselves live in __cstring (not on the heap), which is why
// searching the heap for the text found nothing. We search for PONTERS to the text
// instead, then follow entry+8 and dump whatever the game considers the value.
// Read-only: this cannot corrupt a match.
// ---------------------------------------------------------------------------

struct Target {
    const char* name;
    uint64_t off;   // file offset of the string == (vma - 0x100000000)
};

// Offsets verified against the extracted binary (find of the literal in __cstring).
// __cstring holds a couple of these twice; both copies are scanned because we cannot tell
// from the log which literal the caller passed.
const Target kEntryTargets[] = {
    {"BALL_CONTROL_SPEED", 0x56f08bc},
    {"BALL_CONTROL_SPEED#2", 0x56f0ad2},
    {"DRIBBLE_KNOCK_ON", 0x57077f8},
    {"FAKESHOT", 0x5705171},
    {"DRIBBLE_TRAP", 0x572ef47},
    {"HARD_TACKLE", 0x56f0872},
    {"HARD_TACKLE#2", 0x5715749},
    // Log 6 opened a second, better door: these are PLAYER SKILL names, and one heap hit
    // showed { name="BALL_CONTROL_SPEED", value=0x4 } — an integer, not a string. That looks
    // like a live skill->level map, which is what makes a player able to perform trickster
    // moves at all. Find the container and it beats tuning a physics number.
    {"BALL_CONTROL_TRICKSTER", 0x56f08d8},
    {"FINISHING_CLINICAL_FINISHER", 0x56f074e},
    {"PASSING_TIKI_TAKA", 0x56f07db},
    {"DEFENDING_STAND_TACKLE_MASTER", 0x56f084a},
    {"PHYSICAL_ACCELERATOR", 0x56f090e},
    {"SPEED_DRIBBLER", 0x56f08c9},
    {"FANCY_FEET", 0x572ee3d},
};
const size_t kEntryTargetCount = sizeof(kEntryTargets) / sizeof(kEntryTargets[0]);
const size_t kMaxEntryHits = 6;

#if defined(__APPLE__)
uint64_t image_absolute(uint64_t off) {
    return (uint64_t)(_dyld_get_image_vmaddr_slide(0) + 0x100000000ULL) + off;
}

bool read_mem(uint64_t addr, void* dst, size_t len) {
    vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), (vm_address_t)addr, len, (vm_address_t)dst, &got) ==
               KERN_SUCCESS && got == len;
}

// Reads a C string the game owns. Bounded: a bad pointer must not walk off a page.
bool read_cstr(uint64_t addr, char* out, size_t max) {
    if (!addr || max < 2) return false;
    out[0] = 0;
    uint8_t buf[64];
    const size_t want = max < sizeof(buf) ? max : sizeof(buf);
    if (!read_mem(addr, buf, want)) return false;
    size_t i = 0;
    for (; i + 1 < want && buf[i]; ++i) out[i] = (char)buf[i];
    out[i] = 0;
    return i > 0;
}

// An entry is only believed when its neighbours look like entries too. Log 4's heap
// "hits" for BALL_CONTROL_SPEED were allocator noise (name=0xc8) — matching a pointer
// value proves nothing on its own.
bool entry_name(uint64_t entry, char* out, size_t max) {
    uint64_t name_ptr = 0;
    if (!read_mem(entry, &name_ptr, 8) || !name_ptr) return false;
    if (!read_cstr(name_ptr, out, max)) return false;
    const size_t n = strlen(out);
    if (n < 2 || n > 40) return false;
    for (size_t i = 0; i < n; ++i) {
        const char c = out[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

bool entry_valid(uint64_t entry) {
    char nm[41];
    return entry_name(entry, nm, sizeof(nm));
}

void print_entry(uint64_t entry, int index) {
    uint64_t pair[2] = {0, 0};
    if (!read_mem(entry, pair, sizeof(pair))) return;
    char nm[41];
    if (!entry_name(entry, nm, sizeof(nm))) return;

    const uint64_t value = pair[1];
    char as_str[48];
    if (value && read_cstr(value, as_str, sizeof(as_str)) && strlen(as_str) >= 2) {
        bool printable = true;
        for (const char* c = as_str; *c; ++c) {
            if ((unsigned char)*c < 32 || (unsigned char)*c > 126) { printable = false; break; }
        }
        if (printable) {
            kipas_log("probe:   [%+3d] %-30s -> \"%s\" (0x%llx)", index, nm, as_str,
                      (unsigned long long)value);
            return;
        }
    }
    uint8_t bytes[16] = {};
    const bool readable = value && read_mem(value, bytes, sizeof(bytes));
    float f = 0.f;
    int32_t i = 0;
    if (readable) {
        memcpy(&f, bytes, 4);
        memcpy(&i, bytes, 4);
    }
    kipas_log("probe:   [%+3d] %-30s -> 0x%llx%s  f32=%.4f i32=%d", index, nm,
              (unsigned long long)value, readable ? "" : " (unreadable)", (double)f, (int)i);
    if (readable) hex_dump("value", value, bytes, sizeof(bytes));
}

// Eight qwords either side of a hit, each one classified. This is the "show me the
// neighbourhood" fallback: it says whether the pointer sits in an array, a map node, or a
// struct field, without needing the layout in advance.
void annotate_window(uint64_t addr) {
    kipas_log("probe:   window around 0x%llx", (unsigned long long)addr);
    for (int k = -8; k <= 8; ++k) {
        uint64_t v = 0;
        const uint64_t at = addr + (uint64_t)(k * 8);
        if (!read_mem(at, &v, 8)) {
            kipas_log("probe:     %+3d 0x%llx unreadable", k, (unsigned long long)at);
            continue;
        }
        if (!v) {
            kipas_log("probe:     %+3d 0x%llx 0", k, (unsigned long long)at);
            continue;
        }
        char str[40];
        if (read_cstr(v, str, sizeof(str)) && strlen(str) >= 2) {
            bool printable = true;
            for (const char* c = str; *c; ++c) {
                if ((unsigned char)*c < 32 || (unsigned char)*c > 126) { printable = false; break; }
            }
            if (printable) {
                kipas_log("probe:     %+3d 0x%llx -> \"%s\"", k, (unsigned long long)at, str);
                continue;
            }
        }
        float f = 0.f;
        int32_t i = 0;
        memcpy(&f, &v, 4);
        memcpy(&i, &v, 4);
        kipas_log("probe:     %+3d 0x%llx 0x%llx  f32=%.4f i32=%d", k, (unsigned long long)at,
                  (unsigned long long)v, (double)f, (int)i);
    }
}

void probe_entries(uint64_t deadline) {
    uint64_t addrs[kEntryTargetCount];
    for (size_t i = 0; i < kEntryTargetCount; ++i) addrs[i] = image_absolute(kEntryTargets[i].off);

    struct RawHit {
        uint64_t addr;
        size_t target;
    };
    RawHit hits[kEntryTargetCount * kMaxEntryHits];
    size_t hit_count[kEntryTargetCount] = {};

    // Read-only regions included on purpose: after dyld's chained fixups, constant tables
    // live in __DATA_CONST, which is not writable.
    for_each_region(deadline, false, [&](vm_address_t base, const uint8_t* data, size_t len,
                                         uint32_t) -> bool {
        if (len < 32) return false;
        const uint64_t* w = reinterpret_cast<const uint64_t*>(data);
        const size_t n = len / sizeof(uint64_t);
        for (size_t i = 0; i + 1 < n; ++i) {
            const uint64_t v = w[i];
            for (size_t t = 0; t < kEntryTargetCount; ++t) {
                if (v != addrs[t]) continue;
                const uint64_t candidate = (uint64_t)base + i * 8;
                if (hit_count[t] < kMaxEntryHits) {
                    hits[t * kMaxEntryHits + hit_count[t]] = {candidate, t};
                    ++hit_count[t];
                }
                break;
            }
        }
        return false;
    });

    for (size_t t = 0; t < kEntryTargetCount; ++t) {
        size_t valid = 0;
        for (size_t h = 0; h < hit_count[t]; ++h) {
            if (entry_valid(hits[t * kMaxEntryHits + h].addr)) ++valid;
        }
        kipas_log("probe: entry %-24s hits=%zu validated=%zu", kEntryTargets[t].name, hit_count[t],
                  valid);
        if (!valid) {
            // No array-shaped hit. Rather than report nothing, annotate the raw surroundings
            // so the next build can be written against a real layout instead of a guess.
            for (size_t h = 0; h < hit_count[t] && h < 3; ++h) {
                annotate_window(hits[t * kMaxEntryHits + h].addr);
            }
            continue;
        }
        for (size_t h = 0; h < hit_count[t]; ++h) {
            if (!entry_valid(hits[t * kMaxEntryHits + h].addr)) continue;
            uint64_t entry = hits[t * kMaxEntryHits + h].addr;
            // Walk to the head of the array, then print the whole run. The neighbours are
            // what identify the gameplay group an entry belongs to.
            int back = 0;
            while (back < 32 && entry_valid(entry - 16)) {
                entry -= 16;
                ++back;
            }
            int fwd = 0;
            while (fwd < 160 && entry_valid(entry + (uint64_t)(fwd * 16))) ++fwd;
            if (fwd <= 2) {
                // A lone node is not an array — it is a map entry. Its neighbourhood is the
                // only way to see where name and level actually sit.
                annotate_window(entry);
                continue;
            }
            kipas_log("probe:   array @0x%llx  %d entries  (target at +%d)", (unsigned long long)entry,
                      fwd, back);
            for (int k = 0; k < fwd; ++k) {
                print_entry(entry + (uint64_t)(k * 16), k - back);
            }
        }
    }
}
#endif  // __APPLE__

#endif  // __APPLE__

}  // namespace

static std::atomic<long long> g_last_done{-1};

extern "C" int kipas_probe_running(void) { return g_running.load() ? 1 : 0; }

extern "C" long long kipas_probe_last_done_ms(void) { return g_last_done.load(); }

extern "C" void kipas_probe(const char* tag) {
    // Six taps in a row must not start six scans — that alone can wedge a device.
    bool expected = false;
    if (!g_running.compare_exchange_strong(expected, true)) {
        kipas_log("probe: already running, ignoring (%s)", tag ? tag : "manual");
        return;
    }

    const uint64_t t0 = kipas::now_ms();
    const uint64_t deadline = t0 + kGlobalBudgetMs;
    kipas_log("probe: ===== start (%s) =====", tag ? tag : "manual");

#if defined(__APPLE__)
    for (const char* key : kKeys) {
        if (kipas::now_ms() > deadline) {
            kipas_log("probe: out of time before %s", key);
            break;
        }
        probe_key(key, deadline);
    }
    if (kipas::now_ms() < deadline) {
        kipas_log("probe: ===== entry arrays =====");
        probe_entries(deadline);
    } else {
        kipas_log("probe: out of time before entry scan");
    }
#else
    (void)deadline;
    kipas_log("probe: host build — no process memory to walk");
#endif

    const uint64_t took = kipas::now_ms() - t0;
    kipas_log("probe: ===== done in %llums =====", (unsigned long long)took);
    g_last_done.store((long long)took);
    g_running.store(false);
}
