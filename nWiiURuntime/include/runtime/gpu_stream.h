#pragma once

// pmr2a (NWIIU_GPU_BATCH=2): recorded command stream with render-pass
// coalescing. Pure logic, no GPU types: handles are opaque pointers. The
// backend (splash_gpu.h) records draws / clears / copies in order, then
// build_plan() turns them into steps: one render pass per run of draws with
// the same attachment set, colour/depth clears folded into the load op of the
// next pass that attaches the target, copies closing the open pass.

#include "runtime/gx2_raster_state.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nwii::runtime::stream {

using Handle = const void*;

// 0 = immediate, 1 = pmsubmit legacy-only batching, 2 = full stream.
inline int parse_batch_mode(const char* value) {
    if (value == nullptr || value[0] == '\0' || value[0] == '0') {
        return 0;
    }
    return value[0] == '2' ? 2 : 1;
}

// gbuf NWIIU_BATCH_PASS_ALIGN: unset, empty or '0' = off (0). "1" = on with
// the default hard cap of 2048 entries per batch; a number >= 2 = that hard
// cap, clamped to [soft, 8192] (soft = NWIIU_BATCH_FLUSH). Malformed = off.
// On: reaching the soft limit no longer flushes in the middle of a render pass;
// the batch is flushed at the next entry that would start a new pass, at frame
// end (BatchGate::at_frame_end), or at the hard cap / the 24 MB staging limit.
inline size_t parse_pass_align(const char* value, size_t soft) {
    if (value == nullptr || value[0] < '1' || value[0] > '9') return 0;
    char* end = nullptr;
    const unsigned long long n = std::strtoull(value, &end, 10);
    if (end == value || *end != '\0') return 0;
    if (n == 1) return soft > 2048 ? soft : 2048;
    if (n < soft) return soft;
    return n > 8192 ? 8192 : static_cast<size_t>(n);
}

// gbuf NWIIU_COPY_DEDUP: unset, empty or "0..." off, anything else on.
inline bool parse_copy_dedup(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}
// pm18 NWIIU_COPY_DEDUP=2: the dedupe also looks through draws that cannot
// change the depth/stencil attachment (depth write off, no stencil write).
inline bool parse_copy_dedup_ds(const char* value) {
    return value != nullptr && value[0] == '2' && value[1] == '\0';
}

// gbuf NWIIU_RT_LOADSTORE: unset, empty or '0' = off; anything else = on.
inline bool parse_loadstore(const char* value) {
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

// gbuf: the batch limits of the stream recorder (SplashGpu::maybe_full),
// checked after every recorded entry.
struct BatchCaps {
    size_t max_bytes;  // staged arena bytes (24 MB)
    size_t soft;       // NWIIU_BATCH_FLUSH entries
    size_t cap;        // NWIIU_BATCH_PASS_ALIGN hard cap, 0 = pass-align off
    size_t limit;      // NWIIU_GPU_BATCH_LIMIT entries, 0 = unset
};

// gbuf: flush control of the stream recorder. Each hook returns the flush
// label (a static string for NWIIU_PASS_TRACE / GPU-FLUSH-WHY) or nullptr =
// keep recording; the caller flushes, and its flush calls flushed().
// Pass-align off: every limit flushes at once ("bytes", "limit", "full"); the
// batch is never due. Pass-align on: bytes, limit and the hard cap ("cap")
// flush at once; the soft count only marks the batch due, and a due batch is
// flushed before the next entry that starts a new render pass ("align") or at
// frame end ("frame"), whichever comes first.
class BatchGate {
public:
    const char* after_entry(size_t bytes, size_t entries, const BatchCaps& caps) {
        if (bytes >= caps.max_bytes) return "bytes";
        if (caps.limit != 0 && entries >= caps.limit) return "limit";
        if (caps.cap != 0) {
            if (entries >= caps.cap) return "cap";
            if (entries >= caps.soft) due_ = true;
            return nullptr;
        }
        return entries >= caps.soft ? "full" : nullptr;
    }
    // Before an entry that starts a new pass (clear, depth clear, copy, or a
    // draw that does not continue the last pass).
    const char* before_new_pass() const { return due_ ? "align" : nullptr; }
    // After the swap: a due batch is not carried into the next frame, where
    // draws that continue its last pass would grow it up to the hard cap.
    const char* at_frame_end() const { return due_ ? "frame" : nullptr; }
    bool due() const { return due_; }
    void flushed() { due_ = false; }

private:
    bool due_ = false;
};

// gbuf: NWIIU_BATCH_PASS_ALIGN was measured with NWIIU_MSL_SCALAR_REGS=1; on
// Metal without the register rewrite its frame pacing got worse (b2, frames
// > 34 ms 2.2 -> 9.6 %). Startup log line only (nullptr = none); nothing else
// is coupled. `pass_align_cap` = parse_pass_align result in stream mode, else 0.
inline const char* pass_align_regs_warning(size_t pass_align_cap, bool metal,
                                           bool scalar_regs) {
    if (pass_align_cap == 0 || !metal || scalar_regs) return nullptr;
    return "GPU-STREAM warning: NWIIU_BATCH_PASS_ALIGN is on but NWIIU_MSL_SCALAR_REGS is "
           "off (measured: worse frame pacing without the register rewrite; for an A/B "
           "set both or neither)";
}

// pm18: can a draw with this raster key change its depth/stencil attachment?
// Conservative: any depth write, or stencil test with a non-zero write mask.
// (No depth target: false. Callers pass the unpacked key.)
template <class RasterInfo>
inline bool raster_writes_ds(const RasterInfo& r) {
    return r.has_depth && (r.depth_write || (r.stencil_test && r.stencil_write_mask != 0));
}

// Per-draw dynamic pass state. Default = what a fresh pass has (SDL sets the
// full-target viewport/scissor and stencil reference 0).
struct DynState {
    std::optional<ViewportDraw> viewport;
    std::optional<ScissorDraw> scissor;
    uint8_t stencil_ref{0};
    bool operator==(const DynState&) const = default;
};

enum DynChange : uint8_t { kDynViewport = 1, kDynScissor = 2, kDynStencil = 4 };

// Which dynamic states must be re-sent when the pass currently has `current`
// and the next draw wants `wanted`.
inline uint8_t dyn_changes(const DynState& current, const DynState& wanted) {
    uint8_t mask = 0;
    if (!(current.viewport == wanted.viewport)) mask |= kDynViewport;
    if (!(current.scissor == wanted.scissor)) mask |= kDynScissor;
    if (current.stencil_ref != wanted.stencil_ref) mask |= kDynStencil;
    return mask;
}

constexpr uint32_t kMaxColor = 8;

struct DrawRec {
    Handle pipeline{};
    std::array<Handle, kMaxColor> colors{};
    uint32_t color_count{};
    Handle depth{};
    DepthClear depth_clear{};  // load-op clear this draw requires
    bool ds_writes{true};      // pm18: may change the depth/stencil attachment (conservative default)
    uint32_t vs_first{}, vs_count{};  // into Stream::tex_pool
    uint32_t ps_first{}, ps_count{};  // into Stream::tex_pool / smp_pool
    DynState dyn;
    uint32_t width{}, height{};  // first attachment (default viewport), GPU pixels
    uint32_t scale{1};           // pmload NWIIU_RES_SCALE: viewport/scissor rect factor
    // backend payload (arena offsets etc.), opaque to the planner
    uint32_t vb_first{}, vb_count{};
    uint32_t index_offset{};
    uint32_t fragment_uniform{};
    uint32_t sub_first{}, sub_count{};
};

struct ClearRec {
    Handle target{};
    std::array<float, 4> color{};
};
struct DepthClearRec {
    Handle depth{};
    DepthClear clear{};
};
// Why the backend copies one texture into another (diagnostics, and the
// gbuf copy-dedupe policy keys on it).
enum class CopyWhy : uint8_t {
    unknown,
    rt_snapshot,     // sampled colour target that is also an active output
    depth_snapshot,  // sampled depth that is also the draw's depth attachment
    surface_copy,    // GX2CopySurface (colour)
    depth_copy,      // GX2ConvertDepthBufferToTextureSurface / depth CopySurface
    depth_array,     // wwhd4 NWIIU_DEPTH_ARRAY: depth slice -> layer of the sampled array
};

struct CopyRec {
    Handle source{};
    Handle destination{};
    uint32_t width{}, height{};  // region (min of both), backend use
    CopyWhy why{CopyWhy::unknown};
    uint32_t dst_layer{};  // wwhd4: destination array layer (0 = plain 2D)
};

enum class EntryKind : uint8_t { draw, clear, clear_depth, copy };
struct Entry {
    EntryKind kind{};
    uint32_t index{};
};

class Stream {
public:
    bool empty() const { return entries_.empty(); }
    size_t size() const { return entries_.size(); }

    // Texture/sampler pools. ps samplers parallel ps textures (same index).
    uint32_t push_tex(Handle texture, Handle sampler) {
        tex_pool_.push_back(texture);
        smp_pool_.push_back(sampler);
        refs_.insert(texture);
        return static_cast<uint32_t>(tex_pool_.size() - 1);
    }

    void add_draw(const DrawRec& rec) {
        for (uint32_t i = 0; i < rec.color_count; ++i) refs_.insert(rec.colors[i]);
        if (rec.depth != nullptr) refs_.insert(rec.depth);
        draws_.push_back(rec);
        entries_.push_back({EntryKind::draw,
                            static_cast<uint32_t>(draws_.size() - 1)});
    }
    void add_clear(Handle target, const std::array<float, 4>& color) {
        refs_.insert(target);
        clears_.push_back({target, color});
        entries_.push_back({EntryKind::clear,
                            static_cast<uint32_t>(clears_.size() - 1)});
    }
    void add_clear_depth(Handle depth, const DepthClear& clear) {
        refs_.insert(depth);
        dclears_.push_back({depth, clear});
        entries_.push_back({EntryKind::clear_depth,
                            static_cast<uint32_t>(dclears_.size() - 1)});
    }
    void add_copy(Handle source, Handle destination, uint32_t width = 0,
                  uint32_t height = 0, CopyWhy why = CopyWhy::unknown,
                  uint32_t dst_layer = 0) {
        refs_.insert(source);
        refs_.insert(destination);
        copies_.push_back({source, destination, width, height, why, dst_layer});
        entries_.push_back({EntryKind::copy,
                            static_cast<uint32_t>(copies_.size() - 1)});
    }

    // True when the pending stream reads, writes or clears `handle`:
    // upload/release/readback of it must flush first.
    bool references(Handle handle) const {
        return handle != nullptr && refs_.count(handle) != 0;
    }

    void clear() {
        entries_.clear();
        draws_.clear();
        clears_.clear();
        dclears_.clear();
        copies_.clear();
        tex_pool_.clear();
        smp_pool_.clear();
        refs_.clear();
    }

    // gbuf NWIIU_BATCH_PASS_ALIGN: true when a draw with these attachments
    // and samplers would continue the render pass of the last recorded entry
    // (the same test build_plan uses to keep a pass open). Anything else
    // (empty stream, last entry not a draw, other attachments, a depth
    // clear, sampling an attachment of that pass) starts a new pass.
    bool continues_last_pass(std::span<const Handle> colors, Handle depth,
                             bool depth_clear_pending,
                             std::span<const Handle> sampled) const {
        if (entries_.empty() || entries_.back().kind != EntryKind::draw ||
            depth_clear_pending) {
            return false;
        }
        const auto& last = draws_[entries_.back().index];
        if (last.color_count != colors.size() || last.depth != depth) return false;
        for (uint32_t i = 0; i < last.color_count; ++i) {
            if (last.colors[i] != colors[i]) return false;
        }
        for (const auto h : sampled) {
            if (h == nullptr) continue;
            if (h == last.depth) return false;
            for (uint32_t i = 0; i < last.color_count; ++i) {
                if (last.colors[i] == h) return false;
            }
        }
        return true;
    }

    // gbuf NWIIU_COPY_DEDUP: true when an identical copy (same source,
    // destination and region) is already pending and nothing after it writes
    // either texture (draw attachment, clear, copy destination), so a second
    // copy would write the same bytes again. External writes (upload, release)
    // flush the stream first (flush_if_used), so they never sit in between.
    // Only the last kDedupScan entries are examined: an older identical copy
    // is not found and the copy is simply recorded again (exact either way),
    // so a batch costs O(entries * kDedupScan), not O(entries^2), up to the
    // pass-align hard cap of 8192 entries.
    static constexpr size_t kDedupScan = 64;
    // pm18 `ignore_readonly_ds`: a draw whose depth/stencil attachment is
    // read-only (DrawRec::ds_writes false, no pending clear) leaves the depth
    // texture unchanged, so it does not break the repeat for a depth source.
    bool repeats_pending_copy(Handle source, Handle destination, uint32_t width,
                              uint32_t height, bool ignore_readonly_ds = false) const {
        const auto writes = [&](Handle h) { return h == source || h == destination; };
        size_t left = kDedupScan;
        for (auto it = entries_.rbegin(); it != entries_.rend() && left != 0; ++it, --left) {
            switch (it->kind) {
            case EntryKind::copy: {
                const auto& c = copies_[it->index];
                if (c.source == source && c.destination == destination &&
                    c.width == width && c.height == height) {
                    return true;
                }
                if (writes(c.destination)) return false;
                break;
            }
            case EntryKind::draw: {
                const auto& d = draws_[it->index];
                if (writes(d.depth) &&
                    !(ignore_readonly_ds && !d.ds_writes && !d.depth_clear.pending())) {
                    return false;
                }
                for (uint32_t i = 0; i < d.color_count; ++i) {
                    if (writes(d.colors[i])) return false;
                }
                break;
            }
            case EntryKind::clear:
                if (writes(clears_[it->index].target)) return false;
                break;
            case EntryKind::clear_depth:
                if (writes(dclears_[it->index].depth)) return false;
                break;
            }
        }
        return false;
    }

    const std::vector<Entry>& entries() const { return entries_; }
    const std::vector<DrawRec>& draws() const { return draws_; }
    const std::vector<ClearRec>& clears() const { return clears_; }
    const std::vector<DepthClearRec>& depth_clears() const { return dclears_; }
    const std::vector<CopyRec>& copies() const { return copies_; }
    const std::vector<Handle>& tex_pool() const { return tex_pool_; }
    const std::vector<Handle>& smp_pool() const { return smp_pool_; }

private:
    std::vector<Entry> entries_;
    std::vector<DrawRec> draws_;
    std::vector<ClearRec> clears_;
    std::vector<DepthClearRec> dclears_;
    std::vector<CopyRec> copies_;
    std::vector<Handle> tex_pool_;
    std::vector<Handle> smp_pool_;
    std::unordered_set<Handle> refs_;
};

enum class StepKind : uint8_t {
    begin_pass,   // draw = first draw's index; clear masks below
    draw,         // draw = index
    end_pass,
    clear_pass,   // standalone colour clear: target + color
    clear_depth_pass,  // standalone depth clear
    copy,         // source/destination
};

struct Step {
    StepKind kind{};
    uint32_t draw{};  // draws() index for begin_pass/draw
    uint32_t color_clear_mask{};  // bit i: colour i loads with CLEAR
    // gbuf NWIIU_RT_LOADSTORE (apply_store_policy): bit i = colour i stores
    // DONT_CARE (its content is provably dead after the pass); depth/stencil
    // aspects likewise. All zero = STORE everything (the default).
    uint32_t color_dont_store_mask{};
    bool depth_dont_store{};
    bool stencil_dont_store{};
    std::array<std::array<float, 4>, kMaxColor> clear_colors{};
    DepthClear depth_clear{};  // begin_pass / clear_depth_pass
    Handle target{};  // clear_pass / clear_depth_pass target; copy source
    Handle other{};   // copy destination
    uint32_t copy_w{}, copy_h{};
    CopyWhy copy_why{CopyWhy::unknown};
    uint32_t copy_dst_layer{};  // wwhd4: destination array layer
    std::array<float, 4> color{};  // clear_pass
};

struct PlanStats {
    uint32_t passes{};          // render passes opened for draws
    uint32_t folded_clears{};   // clears merged into a pass load op
    uint32_t standalone_clears{};
    uint32_t copies{};
    uint32_t draws{};
};

namespace detail {
inline bool same_attachments(const DrawRec& a, const DrawRec& b) {
    if (a.color_count != b.color_count || a.depth != b.depth) return false;
    for (uint32_t i = 0; i < a.color_count; ++i) {
        if (a.colors[i] != b.colors[i]) return false;
    }
    return true;
}
inline bool attached(const DrawRec& pass, Handle handle) {
    if (handle == nullptr) return false;
    if (pass.depth == handle) return true;
    for (uint32_t i = 0; i < pass.color_count; ++i) {
        if (pass.colors[i] == handle) return true;
    }
    return false;
}
}  // namespace detail

inline std::vector<Step> build_plan(const Stream& s, PlanStats* stats = nullptr) {
    std::vector<Step> steps;
    PlanStats st;
    struct PendingColor {
        Handle target;
        std::array<float, 4> color;
    };
    struct PendingDepth {
        Handle depth;
        DepthClear clear;
    };
    std::vector<PendingColor> pcolor;
    std::vector<PendingDepth> pdepth;
    bool open = false;
    const DrawRec* pass = nullptr;

    auto end_pass = [&] {
        if (open) {
            steps.push_back({StepKind::end_pass});
            open = false;
            pass = nullptr;
        }
    };
    auto emit_color = [&](size_t i) {
        Step step{StepKind::clear_pass};
        step.target = pcolor[i].target;
        step.color = pcolor[i].color;
        steps.push_back(step);
        ++st.standalone_clears;
        pcolor.erase(pcolor.begin() + static_cast<std::ptrdiff_t>(i));
    };
    auto emit_depth = [&](size_t i) {
        Step step{StepKind::clear_depth_pass};
        step.target = pdepth[i].depth;
        step.depth_clear = pdepth[i].clear;
        steps.push_back(step);
        ++st.standalone_clears;
        pdepth.erase(pdepth.begin() + static_cast<std::ptrdiff_t>(i));
    };
    // Emit standalone any pending clear on `handle` (the resource is about
    // to be read or copied, so the clear cannot ride on a later pass).
    auto settle = [&](Handle handle) {
        for (size_t i = 0; i < pcolor.size();) {
            if (pcolor[i].target == handle) {
                end_pass();
                emit_color(i);
            } else {
                ++i;
            }
        }
        for (size_t i = 0; i < pdepth.size();) {
            if (pdepth[i].depth == handle) {
                end_pass();
                emit_depth(i);
            } else {
                ++i;
            }
        }
    };

    for (const auto& entry : s.entries()) {
        switch (entry.kind) {
        case EntryKind::clear: {
            const auto& c = s.clears()[entry.index];
            if (pass != nullptr && detail::attached(*pass, c.target)) {
                end_pass();
            }
            bool replaced = false;
            for (auto& p : pcolor) {
                if (p.target == c.target) {
                    p.color = c.color;
                    replaced = true;
                }
            }
            if (!replaced) pcolor.push_back({c.target, c.color});
            break;
        }
        case EntryKind::clear_depth: {
            const auto& c = s.depth_clears()[entry.index];
            if (pass != nullptr && detail::attached(*pass, c.depth)) {
                end_pass();
            }
            bool merged = false;
            for (auto& p : pdepth) {
                if (p.depth == c.depth) {
                    p.clear = merge_depth_clear(p.clear, c.clear);
                    merged = true;
                }
            }
            if (!merged) pdepth.push_back({c.depth, c.clear});
            break;
        }
        case EntryKind::copy: {
            const auto& c = s.copies()[entry.index];
            end_pass();
            settle(c.source);
            settle(c.destination);
            Step step{StepKind::copy};
            step.target = c.source;
            step.other = c.destination;
            step.copy_w = c.width;
            step.copy_h = c.height;
            step.copy_why = c.why;
            step.copy_dst_layer = c.dst_layer;
            steps.push_back(step);
            ++st.copies;
            break;
        }
        case EntryKind::draw: {
            const auto& d = s.draws()[entry.index];
            // A pending clear on anything this draw samples cannot be folded.
            const auto& tex = s.tex_pool();
            for (uint32_t i = 0; i < d.vs_count; ++i) settle(tex[d.vs_first + i]);
            for (uint32_t i = 0; i < d.ps_count; ++i) settle(tex[d.ps_first + i]);
            bool sampled_attached = false;
            if (pass != nullptr) {
                for (uint32_t i = 0; i < d.vs_count && !sampled_attached; ++i)
                    sampled_attached = detail::attached(*pass, tex[d.vs_first + i]);
                for (uint32_t i = 0; i < d.ps_count && !sampled_attached; ++i)
                    sampled_attached = detail::attached(*pass, tex[d.ps_first + i]);
            }
            if (pass != nullptr &&
                (!detail::same_attachments(*pass, d) ||
                 d.depth_clear.pending() || sampled_attached)) {
                end_pass();
            }
            if (!open) {
                Step begin{StepKind::begin_pass};
                begin.draw = entry.index;
                for (uint32_t i = 0; i < d.color_count; ++i) {
                    for (size_t j = 0; j < pcolor.size(); ++j) {
                        if (pcolor[j].target == d.colors[i]) {
                            begin.color_clear_mask |= 1u << i;
                            begin.clear_colors[i] = pcolor[j].color;
                            pcolor.erase(pcolor.begin() +
                                         static_cast<std::ptrdiff_t>(j));
                            ++st.folded_clears;
                            break;
                        }
                    }
                }
                DepthClear clear = d.depth_clear;
                if (d.depth != nullptr) {
                    for (size_t j = 0; j < pdepth.size(); ++j) {
                        if (pdepth[j].depth == d.depth) {
                            clear = merge_depth_clear(pdepth[j].clear, clear);
                            pdepth.erase(pdepth.begin() +
                                         static_cast<std::ptrdiff_t>(j));
                            ++st.folded_clears;
                            break;
                        }
                    }
                }
                begin.depth_clear = clear;
                steps.push_back(begin);
                open = true;
                pass = &d;
                ++st.passes;
            }
            Step draw{StepKind::draw};
            draw.draw = entry.index;
            steps.push_back(draw);
            ++st.draws;
            break;
        }
        }
    }
    end_pass();
    while (!pcolor.empty()) emit_color(0);
    while (!pdepth.empty()) emit_depth(0);
    if (stats != nullptr) *stats = st;
    return steps;
}

// gbuf NWIIU_RT_LOADSTORE=1: exact store actions inside one batch.
//
// A pass stores each attachment so that later work can read it. That content
// is dead when, later in the SAME plan (one command buffer), the attachment is
// fully replaced before anything reads it: the next step that touches the
// handle is a clear (a later pass's load-op CLEAR or a standalone clear pass),
// not a sampler, a copy (source or destination: a copy region may be partial)
// or a later pass that LOADs it. Depth and stencil are separate aspects (a
// depth-only clear does not replace stencil). The batch end is an unknown
// future, so everything still live there stores. Work outside the stream
// (uploads, downloads, MetalFX, present) is ordered after the whole batch by
// flush_if_used / flush, so it can only see the content after the clear.
// One backward walk: O(steps + sampler bindings).
struct StoreStats {
    uint32_t color{}, depth{}, stencil{};  // DONT_CARE stores set
};

inline StoreStats apply_store_policy(const Stream& s, std::vector<Step>& plan) {
    enum : uint8_t { kColor = 1, kDepth = 2, kStencil = 4 };
    StoreStats out;
    // bits set = that aspect's current content is dead (replaced before read)
    std::unordered_map<Handle, uint8_t> dead;
    const auto live = [&](Handle h) {
        if (h == nullptr) return;
        const auto it = dead.find(h);
        if (it != dead.end()) dead.erase(it);
    };
    const auto set = [&](Handle h, uint8_t bits, bool is_dead) {
        if (h == nullptr) return;
        if (is_dead) {
            dead[h] |= bits;
        } else if (const auto it = dead.find(h); it != dead.end()) {
            it->second &= static_cast<uint8_t>(~bits);
        }
    };
    const auto is_dead = [&](Handle h, uint8_t bit) {
        const auto it = dead.find(h);
        return it != dead.end() && (it->second & bit) != 0;
    };
    const auto& draws = s.draws();
    const auto& tex = s.tex_pool();
    for (size_t k = plan.size(); k-- > 0;) {
        auto& step = plan[k];
        switch (step.kind) {
        case StepKind::end_pass:
            break;
        case StepKind::draw: {
            const auto& d = draws[step.draw];
            for (uint32_t i = 0; i < d.vs_count; ++i) live(tex[d.vs_first + i]);
            for (uint32_t i = 0; i < d.ps_count; ++i) live(tex[d.ps_first + i]);
            break;
        }
        case StepKind::begin_pass: {
            // `dead` now describes the content after this pass's draws, i.e.
            // after its end_pass (draw steps inside only touched samplers,
            // which are never this pass's attachments).
            const auto& rec = draws[step.draw];
            for (uint32_t i = 0; i < rec.color_count; ++i) {
                if (is_dead(rec.colors[i], kColor)) {
                    step.color_dont_store_mask |= 1u << i;
                    ++out.color;
                }
            }
            if (rec.depth != nullptr) {
                step.depth_dont_store = is_dead(rec.depth, kDepth);
                step.stencil_dont_store = is_dead(rec.depth, kStencil);
                out.depth += step.depth_dont_store;
                out.stencil += step.stencil_dont_store;
            }
            // before the pass: a load-op CLEAR replaces, a LOAD reads
            for (uint32_t i = 0; i < rec.color_count; ++i) {
                set(rec.colors[i], kColor, ((step.color_clear_mask >> i) & 1u) != 0);
            }
            if (rec.depth != nullptr) {
                set(rec.depth, kDepth, step.depth_clear.depth);
                set(rec.depth, kStencil, step.depth_clear.stencil);
            }
            break;
        }
        case StepKind::copy:
            live(step.target);
            live(step.other);
            break;
        case StepKind::clear_pass:
            set(step.target, kColor, true);
            break;
        case StepKind::clear_depth_pass:
            if (step.depth_clear.depth) set(step.target, kDepth, true);
            if (step.depth_clear.stencil) set(step.target, kStencil, true);
            break;
        }
    }
    return out;
}

// Bind skipping within one pass: a fresh pass has nothing bound.
struct BindState {
    Handle pipeline{};
    bool have_vs{}, have_ps{};
    std::vector<std::pair<Handle, Handle>> vs, ps;
    DynState dyn;
};

struct BindDecision {
    bool pipeline{};
    bool vs_samplers{};
    bool ps_samplers{};
    uint8_t dyn{};
};

// Decides what to (re)send for `rec` given what the open pass already has,
// and updates `state` to match. Call with a default BindState after
// begin_pass.
inline BindDecision decide_binds(BindState& state, const Stream& s,
                                 const DrawRec& rec) {
    BindDecision out;
    if (state.pipeline != rec.pipeline) {
        out.pipeline = true;
        state.pipeline = rec.pipeline;
    }
    auto gather = [&](uint32_t first, uint32_t count) {
        std::vector<std::pair<Handle, Handle>> v;
        for (uint32_t i = 0; i < count; ++i)
            v.emplace_back(s.tex_pool()[first + i], s.smp_pool()[first + i]);
        return v;
    };
    if (rec.vs_count != 0) {
        auto v = gather(rec.vs_first, rec.vs_count);
        if (!state.have_vs || v != state.vs) {
            out.vs_samplers = true;
            state.vs = std::move(v);
            state.have_vs = true;
        }
    }
    if (rec.ps_count != 0) {
        auto v = gather(rec.ps_first, rec.ps_count);
        if (!state.have_ps || v != state.ps) {
            out.ps_samplers = true;
            state.ps = std::move(v);
            state.have_ps = true;
        }
    }
    out.dyn = dyn_changes(state.dyn, rec.dyn);
    state.dyn = rec.dyn;
    return out;
}

}  // namespace nwii::runtime::stream
