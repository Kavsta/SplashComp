#pragma once

// Retirement policy for recorded GX2 display lists (pure, unit tested).
//
// On hardware a display list is guest memory and stays callable for as long
// as the guest keeps it, so dropping a recorded list loses its draws for good.
// Replay payloads are re-staged into the replay arena on every call, so the
// arena block of an idle list can be returned once no current binding or
// active replay references it; the next call reserves a new one. Recorded host commands are erased only when the host
// copy exceeds its budget, oldest idle lists first.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace nwii::runtime::dlretire {

inline constexpr uint64_t kIdleSwaps = 120;
inline constexpr uint64_t kHostBudgetBytes = 512ull << 20;
inline constexpr size_t kMaxLists = 65536;

struct Entry {
    uint64_t last_used{};   // swap of the last record or replay
    uint64_t host_bytes{};  // recorded host payload + command records
    bool has_block{};       // holds a replay arena block
};

struct Plan {
    std::vector<size_t> release;  // idle: return the arena block, keep the list
    std::vector<size_t> erase;    // over budget: drop the recorded list
};

inline bool idle(const Entry& entry, uint64_t swap) {
    return entry.last_used + kIdleSwaps < swap;
}

inline Plan plan(std::span<const Entry> entries, uint64_t swap,
                 uint64_t host_budget = kHostBudgetBytes,
                 size_t max_lists = kMaxLists) {
    Plan out;
    uint64_t host = 0;
    std::vector<size_t> candidates;
    for (size_t i = 0; i < entries.size(); ++i) {
        host += entries[i].host_bytes;
        if (!idle(entries[i], swap)) continue;
        candidates.push_back(i);
    }
    size_t count = entries.size();
    std::vector<bool> erased(entries.size());
    if (host > host_budget || count > max_lists) {
        std::stable_sort(candidates.begin(), candidates.end(),
                         [&](size_t a, size_t b) {
                             return entries[a].last_used < entries[b].last_used;
                         });
        for (const size_t i : candidates) {
            if (host <= host_budget && count <= max_lists) break;
            out.erase.push_back(i);
            erased[i] = true;
            host -= entries[i].host_bytes;
            --count;
        }
    }
    for (const size_t i : candidates)
        if (!erased[i] && entries[i].has_block) out.release.push_back(i);
    return out;
}

// Arena pressure (pmroute 2026-11-30): when a recording cannot get a replay
// block even after the idle pass and coalescing, eligible lists not called in
// the last `keep_swaps` swaps give their blocks back. The runtime excludes
// bound descriptors and active replays before applying this age policy. Payloads are re-staged on each
// call, so this only costs a re-reservation; lists stay recorded. Without it a
// scene that records many short-lived lists (the Port Prisma fountain, ~40k
// lists inside the 120-swap idle window) fragments the 256 MiB arena and the
// next large list faults.
inline constexpr uint64_t kPressureKeepSwaps = 2;

inline std::vector<size_t> pressure_release(std::span<const Entry> entries,
                                            uint64_t swap,
                                            uint64_t keep_swaps = kPressureKeepSwaps) {
    std::vector<size_t> out;
    for (size_t i = 0; i < entries.size(); ++i)
        if (entries[i].has_block && entries[i].last_used + keep_swaps < swap)
            out.push_back(i);
    return out;
}

} // namespace nwii::runtime::dlretire
