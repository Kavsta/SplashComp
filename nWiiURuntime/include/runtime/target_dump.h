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
    uint64_t swap_hi{};  // inclusive end of a swap range "lo-hi" (== swap otherwise)
    bool has_range{};
    bool in_swap{};  // range = index inside the swap ('@', Cemu's idx), else global draw (':')
    uint64_t draw_lo{};
    uint64_t draw_hi{};
    bool has_swap(uint64_t s) const { return s >= swap && s <= swap_hi; }
    bool matches_draw(uint64_t draw) const {
        return !has_range || (draw >= draw_lo && draw <= draw_hi);
    }
    // global_draw = state.draw_count, swap_index = 0-based draw index in this swap
    bool matches(uint64_t global_draw, uint64_t swap_index) const {
        if (!has_range) {
            return true;
        }
        const uint64_t v = in_swap ? swap_index : global_draw;
        return v >= draw_lo && v <= draw_hi;
    }
};

// <swap>[:<global_lo>-<global_hi>] or <swap>[@<index_lo>-<index_hi>]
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
    spec.swap_hi = spec.swap;
    if (*end == '-') {  // swap range lo-hi
        const char* hi_text = end + 1;
        spec.swap_hi = std::strtoull(hi_text, &end, 0);
        if (end == hi_text || spec.swap_hi < spec.swap) {
            return std::nullopt;
        }
    }
    if (*end == '\0') {
        return spec;
    }
    if (*end != ':' && *end != '@') {
        return std::nullopt;
    }
    spec.in_swap = *end == '@';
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

// pmfix3: comma separated list of specs, e.g. "600@0-26,900@0-600,5200@545-557".
// One bad entry rejects the whole list (nullopt; the caller reports it).
struct TargetDumpList {
    std::vector<TargetDumpSpec> entries;
    const TargetDumpSpec* match(uint64_t swap, uint64_t global_draw,
                                uint64_t swap_index) const {
        for (const auto& e : entries) {
            if (e.has_swap(swap) && e.matches(global_draw, swap_index)) {
                return &e;
            }
        }
        return nullptr;
    }
    bool has_swap(uint64_t swap) const {
        for (const auto& e : entries) {
            if (e.has_swap(swap)) {
                return true;
            }
        }
        return false;
    }
};

inline std::optional<TargetDumpList> parse_target_dump_list(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return std::nullopt;
    }
    TargetDumpList list;
    const std::string all(text);
    size_t pos = 0;
    while (pos <= all.size()) {
        const size_t comma = all.find(',', pos);
        const std::string item =
            all.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        const auto spec = parse_target_dump_spec(item.c_str());
        if (!spec) {
            return std::nullopt;
        }
        list.entries.push_back(*spec);
        if (comma == std::string::npos) {
            break;
        }
        pos = comma + 1;
    }
    return list;
}

// NWIIU_EXIT_SWAP=<n>: 0 / unset / garbage = off.
inline uint64_t parse_exit_swap(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return 0;
    }
    char* end = nullptr;
    const uint64_t v = std::strtoull(text, &end, 0);
    return (end == text || *end != '\0') ? 0 : v;
}

// NWIIU_TARGET_PROBE=x,y[;x,y...] (pixel, top-left origin of the target image)
struct ProbePoint {
    uint32_t x{};
    uint32_t y{};
    bool operator==(const ProbePoint&) const = default;
};

inline std::optional<std::vector<ProbePoint>> parse_probe_points(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return std::nullopt;
    }
    std::vector<ProbePoint> points;
    const char* p = text;
    while (true) {
        char* end = nullptr;
        const unsigned long x = std::strtoul(p, &end, 10);
        if (end == p || *end != ',') {
            return std::nullopt;
        }
        p = end + 1;
        const unsigned long y = std::strtoul(p, &end, 10);
        if (end == p) {
            return std::nullopt;
        }
        points.push_back({static_cast<uint32_t>(x), static_cast<uint32_t>(y)});
        if (*end == '\0') {
            return points;
        }
        if (*end != ';') {
            return std::nullopt;
        }
        p = end + 1;
    }
}

// Clamps a probe to a w x h target; `clamped` reports whether it moved.
inline ProbePoint clamp_probe(ProbePoint p, uint32_t w, uint32_t h, bool* clamped = nullptr) {
    const ProbePoint out{w == 0 ? 0 : std::min(p.x, w - 1), h == 0 ? 0 : std::min(p.y, h - 1)};
    if (clamped != nullptr) {
        *clamped = !(out == p);
    }
    return out;
}

// What a pending dump group must do when a GPU-affecting event arrives
// (pmfix3 D5): any event that can change a pending target flushes it; a draw
// flushes only when it changes the target set or samples a pending target.
enum class DumpEvent : uint8_t { draw, clear, surface_copy, depth_copy, scan_copy, swap };

constexpr bool dump_flush_needed(DumpEvent event, bool has_pending, bool draw_same_set,
                                 bool draw_samples_pending) {
    if (!has_pending) {
        return false;
    }
    if (event == DumpEvent::draw) {
        return !draw_same_set || draw_samples_pending;
    }
    return true;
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
    uint64_t zero_texels{};      // r = g = b = 0 (finite)
    uint64_t negative_texels{};  // any channel < 0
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
        if (v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f) {
            ++local.zero_texels;
        }
        if (v[0] < 0.0f || v[1] < 0.0f || v[2] < 0.0f || v[3] < 0.0f) {
            ++local.negative_texels;
        }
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

// Depth from the exact depth-bits view pass (unpackUnorm4x8(floatBitsToUint(d))).
inline float depth_from_bits_texel(const uint8_t* rgba) {
    const uint32_t bits = static_cast<uint32_t>(rgba[0]) | (static_cast<uint32_t>(rgba[1]) << 8) |
                          (static_cast<uint32_t>(rgba[2]) << 16) |
                          (static_cast<uint32_t>(rgba[3]) << 24);
    float d;
    std::memcpy(&d, &bits, sizeof d);
    return d;
}

// Depth-bits view texels -> floats (one per texel).
inline std::vector<float> depth_bits_to_floats(const uint8_t* view_rgba, size_t texels) {
    std::vector<float> out(texels);
    for (size_t i = 0; i < texels; ++i) {
        out[i] = depth_from_bits_texel(view_rgba + i * 4);
    }
    return out;
}

// Floats -> the 16-bit view encoding depth_to_grey expects (R = floor(d*255), G = fraction).
inline std::vector<uint8_t> depth_floats_to_view(const std::vector<float>& depth) {
    std::vector<uint8_t> out(depth.size() * 4);
    for (size_t i = 0; i < depth.size(); ++i) {
        const float d = std::clamp(depth[i], 0.0f, 1.0f);
        const float q = std::floor(d * 255.0f + 0.0001f);
        out[i * 4] = static_cast<uint8_t>(q);
        out[i * 4 + 1] = static_cast<uint8_t>(
            std::clamp(d * 255.0f - q, 0.0f, 1.0f) * 255.0f + 0.5f);
        out[i * 4 + 3] = 255;
    }
    return out;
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

// pmfix3 NWIIU_VISUAL_PUB: one uniform vector as "(x,y,z,w)[w0 w1 w2 w3]". The
// words are the big-endian reads of little-endian guest uniform words; they
// are byte-swapped to host order for the float, the raw word is printed as read.
inline std::string format_uniform_vector(const std::array<uint32_t, 4>& be_read) {
    char buffer[160];
    float f[4];
    for (int i = 0; i < 4; ++i) {
        const uint32_t w = be_read[i];
        const uint32_t host = (w >> 24) | ((w >> 8) & 0xFF00u) |
                              ((w << 8) & 0xFF0000u) | (w << 24);
        std::memcpy(&f[i], &host, 4);
    }
    std::snprintf(buffer, sizeof(buffer), "(%g,%g,%g,%g)[%08X %08X %08X %08X]",
                  f[0], f[1], f[2], f[3], be_read[0], be_read[1], be_read[2],
                  be_read[3]);
    return buffer;
}

// In-swap index scheme (pmfix3): t_<swap>_i<index>_c<slot>_<addr>_<fmt>[_pre].png
inline std::string dump_file_name_indexed(const char* prefix, uint64_t swap,
                                          uint64_t swap_index, unsigned slot,
                                          uint32_t addr, uint32_t fmt, bool pre) {
    char buffer[112];
    std::snprintf(buffer, sizeof(buffer), "%s_%llu_i%llu_c%u_%08X_%X%s.png", prefix,
                  static_cast<unsigned long long>(swap),
                  static_cast<unsigned long long>(swap_index), slot, addr, fmt,
                  pre ? "_pre" : "");
    return buffer;
}

// One TPROBE line: float RGBA of one pixel of one attached colour slot.
inline std::string format_probe_line(uint64_t swap, uint64_t swap_index, uint64_t draw,
                                     unsigned slot, bool pre, ProbePoint at,
                                     uint32_t fmt, const float rgba[4],
                                     uint32_t ps = 0) {
    char buffer[220];
    std::snprintf(buffer, sizeof(buffer),
                  "TPROBE swap=%llu i=%llu d=%llu c%u %s x=%u y=%u fmt=%X "
                  "rgba=%.6g,%.6g,%.6g,%.6g ps=%08X",
                  static_cast<unsigned long long>(swap),
                  static_cast<unsigned long long>(swap_index),
                  static_cast<unsigned long long>(draw), slot, pre ? "pre" : "post",
                  at.x, at.y, fmt, rgba[0], rgba[1], rgba[2], rgba[3], ps);
    return buffer;
}

// ---- NWIIU_DRAW_INPUT_DUMP helpers (pmfix3 D6) ------------------------------

inline std::string hex_bytes(const uint8_t* data, size_t size) {
    static const char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 15]);
    }
    return out;
}

// FNV-1a 64 of a byte range (the Cemu-side local hook uses the same function).
inline uint64_t fnv1a64(const uint8_t* data, size_t size, uint64_t seed = 0xcbf29ce484222325ull) {
    uint64_t h = seed;
    for (size_t i = 0; i < size; ++i) {
        h ^= data[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

inline std::string hex64(uint64_t v) {
    char buffer[20];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(v));
    return buffer;
}

}  // namespace nwii::runtime
