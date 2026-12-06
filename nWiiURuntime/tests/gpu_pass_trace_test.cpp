#include "runtime/gpu_pass_trace.h"
#include "test_support.h"

namespace {
using namespace nwii::runtime;
using namespace nwii::runtime::stream;

Handle H(uintptr_t n) { return reinterpret_cast<Handle>(n); }

void draw_to(Stream& s, std::vector<Handle> colors, Handle depth = nullptr,
             std::vector<Handle> sampled = {}) {
    DrawRec d;
    d.pipeline = H(900);
    for (auto c : colors) d.colors[d.color_count++] = c;
    d.depth = depth;
    d.ps_first = static_cast<uint32_t>(s.tex_pool().size());
    d.ps_count = static_cast<uint32_t>(sampled.size());
    for (auto h : sampled) s.push_tex(h, H(800));
    d.width = 1280;
    d.height = 720;
    s.add_draw(d);
}

void test_range() {
    test::require(!passtrace::parse_range(nullptr).on, "unset off");
    test::require(!passtrace::parse_range("").on, "empty off");
    test::require(!passtrace::parse_range("12").on, "no dash off");
    test::require(!passtrace::parse_range("9-3").on, "reversed off");
    test::require(!passtrace::parse_range("3-x").on, "junk off");
    const auto r = passtrace::parse_range("3600-3610");
    test::require(r.on && r.contains(3600) && r.contains(3610) && !r.contains(3611) &&
                      !r.contains(3599),
                  "inclusive range");
    const auto m = passtrace::parse_range("10-12,3700-3701");
    test::require(m.on && m.contains(11) && m.contains(3701) && !m.contains(13) &&
                      !m.contains(3699),
                  "two spans");
    test::require(!passtrace::parse_range("10-12,").on && !passtrace::parse_range("10-12;5-6").on,
                  "trailing comma / other separator off");
}

void test_ids_stable() {
    passtrace::Ids ids;
    test::require(ids.id(nullptr) == 0, "null = 0");
    test::require(ids.id(H(7)) == 1 && ids.id(H(9)) == 2 && ids.id(H(7)) == 1,
                  "first seen order, stable");
}

void test_format_pass_copy_clear() {
    Stream s;
    s.add_clear(H(1), {0, 0, 0, 0});
    s.add_clear_depth(H(10), fresh_depth_clear());
    draw_to(s, {H(1), H(2)}, H(10));
    draw_to(s, {H(1), H(2)}, H(10), {H(3)});
    s.add_copy(H(10), H(11), 1280, 720, CopyWhy::depth_snapshot);
    draw_to(s, {H(1), H(2)}, H(10), {H(11)});
    s.add_clear(H(5), {1, 1, 1, 1});
    const auto plan = build_plan(s);
    passtrace::Ids ids;
    const auto lines = passtrace::format_plan(s, plan, ids);
    test::require(lines.size() == 4, "pass, copy, pass, standalone clear");
    // ids: 1->1, 2->2, 10->3, 3->4, 11->5, 5->6
    test::require(lines[0] == " P 1,2|d3 1280x720 ls=CSLS|dCSsCS n=2 samp=4 end=copy",
                  "first pass: colour 0 + depth cleared, 2 draws, ended by the copy");
    test::require(lines[1] == " K 3->5 1280x720 why=dsnap", "copy with reason");
    test::require(lines[2] == " P 1,2|d3 1280x720 ls=LSLS|dLSsLS n=1 samp=5 end=clear",
                  "second pass loads everything");
    test::require(lines[3] == " X 6", "unused clear stays standalone");
}

void test_format_store_masks_and_end_reasons() {
    Stream s;
    draw_to(s, {H(1)});
    draw_to(s, {H(2)});
    const auto plan0 = build_plan(s);
    auto plan = plan0;
    for (auto& st : plan)
        if (st.kind == StepKind::begin_pass) st.color_dont_store_mask = 1;
    passtrace::Ids ids;
    const auto lines = passtrace::format_plan(s, plan, ids);
    test::require(lines.size() == 2 && lines[0] == " P 1 1280x720 ls=LD n=1 samp=- end=attach" &&
                      lines[1] == " P 2 1280x720 ls=LD n=1 samp=- end=batch",
                  "D store shown; attachment change / batch end");
}
}  // namespace

int main() {
    test_range();
    test_ids_stable();
    test_format_pass_copy_clear();
    test_format_store_masks_and_end_reasons();
    return 0;
}
