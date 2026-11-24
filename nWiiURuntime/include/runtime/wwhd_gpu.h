#pragma once

#include "runtime/compile_progress.h"
#include "runtime/gpu_submit.h"
#include "runtime/latte_shader.h"
#include "runtime/shader_cache.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <span>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace nwii::runtime {

class WwhdGpu {
public:
    struct Texture {
        SDL_GPUTexture* handle{};
        uint32_t width{};
        uint32_t height{};
    };

    struct VertexStream {
        uint32_t location{};
        SDL_GPUVertexElementFormat format{};
        uint32_t pitch{};
        std::vector<uint8_t> data;
    };

    struct RectVertex {
        std::array<uint32_t, 4> position{};
        std::array<uint32_t, 4> varying{};
    };

    using RectQuad = std::array<RectVertex, 4>;

    WwhdGpu() {
        device_ = SDL_CreateGPUDevice(SDL_GPU_SHADERFORMAT_SPIRV, true,
                                      "vulkan");
        if (device_ == nullptr) {
            fail("SDL_CreateGPUDevice");
        }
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
            graphics_pipeline(key, translated, streams);
            return true;
        } catch (const std::exception& error) {
            std::fprintf(stderr, "SHADER-PREWARM pipeline failed: %s\n",
                         error.what());
            return false;
        }
    }

    void wait_idle() {
        flush();
        if (!SDL_WaitForGPUIdle(device_)) {
            fail("SDL_WaitForGPUIdle");
        }
    }

    ~WwhdGpu() {
        try {
            flush();
        } catch (...) {
        }
        SDL_WaitForGPUIdle(device_);
        if (batch_transfer_ != nullptr) {
            SDL_ReleaseGPUTransferBuffer(device_, batch_transfer_);
        }
        if (batch_buffer_ != nullptr) {
            SDL_ReleaseGPUBuffer(device_, batch_buffer_);
        }
        for (const auto& [key, pipeline] : pipelines_) {
            static_cast<void>(key);
            SDL_ReleaseGPUGraphicsPipeline(device_, pipeline);
        }
        SDL_ReleaseGPUSampler(device_, sampler_);
        SDL_DestroyGPUDevice(device_);
    }

    WwhdGpu(const WwhdGpu&) = delete;
    WwhdGpu& operator=(const WwhdGpu&) = delete;

    Texture create_target(uint32_t width, uint32_t height,
                          std::span<const uint8_t> pixels = {}) {
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET |
                     SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = width;
        info.height = height;
        info.layer_count_or_depth = 1;
        info.num_levels = 1;
        info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto* texture = SDL_CreateGPUTexture(device_, &info);
        if (texture == nullptr) {
            fail("SDL_CreateGPUTexture target");
        }
        Texture result{texture, width, height};
        if (!pixels.empty()) {
            upload(result, pixels);
        }
        return result;
    }

    Texture create_texture(uint32_t width, uint32_t height,
                           std::span<const uint8_t> pixels) {
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        info.width = width;
        info.height = height;
        info.layer_count_or_depth = 1;
        info.num_levels = 1;
        info.sample_count = SDL_GPU_SAMPLECOUNT_1;
        auto* texture = SDL_CreateGPUTexture(device_, &info);
        if (texture == nullptr) {
            fail("SDL_CreateGPUTexture sampled");
        }
        Texture result{texture, width, height};
        if (!pixels.empty()) {
            upload(result, pixels);
        }
        return result;
    }

    // GPU-to-GPU copy (same format, top-left region common to both). Used
    // to sample a render target that is also the draw's output without a
    // CPU round trip; the queue orders it before the following draw.
    void copy(Texture source, Texture destination) {
        flush_if_used(source.handle);
        flush_if_used(destination.handle);
        auto* command = command_buffer();
        auto* pass = SDL_BeginGPUCopyPass(command);
        const SDL_GPUTextureLocation from{source.handle, 0, 0, 0, 0, 0};
        const SDL_GPUTextureLocation to{destination.handle, 0, 0, 0, 0, 0};
        SDL_CopyGPUTextureToTexture(
            pass, &from, &to, std::min(source.width, destination.width),
            std::min(source.height, destination.height), 1, false);
        SDL_EndGPUCopyPass(pass);
        submit(command);
    }

    void upload(Texture texture, std::span<const uint8_t> pixels) {
        flush_if_used(texture.handle);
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
            transfer, 0, texture.width, texture.height};
        const SDL_GPUTextureRegion destination{
            texture.handle, 0, 0, 0, 0, 0, texture.width, texture.height, 1};
        SDL_UploadToGPUTexture(copy, &source, &destination, false);
        SDL_EndGPUCopyPass(copy);
        submit(command);
        // no wait_idle(): SDL_GPU defers the release of an in-flight
        // transfer buffer until the copy has finished, and the queue orders
        // the copy before later draws. (A device-wide wait per upload was
        // ~10% of the title frame.)
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
    }

    void release(Texture texture) {
        flush_if_used(texture.handle);
        if (texture.handle != nullptr) {
            SDL_ReleaseGPUTexture(device_, texture.handle);
        }
    }

    void clear(Texture target, const std::array<float, 4>& color) {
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
              std::span<const Texture> sampled) {
        const auto t0 = timing_now();
        if (!gpu_batch_enabled()) {
            draw_immediate(key, translated, target, streams, indices,
                           vertex_uniforms, fragment_uniforms, vertex_sampled,
                           sampled);
            timing_note(t0, false);
            return;
        }
        auto* pipeline = graphics_pipeline(key, translated, streams);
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
        std::span<const Texture> sampled) {
        const auto t0 = timing_now();
        if (!gpu_batch_enabled()) {
            draw_rects_immediate(key, translated, target, streams, rects,
                                 base_vertex_uniforms, fragment_uniforms,
                                 vertex_sampled, sampled);
            timing_note(t0, false);
            return;
        }
        if (base_vertex_uniforms.size() < 8 * 4) {
            throw std::runtime_error("short GX2 rect vertex uniform table");
        }
        auto* pipeline = graphics_pipeline(key, translated, streams);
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
    void flush() {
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
                vb.push_back({batch_buffer_, vb_pool_[rec.vb_first + i]});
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
        arena_.reset();
        timing_note(t0, true);
    }

    void flush_if_used(SDL_GPUTexture* handle) {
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
              std::span<const Texture> sampled) {
        auto* pipeline = graphics_pipeline(key, translated, streams);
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
                copy, SDL_GPU_BUFFERUSAGE_VERTEX, stream.data);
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
        const SDL_GPUColorTargetInfo color{
            target.handle, 0, 0, {}, SDL_GPU_LOADOP_LOAD,
            SDL_GPU_STOREOP_STORE, nullptr, 0, 0, false, false, 0, 0};
        auto* pass = SDL_BeginGPURenderPass(command, &color, 1, nullptr);
        SDL_BindGPUGraphicsPipeline(pass, pipeline);
        SDL_BindGPUVertexBuffers(pass, 0, vertex_bindings.data(),
                                 vertex_bindings.size());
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
        for (const auto texture : sampled) {
            sampler_bindings.push_back({texture.handle, sampler_});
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
        std::span<const Texture> sampled) {
        if (base_vertex_uniforms.size() < 8 * 4) {
            throw std::runtime_error("short GX2 rect vertex uniform table");
        }
        auto* pipeline = graphics_pipeline(key, translated, streams);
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
                copy, SDL_GPU_BUFFERUSAGE_VERTEX, stream.data);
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
        const SDL_GPUColorTargetInfo color{
            target.handle, 0, 0, {}, SDL_GPU_LOADOP_LOAD,
            SDL_GPU_STOREOP_STORE, nullptr, 0, 0, false, false, 0, 0};
        auto* pass = SDL_BeginGPURenderPass(command, &color, 1, nullptr);
        SDL_BindGPUGraphicsPipeline(pass, pipeline);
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
        for (const auto texture : sampled) {
            sampler_bindings.push_back({texture.handle, sampler_});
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

    std::vector<uint8_t> download(Texture texture) {
        flush();
        const size_t size = static_cast<size_t>(texture.width) *
                            texture.height * 4;
        auto* transfer = transfer_buffer(SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD,
                                         size);
        auto* command = command_buffer();
        auto* copy = SDL_BeginGPUCopyPass(command);
        const SDL_GPUTextureRegion source{texture.handle, 0, 0, 0, 0, 0,
                                          texture.width, texture.height, 1};
        const SDL_GPUTextureTransferInfo destination{
            transfer, 0, texture.width, texture.height};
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
        std::vector<uint8_t> pixels(size);
        std::memcpy(pixels.data(), mapped, size);
        SDL_UnmapGPUTransferBuffer(device_, transfer);
        SDL_ReleaseGPUTransferBuffer(device_, transfer);
        return pixels;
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
            vb_pool_.push_back(stage(stream.data));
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

    void maybe_full() {
        if (batch_full(arena_.used(), recs_.size())) {
            flush();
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
    std::vector<Sub> subs_;
    std::vector<uint32_t> vb_pool_;
    std::vector<SDL_GPUTexture*> tex_pool_;
    std::vector<UniformSlot> uniforms_;
    std::vector<uint32_t> uniform_words_;
    std::vector<uint8_t> stage_;
    StageArena arena_;
    SDL_GPUTransferBuffer* batch_transfer_{};
    SDL_GPUBuffer* batch_buffer_{};
    size_t batch_capacity_{};
    double timing_record_ms_{}, timing_flush_ms_{}, timing_last_record_{},
        timing_last_flush_{};
    uint64_t timing_calls_{}, timing_draws_{};
    [[noreturn]] static void fail(const char* operation) {
        throw std::runtime_error(std::string{operation} + ": " +
                                 SDL_GetError());
    }

    SDL_GPUCommandBuffer* command_buffer() {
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

    SDL_GPUGraphicsPipeline* graphics_pipeline(
        const std::tuple<uint32_t, uint32_t, uint32_t>& key,
        const LatteTranslation& translated,
        std::span<const VertexStream> streams) {
        {
            std::lock_guard lock(pipelines_mutex_);
            if (const auto found = pipelines_.find(key);
                found != pipelines_.end()) {
                return found->second;
            }
        }
        // Miss: a live compile when this is the render thread (progress card /
        // stall counters); prewarm threads are excluded by t_replay_thread.
        progress::LiveScope live_compile;
        const SDL_GPUShaderCreateInfo vertex_info{
            translated.vertex_spirv.size() * sizeof(uint32_t),
            reinterpret_cast<const uint8_t*>(translated.vertex_spirv.data()),
            "main", SDL_GPU_SHADERFORMAT_SPIRV, SDL_GPU_SHADERSTAGE_VERTEX,
            static_cast<uint32_t>(translated.vs_sampler_slots.size()), 0, 0, 1,
            0};
        const SDL_GPUShaderCreateInfo fragment_info{
            translated.fragment_spirv.size() * sizeof(uint32_t),
            reinterpret_cast<const uint8_t*>(translated.fragment_spirv.data()),
            "main", SDL_GPU_SHADERFORMAT_SPIRV, SDL_GPU_SHADERSTAGE_FRAGMENT,
            static_cast<uint32_t>(translated.ps_sampler_slots.size()),
            0, 0, 1, 0};
        auto* vertex = SDL_CreateGPUShader(device_, &vertex_info);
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
        const uint32_t blend_word = std::get<2>(key);
        const bool blend_on = (blend_word & 0x80000000u) != 0;
        const uint32_t c_src = blend_word & 0x1F, c_op = (blend_word >> 5) & 7,
                       c_dst = (blend_word >> 8) & 0x1F;
        const bool separate = ((blend_word >> 29) & 1u) != 0;
        const uint32_t a_src = separate ? (blend_word >> 16) & 0x1F : c_src,
                       a_op = separate ? (blend_word >> 21) & 7 : c_op,
                       a_dst = separate ? (blend_word >> 24) & 0x1F : c_dst;
        const SDL_GPUColorTargetDescription color{
            SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
            {latte_factor(c_src), latte_factor(c_dst), latte_op(c_op),
             latte_factor(a_src), latte_factor(a_dst), latte_op(a_op),
             0, blend_on, false, 0, 0}};
        SDL_GPUGraphicsPipelineCreateInfo info{};
        info.vertex_shader = vertex;
        info.fragment_shader = fragment;
        info.vertex_input_state = {descriptions.data(),
                                   static_cast<uint32_t>(descriptions.size()),
                                   attributes.data(),
                                   static_cast<uint32_t>(attributes.size())};
        info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        info.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
        info.rasterizer_state.enable_depth_clip = true;
        info.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
        info.target_info = {&color, 1, SDL_GPU_TEXTUREFORMAT_INVALID,
                            false, 0, 0, 0};
        auto* pipeline = SDL_CreateGPUGraphicsPipeline(device_, &info);
        SDL_ReleaseGPUShader(device_, vertex);
        SDL_ReleaseGPUShader(device_, fragment);
        if (pipeline == nullptr) {
            fail("SDL_CreateGPUGraphicsPipeline");
        }
        SDL_GPUGraphicsPipeline* result = pipeline;
        {
            std::lock_guard lock(pipelines_mutex_);
            const auto inserted = pipelines_.emplace(key, pipeline);
            if (!inserted.second) {  // prewarm and the draw raced: keep the first
                result = inserted.first->second;
            }
        }
        if (result != pipeline) {
            SDL_ReleaseGPUGraphicsPipeline(device_, pipeline);
        }
        if (live_compile.elapsed_ms() > progress::kStallMs &&
            !progress::t_replay_thread) {
            std::fprintf(stderr, "SHADER-LIVE pipeline %08x%08x blend=%08x ms=%llu\n",
                         std::get<1>(key), std::get<0>(key), std::get<2>(key),
                         static_cast<unsigned long long>(live_compile.elapsed_ms()));
        }
        if (auto* cache = shcache::ShaderCache::instance(); cache != nullptr) {
            std::vector<shcache::StreamDesc> descs;
            descs.reserve(streams.size());
            for (const auto& stream : streams) {
                descs.push_back({stream.location,
                                 static_cast<uint32_t>(stream.format),
                                 stream.pitch});
            }
            cache->note_pipeline(
                translated,
                (static_cast<uint64_t>(std::get<1>(key)) << 32) | std::get<0>(key),
                std::get<2>(key), descs);
        }
        return result;
    }

    SDL_GPUDevice* device_{};
    SDL_GPUSampler* sampler_{};
    std::mutex pipelines_mutex_;  // prewarm workers insert concurrently
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>,
             SDL_GPUGraphicsPipeline*>
        pipelines_;
};

} // namespace nwii::runtime
