#pragma once

#include <algorithm>
#include <cstdint>

namespace nwii::runtime {

// GX2Sampler = 3 big-endian words (SQ_TEX_SAMPLER_WORD0..2), pmfmt step 8.
// Layout read from the R600/Latte register description (Cemu LatteTexture
// sampler code, decaf latte_registers_sq): the bit positions below.
enum class SamplerClamp : uint8_t {
    wrap, mirror, clamp_last, mirror_once_last, clamp_half_border,
    mirror_once_half_border, clamp_border, mirror_once_border,
};
enum class SamplerAddress : uint8_t { repeat, mirrored_repeat, clamp_to_edge };

struct Gx2SamplerDesc {
    SamplerClamp clamp_x{}, clamp_y{}, clamp_z{};
    bool mag_linear{true};
    bool min_linear{true};
    uint8_t mip_filter{2};      // 0 none, 1 point, 2 linear
    uint8_t max_aniso{};        // 0 = off, else ratio 2^n (1..4 -> 2,4,8,16)
    uint8_t border_type{};      // 0 transparent black, 1 opaque black, 2 white, 3 register
    uint8_t depth_compare{};    // 0 never(= disabled) 1 less 2 equal 3 lequal 4 greater 5 nequal 6 gequal 7 always
    float min_lod{};
    float max_lod{15.99f};
    float lod_bias{};

    bool operator==(const Gx2SamplerDesc&) const = default;
};

inline Gx2SamplerDesc decode_gx2_sampler(uint32_t w0, uint32_t w1,
                                         uint32_t /*w2*/) {
    Gx2SamplerDesc d;
    d.clamp_x = static_cast<SamplerClamp>(w0 & 7u);
    d.clamp_y = static_cast<SamplerClamp>((w0 >> 3) & 7u);
    d.clamp_z = static_cast<SamplerClamp>((w0 >> 6) & 7u);
    // 0 point, 1 bilinear, 2 bicubic / aniso point, 3 aniso bilinear
    const uint32_t mag = (w0 >> 9) & 7u, min = (w0 >> 12) & 7u;
    d.mag_linear = mag != 0;
    d.min_linear = min != 0;
    d.mip_filter = static_cast<uint8_t>((w0 >> 17) & 3u);
    d.max_aniso = static_cast<uint8_t>((w0 >> 19) & 7u);
    d.border_type = static_cast<uint8_t>((w0 >> 22) & 3u);
    d.depth_compare = static_cast<uint8_t>((w0 >> 26) & 7u);
    d.min_lod = static_cast<float>(w1 & 0x3FFu) / 64.0f;
    d.max_lod = static_cast<float>((w1 >> 10) & 0x3FFu) / 64.0f;
    int32_t bias = static_cast<int32_t>((w1 >> 20) & 0xFFFu);
    if (bias & 0x800) bias -= 0x1000;
    d.lod_bias = static_cast<float>(bias) / 64.0f;
    return d;
}

// SDL_GPU has no border colour: border modes fall back to clamp-to-edge.
inline SamplerAddress sampler_address(SamplerClamp c) {
    switch (c) {
    case SamplerClamp::wrap: return SamplerAddress::repeat;
    case SamplerClamp::mirror:
    case SamplerClamp::mirror_once_last:
    case SamplerClamp::mirror_once_half_border:
    case SamplerClamp::mirror_once_border: return SamplerAddress::mirrored_repeat;
    default: return SamplerAddress::clamp_to_edge;
    }
}

// A sampler can only use mip levels that were uploaded.
inline void clamp_lod_to_levels(Gx2SamplerDesc& d, uint32_t levels) {
    const float top = levels > 1 ? static_cast<float>(levels - 1) : 0.0f;
    d.max_lod = std::min(d.max_lod, top);
    d.min_lod = std::min(d.min_lod, d.max_lod);
    if (levels <= 1) {
        d.mip_filter = 0;
        d.lod_bias = 0.0f;
    }
}

// Cache key (bit-exact for equal descs).
inline uint64_t sampler_key(const Gx2SamplerDesc& d) {
    const auto q = [](float v) {
        return static_cast<uint64_t>(static_cast<int32_t>(v * 16.0f) & 0xFFFF);
    };
    return static_cast<uint64_t>(d.clamp_x) | static_cast<uint64_t>(d.clamp_y) << 3 |
           static_cast<uint64_t>(d.clamp_z) << 6 |
           static_cast<uint64_t>(d.mag_linear) << 9 |
           static_cast<uint64_t>(d.min_linear) << 10 |
           static_cast<uint64_t>(d.mip_filter) << 11 |
           static_cast<uint64_t>(d.max_aniso) << 13 |
           static_cast<uint64_t>(d.depth_compare) << 16 | q(d.min_lod) << 19 |
           q(d.max_lod) << 35 | q(d.lod_bias) << 51;
}

// ---- mip layout ----------------------------------------------------------
inline uint32_t mip_dim(uint32_t base, uint32_t level) {
    return std::max<uint32_t>(1u, base >> level);
}
// Levels a full chain has down to 1x1.
inline uint32_t full_mip_count(uint32_t w, uint32_t h) {
    uint32_t n = 1;
    while (w > 1 || h > 1) {
        w = std::max(1u, w >> 1);
        h = std::max(1u, h >> 1);
        ++n;
    }
    return n;
}
inline uint32_t clamp_mip_count(uint32_t w, uint32_t h, uint32_t declared) {
    return std::clamp<uint32_t>(declared, 1u, full_mip_count(w, h));
}
// Tightly packed host bytes of levels [0, levels) (RGBA8 = 4, BC1 = block 8
// with 4x4 blocks).
inline uint64_t mip_chain_bytes(uint32_t w, uint32_t h, uint32_t levels,
                                uint32_t bytes_per_texel, bool block4x4) {
    uint64_t total = 0;
    for (uint32_t l = 0; l < levels; ++l) {
        uint32_t lw = mip_dim(w, l), lh = mip_dim(h, l);
        if (block4x4) {
            lw = (lw + 3) / 4;
            lh = (lh + 3) / 4;
        }
        total += static_cast<uint64_t>(lw) * lh * bytes_per_texel;
    }
    return total;
}

} // namespace nwii::runtime
