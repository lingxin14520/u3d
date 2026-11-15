// probe50.cpp — dump raw bytes of Transform.m_Children and GameObject.m_Component
// arrays to determine the element layout (PPtr vs direct pointer, stride).
#include "enkernel_kernel.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cinttypes>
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
            if (!d.read(seg.begin + o, buf.data(), want)) continue;
            for (size_t i = 0; i + 4 <= want; i += 4) {
                uint32_t v; std::memcpy(&v, buf.data() + i, 4);
                if (v != target) continue;
                const uintptr_t k = try_hit(seg.begin + o + i);
                if (k) return k;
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
    if (!men_class) return 4;
    uint32_t men_statics = rd32(d, men_class + 0x5C);
    uint32_t local_men = rd32(d, men_statics + 0x00);
    const uint32_t te_m = rd32(d, local_men + 0xD0);
    const uint32_t te_n = te_m ? rd32(d, te_m + 0x08) : 0;
    std::printf("local=0x%08X teans_native=0x%08X\n", local_men, te_n);
    if (!te_n) return 5;

    const uint32_t ch_data = rd32(d, te_n + 0x50);
    const uint32_t ch_size = rd32(d, te_n + 0x54);
    const uint32_t ch_cap = rd32(d, te_n + 0x58);
    std::printf("m_Children: data=0x%08X size=%u cap=%u\n", ch_data, ch_size, ch_cap);
    if (!ch_data) return 6;

    std::printf("\nraw bytes 0xA9AE... (children data):\n");
    for (uint32_t r = 0; r < 0x80; r += 16) {
        uint8_t b[16];
        if (!d.read(ch_data + r, b, 16)) break;
        std::printf("  +0x%03X:", r);
        for (int c = 0; c < 16; ++c) std::printf(" %02X", b[c]);
        std::printf("  |");
        for (int c = 0; c < 16; c += 4) {
            uint32_t v;
            std::memcpy(&v, b + c, 4);
            std::printf(" %08X", v);
        }
        std::puts("");
    }

    // try stride 8 with PPtr: fileID(int) + pathID(int or SInt64)
    std::printf("\nstride-8 interpretation:\n");
    for (uint32_t i = 0; i < std::min<uint32_t>(ch_size, 8); ++i) {
        uint32_t a = rd32(d, ch_data + i * 8);
        uint32_t b = rd32(d, ch_data + i * 8 + 4);
        std::printf("  [%u] 0x%08X 0x%08X\n", i, a, b);
    }

    // try stride 4
    std::printf("\nstride-4 interpretation:\n");
    for (uint32_t i = 0; i < std::min<uint32_t>(ch_size, 12); ++i) {
        uint32_t a = rd32(d, ch_data + i * 4);
        std::printf("  [%u] 0x%08X\n", i, a);
    }

    // the transform's own local TRS (from earlier verified offsets)
    float pos[3] = {}, rot[4] = {}, scl[3] = {};
    d.read(te_n + 0x38, pos, 12);
    d.read(te_n + 0x28, rot, 16);
    d.read(te_n + 0x44, scl, 12);
    std::printf("\nteans local pos=(%.2f,%.2f,%.2f) rot=(%.3f,%.3f,%.3f,%.3f) scale=(%.2f,%.2f,%.2f)\n",
                pos[0], pos[1], pos[2], rot[0], rot[1], rot[2], rot[3],
                scl[0], scl[1], scl[2]);
    return 0;
}
