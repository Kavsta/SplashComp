// Synthetic tests for the display-list retirement policy (display_list_retire.h).
#include "runtime/display_list_retire.h"
#include "test_support.h"

#include <vector>

namespace {
using nwii::runtime::dlretire::Entry;
using nwii::runtime::dlretire::kIdleSwaps;
using nwii::runtime::dlretire::plan;

void test_idle_lists_release_blocks_but_are_kept() {
    const std::vector<Entry> entries{
        {0, 100, true},     // idle with a block: release, keep
        {0, 100, false},    // idle, never called: nothing to do, keep
        {1000, 100, true},  // recently used: untouched
    };
    const auto p = plan(entries, 1000);
    test::require(p.erase.empty(), "under budget nothing is erased");
    test::require(p.release.size() == 1 && p.release[0] == 0,
                  "only the idle list with a block gives it back");
}

void test_recent_lists_are_never_touched() {
    const std::vector<Entry> entries{{1000 - kIdleSwaps, 1000, true}};
    const auto p = plan(entries, 1000, /*host_budget=*/1, /*max_lists=*/0);
    test::require(p.erase.empty() && p.release.empty(),
                  "a list used within the idle window is kept even over budget");
}

void test_over_budget_erases_oldest_idle_first() {
    const std::vector<Entry> entries{
        {50, 400, true},    // idle, newer
        {10, 400, false},   // idle, oldest
        {990, 400, true},   // recent
    };
    const auto p = plan(entries, 1000, /*host_budget=*/900);
    test::require(p.erase.size() == 1 && p.erase[0] == 1,
                  "the oldest idle list is erased first, only until under budget");
    test::require(p.release.size() == 1 && p.release[0] == 0,
                  "kept idle lists still give back their block");
}

void test_list_count_limit() {
    std::vector<Entry> entries;
    for (uint64_t i = 0; i < 6; ++i) entries.push_back({i, 1, false});
    const auto p = plan(entries, 1000, /*host_budget=*/1u << 30, /*max_lists=*/4);
    test::require(p.erase.size() == 2 && p.erase[0] == 0 && p.erase[1] == 1,
                  "over the list limit the two oldest idle lists are erased");
}
} // namespace

int main() {
    test_idle_lists_release_blocks_but_are_kept();
    test_recent_lists_are_never_touched();
    test_over_budget_erases_oldest_idle_first();
    test_list_count_limit();
    return 0;
}
