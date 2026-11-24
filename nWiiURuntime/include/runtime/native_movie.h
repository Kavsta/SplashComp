#pragma once

// Native movie path (NWIIU_NATIVE_MOVIE=1, default off).
//
// The H.264 HLE keeps each decoded NV12 frame on the host and writes only an
// 8-byte tag at the start of each plane of the guest output buffer. The game
// copies that buffer into its own textures as usual, so the tag travels with
// it and names the frame a texture holds. The renderer then either
//   - presents the host frame directly when the game frame is nothing but the
//     movie quad plus full-screen passes derived from it ("direct"), or
//   - writes the real plane bytes into the guest texture just before a draw
//     that needs them ("materialise"), which is the unchanged game path.
// Nothing here is title specific; the game keeps driving decode, timing,
// audio and end of movie.

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace nwii::runtime::native_movie {

// 0 = off, 1 = substitute (texture bytes come from the host frame),
// 2 = substitute + direct presentation. Read from NWIIU_NATIVE_MOVIE once.
inline std::atomic<int>& level_storage() {
    static std::atomic<int> value{[] {
        const char* env = std::getenv("NWIIU_NATIVE_MOVIE");
        if (env == nullptr || env[0] == '\0' || env[0] == '0') {
            return 0;
        }
        return env[0] >= '2' && env[0] <= '9' ? 2 : 1;
    }()};
    return value;
}
inline int level() { return level_storage().load(std::memory_order_relaxed); }
inline bool enabled() { return level() >= 1; }
inline bool direct_enabled() { return level() >= 2; }
// Keep writing the full planes into the guest buffer under the tags (a failed
// identification then costs 8 pixels instead of a garbage picture).
inline std::atomic<int>& full_write_storage() {
    static std::atomic<int> value{[] {
        const char* env = std::getenv("NWIIU_NATIVE_MOVIE_FULLWRITE");
        return env != nullptr && env[0] == '1' ? 1 : 0;
    }()};
    return value;
}
inline bool keep_full_write() { return full_write_storage().load(std::memory_order_relaxed) != 0; }
inline void set_full_write_for_test(bool value) { full_write_storage().store(value ? 1 : 0); }
// Tests only: override the env (0, 1 or 2).
inline void set_enabled_for_test(int value) {
    level_storage().store(value, std::memory_order_relaxed);
}

// ---- plane tag ------------------------------------------------------
// 8 bytes: 'N' 'W' 0xB5 (0xA0 | plane) then the frame serial, big endian.
// 8 bytes stay inside the first micro tile row for R8 and RG8 surfaces.
constexpr size_t kTagSize = 8;
struct Tag {
    uint32_t plane{};   // 0 = luma, 1 = chroma
    uint32_t serial{};
};
inline std::array<uint8_t, kTagSize> encode_tag(uint32_t plane,
                                                uint32_t serial) {
    return {0x4E, 0x57, 0xB5, static_cast<uint8_t>(0xA0u | (plane & 1u)),
            static_cast<uint8_t>(serial >> 24),
            static_cast<uint8_t>(serial >> 16),
            static_cast<uint8_t>(serial >> 8), static_cast<uint8_t>(serial)};
}
inline std::optional<Tag> decode_tag(std::span<const uint8_t> bytes) {
    if (bytes.size() < kTagSize || bytes[0] != 0x4E || bytes[1] != 0x57 ||
        bytes[2] != 0xB5 || (bytes[3] & 0xFEu) != 0xA0u) {
        return std::nullopt;
    }
    return Tag{bytes[3] & 1u,
               uint32_t{bytes[4]} << 24 | uint32_t{bytes[5]} << 16 |
                   uint32_t{bytes[6]} << 8 | uint32_t{bytes[7]}};
}

// ---- decoded frame store ---------------------------------------------
struct Frame {
    uint32_t serial{};
    uint32_t output{};    // guest output buffer the game asked for
    uint32_t width{};
    uint32_t height{};
    uint32_t pitch{};     // bytes per row of both planes
    double timestamp{};
    std::vector<uint8_t> nv12;  // pitch*height luma, then pitch*height/2 chroma
    std::span<const uint8_t> luma() const {
        return {nv12.data(), static_cast<size_t>(pitch) * height};
    }
    std::span<const uint8_t> chroma() const {
        return {nv12.data() + static_cast<size_t>(pitch) * height,
                static_cast<size_t>(pitch) * (height / 2)};
    }
};

// A game queues decoded frames in its own ring of output buffers (Color
// Splash: 32 deep) and shows them later, so a frame must outlive its decode.
// It is dropped once the game reuses its output buffer, kGrace decodes later
// (a texture copied from the buffer may still be on screen), or at kCap.
class Store {
public:
    static constexpr size_t kCap = 64;
    static constexpr uint32_t kGrace = 4;
    // Takes the pixels; returns the serial written into the tags.
    uint32_t publish(uint32_t output, uint32_t width, uint32_t height,
                     uint32_t pitch, double timestamp,
                     std::vector<uint8_t> nv12) {
        auto frame = std::make_shared<Frame>();
        frame->output = output;
        frame->width = width;
        frame->height = height;
        frame->pitch = pitch;
        frame->timestamp = timestamp;
        frame->nv12 = std::move(nv12);
        std::lock_guard lock(mutex_);
        frame->serial = ++serial_;
        for (auto& entry : frames_) {
            if (entry.frame->output == output && entry.reused_at == 0) {
                entry.reused_at = frame->serial;
            }
        }
        std::erase_if(frames_, [&](const Entry& entry) {
            return entry.reused_at != 0 &&
                   frame->serial - entry.reused_at >= kGrace;
        });
        ++published_;
        frames_.push_back({frame, 0});
        while (frames_.size() > kCap) {
            frames_.pop_front();
        }
        active_.store(true, std::memory_order_release);
        return frame->serial;
    }
    std::shared_ptr<const Frame> find(uint32_t serial) const {
        std::lock_guard lock(mutex_);
        for (const auto& entry : frames_) {
            if (entry.frame->serial == serial) {
                return entry.frame;
            }
        }
        return nullptr;
    }
    // A decoder session (H264DECBegin .. Close). The fallback is armed per
    // session: kFallbackFrames published with no tagged texture ever seen by
    // the renderer means the title does not carry the tag to its textures.
    static constexpr uint32_t kFallbackFrames = 30;
    void begin_session() {
        std::lock_guard lock(mutex_);
        session_open_ = true;
        published_ = identified_ = 0;
        active_.store(!frames_.empty(), std::memory_order_release);
    }
    void end_session() {
        std::lock_guard lock(mutex_);
        session_open_ = false;
    }
    bool session_open() const {
        std::lock_guard lock(mutex_);
        return session_open_;
    }
    void note_identified(uint32_t /*serial*/) {
        std::lock_guard lock(mutex_);
        ++identified_;
    }
    bool fallback() const {
        std::lock_guard lock(mutex_);
        return published_ >= kFallbackFrames && identified_ == 0;
    }
    // Renderer: no tagged texture for a long while and no open session.
    void retire() {
        std::lock_guard lock(mutex_);
        frames_.clear();
        active_.store(false, std::memory_order_release);
    }
    // True once any frame was published; the renderer does no work before.
    bool active() const { return active_.load(std::memory_order_acquire); }
    size_t size() const {
        std::lock_guard lock(mutex_);
        return frames_.size();
    }

private:
    struct Entry {
        std::shared_ptr<const Frame> frame;
        uint32_t reused_at{};  // serial that reused the output buffer
    };
    mutable std::mutex mutex_;
    std::deque<Entry> frames_;
    uint32_t serial_{};
    std::atomic<bool> active_{};
    bool session_open_{};
    uint32_t published_{};
    uint32_t identified_{};
};

inline Store& store() {
    static Store instance;
    return instance;
}

// ---- plane expansion ---------------------------------------------------
// Host plane -> the RGBA8 bytes the renderer uploads for an R8 (1 channel,
// -> r,0,0,255) or RG8 (2 channels, -> r,g,0,255) guest texture.
// `pitch` is bytes per source row; `width`/`height` are texels.
inline void expand_plane(std::span<const uint8_t> src, uint32_t pitch,
                         uint32_t width, uint32_t height, uint32_t channels,
                         std::vector<uint8_t>& rgba) {
    rgba.assign(static_cast<size_t>(width) * height * 4, 0);
    for (uint32_t y = 0; y < height; ++y) {
        const size_t row = static_cast<size_t>(y) * pitch;
        uint8_t* out = rgba.data() + static_cast<size_t>(y) * width * 4;
        for (uint32_t x = 0; x < width; ++x, out += 4) {
            const size_t at = row + static_cast<size_t>(x) * channels;
            out[0] = at < src.size() ? src[at] : 0;
            out[1] = channels > 1 && at + 1 < src.size() ? src[at + 1] : 0;
            out[2] = 0;
            out[3] = 255;
        }
    }
}

// ---- per-frame classification -----------------------------------------
// Fed once per GX2 event in guest order. Pure bookkeeping, no I/O.
struct DrawInfo {
    uint32_t target_image{};                 // colour buffer 0 image address
    std::span<const uint32_t> sampled_images;  // untagged sampled images
    std::optional<uint32_t> movie_serial;    // a sampled texture is tagged
    bool opaque_fullscreen{};  // blend off, viewport covers the target, <= 6 verts
};
enum class Action { execute, skip };

class FrameClassifier {
public:
    // Frames that must look movie-only before draws are skipped.
    static constexpr uint32_t kStreak = 2;

    Action on_draw(const DrawInfo& draw) {
        if (draw.movie_serial.has_value()) {
            if (!draw.opaque_fullscreen) {
                spoiled_ = true;  // movie used as an ordinary texture
                return Action::execute;
            }
            carry(draw.target_image, *draw.movie_serial);
            movie_seen_ = true;
            if (direct_ && !spoiled_) {
                skipped_ = true;
                return Action::skip;
            }
            return Action::execute;
        }
        std::optional<uint32_t> source;
        bool self = false;
        for (const uint32_t image : draw.sampled_images) {
            if (const auto serial = carried(image)) {
                source = serial;
                self = self || image == draw.target_image;
            }
        }
        if (source.has_value()) {
            if (draw.opaque_fullscreen && !self) {
                carry(draw.target_image, *source);  // full-screen pass
                return direct_ && skipped_ && !spoiled_ ? Action::skip
                                                        : Action::execute;
            }
            spoiled_ = true;
            return Action::execute;
        }
        if (carried(draw.target_image).has_value()) {
            spoiled_ = true;  // something drawn over the movie
        }
        return Action::execute;
    }
    void on_clear(uint32_t image) {
        if (carried(image).has_value()) {
            spoiled_ = true;
        }
    }
    // Serial to present instead of the copy, when this frame's movie draw
    // was skipped; nullopt = do the normal scan copy.
    std::optional<uint32_t> on_scan_copy(uint32_t source_image) {
        const auto serial = carried(source_image);
        if (serial.has_value()) {
            scan_seen_ = true;
        }
        return skipped_ ? serial : std::nullopt;
    }
    void on_swap() {
        const bool movie_only = movie_seen_ && scan_seen_ && !spoiled_;
        streak_ = movie_only ? streak_ + 1 : 0;
        direct_ = streak_ >= kStreak;
        carried_.clear();
        movie_seen_ = scan_seen_ = spoiled_ = skipped_ = false;
    }
    bool direct() const { return direct_; }
    bool skipped() const { return skipped_; }

private:
    std::optional<uint32_t> carried(uint32_t image) const {
        for (const auto& [address, serial] : carried_) {
            if (address == image) {
                return serial;
            }
        }
        return std::nullopt;
    }
    void carry(uint32_t image, uint32_t serial) {
        for (auto& [address, value] : carried_) {
            if (address == image) {
                value = serial;
                return;
            }
        }
        carried_.emplace_back(image, serial);
    }
    std::vector<std::pair<uint32_t, uint32_t>> carried_;
    uint32_t streak_{};
    bool direct_{};
    bool movie_seen_{};
    bool scan_seen_{};
    bool spoiled_{};
    bool skipped_{};
};

}  // namespace nwii::runtime::native_movie
