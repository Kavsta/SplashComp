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
}  // namespace

int main() {
    test_parse();
    test_eligible();
    test_feed();
    test_pool();
    test_budget();
    test_stats();
    test_content_key_and_list();
    std::puts("tex_preload_test passed");
    return 0;
}
