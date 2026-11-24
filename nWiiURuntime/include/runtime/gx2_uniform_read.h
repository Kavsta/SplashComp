#pragma once

#include "runtime/gx2_runtime.h"
#include "runtime/latte_shader.h"

#include <array>
#include <cstdint>
#include <span>

namespace nwii::runtime {

// Reads one vec4 of a GX2 uniform block (a shader ALU kcache access) the way
// the GPU does. A block the game never bound (or one that this draw reads past
// the bound size of) reads as zero instead of being an error: the constant
// cache returns zeros for unbound/out-of-range lines, and Cemu does the same
// ("uniform blocks should read as zero", LatteBufferData). Shaders can
// legitimately reference a block that only gates dead code, e.g. a movie
// shader that tests a flag in block 0 while the game only binds block 7.
// `read32` returns the big-endian guest word at an address as a host value.
template <typename ReadWord>
std::array<uint32_t, 4> read_uniform_vector(
    std::span<const Gx2UniformBlockState> blocks, LatteUniformBlockRef ref,
    ReadWord&& read32) {
    std::array<uint32_t, 4> value{};
    if (ref.block >= blocks.size() || !blocks[ref.block].valid) {
        return value;
    }
    const auto& block = blocks[ref.block];
    if (block.size < 16 || ref.vector > (block.size - 16) / 16) {
        return value;
    }
    const uint32_t address = block.address + ref.vector * 16;
    for (uint32_t component = 0; component < 4; ++component) {
        value[component] = read32(address + component * 4);
    }
    return value;
}

}  // namespace nwii::runtime
