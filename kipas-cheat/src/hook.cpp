// language: C++17, file: hook.cpp, target: iOS arm64
// The action-name compare inside the engine goes through a PLT island:
//     104e793d4: adrp x16, #0x106327000
//     104e793d8: ldr  x16, [x16, #0x260]
//     104e793dc: br   x16
// That GOT slot is rebindable at runtime — no code patching, no trampolines, no risk of
// corrupting the image. Point it at us, log who compares what, then tail-call the original.
// What we learn: which gameplay function asks "is this action SHOT / PASS / DRIBBLE_TRAP",
// and from where. That is the map for the next hook.
#include "hook.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "cheat.hpp"
#include "klog.hpp"

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <mach-o/dyld.h>
#include <sys/mman.h>
#endif

namespace {

// vma of the GOT slot used by the compare island (base file is loaded at 0x100000000).
const uint64_t kCmpSlotVma = 0x106327260ULL;
// vma of the island itself, logged so the two can be tied together in the report.
const uint64_t kCmpIslandVma = 0x104e793d4ULL;

typedef int (*cmp_fn)(const void*, const void*);
cmp_fn g_orig = nullptr;
uint64_t g_slot_addr = 0;
uint64_t g_image_base = 0;
bool g_logged_orig = false;

struct Entry {
    uint64_t ret;        // caller return address, minus image base
    uint64_t ret1;       // one frame up: the code that asked
    char key[48];        // the literal the engine compared against
    char recv[48];       // the receiver string (the live mType value)
    uint32_t count;
};
const size_t kMaxEntries = 120;

// The slot we hooked is a hot string compare shared by the whole app — 99 million calls in one
// session, and Haxe's field lookup alone floods it ("SCALE_FACTOR", "GROUP_ERROR_20044", ...).
// Generic ALL_CAPS filtering still drowned the table in startup noise, so this is now a strict
// allow-list: only the engine's own gameplay action / tuning names are recorded at all.
const char* const kGameplayKeys[] = {
    "SHOT", "PASS", "DRIBBLE_TRAP", "DRIBBLE_KNOCK_ON", "DRIBBLETURN", "DRIBBLE",
    "ARENADRIBBLE", "SLIDE_TACKLE", "SLIDETACKLE", "SLIDING_TACKLE", "STAND_TACKLE",
    "STANDTACKLE", "HARD_TACKLE", "TACKLE", "MARK", "FREEMOVE", "INGAMEAI", "CPUAI",
    "FAKESHOT", "FAKE_SHOT", "SKILLMOVE", "INTERCEPT",
    "BALL_CONTROL_SPEED", "BALL_CONTROL_SPEED_DRIBBLER", "BALL_CONTROL_POSSESSION_HOLDER",
    "DRIBBLE_EVAL_BEAT_PLAYER", "DRIBBLE_PROGRESS_BEAT_PLAYER", "DRIBBLE_PRECISION",
    "DEFENDING_STAND_TACKLE_MASTER", "DEFENDING_SLIDE_TACKLE_MASTER",
    "DEFENDING_HARD_TACKLE_MASTER", "ALLOW_TACKLE_FROM_BEHIND_WHEN_AGGRESSIVE",
};

uint64_t image_relative(uint64_t ret) {
#if defined(__APPLE__)
    return ret ? ret - (uint64_t)(_dyld_get_image_vmaddr_slide(0) + 0x100000000ULL) : 0;
#else
    return ret;
#endif
}

bool is_relevant(const char* key) {
    for (const char* k : kGameplayKeys) {
        if (strcmp(k, key) == 0) return true;
    }
    return false;
}
Entry g_table[kMaxEntries];
size_t g_entries = 0;
uint64_t g_calls = 0;
uint64_t g_skipped = 0;
std::mutex g_mtx;

#if defined(__APPLE__)
bool read_cstr(uint64_t addr, char* out, size_t cap) {
    if (!addr || cap < 2) return false;
    vm_size_t got = 0;
    if (vm_read_overwrite(mach_task_self(), (vm_address_t)addr, (vm_size_t)cap,
                          (vm_address_t)out, &got) != KERN_SUCCESS || got < 2) {
        return false;
    }
    out[cap - 1] = '\0';
    size_t n = strnlen(out, cap);
    if (n == 0 || n >= cap - 1) return false;
    for (size_t i = 0; i < n; ++i) {
        const unsigned char c = (unsigned char)out[i];
        if (c < 0x20 || c > 0x7e) return false;
    }
    return true;
}

// libc++ std::string: short strings keep their bytes inline (size byte in the top byte of the
// capacity word, MSB set), long ones point elsewhere.
bool read_libcpp_string(uint64_t obj, char* out, size_t cap) {
    if (!obj) return false;
    uint8_t raw[24];
    vm_size_t got = 0;
    if (vm_read_overwrite(mach_task_self(), (vm_address_t)obj, sizeof(raw), (vm_address_t)raw,
                          &got) != KERN_SUCCESS || got < 24) {
        return false;
    }
    uint64_t size_word;
    memcpy(&size_word, raw + 8, 8);
    if (size_word & (1ull << 63)) {           // short (SSO)
        const size_t n = raw[0] & 0x7f;
        if (n == 0 || n >= cap) return false;
        memcpy(out, raw + 1, n);
        out[n] = '\0';
        return true;
    }
    uint64_t ptr;
    memcpy(&ptr, raw, 8);
    return read_cstr(ptr, out, cap);
}

#else
bool read_cstr(uint64_t, char*, size_t) { return false; }
bool read_libcpp_string(uint64_t, char*, size_t) { return false; }
#endif

// The replacement. Runs on whatever thread the engine is on, so it must be cheap, reentrancy
// safe, and must never call anything that could allocate its way back into itself.
int cmp_hook(const void* a, const void* b) {
    const uint64_t ret = (uint64_t)__builtin_return_address(0);
    // Most call sites go through a tiny wrapper (0x32b46e4: stp/bl strcmp/cset/ret), so RA(0)
    // is usually the wrapper itself. RA(1) is the code that actually decided "this is a shot".
    const uint64_t ret1 = (uint64_t)__builtin_return_address(1);
    ++g_calls;

    if (g_calls <= 40000000) {   // the engine does hundreds of millions of these per session
        char key[48] = {0};
        if (read_cstr((uint64_t)b, key, sizeof(key)) && key[0] && is_relevant(key)) {
            char recv[48] = {0};
            if (!read_cstr((uint64_t)a, recv, sizeof(recv))) {
                read_libcpp_string((uint64_t)a, recv, sizeof(recv));
            }
            g_mtx.lock();
            bool seen = false;
            for (size_t i = 0; i < g_entries; ++i) {
                if (g_table[i].ret == ret && g_table[i].ret1 == ret1 && strcmp(g_table[i].key, key) == 0 &&
                    strcmp(g_table[i].recv, recv) == 0) {
                    ++g_table[i].count;
                    seen = true;
                    break;
                }
            }
            if (!seen && g_entries < kMaxEntries) {
                g_table[g_entries].ret = ret;
                g_table[g_entries].ret1 = ret1;
                strncpy(g_table[g_entries].key, key, sizeof(g_table[0].key) - 1);
                g_table[g_entries].key[sizeof(g_table[0].key) - 1] = '\0';
                strncpy(g_table[g_entries].recv, recv, sizeof(g_table[0].recv) - 1);
                g_table[g_entries].recv[sizeof(g_table[0].recv) - 1] = '\0';
                g_table[g_entries].count = 1;
                // Surface the first sightings immediately — waiting for a button press loses
                // anything that only happens during a match.
                if (g_entries < 100) {
                    kipas_log("hit: %-22s == %-20s from 0x%llx via 0x%llx",
                              recv[0] ? recv : "?", key,
                              (unsigned long long)image_relative(ret),
                              (unsigned long long)image_relative(ret1));
                }
                ++g_entries;
            } else if (!seen) {
                ++g_skipped;
            }
            g_mtx.unlock();
        }

    }

    return g_orig ? g_orig(a, b) : 0;
}

}  // namespace

extern "C" void kipas_hook_install(void) {
#if !defined(__APPLE__)
    kipas_log("hook: host build — nothing to rebind");
#else
    if (!g_image_base) {
        g_image_base = (uint64_t)_dyld_get_image_vmaddr_slide(0) + 0x100000000ULL;
    }
    uint64_t slot = 0;
    // The slot lives in __DATA_CONST of the main image; slide it the same way.
    slot = kCmpSlotVma + (_dyld_get_image_vmaddr_slide(0));
    g_slot_addr = slot;

    void** got = reinterpret_cast<void**>(slot);
    void* current = nullptr;
    memcpy(&current, got, sizeof(current));

    if (reinterpret_cast<void*>(&cmp_hook) == current) return;   // already ours

    if (!g_orig && current) {
        g_orig = reinterpret_cast<cmp_fn>(current);
    }

    // __DATA_CONST is mapped read-only after fixups; make the page writable (copy-on-write).
    const uint64_t page = slot & ~0xFFFULL;
    kern_return_t kr = vm_protect(mach_task_self(), (vm_address_t)page, 0x2000, false,
                                  VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    if (kr != KERN_SUCCESS) {
        kipas_log("hook: vm_protect failed (kr=%d) at 0x%llx", (int)kr, (unsigned long long)page);
        return;
    }

    void* ours = reinterpret_cast<void*>(&cmp_hook);
    memcpy(got, &ours, sizeof(ours));

    if (!g_logged_orig) {
        g_logged_orig = true;
        kipas_log("hook: GOT slot 0x%llx was 0x%llx -> cmp_hook", (unsigned long long)slot,
                  (unsigned long long)(uint64_t)current);
        kipas_log("hook: island 0x%llx, image base 0x%llx",
                  (unsigned long long)(kCmpIslandVma + _dyld_get_image_vmaddr_slide(0)),
                  (unsigned long long)g_image_base);
    }
#endif
}

extern "C" size_t kipas_hook_distinct(void) {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_entries;
}

extern "C" void kipas_hook_dump(void) {
    std::lock_guard<std::mutex> lk(g_mtx);
    kipas_log("hook: calls=%llu  distinct=%zu  overflowed=%llu",
              (unsigned long long)g_calls, g_entries, (unsigned long long)g_skipped);
    for (size_t i = 0; i < g_entries; ++i) {
        const uint64_t vma = image_relative(g_table[i].ret);
        kipas_log("hook:   %-22s == %-18s from 0x%llx via 0x%llx  x%u",
                  g_table[i].recv[0] ? g_table[i].recv : "?", g_table[i].key,
                  (unsigned long long)vma, (unsigned long long)image_relative(g_table[i].ret1),
                  g_table[i].count);
    }
}
