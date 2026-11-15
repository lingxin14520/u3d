// probe57.cpp — recursive world-space accumulation using the CORRECT entry read
// (trsBase + 0x30*index, position at +0x00), for named bones.
#include "enkernel_kernel.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cinttypes>
#include <cmath>
#include <string>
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

struct Trs { float p[3]; float q[4]; float s[3]; };

static bool read_entry(enkernel::c_driver& d, uint32_t native, Trs& out) {
    const uint32_t hy = rd32(d, native + 0x20);
    int32_t idx = -1;
    d.read(native + 0x24, &idx, 4);
    if (!hy || idx < 0) return false;
    const uint32_t base = rd32(d, hy + 0x10);
    if (!base) return false;
    uint8_t ent[0x30];
    if (!d.read(base + uintptr_t(idx) * 0x30, ent, sizeof(ent))) return false;
    std::memcpy(out.p, ent + 0x00, 12);
    std::memcpy(out.q, ent + 0x10, 16);
    std::memcpy(out.s, ent + 0x20, 12);
    return true;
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

    struct Node { uint32_t native; int depth; int parent; float world[3];
              float rot[4]; float scl[3]; float cum[3]; };   // cum = accumulated scale
    std::vector<Node> nodes;
    struct QItem { uint32_t native; int depth; int parent; };
    std::vector<QItem> queue{{te_n, 0, -1}};
    std::vector<uint32_t> visited;

    while (!queue.empty() && nodes.size() < 400) {
        QItem cur = queue.back();
        queue.pop_back();
        if (cur.depth > 14) continue;
        bool dup = false;
        for (auto v : visited) if (v == cur.native) { dup = true; break; }
        if (dup) continue;
        visited.push_back(cur.native);

        Trs t{};
        if (!read_entry(d, cur.native, t)) continue;

        // compose world = parent.world + rotate(parent.rot, local * parent.scale)
        float w[3] = {t.p[0], t.p[1], t.p[2]};
        float cum[3] = {t.s[0], t.s[1], t.s[2]};
        if (cur.parent >= 0 && cur.parent < static_cast<int>(nodes.size())) {
            const Node& pn = nodes[cur.parent];
            // local offset is scaled by the parent's ACCUMULATED scale
            float sv[3] = {w[0] * pn.cum[0], w[1] * pn.cum[1], w[2] * pn.cum[2]};
            cum[0] = pn.cum[0] * t.s[0];
            cum[1] = pn.cum[1] * t.s[1];
            cum[2] = pn.cum[2] * t.s[2];
            // rotate by parent's quaternion
            const float x = pn.rot[0], y = pn.rot[1], z = pn.rot[2], qw = pn.rot[3];
            const float tx = 2.0f * (y * sv[2] - z * sv[1]);
            const float ty = 2.0f * (z * sv[0] - x * sv[2]);
            const float tz = 2.0f * (x * sv[1] - y * sv[0]);
            w[0] = pn.world[0] + sv[0] + qw * tx + (y * tz - z * ty);
            w[1] = pn.world[1] + sv[1] + qw * ty + (z * tx - x * tz);
            w[2] = pn.world[2] + sv[2] + qw * tz + (x * ty - y * tx);
        }

        const int idx = static_cast<int>(nodes.size());
        Node n{};
        n.native = cur.native;
        n.depth = cur.depth;
        n.parent = cur.parent;
        std::memcpy(n.world, w, sizeof(w));
        std::memcpy(n.rot, t.q, sizeof(t.q));
        std::memcpy(n.scl, t.s, sizeof(t.s));
        std::memcpy(n.cum, cum, sizeof(cum));
        nodes.push_back(n);

        const uint32_t go = rd32(d, cur.native + 0x1C);
        const uint32_t nptr = go ? rd32(d, go + 0x48) : 0;
        const std::string nm = read_cstr(d, nptr, 63);
        if (nm.rfind("M-bone", 0) == 0 || nm == "斯沃特GR(Clone)" || nm == "fpsmen") {
            std::printf("%-22.22s d=%d idx=%2d world=(%7.2f,%7.2f,%7.2f) cum=(%.2f)\n",
                        nm.c_str(), cur.depth, idx, w[0], w[1], w[2], cum[0]);
        }

        const uint32_t chd = rd32(d, cur.native + 0x50);
        const uint32_t chc = rd32(d, cur.native + 0x58);
        if (chd && chc > 0 && chc < 64) {
            for (uint32_t i = 0; i < chc; ++i) {
                const uint32_t ch = rd32(d, chd + i * 4);
                if (ch < 0x10000 || ch == 0xABABABAB) continue;
                queue.push_back({ch, cur.depth + 1, idx});
            }
        }
    }

    // bbox over M-bone nodes only
    float mn[3] = {1e9f,1e9f,1e9f}, mx[3] = {-1e9f,-1e9f,-1e9f};
    int cnt = 0;
    for (auto& n : nodes) {
        const uint32_t go = rd32(d, n.native + 0x1C);
        const uint32_t np = go ? rd32(d, go + 0x48) : 0;
        const std::string nm = read_cstr(d, np, 63);
        if (nm.rfind("M-bone", 0) != 0) continue;
        ++cnt;
        for (int k = 0; k < 3; ++k) {
            mn[k] = std::min(mn[k], n.world[k]);
            mx[k] = std::max(mx[k], n.world[k]);
        }
    }
    std::printf("\nnodes=%zu  M-bone bones=%d\n", nodes.size(), cnt);
    if (cnt)
        std::printf("bone bbox extents=(%.3f, %.3f, %.3f) origin=(%.2f,%.2f,%.2f)\n",
                    mx[0]-mn[0], mx[1]-mn[1], mx[2]-mn[2], mn[0], mn[1], mn[2]);
    return 0;
}
