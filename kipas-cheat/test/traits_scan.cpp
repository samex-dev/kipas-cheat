// language: C++17, file: traits_scan.cpp, host test (not shipped in the dylib)
//
// WHY THIS EXISTS. traits.cpp carries `#if defined(__APPLE__)` around everything real, so a
// plain host compile of the file checks the trivial fallback path and none of the scanner.
// Three device builds died of exactly that:
//   v17 main-thread scan        -> watchdog kill
//   v22 vm_region_64()          -> reported the top-level arena, never saw the heap: "found 0"
//   v23 required VM_PROT_WRITE  -> log 10's blocks live in READ-ONLY pages, found 0 again
// Each of those compiled cleanly. This test runs the real Apple branch against a fabricated
// address space that contains both shapes, so the next one costs a test run instead of an
// install.
//
// Build/run: scripts/verify.sh section [13].
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "traits.hpp"

// ---- the fabricated process -------------------------------------------------------------
static const uint64_t kImg = 0x100000000ull;    // slide 0 => image_base() == kImg
static const uint64_t kImgSz = 128ull << 20;    // the real image is 110 MB; names sit at ~91 MB
static const uint64_t kRw = 0x200000000ull;     // writable heap
static const uint64_t kRwSz = 1ull << 20;
static const uint64_t kRo = 0x300000000ull;     // file-backed read-only arena (log 10's shape)
static const uint64_t kRoSz = 1ull << 20;

static std::vector<uint8_t> g_img, g_rw, g_ro;

struct FakeRegion {
    uint64_t start, size;
    uint32_t prot;
};
// Ascending, as the kernel enumerates them. Only kRw accepts writes.
static FakeRegion g_regions[] = {
    {kImg, kImgSz, 0x5 /* R|X */},
    {kRw, kRwSz, 0x3 /* R|W */},
    {kRo, kRoSz, 0x1 /* R only */},
};

// ---- trait name offsets, from the binary (must match traits.cpp) -----------------------
static const uint64_t OFF_FANCY_FEET = 0x572ee3d;
static const uint64_t OFF_SPEED_DRIBBLER = 0x572ed88;
static const uint64_t OFF_HARD_TACKLE = 0x5715749;
static const uint64_t OFF_PHYS_ACCEL = 0x56f090e;
static const uint64_t OFF_STAND_TACKLE = 0x56f084a;
static const uint64_t OFF_TRICKSTER = 0x56f08d8;
static const uint64_t OFF_TIKI_TAKA = 0x56f07db;
static const uint64_t OFF_CLINICAL = 0x56f074e;

static std::vector<std::string> g_logs;
static uint64_t g_clock = 1000;

// ---- mach surface -----------------------------------------------------------------------
// The stubs are INCLUDED, not re-declared: including them turns a signature mismatch into a
// compile error here instead of an "undefined reference" (or silent divergence from iOS).
#include <dispatch/dispatch.h>
#include <mach-o/dyld.h>
#include <mach/mach.h>
#include <mach/vm_region.h>

#include "klog.hpp"     // kipas_log, extern "C"

namespace kipas {
uint64_t now_ms(void) { return g_clock; }
}  // namespace kipas

extern "C" void kipas_log(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    g_logs.push_back(buf);
}

static bool fake_read(uint64_t a, void* dst, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    if (a >= kImg && a + n <= kImg + kImgSz) {
        memcpy(d, g_img.data() + (a - kImg), n);
        return true;
    }
    if (a >= kRw && a + n <= kRw + kRwSz) {
        memcpy(d, g_rw.data() + (a - kRw), n);
        return true;
    }
    if (a >= kRo && a + n <= kRo + kRoSz) {
        memcpy(d, g_ro.data() + (a - kRo), n);
        return true;
    }
    return false;
}

// Only the writable arena accepts writes — that is the whole point of the third region.
static bool fake_write(uint64_t a, const void* src, size_t n) {
    if (a >= kRw && a + n <= kRw + kRwSz) {
        memcpy(g_rw.data() + (a - kRw), (const uint8_t*)src, n);
        return true;
    }
    return false;
}

task_t mach_task_self(void) { return 1; }

intptr_t _dyld_get_image_vmaddr_slide(uint32_t) { return 0; }
uint32_t _dyld_image_count(void) { return 1; }
const void* _dyld_get_image_header(uint32_t) { return g_img.data(); }

kern_return_t vm_read_overwrite(vm_map_t, vm_address_t address, vm_size_t size, vm_address_t data,
                                vm_size_t* outsize) {
    if (!fake_read(address, (void*)data, (size_t)size)) return KERN_FAILURE;
    if (outsize) *outsize = size;
    return KERN_SUCCESS;
}

kern_return_t vm_write(vm_map_t, vm_address_t address, vm_address_t data, vm_size_t size) {
    return fake_write(address, (const void*)data, (size_t)size) ? KERN_SUCCESS : KERN_FAILURE;
}

kern_return_t vm_region_recurse_64(vm_map_t, vm_address_t* address, vm_size_t* size,
                                   natural_t* depth, vm_region_recurse_info_t info,
                                   mach_msg_type_number_t* count) {
    (void)depth;
    (void)count;
    for (const FakeRegion& r : g_regions) {
        if (*address < r.start + r.size) {
            *address = r.start;         // the real call rounds down to the region start
            *size = r.size;
            info->protection = r.prot;
            return KERN_SUCCESS;
        }
    }
    return KERN_FAILURE;                // top of the address space
}

dispatch_queue_t dispatch_get_global_queue(long, unsigned long) { return (void*)1; }
void dispatch_async_f(dispatch_queue_t, void* ctx, dispatch_function_t work) {
    if (work) work(ctx);   // inline: makes the test deterministic
}

// ---- fabrication helpers ----------------------------------------------------------------
static void put_u64(uint64_t where, uint64_t v) {
    if (where >= kRo) memcpy(g_ro.data() + (where - kRo), &v, 8);
    else if (where >= kRw) memcpy(g_rw.data() + (where - kRw), &v, 8);
    else memcpy(g_img.data() + (where - kImg), &v, 8);
}
static void put_i32(uint64_t where, int32_t v) {
    if (where >= kRo) memcpy(g_ro.data() + (where - kRo), &v, 4);
    else if (where >= kRw) memcpy(g_rw.data() + (where - kRw), &v, 4);
    else memcpy(g_img.data() + (where - kImg), &v, 4);
}
static int32_t get_i32(uint64_t where) {
    int32_t v = -1;
    if (where >= kRo) memcpy(&v, g_ro.data() + (where - kRo), 4);
    else if (where >= kRw) memcpy(&v, g_rw.data() + (where - kRw), 4);
    return v;
}
static void put_str(uint64_t off, const char* s) { memcpy(g_img.data() + off, s, strlen(s) + 1); }

// A {name*, value*} entry, exactly the layout the game uses.
static void entry(uint64_t at, uint64_t name_runtime, uint64_t value_runtime) {
    put_u64(at, name_runtime);
    put_u64(at + 8, value_runtime);
}

static int g_fail = 0;
static void check(bool cond, const char* what) {
    printf(cond ? "  ok   %s\n" : "  FAIL %s\n", what);
    if (!cond) g_fail = 1;
}
static bool logged(const char* prefix) {
    for (const std::string& l : g_logs) {
        if (l.rfind(prefix, 0) == 0) return true;
    }
    return false;
}

// ---- the two blocks under test ----------------------------------------------------------
// block A: writable heap, the shape v20/v22 found (two aliases + two ranged names)
static const uint64_t kA = kRw + 0x1000;
static const uint64_t kA_vals = kRw + 0x1100;
// block B: read-only file-backed arena, the shape log 10 actually had
static const uint64_t kB = kRo + 0x2000;
static const uint64_t kB_vals = kRo + 0x2100;

static void build_world(void) {
    g_img.assign((size_t)kImgSz, 0);
    g_rw.assign((size_t)kRwSz, 0);
    g_ro.assign((size_t)kRoSz, 0);

    put_str(OFF_FANCY_FEET, "FANCY_FEET");
    put_str(OFF_SPEED_DRIBBLER, "SPEED_DRIBBLER");
    put_str(OFF_HARD_TACKLE, "HARD_TACKLE");
    put_str(OFF_PHYS_ACCEL, "PHYSICAL_ACCELERATOR");
    put_str(OFF_STAND_TACKLE, "DEFENDING_STAND_TACKLE_MASTER");
    put_str(OFF_TRICKSTER, "BALL_CONTROL_TRICKSTER");
    put_str(OFF_TIKI_TAKA, "PASSING_TIKI_TAKA");
    put_str(OFF_CLINICAL, "FINISHING_CLINICAL_FINISHER");

    entry(kA + 0x00, kImg + OFF_FANCY_FEET, kA_vals + 0x18);
    entry(kA + 0x10, kImg + OFF_SPEED_DRIBBLER, kA_vals + 0x10);
    entry(kA + 0x20, kImg + OFF_PHYS_ACCEL, kA_vals + 0x08);
    entry(kA + 0x30, kImg + OFF_STAND_TACKLE, kA_vals + 0x00);
    put_i32(kA_vals + 0x18, 4);
    put_i32(kA_vals + 0x10, 4);
    put_i32(kA_vals + 0x08, 4);
    put_i32(kA_vals + 0x00, 4);

    entry(kB + 0x00, kImg + OFF_TIKI_TAKA, kB_vals + 0x18);
    entry(kB + 0x10, kImg + OFF_CLINICAL, kB_vals + 0x10);
    entry(kB + 0x20, kImg + OFF_TRICKSTER, kB_vals + 0x08);
    entry(kB + 0x30, kImg + OFF_HARD_TACKLE, kB_vals + 0x00);
    put_i32(kB_vals + 0x18, 2);
    put_i32(kB_vals + 0x10, 2);
    put_i32(kB_vals + 0x08, 2);
    put_i32(kB_vals + 0x00, 2);

    // decoy 1: a 2-entry run — a coincidence, not an array
    entry(kRw + 0x4000, kImg + OFF_TRICKSTER, kA_vals + 0x18);
    entry(kRw + 0x4010, kImg + OFF_PHYS_ACCEL, kA_vals + 0x10);

    // decoy 2: a 3-entry run whose values are pointers, not levels
    entry(kRw + 0x5000, kImg + OFF_TRICKSTER, kRw + 0x9000);
    entry(kRw + 0x5010, kImg + OFF_PHYS_ACCEL, kRw + 0x9008);
    entry(kRw + 0x5020, kImg + OFF_STAND_TACKLE, kRw + 0x9010);
    put_i32(kRw + 0x9000, 0x12345678);
    put_i32(kRw + 0x9008, 0x12345678);
    put_i32(kRw + 0x9010, 0x12345678);
}

int main(void) {
    build_world();
    kipas_traits_reset();

    // 1. one apply must scan AND write (on device the scan is async and reports -1 first)
    const int first = kipas_traits_apply(9);
    check(kipas_traits_arrays() == 2, "both blocks found, incl. the READ-ONLY one v23 skipped");
    check(kipas_traits_count() == 8, "8 entries cached");
    check(first == 4, "writable block written (4); read-only block refused, not counted");
    check(get_i32(kA_vals + 0x18) == 9 && get_i32(kA_vals + 0x00) == 9, "levels landed in memory");
    check(get_i32(kB_vals + 0x08) == 2, "read-only block left untouched (write refused cleanly)");
    check(logged("traits: sweep ") && logged("traits: array 0 "), "sweep and arrays logged");
    check(kipas_traits_scanned_mb() >= 2, "MB counter counts 64 KB chunks (v23 always said 0)");
    check(logged("traits: 4 entries REFUSED"), "refusals reported, not silently dropped");

    // 2. idempotence on the writable copy
    check(kipas_traits_apply(9) == 0, "second apply writes nothing (levels already 9)");

    // 3. cached path writes a new level without needing a scan
    check(kipas_traits_apply(2) == 4, "level change writes through the cache");
    check(get_i32(kA_vals + 0x10) == 2, "second entry updated");

    // 4. the level is clamped into 0..9 — never a pointer-sized value
    check(kipas_traits_apply(77) == 4 && get_i32(kA_vals + 0x08) == 9, "level clamped to 9");
    check(kipas_traits_apply(-3) == 4 && get_i32(kA_vals + 0x08) == 0, "level clamped to 0");

    // 5. a slot that stops looking like a level is dropped, not written
    put_i32(kA_vals + 0x00, 0x7fff0001);   // the game replaced the level with a pointer
    const int part = kipas_traits_apply(5);
    check(part == 3, "unreadable slot skipped, other 3 written");
    check(kipas_traits_count() == 7, "that array shrank to 3, the other kept 4");
    check(get_i32(kA_vals + 0x00) == (int32_t)0x7fff0001, "the pointer-shaped value untouched");

    // 6. the game overwriting us is detected
    put_i32(kA_vals + 0x18, 4);
    check(kipas_traits_apply(5) >= 1, "re-writing a value the game reset is reported");
    check(kipas_traits_contest() >= 1, "contest counter moves");

    // 7. reset must drop the cache and re-scan. Step 5 left a pointer-shaped value in A's
    // fourth slot on purpose; restore it, or "4 written" is unreachable for an unrelated reason.
    put_i32(kA_vals + 0x00, 5);
    kipas_traits_reset();
    check(kipas_traits_count() == 0, "reset clears the cache");
    check(kipas_traits_apply(6) == 4, "after reset the scanner finds and writes all 4 again");

    printf("%s\n", g_fail ? "TRAITS SCAN TEST FAILED" : "traits scan test ok");
    return g_fail;
}
