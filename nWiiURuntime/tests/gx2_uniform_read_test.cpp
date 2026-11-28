#include "runtime/gx2_uniform_read.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <map>

namespace {
using nwii::runtime::Gx2UniformBlockState;
using nwii::runtime::LatteUniformBlockRef;
using nwii::runtime::read_uniform_vector;
using Blocks = std::array<Gx2UniformBlockState, 16>;

// synthetic guest memory: word at address A == A (easy to verify)
uint32_t fake_read(uint32_t address) { return address; }

void test_bound_block_reads_the_guest_words() {
    Blocks blocks{};
    blocks[7] = {true, 0x1000, 0x200};
    const auto v = read_uniform_vector(blocks, LatteUniformBlockRef{7, 2},
                                       fake_read);
    test::require(v[0] == 0x1020 && v[1] == 0x1024 && v[2] == 0x1028 &&
                      v[3] == 0x102C,
                  "vec4 2 of block 7 is read from address + 32");
}

void test_unbound_block_reads_as_zero() {
    // the Color Splash movie shader reads kcache bank 0 while only block 7 is
    // bound: this used to abort the GPU draw ("pixel GX2 uniform block=0").
    Blocks blocks{};
    blocks[7] = {true, 0x1000, 0x200};
    const auto v = read_uniform_vector(blocks, LatteUniformBlockRef{0, 0},
                                       fake_read);
    test::require(v == std::array<uint32_t, 4>{}, "unbound block 0 is zero");
}

void test_out_of_range_vector_reads_as_zero() {
    Blocks blocks{};
    blocks[3] = {true, 0x2000, 0x30};  // three vec4
    const auto last = read_uniform_vector(blocks, LatteUniformBlockRef{3, 2},
                                          fake_read);
    test::require(last[0] == 0x2020, "last bound vec4 is readable");
    const auto past = read_uniform_vector(blocks, LatteUniformBlockRef{3, 3},
                                          fake_read);
    test::require(past == std::array<uint32_t, 4>{},
                  "vec4 past the bound size is zero");
}

void test_tiny_and_invalid_blocks_read_as_zero() {
    Blocks blocks{};
    blocks[1] = {true, 0x3000, 8};  // smaller than one vec4
    test::require(read_uniform_vector(blocks, LatteUniformBlockRef{1, 0},
                                      fake_read) == std::array<uint32_t, 4>{},
                  "block smaller than a vec4 is zero");
    test::require(read_uniform_vector(blocks, LatteUniformBlockRef{16, 0},
                                      fake_read) == std::array<uint32_t, 4>{},
                  "block index beyond the table is zero");
    blocks[2] = {false, 0x4000, 0x100};
    test::require(read_uniform_vector(blocks, LatteUniformBlockRef{2, 0},
                                      fake_read) == std::array<uint32_t, 4>{},
                  "block marked invalid is zero");
}
void test_oor_read_gate_reads_memory_past_the_size() {
    nwii::runtime::ub_oor_read_override() = 1;
    Blocks blocks{};
    blocks[3] = {true, 0x2000, 32};  // two vec4, ref at vector 3
    const auto past = read_uniform_vector(blocks, LatteUniformBlockRef{3, 3}, fake_read);
    test::require(past[0] == 0x2030 && past[3] == 0x203C,
                  "UB_OOR_READ: vec4 past the bound size comes from memory");
    blocks[1] = {true, 0x3000, 8};
    test::require(read_uniform_vector(blocks, LatteUniformBlockRef{1, 0}, fake_read)[0] == 0x3000,
                  "UB_OOR_READ: block smaller than a vec4 still reads memory");
    blocks[2] = {false, 0x4000, 0x100};
    test::require(read_uniform_vector(blocks, LatteUniformBlockRef{2, 0}, fake_read) ==
                      std::array<uint32_t, 4>{},
                  "UB_OOR_READ: unbound block stays zero");
    blocks[4] = {true, 0, 0x100};
    test::require(read_uniform_vector(blocks, LatteUniformBlockRef{4, 1}, fake_read) ==
                      std::array<uint32_t, 4>{},
                  "UB_OOR_READ: address 0 reads as zero");
    nwii::runtime::ub_oor_read_override() = 0;
    test::require(read_uniform_vector(blocks, LatteUniformBlockRef{3, 3}, fake_read) ==
                      std::array<uint32_t, 4>{},
                  "gate off: legacy zero past the size");
    nwii::runtime::ub_oor_read_override() = -1;
}
}  // namespace

int main() {
    test_bound_block_reads_the_guest_words();
    test_unbound_block_reads_as_zero();
    test_out_of_range_vector_reads_as_zero();
    test_tiny_and_invalid_blocks_read_as_zero();
    test_oor_read_gate_reads_memory_past_the_size();
    return 0;
}
