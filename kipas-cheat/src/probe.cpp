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

#endif  // __APPLE__

}  // namespace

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
#else
    (void)deadline;
    kipas_log("probe: host build — no process memory to walk");
#endif

    kipas_log("probe: ===== done in %llums =====", (unsigned long long)(kipas::now_ms() - t0));
    g_running.store(false);
}
