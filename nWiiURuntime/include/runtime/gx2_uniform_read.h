#pragma once

#include "runtime/gx2_runtime.h"
#include "runtime/latte_shader.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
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
// NWIIU_UB_OOR_READ=1 (default off, cemu-ref F1): a vec4 past the bound size
// of a bound block is read from guest memory like Cemu's uniform upload
// (LatteBufferData copies index*16 from the block base without a size check);
// only unbound blocks (or address 0) read as zero.
inline std::atomic<int>& ub_oor_read_override() {
    static std::atomic<int> v{-1};
    return v;
}
inline bool ub_oor_read_enabled() {
    static const bool env_on = [] {
        const char* v = std::getenv("NWIIU_UB_OOR_READ");
        return v != nullptr && v[0] != '\0' && v[0] != '0';
    }();
    const int o = ub_oor_read_override().load();
    return o >= 0 ? o != 0 : env_on;
}

template <typename ReadWord>
std::array<uint32_t, 4> read_uniform_vector(
    std::span<const Gx2UniformBlockState> blocks, LatteUniformBlockRef ref,
    ReadWord&& read32) {
    std::array<uint32_t, 4> value{};
    if (ref.block >= blocks.size() || !blocks[ref.block].valid) {
        return value;
    }
    const auto& block = blocks[ref.block];
    if (ub_oor_read_enabled()) {
        if (block.address == 0) {
            return value;
        }
    } else if (block.size < 16 || ref.vector > (block.size - 16) / 16) {
        return value;
    }
    const uint32_t address = block.address + ref.vector * 16;
    for (uint32_t component = 0; component < 4; ++component) {
        value[component] = read32(address + component * 4);
    }
    return value;
}

}  // namespace nwii::runtime
