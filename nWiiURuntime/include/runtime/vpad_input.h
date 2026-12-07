#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace nwii::runtime {

namespace vpad_button {
enum : uint32_t {
    home = 0x00002, minus = 0x00004, plus = 0x00008,
    r = 0x00010, l = 0x00020, zr = 0x00040, zl = 0x00080,
    down = 0x00100, up = 0x00200, right = 0x00400, left = 0x00800,
    y = 0x01000, x = 0x02000, b = 0x04000, a = 0x08000,
    stick_r = 0x20000, stick_l = 0x40000,
};
}

struct VpadInput {
    uint32_t buttons{};
    std::array<float, 4> sticks{};
    std::array<float, 3> acceleration{};
    std::array<float, 3> gyro{};
    struct Touch {
        uint16_t x{}, y{};
        bool down{};
    } touch;
};

inline void normalize_vpad_sticks(std::array<float, 4>& sticks, float dead_zone = 0.0f) {
    for (size_t i = 0; i < sticks.size(); i += 2) {
        auto& x = sticks[i];
        auto& y = sticks[i + 1];
        x = std::isfinite(x) ? std::clamp(x, -1.0f, 1.0f) : 0.0f;
        y = std::isfinite(y) ? std::clamp(y, -1.0f, 1.0f) : 0.0f;
        const float length = std::hypot(x, y);
        if (length <= dead_zone) {
            x = y = 0.0f;
        } else if (length > 1.0f || dead_zone != 0.0f) {
            const float scale = std::min(1.0f, (length - dead_zone) / (1.0f - dead_zone)) / length;
            x *= scale;
            y *= scale;
        }
    }
}

} // namespace nwii::runtime
