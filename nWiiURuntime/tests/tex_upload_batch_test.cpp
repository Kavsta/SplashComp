// cspresent NWIIU_TEX_UPLOAD_BATCH planner (runtime/tex_upload_batch.h), on
// synthetic data: a fake GPU (texture = per-level byte vectors, "generate
// mips" = levels 1.. derived from level 0) runs the same random operations
// once one by one (the unbatched path) and once through batches (staging
// buffer + plan()); the final texture contents must be identical.
#include "runtime/tex_upload_batch.h"
#include "test_support.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <vector>

namespace {
using namespace nwii::runtime::texbatch;

void test_parse() {
    test::require(!parse(nullptr, nullptr).on, "unset = off");
    test::require(!parse("0", nullptr).on && !parse("2", nullptr).on, "only 1 = on");
    test::require(parse("1", nullptr).on, "1 = on");
    test::require(parse("1", nullptr).cap_bytes == (size_t{16} << 20), "default 16 MB");
    test::require(parse("1", "64").cap_bytes == (size_t{64} << 20), "64 MB");
    test::require(parse("1", "0").cap_bytes == (size_t{16} << 20) &&
                      parse("1", "999").cap_bytes == (size_t{16} << 20) &&
                      parse("1", "8x").cap_bytes == (size_t{16} << 20),
                  "bad size = default");
}

void test_admit() {
    Batch b(4096);
    int t1 = 0, t2 = 0, t3 = 0;
    test::require(b.empty() && b.admit(&t1, 5000) == Admit::direct, "bigger than staging = direct");
    test::require(b.admit(&t1, 4096) == Admit::join, "exactly the staging size joins an empty batch");
    b.begin_op(&t1);
    const size_t a = b.reserve(100);
    b.add_copy(&t1, 0, 5, 5, a);
    test::require(a == 0 && b.contains(&t1) && !b.empty(), "first op at 0");
    test::require(b.admit(&t1, 10) == Admit::submit_first, "same texture again = submit first");
    test::require(b.admit(&t2, 4096 - 256) == Admit::join, "fits after the aligned offset");
    test::require(b.admit(&t2, 4096 - 255) == Admit::submit_first, "overflow = submit first");
    b.begin_op(&t2);
    const size_t c = b.reserve(7);
    test::require(c == 256 && c % kAlign == 0, "offsets are 256-aligned");
    b.add_copy(&t2, 0, 1, 1, c);
    b.add_generate(&t3);
    b.add_copy(&t3, 1, 1, 1, b.reserve(4), Phase::after_mips);
    b.add_copy(&t3, 0, 1, 1, b.reserve(4));
    const auto steps = plan(b);
    test::require(steps.size() == 5, "every copy and generation planned");
    test::require(steps[0].kind == StepKind::copy && steps[1].kind == StepKind::copy &&
                      steps[2].kind == StepKind::copy && b.copies()[steps[2].index].texture == &t3 &&
                      b.copies()[steps[2].index].level == 0,
                  "base copies first, in order");
    test::require(steps[3].kind == StepKind::generate, "then the mip generations");
    test::require(steps[4].kind == StepKind::copy &&
                      b.copies()[steps[4].index].phase == Phase::after_mips,
                  "then the guest levels");
    b.clear();
    test::require(b.empty() && b.used() == 0 && !b.contains(&t1), "clear");
}

// ---- fake GPU ---------------------------------------------------------------
struct FakeTex {
    std::vector<std::vector<uint8_t>> levels;
};
using Gpu = std::map<int, FakeTex>;

void generate(FakeTex& t) {
    for (size_t l = 1; l < t.levels.size(); ++l) {
        for (size_t i = 0; i < t.levels[l].size(); ++i) {
            t.levels[l][i] = static_cast<uint8_t>(t.levels[0][i % t.levels[0].size()] ^ (l * 37));
        }
    }
}

struct Op {
    int tex;
    int kind;  // 0 = upload (level 0, generate when >1 level), 1 = upload_levels, 2 = bc levels
    std::vector<std::vector<uint8_t>> data;  // per level given
};

void run_direct(Gpu& g, const Op& op) {
    auto& t = g[op.tex];
    if (op.kind == 0) {
        t.levels[0] = op.data[0];
        if (t.levels.size() > 1) generate(t);
    } else if (op.kind == 1) {
        t.levels[0] = op.data[0];
        const bool complete = op.data.size() >= t.levels.size();
        if (!complete) generate(t);
        for (size_t l = 1; l < op.data.size() && l < t.levels.size(); ++l) t.levels[l] = op.data[l];
    } else {
        for (size_t l = 0; l < op.data.size() && l < t.levels.size(); ++l) t.levels[l] = op.data[l];
    }
}

struct Batcher {
    Gpu& g;
    Batch b;
    std::vector<uint8_t> staging;
    std::map<void*, int> ids;
    int submits = 0, direct = 0;
    Batcher(Gpu& gpu, size_t cap) : g(gpu), b(cap), staging(cap) {}
    void submit() {
        if (b.empty()) return;
        for (const auto& s : plan(b)) {
            if (s.kind == StepKind::copy) {
                const auto& c = b.copies()[s.index];
                auto& lvl = g[ids[c.texture]].levels[c.level];
                std::memcpy(lvl.data(), staging.data() + c.offset, lvl.size());
            } else {
                generate(g[ids[b.generate()[s.index]]]);
            }
        }
        b.clear();
        ++submits;
    }
    void apply(const Op& op, void* key) {
        ids[key] = op.tex;
        auto& t = g[op.tex];
        size_t staged = 0;
        for (const auto& d : op.data) staged += align_up(d.size());
        const auto a = b.admit(key, staged);
        if (a == Admit::direct) {
            submit();  // queue order: earlier staged work first
            run_direct(g, op);
            ++direct;
            return;
        }
        if (a == Admit::submit_first) submit();
        b.begin_op(key);
        auto put = [&](const std::vector<uint8_t>& d) {
            const size_t at = b.reserve(d.size());
            std::memcpy(staging.data() + at, d.data(), d.size());
            return at;
        };
        if (op.kind == 0) {
            b.add_copy(key, 0, 0, 0, put(op.data[0]));
            if (t.levels.size() > 1) b.add_generate(key);
        } else if (op.kind == 1) {
            b.add_copy(key, 0, 0, 0, put(op.data[0]));
            if (op.data.size() < t.levels.size()) b.add_generate(key);
            for (size_t l = 1; l < op.data.size() && l < t.levels.size(); ++l)
                b.add_copy(key, static_cast<uint32_t>(l), 0, 0, put(op.data[l]), Phase::after_mips);
        } else {
            for (size_t l = 0; l < op.data.size() && l < t.levels.size(); ++l)
                b.add_copy(key, static_cast<uint32_t>(l), 0, 0, put(op.data[l]));
        }
    }
};

void test_equivalence() {
    std::mt19937 rng(1204);
    constexpr int kTextures = 12;
    Gpu ref, bat;
    for (int i = 0; i < kTextures; ++i) {
        FakeTex t;
        const size_t levels = 1 + i % 4;
        for (size_t l = 0; l < levels; ++l) t.levels.emplace_back((size_t{512} >> l) + i, uint8_t(i));
        ref[i] = t;
        bat[i] = t;
    }
    int keys[kTextures];
    Batcher batcher(bat, 1024);
    for (int n = 0; n < 4000; ++n) {
        Op op;
        op.tex = static_cast<int>(rng() % kTextures);
        op.kind = static_cast<int>(rng() % 3);
        const auto& t = ref[op.tex];
        size_t given = op.kind == 0 ? 1 : 1 + rng() % t.levels.size();
        for (size_t l = 0; l < given; ++l) {
            std::vector<uint8_t> d(t.levels[l].size());
            for (auto& v : d) v = static_cast<uint8_t>(rng());
            op.data.push_back(std::move(d));
        }
        run_direct(ref, op);
        batcher.apply(op, &keys[op.tex]);
        if (rng() % 9 == 0) batcher.submit();  // another GPU submission came by
        if (n % 500 == 499) {
            batcher.submit();
            test::require(ref.size() == bat.size(), "same texture set");
            for (int i = 0; i < kTextures; ++i) {
                test::require(ref[i].levels == bat[i].levels, "batched result == one-by-one result");
            }
        }
    }
    std::printf("tex upload batch: 4000 ops, %d submits, %d direct\n", batcher.submits,
                batcher.direct);
    test::require(batcher.submits < 4000 && batcher.submits > 0, "batches coalesce operations");
}
}  // namespace

int main() {
    test_parse();
    test_admit();
    test_equivalence();
    return 0;
}
