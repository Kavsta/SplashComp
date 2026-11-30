#pragma once

// pm-prepdraw stage 0 (2026-11-30, design work/research/pm-prepdraw-design-2026-11-30.md):
// content-addressed key for a draw on the synchronous GX2 path, the admission
// filter and the bookkeeping table. Header-only, no SDL, no renderer types.
//
// NWIIU_PREP_DRAW=profile computes the key for every eligible draw and counts
// what a prepared-draw cache WOULD reuse; nothing is reused and no draw changes.
// Stage 1 (reuse/verify) builds on the same key and table.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace nwii::runtime::prepdraw {

enum class Mode : uint8_t { Off, Profile, Reuse, Verify };

// unset / "0" / unknown -> Off; "profile"; "1" -> Reuse; "verify".
inline Mode parse_mode(const char* v) {
    if (v == nullptr) return Mode::Off;
    if (std::strcmp(v, "profile") == 0) return Mode::Profile;
    if (std::strcmp(v, "1") == 0) return Mode::Reuse;
    if (std::strcmp(v, "verify") == 0) return Mode::Verify;
    return Mode::Off;
}

struct Digest {
    uint64_t a{}, b{};
    bool operator==(const Digest&) const = default;
};
struct DigestHash {
    size_t operator()(const Digest& d) const { return static_cast<size_t>(d.a ^ (d.b * 0x9E3779B97F4A7C15ull)); }
};

// Two independently seeded 64-bit mixes over the same word stream (128-bit key).
class KeyBuilder {
public:
    void word(uint64_t v) {
        a_ = mix_a(a_, v);
        b_ = mix_b(b_, v);
        ++n_;
    }
    // Content of a byte span, 8 bytes per word plus the length. Address-free:
    // the same bytes at two guest addresses give the same contribution.
    void bytes(const uint8_t* p, size_t n) {
        word(0xB17E5000ull ^ n);
        size_t i = 0;
        for (; i + 8 <= n; i += 8) {
            uint64_t w;
            std::memcpy(&w, p + i, 8);
            word(w);
        }
        uint64_t t = 0;
        for (size_t s = 0; i < n; ++i, s += 8) t |= uint64_t{p[i]} << s;
        if (n % 8 != 0) word(t);
    }
    Digest digest() const { return {fin(a_ ^ n_), fin(b_ + n_ * 0x632BE59BD9B4E019ull)}; }

private:
    static uint64_t mix_a(uint64_t h, uint64_t v) {
        h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        h *= 0xFF51AFD7ED558CCDull;
        return h ^ (h >> 32);
    }
    static uint64_t mix_b(uint64_t h, uint64_t v) {
        h = (h ^ v) * 0x100000001B3ull;
        h ^= h >> 29;
        h *= 0xC4CEB9FE1A85EC53ull;
        return h ^ (h >> 31);
    }
    static uint64_t fin(uint64_t x) {
        x ^= x >> 33;
        x *= 0xFF51AFD7ED558CCDull;
        x ^= x >> 33;
        x *= 0xC4CEB9FE1A85EC53ull;
        return x ^ (x >> 33);
    }
    uint64_t a_{0x243F6A8885A308D3ull}, b_{0x13198A2E03707344ull}, n_{};
};

// Per-draw facts that decide whether a draw may use the cache at all.
struct Eligibility {
    bool translated{};          // shader translation present
    bool rect_constant_index{}; // mode 0x13 with the constant-indexed rect shader
    bool instance_rate_input{}; // any vertex input steps per instance
    uint32_t instances{1};
    bool indexed{};
    bool index_span_flat{};     // index bytes readable as one flat span
};
inline bool eligible(const Eligibility& e) {
    if (!e.translated || e.rect_constant_index || e.instance_rate_input) return false;
    if (e.instances > 1) return false;
    if (e.indexed && !e.index_span_flat) return false;
    return true;
}

// Direct-mapped admission filter: a record is built only for a digest seen
// before. A tag collision can only admit early, never produce a false hit
// (the table lookup compares the full digest).
class SeenFilter {
public:
    static constexpr size_t kSlots = 16384;
    // true when the digest was already seen (tag present); marks it otherwise.
    bool seen_or_mark(const Digest& d) {
        uint64_t& t = tags_[d.a & (kSlots - 1)];
        const uint64_t tag = d.b | 1u;  // 0 = empty
        if (t == tag) return true;
        t = tag;
        return false;
    }

private:
    std::vector<uint64_t> tags_ = std::vector<uint64_t>(kSlots, 0);
};

struct Stats {
    uint64_t draws{}, eligible{}, hit{}, miss{}, admitted{}, evicted{};
    // why draws were not eligible, and index spans read through a copy
    uint64_t no_rect{}, no_instance{}, no_span{}, index_copied{};
    // stage 1: records built, draws reused, stale records, verify compares
    uint64_t built{}, reused{}, stale{}, verified{}, mismatched{};
};

// Stage 0 table: which digests a cache would hold. Entry payload is a template
// so stage 1 can store real records in the same structure.
template <class Payload>
class Table {
public:
    struct Entry {
        uint64_t last_used_swap{};
        Payload payload{};
    };
    enum class Probe : uint8_t { Hit, Admitted, Miss };

    explicit Table(size_t max_entries = 32768) : max_entries_(max_entries) {}

    // Hit: present (last_used updated). Admitted: second sighting, entry created.
    // Miss: first sighting (only the filter remembers it).
    Probe probe(const Digest& d, uint64_t swap, Entry** out = nullptr) {
        if (auto it = map_.find(d); it != map_.end()) {
            it->second.last_used_swap = swap;
            if (out) *out = &it->second;
            ++stats_.hit;
            return Probe::Hit;
        }
        ++stats_.miss;
        if (!seen_.seen_or_mark(d)) return Probe::Miss;
        auto& e = map_[d];
        e.last_used_swap = swap;
        if (out) *out = &e;
        ++stats_.admitted;
        return Probe::Admitted;
    }
    void erase(const Digest& d) { stats_.evicted += map_.erase(d); }

    // At the swap: every 64 swaps drop entries idle for idle_swaps; over the cap
    // drop entries idle for 120 swaps, then anything not used in the last 2.
    void end_swap(uint64_t swap, uint64_t idle_swaps = 600) {
        if (swap % 64 == 0) drop_older_than(swap, idle_swaps);
        if (map_.size() > max_entries_) drop_older_than(swap, 120);
        if (map_.size() > max_entries_) drop_older_than(swap, 2);
    }
    size_t size() const { return map_.size(); }
    template <class Fn>
    void for_each(Fn&& fn) const {
        for (const auto& [d, e] : map_) fn(e.payload);
    }
    // Drop everything not used in the last `age` swaps (budget pressure).
    void drop_idle(uint64_t swap, uint64_t age) { drop_older_than(swap, age); }
    Stats& stats() { return stats_; }
    const Stats& stats() const { return stats_; }

private:
    void drop_older_than(uint64_t swap, uint64_t age) {
        for (auto it = map_.begin(); it != map_.end();) {
            if (swap > it->second.last_used_swap && swap - it->second.last_used_swap > age) {
                it = map_.erase(it);
                ++stats_.evicted;
            } else {
                ++it;
            }
        }
    }
    size_t max_entries_;
    std::unordered_map<Digest, Entry, DigestHash> map_;
    SeenFilter seen_;
    Stats stats_;
};

// One stats line: "PREP-DRAW swap= draws= eligible= hit= miss= admitted= entries= evicted= hit_pct= elig_pct=".
// Counts are since the previous line (the caller resets with take()).
inline std::string stats_line(uint64_t swap, const Stats& s, size_t entries) {
    char buf[640];
    const double hp = s.eligible ? 100.0 * static_cast<double>(s.hit) / static_cast<double>(s.eligible) : 0.0;
    const double ep = s.draws ? 100.0 * static_cast<double>(s.eligible) / static_cast<double>(s.draws) : 0.0;
    std::snprintf(buf, sizeof(buf),
                  "PREP-DRAW swap=%llu draws=%llu eligible=%llu hit=%llu miss=%llu admitted=%llu "
                  "entries=%zu evicted=%llu hit_pct=%.1f elig_pct=%.1f no_rect=%llu no_instance=%llu "
                  "no_span=%llu index_copied=%llu built=%llu reused=%llu stale=%llu verified=%llu "
                  "mismatched=%llu",
                  static_cast<unsigned long long>(swap), static_cast<unsigned long long>(s.draws),
                  static_cast<unsigned long long>(s.eligible), static_cast<unsigned long long>(s.hit),
                  static_cast<unsigned long long>(s.miss), static_cast<unsigned long long>(s.admitted),
                  entries, static_cast<unsigned long long>(s.evicted), hp, ep,
                  static_cast<unsigned long long>(s.no_rect),
                  static_cast<unsigned long long>(s.no_instance),
                  static_cast<unsigned long long>(s.no_span),
                  static_cast<unsigned long long>(s.index_copied),
                  static_cast<unsigned long long>(s.built), static_cast<unsigned long long>(s.reused),
                  static_cast<unsigned long long>(s.stale), static_cast<unsigned long long>(s.verified),
                  static_cast<unsigned long long>(s.mismatched));
    return buf;
}

}  // namespace nwii::runtime::prepdraw
