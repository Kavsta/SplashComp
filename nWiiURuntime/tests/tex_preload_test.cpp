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
#include <map>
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
    test::require(s.line(3450, 2, 1, 0, 4).find(" flush_failed=4") != std::string::npos &&
                      s.line(3450, 2, 1).find(" flush_failed=0") != std::string::npos,
                  "stats line reports failed journal flushes");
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

// texpre-fix: the scan loop, the adoption loop and the memory caps as the
// renderer drives them (synthetic jobs, injected clock).
struct FakeJob {
    int id;
    uint64_t bytes;
    int kind;  // 0 = adopt, 1 = late, 2 = failed, 3 = moved, 4 = stale, 5 = mips
};
void test_scan_budgeted() {
    int64_t t = 0;
    TimeBudget out_of_time(10, [&] { return t; });
    t = 100;  // already past the limit
    std::vector<uint32_t> announced{1, 2, 3, 4};
    std::vector<uint32_t> handled, requeued;
    auto r = scan_budgeted(
        announced, out_of_time, [&](uint32_t a) { handled.push_back(a); },
        [&](const uint32_t* f, const uint32_t* l) { requeued.assign(f, l); });
    test::require(handled == std::vector<uint32_t>({1}) && r.handled == 1 && r.deferred,
                  "at least one announcement per swap even with no time");
    test::require(requeued == std::vector<uint32_t>({2, 3, 4}), "the rest is requeued in order");
    // with time, everything is handled and nothing requeued
    t = 0;
    TimeBudget roomy(1000, [&] { return t; });
    handled.clear();
    requeued.clear();
    r = scan_budgeted(
        announced, roomy, [&](uint32_t a) { handled.push_back(a); },
        [&](const uint32_t* f, const uint32_t* l) { requeued.assign(f, l); });
    test::require(handled == announced && !r.deferred && requeued.empty(), "full scan in budget");
    // time runs out in the middle: the tail goes back to the front of the feed
    InitFeed feed;
    for (uint32_t i : announced) feed.push(i);
    const auto drained = feed.drain();
    t = 0;
    TimeBudget mid(10, [&] { return t; });
    handled.clear();
    r = scan_budgeted(
        drained, mid, [&](uint32_t a) { handled.push_back(a); t += 6; },
        [&](const uint32_t* f, const uint32_t* l) { feed.requeue_front(f, l); });
    test::require(handled == std::vector<uint32_t>({1, 2}) && r.deferred, "stops once the budget is gone");
    feed.push(9);
    test::require(feed.drain() == std::vector<uint32_t>({3, 4, 9}), "requeue keeps order ahead of newer items");
    test::require(scan_budgeted(std::vector<uint32_t>{}, mid, [](uint32_t) {},
                                [](const uint32_t*, const uint32_t*) {}).handled == 0,
                  "empty feed");
}

struct AdoptRig {
    std::deque<FakeJob> ready;
    std::vector<int> adopted, late_seen, validated;
    int64_t now = 0;
    int64_t step = 0;  // clock advance per validate
    AdoptTally run(uint64_t byte_budget, int64_t time_limit) {
        TimeBudget tb(time_limit, [&] { return now; });
        return adopt_budgeted(
            ready, byte_budget, tb, [](const FakeJob& j) { return j.bytes; },
            [&](const FakeJob& j) {
                if (j.kind != 1) return false;
                late_seen.push_back(j.id);
                return true;
            },
            [&](const FakeJob& j) {
                validated.push_back(j.id);
                now += step;
                switch (j.kind) {
                case 2: return Verdict::failed;
                case 3: return Verdict::moved;
                case 4: return Verdict::stale;
                case 5: return Verdict::mips;
                default: return Verdict::adopt;
                }
            },
            [&](const FakeJob& j) { adopted.push_back(j.id); });
    }
};
void test_adopt_budgeted() {
    // byte budget: FIFO, first job always taken, the rest stays queued in order
    {
        AdoptRig rig;
        rig.ready = {{1, 20, 0}, {2, 20, 0}, {3, 20, 0}, {4, 20, 0}};
        auto t = rig.run(50, 0);
        test::require(rig.adopted == std::vector<int>({1, 2}) && t.adopted == 2 && t.adopted_bytes == 40,
                      "two fit 50 bytes, the third would not");
        test::require(rig.ready.size() == 2 && rig.ready.front().id == 3 && rig.ready.back().id == 4,
                      "requeue order kept");
        t = rig.run(50, 0);
        test::require(rig.adopted == std::vector<int>({1, 2, 3, 4}), "next swap takes the rest");
    }
    {
        AdoptRig rig;  // one big texture over the whole budget still goes through
        rig.ready = {{1, 500, 0}, {2, 10, 0}};
        rig.run(50, 0);
        test::require(rig.adopted == std::vector<int>({1}) && rig.ready.size() == 1,
                      "at least one job per pass, even over the byte budget");
    }
    // late jobs are dropped without using budget bytes or time
    {
        AdoptRig rig;
        rig.ready = {{1, 1000, 1}, {2, 1000, 1}, {3, 30, 0}, {4, 30, 0}};
        const auto t = rig.run(60, 0);
        test::require(t.late == 2 && rig.late_seen == std::vector<int>({1, 2}), "late jobs counted");
        test::require(rig.adopted == std::vector<int>({3, 4}), "late bytes did not eat the per-swap MB");
        test::require(rig.ready.empty(), "nothing left behind");
    }
    // time budget: one job at least, then stop, the rest waits in order
    {
        AdoptRig rig;
        rig.step = 10;
        rig.ready = {{1, 1, 0}, {2, 1, 0}, {3, 1, 0}};
        const auto t = rig.run(1000, 5);
        test::require(rig.adopted == std::vector<int>({1}) && t.deferred, "one job when out of time");
        test::require(rig.ready.size() == 2 && rig.ready.front().id == 2, "rest kept in order");
        test::require(!rig.run(1000, 0).deferred && rig.ready.empty(), "unlimited time drains it");
    }
    // late jobs behind the time limit are still cleared (they cost nothing)
    {
        AdoptRig rig;
        rig.step = 10;
        rig.ready = {{1, 1, 0}, {2, 1, 1}, {3, 1, 0}};
        const auto t = rig.run(1000, 5);
        test::require(t.late == 1 && rig.adopted == std::vector<int>({1}) && rig.ready.size() == 1,
                      "late job skipped over, the next live one waits");
    }
    // rejections: failed / moved / stale / mip count changed
    {
        AdoptRig rig;
        rig.ready = {{1, 4, 2}, {2, 4, 3}, {3, 4, 4}, {4, 4, 5}, {5, 4, 0}};
        const auto t = rig.run(1000, 0);
        test::require(t.failed == 1 && t.moved == 1 && t.stale == 1 && t.mips == 1 && t.adopted == 1 &&
                          rig.adopted == std::vector<int>({5}),
                      "each rejection counted, only the good job adopted");
    }
}

void test_caps_and_hash() {
    const uint64_t mb = uint64_t{1} << 20;
    test::require(queue_cap_bytes(64 * mb) == 256 * mb && unused_cap_bytes(64 * mb) == 512 * mb,
                  "caps are 4x / 8x the MB setting");
    test::require(queue_cap_bytes(8 * mb) == 192 * mb && unused_cap_bytes(8 * mb) == 384 * mb,
                  "small MB settings (the profile's 8) keep the floors");
    test::require(within_cap(0, 500 * mb, 128 * mb), "an empty queue takes one job of any size");
    test::require(within_cap(100 * mb, 28 * mb, 128 * mb) && !within_cap(100 * mb, 29 * mb, 128 * mb),
                  "cap boundary");
    // full hash: any single changed byte changes it, including ones sampling would miss
    std::vector<uint8_t> a(1 << 20);
    for (size_t i = 0; i < a.size(); ++i) a[i] = static_cast<uint8_t>(i * 31 + 7);
    const uint64_t h = full_hash(a.data(), a.size());
    test::require(h == full_hash(a.data(), a.size()), "stable");
    size_t changed = 0;
    for (size_t pos : {size_t{0}, size_t{9}, size_t{4099}, size_t{524289}, a.size() - 1}) {
        auto b = a;
        b[pos] ^= 1;
        changed += full_hash(b.data(), b.size()) != h;
    }
    test::require(changed == 5, "a one-bit change anywhere changes the full hash");
    // odd sizes (tail bytes) hash too
    const uint8_t t1[5] = {1, 2, 3, 4, 5}, t2[5] = {1, 2, 3, 4, 6};
    test::require(full_hash(t1, 5) != full_hash(t2, 5) && full_hash(t1, 5) != full_hash(t1, 4),
                  "tail bytes and size are part of the hash");
    // the first-draw check: a write that no sampled word sees is caught
    std::vector<uint8_t> live = a;
    live[8 * 1000 + 3] ^= 0x80;  // word 1000; stride is 32 words so word 1000 is not sampled
    test::require(full_hash(live.data(), live.size()) != h, "live bytes changed since the snapshot: mismatch");
}

void test_unterminated_final_line() {
    namespace fs = std::filesystem;
    const std::string path = (fs::temp_directory_path() / "tex_preload_unterminated.nwtl").string();
    const std::string full = "0000000000000005 0000000000000abc\n";
    // a 33-char line cut after 16 chars: exactly a shape-less key if it were accepted
    spit(path, list_header() + "\n" + full + "0000000000000006");
    {
        UseList l(ListChoice{ListMode::journal, path});
        test::require(l.size() == 1 && l.contains(5) && !l.contains(6),
                      "the unterminated 16-char final line is skipped");
        test::require(l.shape_may_match(0xabc) && !l.shape_may_match(0x123),
                      "it did not turn the prefilter off");
        test::require(l.add(7, 0xdef) && l.flush() == 1, "append after a cut line");
    }
    test::require(slurp(path) == list_header() + "\n" + full + "0000000000000006\n0000000000000007 0000000000000def\n",
                  "the cut line is terminated before the append, one record per line");
    // old shape-less keys that ARE terminated still count
    spit(path, list_header() + "\n0000000000000005\n");
    {
        UseList l(ListChoice{ListMode::journal, path});
        test::require(l.size() == 1 && l.shape_may_match(0x123), "a terminated shape-less key still turns the prefilter off");
    }
    fs::remove(path);
}

void test_journal_open_failure() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "tex_preload_nowrite";
    fs::remove_all(dir);
    // the path is a directory: open fails
    fs::create_directories(dir / "j.nwtl");
    {
        UseList l(ListChoice{ListMode::journal, (dir / "j.nwtl").string()});
        test::require(l.add(1, 2) && l.add(3, 4), "keys accepted");
        test::require(l.flush() == 0 && l.failed_flushes() == 1 && l.pending() == 0,
                      "open failure: nothing written, counted, buffer dropped");
        test::require(l.preload(1) && l.flush() == 0 && l.failed_flushes() == 1,
                      "the in-memory list still works and an empty flush is a no-op");
    }
    // the parent directory does not exist
    {
        UseList l(ListChoice{ListMode::journal, (dir / "missing" / "j.nwtl").string()});
        l.add(1, 2);
        test::require(l.flush() == 0 && l.failed_flushes() == 1, "missing directory: counted, no crash");
    }
    fs::remove_all(dir);
}

void test_log_ignores_timing() {
    Stats a;
    a.adopted = 3;
    a.ns_scan = 10;
    Stats b = a;
    b.ns_scan = 99999;
    b.ns_adopt = 5;
    b.slow_swaps = 2;
    test::require(a.same_counts(b) && !(a == b), "timing fields do not count as a change");
    b.hits = 1;
    test::require(!a.same_counts(b), "a counter moving does");
    Stats c = a;
    c.capped = 1;
    test::require(!a.same_counts(c), "new fields count too");
    const std::string line = c.line(5, 1, 2);
    test::require(line.find(" mips=0 capped=1 stale_full=0 ") != std::string::npos, "new fields are printed");
}


void test_job_cost() {
    test::require(job_cost(8 * 8 / 2, 8, 8) == 256, "BC1 8x8: decoded RGBA is the cost");
    test::require(job_cost(4096, 32, 32) == 4096, "RGBA8: raw == decoded");
    test::require(job_cost(10000, 8, 8) == 10000, "raw larger than decoded: raw");
    // a 1024x1024 BC1 (512 KB raw) costs 4 MB: 49 of them fill a 192 MB cap, not 384
    const uint64_t cap = queue_cap_bytes(8u << 20);
    uint64_t held = 0;
    int n = 0;
    while (within_cap(held, job_cost(512 * 1024, 1024, 1024), cap)) {
        held += job_cost(512 * 1024, 1024, 1024);
        ++n;
    }
    test::require(n == 48 && held == cap, "BC1 jobs admitted at decoded size");
}

struct AgedEntry { uint64_t bytes; uint64_t swap; };

void test_age_out() {
    test::require(parse_adopted_age(nullptr) == kAdoptedMaxAgeSwaps &&
                      parse_adopted_age("120") == 120 && parse_adopted_age("0") == 0 &&
                      parse_adopted_age("x") == kAdoptedMaxAgeSwaps,
                  "age parse");
    std::map<uint64_t, AgedEntry> m{{1, {100, 10}}, {2, {200, 50}}, {3, {400, 95}}};
    std::vector<uint64_t> freed;
    uint64_t bytes = 700;
    const auto rel = [&](uint64_t k, const AgedEntry& e) { freed.push_back(k); bytes -= e.bytes; };
    test::require(age_out_adopted(m, 100, 60, rel) == 1 && freed == std::vector<uint64_t>{1} &&
                      m.count(1) == 0 && bytes == 600,
                  "only entries older than max_age go, released and erased");
    test::require(age_out_adopted(m, 100, 0, rel) == 0 && m.size() == 2, "max_age 0 = never");
    // a swap count behind the entry (never expected) does not underflow
    test::require(age_out_adopted(m, 3, 1, rel) == 0, "no underflow");

    // long synthetic session: every 'scene' adopts 48 MB of textures at fresh
    // addresses and samples none of them. Without age-out the unused count
    // passes the 384 MB cap after eight scenes and everything is capped from
    // then on; with it the count stays bounded and announcements keep being admitted.
    const uint64_t unused_cap = unused_cap_bytes(8u << 20);
    std::map<uint64_t, AgedEntry> adopted;
    uint64_t unused = 0, key = 0, capped = 0, admitted = 0, capped_noage = 0, unused_noage = 0, peak = 0;
    for (uint64_t swap = 1; swap <= 36000; ++swap) {  // ~20 min at 30 fps
        if (swap % 600 == 0) {                        // a room change
            for (int i = 0; i < 12; ++i) {            // 12 x 4 MB
                if (unused > unused_cap) ++capped; else { adopted[++key] = {4u << 20, swap}; unused += 4u << 20; ++admitted; }
                if (unused_noage > unused_cap) ++capped_noage; else unused_noage += 4u << 20;
            }
        }
        if (swap % kAdoptedSweepEvery == 0) {
            age_out_adopted(adopted, swap, kAdoptedMaxAgeSwaps,
                                        [&](uint64_t, const AgedEntry& e) { unused -= e.bytes; });
        }
        peak = std::max(peak, unused);
    }
    test::require(capped_noage > 0 && unused_noage > unused_cap, "control: without age-out the session ends capped");
    test::require(capped == 0 && admitted == 60 * 12, "with age-out nothing is capped over the session");
    test::require(peak <= unused_cap, "unused bytes stay bounded");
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
    test_scan_budgeted();
    test_adopt_budgeted();
    test_caps_and_hash();
    test_unterminated_final_line();
    test_journal_open_failure();
    test_log_ignores_timing();
    test_job_cost();
    test_age_out();
    std::puts("tex_preload_test passed");
    return 0;
}
