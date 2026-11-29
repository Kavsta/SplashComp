#pragma once

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

#include "runtime/gx2_rt_sample.h"

namespace nwii::runtime {

// Surface cache bookkeeping (pmsurf steps 2-4). Pure logic, no GPU types, so
// the state machine, routing decisions and readback sets are unit tested on
// synthetic keys.
//
// Cemu keeps one host texture per guest surface and treats guest RAM as
// stale while the host texture was written by the GPU. A surface is
//   guest_valid  RAM holds the current contents (never rendered / CPU wrote)
//   gpu_valid    the GPU texture holds the current contents (RAM may be stale)
// A draw / clear / GPU copy into a surface sets gpu_valid and clears
// guest_valid; a readback to RAM sets guest_valid again (gpu stays valid).

enum SurfaceRole : uint8_t {
    kRoleColor = 1,
    kRoleDepth = 2,
    kRoleSampled = 4,
};

struct SurfaceState {
    bool guest_valid{true};
    bool gpu_valid{false};
    uint64_t last_render_swap{0};
    uint8_t roles{0};
    uint64_t signature{0};
};

// Where the next sample of a surface must come from.
enum class SampleSource : uint8_t {
    // GPU texture is current: bind / GPU-copy it, never decode RAM
    gpu,
    // RAM is current and the surface was never uploaded: decode + upload
    upload_guest,
};

class SurfaceCache {
public:
    SurfaceState& touch(const Gx2RtKey& key) { return entries_[key]; }

    const SurfaceState* find(const Gx2RtKey& key) const {
        const auto it = entries_.find(key);
        return it == entries_.end() ? nullptr : &it->second;
    }

    // A draw / clear / GPU copy wrote the surface on the GPU.
    void on_gpu_write(const Gx2RtKey& key, uint64_t swap, uint8_t role) {
        auto& entry = entries_[key];
        entry.gpu_valid = true;
        entry.guest_valid = false;
        entry.last_render_swap = swap;
        entry.roles |= role;
    }

    // The GPU contents were written back to guest RAM.
    void on_readback(const Gx2RtKey& key) {
        if (const auto it = entries_.find(key); it != entries_.end()) {
            it->second.guest_valid = true;
        }
    }

    // The guest CPU rewrote the memory of the surface: the GPU copy is stale.
    void on_guest_write(const Gx2RtKey& key) {
        if (const auto it = entries_.find(key); it != entries_.end()) {
            it->second.gpu_valid = false;
            it->second.guest_valid = true;
        }
    }

    void erase(const Gx2RtKey& key) { entries_.erase(key); }

    // The GPU entry that currently backs a sample of `wanted`: an exact key
    // match first, otherwise a gpu_valid entry on the same backing image with
    // other logical dimensions. nullopt when RAM must be used.
    std::optional<Gx2RtKey> gpu_source(const Gx2RtKey& wanted) const {
        if (const auto it = entries_.find(wanted);
            it != entries_.end() && it->second.gpu_valid) {
            return wanted;
        }
        // Only entries with the same image address can share the backing;
        // walk that key range (first match in key order, as before). The full
        // walk ran per sampled texture and grew with every texture touched.
        std::optional<Gx2RtKey> found;
        for_each_same_backing(entries_, wanted,
                              [&](const Gx2RtKey& key, const SurfaceState& state) {
                                  if (!state.gpu_valid) return false;
                                  found = key;
                                  return true;
                              });
        return found;
    }

    SampleSource sample_source(const Gx2RtKey& wanted) const {
        return gpu_source(wanted) ? SampleSource::gpu
                                  : SampleSource::upload_guest;
    }

    // The content-signature revalidation of guest textures only makes sense
    // for surfaces whose RAM is the truth.
    bool should_revalidate(const Gx2RtKey& key) const {
        const auto* state = find(key);
        return state == nullptr || !state->gpu_valid;
    }

    size_t size() const { return entries_.size(); }
    const std::map<Gx2RtKey, SurfaceState>& entries() const {
        return entries_;
    }

private:
    std::map<Gx2RtKey, SurfaceState> entries_;
};

}  // namespace nwii::runtime
