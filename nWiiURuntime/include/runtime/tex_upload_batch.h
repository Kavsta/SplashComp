#pragma once

// cspresent 2026-12-04 NWIIU_TEX_UPLOAD_BATCH=1 (default off): staged texture
// uploads. Without it every texture upload (SplashGpu::upload / upload_levels /
// upload_bc_levels) creates its own transfer buffer, acquires and submits its
// own command buffer and releases the buffer again. With it the texel bytes
// go into one persistent staging transfer buffer (mapped with cycle=true at
// the start of each batch, so SDL_GPU rotates through its own ring of backing
// buffers while an older batch is still in flight) and the copies are encoded
// together: one command buffer, one copy pass for the level-0 / BC copies,
// the GPU mip generations, then one copy pass for the guest mip levels that
// replace generated ones.
//
// When a batch is submitted: before ANY other GPU submission of the device
// (SplashGpu::command_buffer(), flush(), wait_idle(), downloads, draws), so the
// queue order of every upload relative to every other command buffer is the
// same as without batching. A texture already in the batch, or a batch that
// would overflow the staging buffer, submits the batch first; an upload larger
// than the staging buffer takes the old direct path.
//
//   NWIIU_TEX_UPLOAD_BATCH=1        on
//   NWIIU_TEX_UPLOAD_BATCH_MB=<n>   staging buffer size, 1..256 MB (default 16)
//
// This file is the SDL-free planner (unit tested on synthetic data,
// tests/tex_upload_batch_test.cpp); SplashGpu applies the plan.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace nwii::runtime::texbatch {

struct Config {
    bool on{};
    size_t cap_bytes{size_t{16} << 20};
};

inline Config parse(const char* on, const char* mb) {
    Config c;
    c.on = on != nullptr && std::string_view(on) == "1";
    if (mb != nullptr && mb[0] != '\0') {
        char* end = nullptr;
        const unsigned long long v = std::strtoull(mb, &end, 10);
        if (end != mb && *end == '\0' && v >= 1 && v <= 256) {
            c.cap_bytes = static_cast<size_t>(v) << 20;
        }
    }
    return c;
}

// Staging offsets are 256-byte aligned (any texel / BC block size divides it).
constexpr size_t kAlign = 256;
inline size_t align_up(size_t v) { return (v + kAlign - 1) & ~(kAlign - 1); }

enum class Phase : uint8_t {
    base,        // level 0 / BC levels / plain uploads: before mip generation
    after_mips,  // guest mip levels that replace generated levels
};

struct Copy {
    void* texture{};
    uint32_t level{};
    uint32_t width{}, height{};
    size_t offset{};  // in the staging buffer
    Phase phase{Phase::base};
};

enum class Admit : uint8_t {
    join,         // fits: reserve() and record it in this batch
    submit_first, // submit the current batch, then join the next one
    direct,       // bigger than the staging buffer: old one-off path
};

class Batch {
public:
    explicit Batch(size_t cap = size_t{16} << 20) : cap_(cap) {}

    size_t capacity() const { return cap_; }
    size_t used() const { return used_; }
    bool empty() const { return copies_.empty() && generate_.empty(); }
    const std::vector<Copy>& copies() const { return copies_; }
    const std::vector<void*>& generate() const { return generate_; }
    bool contains(void* texture) const { return textures_.count(texture) != 0; }

    // One texture operation of `bytes` staging bytes in total.
    Admit admit(void* texture, size_t bytes) const {
        if (bytes > cap_) {
            return Admit::direct;
        }
        if (contains(texture) || align_up(used_) + bytes > cap_) {
            return Admit::submit_first;  // never for an empty batch (bytes <= cap)
        }
        return Admit::join;
    }
    // Marks `texture` as part of this batch (call once per operation, after
    // admit() returned join).
    void begin_op(void* texture) { textures_.insert(texture); }
    // Staging offset for `bytes` (aligned). Caller copies the bytes there.
    size_t reserve(size_t bytes) {
        const size_t at = align_up(used_);
        used_ = at + bytes;
        return at;
    }
    void add_copy(void* texture, uint32_t level, uint32_t w, uint32_t h, size_t offset,
                  Phase phase = Phase::base) {
        copies_.push_back(Copy{texture, level, w, h, offset, phase});
    }
    void add_generate(void* texture) { generate_.push_back(texture); }
    bool has_phase(Phase p) const {
        for (const auto& c : copies_) {
            if (c.phase == p) return true;
        }
        return false;
    }
    void clear() {
        copies_.clear();
        generate_.clear();
        textures_.clear();
        used_ = 0;
    }

private:
    size_t cap_;
    size_t used_{};
    std::vector<Copy> copies_;
    std::vector<void*> generate_;
    std::unordered_set<void*> textures_;
};

// The order a batch is encoded in: base copies, mip generations, after_mips
// copies. Every texture appears in one operation only, so this is the same
// result as running the operations one by one.
enum class StepKind : uint8_t { copy, generate };
struct Step {
    StepKind kind;
    size_t index;  // into copies() or generate()
};
inline std::vector<Step> plan(const Batch& b) {
    std::vector<Step> steps;
    steps.reserve(b.copies().size() + b.generate().size());
    for (size_t i = 0; i < b.copies().size(); ++i) {
        if (b.copies()[i].phase == Phase::base) steps.push_back({StepKind::copy, i});
    }
    for (size_t i = 0; i < b.generate().size(); ++i) {
        steps.push_back({StepKind::generate, i});
    }
    for (size_t i = 0; i < b.copies().size(); ++i) {
        if (b.copies()[i].phase == Phase::after_mips) steps.push_back({StepKind::copy, i});
    }
    return steps;
}

struct Stats {
    uint64_t ops{}, batches{}, direct{}, bytes{}, forced{};
};

}  // namespace nwii::runtime::texbatch
