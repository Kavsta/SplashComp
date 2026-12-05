// GX2 GFD container reader: synthetic containers only.
#include "runtime/gfd.h"
#include "support/gfd_builder.h"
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

}  // namespace

int main() {
    F1_vs_and_ps();
    F2_embedded_and_two_containers();
    F3_damage_never_crashes();
    F4_program_size_larger_than_block();
    std::printf("gfd_test: %d checks passed\n", g_checks);
    return 0;
}
