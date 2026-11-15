// probe55.cpp — read GameObject names (+0x48) for every node in the Transform
// tree, and compare two localPosition read paths (with/without +0x1F0).
#include "enkernel_kernel.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cinttypes>
#include <cmath>
#include <vector>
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

static std::string read_cstr(enkernel::c_driver& d, uint32_t addr, int maxlen) {
    if (addr < 0x10000) return {};
    char buf[128] = {};
    if (!d.read(addr, buf, maxlen)) return {};
    buf[maxlen] = 0;
    return std::string(buf);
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
    if (!men_class) return 4;
    uint32_t men_statics = rd32(d, men_class + 0x5C);
    uint32_t local_men = rd32(d, men_statics + 0x00);
    const uint32_t te_m = rd32(d, local_men + 0xD0);
    const uint32_t te_n = te_m ? rd32(d, te_m + 0x08) : 0;
    std::printf("local=0x%08X teans_native=0x%08X\n", local_men, te_n);
    if (!te_n) return 5;

    // BFS the Transform tree, read GameObject name (+0x48) for each node
    struct Item { uint32_t native; int depth; };
    std::vector<Item> queue{{te_n, 0}};
    std::vector<uint32_t> visited;
    int shown = 0;

    std::printf("\n%-4s %-6s %-10s %-24s %-22s %s\n",
                "n", "depth", "native", "name", "localPos(+0x38)", "localFromHierarchy");
    while (!queue.empty() && shown < 60) {
        Item cur = queue.back();
        queue.pop_back();
        if (cur.depth > 10) continue;
        bool dup = false;
        for (auto v : visited) if (v == cur.native) { dup = true; break; }
        if (dup) continue;
        visited.push_back(cur.native);
        if (visited.size() > 300) break;

        // Component+0x1C -> GameObject ; GameObject+0x48 -> name
        const uint32_t go = rd32(d, cur.native + 0x1C);
        const uint32_t name_ptr = go ? rd32(d, go + 0x48) : 0;
        const std::string nm = read_cstr(d, name_ptr, 63);

        // path A: direct transform +0x38
        float lpA[3] = {};
        d.read(cur.native + 0x38, lpA, 12);

        // path B: hierarchy buffer (GPT: trsBase + 0x30*index, no 1F0)
        const uint32_t hy = rd32(d, cur.native + 0x20);
        int32_t idx = -1;
        d.read(cur.native + 0x24, &idx, 4);
        const uint32_t trsBase = hy ? rd32(d, hy + 0x10) : 0;
        float lpB[3] = {};
        bool bok = false;
        if (trsBase && idx >= 0) {
            bok = d.read(trsBase + uintptr_t(idx) * 0x30, lpB, 12);
        }
        // path C: with +0x1F0 (old assumption)
        float lpC[3] = {};
        if (trsBase && idx >= 0) d.read(trsBase + 0x1F0 + uintptr_t(idx) * 0x30, lpC, 12);

        std::printf("%-4zu d=%-4d 0x%08X %-24.24s (%7.2f,%7.2f,%7.2f)  ",
                    visited.size(), cur.depth, cur.native, nm.c_str(),
                    lpA[0], lpA[1], lpA[2]);
        if (bok)
            std::printf("(%.2f,%.2f,%.2f) idx=%d", lpB[0], lpB[1], lpB[2], idx);
        else
            std::printf("(read fail) idx=%d", idx);
        std::printf("  [old+1F0:(%.2f,%.2f,%.2f)]\n", lpC[0], lpC[1], lpC[2]);
        ++shown;

        const uint32_t ch_data = rd32(d, cur.native + 0x50);
        const uint32_t ch_cap = rd32(d, cur.native + 0x58);
        if (ch_data && ch_cap > 0 && ch_cap < 64) {
            for (uint32_t i = 0; i < ch_cap; ++i) {
                const uint32_t child = rd32(d, ch_data + i * 4);
                if (child < 0x10000 || child == 0xABABABAB) continue;
                queue.push_back({child, cur.depth + 1});
            }
        }
    }
    std::printf("\ntotal visited: %zu\n", visited.size());
    return 0;
}
