// gbuf: NWIIU_RT_LOADSTORE store policy (apply_store_policy), the
// NWIIU_BATCH_PASS_ALIGN continuation test (Stream::continues_last_pass) and
// flush control (BatchGate), the NWIIU_COPY_DEDUP check
// (Stream::repeats_pending_copy, scan bound) and the switch parsers.
// Synthetic handles only.
#include "runtime/gpu_stream.h"
#include "test_support.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <random>
#include <string>

namespace {
using namespace nwii::runtime;
using namespace nwii::runtime::stream;

Handle H(uintptr_t n) { return reinterpret_cast<Handle>(n); }

void draw(Stream& s, std::vector<Handle> colors, Handle depth = nullptr,
          std::vector<Handle> sampled = {}, DepthClear dclear = {}, bool ds_writes = true) {
    DrawRec d;
    d.ds_writes = ds_writes;
    d.pipeline = H(900);
    for (auto c : colors) d.colors[d.color_count++] = c;
    d.depth = depth;
    d.depth_clear = dclear;
    d.ps_first = static_cast<uint32_t>(s.tex_pool().size());
    d.ps_count = static_cast<uint32_t>(sampled.size());
    for (auto h : sampled) s.push_tex(h, H(800));
    d.width = 64;
    d.height = 64;
    s.add_draw(d);
}

// begin_pass steps by value (callers pass temporaries)
std::vector<Step> passes(const std::vector<Step>& plan) {
    std::vector<Step> out;
    for (const auto& st : plan)
        if (st.kind == StepKind::begin_pass) out.push_back(st);
    return out;
}

std::vector<Step> policy(const Stream& s, StoreStats* stats = nullptr) {
    auto plan = build_plan(s);
    const auto st = apply_store_policy(s, plan);
    if (stats) *stats = st;
    return plan;
}

void test_parsers() {
    test::require(!parse_loadstore(nullptr) && !parse_loadstore("") && !parse_loadstore("0"),
                  "loadstore off");
    test::require(parse_loadstore("1") && parse_loadstore("yes"), "loadstore on");
    test::require(parse_pass_align(nullptr, 128) == 0 && parse_pass_align("", 128) == 0 &&
                      parse_pass_align("0", 128) == 0 && parse_pass_align("x", 128) == 0 &&
                      parse_pass_align("-5", 128) == 0 && parse_pass_align("12z", 128) == 0,
                  "align off / malformed");
    test::require(parse_pass_align("1", 128) == 2048, "1 = default hard cap");
    test::require(parse_pass_align("1", 4096) == 4096, "default cap never below soft");
    test::require(parse_pass_align("512", 128) == 512, "explicit cap");
    test::require(parse_pass_align("64", 128) == 128, "cap at least soft");
    test::require(parse_pass_align("100000", 128) == 8192, "cap at most 8192");
    test::require(!parse_copy_dedup(nullptr) && !parse_copy_dedup("") && !parse_copy_dedup("0"),
                  "dedup off");
    test::require(parse_copy_dedup("1"), "dedup on");
}

void test_dead_when_cleared_later() {
    Stream s;
    draw(s, {H(1)});
    draw(s, {H(2)});
    s.add_clear(H(1), {0, 0, 0, 0});
    draw(s, {H(1)});
    StoreStats st;
    const auto plan = policy(s, &st);
    const auto p = passes(plan);
    test::require(p.size() == 3, "3 passes");
    test::require(p[0].color_dont_store_mask == 1u, "H1 written then cleared: DONT_CARE");
    test::require(p[1].color_dont_store_mask == 0u, "H2: batch end = STORE");
    test::require(p[2].color_dont_store_mask == 0u, "last pass on H1 stores");
    test::require(p[2].color_clear_mask == 1u, "load ops unchanged (clear folded)");
    test::require(st.color == 1 && st.depth == 0 && st.stencil == 0, "stats");
}

void test_live_cases() {
    {  // sampled later
        Stream s;
        draw(s, {H(1)});
        draw(s, {H(2)}, nullptr, {H(1)});
        s.add_clear(H(1), {});
        draw(s, {H(1)});
        test::require(passes(policy(s))[0].color_dont_store_mask == 0, "sampled before the clear");
    }
    {  // loaded by a later pass
        Stream s;
        draw(s, {H(1)});
        draw(s, {H(2)});
        draw(s, {H(1)});
        s.add_clear(H(1), {});
        draw(s, {H(1)});
        const auto p = passes(policy(s));
        test::require(p[0].color_dont_store_mask == 0, "next pass LOADs it");
        test::require(p[2].color_dont_store_mask == 1, "that pass's content is then cleared");
    }
    {  // copy source / destination
        Stream s;
        draw(s, {H(1)});
        s.add_copy(H(1), H(9), 64, 64);
        s.add_clear(H(1), {});
        draw(s, {H(1)});
        test::require(passes(policy(s))[0].color_dont_store_mask == 0, "copy source");
        Stream t;
        draw(t, {H(1)});
        t.add_copy(H(9), H(1), 8, 8);
        t.add_clear(H(1), {});
        draw(t, {H(1)});
        test::require(passes(policy(t))[0].color_dont_store_mask == 0,
                      "copy destination (partial region keeps the rest)");
    }
    {  // batch end
        Stream s;
        draw(s, {H(1)}, H(10));
        const auto p = passes(policy(s));
        test::require(p[0].color_dont_store_mask == 0 && !p[0].depth_dont_store &&
                          !p[0].stencil_dont_store,
                      "unknown future stores everything");
    }
}

void test_standalone_clear_counts() {
    Stream s;
    draw(s, {H(1)});
    draw(s, {H(2)});
    s.add_clear(H(1), {1, 0, 0, 1});  // never drawn again: standalone clear pass
    const auto plan = policy(s);
    test::require(plan.back().kind == StepKind::clear_pass, "standalone clear");
    test::require(passes(plan)[0].color_dont_store_mask == 1, "replaced by the standalone clear");
}

void test_depth_aspects() {
    {
        Stream s;
        draw(s, {H(1)}, H(10));
        draw(s, {H(2)});
        s.add_clear_depth(H(10), {true, false, 1.0f, 0});
        draw(s, {H(1)}, H(10));
        const auto p = passes(policy(s));
        test::require(p[0].depth_dont_store && !p[0].stencil_dont_store,
                      "depth-only clear: depth dead, stencil kept");
    }
    {
        Stream s;
        draw(s, {H(1)}, H(10));
        draw(s, {H(2)});
        s.add_clear_depth(H(10), {false, true, 1.0f, 0});
        draw(s, {H(1)}, H(10));
        const auto p = passes(policy(s));
        test::require(!p[0].depth_dont_store && p[0].stencil_dont_store,
                      "stencil-only clear: stencil dead, depth kept");
    }
    {
        Stream s;
        draw(s, {H(1)}, H(10));
        draw(s, {H(2)}, nullptr, {H(10)});  // depth sampled
        draw(s, {H(1)}, H(10), {}, fresh_depth_clear());
        const auto p = passes(policy(s));
        test::require(!p[0].depth_dont_store && !p[0].stencil_dont_store,
                      "sampled depth is read");
    }
    {
        Stream s;
        draw(s, {H(1)}, H(10));
        draw(s, {H(1)}, H(10), {}, fresh_depth_clear());  // draw-carried clear
        const auto p = passes(policy(s));
        test::require(p.size() == 2 && p[0].depth_dont_store && p[0].stencil_dont_store &&
                          p[0].color_dont_store_mask == 0,
                      "next pass clears depth+stencil and loads colour");
    }
}

void test_mrt_mask() {
    Stream s;
    draw(s, {H(1), H(2), H(3)});
    draw(s, {H(4)});
    s.add_clear(H(2), {});
    draw(s, {H(2)});
    const auto p = passes(policy(s));
    test::require(p[0].color_dont_store_mask == 0b010u, "only the cleared MRT slot");
}

void test_policy_only_annotates() {
    Stream s;
    s.add_clear(H(1), {0, 1, 0, 1});
    draw(s, {H(1), H(2)}, H(10));
    s.add_copy(H(10), H(11), 64, 64);
    draw(s, {H(1), H(2)}, H(10), {H(11)});
    s.add_clear(H(1), {});
    draw(s, {H(3)});
    const auto a = build_plan(s);
    auto b = a;
    apply_store_policy(s, b);
    test::require(a.size() == b.size(), "same step count");
    for (size_t i = 0; i < a.size(); ++i) {
        test::require(a[i].kind == b[i].kind && a[i].draw == b[i].draw &&
                          a[i].color_clear_mask == b[i].color_clear_mask &&
                          a[i].depth_clear == b[i].depth_clear && a[i].target == b[i].target &&
                          a[i].other == b[i].other,
                      "policy changes store fields only");
    }
}

// Exactness property: simulate content per (texture, aspect) as tokens; a
// DONT_CARE store poisons the aspect. No read may ever see poison, and no
// aspect may be poisoned at the batch end (unknown future readers).
void test_random_exact() {
    std::mt19937 rng(12061);
    uint64_t dont_care = 0;
    for (int round = 0; round < 3000; ++round) {
        Stream s;
        const int n = 1 + static_cast<int>(rng() % 40);
        for (int i = 0; i < n; ++i) {
            const uint32_t r = rng() % 100;
            const auto color = [&] { return H(1 + rng() % 5); };
            const auto depth = [&] { return H(10 + rng() % 2); };
            if (r < 55) {
                std::vector<Handle> cols{color()};
                if (rng() % 3 == 0) {
                    const Handle c2 = color();
                    if (c2 != cols[0]) cols.push_back(c2);
                }
                const Handle d = rng() % 2 ? depth() : nullptr;
                std::vector<Handle> smp;
                if (rng() % 3 == 0) smp.push_back(rng() % 4 ? color() : depth());
                DepthClear dc{};
                if (d != nullptr && rng() % 6 == 0) dc = {rng() % 2 == 0, rng() % 2 == 0, 1.0f, 0};
                draw(s, cols, d, smp, dc);
            } else if (r < 75) {
                s.add_clear(color(), {});
            } else if (r < 88) {
                s.add_clear_depth(depth(), {rng() % 2 == 0, rng() % 2 == 0, 1.0f, 0});
            } else {
                const bool dep = rng() % 3 == 0;
                const Handle a = dep ? depth() : color();
                const Handle b = dep ? H(12 + rng() % 2) : H(6 + rng() % 2);
                s.add_copy(a, b, 64, 64);
            }
        }
        auto plan = build_plan(s);
        const auto st = apply_store_policy(s, plan);
        dont_care += st.color + st.depth + st.stencil;
        constexpr int kPoison = -1;
        int token = 1;
        std::map<std::pair<Handle, int>, int> content;  // aspect 0 colour, 1 depth, 2 stencil
        const auto read = [&](Handle h, int a) {
            test::require(content[{h, a}] != kPoison, "read of a DONT_CARE-stored aspect");
        };
        const auto read_all = [&](Handle h) {
            for (int a = 0; a < 3; ++a) read(h, a);
        };
        const Step* open = nullptr;
        for (const auto& step : plan) {
            switch (step.kind) {
            case StepKind::begin_pass: {
                open = &step;
                const auto& rec = s.draws()[step.draw];
                for (uint32_t i = 0; i < rec.color_count; ++i) {
                    if ((step.color_clear_mask >> i) & 1u) content[{rec.colors[i], 0}] = token++;
                    else read(rec.colors[i], 0);
                }
                if (rec.depth != nullptr) {
                    if (step.depth_clear.depth) content[{rec.depth, 1}] = token++;
                    else read(rec.depth, 1);
                    if (step.depth_clear.stencil) content[{rec.depth, 2}] = token++;
                    else read(rec.depth, 2);
                }
                break;
            }
            case StepKind::draw: {
                const auto& d = s.draws()[step.draw];
                for (uint32_t i = 0; i < d.ps_count; ++i) read_all(s.tex_pool()[d.ps_first + i]);
                const auto& rec = s.draws()[open->draw];
                for (uint32_t i = 0; i < rec.color_count; ++i) content[{rec.colors[i], 0}] = token++;
                if (rec.depth != nullptr) {
                    content[{rec.depth, 1}] = token++;
                    content[{rec.depth, 2}] = token++;
                }
                break;
            }
            case StepKind::end_pass: {
                const auto& rec = s.draws()[open->draw];
                for (uint32_t i = 0; i < rec.color_count; ++i)
                    if ((open->color_dont_store_mask >> i) & 1u) content[{rec.colors[i], 0}] = kPoison;
                if (rec.depth != nullptr) {
                    if (open->depth_dont_store) content[{rec.depth, 1}] = kPoison;
                    if (open->stencil_dont_store) content[{rec.depth, 2}] = kPoison;
                }
                open = nullptr;
                break;
            }
            case StepKind::copy:
                read_all(step.target);
                read_all(step.other);  // partial region: the rest survives
                for (int a = 0; a < 3; ++a) content[{step.other, a}] = token++;
                break;
            case StepKind::clear_pass:
                content[{step.target, 0}] = token++;
                break;
            case StepKind::clear_depth_pass:
                if (step.depth_clear.depth) content[{step.target, 1}] = token++;
                if (step.depth_clear.stencil) content[{step.target, 2}] = token++;
                break;
            }
        }
        for (const auto& [key, v] : content) {
            test::require(v != kPoison, "aspect left DONT_CARE at the batch end");
        }
    }
    test::require(dont_care > 500, "the random streams exercise DONT_CARE stores");
}

void test_continues_last_pass() {
    const Handle c1[] = {H(1)};
    const Handle c12[] = {H(1), H(2)};
    const Handle c21[] = {H(2), H(1)};
    Stream s;
    test::require(!s.continues_last_pass(c1, nullptr, false, {}), "empty stream");
    draw(s, {H(1), H(2)}, H(10));
    test::require(s.continues_last_pass(c12, H(10), false, {}), "same set");
    test::require(!s.continues_last_pass(c21, H(10), false, {}), "MRT order matters");
    test::require(!s.continues_last_pass(c12, H(11), false, {}), "other depth");
    test::require(!s.continues_last_pass(c12, nullptr, false, {}), "no depth");
    test::require(!s.continues_last_pass(c12, H(10), true, {}), "depth clear starts a pass");
    const Handle fb[] = {H(2)};
    const Handle fbd[] = {H(10)};
    const Handle ok[] = {H(5), nullptr};
    test::require(!s.continues_last_pass(c12, H(10), false, fb), "samples an attachment");
    test::require(!s.continues_last_pass(c12, H(10), false, fbd), "samples the depth");
    test::require(s.continues_last_pass(c12, H(10), false, ok), "other samplers fine");
    s.add_clear(H(7), {});
    test::require(!s.continues_last_pass(c12, H(10), false, {}), "last entry not a draw");
}

// Property: after a draw entry, continues_last_pass agrees with build_plan
// (the next draw opens a new pass exactly when it returns false).
void test_continues_matches_plan() {
    std::mt19937 rng(77);
    for (int round = 0; round < 500; ++round) {
        Stream s;
        draw(s, {H(1)});
        for (int i = 0; i < 30; ++i) {
            std::vector<Handle> cols{H(1 + rng() % 3)};
            if (rng() % 4 == 0 && cols[0] != H(3)) cols.push_back(H(3));
            const Handle d = rng() % 2 ? H(10) : nullptr;
            std::vector<Handle> smp;
            if (rng() % 4 == 0) smp.push_back(rng() % 2 ? H(1 + rng() % 3) : H(10));
            const DepthClear dc = (d != nullptr && rng() % 8 == 0) ? fresh_depth_clear() : DepthClear{};
            const bool cont = s.continues_last_pass(cols, d, dc.pending(), smp);
            PlanStats before;
            build_plan(s, &before);
            draw(s, cols, d, smp, dc);
            PlanStats after;
            build_plan(s, &after);
            test::require(after.passes == before.passes + (cont ? 0u : 1u),
                          "continuation test matches the planner");
        }
    }
}
// Copy dedupe: hand cases.
void test_copy_dedup() {
    const Handle a = H(1), b = H(2), c = H(3), d = H(4);
    {
        Stream s;
        test::require(!s.repeats_pending_copy(a, b, 64, 64), "empty stream");
        s.add_copy(a, b, 64, 64);
        test::require(s.repeats_pending_copy(a, b, 64, 64), "back-to-back repeat");
        test::require(!s.repeats_pending_copy(a, b, 32, 64), "other region");
        test::require(!s.repeats_pending_copy(a, c, 64, 64), "other destination");
        test::require(!s.repeats_pending_copy(c, b, 64, 64), "other source");
        test::require(!s.repeats_pending_copy(b, a, 64, 64), "reversed");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        draw(s, {c}, d, {a, b});  // reads both, writes neither
        s.add_copy(c, d, 64, 64);  // unrelated copy
        test::require(s.repeats_pending_copy(a, b, 64, 64), "reads and unrelated work in between");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        draw(s, {a});
        test::require(!s.repeats_pending_copy(a, b, 64, 64), "source drawn to");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        draw(s, {c, b});
        test::require(!s.repeats_pending_copy(a, b, 64, 64), "destination drawn to (MRT)");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        draw(s, {c}, a);
        test::require(!s.repeats_pending_copy(a, b, 64, 64), "source is a depth attachment");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        s.add_clear(b, {});
        test::require(!s.repeats_pending_copy(a, b, 64, 64), "destination cleared");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        s.add_clear_depth(a, {});
        test::require(!s.repeats_pending_copy(a, b, 64, 64), "source depth-cleared");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        s.add_copy(c, a, 64, 64);
        test::require(!s.repeats_pending_copy(a, b, 64, 64), "source overwritten by a copy");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        s.add_copy(b, c, 64, 64);  // reads the destination only
        test::require(s.repeats_pending_copy(a, b, 64, 64), "destination only read by a copy");
    }
}

// Copy dedupe exactness: random streams over 4 textures with 2 cells each
// (cell 0 = the 32-wide region, cell 1 = the rest). Content tokens are
// simulated; whenever repeats_pending_copy says yes, doing the copy must
// leave the destination unchanged.
void test_copy_dedup_random_exact() {
    std::mt19937 rng(1206);
    uint64_t next_token = 100;
    uint32_t yes = 0;
    for (int iter = 0; iter < 3000; ++iter) {
        Stream s;
        std::map<Handle, std::array<uint64_t, 2>> content;
        for (uintptr_t h = 1; h <= 4; ++h) content[H(h)] = {next_token++, next_token++};
        const int n = 2 + static_cast<int>(rng() % 12);
        for (int k = 0; k < n; ++k) {
            const Handle x = H(1 + rng() % 4), y = H(1 + rng() % 4);
            switch (rng() % 5) {
            case 0: {  // draw: colour x (and maybe depth y), samples anything
                const bool with_depth = (rng() % 2) == 0 && y != x;
                draw(s, {x}, with_depth ? y : nullptr, {H(1 + rng() % 4)});
                content[x] = {next_token++, next_token++};
                if (with_depth) content[y] = {next_token++, next_token++};
                break;
            }
            case 1:
                if (rng() % 2) {
                    s.add_clear(x, {});
                } else {
                    s.add_clear_depth(x, {});
                }
                content[x] = {next_token++, next_token++};
                break;
            default: {  // copy x -> y, full (64) or partial (32) region
                if (x == y) break;
                const uint32_t w = (rng() % 2) ? 64 : 32;
                auto after = content[y];
                after[0] = content[x][0];
                if (w == 64) after[1] = content[x][1];
                if (s.repeats_pending_copy(x, y, w, 64)) {
                    ++yes;
                    test::require(after == content[y], "dedupe skipped a copy that changes bytes");
                }
                s.add_copy(x, y, w, 64);
                content[y] = after;
                break;
            }
            }
        }
    }
    test::require(yes > 100, "random dedupe streams exercise the yes path");
}

// pm18 NWIIU_COPY_DEDUP=2: draws whose depth/stencil attachment is read-only
// do not break a depth-source repeat.
void test_copy_dedup_readonly_ds() {
    const Handle a = H(1), b = H(2), c = H(3);
    test::require(!parse_copy_dedup_ds(nullptr) && !parse_copy_dedup_ds("") && !parse_copy_dedup_ds("1") &&
                      parse_copy_dedup_ds("2") && !parse_copy_dedup_ds("22"),
                  "level 2 parse");
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        draw(s, {c}, a, {b}, {}, false);  // depth test only
        test::require(!s.repeats_pending_copy(a, b, 64, 64), "level 1: any depth attachment use breaks it");
        test::require(s.repeats_pending_copy(a, b, 64, 64, true), "level 2: read-only depth draw looked through");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        draw(s, {c}, a, {b}, {}, true);
        test::require(!s.repeats_pending_copy(a, b, 64, 64, true), "depth-writing draw breaks it");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        DepthClear dc;
        dc.depth = true;
        draw(s, {c}, a, {b}, dc, false);
        test::require(!s.repeats_pending_copy(a, b, 64, 64, true), "pending load-op clear breaks it");
        Stream s2;
        s2.add_copy(a, b, 64, 64);
        s2.add_clear_depth(a, {});
        test::require(!s2.repeats_pending_copy(a, b, 64, 64, true), "standalone depth clear breaks it");
    }
    {
        Stream s;
        s.add_copy(a, b, 64, 64);
        draw(s, {a}, nullptr, {}, {}, false);  // source as a colour target: ds flag is irrelevant
        test::require(!s.repeats_pending_copy(a, b, 64, 64, true), "colour write to the source breaks it");
        Stream s2;
        s2.add_copy(a, b, 64, 64);
        draw(s2, {b}, a, {}, {}, false);  // destination drawn to
        test::require(!s2.repeats_pending_copy(a, b, 64, 64, true), "destination write breaks it");
    }
    {
        RasterState r;
        r.has_depth = true;
        test::require(!raster_writes_ds(r), "depth test only");
        r.depth_write = true;
        test::require(raster_writes_ds(r), "depth write");
        r.depth_write = false;
        r.stencil_test = true;
        r.stencil_write_mask = 0;
        test::require(!raster_writes_ds(r), "stencil test, mask 0");
        r.stencil_write_mask = 0x0F;
        test::require(raster_writes_ds(r), "stencil test with a write mask");
        r.has_depth = false;
        test::require(!raster_writes_ds(r), "no depth target");
    }
    // random exactness: depth source 1 (D), colour targets 2..4; draws that
    // use D as depth either write it (new token) or not; the level-2 answer
    // must never skip a copy that changes the destination.
    std::mt19937 rng(1207);
    uint64_t tok = 100, yes = 0;
    for (int iter = 0; iter < 4000; ++iter) {
        Stream s;
        std::map<Handle, uint64_t> content;
        for (uintptr_t h = 1; h <= 4; ++h) content[H(h)] = tok++;
        const int n = 2 + static_cast<int>(rng() % 14);
        for (int k = 0; k < n; ++k) {
            const Handle y = H(2 + rng() % 3);
            switch (rng() % 4) {
            case 0: {
                const bool w = rng() % 2;
                draw(s, {y}, H(1), {}, {}, w);
                content[y] = tok++;
                if (w) content[H(1)] = tok++;
                break;
            }
            case 1:
                s.add_clear_depth(H(1), {});
                content[H(1)] = tok++;
                break;
            default: {
                const uint64_t after = content[H(1)];
                if (s.repeats_pending_copy(H(1), y, 64, 64, true)) {
                    ++yes;
                    test::require(after == content[y], "level 2 skipped a copy that changes bytes");
                }
                s.add_copy(H(1), y, 64, 64);
                content[y] = after;
                break;
            }
            }
        }
    }
    test::require(yes > 100, "random streams exercise the level-2 yes path");
}
// Review round 1: the backward scan is bounded (kDedupScan entries), so a
// batch of many unrelated copies is no longer quadratic. Beyond the bound the
// answer is "no" (the copy is recorded again), never a wrong "yes".
void test_copy_dedup_bound() {
    static_assert(Stream::kDedupScan == 64);
    const Handle a = H(1), b = H(2), c = H(3), d = H(4), e = H(5);
    for (size_t gap : {size_t{0}, size_t{1}, size_t{62}, size_t{63}, size_t{64}, size_t{65},
                       size_t{8191}}) {
        Stream s;
        s.add_copy(a, b, 64, 64);
        for (size_t k = 0; k < gap; ++k) s.add_copy(c, d, 64, 64);  // unrelated copies
        test::require(s.repeats_pending_copy(a, b, 64, 64) == (gap + 1 <= Stream::kDedupScan),
                      "dedupe finds the copy exactly within the last kDedupScan entries");
    }
    for (size_t gap : {size_t{63}, size_t{64}}) {
        Stream s;
        s.add_copy(a, b, 64, 64);
        for (size_t k = 0; k < gap; ++k) draw(s, {e}, nullptr, {a, b});  // reads only
        test::require(s.repeats_pending_copy(a, b, 64, 64) == (gap == 63),
                      "draws count toward the scan bound");
    }
    {
        // A writer beyond the bound with the identical copy inside it: found.
        Stream s;
        draw(s, {b});
        for (size_t k = 0; k < 100; ++k) s.add_copy(c, d, 64, 64);
        s.add_copy(a, b, 64, 64);
        for (size_t k = 0; k < 10; ++k) s.add_copy(c, d, 64, 64);
        test::require(s.repeats_pending_copy(a, b, 64, 64), "copy within the bound found");
    }
}

// Review round 1: flush labels and the due flag, against the pre-review
// conditions of SplashGpu::maybe_full (flush decision and due flag unchanged;
// NWIIU_GPU_BATCH_LIMIT now has its own label instead of "full" / "cap").
void test_batch_gate_labels() {
    const auto label = [](const char* why) { return std::string(why ? why : "-"); };
    {
        BatchGate g;
        const BatchCaps off{1000, 128, 0, 0};
        test::require(g.after_entry(0, 127, off) == nullptr && !g.due(), "off: below soft");
        test::require(label(g.after_entry(0, 128, off)) == "full" && !g.due(), "off: soft = full");
        test::require(label(g.after_entry(1000, 1, off)) == "bytes", "off: bytes");
        const BatchCaps lim{1000, 128, 0, 50};
        test::require(label(g.after_entry(0, 50, lim)) == "limit", "off: GPU_BATCH_LIMIT label");
        test::require(label(g.after_entry(1000, 50, lim)) == "bytes", "bytes wins over limit");
        test::require(!g.due() && g.at_frame_end() == nullptr && g.before_new_pass() == nullptr,
                      "off: never due");
    }
    {
        BatchGate g;
        const BatchCaps on{1000, 128, 2048, 0};
        test::require(g.after_entry(0, 127, on) == nullptr && !g.due(), "on: below soft");
        test::require(g.after_entry(0, 128, on) == nullptr && g.due(), "on: soft marks due");
        test::require(label(g.before_new_pass()) == "align" && label(g.at_frame_end()) == "frame",
                      "due: align / frame labels");
        test::require(label(g.after_entry(0, 2048, on)) == "cap", "on: hard cap");
        test::require(label(g.after_entry(1000, 5, on)) == "bytes", "on: bytes");
        const BatchCaps lim{1000, 128, 2048, 300};
        test::require(label(g.after_entry(0, 300, lim)) == "limit", "on: GPU_BATCH_LIMIT label");
        g.flushed();
        test::require(!g.due() && g.before_new_pass() == nullptr && g.at_frame_end() == nullptr,
                      "flushed clears due");
    }
    // Grid against the pre-review maybe_full conditions.
    for (size_t cap : {size_t{0}, size_t{256}}) {
        for (size_t limit : {size_t{0}, size_t{50}, size_t{128}, size_t{200}, size_t{400}}) {
            for (size_t bytes : {size_t{0}, size_t{999}, size_t{1000}}) {
                for (size_t n = 1; n <= 300; ++n) {
                    BatchGate g;
                    const char* why = g.after_entry(bytes, n, BatchCaps{1000, 128, cap, limit});
                    const bool hard = bytes >= 1000 || (limit != 0 && n >= limit);
                    const bool old_flush = cap != 0 ? (hard || n >= cap) : (hard || n >= 128);
                    const bool old_due = cap != 0 && !old_flush && n >= 128;
                    test::require((why != nullptr) == old_flush, "flush decision unchanged");
                    test::require(g.due() == old_due, "due flag unchanged");
                    if (why == nullptr) continue;
                    const std::string w = why;
                    const std::string want = bytes >= 1000                  ? "bytes"
                                             : (limit != 0 && n >= limit) ? "limit"
                                             : cap != 0                   ? "cap"
                                                                          : "full";
                    test::require(w == want, "flush label names the limit that fired");
                }
            }
        }
    }
}

// Review round 1 (frame end): the SplashGpu wiring of BatchGate driven over
// frames. Draws that continue the last pass never end a pass, so before the
// review a due batch whose frame ended inside such a pass was carried into the
// next frame and grew up to the hard cap. With the frame-end hook no batch is
// due at the start of a frame.
struct GateDriver {
    Stream s;
    BatchGate g;
    BatchCaps caps;
    bool frame_hook = true;
    size_t max_batch = 0;
    size_t frame_flushes = 0;
    size_t spans = 0;  // batches that were due at a frame end and carried over
    explicit GateDriver(BatchCaps c) : caps(c) {}
    void flush(const char* why) {
        if (std::strcmp(why, "frame") == 0) ++frame_flushes;
        max_batch = std::max(max_batch, s.size());
        s.clear();
        g.flushed();
    }
    void after() {
        if (const char* why = g.after_entry(0, s.size(), caps)) flush(why);
    }
    void draw_to(Handle color) {  // align_before_draw, then record
        if (g.due() && !s.continues_last_pass({&color, 1}, nullptr, false, {})) flush("align");
        draw(s, {color});
        after();
    }
    void clear(Handle target) {
        if (const char* why = g.before_new_pass()) flush(why);
        s.add_clear(target, {});
        after();
    }
    void frame_end() {
        if (frame_hook) {
            if (const char* why = g.at_frame_end()) flush(why);
        }
        if (g.due()) ++spans;
    }
};

void test_batch_gate_frames() {
    const Handle t = H(7);
    // Frames of 200 draws into one target with no clear, 30 in a row.
    for (bool hook : {false, true}) {
        GateDriver d(BatchCaps{24u << 20, 128, 2048, 0});
        d.frame_hook = hook;
        for (int f = 0; f < 30; ++f) {
            for (int k = 0; k < 200; ++k) d.draw_to(t);
            d.frame_end();
        }
        if (!hook) {
            test::require(d.spans > 0 && d.max_batch == 2048,
                          "without the hook a due batch spans frames up to the hard cap");
        } else {
            test::require(d.spans == 0 && d.frame_flushes == 30 && d.max_batch == 200,
                          "frame end flushes the due batch");
        }
    }
    // Pass-align off: the frame-end hook never fires (OFF path unchanged).
    {
        GateDriver d(BatchCaps{24u << 20, 128, 0, 0});
        for (int f = 0; f < 30; ++f) {
            for (int k = 0; k < 200; ++k) d.draw_to(t);
            d.frame_end();
        }
        test::require(d.frame_flushes == 0 && d.spans == 0 && d.max_batch == 128,
                      "off: soft flushes only");
    }
    // Random frames: invariants with the hook.
    std::mt19937 rng(612);
    GateDriver d(BatchCaps{24u << 20, 128, 512, 0});
    for (int f = 0; f < 400; ++f) {
        const int n = static_cast<int>(rng() % 700);
        Handle cur = H(1 + rng() % 3);
        for (int k = 0; k < n; ++k) {
            const uint32_t r = rng() % 100;
            if (r < 3) d.clear(H(1 + rng() % 3));
            else if (r < 6) cur = H(1 + rng() % 3);
            d.draw_to(cur);
        }
        d.frame_end();
        test::require(!d.g.due(), "no batch is due at the start of a frame");
    }
    test::require(d.spans == 0 && d.frame_flushes > 0 && d.max_batch <= 512,
                  "random frames: no span, hook used, hard cap kept");
}

void test_pass_align_warning() {
    test::require(pass_align_regs_warning(2048, true, false) != nullptr,
                  "pass-align on, scalar regs off, Metal: warn");
    test::require(pass_align_regs_warning(2048, true, true) == nullptr, "both on: quiet");
    test::require(pass_align_regs_warning(0, true, false) == nullptr, "pass-align off: quiet");
    test::require(pass_align_regs_warning(2048, false, false) == nullptr, "not Metal: quiet");
    const std::string w = pass_align_regs_warning(512, true, false);
    test::require(w.find('\n') == std::string::npos &&
                      w.find("NWIIU_BATCH_PASS_ALIGN") != std::string::npos &&
                      w.find("NWIIU_MSL_SCALAR_REGS") != std::string::npos,
                  "one line naming both switches");
}
}  // namespace

int main() {
    test_parsers();
    test_dead_when_cleared_later();
    test_live_cases();
    test_standalone_clear_counts();
    test_depth_aspects();
    test_mrt_mask();
    test_policy_only_annotates();
    test_random_exact();
    test_continues_last_pass();
    test_continues_matches_plan();
    test_copy_dedup();
    test_copy_dedup_random_exact();
    test_copy_dedup_bound();
    test_copy_dedup_readonly_ds();
    test_batch_gate_labels();
    test_batch_gate_frames();
    test_pass_align_warning();
    return 0;
}
