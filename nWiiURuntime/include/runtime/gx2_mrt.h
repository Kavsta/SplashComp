#pragma once

// pmfix F1: which colour buffers a draw really writes (gate NWIIU_MRT_ACTIVE,
// default off). Pure logic, no GPU types.
//
// Before: every colour buffer slot 1..7 that was ever bound stayed attached to
// every later draw, so a full-screen lighting pass that samples the G-buffers
// had them attached as render targets too, shaders exporting only colour 0
// left attachments 1..n undefined, and shadow-map passes got 1280x720
// attachments from the previous frame.
// Now: buffer i is active only when it is bound AND the pixel shader exports
// colour i AND nibble i of CB_TARGET_MASK is non-zero (the same three-way
// intersection Cemu uses: Latte render target setup, GetActiveColorBufferMask).
// Inactive slots below the highest active one stay attached with a zero write
// mask (the pass needs a gap-free attachment list); slots above it are dropped.

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace nwii::runtime {

constexpr unsigned kMrtMaxTargets = 8;

inline bool mrt_active_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

// Bit i set: colour buffer i is bound, exported by the shader, and its
// CB_TARGET_MASK nibble is non-zero.
constexpr uint8_t active_color_mask(uint8_t bound_mask, uint8_t shader_output_mask,
                                    uint32_t cb_target_mask) {
    uint8_t result = 0;
    for (unsigned i = 0; i < kMrtMaxTargets; ++i) {
        const bool nibble = ((cb_target_mask >> (4 * i)) & 0xFu) != 0;
        if (((bound_mask >> i) & 1u) != 0 &&
            ((shader_output_mask >> i) & 1u) != 0 && nibble) {
            result |= static_cast<uint8_t>(1u << i);
        }
    }
    return result;
}

// CB_COLOR_CONTROL.SPECIAL_OP 1 disables all colour writes while
// depth and stencil operations remain active.
constexpr bool gx2_color_writes_enabled(uint32_t cb_color_control) {
    return ((cb_color_control >> 4) & 7u) != 1u;
}

// RGBA write-enable bits of target i (CB_TARGET_MASK nibble i).
constexpr uint8_t target_write_mask(uint32_t cb_target_mask, unsigned i) {
    return i < kMrtMaxTargets
               ? static_cast<uint8_t>((cb_target_mask >> (4 * i)) & 0xFu)
               : uint8_t{0};
}

struct MrtPlan {
    uint8_t active{};                          // active_color_mask result
    uint8_t count{1};                          // attachments to bind (>= 1)
    std::array<uint8_t, kMrtMaxTargets> write_mask{};  // per attachment
    bool operator==(const MrtPlan&) const = default;
};

// Attachment list for one draw. Always at least one attachment (colour 0, with
// a zero write mask when it is not active: a depth-only draw).
constexpr MrtPlan plan_mrt(uint8_t bound_mask, uint8_t shader_output_mask,
                           uint32_t cb_target_mask) {
    MrtPlan plan;
    plan.active = active_color_mask(bound_mask, shader_output_mask, cb_target_mask);
    unsigned highest = 0;
    for (unsigned i = 0; i < kMrtMaxTargets; ++i) {
        if (((plan.active >> i) & 1u) != 0) {
            highest = i;
        }
    }
    plan.count = static_cast<uint8_t>(highest + 1);
    for (unsigned i = 0; i < plan.count; ++i) {
        plan.write_mask[i] = ((plan.active >> i) & 1u) != 0
                                 ? target_write_mask(cb_target_mask, i)
                                 : uint8_t{0};
    }
    return plan;
}

// Per-target write masks of attachments 1..7 packed as nibbles (bit 31 set =
// per-target masks in use, 0 = legacy: every target takes target 0's mask).
constexpr uint32_t pack_mrt_write_masks(const MrtPlan& plan) {
    uint32_t packed = 0x80000000u;
    for (unsigned i = 1; i < kMrtMaxTargets; ++i) {
        packed |= static_cast<uint32_t>(plan.write_mask[i] & 0xFu) << (4 * (i - 1));
    }
    return packed;
}

constexpr uint8_t packed_write_mask(uint32_t packed, uint8_t target0_mask,
                                    unsigned i) {
    if (i == 0 || (packed >> 31) == 0) {
        return target0_mask;
    }
    return static_cast<uint8_t>((packed >> (4 * (i - 1))) & 0xFu);
}

// ---- per-target blend state (pmfix3, gate NWIIU_MRT_BLEND) ------------------
// Latte has one CB_BLENDn_CONTROL word per colour target and one enable bit
// per target in CB_COLOR_CONTROL bits 8..15. Packed word for the pipeline key:
// bit 31 = blending enabled, bit 30 = per-target state in use (0 = legacy: the
// target takes target 0's state), bits 0..29 = the CB_BLEND control word.
struct TargetBlend {
    bool enabled{};
    uint32_t word{};  // CB_BLENDn_CONTROL & 0x3FFFFFFF
    bool operator==(const TargetBlend&) const = default;
};

// ---- ROP3 logic ops as blend equations (tphd-ingame, gate NWIIU_ROP_BLEND) --
// CB_COLOR_CONTROL bits 16..23 = ROP3 (0xCC copy). Metal, and so SDL_GPU on
// either backend, has no logic op (Cemu on macOS: "LogicOp not supported",
// drawn as copy). When every source channel is all-zeros or all-ones (mask
// passes: Twilight Princess HD ORs its shadow casters, one colour channel per
// caster group, into one texture) OR equals MAX and AND equals MIN exactly,
// whatever the destination holds (x | 0 = max(x, 0), x | 1s = max(x, 1s)).
// Returns the legacy pipeline blend word (bit 31 = on, ONE/ONE, op MAX/MIN,
// alpha follows colour) that stands in for the logic op, or `blend_word`
// unchanged for copy, other ROPs, or when the draw blends anyway.
constexpr uint32_t kRop3Copy = 0xCC, kRop3Or = 0xEE, kRop3And = 0x88;
constexpr uint32_t rop3_of(uint32_t cb_color_control) { return (cb_color_control >> 16) & 0xFFu; }
constexpr uint32_t rop_blend_word(uint32_t cb_color_control, uint32_t blend_word) {
    if ((blend_word & 0x80000000u) != 0) {
        return blend_word;
    }
    const uint32_t rop = rop3_of(cb_color_control);
    constexpr uint32_t one = 1, op_min = 2, op_max = 3;
    if (rop == kRop3Or) {
        return 0x80000000u | one | (op_max << 5) | (one << 8);
    }
    if (rop == kRop3And) {
        return 0x80000000u | one | (op_min << 5) | (one << 8);
    }
    return blend_word;
}

// `set_mask` bit i = the game wrote CB_BLENDi_CONTROL; an unwritten target
// falls back to target 0's word.
constexpr TargetBlend target_blend(uint32_t cb_color_control,
                                   const std::array<uint32_t, kMrtMaxTargets>& words,
                                   uint8_t set_mask, unsigned i) {
    const uint32_t word = ((set_mask >> i) & 1u) != 0 ? words[i] : words[0];
    return {((cb_color_control >> (8 + i)) & 1u) != 0, word & 0x3FFFFFFFu};
}

constexpr uint32_t pack_target_blend(const TargetBlend& b) {
    return 0x40000000u | (b.enabled ? 0x80000000u : 0u) | (b.word & 0x3FFFFFFFu);
}

// Pipeline-key words for targets 1..7 (index i-1). All zero when the gate is
// off or only one target is attached.
constexpr std::array<uint32_t, kMrtMaxTargets - 1> pack_mrt_blend(
    uint32_t cb_color_control, const std::array<uint32_t, kMrtMaxTargets>& words,
    uint8_t set_mask, unsigned attachment_count) {
    std::array<uint32_t, kMrtMaxTargets - 1> out{};
    for (unsigned i = 1; i < kMrtMaxTargets && i < attachment_count; ++i) {
        out[i - 1] = pack_target_blend(target_blend(cb_color_control, words, set_mask, i));
    }
    return out;
}

// Blend word of attachment i for the pipeline: the legacy word (bit 31 =
// enabled, bits 0..29 control) of target 0 when `packed` is 0 or i == 0.
constexpr uint32_t unpack_target_blend(uint32_t packed, uint32_t legacy_word) {
    if ((packed & 0x40000000u) == 0) {
        return legacy_word;
    }
    return (packed & 0x80000000u) | (packed & 0x3FFFFFFFu);
}

// Pixel-shader output mask from the exports a program contains, kept as a
// pure helper so the renderer can use it for programs it only knows as bytes
// (translations loaded from the shader cache carry no program). See
// latte_pixel_output_mask in latte_shader.h.

// ---- depth as texture (F2, gate NWIIU_DEPTH_SAMPLE_FIX) -------------------

enum class DepthSamplePath : uint8_t {
    ram_upload,    // no GPU depth surface exists: static upload from guest RAM
    gpu_bind,      // bind the GPU depth texture itself
    gpu_snapshot,  // GPU copy first: the same surface is this draw's attachment
};

// `has_gpu_entry`: a GPU depth surface was rendered for the sampled image.
// `is_current_attachment`: it is the depth attachment of the draw being
// resolved (decided from the current draw's state, not the previous draw's).
// Never falls back to RAM while a GPU entry exists.
constexpr DepthSamplePath depth_sample_path(bool fix_on, bool has_gpu_entry,
                                            bool is_current_attachment,
                                            bool legacy_matches_bound) {
    if (!has_gpu_entry) {
        return DepthSamplePath::ram_upload;
    }
    if (!fix_on) {
        // legacy: stale previous-draw binding decides, then RAM
        return legacy_matches_bound ? DepthSamplePath::ram_upload
                                    : DepthSamplePath::gpu_bind;
    }
    return is_current_attachment ? DepthSamplePath::gpu_snapshot
                                 : DepthSamplePath::gpu_bind;
}

// One guest depth descriptor can back differently sized GPU attachments.
// A 512x512 effect pass may bind the same descriptor as the 1280x720 scene,
// so matching the descriptor alone can copy or sample the smaller attachment.
constexpr bool depth_entry_matches(bool fix_on, uint32_t entry_image,
                                   std::array<uint32_t, 2> descriptor_size,
                                   std::array<uint32_t, 2> attachment_size,
                                   uint32_t sampled_image,
                                   std::array<uint32_t, 2> sampled_size) {
    return entry_image == sampled_image &&
           (!fix_on || (descriptor_size == sampled_size &&
                        attachment_size == sampled_size));
}

// GX2ConvertDepthBufferToTextureSurface on GPU: needs a GPU depth source of
// the same size as the destination texture and no mip/slice arguments.
constexpr bool depth_copy_possible(bool gate_on, bool has_gpu_source,
                                   uint32_t src_w, uint32_t src_h,
                                   uint32_t dst_w, uint32_t dst_h,
                                   uint32_t sub_resource_args) {
    return gate_on && has_gpu_source && src_w == dst_w && src_h == dst_h &&
           sub_resource_args == 0;
}

// pmfix NWIIU_VTX_INT=1: Latte vertex fetch NUM_FORMAT 1 = INT delivers the
// integer itself in the register (shaders then use integer ALU ops on it,
// e.g. skinning bone indices), 0 = NORM and 2 = SCALED deliver a float.
// The renderer expands narrow formats to float4 on the CPU; for INT it must
// store the int32 bit pattern, not float(value).
inline bool vtx_int_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}
constexpr bool vertex_attr_is_int(bool gate_on, uint32_t num_format) {
    return gate_on && num_format == 1;
}

// Source tag printed by NWIIU_VISUAL_TRACE per sampler.
enum class TexSource : uint8_t {
    static_upload, rt_bind, rt_gpucopy, rt_cpucopy, depth_gpu,
    depth_ram_fallback, null_texture,
};
constexpr std::string_view tex_source_name(TexSource s) {
    switch (s) {
    case TexSource::static_upload: return "static";
    case TexSource::rt_bind: return "rt-bind";
    case TexSource::rt_gpucopy: return "rt-gpucopy";
    case TexSource::rt_cpucopy: return "rt-cpucopy";
    case TexSource::depth_gpu: return "depth";
    case TexSource::depth_ram_fallback: return "depth-RAM-FALLBACK";
    case TexSource::null_texture: return "null";
    }
    return "?";
}

// GX2 hardware format of the depth surfaces Color Splash samples (D24S8,
// 0x11); the decoder in the renderer only reads this one from guest RAM.
constexpr bool gx2_is_depth_format(uint32_t format) {
    return (format & 0x3Fu) == 0x11;
}


// wwhd2 NWIIU_TEX_R16=1: GX2 surface format 0x05 (UNORM_R16) sampled textures
// (Wind Waker HD title backdrop/cloud) are decoded to the R8 -> red path
// instead of a fallback draw. 16-bit big-endian value -> nearest 8-bit.
inline bool tex_r16_enabled(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}
constexpr uint8_t unorm16_to_8(uint8_t hi, uint8_t lo) {
    const uint32_t v = (static_cast<uint32_t>(hi) << 8) | lo;
    return static_cast<uint8_t>((v * 255u + 32767u) / 65535u);
}
}  // namespace nwii::runtime
