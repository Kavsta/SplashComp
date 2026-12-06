#pragma once

// pmfix3 NWIIU_SCAN_SRGB (gate default off): colour-space conversion on the
// GX2CopyColorBufferToScanBuffer path. The scan buffer format given to
// GX2SetTVBuffer / GX2SetDRCBuffer is a GX2 surface format; when it carries the
// sRGB type bit (0x400, e.g. 0x41A) the copy from a linear colour buffer
// encodes to sRGB (and the reverse for a linear scan buffer with an sRGB
// source). Pure logic, no GPU types.

#include "runtime/gx2_format.h"
#include "runtime/par_bands.h"
#include "runtime/target_dump.h"

#include <array>
#include <cstdlib>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace nwii::runtime {

enum class ScanTransfer : uint8_t { none, encode, decode };

constexpr bool gx2_format_is_srgb(uint32_t gx2_format) {
    return (gx2_format & 0x400u) != 0;
}

// encode: linear source -> sRGB scan buffer; decode: sRGB source -> linear
// scan buffer; none: both or neither typed sRGB.
constexpr ScanTransfer scan_transfer(uint32_t source_gx2_format,
                                     uint32_t scan_gx2_format) {
    const bool src = gx2_format_is_srgb(source_gx2_format);
    const bool dst = gx2_format_is_srgb(scan_gx2_format);
    if (src == dst) {
        return ScanTransfer::none;
    }
    return dst ? ScanTransfer::encode : ScanTransfer::decode;
}

inline bool scan_srgb_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

// Exact piecewise sRGB OETF of a linear value, to 8 bits (round to nearest).
// Clamps to [0,1]; NaN -> 0.
inline uint8_t linear_to_srgb8(float v) {
    if (!(v > 0.0f)) {  // also NaN
        return 0;
    }
    if (v >= 1.0f) {
        return 255;
    }
    const float e = v <= 0.0031308f ? 12.92f * v
                                    : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
    return static_cast<uint8_t>(std::lround(e * 255.0f));
}

// Exact inverse for the decode direction (8-bit sRGB -> linear 8-bit).
inline uint8_t srgb8_to_linear8(uint8_t s) {
    const float c = static_cast<float>(s) / 255.0f;
    const float l = c <= 0.04045f ? c / 12.92f
                                  : std::pow((c + 0.055f) / 1.055f, 2.4f);
    return static_cast<uint8_t>(std::lround(l * 255.0f));
}

inline const std::array<uint8_t, 256>& srgb_encode_table() {
    static const std::array<uint8_t, 256> table = [] {
        std::array<uint8_t, 256> t{};
        for (size_t i = 0; i < 256; ++i) {
            t[i] = linear_to_srgb8(static_cast<float>(i) / 255.0f);
        }
        return t;
    }();
    return table;
}

// RGBA8 bytes in place: RGB through `encode`/`decode`, alpha untouched.
inline void scan_convert_rgba8(ScanTransfer transfer, uint8_t* rgba, size_t texels) {
    if (transfer == ScanTransfer::none) {
        return;
    }
    static const std::array<uint8_t, 256> decode_table = [] {
        std::array<uint8_t, 256> t{};
        for (size_t i = 0; i < 256; ++i) {
            t[i] = srgb8_to_linear8(static_cast<uint8_t>(i));
        }
        return t;
    }();
    const auto& table = transfer == ScanTransfer::encode ? srgb_encode_table()
                                                         : decode_table;
    for (size_t i = 0; i < texels; ++i) {
        rgba[i * 4] = table[rgba[i * 4]];
        rgba[i * 4 + 1] = table[rgba[i * 4 + 1]];
        rgba[i * 4 + 2] = table[rgba[i * 4 + 2]];
    }
}

inline int& scan_rgb10_table_override() {
    static int v = -1;
    return v;
}
inline void set_scan_rgb10_table_for_test(bool on) {
    scan_rgb10_table_override() = on ? 1 : 0;
}
inline bool scan_rgb10_table_on() {
    if (scan_rgb10_table_override() >= 0) {
        return scan_rgb10_table_override() == 1;
    }
    static const bool on = std::getenv("NWIIU_SCAN_RGB10_TABLE") != nullptr;
    return on;
}

// Raw host texels (any colour format; floats keep full range up to the clamp)
// -> RGBA8 with the sRGB encode applied to RGB (alpha = clamped linear alpha).
// heapscan: texels [begin, end) into out (out[i * 4 .. i * 4 + 3] for texel
// i); encode_raw_to_srgb_rgba8 is one call over [0, texels).
inline void encode_raw_to_srgb_rgba8_range(HostFormat f, uint32_t bytes_per_texel,
                                           const uint8_t* raw, uint8_t* out,
                                           size_t begin, size_t end) {
    // pmspeed fast paths: the per-texel decode + powf cost ~20 % of the Color
    // Splash harbour main thread. Tables are built from the same scalar
    // functions, so the output is bit-identical to the generic loop below.
    if (f == HostFormat::r11g11b10f && bytes_per_texel == 4) {
        static const auto tables = [] {
            struct T {
                std::array<uint8_t, 2048> rg;
                std::array<uint8_t, 1024> b;
            };
            T t{};
            for (uint32_t c = 0; c < 2048; ++c)
                t.rg[c] = linear_to_srgb8(unpack_small_float(c, 6));
            for (uint32_t c = 0; c < 1024; ++c)
                t.b[c] = linear_to_srgb8(unpack_small_float(c, 5));
            return t;
        }();
        const uint8_t alpha = unorm8(1.0f);
        for (size_t i = begin; i < end; ++i) {
            uint32_t w;
            std::memcpy(&w, raw + i * 4, 4);
            // One 4-byte store, bytes R, G, B, A in memory order.
            const uint8_t px[4] = {tables.rg[w & 0x7FFu], tables.rg[(w >> 11) & 0x7FFu],
                                   tables.b[(w >> 22) & 0x3FFu], alpha};
            std::memcpy(out + i * 4, px, 4);
        }
        return;
    }
    // wwhd8: WWHD's TV scan target is RGB10A2 (GX2 format 0x19); the generic
    // loop below spent ~15 % of the cutscene main thread in powf for it. The
    // table is built from the same scalar functions (bit-identical output).
    // Gate NWIIU_SCAN_RGB10_TABLE=1 (default off); the test forces it via
    // set_scan_rgb10_table_for_test.
    if (f == HostFormat::rgb10a2 && bytes_per_texel == 4 &&
        scan_rgb10_table_on()) {
        static const auto tables = [] {
            struct T {
                std::array<uint8_t, 1024> c;
                std::array<uint8_t, 4> a;
            };
            T t{};
            for (uint32_t i = 0; i < 1024; ++i)
                t.c[i] = linear_to_srgb8(static_cast<float>(i) / 1023.0f);
            for (uint32_t i = 0; i < 4; ++i)
                t.a[i] = unorm8(static_cast<float>(i) / 3.0f);
            return t;
        }();
        for (size_t i = begin; i < end; ++i) {
            uint32_t w;
            std::memcpy(&w, raw + i * 4, 4);
            out[i * 4] = tables.c[w & 0x3FFu];
            out[i * 4 + 1] = tables.c[(w >> 10) & 0x3FFu];
            out[i * 4 + 2] = tables.c[(w >> 20) & 0x3FFu];
            out[i * 4 + 3] = tables.a[(w >> 30) & 3u];
        }
        return;
    }
    if (f == HostFormat::rgba16f && bytes_per_texel == 8) {
        static const auto table = [] {
            std::vector<uint8_t> t(65536);
            for (uint32_t c = 0; c < 65536; ++c)
                t[c] = linear_to_srgb8(half_to_float(static_cast<uint16_t>(c)));
            return t;
        }();
        for (size_t i = begin; i < end; ++i) {
            const uint8_t* p = raw + i * 8;
            out[i * 4] = table[p[0] | (p[1] << 8)];
            out[i * 4 + 1] = table[p[2] | (p[3] << 8)];
            out[i * 4 + 2] = table[p[4] | (p[5] << 8)];
            out[i * 4 + 3] = unorm8(half_to_float(
                static_cast<uint16_t>(p[6] | (p[7] << 8))));
        }
        return;
    }
    for (size_t i = begin; i < end; ++i) {
        float v[4];
        texel_to_float4(f, raw + i * bytes_per_texel, v);
        out[i * 4] = linear_to_srgb8(v[0]);
        out[i * 4 + 1] = linear_to_srgb8(v[1]);
        out[i * 4 + 2] = linear_to_srgb8(v[2]);
        out[i * 4 + 3] = unorm8(v[3]);
    }
}

// heapscan NWIIU_SCAN_COPY_FAST=1 (default off): the scan-copy CPU work
// (renderer readback sRGB encode, guest scan-buffer de-tile) reuses its
// buffers, writes the guest scan buffer in place and runs in bands on the
// worker pool. Byte-identical output.
inline int& scan_copy_fast_override() {
    static int v = -1;
    return v;
}
inline bool scan_copy_fast_on() {
    if (scan_copy_fast_override() >= 0) return scan_copy_fast_override() == 1;
    static const bool on = [] {
        const char* v = std::getenv("NWIIU_SCAN_COPY_FAST");
        return v != nullptr && v[0] == '1';
    }();
    return on;
}
inline constexpr size_t kScanCopyBands = 4;

// Raw host texels (any colour format; floats keep full range up to the clamp)
// -> RGBA8 with the sRGB encode applied to RGB (alpha = clamped linear alpha).
inline std::vector<uint8_t> encode_raw_to_srgb_rgba8(HostFormat f,
                                                     uint32_t bytes_per_texel,
                                                     const uint8_t* raw,
                                                     size_t texels) {
    std::vector<uint8_t> out(texels * 4);
    encode_raw_to_srgb_rgba8_range(f, bytes_per_texel, raw, out.data(), 0, texels);
    return out;
}

// hitches (2026-12-06): texels to encode from a synchronous scan readback of
// a GPU target (`NWIIU_SCAN_ASYNC=0` with a float target). The readback holds
// the target's own texels (width * scale x height * scale); the presented
// size also carries the MetalFX present factor and is up^2 times larger.
// Encoding that many texels read past the readback (SIGSEGV at the first
// frame on stock SDL, where the profile presents through the readback).
// Clamped to what `raw_bytes` holds; 0 for a zero texel size.
inline size_t scan_readback_texels(uint32_t target_w, uint32_t target_h, uint32_t scale,
                                   size_t raw_bytes, uint32_t bytes_per_texel) {
    if (bytes_per_texel == 0) return 0;
    const size_t want = static_cast<size_t>(target_w) * scale * target_h * scale;
    const size_t have = raw_bytes / bytes_per_texel;
    return want < have ? want : have;
}

// hitches review: the sizes of the TV scan copy path, as one pure function the
// renderer uses. `in` = the GPU target's texels (guest size x target scale) =
// the readback and the scaler input; `present` = in x up (MetalFX 2x on the
// TV target) = the presented scan texture.
struct ScanSyncSize {
    uint32_t in_w{}, in_h{}, up{}, present_w{}, present_h{};
};
inline ScanSyncSize scan_sync_size(uint32_t guest_w, uint32_t guest_h, uint32_t target_scale,
                                   uint32_t present_up) {
    ScanSyncSize s;
    s.in_w = guest_w * target_scale;
    s.in_h = guest_h * target_scale;
    s.up = present_up;
    s.present_w = s.in_w * present_up;
    s.present_h = s.in_h * present_up;
    return s;
}
// The synchronous float-target scan copy (NWIIU_SCAN_ASYNC=0): sRGB-encodes
// the readback into an RGBA8 frame of exactly in_w x in_h (the scaler input),
// never the presented size; a short readback leaves the rest zero.
inline std::vector<uint8_t> scan_sync_encode(HostFormat f, uint32_t bytes_per_texel,
                                             const std::vector<uint8_t>& raw,
                                             const ScanSyncSize& size) {
    auto out = encode_raw_to_srgb_rgba8(
        f, bytes_per_texel, raw.data(),
        scan_readback_texels(size.in_w, size.in_h, 1, raw.size(), bytes_per_texel));
    out.resize(static_cast<size_t>(size.in_w) * size.in_h * 4);
    return out;
}

// heapscan NWIIU_SCAN_COPY_FAST: the same bytes into `out`, reusing its
// storage (no per-frame allocation + zero fill of the whole frame), in
// `bands` slices on the worker pool.
inline void encode_raw_to_srgb_rgba8_into(HostFormat f, uint32_t bytes_per_texel,
                                          const uint8_t* raw, size_t texels,
                                          std::vector<uint8_t>& out, size_t bands) {
    out.resize(texels * 4);
    uint8_t* dst = out.data();
    parallel_bands(texels, bands, [&](size_t b, size_t e) {
        encode_raw_to_srgb_rgba8_range(f, bytes_per_texel, raw, dst, b, e);
    });
}


// pmspeed2 NWIIU_SCAN_COPY_TABLE: copies w x h RGBA8 pixels from `src` using a
// per-pixel byte-offset table (row-major w*h) into rows of `dst_pitch_px`
// pixels. bgra (GX2 format 0x19) swaps R and B like the legacy loop.
inline void scan_apply_offsets(const uint32_t* table, const uint8_t* src,
                               uint8_t* dst, uint32_t w, uint32_t h,
                               uint32_t dst_pitch_px, bool bgra) {
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t* d = dst + static_cast<size_t>(y) * dst_pitch_px * 4;
        const uint32_t* row = table + static_cast<size_t>(y) * w;
        if (bgra) {
            for (uint32_t x = 0; x < w; ++x, d += 4) {
                const uint8_t* q = src + row[x];
                d[0] = q[2];
                d[1] = q[1];
                d[2] = q[0];
                d[3] = q[3];
            }
        } else {
            for (uint32_t x = 0; x < w; ++x, d += 4) {
                std::memcpy(d, src + row[x], 4);
            }
        }
    }
}

// heapscan: rows [y0, y1) of scan_apply_offsets, plus zero fill of the
// pitch padding (x in [w, dst_pitch_px)), i.e. exactly the bytes a zeroed
// scratch + scan_apply_offsets leaves in those rows.
inline void scan_apply_offsets_rows(const uint32_t* table, const uint8_t* src,
                                    uint8_t* dst, uint32_t w, uint32_t y0, uint32_t y1,
                                    uint32_t dst_pitch_px, bool bgra) {
    for (uint32_t y = y0; y < y1; ++y) {
        uint8_t* d = dst + static_cast<size_t>(y) * dst_pitch_px * 4;
        const uint32_t* row = table + static_cast<size_t>(y) * w;
        if (bgra) {
            for (uint32_t x = 0; x < w; ++x, d += 4) {
                const uint8_t* q = src + row[x];
                d[0] = q[2];
                d[1] = q[1];
                d[2] = q[0];
                d[3] = q[3];
            }
        } else {
            for (uint32_t x = 0; x < w; ++x, d += 4) {
                std::memcpy(d, src + row[x], 4);
            }
        }
        if (dst_pitch_px > w) {
            std::memset(d, 0, static_cast<size_t>(dst_pitch_px - w) * 4);
        }
    }
}
inline void scan_apply_offsets_parallel(const uint32_t* table, const uint8_t* src,
                                        uint8_t* dst, uint32_t w, uint32_t h,
                                        uint32_t dst_pitch_px, bool bgra, size_t bands) {
    parallel_bands(h, bands, [&](size_t b, size_t e) {
        scan_apply_offsets_rows(table, src, dst, w, static_cast<uint32_t>(b),
                                static_cast<uint32_t>(e), dst_pitch_px, bgra);
    });
}

}  // namespace nwii::runtime
