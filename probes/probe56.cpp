// probe56.cpp — dump the raw 0x30-byte hierarchy entry for named bones to
// locate the real localPosition offset inside the entry.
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
    const uint32_t te_n = rd32(d, rd32(d, local_men + 0xD0) + 0x08);
    if (!te_n) return 5;

    // expected offsets for a humanoid skeleton (meters)
    const char* want[] = {"M-bone", "M-bone Spine", "M-bone Spine1", "M-bone Neck",
                          "M-bone Head", "M-bone Pelvis", "M-bone R Thigh",
                          "M-bone R Calf", "M-bone R Foot",
                          "M-bone L Thigh", "M-bone L Calf", "M-bone L Foot",
                          "M-bone R UpperArm", "M-bone L UpperArm"};
    const int nwant = sizeof(want) / sizeof(want[0]);

    struct Item { uint32_t native; int depth; };
    std::vector<Item> queue{{te_n, 0}};
    std::vector<uint32_t> visited;

    while (!queue.empty()) {
        Item cur = queue.back();
        queue.pop_back();
        if (cur.depth > 12) continue;
        bool dup = false;
        for (auto v : visited) if (v == cur.native) { dup = true; break; }
        if (dup) continue;
        visited.push_back(cur.native);
        if (visited.size() > 400) break;

        const uint32_t go = rd32(d, cur.native + 0x1C);
        const uint32_t np = go ? rd32(d, go + 0x48) : 0;
        const std::string nm = read_cstr(d, np, 63);

        bool match = false;
        for (int i = 0; i < nwant; ++i) if (nm == want[i]) { match = true; break; }
        if (match) {
            const uint32_t hy = rd32(d, cur.native + 0x20);
            int32_t idx = -1;
            d.read(cur.native + 0x24, &idx, 4);
            const uint32_t trsBase = hy ? rd32(d, hy + 0x10) : 0;
            std::printf("\n=== %s  native=0x%08X idx=%d trsBase=0x%08X ===\n",
                        nm.c_str(), cur.native, idx, trsBase);
            if (trsBase && idx >= 0) {
                uint8_t ent[0x30];
                if (d.read(trsBase + uintptr_t(idx) * 0x30, ent, sizeof(ent))) {
                    for (int r = 0; r < 3; ++r) {
                        std::printf("   +0x%02X:", r * 16);
                        for (int c = 0; c < 16; c += 4) {
                            float fv;
                            std::memcpy(&fv, ent + r * 16 + c, 4);
                            std::printf(" %9.4f", fv);
                        }
                        std::puts("");
                    }
                }
            }
        }

        const uint32_t chd = rd32(d, cur.native + 0x50);
        const uint32_t chc = rd32(d, cur.native + 0x58);
        if (chd && chc > 0 && chc < 64) {
            for (uint32_t i = 0; i < chc; ++i) {
                const uint32_t ch = rd32(d, chd + i * 4);
                if (ch < 0x10000 || ch == 0xABABABAB) continue;
                queue.push_back({ch, cur.depth + 1});
            }
        }
    }
    std::printf("\nvisited %zu nodes\n", visited.size());
    return 0;
}
