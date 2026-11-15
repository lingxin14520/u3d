// probe45.cpp — enumerate every root in the current hierarchy (now 700 nodes)
// and print subtree size + world bounding box to spot a humanoid (~1.8m tall).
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
    for (auto& seg : anon_rw_segs) {
        const size_t sz = seg.end - seg.begin;
        for (uintptr_t o = 0; o < sz; o += buf.size()) {
            size_t want = std::min<size_t>(buf.size(), sz - o);
            if (!d.read(seg.begin + o, buf.data(), want)) {
                for (uintptr_t s2 = 0; s2 < want; s2 += 0x1000) {
                    size_t w2 = std::min<size_t>(0x1000, want - s2);
                    uint8_t* dst = buf.data() + s2;
                    if (!d.read(seg.begin + o + s2, dst, w2) &&
                        !d.read_raw(seg.begin + o + s2, dst, w2)) continue;
                    for (size_t i = 0; i + 4 <= w2; i += 4) {
                        uint32_t v; std::memcpy(&v, dst + i, 4);
                        if (v != target) continue;
                        uintptr_t k = seg.begin + o + s2 + i - 0x08;
                        uint32_t ns = rd32(d, k + 0x0C);
                        uint32_t parent = rd32(d, k + 0x2C);
                        uint32_t pname = parent ? rd32(d, parent + 0x08) : 0;
                        uint32_t statics = rd32(d, k + 0x5C);
                        if (ns != 0 && ns != static_cast<uint32_t>(meta_base + 0x1D1DD)) continue;
                        if (pname != static_cast<uint32_t>(meta_base + 0x4826B)) continue;
                        if (!statics) continue;
                        return k;
                    }
                }
                continue;
            }
            for (size_t i = 0; i + 4 <= want; i += 4) {
                uint32_t v; std::memcpy(&v, buf.data() + i, 4);
                if (v != target) continue;
                uintptr_t k = seg.begin + o + i - 0x08;
                uint32_t ns = rd32(d, k + 0x0C);
                uint32_t parent = rd32(d, k + 0x2C);
                uint32_t pname = parent ? rd32(d, parent + 0x08) : 0;
                uint32_t statics = rd32(d, k + 0x5C);
                if (ns != 0 && ns != static_cast<uint32_t>(meta_base + 0x1D1DD)) continue;
                if (pname != static_cast<uint32_t>(meta_base + 0x4826B)) continue;
                if (!statics) continue;
                return k;
            }
        }
    }
    return 0;
}

static void rot_q(const float q[4], const float v[3], float out[3]) {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float tx = 2.0f * (y * v[2] - z * v[1]);
    const float ty = 2.0f * (z * v[0] - x * v[2]);
    const float tz = 2.0f * (x * v[1] - y * v[0]);
    out[0] = v[0] + w * tx + (y * tz - z * ty);
    out[1] = v[1] + w * ty + (z * tx - x * tz);
    out[2] = v[2] + w * tz + (x * ty - y * tx);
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
    uint32_t men_statics = rd32(d, men_class + 0x5C);
    uint32_t local_men = rd32(d, men_statics + 0x00);
    const uint32_t te_m = rd32(d, local_men + 0xD0);
    const uint32_t te_n = te_m ? rd32(d, te_m + 0x08) : 0;
    const uint32_t hy = te_n ? rd32(d, te_n + 0x20) : 0;
    const int32_t ncount = hy ? rd32(d, hy + 0x0C) : 0;
    const uint32_t entries = hy ? rd32(d, hy + 0x10) : 0;
    const uint32_t parents = hy ? rd32(d, hy + 0x14) : 0;
    std::printf("hierarchy=0x%08X nodes=%d entries=0x%08X parents=0x%08X\n",
                hy, ncount, entries, parents);
    if (!hy || ncount <= 0) return 4;

    std::vector<int32_t> par(ncount);
    d.read_raw(parents, par.data(), par.size() * 4);

    std::vector<std::vector<int32_t>> children(ncount);
    std::vector<int32_t> roots;
    for (int32_t i = 0; i < ncount; ++i) {
        if (par[i] < 0 || par[i] >= ncount) { roots.push_back(i); continue; }
        if (par[i] != i) children[par[i]].push_back(i);
    }
    std::printf("roots=%zu\n", roots.size());

    auto world = [&](int32_t index, float out[3]) {
        out[0] = out[1] = out[2] = 0.0f;
        for (int depth = 0; depth < 200; ++depth) {
            if (index < 0 || index >= ncount) return false;
            float trs[12];
            if (!d.read_raw(entries + uintptr_t(index) * 0x30, trs, sizeof(trs))) return false;
            const float norm = trs[4]*trs[4]+trs[5]*trs[5]+trs[6]*trs[6]+trs[7]*trs[7];
            if (!(norm > 0.5f && norm < 1.5f)) return false;
            const float sv[3] = {out[0]*trs[8], out[1]*trs[9], out[2]*trs[10]};
            float rot[3];
            rot_q(trs + 4, sv, rot);
            out[0] = trs[0]+rot[0]; out[1] = trs[1]+rot[1]; out[2] = trs[2]+rot[2];
            index = par[index];
            if (index == -1) return true;
        }
        return false;
    };

    // report the largest subtrees first
    struct RootInfo { int32_t root; size_t size; int resolved; float ext[3]; float org[3]; };
    std::vector<RootInfo> infos;
    for (int32_t root : roots) {
        std::vector<int32_t> order;
        std::vector<bool> seen(ncount, false);
        std::vector<int32_t> stack{root};
        seen[root] = true;
        while (!stack.empty()) {
            const int32_t node = stack.back(); stack.pop_back();
            order.push_back(node);
            for (int32_t c : children[node])
                if (!seen[c]) { seen[c] = true; stack.push_back(c); }
        }
        float mn[3] = {1e9f,1e9f,1e9f}, mx[3] = {-1e9f,-1e9f,-1e9f};
        int ok = 0;
        for (int32_t node : order) {
            float w[3];
            if (!world(node, w)) continue;
            ++ok;
            for (int k = 0; k < 3; ++k) { mn[k] = std::min(mn[k], w[k]); mx[k] = std::max(mx[k], w[k]); }
        }
        RootInfo ri{root, order.size(), ok,
                    {mx[0]-mn[0], mx[1]-mn[1], mx[2]-mn[2]}, {mn[0], mn[1], mn[2]}};
        if (ok > 0) infos.push_back(ri);
    }
    std::sort(infos.begin(), infos.end(),
              [](const RootInfo& a, const RootInfo& b) { return a.size > b.size; });
    std::printf("\n%-6s %-8s %-9s %-26s %s\n", "root", "subtree", "resolved", "extents(x,y,z)", "origin");
    for (size_t i = 0; i < std::min<size_t>(infos.size(), 20); ++i) {
        auto& r = infos[i];
        std::printf("%-6d %-8zu %-9d (%6.2f,%6.2f,%6.2f)   (%.2f,%.2f,%.2f)\n",
                    r.root, r.size, r.resolved, r.ext[0], r.ext[1], r.ext[2],
                    r.org[0], r.org[1], r.org[2]);
    }
    return 0;
}
