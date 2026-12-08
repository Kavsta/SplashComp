#pragma once
// Scripted GamePad (test/automation aid, NWIIU_PAD_SCRIPT=file).
// Lines "<swap> <buttons> <frames>"; buttons = hex/decimal mask or names joined by '+':
// A B X Y L R ZL ZR PLUS START MINUS HOME UP DOWN LEFT RIGHT, plus left-stick deflection
// LSU LSD LSL LSR and right-stick RSU RSD RSL RSR (full deflection, +-1.0).
// Analog left stick: "<swap> LS:<x>:<y> <frames>" holds lStick at (x, y) in [-1,1]
// (overrides the digital LS* bits; last matching line wins).
// Held from swap <swap> for <frames> swaps. '#' starts a comment line.
// GamePad touch (wwhd3): "<swap> TOUCH:<x>:<y> <frames>" holds a touch at (x, y), fractions of
// the GamePad screen from its top-left corner (0..1); released after the last frame.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace nwii::runtime {

class PadScript {
public:
    static constexpr uint32_t kStickBits = 0xFFFF0000u;
    static constexpr uint32_t kLSU = 0x10000, kLSD = 0x20000, kLSL = 0x40000, kLSR = 0x80000;
    static constexpr uint32_t kRSU = 0x100000, kRSD = 0x200000, kRSL = 0x400000, kRSR = 0x800000;

    // Returns false for a comment/blank/malformed line.
    bool add_line(const char* line) {
        if (line == nullptr || line[0] == '#') return false;
        char names[128];
        unsigned s = 0, frames = 0;
        if (std::sscanf(line, "%u %127s %u", &s, names, &frames) != 3) return false;
        uint32_t mask = 0;
        if (std::strncmp(names, "LS:", 3) == 0) {
            float sx = 0.f, sy = 0.f;
            if (std::sscanf(names + 3, "%f:%f", &sx, &sy) != 2) return false;
            entries_.push_back({s, 0, frames, sx, sy, true});
            return true;
        }
        if (std::strncmp(names, "TOUCH:", 6) == 0) {
            float tx = 0.f, ty = 0.f;
            if (std::sscanf(names + 6, "%f:%f", &tx, &ty) != 2 || !(tx >= 0.f && tx <= 1.f) ||
                !(ty >= 0.f && ty <= 1.f)) {
                return false;
            }
            entries_.push_back({s, 0, frames, tx, ty, false, true});
            return true;
        }
        if (names[0] >= '0' && names[0] <= '9') {
            mask = static_cast<uint32_t>(std::strtoul(names, nullptr, 0));
        } else {
            static const std::pair<const char*, uint32_t> table[] = {
                {"A", 0x8000}, {"B", 0x4000}, {"X", 0x2000}, {"Y", 0x1000},
                {"L", 0x20}, {"R", 0x10}, {"ZL", 0x80}, {"ZR", 0x40},
                {"PLUS", 0x8}, {"START", 0x8}, {"MINUS", 0x4},
                {"HOME", 0x2}, {"UP", 0x200}, {"DOWN", 0x100},
                {"LEFT", 0x800}, {"RIGHT", 0x400},
                {"LSU", kLSU}, {"LSD", kLSD}, {"LSL", kLSL}, {"LSR", kLSR},
                {"RSU", kRSU}, {"RSD", kRSD}, {"RSL", kRSL}, {"RSR", kRSR}};
            const std::string rest = names;
            size_t at = 0;
            while (at <= rest.size()) {
                size_t plus = rest.find('+', at);
                if (plus == std::string::npos) plus = rest.size();
                const std::string tok = rest.substr(at, plus - at);
                for (const auto& e : table)
                    if (tok == e.first) mask |= e.second;
                at = plus + 1;
            }
        }
        entries_.push_back({s, mask, frames, 0.f, 0.f, false});
        return true;
    }
    void load_file(const char* path) {
        std::FILE* f = std::fopen(path, "r");
        if (f == nullptr) return;
        char line[256];
        while (std::fgets(line, sizeof line, f)) add_line(line);
        std::fclose(f);
    }
    // All mask bits (buttons + stick bits) held at `swap`.
    uint32_t mask(uint32_t swap) const {
        uint32_t held = 0;
        for (const auto& e : entries_)
            if (!e.stick && !e.touch && swap >= e.swap && swap < e.swap + e.frames) held |= e.buttons;
        return held;
    }
    // VPAD button word (stick bits stripped).
    uint32_t buttons(uint32_t swap) const { return mask(swap) & ~kStickBits; }
    // Stick axes in [-1,1] (opposite directions cancel).
    static void sticks(uint32_t mask, float& lx, float& ly, float& rx, float& ry) {
        lx = ((mask & kLSR) ? 1.f : 0.f) - ((mask & kLSL) ? 1.f : 0.f);
        ly = ((mask & kLSU) ? 1.f : 0.f) - ((mask & kLSD) ? 1.f : 0.f);
        rx = ((mask & kRSR) ? 1.f : 0.f) - ((mask & kRSL) ? 1.f : 0.f);
        ry = ((mask & kRSU) ? 1.f : 0.f) - ((mask & kRSD) ? 1.f : 0.f);
    }
    // Analog LS:x:y override active at `swap`; false when none.
    bool left_stick(uint32_t swap, float& lx, float& ly) const {
        bool any = false;
        for (const auto& e : entries_)
            if (e.stick && swap >= e.swap && swap < e.swap + e.frames) {
                lx = e.sx;
                ly = e.sy;
                any = true;
            }
        return any;
    }
    // Scripted GamePad touch active at `swap` (screen fractions); false when none.
    bool touch_point(uint32_t swap, float& x, float& y) const {
        bool any = false;
        for (const auto& e : entries_)
            if (e.touch && swap >= e.swap && swap < e.swap + e.frames) {
                x = e.sx;
                y = e.sy;
                any = true;
            }
        return any;
    }
    // Screen fraction -> raw VPAD touch panel value, the mapping the window's
    // mouse-on-GamePad path uses (x 0..4095 left to right, y 4095..1 top to bottom).
    static void touch_raw(float x, float y, uint16_t& raw_x, uint16_t& raw_y) {
        const auto clamp01 = [](float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); };
        raw_x = static_cast<uint16_t>(clamp01(x) * 4095.0f + 0.5f);
        raw_y = static_cast<uint16_t>((1.0f - clamp01(y)) * 4094.0f + 1.0f + 0.5f);
    }
    size_t size() const { return entries_.size(); }

private:
    struct Entry { uint32_t swap, buttons, frames; float sx, sy; bool stick; bool touch = false; };
    std::vector<Entry> entries_;
};

}  // namespace nwii::runtime
