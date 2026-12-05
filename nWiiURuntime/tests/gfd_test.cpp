// GX2 GFD container reader: synthetic containers only.
#include "runtime/gfd.h"
#include "support/gfd_builder.h"
#include "support/rpx_builder.h"
#include "test_support.h"

namespace {
using namespace nwii::runtime;

int g_checks = 0;
void check(bool ok, const char* msg) {
    ++g_checks;
    test::require(ok, msg);
}

const std::vector<uint8_t> kProg8(8, 0xAB), kProg16(16, 0xCD);

void F1_vs_and_ps() {
    const auto c = gfd_fx::container({kProg16}, {{0x108, 0, 4, 1}}, {kProg8}, {{2, 2, 0x14000002}});
    const auto s = gfd::find_shaders(c);
    check(s.size() == 2, "F1 one VS and one PS");
    check(!s[0].pixel && s[0].words.size() == gfd::kVsPtrWord + 1 && s[0].words[0] == 0x108 && s[0].words[2] == 4,
          "F1 VS struct words big-endian decoded");
    check(s[0].program == kProg16 && s[0].words[gfd::kVsSizeWord] == 16 && s[0].words[gfd::kVsPtrWord] == 0,
          "F1 VS program bytes, size kept, pointer zeroed");
    check(s[1].pixel && s[1].words[2] == 0x14000002 && s[1].program == kProg8 &&
              s[1].words[gfd::kPsPtrWord] == 0 && s[1].size_word == gfd::kPsSizeWord,
          "F1 PS struct words and program");
}

void F2_embedded_and_two_containers() {
    auto a = gfd_fx::container({kProg8}, {{1}}, {}, {});
    const auto b = gfd_fx::container({}, {}, {kProg16}, {{7}});
    std::vector<uint8_t> file(0x120, 0x5A);  // unrelated bytes around the containers
    file.insert(file.end(), a.begin(), a.end());
    file.resize(file.size() + 0x44, 0);
    file.insert(file.end(), b.begin(), b.end());
    file.insert(file.end(), 0x30, 0x11);
    const auto s = gfd::find_shaders(file);
    check(s.size() == 2 && !s[0].pixel && s[1].pixel && s[1].program == kProg16,
          "F2 containers embedded in other bytes are found in file order");
}

void F3_damage_never_crashes() {
    const auto c = gfd_fx::container({kProg16}, {{1}}, {kProg8}, {{2}});
    for (size_t cut = 0; cut < c.size(); cut += 7) {
        const auto s = gfd::find_shaders(std::span<const uint8_t>(c.data(), cut));
        check(s.size() <= 2, "F3 truncated container yields at most the whole shaders");
    }
    auto bad = c;
    bad[0x20 + 20] = 0xFF;  // first block data size huge
    check(gfd::find_shaders(bad).empty(), "F3 oversized block size drops the container");
    auto noprog = gfd_fx::container({kProg16}, {{1}}, {}, {});
    noprog.resize(0x20 + 0x20 + 60 * 4);  // header block only, program block cut
    check(gfd::find_shaders(noprog).empty(), "F3 header without its program block is skipped");
    check(gfd::find_shaders({}).empty(), "F3 empty input");
}

void F4_program_size_larger_than_block() {
    auto c = gfd_fx::container({kProg8}, {{1}}, {}, {});
    // struct size word (index 52) claims 64 bytes, the program block holds 8
    const size_t at = 0x20 + 0x20 + 52 * 4;
    c[at + 3] = 64;
    check(gfd::find_shaders(c).empty(), "F4 a program size beyond its block is rejected");
}

// rpx_gfd: static GX2 shader structs in an RPX's data sections.
void R1_rpx_static_structs() {
    // data section at 0x10000000: programs at 0x100 and 0x200 (256-aligned), structs after them
    std::vector<uint8_t> data(0x400, 0);
    const std::vector<uint8_t> vprog(16, 0x5C), pprog(8, 0x6D);
    std::copy(vprog.begin(), vprog.end(), data.begin() + 0x100);
    std::copy(pprog.begin(), pprog.end(), data.begin() + 0x200);
    const auto vs = rpx_fx::struct_bytes(rpx_fx::vs_regs(1, 0), 52, 16, 0x10000100, 60);
    const auto ps = rpx_fx::struct_bytes({3, 4, 5, 6, 2}, 41, 8, 0x10000200, 50);
    // pixel struct in a second, raw, writable section
    std::vector<uint8_t> second(ps.begin(), ps.end());
    second.resize(0x100, 0);
    std::copy(vs.begin(), vs.end(), data.begin() + 0x300);
    const auto file = rpx_fx::build({{1, 3, 0x10000000, data, true}, {1, 3, 0x10001000, second, false},
                                     {8, 3, 0x10002000, std::vector<uint8_t>(0x80, 1), false},
                                     {1, 7, 0x02000000, std::vector<uint8_t>(64, 0xAA), false}});
    const auto regions = gfd::rpx_data_regions(file);
    check(regions.size() == 2 && regions[0].address == 0x10000000 && regions[0].bytes == data,
          "R1 zlib section inflated, NOBITS and executable sections skipped");
    // the pixel struct (second section) points at a program in the first: cross-section pointers are fine
    const auto shaders = gfd::find_struct_shaders(regions);
    size_t vs_n = 0, ps_n = 0;
    for (const auto& s : shaders) {
        if (!s.pixel && s.program == vprog && s.words[gfd::kVsSizeWord] == 16 && s.words[gfd::kVsPtrWord] == 0 &&
            s.words[0] == 2 && s.words[4] == 0xFFFFFF00u) ++vs_n;
        if (s.pixel && s.program == pprog && s.words[gfd::kPsSizeWord] == 8 && s.words[0] == 3) ++ps_n;
    }
    check(vs_n == 1 && ps_n == 1, "R1 one static VS and one static PS struct found with program bytes");
    check(shaders.size() == 2, "R1 a vertex struct does not also read as a pixel struct");
    {   // a vertex struct without GX2's unused-slot fill is not taken
        auto d = data;
        auto regs = rpx_fx::vs_regs(1, 0);
        regs[7] = 0;  // unused out id slot not all-ones
        const auto b = rpx_fx::struct_bytes(regs, 52, 16, 0x10000100, 60);
        std::copy(b.begin(), b.end(), d.begin() + 0x300);
        size_t n = 0;
        for (const auto& s : gfd::find_struct_shaders(gfd::rpx_data_regions(rpx_fx::build({{1, 3, 0x10000000, d, false}}))))
            n += s.pixel ? 0 : 1;
        check(n == 0, "R1 vertex struct without the unused-slot fill is rejected");
    }

    // sanity gates: unaligned program pointer, oversized register counts, program out of range, damage
    for (const uint32_t bad_ptr : {0x10000104u, 0x10000F00u, 0u}) {
        auto d = data;
        const auto b = rpx_fx::struct_bytes(rpx_fx::vs_regs(1, 0), 52, 16, bad_ptr, 60);
        std::copy(b.begin(), b.end(), d.begin() + 0x300);
        const auto r = gfd::find_struct_shaders(gfd::rpx_data_regions(rpx_fx::build({{1, 3, 0x10000000, d, false}})));
        size_t n = 0;
        for (const auto& s : r) n += !s.pixel ? 1 : 0;
        check(n == 0, "R1 unaligned / out-of-range / null program pointer is not a shader");
    }
    {
        auto d = data;
        const auto b = rpx_fx::struct_bytes([] { auto r = rpx_fx::vs_regs(1, 0); r[3] = 11; return r; }(), 52, 16, 0x10000100, 60);  // 11 > 10
        std::copy(b.begin(), b.end(), d.begin() + 0x300);
        const auto r = gfd::find_struct_shaders(gfd::rpx_data_regions(rpx_fx::build({{1, 3, 0x10000000, d, false}})));
        size_t n = 0;
        for (const auto& s : r) n += !s.pixel ? 1 : 0;
        check(n == 0, "R1 vertex struct with an impossible output count is rejected");
    }
    check(gfd::rpx_data_regions({}).empty(), "R1 empty input");
    for (size_t cut = 0; cut < file.size(); cut += 13) {
        (void)gfd::find_struct_shaders(gfd::rpx_data_regions(std::span<const uint8_t>(file.data(), cut)));
    }
    check(true, "R1 truncated files never crash");
}

}  // namespace

int main() {
    F1_vs_and_ps();
    F2_embedded_and_two_containers();
    F3_damage_never_crashes();
    F4_program_size_larger_than_block();
    R1_rpx_static_structs();
    std::printf("gfd_test: %d checks passed\n", g_checks);
    return 0;
}
