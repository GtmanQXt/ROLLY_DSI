#pragma once
// The cosine and sine of the angles sprites were last drawn at. A turned sprite needs them in
// draw_sprite, in blit and for its corners (three times two calls, about 4 us each on the DSi), and
// many draws share an angle or keep theirs from frame to frame.
#if REGML_DSI
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

namespace regml {

struct DsiTurn {
    double degrees = 0;
    double c = 1, s = 0;   // of degrees * pi / 180
    float fc = 1, fs = 0; // the same in floats, for the corners
    std::int32_t ic = 1 << 20, is = 0; // and in 12.20, for draw_sprite_dsi_turned
};

inline const DsiTurn &dsi_turn(double degrees) noexcept {
    static std::array<DsiTurn, 128> turns;
    const auto bits = std::bit_cast<std::uint64_t>(degrees);
    auto mix = static_cast<std::uint32_t>(bits >> 32) ^ static_cast<std::uint32_t>(bits);
    mix *= 0x9E3779B1u;
    DsiTurn &turn = turns[mix >> 25];
    if (std::bit_cast<std::uint64_t>(turn.degrees) != bits) {
        const double radians = degrees * 3.141592653589793 / 180.0;
        const float rad = static_cast<float>(degrees) * static_cast<float>(3.14159265358979323846 / 180.0);
        const double c = std::cos(radians), s = std::sin(radians);
        turn = {degrees, c, s, std::cos(rad), std::sin(rad), static_cast<std::int32_t>(std::lround(c * (1 << 20))),
                static_cast<std::int32_t>(std::lround(s * (1 << 20)))};
    }
    return turn;
}

} // namespace regml
#endif
