// pm19 --lean-guard: chain_ok_lean (one-global gate + effective patch bracket)
// must decide exactly like chain_ok for every budget, executor, patch set and
// target range. `chain_gate_test disable` runs under NWIIU_DISABLE_LO/HI (the
// diagnostic range that defers every overlapping block) and checks the same.
#include "runtime/block_chain.h"
#include "runtime/cpu_context.h"
#include "runtime/executor.h"
#include "runtime/patch_guard.h"
#include "test_support.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {
using nwii::runtime::chain_ok;
using nwii::runtime::chain_ok_lean;
using nwii::runtime::CPUContext;
using nwii::runtime::g_chain_gate;
using nwii::runtime::set_block_chain;
using nwii::runtime::set_patched_addresses;

uint64_t rng_state = 0x9E3779B97F4A7C15ull;
uint32_t rnd() {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return static_cast<uint32_t>(rng_state >> 11);
}

// Compare both guards over a grid of budgets, executors and targets.
size_t compare_all(const char* what) {
    static const nwii::runtime::Executor* const kExec =
        reinterpret_cast<const nwii::runtime::Executor*>(uintptr_t{0x1000});
    size_t yes = 0, no = 0;
    const std::array<uint32_t, 14> targets{
        0x02000000, 0x020000F0, 0x020000FC, 0x02000100, 0x02000104, 0x02000200,
        0x020001FC, 0x02000204, 0x02FFFFF0, 0x02FFFFFC, 0x03000000, 0x00000000,
        0xFFFFFFF0, 0x10000000};
    for (const uint32_t target : targets) {
        for (const uint32_t instructions : {1u, 2u, 3u, 8u, 64u}) {
            for (const bool executor : {false, true}) {
                for (const uint64_t count : {0ull, 5ull, 100ull}) {
                    for (const uint64_t end :
                         {0ull, 5ull, 6ull, 99ull, 100ull, 101ull, 108ull,
                          109ull, 1000ull}) {
                        CPUContext cpu;
                        cpu.instruction_count = count;
                        cpu.native_instruction_endpoint = end;
                        cpu.native_executor = executor ? kExec : nullptr;
                        const bool full = chain_ok(cpu, target, instructions);
                        const bool lean =
                            chain_ok_lean(cpu, target, instructions);
                        test::require(full == lean, what);
                        (full ? yes : no) += 1;
                    }
                }
            }
        }
    }
    test::require(yes > 0 && no > 0, "the grid exercises both outcomes");
    return yes;
}

void test_no_patches() {
    set_patched_addresses(nullptr, 0);
    compare_all("no patches");
}

void test_patch_sets() {
    {
        const std::array<uint32_t, 1> one{0x02000100};
        set_patched_addresses(one.data(), 1);
        compare_all("one patch");
        test::require(g_chain_gate.lo == 0x02000100 &&
                          g_chain_gate.hi == 0x02000100,
                      "bracket of one patch");
    }
    {
        const std::array<uint32_t, 5> cluster{0x02000200, 0x020000FC,
                                              0x02000100, 0x02000100,
                                              0x02000104};
        set_patched_addresses(cluster.data(), 5);
        compare_all("cluster");
        test::require(g_chain_gate.lo == 0x020000FC &&
                          g_chain_gate.hi == 0x02000200,
                      "bracket of the cluster");
    }
    {
        const std::array<uint32_t, 2> edges{0x00000000, 0xFFFFFFFC};
        set_patched_addresses(edges.data(), 2);
        compare_all("whole-range bracket");
    }
    // Random sets, published one after the other (the list is replaced).
    for (int round = 0; round < 40; ++round) {
        std::vector<uint32_t> patches;
        const uint32_t n = 1 + rnd() % 6;
        const uint32_t base = 0x02000000 + (rnd() % 0x400) * 4;
        for (uint32_t i = 0; i < n; ++i) {
            patches.push_back(base + (rnd() % 0x80) * 4);
        }
        set_patched_addresses(patches.data(), n);
        compare_all("random patch set");
    }
    set_patched_addresses(nullptr, 0);
    test::require(g_chain_gate.lo == 0xFFFFFFFFu && g_chain_gate.hi == 0u,
                  "clearing the patches empties the bracket");
    compare_all("cleared again");
}

void test_gate_follows_switch() {
    set_block_chain(true);
    test::require(nwii::runtime::g_block_chain && g_chain_gate.enabled,
                  "gate on");
    set_block_chain(false);
    test::require(!nwii::runtime::g_block_chain && !g_chain_gate.enabled,
                  "gate off");
}

void test_disable_range() {
    test::require(nwii::runtime::g_disable_range_active,
                  "the diagnostic range is active under the env");
    test::require(g_chain_gate.lo == 0u && g_chain_gate.hi == 0xFFFFFFFFu,
                  "an active diagnostic range brackets everything");
    set_patched_addresses(nullptr, 0);
    test::require(g_chain_gate.lo == 0u && g_chain_gate.hi == 0xFFFFFFFFu,
                  "clearing patches keeps the diagnostic range bracketed");
    compare_all("diagnostic range, no patches");
    const std::array<uint32_t, 2> patches{0x02000100, 0x02000104};
    set_patched_addresses(patches.data(), 2);
    compare_all("diagnostic range with patches");
    set_patched_addresses(nullptr, 0);
}
} // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "env_chain") == 0) {
        // NWIIU_BLOCK_CHAIN=1 in the environment: the gate mirrors the switch
        // from the first line of main (static initialisation order).
        test::require(nwii::runtime::g_block_chain,
                      "NWIIU_BLOCK_CHAIN=1 turns g_block_chain on");
        test::require(g_chain_gate.enabled == nwii::runtime::g_block_chain,
                      "g_chain_gate.enabled == g_block_chain at start of main");
        std::puts("chain_gate_test env_chain ok");
        return 0;
    }
    if (argc > 1 && std::strcmp(argv[1], "disable") == 0) {
        test_disable_range();
        std::puts("chain_gate_test disable ok");
        return 0;
    }
    test::require(!nwii::runtime::g_disable_range_active,
                  "no diagnostic range in the plain run");
    test_no_patches();
    test_patch_sets();
    test_gate_follows_switch();
    std::puts("chain_gate_test ok");
    return 0;
}
