// FSHA reader on synthetic archives built by tests/support/fsha_builder.h.
#include "runtime/nw4f_bfsha.h"
#include "runtime/pm4_shader.h"
#include "support/fsha_builder.h"
#include "test_support.h"

#include <cstdio>

namespace {
using namespace nwii::runtime;
using namespace fsha;

int g_checks = 0;
void check(bool ok, const char* msg) {
    ++g_checks;
    test::require(ok, msg);
}

Spec minimal() {
    Spec s;
    s.stages.push_back({2, vs_dl(2), program(2, 1)});
    s.stages.push_back({5, ps_dl(3), program(3, 2)});
    s.programs.push_back({0, 1});
    return s;
}

void P1_minimal_archive() {
    const auto r = nw4f::parse_bfsha(build(minimal()));
    check(r.archive.has_value(), "P1 minimal archive parses");
    const auto& a = *r.archive;
    check(a.stages.size() == 2 && a.programs.size() == 1, "P1 one VS, one PS, one program");
    check(a.stages[0].kind == nw4f::StageKind::vertex && a.stages[1].kind == nw4f::StageKind::pixel,
          "P1 stage kinds");
    check(a.stages[0].program == program(2, 1) && a.stages[1].program == program(3, 2),
          "P1 program bytes and sizes");
    check(a.stages[0].dl_words == vs_dl(2) && a.stages[1].dl_words == ps_dl(3),
          "P1 display lists exact (trailing padding dropped)");
    check(a.programs[0].vertex == 0 && a.programs[0].pixel == 1, "P1 program pairs VS 0 with PS 1");
    check(a.version[0] == 3 && a.version[1] == 5 && a.version[3] == 4, "P1 version recorded");
}

void P2_multiple_programs() {
    Spec s;
    for (uint8_t i = 0; i < 3; ++i) s.stages.push_back({2, vs_dl(2 + i), program(2 + i, i)});
    for (uint8_t i = 0; i < 4; ++i) s.stages.push_back({5, ps_dl(2 + i), program(2 + i, 10 + i)});
    s.programs = {{0, 3}, {1, 4}, {2, 5}, {2, 6}};
    const auto r = nw4f::parse_bfsha(build(s));
    check(r.archive.has_value(), "P2 multi-program archive parses");
    const auto& a = *r.archive;
    check(a.programs.size() == 4, "P2 four programs");
    check(a.programs[3].vertex == 2 && a.programs[3].pixel == 6, "P2 indices resolve to stages");
    check(a.stages[a.programs[1].pixel].program == program(3, 11), "P2 PS program of program 1");
}

void P3_shared_vertex_stage() {
    Spec s;
    s.stages.push_back({2, vs_dl(2), program(2, 1)});
    s.stages.push_back({5, ps_dl(2), program(2, 2)});
    s.stages.push_back({5, ps_dl(3), program(3, 3)});
    s.programs = {{0, 1}, {0, 2}};
    const auto a = *nw4f::parse_bfsha(build(s)).archive;
    check(a.count(nw4f::StageKind::vertex) == 1 && a.programs.size() == 2 &&
              a.programs[0].vertex == a.programs[1].vertex,
          "P3 two programs share one VS stage");
}

void P4_bad_magic() {
    auto b = build(minimal());
    b[0] = 'X';
    const auto r = nw4f::parse_bfsha(b);
    check(!r.archive && r.error.find("magic") != std::string::npos, "P4 bad magic");
    check(!nw4f::parse_bfsha({}).archive, "P4 empty file");
}

void P5_unsupported_version() {
    Spec s = minimal();
    s.version[0] = 4;
    s.version[1] = 0;
    const auto r = nw4f::parse_bfsha(build(s));
    check(!r.archive && r.error.find("4.0") != std::string::npos, "P5 version 4.0 reported");
    s.version[0] = 3;
    s.version[1] = 4;
    check(!nw4f::parse_bfsha(build(s)).archive, "P5 version 3.4 not accepted");
}

void P6_little_endian_bom() {
    Spec s = minimal();
    s.bom = 0xFFFE;
    const auto r = nw4f::parse_bfsha(build(s));
    check(!r.archive && r.error.find("little-endian") != std::string::npos,
          "P6 little-endian BOM is an explicit error");
    s.bom = 0x1234;
    check(!nw4f::parse_bfsha(build(s)).archive, "P6 garbage BOM rejected");
}

void P7_truncation() {
    const auto full = build(minimal());
    for (size_t cut = 0; cut < full.size(); cut += 16) {
        const auto r = nw4f::parse_bfsha(std::span<const uint8_t>(full).first(cut));
        check(!r.archive, "P7 truncated archive rejected (declared size mismatch)");
    }
    // truncated with a patched size field: must not crash, may find fewer stages
    for (size_t cut = 0x28; cut < full.size(); cut += 16) {
        auto t = std::vector<uint8_t>(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(cut));
        put32(t, 0x0C, static_cast<uint32_t>(t.size()));
        const auto r = nw4f::parse_bfsha(t);
        check(!r.archive || r.archive->stages.size() <= 2, "P7 patched-size truncation survives");
    }
}

void P8_offsets_outside_file() {
    Spec s;
    s.stages.push_back({2, vs_dl(2), program(2, 1)});
    s.stages.push_back({5, ps_dl(2), program(2, 2)});
    s.stages.push_back({5, ps_dl(3), program(3, 3)});
    s.programs = {{0, 1}, {0, 2}};
    auto b = build(s);
    // find the record of stage 2 (third record) and break its DL offset
    const auto good = *nw4f::parse_bfsha(b).archive;
    const size_t rec = good.stages[2].record_offset;
    put32(b, rec + 0x14, 0x7FFFFFF0u);  // far outside
    const auto r = nw4f::parse_bfsha(b);
    check(r.archive && r.archive->stages.size() == 2, "P8 record with a wild DL offset skipped");
    put32(b, rec + 0x14, 0xFFFFFF00u);  // negative before the start
    check(nw4f::parse_bfsha(b).archive->stages.size() == 2, "P8 negative offset skipped");
    // program pointing past the end
    auto c = build(s);
    put32(c, rec + 0x10, 0x00FFFFF0u);
    check(nw4f::parse_bfsha(c).archive->stages.size() == 2, "P8 wild program offset skipped");
    // only one stage and it is broken -> clean error
    Spec one;
    one.stages.push_back({2, vs_dl(2), program(2, 1)});
    one.programs = {{0, -1}};
    auto d = build(one);
    const size_t r0 = nw4f::parse_bfsha(d).archive->stages[0].record_offset;
    put32(d, r0 + 0x14, 0x7FFFFFF0u);
    const auto e = nw4f::parse_bfsha(d);
    check(!e.archive && !e.error.empty(), "P8 no valid stage -> error");
}

void P9_vertex_only_archive() {
    Spec s;
    s.stages.push_back({2, vs_dl(2), program(2, 1)});
    s.stages.push_back({2, vs_dl(3), program(3, 2)});
    s.programs = {{0, -1}, {1, -1}};
    const auto a = *nw4f::parse_bfsha(build(s)).archive;
    check(a.vertex_only() && a.count(nw4f::StageKind::pixel) == 0, "P9 stream-out style archive is vertex-only");
    check(a.programs.size() == 2 && a.programs[0].pixel == -1, "P9 programs without PS");
    check(!nw4f::parse_bfsha(build(minimal())).archive->vertex_only(), "P9 normal archive is not vertex-only");
}

void P10_program_size_rules() {
    Spec s = minimal();
    s.stages[0].program.resize(13);  // not a multiple of 8
    check(nw4f::parse_bfsha(build(s)).archive->stages.size() == 1, "P10 size not multiple of 8 -> stage skipped");
    s = minimal();
    s.stages[0].program.clear();
    check(nw4f::parse_bfsha(build(s)).archive->stages.size() == 1, "P10 zero size -> stage skipped");
    s = minimal();
    s.stages[0].program.assign(0x10008, 1);
    check(nw4f::parse_bfsha(build(s)).archive->stages.size() == 1, "P10 oversize program skipped");
}

void P11_per_kind_counts() {
    Spec s;
    for (uint8_t i = 0; i < 3; ++i) s.stages.push_back({2, vs_dl(2 + i), program(2 + i, i)});
    for (uint8_t i = 0; i < 5; ++i) s.stages.push_back({5, ps_dl(2 + i), program(2 + i, 20 + i)});
    s.programs = {{0, 3}, {1, 4}, {2, 5}, {2, 6}, {0, 7}};
    const auto a = *nw4f::parse_bfsha(build(s)).archive;
    check(a.count(nw4f::StageKind::vertex) == 3 && a.count(nw4f::StageKind::pixel) == 5 &&
              a.count(nw4f::StageKind::other) == 0,
          "P11 reports exactly 3 VS + 5 PS");
}

void P12_strings() {
    Spec s = minimal();
    s.name = "basic";
    s.source = "Q:/MyProject/base/Graphics/Shaders/basic/basic.fsdb";
    const auto a = *nw4f::parse_bfsha(build(s)).archive;
    check(a.name == "basic" && a.source_path == s.source, "P12 name and source path strings");
    // a wild string offset is a warning, not an error
    auto b = build(s);
    put32(b, 0x14, 0x7FFFFFF0u);
    const auto r = nw4f::parse_bfsha(b);
    check(r.archive && r.archive->name.empty() && !r.warnings.empty(), "P12 bad string offset -> warning");
}

void P13_self_referencing_offsets() {
    Spec s = minimal();
    auto b = build(s);
    const auto a = *nw4f::parse_bfsha(b).archive;
    const size_t rec = a.stages[1].record_offset;
    put32(b, rec + 0x10, 0);  // program offset points at the offset field itself
    put32(b, rec + 0x14, 0);  // display list at the record: not a type-3 packet
    const auto r = nw4f::parse_bfsha(b);  // must terminate
    check(r.archive.has_value() && r.archive->stages.size() == 1, "P13 self-referencing record skipped");
}

void P14_unaligned_program() {
    Spec s = minimal();
    auto b = build(s);
    // move: shift program of stage 0 by 4 bytes inside the zero padding
    const auto a = *nw4f::parse_bfsha(b).archive;
    const size_t rec = a.stages[0].record_offset;
    const int32_t rel = static_cast<int32_t>(b[rec + 0x10] << 24 | b[rec + 0x11] << 16 |
                                             b[rec + 0x12] << 8 | b[rec + 0x13]);
    const size_t prog_at = rec + 0x10 + static_cast<size_t>(rel);
    std::vector<uint8_t> prog(b.begin() + static_cast<std::ptrdiff_t>(prog_at),
                              b.begin() + static_cast<std::ptrdiff_t>(prog_at + 16));
    // the stage-1 program follows at the next 0x100 boundary; shift ours by 4
    for (size_t i = 0; i < 16; ++i) b[prog_at + 4 + i] = prog[i];
    put32(b, rec + 0x10, static_cast<uint32_t>(rel + 4));
    const auto r = nw4f::parse_bfsha(b);
    check(r.archive && r.archive->stages[0].program ==
                           std::vector<uint8_t>(prog.begin(), prog.end()),
          "P14 program not 0x100-aligned is read from its offset");
}

void P15_stage_tags_and_second_byte() {
    Spec s = minimal();
    s.stages.push_back({3, vs_dl(2), program(2, 9)});  // unknown tag
    const auto a = *nw4f::parse_bfsha(build(s)).archive;
    check(a.count(nw4f::StageKind::other) == 1, "P15 unknown tag counted as other stage");
    Spec t = minimal();
    t.stages[0].second_byte = 0;  // the real archives contain both 0 and 1
    check(nw4f::parse_bfsha(build(t)).archive->stages.size() == 2, "P15 second byte 0 accepted");
    t.stages[0].second_byte = 2;
    check(nw4f::parse_bfsha(build(t)).archive->stages.size() == 1, "P15 second byte 2 rejected");
}

void P18_program_tail() {
    const auto a = *nw4f::parse_bfsha(build(minimal())).archive;
    check(a.stages[0].tail.size() == nw4f::kProgramTail || a.stages[0].tail.size() > 0,
          "P18 bytes after the record's program are exposed as the tail");
    Spec s;
    s.stages.push_back({2, vs_dl(2), program(2, 1)});
    s.programs = {{0, -1}};
    const auto b = *nw4f::parse_bfsha(build(s)).archive;
    check(b.stages[0].tail.empty(), "P18 program at the very end of the file has no tail");
}

void P16_lz_wrapped_roundtrip() {
    const auto raw = build(minimal());
    const auto wrapped = lz11_wrap(raw);
    const auto un = lz::decompress_wrapped(wrapped);
    check(un && *un == raw, "P16 literal LZ11 wrapper round trip");
    check(nw4f::parse_bfsha(*un).archive.has_value(), "P16 archive parses after decompression");
}

void P17_display_list_walk() {
    // a list followed by non-zero junk that is not a type-3 header
    Spec s = minimal();
    s.stages[0].dl.push_back(0x12345678u);  // type 0 -> ends the list
    const auto a = *nw4f::parse_bfsha(build(s)).archive;
    check(a.stages[0].dl_words == vs_dl(2), "P17 list ends at the first non type-3 word");
    // synthesis from the parsed list works end to end
    const auto d = pm4::decode_list(a.stages[0].dl_words);
    check(pm4::synth_vertex(d).has_value() && pm4::synth_vertex(d)->program_size() == 16,
          "P17 parsed list feeds the shared synthesis");
}

}  // namespace

int main() {
    P1_minimal_archive();
    P2_multiple_programs();
    P3_shared_vertex_stage();
    P4_bad_magic();
    P5_unsupported_version();
    P6_little_endian_bom();
    P7_truncation();
    P8_offsets_outside_file();
    P9_vertex_only_archive();
    P10_program_size_rules();
    P11_per_kind_counts();
    P12_strings();
    P13_self_referencing_offsets();
    P14_unaligned_program();
    P15_stage_tags_and_second_byte();
    P16_lz_wrapped_roundtrip();
    P17_display_list_walk();
    P18_program_tail();
    std::printf("nw4f_bfsha_test: %d checks passed\n", g_checks);
    return 0;
}
