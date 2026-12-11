#pragma once
#include <array>
#include <cstdint>
#include <filesystem>

namespace regml {

inline constexpr std::array<char, 8> dsi_texpack_magic{'R', 'D', 'S', 'I', '1', '\0', '\0', '\0'};
inline constexpr std::array<char, 8> dsi_texpack_v2_magic{'R', 'D', 'S', 'I', '2', '\0', '\0', '\0'};
inline constexpr std::size_t dsi_texpack_header_bytes = 12;
inline constexpr std::size_t dsi_texpack_v2_header_bytes = 16;
inline constexpr std::size_t dsi_texpack_entry_bytes = 28;
inline constexpr std::size_t dsi_texpack_rect_bytes = 20;

// Where a texture region of the original page lands on the page scaled from orig to scaled
// texels: its start rounded down, its size rounded to the nearest texel. pack-dsi shrinks each
// region on its own to that size, so tiles 20 pixels apart in a tileset land exactly 16 texels
// apart at 80% and no texel mixes two tiles (or two sprites side by side on the page).
inline void dsi_scaled_span(std::uint32_t start, std::uint32_t length, std::uint32_t orig, std::uint32_t scaled,
                            int &out_start, int &out_length) noexcept {
    if (orig == 0) {
        out_start = static_cast<int>(start);
        out_length = static_cast<int>(length);
        return;
    }
    auto first = static_cast<std::uint64_t>(start) * scaled / orig;
    auto size = (static_cast<std::uint64_t>(length) * scaled + orig / 2) / orig;
    if (length > 0 && size == 0)
        size = 1;
    if (first > scaled)
        first = scaled;
    if (size > scaled - first)
        size = scaled - first;
    out_start = static_cast<int>(first);
    out_length = static_cast<int>(size);
}

struct DsiTexpackEntry {
    std::uint32_t orig_w = 0;
    std::uint32_t orig_h = 0;
    std::uint32_t scaled_w = 0;
    std::uint32_t scaled_h = 0;
    std::uint64_t data_offset = 0;
    std::uint32_t data_bytes = 0;
};

struct DsiTexpackRect {
    std::uint32_t page = 0;
    std::uint16_t rx = 0;
    std::uint16_t ry = 0;
    std::uint16_t rw = 0;
    std::uint16_t rh = 0;
    std::uint64_t data_offset = 0;
};

struct DsiPackSummary {
    std::uint32_t page_count = 0;
    std::uint64_t orig_rgba_bytes = 0;
    std::uint64_t packed_rgb5a1_bytes = 0;
    std::filesystem::path output_path;
};

DsiPackSummary pack_dsi(const std::filesystem::path &package_path,
                        const std::filesystem::path &out_dir,
                        double scale = 0.5,
                        std::uint32_t max_dim = 1024);

// Writes regml-dsi.sndpack: every sound of the game (SOND chunk, audio groups, and the .ogg/.wav
// files next to data.win) as mono IMA-ADPCM of at most max_rate Hz. Lives in pack_dsi_audio.cpp.
void pack_dsi_audio(const std::filesystem::path &package_path,
                    const std::filesystem::path &out_dir,
                    std::uint32_t max_rate = 22050);

// Writes regml-dsi.fontpack: every font glyph at its original size as 4-bit coverage (see
// dsi_fontpack.hpp), for the DSi's lower-screen dialogue. Returns the number of glyphs.
std::uint32_t pack_dsi_fonts(const std::filesystem::path &package_path, const std::filesystem::path &out_dir);

} // namespace regml
