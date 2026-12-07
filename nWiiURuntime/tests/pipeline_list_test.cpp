// pmprep: pipeline list / extended journal / stage index / signatures tests
// (synthetic data only, no GPU, no game).
#include "runtime/gx2_format.h"
#include "runtime/pipeline_list.h"
#include "runtime/compile_progress.h"
#include "test_support.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <set>

namespace {
using namespace nwii::runtime;
using namespace nwii::runtime::shcache;

PipelineRecord rec(uint64_t hash, uint32_t blend = 0x80000000u, uint64_t fmt = 0,
                   uint64_t raster = 0, uint64_t key = 1) {
    PipelineRecord r;
    r.key = {key, key + 100};
    r.pipeline_hash = hash;
    r.blend_word = blend;
    r.streams = {{0, 30, 8}, {1, 31, 16}};
    r.format_pack = fmt;
    r.raster_key = raster;
    return r;
}

void test_record_ext_roundtrip() {
    auto r = rec(7, 3, 0x0300000000000041ull, (1ull << 63) | 5);
    r.vs_id = {11, 12};
    r.ps_id = {13, 14};
    const auto bytes = serialize_record_ext(r);
    PipelineRecord back;
    test::require(parse_record_ext(bytes, back) && back == r, "ext record round-trips");
    for (size_t cut : {size_t{0}, size_t{10}, bytes.size() - 1}) {
        PipelineRecord x;
        test::require(!parse_record_ext(std::span<const uint8_t>(bytes).first(cut), x),
                      "truncated ext record rejected");
    }
    auto extra = bytes;
    extra.push_back(1);
    PipelineRecord y;
    test::require(!parse_record_ext(extra, y), "trailing byte rejected");
}

void test_record_mrt_tail_and_legacy_compat() {
    auto r = rec(9, 5, 0x41, (1ull << 63) | 3);
    r.mrt_masks = 0x00F0u;
    r.mrt_blend = {1, 2, 3, 4, 5, 6, 7};
    PipelineRecord back;
    test::require(parse_record_ext(serialize_record_ext(r), back) && back == r &&
                      back.mrt_masks == 0x00F0u && back.mrt_blend[6] == 7,
                  "mrt masks/blend round-trip");
    auto q = r;
    q.mrt_masks = 0;
    test::require(!same_pipeline(r, q), "mrt masks are part of the pipeline identity");
    q = r;
    q.mrt_blend[3] = 99;
    test::require(!same_pipeline(r, q), "mrt blend words are part of the pipeline identity");
    // pre-wwhd7 ext payload (no mrt tail) still parses, mrt fields zero
    auto bytes = serialize_record_ext(r);
    bytes.resize(bytes.size() - 8 * 4);
    PipelineRecord old;
    test::require(parse_record_ext(bytes, old) && old.mrt_masks == 0 &&
                      old.mrt_blend == std::array<uint32_t, 7>{} &&
                      old.pipeline_hash == r.pipeline_hash && old.raster_key == r.raster_key,
                  "legacy ext record parses with zero mrt fields");
    // journal keeps records that differ only in mrt state
    test::TempDir tmp;
    PipelineJournal ext(tmp.path() / "pipelines2.nwj", true);
    test::require(ext.append(r) && ext.append(q) && !ext.append(r), "mrt variants journal separately");
}

void test_ext_journal_separate_and_legacy_untouched() {
    test::TempDir tmp;
    PipelineJournal legacy(tmp.path() / "pipelines.nwj");
    PipelineJournal ext(tmp.path() / "pipelines2.nwj", true);
    test::require(legacy.append(rec(1)), "legacy append");
    auto r = rec(2, 3, 0x41, (1ull << 63) | 9);
    r.vs_id = {1, 2};
    test::require(ext.append(r) && !ext.append(r), "ext append dedupes");
    PipelineJournal legacy2(tmp.path() / "pipelines.nwj");
    PipelineJournal ext2(tmp.path() / "pipelines2.nwj", true);
    uint64_t dropped = 99;
    test::require(legacy2.read(&dropped).size() == 1 && dropped == 0, "legacy journal intact");
    const auto got = ext2.read(&dropped);
    test::require(got.size() == 1 && got[0] == r && dropped == 0, "ext journal reads back");
    // a legacy reader pointed at the ext file must not be fooled (different magic)
    PipelineJournal wrong(tmp.path() / "pipelines2.nwj", false);
    test::require(wrong.read(&dropped).empty() && dropped != 0, "magic differs between layouts");
    // truncated tail of the ext journal is dropped, earlier records kept
    {
        std::ofstream f(tmp.path() / "pipelines2.nwj", std::ios::binary | std::ios::app);
        f.write("NWJ2garbage", 11);
    }
    PipelineJournal ext3(tmp.path() / "pipelines2.nwj", true);
    test::require(ext3.read(&dropped).size() == 1 && dropped == 11, "damaged ext tail dropped");
}

void test_merge_dedup() {
    auto a1 = rec(1), a2 = rec(2);
    auto a1_ids = rec(1);
    a1_ids.vs_id = {5, 6};
    a1_ids.ps_id = {7, 8};
    auto r1 = rec(1, 0x80000000u, 0, (1ull << 63) | 1);          // raster variant
    auto f1 = rec(1, 0x80000000u, 0x41, 0);                      // format variant
    auto b1 = rec(1, 0x00000000u);                               // blend variant
    auto k1 = rec(1, 0x80000000u, 0, 0, 2);                      // same pipeline, other translator stamp
    const auto merged = plist::merge({{a1, a2}, {a1_ids, r1}, {f1, b1, k1, a2}});
    test::require(merged.size() == 5, "five distinct pipelines (a translation key alone is not a new one)");
    test::require(merged[0].key == a1.key, "the first translation key is kept");
    test::require(merged[1].pipeline_hash == 2, "first occurrence order kept");
    test::require(merged[0].vs_id == ShaderKey{5, 6} && merged[0].ps_id == ShaderKey{7, 8},
                  "later duplicate fills the ids");
    test::require(plist::merge({}).empty() && plist::merge({{}, {}}).empty(), "empty merge");
}

// review-shader: the harvest merge output does not depend on the argument order
void test_merge_canonical_order_independent() {
    auto a = rec(1), a_k = rec(1, 0x80000000u, 0, 0, 7);       // same pipeline, other translator stamp
    a_k.vs_id = {5, 6};
    a_k.ps_id = {7, 8};
    const auto b = rec(2, 5), c = rec(3, 0x80000000u, 0x41), d = rec(4);
    auto b_fresh = b;
    b_fresh.vs_id = {50, 51};
    b_fresh.ps_id = {52, 53};
    b_fresh.ps_full = {54, 55};
    auto b_old = b;
    b_old.vs_id = {90, 91};
    b_old.ps_id = {92, 93};
    b_old.ps_full = {94, 95};
    auto c_old = c;  // fresh copy has no ids: the list's ids fill it
    c_old.vs_id = {60, 61};
    c_old.ps_id = {62, 63};
    using Src = std::vector<std::vector<PipelineRecord>>;
    const auto bytes = [](const Src& fresh, const Src& older) {
        return plist::serialize_list(plist::merge_canonical(fresh, older), {true, true});
    };
    const auto want = bytes({{a, b_fresh}, {c, a_k}}, {{b_old, d}, {c_old}});
    test::require(want == bytes({{c, a_k}, {b_fresh, a}}, {{c_old}, {d, b_old}}) &&
                      want == bytes({{a_k}, {c}, {b_fresh, a}}, {{d}, {c_old, b_old}}) &&
                      want == bytes({{b_fresh, c, a_k, a}}, {{c_old, b_old, d}}),
                  "canonical merge: same records in any order give the same bytes");
    test::require(plist::serialize_list(plist::merge({{a, b_fresh}, {c, a_k}, {b_old, d}, {c_old}}), {true, true}) !=
                      plist::serialize_list(plist::merge({{c, a_k}, {b_fresh, a}, {d, b_old}, {c_old}}), {true, true}),
                  "(plain merge keeps first-seen order, which is why the harvest does not use it)");
    std::vector<PipelineRecord> back;
    test::require(plist::parse_list(want, back).empty() && back.size() == 4, "four pipelines");
    const auto find = [&](uint64_t h) {
        for (const auto& r : back)
            if (r.pipeline_hash == h) return r;
        return PipelineRecord{};
    };
    test::require(find(2).vs_id == ShaderKey{50, 51} && find(2).ps_full == ShaderKey{54, 55},
                  "a fresh cache dir wins the ids over an --add list");
    test::require(find(3).vs_id == ShaderKey{60, 61}, "a list fills ids the fresh record lacks");
    test::require(find(1).vs_id == ShaderKey{5, 6} && find(4).pipeline_hash == 4,
                  "ids from any duplicate, list-only records kept");
    for (size_t i = 1; i < back.size(); ++i) {
        auto x = back[i - 1], y = back[i];
        for (auto* r : {&x, &y}) { r->vs_id = r->ps_id = r->ps_full = r->key = {}; r->ps_cube = 0; }
        test::require(serialize_record_ext(x) < serialize_record_ext(y), "sorted by merge identity");
    }
    test::require(plist::merge_canonical({}, {}).empty(), "empty canonical merge");
}

void test_canonical_signatures() {
    LatteVertexInput v;
    v.semantic = 2; v.buffer = 1; v.offset = 4; v.data_format = 30; v.num_format = 1; v.dst_sel = {0, 1, 2, 3};
    auto v_off = v;
    v_off.offset = 12;  // same fetch signature (semantic, components, swizzle), other layout
    auto v_sem = v;
    v_sem.semantic = 3;
    std::vector<plist::SigRecord> s(4);
    s[0].vs_program = {1, 2};
    s[0].inputs = {v_off};
    s[1].vs_program = {1, 2};
    s[1].inputs = {v};
    s[2].vs_program = {1, 2};
    s[2].inputs = {v_sem};
    s[3].vs_program = {0, 9};
    s[3].inputs = {v};
    const auto one = plist::canonical_signatures(s);
    std::vector<plist::SigRecord> rev(s.rbegin(), s.rend());
    test::require(one.size() == 3, "one record per (program, signature)");
    test::require(plist::serialize_signatures(one) == plist::serialize_signatures(plist::canonical_signatures(rev)),
                  "signature merge: input order does not change the bytes");
    test::require(plist::canonical_signatures({}).empty(), "empty signature set");
}

void test_gates() {
    const auto legacy = rec(1), ras = rec(2, 1, 0, (1ull << 63) | 1), fmt = rec(3, 1, 0x41, 0),
               both = rec(4, 1, 0x41, (1ull << 63) | 1);
    const std::vector<PipelineRecord> all{legacy, ras, fmt, both};
    test::require(plist::filter(all, {false, false}).size() == 1, "gates off: legacy only");
    test::require(plist::filter(all, {true, false}).size() == 2, "raster gate");
    test::require(plist::filter(all, {false, true}).size() == 2, "formats gate");
    test::require(plist::filter(all, {true, true}).size() == 4, "both gates");
    test::require(plist::parse_gates("raster,formats") == plist::Gates{true, true} &&
                      plist::parse_gates("all") == plist::Gates{true, true} &&
                      plist::parse_gates("none") == plist::Gates{} &&
                      plist::parse_gates("") == plist::Gates{} &&
                      plist::parse_gates("raster") == plist::Gates{true, false},
                  "gate parsing");
    test::require(!plist::parse_gates("raster,bogus").has_value(), "unknown gate refused");
    test::require(plist::Gates::from_bits(plist::Gates{true, false}.bits()) == plist::Gates{true, false},
                  "gate bits round-trip");
    setenv("NWIIU_RASTER_STATE", "1", 1);
    setenv("NWIIU_RT_FORMATS", "0", 1);
    test::require(plist::gates_from_env() == plist::Gates{true, false}, "gates from env");
    unsetenv("NWIIU_RASTER_STATE");
    unsetenv("NWIIU_RT_FORMATS");
    test::require(plist::gates_from_env() == plist::Gates{}, "gates default off");
}

void test_list_file_and_versioning() {
    std::vector<PipelineRecord> recs{rec(1), rec(2, 3, 0x41, (1ull << 63) | 2)};
    recs[1].vs_id = {9, 9};
    const auto bytes = plist::serialize_list(recs, {true, false});
    std::vector<PipelineRecord> back;
    plist::ListInfo info;
    test::require(plist::parse_list(bytes, back, &info).empty() && back == recs, "list round-trips");
    test::require(info.count == 2 && info.gate_bits == 1 && info.list_version == plist::kListVersion &&
                      info.key_version == plist::kPipelineKeyVersion,
                  "list header");
    // each version field invalidates the whole list
    for (size_t off : {size_t{4}, size_t{8}, size_t{12}}) {
        auto bad = bytes;
        bad[off] ^= 0x7F;
        std::vector<PipelineRecord> out{rec(99)};
        const auto why = plist::parse_list(bad, out, nullptr);
        test::require(!why.empty() && out.size() == 1 && out[0].pipeline_hash == 99,
                      "version mismatch refused and output untouched");
    }
    {
        auto bad = bytes;
        bad[0] ^= 1;
        std::vector<PipelineRecord> out;
        test::require(!plist::parse_list(bad, out).empty(), "wrong magic refused");
    }
    for (size_t cut : {size_t{0}, size_t{5}, size_t{20}, bytes.size() - 1}) {
        std::vector<PipelineRecord> out;
        test::require(!plist::parse_list(std::span<const uint8_t>(bytes).first(cut), out).empty(),
                      "truncated list refused");
    }
    {
        auto bad = bytes;
        bad.back() ^= 1;
        std::vector<PipelineRecord> out;
        test::require(plist::parse_list(bad, out).find("checksum") != std::string::npos,
                      "damaged body refused by checksum");
    }
    {
        auto bad = bytes;
        bad.push_back(0);
        std::vector<PipelineRecord> out;
        test::require(!plist::parse_list(bad, out).empty(), "trailing bytes refused");
    }
    test::TempDir tmp;
    test::require(plist::write_list(tmp.path() / "x" / "pm.nwpl", recs, {}), "list written atomically");
    std::vector<PipelineRecord> file_back;
    test::require(plist::read_list(tmp.path() / "x" / "pm.nwpl", file_back).empty() &&
                      file_back == recs,
                  "list file reads back");
    test::require(!plist::read_list(tmp.path() / "none", file_back).empty(), "missing list reported");
    test::require(plist::parse_list(plist::serialize_list({}, {}), file_back).empty() && file_back.empty(),
                  "empty list valid");
}

void test_stage_index() {
    plist::StageIndex idx;
    idx.set_ps({1, 2}, {3, 4});
    idx.set_vs({5, 6}, {7, 8});
    idx.set_vs({5, 6}, {9, 10});  // later wins
    const auto text = idx.serialize("stampA");
    plist::StageIndex back;
    test::require(back.parse(text, "stampA") && back.size() == 2, "index parses");
    test::require(back.ps({1, 2}) == std::optional<ShaderKey>(ShaderKey{3, 4}) &&
                      back.vs({5, 6}) == std::optional<ShaderKey>(ShaderKey{9, 10}),
                  "index lookup");
    test::require(!back.ps({9, 9}).has_value(), "unknown id misses");
    plist::StageIndex other;
    test::require(!other.parse(text, "stampB") && other.size() == 0, "other translator stamp refused");
    test::require(!other.parse("NWSI 1 stampA\nP zz\n", "stampA") && other.size() == 0, "garbage refused");
    test::require(!other.parse("", "stampA"), "empty text refused");
    test::TempDir tmp;
    test::require(idx.save(plist::StageIndex::path(tmp.path()), "s") &&
                      other.load(plist::StageIndex::path(tmp.path()), "s") && other.size() == 2,
                  "index file round-trips");
}

void test_stage_index_stamp_and_vs_ids() {
    plist::StageIndex idx;
    idx.set_ps({1, 2}, {3, 4});
    idx.set_vs({5, 6}, {7, 8});
    idx.set_vs({9, 1}, {7, 8});
    const auto text = idx.serialize("stamp with spaces");
    test::require(plist::StageIndex::stamp_of(text) == std::optional<std::string>("stamp with spaces"),
                  "index stamp read from the header");
    test::require(!plist::StageIndex::stamp_of("NWSX 1 a\n").has_value() && !plist::StageIndex::stamp_of("").has_value(),
                  "non-index text has no stamp");
    plist::StageIndex back;
    test::require(back.parse(text, *plist::StageIndex::stamp_of(text)), "index parses with its own stamp");
    const auto ids = back.vs_ids();
    test::require(ids.size() == 2 && std::set<ShaderKey>(ids.begin(), ids.end()) == std::set<ShaderKey>{{5, 6}, {9, 1}},
                  "vs ids are the V lines' stamp-free ids (not the P lines, not the stage keys)");
}

// Harvest check: variants missing from the scan's stage index are dropped with exactly the list records that
// need them; records of indexed ids (scanned or rebuilt variants) stay; other unresolved records are counted,
// dropped only on request; records without ids are never touched.
void test_check_variants() {
    const ShaderKey scanned{1, 1}, built_var{2, 2}, lost_var{3, 3}, lost_var2{4, 4}, orphan{5, 5}, ps{9, 9};
    const auto with_ids = [&](uint64_t hash, ShaderKey vs) {
        auto r = rec(hash);
        r.vs_id = vs;
        r.ps_id = ps;
        return r;
    };
    std::vector<PipelineRecord> list = {with_ids(1, scanned), with_ids(2, built_var), with_ids(3, lost_var),
                                        with_ids(4, lost_var), with_ids(5, orphan), with_ids(6, lost_var2),
                                        rec(7)};  // rec(7): legacy, no ids
    list[6].vs_id = lost_var;  // vs id but no ps id: the runtime cannot resolve it by ids either, not checked
    const std::vector<plist::VariantRecord> vars = {{built_var, {7, 7}, {{16, 8}}},
                                                    {lost_var, {7, 7}, {{16, 9}}},
                                                    {lost_var2, {8, 8}, {{0, 0x107}}}};
    const std::vector<ShaderKey> index = {scanned, built_var};

    auto l1 = list;
    auto v1 = vars;
    const auto c = plist::check_variants(l1, v1, index, false);
    test::require(c.variants_in == 3 && c.variants_dropped == 2 && v1.size() == 1 && v1[0].vs_id == built_var,
                  "check: the two variants the index lacks are dropped, the rebuilt one stays");
    test::require(c.records_in == 7 && c.records_checked == 6 && c.records_dropped_variant == 3 &&
                      c.records_unresolved == 1 && c.records_dropped_unresolved == 0 && l1.size() == 4,
                  "check: 3 dependent records dropped, the orphan kept and counted, legacy kept");
    std::set<uint64_t> kept;
    for (const auto& r : l1) kept.insert(r.pipeline_hash);
    test::require(kept == std::set<uint64_t>{1, 2, 5, 7}, "check: exactly the dependents of lost variants are gone");
    test::require(l1[0].pipeline_hash == 1 && l1[1].pipeline_hash == 2 && l1[2].pipeline_hash == 5 &&
                      l1[3].pipeline_hash == 7, "check: record order kept");
    size_t drop_lines = 0, keep_lines = 0;
    for (const auto& line : c.lines) {
        drop_lines += line.rfind("drop variant ", 0) == 0;
        keep_lines += line.rfind("keep unresolved vs " + orphan.hex(), 0) == 0;
    }
    test::require(drop_lines == 2 && keep_lines == 1 && c.lines.size() == 3, "check: one reason line per variant / id");
    test::require(c.lines[0].find(lost_var.hex()) != std::string::npos &&
                      c.lines[0].find("2 dependent list records dropped") != std::string::npos &&
                      c.lines[1].find("1 dependent list records dropped") != std::string::npos,
                  "check: the line names the variant and counts its records");

    auto l2 = list;
    auto v2 = vars;
    const auto d = plist::check_variants(l2, v2, index, true);
    test::require(d.records_dropped_unresolved == 1 && l2.size() == 3, "check: drop_unresolved also drops the orphan");

    auto l3 = list;
    auto v3 = vars;
    const auto e = plist::check_variants(l3, v3, {scanned, built_var, lost_var, lost_var2, orphan}, false);
    test::require(e.variants_dropped == 0 && e.records_dropped_variant == 0 && e.records_unresolved == 0 &&
                      l3 == list && v3 == vars && e.lines.empty(),
                  "check: a fully indexed list and variant file are left untouched");

    // with the first-launch PS catalog: PS resolves exactly like the runtime (match_ps on ps_full + cube)
    plist::PsCatalog cat;
    const std::vector<uint8_t> prog = {0x10, 0x20, 0x30, 0x40, 0, 0, 0, 0};
    const ShaderKey pid{0x51, 0x52};
    cat.by_id[pid].push_back({prog, {7, 8, 9}});
    const auto full_ok = ps_stage_full_id(prog, std::vector<uint32_t>{7, 8, 9}, 0x8000);
    // (no gate env here, so the full id hashes the program only: a patched program stands in for a register variant)
    const std::vector<uint8_t> patched = {0x10, 0x20, 0x30, 0x41, 0, 0, 0, 0};
    const auto full_var = ps_stage_full_id(patched, std::vector<uint32_t>{7, 8, 9}, 0x8000);
    test::require(!(full_ok == full_var), "check: another PS stage gives another ps_full");
    const auto ps_rec = [&](uint64_t hash, ShaderKey ps_id, ShaderKey full) {
        auto r = rec(hash);
        r.vs_id = scanned;
        r.ps_id = ps_id;
        r.ps_full = full;
        r.ps_cube = 0x8000;
        return r;
    };
    const std::vector<PipelineRecord> pl = {ps_rec(1, pid, full_ok), ps_rec(2, pid, full_var), ps_rec(3, pid, full_var),
                                            ps_rec(4, {0x61, 0x62}, full_ok), with_ids(5, scanned)};
    auto l4 = pl;
    auto v4 = std::vector<plist::VariantRecord>{};
    const auto f = plist::check_variants(l4, v4, index, false, &cat);
    test::require(f.records_unresolved_ps == 3 && f.records_unresolved == 0 && l4 == pl,
                  "check: 3 records whose ps_full no scanned register set gives are counted and kept");
    size_t reg_lines = 0, prog_lines = 0;
    for (const auto& line : f.lines) {
        reg_lines += line.find("full " + full_var.hex()) != std::string::npos &&
                     line.find("none of the program's 1 scanned register sets") != std::string::npos &&
                     line.find("2 list records") != std::string::npos;
        prog_lines += line.find("PS program not in the scanned dump") != std::string::npos;
    }
    test::require(reg_lines == 1 && prog_lines == 1 && f.lines.size() == 2, "check: one PS line per ps_full with its reason");
    auto l5 = pl;
    const auto g = plist::check_variants(l5, v4, index, true, &cat);
    test::require(g.records_dropped_unresolved == 3 && l5.size() == 2 && l5[0].pipeline_hash == 1 && l5[1].pipeline_hash == 5,
                  "check: drop_unresolved drops them; the resolving PS and the record without ps_full stay");
    auto l6 = pl;
    const auto h = plist::check_variants(l6, v4, index, false);
    test::require(h.records_unresolved_ps == 0 && h.lines.empty(), "check: no catalog, no PS check");
}

void test_ids() {
    const std::vector<uint8_t> p1{1, 2, 3, 4}, p2{1, 2, 3, 5};
    test::require(ps_stage_id(p1) == ps_stage_id(p1) && !(ps_stage_id(p1) == ps_stage_id(p2)),
                  "ps id follows the program");
    test::require(!(ps_stage_id(p1) == ps_stage_key(p1, "s")), "id differs from a stamped key");
    const std::vector<uint32_t> regs{0};
    const std::vector<VertexSigEntry> s1{{1, 4, {0, 1, 2, 3}}}, s2{{1, 3, {0, 1, 2, 3}}};
    test::require(vs_stage_id(p1, regs, s1) == vs_stage_id(p1, regs, s1) &&
                      !(vs_stage_id(p1, regs, s1) == vs_stage_id(p1, regs, s2)),
                  "vs id follows the signature");
    setenv("NWIIU_RASTER_STATE", "1", 1);
    const auto with_gate = ps_stage_id(p1);
    unsetenv("NWIIU_RASTER_STATE");
    test::require(with_gate == ps_stage_id(p1), "ids do not depend on gate env");
    test::require(program_id(p1) == program_id(p1) && !(program_id(p1) == program_id(p2)), "program id");
}

void test_signatures() {
    std::vector<plist::SigRecord> s(2);
    s[0].vs_program = {1, 2};
    LatteVertexInput v;
    v.semantic = 2; v.buffer = 1; v.offset = 4; v.data_format = 30; v.num_format = 1;
    v.is_signed = true; v.dst_sel = {0, 1, 2, 3}; v.endian = 2;
    s[0].inputs = {v, v};
    s[1].vs_program = {3, 4};
    const auto bytes = plist::serialize_signatures(s);
    std::vector<plist::SigRecord> back;
    test::require(plist::parse_signatures(bytes, back).empty() && back.size() == 2 &&
                      back[0].vs_program == s[0].vs_program && back[0].inputs.size() == 2 &&
                      back[0].inputs[1].offset == 4 && back[0].inputs[0].is_signed &&
                      back[1].inputs.empty(),
                  "signatures round-trip");
    auto bad = bytes;
    bad.back() ^= 1;
    test::require(!plist::parse_signatures(bad, back).empty() || bad.size() == 0, "damage refused");
    auto ver = bytes;
    ver[4] ^= 1;
    test::require(!plist::parse_signatures(ver, back).empty(), "version mismatch refused");
    test::require(!plist::parse_signatures(std::span<const uint8_t>(bytes).first(10), back).empty(),
                  "truncated refused");
    test::TempDir tmp;
    // a cache dir whose src/ blobs are unreadable contributes nothing
    test::require(plist::signatures_from_cache(tmp.path()).empty(), "empty cache dir has no signatures");
    // a program-free file: no vs/ps program bytes are in the format
    for (size_t i = 0; i + 4 <= bytes.size(); ++i) {
        test::require(!(bytes[i] == 0xDE && bytes[i + 1] == 0xAD), "no program bytes");
    }
}

void test_coverage() {
    const std::string log =
        "noise\n"
        "SHADER-LIVE pipeline 00000001deadbeef blend=80000000 ms=40\n"
        "SHADER-LIVE pipeline 0000000200000003 blend=00000001 ms=20 fmt=0000000000000041 raster=8000000000000005\n"
        "SHADER-LIVE pipeline 0000000200000003 blend=00000001 ms=20 fmt=0000000000000042 raster=8000000000000005\n"
        "SHADER-LIVE translate 000000000000000a000000000000000b stage_hits=0 ms=30\n"
        "SHADER-LIVE translate 000000000000000a000000000000000c stage_hits=0 ms=30\n"
        "SHADER-LIVE-SUMMARY stalls=5 stall_ms=10\n";
    const auto lines = plist::parse_live_lines(log);
    test::require(lines.size() == 5, "five live lines parsed (summary ignored)");
    test::require(lines[0].pipeline && lines[0].pipeline_hash == 0x00000001deadbeefull &&
                      lines[0].blend == 0x80000000u && !lines[0].has_full,
                  "old-format pipeline line");
    test::require(lines[1].has_full && lines[1].format_pack == 0x41 &&
                      lines[1].raster_key == 0x8000000000000005ull,
                  "full-key pipeline line");
    PipelineRecord a = rec(0x00000001deadbeefull, 0x80000000u);
    PipelineRecord b = rec(0x0000000200000003ull, 1, 0x41, 0x8000000000000005ull);
    PipelineRecord t;
    t.key = {0x0b, 0x0a};
    const auto c = plist::coverage(lines, {a, b, t});
    test::require(c.pipelines == 3 && c.pipelines_covered == 3, "base coverage by hash+blend");
    test::require(c.pipelines_exact == 2 && c.pipelines_exact_covered == 1,
                  "exact coverage tells the formats variants apart");
    test::require(c.translates == 2 && c.translates_covered == 1, "translate coverage by key");
    const auto none = plist::coverage(lines, {});
    test::require(none.pipelines_covered == 0 && none.translates_covered == 0, "empty list covers nothing");
}

void test_format_pack_inverse() {
    using F = HostFormat;
    test::require(unpack_host_format_pack(0).empty(), "pack 0 = legacy");
    for (const std::vector<F> set : {std::vector<F>{F::rgba16f}, std::vector<F>{F::r32f, F::rg16f},
                                     std::vector<F>{F::rgba8, F::rgba8, F::r11g11b10f, F::rgba32f}}) {
        const auto pack = host_format_pack(set.data(), set.size());
        const auto back = unpack_host_format_pack(pack);
        if (pack == 0) {
            test::require(back.empty(), "all-rgba8 single target = legacy pack");
        } else {
            test::require(back == set, "format pack round-trips");
        }
    }
}

LatteTranslation stub(const LatteShaderInput& in) {
    LatteTranslation t;
    t.vertex_spirv = {0x07230203u, static_cast<uint32_t>(in.vs_program.size())};
    t.fragment_spirv = {0x07230203u, static_cast<uint32_t>(in.ps_program.size())};
    return t;
}

LatteStage stage(uint32_t tag) {
    LatteStage s;
    s.spirv = {0x07230203u, tag};
    s.sampler_slots = {tag};
    return s;
}

void test_replay_records_and_stage_prewarm() {
    test::TempDir tmp, listdir;
    ShaderCache cache(tmp.path(), "s", &stub);
    // journals: one legacy, one ext with a raster pipeline
    cache.journal().append(rec(1));
    cache.journal_ext().append(rec(1));  // same pipeline in both journals
    cache.journal_ext().append(rec(2, 1, 0, (1ull << 63) | 1));
    unsetenv("NWIIU_PREWARM_LIST");
    unsetenv("NWIIU_RASTER_STATE");
    unsetenv("NWIIU_RT_FORMATS");
    std::string status;
    auto recs = cache.replay_records(&status);
    test::require(recs.size() == 1 && status.empty(), "gates off: raster pipeline not replayed");
    setenv("NWIIU_RASTER_STATE", "1", 1);
    recs = cache.replay_records(&status);
    test::require(recs.size() == 2, "raster gate on: both pipelines, journals deduped");
    unsetenv("NWIIU_RASTER_STATE");

    // a list from "another box": its entries have no tr/ or src/, only ids
    const ShaderKey vs_id{21, 22}, ps_id{23, 24};
    auto listed = rec(50, 1, 0, 0, 77);
    listed.vs_id = vs_id;
    listed.ps_id = ps_id;
    auto orphan = rec(51, 1, 0, 0, 78);  // no ids, no files: skipped
    const auto list_file = listdir.path() / "pm.nwpl";
    test::require(plist::write_list(list_file, {listed, orphan, rec(1)}, {}), "write list");
    setenv("NWIIU_PREWARM_LIST", list_file.c_str(), 1);
    recs = cache.replay_records(&status);
    test::require(recs.size() == 3 && status.find("list ok entries=3") != std::string::npos,
                  "list merged with journals (rec(1) deduped)");

    // stages + index as the scanner leaves them
    const ShaderKey vs_stage{31, 32}, ps_stage{33, 34};
    test::require(cache.disk().store_stage(vs_stage, stage(1)) &&
                      cache.disk().store_stage(ps_stage, stage(2)),
                  "stages stored");
    plist::StageIndex idx;
    idx.set_vs(vs_id, vs_stage);
    idx.set_ps(ps_id, ps_stage);
    test::require(idx.save(plist::StageIndex::path(tmp.path()), "s"), "index saved");

    std::mutex m;
    std::set<uint64_t> built;
    const auto result = cache.prewarm(
        [&](const PipelineRecord& r, const LatteTranslation& t) {
            test::require(t.vertex_spirv.size() == 2 && t.fragment_spirv.size() == 2,
                          "assembled translation has both stages");
            std::lock_guard l(m);
            built.insert(r.pipeline_hash);
            return true;
        },
        2);
    test::require(result.entries == 3, "three entries");
    test::require(built.count(50) == 1 && result.staged == 1, "list entry built from scan stages");
    test::require(built.count(51) == 0 && built.count(1) == 0 && result.skipped == 2,
                  "entries without any source are skipped, not built");
    test::require(result.built == 1 && result.failed == 0, "one pipeline built");

    // a refused list falls back to the journals and says why
    {
        auto bytes = plist::serialize_list({listed}, {});
        bytes[8] ^= 0x7F;  // key version
        std::ofstream f(list_file, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    }
    recs = cache.replay_records(&status);
    test::require(status.find("list refused") != std::string::npos && recs.size() == 1,
                  "a list with another key version is ignored, journals still replay");
    unsetenv("NWIIU_PREWARM_LIST");
    // a stage index of another translator stamp is not used
    ShaderCache other(tmp.path(), "other-stamp", &stub);
    setenv("NWIIU_PREWARM_LIST", list_file.c_str(), 1);
    unsetenv("NWIIU_PREWARM_LIST");
}

void test_note_pipeline_ext_records_full_key() {
    test::TempDir tmp;
    ShaderCache cache(tmp.path(), "s", &stub);
    std::vector<uint32_t> regs{1, 2};
    std::vector<uint8_t> vs{1, 2, 3, 4}, ps{5, 6, 7, 8}, fs{9};
    const auto t = cache.translate({regs, vs, regs, ps, fs});
    const StreamDesc s{0, 30, 8};
    cache.note_pipeline_ext(t, 99, 5, std::span(&s, 1), 0x41, (1ull << 63) | 3);
    cache.note_pipeline_ext(t, 99, 5, std::span(&s, 1), 0x41, (1ull << 63) | 3);
    cache.note_pipeline_ext(t, 99, 5, std::span(&s, 1), 0x41, (1ull << 63) | 4);
    const auto got = cache.journal_ext().read();
    test::require(got.size() == 2 && got[0].format_pack == 0x41 && got[0].raster_key == ((1ull << 63) | 3) &&
                      got[1].raster_key == ((1ull << 63) | 4),
                  "extended journal keeps format pack and raster word, dedupes exact repeats");
    test::require(cache.journal().read().empty(), "legacy journal untouched");
    ShaderCache ro(tmp.path(), "s", &stub, true);
    ro.note_pipeline_ext(t, 100, 5, std::span(&s, 1), 0, 0);
    test::require(cache.journal_ext().read().size() == 2, "read-only cache never journals");
}

// ---- tiered prewarm (NWIIU_SHADER_PREWARM_PRIORITY) ----

void test_priority_file_and_identity() {
    auto a = rec(7, 3, 0x41, (1ull << 63) | 5, 1);
    auto b = a;  // same pipeline seen by another build: other key, ids filled
    b.key = {900, 901};
    b.vs_id = {1, 2};
    b.ps_id = {3, 4};
    b.ps_full = {5, 6};
    b.ps_cube = 9;
    test::require(plist::record_identity(a) == plist::record_identity(b),
                  "identity ignores the translation key and the ids (merge identity)");
    test::require(plist::record_identity(a) != plist::record_identity(rec(8, 3, 0x41, (1ull << 63) | 5, 1)),
                  "another pipeline hash is another identity");
    auto c = a;
    c.raster_key ^= 1;
    test::require(plist::record_identity(a) != plist::record_identity(c), "raster word is part of the identity");
    test::require(plist::merge({{a}, {b}}).size() == 1, "merge agrees: a and b are one record");

    plist::PriorityTags tags;
    tags["Room_B"] = {30, 10, 10, 20};
    tags["Room_A"] = {5};
    tags["Empty"] = {};
    const auto text = plist::serialize_priority(tags);
    plist::PriorityTags back;
    test::require(plist::parse_priority(text, back).empty(), "priority text parses");
    test::require(back["Room_B"] == std::vector<uint64_t>({10, 20, 30}) && back["Room_A"].size() == 1 &&
                      back["Empty"].empty() && back.size() == 3,
                  "tags round-trip sorted and deduplicated");
    test::require(plist::serialize_priority(back) == text, "serialisation is canonical");
    for (const char* bad : {"", "T Room 0000000000000001\n", "NWPR 2\n", "NWPR 1\nX Room\n", "NWPR 1\nT\n",
                            "NWPR 1\nT R 12\n", "NWPR 1\nT R zzzzzzzzzzzzzzzz\n",
                            "NWPR 1\nT R 0000000000000001\nT R 0000000000000002\n"}) {
        plist::PriorityTags x;
        test::require(!plist::parse_priority(bad, x).empty(), "malformed priority file refused");
    }
    test::TempDir tmp;
    const auto f = tmp.path() / "x.nwpr";
    test::require(plist::write_priority(f, tags), "write priority file");
    plist::PriorityTags rd;
    test::require(plist::read_priority(f, rd).empty() && rd == back, "read priority file");
    test::require(!plist::read_priority(tmp.path() / "missing.nwpr", rd).empty(), "missing file reported");

    // identities of a journal restricted to the list
    const std::vector<PipelineRecord> list = {rec(1), rec(2), rec(3)};
    const std::vector<PipelineRecord> journal = {rec(3, 0x80000000u, 0, 0, 77), rec(1), rec(9)};
    const auto ids = plist::priority_ids(journal, list);
    test::require(ids.size() == 2 && std::is_sorted(ids.begin(), ids.end()) &&
                      std::count(ids.begin(), ids.end(), plist::record_identity(rec(9))) == 0,
                  "journal records the list lacks are dropped; key differences do not matter");

    test::require(plist::save_key_value("a=1\r\nmap_name=Room_X \r\nmap_name_2=zz\n", "map_name") == "Room_X",
                  "save key value, trimmed, exact key");
    test::require(plist::save_key_value("xmap_name=1\n", "map_name").empty(), "key must start the line");
    std::string why;
    test::require(plist::priority_tag_from_spec("Room_A", &why) == "Room_A", "literal tag");
    test::require(plist::priority_tag_from_spec("has space", &why).empty() && !why.empty(), "whitespace refused");
    const auto sv = tmp.path() / "data00.bin";
    {
        std::ofstream o(sv, std::ios::binary);
        o << "<Pouch\ncourse_name=C1\nmap_name=Room_Z\n>\n";
    }
    test::require(plist::priority_tag_from_spec("save:" + sv.string() + ":map_name", &why) == "Room_Z",
                  "tag from a save key");
    test::require(plist::priority_tag_from_spec("save:" + sv.string() + ":nokey", &why).empty() &&
                      why == "key not in the save",
                  "missing save key reported");
    test::require(plist::priority_tag_from_spec("save:/nonexistent/x:k", &why).empty(), "missing save reported");
    test::require(plist::priority_tag_from_spec("save:nocolon", &why).empty(), "malformed save spec");
}

void test_thread_count_and_partition() {
    test::require(shcache::prewarm_thread_count(nullptr, 12) == 4, "default: min(4, cores-2)");
    test::require(shcache::prewarm_thread_count(nullptr, 3) == 1 && shcache::prewarm_thread_count(nullptr, 1) == 1,
                  "default on small machines");
    test::require(shcache::prewarm_thread_count("8", 12) == 8 && shcache::prewarm_thread_count("99", 12) == 32,
                  "explicit count, capped at 32");
    test::require(shcache::prewarm_thread_count("auto", 12) == 12 && shcache::prewarm_thread_count("auto", 64) == 16 &&
                      shcache::prewarm_thread_count("auto", 0) == 1,
                  "auto = every core, 1..16");
    test::require(shcache::prewarm_thread_count("junk", 12) == 4 && shcache::prewarm_thread_count("0", 12) == 4,
                  "unparsable or zero = default");
    std::vector<PipelineRecord> recs = {rec(1), rec(2), rec(3), rec(4), rec(5)};
    std::vector<uint64_t> ids = {plist::record_identity(rec(4)), plist::record_identity(rec(2))};
    std::sort(ids.begin(), ids.end());
    const size_t n = shcache::partition_priority(recs, ids, plist::record_identity);
    test::require(n == 2 && recs[0].pipeline_hash == 2 && recs[1].pipeline_hash == 4 && recs[2].pipeline_hash == 1 &&
                      recs[3].pipeline_hash == 3 && recs[4].pipeline_hash == 5,
                  "priority records first, both groups keep list order");
    test::require(shcache::partition_priority(recs, {}, plist::record_identity) == 0, "no ids, no tier");
}

void test_tiered_prewarm() {
    test::TempDir tmp, listdir;
    ShaderCache cache(tmp.path(), "s", &stub);
    const ShaderKey vs_id{21, 22}, ps_id{23, 24}, vs_stage{31, 32}, ps_stage{33, 34};
    std::vector<PipelineRecord> list;
    for (uint64_t h = 50; h < 56; ++h) {
        auto r = rec(h, 1, 0, 0, h);
        r.vs_id = vs_id;
        r.ps_id = ps_id;
        list.push_back(r);
    }
    const auto list_file = listdir.path() / "pm.nwpl";
    test::require(plist::write_list(list_file, list, {}), "write list");
    test::require(cache.disk().store_stage(vs_stage, stage(1)) && cache.disk().store_stage(ps_stage, stage(2)),
                  "stages stored");
    plist::StageIndex idx;
    idx.set_vs(vs_id, vs_stage);
    idx.set_ps(ps_id, ps_stage);
    test::require(idx.save(plist::StageIndex::path(tmp.path()), "s"), "index saved");
    unsetenv("NWIIU_RASTER_STATE");
    unsetenv("NWIIU_RT_FORMATS");
    setenv("NWIIU_PREWARM_LIST", list_file.c_str(), 1);

    // order: tier-1 records (hash 55, 52) first, then the rest, in list order (1 worker)
    cache.set_prewarm_priority({plist::record_identity(list[5]), plist::record_identity(list[2])});
    std::vector<uint64_t> order;
    std::mutex m;
    auto res = cache.prewarm(
        [&](const PipelineRecord& r, const LatteTranslation&) {
            std::lock_guard l(m);
            order.push_back(r.pipeline_hash);
            return true;
        },
        1);
    test::require(order == std::vector<uint64_t>({52, 55, 50, 51, 53, 54}), "tier 1 built first, list order kept");
    test::require(res.built == 6 && res.failed == 0 && cache.prewarm_priority_done() &&
                      cache.prewarm_priority_count() == 2,
                  "tiered run builds everything and flags tier 1 done");

    // the flag turns true while the rest of the job is still running; the card bar counts tier 1 first
    std::atomic<bool> release{false};
    cache.set_prewarm_priority({plist::record_identity(list[5]), plist::record_identity(list[2])});
    test::require(!cache.prewarm_priority_done(), "setting the tier clears a stale done flag");
    auto& counters = progress::counters();
    const uint64_t total_before = counters.replay_total.load();
    auto job = cache.prewarm_async(
        [&](const PipelineRecord& r, const LatteTranslation&) {
            const bool tier1 = r.pipeline_hash == 52 || r.pipeline_hash == 55;
            while (!tier1 && !release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            return true;
        },
        2);
    for (int i = 0; i < 2500 && !cache.prewarm_priority_done(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    test::require(cache.prewarm_priority_done(), "tier 1 finished while tier 2 is held");
    test::require(!job->done(), "the job is still running behind the card");
    test::require(counters.replay_bg.load() && counters.replay_total.load() == total_before + 6,
                  "badge flag set and the bar total grew from tier 1 to the whole list");
    release.store(true);
    test::require(job->wait().built == 6, "the rest finishes in the background");

    // no boundary: every record in tier 1, or none matching -> never flagged
    cache.set_prewarm_priority({plist::record_identity(list[0]), plist::record_identity(list[1]),
                                plist::record_identity(list[2]), plist::record_identity(list[3]),
                                plist::record_identity(list[4]), plist::record_identity(list[5])});
    cache.prewarm(nullptr, 2);
    test::require(!cache.prewarm_priority_done(), "all-in-tier-1 has no boundary");
    cache.set_prewarm_priority({12345});
    cache.prewarm(nullptr, 2);
    test::require(!cache.prewarm_priority_done() && cache.prewarm_priority_count() == 0, "no match, no tier");
    cache.set_prewarm_priority({});
    cache.prewarm(nullptr, 2);
    test::require(!cache.prewarm_priority_done(), "priority off by default");
    unsetenv("NWIIU_PREWARM_LIST");

    // the badge state of the overlay
    progress::Snapshot s;
    s.replay_total = 10;
    s.replay_done = 3;
    progress::Overlay ov;
    test::require(ov.step(s, 1000).mode == progress::Mode::Card, "replaying without the flag = card");
    s.replay_bg = true;
    const auto v = ov.step(s, 1010);
    test::require(v.mode == progress::Mode::Badge && progress::format_status(v) == "compiling shaders (background) 3/10",
                  "tier 1 built, rest running = badge with the remaining count");
    s.replay_done = 10;
    test::require(ov.step(s, 5000).mode != progress::Mode::Badge ||
                      progress::format_status(ov.step(s, 5000)).find("background") == std::string::npos,
                  "finished: no background badge");
}

// Tail guard: an on-demand compile during the background tail waits for the tail; none otherwise.
void test_tail_hold() {
    test::TempDir tmp, listdir;
    ShaderCache cache(tmp.path(), "s", &stub);
    const ShaderKey vs_id{21, 22}, ps_id{23, 24}, vs_stage{31, 32}, ps_stage{33, 34};
    std::vector<PipelineRecord> list;
    for (uint64_t h = 50; h < 56; ++h) {
        auto r = rec(h, 1, 0, 0, h);
        r.vs_id = vs_id;
        r.ps_id = ps_id;
        list.push_back(r);
    }
    const auto list_file = listdir.path() / "pm.nwpl";
    test::require(plist::write_list(list_file, list, {}), "write list");
    test::require(cache.disk().store_stage(vs_stage, stage(1)) && cache.disk().store_stage(ps_stage, stage(2)),
                  "stages stored");
    plist::StageIndex idx;
    idx.set_vs(vs_id, vs_stage);
    idx.set_ps(ps_id, ps_stage);
    test::require(idx.save(plist::StageIndex::path(tmp.path()), "s"), "index saved");
    unsetenv("NWIIU_RASTER_STATE");
    unsetenv("NWIIU_RT_FORMATS");
    unsetenv("NWIIU_PREWARM_TAIL_HOLD");
    setenv("NWIIU_PREWARM_LIST", list_file.c_str(), 1);
    const std::vector<uint64_t> tier1{plist::record_identity(list[5]), plist::record_identity(list[2])};
    const auto is_tier1 = [](const PipelineRecord& r) { return r.pipeline_hash == 52 || r.pipeline_hash == 55; };

    test::require(!cache.prewarm_tail_pending() && !cache.hold_for_prewarm_tail(), "no prewarm: never waits");

    // a transition during the tail waits until the tail is done
    cache.set_prewarm_priority(tier1);
    std::atomic<bool> release{false};
    auto job = cache.prewarm_async(
        [&](const PipelineRecord& r, const LatteTranslation&) {
            while (!is_tier1(r) && !release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            return true;
        },
        2);
    for (int i = 0; i < 2500 && !cache.prewarm_priority_done(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    test::require(cache.prewarm_priority_done() && cache.prewarm_tail_pending(), "tier 1 done, tail pending");
    std::atomic<int> pumped{0};
    std::atomic<bool> waited{false}, returned{false};
    std::thread transition([&] {
        waited = cache.hold_for_prewarm_tail(60000);
        returned = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    test::require(!returned.load() && progress::counters().tail_hold.load(),
                  "the transition is held while the tail runs (card flag set)");
    progress::Snapshot snap = progress::read();
    test::require(snap.tail_hold, "snapshot carries the hold");
    release.store(true);
    job->wait();
    transition.join();
    test::require(waited.load() && returned.load() && !cache.prewarm_tail_pending() &&
                      !progress::counters().tail_hold.load() && cache.tail_holds() == 1,
                  "released when the tail ends; flags cleared; one hold counted");

    // after the tail: no wait
    test::require(!cache.hold_for_prewarm_tail(), "tail done: no wait");

    // a prewarm thread never waits on itself
    cache.set_prewarm_priority(tier1);
    std::atomic<bool> hold_tail{true};
    std::atomic<bool> replay_thread_waited{true};
    auto job2 = cache.prewarm_async(
        [&](const PipelineRecord& r, const LatteTranslation&) {
            while (!is_tier1(r) && hold_tail.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            return true;
        },
        2);
    for (int i = 0; i < 2500 && !cache.prewarm_priority_done(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    progress::t_replay_thread = true;
    replay_thread_waited = cache.hold_for_prewarm_tail(50);
    progress::t_replay_thread = false;
    test::require(!replay_thread_waited.load(), "replay threads are excluded");

    // the pump runs on the registering thread; returning false stops the hold; the cap bounds it
    cache.set_tail_hold_pump([&] {
        pumped++;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return pumped.load() < 5;
    });
    test::require(cache.hold_for_prewarm_tail(60000) && pumped.load() == 5 && cache.prewarm_tail_pending(),
                  "pump called on this thread, false ends the hold with the tail still running");
    cache.set_tail_hold_pump({});
    const auto t0 = std::chrono::steady_clock::now();
    test::require(cache.hold_for_prewarm_tail(60) && cache.prewarm_tail_pending() &&
                      std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5),
                  "a wedged tail cannot hold longer than the cap");
    hold_tail.store(false);
    job2->wait();
    test::require(!cache.prewarm_tail_pending(), "tail over");

    // threaded mode: the miss is on another thread (guest / host), the pump owner (renderer main
    // thread) is idle and draws the card through service_tail_hold(); the holder has no pump
    {
        cache.set_prewarm_priority(tier1);
        std::atomic<bool> rel{false};
        auto job4 = cache.prewarm_async(
            [&](const PipelineRecord& r, const LatteTranslation&) {
                while (!is_tier1(r) && !rel.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
                return true;
            },
            2);
        for (int i = 0; i < 2500 && !cache.prewarm_priority_done(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        std::atomic<int> cards{0};
        std::atomic<bool> hold_ret{false}, hold_done{false};
        cache.set_tail_hold_pump([&] {
            cards++;
            return true;
        });
        test::require(!cache.service_tail_hold(), "no hold active: the service step does nothing");
        std::thread guest([&] {
            hold_ret = cache.hold_for_prewarm_tail(60000);
            hold_done = true;
        });
        for (int i = 0; i < 1000 && !cache.tail_hold_active(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        test::require(cache.tail_hold_active() && progress::counters().tail_hold.load(),
                      "threaded: the off-thread holder is registered, card flag set");
        int steps = 0;
        while (steps < 6) {
            if (cache.service_tail_hold()) ++steps;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        test::require(cards.load() == 6 && !hold_done.load(),
                      "threaded: the owner thread drew the card while the guest thread stayed held");
        std::atomic<bool> other_serviced{true};
        std::thread other([&] { other_serviced = cache.service_tail_hold(); });
        other.join();
        test::require(!other_serviced.load() && cards.load() == 6,
                      "a non-owner thread never pumps (SDL stays on one thread)");
        rel.store(true);
        job4->wait();
        guest.join();
        test::require(hold_done.load() && hold_ret.load() && !cache.tail_hold_active() &&
                          !progress::counters().tail_hold.load(),
                      "threaded: released when the tail ends, card flag cleared");

        // window quit seen by the owner's pump aborts an off-thread holder (no 120 s freeze)
        cache.set_prewarm_priority(tier1);
        std::atomic<bool> rel2{false};
        auto job5 = cache.prewarm_async(
            [&](const PipelineRecord& r, const LatteTranslation&) {
                while (!is_tier1(r) && !rel2.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
                return true;
            },
            2);
        for (int i = 0; i < 2500 && !cache.prewarm_priority_done(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        std::atomic<bool> quit{false}, q_done{false};
        cache.set_tail_hold_pump([&] { return !quit.load(); });
        std::thread guest2([&] {
            cache.hold_for_prewarm_tail(60000);
            q_done = true;
        });
        for (int i = 0; i < 1000 && !cache.tail_hold_active(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        quit.store(true);
        cache.service_tail_hold();
        guest2.join();
        test::require(q_done.load() && cache.prewarm_tail_pending(), "quit aborts the off-thread holder, tail still running");
        test::require(!cache.hold_for_prewarm_tail(), "after a quit later misses never block");
        cache.set_tail_hold_pump({});
        rel2.store(true);
        job5->wait();
    }

    // warm cache: the tail is over almost at once, a later transition does not wait
    cache.set_prewarm_priority(tier1);
    cache.prewarm([](const PipelineRecord&, const LatteTranslation&) { return true; }, 2);
    test::require(!cache.prewarm_tail_pending() && !cache.hold_for_prewarm_tail(), "finished tail: no wait");

    // opt-out: NWIIU_PREWARM_TAIL_HOLD=0 keeps the old behaviour (no hold, tail never pending)
    setenv("NWIIU_PREWARM_TAIL_HOLD", "0", 1);
    cache.set_prewarm_priority(tier1);
    std::atomic<bool> release3{false};
    auto job3 = cache.prewarm_async(
        [&](const PipelineRecord& r, const LatteTranslation&) {
            while (!is_tier1(r) && !release3.load()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
            return true;
        },
        2);
    for (int i = 0; i < 2500 && !cache.prewarm_priority_done(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    test::require(cache.prewarm_priority_done() && !cache.prewarm_tail_pending() && !cache.hold_for_prewarm_tail(),
                  "opt-out: tier 1 done, tail running, no hold");
    release3.store(true);
    job3->wait();
    unsetenv("NWIIU_PREWARM_TAIL_HOLD");
    unsetenv("NWIIU_PREWARM_LIST");

    // test aid: NWIIU_PREWARM_TAIL_SLOW_MS slows only the tail records
    setenv("NWIIU_PREWARM_TAIL_SLOW_MS", "60", 1);
    setenv("NWIIU_PREWARM_LIST", list_file.c_str(), 1);
    cache.set_prewarm_priority(tier1);
    const auto ts0 = std::chrono::steady_clock::now();
    cache.prewarm([](const PipelineRecord&, const LatteTranslation&) { return true; }, 2);
    const auto slow_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - ts0).count();
    test::require(slow_ms >= 110, "the slow-tail aid delays the 4 tail records (2 workers x 60 ms each)");
    unsetenv("NWIIU_PREWARM_TAIL_SLOW_MS");
    unsetenv("NWIIU_PREWARM_LIST");

    // priority off: a plain prewarm never creates a tail
    cache.set_prewarm_priority({});
    cache.prewarm(nullptr, 2);
    test::require(!cache.prewarm_tail_pending() && !cache.hold_for_prewarm_tail(), "no tier, no tail");

    // overlay: a held transition shows the full card even while the badge state is set
    progress::Snapshot s;
    s.replay_total = 10;
    s.replay_done = 4;
    s.replay_bg = true;
    progress::Overlay ov;
    test::require(ov.step(s, 1000).mode == progress::Mode::Badge, "tail without a hold = badge");
    s.tail_hold = true;
    const auto v = ov.step(s, 1010);
    test::require(v.mode == progress::Mode::Card && v.fraction > 0.39f && v.fraction < 0.41f,
                  "tail hold = card with the whole-list progress");
}

// review-shader: list / index / signature / variant / priority writes replace the file atomically, from several
// threads at once, and leave no temp file behind when they fail
void test_atomic_writes() {
    test::TempDir tmp;
    const auto f = tmp.path() / "st_index.nwsi";
    std::atomic<int> ok{0};
    std::vector<std::thread> ts;
    for (uint64_t t = 0; t < 8; ++t) {
        ts.emplace_back([&, t] {
            for (uint64_t i = 0; i < 40; ++i) {
                plist::StageIndex x;
                for (uint64_t k = 0; k < 20; ++k) x.set_vs({t, k}, {1, i});
                if (x.save(f, "s")) ok.fetch_add(1);
            }
        });
    }
    for (auto& t : ts) t.join();
    plist::StageIndex back;
    test::require(ok.load() == 320 && back.load(f, "s") && back.size() == 20,
                  "concurrent saves of one index all succeed and leave a whole index");
    const auto leftovers = [&] {
        size_t n = 0;
        for (const auto& e : std::filesystem::directory_iterator(tmp.path()))
            n += e.path().filename().string().find(".tmp") != std::string::npos;
        return n;
    };
    test::require(leftovers() == 0, "no temp files after concurrent saves");
    std::filesystem::create_directories(tmp.path() / "taken.nwpl");  // a directory where the file should go
    test::require(!plist::write_list(tmp.path() / "taken.nwpl", {rec(1)}, {}), "a failed rename is reported");
    plist::PriorityTags tags;
    tags["R"] = {1};
    std::filesystem::create_directories(tmp.path() / "taken.nwpr");
    test::require(!plist::write_priority(tmp.path() / "taken.nwpr", tags), "priority write reports failure");
    test::require(leftovers() == 0, "a failed write leaves no temp file");
    test::require(plist::write_priority(tmp.path() / "ok.nwpr", tags), "priority file written");
    plist::PriorityTags rd;
    test::require(plist::read_priority(tmp.path() / "ok.nwpr", rd).empty() && rd == tags && leftovers() == 0,
                  "priority file round-trips through the atomic write");
}

// review-shader: the text formats against malformed, truncated, other-version and CRLF input
void test_text_formats_edge_cases() {
    plist::StageIndex idx;
    idx.set_ps({1, 2}, {3, 4});
    idx.set_vs({5, 6}, {7, 8});
    idx.set_psf({9, 10}, {11, 12});
    const auto text = idx.serialize("s");
    plist::StageIndex back;
    test::require(back.parse(text, "s") && back.psf({9, 10}) == std::optional<ShaderKey>(ShaderKey{11, 12}) &&
                      back.ps({1, 2}).has_value() && back.vs({5, 6}).has_value() && !back.psf({1, 2}).has_value(),
                  "index: P, V and F lines round-trip into their own maps");
    test::require(!back.parse(text.substr(0, text.size() - 5), "s") && back.size() == 0,
                  "index: a cut last line refuses the whole index");
    auto other_version = text;
    other_version.replace(0, 6, "NWSI 9");
    test::require(!back.parse(other_version, "s"), "index: another format version refused");
    test::require(!back.parse(text + "X " + std::string(32, '0') + " " + std::string(32, '0') + "\n", "s"),
                  "index: an unknown line tag refused");

    const ShaderKey id{0x11, 0x22}, base{0x33, 0x44};
    const std::string v = "V " + id.hex() + " " + base.hex() + " 3=1,7=ff";
    std::vector<plist::VariantRecord> out;
    test::require(plist::parse_variants(v + "\r\n# note\r\n", out).empty() && out.size() == 1 &&
                      out[0].edits == std::vector<std::pair<uint32_t, uint32_t>>({{3, 1}, {7, 0xff}}),
                  "variants: CRLF line ends and comments are fine");
    for (const std::string bad : {"V " + id.hex() + " " + base.hex(), "V " + id.hex(),
                                  "V " + id.hex() + " " + base.hex() + " 3=1,3=2", "V " + id.hex() + " " + base.hex() + " =1",
                                  "P " + id.hex() + " " + base.hex() + " 1", "V " + id.hex() + " " + base.hex() + " 70000=1",
                                  "V " + id.hex() + " " + base.hex() + " 3=100000000"}) {
        test::require(!plist::parse_variants(v + "\n" + bad + "\n", out).empty(),
                      "variants: a truncated or malformed line refuses the file");
    }
    test::require(plist::parse_variants("", out).empty() && out.empty(), "variants: an empty file is no variants");
}

// review-shader: the launch's tier selection (NWIIU_SHADER_PREWARM_PRIORITY [+ _FILE]): unknown tag, missing or
// malformed file, a tag without ids, and the sidecar next to the list all fall back to the ordinary full card
void test_priority_selection() {
    test::TempDir tmp;
    const auto list = tmp.path() / "pm.nwpl";
    plist::PriorityTags tags;
    tags["Room_A"] = {7, 3};
    tags["Room_E"] = {};
    test::require(plist::write_priority(tmp.path() / "pm.nwpr", tags), "sidecar written");
    auto sel = plist::select_priority("Room_A", list);
    test::require(sel.on && sel.tag == "Room_A" && sel.ids == std::vector<uint64_t>({3, 7}) && sel.why.empty(),
                  "tag found in <list>.nwpr");
    sel = plist::select_priority("Room_Z", list);
    test::require(!sel.on && sel.tag == "Room_Z" && sel.ids.empty() && sel.why == "tag not in file",
                  "unknown tag: off");
    sel = plist::select_priority("Room_E", list);
    test::require(!sel.on && sel.why == "tag not in file", "a tag without ids: off");
    sel = plist::select_priority("", list);
    test::require(!sel.on && sel.tag.empty() && !sel.why.empty(), "empty spec: off with a reason");
    sel = plist::select_priority("Room_A", tmp.path() / "other.nwpl");
    test::require(!sel.on && sel.tag == "Room_A" && !sel.why.empty(), "missing sidecar: off with the read error");
    plist::PriorityTags alt;
    alt["Room_A"] = {99};
    test::require(plist::write_priority(tmp.path() / "alt.nwpr", alt), "override file written");
    sel = plist::select_priority("Room_A", list, tmp.path() / "alt.nwpr");
    test::require(sel.on && sel.ids == std::vector<uint64_t>({99}), "the file override wins over the sidecar");
    std::ofstream(tmp.path() / "bad.nwpr") << "NWPR 9\n";
    sel = plist::select_priority("Room_A", list, tmp.path() / "bad.nwpr");
    test::require(!sel.on && !sel.why.empty(), "malformed or other-version file: off");
    {
        std::ofstream o(tmp.path() / "data00.bin", std::ios::binary);
        o << "<Pouch\nmap_name=Room_A\n>\n";
    }
    sel = plist::select_priority("save:" + (tmp.path() / "data00.bin").string() + ":map_name", list);
    test::require(sel.on && sel.tag == "Room_A", "tag from the save");
    sel = plist::select_priority("save:" + (tmp.path() / "data00.bin").string() + ":course", list);
    test::require(!sel.on && sel.tag.empty() && sel.why == "key not in the save", "save without the key: off");
}

// the resume room from the save root (spec `auto`): slot-1 first, then other slots; every miss falls back
// to the ordinary full card
void test_priority_auto_resume_room() {
    test::TempDir tmp;
    const auto root = tmp.path() / "saves";
    const auto list = tmp.path() / "pm.nwpl";
    plist::PriorityTags tags;
    tags[plist::room_tag("Room_A")] = {7, 3};
    tags[plist::room_tag("Room_B")] = {5};
    test::require(plist::write_priority(tmp.path() / "pm.nwpr", tags), "sidecar written");
    test::require(plist::room_tag("a") == "raf63dc4c8601ec8c" && plist::room_tag("") == "rcbf29ce484222325" &&
                      plist::room_tag("Room_A") != plist::room_tag("Room_B") && plist::room_tag("x").size() == 17,
                  "room tag = r + FNV-1a 64 of the name (known vectors)");
    std::string why;
    test::require(plist::resume_tag_from_save_root({}, &why).empty() && why == "no save root", "no save root: off");
    test::require(plist::resume_tag_from_save_root(root, &why).empty() && !why.empty(), "missing save root: off");
    std::filesystem::create_directories(root / "slot-1");
    test::require(plist::resume_tag_from_save_root(root, &why).empty() && why == "no save with a resume room",
                  "empty slot: off");
    {
        std::ofstream o(root / "slot-1" / "data00.bin", std::ios::binary);
        o << "<Pouch\ncourse_name=C\nmap_name=Room_A\n>\n";
    }
    test::require(plist::resume_tag_from_save_root(root, &why) == "Room_A", "slot-1 save names the resume room");
    auto sel = plist::select_priority("auto", list, {}, root);
    test::require(sel.on && sel.tag == plist::room_tag("Room_A") && sel.ids == std::vector<uint64_t>({3, 7}),
                  "auto: tier from the save root and the sidecar next to the list");
    sel = plist::select_priority("auto", list);
    test::require(!sel.on && sel.tag.empty() && sel.why == "no save root", "auto without a save root: full card");
    std::filesystem::create_directories(root / "slot-3");
    {
        std::ofstream o(root / "slot-3" / "data00.bin", std::ios::binary);
        o << "map_name=Room_B\n";
        std::ofstream o2(root / "slot-1" / "data00.bin", std::ios::binary | std::ios::trunc);
        o2 << "<Pouch\ncourse_name=C\n>\n";
    }
    test::require(plist::resume_tag_from_save_root(root, &why) == "Room_B", "other slot used when slot-1 has no room");
    {
        std::ofstream o(root / "slot-1" / "data00.bin", std::ios::binary | std::ios::trunc);
        o << "map_name=Room_Q\n";
    }
    test::require(plist::resume_tag_from_save_root(root, &why) == "Room_Q", "slot-1 wins over other slots");
    sel = plist::select_priority("auto", list, {}, root);
    test::require(!sel.on && sel.tag == plist::room_tag("Room_Q") && sel.why == "tag not in file", "room not in the sidecar: full card");
    {
        std::ofstream o(root / "slot-1" / "data00.bin", std::ios::binary | std::ios::trunc);
        o << "map_name=Bad Room\n";
    }
    sel = plist::select_priority("auto", list, {}, root);
    test::require(!sel.on && sel.tag == plist::room_tag("Bad Room") && sel.why == "tag not in file",
                  "an odd room name is hashed, not in the sidecar: full card");
}

// a sidecar made against an older list loses the ids the list no longer has
void test_priority_prune() {
    const std::vector<PipelineRecord> list = {rec(1), rec(2)};
    plist::PriorityTags tags;
    tags["A"] = {plist::record_identity(rec(1)), plist::record_identity(rec(9))};
    tags["B"] = {plist::record_identity(rec(9))};
    tags["C"] = {plist::record_identity(rec(2))};
    const size_t gone = plist::prune_priority(tags, list);
    test::require(gone == 2 && tags.size() == 2 && tags["A"].size() == 1 && tags.count("B") == 0 && tags["C"].size() == 1,
                  "ids not in the list dropped, emptied tags removed");
    test::require(plist::prune_priority(tags, list) == 0, "pruning twice is a no-op");
}

// review-shader: quitting during the card (or closing the game while a tiered prewarm runs behind it)
// cancels the prewarm instead of waiting for the whole list; the result says it is incomplete
void test_prewarm_cancel_and_deadline() {
    test::TempDir tmp, listdir;
    ShaderCache cache(tmp.path(), "s", &stub);
    const ShaderKey vs_id{21, 22}, ps_id{23, 24}, vs_stage{31, 32}, ps_stage{33, 34};
    std::vector<PipelineRecord> list;
    for (uint64_t h = 70; h < 76; ++h) {
        auto r = rec(h, 1, 0, 0, h);
        r.vs_id = vs_id;
        r.ps_id = ps_id;
        list.push_back(r);
    }
    const auto list_file = listdir.path() / "pm.nwpl";
    test::require(plist::write_list(list_file, list, {}), "write list");
    test::require(cache.disk().store_stage(vs_stage, stage(1)) && cache.disk().store_stage(ps_stage, stage(2)),
                  "stages stored");
    plist::StageIndex idx;
    idx.set_vs(vs_id, vs_stage);
    idx.set_ps(ps_id, ps_stage);
    test::require(idx.save(plist::StageIndex::path(tmp.path()), "s"), "index saved");
    unsetenv("NWIIU_RASTER_STATE");
    unsetenv("NWIIU_RT_FORMATS");
    setenv("NWIIU_PREWARM_LIST", list_file.c_str(), 1);
    {   // complete run
        const auto res = cache.prewarm(nullptr, 2);
        test::require(res.built == 6 && res.cancelled == 0 && res.deadline_skipped == 0 && res.complete(),
                      "an uncut prewarm is complete");
    }
    {   // cancel while the first record is building (1 worker): the rest is skipped, not built
        std::atomic<bool> started{false}, release{false};
        std::atomic<int> builds{0};
        auto job = cache.prewarm_async(
            [&](const PipelineRecord&, const LatteTranslation&) {
                builds.fetch_add(1);
                started.store(true);
                while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                return true;
            },
            1);
        for (int i = 0; i < 5000 && !started.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        test::require(started.load(), "the job started");
        job->cancel();
        release.store(true);
        const auto res = job->wait();
        test::require(builds.load() == 1 && res.built == 1 && res.cancelled == 5 && res.skipped == 5 &&
                          res.deadline_skipped == 0 && !res.complete(),
                      "cancel: the record in flight finishes, the other five are skipped as cancelled");
    }
    {   // a job without a cancel-aware function ignores cancel() (old callers keep their behaviour)
        auto job = std::make_unique<shcache::PrewarmJob>([&] { return cache.prewarm(nullptr, 1); });
        job->cancel();
        test::require(job->wait().built == 6, "the plain-function job runs to the end");
    }
    {   // cancelled before it starts: nothing is built, and the destructor does not wait for a whole list
        std::atomic<int> builds{0};
        std::unique_ptr<shcache::PrewarmJob> job;
        std::atomic<bool> go{false};
        job = std::make_unique<shcache::PrewarmJob>([&](const std::atomic<bool>* cancel) {
            while (!go.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return cache.prewarm([&](const PipelineRecord&, const LatteTranslation&) { return builds.fetch_add(1), true; },
                                 1, 0, cancel);
        });
        job->cancel();
        go.store(true);
        const auto res = job->wait();
        test::require(builds.load() == 0 && res.cancelled == 6 && !res.complete(), "cancelled before the first record");
    }
    {   // deadline: records after it are counted apart from other skips
        const auto res = cache.prewarm(
            [&](const PipelineRecord&, const LatteTranslation&) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
                return true;
            },
            1, 10);
        test::require(res.built == 1 && res.deadline_skipped == 5 && res.skipped == 5 && res.cancelled == 0 &&
                          !res.complete(),
                      "deadline: one built, the rest cut and counted");
    }
    unsetenv("NWIIU_PREWARM_LIST");
}

}  // namespace

int main() {
    test_record_ext_roundtrip();
    test_record_mrt_tail_and_legacy_compat();
    test_ext_journal_separate_and_legacy_untouched();
    test_merge_dedup();
    test_merge_canonical_order_independent();
    test_canonical_signatures();
    test_gates();
    test_list_file_and_versioning();
    test_stage_index();
    test_stage_index_stamp_and_vs_ids();
    test_check_variants();
    test_ids();
    test_signatures();
    test_coverage();
    test_format_pack_inverse();
    test_replay_records_and_stage_prewarm();
    test_note_pipeline_ext_records_full_key();
    test_priority_file_and_identity();
    test_thread_count_and_partition();
    test_tiered_prewarm();
    test_tail_hold();
    test_prewarm_cancel_and_deadline();
    test_priority_selection();
    test_priority_auto_resume_room();
    test_priority_prune();
    test_text_formats_edge_cases();
    test_atomic_writes();
    std::puts("pipeline_list_test ok");
    return 0;
}
