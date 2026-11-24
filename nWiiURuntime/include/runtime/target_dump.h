#pragma once

// pmfix NWIIU_TARGET_DUMP: pure helpers (no GPU, no SDL). Gate default off.
//   NWIIU_TARGET_DUMP=<swap>[:<draw_lo>-<draw_hi>]
// At that swap every colour target group (and the depth buffer) a pass wrote is
// written as PNG to $NWIIU_TARGET_DUMP_DIR (else $NWIIU_FRAME_DUMP/targets).
// Without a draw range one dump is made per change of the draw's target set
// (after the last draw that used it); with a range, after every draw in it.
// File name: t_<swap>_<draw>_c<slot>_<addr>_<fmt>.png / d_..._depth_<addr>.png

#include "runtime/gx2_format.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace nwii::runtime {

struct TargetDumpSpec {
    uint64_t swap{};
    bool has_range{};
    uint64_t draw_lo{};
    uint64_t draw_hi{};
    bool matches_draw(uint64_t draw) const {
        return !has_range || (draw >= draw_lo && draw <= draw_hi);
    }
};

inline std::optional<TargetDumpSpec> parse_target_dump_spec(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return std::nullopt;
    }
    char* end = nullptr;
    TargetDumpSpec spec;
    spec.swap = std::strtoull(text, &end, 0);
    if (end == text) {
        return std::nullopt;
    }
    if (*end == '\0') {
        return spec;
    }
    if (*end != ':') {
        return std::nullopt;
    }
    const char* range = end + 1;
    spec.draw_lo = std::strtoull(range, &end, 0);
    if (end == range || *end != '-') {
        return std::nullopt;
    }
    const char* hi = end + 1;
    spec.draw_hi = std::strtoull(hi, &end, 0);
    if (end == hi || *end != '\0' || spec.draw_hi < spec.draw_lo) {
        return std::nullopt;
    }
    spec.has_range = true;
    return spec;
}

// ---- PNG (stored deflate: bigger files, no zlib dependency) ----------------

inline uint32_t png_crc32(const uint8_t* data, size_t size, uint32_t crc = 0) {
    static const auto table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            }
            t[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) {
        crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

inline void png_put_be32(std::vector<uint8_t>& out, uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        out.push_back(static_cast<uint8_t>(v >> shift));
    }
}

inline void png_chunk(std::vector<uint8_t>& out, const char* type,
                      const std::vector<uint8_t>& payload) {
    png_put_be32(out, static_cast<uint32_t>(payload.size()));
    std::vector<uint8_t> body(type, type + 4);
    body.insert(body.end(), payload.begin(), payload.end());
    out.insert(out.end(), body.begin(), body.end());
    png_put_be32(out, png_crc32(body.data(), body.size()));
}

// RGBA8, row-major, width*height*4 bytes -> PNG file bytes (alpha kept).
inline std::vector<uint8_t> png_encode_rgba8(const uint8_t* rgba, uint32_t width,
                                             uint32_t height) {
    std::vector<uint8_t> raw;
    raw.reserve((static_cast<size_t>(width) * 4 + 1) * height);
    for (uint32_t y = 0; y < height; ++y) {
        raw.push_back(0);  // filter none
        raw.insert(raw.end(), rgba + static_cast<size_t>(y) * width * 4,
                   rgba + static_cast<size_t>(y + 1) * width * 4);
    }
    std::vector<uint8_t> z{0x78, 0x01};
    size_t pos = 0;
    do {
        const size_t n = std::min<size_t>(65535, raw.size() - pos);
        const bool last = pos + n >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(static_cast<uint8_t>(n & 0xFF));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n & 0xFF));
        z.push_back(static_cast<uint8_t>((~n >> 8) & 0xFF));
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
    } while (pos < raw.size());
    uint32_t a = 1, b = 0;
    for (const uint8_t byte : raw) {
        a = (a + byte) % 65521u;
        b = (b + a) % 65521u;
    }
    png_put_be32(z, (b << 16) | a);
    std::vector<uint8_t> out{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<uint8_t> ihdr;
    png_put_be32(ihdr, width);
    png_put_be32(ihdr, height);
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});
    png_chunk(out, "IHDR", ihdr);
    png_chunk(out, "IDAT", z);
    png_chunk(out, "IEND", {});
    return out;
}

// ---- float decode + tone mapping --------------------------------------------

// One texel to 4 floats (RGBA). Snorm formats map [-1,1] to [0,1] for display
// (value*0.5+0.5); unorm/float formats are returned as stored.
inline void texel_to_float4(HostFormat f, const uint8_t* in, float out[4]) {
    out[0] = out[1] = out[2] = 0.0f;
    out[3] = 1.0f;
    const auto u16 = [&](size_t i) {
        return static_cast<uint16_t>(in[i * 2] | (in[i * 2 + 1] << 8));
    };
    const auto f32 = [&](size_t i) {
        float v;
        std::memcpy(&v, in + i * 4, 4);
        return v;
    };
    const auto s8 = [&](size_t i) {
        return std::max(-1.0f, static_cast<float>(static_cast<int8_t>(in[i])) / 127.0f) *
                   0.5f + 0.5f;
    };
    switch (f) {
    case HostFormat::rgba8: case HostFormat::rgba8_srgb:
        for (size_t i = 0; i < 4; ++i) out[i] = in[i] / 255.0f;
        break;
    case HostFormat::rgba8_snorm:
        for (size_t i = 0; i < 4; ++i) out[i] = s8(i);
        break;
    case HostFormat::r8: out[0] = in[0] / 255.0f; break;
    case HostFormat::rg8: out[0] = in[0] / 255.0f; out[1] = in[1] / 255.0f; break;
    case HostFormat::r8_snorm: out[0] = s8(0); break;
    case HostFormat::rg8_snorm: out[0] = s8(0); out[1] = s8(1); break;
    case HostFormat::r16: out[0] = u16(0) / 65535.0f; break;
    case HostFormat::rg16: out[0] = u16(0) / 65535.0f; out[1] = u16(1) / 65535.0f; break;
    case HostFormat::rgba16:
        for (size_t i = 0; i < 4; ++i) out[i] = u16(i) / 65535.0f;
        break;
    case HostFormat::r16f: out[0] = half_to_float(u16(0)); break;
    case HostFormat::rg16f: out[0] = half_to_float(u16(0)); out[1] = half_to_float(u16(1)); break;
    case HostFormat::rgba16f:
        for (size_t i = 0; i < 4; ++i) out[i] = half_to_float(u16(i));
        break;
    case HostFormat::r32f: out[0] = f32(0); break;
    case HostFormat::rg32f: out[0] = f32(0); out[1] = f32(1); break;
    case HostFormat::rgba32f:
        for (size_t i = 0; i < 4; ++i) out[i] = f32(i);
        break;
    case HostFormat::r11g11b10f: {
        uint32_t w;
        std::memcpy(&w, in, 4);
        out[0] = unpack_small_float(w & 0x7FFu, 6);
        out[1] = unpack_small_float((w >> 11) & 0x7FFu, 6);
        out[2] = unpack_small_float((w >> 22) & 0x3FFu, 5);
        break;
    }
    case HostFormat::rgb10a2: {
        uint32_t w;
        std::memcpy(&w, in, 4);
        out[0] = (w & 0x3FFu) / 1023.0f;
        out[1] = ((w >> 10) & 0x3FFu) / 1023.0f;
        out[2] = ((w >> 20) & 0x3FFu) / 1023.0f;
        out[3] = ((w >> 30) & 3u) / 3.0f;
        break;
    }
    default: break;
    }
}

inline uint8_t tonemap_channel(float v, bool hdr) {
    if (!std::isfinite(v)) {
        return v != v ? 255 : (v > 0 ? 255 : 0);  // NaN / +inf bright, -inf dark
    }
    if (hdr) {
        v = v > 0.0f ? v / (1.0f + v) : 0.0f;  // Reinhard for values outside 0..1
    }
    return unorm8(v);
}

struct DumpStats {
    float min[4]{1e30f, 1e30f, 1e30f, 1e30f};
    float max[4]{-1e30f, -1e30f, -1e30f, -1e30f};
    double mean[4]{};
    uint64_t nonfinite{};
    uint64_t texels{};
};

// Raw texel bytes -> display RGBA8 (+ stats). Float formats are Reinhard
// mapped when any channel leaves [0,1]; the stats report the real ranges.
inline std::vector<uint8_t> dump_rgba8(HostFormat f, uint32_t bytes_per_texel,
                                       const uint8_t* data, size_t texels,
                                       DumpStats* stats = nullptr) {
    std::vector<float> values(texels * 4);
    DumpStats local;
    bool hdr = false;
    for (size_t i = 0; i < texels; ++i) {
        float* v = values.data() + i * 4;
        texel_to_float4(f, data + i * bytes_per_texel, v);
        for (int c = 0; c < 4; ++c) {
            if (!std::isfinite(v[c])) {
                ++local.nonfinite;
                hdr = true;
                continue;
            }
            local.min[c] = std::min(local.min[c], v[c]);
            local.max[c] = std::max(local.max[c], v[c]);
            local.mean[c] += v[c];
            hdr = hdr || v[c] > 1.0f || v[c] < 0.0f;
        }
    }
    local.texels = texels;
    for (double& m : local.mean) {
        m = texels ? m / static_cast<double>(texels) : 0.0;
    }
    std::vector<uint8_t> out(texels * 4);
    for (size_t i = 0; i < texels * 4; ++i) {
        out[i] = tonemap_channel(values[i], hdr);
    }
    if (stats != nullptr) {
        *stats = local;
    }
    return out;
}

// Depth rebuilt from the depth-view pass (R = floor(d*255)/255, G = fract(d*255)).
inline float depth_from_view_texel(const uint8_t* rgba) {
    return (static_cast<float>(rgba[0]) + static_cast<float>(rgba[1]) / 255.0f) / 255.0f;
}

// Depth buffer -> contrast-stretched grey RGBA8; returns min/max in `range`.
inline std::vector<uint8_t> depth_to_grey(const uint8_t* view_rgba, size_t texels,
                                          float range[2]) {
    float lo = 1e30f, hi = -1e30f;
    for (size_t i = 0; i < texels; ++i) {
        const float d = depth_from_view_texel(view_rgba + i * 4);
        lo = std::min(lo, d);
        hi = std::max(hi, d);
    }
    if (texels == 0) {
        lo = hi = 0.0f;
    }
    range[0] = lo;
    range[1] = hi;
    const float span = hi > lo ? hi - lo : 1.0f;
    std::vector<uint8_t> out(texels * 4);
    for (size_t i = 0; i < texels; ++i) {
        const float d = depth_from_view_texel(view_rgba + i * 4);
        const uint8_t g = unorm8((d - lo) / span);
        out[i * 4] = out[i * 4 + 1] = out[i * 4 + 2] = g;
        out[i * 4 + 3] = 255;
    }
    return out;
}

inline std::string dump_file_name(const char* prefix, uint64_t swap, uint64_t draw,
                                  unsigned slot, uint32_t addr, uint32_t fmt) {
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer), "%s_%llu_%llu_c%u_%08X_%X.png", prefix,
                  static_cast<unsigned long long>(swap),
                  static_cast<unsigned long long>(draw), slot, addr, fmt);
    return buffer;
}

}  // namespace nwii::runtime
