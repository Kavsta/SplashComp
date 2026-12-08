// Translator split (T), stage keys (K) and the stage cache (C): synthetic
// programs only.
#include "runtime/cafe_runtime.h"
#include "runtime/executor.h"
#include "runtime/gx2_runtime.h"
#include "runtime/latte_shader.h"
#include "runtime/pm4_shader.h"
#include "runtime/shader_cache.h"
#include "support/fsha_builder.h"
#include "support/latte_fixtures.h"
#include "test_support.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <thread>

namespace {
using namespace nwii::runtime;
using namespace nwii::runtime::shcache;
namespace fx = latte_fx;

int g_checks = 0;
void check(bool ok, const char* msg) {
    ++g_checks;
    test::require(ok, msg);
}

std::vector<uint32_t> regs_with_semantics(std::initializer_list<uint32_t> semantics) {
    std::vector<uint32_t> regs(52, 0);
    regs[16] = static_cast<uint32_t>(semantics.size());
    size_t i = 17;
    for (const auto s : semantics) regs[i++] = s;
    return regs;
}

struct Case {
    std::vector<uint32_t> vs_regs = regs_with_semantics({0});
    std::vector<uint32_t> ps_regs = std::vector<uint32_t>(41, 0);
    std::vector<uint8_t> vs = fx::vertex_program();
    std::vector<uint8_t> ps = fx::pixel_program();
    std::vector<uint8_t> fs = fx::fetch_program();
    LatteShaderInput input() const { return {vs_regs, vs, ps_regs, ps, fs}; }
};

bool same_translation(const LatteTranslation& a, const LatteTranslation& b, bool glsl) {
    const auto inputs_equal = [&] {
        if (a.vertex_inputs.size() != b.vertex_inputs.size()) return false;
        for (size_t i = 0; i < a.vertex_inputs.size(); ++i) {
            const auto &x = a.vertex_inputs[i], &y = b.vertex_inputs[i];
            if (x.semantic != y.semantic || x.buffer != y.buffer || x.offset != y.offset ||
                x.data_format != y.data_format || x.num_format != y.num_format ||
                x.is_signed != y.is_signed || x.dst_sel != y.dst_sel || x.endian != y.endian)
                return false;
        }
        return true;
    };
    return a.vertex_spirv == b.vertex_spirv && a.fragment_spirv == b.fragment_spirv &&
           inputs_equal() && a.vs_sampler_slots == b.vs_sampler_slots &&
           a.ps_sampler_slots == b.ps_sampler_slots &&
           a.vertex_uniform_blocks == b.vertex_uniform_blocks &&
           a.fragment_uniform_blocks == b.fragment_uniform_blocks &&
           a.vertex_fetch_blocks == b.vertex_fetch_blocks &&
           a.fragment_fetch_blocks == b.fragment_fetch_blocks &&
           (!glsl || (a.vertex_glsl == b.vertex_glsl && a.fragment_glsl == b.fragment_glsl));
}

// ----------------------------------------------------------------------- T

void T1_split_equals_whole() {
    std::vector<Case> cases(4);
    cases[1].vs = fx::nop_vertex_program();
    cases[1].ps = fx::sample_program();
    cases[2].vs = fx::vertex_program(5);
    cases[3].fs = fx::fetch_program({{.semantic = 0}, {.semantic = 1, .format = 31}});
    cases[3].vs_regs = regs_with_semantics({0, 1});
    for (const auto& c : cases) {
        const auto whole = translate_latte(c.input());
        auto inputs = latte_vertex_inputs(c.fs, c.vs_regs);
        auto v = translate_vertex_stage(c.vs, c.vs_regs, inputs);
        auto p = translate_pixel_stage(c.ps);
        check(whole.vertex_spirv == v.spirv && whole.fragment_spirv == p.spirv,
              "T1 stage SPIR-V equals translate_latte");
        const auto assembled = assemble_latte(v, p, inputs);
        check(same_translation(whole, assembled, true),
              "T1 assemble(stages) == translate_latte byte for byte");
        check(!whole.vertex_spirv.empty() && whole.vertex_spirv[0] == 0x07230203u,
              "T1 real SPIR-V produced");
    }
}

void T2_pixel_independent_of_vertex() {
    Case a, b;
    b.vs = fx::vertex_program(7);
    b.fs = fx::fetch_program({{.semantic = 0, .format = 31}});
    const auto ta = translate_latte(a.input());
    const auto tb = translate_latte(b.input());
    check(ta.vertex_spirv != tb.vertex_spirv, "T2 the two vertex stages differ");
    check(ta.fragment_spirv == tb.fragment_spirv, "T2 same PS gives identical PS SPIR-V");
    check(ta.fragment_spirv == translate_pixel_stage(a.ps).spirv, "T2 pixel stage needs only the program");
}

void T3_vertex_independent_of_pixel() {
    Case a, b;
    b.ps = fx::sample_program();
    const auto ta = translate_latte(a.input());
    const auto tb = translate_latte(b.input());
    check(ta.fragment_spirv != tb.fragment_spirv, "T3 the two pixel stages differ");
    check(ta.vertex_spirv == tb.vertex_spirv, "T3 same VS gives identical VS SPIR-V");
}

void T4_vertex_signature_sensitivity() {
    Case base;
    const auto regs = base.vs_regs;
    const auto in_a = latte_vertex_inputs(fx::fetch_program({{.semantic = 0, .format = 30}}), regs);
    const auto in_comp = latte_vertex_inputs(fx::fetch_program({{.semantic = 0, .format = 31}}), regs);
    auto in_meta = latte_vertex_inputs(
        fx::fetch_program({{.semantic = 0, .format = 30, .buffer = 3, .offset = 24, .endian = 1,
                            .num_format = 0}}),
        regs);
    const auto sa = translate_vertex_stage(base.vs, regs, in_a);
    const auto sc = translate_vertex_stage(base.vs, regs, in_comp);
    const auto sm = translate_vertex_stage(base.vs, regs, in_meta);
    check(sa.spirv != sc.spirv, "T4 component count changes the vertex stage");
    check(sa.spirv == sm.spirv, "T4 buffer/offset/endian/num_format do not change it");
    const auto sig = [](const auto& v) { return vertex_signature(v); };
    check(sig(in_a) != sig(in_comp), "T4 signature sees component changes");
    check(sig(in_a) == sig(in_meta), "T4 signature ignores buffer/offset/endian");
    auto swz = latte_vertex_inputs(
        fx::fetch_program({{.semantic = 0, .format = 30, .dst = {1, 0, 4, 5}}}), regs);
    check(sig(in_a) != sig(swz) && translate_vertex_stage(base.vs, regs, swz).spirv != sa.spirv,
          "T4 dst_sel swizzle changes both");
}

void T5_stage_keys_follow_debug_env() {
    // keys only; the translator itself caches its env reads on first use
    const Case c;
    const auto k0 = ps_stage_key(c.ps, "s");
    const auto v0 = vs_stage_key(c.vs, c.vs_regs, {}, "s");
    for (const char* name : {"NWIIU_GPU_DEBUG_SAMPLE", "NWIIU_GPU_DEBUG_FRAGMENT",
                             "NWIIU_GPU_DEBUG_SOLID", "NWIIU_GPU_DEBUG_VERTEX"}) {
        setenv(name, "1", 1);
        check(!(k0 == ps_stage_key(c.ps, "s")) && !(v0 == vs_stage_key(c.vs, c.vs_regs, {}, "s")),
              "T5 a debug env flag changes both stage keys");
        unsetenv(name);
    }
    check(k0 == ps_stage_key(c.ps, "s"), "T5 key stable after unsetting");
}

// tphd-ingame: gates that change the emitted stage text are part of the
// stage keys (MUL_NONIEEE / FETCH4 used to be content-key only, so an A/B over
// a warm st/ cache ran the stale stages).
void T5b_stage_keys_follow_translation_gates() {
    const Case c;
    const auto k0 = ps_stage_key(c.ps, "s");
    const auto v0 = vs_stage_key(c.vs, c.vs_regs, {}, "s");
    latte_set_mul_nonieee_for_test(1);
    const auto k1 = ps_stage_key(c.ps, "s");
    const auto v1 = vs_stage_key(c.vs, c.vs_regs, {}, "s");
    check(!(k0 == k1) && !(v0 == v1), "T5b MUL_NONIEEE changes both stage keys");
    check(k1 == ps_stage_key(c.ps, "s"), "T5b salted key deterministic");
    latte_set_mul_nonieee_for_test(-1);
    check(k0 == ps_stage_key(c.ps, "s") && v0 == vs_stage_key(c.vs, c.vs_regs, {}, "s"),
          "T5b gate off restores the old keys");
    latte_set_ps_debug_in_for_test(0);
    const auto kd = ps_stage_key(c.ps, "s");
    latte_set_ps_debug_in_for_test(1);
    check(!(kd == k0) && !(kd == ps_stage_key(c.ps, "s")),
          "T5b PS_DEBUG_IN (and its register) change the PS stage key");
    latte_set_ps_debug_in_for_test(-2);
    check(k0 == ps_stage_key(c.ps, "s"), "T5b debug off restores the key");
}

void T6_unmapped_semantic_throws() {
    const Case c;
    std::vector<LatteVertexInput> inputs(1);
    inputs[0].semantic = 5;  // not in the table {0}
    inputs[0].data_format = 30;
    inputs[0].dst_sel = {0, 1, 2, 3};
    std::string message;
    try {
        translate_vertex_stage(c.vs, c.vs_regs, inputs);
    } catch (const std::exception& e) {
        message = e.what();
    }
    check(message == "unmapped Latte vertex semantic 5", "T6 unmapped semantic message");
    // parity with the whole-shader path (semantic filtered out there, so craft
    // a table that lists it but resolves differently is not possible: the
    // filter keeps the invariant)
    std::string whole;
    Case d;
    d.fs = fx::fetch_program({{.semantic = 5}});
    try {
        (void)translate_latte(d.input());
    } catch (const std::exception& e) {
        whole = e.what();
    }
    check(whole.empty(), "T6 the whole path drops inputs absent from the semantic table");
}

// ----------------------------------------------------------------------- K

void K1_keys_runtime_shape_equals_scanner_shape() {
    for (int i = 0; i < 20; ++i) {
        fsha::Words dl;
        fsha::set_regs(dl, 0x216, {0, 6u + static_cast<uint32_t>(i % 3), 0x100000, 0x100000, 0x104});
        fsha::set_regs(dl, 0x1B1, {static_cast<uint32_t>(i)});
        fsha::set_regs(dl, 0xE0, {static_cast<uint32_t>(i % 4), 7, 9});
        // runtime shape: words as the guest reads them (host words of a BE list)
        const auto runtime_words = dl;
        // scanner shape: words from big-endian file bytes
        std::vector<uint8_t> be;
        for (const uint32_t w : dl) {
            for (int s = 24; s >= 0; s -= 8) be.push_back(static_cast<uint8_t>(w >> s));
        }
        const auto scanner_words = pm4::words_from_be_bytes(be);
        const auto vr = pm4::synth_vertex(pm4::decode_list(runtime_words));
        const auto vs = pm4::synth_vertex(pm4::decode_list(scanner_words));
        std::vector<uint8_t> prog = fsha::program(6 + i % 3, static_cast<uint8_t>(i));
        const auto sigs = std::vector<VertexSigEntry>{{1, 2, {0, 1, 2, 3}}};
        const auto kr = vs_stage_key(prog, pm4::vs_regs(*vr), sigs, "stamp");
        const auto ks = vs_stage_key(prog, pm4::vs_regs(*vs), sigs, "stamp");
        check(kr == ks, "K1 VS stage key identical for runtime and scanner word sources");
        const auto ps = ps_stage_key(prog, "stamp");
        check(ps == ps_stage_key(prog, "stamp"), "K1 PS stage key deterministic");
    }
}

void K2_keys_depend_on_each_input() {
    Case c;
    const std::vector<VertexSigEntry> sig{{0, 2, {0, 1, 2, 3}}};
    const auto base = vs_stage_key(c.vs, c.vs_regs, sig, "s");
    check(base == vs_stage_key(c.vs, c.vs_regs, sig, "s"), "K2 deterministic");
    auto prog = c.vs;
    prog[3] ^= 1;
    check(!(base == vs_stage_key(prog, c.vs_regs, sig, "s")), "K2 program changes the VS key");
    auto regs = c.vs_regs;
    regs[17] = 3;
    check(!(base == vs_stage_key(c.vs, regs, sig, "s")), "K2 semantic table changes the VS key");
    auto other_regs = c.vs_regs;
    other_regs[5] = 99;  // a word the translator never reads
    check(base == vs_stage_key(c.vs, other_regs, sig, "s"), "K2 unread regs words do not change the VS key");
    auto sig2 = sig;
    sig2[0].components = 3;
    check(!(base == vs_stage_key(c.vs, c.vs_regs, sig2, "s")), "K2 signature components");
    sig2 = sig;
    sig2[0].dst_sel[1] = 0;
    check(!(base == vs_stage_key(c.vs, c.vs_regs, sig2, "s")), "K2 signature swizzle");
    sig2 = sig;
    sig2[0].semantic = 4;
    check(!(base == vs_stage_key(c.vs, c.vs_regs, sig2, "s")), "K2 signature semantic");
    check(!(base == vs_stage_key(c.vs, c.vs_regs, sig, "t")), "K2 stamp changes the VS key");
    check(!(base == vs_stage_key(c.vs, c.vs_regs, {}, "s")), "K2 signature length");
    const auto pk = ps_stage_key(c.ps, "s");
    auto pps = c.ps;
    pps[9] ^= 4;
    check(!(pk == ps_stage_key(pps, "s")) && !(pk == ps_stage_key(c.ps, "t")),
          "K2 PS key follows program and stamp");
    check(!(ps_stage_key(c.vs, "s") == vs_stage_key(c.vs, c.vs_regs, {}, "s")),
          "K2 VS and PS keys of the same bytes differ (stage tag)");
    check(!(vs_stage_key(c.vs, std::vector<uint32_t>{}, {}, "s") ==
            vs_stage_key(c.vs, regs_with_semantics({}), {}, "s")),
          "K2 missing semantic table differs from an empty one");
}

// K3: end to end through the real GX2 runtime wrapper. A raw PM4 list is
// copied with GX2CopyDisplayList (NWIIU_DL_PATCH_SHADERS=1 path); the words the
// runtime synthesised in guest memory give the pair key, which must equal the
// key built from the shared pm4 decode of the same list (the scanner's path).
constexpr uint32_t kReturn = 0x02000000, kCopyImport = 0xC0006100;
constexpr uint32_t kList = 0x30000000, kProgs = 0x31000000;

void K3_runtime_wrapper_matches_shared_decode() {
    using namespace nwii::runtime;
    ExecutionImage image;
    constexpr std::array<uint8_t, 4> branch{0x48, 0, 0, 0};
    image.memory.map(kReturn, branch.size(), {true, false, true}, branch);
    image.memory.map(kList, 0x1000, {true, true, false});
    image.memory.map(kProgs, 0x4000, {true, true, false});
    image.imports.emplace(kCopyImport, ImportTarget{"gx2", "GX2CopyDisplayList"});

    const auto vs = fx::vertex_program(2), ps = fx::pixel_program(), fs = fx::fetch_program();
    const uint32_t vs_at = kProgs + 0x100, ps_at = kProgs + 0x200, fs_at = kProgs + 0x300;
    const auto write = [&](uint32_t at, const std::vector<uint8_t>& b) {
        image.memory.write_bytes(at, b, 0);
    };
    write(vs_at, vs);
    write(ps_at, ps);
    write(fs_at, fs);

    fsha::Words list;
    fsha::set_regs(list, 0x216, {vs_at >> 8, static_cast<uint32_t>(vs.size() / 8), 0x100000, 0x100000, 0x104});
    fsha::set_regs(list, 0x1B1, {2});
    fsha::set_regs(list, 0x185, {0xFFFF0001});
    fsha::set_regs(list, 0xE0, {0});
    fsha::set_regs(list, 0x210, {ps_at >> 8, static_cast<uint32_t>(ps.size() / 8), 0x100000, 0x100000, 2});
    fsha::set_regs(list, 0x1B3, {0x14000002});
    fsha::set_regs(list, 0x191, {0x100});
    fsha::set_regs(list, 0x203, {0x10});
    fsha::set_regs(list, 0x225, {fs_at >> 8, static_cast<uint32_t>(fs.size() / 8), 3});
    for (size_t i = 0; i < list.size(); ++i) {
        image.memory.write32(kList + static_cast<uint32_t>(i * 4), list[i], 0);
    }

    CafeRuntime runtime(image);
    Executor executor(image);
    runtime.register_imports(executor);
    CPUContext copy;
    copy.pc = kCopyImport;
    copy.lr = kReturn;
    copy.gpr[3] = kList;
    copy.gpr[4] = static_cast<uint32_t>(list.size() * 4);
    executor.run(copy, 1);
    const auto& st = runtime.gx2().state();
    check(st.vertex_shader_address != 0 && st.pixel_shader_address != 0 && st.fetch_shader_address != 0,
          "K3 runtime bound synthesised VS/PS/FS objects");

    const auto words = [&](uint32_t at, uint32_t n) {
        std::vector<uint32_t> v(n);
        for (uint32_t i = 0; i < n; ++i) v[i] = image.memory.read32(at + i * 4, 0);
        return v;
    };
    const auto bytes = [&](uint32_t object, uint32_t size_off, uint32_t ptr_off) {
        std::vector<uint8_t> b(image.memory.read32(object + size_off, 0));
        image.memory.read_bytes(image.memory.read32(object + ptr_off, 0), b, 0);
        return b;
    };
    const auto vs_regs = words(st.vertex_shader_address, 0xD0 / 4);
    const auto ps_regs = words(st.pixel_shader_address, 0xA4 / 4);
    const auto vs_b = bytes(st.vertex_shader_address, 0xD0, 0xD4);
    const auto ps_b = bytes(st.pixel_shader_address, 0xA4, 0xA8);
    const auto fs_b = bytes(st.fetch_shader_address, 0x08, 0x0C);
    const LatteShaderInput runtime_input{vs_regs, vs_b, ps_regs, ps_b, fs_b};
    const auto runtime_key = content_key(runtime_input, "stamp");

    // the shared decode, as the scanner calls it
    const auto d = pm4::decode_list(list);
    const auto svs = pm4::synth_vertex(d), sps = pm4::synth_pixel(d);
    const LatteShaderInput scan_input{pm4::vs_regs(*svs), vs, pm4::ps_regs(*sps), ps, fs};
    check(runtime_key == content_key(scan_input, "stamp"),
          "K3 runtime-synthesised words give the same pair key as the shared decode");
    check(vs_b == vs && ps_b == ps && fs_b == fs, "K3 program bytes snapshotted as in the file");
    // stage keys follow
    const auto inputs_rt = latte_vertex_inputs(fs_b, vs_regs);
    const auto inputs_sc = latte_vertex_inputs(fs, pm4::vs_regs(*svs));
    check(vs_stage_key(vs_b, vs_regs, vertex_signature(inputs_rt), "s") ==
              vs_stage_key(vs, pm4::vs_regs(*svs), vertex_signature(inputs_sc), "s") &&
              ps_stage_key(ps_b, "s") == ps_stage_key(ps, "s"),
          "K3 stage keys equal as well");
}

void K4_key_path_mismatch_is_detected() {
    // DL synthesis zeroes word 15 (sq_vtx_semantic_clear); a GFD struct can
    // carry it, which changes the pair key: the path must match the profile.
    fsha::Words dl;
    fsha::set_regs(dl, 0x216, {0, 6, 0x100000, 0x100000, 0x104});
    fsha::set_regs(dl, 0xE0, {0});
    const auto vs = pm4::synth_vertex(pm4::decode_list(dl));
    auto struct_words = vs->words;
    struct_words[15] = 0xFFFFFFFF;
    const Case c;
    const LatteShaderInput dl_in{pm4::vs_regs(*vs), c.vs, c.ps_regs, c.ps, c.fs};
    const LatteShaderInput st_in{std::span<const uint32_t>(struct_words).first(52), c.vs, c.ps_regs, c.ps, c.fs};
    check(!(content_key(dl_in, "s") == content_key(st_in, "s")),
          "K4 struct words and DL-synth words give different pair keys");
    // but the stage keys (translator inputs only) are unaffected
    check(vs_stage_key(c.vs, pm4::vs_regs(*vs), {}, "s") ==
              vs_stage_key(c.vs, std::span<const uint32_t>(struct_words).first(52), {}, "s"),
          "K4 stage keys do not depend on the path-specific words");
}

void K6_pair_key_golden() {
    // The pair key is persisted on disk: the stage-cache refactor must not move it.
    const std::vector<uint32_t> vs_regs{1, 2, 3}, ps_regs{4, 5};
    const std::vector<uint8_t> vs{1, 2, 3, 4}, ps{5, 6, 7, 8, 9}, fs{10, 11};
    const LatteShaderInput in{vs_regs, vs, ps_regs, ps, fs};
    const auto key = content_key(in, "stampA");
    check(key == content_key(in, "stampA") && key.hex().size() == 32, "K6 pair key stable");
    // pinned value computed on the pre-refactor tree (shader_cache_test fixture)
    check(key.hex() == "1738d69667100a49c584a121fe1e2fe2", "K6 golden pair key unchanged by the refactor");
}

void K7_endianness_of_loaders() {
    const std::vector<uint8_t> be{0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0};
    const auto w = pm4::words_from_be_bytes(be);
    check(w.size() == 2 && w[0] == 0x12345678u && w[1] == 0x9ABCDEF0u, "K7 BE bytes -> host words");
    // what the runtime reads from guest memory is the same numeric value
    ExecutionImage image;
    image.memory.map(0x30000000, 0x100, {true, true, false}, be);
    check(image.memory.read32(0x30000000, 0) == w[0] && image.memory.read32(0x30000004, 0) == w[1],
          "K7 guest read32 equals the scanner loader");
}

// ----------------------------------------------------------------------- C

std::atomic<int> g_vs_calls{0}, g_ps_calls{0};

LatteStage stub_vertex(std::span<const uint8_t> program, std::span<const uint32_t> regs,
                       std::span<const LatteVertexInput> inputs) {
    ++g_vs_calls;
    LatteStage s;
    s.spirv = {0x07230203u, static_cast<uint32_t>(program.size()),
               regs.size() > 17 ? regs[17] : 0u, static_cast<uint32_t>(inputs.size())};
    s.sampler_slots = {2};
    s.uniform_blocks = {{1, 2}};
    s.fetch_blocks = {5};
    s.glsl = "not cached";
    return s;
}

LatteStage stub_pixel(std::span<const uint8_t> program, std::span<const uint32_t> = {}, uint32_t = 0) {
    ++g_ps_calls;
    LatteStage s;
    s.spirv = {0x07230203u, static_cast<uint32_t>(program.size()), program.empty() ? 0u : program[0]};
    s.sampler_slots = {7, 8};
    s.uniform_blocks = {{3, 4}, {5, 6}};
    return s;
}

StageTranslators stubs() {
    StageTranslators t;
    t.vertex = &stub_vertex;
    t.pixel = &stub_pixel;
    return t;
}

LatteStage sample_stage() { return stub_pixel(std::vector<uint8_t>{1, 2, 3}); }

void C1_stage_roundtrip() {
    test::TempDir tmp;
    ShaderDiskCache disk(tmp.path());
    const auto st = sample_stage();
    const ShaderKey key{1, 2};
    check(disk.store_stage(key, st) && disk.has_stage(key), "C1 stage stored");
    LatteStage back;
    check(disk.load_stage(key, back) == ShaderDiskCache::Load::hit, "C1 stage hit");
    check(back.spirv == st.spirv && back.sampler_slots == st.sampler_slots &&
              back.uniform_blocks == st.uniform_blocks && back.fetch_blocks == st.fetch_blocks,
          "C1 stage round-trips");
    check(back.glsl.empty(), "C1 glsl is not stored");
    check(disk.stage_stats().hits == 1 && disk.stage_stats().stores == 1, "C1 stage counters");
    LatteStage x;
    check(disk.load_stage({9, 9}, x) == ShaderDiskCache::Load::miss, "C1 absent stage is a miss");
    for (size_t cut : {size_t{0}, size_t{5}}) {
        const auto bytes = serialize_stage(st);
        LatteStage y;
        check(!deserialize_stage(std::span<const uint8_t>(bytes).first(cut), y), "C1 truncated stage rejected");
    }
    auto bytes = serialize_stage(st);
    bytes.push_back(0);
    LatteStage z;
    check(!deserialize_stage(bytes, z), "C1 trailing byte rejected");
    auto bad = serialize_stage(st);
    bad[4] ^= 0xFF;
    check(!deserialize_stage(bad, z), "C1 non-SPIR-V rejected");
}

std::filesystem::path only_stage_file(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> f;
    for (const auto& e : std::filesystem::directory_iterator(dir / "st")) f.push_back(e.path());
    test::require(!f.empty(), "stage file exists");
    return f[0];
}

void C2_corrupt_stage_entry_heals() {
    const ShaderKey key{3, 4};
    const std::vector<std::function<void(const std::filesystem::path&)>> damage = {
        [](const auto& p) {
            std::fstream io(p, std::ios::in | std::ios::out | std::ios::binary);
            io.seekp(60);
            io.put('\x5a');
        },
        [](const auto& p) { std::filesystem::resize_file(p, std::filesystem::file_size(p) / 2); },
        [](const auto& p) { std::filesystem::resize_file(p, 0); },
        [](const auto& p) {
            std::fstream io(p, std::ios::in | std::ios::out | std::ios::binary);
            io.put('X');
        },
        [](const auto& p) { std::ofstream(p, std::ios::binary | std::ios::trunc) << "garbage"; },
    };
    for (const auto& d : damage) {
        test::TempDir tmp;
        ShaderDiskCache disk(tmp.path());
        disk.store_stage(key, sample_stage());
        d(only_stage_file(tmp.path()));
        LatteStage out;
        check(disk.load_stage(key, out) == ShaderDiskCache::Load::corrupt, "C2 damaged stage is corrupt");
        check(!disk.has_stage(key), "C2 damaged file removed");
        check(disk.store_stage(key, sample_stage()) &&
                  disk.load_stage(key, out) == ShaderDiskCache::Load::hit,
              "C2 stage healed by the next store");
    }
}

void C3_foreign_key_is_a_miss() {
    test::TempDir tmp;
    ShaderDiskCache disk(tmp.path());
    disk.store_stage({5, 6}, sample_stage());
    std::filesystem::copy_file(only_stage_file(tmp.path()),
                               tmp.path() / "st" / (ShaderKey{7, 8}.hex() + ".nwst"));
    LatteStage out;
    check(disk.load_stage({7, 8}, out) == ShaderDiskCache::Load::corrupt,
          "C3 stage stored under another key is rejected");
}

struct Pair {
    Case c;
};

void C4_other_stamp_misses() {
    test::TempDir tmp;
    const Case c;
    g_vs_calls = g_ps_calls = 0;
    {
        ShaderCache cache(tmp.path(), "s1", &translate_latte);
        cache.set_stage_translators(stubs());
        cache.translate(c.input());
    }
    check(g_vs_calls == 1 && g_ps_calls == 1, "C4 first pair translates both stages");
    {
        ShaderCache cache(tmp.path(), "s2", &translate_latte);
        cache.set_stage_translators(stubs());
        cache.translate(c.input());
    }
    check(g_vs_calls == 2 && g_ps_calls == 2, "C4 another stamp misses both stages");
    {
        ShaderCache cache(tmp.path(), "s1", &translate_latte);
        cache.set_stage_translators(stubs());
        cache.translate(c.input());
    }
    check(g_vs_calls == 2 && g_ps_calls == 2, "C4 the original stamp still hits");
}

void C5_concurrent_store() {
    test::TempDir tmp;
    ShaderDiskCache disk(tmp.path());
    std::vector<std::thread> pool;
    for (int i = 0; i < 4; ++i) {
        pool.emplace_back([&] {
            for (int k = 0; k < 20; ++k) disk.store_stage({1, 1}, sample_stage());
        });
    }
    for (auto& t : pool) t.join();
    size_t files = 0, tmps = 0;
    for (const auto& e : std::filesystem::directory_iterator(tmp.path() / "st")) {
        ++files;
        tmps += e.path().string().find(".tmp") != std::string::npos;
    }
    LatteStage out;
    check(files == 1 && tmps == 0 && disk.load_stage({1, 1}, out) == ShaderDiskCache::Load::hit,
          "C5 four writers leave one valid stage file");
}

void C6_read_only_never_writes() {
    test::TempDir tmp;
    const Case c;
    ShaderCache ro(tmp.path() / "ro", "s", &translate_latte, true);
    ro.set_stage_translators(stubs());
    g_vs_calls = g_ps_calls = 0;
    ro.translate(c.input());
    check(g_vs_calls == 1 && g_ps_calls == 1, "C6 read-only still translates");
    check(!std::filesystem::exists(tmp.path() / "ro"), "C6 read-only cache creates nothing (no st/, tr/, src/)");
}

void C7_pair_miss_both_stages_hit() {
    test::TempDir tmp;
    const Case c;
    {
        ShaderCache cache(tmp.path(), "s", &translate_latte);
        cache.set_stage_translators(stubs());
        cache.translate(c.input());
    }
    std::filesystem::remove_all(tmp.path() / "tr");
    std::filesystem::remove_all(tmp.path() / "src");
    g_vs_calls = g_ps_calls = 0;
    ShaderCache cache(tmp.path(), "s", &translate_latte);
    cache.set_stage_translators(stubs());
    int hits = -1;
    const auto key = content_key(c.input(), "s");
    const auto t = cache.build(c.input(), key, &hits);
    check(hits == 2 && g_vs_calls == 0 && g_ps_calls == 0, "C7 both stage hits: no translator call");
    const auto t2 = cache.translate(c.input());
    check(g_vs_calls == 0 && g_ps_calls == 0, "C7 translate() assembles from stages");
    check(std::filesystem::exists(tmp.path() / "tr" / (key.hex() + ".nwtr")) &&
              std::filesystem::exists(tmp.path() / "src" / (key.hex() + ".nwsrc")),
          "C7 pair and source stored again");
    check(t.vertex_spirv == t2.vertex_spirv && !t.vertex_spirv.empty(), "C7 assembled content");
}

void C8_pair_miss_one_stage_hit() {
    test::TempDir tmp;
    const Case c;
    {
        ShaderCache cache(tmp.path(), "s", &translate_latte);
        cache.set_stage_translators(stubs());
        cache.translate(c.input());
    }
    std::filesystem::remove_all(tmp.path() / "tr");
    // remove the VS stage only
    const auto inputs = latte_vertex_inputs(c.fs, c.vs_regs);
    const auto vkey = vs_stage_key(c.vs, c.vs_regs, vertex_signature(inputs), "s");
    std::filesystem::remove(tmp.path() / "st" / (vkey.hex() + ".nwst"));
    g_vs_calls = g_ps_calls = 0;
    ShaderCache cache(tmp.path(), "s", &translate_latte);
    cache.set_stage_translators(stubs());
    cache.translate(c.input());
    check(g_vs_calls == 1 && g_ps_calls == 0, "C8 PS hit only: exactly one stage translated");
    const auto before = cache.disk().stage_stats();
    check(before.stores == 1, "C8 the missing stage is stored");
}

void C9_pair_hit_skips_stages() {
    test::TempDir tmp;
    const Case c;
    ShaderCache cache(tmp.path(), "s", &translate_latte);
    cache.set_stage_translators(stubs());
    cache.translate(c.input());
    const auto before = cache.disk().stage_stats();
    g_vs_calls = g_ps_calls = 0;
    cache.translate(c.input());
    const auto after = cache.disk().stage_stats();
    check(after.hits == before.hits && after.misses == before.misses && g_vs_calls == 0 &&
              g_ps_calls == 0,
          "C9 a pair hit never touches the stage cache");
}

void C10_assembled_equals_direct() {
    test::TempDir tmp;
    for (const auto& c : {Case{}, [] { Case x; x.vs = fx::nop_vertex_program(); x.ps = fx::sample_program(); return x; }()}) {
        ShaderCache cache(tmp.path(), "s");  // real stage translators
        check(cache.use_stages(), "C10 default cache uses stages");
        const auto assembled = cache.translate(c.input());
        const auto direct = translate_latte(c.input());
        check(same_translation(assembled, direct, false), "C10 assembled == translate_latte (SPIR-V + metadata)");
        // and from a cold pair + warm stages
        std::filesystem::remove_all(tmp.path() / "tr");
        ShaderCache again(tmp.path(), "s");
        check(same_translation(again.translate(c.input()), direct, false),
              "C10 assembled from cached stages == direct");
        std::filesystem::remove_all(tmp.path());
    }
}

void C11_prewarm_rebuilds_from_stages() {
    test::TempDir tmp;
    const Case c;
    g_vs_calls = g_ps_calls = 0;
    {
        ShaderCache cache(tmp.path(), "s", &translate_latte);
        cache.set_stage_translators(stubs());
        const auto t = cache.translate(c.input());
        cache.note_pipeline(t, 0xABCD, 0x80000000u, {});
    }
    std::filesystem::remove_all(tmp.path() / "tr");  // tr/ empty, src/ and st/ present
    g_vs_calls = g_ps_calls = 0;
    ShaderCache cache(tmp.path(), "s", &translate_latte);
    cache.set_stage_translators(stubs());
    int built = 0;
    const auto r = cache.prewarm([&](const PipelineRecord&, const LatteTranslation& t) {
        ++built;
        return !t.vertex_spirv.empty();
    }, 1);
    check(r.entries == 1 && r.built == 1 && built == 1 && g_vs_calls == 0 && g_ps_calls == 0,
          "C11 prewarm rebuilds the entry from src + stages without translating");
}

void C12_non_stage_mode_unchanged() {
    // a custom pair translator keeps the v1 behaviour: no st/ directory
    test::TempDir tmp;
    int calls = 0;
    static int* counter;
    counter = &calls;
    ShaderCache cache(tmp.path(), "s", [](const LatteShaderInput&) {
        ++*counter;
        LatteTranslation t;
        t.vertex_spirv = {0x07230203u};
        t.fragment_spirv = {0x07230203u};
        return t;
    });
    const Case c;
    check(!cache.use_stages(), "C12 custom translator disables stage mode");
    cache.translate(c.input());
    cache.translate(c.input());
    check(calls == 1 && !std::filesystem::exists(tmp.path() / "st"), "C12 no st/ files in v1 mode");
}

}  // namespace

int main() {
    // the patched-shader-list path is opt-in and cached on first use
    setenv("NWIIU_DL_PATCH_SHADERS", "1", 1);
    T1_split_equals_whole();
    T2_pixel_independent_of_vertex();
    T3_vertex_independent_of_pixel();
    T4_vertex_signature_sensitivity();
    T6_unmapped_semantic_throws();
    K1_keys_runtime_shape_equals_scanner_shape();
    K2_keys_depend_on_each_input();
    K3_runtime_wrapper_matches_shared_decode();
    K4_key_path_mismatch_is_detected();
    K6_pair_key_golden();
    K7_endianness_of_loaders();
    C1_stage_roundtrip();
    C2_corrupt_stage_entry_heals();
    C3_foreign_key_is_a_miss();
    C4_other_stamp_misses();
    C5_concurrent_store();
    C6_read_only_never_writes();
    C7_pair_miss_both_stages_hit();
    C8_pair_miss_one_stage_hit();
    C9_pair_hit_skips_stages();
    C10_assembled_equals_direct();
    C11_prewarm_rebuilds_from_stages();
    C12_non_stage_mode_unchanged();
    T5b_stage_keys_follow_translation_gates();
    T5_stage_keys_follow_debug_env();  // last: env writes
    std::printf("shader_stage_test: %d checks passed\n", g_checks);
    return 0;
}
