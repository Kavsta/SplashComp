// gbuf: NWIIU_RT_LOADSTORE store policy (apply_store_policy), the
// NWIIU_BATCH_PASS_ALIGN continuation test (Stream::continues_last_pass), the
// NWIIU_COPY_DEDUP check (Stream::repeats_pending_copy) and the switch
// parsers. Synthetic handles only.
#include "runtime/gpu_stream.h"
#include "test_support.h"

#include <map>
#include <random>

namespace {
using namespace nwii::runtime;
using namespace nwii::runtime::stream;

Handle H(uintptr_t n) { return reinterpret_cast<Handle>(n); }

void draw(Stream& s, std::vector<Handle> colors, Handle depth = nullptr,
          std::vector<Handle> sampled = {}, DepthClear dclear = {}) {
    DrawRec d;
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
    return 0;
}
