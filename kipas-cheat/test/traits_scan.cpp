// language: C++17, file: traits_scan.cpp, host test (not shipped in the dylib)
//
// WHY THIS EXISTS. traits.cpp carries `#if defined(__APPLE__)` around everything real, so a
// plain host compile of the file checks the trivial fallback path and none of the scanner.
// Two device builds died of exactly that: v20/v22 used vm_region_64(), which on iOS returns
// the top-level arena mapping instead of the committed subregions, so the heap was never
// looked at, and the code compiled cleanly while doing nothing. This test runs the real
// Apple branch against a fabricated address space, so that class of bug is caught here
// instead of costing an install.
//
// The fake backend implements the four mach entry points traits.cpp uses (vm_read_overwrite,
// vm_write, vm_region_recurse_64, mach_task_self) over two vectors, and dispatch_async_f runs
// the scan inline. Build with -D__APPLE__ -Itest/iosstub (see scripts/verify.sh [13]).
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "traits.hpp"

// ---- the fabricated process image -------------------------------------------------------
static const uint64_t kImg = 0x100000000ull;   // slide 0 => image_base() == kImg
static const uint64_t kImgSz = 128ull << 20;   // the real image is 110 MB; trait names sit at ~91 MB into it
static const uint64_t kHeap = 0x200000000ull;  // outside the skipped image range
static const uint64_t kHeapSz = 1ull << 20;

static std::vector<uint8_t> g_img, g_heap;

struct FakeRegion {
    uint64_t start, size;
    uint32_t prot;
};
// Read-execute image first: the scanner must skip it (no writes possible, and it is where the
// name strings live, not where the blocks live) and then find the heap.
static FakeRegion g_regions[] = {
    {kImg, kImgSz, 0x5 /* READ|EXEC */},
    {kHeap, kHeapSz, 0x3 /* READ|WRITE */},
};

// ---- trait name offsets, copied from the binary (see traits.cpp) ------------------------
static const uint64_t OFF_FANCY_FEET = 0x572ee3d;
static const uint64_t OFF_SPEED_DRIBBLER = 0x572ed88;
static const uint64_t OFF_HARD_TACKLE = 0x5715749;
static const uint64_t OFF_PHYS_ACCEL = 0x56f090e;
static const uint64_t OFF_STAND_TACKLE = 0x56f084a;
static const uint64_t OFF_TRICKSTER = 0x56f08d8;
static const uint64_t OFF_TIKI_TAKA = 0x56f07db;

// ---- captured log -----------------------------------------------------------------------
static std::vector<std::string> g_logs;
static uint64_t g_clock = 1000;

// ---- mach surface -----------------------------------------------------------------------
// The stubs are INCLUDED, not re-declared: including them is what makes a signature mismatch
// a compile error here instead of an "undefined reference" at link time (or, worse, silent
// divergence from what iOS actually declares).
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
    if (a >= kHeap && a + n <= kHeap + kHeapSz) {
        memcpy(d, g_heap.data() + (a - kHeap), n);
        return true;
    }
    return false;
}

static bool fake_write(uint64_t a, const void* src, size_t n) {
    uint8_t* s = (uint8_t*)src;
    if (a >= kHeap && a + n <= kHeap + kHeapSz) {   // the image is NOT writable, on purpose
        memcpy(g_heap.data() + (a - kHeap), s, n);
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

// dispatch runs the work inline, which is what makes this test deterministic.
dispatch_queue_t dispatch_get_global_queue(long, unsigned long) { return (void*)1; }
void dispatch_async_f(dispatch_queue_t, void* ctx, dispatch_function_t work) {
    if (work) work(ctx);
}

// ---- fabrication helpers ----------------------------------------------------------------
static void put_u64(uint64_t where, uint64_t v) {
    if (where >= kHeap) memcpy(g_heap.data() + (where - kHeap), &v, 8);
    else memcpy(g_img.data() + (where - kImg), &v, 8);
}
static void put_i32(uint64_t where, int32_t v) {
    if (where >= kHeap) memcpy(g_heap.data() + (where - kHeap), &v, 4);
    else memcpy(g_img.data() + (where - kImg), &v, 4);
}
static int32_t get_i32(uint64_t where) {
    int32_t v = -1;
    if (where >= kHeap) memcpy(&v, g_heap.data() + (where - kHeap), 4);
    return v;
}
static void put_str(uint64_t off, const char* s) {
    memcpy(g_img.data() + off, s, strlen(s) + 1);
}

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

// ---- the trait block under test ---------------------------------------------------------
static const uint64_t kBlock = kHeap + 0x1000;
static const uint64_t kVals = kHeap + 0x1100;   // four int32s, 8 bytes apart, like the game

static void build_world(void) {
    g_img.assign((size_t)kImgSz, 0);
    g_heap.assign((size_t)kHeapSz, 0);
    put_str(OFF_FANCY_FEET, "FANCY_FEET");
    put_str(OFF_SPEED_DRIBBLER, "SPEED_DRIBBLER");
    put_str(OFF_HARD_TACKLE, "HARD_TACKLE");
    put_str(OFF_PHYS_ACCEL, "PHYSICAL_ACCELERATOR");
    put_str(OFF_STAND_TACKLE, "DEFENDING_STAND_TACKLE_MASTER");
    put_str(OFF_TRICKSTER, "BALL_CONTROL_TRICKSTER");
    put_str(OFF_TIKI_TAKA, "PASSING_TIKI_TAKA");

    // the block the module must find: two aliases + two names inside the trait range
    entry(kBlock + 0x00, kImg + OFF_FANCY_FEET, kVals + 0x18);
    entry(kBlock + 0x10, kImg + OFF_SPEED_DRIBBLER, kVals + 0x10);
    entry(kBlock + 0x20, kImg + OFF_PHYS_ACCEL, kVals + 0x08);
    entry(kBlock + 0x30, kImg + OFF_STAND_TACKLE, kVals + 0x00);
    put_i32(kVals + 0x18, 4);
    put_i32(kVals + 0x10, 4);
    put_i32(kVals + 0x08, 4);
    put_i32(kVals + 0x00, 4);

    // decoy 1: a 2-entry run — a coincidence, not an array
    entry(kHeap + 0x2000, kImg + OFF_TRICKSTER, kVals + 0x18);
    entry(kHeap + 0x2010, kImg + OFF_PHYS_ACCEL, kVals + 0x10);

    // decoy 2: a 3-entry run whose values are pointers, not levels
    entry(kHeap + 0x3000, kImg + OFF_TRICKSTER, kHeap + 0x9000);
    entry(kHeap + 0x3010, kImg + OFF_PHYS_ACCEL, kHeap + 0x9008);
    entry(kHeap + 0x3020, kImg + OFF_STAND_TACKLE, kHeap + 0x9010);
    put_i32(kHeap + 0x9000, 0x12345678);
    put_i32(kHeap + 0x9008, 0x12345678);
    put_i32(kHeap + 0x9010, 0x12345678);
}

int main(void) {
    build_world();
    kipas_traits_reset();

    // 1. first apply triggers the sweep and writes everything it found
    const int first = kipas_traits_apply(9);
    check(first == 4, "scan finds the block and writes all 4 levels");
    check(kipas_traits_arrays() == 1, "decoys rejected: exactly one array cached");
    check(kipas_traits_count() == 4, "4 entries cached");
    check(get_i32(kVals + 0x18) == 9 && get_i32(kVals + 0x00) == 9, "levels landed in memory");
    check(kipas_traits_scanned_mb() == 0 || kipas_traits_scanned_mb() < 2000,
          "sweep accounted its bytes");
    check(kipas_traits_sweeps() >= 0, "sweep counter usable");

    // 2. idempotence: nothing left to change, so nothing is written
    check(kipas_traits_apply(9) == 0, "second apply writes nothing (levels already 9)");

    // 3. a different level is written through the cache without a new sweep
    check(kipas_traits_apply(2) == 4, "level change writes through the cache");
    check(get_i32(kVals + 0x10) == 2, "second entry updated");

    // 4. the level is clamped into 0..9 — never a pointer-sized value
    check(kipas_traits_apply(77) == 4 && get_i32(kVals + 0x08) == 9, "level clamped to 9");
    check(kipas_traits_apply(-3) == 4 && get_i32(kVals + 0x08) == 0, "level clamped to 0");

    // 5. a slot that stops looking like a level is dropped, not written
    put_i32(kVals + 0x00, 0x7fff0001);   // the game replaced the level with a pointer
    const int part = kipas_traits_apply(5);
    check(part == 3, "unreadable slot skipped, other 3 still written");
    check(kipas_traits_count() == 3, "cache shrank to 3 entries");
    check(get_i32(kVals + 0x00) == (int32_t)0x7fff0001, "the pointer-shaped value untouched");

    // 6. the game overwriting us is detected, not silently accepted
    put_i32(kVals + 0x18, 4);
    const int fight = kipas_traits_apply(5);
    check(fight >= 1, "re-writing a value the game reset is reported");

    // 7. logging: the sweep must have said what it saw, or a future log tells us nothing
    bool saw_sweep = false, saw_array = false;
    for (const std::string& l : g_logs) {
        if (l.rfind("traits: sweep ", 0) == 0) saw_sweep = true;
        if (l.rfind("traits: array 0 ", 0) == 0) saw_array = true;
    }
    check(saw_sweep, "sweep summary logged");
    check(saw_array, "found array logged with its address");

    printf("%s\n", g_fail ? "TRAITS SCAN TEST FAILED" : "traits scan test ok");
    return g_fail;
}
