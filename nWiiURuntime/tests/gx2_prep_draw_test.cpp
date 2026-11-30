// pm-prepdraw stage 0: key, admission filter, table (synthetic data only).
#include "runtime/gx2_prep_draw.h"
#include "test_support.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace pd = nwii::runtime::prepdraw;

namespace {

struct DrawFacts {
    uint64_t shader = 0x1122334455667788ull;
    uint32_t mode = 4, count = 6, index_type = 0, offset = 0, instances = 1;
    std::vector<uint8_t> index_bytes{0, 0, 1, 0, 2, 0, 2, 0, 1, 0, 3, 0};
    uint32_t attr_addr = 0x10000000, attr_size = 0x400, attr_stride = 32;
    uint32_t tex_words[5] = {256, 256, 0x31, 0x20000000, 0x00010203};
    uint32_t salt = 1;
};

pd::Digest key(const DrawFacts& f) {
    pd::KeyBuilder k;
    k.word(f.salt);
    k.word(f.shader);
    k.word(f.mode);
    k.word(f.count);
    k.word(f.index_type);
    k.word(f.offset);
    k.word(f.instances);
    k.bytes(f.index_bytes.data(), f.index_bytes.size());
    k.word(f.attr_addr);
    k.word(f.attr_size);
    k.word(f.attr_stride);
    for (uint32_t w : f.tex_words) k.word(w);
    return k.digest();
}

void test_parse_mode() {
    test::require(pd::parse_mode(nullptr) == pd::Mode::Off, "unset -> off");
    test::require(pd::parse_mode("0") == pd::Mode::Off, "0 -> off");
    test::require(pd::parse_mode("1") == pd::Mode::Reuse, "1 -> reuse");
    test::require(pd::parse_mode("profile") == pd::Mode::Profile, "profile");
    test::require(pd::parse_mode("verify") == pd::Mode::Verify, "verify");
    test::require(pd::parse_mode("yes") == pd::Mode::Off, "garbage -> off");
}

void test_digest_sensitivity() {
    const DrawFacts base;
    const pd::Digest d0 = key(base);
    test::require(key(base) == d0, "same facts, same digest");
    std::vector<DrawFacts> v(13, base);
    v[0].shader ^= 1;
    v[1].mode = 5;
    v[2].count = 7;
    v[3].index_type = 4;
    v[4].offset = 1;
    v[5].instances = 2;
    v[6].index_bytes[3] ^= 0x80;
    v[7].attr_addr += 4;
    v[8].attr_size += 4;
    v[9].attr_stride = 16;
    v[10].tex_words[3] += 0x100;
    v[11].salt = 3;
    v[12].index_bytes.push_back(0);
    for (size_t i = 0; i < v.size(); ++i) {
        const pd::Digest d = key(v[i]);
        test::require(!(d == d0), "one changed fact changes the digest");
        test::require(d.a != d0.a && d.b != d0.b, "both halves change");
    }
}

void test_bytes_are_address_free() {
    // The same index bytes staged at two arena addresses give one digest: the
    // builder only sees content.
    std::vector<uint8_t> arena(4096, 0xEE);
    const uint8_t idx[10] = {1, 0, 2, 0, 3, 0, 4, 0, 5, 0};
    std::memcpy(arena.data() + 100, idx, sizeof idx);
    std::memcpy(arena.data() + 3000, idx, sizeof idx);
    pd::KeyBuilder a, b;
    a.bytes(arena.data() + 100, sizeof idx);
    b.bytes(arena.data() + 3000, sizeof idx);
    test::require(a.digest() == b.digest(), "same bytes at another address, same digest");
    pd::KeyBuilder c;
    c.bytes(arena.data() + 100, sizeof idx - 1);
    test::require(!(c.digest() == a.digest()), "length is part of the digest");
}

void test_eligibility() {
    pd::Eligibility e;
    e.translated = true;
    e.indexed = true;
    e.index_span_flat = true;
    test::require(pd::eligible(e), "plain indexed draw is eligible");
    auto x = e;
    x.translated = false;
    test::require(!pd::eligible(x), "no translation");
    x = e;
    x.rect_constant_index = true;
    test::require(!pd::eligible(x), "constant-indexed rect");
    x = e;
    x.instance_rate_input = true;
    test::require(!pd::eligible(x), "instance-rate input");
    x = e;
    x.instances = 2;
    test::require(!pd::eligible(x), "instances > 1");
    x = e;
    x.index_span_flat = false;
    test::require(!pd::eligible(x), "indexed without a flat span");
    x.indexed = false;
    test::require(pd::eligible(x), "non-indexed needs no span");
}

void test_admission_and_lookup() {
    pd::Table<int> t;
    const pd::Digest d = key(DrawFacts{});
    test::require(t.probe(d, 1) == pd::Table<int>::Probe::Miss, "first sighting: miss, not admitted");
    test::require(t.size() == 0, "nothing stored on first sighting");
    test::require(t.probe(d, 2) == pd::Table<int>::Probe::Admitted, "second sighting admitted");
    test::require(t.probe(d, 3) == pd::Table<int>::Probe::Hit, "third: hit");
    DrawFacts other;
    other.count = 9;
    test::require(t.probe(key(other), 3) == pd::Table<int>::Probe::Miss, "different digest misses");
    test::require(t.stats().hit == 1 && t.stats().admitted == 1 && t.stats().miss == 3, "stats");
}

void test_filter_collision_never_false_hit() {
    // Two digests in the same filter slot: the second may be admitted early, but
    // a lookup only hits on the full digest.
    pd::Table<int> t;
    const pd::Digest a{0x1000, 0xAAAA};
    const pd::Digest b{0x1000, 0xBBBB};  // same slot, other tag
    test::require(t.probe(a, 1) == pd::Table<int>::Probe::Miss, "a first");
    test::require(t.probe(b, 1) == pd::Table<int>::Probe::Miss, "b first (replaces tag)");
    test::require(t.probe(b, 2) == pd::Table<int>::Probe::Admitted, "b admitted");
    const pd::Digest c{0x1000, 0xBBBB ^ 0x10000};
    test::require(t.probe(c, 2) != pd::Table<int>::Probe::Hit, "same slot, other digest never hits");
}

void test_eviction() {
    pd::Table<int> t(4);
    std::vector<pd::Digest> d;
    for (uint64_t i = 0; i < 6; ++i) d.push_back(pd::Digest{i * 7919, i + 1});
    for (auto& x : d) t.probe(x, 1);
    for (auto& x : d) t.probe(x, 1);
    test::require(t.size() == 6, "six admitted");
    t.probe(d[5], 10);
    t.end_swap(10);  // over cap 4: idle > 120 none; then not used in last 2 -> drop 5 of them
    test::require(t.size() == 1, "over budget keeps only recently used");
    test::require(t.probe(d[5], 11) == pd::Table<int>::Probe::Hit, "recent entry survives");
    pd::Table<int> u;
    u.probe(d[0], 1);
    u.probe(d[0], 1);
    u.end_swap(64);
    test::require(u.size() == 1, "idle 63 swaps kept");
    u.end_swap(640);
    test::require(u.size() == 0, "idle > 600 swaps dropped at a 64-swap sweep");
}

// Stage 1 helpers: payload storage, byte walk, budget drop keeps recent records.
void test_payload_and_budget() {
    pd::Table<size_t> t;
    pd::Table<size_t>::Entry* e = nullptr;
    const pd::Digest a{1, 2}, b{3, 4};
    t.probe(a, 1);
    t.probe(a, 1, &e);
    test::require(e != nullptr, "admission hands out the entry");
    e->payload = 100;
    t.probe(b, 1);
    t.probe(b, 5, &e);
    e->payload = 7;
    pd::Table<size_t>::Entry* again = nullptr;
    test::require(t.probe(a, 2, &again) == pd::Table<size_t>::Probe::Hit && again->payload == 100,
                  "payload survives to the next probe");
    size_t bytes = 0;
    t.for_each([&](const size_t& v) { bytes += v; });
    test::require(bytes == 107, "for_each walks every payload");
    t.drop_idle(10, 2);  // a used at 2, b at 5: both older than 2 swaps
    test::require(t.size() == 0, "budget drop removes idle records");
    t.probe(a, 9);
    t.probe(a, 10);
    t.drop_idle(10, 2);
    test::require(t.size() == 1, "a record used this swap is kept");
}

void test_stats_line() {
    pd::Stats s;
    s.draws = 200;
    s.eligible = 150;
    s.hit = 120;
    const std::string line = pd::stats_line(300, s, 42);
    test::require(line.find("PREP-DRAW swap=300") == 0, "prefix");
    test::require(line.find("hit_pct=80.0") != std::string::npos, "hit share of eligible");
    test::require(line.find("elig_pct=75.0") != std::string::npos, "eligible share of draws");
    test::require(line.find("entries=42") != std::string::npos, "entries");
    s.reused = 5;
    s.mismatched = 1;
    const std::string l2 = pd::stats_line(450, s, 1);
    test::require(l2.find("reused=5") != std::string::npos && l2.find("mismatched=1") != std::string::npos,
                  "stage-1 counters in the line");
}

}  // namespace

int main() {
    test_parse_mode();
    test_digest_sensitivity();
    test_bytes_are_address_free();
    test_eligibility();
    test_admission_and_lookup();
    test_filter_collision_never_false_hit();
    test_eviction();
    test_stats_line();
    test_payload_and_budget();
    return 0;
}
