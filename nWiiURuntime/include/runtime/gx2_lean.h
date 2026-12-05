#pragma once

// gx2lean (2026-12-05) NWIIU_GX2_LEAN: cheaper GX2 / import handler entry on
// the guest thread. Default off. Value: "1" or "all" = every part, otherwise a
// comma list of part names (unknown names are ignored):
//   record  - the display-list recording wrapper passes the live CPUContext to
//             the recorder instead of copying the whole context (~850 bytes)
//             on every recordable GX2 call (the recorder only reads it);
//   replay  - generic display-list replay reuses one scratch CPUContext and
//             resets only the registers a handler can see, instead of building
//             a zeroed context per command;
//   copydl  - GX2CopyDisplayList / GX2CallDisplayList of raw PM4 shader
//             lists: the list words are read in one pass, the decode is
//             reused while the words are unchanged, handler indices are looked
//             up once, and the SYNTH_FAST shader-object cache compares the
//             program bytes in place instead of copying and hashing them;
//   import  - import dispatch through a direct-mapped pc cache in front of the
//             two std::map lookups (imports, handlers) per HLE call.
// Each part keeps Cemu / existing semantics: same handler, same arguments,
// same results; only the host-side bookkeeping changes.

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace nwii::runtime::gx2lean {

enum Part : uint32_t {
    kRecord = 1u << 0,
    kReplay = 1u << 1,
    kImport = 1u << 2,
    kCopyDl = 1u << 3,
    kAll = kRecord | kReplay | kImport | kCopyDl,
};

inline uint32_t parse(const char* v) {
    if (v == nullptr || v[0] == '\0') return 0;
    const std::string_view s{v};
    if (s == "0") return 0;
    if (s == "1" || s == "all") return kAll;
    uint32_t mask = 0;
    size_t start = 0;
    while (start <= s.size()) {
        size_t end = s.find(',', start);
        if (end == std::string_view::npos) end = s.size();
        const std::string_view t = s.substr(start, end - start);
        if (t == "record") mask |= kRecord;
        else if (t == "replay") mask |= kReplay;
        else if (t == "import") mask |= kImport;
        else if (t == "copydl") mask |= kCopyDl;
        start = end + 1;
    }
    return mask;
}

// Read once from the environment; tests may replace it (set_mask_for_test)
// before building the runtime they exercise.
inline std::atomic<uint32_t>& mask_storage() {
    static std::atomic<uint32_t> m{parse(std::getenv("NWIIU_GX2_LEAN"))};
    return m;
}
inline uint32_t mask() { return mask_storage().load(std::memory_order_relaxed); }
inline void set_mask_for_test(uint32_t m) {
    mask_storage().store(m, std::memory_order_relaxed);
}
inline bool on(Part p) { return (mask() & p) != 0; }

}  // namespace nwii::runtime::gx2lean
