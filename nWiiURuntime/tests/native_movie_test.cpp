#include "runtime/native_movie.h"
#include "test_support.h"

#include <cstdint>
#include <vector>

namespace {
using namespace nwii::runtime::native_movie;

constexpr uint32_t kScene = 0xF4000800u;  // synthetic addresses
constexpr uint32_t kFinal = 0xF5000000u;
constexpr uint32_t kOther = 0xF6000000u;

void test_tag_round_trip() {
    for (const uint32_t plane : {0u, 1u}) {
        const auto bytes = encode_tag(plane, 0x01020304u);
        const auto tag = decode_tag(bytes);
        test::require(tag.has_value() && tag->plane == plane &&
                          tag->serial == 0x01020304u,
                      "tag round trip");
    }
    std::vector<uint8_t> plain(8, 0x10);
    test::require(!decode_tag(plain).has_value(), "video bytes are no tag");
    auto broken = encode_tag(0, 5);
    broken[3] = 0xA2;
    test::require(!decode_tag(broken).has_value(), "bad plane byte rejected");
    test::require(!decode_tag(std::span<const uint8_t>{plain}.first(4)),
                  "short span rejected");
}

void test_store_lifetime_follows_the_output_ring() {
    Store frames;
    test::require(!frames.active(), "store starts inactive");
    const auto publish = [&](uint32_t output, uint8_t fill) {
        std::vector<uint8_t> nv12(16 * 8 * 3 / 2, fill);
        return frames.publish(output, 16, 8, 16, fill * 33.0, std::move(nv12));
    };
    // A ring of 6 guest output buffers, used round robin.
    constexpr uint32_t kRing = 6;
    std::vector<uint32_t> serials;
    for (uint32_t i = 0; i < kRing; ++i) {
        serials.push_back(publish(0x13000000u + i * 0x1000u,
                                  static_cast<uint8_t>(i)));
    }
    test::require(frames.active() && frames.size() == kRing,
                  "every queued frame is kept while its buffer is live");
    const auto frame = frames.find(serials[2]);
    test::require(frame != nullptr && frame->output == 0x13002000u &&
                      frame->luma().size() == 16 * 8 &&
                      frame->chroma().size() == 16 * 4 &&
                      frame->chroma()[0] == 2,
                  "frame found by serial with both planes");
    // Buffer 0 is reused: its old frame survives kGrace more decodes.
    publish(0x13000000u, 100);
    test::require(frames.find(serials[0]) != nullptr,
                  "frame survives the reuse of its buffer for a moment");
    for (uint32_t i = 1; i <= Store::kGrace; ++i) {
        publish(0x13000000u + i * 0x1000u, static_cast<uint8_t>(100 + i));
    }
    test::require(frames.find(serials[0]) == nullptr,
                  "frame dropped after the grace period");
    test::require(frames.find(serials[1]) != nullptr,
                  "a later reuse is still inside its grace period");
    test::require(frames.find(serials[kRing - 1]) != nullptr,
                  "frames whose buffer was not reused stay");
    for (uint32_t i = 0; i < Store::kCap * 2; ++i) {
        publish(0x20000000u + i * 0x1000u, 1);  // never reused
    }
    test::require(frames.size() == Store::kCap, "hard cap bounds the store");
}

// One movie frame as the game issues it: quad into the scene buffer, a
// full-screen pass into the final buffer, scan copy, swap.
struct Result {
    Action quad, pass;
    std::optional<uint32_t> present;
};
Result movie_frame(FrameClassifier& c, uint32_t serial) {
    Result r;
    r.quad = c.on_draw({kScene, {}, serial, true});
    const uint32_t sampled[]{kScene};
    r.pass = c.on_draw({kFinal, sampled, std::nullopt, true});
    r.present = c.on_scan_copy(kFinal);
    c.on_swap();
    return r;
}

void test_direct_after_streak() {
    FrameClassifier c;
    for (uint32_t i = 1; i <= FrameClassifier::kStreak; ++i) {
        const auto r = movie_frame(c, i);
        test::require(r.quad == Action::execute && r.pass == Action::execute &&
                          !r.present.has_value(),
                      "observation frames run the game path");
    }
    test::require(c.direct(), "movie-only streak arms direct mode");
    const auto r = movie_frame(c, 9);
    test::require(r.quad == Action::skip && r.pass == Action::skip &&
                      r.present == 9u,
                  "direct frame skips both draws and presents the serial");
}

void test_overlay_falls_back_without_a_glitch() {
    FrameClassifier c;
    for (uint32_t i = 1; i <= FrameClassifier::kStreak; ++i) {
        movie_frame(c, i);
    }
    // Overlay appears: quad already skipped, overlay drawn over the scene.
    test::require(c.on_draw({kScene, {}, 3u, true}) == Action::skip,
                  "quad skipped before the overlay is known");
    test::require(c.on_draw({kScene, {}, std::nullopt, false}) ==
                      Action::execute,
                  "overlay draw executes");
    const uint32_t sampled[]{kScene};
    test::require(c.on_draw({kFinal, sampled, std::nullopt, true}) ==
                      Action::execute,
                  "pass executes once the frame is spoiled");
    test::require(c.on_scan_copy(kFinal) == 3u,
                  "the spoiled frame still presents the movie frame");
    c.on_swap();
    test::require(!c.direct(), "direct mode drops after an overlay frame");
    // Next overlay frame: everything executes, normal scan copy.
    test::require(c.on_draw({kScene, {}, 4u, true}) == Action::execute,
                  "quad executes in game-path mode");
    test::require(c.on_draw({kScene, {}, std::nullopt, false}) ==
                      Action::execute, "overlay executes");
    test::require(!c.on_scan_copy(kScene).has_value(),
                  "game-path frame uses the normal scan copy");
    c.on_swap();
    test::require(!c.direct(), "overlay frames never arm direct mode");
}

void test_frames_without_movie_are_untouched() {
    FrameClassifier c;
    for (uint32_t i = 1; i <= FrameClassifier::kStreak; ++i) {
        movie_frame(c, i);
    }
    // Movie ended: same full-screen pass, but no movie quad this frame.
    const uint32_t sampled[]{kScene};
    test::require(c.on_draw({kScene, {}, std::nullopt, false}) ==
                      Action::execute, "scene draw executes");
    test::require(c.on_draw({kFinal, sampled, std::nullopt, true}) ==
                      Action::execute, "pass executes without a movie quad");
    test::require(!c.on_scan_copy(kFinal).has_value(), "normal scan copy");
    c.on_swap();
    test::require(!c.direct(), "direct mode ends with the movie");
}

void test_unrelated_targets_do_not_spoil() {
    FrameClassifier c;
    for (uint32_t i = 1; i <= FrameClassifier::kStreak + 1; ++i) {
        const uint32_t font[]{0x30000000u};
        test::require(c.on_draw({kOther, font, std::nullopt, false}) ==
                          Action::execute,
                      "second-screen draw executes");
        movie_frame(c, i);
    }
    test::require(c.direct(), "draws to unrelated targets keep direct mode");
}

void test_movie_as_small_texture_never_direct() {
    FrameClassifier c;
    for (uint32_t i = 1; i <= 4; ++i) {
        test::require(c.on_draw({kScene, {}, i, false}) == Action::execute,
                      "non full-screen movie draw executes");
        test::require(!c.on_scan_copy(kScene).has_value(), "normal copy");
        c.on_swap();
    }
    test::require(!c.direct(), "in-scene movie stays on the game path");
}

void test_clear_and_self_sampling_spoil() {
    FrameClassifier c;
    test::require(c.on_draw({kScene, {}, 1u, true}) == Action::execute, "quad");
    c.on_clear(kScene);
    test::require(!c.on_scan_copy(kScene).has_value(), "copy");
    c.on_swap();
    const uint32_t self[]{kScene};
    c.on_draw({kScene, {}, 2u, true});
    c.on_draw({kScene, self, std::nullopt, true});
    c.on_scan_copy(kScene);
    c.on_swap();
    c.on_draw({kScene, {}, 3u, true});
    c.on_scan_copy(kScene);
    c.on_swap();
    test::require(!c.direct(), "clear and feedback frames break the streak");
}
void test_session_fallback_and_retire() {
    Store frames;
    const auto publish = [&](uint32_t i) {
        frames.publish(0x13000000u + (i % 8) * 0x1000u, 16, 8, 16, 0.0,
                       std::vector<uint8_t>(16 * 8 * 3 / 2, 1));
    };
    frames.begin_session();
    for (uint32_t i = 0; i < Store::kFallbackFrames - 1; ++i) publish(i);
    test::require(!frames.fallback(), "no fallback before 30 frames");
    publish(99);
    test::require(frames.fallback(), "fallback after 30 unidentified frames");
    frames.begin_session();
    test::require(!frames.fallback(), "a new session re-arms");
    frames.note_identified(1);
    for (uint32_t i = 0; i < 40; ++i) publish(i);
    test::require(!frames.fallback(), "one identified frame prevents fallback");
    test::require(frames.session_open(), "session open");
    frames.end_session();
    test::require(!frames.session_open(), "session closed");
    test::require(frames.active() && frames.size() > 0, "frames kept");
    frames.retire();
    test::require(!frames.active() && frames.size() == 0, "retire empties");
    publish(1);
    test::require(frames.active(), "publish re-activates");
}

void test_expand_plane() {
    std::vector<uint8_t> rgba;
    const uint8_t r8[]{1, 2, 3, 99, 4, 5, 6, 99};  // 3x2, pitch 4
    expand_plane(r8, 4, 3, 2, 1, rgba);
    test::require(rgba.size() == 24 && rgba[0] == 1 && rgba[1] == 0 &&
                      rgba[2] == 0 && rgba[3] == 255 && rgba[8] == 3 &&
                      rgba[12] == 4 && rgba[20] == 6,
                  "R8 -> r,0,0,255 honouring pitch");
    const uint8_t rg[]{10, 11, 12, 13, 14, 15, 0, 0, 20, 21, 22, 23, 24, 25, 0, 0};
    expand_plane(rg, 8, 3, 2, 2, rgba);
    test::require(rgba[0] == 10 && rgba[1] == 11 && rgba[2] == 0 &&
                      rgba[3] == 255 && rgba[8] == 14 && rgba[9] == 15 &&
                      rgba[12] == 20 && rgba[13] == 21,
                  "RG8 -> r,g,0,255");
    expand_plane(std::span<const uint8_t>{r8}.first(2), 4, 3, 1, 1, rgba);
    test::require(rgba.size() == 12 && rgba[0] == 1 && rgba[4] == 2 &&
                      rgba[8] == 0 && rgba[11] == 255,
                  "short source is zero padded");
    expand_plane(r8, 4, 1, 1, 1, rgba);
    test::require(rgba.size() == 4 && rgba[0] == 1, "odd 1x1");
}

void test_level_override() {
    set_enabled_for_test(2);
    test::require(enabled() && direct_enabled(), "level 2");
    set_enabled_for_test(1);
    test::require(enabled() && !direct_enabled(), "level 1");
    set_enabled_for_test(0);
    test::require(!enabled(), "level 0");
}
void test_nv12_to_rgba() {
    Frame frame;
    frame.width = 4;
    frame.height = 2;
    frame.pitch = 4;
    frame.nv12.assign(4 * 2 + 4 * 1, 0);
    std::fill(frame.nv12.begin(), frame.nv12.begin() + 8, 100);  // Y
    for (int i = 8; i < 12; i += 2) { frame.nv12[i] = 128; frame.nv12[i + 1] = 128; }
    std::vector<uint8_t> rgba;
    nv12_to_rgba(frame, params_for("bt601_full", 1.0f), rgba);
    test::require(rgba.size() == 32 && rgba[0] == 100 && rgba[1] == 100 &&
                      rgba[2] == 100 && rgba[3] == 255,
                  "neutral chroma gives grey = Y (full range matrix)");
    nv12_to_rgba(frame, params_for("bt709", 1.0f), rgba);
    test::require(rgba[0] == 98 && rgba[1] == 98,  // (100-16)*1.164
                  "limited range expands luma");
    // Red-ish chroma: Cr = 228 -> R = Y + 1.402*100 clamps to 240, G drops.
    frame.nv12[9] = 228;
    nv12_to_rgba(frame, params_for("bt601_full", 1.0f), rgba);
    test::require(rgba[0] == 240 && rgba[1] == 29 && rgba[2] == 100,
                  "chroma drives the colour channels");
    nv12_to_rgba(frame, params_for("bt601_full", 2.2f), rgba);
    test::require(rgba[2] == 33 && rgba[0] < 240,
                  "gamma 2.2 darkens mid tones: 100 -> 33");
    // Large frame goes through the threaded path with the same result.
    Frame big;
    big.width = 64; big.height = 300; big.pitch = 64;
    big.nv12.assign(64 * 300 * 3 / 2, 128);
    nv12_to_rgba(big, params_for("bt601_full", 1.0f), rgba);
    bool all = rgba.size() == 64u * 300 * 4;
    for (size_t i = 0; all && i < rgba.size(); i += 4) all = rgba[i] == 128 && rgba[i + 3] == 255;
    test::require(all, "threaded conversion covers every row");
}
}  // namespace

int main() {
    test_nv12_to_rgba();
    test_session_fallback_and_retire();
    test_expand_plane();
    test_level_override();
    test_tag_round_trip();
    test_store_lifetime_follows_the_output_ring();
    test_direct_after_streak();
    test_overlay_falls_back_without_a_glitch();
    test_frames_without_movie_are_untouched();
    test_unrelated_targets_do_not_spoil();
    test_movie_as_small_texture_never_direct();
    test_clear_and_self_sampling_spoil();
}
