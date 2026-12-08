#include "runtime/gpu_stream.h"
#include "test_support.h"

namespace {
using namespace nwii::runtime;
using namespace nwii::runtime::stream;

Handle H(uintptr_t n) { return reinterpret_cast<Handle>(n); }

DrawRec draw_to(Stream& s, Handle color, Handle depth = nullptr,
                std::vector<Handle> sampled = {}, Handle pipeline = H(900)) {
    DrawRec d;
    d.pipeline = pipeline;
    d.colors[0] = color;
    d.color_count = 1;
    d.depth = depth;
    d.ps_first = static_cast<uint32_t>(s.tex_pool().size());
    d.ps_count = static_cast<uint32_t>(sampled.size());
    for (auto h : sampled) s.push_tex(h, H(800));
    d.width = 1280;
    d.height = 720;
    s.add_draw(d);
    return d;
}

size_t count(const std::vector<Step>& plan, StepKind k) {
    size_t n = 0;
    for (const auto& st : plan) n += st.kind == k;
    return n;
}

void test_mode_parse() {
    test::require(parse_batch_mode(nullptr) == 0, "unset = 0");
    test::require(parse_batch_mode("") == 0, "empty = 0");
    test::require(parse_batch_mode("0") == 0, "0");
    test::require(parse_batch_mode("1") == 1, "1");
    test::require(parse_batch_mode("2") == 2, "2");
    test::require(parse_batch_mode("yes") == 1, "other nonzero = legacy");
}

void test_pass_runs() {
    Stream s;
    draw_to(s, H(1));
    draw_to(s, H(1));
    draw_to(s, H(1));
    draw_to(s, H(2));
    draw_to(s, H(1));
    PlanStats st;
    const auto plan = build_plan(s, &st);
    test::require(st.passes == 3 && st.draws == 5, "A A A B A = 3 passes");
    test::require(count(plan, StepKind::begin_pass) == 3 &&
                      count(plan, StepKind::end_pass) == 3,
                  "balanced begin/end");
    test::require(plan.front().kind == StepKind::begin_pass &&
                      plan.back().kind == StepKind::end_pass,
                  "plan framed by pass");
}

void test_depth_and_mrt_key() {
    Stream s;
    draw_to(s, H(1), H(10));
    draw_to(s, H(1), H(10));
    draw_to(s, H(1), H(11));  // other depth
    draw_to(s, H(1));         // no depth
    PlanStats st;
    build_plan(s, &st);
    test::require(st.passes == 3, "depth handle is part of the key");
    Stream m;
    DrawRec d;
    d.pipeline = H(1);
    d.colors[0] = H(1);
    d.colors[1] = H(2);
    d.color_count = 2;
    m.add_draw(d);
    m.add_draw(d);
    d.color_count = 1;
    m.add_draw(d);
    build_plan(m, &st);
    test::require(st.passes == 2, "MRT set is part of the key");
}

void test_draw_depth_clear_breaks_pass() {
    Stream s;
    draw_to(s, H(1), H(10));
    DrawRec d;
    d.pipeline = H(900);
    d.colors[0] = H(1);
    d.color_count = 1;
    d.depth = H(10);
    d.depth_clear = fresh_depth_clear();
    s.add_draw(d);
    d.depth_clear = {};
    s.add_draw(d);
    PlanStats st;
    const auto plan = build_plan(s, &st);
    test::require(st.passes == 2, "draw with a depth clear opens a new pass");
    size_t cleared = 0;
    for (const auto& step : plan)
        if (step.kind == StepKind::begin_pass && step.depth_clear.pending())
            ++cleared;
    test::require(cleared == 1, "only the second pass clears depth");
}

void test_clear_folds_into_next_pass() {
    Stream s;
    s.add_clear(H(1), {0.1f, 0.2f, 0.3f, 1.0f});
    draw_to(s, H(1));
    draw_to(s, H(1));
    PlanStats st;
    const auto plan = build_plan(s, &st);
    test::require(st.folded_clears == 1 && st.standalone_clears == 0,
                  "clear folded");
    test::require(plan[0].kind == StepKind::begin_pass &&
                      plan[0].color_clear_mask == 1u &&
                      plan[0].clear_colors[0][2] == 0.3f,
                  "load-op clear carries the colour");
    test::require(st.passes == 1, "clear + 2 draws = one pass");
}

void test_clear_unused_goes_standalone_at_end() {
    Stream s;
    s.add_clear(H(5), {1, 0, 0, 1});
    draw_to(s, H(1));
    PlanStats st;
    const auto plan = build_plan(s, &st);
    test::require(st.folded_clears == 0 && st.standalone_clears == 1,
                  "untouched clear stays standalone");
    test::require(plan.back().kind == StepKind::clear_pass &&
                      plan.back().target == H(5),
                  "standalone clear after the pass");
}

void test_clear_between_draws_of_same_target() {
    Stream s;
    draw_to(s, H(1));
    s.add_clear(H(1), {0, 0, 0, 0});
    draw_to(s, H(1));
    PlanStats st;
    const auto plan = build_plan(s, &st);
    test::require(st.passes == 2, "clear mid-run splits the pass");
    test::require(st.folded_clears == 1, "second pass loads with CLEAR");
    test::require(plan[0].color_clear_mask == 0, "first pass loads");
    test::require(plan[3].kind == StepKind::begin_pass &&
                      plan[3].color_clear_mask == 1u,
                  "second pass clears");
}

void test_clear_not_folded_when_sampled() {
    Stream s;
    s.add_clear(H(1), {0, 0, 0, 0});
    draw_to(s, H(2), nullptr, {H(1)});  // samples the cleared target
    PlanStats st;
    const auto plan = build_plan(s, &st);
    test::require(st.standalone_clears == 1 && st.folded_clears == 0,
                  "sampled clear is emitted first");
    test::require(plan[0].kind == StepKind::clear_pass &&
                      plan[1].kind == StepKind::begin_pass,
                  "clear precedes the sampling pass");
}

void test_clear_ordering_last_wins() {
    Stream s;
    s.add_clear(H(1), {1, 0, 0, 1});
    s.add_clear(H(1), {0, 1, 0, 1});
    draw_to(s, H(1));
    const auto plan = build_plan(s);
    test::require(plan[0].clear_colors[0][1] == 1.0f &&
                      plan[0].clear_colors[0][0] == 0.0f,
                  "later clear replaces earlier one");
}

void test_copy_closes_and_reopens() {
    Stream s;
    draw_to(s, H(1));
    draw_to(s, H(1));
    s.add_copy(H(1), H(3), 640, 360);
    draw_to(s, H(1));
    PlanStats st;
    const auto plan = build_plan(s, &st);
    test::require(st.passes == 2 && st.copies == 1, "copy splits the run");
    // begin d d end copy begin d end
    test::require(plan[3].kind == StepKind::end_pass &&
                      plan[4].kind == StepKind::copy &&
                      plan[5].kind == StepKind::begin_pass,
                  "order: pass, copy, pass");
    test::require(plan[4].copy_w == 640 && plan[4].copy_h == 360 &&
                      plan[4].target == H(1) && plan[4].other == H(3),
                  "copy payload");
}

// wwhd4 NWIIU_DEPTH_ARRAY: a copy into a layer of an array texture carries
// the destination layer to the plan step; plain copies stay at layer 0.
void test_copy_destination_layer() {
    Stream s;
    s.add_copy(H(1), H(3), 64, 64);
    s.add_copy(H(4), H(3), 64, 64, CopyWhy::depth_array, 2);
    const auto plan = build_plan(s);
    test::require(plan.size() == 2 && plan[0].kind == StepKind::copy &&
                      plan[1].kind == StepKind::copy,
                  "two copies");
    test::require(plan[0].copy_dst_layer == 0, "plain copy: layer 0");
    test::require(plan[1].copy_dst_layer == 2 && plan[1].target == H(4) &&
                      plan[1].other == H(3) && plan[1].copy_why == CopyWhy::depth_array,
                  "layer copy: destination layer 2");
}

void test_copy_settles_pending_clear() {
    Stream s;
    s.add_clear(H(3), {1, 1, 1, 1});
    s.add_copy(H(1), H(3), 4, 4);
    draw_to(s, H(3));
    PlanStats st;
    const auto plan = build_plan(s, &st);
    test::require(plan[0].kind == StepKind::clear_pass &&
                      plan[1].kind == StepKind::copy,
                  "clear lands before the copy that overwrites it");
    test::require(st.folded_clears == 0, "not folded across the copy");
}

void test_sample_after_render_needs_no_flush() {
    Stream s;
    draw_to(s, H(1));
    draw_to(s, H(2), nullptr, {H(1)});  // samples what pass 1 rendered
    PlanStats st;
    build_plan(s, &st);
    test::require(st.passes == 2, "separate passes, one stream");
    test::require(s.size() == 2, "nothing forced a flush");
}

void test_sample_attachment_of_open_pass_breaks() {
    Stream s;
    draw_to(s, H(1));
    draw_to(s, H(1), nullptr, {H(1)});  // feedback: same key but samples it
    PlanStats st;
    build_plan(s, &st);
    test::require(st.passes == 2, "feedback sample starts a new pass");
}

void test_depth_sampled_then_written_splits() {
    // pmnx: a depth target sampled by a draw and attached by another draw of
    // the same merged run would be a feedback loop.
    Stream s;
    draw_to(s, H(1), H(10));                    // writes depth 10
    draw_to(s, H(1), H(10), {H(10)});           // samples depth 10 while attached
    draw_to(s, H(1), H(10));                    // writes again
    PlanStats st;
    build_plan(s, &st);
    test::require(st.passes == 2, "sampling the attached depth splits the pass");
    // sampled first in a pass that does not attach it, written in the next
    Stream t;
    draw_to(t, H(1), nullptr, {H(10)});
    draw_to(t, H(1), H(10));
    build_plan(t, &st);
    test::require(st.passes == 2, "sample then write needs two passes");
    // MRT: sampling the second colour attachment
    Stream m;
    DrawRec d;
    d.pipeline = H(1);
    d.colors[0] = H(1);
    d.colors[1] = H(2);
    d.color_count = 2;
    m.add_draw(d);
    d.ps_first = 0;
    d.ps_count = 1;
    m.push_tex(H(2), H(800));
    m.add_draw(d);
    build_plan(m, &st);
    test::require(st.passes == 2, "sampling an MRT attachment splits the pass");
}

void test_depth_clear_fold_and_merge() {
    Stream s;
    DepthClear c;
    c.stencil = true;
    c.stencil_value = 7;
    s.add_clear_depth(H(10), c);
    DrawRec d;
    d.pipeline = H(1);
    d.colors[0] = H(1);
    d.color_count = 1;
    d.depth = H(10);
    d.depth_clear = {true, false, 0.5f, 0};
    s.add_draw(d);
    PlanStats st;
    const auto plan = build_plan(s, &st);
    test::require(st.folded_clears == 1 && st.standalone_clears == 0,
                  "depth clear folded");
    const auto& dc = plan[0].depth_clear;
    test::require(dc.depth && dc.stencil && dc.depth_value == 0.5f &&
                      dc.stencil_value == 7,
                  "pending clear merged with the draw's clear");
}

void test_references_and_reset() {
    Stream s;
    draw_to(s, H(1), H(10), {H(20)});
    s.add_clear(H(30), {});
    s.add_copy(H(40), H(50));
    for (uintptr_t h : {1, 10, 20, 30, 40, 50})
        test::require(s.references(H(h)), "referenced by the pending stream");
    test::require(!s.references(H(99)) && !s.references(nullptr),
                  "unknown handle is free to upload/release");
    s.clear();
    test::require(!s.references(H(1)) && s.empty(), "flush empties the set");
}

void test_bind_dedup() {
    Stream s;
    const auto a = draw_to(s, H(1), nullptr, {H(20), H(21)}, H(900));
    const auto b = draw_to(s, H(1), nullptr, {H(20), H(21)}, H(900));
    const auto c = draw_to(s, H(1), nullptr, {H(20), H(22)}, H(901));
    BindState st;
    auto d = decide_binds(st, s, s.draws()[0]);
    test::require(d.pipeline && d.ps_samplers && !d.vs_samplers && d.dyn == 0,
                  "fresh pass binds pipeline and samplers");
    d = decide_binds(st, s, s.draws()[1]);
    test::require(!d.pipeline && !d.ps_samplers && d.dyn == 0,
                  "identical state binds nothing");
    d = decide_binds(st, s, s.draws()[2]);
    test::require(d.pipeline && d.ps_samplers, "changed pipeline + texture");
    static_cast<void>(a);
    static_cast<void>(b);
    static_cast<void>(c);
    BindState fresh;
    d = decide_binds(fresh, s, s.draws()[1]);
    test::require(d.pipeline && d.ps_samplers, "new pass starts from nothing");
}

void test_sampler_object_change_rebinds() {
    Stream s;
    DrawRec d;
    d.pipeline = H(1);
    d.colors[0] = H(1);
    d.color_count = 1;
    d.ps_first = 0;
    d.ps_count = 1;
    s.push_tex(H(20), H(800));
    s.add_draw(d);
    d.ps_first = 1;
    s.push_tex(H(20), H(801));  // same texture, custom sampler
    s.add_draw(d);
    BindState st;
    decide_binds(st, s, s.draws()[0]);
    const auto dec = decide_binds(st, s, s.draws()[1]);
    test::require(dec.ps_samplers, "sampler change alone rebinds");
}

void test_dyn_state() {
    DynState def, a;
    test::require(dyn_changes(def, def) == 0, "default = default");
    a.viewport = ViewportDraw{{0, 0, 640, 360}, 0.0f, 1.0f};
    a.stencil_ref = 3;
    test::require(dyn_changes(def, a) == (kDynViewport | kDynStencil),
                  "viewport + stencil set");
    test::require(dyn_changes(a, def) == (kDynViewport | kDynStencil),
                  "back to default resets them");
    DynState b = a;
    b.scissor = ScissorDraw{1, 2, 3, 4};
    test::require(dyn_changes(a, b) == kDynScissor, "only scissor differs");
    DynState c;
    c.scissor = ScissorDraw{1, 2, 3, 4};
    DynState d = c;
    test::require(dyn_changes(c, d) == 0, "equal scissors skip");

    Stream s;
    DrawRec r;
    r.pipeline = H(1);
    r.colors[0] = H(1);
    r.color_count = 1;
    r.dyn = a;
    s.add_draw(r);
    r.dyn = a;
    s.add_draw(r);
    r.dyn = def;
    s.add_draw(r);
    BindState st;
    auto dec = decide_binds(st, s, s.draws()[0]);
    test::require(dec.dyn == (kDynViewport | kDynStencil), "first sets state");
    dec = decide_binds(st, s, s.draws()[1]);
    test::require(dec.dyn == 0, "same state skipped inside the pass");
    dec = decide_binds(st, s, s.draws()[2]);
    test::require(dec.dyn == (kDynViewport | kDynStencil),
                  "draw without raster resets inherited state");
}

void test_arena_and_batch_full() {
    // arena offsets / batch_full are shared with gpu_submit; the stream
    // flushes on the same limits (record count = stream entries).
    Stream s;
    for (int i = 0; i < 5; ++i) draw_to(s, H(1));
    s.add_clear(H(2), {});
    test::require(s.size() == 6, "entries count draws and clears");
}

void test_big_sequence_invariants() {
    // Harbour-like: 593 draws over a handful of targets, a few clears and
    // copies: passes <= target changes + clears + copies + 1.
    Stream s;
    uintptr_t target = 1;
    uint32_t switches = 0, extras = 0;
    for (int i = 0; i < 593; ++i) {
        if (i % 50 == 0) {
            target = 1 + (target % 4);
            ++switches;
        }
        if (i % 97 == 0) {
            s.add_clear(H(target), {});
            ++extras;
        }
        if (i % 211 == 0 && i != 0) {
            s.add_copy(H(1), H(7), 8, 8);
            ++extras;
        }
        draw_to(s, H(target));
    }
    PlanStats st;
    const auto plan = build_plan(s, &st);
    test::require(st.draws == 593, "all draws planned");
    test::require(st.passes <= switches + extras + 1, "pass count bounded");
    test::require(count(plan, StepKind::begin_pass) ==
                      count(plan, StepKind::end_pass),
                  "balanced");
    test::require(count(plan, StepKind::draw) == 593, "each draw once");
}
}  // namespace

int main() {
    test_mode_parse();
    test_pass_runs();
    test_depth_and_mrt_key();
    test_draw_depth_clear_breaks_pass();
    test_clear_folds_into_next_pass();
    test_clear_unused_goes_standalone_at_end();
    test_clear_between_draws_of_same_target();
    test_clear_not_folded_when_sampled();
    test_clear_ordering_last_wins();
    test_copy_closes_and_reopens();
    test_copy_destination_layer();
    test_copy_settles_pending_clear();
    test_sample_after_render_needs_no_flush();
    test_sample_attachment_of_open_pass_breaks();
    test_depth_sampled_then_written_splits();
    test_depth_clear_fold_and_merge();
    test_references_and_reset();
    test_bind_dedup();
    test_sampler_object_change_rebinds();
    test_dyn_state();
    test_arena_and_batch_full();
    test_big_sequence_invariants();
    return 0;
}
