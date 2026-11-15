// probe59.cpp — print local rotation for every node on the chain from the root
// to M-bone Pelvis, and the accumulated world rotation, to find the layer that
// lays the skeleton down.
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

// q = a * b
static void qmul(const float a[4], const float b[4], float out[4]) {
    const float ax = a[0], ay = a[1], az = a[2], aw = a[3];
    const float bx = b[0], by = b[1], bz = b[2], bw = b[3];
    out[0] = aw * bx + ax * bw + ay * bz - az * by;
    out[1] = aw * by - ax * bz + ay * bw + az * bx;
    out[2] = aw * bz + ax * by - ay * bx + az * bw;
    out[3] = aw * bw - ax * bx - ay * by - az * bz;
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

    // DFS but keep the ancestor chain of each visited node
    struct Rec { uint32_t native; std::vector<int> chain; };  // chain = indices of ancestors
    struct NodeInfo { uint32_t native; float q[4]; char name[64]; float pos[3]; float scl; };
    std::vector<NodeInfo> infos;
    std::vector<Rec> stack{{{te_n, {}}}};
    std::vector<uint32_t> seen;

    while (!stack.empty() && infos.size() < 260) {
        Rec cur = stack.back();
        stack.pop_back();
        bool dup = false;
        for (auto v : seen) if (v == cur.native) { dup = true; break; }
        if (dup) continue;
        seen.push_back(cur.native);
        if (cur.chain.size() > 14) continue;

        Trs t{};
        if (!read_entry(d, cur.native, t)) continue;

        // accumulate world rotation along the chain
        float wq[4] = {0, 0, 0, 1};
        for (int ai : cur.chain) {
            float tmp[4];
            qmul(wq, infos[ai].q, tmp);
            std::memcpy(wq, tmp, sizeof(wq));
        }

        const uint32_t go = rd32(d, cur.native + 0x1C);
        const uint32_t np = go ? rd32(d, go + 0x48) : 0;
        const std::string nm = read_cstr(d, np, 63);

        NodeInfo ni{};
        ni.native = cur.native;
        std::memcpy(ni.q, t.q, sizeof(t.q));
        std::snprintf(ni.name, sizeof(ni.name), "%s", nm.c_str());
        std::memcpy(ni.pos, t.p, sizeof(t.p));
        ni.scl = t.s[0];
        const int selfIdx = static_cast<int>(infos.size());
        infos.push_back(ni);

        const bool interesting = nm.rfind("M-bone", 0) == 0 ||
                                 nm == "fpsmen" || nm.rfind("斯沃特", 0) == 0 ||
                                 nm == "smdimport" || nm == "Scene Root" ||
                                 nm == "zrw" || nm == "hzl" || nm == "czb";
        if (interesting) {
            std::printf("chain=%2zu %-20.20s localPos=(%6.3f,%6.3f,%6.3f) localQ=(%6.3f,%6.3f,%6.3f,%6.3f) scl=%.2f  worldQ=(%6.3f,%6.3f,%6.3f,%6.3f)\n",
                        cur.chain.size(), nm.c_str(), t.p[0], t.p[1], t.p[2],
                        t.q[0], t.q[1], t.q[2], t.q[3], t.s[0],
                        wq[0], wq[1], wq[2], wq[3]);
        }

        uint32_t chd = 0, chc = 0;
        d.read_raw(cur.native + 0x50, &chd, 4);
        d.read_raw(cur.native + 0x58, &chc, 4);
        if (chd && chc > 0 && chc < 64) {
            for (uint32_t i = 0; i < chc; ++i) {
                uint32_t ch = 0;
                if (!d.read_raw(chd + i * 4, &ch, 4)) continue;
                if (ch < 0x10000 || ch == 0xABABABAB) continue;
                Rec r{ch, cur.chain};
                r.chain.push_back(selfIdx);
                stack.push_back(r);
            }
        }
    }
    std::printf("\nvisited %zu\n", infos.size());
    return 0;
}
