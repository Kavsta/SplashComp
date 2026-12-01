#pragma once

#include "runtime/executor.h"

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nwii::runtime {
// Native replacements for guest routines, addressed by name instead of by
// address. The routine is the portable half — Yaz0 is the same format in every
// Nintendo title — while the address it sits at is per-build, so it comes from
// the `[hle_hooks]` table of a game profile:
//
//     [hle_hooks]
//     "0275F480" = "Yaz0Decode"
//
// A name this table does not know is a load-time error. The alternative is a
// hook that silently never fires, which costs a full rebuild to notice.
//
// A hook name may carry parameters in parentheses, for hooks that replace an
// inlined loop rather than a whole function and so must be told which guest
// registers hold their operands and where the guest code continues:
//
//     "0233C76C" = "Lz11Loop(src=r4,skip=8,cur=r30,dst=r29,len=r31,exit=0233CB44)"
//
// find_native_hook looks up the bare name (parameters are ignored there).
NativeThunk find_native_hook(std::string_view name);

// Owns hook parameters and asynchronous jobs for one guest address space. The
// destructor waits for workers before the Machine's image can be destroyed.
class NativeHookSession {
public:
    explicit NativeHookSession(GuestMemory& memory);
    ~NativeHookSession();
    NativeHookSession(const NativeHookSession&) = delete;
    NativeHookSession& operator=(const NativeHookSession&) = delete;
    std::vector<std::pair<uint32_t, NativeThunk>> patches(uint32_t address,
                                                         std::string_view spec);
    size_t pending_jobs() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// The patches a profile entry installs: the hook at `address` and any
// companion patch it needs (a verify checkpoint at a loop exit). Empty when
// the hook's environment gate is off, so an opt-in hook can sit in a profile
// without changing a run that does not ask for it. Throws std::runtime_error
// for an unknown name or malformed parameters (load-time error, as above).

// Every guest address `spec` may patch at `address` in any gate setting (the
// hook itself plus companion patches such as the LZ11 verify checkpoint). The
// generator uses this to decide which recompiled blocks must test for a
// patch; see Executor::declare_patch_coverage. Throws like NativeHookSession::patches.
std::vector<uint32_t> native_hook_addresses(uint32_t address,
                                            std::string_view spec);

// Counters of the LZ11 loop hook (NWIIU_HLE_LZ11), for tests and logs.
struct Lz11HookStats {
    uint64_t calls = 0;       // hook entries
    uint64_t native = 0;      // decoded natively (=1)
    uint64_t declined = 0;    // handed back to the guest code (overlap, short source, ...)
    uint64_t verified = 0;    // verify: guest result compared
    uint64_t mismatches = 0;  // verify: compares that differed
    uint64_t bytes = 0;       // bytes produced natively or verified
};
Lz11HookStats lz11_hook_stats();
void reset_lz11_hook_stats();

// Every name find_native_hook accepts, sorted. `nwiiu-run --list-hooks` prints
// this so a profile author does not have to read the source to learn the set.
std::span<const std::string_view> native_hook_names();

// The hooks WWHD EU v0 needs, as the profile in configs/wwhd-eu-v0.toml states
// them. Kept as the Machine default so that an invocation without a profile
// still boots the one authenticated title exactly as it did before profiles
// existed; pass an explicit map (even an empty one) to opt out.
const std::map<uint32_t, std::string>& default_hle_hooks();
} // namespace nwii::runtime
