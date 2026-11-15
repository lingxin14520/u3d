// probe47.cpp — dump the three extra hierarchy arrays (+0x18/+0x1C/+0x20) to
// identify their type (name indices / flags / pointers).
#include "enkernel_kernel.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cinttypes>
#include <cmath>
#include <vector>
#include <string>
#include <algorithm>

struct Seg { uintptr_t begin, end; };
static std::vector<Seg> anon_rw_segs;
static uintptr_t meta_base = 0;
static uint32_t rd32(enkernel::c_driver& d, uintptr_t a) {
    uint32_t v = 0; d.read(a, v); return v;
}

static uintptr_t find_class(enkernel::c_driver& d, uint32_t off) {
    const uint32_t target = static_cast<uint32_t>(meta_base + off);
    std::vector<uint8_t> buf(0x10000);
    auto try_hit = [&](uintptr_t hit) -> uintptr_t {
        const uintptr_t k = hit - 0x08;
        uint32_t ns = rd32(d, k + 0x0C);
        if (ns != 0 && ns != static_cast<uint32_t>(meta_base + 0x1D1DD)) return 0;
        uint32_t parent = rd32(d, k + 0x2C);
        if (!parent) return 0;
        if (rd32(d, parent + 0x08) != static_cast<uint32_t>(meta_base + 0x4826B)) return 0;
        if (!rd32(d, k + 0x5C)) return 0;
        return k;
    };
    for (auto& seg : anon_rw_segs) {
        const size_t sz = seg.end - seg.begin;
        for (uintptr_t o = 0; o < sz; o += buf.size()) {
            const size_t want = std::min<size_t>(buf.size(), sz - o);
            if (d.read(seg.begin + o, buf.data(), want)) {
                for (size_t i = 0; i + 4 <= want; i += 4) {
                    uint32_t v; std::memcpy(&v, buf.data() + i, 4);
                    if (v != target) continue;
                    const uintptr_t k = try_hit(seg.begin + o + i);
                    if (k) return k;
                }
                continue;
            }
            for (uintptr_t s2 = 0; s2 < want; s2 += 0x1000) {
                const size_t w2 = std::min<size_t>(0x1000, want - s2);
                uint8_t* dst = buf.data() + s2;
                if (!d.read(seg.begin + o + s2, dst, w2) &&
                    !d.read_raw(seg.begin + o + s2, dst, w2)) continue;
                for (size_t i = 0; i + 4 <= w2; i += 4) {
                    uint32_t v; std::memcpy(&v, dst + i, 4);
                    if (v != target) continue;
                    const uintptr_t k = try_hit(seg.begin + o + s2 + i);
                    if (k) return k;
                }
            }
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    pid_t pid = std::strtol(argv[1], nullptr, 10);
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%d/maps", pid);
    FILE* f = std::fopen(path, "r");
    if (!f) return 2;
    char line[512];
    while (std::fgets(line, sizeof(line), f)) {
        uintptr_t b = 0, e = 0;
        char perms[8] = {};
        if (std::sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %4s", &b, &e, perms) != 3) continue;
        const char* name = nullptr;
        for (char* q = line; *q; ++q) if (*q == '/') name = q;
        if (name && std::strstr(name, "global-metadata.dat") && !meta_base) meta_base = b;
        else if (!name && perms[0] == 'r' && perms[1] == 'w' && e - b >= 0x4000) anon_rw_segs.push_back({b, e});
    }
    std::fclose(f);

    enkernel::c_driver d;
    if (!d.initialize(pid)) return 3;

    const uintptr_t men_class = find_class(d, 0x5C7B5);
    std::printf("men_class=0x%08" PRIxPTR "\n", men_class);
    if (!men_class) return 4;
    uint32_t men_statics = rd32(d, men_class + 0x5C);
    uint32_t local_men = rd32(d, men_statics + 0x00);
    const uint32_t te_m = rd32(d, local_men + 0xD0);
    const uint32_t te_n = te_m ? rd32(d, te_m + 0x08) : 0;
    const uint32_t hy = te_n ? rd32(d, te_n + 0x20) : 0;
    const uint32_t ncount = hy ? rd32(d, hy + 0x0C) : 0;
    const uint32_t entries = hy ? rd32(d, hy + 0x10) : 0;
    std::printf("local=0x%08X hy=0x%08X nodes=%u entries=0x%08X\n",
                local_men, hy, ncount, entries);
    if (!hy) return 5;

    const uint32_t arrs[3] = {rd32(d, hy + 0x18), rd32(d, hy + 0x1C), rd32(d, hy + 0x20)};
    const char* names[3] = {"+0x18", "+0x1C", "+0x20"};
    for (int a = 0; a < 3; ++a) {
        std::printf("\narray %s = 0x%08X\n", names[a], arrs[a]);
        if (!arrs[a]) continue;
        std::printf("  first 24 u32:");
        for (uint32_t i = 0; i < 24; ++i) {
            const uint32_t v = rd32(d, arrs[a] + i * 4);
            std::printf(" %u", v);
        }
        std::puts("");
        // try interpreting as float
        std::printf("  as float: ");
        for (uint32_t i = 0; i < 8; ++i) {
            float fv = 0;
            d.read(arrs[a] + i * 4, &fv, 4);
            std::printf(" %.3f", fv);
        }
        std::puts("");
        // try interpreting each entry as metadata string index: metadata has a
        // string literal table; check if the value looks like a plausible index
        int small = 0, big = 0;
        for (uint32_t i = 0; i < std::min<uint32_t>(ncount, 200); ++i) {
            const uint32_t v = rd32(d, arrs[a] + i * 4);
            if (v < 100000) ++small; else ++big;
        }
        std::printf("  among first 200: small(<100000)=%d big=%d\n", small, big);
    }

    // if any array entry indexes into metadata string area, try resolving a few
    // metadata string index -> offset requires the string literal table; instead
    // print a hex dump of the array start for manual inspection
    for (int a = 0; a < 3; ++a) {
        std::printf("\nhex dump %s:\n", names[a]);
        const uint32_t base = arrs[a];
        uint8_t buf[64];
        if (!d.read(base, buf, sizeof(buf))) continue;
        for (int r = 0; r < 4; ++r) {
            std::printf("  +0x%02X:", r * 16);
            for (int c = 0; c < 16; ++c) std::printf(" %02X", buf[r * 16 + c]);
            std::puts("");
        }
    }
    return 0;
}
