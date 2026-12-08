#pragma once

// pmrender steps 5+6: GX2 raster state (depth/stencil, cull, colour write
// mask, viewport, scissor) and GPU clear routing as pure logic. The renderer
// maps these onto SDL_GPU (backend-agnostic: Vulkan or Metal). Gate:
// NWIIU_RASTER_STATE=1 (default off; key 0 = legacy pipeline, bit for bit).
//
// Enum encodings follow the public GX2 headers (WUT): compare functions
// NEVER..ALWAYS = 0..7, stencil ops KEEP,ZERO,REPLACE,INCR,DECR,INVERT,
// INCR_WRAP,DECR_WRAP = 0..7, front face CCW=0/CW=1.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <optional>

namespace nwii::runtime {

inline bool raster_state_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

struct StencilFace {
    uint8_t func{7};
    uint8_t pass{0};
    uint8_t zfail{0};
    uint8_t fail{0};
    bool operator==(const StencilFace&) const = default;
};

struct RasterState {
    bool has_depth{};  // a depth attachment is bound for this draw
    bool depth_test{};
    bool depth_write{};
    uint8_t depth_func{7};
    bool stencil_test{};
    StencilFace front{};
    StencilFace back{};
    uint8_t stencil_compare_mask{0xFF};
    uint8_t stencil_write_mask{0xFF};
    uint8_t cull{};      // 0 none, 1 front, 2 back
    bool cull_all{};     // both faces culled: nothing is rasterised
    bool front_cw{};
    uint8_t color_mask{0xF};
    bool operator==(const RasterState&) const = default;
};

// GX2SetDepthStencilControl(13 args), GX2SetStencilMask(6 args),
// GX2SetPolygonControl(9 args), CB_TARGET_MASK nibble 0, depth buffer bound?
inline RasterState decode_raster_state(
    const std::array<uint32_t, 13>& depth_stencil,
    const std::array<uint32_t, 6>& stencil_mask,
    const std::array<uint32_t, 9>& polygon_control, uint32_t cb_target_mask,
    bool depth_buffer_bound) {
    RasterState state;
    const bool zt = depth_stencil[0] != 0;
    state.depth_test = zt;
    state.depth_write = zt && depth_stencil[1] != 0;  // writes need the test on
    state.depth_func = static_cast<uint8_t>(zt ? depth_stencil[2] & 7u : 7u);
    state.stencil_test = depth_stencil[3] != 0;
    const bool back_separate = depth_stencil[4] != 0;
    state.front = {static_cast<uint8_t>(depth_stencil[5] & 7u),
                   static_cast<uint8_t>(depth_stencil[6] & 7u),
                   static_cast<uint8_t>(depth_stencil[7] & 7u),
                   static_cast<uint8_t>(depth_stencil[8] & 7u)};
    state.back = back_separate
                     ? StencilFace{static_cast<uint8_t>(depth_stencil[9] & 7u),
                                   static_cast<uint8_t>(depth_stencil[10] & 7u),
                                   static_cast<uint8_t>(depth_stencil[11] & 7u),
                                   static_cast<uint8_t>(depth_stencil[12] & 7u)}
                     : state.front;
    // SDL has one compare/write mask for both faces: use the front values.
    state.stencil_compare_mask = static_cast<uint8_t>(stencil_mask[0]);
    state.stencil_write_mask = static_cast<uint8_t>(stencil_mask[1]);
    if (!state.stencil_test) {
        state.front = state.back = StencilFace{};
        state.stencil_write_mask = 0;
        state.stencil_compare_mask = 0xFF;
    }
    state.front_cw = polygon_control[0] != 0;
    const bool cull_front = polygon_control[1] != 0;
    const bool cull_back = polygon_control[2] != 0;
    state.cull_all = cull_front && cull_back;
    state.cull = cull_front ? 1 : (cull_back ? 2 : 0);
    state.color_mask = static_cast<uint8_t>(cb_target_mask & 0xFu);
    // No depth attachment is needed when nothing reads or writes it.
    state.has_depth = depth_buffer_bound &&
                      (state.depth_test || state.stencil_test);
    if (!state.has_depth) {
        state.depth_test = state.depth_write = false;
        state.depth_func = 7;
        state.stencil_test = false;
        state.front = state.back = StencilFace{};
        state.stencil_write_mask = 0;
        state.stencil_compare_mask = 0xFF;
    }
    return state;
}

// Pipeline-key word (bit 63 = "raster state active", so 0 stays the legacy
// pipeline). Round-trips through unpack_raster_key().
inline uint64_t pack_raster_key(const RasterState& s) {
    uint64_t k = uint64_t{1} << 63;
    k |= s.has_depth ? 1u : 0u;
    k |= uint64_t{s.depth_test} << 1;
    k |= uint64_t{s.depth_write} << 2;
    k |= uint64_t{s.depth_func & 7u} << 3;
    k |= uint64_t{s.stencil_test} << 6;
    const auto face = [&](const StencilFace& f, unsigned shift) {
        k |= uint64_t{f.func & 7u} << shift;
        k |= uint64_t{f.pass & 7u} << (shift + 3);
        k |= uint64_t{f.zfail & 7u} << (shift + 6);
        k |= uint64_t{f.fail & 7u} << (shift + 9);
    };
    face(s.front, 7);
    face(s.back, 19);
    k |= uint64_t{s.cull & 3u} << 31;
    k |= uint64_t{s.front_cw} << 33;
    k |= uint64_t{s.color_mask & 0xFu} << 34;
    k |= uint64_t{s.stencil_compare_mask} << 40;
    k |= uint64_t{s.stencil_write_mask} << 48;
    return k;
}

// NWIIU_ALPHA_FOLD: bit 56 of the raster key = "this draw's alpha test is
// off (or ALWAYS)"; the pipeline then folds the alpha-test discard away.
inline constexpr uint64_t kRasterKeyAlphaOff = uint64_t{1} << 56;
// tphd-ingame NWIIU_PRIM_LINES: bit 57 of the raster key = "line list
// pipeline" (0 = triangle list, every existing key). Carried through the
// pipeline key, the journal and the prewarm like the other raster bits.
inline constexpr uint64_t kRasterKeyLines = uint64_t{1} << 57;
constexpr bool raster_key_lines(uint64_t key) { return (key & kRasterKeyLines) != 0; }
constexpr bool alpha_test_folds(bool valid, uint32_t enable, uint32_t func) {
    return !(valid && enable != 0 && func <= 7) || func == 7;
}

inline std::optional<RasterState> unpack_raster_key(uint64_t k) {
    if ((k >> 63) == 0) {
        return std::nullopt;
    }
    RasterState s;
    s.has_depth = (k & 1u) != 0;
    s.depth_test = ((k >> 1) & 1u) != 0;
    s.depth_write = ((k >> 2) & 1u) != 0;
    s.depth_func = static_cast<uint8_t>((k >> 3) & 7u);
    s.stencil_test = ((k >> 6) & 1u) != 0;
    const auto face = [&](unsigned shift) {
        return StencilFace{static_cast<uint8_t>((k >> shift) & 7u),
                           static_cast<uint8_t>((k >> (shift + 3)) & 7u),
                           static_cast<uint8_t>((k >> (shift + 6)) & 7u),
                           static_cast<uint8_t>((k >> (shift + 9)) & 7u)};
    };
    s.front = face(7);
    s.back = face(19);
    s.cull = static_cast<uint8_t>((k >> 31) & 3u);
    s.front_cw = ((k >> 33) & 1u) != 0;
    s.color_mask = static_cast<uint8_t>((k >> 34) & 0xFu);
    s.stencil_compare_mask = static_cast<uint8_t>((k >> 40) & 0xFFu);
    s.stencil_write_mask = static_cast<uint8_t>((k >> 48) & 0xFFu);
    return s;
}

// GX2 compare function / stencil op -> SDL_GPU enum value (SDL lists INVALID
// first, then the same order as GX2, so it is +1). Pure so it is testable
// without SDL; the GPU glue static_casts the result.
constexpr uint32_t sdl_compare_op_value(uint8_t gx2_func) {
    return static_cast<uint32_t>(gx2_func & 7u) + 1u;
}
constexpr uint32_t sdl_stencil_op_value(uint8_t gx2_op) {
    return static_cast<uint32_t>(gx2_op & 7u) + 1u;
}

// ---- viewport / scissor ----------------------------------------------------

struct Rect {
    float x{}, y{}, w{}, h{};
    bool operator==(const Rect&) const = default;
};

// GX2SetViewport(x, y, w, h, nearZ, farZ), pixels from the top-left. Returns
// nullopt when the viewport is unset/degenerate or covers the whole target
// (then the SDL default is already exact).
struct ViewportDraw {
    Rect rect;
    float min_depth{0.0f};
    float max_depth{1.0f};
    bool operator==(const ViewportDraw&) const = default;
};
inline std::optional<ViewportDraw> decode_viewport(
    bool valid, const std::array<uint32_t, 6>& args, uint32_t target_w,
    uint32_t target_h) {
    if (!valid) {
        return std::nullopt;
    }
    ViewportDraw v;
    v.rect = {std::bit_cast<float>(args[0]), std::bit_cast<float>(args[1]),
              std::bit_cast<float>(args[2]), std::bit_cast<float>(args[3])};
    float n = std::bit_cast<float>(args[4]);
    float f = std::bit_cast<float>(args[5]);
    if (!(v.rect.w > 0.0f) || !(v.rect.h > 0.0f)) {
        return std::nullopt;
    }
    if (!(n >= 0.0f && n <= 1.0f)) n = 0.0f;
    if (!(f >= 0.0f && f <= 1.0f)) f = 1.0f;
    v.min_depth = std::min(n, f);
    v.max_depth = std::max(n, f);
    // pmfix2: SDL_GPU asserts when the viewport leaves the render target
    // (Latte just clips). Clamp the rectangle to the target.
    {
        const float tw = static_cast<float>(target_w);
        const float th = static_cast<float>(target_h);
        float x0 = std::max(v.rect.x, 0.0f), y0 = std::max(v.rect.y, 0.0f);
        float x1 = std::min(v.rect.x + v.rect.w, tw);
        float y1 = std::min(v.rect.y + v.rect.h, th);
        if (!(x1 > x0) || !(y1 > y0)) {
            return std::nullopt;
        }
        v.rect = {x0, y0, x1 - x0, y1 - y0};
    }
    if (v.rect.x == 0.0f && v.rect.y == 0.0f &&
        v.rect.w == static_cast<float>(target_w) &&
        v.rect.h == static_cast<float>(target_h) && v.min_depth == 0.0f &&
        v.max_depth == 1.0f) {
        return std::nullopt;
    }
    return v;
}

struct ScissorDraw {
    int32_t x{}, y{}, w{}, h{};
    bool operator==(const ScissorDraw&) const = default;
};
// GX2SetScissor(x, y, w, h): clamped to the target; nullopt = full target.
// An empty clamped rectangle returns w=h=0 (the draw is skipped).
inline std::optional<ScissorDraw> decode_scissor(
    bool valid, const std::array<uint32_t, 4>& args, uint32_t target_w,
    uint32_t target_h) {
    if (!valid) {
        return std::nullopt;
    }
    const int64_t x = static_cast<int32_t>(args[0]);
    const int64_t y = static_cast<int32_t>(args[1]);
    const int64_t w = static_cast<int32_t>(args[2]);
    const int64_t h = static_cast<int32_t>(args[3]);
    if (w <= 0 || h <= 0) {
        return ScissorDraw{0, 0, 0, 0};
    }
    const int64_t x0 = std::clamp<int64_t>(x, 0, target_w);
    const int64_t y0 = std::clamp<int64_t>(y, 0, target_h);
    const int64_t x1 = std::clamp<int64_t>(x + w, 0, target_w);
    const int64_t y1 = std::clamp<int64_t>(y + h, 0, target_h);
    if (x0 == 0 && y0 == 0 && x1 == target_w && y1 == target_h) {
        return std::nullopt;
    }
    return ScissorDraw{static_cast<int32_t>(x0), static_cast<int32_t>(y0),
                       static_cast<int32_t>(std::max<int64_t>(0, x1 - x0)),
                       static_cast<int32_t>(std::max<int64_t>(0, y1 - y0))};
}

// Latte clip space: z in [-w, w] unless half-Z is set (z in [0, w]). SDL_GPU
// (Vulkan and Metal) clips z to [0, w], so GL-style shaders get
// z' = (z + w) / 2 through the last vertex uniform vector `zm` (zm.x = 1).
constexpr float vertex_zmode_value(bool half_z) { return half_z ? 0.0f : 1.0f; }

// ---- depth clears ----------------------------------------------------------

constexpr uint32_t kClearDepth = 1;
constexpr uint32_t kClearStencil = 2;

struct DepthClear {
    bool depth{};
    bool stencil{};
    float depth_value{1.0f};
    uint8_t stencil_value{};
    bool pending() const { return depth || stencil; }
    bool operator==(const DepthClear&) const = default;
};

// GX2ClearDepthStencilEx / ClearBuffersEx flags: 1 depth, 2 stencil, 3 both.
inline DepthClear decode_depth_clear(float depth, uint32_t stencil,
                                     uint32_t flags) {
    DepthClear c;
    c.depth = (flags & kClearDepth) != 0;
    c.stencil = (flags & kClearStencil) != 0;
    c.depth_value = std::isfinite(depth) ? std::clamp(depth, 0.0f, 1.0f) : 1.0f;
    c.stencil_value = static_cast<uint8_t>(stencil);
    return c;
}

// Clears recorded before the next draw merge: the newer clear wins per
// aspect, an aspect it does not touch keeps the older pending one.
inline DepthClear merge_depth_clear(const DepthClear& older,
                                    const DepthClear& newer) {
    DepthClear r = older;
    if (newer.depth) {
        r.depth = true;
        r.depth_value = newer.depth_value;
    }
    if (newer.stencil) {
        r.stencil = true;
        r.stencil_value = newer.stencil_value;
    }
    return r;
}

// A depth texture the GPU has just created holds undefined data: it starts as
// a pending full clear (depth 1, stencil 0) before the first use.
inline DepthClear fresh_depth_clear() { return {true, true, 1.0f, 0}; }

// Clear routing for a colour/depth clear request.
enum class ClearRoute : uint8_t {
    guest_fill,   // fill guest RAM (surface not GPU-resident, gate off)
    gpu_deferred, // deferred GPU clear; the RAM fill is skipped
};
constexpr ClearRoute route_clear(bool gate_on, bool gpu_valid) {
    return gate_on && gpu_valid ? ClearRoute::gpu_deferred
                                : ClearRoute::guest_fill;
}

}  // namespace nwii::runtime
