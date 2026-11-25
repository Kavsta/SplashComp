#pragma once

// pmr2a (NWIIU_GPU_BATCH=2): recorded command stream with render-pass
// coalescing. Pure logic, no GPU types: handles are opaque pointers. The
// backend (wwhd_gpu.h) records draws / clears / copies in order, then
// build_plan() turns them into steps: one render pass per run of draws with
// the same attachment set, colour/depth clears folded into the load op of the
// next pass that attaches the target, copies closing the open pass.

#include "runtime/gx2_raster_state.h"

#include <array>
#include <cstdint>
#include <optional>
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
struct CopyRec {
    Handle source{};
    Handle destination{};
    uint32_t width{}, height{};  // region (min of both), backend use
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
                  uint32_t height = 0) {
        refs_.insert(source);
        refs_.insert(destination);
        copies_.push_back({source, destination, width, height});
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
    std::array<std::array<float, 4>, kMaxColor> clear_colors{};
    DepthClear depth_clear{};  // begin_pass / clear_depth_pass
    Handle target{};  // clear_pass / clear_depth_pass target; copy source
    Handle other{};   // copy destination
    uint32_t copy_w{}, copy_h{};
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
