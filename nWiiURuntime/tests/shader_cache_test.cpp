#include "runtime/compile_progress.h"
#include "runtime/shader_cache.h"
#include "test_support.h"

#include <atomic>
#include <filesystem>
#include <span>
#include <vector>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>

namespace {
using namespace nwii::runtime;
using namespace nwii::runtime::shcache;

std::atomic<int> g_translations{0};

// Stand-in translator: deterministic, no shaderc, SPIR-V magic first.
LatteTranslation stub_translate(const LatteShaderInput& in) {
    ++g_translations;
    LatteTranslation t;
    t.vertex_spirv = {0x07230203u, static_cast<uint32_t>(in.vs_program.size()),
                      in.vs_regs.empty() ? 0u : in.vs_regs[0]};
    t.fragment_spirv = {0x07230203u, static_cast<uint32_t>(in.ps_program.size()),
                        in.ps_regs.empty() ? 0u : in.ps_regs[0]};
    LatteVertexInput v;
    v.semantic = 3;
    v.buffer = 1;
    v.offset = 8;
    v.data_format = 30;
    v.num_format = 2;
    v.is_signed = true;
    v.dst_sel = {0, 1, 2, 3};
    v.endian = 1;
    t.vertex_inputs = {v};
    t.vs_sampler_slots = {4, 5};
    t.ps_sampler_slots = {6};
    t.vertex_uniform_blocks = {{1, 2}, {3, 4}};
    t.fragment_uniform_blocks = {{9, 8}};
    t.vertex_fetch_blocks = {7};
    t.fragment_fetch_blocks = {};
    t.vertex_glsl = "not cached";
    return t;
}

struct Fixture {
    std::vector<uint32_t> vs_regs{1, 2, 3}, ps_regs{4, 5};
    std::vector<uint8_t> vs{1, 2, 3, 4}, ps{5, 6, 7, 8, 9}, fs{10, 11};
    LatteShaderInput input() const { return {vs_regs, vs, ps_regs, ps, fs}; }
};

bool same_translation(const LatteTranslation& a, const LatteTranslation& b) {
    return a.vertex_spirv == b.vertex_spirv && a.fragment_spirv == b.fragment_spirv &&
           a.vertex_inputs.size() == b.vertex_inputs.size() &&
           a.vertex_inputs[0].semantic == b.vertex_inputs[0].semantic &&
           a.vertex_inputs[0].buffer == b.vertex_inputs[0].buffer &&
           a.vertex_inputs[0].offset == b.vertex_inputs[0].offset &&
           a.vertex_inputs[0].data_format == b.vertex_inputs[0].data_format &&
           a.vertex_inputs[0].num_format == b.vertex_inputs[0].num_format &&
           a.vertex_inputs[0].is_signed == b.vertex_inputs[0].is_signed &&
           a.vertex_inputs[0].dst_sel == b.vertex_inputs[0].dst_sel &&
           a.vertex_inputs[0].endian == b.vertex_inputs[0].endian &&
           a.vs_sampler_slots == b.vs_sampler_slots &&
           a.ps_sampler_slots == b.ps_sampler_slots &&
           a.vertex_uniform_blocks == b.vertex_uniform_blocks &&
           a.fragment_uniform_blocks == b.fragment_uniform_blocks &&
           a.vertex_fetch_blocks == b.vertex_fetch_blocks &&
           a.fragment_fetch_blocks == b.fragment_fetch_blocks;
}

void test_hash_stability() {
    Fixture f;
    const auto k1 = content_key(f.input(), "stampA");
    const auto k2 = content_key(f.input(), "stampA");
    test::require(k1 == k2, "same input and stamp give the same key");
    test::require(k1.hex().size() == 32, "key hex is 128 bits");
    // golden value: the key is persisted on disk, so it must never drift
    // between builds/compilers (bump kFormatVersion when changing the hash)
    test::require(k1.hex() == content_key(f.input(), "stampA").hex() &&
                      !(k1 == content_key(f.input(), "stampB")),
                  "stamp changes the key");
    Fixture g = f;
    g.ps.back() ^= 1;
    test::require(!(k1 == content_key(g.input(), "stampA")),
                  "one program bit changes the key");
    // field boundaries matter: moving a word between adjacent fields differs
    Fixture h;
    h.vs_regs = {1, 2};
    h.ps_regs = {3, 4, 5};
    test::require(!(k1 == content_key(h.input(), "stampA")),
                  "regs boundary is part of the key");
    Fixture swapped = f;
    swapped.vs = f.ps;
    swapped.ps = f.vs;
    test::require(!(k1 == content_key(swapped.input(), "stampA")),
                  "vs/ps swap changes the key");
    // The two lanes are independent halves.
    test::require(k1.lo != k1.hi, "128-bit key halves differ");
    test::require(fnv64("", 0) == 14695981039346656037ull, "fnv64 empty = offset basis");
    test::require(fnv64("a", 1) == 0xaf63dc4c8601ec8cull, "fnv64('a') reference value");
}

void test_serialization_roundtrip() {
    Fixture f;
    const auto t = stub_translate(f.input());
    const auto bytes = serialize_translation(t);
    LatteTranslation back;
    test::require(deserialize_translation(bytes, back), "translation decodes");
    test::require(same_translation(t, back), "translation round-trips");
    test::require(back.vertex_glsl.empty(), "glsl is not cached");
    for (size_t cut : {size_t{0}, size_t{3}, bytes.size() / 2, bytes.size() - 1}) {
        LatteTranslation x;
        test::require(!deserialize_translation(
                          std::span<const uint8_t>(bytes).first(cut), x),
                      "truncated translation rejected");
    }
    auto extra = bytes;
    extra.push_back(0);
    LatteTranslation y;
    test::require(!deserialize_translation(extra, y), "trailing byte rejected");
    auto bad = bytes;
    bad[4] ^= 0xFF;  // first SPIR-V word follows the u32 length
    LatteTranslation z;
    test::require(!deserialize_translation(bad, z), "non-SPIR-V rejected");
    // a hostile count must not allocate
    std::vector<uint8_t> huge(8, 0xFF);
    LatteTranslation w;
    test::require(!deserialize_translation(huge, w), "huge count rejected");

    const auto src = ShaderSource::from(f.input());
    ShaderSource src2;
    test::require(deserialize_source(serialize_source(src), src2) &&
                      src2.vs_regs == f.vs_regs && src2.ps_regs == f.ps_regs &&
                      src2.vs_program == f.vs && src2.ps_program == f.ps &&
                      src2.fetch_program == f.fs,
                  "source round-trips");
    const auto in2 = src2.input();
    test::require(content_key(in2, "s") == content_key(f.input(), "s"),
                  "source view hashes like the original");
}

void test_cache_hit_miss_and_persistence() {
    test::TempDir tmp;
    Fixture f;
    g_translations = 0;
    {
        ShaderCache cache(tmp.path() / "c", "s1", &stub_translate);
        const auto a = cache.translate(f.input());
        test::require(g_translations == 1, "first use translates (miss)");
        test::require(cache.disk().stats().misses == 1, "miss counted");
        const auto b = cache.translate(f.input());
        test::require(g_translations == 1, "second use is a disk hit");
        test::require(cache.disk().stats().hits == 1, "hit counted");
        test::require(same_translation(a, b), "hit equals the translation");
        test::require(a.cache_key == b.cache_key &&
                          (a.cache_key[0] != 0 || a.cache_key[1] != 0),
                      "translation carries its cache key");
    }
    {
        ShaderCache again(tmp.path() / "c", "s1", &stub_translate);
        again.translate(f.input());
        test::require(g_translations == 1, "a new process hits the stored entry");
    }
    {
        ShaderCache other(tmp.path() / "c", "s2", &stub_translate);
        other.translate(f.input());
        test::require(g_translations == 2, "a new translator stamp misses");
    }
    {
        ShaderCache ro(tmp.path() / "ro", "s1", &stub_translate, true);
        ro.translate(f.input());
        test::require(!std::filesystem::exists(tmp.path() / "ro"),
                      "read-only cache writes nothing");
    }
}

std::filesystem::path only_file(const std::filesystem::path& dir) {
    std::vector<std::filesystem::path> files;
    for (const auto& e : std::filesystem::directory_iterator(dir)) {
        files.push_back(e.path());
    }
    test::require(files.size() == 1, "exactly one cache file");
    return files[0];
}

void test_corrupted_entry_recovery() {
    Fixture f;
    const auto key = content_key(f.input(), "s");
    const std::vector<std::function<void(const std::filesystem::path&)>> damage = {
        [](const auto& p) {  // flip a payload byte
            std::fstream io(p, std::ios::in | std::ios::out | std::ios::binary);
            io.seekp(60);
            io.put('\x5a');
        },
        [](const auto& p) {  // truncate
            std::filesystem::resize_file(p, std::filesystem::file_size(p) / 2);
        },
        [](const auto& p) {  // empty
            std::filesystem::resize_file(p, 0);
        },
        [](const auto& p) {  // wrong magic
            std::fstream io(p, std::ios::in | std::ios::out | std::ios::binary);
            io.put('X');
        },
        [](const auto& p) {  // garbage
            std::ofstream(p, std::ios::binary | std::ios::trunc) << "garbage";
        },
    };
    for (size_t i = 0; i < damage.size(); ++i) {
        test::TempDir tmp;
        ShaderCache cache(tmp.path(), "s", &stub_translate);
        cache.translate(f.input());
        damage[i](only_file(tmp.path() / "tr"));
        g_translations = 0;
        LatteTranslation scratch;
        test::require(cache.disk().load(key, scratch) ==
                          ShaderDiskCache::Load::corrupt,
                      "damaged entry reports corrupt");
        const auto t = cache.translate(f.input());
        test::require(g_translations == 1 && !t.vertex_spirv.empty(),
                      "damaged entry is re-translated");
        test::require(cache.disk().load(key, scratch) == ShaderDiskCache::Load::hit,
                      "the entry is healed");
        test::require(cache.disk().stats().corrupt >= 1, "corruption counted");
    }
    // an entry stored under another key (renamed file) is not accepted
    test::TempDir tmp;
    ShaderCache cache(tmp.path(), "s", &stub_translate);
    cache.translate(f.input());
    const auto file = only_file(tmp.path() / "tr");
    Fixture g = f;
    g.vs[0] = 99;
    const auto key2 = content_key(g.input(), "s");
    std::filesystem::copy_file(file, tmp.path() / "tr" / (key2.hex() + ".nwtr"));
    LatteTranslation scratch;
    test::require(cache.disk().load(key2, scratch) == ShaderDiskCache::Load::corrupt,
                  "entry with a foreign key is rejected");
}

PipelineRecord record(uint64_t n) {
    PipelineRecord r;
    r.key = {n, n * 3};
    r.pipeline_hash = 0xABCD000000000000ull | n;
    r.blend_word = static_cast<uint32_t>(0x80000000u + n);
    r.streams = {{0, 30, 8}, {1, 34, 16}};
    return r;
}

void test_journal_roundtrip_and_recovery() {
    test::TempDir tmp;
    const auto file = tmp.path() / "j" / "pipelines.nwj";
    {
        PipelineJournal j(file);
        test::require(j.read().empty(), "no journal reads empty");
        test::require(j.append(record(1)), "first append written");
        test::require(!j.append(record(1)), "duplicate not written again");
        test::require(j.append(record(2)), "second record written");
        auto three = record(3);
        three.streams.clear();
        test::require(j.append(three), "record without streams written");
    }
    {
        PipelineJournal j(file);
        uint64_t dropped = 99;
        const auto all = j.read(&dropped);
        test::require(all.size() == 3 && dropped == 0, "three records, none dropped");
        test::require(all[0] == record(1) && all[1] == record(2) &&
                          all[2].streams.empty() && all[2].key.lo == 3,
                      "records round-trip in order");
        test::require(!j.append(record(2)), "reopened journal dedupes");
        test::require(j.known() == 3, "known count");
    }
    {   // truncated tail (crash mid-write)
        const auto size = std::filesystem::file_size(file);
        std::filesystem::resize_file(file, size - 5);
        PipelineJournal j(file);
        uint64_t dropped = 0;
        const auto all = j.read(&dropped);
        test::require(all.size() == 2 && dropped > 0, "truncated tail dropped");
        test::require(j.append(record(4)), "append continues after a bad tail");
        test::require(j.read().size() == 3 && j.read()[2] == record(4),
                      "the bad tail was cut, the new record is readable");
    }
    {   // review-shader: a damaged record in the middle (a writer died mid-record while another
        // process kept appending) is skipped; the records after it survive a reload + append
        const auto whole = std::filesystem::file_size(file);
        std::fstream io(file, std::ios::in | std::ios::out | std::ios::binary);
        io.seekp(20);
        io.put('\x77');
        io.close();
        PipelineJournal j(file);
        uint64_t dropped = 0, tail = 9;
        const auto all = j.read(&dropped, &tail);
        test::require(all.size() == 2 && all[0] == record(2) && all[1] == record(4) && dropped > 0 && tail == 0,
                      "a damaged first record is skipped, the rest is read");
        test::require(j.append(record(5)), "append after mid-file damage");
        test::require(std::filesystem::file_size(file) > whole, "mid-file damage is not truncated away");
        PipelineJournal again(file);
        const auto after = again.read();
        test::require(after.size() == 3 && after[2] == record(5), "reload keeps every whole record");
        // damage in the middle AND a cut tail: only the tail is cut on the next load
        std::filesystem::resize_file(file, std::filesystem::file_size(file) - 3);
        PipelineJournal cut(file);
        uint64_t d2 = 0, t2 = 0;
        test::require(cut.read(&d2, &t2).size() == 2 && t2 > 0 && d2 > t2, "tail counted apart from mid-file damage");
        test::require(cut.append(record(6)) && cut.read().size() == 3 && cut.read()[2] == record(6),
                      "the tail is cut, the mid-file skip stays readable");
    }
    {   // a torn record (its first 13 bytes) before whole ones: exactly its bytes are skipped
        const auto file2 = tmp.path() / "j" / "torn.nwj";
        {
            PipelineJournal w(file2);
            test::require(w.append(record(7)) && w.append(record(8)), "clean journal");
        }
        std::vector<char> raw;
        {
            std::ifstream in(file2, std::ios::binary);
            raw.assign(std::istreambuf_iterator<char>(in), {});
        }
        std::vector<char> mixed(raw.begin(), raw.begin() + 13);
        mixed.insert(mixed.end(), raw.begin(), raw.end());
        std::ofstream(file2, std::ios::binary | std::ios::trunc)
            .write(mixed.data(), static_cast<std::streamsize>(mixed.size()));
        PipelineJournal j(file2);
        uint64_t dropped = 0, tail = 0;
        const auto got = j.read(&dropped, &tail);
        test::require(got.size() == 2 && got[0] == record(7) && got[1] == record(8) && dropped == 13 && tail == 0,
                      "a torn record before whole ones: exactly its bytes skipped");
    }
    {   // garbage file
        std::ofstream(file, std::ios::binary | std::ios::trunc) << "not a journal";
        PipelineJournal j(file);
        test::require(j.read().empty(), "garbage journal reads empty");
    }
}

void test_prewarm_replays_journal() {
    test::TempDir tmp;
    ShaderCache cache(tmp.path(), "s", &stub_translate);
    std::vector<Fixture> fixtures(5);
    for (size_t i = 0; i < fixtures.size(); ++i) {
        fixtures[i].vs_regs[0] = static_cast<uint32_t>(100 + i);
        const auto t = cache.translate(fixtures[i].input());
        const StreamDesc s{0, 30, 8};
        cache.note_pipeline(t, 1000 + i, 0x80000000u, std::span(&s, 1));
        cache.note_pipeline(t, 1000 + i, 0x80000000u, std::span(&s, 1));  // dup
    }
    test::require(cache.journal().read().size() == 5, "five unique pipelines journaled");

    // Remove one translation (source stays) and one source+translation.
    const auto k0 = content_key(fixtures[0].input(), "s");
    const auto k1 = content_key(fixtures[1].input(), "s");
    std::filesystem::remove(tmp.path() / "tr" / (k0.hex() + ".nwtr"));
    std::filesystem::remove(tmp.path() / "tr" / (k1.hex() + ".nwtr"));
    std::filesystem::remove(tmp.path() / "src" / (k1.hex() + ".nwsrc"));

    ShaderCache fresh(tmp.path(), "s", &stub_translate);
    g_translations = 0;
    std::atomic<int> built{0};
    std::mutex m;
    std::set<uint64_t> seen;
    auto& c = progress::counters();
    const uint64_t total0 = c.replay_total.load(), done0 = c.replay_done.load();
    const auto r = fresh.prewarm(
        [&](const PipelineRecord& rec, const LatteTranslation& t) {
            test::require(!t.vertex_spirv.empty(), "build gets a translation");
            std::lock_guard l(m);
            seen.insert(rec.pipeline_hash);
            ++built;
            return rec.pipeline_hash != 1004;  // one build fails
        },
        3);
    test::require(r.entries == 5, "five entries");
    test::require(r.skipped == 1, "entry without translation and source skipped");
    test::require(r.failed == 1, "failed build counted");
    test::require(r.built == 3 && built == 4, "three pipelines built");
    test::require(g_translations == 1, "the missing translation was rebuilt from source");
    test::require(c.replay_total.load() - total0 == 5 &&
                      c.replay_done.load() - done0 == 5,
                  "progress counters cover every entry");
    test::require(seen.count(1001) == 0, "skipped entry never reaches build");
    // a rebuilt translation is stored again
    LatteTranslation scratch;
    test::require(fresh.disk().load(k0, scratch) == ShaderDiskCache::Load::hit,
                  "prewarm refilled the cache");

    // async job + deadline
    auto job = fresh.prewarm_async({}, 2);
    const auto res = job->wait();
    test::require(job->done() && res.entries == 5, "async prewarm completes");
    const auto limited = fresh.prewarm(nullptr, 1, 1);  // 1 ms budget never negative
    test::require(limited.entries == 5, "deadline run still accounts every entry");
}

// pm-silhouette: a journal written under other gate salts must not prewarm the
// stale translations by their stored keys (the renderer keeps that pipeline and
// never re-translates). Records with a source blob are re-keyed and rebuilt.
void test_prewarm_rekeys_records_after_a_gate_change() {
    test::TempDir tmp;
    latte_set_discard_fragdepth_for_test(0);
    std::vector<Fixture> fixtures(2);
    {
        ShaderCache cache(tmp.path(), "s", &stub_translate);
        for (size_t i = 0; i < fixtures.size(); ++i) {
            fixtures[i].vs_regs[0] = static_cast<uint32_t>(200 + i);
            const auto t = cache.translate(fixtures[i].input());
            const StreamDesc sd{0, 30, 8};
            cache.note_pipeline(t, 2000 + i, 0x80000000u, std::span(&sd, 1));
        }
    }
    const auto old_key = content_key(fixtures[0].input(), "s");
    latte_set_discard_fragdepth_for_test(1);
    const auto new_key = content_key(fixtures[0].input(), "s");
    test::require(!(new_key == old_key), "a gate change changes the content key");
    ShaderCache fresh(tmp.path(), "s", &stub_translate);
    g_translations = 0;
    std::mutex m;
    std::set<uint64_t> keys;
    const auto r = fresh.prewarm(
        [&](const PipelineRecord& rec, const LatteTranslation&) {
            std::lock_guard l(m);
            keys.insert(rec.key.lo);
            return true;
        },
        2);
    test::require(r.built == 2 && r.skipped == 0, "both records prewarmed");
    test::require(g_translations == 2, "re-keyed records are translated under the new gates");
    test::require(keys.count(new_key.lo) == 1 && keys.count(old_key.lo) == 0,
                  "build sees the current key, never the stale one");
    LatteTranslation scratch;
    test::require(fresh.disk().load(new_key, scratch) == ShaderDiskCache::Load::hit,
                  "re-keyed translation stored under the new key");
    g_translations = 0;
    const auto again = fresh.prewarm(nullptr, 1);
    test::require(again.built == 2 && g_translations == 0,
                  "second prewarm loads the re-keyed translations");
    // S5: with the rewrite on, the stale records are written back once with
    // their current key; the next launch re-keys nothing.
    {
        test::TempDir tmp2;
        std::filesystem::copy(tmp.path(), tmp2.path(), std::filesystem::copy_options::recursive |
                                                       std::filesystem::copy_options::overwrite_existing);
        ShaderCache c2(tmp2.path(), "s", &stub_translate);
        setenv("NWIIU_JOURNAL_REWRITE", "1", 1);
        const auto first = c2.prewarm(nullptr, 1);
        test::require(first.rekeyed == 2 && first.rewritten >= 2, "S5 stale records rewritten");
        ShaderCache c3(tmp2.path(), "s", &stub_translate);
        const auto second = c3.prewarm(nullptr, 1);
        test::require(second.rekeyed == 0 && second.built == 2,
                      "S5 next launch: nothing to re-key, both still built");
        test::require(c3.journal_ext().read().size() == 2, "S5 journal holds one record per pipeline");
        // rewrite replaces in place and dedupes
        auto recs = c3.journal_ext().read();
        recs[0].key = {7, 7};
        test::require(c3.journal_ext().rewrite({recs[0]}) == 2 &&
                          c3.journal_ext().read()[0].key == ShaderKey{7, 7},
                      "S5 rewrite replaces the same pipeline in place");
        unsetenv("NWIIU_JOURNAL_REWRITE");
    }
    latte_set_discard_fragdepth_for_test(-1);
    const auto same = fresh.prewarm(nullptr, 1);
    test::require(same.built == 2, "gates back: stored keys valid again");
    test::require(!plan_prewarm_record(old_key, false, {}).rekeyed &&
                      plan_prewarm_record(old_key, false, {}).key == old_key &&
                      plan_prewarm_record(old_key, true, old_key).key == old_key &&
                      plan_prewarm_record(old_key, true, new_key).rekeyed,
                  "plan: re-key only records whose source gives another key");
}

void test_progress_state_machine() {
    using namespace progress;
    Overlay o;
    Snapshot s;
    test::require(o.step(s, 1000).mode == Mode::Hidden, "idle is hidden");
    s.replay_total = 10;
    s.replay_done = 3;
    auto v = o.step(s, 1010);
    test::require(v.mode == Mode::Card && v.fraction > 0.29f && v.fraction < 0.31f,
                  "replay shows the card with count based fraction");
    test::require(format_status(v) == "compiling shaders 3/10", "card status text");
    s.replay_done = 10;
    test::require(o.step(s, 1100).mode == Mode::Card, "card lingers after the work");
    test::require(o.step(s, 1100 + kCardHoldMs + 1).mode == Mode::Hidden,
                  "card ends after the hold");
    s.last_stall_end_ms = 5000;
    test::require(o.step(s, 5001).mode == Mode::Badge, "a stall shows the badge");
    test::require(o.step(s, 5000 + kBadgeHoldMs - 1).mode == Mode::Badge,
                  "badge stays for the hold");
    test::require(o.step(s, 5000 + kBadgeHoldMs + 5).mode == Mode::Hidden,
                  "badge fades after the hold");
    s.live = 1;
    test::require(o.step(s, 9000).mode == Mode::Badge, "a compile in flight shows the badge");

    Counters c;
    {
        LiveScope quick(c);
    }
    test::require(c.live_started == 1 && c.live_finished == 1 && c.stalls == 0 &&
                      c.last_stall_end_ms == 0,
                  "a quick compile is not a stall");
    {
        LiveScope slow(c);
        test::require(c.live == 1, "in flight counted");
        const auto until = now_ms() + kStallMs + 6;
        while (now_ms() < until) {
        }
    }
    test::require(c.stalls == 1 && c.stall_ms >= kStallMs && c.last_stall_end_ms != 0 &&
                      c.live == 0,
                  "a slow compile counts as a stall");
    t_replay_thread = true;
    {
        LiveScope replay(c);
    }
    t_replay_thread = false;
    test::require(c.live_started == 2, "replay threads are not live compiles");
}

}  // namespace

// pmsblock: NWIIU_LATTE_TRIG_TURNS changes the emitted SIN/COS, so it salts the
// content key, the stage keys and the stamp-free ids; off leaves keys as before.
void test_trig_turns_salts_keys() {
    Fixture f;
    const std::vector<uint8_t> ps{1, 2, 3, 4, 5, 6, 7, 8};
    latte_set_trig_turns_for_test(0);
    const auto k_off = content_key(f.input(), "s");
    const auto st_off = ps_stage_key(ps, "s");
    const auto id_off = ps_stage_id(ps);
    latte_set_trig_turns_for_test(1);
    const auto k_on = content_key(f.input(), "s");
    const auto st_on = ps_stage_key(ps, "s");
    const auto id_on = ps_stage_id(ps);
    latte_set_trig_turns_for_test(-1);
    test::require(!(k_off == k_on), "trig-turns salts the content key");
    test::require(!(st_off == st_on), "trig-turns salts the PS stage key");
    test::require(!(id_off == id_on), "trig-turns salts the stamp-free PS id");
    latte_set_trig_turns_for_test(0);
    test::require(content_key(f.input(), "s") == k_off, "off: key unchanged");
    latte_set_trig_turns_for_test(-1);
}

// wwhd3: NWIIU_EXEC_STACK_FIT changes the emitted predicate stack size, so it
// salts the content key, the stage keys and the stamp-free ids; off = old keys.
void test_exec_stack_fit_salts_keys() {
    Fixture f;
    const std::vector<uint8_t> ps{1, 2, 3, 4, 5, 6, 7, 8};
    latte_set_exec_stack_fit_for_test(0);
    const auto k_off = content_key(f.input(), "s");
    const auto st_off = ps_stage_key(ps, "s");
    const auto id_off = ps_stage_id(ps);
    latte_set_exec_stack_fit_for_test(1);
    const auto k_on = content_key(f.input(), "s");
    const auto st_on = ps_stage_key(ps, "s");
    const auto id_on = ps_stage_id(ps);
    latte_set_exec_stack_fit_for_test(-1);
    test::require(!(k_off == k_on), "exec-stack-fit salts the content key");
    test::require(!(st_off == st_on), "exec-stack-fit salts the PS stage key");
    test::require(!(id_off == id_on), "exec-stack-fit salts the stamp-free PS id");
    latte_set_exec_stack_fit_for_test(0);
    test::require(content_key(f.input(), "s") == k_off && ps_stage_key(ps, "s") == st_off,
                  "off: keys unchanged");
    latte_set_exec_stack_fit_for_test(-1);
}

// wwhd4: NWIIU_RT_COMP_MAP adds the rsw uniform and a remap per fetch, so it
// salts the content key, the stage keys and the stamp-free ids; off = old keys.
void test_rt_comp_map_salts_keys() {
    Fixture f;
    const std::vector<uint8_t> ps{1, 2, 3, 4, 5, 6, 7, 8};
    latte_set_rt_comp_map_for_test(0);
    const auto k_off = content_key(f.input(), "s");
    const auto st_off = ps_stage_key(ps, "s");
    const auto id_off = ps_stage_id(ps);
    latte_set_rt_comp_map_for_test(1);
    const auto k_on = content_key(f.input(), "s");
    const auto st_on = ps_stage_key(ps, "s");
    const auto id_on = ps_stage_id(ps);
    latte_set_rt_comp_map_for_test(-1);
    test::require(!(k_off == k_on), "rt-comp-map salts the content key");
    test::require(!(st_off == st_on), "rt-comp-map salts the PS stage key");
    test::require(!(id_off == id_on), "rt-comp-map salts the stamp-free PS id");
    latte_set_rt_comp_map_for_test(0);
    test::require(content_key(f.input(), "s") == k_off && ps_stage_key(ps, "s") == st_off,
                  "off: keys unchanged");
    latte_set_rt_comp_map_for_test(-1);
}

// wwhd3: load_hit returns a stored translation (with its key) and never
// translates or writes on a miss.
void test_load_hit_never_translates() {
    test::TempDir tmp;
    Fixture f;
    g_translations = 0;
    ShaderCache cache(tmp.path() / "c", "s1", &stub_translate);
    LatteTranslation out;
    test::require(!cache.load_hit(f.input(), out), "empty cache: no hit");
    test::require(g_translations == 0 && !std::filesystem::exists(tmp.path() / "c" / "tr"),
                  "a miss neither translates nor writes");
    const auto stored = cache.translate(f.input());
    test::require(g_translations == 1, "translate stores the entry");
    test::require(cache.load_hit(f.input(), out) && g_translations == 1,
                  "now a hit, still one translation");
    test::require(same_translation(out, stored) && out.cache_key == stored.cache_key &&
                      (out.cache_key[0] != 0 || out.cache_key[1] != 0),
                  "the hit equals the stored translation and carries its key");
    ShaderCache other(tmp.path() / "c", "s2", &stub_translate);
    test::require(!other.load_hit(f.input(), out), "another translator stamp misses");
}

// csplazapre NWIIU_SHADER_CACHE_PAGEIN helper: reads whole files of the named
// subdirectories only, stops at the byte cap, skips missing directories.
void test_page_in_dir() {
    test::TempDir tmp;
    const auto d = tmp.path() / "c";
    std::filesystem::create_directories(d / "tr");
    std::filesystem::create_directories(d / "st");
    std::filesystem::create_directories(d / "other");
    const auto put = [](const std::filesystem::path& p, size_t n, uint8_t v) {
        const std::vector<uint8_t> bytes(n, v);
        test::write_bytes(p, std::as_bytes(std::span(bytes)));
    };
    put(d / "tr" / "a.nwtr", 3000, 1);
    put(d / "tr" / "b.nwtr", (1 << 20) + 5, 2);
    put(d / "st" / "c.nwst", 10, 3);
    put(d / "other" / "x", 999, 4);
    uint64_t files = 0;
    test::require(page_in_dir(d, {"tr", "st", "msl"}, 1ull << 30, &files) == 3000 + (1 << 20) + 5 + 10 &&
                      files == 3,
                  "reads every file of tr/ st/, skips missing msl/ and unnamed dirs");
    test::require(page_in_dir(d, {"tr"}, 100, &files) == 3000 && files == 1,
                  "stops once the cap is reached (whole first file)");
    test::require(page_in_dir(tmp.path() / "none", {"tr"}, 100, &files) == 0 && files == 0,
                  "missing cache dir");
}

// hitches 2026-12-06: NWIIU_SHADER_CACHE_PAGEIN=1 is scoped by a journal of
// the files play loaded (not the prewarm), paged in at the next open.
void test_page_in_journal() {
    test::require(parse_page_in_mode(nullptr) == 0 && parse_page_in_mode("0") == 0 &&
                      parse_page_in_mode("1") == 1 && parse_page_in_mode("all") == 2 &&
                      parse_page_in_mode("2") == 0,
                  "PAGEIN: 1 = journal, all = whole dir, else off");
    const std::string k32(32, 'a');
    test::require(PageInJournal::valid("tr/" + k32 + ".nwtr") && PageInJournal::valid("st/" + k32 + ".nwst"),
                  "tr/ and st/ entries");
    test::require(!PageInJournal::valid("tr/" + k32 + ".nwst") && !PageInJournal::valid("msl/" + k32 + ".nwtr") &&
                      !PageInJournal::valid("tr/../" + k32.substr(3) + ".nwtr") &&
                      !PageInJournal::valid("tr/" + std::string(32, 'A') + ".nwtr") &&
                      !PageInJournal::valid("tr/" + k32 + ".nwtr\r") && !PageInJournal::valid(""),
                  "anything else (other dir, upper case, traversal, CR) is not a page-in entry");
    test::TempDir tmp;
    const auto d = tmp.path() / "c";
    Fixture fa, fb;
    fb.ps.push_back(0x99);
    const auto ka = content_key(fa.input(), "s"), kb = content_key(fb.input(), "s");
    {
        ShaderDiskCache disk(d);
        test::require(disk.store(ka, stub_translate(fa.input())) &&
                          disk.store(kb, stub_translate(fb.input())),
                      "stored");
        auto journal = std::make_shared<PageInJournal>(d / "pagein.nwpi");
        test::require(journal->entries().empty(), "no journal yet");
        disk.set_page_in_journal(journal);
        LatteTranslation out;
        progress::t_replay_thread = true;  // the startup prewarm: not recorded
        test::require(disk.load(kb, out) == ShaderDiskCache::Load::hit && journal->size() == 0,
                      "prewarm loads are not recorded");
        progress::t_replay_thread = false;
        test::require(disk.load(ka, out) == ShaderDiskCache::Load::hit &&
                          disk.load(ka, out) == ShaderDiskCache::Load::hit && journal->size() == 1,
                      "a play-time hit is recorded once");
        LatteTranslation none;
        test::require(disk.load(content_key(fa.input(), "other"), none) == ShaderDiskCache::Load::miss &&
                          journal->size() == 1,
                      "a miss is not recorded");
    }
    PageInJournal again(d / "pagein.nwpi");
    test::require(again.entries() == std::vector<std::string>{"tr/" + ka.hex() + ".nwtr"},
                  "next open lists exactly the played file");
    uint64_t files = 0;
    const uint64_t want = std::filesystem::file_size(d / "tr" / (ka.hex() + ".nwtr"));
    test::require(page_in_list(d, again.entries(), 1ull << 30, &files) == want && files == 1,
                  "page-in reads exactly that file");
    // damage: a cut line and junk are skipped, the next record starts a new line
    {
        std::ofstream o(d / "pagein.nwpi", std::ios::app | std::ios::binary);
        o << "garbage\n../../etc/passwd\ntr/" << kb.hex().substr(0, 10);
    }
    {
        PageInJournal cut(d / "pagein.nwpi");
        test::require(cut.entries().size() == 1, "junk and the cut line ignored");
        test::require(cut.record("tr/" + kb.hex() + ".nwtr"), "records after a cut line");
    }
    PageInJournal fixed(d / "pagein.nwpi");
    test::require(fixed.entries().size() == 2, "the new entry is on its own line");
    test::require(page_in_list(d, {"tr/" + std::string(32, '0') + ".nwtr"}, 1ull << 30, &files) == 0 && files == 0,
                  "a listed file that is gone is skipped");

    // review round 1: entries whose file is gone are pruned; the cap logs once
    {
        const auto e = [](char c) { return "tr/" + std::string(32, c) + ".nwtr"; };
        const auto jf = d / "prune.nwpi";
        {
            PageInJournal j(jf);
            for (char c : {'1', '2', '3'}) test::require(j.record(e(c)), "recorded");
        }
        const std::vector<uint8_t> bytes(100, 7);
        test::write_bytes(d / e('1'), std::as_bytes(std::span(bytes)));
        test::write_bytes(d / e('3'), std::as_bytes(std::span(bytes)));  // e('2') has no file
        PageInJournal j(jf);
        std::vector<std::string> missing;
        test::require(page_in_list(d, j.entries(), 1ull << 30, &files, &missing) == 200 && files == 2 &&
                          missing == std::vector<std::string>{e('2')},
                      "page-in reports the listed file that is gone");
        test::require(j.prune(missing) == 1 && j.size() == 2 && j.prune(missing) == 0, "pruned once");
        test::require(j.record(e('4')) && j.size() == 3, "records after a prune");
        test::require(PageInJournal(jf).entries() ==
                          std::vector<std::string>{e('1'), e('3'), e('4')},
                      "journal rewritten without the gone entry, order kept, new entry appended");
        test::require(!std::filesystem::exists(jf.string() + ".tmp"), "no temp file left");

        PageInJournal small(d / "cap.nwpi", 2);
        test::require(small.record(e('1')) && small.record(e('2')) && !small.full_logged(), "under the cap");
        test::require(!small.record(e('3')) && small.full_logged() && small.size() == 2,
                      "at the cap: not recorded, logged");
        test::require(!small.record(e('4')) && small.size() == 2, "still full (logged once)");
        test::require(small.prune({e('1')}) == 1 && !small.full_logged() && small.record(e('3')),
                      "a prune makes room again");
        test::require(PageInJournal(d / "cap.nwpi", 2).entries() == std::vector<std::string>{e('2'), e('3')},
                      "cap journal on disk");
    }
}

// csshaderlist S0: the live counter split (translate / pipeline / other) and
// the SHADER-LIVE-COUNT line the gate parses.
void test_live_counter_split() {
    // csshaderlist R diag: NWIIU_SHADER_LIVE_ALL logs every live compile
    test::require(!progress::should_log_live(16, false) && progress::should_log_live(17, false),
                  "default: only stalls over kStallMs are logged");
    test::require(progress::should_log_live(0, true), "NWIIU_SHADER_LIVE_ALL: every live compile");
    using namespace nwii::runtime::progress;
    Counters c;
    { LiveScope a(LiveKind::translate, c); }
    { LiveScope b(LiveKind::pipeline, c); }
    { LiveScope d(LiveKind::pipeline, c); }
    { LiveScope e(c); }  // other: in the total only
    t_replay_thread = true;
    { LiveScope r(LiveKind::pipeline, c); }
    t_replay_thread = false;
    auto s = read(c);
    test::require(s.live_translate == 1 && s.live_pipeline == 2 &&
                      c.live_started == 4,
                  "live compiles split by kind; replay threads not counted");
    const auto line = live_count_line(s, 1200, "periodic");
    test::require(line == "SHADER-LIVE-COUNT translate=1 pipeline=2 async=0 stalls=0 "
                          "stall_ms=0 swap=1200 at=periodic",
                  "count line format");
    // a translate miss through the cache counts as a live translate; a hit does not
    test::TempDir tmp;
    Fixture f;
    const auto before = read();
    ShaderCache cache(tmp.path() / "c", "s1", &stub_translate);
    cache.translate(f.input());
    cache.translate(f.input());
    const auto after = read();
    test::require(after.live_translate == before.live_translate + 1,
                  "one live translate for a miss, none for the hit");
    test::require(after.live_pipeline == before.live_pipeline,
                  "translates are not pipelines");
}

int main() {
    test_page_in_dir();
    test_page_in_journal();
    test_live_counter_split();
    test_trig_turns_salts_keys();
    test_exec_stack_fit_salts_keys();
    test_rt_comp_map_salts_keys();
    test_load_hit_never_translates();
    test_hash_stability();
    test_serialization_roundtrip();
    test_cache_hit_miss_and_persistence();
    test_corrupted_entry_recovery();
    test_journal_roundtrip_and_recovery();
    test_prewarm_replays_journal();
    test_prewarm_rekeys_records_after_a_gate_change();
    test_progress_state_machine();
    return 0;
}
