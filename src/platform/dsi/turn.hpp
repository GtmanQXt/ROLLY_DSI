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

// The sine of a turn given in 2^32ths, times 2^30.
inline std::int32_t dsi_sine30(std::uint32_t phase) noexcept {
    static const auto table = [] {
        std::array<std::int32_t, 1025> out{};
        for (int k = 0; k <= 1024; ++k)
            out[static_cast<std::size_t>(k)] =
                static_cast<std::int32_t>(std::lround(std::sin(k * (6.283185307179586 / 1024)) * 1073741824.0));
        return out;
    }();
    const std::uint32_t at = phase >> 22, part = (phase >> 6) & 0xffffu;
    const std::int32_t a = table[at], b = table[at + 1];
    return a + static_cast<std::int32_t>((static_cast<std::int64_t>(b - a) * part) >> 16);
}

inline const DsiTurn &dsi_turn(double degrees) noexcept {
    static std::array<DsiTurn, 128> turns;
    const auto bits = std::bit_cast<std::uint64_t>(degrees);
    auto mix = static_cast<std::uint32_t>(bits >> 32) ^ static_cast<std::uint32_t>(bits);
    mix *= 0x9E3779B1u;
    DsiTurn &turn = turns[mix >> 25];
    if (std::bit_cast<std::uint64_t>(turn.degrees) != bits) {
        std::int32_t c30 = 0, s30 = 0;
        if (std::fabs(degrees) < 1e6) { // a table good to 5e-6: a hundredth of a pixel on the biggest sprites
            const auto phase = static_cast<std::uint32_t>(static_cast<std::int64_t>(degrees * (4294967296.0 / 360.0)));
            s30 = dsi_sine30(phase);
            c30 = dsi_sine30(phase + 0x40000000u);
        } else {
            const double radians = degrees * 3.141592653589793 / 180.0;
            c30 = static_cast<std::int32_t>(std::lround(std::cos(radians) * 1073741824.0));
            s30 = static_cast<std::int32_t>(std::lround(std::sin(radians) * 1073741824.0));
        }
        const double c = c30 * (1.0 / 1073741824.0), sine = s30 * (1.0 / 1073741824.0);
        turn = {degrees, c, sine, static_cast<float>(c), static_cast<float>(sine), (c30 + 512) >> 10, (s30 + 512) >> 10};
    }
    return turn;
}

} // namespace regml
#endif
