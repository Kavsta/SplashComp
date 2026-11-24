// PM4 display-list decode + GX2 shader word synthesis (synthetic lists only).
#include "runtime/pm4_shader.h"
#include "test_support.h"

#include <cstdio>
#include <map>
#include <random>
#include <vector>

namespace {
using namespace nwii::runtime::pm4;
using Words = std::vector<uint32_t>;

int g_checks = 0;
void check(bool ok, const char* msg) {
    ++g_checks;
    test::require(ok, msg);
}

uint32_t type3(uint32_t op, uint32_t data_words) {
    return (3u << 30) | ((data_words - 1) << 16) | (op << 8);
}

void set_regs(Words& dl, uint32_t reg, const Words& values) {
    dl.push_back(type3(0x69, 1 + static_cast<uint32_t>(values.size())));
    dl.push_back(reg);
    dl.insert(dl.end(), values.begin(), values.end());
}

// A vertex-stage list with every register the synthesis reads.
Words vs_list() {
    Words dl;
    set_regs(dl, 0x216, {0x00001234, 0x25, 0x100000, 0x100001, 0x104});  // addr, size, ...
    set_regs(dl, 0x2A1, {0x2A1A});
    set_regs(dl, 0x1B1, {0x2});
    set_regs(dl, 0x185, {0xAAA0, 0xAAA1, 0xAAA2});  // 3 outputs
    set_regs(dl, 0x207, {0x77});
    set_regs(dl, 0xE0, {0x100, 0x201, 0x302, 0x403});  // 4 semantics
    return dl;
}

Words ps_list() {
    Words dl;
    set_regs(dl, 0x210, {0x00005678, 0x34, 0x100000, 0x100000, 0x2});
    set_regs(dl, 0x1B3, {0x14000002});
    set_regs(dl, 0x1B4, {0x9});
    set_regs(dl, 0x191, {0xB0, 0xB1});
    set_regs(dl, 0x08F, {0xF});
    set_regs(dl, 0x1E8, {0x1});
    set_regs(dl, 0x203, {0x10});
    set_regs(dl, 0x1B6, {0x6});
    return dl;
}

void S1_vertex_words() {
    const auto d = decode_list(vs_list());
    const auto vs = synth_vertex(d);
    check(vs.has_value(), "S1 vertex object synthesised");
    const auto& w = vs->words;
    check(w.size() == 0x134 / 4, "S1 vertex object is 0x134 bytes");
    check(w[0] == d.reg(0x21A), "S1 w0 = reg 0x21A");
    check(w[0] == 0x104 && w[1] == 0x2A1A && w[2] == 0x2, "S1 w0..w2");
    check(w[3] == 3 && w[4] == 0xAAA0 && w[5] == 0xAAA1 && w[6] == 0xAAA2 && w[7] == 0,
          "S1 output run");
    check(w[0x38 / 4] == 0x77, "S1 w14 = reg 0x207");
    check(w[0x40 / 4] == 4 && w[0x44 / 4] == 0x100 && w[0x44 / 4 + 3] == 0x403 &&
              w[0x44 / 4 + 4] == 0,
          "S1 semantic table");
    check(w[0xD0 / 4] == (0x25u << 3), "S1 program size in bytes");
    check(w[0xD4 / 4] == (0x1234u << 8), "S1 program address");
    check(vs->program_size() == 0x128 && vs->program_address() == 0x123400,
          "S1 object accessors");
    check(vs_regs(*vs).size() == 52 && vs_regs(*vs)[16] == 4, "S1 regs view = 52 words");
}

void S2_pixel_words() {
    const auto d = decode_list(ps_list());
    const auto ps = synth_pixel(d);
    check(ps.has_value(), "S2 pixel object synthesised");
    const auto& w = ps->words;
    check(w.size() == 0xE8 / 4, "S2 pixel object is 0xE8 bytes");
    check(w[0] == 0x2 && w[2] == 0x14000002 && w[3] == 0x9, "S2 w0/w2/w3");
    check(w[4] == 2 && w[5] == 0xB0 && w[6] == 0xB1 && w[7] == 0, "S2 input run");
    check(w[37] == 0xF && w[38] == 0x1 && w[39] == 0x10 && w[40] == 0x6, "S2 w37..w40");
    check(w[0xA4 / 4] == (0x34u << 3) && w[0xA8 / 4] == (0x5678u << 8), "S2 size and address");
    check(ps_regs(*ps).size() == 41, "S2 regs view = 41 words");
}

void S3_fetch_words() {
    Words dl;
    set_regs(dl, 0x225, {0x00000042, 0x3, 0x0, 0x0, 0x7});
    const auto f = synth_fetch(decode_list(dl));
    check(f.has_value() && f->words.size() == 8, "S3 fetch object is 0x20 bytes");
    check(f->words[1] == 0x7 && f->words[2] == (0x3u << 3) && f->words[3] == (0x42u << 8),
          "S3 fetch words");
    check(!synth_fetch(decode_list(vs_list())).has_value(), "S3 absent fetch block");
    check(!synth_vertex(decode_list(ps_list())).has_value(), "S3 absent VS block");
}

void S4_filler_and_type0() {
    Words dl{0x80000000u, 0x80000000u};
    dl.push_back((0u << 30) | (1u << 16) | 0x1234);  // type 0: header + 2 data words
    dl.push_back(0xdead);
    dl.push_back(0xbeef);
    set_regs(dl, 0x1B1, {0x5});
    const auto d = decode_list(dl);
    check(!d.bad && d.ctx.size() == 1 && d.reg(0x1B1) == 5, "S4 type-2 and type-0 skipped");
}

void S5_truncated_packet() {
    Words dl;
    set_regs(dl, 0x1B1, {0x5});
    dl.push_back(type3(0x69, 6));  // claims 6 data words
    dl.push_back(0x185);
    dl.push_back(0x1);
    const auto d = decode_list(dl);
    check(d.bad, "S5 truncated packet sets bad");
    check(d.has(0x1B1) && !d.has(0x185), "S5 registers before the bad packet are kept");
    Words not3{0x40000000u};  // type 1
    check(decode_list(not3).bad, "S5 type-1 packet is bad");
}

void S6_run_stops_at_gap() {
    Words dl;
    set_regs(dl, 0x185, {1});
    set_regs(dl, 0x187, {3});
    const auto d = decode_list(dl);
    check(d.run(0x185, 10) == 1, "S6 run stops at the first gap");
    check(d.run(0x187, 10) == 1 && d.run(0x186, 10) == 0, "S6 run from other starts");
    Words many;
    set_regs(many, 0x185, Words(20, 1));
    check(decode_list(many).run(0x185, 10) == 10, "S6 run honours the limit");
}

void S7_uniform_blocks() {
    Words dl;
    // PS block 2 (0x250 + 2*7) and VS block 1 (0x7E0 + 7): two groups of 7 words
    dl.push_back(type3(0x6D, 1 + 14));
    dl.push_back(0x250 + 2 * 7);
    for (uint32_t w : {0x1000u, 0x3Fu, 0u, 1u, 0u, 0u, 0xC0000000u}) dl.push_back(w);
    for (uint32_t w : {0x2000u, 0x7Fu, 0u, 1u, 0u, 0u, 0xC0000000u}) dl.push_back(w);
    const auto d = decode_list(dl);
    check(d.uniform_blocks.size() == 2, "S7 two uniform blocks");
    check(d.uniform_blocks[0] == UniformBlockPacket{true, 2, 0x1000, 0x40}, "S7 PS block 2");
    // second group starts at register 0x250 + 3*7: still a PS block (index 3)
    check(d.uniform_blocks[1] == UniformBlockPacket{true, 3, 0x2000, 0x80}, "S7 next group index");

    Words vs;
    vs.push_back(type3(0x6D, 1 + 7));
    vs.push_back(0x7E0 + 7);
    for (uint32_t w : {0x3000u, 0x0Fu, 0u, 1u, 0u, 0u, 0xC0000000u}) vs.push_back(w);
    const auto dv = decode_list(vs);
    check(dv.uniform_blocks.size() == 1 && dv.uniform_blocks[0] == UniformBlockPacket{false, 1, 0x3000, 0x10},
          "S7 VS block 1");

    Words misaligned;  // 0x250 + 3 is not a block start
    misaligned.push_back(type3(0x6D, 1 + 7));
    misaligned.push_back(0x250 + 3);
    for (int i = 0; i < 7; ++i) misaligned.push_back(0);
    check(decode_list(misaligned).uniform_blocks.empty(), "S7 misaligned group ignored");
    Words elsewhere;
    elsewhere.push_back(type3(0x6D, 1 + 7));
    elsewhere.push_back(0x100);
    for (int i = 0; i < 7; ++i) elsewhere.push_back(0);
    check(decode_list(elsewhere).uniform_blocks.empty(), "S7 foreign register range ignored");
    Words small;
    small.push_back(type3(0x6D, 3));  // cnt < 8: ignored
    small.push_back(0x250);
    small.push_back(1);
    small.push_back(2);
    check(decode_list(small).uniform_blocks.empty(), "S7 short resource packet ignored");
}

// Verbatim port of the pre-refactor runtime logic (gx2_runtime.cpp before the
// pm4 split) over host words, used as the golden reference.
struct RefObjects {
    std::vector<Words> vs, ps, fs;
};
RefObjects reference(const Words& list) {
    std::map<uint32_t, uint32_t> ctx;
    uint32_t pos = 0;
    const uint32_t bytes = static_cast<uint32_t>(list.size()) * 4;
    while (pos + 4 <= bytes) {
        const uint32_t w = list[pos / 4];
        const uint32_t type = w >> 30;
        if (type == 2) {
            pos += 4;
            continue;
        }
        const uint32_t cnt = ((w >> 16) & 0x3FFF) + 1;
        if (type == 0) {
            pos += 4 + cnt * 4;
            continue;
        }
        if (type != 3 || pos + 4 + cnt * 4 > bytes) break;
        const uint32_t op = (w >> 8) & 0xFF;
        if (op == 0x69 && cnt >= 2) {
            const uint32_t reg = list[pos / 4 + 1];
            for (uint32_t i = 1; i < cnt; ++i) ctx[reg + i - 1] = list[pos / 4 + 1 + i];
        }
        pos += 4 + cnt * 4;
    }
    const auto reg = [&](uint32_t r) -> uint32_t {
        const auto f = ctx.find(r);
        return f == ctx.end() ? 0 : f->second;
    };
    const auto run = [&](uint32_t first, uint32_t limit) -> uint32_t {
        uint32_t n = 0;
        while (n < limit && ctx.count(first + n)) ++n;
        return n;
    };
    RefObjects o;
    if (ctx.count(0x216)) {
        Words w(0x134 / 4, 0);
        w[0] = reg(0x216 + 4);
        w[1] = reg(0x2A1);
        w[2] = reg(0x1B1);
        const uint32_t n_out = run(0x185, 10);
        w[3] = n_out;
        for (uint32_t i = 0; i < n_out; ++i) w[4 + i] = reg(0x185 + i);
        w[0x38 / 4] = reg(0x207);
        const uint32_t n_sem = run(0xE0, 32);
        w[0x40 / 4] = n_sem;
        for (uint32_t i = 0; i < n_sem; ++i) w[0x44 / 4 + i] = reg(0xE0 + i);
        w[0xD0 / 4] = reg(0x217) << 3;
        w[0xD4 / 4] = reg(0x216) << 8;
        o.vs.push_back(w);
    }
    if (ctx.count(0x210)) {
        Words w(0xE8 / 4, 0);
        w[0] = reg(0x210 + 4);
        w[2] = reg(0x1B3);
        w[3] = reg(0x1B4);
        const uint32_t n_in = run(0x191, 32);
        w[4] = n_in;
        for (uint32_t i = 0; i < n_in; ++i) w[5 + i] = reg(0x191 + i);
        w[37] = reg(0x8F);
        w[38] = reg(0x1E8);
        w[39] = reg(0x203);
        w[40] = reg(0x1B6);
        w[0xA4 / 4] = reg(0x211) << 3;
        w[0xA8 / 4] = reg(0x210) << 8;
        o.ps.push_back(w);
    }
    if (ctx.count(0x225)) {
        Words w(0x20 / 4, 0);
        w[1] = reg(0x225 + 4);
        w[2] = reg(0x226) << 3;
        w[3] = reg(0x225) << 8;
        o.fs.push_back(w);
    }
    return o;
}

Words random_list(std::mt19937& rng) {
    Words dl;
    const auto chance = [&](int pct) { return static_cast<int>(rng() % 100) < pct; };
    const auto word = [&] { return static_cast<uint32_t>(rng()); };
    const auto run = [&](uint32_t first, uint32_t max_n) {
        Words v;
        const uint32_t n = 1 + rng() % max_n;
        for (uint32_t i = 0; i < n; ++i) v.push_back(word());
        set_regs(dl, first, v);
    };
    if (chance(60)) run(0x216, 5);
    if (chance(60)) run(0x210, 5);
    if (chance(30)) run(0x225, 2);
    if (chance(50)) run(0x2A1, 1);
    if (chance(50)) run(0x1B1, 1);
    if (chance(50)) run(0x185, 12);
    if (chance(50)) run(0x207, 1);
    if (chance(50)) run(0xE0, 35);
    if (chance(50)) run(0x1B3, 2);
    if (chance(50)) run(0x191, 34);
    if (chance(50)) run(0x08F, 1);
    if (chance(50)) run(0x1E8, 1);
    if (chance(50)) run(0x203, 1);
    if (chance(50)) run(0x1B6, 1);
    if (chance(20)) dl.push_back(0x80000000u);
    if (chance(10)) dl.push_back(type3(0x10, 1)), dl.push_back(0);
    return dl;
}

void S8_golden_against_the_old_logic() {
    std::mt19937 rng(0x5EED);
    for (int i = 0; i < 80; ++i) {
        const Words dl = random_list(rng);
        const auto want = reference(dl);
        const auto d = decode_list(dl);
        const auto vs = synth_vertex(d);
        const auto ps = synth_pixel(d);
        const auto fs = synth_fetch(d);
        check(vs.has_value() == !want.vs.empty() && ps.has_value() == !want.ps.empty() &&
                  fs.has_value() == !want.fs.empty(),
              "S8 same set of objects");
        if (vs) check(vs->words == want.vs[0], "S8 vertex words identical");
        if (ps) check(ps->words == want.ps[0], "S8 pixel words identical");
        if (fs) check(fs->words == want.fs[0], "S8 fetch words identical");
    }
}

void S9_blend_regs() {
    Words dl;
    set_regs(dl, 0x1E0, {0x11});
    set_regs(dl, 0x08E, {0x33});
    auto b = blend_regs(decode_list(dl));
    check(b.valid == 5 && b.color_control == 0x11 && b.target_mask == 0x33 && b.blend_control == 0,
          "S9 valid mask 0b101");
    Words all;
    set_regs(all, 0x202, {0x22});
    set_regs(all, 0x1E0, {0x1});
    set_regs(all, 0x08E, {0x3});
    check(blend_regs(decode_list(all)).valid == 7, "S9 all three valid");
    check(blend_regs(decode_list(vs_list())).valid == 0, "S9 none valid");
}

void S10_endianness() {
    const Words dl = vs_list();
    std::vector<uint8_t> be;
    for (const uint32_t w : dl) {
        be.push_back(static_cast<uint8_t>(w >> 24));
        be.push_back(static_cast<uint8_t>(w >> 16));
        be.push_back(static_cast<uint8_t>(w >> 8));
        be.push_back(static_cast<uint8_t>(w));
    }
    check(words_from_be_bytes(be) == dl, "S10 BE file bytes load to the host words");
    be.push_back(0xAA);  // trailing partial word dropped
    check(words_from_be_bytes(be) == dl, "S10 partial trailing word dropped");
    const auto a = synth_vertex(decode_list(words_from_be_bytes(be)));
    const auto b = synth_vertex(decode_list(dl));
    check(a && b && a->words == b->words, "S10 identical synthesis from bytes and words");
}

void S11_edge_cases() {
    check(decode_list({}).ctx.empty() && !decode_list({}).bad, "S11 empty list");
    Words dl;
    dl.push_back(type3(0x69, 1));  // SET_CONTEXT_REG with cnt 1 (< 2): ignored
    dl.push_back(0x216);
    check(decode_list(dl).ctx.empty(), "S11 one-word SET_CONTEXT_REG ignored");
    Words other;
    other.push_back(type3(0x46, 2));
    other.push_back(1);
    other.push_back(2);
    set_regs(other, 0x1B1, {9});
    check(decode_list(other).reg(0x1B1) == 9, "S11 unknown opcode skipped");
    Words later;
    set_regs(later, 0x1B1, {1});
    set_regs(later, 0x1B1, {2});
    check(decode_list(later).reg(0x1B1) == 2, "S11 later writes win");
}

}  // namespace

int main() {
    S1_vertex_words();
    S2_pixel_words();
    S3_fetch_words();
    S4_filler_and_type0();
    S5_truncated_packet();
    S6_run_stops_at_gap();
    S7_uniform_blocks();
    S8_golden_against_the_old_logic();
    S9_blend_regs();
    S10_endianness();
    S11_edge_cases();
    std::printf("pm4_shader_test: %d checks passed\n", g_checks);
    return 0;
}
