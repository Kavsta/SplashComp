// csplazapre NWIIU_TEX_PRELOAD policy (runtime/tex_preload.h) on synthetic
// data: env parsing, surface eligibility, the GX2InitTextureRegs feed, the
// decode worker pool (every job runs once, results complete, safe teardown),
// the per-swap byte budget, lead buckets and the stats line.
#include "runtime/tex_preload.h"
#include "test_support.h"

#include <algorithm>
#include <cstdio>
#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <numeric>
#include <string>
#include <vector>

namespace {
using namespace nwii::runtime::texpreload;

void test_parse() {
    test::require(parse_mode(nullptr) == 0 && parse_mode("") == 0 && parse_mode("0") == 0,
                  "unset / 0 = off");
    test::require(parse_mode("1") == 1 && parse_mode("2") == 2, "1 = preload, 2 = trace");
    test::require(parse_mode("3") == 0 && parse_mode("11") == 0 && parse_mode("on") == 0,
                  "anything else = off");
    test::require(parse_budget_bytes(nullptr) == (uint64_t{32} << 20), "default 32 MB");
    test::require(parse_budget_bytes("8") == (uint64_t{8} << 20), "8 MB");
    test::require(parse_budget_bytes("0") == (uint64_t{32} << 20) &&
                      parse_budget_bytes("2000") == (uint64_t{32} << 20) &&
                      parse_budget_bytes("4x") == (uint64_t{32} << 20),
                  "bad budget = default");
    test::require(parse_threads(nullptr) == 2 && parse_threads("4") == 4 &&
                      parse_threads("0") == 2 && parse_threads("9") == 2,
                  "threads 1..8, default 2");
}

SurfaceDesc tex2d() {
    // 256x256 BC1 texture, use = TEXTURE
    return {1, 256, 256, 1, 0, 1, 0x31, 0x10000000, 256 * 256 / 2};
}

void test_eligible() {
    test::require(eligible(tex2d()), "plain 2D BC1 texture");
    for (const uint32_t f : {0x01u, 0x19u, 0x1Au, 0x41Au, 0x31u, 0x431u, 0x33u, 0x34u, 0x35u, 0x235u}) {
        SurfaceDesc s = tex2d();
        s.format = f;
        test::require(eligible(s), "decodable format");
    }
    for (const uint32_t f : {0x05u, 0x07u, 0x0Eu, 0x10u, 0x11u, 0x16u, 0x32u, 0x00u}) {
        SurfaceDesc s = tex2d();
        s.format = f;
        test::require(!eligible(s), "format without a bulk CPU decode");
    }
    SurfaceDesc s = tex2d();
    s.dim = 3;  // cube
    test::require(!eligible(s), "cube");
    s = tex2d();
    s.dim = 4;  // 2D array
    s.depth = 6;
    test::require(!eligible(s), "array");
    s = tex2d();
    s.depth = 2;
    test::require(!eligible(s), "depth > 1");
    s = tex2d();
    s.aa = 1;
    test::require(!eligible(s), "multisample");
    for (const uint32_t use : {2u, 3u, 4u, 5u, 8u, 9u}) {
        s = tex2d();
        s.use = use;
        test::require(!eligible(s), "render target / depth / scan use");
    }
    s = tex2d();
    s.use = 0x80000001u;  // FTV flag bit
    test::require(eligible(s), "high use bits do not matter");
    s = tex2d();
    s.image = 0;
    test::require(!eligible(s), "null image");
    s = tex2d();
    s.image_size = 0;
    test::require(!eligible(s), "empty image");
    s = tex2d();
    s.image_size = (64u << 20) + 1;
    test::require(!eligible(s), "image over 64 MB");
    s = tex2d();
    s.width = 8193;
    test::require(!eligible(s), "too wide");
    s = tex2d();
    s.height = 0;
    test::require(!eligible(s), "zero height");
    test::require(is_bc(0x31) && is_bc(0x435) && !is_bc(0x1A) && !is_bc(0x01), "is_bc");
}

void test_feed() {
    InitFeed f;
    for (uint32_t i = 0; i < 10; ++i) f.push(0x1000 + i * 0x9C);
    auto v = f.drain();
    test::require(v.size() == 10 && v.front() == 0x1000 && v.back() == 0x1000 + 9 * 0x9C,
                  "drain returns pushes in order");
    test::require(f.drain().empty(), "drain empties the feed");
    for (size_t i = 0; i < InitFeed::kCap + 5; ++i) f.push(static_cast<uint32_t>(i));
    test::require(f.drain().size() == InitFeed::kCap && f.dropped() == 5, "cap drops the excess");
}

struct Job {
    int id;
    std::vector<uint8_t> bytes;
};

void test_pool() {
    std::atomic<int> runs{0};
    {
        Pool<Job> pool(3);
        for (int i = 0; i < 500; ++i) {
            pool.submit([i, &runs] {
                ++runs;
                // synthetic "decode": i bytes of value i & 0xFF
                return Job{i, std::vector<uint8_t>(static_cast<size_t>(i % 64), uint8_t(i & 0xFF))};
            });
        }
        pool.wait_idle();
        test::require(pool.pending() == 0, "idle after wait");
        auto ready = pool.take_ready();
        test::require(ready.size() == 500 && runs == 500, "every job ran once");
        std::vector<int> ids;
        for (const auto& j : ready) {
            ids.push_back(j.id);
            test::require(j.bytes.size() == static_cast<size_t>(j.id % 64) &&
                              std::all_of(j.bytes.begin(), j.bytes.end(),
                                          [&](uint8_t b) { return b == uint8_t(j.id & 0xFF); }),
                          "result belongs to its job");
        }
        std::sort(ids.begin(), ids.end());
        std::vector<int> want(500);
        std::iota(want.begin(), want.end(), 0);
        test::require(ids == want, "all ids once");
        test::require(pool.take_ready().empty(), "take_ready empties");
        // jobs still queued at teardown run before the workers exit
        for (int i = 0; i < 50; ++i) pool.submit([i] { return Job{i, {}}; });
    }
    test::require(runs == 500, "teardown joins the workers");
}

void test_budget() {
    std::deque<int> ready{10, 20, 30, 40};
    std::vector<int> out;
    const auto id = [](int v) { return static_cast<uint64_t>(v); };
    uint64_t used = take_within_budget(ready, 35, id, out);
    test::require(out == std::vector<int>{10, 20} && used == 30 && ready.size() == 2,
                  "takes FIFO while it fits");
    out.clear();
    used = take_within_budget(ready, 5, id, out);
    test::require(out == std::vector<int>{30} && used == 30, "first item always taken");
    out.clear();
    used = take_within_budget(ready, 1000, id, out);
    test::require(out == std::vector<int>{40} && ready.empty(), "drains");
    out.clear();
    test::require(take_within_budget(ready, 10, id, out) == 0 && out.empty(), "empty queue");
    std::deque<int> exact{5, 5, 5};
    used = take_within_budget(exact, 10, id, out);
    test::require(out.size() == 2 && used == 10 && exact.size() == 1, "stops at the budget");
}

void test_stats() {
    test::require(lead_bucket(0) == 0 && lead_bucket(1) == 1 && lead_bucket(2) == 1 &&
                      lead_bucket(3) == 2 && lead_bucket(10) == 2 && lead_bucket(11) == 3 &&
                      lead_bucket(60) == 3 && lead_bucket(61) == 4 && lead_bucket(100000) == 4,
                  "lead buckets");
    Stats s;
    s.inits = 7;
    s.adopted = 3;
    s.adopted_bytes = 3u << 20;
    s.lead = {1, 2, 3, 4, 5};
    const std::string l = s.line(3450, 2, 1);
    test::require(l.rfind("TEX-PRELOAD swap=3450 inits=7 ", 0) == 0 &&
                      l.find(" adopted=3 adopted_mb=3.0 ") != std::string::npos &&
                      l.find(" lead=1/2/3/4/5 pending=2 unused=1") != std::string::npos,
                  "stats line");
    Stats t = s;
    test::require(t == s, "equal");
    ++t.hits;
    test::require(!(t == s), "differs");
}
void test_content_key_and_list() {
    const uint64_t k = content_key(0x1234, 256, 256, 0x31, 32768, 4, 0xD0000, 256, 0x00010203);
    test::require(k == content_key(0x1234, 256, 256, 0x31, 32768, 4, 0xD0000, 256, 0x00010203),
                  "key is deterministic");
    test::require(k != content_key(0x1235, 256, 256, 0x31, 32768, 4, 0xD0000, 256, 0x00010203) &&
                      k != content_key(0x1234, 128, 256, 0x31, 32768, 4, 0xD0000, 256, 0x00010203) &&
                      k != content_key(0x1234, 256, 256, 0x33, 32768, 4, 0xD0000, 256, 0x00010203) &&
                      k != content_key(0x1234, 256, 256, 0x31, 32768, 4, 0xD0000, 256, 0x03020100),
                  "signature, size, format and component map change the key");
    // no address in the key: the same content at another address = same key (by construction)
    const std::string path = (std::filesystem::temp_directory_path() / "tex_preload_list_test.txt").string();
    std::remove(path.c_str());
    {
        UseList off;
        test::require(!off.enabled() && !off.add(1) && !off.contains(1), "no path = off");
        UseList list(path);
        test::require(list.enabled() && list.size() == 0, "missing file = empty list");
        test::require(list.add(k) && !list.add(k) && list.add(0xFFFFFFFFFFFFFFFFull) && list.add(7),
                      "add reports new keys once");
        test::require(list.contains(k) && list.contains(7) && !list.contains(8), "contains");
    }
    {
        FILE* f = std::fopen(path.c_str(), "a");
        std::fputs("garbage\n12345\n", f);  // damaged lines are skipped
        std::fclose(f);
        UseList again(path);
        test::require(again.size() == 3 && again.contains(k) && again.contains(7) &&
                          again.contains(0xFFFFFFFFFFFFFFFFull),
                      "reload keeps the keys, drops damaged lines");
    }
    std::remove(path.c_str());
}

std::string slurp(const std::string& path) {
    std::string out;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        char buf[256];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
        std::fclose(f);
    }
    return out;
}
void spit(const std::string& path, const std::string& text) {
    FILE* f = std::fopen(path.c_str(), "wb");
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
}

// hitches 2026-12-06: the use list as a journal (default next to the
// pipeline journal, buffered appends, version header, cut writes, cap).
void test_list_journal() {
    // where the list lives
    auto c = choose_list(nullptr, "/cache/dir");
    test::require(c.mode == ListMode::journal && c.path == "/cache/dir/textures.nwtl",
                  "default: journal in the shader cache dir");
    test::require(choose_list("", "/cache/dir").path == "/cache/dir/textures.nwtl", "empty env = default");
    test::require(choose_list(nullptr, "").mode == ListMode::none, "no cache dir, no list = none");
    test::require(choose_list("/x/my.txt", "/cache/dir").mode == ListMode::journal &&
                      choose_list("/x/my.txt", "").path == "/x/my.txt",
                  "a named list wins");
    test::require(choose_list("all", "/cache/dir").mode == ListMode::all, "all = no filter");
    test::require(choose_list("0", "/cache/dir").mode == ListMode::none, "0 = nothing");
    {
        UseList all(ListChoice{ListMode::all, {}});
        test::require(all.preload(42) && !all.enabled() && !all.add(42), "all: preload everything, record nothing");
        UseList none(ListChoice{ListMode::none, {}});
        test::require(!none.preload(42) && !none.add(42), "none: preload and record nothing");
    }
    const std::string path = (std::filesystem::temp_directory_path() / "tex_preload_journal_test.nwtl").string();
    std::remove(path.c_str());
    // first play: records, preloads nothing, writes once per flush with a header
    {
        UseList first(ListChoice{ListMode::journal, path});
        test::require(first.size() == 0 && !first.preload(5), "first play: empty list preloads nothing");
        test::require(first.add(5) && first.add(6) && !first.add(5), "first uses recorded once");
        test::require(first.pending() == 2 && slurp(path).empty(), "buffered until the swap");
        test::require(first.flush() == 2 && first.pending() == 0, "one append per swap");
        test::require(first.flush() == 0, "nothing pending");
        test::require(slurp(path) == list_header() + "\n0000000000000005\n0000000000000006\n",
                      "header + one key per line");
        test::require(first.add(7), "new key after the flush");
    }  // destructor flushes the last frame
    {
        UseList second(ListChoice{ListMode::journal, path});
        test::require(second.size() == 3 && second.preload(5) && second.preload(7) && !second.preload(8),
                      "next launch replays the recorded keys");
        test::require(second.add(8) && second.flush() == 1, "and keeps appending new first uses");
    }
    test::require(slurp(path) == list_header() + "\n0000000000000005\n0000000000000006\n"
                                                 "0000000000000007\n0000000000000008\n",
                  "appended, header written once");
    // a write cut mid-line costs that line only
    spit(path, list_header() + "\n0000000000000005\n00000000000");
    {
        UseList cut(ListChoice{ListMode::journal, path});
        test::require(cut.size() == 1 && cut.add(9) && cut.flush() == 1, "cut line dropped");
    }
    {
        UseList again(ListChoice{ListMode::journal, path});
        test::require(again.size() == 2 && again.contains(5) && again.contains(9),
                      "the next key starts on its own line");
    }
    // another key version: start a new list
    spit(path, "# nwtl v999 texture use list\n0000000000000005\n");
    {
        UseList stale(ListChoice{ListMode::journal, path});
        test::require(stale.stale_dropped() && stale.size() == 0 && !stale.preload(5),
                      "stale version: keys ignored");
        test::require(stale.add(10) && stale.flush() == 1, "records again");
    }
    test::require(slurp(path) == list_header() + "\n000000000000000a\n", "stale file rewritten");
    // 12-05 lists (no header) still load and append
    spit(path, "0000000000000005\n0000000000000006\n");
    {
        UseList legacy(ListChoice{ListMode::journal, path});
        test::require(legacy.size() == 2 && !legacy.stale_dropped() && legacy.add(7) && legacy.flush() == 1,
                      "headerless list kept");
    }
    test::require(slurp(path) == "0000000000000005\n0000000000000006\n0000000000000007\n",
                  "appended without a header");
    // cap
    std::remove(path.c_str());
    {
        UseList capped(ListChoice{ListMode::journal, path});
        for (uint64_t k = 0; k < kListCap; ++k) capped.add(k + 1);
        test::require(capped.size() == kListCap && !capped.add(kListCap + 5), "capped");
        capped.flush();
    }
    {
        UseList reread(ListChoice{ListMode::journal, path});
        test::require(reread.size() == kListCap, "cap survives a reload");
    }
    std::remove(path.c_str());
}

// texpre 2026-12-06: shape prefilter, unlisted cache, journal with shapes.
void test_prefilter() {
    const uint64_t a = shape_key(256, 256, 0x31, 32768, 4, 0xD0000, 256, 0x00010203);
    test::require(a != 0 && a == shape_key(256, 256, 0x31, 32768, 4, 0xD0000, 256, 0x00010203),
                  "shape is deterministic and never 0");
    test::require(a != shape_key(128, 256, 0x31, 32768, 4, 0xD0000, 256, 0x00010203) &&
                      a != shape_key(256, 256, 0x33, 32768, 4, 0xD0000, 256, 0x00010203) &&
                      a != shape_key(256, 256, 0x31, 32768, 4, 0xD0000, 256, 0x03020100) &&
                      a != shape_key(256, 256, 0x31, 32768, 2, 0xD0000, 256, 0x00010203),
                  "every non-signature field is in the shape");
    const std::string path = (std::filesystem::temp_directory_path() / "tex_preload_shape_test.nwtl").string();
    std::remove(path.c_str());
    const uint64_t b = shape_key(64, 64, 0x1A, 16384, 2, 0, 64, 0);
    const uint64_t c = shape_key(512, 128, 0x33, 65536, 4, 0, 512, 0);
    {
        UseList l(ListChoice{ListMode::journal, path});
        test::require(!l.shape_may_match(a), "empty list: nothing can be listed, every shape is rejected");
        test::require(l.add(100, a) && l.add(101, b) && !l.add(100, a), "keys with shapes");
        test::require(l.shape_may_match(a) && l.shape_may_match(b) && !l.shape_may_match(c),
                      "hit: listed shapes pass, an unlisted shape is rejected");
    }
    test::require(slurp(path).find("0000000000000064 ") != std::string::npos, "journal line carries the shape");
    {
        UseList l(ListChoice{ListMode::journal, path});
        test::require(l.size() == 2 && l.contains(100) && l.contains(101), "round trip keys");
        test::require(l.shape_may_match(a) && l.shape_may_match(b) && !l.shape_may_match(c),
                      "round trip shapes (miss and hit)");
        // a listed key with a changed content signature still has a listed shape:
        // the prefilter passes it and the full signature check decides (invalidation)
        test::require(l.shape_may_match(a) && !l.preload(0xDEAD), "same shape, other signature: full check says no");
        test::require(l.add(102, c) && l.shape_may_match(c), "a new first use opens its shape");
    }
    // an old shape-less journal turns the prefilter off instead of dropping its keys
    spit(path, list_header() + "\n0000000000000005\n" + "0000000000000006 0000000000000abc\n");
    {
        UseList old(ListChoice{ListMode::journal, path});
        test::require(old.size() == 2 && old.preload(5) && old.preload(6), "old keys kept");
        test::require(old.shape_may_match(c), "shapes unknown for an old key: prefilter passes everything");
    }
    // damaged shape field drops the line only
    spit(path, list_header() + "\n0000000000000005 zz\n0000000000000006 0000000000000abc\n0000000000000007 0000000000000abc extra\n");
    {
        UseList bad(ListChoice{ListMode::journal, path});
        test::require(bad.size() == 1 && bad.contains(6) && !bad.shape_may_match(c) && bad.shape_may_match(0xabc),
                      "damaged shape lines skipped");
    }
    // mode all / none do not filter
    UseList all(ListChoice{ListMode::all, {}});
    test::require(all.shape_may_match(c), "all: no filtering");
    std::remove(path.c_str());

    // unlisted cache: exact skip window, address and shape matter, bounded
    UnlistedCache u;
    const uint64_t id = UnlistedCache::id(0x10000000, a);
    test::require(!u.recent(id, 10), "never seen: check");
    u.note(id, 10);
    test::require(u.recent(id, 10) && u.recent(id, 10 + UnlistedCache::kTtlSwaps - 1),
                  "recent inside the window");
    test::require(!u.recent(id, 10 + UnlistedCache::kTtlSwaps), "expired: checked again");
    test::require(!u.recent(UnlistedCache::id(0x10000020, a), 11) &&
                      !u.recent(UnlistedCache::id(0x10000000, b), 11),
                  "other address or shape: checked");
    test::require(!u.recent(id, 5), "swap counter going back is a miss");
    for (uint64_t i = 0; i < UnlistedCache::kCap + 10; ++i) u.note(i + 1, 20);
    test::require(u.size() <= UnlistedCache::kCap, "bounded");
    Stats st;
    st.prefiltered = 9;
    test::require(st.line(1, 0, 0).find(" prefiltered=9 ") != std::string::npos, "stats count prefiltered");
}

// texpre: per-swap time budget and the requeue of deferred announcements.
void test_time_budget() {
    test::require(parse_budget_ns(nullptr) == 400000 && parse_budget_ns("") == 400000 &&
                      parse_budget_ns("250") == 250000 && parse_budget_ns("0") == 0 &&
                      parse_budget_ns("x") == 400000 && parse_budget_ns("2000000") == 400000,
                  "budget us: default 400, 0 = unlimited, bad = default");
    int64_t t = 1000;
    TimeBudget b(500, [&] { return t; });
    test::require(!b.exhausted() && b.used() == 0, "fresh budget");
    t = 1499;
    test::require(!b.exhausted() && b.used() == 499, "inside the limit");
    t = 1500;
    test::require(b.exhausted(), "limit reached");
    TimeBudget unlimited(0, [&] { return t; });
    t += 1000000000;
    test::require(!unlimited.exhausted(), "limit 0 never runs out");

    InitFeed f;
    for (uint32_t i = 1; i <= 5; ++i) f.push(i);
    auto got = f.drain();
    test::require(got.size() == 5, "drained");
    f.push(9);  // announced while the swap was busy
    f.requeue_front(got.data() + 3, got.data() + 5);  // items 4, 5 not reached
    auto next = f.drain();
    test::require(next == std::vector<uint32_t>({4, 5, 9}), "deferred items come first, in order, before newer ones");
    // the cap holds
    InitFeed full;
    for (size_t i = 0; i < InitFeed::kCap; ++i) full.push(1);
    const uint32_t extra[3] = {7, 8, 9};
    full.requeue_front(extra, extra + 3);
    test::require(full.drain().size() == InitFeed::kCap && full.dropped() == 3, "requeue respects the cap and counts drops");
    Stats st;
    st.deferred_scans = 2;
    st.deferred_adopts = 3;
    test::require(st.line(1, 0, 0).find(" deferred=2/3") != std::string::npos, "stats count deferrals");
}
}  // namespace

// texpre: with the preload on by default, a first play has no journal (or an
// old one): nothing is preloaded, no key or shape matches, the first uses are
// recorded and the next session reads them back.
void test_missing_journal_is_noop() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "tex_preload_nojournal";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const ListChoice c = choose_list(nullptr, dir.string());
    test::require(c.mode == ListMode::journal && !fs::exists(c.path), "journal chosen, file absent");
    {
        UseList l(c);
        test::require(l.enabled() && l.size() == 0 && !l.stale_dropped(), "missing journal = empty list");
        test::require(!l.preload(1) && !l.preload(0xFFFFFFFFFFFFFFFFull), "nothing is preloaded");
        test::require(!l.shape_may_match(5), "prefilter skips every announcement");
        test::require(l.flush() == 0 && !fs::exists(c.path), "no write without a first use");
        test::require(l.add(42, 7), "first use is recorded");
    }
    {
        UseList l(c);
        test::require(l.preload(42) && l.shape_may_match(7), "the next session preloads it");
    }
    // an old-version journal is dropped, also harmless
    {
        std::FILE* f = std::fopen(c.path.c_str(), "wb");
        std::fputs("# nwtl v0 old\n000000000000002a\n", f);
        std::fclose(f);
        UseList l(c);
        test::require(l.stale_dropped() && !l.preload(42), "old-version journal preloads nothing");
    }
    // no cache dir, or the list disabled: off
    test::require(choose_list(nullptr, "").mode == ListMode::none, "no shader cache = no preload");
    test::require(choose_list("0", dir.string()).mode == ListMode::none, "LIST=0 = off");
    fs::remove_all(dir);
}

int main() {
    test_parse();
    test_eligible();
    test_feed();
    test_pool();
    test_budget();
    test_stats();
    test_content_key_and_list();
    test_list_journal();
    test_prefilter();
    test_time_budget();
    test_missing_journal_is_noop();
    std::puts("tex_preload_test passed");
    return 0;
}
