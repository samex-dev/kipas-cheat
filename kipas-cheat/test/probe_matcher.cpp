// Host harness for the scanning logic in probe.cpp (the region walk is Apple-only, the
// matcher is not). Proves the key finder returns exact, null-terminated matches only.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include <cstddef>

struct Hit { uint64_t addr; };

static std::vector<Hit> find_key(const char* key, const uint8_t* data, size_t len, uint64_t base) {
    std::vector<Hit> hits;
    const size_t klen = strlen(key);
    if (len < klen + 1) return hits;
    const uint8_t* p = data;
    const uint8_t* end = data + len - klen;
    while (p <= end) {
        const uint8_t* m = static_cast<const uint8_t*>(memchr(p, key[0], static_cast<size_t>(end - p) + 1));
        if (!m) break;
        if (memcmp(m, key, klen) == 0 && m[klen] == '\0') hits.push_back({base + (uint64_t)(m - data)});
        p = m + 1;
    }
    return hits;
}

int main() {
    const char* key = "DRIBBLE_TRAP";
    // blob: junk, an exact key, a prefix-only match, the key without a terminator, then an exact one
    const char blob[] =
        "xxxxDRIBBLE_TRAP_PER_SERVER\0"
        "aaaaDRIBBLE_TRAP\0"          // exact -> hit
        "bbbbDRIBBLE_TRAPX\0"         // longer -> no hit
        "ccccDRIBBLE_TRA\0"           // shorter -> no hit
        "ddddDRIBBLE_TRAP\0";         // exact -> hit
    const uint8_t* data = (const uint8_t*)blob;
    auto hits = find_key(key, data, sizeof(blob) - 1, 0x100000000ull);
    printf("hits=%zu\n", hits.size());
    for (auto& h : hits) printf("  at 0x%llx -> %s\n", (unsigned long long)h.addr,
                                (const char*)(data + (h.addr - 0x100000000ull)));
    bool ok = hits.size() == 2;
    if (ok) {
        size_t first = (size_t)(hits[0].addr - 0x100000000ull);
        size_t second = (size_t)(hits[1].addr - 0x100000000ull);
        ok = memcmp(data + first, "DRIBBLE_TRAP", 12) == 0 && memcmp(data + second, "DRIBBLE_TRAP", 12) == 0;
    }
    printf(ok ? "PASS\n" : "FAIL\n");
    return ok ? 0 : 1;
}
