#pragma once

// heapscan NWIIU_HEAP_FAST: a key-sorted sequence stored as a list of small
// sorted chunks (64..128 elements). Replaces the expanded heap's flat free
// vector (memmove of the whole tail on every insert / erase) and its std::map
// of allocations (pointer chasing over 30-50k nodes in the Color Splash main
// heap). Optional per-chunk maximum of a size field lets a first-fit scan skip
// whole chunks that cannot hold the request, without changing which block the
// in-order scan picks. Pure data structure, no guest types.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nwii::runtime {

// Traits: static uint32_t key(const T&); static uint32_t size(const T&) (used
// only when kTrackMax).
template <typename T, typename Traits, bool kTrackMax, uint32_t kSplitAt = 128>
class SortedChunks {
public:
    struct Pos {
        uint32_t c{};
        uint32_t o{};
        bool operator==(const Pos&) const = default;
    };
    static constexpr uint32_t kSplit = kSplitAt;   // a chunk reaching this splits in two
    static constexpr uint32_t kMerge = kSplitAt / 8;  // below this it merges into a neighbour

    size_t size() const { return count_; }
    bool empty() const { return count_ == 0; }
    Pos end() const { return Pos{static_cast<uint32_t>(chunks_.size()), 0}; }
    bool is_end(Pos p) const { return p.c >= chunks_.size(); }
    Pos first() const { return Pos{0, 0}; }  // == end() when empty
    Pos last() const {
        if (chunks_.empty()) return end();
        const uint32_t c = static_cast<uint32_t>(chunks_.size() - 1);
        return Pos{c, static_cast<uint32_t>(chunks_[c].v.size() - 1)};
    }
    T& at(Pos p) { return chunks_[p.c].v[p.o]; }
    const T& at(Pos p) const { return chunks_[p.c].v[p.o]; }
    // Steps to the next / previous element; false (p unchanged) at the ends.
    bool next(Pos& p) const {
        if (p.o + 1 < chunks_[p.c].v.size()) {
            ++p.o;
            return true;
        }
        if (p.c + 1 < chunks_.size()) {
            ++p.c;
            p.o = 0;
            return true;
        }
        return false;
    }
    bool prev(Pos& p) const {
        if (p.o > 0) {
            --p.o;
            return true;
        }
        if (p.c > 0) {
            --p.c;
            p.o = static_cast<uint32_t>(chunks_[p.c].v.size() - 1);
            return true;
        }
        return false;
    }
    // First element with key >= k (end() if none).
    Pos lower_bound(uint32_t k) const {
        // Last chunk whose first key <= k; the answer is in it or starts the next.
        size_t lo = 0, hi = chunks_.size();
        while (lo < hi) {
            const size_t mid = (lo + hi) / 2;
            if (chunks_[mid].first <= k) lo = mid + 1;
            else hi = mid;
        }
        if (lo == 0) return Pos{0, 0};
        const size_t c = lo - 1;
        const auto& v = chunks_[c].v;
        const auto it = std::lower_bound(v.begin(), v.end(), k, [](const T& t, uint32_t key) {
            return Traits::key(t) < key;
        });
        if (it == v.end()) {
            return c + 1 < chunks_.size() ? Pos{static_cast<uint32_t>(c + 1), 0} : end();
        }
        return Pos{static_cast<uint32_t>(c), static_cast<uint32_t>(it - v.begin())};
    }
    Pos find(uint32_t k) const {
        const Pos p = lower_bound(k);
        return !is_end(p) && Traits::key(at(p)) == k ? p : end();
    }
    // Exact find for ascending queries: `cursor` (valid while `have`) stays on
    // the last element with key <= the previous query; a few steps forward
    // usually settle the next one without a search.
    Pos find_ascending(Pos& cursor, bool& have, uint32_t k) const {
        if (have) {
            for (int i = 0; i < 8; ++i) {
                const uint32_t kk = Traits::key(at(cursor));
                if (kk == k) return cursor;
                Pos q = cursor;
                if (!next(q)) return end();
                if (Traits::key(at(q)) > k) return end();
                cursor = q;
            }
        }
        Pos p = lower_bound(k);
        if (is_end(p)) {
            have = !empty();
            if (have) cursor = last();
            return end();
        }
        if (Traits::key(at(p)) == k) {
            cursor = p;
            have = true;
            return p;
        }
        Pos q = p;
        have = prev(q);
        if (have) cursor = q;
        return end();
    }
    // Inserts before p (p may be end()); returns the new element's position.
    Pos insert(Pos p, const T& t) {
        ++count_;
        if (chunks_.empty()) {
            chunks_.push_back(Chunk{{t}, Traits::key(t), size_of(t)});
            return Pos{0, 0};
        }
        if (is_end(p)) {
            p.c = static_cast<uint32_t>(chunks_.size() - 1);
            p.o = static_cast<uint32_t>(chunks_[p.c].v.size());
        }
        Chunk& ch = chunks_[p.c];
        ch.v.insert(ch.v.begin() + p.o, t);
        if (p.o == 0) ch.first = Traits::key(t);
        if constexpr (kTrackMax) ch.max = std::max(ch.max, Traits::size(t));
        if (ch.v.size() >= kSplit) {
            split(p.c);
            if (p.o >= chunks_[p.c].v.size()) {
                p.o -= static_cast<uint32_t>(chunks_[p.c].v.size());
                ++p.c;
            }
        }
        return p;
    }
    void erase(Pos p) {
        --count_;
        Chunk& ch = chunks_[p.c];
        const uint32_t gone = size_of(ch.v[p.o]);
        ch.v.erase(ch.v.begin() + p.o);
        if (ch.v.empty()) {
            chunks_.erase(chunks_.begin() + p.c);
            return;
        }
        if (p.o == 0) ch.first = Traits::key(ch.v.front());
        if constexpr (kTrackMax) {
            if (gone == ch.max) recompute_max(ch);
        }
        if (ch.v.size() < kMerge) merge(p.c);
    }
    // Replaces the element at p; the key must keep the order.
    void replace(Pos p, const T& t) {
        Chunk& ch = chunks_[p.c];
        const uint32_t old = size_of(ch.v[p.o]);
        ch.v[p.o] = t;
        if (p.o == 0) ch.first = Traits::key(t);
        if constexpr (kTrackMax) {
            const uint32_t now = Traits::size(t);
            if (now >= ch.max) ch.max = now;
            else if (old == ch.max) recompute_max(ch);
        }
    }
    // First / last position (scan order) whose element passes `fits`, testing
    // only elements with size >= min_size unless `test_all(chunk last key)`
    // says the chunk must be scanned element by element. Returns end() if none.
    template <typename Fits, typename TestAll>
    Pos scan_forward(uint64_t min_size, TestAll test_all, Fits fits) const {
        for (uint32_t c = 0; c < chunks_.size(); ++c) {
            const Chunk& ch = chunks_[c];
            if (kTrackMax && ch.max < min_size && !test_all(Traits::key(ch.v.back()))) continue;
            for (uint32_t o = 0; o < ch.v.size(); ++o) {
                if (fits(ch.v[o])) return Pos{c, o};
            }
        }
        return end();
    }
    template <typename Fits>
    Pos scan_backward(uint64_t min_size, Fits fits) const {
        for (size_t c = chunks_.size(); c-- > 0;) {
            const Chunk& ch = chunks_[c];
            if (kTrackMax && ch.max < min_size) continue;
            for (size_t o = ch.v.size(); o-- > 0;) {
                if (fits(ch.v[o])) return Pos{static_cast<uint32_t>(c), static_cast<uint32_t>(o)};
            }
        }
        return end();
    }
    template <typename Fn>
    void for_each(Fn fn) const {
        for (const auto& ch : chunks_)
            for (const auto& t : ch.v) fn(t);
    }
    // Test hook: chunk invariants (sorted, cached first / max, sizes).
    bool check() const {
        size_t n = 0;
        bool have = false;
        uint32_t prev = 0;
        for (const auto& ch : chunks_) {
            if (ch.v.empty() || ch.v.size() >= kSplit) return false;
            if (ch.first != Traits::key(ch.v.front())) return false;
            uint32_t mx = 0;
            for (const auto& t : ch.v) {
                if (have && Traits::key(t) <= prev) return false;
                prev = Traits::key(t);
                have = true;
                if constexpr (kTrackMax) mx = std::max(mx, Traits::size(t));
            }
            if (kTrackMax && mx != ch.max) return false;
            n += ch.v.size();
        }
        return n == count_;
    }
    size_t chunk_count() const { return chunks_.size(); }

private:
    struct Chunk {
        std::vector<T> v;
        uint32_t first{};
        uint32_t max{};
    };
    static uint32_t size_of(const T& t) {
        if constexpr (kTrackMax) return Traits::size(t);
        else return 0;
    }
    static void recompute_max(Chunk& ch) {
        uint32_t m = 0;
        for (const auto& t : ch.v) m = std::max(m, Traits::size(t));
        ch.max = m;
    }
    void split(uint32_t c) {
        Chunk& ch = chunks_[c];
        const size_t half = ch.v.size() / 2;
        Chunk tail;
        tail.v.assign(ch.v.begin() + static_cast<std::ptrdiff_t>(half), ch.v.end());
        ch.v.resize(half);
        tail.first = Traits::key(tail.v.front());
        if constexpr (kTrackMax) {
            recompute_max(ch);
            recompute_max(tail);
        }
        chunks_.insert(chunks_.begin() + c + 1, std::move(tail));
    }
    void merge(uint32_t c) {
        // Into the smaller neighbour, unless that would reach the split size.
        uint32_t into;
        if (c > 0 && (c + 1 >= chunks_.size() ||
                      chunks_[c - 1].v.size() <= chunks_[c + 1].v.size())) {
            into = c - 1;
        } else if (c + 1 < chunks_.size()) {
            into = c + 1;
        } else {
            return;
        }
        Chunk& a = chunks_[std::min(c, into)];
        Chunk& b = chunks_[std::max(c, into)];
        if (a.v.size() + b.v.size() >= kSplit) return;
        a.v.insert(a.v.end(), b.v.begin(), b.v.end());
        if constexpr (kTrackMax) a.max = std::max(a.max, b.max);
        chunks_.erase(chunks_.begin() + std::max(c, into));
    }

    std::vector<Chunk> chunks_;
    size_t count_{};
};

}  // namespace nwii::runtime
