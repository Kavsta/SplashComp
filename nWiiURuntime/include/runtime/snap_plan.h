#pragma once

// csrender stage 2d NWIIU_RENDER_THREAD_SNAP=2 (default off): copy only the
// bytes a queued draw's shaders read, instead of every bound range (stage 2c,
// SNAP=1: ~60 MB per frame at the Color Splash fountain, 2.5-2.7 ms of the
// guest thread).
//
// The render thread knows, once a shader pair is translated, which vertex
// inputs, texture slots and uniform-block vectors it reads. It publishes that
// as a DrawUse keyed by the (vertex, pixel, fetch) shader addresses; the guest
// thread looks the key up when it queues a draw and plans the copies from it:
//   - texture / sampler descriptors of the sampled slots only (plus word 0 of
//     the other bound pixel slots, which the cube-mask key reads),
//   - the referenced uniform-block vectors (clusters), the fetch-block prefix,
//   - per attribute buffer the stride span of the drawn index range, exactly
//     the span the vertex decode / span signature reads (gx2_draw_prep.h).
// An unknown key (first draws of a new pair) or a pair whose draw fell to the
// software path copies as stage 2c. No SDL, no GX2 runtime: State is any type
// with Gx2State's field names (tests use small structs).

#include "runtime/gx2_draw_prep.h"
#include "runtime/latte_shader.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>
#include <vector>

namespace nwii::runtime::rthread {

// One vertex input as the planner needs it.
struct UseInput {
    uint32_t buffer{};    // attribute buffer slot
    uint32_t offset{};    // byte offset in the vertex
    uint32_t bytes{};     // element bytes (drawprep::element_bytes), 0 = not read
    bool instance{};      // instance-rate input the renderer reads as stride 0
    bool operator==(const UseInput&) const = default;
};

// Referenced vec4 vectors [first, end) of one uniform block of one stage.
struct UseBlock {
    uint32_t stage{};  // 0 vertex, 1 pixel
    uint32_t block{};
    uint32_t first{}, end{};
    bool operator==(const UseBlock&) const = default;
};

struct DrawUse {
    uint64_t content{};   // the renderer's shader content key for this pair
    bool full{};          // copy as stage 2c (the pair fell to the software path)
    uint32_t vs_slots{}, ps_slots{};             // sampled texture slots (bits)
    std::array<uint32_t, 2> fetch_blocks{};      // per stage, blocks read as fbN[] (bits)
    std::vector<UseInput> inputs;
    std::vector<UseBlock> blocks;
    bool operator==(const DrawUse&) const = default;
};

// Two referenced vectors of a block closer than this (in vec4) share a range:
// one copy is cheaper than two ranges plus a lookup.
inline constexpr uint32_t kUseBlockGap = 8;

// What a translated pair reads. `instance[i]` = input i is instance-rate and
// the renderer reads it as stride 0 (NWIIU_INSTANCE_FETCH).
inline DrawUse make_draw_use(uint64_t content, std::span<const LatteVertexInput> inputs,
                             std::span<const uint8_t> instance,
                             std::span<const uint32_t> vs_slots,
                             std::span<const uint32_t> ps_slots,
                             std::span<const LatteUniformBlockRef> vertex_refs,
                             std::span<const LatteUniformBlockRef> pixel_refs,
                             std::span<const uint32_t> vertex_fetch_blocks,
                             std::span<const uint32_t> pixel_fetch_blocks) {
    DrawUse use;
    use.content = content;
    for (size_t i = 0; i < inputs.size(); ++i) {
        use.inputs.push_back({inputs[i].buffer, inputs[i].offset,
                              drawprep::element_bytes(inputs[i].data_format),
                              i < instance.size() && instance[i] != 0});
    }
    for (const uint32_t s : vs_slots)
        if (s < 32) use.vs_slots |= 1u << s;
    for (const uint32_t s : ps_slots)
        if (s < 32) use.ps_slots |= 1u << s;
    for (const uint32_t b : vertex_fetch_blocks)
        if (b < 32) use.fetch_blocks[0] |= 1u << b;
    for (const uint32_t b : pixel_fetch_blocks)
        if (b < 32) use.fetch_blocks[1] |= 1u << b;
    for (uint32_t stage = 0; stage < 2; ++stage) {
        std::vector<LatteUniformBlockRef> refs(
            stage == 0 ? vertex_refs.begin() : pixel_refs.begin(),
            stage == 0 ? vertex_refs.end() : pixel_refs.end());
        std::sort(refs.begin(), refs.end(), [](const auto& a, const auto& b) {
            return a.block != b.block ? a.block < b.block : a.vector < b.vector;
        });
        for (const auto& r : refs) {
            if (!use.blocks.empty() && use.blocks.back().stage == stage &&
                use.blocks.back().block == r.block &&
                r.vector <= use.blocks.back().end + kUseBlockGap) {
                use.blocks.back().end = std::max(use.blocks.back().end, r.vector + 1);
            } else {
                use.blocks.push_back({stage, r.block, r.vector, r.vector + 1});
            }
        }
    }
    return use;
}

static_assert(std::endian::native == std::endian::little,
              "scan_index_range reads little-endian index types as host words");

// Index range of a draw from its index bytes (`p` = count * index size bytes,
// nullptr for a non-indexed draw), exactly as drawprep::read_indices_impl
// computes it (base vertex added with 32-bit wrap).
inline drawprep::IndexRange scan_index_range(const drawprep::DrawDesc& d, const uint8_t* p) {
    drawprep::IndexRange r;
    if (d.count == 0) return r;
    if (!d.indexed) {
        const uint64_t last = uint64_t{d.offset} + d.count - 1;
        r.empty = false;
        if (last <= 0xFFFFFFFFull) {
            r.min_index = d.offset;
            r.max_index = static_cast<uint32_t>(last);
        } else {  // wrapped past 2^32: both ends of the u32 range are drawn
            r.min_index = 0;
            r.max_index = 0xFFFFFFFFu;
        }
        return r;
    }
    if (p == nullptr) return r;
    const uint32_t n = d.count;
    // raw min / max in branch-free loops (vectorised), then the base vertex
    uint32_t lo = 0xFFFFFFFFu, hi = 0;
    if (d.index_type == 0 || d.index_type == 4) {
        uint16_t l16 = 0xFFFF, h16 = 0;
        if (d.index_type == 4) {
            for (uint32_t i = 0; i < n; ++i) {
                uint16_t v;
                std::memcpy(&v, p + 2 * i, 2);
                v = static_cast<uint16_t>(v << 8 | v >> 8);  // big-endian
                l16 = std::min(l16, v);
                h16 = std::max(h16, v);
            }
        } else {
            for (uint32_t i = 0; i < n; ++i) {
                uint16_t v;
                std::memcpy(&v, p + 2 * i, 2);  // little-endian (host)
                l16 = std::min(l16, v);
                h16 = std::max(h16, v);
            }
        }
        lo = l16;
        hi = h16;
    } else {
        const bool le = d.index_type == 1;
        for (uint32_t i = 0; i < n; ++i) {
            uint32_t v;
            std::memcpy(&v, p + 4 * i, 4);
            if (!le) v = __builtin_bswap32(v);
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
    }
    r.empty = false;
    if (uint64_t{hi} + d.offset <= 0xFFFFFFFFull) {
        r.min_index = lo + d.offset;
        r.max_index = hi + d.offset;
        return r;
    }
    // some indices wrap past 2^32 with the base vertex: exact pass
    lo = 0xFFFFFFFFu;
    hi = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t raw;
        if (d.index_type == 0 || d.index_type == 4) {
            uint16_t v;
            std::memcpy(&v, p + 2 * i, 2);
            raw = d.index_type == 4 ? static_cast<uint16_t>(v << 8 | v >> 8) : v;
        } else {
            std::memcpy(&raw, p + 4 * i, 4);
            if (d.index_type != 1) raw = __builtin_bswap32(raw);
        }
        const uint32_t v = raw + d.offset;
        lo = std::min(lo, v);
        hi = std::max(hi, v);
    }
    r.min_index = lo;
    r.max_index = hi;
    return r;
}

struct PlanOptions {
    bool vertex_ranges{true};  // the renderer decodes the drawn range (NWIIU_VTX_RANGE)
    bool ub_oor{};             // NWIIU_UB_OOR_READ: vectors past a block's size are read
    bool cube_words{};         // NWIIU_CUBE: word 0 of every bound pixel texture is read
};

// Classes (RT-STATS / VERIFY order).
enum SnapKind : uint32_t { kSnapTex = 0, kSnapSampler, kSnapBlock, kSnapIndex, kSnapVertex };

// Texture / sampler descriptors the pair reads. add(kind, address, size).
template <class State, class Add>
void plan_textures(const State& s, const DrawUse& use, const PlanOptions& o, Add&& add) {
    for (uint32_t slot = 0; slot < s.pixel_texture_addresses.size() && slot < 32; ++slot) {
        const uint32_t a = s.pixel_texture_addresses[slot];
        if (a == 0) continue;
        if ((use.ps_slots >> slot) & 1u) {
            add(kSnapTex, a, 0x9C);
            if (slot < s.pixel_sampler_addresses.size() && s.pixel_sampler_addresses[slot] != 0)
                add(kSnapSampler, s.pixel_sampler_addresses[slot], 0x0C);
        } else if (o.cube_words) {
            add(kSnapTex, a, 4);  // GX2Texture dim word (cube-mask key)
        }
    }
    for (uint32_t slot = 0; slot < s.vertex_texture_addresses.size() && slot < 32; ++slot) {
        const uint32_t a = s.vertex_texture_addresses[slot];
        if (a != 0 && ((use.vs_slots >> slot) & 1u)) add(kSnapTex, a, 0x9C);
    }
}

// Referenced uniform-block bytes and fetch-block prefixes.
template <class State, class Add>
void plan_blocks(const State& s, const DrawUse& use, const PlanOptions& o, Add&& add) {
    for (const auto& u : use.blocks) {
        const auto& blocks = u.stage == 0 ? s.vertex_uniform_blocks : s.pixel_uniform_blocks;
        if (u.block >= blocks.size()) continue;
        const auto& b = blocks[u.block];
        if (!b.valid || b.address == 0) continue;
        uint64_t lo = uint64_t{u.first} * 16, hi = uint64_t{u.end} * 16;
        if (!o.ub_oor) hi = std::min<uint64_t>(hi, uint64_t{b.size / 16} * 16);  // read_uniform_vector
        if (hi <= lo) continue;
        if (uint64_t{b.address} + hi > (uint64_t{1} << 32)) continue;
        add(kSnapBlock, b.address + static_cast<uint32_t>(lo), hi - lo);
    }
    for (uint32_t stage = 0; stage < 2; ++stage) {
        const auto& blocks = stage == 0 ? s.vertex_uniform_blocks : s.pixel_uniform_blocks;
        for (uint32_t m = use.fetch_blocks[stage]; m != 0; m &= m - 1) {
            const uint32_t block = static_cast<uint32_t>(std::countr_zero(m));
            if (block >= blocks.size() || !blocks[block].valid) continue;
            const uint32_t words = std::min<uint32_t>(blocks[block].size / 4,
                                                      kLatteFetchBlockVectors * 4);
            if (words != 0) add(kSnapBlock, blocks[block].address, uint64_t{words} * 4);
        }
    }
}

// Vertex bytes: per used attribute buffer the union of its inputs' stream
// spans over the drawn index range (drawprep::stream_span), the single element
// of a stride-0 / instance-rate input, or the whole buffer when the renderer
// decodes it whole (no VTX_RANGE, empty or pathological range).
template <class State, class Add>
void plan_vertices(const State& s, const DrawUse& use, const PlanOptions& o,
                   const drawprep::IndexRange& ir, Add&& add) {
    const bool range_mode = o.vertex_ranges && !ir.empty &&
                            ir.max_index - ir.min_index < drawprep::max_range_vertices;
    constexpr size_t kBuffers = 32;
    std::array<uint64_t, kBuffers> lo, hi;
    lo.fill(~uint64_t{0});
    hi.fill(0);
    for (const auto& in : use.inputs) {
        if (in.buffer >= s.attribute_buffers.size() || in.buffer >= kBuffers) continue;
        const auto& b = s.attribute_buffers[in.buffer];
        if (!b.valid || in.bytes == 0) continue;
        const uint32_t stride = in.instance ? 0u : b.stride;
        uint64_t l, h;
        if (stride == 0) {
            l = uint64_t{b.address} + in.offset;
            h = l + in.bytes;
        } else if (!range_mode) {
            l = b.address;  // legacy / VTX_CACHE extent: the whole bound buffer
            h = uint64_t{b.address} + b.size;
        } else {
            const uint32_t avail = b.size / stride;
            const uint64_t limit = std::min<uint64_t>(uint64_t{ir.max_index} + 1, avail);
            if (limit <= ir.min_index) continue;
            l = uint64_t{b.address} + uint64_t{ir.min_index} * stride;
            h = std::max(uint64_t{b.address} + limit * stride,
                         uint64_t{b.address} + in.offset + (limit - 1) * stride + in.bytes);
        }
        lo[in.buffer] = std::min(lo[in.buffer], l);
        hi[in.buffer] = std::max(hi[in.buffer], h);
    }
    for (uint32_t i = 0; i < kBuffers && i < s.attribute_buffers.size(); ++i) {
        if (hi[i] <= lo[i] || hi[i] > (uint64_t{1} << 32)) continue;
        add(kSnapVertex, static_cast<uint32_t>(lo[i]), hi[i] - lo[i]);
    }
}

// Shader-pair uses, published by the render thread and read by ONE guest
// thread. The guest keeps a private copy of each entry it looked up and only
// takes the lock when something was published since (steady state: no lock).
class UseTable {
public:
    using Ptr = std::shared_ptr<const DrawUse>;
    struct Key {
        uint32_t vs{}, ps{}, fs{};
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        size_t operator()(const Key& k) const {
            uint64_t h = (uint64_t{k.vs} << 32 | k.ps) * 0x9E3779B97F4A7C15ull;
            h ^= (uint64_t{k.fs} + (h >> 29)) * 0xBF58476D1CE4E5B9ull;
            return static_cast<size_t>(h ^ (h >> 31));
        }
    };

    // Any thread (the render thread). A null use withdraws the key.
    void publish(Key key, Ptr use) {
        std::lock_guard lock(mutex_);
        shared_[key] = std::move(use);
        version_.fetch_add(1, std::memory_order_release);
    }
    // The one reader thread.
    Ptr find(Key key) {
        const uint64_t version = version_.load(std::memory_order_acquire);
        if (const auto it = local_.find(key); it != local_.end() && it->second.version == version)
            return it->second.use;
        Ptr use;
        {
            std::lock_guard lock(mutex_);
            if (const auto it = shared_.find(key); it != shared_.end()) use = it->second;
        }
        if (local_.size() >= kLocalCap) local_.clear();
        local_[key] = {use, version};
        ++refreshes_;
        return use;
    }
    uint64_t refreshes() const { return refreshes_; }  // reader thread
    size_t size() const {
        std::lock_guard lock(mutex_);
        return shared_.size();
    }

private:
    static constexpr size_t kLocalCap = 1u << 15;
    struct Local {
        Ptr use;
        uint64_t version{};
    };
    mutable std::mutex mutex_;
    std::unordered_map<Key, Ptr, KeyHash> shared_;
    std::atomic<uint64_t> version_{1};
    std::unordered_map<Key, Local, KeyHash> local_;  // reader thread only
    uint64_t refreshes_{};
};

} // namespace nwii::runtime::rthread
