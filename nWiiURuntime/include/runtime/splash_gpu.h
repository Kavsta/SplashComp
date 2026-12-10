#pragma once

#include "runtime/frame_cost.h"
#include "runtime/gpu_time.h"
#include "runtime/compile_progress.h"
#include "runtime/env_parse.h"
#include "runtime/gx2_mrt.h"
#include "runtime/gx2_poly_offset.h"
#include "runtime/gx2_format.h"
#include "runtime/res_scale.h"
#include "runtime/gx2_sampler.h"
#include "runtime/gx2_raster_state.h"
#include "runtime/gpu_stream.h"
#include "runtime/gpu_pass_trace.h"
#include "runtime/gpu_submit.h"
#include "runtime/resident_geometry.h"
#include "runtime/resident_slab.h"
#include "runtime/tex_upload_batch.h"
#include "runtime/latte_shader.h"
#include "runtime/msl_convert.h"
#include "runtime/shader_async.h"
#include "runtime/shader_cache.h"
#include "runtime/shader_optimizer.h"

#include <memory>
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace nwii::runtime {

class SplashGpu {
public:
    void stage_settings(bool reuse, bool trace, uint32_t swap,
                        bool resident = false) {
        if (stage_reuse_ != reuse) vertex_stage_cache_.clear();
        if (resident_reuse_ != resident) resident_vertices_.clear();
        if (trace && !stage_trace_) stage_trace_batches_ = 0;
        stage_reuse_ = reuse; stage_trace_ = trace; stage_swap_ = swap;
        resident_reuse_ = resident;
    }
    void stage_frame_end() {
        // gbuf NWIIU_BATCH_PASS_ALIGN: a due batch never carries into the next frame.
        if (const char* why = gate_.at_frame_end()) flush(why);
        if (++gb_frames_ == 30) {
            if (copy_dedup_on()) {
                std::fprintf(stderr, "COPY-DEDUP swap=%u frames=30 skipped=%llu\n", stage_swap_,
                             (unsigned long long)copy_dedup_skipped_);
                copy_dedup_skipped_ = 0;
            }
            if (loadstore_on() || pass_align_cap() != 0 || ptrace_range_.on) {
                std::string why;
                for (const auto& [k, v] : flush_why_count_) {
                    why += ' ' + k + '=' + std::to_string(v);
                }
                std::fprintf(stderr, "GPU-FLUSH-WHY swap=%u frames=30%s\n", stage_swap_, why.c_str());
            }
            if (loadstore_on()) {
                std::fprintf(stderr,
                             "RT-LOADSTORE swap=%u frames=30 passes=%llu color_att=%llu "
                             "color_dontcare=%llu depth_att=%llu depth_dontcare=%llu "
                             "stencil_dontcare=%llu\n",
                             stage_swap_, (unsigned long long)ls_.passes,
                             (unsigned long long)ls_.color_att, (unsigned long long)ls_.color_dc,
                             (unsigned long long)ls_.depth_att, (unsigned long long)ls_.depth_dc,
                             (unsigned long long)ls_.stencil_dc);
            }
            gb_frames_ = 0;
            ls_ = {};
            flush_why_count_.clear();
        }
        if (stage_reuse_ || stage_trace_ || resident_reuse_) {
            if (++stage_report_frames_ == 30) {
                const auto& v = vertex_stage_cache_.stats;
                std::fprintf(stderr, "GPU-STAGE swap=%u reuse=%u frames=30 batches=%llu draws=%llu passes=%llu uploaded=%llu vertex_requested=%llu repeated=%llu saved=%llu hits=%llu misses=%llu\n",
                    stage_swap_, stage_reuse_, (unsigned long long)stage_batches_,
                    (unsigned long long)stage_draws_, (unsigned long long)stage_passes_,
                    (unsigned long long)stage_uploaded_, (unsigned long long)v.requested,
                    (unsigned long long)v.repeated, (unsigned long long)v.saved,
                    (unsigned long long)v.hits, (unsigned long long)v.misses);
                const auto& r = resident_vertices_.stats;
                std::fprintf(stderr, "GPU-RESIDENT swap=%u enabled=%u frames=30 requested=%llu saved=%llu hits=%llu misses=%llu bypasses=%llu evictions=%llu bytes=%zu entries=%zu\n",
                    stage_swap_, resident_reuse_, (unsigned long long)r.requested,
                    (unsigned long long)r.saved, (unsigned long long)r.hits,
                    (unsigned long long)r.misses, (unsigned long long)r.bypasses,
                    (unsigned long long)r.evictions, resident_vertices_.bytes(),
                    resident_vertices_.size());
                if (slab_cfg_.on) {
                    // pm30: slab memory vs what the entries use; dedicated = entries
                    // outside slabs (too large / over the slab cap), page-rounded.
                    const auto& a = slab_pool_ ? slab_pool_->alloc.stats : rslab::Stats{};
                    std::fprintf(stderr, "GPU-RESIDENT-SLAB swap=%u slabs=%zu slab_mb=%.2f used_mb=%.2f dedicated=%llu dedicated_mb=%.2f created=%llu released=%llu too_large=%llu over_cap=%llu\n",
                        stage_swap_, slab_pool_ ? slab_pool_->alloc.live_slabs() : size_t{0},
                        (slab_pool_ ? slab_pool_->alloc.live_bytes() : 0) / 1048576.0,
                        (slab_pool_ ? slab_pool_->alloc.used_bytes() : 0) / 1048576.0,
                        (unsigned long long)(slab_pool_ ? slab_pool_->dedicated : 0),
                        (slab_pool_ ? slab_pool_->dedicated_bytes : 0) / 1048576.0,
                        (unsigned long long)a.slabs_created, (unsigned long long)a.slabs_released,
                        (unsigned long long)a.too_large, (unsigned long long)a.over_cap);
                }
                std::fprintf(stderr, "GPU-FLUSH-COST swap=%u frames=30 plan_ms=%.3f upload_ms=%.3f encode_ms=%.3f submit_ms=%.3f\n",
                    stage_swap_, flush_cost_.plan, flush_cost_.upload,
                    flush_cost_.encode, flush_cost_.submit);
                stage_report_frames_=0;stage_batches_=stage_draws_=stage_passes_=stage_uploaded_=0;
                vertex_stage_cache_.stats={};
                resident_vertices_.stats={};flush_cost_={};
            }
        } else {
            stage_report_frames_=0;stage_batches_=stage_draws_=stage_passes_=stage_uploaded_=0;
            vertex_stage_cache_.stats={};
            resident_vertices_.stats={};flush_cost_={};
        }
        stage_batch_in_frame_=0;
    }

    struct Texture {
        SDL_GPUTexture* handle{};
        uint32_t width{};
        uint32_t height{};
        HostFormat format{HostFormat::rgba8};
        uint8_t levels{1};  // pmvisual: >1 = GPU-generated mip chain
        // pmload NWIIU_RES_SCALE: the GPU texture is width*scale x height*scale;
        // width/height stay the GUEST size everywhere else in the renderer.
        uint8_t scale{1};
    };

    // Optional per-draw extras (pmfmt): colour targets 1..N for MRT passes
    // and one sampler per pixel sampler slot (nullptr = the default one).
    struct DrawExtras {
        std::span<const Texture> mrt;
        std::span<SDL_GPUSampler* const> ps_samplers;
    };

    static SDL_GPUTextureFormat sdl_format(HostFormat f) {
        switch (f) {
        case HostFormat::rgba8_srgb: return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM_SRGB;
        case HostFormat::rgba8_snorm: return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_SNORM;
        case HostFormat::r8: return SDL_GPU_TEXTUREFORMAT_R8_UNORM;
        case HostFormat::rg8: return SDL_GPU_TEXTUREFORMAT_R8G8_UNORM;
        case HostFormat::r8_snorm: return SDL_GPU_TEXTUREFORMAT_R8_SNORM;
        case HostFormat::rg8_snorm: return SDL_GPU_TEXTUREFORMAT_R8G8_SNORM;
        case HostFormat::r16: return SDL_GPU_TEXTUREFORMAT_R16_UNORM;
        case HostFormat::rg16: return SDL_GPU_TEXTUREFORMAT_R16G16_UNORM;
        case HostFormat::rgba16: return SDL_GPU_TEXTUREFORMAT_R16G16B16A16_UNORM;
        case HostFormat::r16f: return SDL_GPU_TEXTUREFORMAT_R16_FLOAT;
        case HostFormat::rg16f: return SDL_GPU_TEXTUREFORMAT_R16G16_FLOAT;
        case HostFormat::rgba16f: return SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
        case HostFormat::r32f: return SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
        case HostFormat::rg32f: return SDL_GPU_TEXTUREFORMAT_R32G32_FLOAT;
        case HostFormat::rgba32f: return SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT;
        case HostFormat::r11g11b10f: return SDL_GPU_TEXTUREFORMAT_R11G11B10_UFLOAT;
        case HostFormat::rgb10a2: return SDL_GPU_TEXTUREFORMAT_R10G10B10A2_UNORM;
        default: return SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        }
    }
    static uint8_t texel_bytes(HostFormat f) {
        switch (f) {
        case HostFormat::r8: return 1;
        case HostFormat::rg8: case HostFormat::rg8_snorm: case HostFormat::r16:
        case HostFormat::r16f: return 2;
        case HostFormat::r8_snorm: return 1;
        case HostFormat::rg16: case HostFormat::rg16f: case HostFormat::r32f:
        case HostFormat::r11g11b10f: case HostFormat::rgb10a2: return 4;
        case HostFormat::rgba16: case HostFormat::rgba16f:
        case HostFormat::rg32f: return 8;
        case HostFormat::rgba32f: return 16;
        default: return 4;
        }
    }
    // Full mip chain length of a width x height image (pmvisual).
    static uint32_t mip_levels_for(uint32_t width, uint32_t height) {
        uint32_t levels = 1;
        for (uint32_t size = std::max(width, height); size > 1; size >>= 1) {
            ++levels;
        }
        return levels;
    }
    static bool is_rgba8_family(HostFormat f) {
        return f == HostFormat::rgba8 || f == HostFormat::rgba8_srgb ||
               f == HostFormat::rgba8_snorm;
    }

    // Sampler for a decoded GX2 sampler (cached per distinct state).
    SDL_GPUSampler* sampler_for(const Gx2SamplerDesc& d) {
        const uint64_t key = sampler_key(d);
        std::lock_guard lock(sampler_mutex_);
        if (const auto found = samplers_.find(key); found != samplers_.end()) {
            return found->second;
        }
        const auto address = [](SamplerClamp c) {
            switch (sampler_address(c)) {
            case SamplerAddress::repeat: return SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
            case SamplerAddress::mirrored_repeat:
                return SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT;
            default: return SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
            }
        };
        SDL_GPUSamplerCreateInfo info{};
        info.min_filter = d.min_linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
        info.mag_filter = d.mag_linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
        info.mipmap_mode = d.mip_filter == 2 ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR
                                             : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        info.address_mode_u = address(d.clamp_x);
        info.address_mode_v = address(d.clamp_y);
        info.address_mode_w = address(d.clamp_z);
        info.mip_lod_bias = d.lod_bias;
        info.min_lod = d.min_lod;
        info.max_lod = d.mip_filter == 0 ? d.min_lod : d.max_lod;
        if (d.max_aniso != 0) {
            info.enable_anisotropy = true;
            info.max_anisotropy =
                static_cast<float>(1u << std::min<uint32_t>(d.max_aniso, 4u));
        }
        auto* sampler = SDL_CreateGPUSampler(device_, &info);
        if (sampler == nullptr) {
            return nullptr;  // caller keeps the default sampler
        }
        samplers_.emplace(key, sampler);
        return sampler;
    }

    struct VertexStream {
        uint32_t location{};
        SDL_GPUVertexElementFormat format{};
        uint32_t pitch{};
        std::vector<uint8_t> data;
        // pmgmem NWIIU_VTX_VIEW: when set, the bytes live in the vertex
        // cache entry and `data` stays empty.
        std::shared_ptr<const std::vector<uint8_t>> view;
        std::span<const uint8_t> bytes() const {
            return view != nullptr ? std::span<const uint8_t>(*view)
                                   : std::span<const uint8_t>(data);
        }
    };

    struct RectVertex {
        std::array<uint32_t, 4> position{};
        std::array<uint32_t, 4> varying{};
    };

    using RectQuad = std::array<RectVertex, 4>;

    // pmrender (NWIIU_RASTER_STATE=1): per-draw raster state. `key` is the
    // pipeline-key word (gx2_raster_state.h), `depth` the attachment when the
    // key has one; the pass applies `clear` as its load op.
    struct Raster {
        uint64_t key{};
        Texture depth{};
        DepthClear clear{};
        std::optional<ViewportDraw> viewport;
        std::optional<ScissorDraw> scissor;
        uint8_t stencil_ref{};
        // pmfix F1 (NWIIU_MRT_ACTIVE): packed per-target write masks of
        // attachments 1..7 (gx2_mrt.h pack_mrt_write_masks), 0 = legacy.
        uint32_t mrt_masks{};
        // pmfix3 (NWIIU_MRT_BLEND): packed blend words of attachments 1..7
        // (gx2_mrt.h pack_mrt_blend), all 0 = legacy (target 0's state).
        std::array<uint32_t, 7> mrt_blend{};
    };

    explicit SplashGpu(bool optimize_fragments = spirvopt::enabled())
        : optimize_fragments_(optimize_fragments && spirvopt::available()) {
        backend_ = msl::selected_backend();
        device_ = backend_ == msl::Backend::metal
                      ? SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_MSL, true,
                                            "metal")
                      : SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, true,
                                            "vulkan");
        if (device_ == nullptr) {
            fail("SDL_CreateGPUDevice");
        }
        // proof line: which SDL_GPU driver really runs (vulkan = MoltenVK on macOS)
        std::fprintf(stderr, "GPU-DEVICE driver=%s backend=%s (NWIIU_GPU_BACKEND=metal|vulkan)\n",
                     SDL_GetGPUDeviceDriver(device_), msl::backend_name(backend_));
        if (const char* warning = stream::pass_align_regs_warning(
                gpu_batch_mode() == 2 ? pass_align_cap() : 0,
                backend_ == msl::Backend::metal, msl::scalar_regs_enabled())) {
            std::fprintf(stderr, "%s\n", warning);
        }
        // pm-mfx: tools/sdl-patched exposes the Metal handles as device
        // properties; stock SDL has none (proof line for the vendored build).
        {
            const SDL_PropertiesID props = SDL_GetGPUDeviceProperties(device_);
            metal_device_ = SDL_GetPointerProperty(props, "SDL.gpu.device.metal.device", nullptr);
            metal_queue_ =
                SDL_GetPointerProperty(props, "SDL.gpu.device.metal.command_queue", nullptr);
            metal_texture_fn_ = reinterpret_cast<void* (*)(SDL_GPUTexture*)>(
                SDL_GetPointerProperty(props, "SDL.gpu.device.metal.texture_handle_fn", nullptr));
            const bool patched =
                metal_device_ != nullptr && metal_queue_ != nullptr && metal_texture_fn_ != nullptr;
            if (!patched) {
                metal_device_ = metal_queue_ = nullptr;
                metal_texture_fn_ = nullptr;
            }
            std::fprintf(stderr, "SDL-METAL-HANDLES patched=%d sdl=%d\n", patched ? 1 : 0,
                         SDL_GetVersion());
        }
        // cscombo3 NWIIU_GPU_TIME (diagnostic): per-frame Metal GPU time
        if (gputime::mode() != 0) gputime::install_metal_hook();
        SDL_GPUSamplerCreateInfo info{};
        info.min_filter = SDL_GPU_FILTER_LINEAR;
        info.mag_filter = SDL_GPU_FILTER_LINEAR;
        info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_LINEAR;
        info.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        info.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        sampler_ = SDL_CreateGPUSampler(device_, &info);
        if (sampler_ == nullptr) {
            SDL_DestroyGPUDevice(device_);
            device_ = nullptr;
            fail("SDL_CreateGPUSampler");
        }
        constexpr auto depth_usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET |
                                     SDL_GPU_TEXTUREUSAGE_SAMPLER;
        for (const auto candidate : {SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT,
                                     SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT}) {
            if (SDL_GPUTextureSupportsFormat(device_, candidate,
                                             SDL_GPU_TEXTURETYPE_2D,
                                             depth_usage)) {
                depth_format_ = candidate;
                break;
            }
        }
    }

    size_t pipeline_count() {
        std::lock_guard lock(pipelines_mutex_);
        return pipelines_.size();
    }

    bool depth_supported() const {
        return depth_format_ != SDL_GPU_TEXTUREFORMAT_INVALID;
    }

    // Prewarm: build (and keep) the pipeline for a journal record. Safe from
    // worker threads. False when the driver rejected it.
    bool prewarm_pipeline(const shcache::PipelineRecord& record,
                          const LatteTranslation& translated) {
        std::vector<VertexStream> streams;
        streams.reserve(record.streams.size());
        for (const auto& d : record.streams) {
            VertexStream stream;
            stream.location = d.location;
            stream.format = static_cast<SDL_GPUVertexElementFormat>(d.format);
            stream.pitch = d.pitch;
            streams.push_back(std::move(stream));
        }
        const auto key = std::tuple<uint32_t, uint32_t, uint32_t>{
            static_cast<uint32_t>(record.pipeline_hash),
            static_cast<uint32_t>(record.pipeline_hash >> 32),
            record.blend_word};
        try {
            // pmprep: extended records carry the colour-format pack and the
            // raster word, so gate-on pipelines are rebuilt too.
            const auto formats = unpack_host_format_pack(record.format_pack);
            graphics_pipeline(key, translated, streams, formats,
                              record.raster_key, record.mrt_masks,
                              record.mrt_blend);
            return true;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "SHADER-PREWARM pipeline failed: %s\n",
                         error.what());
            return false;
        }
    }

    void wait_idle() {
        flush("idle");
        if (!SDL_WaitForGPUIdle(device_)) {
            fail("SDL_WaitForGPUIdle");
        }
    }

    ~SplashGpu() {
        shader_async::shutdown_global();  // workers touch pipelines_/device_
        try {
            flush();
        } catch (...) {
        }
        SDL_WaitForGPUIdle(device_);
        // Resource deleters capture device_: release owners before destroying it.
        vb_pool_.clear();
        resident_uploads_.clear();
        resident_vertices_.clear();
        // pm30: slab buffers go before the device; regions still held elsewhere
        // only return to the allocator afterwards.
        if (slab_pool_) slab_pool_->release_all();
        if (batch_transfer_ != nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, batch_transfer_);
        }
        if (batch_buffer_ != nullptr) {
            SDL_ReleaseGPUBuffer(device_, batch_buffer_);
        }
        if (upl_tb_ != nullptr) {
            if (upl_map_ != nullptr) SDL_UnmapGPUTransferBuffer(device_, upl_tb_);
            SDL_ReleaseGPUTransferBuffer(device_, upl_tb_);
        }
        for (const auto& [key, pipeline] : pipelines_) {
            static_cast<void>(key);
            SDL_ReleaseGPUGraphicsPipeline(device_, pipeline);
        }
        for (const auto& [key, sampler] : samplers_) {
            static_cast<void>(key);
            SDL_ReleaseGPUSampler(device_, sampler);
        }
        SDL_ReleaseGPUSampler(device_, sampler_);
        SDL_DestroyGPUDevice(device_);
    }

    SplashGpu(const SplashGpu&) = delete;
    SplashGpu& operator=(const SplashGpu&) = delete;

    Texture create_target(uint32_t width, uint32_t height,
                          std::span<const uint8_t> pixels = {},
                          HostFormat format = HostFormat::rgba8,
                          uint32_t scale = 1) {
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = sdl_format(format);
        info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET |
                     SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = width * scale;
        info.height = height * scale;
        info.layer_count_or_depth = 1;
        info.num_levels = 1;
        info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto* texture = SDL_CreateGPUTexture(device_, &info);
        if (texture == nullptr) {
            fail("SDL_CreateGPUTexture target");
        }
        Texture result{texture, width, height, format, 1,
                       static_cast<uint8_t>(scale)};
        if (!pixels.empty() && is_rgba8_family(format)) {
            upload(result, pixels);
        }
        return result;
    }

    Texture create_depth_target(uint32_t width, uint32_t height,
                                uint32_t scale = 1) {
        if (!depth_supported()) {
            fail("no depth format");
        }
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = depth_format_;
        info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET |
                     SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = width * scale;
        info.height = height * scale;
        info.layer_count_or_depth = 1;
        info.num_levels = 1;
        info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto* texture = SDL_CreateGPUTexture(device_, &info);
        if (texture == nullptr) {
            fail("SDL_CreateGPUTexture depth");
        }
        return Texture{texture, width, height, HostFormat::rgba8, 1,
                       static_cast<uint8_t>(scale)};
    }

    // wwhd4 NWIIU_DEPTH_ARRAY: a depth 2D array texture that is only sampled
    // and filled by copy_layer() from per-slice depth targets (same format).
    bool depth_array_supported() {
        if (depth_array_support_ == 0) {
            depth_array_support_ =
                depth_supported() &&
                        SDL_GPUTextureSupportsFormat(device_, depth_format_,
                                                     SDL_GPU_TEXTURETYPE_2D_ARRAY,
                                                     SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET |
                                                         SDL_GPU_TEXTUREUSAGE_SAMPLER)
                    ? 1
                    : 2;
        }
        return depth_array_support_ == 1;
    }
    Texture create_depth_array(uint32_t width, uint32_t height, uint32_t layers,
                               uint32_t scale = 1) {
        if (!depth_array_supported()) {
            fail("no depth array format");
        }
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D_ARRAY;
        info.format = depth_format_;
        info.usage = SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET |
                     SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = width * scale;
        info.height = height * scale;
        info.layer_count_or_depth = layers;
        info.num_levels = 1;
        info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto* texture = SDL_CreateGPUTexture(device_, &info);
        if (texture == nullptr) {
            fail("SDL_CreateGPUTexture depth array");
        }
        return Texture{texture, width, height, HostFormat::rgba8, 1,
                       static_cast<uint8_t>(scale)};
    }

    // Standalone depth/stencil clear (a pending clear that must land before
    // the texture is sampled or released).
    void clear_depth(Texture depth, const DepthClear& clear) {
        if (!clear.pending() || depth.handle == nullptr) {
            return;
        }
        if (gpu_batch_mode() == 2) {
            if (const char* why = gate_.before_new_pass()) flush(why);
            stream_.add_clear_depth(depth.handle, clear);
            maybe_full();
            return;
        }
        auto* command = command_buffer();
        const auto info = depth_target_info(depth, clear);
        auto* pass = SDL_BeginGPURenderPass(command, nullptr, 0, &info);
        SDL_EndGPURenderPass(pass);
        submit(command);
    }

    Texture create_texture(uint32_t width, uint32_t height,
                           std::span<const uint8_t> pixels,
                           HostFormat format = HostFormat::rgba8,
                           uint32_t levels = 1, uint32_t scale = 1) {
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = sdl_format(format);
        info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = width * scale;
        info.height = height * scale;
        info.layer_count_or_depth = 1;
        info.num_levels = 1;
        if (levels > 1 && is_rgba8_family(format) &&
            SDL_GPUTextureSupportsFormat(device_, info.format, info.type,
                                         SDL_GPU_TEXTUREUSAGE_SAMPLER |
                                             SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)) {
            // pmvisual NWIIU_TEX_MIPS: level 0 is uploaded, the rest is
            // generated on the GPU (needs the colour-target usage).
            levels = std::min<uint32_t>(levels, mip_levels_for(width, height));
            info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER |
                         SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
            info.num_levels = levels;
        } else {
            levels = 1;
        }
        info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto* texture = SDL_CreateGPUTexture(device_, &info);
        if (texture == nullptr) {
            fail("SDL_CreateGPUTexture sampled");
        }
        Texture result{texture, width, height, format,
                       static_cast<uint8_t>(levels), static_cast<uint8_t>(scale)};
        if (!pixels.empty() && is_rgba8_family(format)) {
            upload(result, pixels);
        }
        return result;
    }

    // pmfix2 NWIIU_CUBE: `layers` RGBA8 images of width x height (layer-major
    // in `pixels`) as a 2D array texture; mips generated on the GPU.
    Texture create_texture_array(uint32_t width, uint32_t height, uint32_t layers,
                                 std::span<const uint8_t> pixels,
                                 uint32_t levels = 1,
                                 HostFormat format = HostFormat::rgba8) {
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D_ARRAY;
        info.format = sdl_format(format);
        info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = width;
        info.height = height;
        info.layer_count_or_depth = layers;
        info.num_levels = 1;
        if (levels > 1 &&
            SDL_GPUTextureSupportsFormat(device_, info.format, info.type,
                                         SDL_GPU_TEXTUREUSAGE_SAMPLER |
                                             SDL_GPU_TEXTUREUSAGE_COLOR_TARGET)) {
            levels = std::min<uint32_t>(levels, mip_levels_for(width, height));
            info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER |
                         SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
            info.num_levels = levels;
        } else {
            levels = 1;
        }
        info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto* texture = SDL_CreateGPUTexture(device_, &info);
        if (texture == nullptr) {
            fail("SDL_CreateGPUTexture array");
        }
        Texture result{texture, width, height, format,
                       static_cast<uint8_t>(levels)};
        auto* transfer = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                         pixels.size());
        void* mapped = SDL_MapGPUTransferBuffer(device_, transfer, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            fail("SDL_MapGPUTransferBuffer array");
        }
        std::memcpy(mapped, pixels.data(), pixels.size());
        SDL_UnmapGPUTransferBuffer(device_, transfer);
        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        const size_t layer_bytes = static_cast<size_t>(width) * height * 4;
        for (uint32_t layer = 0; layer < layers; ++layer) {
            const SDL_GPUTextureTransferInfo source{
                transfer, static_cast<uint32_t>(layer_bytes * layer), width, height};
            const SDL_GPUTextureRegion destination{
                texture, 0, layer, 0, 0, 0, width, height, 1};
            SDL_UploadToGPUTexture(copy, &source, &destination, false);
        }
        SDL_EndGPUCopyPass(copy);
        if (levels > 1) {
            SDL_GenerateMipmapsForGPUTexture(command, texture);
        }
        submit(command);
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
        return result;
    }

    // GPU-to-GPU copy (same format, top-left region common to both). Used
    // to sample a render target that is also the draw's output without a
    // CPU round trip; the queue orders it before the following draw.
    void copy(Texture source, Texture destination,
              stream::CopyWhy why = stream::CopyWhy::unknown,
              uint32_t dst_layer = 0) {
        if (source.scale != destination.scale) {
            // pmload: a scaled and an unscaled target never share a region copy
            // (the allowlist is by size, so same-size copies match).
            std::fprintf(stderr, "RES-SCALE copy skipped: scale %u -> %u\n",
                         source.scale, destination.scale);
            return;
        }
        const uint32_t cw = std::min(source.width, destination.width) * source.scale;
        const uint32_t ch = std::min(source.height, destination.height) * source.scale;
        if (gpu_batch_mode() == 2) {
            if (const char* why = gate_.before_new_pass()) flush(why);
            if (dst_layer == 0 && copy_dedup_on() &&
                stream_.repeats_pending_copy(source.handle, destination.handle, cw, ch, copy_dedup_ds())) {
                ++copy_dedup_skipped_;
                return;
            }
            stream_.add_copy(source.handle, destination.handle, cw, ch, why, dst_layer);
            maybe_full();
            return;
        }
        flush_if_used(source.handle);
        flush_if_used(destination.handle);
        auto* command = command_buffer();
        auto* pass = SDL_BeginGPUCopyPass(command);
        const SDL_GPUTextureLocation from{source.handle, 0, 0, 0, 0, 0};
        const SDL_GPUTextureLocation to{destination.handle, 0, dst_layer, 0, 0, 0};
        SDL_CopyGPUTextureToTexture(pass, &from, &to, cw, ch, 1, false);
        SDL_EndGPUCopyPass(pass);
        submit(command);
    }

    // NWIIU_GPU_SYNC bit0: wait for idle after each stream flush; bit1: wait
    // for idle before each texture upload (diagnostics for CPU/GPU ordering).
    static uint32_t gpu_sync_bits() {
        static const uint32_t bits = [] {
            const char* v = std::getenv("NWIIU_GPU_SYNC");
            return v != nullptr ? static_cast<uint32_t>(std::strtoul(v, nullptr, 10)) : 0u;
        }();
        return bits;
    }

    // cscemu NWIIU_TEX_BC_NATIVE: native BCn sampled textures (Cemu-style:
    // the GPU decodes the blocks; the CPU only detiles). sdl_format() keeps
    // its RGBA8 fallback for BC host formats (other paths rely on it), so
    // the BC mapping lives here and is used by these functions only.
    static SDL_GPUTextureFormat sdl_bc_format(HostFormat f) {
        switch (f) {
        case HostFormat::bc1: return SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM;
        case HostFormat::bc1_srgb: return SDL_GPU_TEXTUREFORMAT_BC1_RGBA_UNORM_SRGB;
        case HostFormat::bc3: return SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM;
        case HostFormat::bc3_srgb: return SDL_GPU_TEXTUREFORMAT_BC3_RGBA_UNORM_SRGB;
        case HostFormat::bc4: return SDL_GPU_TEXTUREFORMAT_BC4_R_UNORM;
        case HostFormat::bc5: return SDL_GPU_TEXTUREFORMAT_BC5_RG_UNORM;
        default: return SDL_GPU_TEXTUREFORMAT_INVALID;
        }
    }
    bool bc_supported(HostFormat f) {
        const SDL_GPUTextureFormat fmt = sdl_bc_format(f);
        if (fmt == SDL_GPU_TEXTUREFORMAT_INVALID) return false;
        const auto at = static_cast<size_t>(f);
        if (at >= bc_support_.size()) return false;
        if (bc_support_[at] == 0) {
            bc_support_[at] = SDL_GPUTextureSupportsFormat(device_, fmt, SDL_GPU_TEXTURETYPE_2D,
                                                           SDL_GPU_TEXTUREUSAGE_SAMPLER)
                                  ? 1
                                  : 2;
        }
        return bc_support_[at] == 1;
    }
    // levels[i] = level i as tightly packed row-major 4x4 blocks
    // (ceil(w_i/4) x ceil(h_i/4) blocks). Empty handle on failure.
    Texture create_bc_texture(uint32_t width, uint32_t height, HostFormat format,
                              const std::vector<std::vector<uint8_t>>& levels) {
        if (levels.empty() || !bc_supported(format)) return {};
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = sdl_bc_format(format);
        info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = width;
        info.height = height;
        info.layer_count_or_depth = 1;
        info.num_levels = static_cast<uint32_t>(
            std::min<size_t>(levels.size(), mip_levels_for(width, height)));
        info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto* texture = SDL_CreateGPUTexture(device_, &info);
        if (texture == nullptr) return {};
        Texture result{texture, width, height, format, static_cast<uint8_t>(info.num_levels)};
        upload_bc_levels(result, levels);
        return result;
    }
    void upload_bc_levels(Texture texture, const std::vector<std::vector<uint8_t>>& levels) {
        flush_if_used(texture.handle, "upload");
        const uint32_t count =
            std::min<uint32_t>(static_cast<uint32_t>(levels.size()), texture.levels);
        size_t total = 0;
        for (uint32_t i = 0; i < count; ++i) total += levels[i].size();
        if (total == 0) return;
        ptrace_blit("upload_bc", texture.handle, total);
        {
            size_t staged = 0;
            for (uint32_t i = 0; i < count; ++i) staged += texbatch::align_up(levels[i].size());
            if (upl_begin(texture.handle, staged)) {
                for (uint32_t i = 0; i < count; ++i) {
                    const uint32_t lw = std::max<uint32_t>(1u, texture.width >> i);
                    const uint32_t lh = std::max<uint32_t>(1u, texture.height >> i);
                    upl_.add_copy(texture.handle, i, lw, lh,
                                  upl_put(levels[i].data(), levels[i].size()));
                }
                return;
            }
        }
        auto* transfer = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, total);
        auto* mapped = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(device_, transfer, false));
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            fail("SDL_MapGPUTransferBuffer bc");
        }
        size_t at = 0;
        for (uint32_t i = 0; i < count; ++i) {
            std::memcpy(mapped + at, levels[i].data(), levels[i].size());
            at += levels[i].size();
        }
        SDL_UnmapGPUTransferBuffer(device_, transfer);
        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        at = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t lw = std::max<uint32_t>(1u, texture.width >> i);
            const uint32_t lh = std::max<uint32_t>(1u, texture.height >> i);
            const SDL_GPUTextureTransferInfo src{transfer, static_cast<uint32_t>(at), lw, lh};
            const SDL_GPUTextureRegion dst{texture.handle, i, 0, 0, 0, 0, lw, lh, 1};
            SDL_UploadToGPUTexture(copy, &src, &dst, false);
            at += levels[i].size();
        }
        SDL_EndGPUCopyPass(copy);
        submit(command);
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
    }

    // pmgrain NWIIU_TEX_GUEST_MIPS: level 0 plus the guest's own (authored)
    // mip levels 1..n, RGBA8 each, uploaded as they are (no generated mips).
    // Levels the texture has beyond the given ones are generated from the
    // last given level's chain (SDL generates the whole chain from level 0,
    // so the given levels are uploaded after it to replace the generated ones).
    void upload_levels(Texture texture, std::span<const uint8_t> level0,
                       const std::vector<std::vector<uint8_t>>& levels) {
        if (texture.scale > 1 || levels.empty() || texture.levels <= 1) {
            upload(texture, level0);
            return;
        }
        const uint32_t count = std::min<uint32_t>(
            static_cast<uint32_t>(levels.size()), texture.levels - 1u);
        bool complete = count + 1u >= texture.levels;
        for (uint32_t i = 0; i < count; ++i) {
            const uint64_t lw = std::max<uint32_t>(1u, texture.width >> (i + 1));
            const uint64_t lh = std::max<uint32_t>(1u, texture.height >> (i + 1));
            if (levels[i].size() != lw * lh * 4) {
                upload(texture, level0);  // malformed: generated chain
                return;
            }
        }
        flush_if_used(texture.handle, "upload");
        if ((gpu_sync_bits() & 2u) != 0) {
            flush();
            SDL_WaitForGPUIdle(device_);
        }
        size_t total = level0.size();
        for (uint32_t i = 0; i < count; ++i) total += levels[i].size();
        ptrace_blit(complete ? "upload_levels" : "upload_levels+mip", texture.handle, total);
        {
            size_t staged = texbatch::align_up(level0.size());
            for (uint32_t i = 0; i < count; ++i) staged += texbatch::align_up(levels[i].size());
            if (upl_begin(texture.handle, staged)) {
                upl_.add_copy(texture.handle, 0, texture.width, texture.height,
                              upl_put(level0.data(), level0.size()));
                if (!complete) {
                    upl_.add_generate(texture.handle);
                }
                for (uint32_t i = 0; i < count; ++i) {
                    const uint32_t lw = std::max<uint32_t>(1u, texture.width >> (i + 1));
                    const uint32_t lh = std::max<uint32_t>(1u, texture.height >> (i + 1));
                    upl_.add_copy(texture.handle, i + 1u, lw, lh,
                                  upl_put(levels[i].data(), levels[i].size()),
                                  texbatch::Phase::after_mips);
                }
                return;
            }
        }
        auto* transfer = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, total);
        auto* mapped = static_cast<uint8_t*>(
            SDL_MapGPUTransferBuffer(device_, transfer, false));
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            fail("SDL_MapGPUTransferBuffer levels");
        }
        std::memcpy(mapped, level0.data(), level0.size());
        size_t at = level0.size();
        for (uint32_t i = 0; i < count; ++i) {
            std::memcpy(mapped + at, levels[i].data(), levels[i].size());
            at += levels[i].size();
        }
        SDL_UnmapGPUTransferBuffer(device_, transfer);
        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        const SDL_GPUTextureTransferInfo src0{transfer, 0, texture.width,
                                              texture.height};
        const SDL_GPUTextureRegion dst0{texture.handle, 0, 0, 0, 0, 0,
                                        texture.width, texture.height, 1};
        SDL_UploadToGPUTexture(copy, &src0, &dst0, false);
        SDL_EndGPUCopyPass(copy);
        if (!complete) {
            // deeper levels the guest did not give: generated from level 0
            SDL_GenerateMipmapsForGPUTexture(command, texture.handle);
        }
        copy = SDL_BeginGPUCopyPass(command);
        at = level0.size();
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t lw = std::max<uint32_t>(1u, texture.width >> (i + 1));
            const uint32_t lh = std::max<uint32_t>(1u, texture.height >> (i + 1));
            const SDL_GPUTextureTransferInfo src{transfer, static_cast<uint32_t>(at),
                                                 lw, lh};
            const SDL_GPUTextureRegion dst{texture.handle, i + 1u, 0, 0, 0, 0,
                                           lw, lh, 1};
            SDL_UploadToGPUTexture(copy, &src, &dst, false);
            at += levels[i].size();
        }
        SDL_EndGPUCopyPass(copy);
        submit(command);
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
    }

    void upload(Texture texture, std::span<const uint8_t> pixels_in) {
        flush_if_used(texture.handle, "upload");
        // pmload: guest-size pixels into a scaled target (nearest).
        std::vector<uint8_t> scaled_pixels;
        std::span<const uint8_t> pixels = pixels_in;
        if (texture.scale > 1) {
            scaled_pixels = resscale::upsample_nearest(
                pixels_in.data(), texture.width, texture.height,
                static_cast<uint32_t>(pixels_in.size() /
                                      (static_cast<size_t>(texture.width) * texture.height)),
                texture.scale);
            pixels = scaled_pixels;
        }
        if ((gpu_sync_bits() & 2u) != 0) {
            flush();
            SDL_WaitForGPUIdle(device_);
        }
        ptrace_blit(texture.levels > 1 ? "upload+mip" : "upload", texture.handle,
                    pixels.size());
        if (upl_begin(texture.handle, texbatch::align_up(pixels.size()))) {
            const size_t at = upl_put(pixels.data(), pixels.size());
            upl_.add_copy(texture.handle, 0, texture.width * texture.scale,
                          texture.height * texture.scale, at);
            if (texture.levels > 1) {
                upl_.add_generate(texture.handle);
            }
            return;
        }
        auto* transfer = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                         pixels.size());
        void* mapped = SDL_MapGPUTransferBuffer(device_, transfer, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            fail("SDL_MapGPUTransferBuffer texture");
        }
        std::memcpy(mapped, pixels.data(), pixels.size());
        SDL_UnmapGPUTransferBuffer(device_, transfer);
        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        const SDL_GPUTextureTransferInfo source{
            transfer, 0, texture.width * texture.scale, texture.height * texture.scale};
        const SDL_GPUTextureRegion destination{
            texture.handle, 0, 0, 0, 0, 0, texture.width * texture.scale,
            texture.height * texture.scale, 1};
        SDL_UploadToGPUTexture(copy, &source, &destination, false);
        SDL_EndGPUCopyPass(copy);
        if (texture.levels > 1) {
            SDL_GenerateMipmapsForGPUTexture(command, texture.handle);
        }
        submit(command);
        // no wait_idle(): SDL_GPU defers the release of an in-flight
        // transfer buffer until the copy has finished, and the queue orders
        // the copy before later draws. (A device-wide wait per upload was
        // ~10% of the title frame.)
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
    }

    void release(Texture texture) {
        flush_if_used(texture.handle, "release");
        if (upl_.contains(texture.handle)) {
            flush_uploads();
        }
        if (texture.handle != nullptr) {
            SDL_ReleaseGPUTexture(device_, texture.handle);
        }
    }

    void clear(Texture target, const std::array<float, 4>& color) {
        if (gpu_batch_mode() == 2) {
            if (const char* why = gate_.before_new_pass()) flush(why);
            stream_.add_clear(target.handle, color);
            maybe_full();
            return;
        }
        flush_if_used(target.handle);
        auto* command = command_buffer();
        const SDL_GPUColorTargetInfo info{
            target.handle, 0, 0,
            {color[0], color[1], color[2], color[3]},
            SDL_GPU_LOADOP_CLEAR, SDL_GPU_STOREOP_STORE,
            nullptr, 0, 0, false, false, 0, 0};
        auto* pass = SDL_BeginGPURenderPass(command, &info, 1, nullptr);
        SDL_EndGPURenderPass(pass);
        submit(command);
    }

    // ---- draw submission (NWIIU_GPU_BATCH=1 records, flush() submits) ----
    void draw(const std::tuple<uint32_t, uint32_t, uint32_t>& key,
              const LatteTranslation& translated, Texture target,
              std::span<const VertexStream> streams,
              std::span<const uint32_t> indices,
              std::span<const uint32_t> vertex_uniforms,
              std::span<const uint32_t> fragment_uniforms,
              std::span<const Texture> vertex_sampled,
              std::span<const Texture> sampled,
              const DrawExtras& extras = {},
              const Raster* raster = nullptr) {
        const auto t0 = timing_now();
        if (gpu_batch_mode() == 2) {
            stream_draw(key, translated, target, streams, indices,
                        vertex_uniforms, fragment_uniforms, vertex_sampled,
                        sampled, extras, raster);
            timing_note(t0, false);
            return;
        }
        if (!gpu_batch_enabled() || !batchable(target, extras, raster)) {
            flush();  // keep order against already-recorded batched draws
            draw_immediate(key, translated, target, streams, indices,
                           vertex_uniforms, fragment_uniforms, vertex_sampled,
                           sampled, extras, raster);
            timing_note(t0, false);
            return;
        }
        auto* pipeline = graphics_pipeline(key, translated, streams, {}, 0);
        if (pipeline == nullptr) {  // NWIIU_SHADER_ASYNC: build pending, skip
            timing_note(t0, false);
            return;
        }
        Rec rec = begin_rec(pipeline, target, streams, vertex_sampled, sampled);
        const auto index_bytes = std::span<const uint8_t>{
            reinterpret_cast<const uint8_t*>(indices.data()),
            indices.size_bytes()};
        rec.index_offset = stage(index_bytes);
        rec.fragment_uniform = stage_uniform(fragment_uniforms);
        rec.sub_first = static_cast<uint32_t>(subs_.size());
        subs_.push_back({stage_uniform(vertex_uniforms),
                         static_cast<uint32_t>(indices.size())});
        rec.sub_count = 1;
        rec.has_vertex_uniform = true;
        recs_.push_back(rec);
        maybe_full();
        timing_note(t0, false);
    }

    void draw_rects(
        const std::tuple<uint32_t, uint32_t, uint32_t>& key,
        const LatteTranslation& translated, Texture target,
        std::span<const VertexStream> streams,
        std::span<const RectQuad> rects,
        std::span<const uint32_t> base_vertex_uniforms,
        std::span<const uint32_t> fragment_uniforms,
        std::span<const Texture> vertex_sampled,
        std::span<const Texture> sampled,
        const DrawExtras& extras = {},
        const Raster* raster = nullptr) {
        const auto t0 = timing_now();
        if (gpu_batch_mode() == 2) {
            stream_draw_rects(key, translated, target, streams, rects,
                              base_vertex_uniforms, fragment_uniforms,
                              vertex_sampled, sampled, extras, raster);
            timing_note(t0, false);
            return;
        }
        if (!gpu_batch_enabled() || !batchable(target, extras, raster)) {
            flush();  // keep order against already-recorded batched draws
            draw_rects_immediate(key, translated, target, streams, rects,
                                 base_vertex_uniforms, fragment_uniforms,
                                 vertex_sampled, sampled, extras, raster);
            timing_note(t0, false);
            return;
        }
        if (base_vertex_uniforms.size() < 8 * 4) {
            throw std::runtime_error("short GX2 rect vertex uniform table");
        }
        auto* pipeline = graphics_pipeline(key, translated, streams, {}, 0);
        if (pipeline == nullptr) {  // NWIIU_SHADER_ASYNC: build pending, skip
            timing_note(t0, false);
            return;
        }
        Rec rec = begin_rec(pipeline, target, streams, vertex_sampled, sampled);
        constexpr std::array<uint32_t, 6> quad_indices{0, 1, 2, 1, 2, 3};
        rec.index_offset = stage(std::span<const uint8_t>{
            reinterpret_cast<const uint8_t*>(quad_indices.data()),
            sizeof(quad_indices)});
        rec.fragment_uniform = stage_uniform(fragment_uniforms);
        rec.sub_first = static_cast<uint32_t>(subs_.size());
        std::vector<uint32_t> vertex_uniforms(base_vertex_uniforms.begin(),
                                              base_vertex_uniforms.end());
        for (const auto& rect : rects) {
            for (size_t vertex = 0; vertex < rect.size(); ++vertex) {
                std::copy(rect[vertex].position.begin(),
                          rect[vertex].position.end(),
                          vertex_uniforms.begin() + vertex * 4);
                std::copy(rect[vertex].varying.begin(),
                          rect[vertex].varying.end(),
                          vertex_uniforms.begin() + (4 + vertex) * 4);
            }
            subs_.push_back({stage_uniform(vertex_uniforms),
                             static_cast<uint32_t>(quad_indices.size())});
        }
        rec.sub_count = static_cast<uint32_t>(rects.size());
        rec.has_vertex_uniform = true;
        recs_.push_back(rec);
        maybe_full();
        timing_note(t0, false);
    }

    // Uploads the staged vertex/index/uniform data once and submits every
    // recorded draw in one command buffer, one render pass per run of draws
    // with the same target.
    // `why` names the trigger for the NWIIU_PASS_TRACE diagnostic only.
    void flush(const char* why = "ext") {
        flush_why_ = why;
        flush_uploads();  // cspresent NWIIU_TEX_UPLOAD_BATCH: staged uploads first
        if (gpu_batch_mode() == 2) {
            flush_stream();
            return;
        }
        if (recs_.empty()) {
            return;
        }
        const auto t0 = timing_now();
        const size_t bytes = arena_.used();
        ensure_batch_buffers(bytes);
        auto* mapped = static_cast<uint8_t*>(
            SDL_MapGPUTransferBuffer(device_, batch_transfer_, true));
        if (mapped == nullptr) {
            fail("SDL_MapGPUTransferBuffer batch");
        }
        std::memcpy(mapped, stage_.data(), bytes);
        SDL_UnmapGPUTransferBuffer(device_, batch_transfer_);
        auto* command = command_buffer();
        gpuenc::TagScope enc_tag("arena");  // pm18 diag: blit ms by kind in GPU-ENC-WIN
        auto* copy_pass = SDL_BeginGPUCopyPass(command);
        const SDL_GPUTransferBufferLocation source{batch_transfer_, 0};
        const SDL_GPUBufferRegion destination{
            batch_buffer_, 0, static_cast<uint32_t>(bytes)};
        SDL_UploadToGPUBuffer(copy_pass, &source, &destination, true);
        SDL_EndGPUCopyPass(copy_pass);

        SDL_GPURenderPass* pass = nullptr;
        SDL_GPUTexture* pass_target = nullptr;
        SDL_GPUGraphicsPipeline* bound_pipeline = nullptr;
        const Rec* previous = nullptr;
        std::vector<SDL_GPUBufferBinding> vb;
        std::vector<SDL_GPUTextureSamplerBinding> vs, ps;
        for (const auto& rec : recs_) {
            const bool fresh =
                pass == nullptr ||
                !same_render_pass(pass_target, rec.target.handle);
            if (fresh) {
                if (pass != nullptr) {
                    SDL_EndGPURenderPass(pass);
                }
                const SDL_GPUColorTargetInfo color{
                    rec.target.handle, 0, 0, {}, SDL_GPU_LOADOP_LOAD,
                    SDL_GPU_STOREOP_STORE, nullptr, 0, 0, false, false, 0, 0};
                pass = SDL_BeginGPURenderPass(command, &color, 1, nullptr);
                pass_target = rec.target.handle;
                bound_pipeline = nullptr;
                previous = nullptr;
            }
            if (needs_bind(false, bound_pipeline, rec.pipeline) ||
                bound_pipeline == nullptr) {
                SDL_BindGPUGraphicsPipeline(pass, rec.pipeline);
                bound_pipeline = rec.pipeline;
            }
            vb.clear();
            for (uint32_t i = 0; i < rec.vb_count; ++i) {
                const auto& binding = vb_pool_[rec.vb_first + i];
                vb.push_back({binding.buffer ? binding.buffer : batch_buffer_,
                              binding.offset});
            }
            if (!vb.empty()) {
                SDL_BindGPUVertexBuffers(pass, 0, vb.data(), vb.size());
            }
            const SDL_GPUBufferBinding index_binding{batch_buffer_,
                                                     rec.index_offset};
            SDL_BindGPUIndexBuffer(pass, &index_binding,
                                   SDL_GPU_INDEXELEMENTSIZE_32BIT);
            if (rec.vs_count != 0 &&
                !(previous != nullptr && same_samplers(*previous, rec, true))) {
                vs.clear();
                for (uint32_t i = 0; i < rec.vs_count; ++i) {
                    vs.push_back({tex_pool_[rec.vs_first + i], sampler_});
                }
                SDL_BindGPUVertexSamplers(pass, 0, vs.data(), vs.size());
            }
            if (rec.ps_count != 0 &&
                !(previous != nullptr && same_samplers(*previous, rec, false))) {
                ps.clear();
                for (uint32_t i = 0; i < rec.ps_count; ++i) {
                    ps.push_back({tex_pool_[rec.ps_first + i], sampler_});
                }
                SDL_BindGPUFragmentSamplers(pass, 0, ps.data(), ps.size());
            }
            SDL_PushGPUFragmentUniformData(
                command, 0, uni_bytes(rec.fragment_uniform),
                uni_size(rec.fragment_uniform));
            for (uint32_t i = 0; i < rec.sub_count; ++i) {
                const auto& sub = subs_[rec.sub_first + i];
                SDL_PushGPUVertexUniformData(command, 0,
                                             uni_bytes(sub.uniform),
                                             uni_size(sub.uniform));
                SDL_DrawGPUIndexedPrimitives(pass, sub.index_count, 1, 0, 0,
                                             0);
            }
            previous = &rec;
        }
        if (pass != nullptr) {
            SDL_EndGPURenderPass(pass);
        }
        submit(command);
        timing_draws_ += recs_.size();
        recs_.clear();
        subs_.clear();
        vb_pool_.clear();
        tex_pool_.clear();
        uniforms_.clear();
        uniform_words_.clear();
        vertex_stage_cache_.clear();
        arena_.reset();
        timing_note(t0, true);
    }

    // ---- NWIIU_GPU_BATCH=2: recorded stream (gpu_stream.h) ----
    static stream::DynState dyn_state(const Raster* raster) {
        stream::DynState dyn;
        if (raster != nullptr && (raster->key >> 63) != 0) {
            dyn.viewport = raster->viewport;
            dyn.scissor = raster->scissor;
            dyn.stencil_ref = raster->stencil_ref;
        }
        return dyn;
    }

    stream::DrawRec stream_begin(SDL_GPUGraphicsPipeline* pipeline,
                                 Texture target,
                                 std::span<const VertexStream> streams,
                                 std::span<const Texture> vertex_sampled,
                                 std::span<const Texture> sampled,
                                 const DrawExtras& extras,
                                 const Raster* raster) {
        stream::DrawRec rec;
        rec.pipeline = pipeline;
        rec.colors[rec.color_count++] = target.handle;
        for (const auto& t : extras.mrt) {
            if (rec.color_count < stream::kMaxColor) {
                rec.colors[rec.color_count++] = t.handle;
            }
        }
        if (raster != nullptr && raster->depth.handle != nullptr) {
            rec.depth = raster->depth.handle;
            rec.depth_clear = raster->clear;
            if (const auto info = unpack_raster_key(raster->key); info && (raster->key >> 63) != 0) {
                rec.ds_writes = stream::raster_writes_ds(*info);
            }
        }
        rec.dyn = dyn_state(raster);
        rec.width = target.width * target.scale;
        rec.height = target.height * target.scale;
        rec.scale = target.scale;
        rec.vb_first = static_cast<uint32_t>(vb_pool_.size());
        rec.vb_count = static_cast<uint32_t>(streams.size());
        for (const auto& s : streams) {
            vb_pool_.push_back(stage_vertex(s));
        }
        rec.vs_first = static_cast<uint32_t>(stream_.tex_pool().size());
        rec.vs_count = static_cast<uint32_t>(vertex_sampled.size());
        for (const auto& t : vertex_sampled) {
            stream_.push_tex(t.handle, sampler_);
        }
        rec.ps_first = static_cast<uint32_t>(stream_.tex_pool().size());
        rec.ps_count = static_cast<uint32_t>(sampled.size());
        for (size_t i = 0; i < sampled.size(); ++i) {
            auto* custom = i < extras.ps_samplers.size() ? extras.ps_samplers[i]
                                                         : nullptr;
            stream_.push_tex(sampled[i].handle,
                             custom != nullptr ? custom : sampler_);
        }
        return rec;
    }

    void stream_draw(const std::tuple<uint32_t, uint32_t, uint32_t>& key,
                     const LatteTranslation& translated, Texture target,
                     std::span<const VertexStream> streams,
                     std::span<const uint32_t> indices,
                     std::span<const uint32_t> vertex_uniforms,
                     std::span<const uint32_t> fragment_uniforms,
                     std::span<const Texture> vertex_sampled,
                     std::span<const Texture> sampled,
                     const DrawExtras& extras, const Raster* raster) {
        align_before_draw(target, extras, raster, vertex_sampled, sampled);
        auto* pipeline = graphics_pipeline(key, translated, streams,
                                           target_formats(target, extras),
                                           raster ? raster->key : 0,
                                           raster ? raster->mrt_masks : 0,
                                           raster ? raster->mrt_blend
                                                  : std::array<uint32_t, 7>{});
        if (pipeline == nullptr) {  // NWIIU_SHADER_ASYNC: build pending, skip
            return;
        }
        auto rec = stream_begin(pipeline, target, streams, vertex_sampled,
                                sampled, extras, raster);
        rec.index_offset = stage(std::span<const uint8_t>{
            reinterpret_cast<const uint8_t*>(indices.data()),
            indices.size_bytes()});
        rec.fragment_uniform = stage_uniform(fragment_uniforms);
        rec.sub_first = static_cast<uint32_t>(subs_.size());
        subs_.push_back({stage_uniform(vertex_uniforms),
                         static_cast<uint32_t>(indices.size())});
        rec.sub_count = 1;
        stream_.add_draw(rec);
        maybe_full();
    }

    void stream_draw_rects(const std::tuple<uint32_t, uint32_t, uint32_t>& key,
                           const LatteTranslation& translated, Texture target,
                           std::span<const VertexStream> streams,
                           std::span<const RectQuad> rects,
                           std::span<const uint32_t> base_vertex_uniforms,
                           std::span<const uint32_t> fragment_uniforms,
                           std::span<const Texture> vertex_sampled,
                           std::span<const Texture> sampled,
                           const DrawExtras& extras, const Raster* raster) {
        if (base_vertex_uniforms.size() < 8 * 4) {
            throw std::runtime_error("short GX2 rect vertex uniform table");
        }
        align_before_draw(target, extras, raster, vertex_sampled, sampled);
        auto* pipeline = graphics_pipeline(key, translated, streams,
                                           target_formats(target, extras),
                                           raster ? raster->key : 0,
                                           raster ? raster->mrt_masks : 0,
                                           raster ? raster->mrt_blend
                                                  : std::array<uint32_t, 7>{});
        if (pipeline == nullptr) {  // NWIIU_SHADER_ASYNC: build pending, skip
            return;
        }
        auto rec = stream_begin(pipeline, target, streams, vertex_sampled,
                                sampled, extras, raster);
        constexpr std::array<uint32_t, 6> quad_indices{0, 1, 2, 1, 2, 3};
        rec.index_offset = stage(std::span<const uint8_t>{
            reinterpret_cast<const uint8_t*>(quad_indices.data()),
            sizeof(quad_indices)});
        rec.fragment_uniform = stage_uniform(fragment_uniforms);
        rec.sub_first = static_cast<uint32_t>(subs_.size());
        std::vector<uint32_t> vertex_uniforms(base_vertex_uniforms.begin(),
                                              base_vertex_uniforms.end());
        for (const auto& rect : rects) {
            for (size_t vertex = 0; vertex < rect.size(); ++vertex) {
                std::copy(rect[vertex].position.begin(),
                          rect[vertex].position.end(),
                          vertex_uniforms.begin() + vertex * 4);
                std::copy(rect[vertex].varying.begin(),
                          rect[vertex].varying.end(),
                          vertex_uniforms.begin() + (4 + vertex) * 4);
            }
            subs_.push_back({stage_uniform(vertex_uniforms),
                             static_cast<uint32_t>(quad_indices.size())});
        }
        rec.sub_count = static_cast<uint32_t>(rects.size());
        stream_.add_draw(rec);
        maybe_full();
    }

    void flush_stream() {
        if (stream_.empty()) {
            return;
        }
        const auto t0 = timing_now();
        const auto phase_now = [&] {
            return stage_trace_ ? std::chrono::steady_clock::now()
                                : std::chrono::steady_clock::time_point{};
        };
        const auto plan_start = phase_now();
        stream::PlanStats stats;
        auto plan = stream::build_plan(stream_, &stats);
        if (loadstore_on()) {
            const auto ss = stream::apply_store_policy(stream_, plan);
            ls_.passes += stats.passes;
            ls_.color_dc += ss.color;
            ls_.depth_dc += ss.depth;
            ls_.stencil_dc += ss.stencil;
            for (const auto& step : plan) {
                if (step.kind != stream::StepKind::begin_pass) continue;
                const auto& r = stream_.draws()[step.draw];
                ls_.color_att += r.color_count;
                ls_.depth_att += r.depth != nullptr;
            }
        }
        if (loadstore_on() || pass_align_cap() != 0 || ptrace_range_.on) {
            ++flush_why_count_[flush_why_];
        }
        const auto upload_start = phase_now();
        auto* command = command_buffer();
        const size_t bytes = arena_.used();
        if (ptrace_range_.contains(stage_swap_)) {
            std::fprintf(stderr, "PT swap=%u b=%u why=%s ent=%zu draws=%u bytes=%zu res=%zu\n",
                         stage_swap_, stage_batch_in_frame_, flush_why_, stream_.size(),
                         stats.draws, bytes, resident_uploads_.size());
            for (const auto& line : passtrace::format_plan(stream_, plan, ptrace_ids_)) {
                std::fprintf(stderr, "PT %s\n", line.c_str());
            }
        }
        if (bytes != 0) {
            ensure_batch_buffers(bytes);
            auto* mapped = static_cast<uint8_t*>(
                SDL_MapGPUTransferBuffer(device_, batch_transfer_, true));
            if (mapped == nullptr) {
                fail("SDL_MapGPUTransferBuffer batch");
            }
            std::memcpy(mapped, stage_.data(), bytes);
            SDL_UnmapGPUTransferBuffer(device_, batch_transfer_);
            gpuenc::TagScope enc_tag("arena");  // pm18 diag
            auto* copy_pass = SDL_BeginGPUCopyPass(command);
            const SDL_GPUTransferBufferLocation source{batch_transfer_, 0};
            const SDL_GPUBufferRegion destination{
                batch_buffer_, 0, static_cast<uint32_t>(bytes)};
            SDL_UploadToGPUBuffer(copy_pass, &source, &destination, true);
            for (const auto& upload : resident_uploads_) {
                const SDL_GPUTransferBufferLocation from{batch_transfer_, upload.offset};
                // pm30: a slab region is written in place (cycle=false): SDL's single
                // queue orders it after earlier commands that read a reused range.
                const SDL_GPUBufferRegion to{upload.buffer, upload.destination, upload.bytes};
                SDL_UploadToGPUBuffer(copy_pass, &from, &to, false);
            }
            SDL_EndGPUCopyPass(copy_pass);
        }
        const auto encode_start = phase_now();
        const bool trace_batch = stage_trace_ && stage_trace_batches_ < 256;
        char group[128]{};
        if (trace_batch) {
            std::snprintf(group,sizeof(group),"GX2 swap=%u batch=%u bytes=%zu draws=%zu",
                          stage_swap_,stage_batch_in_frame_,bytes,stream_.draws().size());
            SDL_PushGPUDebugGroup(command,group);
            std::fprintf(stderr,"GPU-BATCH swap=%u batch=%u bytes=%zu draws=%zu steps=%zu\n",
                stage_swap_,stage_batch_in_frame_,bytes,stream_.draws().size(),plan.size());
            ++stage_trace_batches_;
        }
        const auto passes_before=stat_passes_;
        SDL_GPURenderPass* pass = nullptr;
        stream::BindState bound;
        std::vector<SDL_GPUBufferBinding> vb;
        std::vector<SDL_GPUTextureSamplerBinding> vs, ps;
        const auto color_info = [](SDL_GPUTexture* t, bool clear,
                                   const std::array<float, 4>& c,
                                   bool dont_store = false) {
            return SDL_GPUColorTargetInfo{
                t, 0, 0, {c[0], c[1], c[2], c[3]},
                clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD,
                dont_store ? SDL_GPU_STOREOP_DONT_CARE : SDL_GPU_STOREOP_STORE,
                nullptr, 0, 0, false, false, 0, 0};
        };
        for (const auto& step : plan) {
            switch (step.kind) {
            case stream::StepKind::begin_pass: {
                const auto& rec = stream_.draws()[step.draw];
                if(trace_batch) std::fprintf(stderr,
                    "GPU-PASS swap=%u batch=%u draw=%u target=%p pipeline=%p size=%ux%u colors=%u depth=%u\n",
                    stage_swap_,stage_batch_in_frame_,step.draw,rec.colors[0],rec.pipeline,
                    rec.width,rec.height,rec.color_count,rec.depth!=nullptr);
                std::array<SDL_GPUColorTargetInfo, 8> color{};
                for (uint32_t i = 0; i < rec.color_count; ++i) {
                    color[i] = color_info(
                        const_cast<SDL_GPUTexture*>(
                            static_cast<const SDL_GPUTexture*>(rec.colors[i])),
                        (step.color_clear_mask >> i) & 1u,
                        step.clear_colors[i],
                        ((step.color_dont_store_mask >> i) & 1u) != 0);
                }
                if (rec.depth != nullptr) {
                    Texture depth;
                    depth.handle = const_cast<SDL_GPUTexture*>(
                        static_cast<const SDL_GPUTexture*>(rec.depth));
                    const auto info = depth_target_info(depth, step.depth_clear,
                                                        step.depth_dont_store,
                                                        step.stencil_dont_store);
                    pass = SDL_BeginGPURenderPass(command, color.data(),
                                                  rec.color_count, &info);
                } else {
                    pass = SDL_BeginGPURenderPass(command, color.data(),
                                                  rec.color_count, nullptr);
                }
                bound = stream::BindState{};
                ++stat_passes_;
                break;
            }
            case stream::StepKind::draw: {
                const auto& rec = stream_.draws()[step.draw];
                const auto decision = stream::decide_binds(bound, stream_, rec);
                if (decision.pipeline) {
                    SDL_BindGPUGraphicsPipeline(
                        pass, const_cast<SDL_GPUGraphicsPipeline*>(
                                  static_cast<const SDL_GPUGraphicsPipeline*>(
                                      rec.pipeline)));
                }
                if ((decision.dyn & stream::kDynViewport) != 0) {
                    SDL_GPUViewport viewport{0.0f, 0.0f,
                                             static_cast<float>(rec.width),
                                             static_cast<float>(rec.height),
                                             0.0f, 1.0f};
                    if (rec.dyn.viewport) {
                        const auto& v = *rec.dyn.viewport;
                        const auto r = resscale::scale_rect(
                            {v.rect.x, v.rect.y, v.rect.w, v.rect.h}, rec.scale);
                        viewport = {r.x, r.y, r.w, r.h, v.min_depth, v.max_depth};
                    }
                    SDL_SetGPUViewport(pass, &viewport);
                }
                if ((decision.dyn & stream::kDynScissor) != 0) {
                    SDL_Rect rect{0, 0, static_cast<int>(rec.width),
                                  static_cast<int>(rec.height)};
                    if (rec.dyn.scissor) {
                        const auto& r = *rec.dyn.scissor;
                        const auto q = resscale::scale_scissor(
                            {r.x, r.y, r.w, r.h}, rec.scale);
                        rect = {q.x, q.y, q.w, q.h};
                    }
                    SDL_SetGPUScissor(pass, &rect);
                }
                if ((decision.dyn & stream::kDynStencil) != 0) {
                    SDL_SetGPUStencilReference(pass, rec.dyn.stencil_ref);
                }
                vb.clear();
                for (uint32_t i = 0; i < rec.vb_count; ++i) {
                    const auto& binding = vb_pool_[rec.vb_first + i];
                    vb.push_back({binding.buffer ? binding.buffer : batch_buffer_,
                                  binding.offset});
                }
                if (!vb.empty()) {
                    SDL_BindGPUVertexBuffers(pass, 0, vb.data(), vb.size());
                }
                const SDL_GPUBufferBinding index_binding{batch_buffer_,
                                                         rec.index_offset};
                SDL_BindGPUIndexBuffer(pass, &index_binding,
                                       SDL_GPU_INDEXELEMENTSIZE_32BIT);
                const auto& tex = stream_.tex_pool();
                const auto& smp = stream_.smp_pool();
                if (decision.vs_samplers) {
                    vs.clear();
                    for (uint32_t i = 0; i < rec.vs_count; ++i) {
                        vs.push_back(
                            {const_cast<SDL_GPUTexture*>(
                                 static_cast<const SDL_GPUTexture*>(
                                     tex[rec.vs_first + i])),
                             const_cast<SDL_GPUSampler*>(
                                 static_cast<const SDL_GPUSampler*>(
                                     smp[rec.vs_first + i]))});
                    }
                    SDL_BindGPUVertexSamplers(pass, 0, vs.data(), vs.size());
                }
                if (decision.ps_samplers) {
                    ps.clear();
                    for (uint32_t i = 0; i < rec.ps_count; ++i) {
                        ps.push_back(
                            {const_cast<SDL_GPUTexture*>(
                                 static_cast<const SDL_GPUTexture*>(
                                     tex[rec.ps_first + i])),
                             const_cast<SDL_GPUSampler*>(
                                 static_cast<const SDL_GPUSampler*>(
                                     smp[rec.ps_first + i]))});
                    }
                    SDL_BindGPUFragmentSamplers(pass, 0, ps.data(), ps.size());
                }
                SDL_PushGPUFragmentUniformData(
                    command, 0, uni_bytes(rec.fragment_uniform),
                    uni_size(rec.fragment_uniform));
                for (uint32_t i = 0; i < rec.sub_count; ++i) {
                    const auto& sub = subs_[rec.sub_first + i];
                    SDL_PushGPUVertexUniformData(command, 0,
                                                 uni_bytes(sub.uniform),
                                                 uni_size(sub.uniform));
                    SDL_DrawGPUIndexedPrimitives(pass, sub.index_count, 1, 0,
                                                 0, 0);
                }
                break;
            }
            case stream::StepKind::end_pass:
                SDL_EndGPURenderPass(pass);
                pass = nullptr;
                break;
            case stream::StepKind::clear_pass: {
                const auto info = color_info(
                    const_cast<SDL_GPUTexture*>(
                        static_cast<const SDL_GPUTexture*>(step.target)),
                    true, step.color);
                auto* p = SDL_BeginGPURenderPass(command, &info, 1, nullptr);
                SDL_EndGPURenderPass(p);
                ++stat_passes_;
                break;
            }
            case stream::StepKind::clear_depth_pass: {
                Texture depth;
                depth.handle = const_cast<SDL_GPUTexture*>(
                    static_cast<const SDL_GPUTexture*>(step.target));
                const auto info = depth_target_info(depth, step.depth_clear);
                auto* p = SDL_BeginGPURenderPass(command, nullptr, 0, &info);
                SDL_EndGPURenderPass(p);
                ++stat_passes_;
                break;
            }
            case stream::StepKind::copy: {
                gpuenc::TagScope enc_tag(passtrace::copy_why_name(step.copy_why));  // pm18 diag
                auto* cp = SDL_BeginGPUCopyPass(command);
                const SDL_GPUTextureLocation from{
                    const_cast<SDL_GPUTexture*>(
                        static_cast<const SDL_GPUTexture*>(step.target)),
                    0, 0, 0, 0, 0};
                const SDL_GPUTextureLocation to{
                    const_cast<SDL_GPUTexture*>(
                        static_cast<const SDL_GPUTexture*>(step.other)),
                    0, step.copy_dst_layer, 0, 0, 0};
                SDL_CopyGPUTextureToTexture(cp, &from, &to, step.copy_w,
                                            step.copy_h, 1, false);
                SDL_EndGPUCopyPass(cp);
                break;
            }
            }
        }
        if (trace_batch) SDL_PopGPUDebugGroup(command);
        const auto submit_start = phase_now();
        submit(command);
        if (stage_trace_) {
            const auto ms = [](auto a, auto b) {
                return std::chrono::duration<double, std::milli>(b - a).count();
            };
            flush_cost_.plan += ms(plan_start, upload_start);
            flush_cost_.upload += ms(upload_start, encode_start);
            flush_cost_.encode += ms(encode_start, submit_start);
            flush_cost_.submit += ms(submit_start, phase_now());
        }
        if (stage_reuse_ || stage_trace_ || resident_reuse_) {
            ++stage_batches_;stage_uploaded_+=bytes;stage_draws_+=stats.draws;
            stage_passes_+=stat_passes_-passes_before;
        }
        ++stage_batch_in_frame_;
        if ((gpu_sync_bits() & 1u) != 0) {
            SDL_WaitForGPUIdle(device_);  // NWIIU_GPU_SYNC=1 diagnostic
        }
        ++stat_submits_;
        stat_draws_ += stats.draws;
        timing_draws_ += stats.draws;
        stream_.clear();
        subs_.clear();
        vb_pool_.clear();
        resident_uploads_.clear();
        uniforms_.clear();
        uniform_words_.clear();
        vertex_stage_cache_.clear();
        arena_.reset();
        gate_.flushed();
        timing_note(t0, true);
    }

    // Batching records only legacy draws: single RGBA8 target, default
    // samplers, no raster state. Anything else goes through the immediate
    // path (after a flush, so order is kept).
    static bool batchable(const Texture& target, const DrawExtras& extras,
                          const Raster* raster) {
        if (target.format != HostFormat::rgba8 || raster != nullptr || !extras.mrt.empty()) return false;
        for (auto* s : extras.ps_samplers) if (s != nullptr) return false;
        return true;
    }

    static bool loadstore_on() {
        static const bool v = stream::parse_loadstore(std::getenv("NWIIU_RT_LOADSTORE"));
        return v;
    }
    static bool copy_dedup_on() {
        static const bool v = stream::parse_copy_dedup(std::getenv("NWIIU_COPY_DEDUP"));
        return v;
    }
    static bool copy_dedup_ds() {
        static const bool v = stream::parse_copy_dedup_ds(std::getenv("NWIIU_COPY_DEDUP"));
        return v;
    }
    static size_t pass_align_cap() {
        static const size_t v = stream::parse_pass_align(
            std::getenv("NWIIU_BATCH_PASS_ALIGN"), batch_flush_entries());
        return v;
    }
    // gbuf NWIIU_BATCH_PASS_ALIGN: a due batch is flushed before a draw that
    // would start a new render pass (never in the middle of one). Runs before
    // anything of the draw is staged (a flush resets the arena).
    void align_before_draw(const Texture& target, const DrawExtras& extras,
                           const Raster* raster, std::span<const Texture> vertex_sampled,
                           std::span<const Texture> sampled) {
        if (!gate_.due()) return;
        std::array<stream::Handle, stream::kMaxColor> colors{};
        uint32_t n = 0;
        colors[n++] = target.handle;
        for (const auto& t : extras.mrt) {
            if (n < stream::kMaxColor) colors[n++] = t.handle;
        }
        const bool has_depth = raster != nullptr && raster->depth.handle != nullptr;
        std::vector<stream::Handle> used;
        used.reserve(vertex_sampled.size() + sampled.size());
        for (const auto& t : vertex_sampled) used.push_back(t.handle);
        for (const auto& t : sampled) used.push_back(t.handle);
        if (!stream_.continues_last_pass({colors.data(), n},
                                         has_depth ? raster->depth.handle : nullptr,
                                         has_depth && raster->clear.pending(), used)) {
            flush("align");
        }
    }

    // gbuf NWIIU_PASS_TRACE: one PB line per blit-producing call in range.
    void ptrace_blit(const char* kind, const void* handle, size_t bytes) {
        if (!ptrace_range_.contains(stage_swap_)) return;
        std::fprintf(stderr, "PB swap=%u %s id=%u bytes=%zu\n", stage_swap_, kind,
                     ptrace_ids_.id(handle), bytes);
    }

    void flush_if_used(SDL_GPUTexture* handle, const char* why = "ref") {
        if (gpu_batch_mode() == 2) {
            if (stream_.references(handle)) {
                flush(why);
            }
            return;
        }
        if (recs_.empty() || handle == nullptr) {
            return;
        }
        for (const auto& rec : recs_) {
            if (rec.target.handle == handle) {
                flush();
                return;
            }
        }
        for (const auto texture : tex_pool_) {
            if (texture == handle) {
                flush();
                return;
            }
        }
    }

    void draw_immediate(const std::tuple<uint32_t, uint32_t, uint32_t>& key,
              const LatteTranslation& translated, Texture target,
              std::span<const VertexStream> streams,
              std::span<const uint32_t> indices,
              std::span<const uint32_t> vertex_uniforms,
              std::span<const uint32_t> fragment_uniforms,
              std::span<const Texture> vertex_sampled,
              std::span<const Texture> sampled,
              const DrawExtras& extras = {},
              const Raster* raster = nullptr) {
        auto* pipeline = graphics_pipeline(key, translated, streams,
                                           target_formats(target, extras),
                                           raster ? raster->key : 0,
                                           raster ? raster->mrt_masks : 0,
                                           raster ? raster->mrt_blend
                                                  : std::array<uint32_t, 7>{});
        if (pipeline == nullptr) {  // NWIIU_SHADER_ASYNC: build pending, skip
            return;
        }
        std::vector<SDL_GPUBuffer*> buffers;
        std::vector<SDL_GPUTransferBuffer*> transfers;
        std::vector<SDL_GPUBufferBinding> vertex_bindings;
        buffers.reserve(streams.size() + 1);
        transfers.reserve(streams.size() + 1);
        vertex_bindings.reserve(streams.size());

        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        for (const auto& stream : streams) {
            auto [buffer, transfer] = upload_buffer(
                copy, SDL_GPU_BUFFERUSAGE_VERTEX, stream.bytes());
            buffers.push_back(buffer);
            transfers.push_back(transfer);
            vertex_bindings.push_back({buffer, 0});
        }
        const auto index_bytes = std::span<const uint8_t>{
            reinterpret_cast<const uint8_t*>(indices.data()),
            indices.size_bytes()};
        auto [index_buffer, index_transfer] = upload_buffer(
            copy, SDL_GPU_BUFFERUSAGE_INDEX, index_bytes);
        buffers.push_back(index_buffer);
        transfers.push_back(index_transfer);
        SDL_EndGPUCopyPass(copy);

        SDL_PushGPUVertexUniformData(
            command, 0, vertex_uniforms.data(),
            static_cast<uint32_t>(vertex_uniforms.size_bytes()));
        SDL_PushGPUFragmentUniformData(
            command, 0, fragment_uniforms.data(),
            static_cast<uint32_t>(fragment_uniforms.size_bytes()));
        std::array<SDL_GPUColorTargetInfo, 8> color{};
        const uint32_t color_count = fill_color_targets(color, target, extras);
        auto* pass = begin_draw_pass(command, color.data(), color_count, raster);
        SDL_BindGPUGraphicsPipeline(pass, pipeline);
        apply_raster_dynamic(pass, raster, target.scale);
        if (!vertex_bindings.empty()) {
            SDL_BindGPUVertexBuffers(pass, 0, vertex_bindings.data(),
                                     vertex_bindings.size());
        }
        const SDL_GPUBufferBinding index_binding{index_buffer, 0};
        SDL_BindGPUIndexBuffer(pass, &index_binding,
                               SDL_GPU_INDEXELEMENTSIZE_32BIT);
        std::vector<SDL_GPUTextureSamplerBinding> vertex_sampler_bindings;
        vertex_sampler_bindings.reserve(vertex_sampled.size());
        for (const auto texture : vertex_sampled) {
            vertex_sampler_bindings.push_back({texture.handle, sampler_});
        }
        if (!vertex_sampler_bindings.empty()) {
            SDL_BindGPUVertexSamplers(pass, 0, vertex_sampler_bindings.data(),
                                      vertex_sampler_bindings.size());
        }
        std::vector<SDL_GPUTextureSamplerBinding> sampler_bindings;
        sampler_bindings.reserve(sampled.size());
        for (size_t i = 0; i < sampled.size(); ++i) {
            auto* custom = i < extras.ps_samplers.size() ? extras.ps_samplers[i]
                                                         : nullptr;
            sampler_bindings.push_back(
                {sampled[i].handle, custom != nullptr ? custom : sampler_});
        }
        if (!sampler_bindings.empty()) {
            SDL_BindGPUFragmentSamplers(pass, 0, sampler_bindings.data(),
                                        sampler_bindings.size());
        }
        SDL_DrawGPUIndexedPrimitives(pass, indices.size(), 1, 0, 0, 0);
        SDL_EndGPURenderPass(pass);
        submit(command);
        for (auto* transfer : transfers) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
        }
        for (auto* buffer : buffers) {
            SDL_ReleaseGPUBuffer(device_, buffer);
        }
    }

    void draw_rects_immediate(
        const std::tuple<uint32_t, uint32_t, uint32_t>& key,
        const LatteTranslation& translated, Texture target,
        std::span<const VertexStream> streams,
        std::span<const RectQuad> rects,
        std::span<const uint32_t> base_vertex_uniforms,
        std::span<const uint32_t> fragment_uniforms,
        std::span<const Texture> vertex_sampled,
        std::span<const Texture> sampled,
        const DrawExtras& extras = {},
        const Raster* raster = nullptr) {
        if (base_vertex_uniforms.size() < 8 * 4) {
            throw std::runtime_error("short GX2 rect vertex uniform table");
        }
        auto* pipeline = graphics_pipeline(key, translated, streams,
                                           target_formats(target, extras),
                                           raster ? raster->key : 0,
                                           raster ? raster->mrt_masks : 0,
                                           raster ? raster->mrt_blend
                                                  : std::array<uint32_t, 7>{});
        if (pipeline == nullptr) {  // NWIIU_SHADER_ASYNC: build pending, skip
            return;
        }
        std::vector<SDL_GPUBuffer*> buffers;
        std::vector<SDL_GPUTransferBuffer*> transfers;
        std::vector<SDL_GPUBufferBinding> vertex_bindings;
        buffers.reserve(streams.size() + 1);
        transfers.reserve(streams.size() + 1);
        vertex_bindings.reserve(streams.size());

        constexpr std::array<uint32_t, 6> quad_indices{0, 1, 2, 1, 2, 3};
        const auto index_bytes = std::span<const uint8_t>{
            reinterpret_cast<const uint8_t*>(quad_indices.data()),
            sizeof(quad_indices)};
        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        for (const auto& stream : streams) {
            auto [buffer, transfer] = upload_buffer(
                copy, SDL_GPU_BUFFERUSAGE_VERTEX, stream.bytes());
            buffers.push_back(buffer);
            transfers.push_back(transfer);
            vertex_bindings.push_back({buffer, 0});
        }
        auto [index_buffer, index_transfer] = upload_buffer(
            copy, SDL_GPU_BUFFERUSAGE_INDEX, index_bytes);
        buffers.push_back(index_buffer);
        transfers.push_back(index_transfer);
        SDL_EndGPUCopyPass(copy);

        SDL_PushGPUFragmentUniformData(
            command, 0, fragment_uniforms.data(),
            static_cast<uint32_t>(fragment_uniforms.size_bytes()));
        std::array<SDL_GPUColorTargetInfo, 8> color{};
        const uint32_t color_count = fill_color_targets(color, target, extras);
        auto* pass = begin_draw_pass(command, color.data(), color_count, raster);
        SDL_BindGPUGraphicsPipeline(pass, pipeline);
        apply_raster_dynamic(pass, raster, target.scale);
        if (!vertex_bindings.empty()) {
            SDL_BindGPUVertexBuffers(pass, 0, vertex_bindings.data(),
                                     vertex_bindings.size());
        }
        const SDL_GPUBufferBinding index_binding{index_buffer, 0};
        SDL_BindGPUIndexBuffer(pass, &index_binding,
                               SDL_GPU_INDEXELEMENTSIZE_32BIT);
        std::vector<SDL_GPUTextureSamplerBinding> vertex_sampler_bindings;
        vertex_sampler_bindings.reserve(vertex_sampled.size());
        for (const auto texture : vertex_sampled) {
            vertex_sampler_bindings.push_back({texture.handle, sampler_});
        }
        if (!vertex_sampler_bindings.empty()) {
            SDL_BindGPUVertexSamplers(pass, 0, vertex_sampler_bindings.data(),
                                      vertex_sampler_bindings.size());
        }
        std::vector<SDL_GPUTextureSamplerBinding> sampler_bindings;
        sampler_bindings.reserve(sampled.size());
        for (size_t i = 0; i < sampled.size(); ++i) {
            auto* custom = i < extras.ps_samplers.size() ? extras.ps_samplers[i]
                                                         : nullptr;
            sampler_bindings.push_back(
                {sampled[i].handle, custom != nullptr ? custom : sampler_});
        }
        if (!sampler_bindings.empty()) {
            SDL_BindGPUFragmentSamplers(pass, 0, sampler_bindings.data(),
                                        sampler_bindings.size());
        }

        std::vector<uint32_t> vertex_uniforms(base_vertex_uniforms.begin(),
                                              base_vertex_uniforms.end());
        for (const auto& rect : rects) {
            for (size_t vertex = 0; vertex < rect.size(); ++vertex) {
                std::copy(rect[vertex].position.begin(),
                          rect[vertex].position.end(),
                          vertex_uniforms.begin() + vertex * 4);
                std::copy(rect[vertex].varying.begin(),
                          rect[vertex].varying.end(),
                          vertex_uniforms.begin() + (4 + vertex) * 4);
            }
            SDL_PushGPUVertexUniformData(
                command, 0, vertex_uniforms.data(),
                static_cast<uint32_t>(vertex_uniforms.size() *
                                      sizeof(uint32_t)));
            SDL_DrawGPUIndexedPrimitives(pass, quad_indices.size(), 1, 0, 0,
                                         0);
        }
        SDL_EndGPURenderPass(pass);
        submit(command);
        for (auto* transfer : transfers) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
        }
        for (auto* buffer : buffers) {
            SDL_ReleaseGPUBuffer(device_, buffer);
        }
    }

    // Raw texel bytes in the texture's own format (pmfix TARGET_DUMP).
    // pmload: `full` keeps the GPU size (width*scale x height*scale) of a
    // NWIIU_RES_SCALE target; the default reduces to the guest size.
    std::vector<uint8_t> download_raw(Texture texture, bool full = false) {
        flush("download");
        ptrace_blit("download", texture.handle, 0);
        const uint32_t iw = texture.width * texture.scale;
        const uint32_t ih = texture.height * texture.scale;
        const size_t size = static_cast<size_t>(iw) * ih *
                            texel_bytes(texture.format);
        auto* transfer = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,
                                         size);
        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        const SDL_GPUTextureRegion source{texture.handle, 0, 0, 0, 0, 0,
                                          iw, ih, 1};
        const SDL_GPUTextureTransferInfo destination{transfer, 0, iw, ih};
        SDL_DownloadFromGPUTexture(copy, &source, &destination);
        SDL_EndGPUCopyPass(copy);
        submit(command);
        if (!SDL_WaitForGPUIdle(device_)) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            fail("SDL_WaitForGPUIdle");
        }
        void* mapped = SDL_MapGPUTransferBuffer(device_, transfer, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            fail("SDL_MapGPUTransferBuffer download_raw");
        }
        std::vector<uint8_t> bytes(size);
        std::memcpy(bytes.data(), mapped, size);
        SDL_UnmapGPUTransferBuffer(device_, transfer);
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
        if (texture.scale > 1 && !full) {
            return resscale::reduce_point(bytes.data(), texture.width,
                                          texture.height,
                                          texel_bytes(texture.format),
                                          texture.scale);
        }
        return bytes;
    }

    // pmspeed2 NWIIU_SCAN_ASYNC: readback in the texture's own format that
    // does not wait for the GPU. begin_ submits the copy with a fence;
    // ready_() polls it; finish_() waits if needed and hands the mapped bytes
    // to `consume` before releasing the buffers.
    struct AsyncRead {
        SDL_GPUTransferBuffer* transfer{};
        SDL_GPUFence* fence{};
        size_t size{};
        // pmload: reduce a scaled target to guest size on finish (scale > 1)
        uint32_t guest_w{}, guest_h{}, bpt{}, scale{1};
    };
    AsyncRead begin_download_raw_async(Texture texture, bool full = false) {
        flush("download");
        ptrace_blit("download_async", texture.handle, 0);
        AsyncRead read;
        const uint32_t iw = texture.width * texture.scale;
        const uint32_t ih = texture.height * texture.scale;
        if (texture.scale > 1 && !full) {
            read.guest_w = texture.width;
            read.guest_h = texture.height;
            read.bpt = texel_bytes(texture.format);
            read.scale = texture.scale;
        }
        read.size = static_cast<size_t>(iw) * ih *
                    texel_bytes(texture.format);
        read.transfer = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,
                                        read.size);
        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        const SDL_GPUTextureRegion source{texture.handle, 0, 0, 0, 0, 0,
                                          iw, ih, 1};
        const SDL_GPUTextureTransferInfo destination{read.transfer, 0, iw, ih};
        SDL_DownloadFromGPUTexture(copy, &source, &destination);
        SDL_EndGPUCopyPass(copy);
        read.fence = SDL_SubmitGPUCommandBufferAndAcquireFence(command);
        if (read.fence == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, read.transfer);
            fail("SDL_SubmitGPUCommandBufferAndAcquireFence");
        }
        return read;
    }
    bool async_read_ready(const AsyncRead& read) {
        return SDL_QueryGPUFence(device_, read.fence);
    }
    template <typename Consume>
    void finish_download_async(AsyncRead& read, Consume&& consume) {
        if (!SDL_WaitForGPUFences(device_, true, &read.fence, 1)) {
            fail("SDL_WaitForGPUFences");
        }
        void* mapped = SDL_MapGPUTransferBuffer(device_, read.transfer, false);
        if (mapped == nullptr) {
            fail("SDL_MapGPUTransferBuffer async");
        }
        if (read.scale > 1) {
            const auto reduced = resscale::reduce_point(
                static_cast<const uint8_t*>(mapped), read.guest_w, read.guest_h,
                read.bpt, read.scale);
            consume(reduced.data(), reduced.size());
        } else {
            consume(static_cast<const uint8_t*>(mapped), read.size);
        }
        SDL_UnmapGPUTransferBuffer(device_, read.transfer);
        SDL_ReleaseGPUTransferBuffer(device_, read.transfer);
        SDL_ReleaseGPUFence(device_, read.fence);
        read = AsyncRead{};
    }

    // Raw texel bytes of a w x h region (pmfix3 TARGET_PROBE).
    std::vector<uint8_t> download_region_raw(Texture texture, uint32_t x, uint32_t y,
                                             uint32_t w, uint32_t h) {
        flush("download");
        ptrace_blit("download_region", texture.handle, 0);
        const uint32_t k = texture.scale;
        const uint32_t gw = w, gh = h;
        x *= k;
        y *= k;
        w *= k;
        h *= k;
        const size_t size = static_cast<size_t>(w) * h * texel_bytes(texture.format);
        auto* transfer = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, size);
        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        const SDL_GPUTextureRegion source{texture.handle, 0, 0, x, y, 0, w, h, 1};
        const SDL_GPUTextureTransferInfo destination{transfer, 0, w, h};
        SDL_DownloadFromGPUTexture(copy, &source, &destination);
        SDL_EndGPUCopyPass(copy);
        submit(command);
        if (!SDL_WaitForGPUIdle(device_)) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            fail("SDL_WaitForGPUIdle");
        }
        void* mapped = SDL_MapGPUTransferBuffer(device_, transfer, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            fail("SDL_MapGPUTransferBuffer download_region_raw");
        }
        std::vector<uint8_t> bytes(size);
        std::memcpy(bytes.data(), mapped, size);
        SDL_UnmapGPUTransferBuffer(device_, transfer);
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
        if (k > 1) {
            return resscale::reduce_point(bytes.data(), gw, gh,
                                          texel_bytes(texture.format), k);
        }
        return bytes;
    }

    std::vector<uint8_t> download(Texture texture, bool full = false) {
        flush("download");
        ptrace_blit("download", texture.handle, 0);
        const uint32_t iw = texture.width * texture.scale;
        const uint32_t ih = texture.height * texture.scale;
        const size_t texels = static_cast<size_t>(iw) * ih;
        const size_t size = texels * texel_bytes(texture.format);
        auto* transfer = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,
                                         size);
        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        const SDL_GPUTextureRegion source{texture.handle, 0, 0, 0, 0, 0,
                                          iw, ih, 1};
        const SDL_GPUTextureTransferInfo destination{transfer, 0, iw, ih};
        SDL_DownloadFromGPUTexture(copy, &source, &destination);
        SDL_EndGPUCopyPass(copy);
        submit(command);
        if (!SDL_WaitForGPUIdle(device_)) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            fail("SDL_WaitForGPUIdle");
        }
        void* mapped = SDL_MapGPUTransferBuffer(device_, transfer, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            fail("SDL_MapGPUTransferBuffer download");
        }
        std::vector<uint8_t> pixels;
        if (is_rgba8_family(texture.format)) {
            pixels.resize(size);
            std::memcpy(pixels.data(), mapped, size);
        } else {  // callers expect RGBA8 bytes
            pixels = texels_to_rgba8(texture.format,
                                     texel_bytes(texture.format),
                                     static_cast<const uint8_t*>(mapped), texels);
        }
        SDL_UnmapGPUTransferBuffer(device_, transfer);
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
        if (texture.scale > 1 && !full) {
            return resscale::reduce_box_rgba8(pixels.data(), texture.width,
                                              texture.height, texture.scale);
        }
        return pixels;
    }

    // pm-mfx step 3 (tools/sdl-patched only; nullptr on stock SDL / Vulkan):
    // borrowed MTLDevice / MTLCommandQueue and the current MTLTexture of a target.
    void* metal_device() const { return metal_device_; }
    void* metal_queue() const { return metal_queue_; }
    void* metal_texture(const Texture& texture) const {
        return metal_texture_fn_ != nullptr && texture.handle != nullptr
                   ? metal_texture_fn_(texture.handle)
                   : nullptr;
    }

private:
    struct Rec {
        SDL_GPUGraphicsPipeline* pipeline{};
        Texture target{};
        uint32_t vb_first{}, vb_count{};
        uint32_t vs_first{}, vs_count{};
        uint32_t ps_first{}, ps_count{};
        uint32_t index_offset{};
        uint32_t fragment_uniform{};  // index into uniforms_ (slot)
        uint32_t sub_first{}, sub_count{};
        bool has_vertex_uniform{};
    };
    struct Sub {
        uint32_t uniform{};  // slot
        uint32_t index_count{};
    };
    struct UniformSlot {
        uint32_t first{};  // into uniform_words_
        uint32_t bytes{};
    };

    using Clock = std::chrono::steady_clock;
    static Clock::time_point timing_now() {
        return gpu_timing_enabled() ? Clock::now() : Clock::time_point{};
    }
    void timing_note(Clock::time_point t0, bool flushing) {
        if (!gpu_timing_enabled()) {
            return;
        }
        const double ms =
            std::chrono::duration<double, std::milli>(Clock::now() - t0)
                .count();
        if (flushing) {
            timing_flush_ms_ += ms;
        } else {
            timing_record_ms_ += ms;
            ++timing_calls_;
            if (timing_calls_ % 500 == 0) {
                std::fprintf(stderr,
                             "GPU-TIMING batch=%d calls=%llu record_ms/call=%.4f "
                             "flush_ms/call=%.4f (last 500: record=%.1f "
                             "flush=%.1f ms)\n",
                             gpu_batch_enabled() ? 1 : 0,
                             static_cast<unsigned long long>(timing_calls_),
                             timing_record_ms_ / timing_calls_,
                             timing_flush_ms_ / timing_calls_,
                             timing_record_ms_ - timing_last_record_,
                             timing_flush_ms_ - timing_last_flush_);
                if (gpu_batch_mode() == 2) {
                    std::fprintf(stderr,
                                 "GPU-STREAM draws=%llu passes=%llu submits=%llu\n",
                                 static_cast<unsigned long long>(stat_draws_),
                                 static_cast<unsigned long long>(stat_passes_),
                                 static_cast<unsigned long long>(stat_submits_));
                }
                timing_last_record_ = timing_record_ms_;
                timing_last_flush_ = timing_flush_ms_;
            }
        }
    }

    Rec begin_rec(SDL_GPUGraphicsPipeline* pipeline, Texture target,
                  std::span<const VertexStream> streams,
                  std::span<const Texture> vertex_sampled,
                  std::span<const Texture> sampled) {
        Rec rec;
        rec.pipeline = pipeline;
        rec.target = target;
        rec.vb_first = static_cast<uint32_t>(vb_pool_.size());
        rec.vb_count = static_cast<uint32_t>(streams.size());
        for (const auto& stream : streams) {
            vb_pool_.push_back(stage_vertex(stream));
        }
        rec.vs_first = static_cast<uint32_t>(tex_pool_.size());
        rec.vs_count = static_cast<uint32_t>(vertex_sampled.size());
        for (const auto& t : vertex_sampled) {
            tex_pool_.push_back(t.handle);
        }
        rec.ps_first = static_cast<uint32_t>(tex_pool_.size());
        rec.ps_count = static_cast<uint32_t>(sampled.size());
        for (const auto& t : sampled) {
            tex_pool_.push_back(t.handle);
        }
        return rec;
    }

    bool same_samplers(const Rec& a, const Rec& b, bool vertex) const {
        const uint32_t af = vertex ? a.vs_first : a.ps_first;
        const uint32_t ac = vertex ? a.vs_count : a.ps_count;
        const uint32_t bf = vertex ? b.vs_first : b.ps_first;
        const uint32_t bc = vertex ? b.vs_count : b.ps_count;
        return ac == bc &&
               std::equal(tex_pool_.begin() + af, tex_pool_.begin() + af + ac,
                          tex_pool_.begin() + bf);
    }

    // pm30: a resident vector's GPU home: its own buffer (offset 0) or a
    // range of a slab buffer (NWIIU_RESIDENT_SLAB); `keep` owns either.
    struct ResidentVertexBuffer {
        std::shared_ptr<void> keep;  // dedicated buffer or slab region
        SDL_GPUBuffer* buffer{};
        uint32_t offset{};
        explicit operator bool() const { return buffer != nullptr; }
    };
    struct VertexBinding {
        SDL_GPUBuffer* buffer{}; // null selects the transient batch buffer
        uint32_t offset{};
        ResidentGeometryCache<ResidentVertexBuffer>::EntryPtr owner;
    };
    VertexBinding stage_vertex(const VertexStream& stream) {
        if (resident_reuse_ && gpu_batch_mode() == 2 && stream.view &&
            !stream.view->empty() && stream.view->size() % 4 == 0) {
            auto entry = resident_vertices_.get(stream.view, [&] {
                const auto size = static_cast<uint32_t>(stream.view->size());
                ResidentVertexBuffer resource = slab_cfg_.on ? slab_resident(size)
                                                             : ResidentVertexBuffer{};
                if (!resource) {
                    SDL_GPUBufferCreateInfo info{};
                    info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
                    info.size = size;
                    auto* raw = SDL_CreateGPUBuffer(device_, &info);
                    if (!raw) return ResidentVertexBuffer{};
                    resource.keep = std::shared_ptr<SDL_GPUBuffer>(raw,
                        [device = device_](SDL_GPUBuffer* buffer) {
                            SDL_ReleaseGPUBuffer(device, buffer);
                        });
                    resource.buffer = raw;
                    resource.offset = 0;
                    if (slab_pool_) {
                        ++slab_pool_->dedicated;
                        slab_pool_->dedicated_bytes += rslab::page_rounded(size);
                        resource.keep = std::make_shared<DedicatedHold>(
                            std::static_pointer_cast<SDL_GPUBuffer>(resource.keep),
                            slab_pool_, rslab::page_rounded(size));
                    }
                }
                const auto offset = stage(stream.bytes());
                resident_uploads_.push_back(
                    {resource.keep, resource.buffer, offset, resource.offset, size});
                return resource;
            });
            if (entry) return {entry->resource.buffer, entry->resource.offset, std::move(entry)};
        }
        const auto copy = [&] { return stage(stream.bytes()); };
        if (!(stage_reuse_ || stage_trace_) || !stream.view) return {nullptr, copy(), {}};
        return {nullptr, vertex_stage_cache_.stage(stream.view, stage_reuse_, copy), {}};
    }
    uint32_t stage(std::span<const uint8_t> bytes) {
        const size_t offset = arena_.alloc(bytes.size());
        if (stage_.size() < arena_.used()) {
            stage_.resize(std::max(arena_.used(), stage_.size() * 2));
        }
        if (!bytes.empty()) {
            std::memcpy(stage_.data() + offset, bytes.data(), bytes.size());
        }
        return static_cast<uint32_t>(offset);
    }

    uint32_t stage_uniform(std::span<const uint32_t> words) {
        const uint32_t first = static_cast<uint32_t>(uniform_words_.size());
        uniform_words_.insert(uniform_words_.end(), words.begin(), words.end());
        uniforms_.push_back({first,
                             static_cast<uint32_t>(words.size_bytes())});
        return static_cast<uint32_t>(uniforms_.size() - 1);
    }
    const void* uni_bytes(uint32_t slot) const {
        return uniform_words_.data() + uniforms_[slot].first;
    }
    uint32_t uni_size(uint32_t slot) const { return uniforms_[slot].bytes; }

    // pmspeed NWIIU_BATCH_FLUSH=<n> (BATCH=2 only, default 2048 = legacy): submit
    // the recorded stream every n entries so the GPU renders while the CPU
    // keeps recording the rest of the frame (without it the whole frame is
    // submitted at the scan copy and the GPU idles until then).
    static size_t batch_flush_entries() {
        static const size_t n = envparse::count_at_least(
            std::getenv("NWIIU_BATCH_FLUSH"), 8, BatchLimits{}.max_records);
        return n;
    }

    void maybe_full() {
        if (gpu_batch_mode() == 2) {
            static const size_t limit = [] {
                const char* v = std::getenv("NWIIU_GPU_BATCH_LIMIT");
                return v != nullptr ? static_cast<size_t>(std::strtoul(v, nullptr, 10)) : size_t{0};
            }();
            // gbuf NWIIU_BATCH_PASS_ALIGN (cap != 0): hard limits flush now; the
            // soft count only marks the batch due (flushed at the next entry
            // that starts a new pass, see align_before_draw, or at frame end).
            if (const char* why = gate_.after_entry(
                    arena_.used(), stream_.size(),
                    stream::BatchCaps{24u << 20, batch_flush_entries(), pass_align_cap(),
                                      limit})) {
                flush(why);
            }
            return;
        }
        if (batch_full(arena_.used(), recs_.size())) {
            flush();
        }
    }

    // cspresent NWIIU_TEX_UPLOAD_BATCH (tex_upload_batch.h). True = the
    // operation joins the staged batch (caller then upl_put()s its bytes and
    // records its copies); false = take the direct one-off path.
    bool upl_begin(SDL_GPUTexture* handle, size_t staged_bytes) {
        if (!upl_cfg_.on || handle == nullptr || (gpu_sync_bits() & 2u) != 0) {
            return false;
        }
        const auto admit = upl_.admit(handle, staged_bytes);
        if (admit == texbatch::Admit::direct) {
            ++upl_stats_.direct;
            return false;
        }
        if (admit == texbatch::Admit::submit_first) {
            ++upl_stats_.forced;
            flush_uploads();
        }
        if (upl_tb_ == nullptr) {
            upl_tb_ = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, upl_.capacity());
            std::fprintf(stderr, "TEX-UPLOAD-BATCH on staging=%zu MB\n", upl_.capacity() >> 20);
        }
        if (upl_map_ == nullptr) {
            // cycle=true: SDL_GPU rotates to another backing buffer while the
            // previous batch is still in flight (the staging ring).
            upl_map_ = static_cast<uint8_t*>(SDL_MapGPUTransferBuffer(device_, upl_tb_, true));
            if (upl_map_ == nullptr) {
                fail("SDL_MapGPUTransferBuffer upload batch");
            }
        }
        upl_.begin_op(handle);
        ++upl_stats_.ops;
        return true;
    }
    size_t upl_put(const uint8_t* bytes, size_t size) {
        const size_t at = upl_.reserve(size);
        std::memcpy(upl_map_ + at, bytes, size);
        upl_stats_.bytes += size;
        return at;
    }
    void flush_uploads() {
        if (upl_.empty() || upl_flushing_) {
            return;
        }
        upl_flushing_ = true;
        framecost::Scope cost(framecost::Texture);
        if (ptrace_range_.contains(stage_swap_)) {
            std::fprintf(stderr, "PB swap=%u texbatch copies=%zu mips=%zu\n", stage_swap_,
                         upl_.copies().size(), upl_.generate().size());
        }
        SDL_UnmapGPUTransferBuffer(device_, upl_tb_);
        upl_map_ = nullptr;
        auto* command = SDL_AcquireGPUCommandBuffer(device_);
        if (command == nullptr) {
            upl_flushing_ = false;
            fail("SDL_AcquireGPUCommandBuffer upload batch");
        }
        SDL_GPUCopyPass* copy = nullptr;
        for (const auto& step : texbatch::plan(upl_)) {
            if (step.kind == texbatch::StepKind::copy) {
                const auto& c = upl_.copies()[step.index];
                if (copy == nullptr) copy = SDL_BeginGPUCopyPass(command);
                const SDL_GPUTextureTransferInfo src{upl_tb_, static_cast<uint32_t>(c.offset),
                                                     c.width, c.height};
                const SDL_GPUTextureRegion dst{static_cast<SDL_GPUTexture*>(c.texture),
                                               c.level, 0, 0, 0, 0, c.width, c.height, 1};
                SDL_UploadToGPUTexture(copy, &src, &dst, false);
            } else {
                if (copy != nullptr) {
                    SDL_EndGPUCopyPass(copy);
                    copy = nullptr;
                }
                SDL_GenerateMipmapsForGPUTexture(
                    command, static_cast<SDL_GPUTexture*>(upl_.generate()[step.index]));
            }
        }
        if (copy != nullptr) SDL_EndGPUCopyPass(copy);
        upl_.clear();
        upl_flushing_ = false;
        submit(command);
        if (++upl_stats_.batches % 2000 == 0) {
            std::fprintf(stderr,
                         "TEX-UPLOAD-BATCH batches=%llu ops=%llu (%.1f/batch) MB=%.1f direct=%llu "
                         "forced=%llu\n",
                         static_cast<unsigned long long>(upl_stats_.batches),
                         static_cast<unsigned long long>(upl_stats_.ops),
                         double(upl_stats_.ops) / double(upl_stats_.batches),
                         double(upl_stats_.bytes) / (1 << 20),
                         static_cast<unsigned long long>(upl_stats_.direct),
                         static_cast<unsigned long long>(upl_stats_.forced));
        }
    }

    void ensure_batch_buffers(size_t bytes) {
        const size_t need = ring_capacity(bytes, 4u << 20);
        if (need <= batch_capacity_ && batch_buffer_ != nullptr) {
            return;
        }
        if (batch_transfer_ != nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, batch_transfer_);
        }
        if (batch_buffer_ != nullptr) {
            SDL_ReleaseGPUBuffer(device_, batch_buffer_);
        }
        batch_transfer_ =
            transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, need);
        SDL_GPUBufferCreateInfo info{};
        info.usage = SDL_GPU_BUFFERUSAGE_VERTEX | SDL_GPU_BUFFERUSAGE_INDEX;
        info.size = static_cast<uint32_t>(need);
        batch_buffer_ = SDL_CreateGPUBuffer(device_, &info);
        if (batch_buffer_ == nullptr) {
            fail("SDL_CreateGPUBuffer batch");
        }
        batch_capacity_ = need;
    }

    // batch state (render thread only)
    std::vector<Rec> recs_;
    stream::Stream stream_;
    uint64_t stat_passes_{}, stat_submits_{}, stat_draws_{};
    std::vector<Sub> subs_;
    std::vector<VertexBinding> vb_pool_;
    std::vector<SDL_GPUTexture*> tex_pool_;
    std::vector<UniformSlot> uniforms_;
    std::vector<uint32_t> uniform_words_;
    std::vector<uint8_t> stage_;
    StageArena arena_;
    VertexStageCache vertex_stage_cache_;
    // pm30 NWIIU_RESIDENT_SLAB (resident_slab.h): slab buffers for resident
    // vertex data. Render thread only. Shared so region holders that outlive
    // the SplashGpu members only touch the allocator (buffers are released in
    // ~SplashGpu before the device).
    struct SlabPool {
        SDL_GPUDevice* device{};
        rslab::Allocator alloc;
        std::vector<SDL_GPUBuffer*> buffers;
        uint64_t dedicated{}, dedicated_bytes{};  // live entries outside slabs
        SlabPool(SDL_GPUDevice* d, const rslab::Config& c) : device(d), alloc(c) {}
        void free(const rslab::Region& r) {
            if (!alloc.free(r)) return;
            if (r.slab < buffers.size() && buffers[r.slab] != nullptr) {
                if (device != nullptr) SDL_ReleaseGPUBuffer(device, buffers[r.slab]);
                buffers[r.slab] = nullptr;
            }
        }
        void release_all() {
            for (auto*& b : buffers) {
                if (b != nullptr && device != nullptr) SDL_ReleaseGPUBuffer(device, b);
                b = nullptr;
            }
            device = nullptr;
        }
    };
    struct SlabHold {  // one region; returned when the last owner drops
        std::shared_ptr<SlabPool> pool;
        rslab::Region region;
        SlabHold(std::shared_ptr<SlabPool> p, rslab::Region r) : pool(std::move(p)), region(r) {}
        SlabHold(const SlabHold&) = delete;
        SlabHold& operator=(const SlabHold&) = delete;
        ~SlabHold() { pool->free(region); }
    };
    struct DedicatedHold {  // dedicated buffer while slabs are on (counted)
        std::shared_ptr<SDL_GPUBuffer> buffer;
        std::shared_ptr<SlabPool> pool;
        uint64_t bytes{};
        DedicatedHold(std::shared_ptr<SDL_GPUBuffer> b, std::shared_ptr<SlabPool> p, uint64_t n)
            : buffer(std::move(b)), pool(std::move(p)), bytes(n) {}
        DedicatedHold(const DedicatedHold&) = delete;
        DedicatedHold& operator=(const DedicatedHold&) = delete;
        ~DedicatedHold() {
            --pool->dedicated;
            pool->dedicated_bytes -= bytes;
        }
    };
    ResidentVertexBuffer slab_resident(uint32_t size) {
        if (!slab_pool_) slab_pool_ = std::make_shared<SlabPool>(device_, slab_cfg_);
        auto& pool = *slab_pool_;
        if (pool.device == nullptr) return {};
        bool created = false;
        const auto region = pool.alloc.alloc(size, &created);
        if (!region) return {};
        if (pool.buffers.size() <= region->slab) pool.buffers.resize(region->slab + 1, nullptr);
        if (created || pool.buffers[region->slab] == nullptr) {
            SDL_GPUBufferCreateInfo info{};
            info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
            info.size = pool.alloc.config().slab_bytes;
            pool.buffers[region->slab] = SDL_CreateGPUBuffer(device_, &info);
            if (pool.buffers[region->slab] == nullptr) {
                pool.free(*region);
                return {};
            }
        }
        ResidentVertexBuffer r;
        r.keep = std::make_shared<SlabHold>(slab_pool_, *region);
        r.buffer = pool.buffers[region->slab];
        r.offset = region->offset;
        return r;
    }
    struct ResidentUpload {
        std::shared_ptr<void> keep;  // holds the buffer / region until encoded
        SDL_GPUBuffer* buffer{};
        uint32_t offset{}, destination{}, bytes{};
    };
    rslab::Config slab_cfg_{rslab::parse(std::getenv("NWIIU_RESIDENT_SLAB"))};
    std::shared_ptr<SlabPool> slab_pool_;
    // A fountain frame uses ~3,800 stream bindings; 2,048 entries thrashed
    // below 10 MiB. Keep two frames' identities while retaining the byte bound.
    ResidentGeometryCache<ResidentVertexBuffer> resident_vertices_{64u << 20, 8192};
    std::vector<ResidentUpload> resident_uploads_;
    bool resident_reuse_{};
    struct FlushCost { double plan{}, upload{}, encode{}, submit{}; } flush_cost_;
    bool stage_reuse_{},stage_trace_{};
    passtrace::Range ptrace_range_{passtrace::parse_range(std::getenv("NWIIU_PASS_TRACE"))};
    passtrace::Ids ptrace_ids_;
    const char* flush_why_{"ext"};
    stream::BatchGate gate_;  // gbuf: batch flush control (pass-align due state)
    uint32_t gb_frames_{};
    uint64_t copy_dedup_skipped_{};  // gbuf NWIIU_COPY_DEDUP, per 30 frames
    struct LoadStoreStats {
        uint64_t passes{}, color_att{}, depth_att{}, color_dc{}, depth_dc{}, stencil_dc{};
    } ls_;
    std::map<std::string, uint64_t> flush_why_count_;  // per 30 frames, gbuf diag
    uint32_t stage_swap_{},stage_batch_in_frame_{},stage_report_frames_{},stage_trace_batches_{};
    uint64_t stage_batches_{},stage_draws_{},stage_passes_{},stage_uploaded_{};
    SDL_GPUTransferBuffer* batch_transfer_{};
    // cspresent NWIIU_TEX_UPLOAD_BATCH
    texbatch::Config upl_cfg_{texbatch::parse(std::getenv("NWIIU_TEX_UPLOAD_BATCH"),
                                              std::getenv("NWIIU_TEX_UPLOAD_BATCH_MB"))};
    texbatch::Batch upl_{upl_cfg_.cap_bytes};
    SDL_GPUTransferBuffer* upl_tb_{};
    uint8_t* upl_map_{};
    bool upl_flushing_{};
    texbatch::Stats upl_stats_{};
    SDL_GPUBuffer* batch_buffer_{};
    size_t batch_capacity_{};
    double timing_record_ms_{}, timing_flush_ms_{}, timing_last_record_{},
        timing_last_flush_{};
    uint64_t timing_calls_{}, timing_draws_{};
    [[noreturn]] static void fail(const char* operation) {
        throw std::runtime_error(std::string{operation} + ": " +
                                 SDL_GetError());
    }

    static std::vector<HostFormat> target_formats(const Texture& target,
                                                  const DrawExtras& extras) {
        std::vector<HostFormat> formats{target.format};
        for (const auto& t : extras.mrt) {
            formats.push_back(t.format);
        }
        return formats;
    }

    static uint32_t fill_color_targets(std::array<SDL_GPUColorTargetInfo, 8>& out,
                                       const Texture& target,
                                       const DrawExtras& extras) {
        uint32_t count = 0;
        const auto add = [&](const Texture& t) {
            out[count++] = SDL_GPUColorTargetInfo{
                t.handle, 0, 0, {}, SDL_GPU_LOADOP_LOAD, SDL_GPU_STOREOP_STORE,
                nullptr, 0, 0, false, false, 0, 0};
        };
        add(target);
        for (const auto& t : extras.mrt) {
            if (count < out.size()) add(t);
        }
        return count;
    }

    SDL_GPUDepthStencilTargetInfo depth_target_info(Texture depth,
                                                    const DepthClear& clear,
                                                    bool depth_dont_store = false,
                                                    bool stencil_dont_store = false) {
        SDL_GPUDepthStencilTargetInfo info{};
        info.texture = depth.handle;
        info.clear_depth = clear.depth_value;
        info.load_op = clear.depth ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
        info.store_op = depth_dont_store ? SDL_GPU_STOREOP_DONT_CARE : SDL_GPU_STOREOP_STORE;
        info.stencil_load_op =
            clear.stencil ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
        info.stencil_store_op =
            stencil_dont_store ? SDL_GPU_STOREOP_DONT_CARE : SDL_GPU_STOREOP_STORE;
        info.clear_stencil = clear.stencil_value;
        return info;
    }

    SDL_GPURenderPass* begin_draw_pass(SDL_GPUCommandBuffer* command,
                                       const SDL_GPUColorTargetInfo* color,
                                       uint32_t color_count,
                                       const Raster* raster) {
        if (raster != nullptr && raster->depth.handle != nullptr) {
            const auto depth = depth_target_info(raster->depth, raster->clear);
            return SDL_BeginGPURenderPass(command, color, color_count, &depth);
        }
        return SDL_BeginGPURenderPass(command, color, color_count, nullptr);
    }

    void apply_raster_dynamic(SDL_GPURenderPass* pass, const Raster* raster,
                              uint32_t scale = 1) {
        if (raster == nullptr || (raster->key >> 63) == 0) {
            return;
        }
        if (raster->viewport) {
            const auto& v = *raster->viewport;
            const auto q = resscale::scale_rect(
                {v.rect.x, v.rect.y, v.rect.w, v.rect.h}, scale);
            const SDL_GPUViewport viewport{q.x, q.y, q.w, q.h, v.min_depth,
                                           v.max_depth};
            SDL_SetGPUViewport(pass, &viewport);
        }
        if (raster->scissor) {
            const auto& r = *raster->scissor;
            const auto q = resscale::scale_scissor({r.x, r.y, r.w, r.h}, scale);
            const SDL_Rect rect{q.x, q.y, q.w, q.h};
            SDL_SetGPUScissor(pass, &rect);
        }
        SDL_SetGPUStencilReference(pass, raster->stencil_ref);
    }

    SDL_GPUCommandBuffer* command_buffer() {
        // cspresent NWIIU_TEX_UPLOAD_BATCH: staged uploads go on the queue
        // before any other command buffer (same order as unbatched uploads).
        flush_uploads();
        auto* command = SDL_AcquireGPUCommandBuffer(device_);
        if (command == nullptr) {
            fail("SDL_AcquireGPUCommandBuffer");
        }
        return command;
    }

    void submit(SDL_GPUCommandBuffer* command) {
        if (!SDL_SubmitGPUCommandBuffer(command)) {
            fail("SDL_SubmitGPUCommandBuffer");
        }
    }

    SDL_GPUTransferBuffer* transfer_buffer(SDL_GPUTransferBufferUsage usage,
                                            size_t size) {
        SDL_GPUTransferBufferCreateInfo info{};
        info.usage = usage;
        info.size = static_cast<uint32_t>(size);
        auto* transfer = SDL_CreateGPUTransferBuffer(device_, &info);
        if (transfer == nullptr) {
            fail("SDL_CreateGPUTransferBuffer");
        }
        return transfer;
    }

    std::pair<SDL_GPUBuffer*, SDL_GPUTransferBuffer*> upload_buffer(
        SDL_GPUCopyPass* copy, SDL_GPUBufferUsageFlags usage,
        std::span<const uint8_t> bytes) {
        SDL_GPUBufferCreateInfo buffer_info{};
        buffer_info.usage = usage;
        buffer_info.size = static_cast<uint32_t>(bytes.size());
        auto* buffer = SDL_CreateGPUBuffer(device_, &buffer_info);
        if (buffer == nullptr) {
            fail("SDL_CreateGPUBuffer");
        }
        auto* transfer = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD,
                                         bytes.size());
        void* mapped = SDL_MapGPUTransferBuffer(device_, transfer, false);
        if (mapped == nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, transfer);
            SDL_ReleaseGPUBuffer(device_, buffer);
            fail("SDL_MapGPUTransferBuffer buffer");
        }
        std::memcpy(mapped, bytes.data(), bytes.size());
        SDL_UnmapGPUTransferBuffer(device_, transfer);
        const SDL_GPUTransferBufferLocation source{transfer, 0};
        const SDL_GPUBufferRegion destination{
            buffer, 0, static_cast<uint32_t>(bytes.size())};
        SDL_UploadToGPUBuffer(copy, &source, &destination, false);
        return {buffer, transfer};
    }

    // pmasync: with NWIIU_SHADER_ASYNC=1 a render-thread miss queues the build
    // on the worker pool and returns nullptr (the caller skips the draw);
    // nullptr is never returned when the gate is off or after the skip cap.
    SDL_GPUGraphicsPipeline* graphics_pipeline(
        const std::tuple<uint32_t, uint32_t, uint32_t>& base_key,
        const LatteTranslation& translated,
        std::span<const VertexStream> streams,
        std::span<const HostFormat> formats, uint64_t raster_key,
        uint32_t mrt_masks = 0,
        const std::array<uint32_t, 7>& mrt_blend = {}) {
        if (!shader_async::enabled()) {
            return build_pipeline(base_key, translated, streams, formats,
                                  raster_key, mrt_masks, mrt_blend);
        }
        const uint64_t format_pack =
            host_format_pack(formats.data(), formats.size());
        const PipelineKey pkey{std::get<0>(base_key), std::get<1>(base_key),
                               std::get<2>(base_key), format_pack, raster_key,
                               mrt_masks, mrt_blend};
        const auto lookup = [&]() -> SDL_GPUGraphicsPipeline* {
            std::lock_guard lock(pipelines_mutex_);
            const auto found = pipelines_.find(pkey);
            return found != pipelines_.end() ? found->second : nullptr;
        };
        if (auto* hit = lookup()) {
            return hit;
        }
        if (shader_async::on_worker_flag()) {
            return build_pipeline(base_key, translated, streams, formats,
                                  raster_key, mrt_masks, mrt_blend);
        }
        uint64_t blend_fold = 0;
        for (const auto w : mrt_blend) {
            blend_fold = (blend_fold * 0x100000001B3ull) ^ w;
        }
        auto& queue = shader_async::queue();
        const shader_async::Key akey{
            shader_async::kKindPipeline,
            static_cast<uint64_t>(std::get<0>(base_key)) |
                static_cast<uint64_t>(std::get<1>(base_key)) << 32,
            static_cast<uint64_t>(std::get<2>(base_key)) |
                static_cast<uint64_t>(mrt_masks) << 32,
            format_pack, raster_key ^ blend_fold};
        if (!progress::t_replay_thread) {  // the render thread, not prewarm
            std::vector<VertexStream> stream_copy;
            stream_copy.reserve(streams.size());
            for (const auto& s : streams) {
                stream_copy.push_back({s.location, s.format, s.pitch, {}});
            }
            const std::vector<HostFormat> format_copy(formats.begin(),
                                                      formats.end());
            auto job = [this, base_key, translated_copy = translated,
                        stream_copy = std::move(stream_copy), format_copy,
                        raster_key, mrt_masks, mrt_blend] {
                progress::t_replay_thread = true;  // not a render-thread stall
                const uint64_t t0 = progress::now_ms();
                const size_t had = pipeline_count();
                build_pipeline(base_key, translated_copy, stream_copy,
                               format_copy, raster_key, mrt_masks, mrt_blend);
                const uint64_t ms = progress::now_ms() - t0;
                if (pipeline_count() != had) {  // S0: a real build, not a hit
                    progress::counters().live_async.fetch_add(
                        1, std::memory_order_relaxed);
                }
                if (ms > progress::kStallMs) {
                    std::fprintf(stderr,
                                 "SHADER-ASYNC pipeline %08x%08x blend=%08x "
                                 "ms=%llu\n",
                                 std::get<1>(base_key), std::get<0>(base_key),
                                 std::get<2>(base_key),
                                 static_cast<unsigned long long>(ms));
                }
            };
            switch (queue.request(akey, std::move(job),
                                  [&] { return lookup() != nullptr; })) {
            case shader_async::Verdict::skip:
                return nullptr;
            case shader_async::Verdict::ready:
                if (auto* hit = lookup()) {
                    return hit;
                }
                break;
            case shader_async::Verdict::inline_build:
                break;
            }
        }
        // Prewarm worker or skip-cap fallback: build here, and tell the queue
        // so a draw that misses meanwhile skips instead of queueing a twin.
        const bool external = queue.begin_external(akey);
        struct Release {
            shader_async::Queue& q;
            const shader_async::Key& k;
            bool on;
            ~Release() {
                if (on) {
                    q.end_external(k);
                }
            }
        } release{queue, akey, external};
        return build_pipeline(base_key, translated, streams, formats,
                              raster_key, mrt_masks, mrt_blend);
    }

    SDL_GPUGraphicsPipeline* build_pipeline(
        const std::tuple<uint32_t, uint32_t, uint32_t>& base_key,
        const LatteTranslation& translated,
        std::span<const VertexStream> streams,
        std::span<const HostFormat> formats, uint64_t raster_key,
        uint32_t mrt_masks = 0,
        const std::array<uint32_t, 7>& mrt_blend = {}) {
        framecost::Scope pipe_cost(framecost::Pipeline);
        const uint64_t format_pack =
            host_format_pack(formats.data(), formats.size());
        const PipelineKey pkey{std::get<0>(base_key), std::get<1>(base_key),
                               std::get<2>(base_key), format_pack, raster_key,
                               mrt_masks, mrt_blend};
        const auto& key = base_key;
        {
            std::lock_guard lock(pipelines_mutex_);
            if (const auto found = pipelines_.find(pkey);
                found != pipelines_.end()) {
                return found->second;
            }
        }
        // The background tail of the tiered prewarm may be about to build exactly this pipeline:
        // wait for it (compile card) instead of compiling on demand, then look again.
        if (auto* tail_cache = shcache::ShaderCache::instance();
            tail_cache != nullptr && tail_cache->hold_for_prewarm_tail()) {
            std::lock_guard lock(pipelines_mutex_);
            if (const auto found = pipelines_.find(pkey); found != pipelines_.end()) {
                return found->second;
            }
        }
        // Miss: a live compile when this is the render thread (progress card /
        // stall counters); prewarm threads are excluded by t_replay_thread.
        progress::LiveScope live_compile(progress::LiveKind::pipeline);
        const bool metal = backend_ == msl::Backend::metal;
        const auto card_fragment = metal ? msl::color_splash_card_fragment(translated.fragment_spirv)
                                         : msl::ColorSplashCardFragment::none;
        const bool original_card_fragment = card_fragment != msl::ColorSplashCardFragment::none;
        const bool optimize_fragment = optimize_fragments_ && !original_card_fragment;
        // pm-silhouette narrowing (both backends): the injected
        // gl_FragDepth = FragCoord.z (NWIIU_DISCARD_FRAGDEPTH) stays only for
        // pipelines whose depth test is EQUAL/LEQUAL; elsewhere it is stripped
        // from the SPIR-V so the draw keeps early-Z (broad: 30 -> 20 fps).
        const auto raster_info = unpack_raster_key(raster_key);
        const bool has_depth_target = raster_info && raster_info->has_depth;
        const bool injected_depth =
            msl::fragdepth_is_fragcoord_z_only(translated.fragment_spirv);
        std::vector<uint32_t> stripped_fs;
        const std::vector<uint32_t>* fs_spirv = &translated.fragment_spirv;
        float fragdepth_bias = 0.0f;
        if (injected_depth) {
            static const bool need_write = [] {
                const char* v = std::getenv("NWIIU_FRAGDEPTH_NEED_WRITE");
                return v != nullptr && v[0] == '1';
            }();
            static const bool log_pipes = [] {
                const char* v = std::getenv("NWIIU_FRAGDEPTH_LOG");
                return v != nullptr && v[0] == '1';
            }();
            static const int color_mode = [] {
                const char* v = std::getenv("NWIIU_FRAGDEPTH_NEED_COLOR");
                return v == nullptr ? 0 : v[0] == '1' ? 1 : v[0] == '2' ? 2 : 0;
            }();
            bool color_write = !raster_info.has_value();  // no raster = default mask
            if (raster_info) {
                const size_t n = std::max<size_t>(formats.size(), 1);
                for (size_t i = 0; i < n && i < 8; ++i)
                    color_write = color_write ||
                                  packed_write_mask(mrt_masks, raster_info->color_mask,
                                                    static_cast<unsigned>(i)) != 0;
            }
            const bool keep = msl::keep_frag_depth(
                has_depth_target, true, has_depth_target && raster_info->depth_test,
                has_depth_target ? raster_info->depth_func : 0u,
                has_depth_target && raster_info->depth_write, need_write, color_write,
                color_mode);
            if (log_pipes) {
                std::fprintf(stderr,
                             "FRAGDEPTH-PIPE ps=%08x target=%d test=%d func=%u write=%d "
                             "color=%d keep=%d\n",
                             std::get<1>(base_key), has_depth_target ? 1 : 0,
                             has_depth_target && raster_info->depth_test ? 1 : 0,
                             has_depth_target ? unsigned(raster_info->depth_func) : 0u,
                             has_depth_target && raster_info->depth_write ? 1 : 0,
                             color_write ? 1 : 0, keep ? 1 : 0);
            }
            // NWIIU_FRAGDEPTH_BIAS=<c> (diagnostic arm, default off): instead of
            // the shader write, a kept pipeline gets a constant depth bias of c
            // (D32F units; -1 = one ulp nearer under LEQUAL) and keeps early-Z.
            static const float bias = [] {
                const char* v = std::getenv("NWIIU_FRAGDEPTH_BIAS");
                return v != nullptr ? static_cast<float>(std::atof(v)) : 0.0f;
            }();
            if (keep && bias != 0.0f) fragdepth_bias = bias;
            if (!keep || bias != 0.0f) {
                stripped_fs = msl::strip_injected_fragdepth(translated.fragment_spirv);
                fs_spirv = &stripped_fs;
            }
        }
        std::vector<uint32_t> folded_fs;
        if (latte_alpha_fold_enabled()) {  // every pipeline: no unspecialised constant
            const bool off = (raster_key >> 63) != 0 && (raster_key & kRasterKeyAlphaOff) != 0;
            folded_fs = msl::fold_alpha_test(*fs_spirv, !off, kLatteAlphaFoldSpecId);
            fs_spirv = &folded_fs;
        }
        // Preserve the existing injected-depth and alpha-test specialization
        // before optimization. Vertex position math remains untouched.
        std::filesystem::path msl_dir;
        if (metal) {
            if (auto* cache = shcache::ShaderCache::instance();
                cache != nullptr && !cache->read_only()) {
                msl_dir = cache->disk().dir();
            }
        }
        // csshaderlist S3: with NWIIU_SHADER_OPT_CACHE=1 the Metal path keys the
        // fragment MSL on the pre-optimizer SPIR-V and runs the optimizer only
        // on an MSL miss (fragment_msl filled here, the converter below skipped).
        const bool opt_cached = metal && optimize_fragment && !msl_dir.empty() &&
                                msl::opt_cache_enabled();
        std::string fragment_msl;
        if (opt_cached) {
            fragment_msl = msl::convert_cached_optimized(
                msl_dir, *fs_spirv, msl::Stage::fragment,
                static_cast<uint32_t>(translated.ps_sampler_slots.size()),
                has_depth_target, &spirvopt::optimize_fragment);
        }
        std::vector<uint32_t> optimized_fs;
        if (optimize_fragment && !opt_cached) {
            optimized_fs = spirvopt::optimize_fragment(*fs_spirv);
            fs_spirv = &optimized_fs;
        }
        std::string vertex_msl;
        std::optional<std::string> specialized_vs;
        if (metal) {
            const auto& dir = msl_dir;
            vertex_msl = msl::convert_cached(
                dir, translated.vertex_spirv, msl::Stage::vertex,
                static_cast<uint32_t>(translated.vs_sampler_slots.size()));
            // No depth attachment: Metal refuses a pipeline whose fragment
            // shader writes depth (a native Latte depth export too).
            if (!opt_cached) {
                fragment_msl = msl::convert_cached(
                    dir, *fs_spirv, msl::Stage::fragment,
                    static_cast<uint32_t>(translated.ps_sampler_slots.size()),
                    has_depth_target);
            }
            // NWIIU_MSL_OVERRIDE_DIR and NWIIU_MSL_SCALAR_REGS (+ the required list) match
            // the hash of the unsalted text; the NWIIU_METAL_COLD_SALT diag comment is added
            // below, after the static vertex specialization (which fingerprints the text too).
            // The exact-fingerprint vertex specialization runs BEFORE the generic scalar
            // rewrite (that rewrite changes the text, the fingerprint would no longer match).
            static const bool specialize_vertex =
                envparse::flag(std::getenv("NWIIU_MSL_STATIC_VS_REGS"));
            const auto vs_hash = std::get<0>(key);
            vertex_msl = msl::metal_vertex_text_passes_env(
                std::move(vertex_msl),
                specialize_vertex &&
                    (vs_hash == 0xe88edb54 || vs_hash == 0xca1e7d00 || vs_hash == 0xd43292a4),
                true, &specialized_vs);
            if (original_card_fragment) {
                if (auto override_source = msl::msl_override(fragment_msl)) {
                    fragment_msl = std::move(*override_source);
                }
            } else {
                fragment_msl = msl::metal_text_passes_env(std::move(fragment_msl), "ps", false);
            }
            // Late depth testing preserves the alpha-tested TV card face on Metal.
            // Write the incoming depth while keeping the existing comparison.
            if (card_fragment == msl::ColorSplashCardFragment::tv && has_depth_target &&
                raster_info->depth_test &&
                (raster_info->depth_func == 2 || raster_info->depth_func == 3)) {
                // The gray card face and its pre-pass can differ by a few depth
                // steps on Metal. Use the paper depth tolerance for LEQUAL.
                // EQUAL still needs the exact exported depth.
                fragment_msl = msl::with_incoming_fragment_depth(
                    std::move(fragment_msl), raster_info->depth_func == 3);
            } else if (injected_depth && has_depth_target && raster_info->depth_test &&
                       raster_info->depth_func == 3) {
                fragment_msl = msl::bias_paper_fragment_depth(std::move(fragment_msl));
            }
        }
        if (metal) {
            if (const char* salt = msl::cold_salt()) {  // diag: Metal compiler cache miss, last
                msl::apply_cold_salt(vertex_msl, salt);
                msl::apply_cold_salt(fragment_msl, salt);
                if (specialized_vs) msl::apply_cold_salt(*specialized_vs, salt);
            }
        }
        const SDL_GPUShaderCreateInfo vertex_info{
            metal ? vertex_msl.size()
                  : translated.vertex_spirv.size() * sizeof(uint32_t),
            metal ? reinterpret_cast<const uint8_t*>(vertex_msl.data())
                  : reinterpret_cast<const uint8_t*>(
                        translated.vertex_spirv.data()),
            metal ? msl::kEntryPoint : "main",
            metal ? SDL_GPU_SHADERFORMAT_MSL : SDL_GPU_SHADERFORMAT_SPIRV,
            SDL_GPU_SHADERSTAGE_VERTEX,
            static_cast<uint32_t>(translated.vs_sampler_slots.size()), 0, 0, 1,
            0};
        const SDL_GPUShaderCreateInfo fragment_info{
            metal ? fragment_msl.size()
                  : fs_spirv->size() * sizeof(uint32_t),
            metal ? reinterpret_cast<const uint8_t*>(fragment_msl.data())
                  : reinterpret_cast<const uint8_t*>(fs_spirv->data()),
            metal ? msl::kEntryPoint : "main",
            metal ? SDL_GPU_SHADERFORMAT_MSL : SDL_GPU_SHADERFORMAT_SPIRV,
            SDL_GPU_SHADERSTAGE_FRAGMENT,
            static_cast<uint32_t>(translated.ps_sampler_slots.size()),
            0, 0, 1, 0};
        SDL_GPUShader* vertex = nullptr;
        if (specialized_vs) {
            auto specialized_info = vertex_info;
            specialized_info.code = reinterpret_cast<const uint8_t*>(specialized_vs->data());
            specialized_info.code_size = specialized_vs->size();
            vertex = SDL_CreateGPUShader(device_, &specialized_info);
        }
        if (vertex == nullptr) vertex = SDL_CreateGPUShader(device_, &vertex_info);
        auto* fragment = SDL_CreateGPUShader(device_, &fragment_info);
        if (vertex == nullptr || fragment == nullptr) {
            SDL_ReleaseGPUShader(device_, vertex);
            SDL_ReleaseGPUShader(device_, fragment);
            fail("SDL_CreateGPUShader");
        }
        std::vector<SDL_GPUVertexBufferDescription> descriptions;
        std::vector<SDL_GPUVertexAttribute> attributes;
        descriptions.reserve(streams.size());
        attributes.reserve(streams.size());
        for (uint32_t slot = 0; slot < streams.size(); ++slot) {
            descriptions.push_back({slot, streams[slot].pitch,
                                    SDL_GPU_VERTEXINPUTRATE_VERTEX, 0});
            attributes.push_back({streams[slot].location, slot,
                                  streams[slot].format, 0});
        }
        // blend state from the Latte CB_BLEND0_CONTROL word carried in
        // the pipeline key (bit31 = enabled). Cemu semantics: when separate
        // alpha blend is off the alpha factors/op follow the color ones.
        const auto latte_factor = [](uint32_t f) {
            switch (f) {
            case 0: return SDL_GPU_BLENDFACTOR_ZERO;
            case 1: return SDL_GPU_BLENDFACTOR_ONE;
            case 2: return SDL_GPU_BLENDFACTOR_SRC_COLOR;
            case 3: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_COLOR;
            case 4: case 0xB: return SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            case 5: case 0xC: return SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            case 6: return SDL_GPU_BLENDFACTOR_DST_ALPHA;
            case 7: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_ALPHA;
            case 8: return SDL_GPU_BLENDFACTOR_DST_COLOR;
            case 9: return SDL_GPU_BLENDFACTOR_ONE_MINUS_DST_COLOR;
            case 0xA: return SDL_GPU_BLENDFACTOR_SRC_ALPHA_SATURATE;
            case 0xD: case 0x13: return SDL_GPU_BLENDFACTOR_CONSTANT_COLOR;
            case 0xE: case 0x14: return SDL_GPU_BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR;
            default: return SDL_GPU_BLENDFACTOR_ONE;
            }
        };
        const auto latte_op = [](uint32_t f) {
            switch (f) {
            case 1: return SDL_GPU_BLENDOP_SUBTRACT;
            case 2: return SDL_GPU_BLENDOP_MIN;
            case 3: return SDL_GPU_BLENDOP_MAX;
            case 4: return SDL_GPU_BLENDOP_REVERSE_SUBTRACT;
            default: return SDL_GPU_BLENDOP_ADD;
            }
        };
        const auto raster = unpack_raster_key(raster_key);
        // One blend description per colour target. mrt_blend[i-1] (pmfix3)
        // carries target i's own CB_BLENDi_CONTROL; 0 = target 0's state.
        const auto blend_for = [&](uint32_t legacy_word) {
            const bool blend_on = (legacy_word & 0x80000000u) != 0;
            const uint32_t c_src = legacy_word & 0x1F,
                           c_op = (legacy_word >> 5) & 7,
                           c_dst = (legacy_word >> 8) & 0x1F;
            const bool separate = ((legacy_word >> 29) & 1u) != 0;
            const uint32_t a_src = separate ? (legacy_word >> 16) & 0x1F : c_src,
                           a_op = separate ? (legacy_word >> 21) & 7 : c_op,
                           a_dst = separate ? (legacy_word >> 24) & 0x1F : c_dst;
            return std::tuple{latte_factor(c_src), latte_factor(c_dst),
                              latte_op(c_op),      latte_factor(a_src),
                              latte_factor(a_dst), latte_op(a_op), blend_on};
        };
        const uint32_t blend_word = std::get<2>(key);
        std::array<SDL_GPUColorTargetDescription, 8> color{};
        const uint32_t color_count = static_cast<uint32_t>(
            std::clamp<size_t>(formats.size(), 1, color.size()));
        for (uint32_t i = 0; i < color_count; ++i) {
            const auto [sc, dc, oc, sa, da, oa, on] = blend_for(
                i == 0 ? blend_word
                       : unpack_target_blend(mrt_blend[i - 1], blend_word));
            color[i] = SDL_GPUColorTargetDescription{
                sdl_format(formats.empty() ? HostFormat::rgba8 : formats[i]),
                {sc, dc, oc, sa, da, oa,
                 raster ? packed_write_mask(mrt_masks, raster->color_mask, i)
                        : uint8_t{0},
                 on,
                 raster.has_value(), 0, 0}};
        }
        SDL_GPUGraphicsPipelineCreateInfo info{};
        info.vertex_shader = vertex;
        info.fragment_shader = fragment;
        info.vertex_input_state = {descriptions.data(),
                                   static_cast<uint32_t>(descriptions.size()),
                                   attributes.data(),
                                   static_cast<uint32_t>(attributes.size())};
        // tphd-ingame NWIIU_PRIM_LINES: raster key bit 57 = line list.
        info.primitive_type = raster_key_lines(raster_key)
                                  ? SDL_GPU_PRIMITIVETYPE_LINELIST
                                  : SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        info.rasterizer_state.enable_depth_clip = true;
        info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        SDL_GPUTextureFormat depth_format = SDL_GPU_TEXTUREFORMAT_INVALID;
        if (raster) {
            // NWIIU_RASTER_FLIP_FACE=1 flips winding if the Y convention of
            // the translated shaders turns out opposite to GX2's.
            static const bool flip_face = [] {
                const char* v = std::getenv("NWIIU_RASTER_FLIP_FACE");
                return v != nullptr && v[0] == '1';
            }();
            info.rasterizer_state.cull_mode =
                raster->cull == 1 ? SDL_GPU_CULLMODE_FRONT
                : raster->cull == 2 ? SDL_GPU_CULLMODE_BACK
                                    : SDL_GPU_CULLMODE_NONE;
            info.rasterizer_state.front_face =
                raster->front_cw != flip_face
                    ? SDL_GPU_FRONTFACE_CLOCKWISE
                    : SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
            // Latte clip space z in [-w,w] is remapped in the vertex shader;
            // geometry beyond the planes is clamped, not clipped (w<=0 is
            // still removed by the x/y planes).
            info.rasterizer_state.enable_depth_clip = false;
            {   // NWIIU_DEPTH_CLIP=1 (diagnostic): clip instead of clamp
                static const bool clip = [] {
                    const char* v = std::getenv("NWIIU_DEPTH_CLIP");
                    return v != nullptr && v[0] == '1';
                }();
                if (clip) info.rasterizer_state.enable_depth_clip = true;
            }
            if (raster->has_depth) {
                depth_format = depth_format_;
                const auto face = [](const StencilFace& f) {
                    SDL_GPUStencilOpState op{};
                    op.fail_op = static_cast<SDL_GPUStencilOp>(
                        sdl_stencil_op_value(f.fail));
                    op.pass_op = static_cast<SDL_GPUStencilOp>(
                        sdl_stencil_op_value(f.pass));
                    op.depth_fail_op = static_cast<SDL_GPUStencilOp>(
                        sdl_stencil_op_value(f.zfail));
                    op.compare_op = static_cast<SDL_GPUCompareOp>(
                        sdl_compare_op_value(f.func));
                    return op;
                };
                auto& ds = info.depth_stencil_state;
                uint8_t depth_func = raster->depth_func;
                {   // NWIIU_DEPTH_RELAX=1 diagnostic: EQUAL/LEQUAL -> ALWAYS
                    static const bool relax = [] {
                        const char* v = std::getenv("NWIIU_DEPTH_RELAX");
                        return v != nullptr && v[0] == '1';
                    }();
                    if (relax && (depth_func == 2 || depth_func == 3)) depth_func = 7;
                }
                ds.compare_op = static_cast<SDL_GPUCompareOp>(
                    sdl_compare_op_value(depth_func));
                ds.front_stencil_state = face(raster->front);
                ds.back_stencil_state = face(raster->back);
                ds.compare_mask = raster->stencil_compare_mask;
                ds.write_mask = raster->stencil_write_mask;
                ds.enable_depth_test = raster->depth_test;
                ds.enable_depth_write = raster->depth_write;
                ds.enable_stencil_test = raster->stencil_test;
                if (fragdepth_bias != 0.0f) {
                    info.rasterizer_state.enable_depth_bias = true;
                    info.rasterizer_state.depth_bias_constant_factor = fragdepth_bias;
                }
            }
        }
        // wwhd4 NWIIU_POLY_OFFSET: depth bias from the key's blend words 4..6
        if (poly_offset_enabled() && depth_format != SDL_GPU_TEXTUREFORMAT_INVALID &&
            !info.rasterizer_state.enable_depth_bias) {
            if (const auto bias = unpack_depth_bias(mrt_blend, color_count)) {
                info.rasterizer_state.enable_depth_bias = true;
                info.rasterizer_state.depth_bias_constant_factor = bias->constant;
                info.rasterizer_state.depth_bias_slope_factor = bias->slope;
                info.rasterizer_state.depth_bias_clamp = bias->clamp;
            }
        }
        info.target_info = {color.data(), color_count, depth_format,
                            depth_format != SDL_GPU_TEXTUREFORMAT_INVALID, 0,
                            0, 0};
        if (gpuenc::on()) {  // csgpu NWIIU_GPU_ENC: "vs/ps" tag for the Metal pipeline
            char tag[24];
            std::snprintf(tag, sizeof tag, "%08x/%08x", std::get<0>(key), std::get<1>(key));
            gpuenc::thread_pipe_tag() = tag;
        }
        auto* pipeline = SDL_CreateGPUGraphicsPipeline(device_, &info);
        if (gpuenc::on()) gpuenc::thread_pipe_tag().clear();
        SDL_ReleaseGPUShader(device_, vertex);
        SDL_ReleaseGPUShader(device_, fragment);
        if (pipeline == nullptr) {
            fail("SDL_CreateGPUGraphicsPipeline");
        }
        SDL_GPUGraphicsPipeline* result = pipeline;
        {
            std::lock_guard lock(pipelines_mutex_);
            const auto inserted = pipelines_.emplace(pkey, pipeline);
            if (!inserted.second) {  // prewarm and the draw raced: keep the first
                result = inserted.first->second;
            }
        }
        if (result != pipeline) {
            SDL_ReleaseGPUGraphicsPipeline(device_, pipeline);
        }
        if (progress::log_live(live_compile.elapsed_ms()) &&
            !progress::t_replay_thread) {
            std::fprintf(stderr,
                         "SHADER-LIVE pipeline %08x%08x blend=%08x ms=%llu "
                         "fmt=%016llx raster=%016llx\n",
                         std::get<1>(key), std::get<0>(key), std::get<2>(key),
                         static_cast<unsigned long long>(live_compile.elapsed_ms()),
                         static_cast<unsigned long long>(format_pack),
                         static_cast<unsigned long long>(raster_key));
        }
        if (auto* cache = shcache::ShaderCache::instance(); cache != nullptr) {
            std::vector<shcache::StreamDesc> descs;
            descs.reserve(streams.size());
            for (const auto& stream : streams) {
                descs.push_back({stream.location,
                                 static_cast<uint32_t>(stream.format),
                                 stream.pitch});
            }
            // pmprep: the extended journal carries format pack + raster word,
            // so every pipeline is journalled (legacy ones as zero words).
            cache->note_pipeline_ext(
                translated,
                (static_cast<uint64_t>(std::get<1>(key)) << 32) |
                    std::get<0>(key),
                std::get<2>(key), descs, format_pack, raster_key, mrt_masks,
                mrt_blend);
        }
        return result;
    }

    // Immutable per device: prewarm/render workers use the same variant and
    // cannot alias optimized and original entries in this device's PSO map.
    const bool optimize_fragments_;
    msl::Backend backend_{msl::Backend::vulkan};
    SDL_GPUDevice* device_{};
    void* metal_device_{};
    void* metal_queue_{};
    void* (*metal_texture_fn_)(SDL_GPUTexture*){};
    SDL_GPUSampler* sampler_{};
    std::mutex pipelines_mutex_;  // prewarm workers insert concurrently
    using PipelineKey =
        std::tuple<uint32_t, uint32_t, uint32_t, uint64_t, uint64_t, uint32_t,
                   std::array<uint32_t, 7>>;
    std::map<PipelineKey, SDL_GPUGraphicsPipeline*> pipelines_;
    std::mutex sampler_mutex_;
    std::array<uint8_t, 32> bc_support_{};  // cscemu: 0 unknown, 1 yes, 2 no
    uint8_t depth_array_support_{};  // wwhd4: 0 unknown, 1 yes, 2 no
    std::map<uint64_t, SDL_GPUSampler*> samplers_;
    SDL_GPUTextureFormat depth_format_{SDL_GPU_TEXTUREFORMAT_INVALID};
};

} // namespace nwii::runtime
