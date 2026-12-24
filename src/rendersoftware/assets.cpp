#include "assets.hpp"
#include "../dsi_names.hpp"
#include "../gmrt_project.hpp"
#include "../pack_dsi.hpp"
#include "bit_cast.hpp"
#include "platform/wii/gpu.hpp"
#if REGML_DSI
#include "platform/dsi/gpu.hpp"
#include "platform/dsi/sd_read.hpp"
#include "platform/dsi/turn.hpp"
#include "platform/dsi/subtext.hpp"
#include <fcntl.h>
#include <list>
#include <unistd.h>
#include <unordered_map>
#endif
#if REGML_GLMODERN
#include "glmodern/gl_gpu.hpp"
#elif REGML_GX2
#include "gx2/gx2_gpu.hpp"
#endif
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <png.h>
#if REGML_WII
#include <malloc.h>
extern "C" std::uint32_t SYS_GetArena2Size(void);
#endif
#if REGML_HAS_BZIP2
#include <bzlib.h>
#endif
namespace regml {
#if REGML_DSI && REGML_BLOCKSDS
std::uint32_t dsi_free_heap_recent(std::uint32_t frames);
void dsi_heap_taken(std::size_t bytes) noexcept;
extern std::uint32_t g_dsi_frame_epoch; // memguard.cpp: one step per game frame
#endif
namespace {
#if REGML_DSI
// Shrinks the glyph at (x0, y0) size gw x gh of an RGB5A1 image (src_w x src_h) to cw x ch
// texels at dst (rows dst_stride apart). Each texel looks at 4x4 points of its footprint: at
// least 4 opaque ones make it opaque, in their average colour dimmed by how much of it they
// cover, so strokes thinner than a pixel stay visible. Every glyph starts on a whole texel, so
// each copy of a letter looks the same.
void dsi_shrink_glyph(const std::uint16_t *src, int src_w, int src_h, float x0, float y0, float gw, float gh,
                      std::uint16_t *dst, int dst_stride, int cw, int ch) noexcept {
    // The source columns depend only on dx: work them out once per glyph instead of once per
    // texel (float multiply, divide and floor are library calls on the ARM9).
    static std::array<std::int32_t, 256 * 4> columns;
    const bool hoisted = cw <= 256;
    if (hoisted)
        for (int dx = 0; dx < cw; ++dx)
            for (int i = 0; i < 4; ++i)
                columns[static_cast<std::size_t>(dx * 4 + i)] =
                    static_cast<int>(std::floor(x0 + (static_cast<float>(dx) + (i * 2 + 1) / 8.0f) * gw / cw));
    for (int dy = 0; dy < ch; ++dy) {
        int sy[4];
        for (int j = 0; j < 4; ++j)
            sy[j] = static_cast<int>(std::floor(y0 + (static_cast<float>(dy) + (j * 2 + 1) / 8.0f) * gh / ch));
        std::uint16_t *row = dst + static_cast<std::size_t>(dy) * static_cast<std::size_t>(dst_stride);
        for (int dx = 0; dx < cw; ++dx) {
            unsigned r = 0, g = 0, b = 0, n = 0;
            for (int i = 0; i < 4; ++i) {
                const int sx =
                    hoisted ? columns[static_cast<std::size_t>(dx * 4 + i)]
                            : static_cast<int>(std::floor(x0 + (static_cast<float>(dx) + (i * 2 + 1) / 8.0f) * gw / cw));
                if (sx < 0 || sx >= src_w)
                    continue;
                for (int j = 0; j < 4; ++j) {
                    if (sy[j] < 0 || sy[j] >= src_h)
                        continue;
                    const std::uint16_t c = src[static_cast<std::size_t>(sy[j]) * static_cast<std::size_t>(src_w) +
                                                static_cast<std::size_t>(sx)];
                    if (c & 0x8000u) {
                        ++n;
                        r += c & 31u;
                        g += (c >> 5) & 31u;
                        b += (c >> 10) & 31u;
                    }
                }
            }
            if (n < 4) {
                row[dx] = 0;
                continue;
            }
            const unsigned level = std::min(16u, n * 8u / 5u);
            const auto dim = [&](unsigned sum) { return (sum * level / n + 8u) / 16u; };
            row[dx] = static_cast<std::uint16_t>(0x8000u | dim(r) | (dim(g) << 5) | (dim(b) << 10));
        }
    }
}

// RAM copy of recently read texpack regions. VRAM only holds ~350 KB of textures, so scenes
// that draw more than that keep re-uploading; this keeps those re-uploads off the SD card.
constexpr std::size_t kDsiTexpackRamCacheBytes = 2U * 1024U * 1024U;
constexpr std::size_t kDsiTexpackRamCacheMaxEntryBytes = 256U * 1024U;
#if REGML_BLOCKSDS
constexpr std::size_t kDsiHeapReserveBytes = 2560U * 1024U;
#endif
struct DsiRamRegion {
    int w = 0;
    int h = 0;
    std::vector<std::uint16_t> texels;
    std::list<std::uint64_t>::iterator lru;
};
std::unordered_map<std::uint64_t, DsiRamRegion> s_dsi_ram_regions;
#if REGML_BLOCKSDS
// The sprites the lower screen's battle window draws (in software), until the window goes.
// When RAM runs short the memory guard empties it (GameAssets::release_memory).
constexpr std::size_t kDsiBattleTexelBytes = 384U * 1024U;
// Regions bigger than this are kept point-sampled (see dsi_battle_texels).
constexpr std::size_t kDsiBattleTexelLarge = 192U * 1024U;
// Texels of the sprites drawn on the lower screen during attacks. When full, the ones used
// longest ago go (a full clear made Asriel's attacks reread their sprites from the SD each step).
struct DsiBattleTexels {
    std::vector<std::uint16_t> texels;
    std::uint32_t last_use = 0;
    int w = 0, h = 0; // texels kept (fewer than the region's for a huge one)
    DsiBattlePacked packed; // the same in the lower screen's colours, once drawn a few times
};
std::unordered_map<std::uint64_t, DsiBattleTexels> s_dsi_battle_texels;
std::size_t s_dsi_battle_texel_bytes = 0;
std::uint32_t s_dsi_battle_texel_clock = 0;
std::uint32_t s_dsi_battle_texel_drops = 0; // bumped when one of them goes away
DsiBattleTexels *s_dsi_battle_last = nullptr; // what dsi_battle_texels gave last
#endif
std::list<std::uint64_t> s_dsi_ram_lru;
std::size_t s_dsi_ram_bytes = 0;
void dsi_texpack_ram_cache_clear() noexcept {
    s_dsi_ram_regions.clear();
    s_dsi_ram_lru.clear();
    s_dsi_ram_bytes = 0;
}
bool dsi_texpack_ram_cache_get(std::uint64_t key, int w, int h, std::vector<std::uint16_t> &out) {
    const auto it = s_dsi_ram_regions.find(key);
    if (it == s_dsi_ram_regions.end() || it->second.w != w || it->second.h != h)
        return false;
    s_dsi_ram_lru.splice(s_dsi_ram_lru.begin(), s_dsi_ram_lru, it->second.lru);
    out.assign(it->second.texels.begin(), it->second.texels.end());
    return true;
}
void dsi_texpack_ram_cache_evict_oldest() noexcept {
    const auto victim = s_dsi_ram_regions.find(s_dsi_ram_lru.back());
    if (victim != s_dsi_ram_regions.end()) {
        s_dsi_ram_bytes -= victim->second.texels.size() * sizeof(std::uint16_t);
        s_dsi_ram_regions.erase(victim);
    }
    s_dsi_ram_lru.pop_back();
}
void dsi_texpack_ram_cache_put(std::uint64_t key, int w, int h, const std::vector<std::uint16_t> &texels) noexcept {
    const std::size_t bytes = texels.size() * sizeof(std::uint16_t);
    if (bytes == 0 || bytes > kDsiTexpackRamCacheMaxEntryBytes || s_dsi_ram_regions.count(key) != 0)
        return;
    try {
        while (!s_dsi_ram_lru.empty() && s_dsi_ram_bytes + bytes > kDsiTexpackRamCacheBytes)
            dsi_texpack_ram_cache_evict_oldest();
#if REGML_BLOCKSDS
        // The cache only uses heap the game does not need. Undertale's battles left ~500 KB
        // free with a full cache, so a 128 KB font read failed and its text drew as garbage;
        // below the reserve the oldest regions give way, and the new one is not kept.
        // mallinfo() walks the whole heap (milliseconds when it is fragmented), so it is
        // asked at most every 16 regions unless the last answer, less what the cache took
        // since, comes within 256 KB of the reserve and there is something to evict.
        static std::size_t known_free = 0, taken_since = 0;
        static unsigned puts_since = 16;
        std::size_t free_bytes = known_free > taken_since ? known_free - taken_since : 0;
        const bool stale = ++puts_since >= 16;
        // Nothing left to evict and no room at the last look: keep nothing, ask later.
        if (!stale && s_dsi_ram_lru.empty() && free_bytes < kDsiHeapReserveBytes + bytes)
            return;
        // At most one walk a frame: with free RAM just above the reserve every put used to ask
        // (10% of a battle frame); between walks the estimate is the last answer less the puts
        // since, plus what was evicted since.
        static std::uint32_t asked_epoch = ~0u;
        if ((stale || free_bytes < kDsiHeapReserveBytes + bytes + 256u * 1024u) &&
            asked_epoch != g_dsi_frame_epoch) {
            asked_epoch = g_dsi_frame_epoch;
            free_bytes = known_free = dsi_free_heap_recent(20);
            taken_since = 0;
            puts_since = 0;
        }
        taken_since += bytes;
        dsi_heap_taken(bytes);
        while (free_bytes < kDsiHeapReserveBytes + bytes) {
            if (s_dsi_ram_lru.empty())
                return;
            const auto victim = s_dsi_ram_regions.find(s_dsi_ram_lru.back());
            if (victim != s_dsi_ram_regions.end()) {
                const std::size_t freed = victim->second.texels.size() * sizeof(std::uint16_t);
                free_bytes += freed;
                taken_since = taken_since > freed ? taken_since - freed : 0;
            }
            dsi_texpack_ram_cache_evict_oldest();
        }
#endif
        s_dsi_ram_lru.push_front(key);
        auto &entry = s_dsi_ram_regions[key];
        entry.w = w;
        entry.h = h;
        entry.texels = texels;
        entry.lru = s_dsi_ram_lru.begin();
        s_dsi_ram_bytes += bytes;
    } catch (const std::bad_alloc &) {
        dsi_texpack_ram_cache_clear();
    }
}
#endif
#if REGML_WII
std::size_t wii_available_memory_bytes() noexcept {
    const auto heap = mallinfo();
    const std::size_t heap_free = heap.fordblks > 0 ? static_cast<std::size_t>(heap.fordblks) : 0;
    const std::size_t mem2_free = static_cast<std::size_t>(SYS_GetArena2Size());
    return heap_free + mem2_free;
}
std::uint32_t read_be32(const std::uint8_t *bytes) noexcept {
    return (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) | static_cast<std::uint32_t>(bytes[3]);
}
#endif
std::uint32_t next_asset_cache_generation = 0;
struct DecodedQoi {
    int width = 0, height = 0;
    std::vector<std::uint32_t> pixels;
};
std::uint16_t read_le16(const std::uint8_t *bytes) {
    return static_cast<std::uint16_t>(bytes[0] | (static_cast<unsigned>(bytes[1]) << 8));
}
std::uint32_t read_le32(const std::uint8_t *bytes) {
    return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
           (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
}
std::uint64_t read_le64(const std::uint8_t *bytes) {
    std::uint64_t value = 0;
    for (int i = 0; i < 8; ++i)
        value |= static_cast<std::uint64_t>(bytes[i]) << (i * 8);
    return value;
}
DecodedQoi decode_qoi(std::span<const std::uint8_t> bytes, bool compressed, std::size_t offset) {
    std::vector<std::uint8_t> decoded;
    if (compressed) {
        if (bytes.size() < 12 || std::memcmp(bytes.data(), "2zoq", 4) != 0)
            throw Error(ErrorKind::malformed, "invalid BZ2-QOI texture header", offset);
#if REGML_HAS_BZIP2
        // GameMaker 2022.5+ stores the decompressed size after width/height; older
        // runtimes start the bzip2 stream ("BZh") right after the 8-byte header.
        const bool sized_header = std::memcmp(bytes.data() + 8, "BZh", 3) != 0;
        const std::size_t header_size = sized_header ? 12 : 8;
        std::size_t payload_size = 0;
        if (sized_header) {
            payload_size = static_cast<std::size_t>(read_le32(bytes.data() + 8));
        } else {
            // Worst case QOI: 14-byte header, 5 bytes per pixel, 8-byte end marker.
            const std::size_t width = static_cast<std::size_t>(bytes[4]) | (static_cast<std::size_t>(bytes[5]) << 8);
            const std::size_t height = static_cast<std::size_t>(bytes[6]) | (static_cast<std::size_t>(bytes[7]) << 8);
            payload_size = 14 + width * height * 5 + 8;
        }
        if (payload_size > 64ULL * 1024 * 1024 || payload_size > std::numeric_limits<unsigned int>::max() ||
            bytes.size() - header_size > std::numeric_limits<unsigned int>::max())
            throw Error(ErrorKind::unsupported, "BZ2-QOI texture exceeds decode limit", offset);
        decoded.resize(payload_size);
        unsigned int decoded_size = static_cast<unsigned int>(decoded.size());
        const auto status = BZ2_bzBuffToBuffDecompress(
            reinterpret_cast<char *>(decoded.data()), &decoded_size,
            reinterpret_cast<char *>(const_cast<std::uint8_t *>(bytes.data() + header_size)),
            static_cast<unsigned int>(bytes.size() - header_size), 0, 0);
        if (status != BZ_OK || (sized_header && decoded_size != decoded.size()))
            throw Error(ErrorKind::malformed, "BZ2-QOI texture decompression failed", offset);
        decoded.resize(decoded_size);
        bytes = decoded;
#else
        throw Error(ErrorKind::unsupported, "BZ2-QOI textures require BZip2 support", offset);
#endif
    }
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "fioq", 4) != 0)
        throw Error(ErrorKind::malformed, "invalid QOI texture header", offset);
    DecodedQoi result;
    result.width = read_le16(bytes.data() + 4);
    result.height = read_le16(bytes.data() + 6);
    const auto encoded_size = static_cast<std::size_t>(read_le32(bytes.data() + 8));
    if (!result.width || !result.height || result.width > 8192 || result.height > 8192 ||
        encoded_size > bytes.size() - 12)
        throw Error(ErrorKind::malformed, "invalid QOI texture dimensions or data size", offset);
    const auto pixel_count = static_cast<std::size_t>(result.width) * result.height;
    if (pixel_count > 4ULL * 1024 * 1024)
        throw Error(ErrorKind::unsupported, "QOI texture exceeds decode limit", offset);
    const auto encoded = bytes.subspan(12, encoded_size);
    std::array<std::array<std::uint8_t, 4>, 64> index{};
    std::array<std::uint8_t, 4> pixel{0, 0, 0, 255};
    std::size_t position = 0, output = 0;
    result.pixels.resize(pixel_count);
    auto require = [&](std::size_t count) {
        if (position > encoded.size() || count > encoded.size() - position)
            throw Error(ErrorKind::malformed, "truncated FIOQ pixel stream", offset + 12 + position);
    };
    auto hash_pixel = [&] {
        return static_cast<std::size_t>((pixel[0] ^ pixel[1] ^ pixel[2] ^ pixel[3]) & 0x3f);
    };
    auto emit = [&] {
        result.pixels[output++] = (static_cast<std::uint32_t>(pixel[3]) << 24) |
                                  (static_cast<std::uint32_t>(pixel[0]) << 16) |
                                  (static_cast<std::uint32_t>(pixel[1]) << 8) | pixel[2];
    };
    auto signed_bits = [](unsigned value, unsigned bits) {
        const unsigned sign = 1U << (bits - 1);
        return (value & sign) ? static_cast<int>(value) - static_cast<int>(1U << bits)
                              : static_cast<int>(value);
    };
    auto update_diff = [&](int dr, int dg, int db, int da = 0) {
        pixel[0] = static_cast<std::uint8_t>(static_cast<int>(pixel[0]) + dr);
        pixel[1] = static_cast<std::uint8_t>(static_cast<int>(pixel[1]) + dg);
        pixel[2] = static_cast<std::uint8_t>(static_cast<int>(pixel[2]) + db);
        pixel[3] = static_cast<std::uint8_t>(static_cast<int>(pixel[3]) + da);
        index[hash_pixel()] = pixel;
        emit();
    };
    while (output < pixel_count) {
        require(1);
        const auto op = encoded[position++];
        if ((op & 0xc0) == 0x00) {
            pixel = index[op & 0x3f];
            emit();
            continue;
        }
        if ((op & 0xc0) == 0x40) {
            std::size_t run = 0;
            if ((op & 0xe0) == 0x60) {
                require(1);
                run = (static_cast<std::size_t>(op & 0x1f) << 8) + encoded[position++] + 33;
            } else {
                run = static_cast<std::size_t>(op & 0x1f) + 1;
            }
            if (run > pixel_count - output)
                throw Error(ErrorKind::malformed, "FIOQ run exceeds image dimensions",
                            offset + 12 + position);
            while (run--)
                emit();
            continue;
        }
        if ((op & 0xc0) == 0x80) {
            update_diff(signed_bits((op >> 4) & 3, 2), signed_bits((op >> 2) & 3, 2), signed_bits(op & 3, 2));
            continue;
        }
        if ((op & 0xf0) == 0xc0 || (op & 0xf0) == 0xd0) {
            require(1);
            const auto second = encoded[position++];
            const int dr = (op & 0xf0) == 0xd0 ? static_cast<int>(op & 0x0f) - 16 : op & 0x0f;
            update_diff(dr, signed_bits(second >> 4, 4), signed_bits(second & 0x0f, 4));
            continue;
        }
        if ((op & 0xf0) == 0xe0) {
            require(2);
            const std::uint32_t packed = (static_cast<std::uint32_t>(op & 0x0f) << 16) |
                                         (static_cast<std::uint32_t>(encoded[position]) << 8) |
                                         encoded[position + 1];
            position += 2;
            update_diff(signed_bits((packed >> 15) & 0x1f, 5), signed_bits((packed >> 10) & 0x1f, 5),
                        signed_bits((packed >> 5) & 0x1f, 5), signed_bits(packed & 0x1f, 5));
            continue;
        }
        if ((op & 0xf0) == 0xf0) {
            for (int channel = 0; channel < 4; ++channel)
                if (op & (0x08 >> channel)) {
                    require(1);
                    pixel[static_cast<std::size_t>(channel)] = encoded[position++];
                }
            index[hash_pixel()] = pixel;
            emit();
            continue;
        }
        throw Error(ErrorKind::malformed, "unknown FIOQ operation", offset + 11 + position);
    }
    return result;
}
#if REGML_LOW_MEMORY
std::vector<std::uint32_t>
read_png_region(const Package &package, std::size_t offset, int x, int y, int w, int h) {
    struct Input {
        const Package *package;
        std::size_t position, end;
    } input{&package, offset, package.find_chunk("TXTR")->data_offset + package.find_chunk("TXTR")->size};
    auto *png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png)
        throw Error(ErrorKind::io, "PNG reader allocation failed");
    auto *info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        throw Error(ErrorKind::io, "PNG metadata allocation failed");
    }
    struct Guard {
        png_structp &png;
        png_infop &info;
        ~Guard() { png_destroy_read_struct(&png, &info, nullptr); }
    } guard{png, info};
    std::vector<std::uint32_t> pixels;
    std::vector<unsigned char> row;
    if (setjmp(png_jmpbuf(png)))
        throw Error(ErrorKind::malformed, "streamed texture PNG decode failed", offset);
    png_set_read_fn(png, &input, [](png_structp decoder, png_bytep output, png_size_t length) {
        auto &source = *static_cast<Input *>(png_get_io_ptr(decoder));
        bool failed = source.position > source.end || length > source.end - source.position;
        if (!failed) {
            try {
                source.package->read_into(source.position, {output, length});
                source.position += length;
            } catch (...) {
                failed = true;
            }
        }
        if (failed)
            png_error(decoder, "texture read exceeds package or failed");
    });
    png_read_info(png, info);
    const auto width = png_get_image_width(png, info), height = png_get_image_height(png, info);
    const int color = png_get_color_type(png, info), bits = png_get_bit_depth(png, info);
    if (!width || !height || width > 8192 || height > 8192 || x < 0 || y < 0 || w < 0 || h < 0 ||
        static_cast<std::size_t>(x) + w > width || static_cast<std::size_t>(y) + h > height)
        throw Error(ErrorKind::malformed, "texture region outside page", offset);
    if (bits == 16)
        png_set_strip_16(png);
    if (color == PNG_COLOR_TYPE_PALETTE)
        png_set_palette_to_rgb(png);
    if (color == PNG_COLOR_TYPE_GRAY && bits < 8)
        png_set_expand_gray_1_2_4_to_8(png);
    const bool transparent = png_get_valid(png, info, PNG_INFO_tRNS);
    if (transparent)
        png_set_tRNS_to_alpha(png);
    if (color == PNG_COLOR_TYPE_GRAY || color == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);
    if (!(color & PNG_COLOR_MASK_ALPHA) && !transparent)
        png_set_add_alpha(png, 255, PNG_FILLER_AFTER);
    if constexpr (std::endian::native == std::endian::little)
        png_set_bgr(png);
    else
        png_set_swap_alpha(png);
    const int passes = png_set_interlace_handling(png);
    png_read_update_info(png, info);
    row.resize(png_get_rowbytes(png, info));
    pixels.resize(static_cast<std::size_t>(w) * h);
    // unpack the atlas a row at a time and keep only the sprite we need
    for (int pass = 0; pass < passes; ++pass)
        for (png_uint_32 iy = 0; iy < height; ++iy) {
            const bool selected = iy >= static_cast<unsigned>(y) && iy - y < static_cast<unsigned>(h);
            auto *destination = selected ? pixels.data() + static_cast<std::size_t>(iy - y) * w : nullptr;
            if (passes > 1) {
                std::fill(row.begin(), row.end(), 0);
                if (selected)
                    std::copy_n(reinterpret_cast<const unsigned char *>(destination),
                                static_cast<std::size_t>(w) * 4,
                                row.data() + static_cast<std::size_t>(x) * 4);
            }
            png_read_row(png, row.data(), nullptr);
            if (selected)
                std::copy_n(row.data() + static_cast<std::size_t>(x) * 4, static_cast<std::size_t>(w) * 4,
                            reinterpret_cast<unsigned char *>(destination));
        }
    png_read_end(png, info);
    return pixels;
}
#endif
std::size_t frame_index(double frame, std::size_t count) {
    if (frame >= 0 && frame < static_cast<double>(count))
        return static_cast<std::size_t>(frame);
    double wrapped = std::fmod(std::floor(frame), static_cast<double>(count));
    if (wrapped < 0)
        wrapped += static_cast<double>(count);
    return static_cast<std::size_t>(wrapped);
}
} // namespace
GameAssets::GameAssets(const Package &package, const std::filesystem::path &directory)
    : package_(package), cache_generation_(++next_asset_cache_generation) {
    std::unordered_map<std::string, std::vector<std::uint8_t>> chunk_data;
    auto data_for = [&](const Chunk &c) -> const std::vector<std::uint8_t> & {
        const auto key = std::string(c.tag.data(), c.tag.size());
        auto [it, inserted] = chunk_data.try_emplace(key);
        if (inserted) {
            auto size = c.size;
            if (c.name() == "TXTR") {
                const auto prefix = package.read_bytes(c.data_offset, 4);
                const auto count = BinaryView(prefix, c.data_offset).u32(0);
                if (count > (c.size - 4) / 4)
                    throw Error(ErrorKind::malformed, "texture table range", c.data_offset);
                const auto table = package.read_bytes(c.data_offset, 4 + static_cast<std::size_t>(count) * 4);
                const BinaryView view(table, c.data_offset);
                const bool bytecode17 =
                    package.general_info() && package.general_info()->bytecode_version == 17;
                size = table.size();
                for (std::size_t i = 0; i < count; ++i) {
                    const auto at = view.u32(4 + i * 4);
                    const auto record_size = bytecode17 ? std::size_t{28} : std::size_t{8};
                    if (at < c.data_offset || at - c.data_offset > c.size ||
                        c.size - (at - c.data_offset) < record_size)
                        throw Error(ErrorKind::malformed, "texture record range", at);
                    size = std::max<std::size_t>(size,
                                                 static_cast<std::size_t>(at - c.data_offset) + record_size);
                }
            }
            it->second = package.read_bytes(c.data_offset, size);
        }
        return it->second;
    };
    auto view_for = [&](const Chunk &c) { return BinaryView(data_for(c), c.data_offset); };
    auto list = [&](std::size_t at, const Chunk &c) {
        if (at < c.data_offset || at > c.data_offset + c.size || c.data_offset + c.size - at < 4)
            throw Error(ErrorKind::malformed, "asset list outside chunk", at);
        const auto data = view_for(c);
        const auto local = at - c.data_offset;
        const auto count = static_cast<std::size_t>(data.u32(local));
        if (count > 1'000'000 || count > (c.data_offset + c.size - at - 4) / 4)
            throw Error(ErrorKind::malformed, "asset list count", at);
        std::vector<std::size_t> out;
        for (std::size_t i = 0; i < count; ++i) {
            const auto p = data.u32(local + 4 + i * 4);
            if (p && (p < c.data_offset || p >= c.data_offset + c.size))
                throw Error(ErrorKind::malformed, "asset record outside chunk", p);
            out.push_back(p);
        }
        return out;
    };
    auto rec = [&](std::size_t at, const Chunk &c, std::size_t bytes) {
        if (at < c.data_offset || at > c.data_offset + c.size || bytes > c.data_offset + c.size - at)
            throw Error(ErrorKind::malformed, "asset record range", at);
        return view_for(c).slice(at - c.data_offset, bytes);
    };
    const auto *tx = package.find_chunk("TXTR");
    const auto *tp = package.find_chunk("TPAG");
    const auto *sp = package.find_chunk("SPRT");
    const auto *fo = package.find_chunk("FONT");
    if (!tx || !tp || !sp || !fo)
        throw Error(ErrorKind::unsupported, "graphics resources missing");
    const bool bytecode17 = package.general_info() && package.general_info()->bytecode_version == 17;
    auto sprite_frames = [&](std::size_t p) {
        const auto marker = rec(p, *sp, 60).u32(56);
        if (marker != 0xffffffffU)
            return std::pair{p + 56, static_cast<std::size_t>(marker)};
        const auto header = rec(p, *sp, 68);
        const auto version = header.u32(60);
        const auto type = header.u32(64);
        if (!bytecode17 || type != 0 || version == 0)
            throw Error(ErrorKind::unsupported, "special sprite type is unsupported", p + 56);
        const auto list_at = p + 76 + (version >= 2 ? 4 : 0) + (version >= 3 ? 4 : 0);
        const auto count = rec(list_at, *sp, 4).u32(0);
        return std::pair{list_at, static_cast<std::size_t>(count)};
    };
    const auto texture_records = list(tx->data_offset, *tx);
    pages_.reserve(texture_records.size() + max_dynamic_sprites_);
    for (auto p : texture_records) {
        if (!bytecode17) {
            const auto r = rec(p, *tx, 8);
            const auto image = r.u32(4);
            if (image < tx->data_offset || image >= tx->data_offset + tx->size)
                throw Error(ErrorKind::malformed, "PNG outside TXTR", p + 4);
            pages_.push_back({0, 0, image});
            continue;
        }
        const auto r = rec(p, *tx, 28);
        std::size_t image = 0;
        std::size_t image_field = 0;
        TextureFormat format = TextureFormat::png;
        for (const std::size_t field : {24U, 12U, 8U, 4U}) {
            const auto pointer = r.u32(field);
            if (pointer < tx->data_offset || pointer > tx->data_offset + tx->size ||
                tx->data_offset + tx->size - pointer < 4)
                continue;
            const auto signature = package.read_bytes(pointer, 4);
            if (signature[0] == 0x89 && signature[1] == 'P' && signature[2] == 'N' && signature[3] == 'G')
                format = TextureFormat::png;
            else if (signature[0] == '2' && signature[1] == 'z' && signature[2] == 'o' && signature[3] == 'q')
                format = TextureFormat::bzip2_qoi;
            else if (signature[0] == 'f' && signature[1] == 'i' && signature[2] == 'o' && signature[3] == 'q')
                format = TextureFormat::qoi;
            else
                continue;
            image = pointer;
            image_field = field;
            break;
        }
        if (!image)
            throw Error(ErrorKind::unsupported, "external or unknown v17 texture format", p);
        const auto block_size = image_field == 24 || image_field == 12 ? r.u32(8) : 0;
        pages_.push_back({0, 0, image, block_size, format});
    }
    {
        std::filesystem::path texpack_path;
        std::error_code ec;
        if (!directory.empty()) {
            const auto candidate = dsi_pack_file(directory, "texpack");
            if (std::filesystem::exists(candidate, ec) && !ec)
                texpack_path = candidate;
        }
#if REGML_DSI
        if (texpack_path.empty()) {
            for (const char *fallback : {"rolly-dsi.texpack", "sd:/rolly-dsi.texpack", "regml-dsi.texpack",
                                         "nitro:/regml-dsi.texpack", "sd:/regml-dsi.texpack"}) {
                const std::filesystem::path candidate(fallback);
                if (std::filesystem::exists(candidate, ec) && !ec) {
                    texpack_path = candidate;
                    break;
                }
            }
        }
#endif
        // Without the pack the game decodes PNGs, which a DSi hardly can: a failed read here is tried again.
        for (int attempt = 0; attempt < 3 && dsi_texpack_path_.empty() && !texpack_path.empty(); ++attempt) {
            std::ifstream texpack(texpack_path, std::ios::binary | std::ios::ate);
            if (texpack) {
                const auto end_pos = texpack.tellg();
                const auto file_size = end_pos > 0 ? static_cast<std::uint64_t>(end_pos) : 0ULL;
                texpack.seekg(0, std::ios::beg);
                std::uint8_t header[16]{};
                if (file_size >= 12 && texpack.read(reinterpret_cast<char *>(header), 12)) {
                    const bool is_v1 = std::memcmp(header, "RDSI1\0\0\0", 8) == 0;
                    const bool is_v2 = std::memcmp(header, "RDSI2\0\0\0", 8) == 0;
                    if (is_v2 && file_size >= 16 && texpack.read(reinterpret_cast<char *>(header + 12), 4)) {
                        const auto page_count = read_le32(header + 8);
                        const auto rect_count = read_le32(header + 12);
                        const std::uint64_t page_table_bytes = static_cast<std::uint64_t>(page_count) * 28ULL;
                        const std::uint64_t rect_table_bytes = static_cast<std::uint64_t>(rect_count) * 20ULL;
                        if (page_count <= 65536 && rect_count <= 262144 &&
                            16ULL + page_table_bytes + rect_table_bytes <= file_size) {
                            std::vector<std::uint8_t> page_table(static_cast<std::size_t>(page_table_bytes));
                            std::vector<std::uint8_t> rect_table(static_cast<std::size_t>(rect_table_bytes));
                            if ((page_table_bytes == 0 ||
                                 texpack.read(reinterpret_cast<char *>(page_table.data()),
                                              static_cast<std::streamsize>(page_table_bytes))) &&
                                (rect_table_bytes == 0 ||
                                 texpack.read(reinterpret_cast<char *>(rect_table.data()),
                                              static_cast<std::streamsize>(rect_table_bytes)))) {
                                dsi_texpack_path_ = std::move(texpack_path);
                                dsi_texpack_pages_.resize(page_count);
                                for (std::uint32_t i = 0; i < page_count; ++i) {
                                    const std::uint8_t *e = page_table.data() + static_cast<std::size_t>(i) * 28U;
                                    DsiTexpackPage entry;
                                    entry.orig_w = read_le32(e + 0);
                                    entry.orig_h = read_le32(e + 4);
                                    entry.scaled_w = read_le32(e + 8);
                                    entry.scaled_h = read_le32(e + 12);
                                    if (entry.orig_w > 0 && entry.orig_h > 0 && entry.scaled_w > 0 &&
                                        entry.scaled_h > 0 && entry.scaled_w <= 8192 &&
                                        entry.scaled_h <= 8192) {
                                        entry.valid = true;
                                        if (i < pages_.size()) {
                                            pages_[i].width = static_cast<int>(entry.scaled_w);
                                            pages_[i].height = static_cast<int>(entry.scaled_h);
                                        }
                                    }
                                    dsi_texpack_pages_[i] = entry;
                                }
                                dsi_texpack_rects_.resize(rect_count);
                                for (std::uint32_t i = 0; i < rect_count; ++i) {
                                    const std::uint8_t *e = rect_table.data() + static_cast<std::size_t>(i) * 20U;
                                    DsiTexpackRect rect;
                                    rect.page = read_le32(e + 0);
                                    rect.rx = read_le16(e + 4);
                                    rect.ry = read_le16(e + 6);
                                    rect.rw = read_le16(e + 8);
                                    rect.rh = read_le16(e + 10);
                                    rect.data_offset = read_le64(e + 12);
                                    dsi_texpack_rects_[i] = rect;
                                }
                            }
                        }
                    } else if (is_v1) {
                        const auto page_count = read_le32(header + 8);
                        const std::uint64_t table_bytes = static_cast<std::uint64_t>(page_count) * 28ULL;
                        if (page_count <= 65536 && 12ULL + table_bytes <= file_size) {
                            std::vector<std::uint8_t> table(static_cast<std::size_t>(table_bytes));
                            if (table_bytes == 0 ||
                                texpack.read(reinterpret_cast<char *>(table.data()), static_cast<std::streamsize>(table_bytes))) {
                                dsi_texpack_path_ = std::move(texpack_path);
                                dsi_texpack_pages_.resize(page_count);
                                for (std::uint32_t i = 0; i < page_count; ++i) {
                                    const std::uint8_t *e = table.data() + static_cast<std::size_t>(i) * 28U;
                                    DsiTexpackPage entry;
                                    entry.orig_w = read_le32(e + 0);
                                    entry.orig_h = read_le32(e + 4);
                                    entry.scaled_w = read_le32(e + 8);
                                    entry.scaled_h = read_le32(e + 12);
                                    entry.data_offset = read_le64(e + 16);
                                    entry.data_bytes = read_le32(e + 24);
                                    const std::uint64_t expected_bytes =
                                        static_cast<std::uint64_t>(entry.scaled_w) *
                                        static_cast<std::uint64_t>(entry.scaled_h) * sizeof(std::uint16_t);
                                    if (entry.orig_w > 0 && entry.orig_h > 0 && entry.scaled_w > 0 &&
                                        entry.scaled_h > 0 && entry.scaled_w <= 8192 && entry.scaled_h <= 8192 &&
                                        entry.data_bytes == expected_bytes &&
                                        entry.data_offset >= 12ULL + table_bytes &&
                                        entry.data_offset <= file_size &&
                                        entry.data_bytes <= file_size - entry.data_offset) {
                                        entry.valid = true;
                                        if (i < pages_.size()) {
                                            pages_[i].width = static_cast<int>(entry.scaled_w);
                                            pages_[i].height = static_cast<int>(entry.scaled_h);
                                        }
                                    }
                                    dsi_texpack_pages_[i] = entry;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    const auto texture_pages = list(tp->data_offset, *tp);
    regions_.reserve(texture_pages.size() + max_dynamic_sprites_);
    for (auto p : texture_pages) {
        const auto r = rec(p, *tp, 22);
        Region region{r.u16(0),  r.u16(2),  r.u16(4),  r.u16(6), r.u16(8),
                      r.u16(10), r.u16(12), r.u16(14), r.i16(20)};
        if (region.page < 0 || static_cast<std::size_t>(region.page) >= pages_.size())
            throw Error(ErrorKind::malformed, "invalid texture page ID", p + 20);
        if (static_cast<std::size_t>(region.page) < dsi_texpack_pages_.size()) {
            const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(region.page)];
            if (tp_page.valid && (tp_page.scaled_w != tp_page.orig_w || tp_page.scaled_h != tp_page.orig_h)) {
                // As pack-dsi placed it (a texpack from before v29 holds a texel more at most,
                // which the lookup by containment still finds).
                int rx = 0, ry = 0, rw = 0, rh = 0;
                dsi_scaled_span(region.x, region.w, tp_page.orig_w, tp_page.scaled_w, rx, rw);
                dsi_scaled_span(region.y, region.h, tp_page.orig_h, tp_page.scaled_h, ry, rh);
                region.x = rx;
                region.y = ry;
                region.w = rw;
                region.h = rh;
            }
        }
        regions_.push_back({static_cast<std::uint32_t>(p), region});
    }
    std::sort(regions_.begin(), regions_.end(),
              [](const RegionEntry &left, const RegionEntry &right) { return left.pointer < right.pointer; });
    for (std::size_t i = 1; i < regions_.size(); ++i)
        if (regions_[i - 1].pointer == regions_[i].pointer)
            throw Error(ErrorKind::malformed, "duplicate texture page pointer", regions_[i].pointer);
    const auto sprite_records = list(sp->data_offset, *sp);
    std::size_t total_sprite_frames = 0;
    for (const auto p : sprite_records) {
        const auto [list_at, count] = sprite_frames(p);
        (void)list_at;
        if (count > 10000 || count > std::numeric_limits<std::size_t>::max() - total_sprite_frames)
            throw Error(ErrorKind::unsupported, "sprite frame count exceeds limit", p + 56);
        total_sprite_frames += count;
    }
    sprite_frame_regions_.reserve(total_sprite_frames + max_dynamic_sprites_);
    std::vector<std::pair<std::size_t, std::size_t>> sprite_frame_ranges;
    sprite_frame_ranges.reserve(sprite_records.size());
    sprites_.reserve(sprite_records.size() + max_dynamic_sprites_);
    for (auto p : sprite_records) {
        const auto [list_at, count] = sprite_frames(p);
        const auto r = rec(p, *sp, 60);
        Sprite sprite;
        sprite.name = package.string_pointer(r.u32(0));
        sprite.width = r.i32(4);
        sprite.height = r.i32(8);
        sprite.ox = r.i32(48);
        sprite.oy = r.i32(52);
        sprite.left = r.i32(12);
        sprite.right = r.i32(16);
        sprite.bottom = r.i32(20);
        sprite.top = r.i32(24);
        sprite.bbox_mode = r.i32(40);
        sprite.auto_left = sprite.left;
        sprite.auto_right = sprite.right;
        sprite.auto_top = sprite.top;
        sprite.auto_bottom = sprite.bottom;
        if (count > 10000)
            throw Error(ErrorKind::unsupported, "sprite frame count exceeds limit", p + 56);
        const auto frames_at = list_at + 4;
        const auto frames = rec(frames_at, *sp, count * 4);
        for (std::size_t i = 0; i < count; ++i) {
            const auto region = frames.u32(i * 4);
            const auto index = region ? find_region_index(region) : std::numeric_limits<std::uint32_t>::max();
            if (region && index == std::numeric_limits<std::uint32_t>::max())
                throw Error(ErrorKind::malformed, "sprite TPAG reference invalid", frames_at + i * 4);
            sprite_frame_regions_.push_back(index);
        }
        sprite_frame_ranges.emplace_back(sprite_frame_regions_.size() - count, count);
        sprite.precise = r.u32(44) != 0;
        const auto mask_at = frames_at + count * 4;
        const auto mask_count = rec(mask_at, *sp, 4).u32(0);
        if (sprite.width < 0 || sprite.height < 0 || mask_count > 10000)
            throw Error(ErrorKind::malformed, "invalid sprite collision mask dimensions", mask_at);
        const auto mask_size =
            ((static_cast<std::size_t>(sprite.width) + 7) / 8) * static_cast<std::size_t>(sprite.height);
        if (mask_size > 64ULL * 1024 * 1024 || (mask_size && mask_count > sp->size / mask_size))
            throw Error(ErrorKind::malformed, "sprite collision mask size exceeds chunk", mask_at);
        const auto masks = rec(mask_at + 4, *sp, mask_size * mask_count).bytes();
        sprite.mask_count = mask_count;
#if REGML_LAZY_MASKS
        lazy_masks_ = true;
        sprite.mask_offset = mask_at + 4;
        (void)masks;
#else
        sprite.mask_offset = mask_data_.size();
        mask_data_.insert(mask_data_.end(), masks.begin(), masks.end());
#endif
        sprites_.push_back(std::move(sprite));
    }
    for (std::size_t i = 0; i < sprites_.size(); ++i) {
        const auto [offset, count] = sprite_frame_ranges[i];
        sprites_[i].frames = std::span<const std::uint32_t>(sprite_frame_regions_).subspan(offset, count);
    }
    if (const auto *bg = package.find_chunk("BGND"))
        for (auto p : list(bg->data_offset, *bg)) {
            const auto r = rec(p, *bg, 20);
            const auto ptr = r.u32(16);
            if (ptr && !find_region(ptr))
                throw Error(ErrorKind::malformed, "background TPAG reference invalid", p + 16);
            backgrounds_.push_back(ptr);
            Tileset tileset;
            if (package.general_info() && package.general_info()->reported_version[0] >= 2 &&
                p <= bg->data_offset + bg->size && bg->data_offset + bg->size - p >= 64) {
                const auto metadata = rec(p, *bg, 64);
                tileset.width = static_cast<int>(metadata.u32(24));
                tileset.height = static_cast<int>(metadata.u32(28));
                tileset.border_x = static_cast<int>(metadata.u32(32));
                tileset.border_y = static_cast<int>(metadata.u32(36));
                tileset.columns = static_cast<int>(metadata.u32(40));
                tileset.frames_per_tile = static_cast<int>(metadata.u32(44));
                tileset.count = static_cast<int>(metadata.u32(48));
                tileset.frame_length_us = metadata.u64(56);
                if (tileset.width <= 0 || tileset.height <= 0 || tileset.width > 8192 ||
                    tileset.height > 8192 || tileset.border_x < 0 || tileset.border_x > 256 ||
                    tileset.border_y < 0 || tileset.border_y > 256 || tileset.columns <= 0 ||
                    tileset.columns > 8192 || tileset.frames_per_tile < 1 || tileset.frames_per_tile > 1024 ||
                    tileset.count < 0 || tileset.count > 1'000'000 ||
                    static_cast<std::uint64_t>(tileset.count) * tileset.frames_per_tile > 4'000'000 ||
                    static_cast<std::uint64_t>(tileset.count) * tileset.frames_per_tile * 4 >
                        bg->data_offset + bg->size - p - 64)
                    tileset = {};
                else {
                    const auto ids = rec(p, *bg,
                                         64 + static_cast<std::size_t>(tileset.count) *
                                                  static_cast<std::size_t>(tileset.frames_per_tile) * 4);
                    tileset.tile_ids.reserve(static_cast<std::size_t>(tileset.count) *
                                             tileset.frames_per_tile);
                    for (std::size_t i = 0;
                         i < static_cast<std::size_t>(tileset.count) * tileset.frames_per_tile; ++i)
                        tileset.tile_ids.push_back(ids.u32(64 + i * 4));
                }
            }
            tilesets_.push_back(tileset);
        }
    auto font_glyphs = [&](std::size_t p) {
        std::size_t best_offset = bytecode17 ? 44 : 40;
        std::size_t best_count = 0;
        const auto try_offset = [&](std::size_t offset) {
            const auto at = p + offset;
            if (at < fo->data_offset || at > fo->data_offset + fo->size ||
                fo->data_offset + fo->size - at < 4)
                return;
            const auto count = static_cast<std::size_t>(rec(at, *fo, 4).u32(0));
            if (count > 65536 || count > (fo->data_offset + fo->size - at - 4) / 4)
                return;
            const auto pointers = rec(at + 4, *fo, count * 4);
            for (std::size_t i = 0; i < count; ++i) {
                const auto glyph = pointers.u32(i * 4);
                if (!glyph || glyph < fo->data_offset || glyph > fo->data_offset + fo->size ||
                    fo->data_offset + fo->size - glyph < 16)
                    return;
            }
            if (count > best_count) {
                best_count = count;
                best_offset = offset;
            }
        };
        if (bytecode17) {
            for (const std::size_t offset : {44U, 48U, 52U, 56U})
                try_offset(offset);
        } else
            try_offset(40);
        return list(p + best_offset, *fo);
    };
    for (auto p : list(fo->data_offset, *fo)) {
        const auto r = rec(p, *fo, 44);
        Font font;
        font.name = package.string_pointer(r.u32(0));
        const auto encoded_size = r.u32(8);
        const auto em_size = (encoded_size & 0x80000000U) != 0 ? -regml::bit_cast<float>(encoded_size)
                                                               : static_cast<float>(encoded_size);
        if (!std::isfinite(em_size) || em_size < 0 || em_size > 8192)
            throw Error(ErrorKind::malformed, "invalid font size", p + 8);
        font.size = static_cast<int>(em_size);
        font.region = r.u32(28);
        if (!find_region(font.region))
            throw Error(ErrorKind::malformed, "font TPAG reference invalid", p + 28);
        {
            const auto atlas_tp = rec(font.region, *tp, 4);
            font.orig_atlas_x = atlas_tp.u16(0);
            font.orig_atlas_y = atlas_tp.u16(2);
            font.has_orig_atlas = true;
        }
        for (auto q : font_glyphs(p)) {
            const auto g = rec(q, *fo, 16);
            const auto character = g.u16(0);
            if (character < font.glyphs.size()) {
                font.glyphs[character] = {g.u16(2), g.u16(4), g.u16(6), g.u16(8), g.i16(10), g.i16(12)};
                font.has_glyph[character] = true;
            }
        }
        fonts_.push_back(std::move(font));
    }
    background_regions_.reserve(backgrounds_.size());
    for (const auto pointer : backgrounds_)
        background_regions_.push_back(pointer ? find_region(pointer) : nullptr);
    for (auto &font : fonts_)
        font.atlas = find_region(font.region);
}
int GameAssets::add_sprite_font(int sprite_id,
                                std::string_view string_map,
                                bool proportional,
                                int separation) {
    if (!sprite_exists(sprite_id))
        throw Error(ErrorKind::vm, "font_add_sprite_ext received an invalid sprite");
    if (fonts_.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw Error(ErrorKind::vm, "font limit reached");
    const auto &source = sprite(sprite_id);
    Font font;
    font.size = std::max(source.height, 1);
    font.page_per_glyph = true;
    std::size_t frame_index = 0;
    std::size_t str_pos = 0;
    while (str_pos < string_map.size() && frame_index < source.frames.size()) {
        std::uint32_t codepoint = 0;
        const auto b0 = static_cast<unsigned char>(string_map[str_pos]);
        std::size_t char_len = 1;
        if (b0 < 0x80) {
            codepoint = b0;
            char_len = 1;
        } else if ((b0 & 0xe0) == 0xc0 && str_pos + 1 < string_map.size()) {
            codepoint = ((b0 & 0x1f) << 6) | (static_cast<unsigned char>(string_map[str_pos + 1]) & 0x3f);
            char_len = 2;
        } else if ((b0 & 0xf0) == 0xe0 && str_pos + 2 < string_map.size()) {
            codepoint = ((b0 & 0x0f) << 12) |
                        ((static_cast<unsigned char>(string_map[str_pos + 1]) & 0x3f) << 6) |
                        (static_cast<unsigned char>(string_map[str_pos + 2]) & 0x3f);
            char_len = 3;
        } else if ((b0 & 0xf8) == 0xf0 && str_pos + 3 < string_map.size()) {
            codepoint = ((b0 & 0x07) << 18) |
                        ((static_cast<unsigned char>(string_map[str_pos + 1]) & 0x3f) << 12) |
                        ((static_cast<unsigned char>(string_map[str_pos + 2]) & 0x3f) << 6) |
                        (static_cast<unsigned char>(string_map[str_pos + 3]) & 0x3f);
            char_len = 4;
        } else {
            codepoint = b0;
            char_len = 1;
        }
        str_pos += char_len;

        const auto region_index = source.frames[frame_index++];
        if (region_index >= regions_.size())
            continue;
        const auto &region = regions_[region_index].region;
        if (region.x < 0 || region.y < 0 || region.w < 0 || region.h < 0 || region.x > 65535 ||
            region.y > 65535 || region.w > 65535 || region.h > 65535 || region.page < 0 ||
            region.page > 65535)
            throw Error(ErrorKind::unsupported, "sprite font glyph exceeds supported bounds");
        const int advance = (proportional ? region.w : source.width) + separation;
        if (advance < std::numeric_limits<std::int16_t>::min() ||
            advance > std::numeric_limits<std::int16_t>::max())
            throw Error(ErrorKind::unsupported, "sprite font advance exceeds supported bounds");
        if (codepoint < 256) {
            const auto character = static_cast<unsigned char>(codepoint);
            font.glyphs[character] = {
                static_cast<std::uint16_t>(region.x),   static_cast<std::uint16_t>(region.y),
                static_cast<std::uint16_t>(region.w),   static_cast<std::uint16_t>(region.h),
                static_cast<std::int16_t>(advance),     0,
                static_cast<std::uint16_t>(region.page)};
            font.has_glyph[character] = true;
        } else if (codepoint == 0x2026) {
            // Windows-1252 ellipsis mapping (0x85)
            font.glyphs[0x85] = {
                static_cast<std::uint16_t>(region.x),   static_cast<std::uint16_t>(region.y),
                static_cast<std::uint16_t>(region.w),   static_cast<std::uint16_t>(region.h),
                static_cast<std::int16_t>(advance),     0,
                static_cast<std::uint16_t>(region.page)};
            font.has_glyph[0x85] = true;
        }
    }
    auto atlas = std::make_unique<Region>();
    font.atlas = atlas.get();
    dynamic_font_atlases_.push_back(std::move(atlas));
    fonts_.push_back(std::move(font));
    return static_cast<int>(fonts_.size() - 1);
}
std::uint32_t GameAssets::find_region_index(std::size_t pointer) const noexcept {
    if (pointer > std::numeric_limits<std::uint32_t>::max())
        return std::numeric_limits<std::uint32_t>::max();
    const auto key = static_cast<std::uint32_t>(pointer);
    const auto found =
        std::lower_bound(regions_.begin(), regions_.end(), key,
                         [](const RegionEntry &entry, std::uint32_t value) { return entry.pointer < value; });
    if (found == regions_.end() || found->pointer != key ||
        static_cast<std::size_t>(found - regions_.begin()) >= std::numeric_limits<std::uint32_t>::max())
        return std::numeric_limits<std::uint32_t>::max();
    return static_cast<std::uint32_t>(found - regions_.begin());
}
const GameAssets::Region *GameAssets::find_region(std::size_t pointer) const noexcept {
    const auto index = find_region_index(pointer);
    return index == std::numeric_limits<std::uint32_t>::max() ? nullptr : &regions_[index].region;
}
std::uint64_t GameAssets::image_cache_key(const Region &region) const noexcept {
    std::uint64_t key = 1469598103934665603ULL;
    key = (key ^ cache_generation_) * 1099511628211ULL;
    for (const int value : {region.page, region.x, region.y, region.w, region.h})
        key = (key ^ static_cast<unsigned>(value)) * 1099511628211ULL;
    return key ? key : 1;
}
GameAssets::GameAssets(const Package &package, const GmrtProject &project)
    : package_(package), cache_generation_(++next_asset_cache_generation) {
    const auto &resources = project.sprites();
    std::size_t frame_count = 0;
    for (const auto &resource : resources)
        frame_count += resource.frames.size();
    sprites_.reserve(resources.size() + max_dynamic_sprites_);
    pages_.reserve(frame_count + max_dynamic_sprites_);
    regions_.reserve(frame_count + max_dynamic_sprites_);
    sprite_frame_regions_.reserve(frame_count + max_dynamic_sprites_);
    sprites_.resize(resources.size());
    std::vector<std::pair<std::size_t, std::size_t>> ranges(resources.size());
    for (std::size_t id = 0; id < resources.size(); ++id) {
        const auto &source = resources[id];
        auto &sprite = sprites_[id];
        if (source.id < 0)
            continue;
        sprite.name = source.name;
        sprite.width = source.width;
        sprite.height = source.height;
        sprite.ox = source.origin_x;
        sprite.oy = source.origin_y;
        sprite.left = source.left;
        sprite.right = source.right;
        sprite.top = source.top;
        sprite.bottom = source.bottom;
        ranges[id].first = sprite_frame_regions_.size();
        for (const auto &image_path : source.frames) {
            Page page;
            page.external_file =
                image_path.is_absolute() ? image_path : project.index_path().parent_path() / image_path;
            const auto page_id = static_cast<int>(pages_.size());
            pages_.push_back(std::move(page));
            Region region;
            region.w = source.width;
            region.h = source.height;
            region.tw = source.width;
            region.th = source.height;
            region.page = page_id;
            const auto region_id = static_cast<std::uint32_t>(regions_.size());
            regions_.push_back({0, region});
            sprite_frame_regions_.push_back(region_id);
        }
        ranges[id].second = sprite_frame_regions_.size() - ranges[id].first;
    }
    for (std::size_t id = 0; id < sprites_.size(); ++id)
        sprites_[id].frames = std::span<const std::uint32_t>(sprite_frame_regions_)
                                  .subspan(ranges[id].first, ranges[id].second);
}

const GameAssets::Sprite &GameAssets::sprite(int id) const {
    id = unpack_sprite_reference(id);
    if (!sprite_exists(id))
        throw Error(ErrorKind::vm, "sprite ID out of range");
    return sprites_[static_cast<std::size_t>(id)];
}
std::optional<GameAssets::SpriteFrameInfo> GameAssets::sprite_frame_info(int id, std::size_t frame) const {
    id = unpack_sprite_reference(id);
    if (!sprite_exists(id))
        return std::nullopt;
    const auto &source = sprites_[static_cast<std::size_t>(id)];
    if (frame >= source.frames.size())
        return std::nullopt;
    const auto region_index = source.frames[frame];
    if (region_index >= regions_.size())
        return SpriteFrameInfo{0, 0, 0, 0, -1, source.width, source.height};
    const auto &region = regions_[region_index].region;
    return SpriteFrameInfo{region.x,      region.y, region.tw, region.th, region.page, source.width,
                           source.height, region.w, region.h,  region.tx, region.ty};
}
std::array<double, 8> GameAssets::sprite_uvs(int id, double frame) {
    const auto &source = sprite(id);
    if (source.frames.empty() || !std::isfinite(frame))
        return {};
    auto frame_index =
        static_cast<long long>(std::fmod(std::floor(frame), static_cast<double>(source.frames.size())));
    if (frame_index < 0)
        frame_index += static_cast<long long>(source.frames.size());
    const auto region_index = source.frames[static_cast<std::size_t>(frame_index)];
    if (region_index >= regions_.size())
        return {};
    const auto &region = regions_[region_index].region;
    if (region.page < 0 || static_cast<std::size_t>(region.page) >= pages_.size())
        return {};
    int page_w = 0, page_h = 0;
    if (!page_dimensions(region.page, page_w, page_h))
        return {};
    return {static_cast<double>(region.x) / page_w,
            static_cast<double>(region.y) / page_h,
            static_cast<double>(region.x + region.w) / page_w,
            static_cast<double>(region.y + region.h) / page_h,
            static_cast<double>(region.tx),
            static_cast<double>(region.ty),
            source.width > 0 ? static_cast<double>(region.tw) / source.width : 0,
            source.height > 0 ? static_cast<double>(region.th) / source.height : 0};
}
void GameAssets::texture_texel_size(int id, double frame, double &width, double &height) {
    width = height = 0.0;
    const auto &source = sprite(id);
    if (source.frames.empty() || !std::isfinite(frame))
        return;
    auto frame_index =
        static_cast<long long>(std::fmod(std::floor(frame), static_cast<double>(source.frames.size())));
    if (frame_index < 0)
        frame_index += static_cast<long long>(source.frames.size());
    const auto region_index = source.frames[static_cast<std::size_t>(frame_index)];
    if (region_index >= regions_.size())
        return;
    const int page_id = regions_[region_index].region.page;
    if (page_id < 0 || static_cast<std::size_t>(page_id) >= pages_.size())
        return;
    int page_w = 0, page_h = 0;
    (void)page_dimensions(page_id, page_w, page_h);
    width = page_w > 0 ? 1.0 / page_w : 0.0;
    height = page_h > 0 ? 1.0 / page_h : 0.0;
}
int GameAssets::duplicate_sprite(int id) {
    if (!sprite_exists(id) || dynamic_sprite_count_ >= max_dynamic_sprites_ ||
        sprites_.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()))
        return -1;
    auto copy = sprite(id);
    copy.dynamic = true;
    sprites_.push_back(copy);
    ++dynamic_sprite_count_;
    return static_cast<int>(sprites_.size() - 1);
}
bool GameAssets::delete_sprite(int id) {
    id = unpack_sprite_reference(id);
    if (id < 0 || static_cast<std::size_t>(id) >= sprites_.size())
        return false;
    auto &target = sprites_[static_cast<std::size_t>(id)];
    if (!target.dynamic || !target.valid)
        return false;
    target.valid = false;
#if REGML_DSI
    if (target.blank) {
        free_blank_sprites_.push_back(id);
        return true;
    }
    // Its pixels are not drawn again: give the RAM back.
    for (const auto region_index : target.frames)
        if (region_index < regions_.size()) {
            const int page = regions_[region_index].region.page;
            if (page >= 0 && static_cast<std::size_t>(page) < pages_.size() && pages_[static_cast<std::size_t>(page)].generated)
                std::vector<std::uint32_t>().swap(pages_[static_cast<std::size_t>(page)].pixels);
        }
#endif
    return true;
}
bool GameAssets::set_sprite_offset(int id, int x, int y) {
    id = unpack_sprite_reference(id);
    if (!sprite_exists(id))
        return false;
    auto &target = sprites_[static_cast<std::size_t>(id)];
    target.ox = x;
    target.oy = y;
    return true;
}
bool GameAssets::set_sprite_bbox(int id, int left, int top, int right, int bottom) {
    id = unpack_sprite_reference(id);
    if (!sprite_exists(id))
        return false;
    auto &target = sprites_[static_cast<std::size_t>(id)];
    target.left = left;
    target.top = top;
    target.right = right;
    target.bottom = bottom;
    target.bbox_mode = 2;
    return true;
}
bool GameAssets::set_sprite_bbox_mode(int id, int mode) {
    id = unpack_sprite_reference(id);
    if (!sprite_exists(id) || mode < 0 || mode > 2)
        return false;
    auto &target = sprites_[static_cast<std::size_t>(id)];
    target.bbox_mode = mode;
    if (mode == 0) {
        target.left = target.auto_left;
        target.right = target.auto_right;
        target.top = target.auto_top;
        target.bottom = target.auto_bottom;
    } else if (mode == 1) {
        target.left = 0;
        target.top = 0;
        target.right = std::max(0, target.width - 1);
        target.bottom = std::max(0, target.height - 1);
    }
    return true;
}
int GameAssets::sprite_bbox_mode(int id) const {
    return sprite(id).bbox_mode;
}
int GameAssets::create_sprite_from_surface(const Canvas &surface,
                                           int x,
                                           int y,
                                           int width,
                                           int height,
                                           bool remove_background,
                                           bool smooth,
                                           int origin_x,
                                           int origin_y) {
    if (width <= 0 || height <= 0 || dynamic_sprite_count_ >= max_dynamic_sprites_ ||
        sprites_.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        regions_.size() >= std::numeric_limits<std::uint32_t>::max() ||
        pages_.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        package_.size() > std::numeric_limits<std::uint32_t>::max() - max_dynamic_sprites_ - 1)
        return -1;
    const auto pixel_count = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
    const auto byte_count = pixel_count * sizeof(std::uint32_t);
    if (pixel_count > std::numeric_limits<std::size_t>::max() ||
        byte_count > max_dynamic_sprite_bytes_ - dynamic_sprite_bytes_)
        return -1;
#if REGML_DSI
    // The DSi cannot read its screen back, so a copy of it comes out fully transparent. Keep that
    // as one transparent texel stretched to the size asked for, not width x height zeros
    // (a full-screen copy, 1.2 MB, ran it out of memory in Flowey's last fight).
    if (surface.gpu_target()) {
        // Copied and deleted every frame (Alphys's lab camera): reuse a deleted one.
        if (!free_blank_sprites_.empty()) {
            const int id = free_blank_sprites_.back();
            free_blank_sprites_.pop_back();
            auto &sprite = sprites_[static_cast<std::size_t>(id)];
            sprite.width = width;
            sprite.height = height;
            sprite.ox = origin_x;
            sprite.oy = origin_y;
            sprite.left = sprite.right = sprite.top = sprite.bottom = 0;
            sprite.auto_left = sprite.auto_right = sprite.auto_top = sprite.auto_bottom = 0;
            sprite.bbox_mode = 0;
            sprite.valid = true;
            auto &region = regions_[sprite.frames[0]].region;
            region.tw = width;
            region.th = height;
            return id;
        }
        const int id = static_cast<int>(sprites_.size());
        const int page_id = static_cast<int>(pages_.size());
        const auto region_id = static_cast<std::uint32_t>(regions_.size());
        const auto pointer = static_cast<std::uint32_t>(package_.size() + dynamic_sprite_count_ + 1);
        Page page;
        page.width = page.height = 1;
        page.last_used = ++page_cache_clock_;
        page.format = TextureFormat::qoi;
        page.pixels.assign(1, 0);
        page.generated = true;
        pages_.push_back(std::move(page));
        Region region;
        region.w = region.h = 1;
        region.tw = width;
        region.th = height;
        region.page = page_id;
        region.alpha_mode = -1;
        regions_.push_back({pointer, region});
        const auto frame_start = sprite_frame_regions_.size();
        sprite_frame_regions_.push_back(region_id);
        Sprite sprite;
        sprite.width = width;
        sprite.height = height;
        sprite.ox = origin_x;
        sprite.oy = origin_y;
        sprite.dynamic = true;
        sprite.blank = true;
        sprite.frames = std::span<const std::uint32_t>(sprite_frame_regions_).subspan(frame_start, 1);
        sprites_.push_back(std::move(sprite));
        ++dynamic_sprite_count_;
        dynamic_sprite_bytes_ += sizeof(std::uint32_t);
        return id;
    }
#endif

    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(pixel_count));
    std::vector<std::uint32_t> scratch;
    std::span<const std::uint32_t> source = surface.pixels();
#if !REGML_DSI
    // The DSi cannot read its screen back: a full-screen buffer (1.2 MB at 640x480) for nothing
    // ran it out of memory (Alphys's lab camera does this every frame).
    if (surface.gpu_target()) {
        scratch.resize(static_cast<std::size_t>(surface.width()) * surface.height());
        if (surface.gpu_readback(scratch))
            source = scratch;
    }
#endif
    if (x == 0 && y == 0 && width == surface.width() && height == surface.height() &&
        source.size() == pixels.size()) {
        std::copy(source.begin(), source.end(), pixels.begin());
    } else {
        const auto copy_left = std::max<std::int64_t>(x, 0);
        const auto copy_right = std::min<std::int64_t>(static_cast<std::int64_t>(x) + width, surface.width());
        const auto copy_width = static_cast<std::size_t>(std::max<std::int64_t>(0, copy_right - copy_left));
        const auto destination_left = static_cast<std::size_t>(copy_left - x);
        if (copy_width && !source.empty()) {
            for (int row = 0; row < height; ++row) {
                const auto source_y = static_cast<std::int64_t>(y) + row;
                if (source_y < 0 || source_y >= surface.height())
                    continue;
                const auto source_offset = static_cast<std::size_t>(source_y) * surface.width() +
                                           static_cast<std::size_t>(copy_left);
                if (source_offset + copy_width > source.size())
                    continue;
                const auto destination_offset = static_cast<std::size_t>(row) * width + destination_left;
                std::copy_n(source.begin() + static_cast<std::ptrdiff_t>(source_offset), copy_width,
                            pixels.begin() + static_cast<std::ptrdiff_t>(destination_offset));
            }
        }
    }

    if (remove_background) {
        const auto background = pixels[static_cast<std::size_t>(height - 1) * width] & 0x00ffffffU;
        for (auto &pixel : pixels) {
            if ((pixel & 0x00ffffffU) == background)
                pixel &= 0x00ffffffU;
            else
                pixel |= 0xff000000U;
        }
        if (smooth) {
            auto smoothed = pixels;
            for (int row = 0; row < height; ++row)
                for (int column = 0; column < width; ++column) {
                    const auto index = static_cast<std::size_t>(row) * width + column;
                    if ((pixels[index] >> 24) == 0)
                        continue;
                    bool edge = false;
                    for (int dy = -1; dy <= 1 && !edge; ++dy)
                        for (int dx = -1; dx <= 1; ++dx) {
                            const int nx = column + dx, ny = row + dy;
                            if (nx >= 0 && ny >= 0 && nx < width && ny < height &&
                                (pixels[static_cast<std::size_t>(ny) * width + nx] >> 24) == 0) {
                                edge = true;
                                break;
                            }
                        }
                    if (edge)
                        smoothed[index] = (smoothed[index] & 0x00ffffffU) | 0x80000000U;
                }
            pixels.swap(smoothed);
        }
    }

    int left = width, right = -1, top = height, bottom = -1;
    const bool fully_opaque =
        std::all_of(pixels.begin(), pixels.end(), [](std::uint32_t pixel) { return (pixel >> 24) == 255; });
    if (fully_opaque) {
        left = top = 0;
        right = width - 1;
        bottom = height - 1;
    } else {
        for (int row = 0; row < height; ++row)
            for (int column = 0; column < width; ++column)
                if ((pixels[static_cast<std::size_t>(row) * width + column] >> 24) != 0) {
                    left = std::min(left, column);
                    right = std::max(right, column);
                    top = std::min(top, row);
                    bottom = std::max(bottom, row);
                }
    }
    if (right < 0)
        left = right = top = bottom = 0;

    const int id = static_cast<int>(sprites_.size());
    const int page_id = static_cast<int>(pages_.size());
    const auto region_id = static_cast<std::uint32_t>(regions_.size());
    const auto pointer = static_cast<std::uint32_t>(package_.size() + dynamic_sprite_count_ + 1);

    Page page;
    page.width = width;
    page.height = height;
    page.last_used = ++page_cache_clock_;
    page.format = TextureFormat::qoi;
    page.pixels = std::move(pixels);
    page.generated = true;
    pages_.push_back(std::move(page));

    Region region;
    region.w = region.tw = width;
    region.h = region.th = height;
    region.page = page_id;
    region.alpha_mode = fully_opaque ? 2 : -1;
    regions_.push_back({pointer, region});
    const auto frame_start = sprite_frame_regions_.size();
    sprite_frame_regions_.push_back(region_id);

    Sprite sprite;
    sprite.width = width;
    sprite.height = height;
    sprite.ox = origin_x;
    sprite.oy = origin_y;
    sprite.left = left;
    sprite.right = right;
    sprite.top = top;
    sprite.bottom = bottom;
    sprite.auto_left = left;
    sprite.auto_right = right;
    sprite.auto_top = top;
    sprite.auto_bottom = bottom;
    sprite.dynamic = true;
    sprite.frames = std::span<const std::uint32_t>(sprite_frame_regions_).subspan(frame_start, 1);
    sprites_.push_back(std::move(sprite));
    ++dynamic_sprite_count_;
    dynamic_sprite_bytes_ += static_cast<std::size_t>(byte_count);
    return id;
}
int GameAssets::create_sprite_from_file(
    const std::filesystem::path &path, bool remove_background, bool smooth, int origin_x, int origin_y) {
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    struct Guard {
        png_image &image;
        ~Guard() { png_image_free(&image); }
    } guard{image};
    const auto filename = path.string();
    if (!png_image_begin_read_from_file(&image, filename.c_str()) || !image.width || !image.height ||
        image.width > 8192 || image.height > 8192 ||
        static_cast<std::uint64_t>(image.width) * image.height * sizeof(std::uint32_t) > 16ULL * 1024 * 1024)
        return -1;
    if constexpr (std::endian::native == std::endian::little)
        image.format = PNG_FORMAT_BGRA;
    else
        image.format = PNG_FORMAT_ARGB;
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(image.width) * image.height);
    if (!png_image_finish_read(&image, nullptr, reinterpret_cast<unsigned char *>(pixels.data()), 0, nullptr))
        return -1;
    Canvas surface(static_cast<int>(image.width), static_cast<int>(image.height));
    std::copy(pixels.begin(), pixels.end(), surface.pixels().begin());
    return create_sprite_from_surface(surface, 0, 0, static_cast<int>(image.width),
                                      static_cast<int>(image.height), remove_background, smooth, origin_x,
                                      origin_y);
}
bool GameAssets::mask_pixel(int id, double frame, int x, int y) const {
    const auto &s = sprite(id);
    if (x < s.left || x > s.right || y < s.top || y > s.bottom || x < 0 || y < 0 || x >= s.width ||
        y >= s.height)
        return false;
    if (!s.precise || s.mask_count == 0)
        return true;
    const auto index = static_cast<std::size_t>(std::fmod(
        std::fmod(std::floor(frame), static_cast<double>(s.mask_count)) + static_cast<double>(s.mask_count),
        static_cast<double>(s.mask_count)));
    const auto stride = (static_cast<std::size_t>(s.width) + 7) / 8;
    const auto mask = mask_frame(id, index);
    const auto byte = mask[static_cast<std::size_t>(y) * stride + static_cast<std::size_t>(x) / 8];
    return (byte & (0x80U >> (x & 7))) != 0;
}
std::span<const std::uint8_t> GameAssets::mask_frame(int id, std::size_t frame) const {
    const auto &s = sprite(id);
    if (frame >= s.mask_count)
        throw Error(ErrorKind::vm, "sprite mask frame out of range");
    const auto mask_size = ((static_cast<std::size_t>(s.width) + 7) / 8) * static_cast<std::size_t>(s.height);
    const auto offset = s.mask_offset + frame * mask_size;
#if REGML_LAZY_MASKS
    if (lazy_masks_) {
        auto &kept = lazy_mask_frames_[(static_cast<std::uint64_t>(static_cast<std::uint32_t>(id)) << 32) | frame];
        if (kept.size() != mask_size) {
            kept.resize(mask_size);
            package_.read_small(offset, kept);
            lazy_mask_bytes_ += mask_size + 64;
        }
        return kept;
    }
#endif
    return std::span<const std::uint8_t>(mask_data_).subspan(offset, mask_size);
}
std::pair<int, int> GameAssets::background_size(int id) const {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size())
        throw Error(ErrorKind::vm, "background ID out of range");
    const auto ptr = backgrounds_[static_cast<std::size_t>(id)];
    if (!ptr)
        return {0, 0};
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return {0, 0};
    const auto &r = *region;
    return {r.tw, r.th};
}
std::optional<GameAssets::TileSource> GameAssets::background_tile_source(
    int id, std::uint32_t tile, std::uint64_t elapsed_us, std::optional<std::size_t> animation_frame) const {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size() ||
        static_cast<std::size_t>(id) >= tilesets_.size())
        return std::nullopt;
    const auto &tileset = tilesets_[static_cast<std::size_t>(id)];
    if (tile >= static_cast<std::uint32_t>(tileset.count) || tileset.width <= 0 || tileset.height <= 0 ||
        tileset.columns <= 0 || tileset.frames_per_tile <= 0)
        return std::nullopt;
    const auto frame = animation_frame ? *animation_frame % static_cast<std::size_t>(tileset.frames_per_tile)
                       : tileset.frame_length_us
                           ? static_cast<std::size_t>((elapsed_us / tileset.frame_length_us) %
                                                      static_cast<std::uint64_t>(tileset.frames_per_tile))
                           : 0;
    const auto tile_id_at = static_cast<std::size_t>(tile) * tileset.frames_per_tile + frame;
    if (tile_id_at >= tileset.tile_ids.size())
        return std::nullopt;
    tile = tileset.tile_ids[tile_id_at];
    if (tile >= static_cast<std::uint32_t>(tileset.count))
        return std::nullopt;
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return std::nullopt;
    const auto stride_x = tileset.width + 2 * tileset.border_x;
    const auto stride_y = tileset.height + 2 * tileset.border_y;
    const auto x =
        static_cast<int>(tile % static_cast<std::uint32_t>(tileset.columns)) * stride_x + tileset.border_x;
    const auto y =
        static_cast<int>(tile / static_cast<std::uint32_t>(tileset.columns)) * stride_y + tileset.border_y;
    if (x < 0 || y < 0 || x > region->tw - tileset.width || y > region->th - tileset.height)
        return std::nullopt;
    return TileSource{x, y, tileset.width, tileset.height};
}
bool GameAssets::page_dimensions(int id, int &width, int &height) {
    auto &page = pages_.at(static_cast<std::size_t>(id));
    if (page.width > 0 && page.height > 0) {
        width = page.width;
        height = page.height;
        return true;
    }
    if (id >= 0 && static_cast<std::size_t>(id) < dsi_texpack_pages_.size() &&
        dsi_texpack_pages_[static_cast<std::size_t>(id)].valid) {
        const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(id)];
        page.width = width = static_cast<int>(tp_page.scaled_w);
        page.height = height = static_cast<int>(tp_page.scaled_h);
        return true;
    }
    if (page.format == TextureFormat::png && page.external_file.empty()) {
        if (const auto *txtr = package_.find_chunk("TXTR")) {
            const auto chunk_end = txtr->data_offset + txtr->size;
            if (page.png <= chunk_end && chunk_end - page.png >= 24) {
                const auto ihdr = package_.read_bytes(page.png, 24);
                if (ihdr[0] == 0x89 && ihdr[1] == 'P' && ihdr[2] == 'N' && ihdr[3] == 'G' &&
                    ihdr[4] == 0x0d && ihdr[5] == 0x0a && ihdr[6] == 0x1a && ihdr[7] == 0x0a &&
                    ihdr[12] == 'I' && ihdr[13] == 'H' && ihdr[14] == 'D' && ihdr[15] == 'R') {
                    const auto be32 = [](const std::uint8_t *p) noexcept -> std::size_t {
                        return (static_cast<std::size_t>(p[0]) << 24) |
                               (static_cast<std::size_t>(p[1]) << 16) |
                               (static_cast<std::size_t>(p[2]) << 8) |
                               static_cast<std::size_t>(p[3]);
                    };
                    const auto pw = be32(ihdr.data() + 16);
                    const auto ph = be32(ihdr.data() + 20);
                    if (pw > 0 && ph > 0 && pw <= 8192 && ph <= 8192) {
                        page.width = width = static_cast<int>(pw);
                        page.height = height = static_cast<int>(ph);
                        return true;
                    }
                }
            }
        }
    }
    const auto &loaded = load_page(id);
    width = loaded.width;
    height = loaded.height;
    return width > 0 && height > 0;
}
#if REGML_WII
bool GameAssets::ensure_wii_gpu_page(int page_id, std::uint64_t page_key, int &page_w, int &page_h) {
    if (wii_gpu_has_cached_image(page_key) && page_dimensions(page_id, page_w, page_h))
        return true;
    if (page_dimensions(page_id, page_w, page_h) &&
        (page_w > 1024 || page_h > 1024 ||
         static_cast<std::size_t>(page_w) * static_cast<std::size_t>(page_h) * sizeof(std::uint32_t) >
             page_cache_limit_)) {
        return false;
    }
    const auto &page = load_page(page_id);
    page_w = page.width;
    page_h = page.height;
    if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
        wii_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
        release_page_pixels(page_id, page);
        return wii_gpu_has_cached_image(page_key);
    }
    return false;
}
#elif REGML_DSI
bool GameAssets::ensure_dsi_gpu_page(int page_id, std::uint64_t page_key, int &page_w, int &page_h) {
    if (dsi_gpu_has_cached_image(page_key) && page_dimensions(page_id, page_w, page_h))
        return true;
    if (page_dimensions(page_id, page_w, page_h) &&
        (page_w > 1024 || page_h > 1024 ||
         static_cast<std::size_t>(page_w) * static_cast<std::size_t>(page_h) * sizeof(std::uint32_t) >
             page_cache_limit_)) {
        return false;
    }
    const auto &page = load_page(page_id);
    page_w = page.width;
    page_h = page.height;
    if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
        dsi_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
        evict_cpu_caches();
        return dsi_gpu_has_cached_image(page_key);
    }
    return false;
}
// A texture never needs more texels than this: the GPU keeps at most about 512 by 256 of one
// region, and reading Asriel's 1280 by 480 background whole wanted 1.2 MB in one piece, which a
// fragmented heap often lacks. Then the read failed every frame, and the picture was decoded
// from the PNG instead, a second per frame.
constexpr std::size_t kDsiGpuReadLarge = 320U * 1024U;
bool GameAssets::read_dsi_gpu_region(const Region &r, std::vector<std::uint16_t> &out, int &w, int &h) {
    w = r.w;
    h = r.h;
    if (r.w <= 0 || r.h <= 0)
        return false;
    int step = 1;
    while (static_cast<std::size_t>((r.w + step - 1) / step) * ((r.h + step - 1) / step) * sizeof(std::uint16_t) >
           kDsiGpuReadLarge)
        ++step;
    if (step == 1)
        return read_dsi_texpack_region_rgb5a1(r.page, r.x, r.y, r.w, r.h, out);
    const int kw = (r.w + step - 1) / step, kh = (r.h + step - 1) / step;
    try {
        out.resize(static_cast<std::size_t>(kw) * kh);
        std::vector<std::uint16_t> row;
        for (int y = 0; y < kh; ++y) {
            if (!read_dsi_texpack_region_rgb5a1(r.page, r.x, r.y + y * step, r.w, 1, row) ||
                row.size() < static_cast<std::size_t>(r.w))
                return false;
            auto *dst = out.data() + static_cast<std::size_t>(y) * kw;
            for (int x = 0; x < kw; ++x)
                dst[x] = row[static_cast<std::size_t>(x * step)];
        }
    } catch (const std::bad_alloc &) {
        dsi_failed_page_ = r.page;
        return false;
    }
    w = kw;
    h = kh;
    return true;
}
// Said once: a pack or a data.win with a damaged picture would say it every frame.
static void dsi_picture_left_out(int page, const char *why) {
    static bool said = false;
    if (said)
        return;
    said = true;
    std::printf("Imagen sin leer p=%d: %s\n", page, why);
}
bool GameAssets::read_dsi_texpack_region_rgb5a1(int page_id,
                                                  int rx,
                                                  int ry,
                                                  int rw,
                                                  int rh,
                                                  std::vector<std::uint16_t> &out) {
    if (dsi_texpack_path_.empty() || page_id < 0 ||
        static_cast<std::size_t>(page_id) >= dsi_texpack_pages_.size() || rw <= 0 || rh <= 0) {
        return false;
    }
    const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(page_id)];
    if (!tp_page.valid || rx < 0 || ry < 0 ||
        static_cast<std::uint32_t>(rx + rw) > tp_page.scaled_w ||
        static_cast<std::uint32_t>(ry + rh) > tp_page.scaled_h) {
        return false;
    }
    // Texpack reads go straight to the file descriptor. picolibc's fread can fall back to one
    // fgetc (two recursive locks plus a FAT call) per byte, which cost most of the frame on DSi.
    static std::string s_cached_texpack_path;
    static int s_texpack_fd = -1;
    const auto path_text = dsi_texpack_path_.string();
    if (s_cached_texpack_path != path_text) {
        if (s_texpack_fd >= 0)
            ::close(s_texpack_fd);
        s_texpack_fd = -1;
        s_cached_texpack_path = path_text;
        dsi_texpack_ram_cache_clear();
    }
    dsi_failed_page_ = -1;
    const auto read_at = [&](std::uint64_t offset, void *dst, std::size_t bytes) noexcept {
        if (dsi_read_at(s_texpack_fd, s_cached_texpack_path.c_str(), offset, dst, bytes))
            return true;
        dsi_failed_page_ = page_id;
        return false;
    };
    // Reads rh rows of rw texels whose first texel is at first_off, rows src_stride texels apart.
    const auto read_rows = [&](std::uint64_t first_off, std::size_t src_stride) {
        const std::size_t row_elems = static_cast<std::size_t>(rw);
        if (src_stride == row_elems)
            return read_at(first_off, out.data(), out.size() * 2U);
        const std::size_t span_elems = src_stride * static_cast<std::size_t>(rh - 1) + row_elems;
        // One read for a small span; a big one goes row by row instead of keeping a buffer
        // of up to half a megabyte around for the rest of the game.
        if (span_elems * 2U <= 32U * 1024U) {
            static std::vector<std::uint16_t> span;
            span.resize(span_elems);
            if (!read_at(first_off, span.data(), span_elems * 2U))
                return false;
            for (int row = 0; row < rh; ++row)
                std::memcpy(out.data() + static_cast<std::size_t>(row) * row_elems,
                            span.data() + static_cast<std::size_t>(row) * src_stride, row_elems * 2U);
            return true;
        }
        for (int row = 0; row < rh; ++row) {
            if (!read_at(first_off + static_cast<std::uint64_t>(row) * src_stride * 2ULL,
                         out.data() + static_cast<std::size_t>(row) * row_elems, row_elems * 2U))
                return false;
        }
        return true;
    };
    const std::uint64_t cache_key = (static_cast<std::uint64_t>(page_id) << 48) ^
                                    (static_cast<std::uint64_t>(rx) << 36) ^
                                    (static_cast<std::uint64_t>(ry) << 24) ^
                                    (static_cast<std::uint64_t>(rw) << 12) ^ static_cast<std::uint64_t>(rh);
    const auto attempt = [&]() -> bool {
        if (dsi_texpack_ram_cache_get(cache_key, rw, rh, out)) {
            ++g_dsi_stat_ram_hits;
            return true;
        }
        ++g_dsi_stat_disk_reads;
        out.resize(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh));
        bool ok = false;
        if (!dsi_texpack_rects_.empty()) {
            const auto key = std::make_tuple(static_cast<std::uint32_t>(page_id), static_cast<std::uint16_t>(rx),
                                             static_cast<std::uint16_t>(ry), static_cast<std::uint16_t>(rw),
                                             static_cast<std::uint16_t>(rh));
            auto it = std::lower_bound(dsi_texpack_rects_.begin(), dsi_texpack_rects_.end(), key,
                                       [](const DsiTexpackRect &a, const auto &k) {
                                           return std::tie(a.page, a.rx, a.ry, a.rw, a.rh) < k;
                                       });
            if (it != dsi_texpack_rects_.end() &&
                std::tie(it->page, it->rx, it->ry, it->rw, it->rh) == key) {
                ok = read_at(it->data_offset, out.data(), out.size() * 2U);
            } else {
                auto page_it = std::lower_bound(dsi_texpack_rects_.begin(), dsi_texpack_rects_.end(),
                                                static_cast<std::uint32_t>(page_id),
                                                [](const DsiTexpackRect &a, std::uint32_t pg) { return a.page < pg; });
                for (; page_it != dsi_texpack_rects_.end() && page_it->page == static_cast<std::uint32_t>(page_id);
                     ++page_it) {
                    if (rx >= page_it->rx && ry >= page_it->ry &&
                        rx + rw <= static_cast<int>(page_it->rx) + page_it->rw &&
                        ry + rh <= static_cast<int>(page_it->ry) + page_it->rh) {
                        const std::uint64_t off =
                            page_it->data_offset +
                            (static_cast<std::uint64_t>(ry - page_it->ry) * page_it->rw +
                             static_cast<std::uint64_t>(rx - page_it->rx)) *
                                2ULL;
                        ok = read_rows(off, page_it->rw);
                        break;
                    }
                }
            }
        } else if (tp_page.data_bytes != 0) {
            const std::uint64_t off =
                tp_page.data_offset +
                (static_cast<std::uint64_t>(ry) * tp_page.scaled_w + static_cast<std::uint64_t>(rx)) * 2ULL;
            ok = read_rows(off, tp_page.scaled_w);
        }
        if (!ok) {
            out.clear();
            return false;
        }
        dsi_texpack_ram_cache_put(cache_key, rw, rh, out);
        return true;
    };
    try {
        return attempt();
    } catch (const std::bad_alloc &) {
    }
    // Out of memory: drop every cache that only saves reads and try once more, so the region
    // still reaches VRAM instead of the caller falling back to slower, glyph-by-glyph drawing.
    release_memory();
    try {
        return attempt();
    } catch (const std::bad_alloc &) {
        out.clear();
        dsi_failed_page_ = page_id;
        return false;
    }
}
bool GameAssets::read_dsi_texpack_region(int page_id,
                                         int rx,
                                         int ry,
                                         int rw,
                                         int rh,
                                         std::vector<std::uint32_t> &out) {
    if (dsi_texpack_path_.empty() || page_id < 0 ||
        static_cast<std::size_t>(page_id) >= dsi_texpack_pages_.size() || rw <= 0 || rh <= 0) {
        return false;
    }
    const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(page_id)];
    if (!tp_page.valid || rx < 0 || ry < 0 ||
        static_cast<std::uint32_t>(rx + rw) > tp_page.scaled_w ||
        static_cast<std::uint32_t>(ry + rh) > tp_page.scaled_h) {
        return false;
    }
    static std::filesystem::path s_cached_texpack_path;
    static std::ifstream s_texpack_stream;
    if (!s_texpack_stream.is_open() || s_cached_texpack_path != dsi_texpack_path_) {
        s_texpack_stream.close();
        s_texpack_stream.clear();
        s_texpack_stream.open(dsi_texpack_path_, std::ios::binary);
        s_cached_texpack_path = dsi_texpack_path_;
    }
    if (!s_texpack_stream)
        return false;
    try {
        out.resize(static_cast<std::size_t>(rw) * static_cast<std::size_t>(rh));
        static std::vector<std::uint8_t> row_bytes;
        row_bytes.resize(static_cast<std::size_t>(rw) * 2U);
        for (int row = 0; row < rh; ++row) {
            const std::uint64_t off =
                tp_page.data_offset +
                (static_cast<std::uint64_t>(ry + row) * tp_page.scaled_w + static_cast<std::uint64_t>(rx)) * 2ULL;
            s_texpack_stream.seekg(static_cast<std::streamoff>(off), std::ios::beg);
            if (!s_texpack_stream.read(reinterpret_cast<char *>(row_bytes.data()),
                                       static_cast<std::streamsize>(row_bytes.size()))) {
                s_texpack_stream.clear();
                out.clear();
                return false;
            }
            std::uint32_t *dst = out.data() + static_cast<std::size_t>(row) * static_cast<std::size_t>(rw);
            for (int col = 0; col < rw; ++col) {
                const std::uint16_t p = read_le16(row_bytes.data() + static_cast<std::size_t>(col) * 2U);
                const std::uint32_t r5 = p & 0x1fU;
                const std::uint32_t g5 = (p >> 5) & 0x1fU;
                const std::uint32_t b5 = (p >> 10) & 0x1fU;
                const std::uint32_t r = (r5 << 3) | (r5 >> 2);
                const std::uint32_t g = (g5 << 3) | (g5 >> 2);
                const std::uint32_t b = (b5 << 3) | (b5 >> 2);
                const std::uint32_t a = (p & 0x8000U) ? 255U : 0U;
                dst[col] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
        return true;
    } catch (const std::bad_alloc &) {
        out.clear();
        return false;
    }
}
#endif
GameAssets::Page &GameAssets::load_page(int id) {
#if REGML_DSI
    // A page that cannot be read or decoded (the SD failed, or libpng ran out of memory, which it
    // reports the same way) leaves its picture out until the next time it is drawn.
    try {
        return load_page_now(id);
    } catch (const std::exception &error) {
        dsi_picture_left_out(id, error.what());
        evict_cpu_caches();
        return pages_.at(static_cast<std::size_t>(id));
    }
#else
    return load_page_now(id);
#endif
}
GameAssets::Page &GameAssets::load_page_now(int id) {
    auto &page = pages_.at(static_cast<std::size_t>(id));
    if (!page.pixels.empty()) {
        page.last_used = ++page_cache_clock_;
        return page;
    }
    if constexpr (page_cache_limit_ != 0) {
        if (scratch_page_id_ == id && !scratch_page_.pixels.empty())
            return scratch_page_;
        if (!scratch_page_.pixels.empty())
            release_scratch_page();
    }
    const bool use_texpack =
        !dsi_texpack_path_.empty() && id >= 0 &&
        static_cast<std::size_t>(id) < dsi_texpack_pages_.size() &&
        dsi_texpack_pages_[static_cast<std::size_t>(id)].valid;
#if REGML_DSI
    // A pack of regions has no whole pages: this gave a blank one, kept as if it were the picture.
    if (use_texpack && !dsi_texpack_rects_.empty())
        return page;
#endif
    const bool is_png = page.format == TextureFormat::png;
#if REGML_WII
    if (!use_texpack && is_png && page.external_file.empty()) {
        const auto *chunk = package_.find_chunk("TXTR");
        const auto chunk_end = chunk->data_offset + chunk->size;
        if (page.png <= chunk_end && chunk_end - page.png >= 24) {
            const auto ihdr = package_.read_bytes(page.png, 24);
            if (ihdr[0] == 0x89 && ihdr[1] == 'P' && ihdr[2] == 'N' && ihdr[3] == 'G' &&
                ihdr[4] == 0x0d && ihdr[5] == 0x0a && ihdr[6] == 0x1a && ihdr[7] == 0x0a &&
                ihdr[12] == 'I' && ihdr[13] == 'H' && ihdr[14] == 'D' && ihdr[15] == 'R') {
                const auto pw = static_cast<std::size_t>(read_be32(ihdr.data() + 16));
                const auto ph = static_cast<std::size_t>(read_be32(ihdr.data() + 20));
                if (pw > 0 && ph > 0 && pw <= 8192 && ph <= 8192) {
                    page.width = static_cast<int>(pw);
                    page.height = static_cast<int>(ph);
                    const auto est_bytes = pw * ph * sizeof(std::uint32_t);
                    const auto needed =
                        est_bytes + std::min<std::size_t>(est_bytes, 8ULL * 1024 * 1024) + 2ULL * 1024 * 1024;
                    if (est_bytes > page_cache_limit_ && wii_available_memory_bytes() < needed) {
                        evict_cpu_caches();
                        if (wii_available_memory_bytes() < needed)
                            return page;
                    }
                }
            }
        }
    }
#endif
#if REGML_WII || REGML_DSI || REGML_WIIU || REGML_LOW_MEMORY
    try {
#endif
    png_image image{};
    struct Guard {
        png_image &image;
        bool active = false;
        ~Guard() {
            if (active)
                png_image_free(&image);
        }
    } guard{image};
    DecodedQoi qoi;
    std::vector<std::uint8_t> png_bytes;
    std::size_t width = 0, height = 0;
    if (use_texpack) {
        const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(id)];
        width = tp_page.scaled_w;
        height = tp_page.scaled_h;
    } else if (is_png) {
        if (!page.external_file.empty()) {
            image.version = PNG_IMAGE_VERSION;
            const auto path = page.external_file.string();
            if (!png_image_begin_read_from_file(&image, path.c_str()))
                throw Error(ErrorKind::io, "cannot open sprite frame: " + path);
            guard.active = true;
            if (image.width > 8192 || image.height > 8192 || !image.width || !image.height)
                throw Error(ErrorKind::unsupported, "sprite frame dimensions exceed limit");
            if constexpr (std::endian::native == std::endian::little)
                image.format = PNG_FORMAT_BGRA;
            else
                image.format = PNG_FORMAT_ARGB;
            width = image.width;
            height = image.height;
        } else {
            if (page.data_size > 0) {
                png_bytes = package_.read_bytes(page.png, page.data_size);
            } else {
                const auto *chunk = package_.find_chunk("TXTR");
                const auto png_header = package_.read_bytes(page.png, 8);
                if (png_header[0] != 0x89 || png_header[1] != 'P' || png_header[2] != 'N' ||
                    png_header[3] != 'G' || png_header[4] != 0x0d || png_header[5] != 0x0a ||
                    png_header[6] != 0x1a || png_header[7] != 0x0a)
                    throw Error(ErrorKind::malformed, "texture PNG header invalid", page.png);
                std::size_t png_size = 8;
                bool found_end = false;
                const auto chunk_end = chunk->data_offset + chunk->size;
                while (page.png <= chunk_end && png_size <= chunk_end - page.png &&
                       chunk_end - page.png - png_size >= 12) {
                    const auto record = package_.read_bytes(page.png + png_size, 8);
                    const auto length = (static_cast<std::size_t>(record[0]) << 24) |
                                        (static_cast<std::size_t>(record[1]) << 16) |
                                        (static_cast<std::size_t>(record[2]) << 8) | record[3];
                    if (length > chunk_end - page.png - png_size - 12)
                        throw Error(ErrorKind::malformed, "texture PNG chunk exceeds TXTR", page.png + png_size);
                    found_end = record[4] == 'I' && record[5] == 'E' && record[6] == 'N' && record[7] == 'D';
                    png_size += 12 + length;
                    if (found_end)
                        break;
                }
                if (!found_end)
                    throw Error(ErrorKind::malformed, "texture PNG has no IEND chunk", page.png);
                page.data_size = png_size;
                png_bytes = package_.read_bytes(page.png, png_size);
            }
            image.version = PNG_IMAGE_VERSION;
            if (!png_image_begin_read_from_memory(&image, png_bytes.data(), png_bytes.size()))
                throw Error(ErrorKind::malformed, "texture PNG header invalid", page.png);
            guard.active = true;
            if (image.width > 8192 || image.height > 8192 || !image.width || !image.height)
                throw Error(ErrorKind::unsupported, "texture dimensions exceed limit", page.png);
            if constexpr (std::endian::native == std::endian::little)
                image.format = PNG_FORMAT_BGRA;
            else
                image.format = PNG_FORMAT_ARGB;
            width = image.width;
            height = image.height;
        }
    } else {
        std::size_t texture_size = page.data_size;
        if (!texture_size && page.format == TextureFormat::qoi) {
            const auto header = package_.read_bytes(page.png, 12);
            texture_size = 12 + static_cast<std::size_t>(read_le32(header.data() + 8));
        }
        const auto *chunk = package_.find_chunk("TXTR");
        const auto chunk_end = chunk->data_offset + chunk->size;
        if (texture_size < 12 || page.png < chunk->data_offset || page.png > chunk_end ||
            texture_size > chunk_end - page.png)
            throw Error(ErrorKind::malformed, "QOI texture block leaves TXTR", page.png);
        const auto bytes = package_.read_bytes(page.png, texture_size);
        qoi = decode_qoi(bytes, page.format == TextureFormat::bzip2_qoi, page.png);
        width = static_cast<std::size_t>(qoi.width);
        height = static_cast<std::size_t>(qoi.height);
    }
    page.width = static_cast<int>(width);
    page.height = static_cast<int>(height);
    const auto decoded_size = width * height * sizeof(std::uint32_t);
    if (decoded_size > 16ULL * 1024 * 1024)
        throw Error(ErrorKind::unsupported, "texture page exceeds Wii decode limit", page.png);
#if REGML_WII
    if (is_png && decoded_size > page_cache_limit_) {
        const auto needed =
            decoded_size + std::min<std::size_t>(decoded_size, 4ULL * 1024 * 1024) + 2ULL * 1024 * 1024;
        if (wii_available_memory_bytes() < needed) {
            evict_cpu_caches();
            if (wii_available_memory_bytes() < needed)
                return page;
        }
    }
#endif
    const bool oversized_for_cache = page_cache_limit_ != 0 && decoded_size > page_cache_limit_;
    std::vector<std::uint32_t> pixels;
    if (oversized_for_cache) {
        // if a page is bigger than the whole cache, keep it around just for this draw
        // blit() frees that scratch memory on every exit
        scratch_page_ = {};
        scratch_page_id_ = id;
        pixels.swap(scratch_page_.pixels);
    } else {
        pixels.swap(page_buffer_);
    }
    if constexpr (page_cache_limit_ != 0) {
        if (!oversized_for_cache) {
            while (page_cache_bytes_ + decoded_size > page_cache_limit_) {
                auto oldest = pages_.end();
                for (auto candidate = pages_.begin(); candidate != pages_.end(); ++candidate) {
                    if (&*candidate == &page || candidate->generated || candidate->pixels.empty())
                        continue;
                    if (oldest == pages_.end() || candidate->last_used < oldest->last_used)
                        oldest = candidate;
                }
                if (oldest == pages_.end())
                    break;
                page_cache_bytes_ -= oldest->pixels.capacity() * sizeof(std::uint32_t);
                if (oldest->pixels.capacity() >= width * height && pixels.capacity() < width * height) {
                    pixels.swap(oldest->pixels);
                    pixels.clear();
                } else {
                    std::vector<std::uint32_t>().swap(oldest->pixels);
                }
            }
        } else {
            // keep one oversized page ready. Undertale has lots of 8-16 MiB
            // pages, and tossing it after each sprite would make us decode
            // the same PNG over and over in one room
            for (auto &candidate : pages_) {
                if (!candidate.generated && !candidate.pixels.empty()) {
                    page_cache_bytes_ -= candidate.pixels.capacity() * sizeof(std::uint32_t);
                    std::vector<std::uint32_t>().swap(candidate.pixels);
                }
            }
        }
    }
    if (use_texpack) {
        const auto &tp_page = dsi_texpack_pages_[static_cast<std::size_t>(id)];
        std::ifstream texpack(dsi_texpack_path_, std::ios::binary);
        if (!texpack)
            throw Error(ErrorKind::io, "cannot open the texpack: " + dsi_texpack_path_.string());
        texpack.seekg(static_cast<std::streamoff>(tp_page.data_offset), std::ios::beg);
        const std::size_t pixel_count = width * height;
        pixels.resize(pixel_count);
        std::array<std::uint8_t, 65536> chunk{};
        std::size_t remaining = tp_page.data_bytes;
        std::size_t out_idx = 0;
        while (remaining > 0) {
            const std::size_t to_read = std::min(remaining, chunk.size());
            if (!texpack.read(reinterpret_cast<char *>(chunk.data()), static_cast<std::streamsize>(to_read)))
                throw Error(ErrorKind::io, "failed reading a texpack page");
            for (std::size_t j = 0; j + 1 < to_read && out_idx < pixel_count; j += 2) {
                const std::uint16_t p = read_le16(chunk.data() + j);
                const std::uint32_t r5 = p & 0x1fU;
                const std::uint32_t g5 = (p >> 5) & 0x1fU;
                const std::uint32_t b5 = (p >> 10) & 0x1fU;
                const std::uint32_t r = (r5 << 3) | (r5 >> 2);
                const std::uint32_t g = (g5 << 3) | (g5 >> 2);
                const std::uint32_t b = (b5 << 3) | (b5 >> 2);
                const std::uint32_t a = (p & 0x8000U) ? 255U : 0U;
                pixels[out_idx++] = (a << 24) | (r << 16) | (g << 8) | b;
            }
            remaining -= to_read;
        }
    } else if (is_png) {
        pixels.resize(width * height);
        if (!png_image_finish_read(&image, nullptr, reinterpret_cast<unsigned char *>(pixels.data()), 0,
                                   nullptr))
            throw Error(ErrorKind::malformed,
                        std::string("texture PNG decode failed") +
                            (image.message[0] ? ": " + std::string(image.message) : ""),
                        page.png);
    } else {
        pixels = std::move(qoi.pixels);
    }
    if (oversized_for_cache) {
        scratch_page_.width = static_cast<int>(width);
        scratch_page_.height = static_cast<int>(height);
        scratch_page_.pixels = std::move(pixels);
        scratch_region_valid_ = false;
        return scratch_page_;
    }
    const auto allocation_bytes = pixels.capacity() * sizeof(std::uint32_t);
    if constexpr (page_cache_limit_ != 0) {
        if (page_cache_bytes_ + allocation_bytes > page_cache_limit_) {
            for (auto &candidate : pages_) {
                if (!candidate.generated && !candidate.pixels.empty()) {
                    page_cache_bytes_ -= candidate.pixels.capacity() * sizeof(std::uint32_t);
                    std::vector<std::uint32_t>().swap(candidate.pixels);
                }
            }
            scratch_page_ = {};
            scratch_page_id_ = id;
            scratch_region_valid_ = false;
            scratch_page_.width = static_cast<int>(width);
            scratch_page_.height = static_cast<int>(height);
            scratch_page_.pixels = std::move(pixels);
            return scratch_page_;
        }
    }
    page.pixels = std::move(pixels);
    page.last_used = ++page_cache_clock_;
    page_cache_bytes_ += allocation_bytes;
    return page;
#if REGML_WII || REGML_DSI || REGML_WIIU || REGML_LOW_MEMORY
    } catch (const std::bad_alloc &) {
        release_memory();
        return page;
    }
#endif
}
void GameAssets::release_scratch_page() noexcept {
    std::vector<std::uint32_t>().swap(scratch_page_.pixels);
    scratch_page_.width = scratch_page_.height = 0;
    scratch_page_id_ = -1;
    scratch_region_valid_ = false;
}
void GameAssets::release_page_pixels(int id, const Page &page) noexcept {
    if (&page == &scratch_page_) {
        release_scratch_page();
        return;
    }
    if (id >= 0 && static_cast<std::size_t>(id) < pages_.size()) {
        auto &stored = pages_[static_cast<std::size_t>(id)];
        if (&page == &stored && !stored.generated && !stored.pixels.empty()) {
            const auto bytes = stored.pixels.capacity() * sizeof(std::uint32_t);
            page_cache_bytes_ = page_cache_bytes_ >= bytes ? page_cache_bytes_ - bytes : 0;
            std::vector<std::uint32_t>().swap(stored.pixels);
        }
    }
}
void GameAssets::release_scratch_region() noexcept {
    if (!scratch_region_.pixels.empty())
        std::vector<std::uint32_t>().swap(scratch_region_.pixels);
    scratch_region_.width = 0;
    scratch_region_.height = 0;
    scratch_region_valid_ = false;
}
void GameAssets::release_memory() noexcept {
#if REGML_DSI
    dsi_texpack_ram_cache_clear();
#endif
#if REGML_BLOCKSDS
    // Only saves reads from the SD: refilled as the sprites are drawn again.
    s_dsi_battle_texels.clear();
    ++s_dsi_battle_texel_drops;
    s_dsi_battle_texel_bytes = 0;
#endif
    evict_cpu_caches();
}
void GameAssets::evict_cpu_caches() noexcept {
#if REGML_DSI
    dsi_gpu_kept_clear();
#endif
    release_scratch_page();
    release_scratch_region();
    std::vector<std::uint32_t>().swap(page_buffer_);
    std::vector<std::uint32_t>().swap(dsi_sub_pixels_);
    std::vector<std::uint16_t>().swap(dsi_sub_pixels_u16_);
    for (auto &candidate : pages_) {
        if (!candidate.generated && !candidate.pixels.empty())
            std::vector<std::uint32_t>().swap(candidate.pixels);
    }
    page_cache_bytes_ = 0;
    region_cache_.clear();
    region_cache_bytes_ = 0;
}
void GameAssets::prefetch(int id) {
    const auto &spr = sprite(id);
    if constexpr (page_cache_limit_ != 0)
        return;
    for (const auto region : spr.frames)
        if (region != std::numeric_limits<std::uint32_t>::max())
            load_page(regions_[region].region.page);
}
void GameAssets::prefetch(int id, double frame) {
    const auto &spr = sprite(id);
    if (spr.frames.empty() || !std::isfinite(frame))
        return;
    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return;
    const auto &region = regions_[region_index].region;
    if (region.page < 0 || static_cast<std::size_t>(region.page) >= pages_.size())
        return;
    int source_x = 0, source_y = 0;
    const auto &page = region_pixels(region, source_x, source_y);
    if (page.pixels.empty())
        return;
    (void)page;
    (void)source_x;
    (void)source_y;
}
void GameAssets::gpu_preload_sprite(int id, double frame) {
#if REGML_WII || REGML_DSI || REGML_GLMODERN || REGML_GX2
    if (!sprite_exists(id))
        return;
    const auto &spr = sprite(id);
    if (spr.frames.empty() || !std::isfinite(frame))
        return;
    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return;
    const auto &region = regions_[region_index].region;
    if (region.page < 0 || static_cast<std::size_t>(region.page) >= pages_.size())
        return;
    const auto key = image_cache_key(region);
#if REGML_WII
    const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                          (static_cast<std::uint32_t>(region.page) + 1U);
    if (wii_gpu_has_cached_image(page_key) || wii_gpu_has_cached_image(key))
        return;
    int page_w = 0, page_h = 0;
    if (ensure_wii_gpu_page(region.page, page_key, page_w, page_h))
        return;
    int src_x = 0, src_y = 0;
    const auto &reg_page = region_pixels(region, src_x, src_y);
    if (reg_page.width > 0 && reg_page.height > 0 && !reg_page.pixels.empty()) {
        wii_gpu_preload_image(reg_page.pixels, reg_page.width, src_x, src_y, region.w, region.h, key);
        if (&reg_page == &scratch_region_)
            release_scratch_region();
    }
#elif REGML_DSI
    const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                          (static_cast<std::uint32_t>(region.page) + 1U);
    if (dsi_gpu_has_cached_image(page_key) || dsi_gpu_has_cached_image(key))
        return;
    int page_w = 0, page_h = 0;
    if (ensure_dsi_gpu_page(region.page, page_key, page_w, page_h))
        return;
    int src_x = 0, src_y = 0;
    const auto &reg_page = region_pixels(region, src_x, src_y);
    if (reg_page.width > 0 && reg_page.height > 0 && !reg_page.pixels.empty()) {
        dsi_gpu_preload_image(reg_page.pixels, reg_page.width, src_x, src_y, region.w, region.h, key);
        if (&reg_page == &scratch_region_)
            release_scratch_region();
    }
#elif REGML_GLMODERN
    if (glmodern::gl_gpu_cached_image(region.w, region.h, 0, 0, 0, 0, 0, 0xffffff, 1.0, key))
        return;
    int source_x = 0, source_y = 0;
    const auto &page = region_pixels(region, source_x, source_y);
    if (page.pixels.empty())
        return;
    glmodern::gl_gpu_image(page.pixels, page.width, source_x, source_y,
                           region.w, region.h, 0, 0, 0, 0, 0, 0xffffff, 1.0, key);
#elif REGML_GX2
    (void)key;
    const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                          (static_cast<std::uint32_t>(region.page) + 1U);
    if (gx2::gx2_gpu_has_cached_image(page_key))
        return;
    const auto &page = load_page(region.page);
    if (page.width > 0 && page.height > 0 && !page.pixels.empty())
        gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page.width, page.height, page_key);
#endif
#else
    (void)id;
    (void)frame;
#endif
}
bool GameAssets::prefetch_texture_group(std::string_view name) {
    if (!package_.texture_group_exists(name))
        return false;
    const auto page_ids = package_.texture_group_pages(name);
#if REGML_WII || REGML_DSI || REGML_GX2
    for (const auto page_id : page_ids) {
        if (page_id >= pages_.size())
            throw Error(ErrorKind::malformed, "texture group references an invalid page");
        const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                              (static_cast<std::uint32_t>(page_id) + 1U);
#if REGML_WII
        int page_w = 0, page_h = 0;
        (void)ensure_wii_gpu_page(static_cast<int>(page_id), page_key, page_w, page_h);
#elif REGML_DSI
        int page_w = 0, page_h = 0;
        (void)ensure_dsi_gpu_page(static_cast<int>(page_id), page_key, page_w, page_h);
#else
        if (gx2::gx2_gpu_has_cached_image(page_key))
            continue;
        const auto &page = load_page(static_cast<int>(page_id));
        if (page.width > 0 && page.height > 0 && !page.pixels.empty())
            gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page.width, page.height, page_key);
#endif
    }
    return true;
#else
    if constexpr (page_cache_limit_ != 0)
        return true;
    for (const auto page_id : page_ids) {
        if (page_id >= pages_.size())
            throw Error(ErrorKind::malformed, "texture group references an invalid page");
        (void)load_page(static_cast<int>(page_id));
    }
    return true;
#endif
}
void GameAssets::flush_texture_group(std::string_view name) {
    for (const auto page_id : package_.texture_group_pages(name)) {
        if (page_id >= pages_.size())
            continue;
        if ((scratch_page_id_ == static_cast<int>(page_id)) ||
            (scratch_region_valid_ && scratch_region_key_[0] == static_cast<int>(page_id)))
            release_scratch_page();
        auto &page = pages_[page_id];
        if (!page.generated && !page.pixels.empty()) {
            const auto bytes = page.pixels.capacity() * sizeof(std::uint32_t);
            page_cache_bytes_ = page_cache_bytes_ >= bytes ? page_cache_bytes_ - bytes : 0;
            std::vector<std::uint32_t>().swap(page.pixels);
        }
        for (auto it = region_cache_.begin(); it != region_cache_.end();) {
            if (it->first[0] == static_cast<int>(page_id)) {
                const auto bytes = it->second.pixels.capacity() * sizeof(std::uint32_t);
                region_cache_bytes_ = region_cache_bytes_ >= bytes ? region_cache_bytes_ - bytes : 0;
                it = region_cache_.erase(it);
            } else {
                ++it;
            }
        }
    }
}
void GameAssets::draw_background(Canvas &canvas, int id, double x, double y) {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size())
        throw Error(ErrorKind::vm, "background ID out of range");
    const auto ptr = backgrounds_[static_cast<std::size_t>(id)];
    if (!ptr)
        return;
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return;
    const auto &r = *region;
    blit(canvas, r, x + r.tx, y + r.ty, 1, 1, 0, 0xffffff, 1);
}
void GameAssets::draw_background_stretched(
    Canvas &canvas, int id, double x, double y, double width, double height) {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size())
        throw Error(ErrorKind::vm, "background ID out of range");
    const auto ptr = backgrounds_[static_cast<std::size_t>(id)];
    if (!ptr)
        return;
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return;
    const auto &r = *region;
    if (r.tw > 0 && r.th > 0)
        blit(canvas, r, x, y, width / r.tw, height / r.th, 0, 0xffffff, 1);
}
void GameAssets::draw_background_part_ext(Canvas &canvas,
                                          int id,
                                          double left,
                                          double top,
                                          double width,
                                          double height,
                                          double x,
                                          double y,
                                          double sx,
                                          double sy,
                                          unsigned color,
                                          double alpha) {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size())
        throw Error(ErrorKind::vm, "background ID out of range");
    const auto ptr = backgrounds_[static_cast<std::size_t>(id)];
    if (!ptr)
        return;
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return;
    const auto &r = *region;
    const double l = std::max(0.0, left), t = std::max(0.0, top);
    const double rr = std::min(static_cast<double>(r.tw), left + width),
                 bb = std::min(static_cast<double>(r.th), top + height);
    if (rr <= l || bb <= t)
        return;
    const int ix = static_cast<int>(std::floor(l)), iy = static_cast<int>(std::floor(t));
    const int ir = static_cast<int>(std::ceil(rr)), ib = static_cast<int>(std::ceil(bb));
    Region crop{r.x + static_cast<int>(ix * r.w / r.tw),
                r.y + static_cast<int>(iy * r.h / r.th),
                static_cast<int>((ir - ix) * r.w / r.tw),
                static_cast<int>((ib - iy) * r.h / r.th),
                0,
                0,
                ir - ix,
                ib - iy,
                r.page};
    crop.alpha_mode = r.alpha_mode;
    blit(canvas, crop, x + ix * sx, y + iy * sy, sx, sy, 0, color, alpha);
}
#if REGML_DSI
namespace {
// The texels of one region on their way from the texpack to VRAM: freed after the upload
// when large, so the biggest texture read does not hold its size of heap from then on.
void trim_dsi_staging(std::vector<std::uint16_t> &buffer) noexcept {
    if (buffer.capacity() > 16U * 1024U)
        std::vector<std::uint16_t>().swap(buffer);
}
// Key of a tile's cut of an atlas page in the GPU texture cache. Pages packed with
// --max-dim 2048 need 11 bits for x and y; cuts are at most 512 wide and high.
[[nodiscard]] constexpr bool dsi_cut_key_fits(int page, int x, int y, int w, int h) noexcept {
    return page >= 0 && page < 4096 && x >= 0 && x < 2048 && y >= 0 && y < 2048 && w > 0 && w < 1024 && h > 0 &&
           h < 1024;
}
[[nodiscard]] constexpr std::uint64_t
dsi_cut_key(std::uint32_t generation, int page, int x, int y, int w, int h) noexcept {
    return (static_cast<std::uint64_t>(generation & 0xFFU) << 56) | (1ULL << 54) |
           (static_cast<std::uint64_t>(page & 0xFFF) << 42) | (static_cast<std::uint64_t>(x & 0x7FF) << 31) |
           (static_cast<std::uint64_t>(y & 0x7FF) << 20) | (static_cast<std::uint64_t>(w & 0x3FF) << 10) |
           static_cast<std::uint64_t>(h & 0x3FF);
}
} // namespace
// Room to vertex units as room * a + b (16.16), for the integer draw paths.
bool GameAssets::ensure_dsi_fast_view(const Canvas &canvas) {
    const double scale = canvas.render_scale();
    const auto scale_bits = std::bit_cast<std::uint64_t>(scale);
    if (dsi_fast_view_generation_ != view_generation_ || dsi_fast_scale_bits_ != scale_bits) {
        dsi_fast_view_generation_ = view_generation_;
        dsi_fast_scale_bits_ = scale_bits;
        // v16 = ((room - view) * view_scale + port) * render_scale * 32, as room * a + b.
        constexpr double unit = 32.0 * 65536.0;
        const double ax = view_sx_ * scale * unit, ay = view_sy_ * scale * unit;
        const double bx = (port_x_ - view_x_ * view_sx_) * scale * unit;
        const double by = (port_y_ - view_y_ * view_sy_) * scale * unit;
        constexpr double limit = 1e15;
        dsi_fast_view_usable_ = std::isfinite(ax) && std::isfinite(ay) && std::isfinite(bx) &&
                                std::isfinite(by) && std::fabs(ax) < limit && std::fabs(ay) < limit &&
                                std::fabs(bx) < limit && std::fabs(by) < limit && ax > 0 && ay > 0;
        if (dsi_fast_view_usable_) {
            dsi_fast_ax_ = std::llround(ax);
            dsi_fast_ay_ = std::llround(ay);
            dsi_fast_bx_ = std::llround(bx);
            dsi_fast_by_ = std::llround(by);
        }
    }
    return dsi_fast_view_usable_;
}
bool GameAssets::draw_circle_dsi_fast(Canvas &canvas, double x, double y, double radius) {
    // What draw_circle -> Canvas::circle -> dsi_gpu_circle does for a filled circle with an
    // even view scale, in integers once the position is in 16.16.
    if (!canvas.gpu_target() || canvas.coordinate_scale() != canvas.render_scale() ||
        (dsi_battle_routing && dsi_battle_on()) || !ensure_dsi_fast_view(canvas) || dsi_fast_ax_ != dsi_fast_ay_)
        return false;
    constexpr double limit = 1 << 20;
    if (!(x > -limit && x < limit && y > -limit && y < limit && radius >= 0 && radius < 4096))
        return false;
    const auto to_fixed = [](double v) {
        const double scaled = v * 65536.0;
        return static_cast<std::int64_t>(scaled >= 0 ? scaled + 0.5 : scaled - 0.5);
    };
    const std::int64_t xf = to_fixed(x), yf = to_fixed(y), rf = to_fixed(radius);
    const auto to_v16 = [](std::int64_t fixed) { return (fixed + 0x8000) >> 16; };
    const std::int64_t cx = to_v16(((xf * dsi_fast_ax_) >> 16) + dsi_fast_bx_);
    const std::int64_t cy = to_v16(((yf * dsi_fast_ay_) >> 16) + dsi_fast_by_);
    const std::int64_t r = to_v16((rf * dsi_fast_ax_) >> 16);
    if (r <= 0)
        return true;
    // Canvas::circle draws nothing wholly outside the canvas.
    int vw = 0, vh = 0;
    dsi_gpu_viewport(vw, vh);
    const std::int64_t max_x = static_cast<std::int64_t>(vw) * 32, max_y = static_cast<std::int64_t>(vh) * 32;
    if (cx + r < 0 || cx - r > max_x || cy + r < 0 || cy - r > max_y)
        return true;
    if (cx < -65536 || cx > 65536 || cy < -65536 || cy > 65536 || r > 32767)
        return false;
    dsi_gpu_circle_v16(static_cast<std::int32_t>(cx), static_cast<std::int32_t>(cy), static_cast<std::int32_t>(r),
                       false, (static_cast<std::uint32_t>(canvas.draw_alpha()) << 24) | canvas.draw_rgb());
    return true;
}
namespace {
// round(v * 65536), halves away from zero, as the double sum "v * 65536 + 0.5" then truncation
// gives for 2^-16 <= |v| < 2^20; false outside that range.
[[gnu::always_inline]] inline bool fixed16_from_double(double v, std::int64_t &out) {
    const auto bits = std::bit_cast<std::uint64_t>(v);
    const int e = static_cast<int>((bits >> 52) & 0x7ff);
    if (e < 1023 - 16 || e >= 1023 + 20)
        return false;
    const std::uint64_t m = (bits & ((std::uint64_t{1} << 52) - 1)) | (std::uint64_t{1} << 52);
    const int shift = 1059 - e; // 17..52
    const auto q = static_cast<std::int64_t>((m + (std::uint64_t{1} << (shift - 1))) >> shift);
    out = (bits >> 63) ? -q : q;
    return true;
}
} // namespace
// ARM code: the 64-bit multiplies are single instructions there, library calls in Thumb.
__attribute__((target("arm"))) bool GameAssets::draw_circles_dsi_fast(Canvas &canvas, const double *xs, const double *ys, std::size_t count,
                                       double radius) {
    if (!canvas.gpu_target() || canvas.coordinate_scale() != canvas.render_scale() ||
        (dsi_battle_routing && dsi_battle_on()) || !ensure_dsi_fast_view(canvas) || dsi_fast_ax_ != dsi_fast_ay_)
        return false;
    if (!(radius >= 0 && radius < 4096))
        return false;
    // -2^20 < v < 2^20 (NaN fails), from the bits.
    constexpr std::uint64_t magnitude = 0x7fffffffffffffffULL, limit_bits = 0x4130000000000000ULL;
    for (std::size_t i = 0; i < count; ++i)
        if ((std::bit_cast<std::uint64_t>(xs[i]) & magnitude) >= limit_bits ||
            (std::bit_cast<std::uint64_t>(ys[i]) & magnitude) >= limit_bits)
            return false;
    const auto to_fixed = [](double v) {
        std::int64_t fixed = 0;
        if (fixed16_from_double(v, fixed))
            return fixed;
        const double scaled = v * 65536.0;
        return static_cast<std::int64_t>(scaled >= 0 ? scaled + 0.5 : scaled - 0.5);
    };
    const auto to_v16 = [](std::int64_t fixed) { return (fixed + 0x8000) >> 16; };
    const std::int64_t r = to_v16((to_fixed(radius) * dsi_fast_ax_) >> 16);
    if (r <= 0)
        return true;
    int vw = 0, vh = 0;
    dsi_gpu_viewport(vw, vh);
    const std::int64_t max_x = static_cast<std::int64_t>(vw) * 32, max_y = static_cast<std::int64_t>(vh) * 32;
    const std::uint32_t rgba = (static_cast<std::uint32_t>(canvas.draw_alpha()) << 24) | canvas.draw_rgb();
    // Range checks first, so a circle the slow path must draw is found before any is drawn.
    std::int32_t cxs[64], cys[64];
    std::uint64_t drawn = 0;
    if (count > 64 || r > 32767)
        return false;
    for (std::size_t i = 0; i < count; ++i) {
        const std::int64_t cx = to_v16(((to_fixed(xs[i]) * dsi_fast_ax_) >> 16) + dsi_fast_bx_);
        const std::int64_t cy = to_v16(((to_fixed(ys[i]) * dsi_fast_ay_) >> 16) + dsi_fast_by_);
        if (cx + r < 0 || cx - r > max_x || cy + r < 0 || cy - r > max_y)
            continue;
        if (cx < -65536 || cx > 65536 || cy < -65536 || cy > 65536)
            return false;
        cxs[i] = static_cast<std::int32_t>(cx);
        cys[i] = static_cast<std::int32_t>(cy);
        drawn |= std::uint64_t{1} << i;
    }
    std::size_t kept = 0;
    for (std::size_t i = 0; i < count; ++i)
        if (drawn >> i & 1) {
            cxs[kept] = cxs[i];
            cys[kept++] = cys[i];
        }
    dsi_gpu_circles_v16(cxs, cys, kept, static_cast<std::int32_t>(r), rgba);
    return true;
}
// draw_sprite without rotation in integers: what a sprite's scale gives (its offset and size, the
// texture's key) is kept, and each draw then costs a few multiplies where blit made some thirty
// double operations (25 us; Waterfall's rain and waterfalls draw 365 sprites a frame).
// 1 when done (or off the screen), 0 when the texture is not cached, -1 for the general path.
__attribute__((target("arm"))) int GameAssets::draw_sprite_dsi_fast(Canvas &canvas, const Region &r, std::uint32_t region_index,
                                                                   int origin_x, int origin_y, double x, double y, double sx,
                                                                   double sy, unsigned color, double alpha) {
    if (!canvas.gpu_target() || dsi_battle_on() || dsi_battle_routing || !ensure_dsi_fast_view(canvas))
        return -1;
    struct Memo {
        std::uint32_t region = ~0u, generation = 0, view_generation = 0;
        int origin_x = 0, origin_y = 0;
        std::uint64_t sx = 0, sy = 0;
        std::int64_t ox = 0, oy = 0, w = 0, h = 0; // room units, 16.16
        double shown_w = 0, shown_h = 0;
        bool usable = false;
        DsiImageHandle image;
    };
    static std::array<Memo, 64> memos;
    const auto sx_bits = std::bit_cast<std::uint64_t>(sx), sy_bits = std::bit_cast<std::uint64_t>(sy);
    auto &m = memos[(region_index ^ static_cast<std::uint32_t>(sx_bits >> 47) ^ static_cast<std::uint32_t>(sy_bits >> 49)) & 63u];
    if (m.region != region_index || m.sx != sx_bits || m.sy != sy_bits || m.origin_x != origin_x ||
        m.origin_y != origin_y || m.generation != cache_generation_) {
        m.region = region_index;
        m.generation = cache_generation_;
        m.sx = sx_bits;
        m.sy = sy_bits;
        m.origin_x = origin_x;
        m.origin_y = origin_y;
        m.view_generation = view_generation_ - 1;
        const double ox = (r.tx - origin_x) * sx * 65536.0, oy = (r.ty - origin_y) * sy * 65536.0;
        const double w = r.tw * sx * 65536.0, h = r.th * sy * 65536.0;
        constexpr double limit = 65536.0 * 16384.0;
        m.usable = sx != 0 && sy != 0 && r.w > 0 && r.h > 0 && std::fabs(ox) < limit && std::fabs(oy) < limit &&
                   std::fabs(w) < limit && std::fabs(h) < limit;
        if (m.usable) {
            m.ox = std::llround(ox);
            m.oy = std::llround(oy);
            m.w = std::llround(w);
            m.h = std::llround(h);
        }
        m.image = DsiImageHandle{};
        m.image.key = image_cache_key(r);
    }
    if (!m.usable)
        return -1;
    std::uint32_t alpha8 = 255;
    if (alpha != 1.0) {
        if (!(alpha > 0))
            return 1;
        std::int64_t fixed = 0;
        if (alpha < 1.0) {
            if (!fixed16_from_double(alpha, fixed))
                return 1; // under 2^-16
            alpha8 = (static_cast<std::uint32_t>(fixed) * 255u + 0x8000u) >> 16;
        }
    }
    const auto to_fixed = [](double v, std::int64_t &out) {
        if (fixed16_from_double(v, out))
            return true;
        out = 0;
        return std::fabs(v) < 1.0 / 65536.0; // as good as 0
    };
    std::int64_t xf = 0, yf = 0;
    if (!to_fixed(x, xf) || !to_fixed(y, yf))
        return -1;
    xf += m.ox;
    yf += m.oy;
    // Both edges from room positions, so a tile's right edge is its neighbour's left one exactly.
    const auto edge = [](std::int64_t room, std::int64_t a, std::int64_t b) {
        return (((room * a) >> 16) + b + 0x8000) >> 16;
    };
    const std::int64_t x0 = edge(xf, dsi_fast_ax_, dsi_fast_bx_), x1 = edge(xf + m.w, dsi_fast_ax_, dsi_fast_bx_);
    const std::int64_t y0 = edge(yf, dsi_fast_ay_, dsi_fast_by_), y1 = edge(yf + m.h, dsi_fast_ay_, dsi_fast_by_);
    const std::int64_t max_x = static_cast<std::int64_t>(canvas.width()) * 32,
                       max_y = static_cast<std::int64_t>(canvas.height()) * 32;
    if (std::max(x0, x1) <= 0 || std::max(y0, y1) <= 0 || std::min(x0, x1) >= max_x || std::min(y0, y1) >= max_y)
        return 1;
    if (std::min(x0, x1) < -32736 || std::max(x0, x1) > 32736 || std::min(y0, y1) < -32736 || std::max(y0, y1) > 32736)
        return -1;
    if (m.view_generation != view_generation_) {
        m.view_generation = view_generation_;
        m.shown_w = r.tw * sx * view_sx_ * canvas.render_scale();
        m.shown_h = r.th * sy * view_sy_ * canvas.render_scale();
    }
    const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
    return dsi_gpu_image_v16(m.image, static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x1),
                             static_cast<int>(y1), m.shown_w, m.shown_h, tint, alpha8)
               ? 1
               : 0;
}
// The same for a turned sprite: its corners in integers, from the angle's kept sine and cosine
// (blit took about 90 us; Omega Flowey's pipes and bullets are 130 turned draws a frame).
__attribute__((target("arm"))) int GameAssets::draw_sprite_dsi_turned(Canvas &canvas, const Region &r, std::uint32_t region_index,
                                                                     int origin_x, int origin_y, double x, double y, double sx,
                                                                     double sy, double angle, unsigned color, double alpha) {
    if (!canvas.gpu_target() || dsi_battle_on() || dsi_battle_routing || r.w <= 0 || r.h <= 0 || !ensure_dsi_fast_view(canvas))
        return -1;
    std::uint32_t alpha8 = 255;
    if (alpha != 1.0) {
        if (!(alpha > 0))
            return 1;
        std::int64_t fixed = 0;
        if (alpha < 1.0) {
            if (!fixed16_from_double(alpha, fixed))
                return 1;
            alpha8 = (static_cast<std::uint32_t>(fixed) * 255u + 0x8000u) >> 16;
        }
    }
    const auto to_fixed = [](double v, std::int64_t &out) {
        if (fixed16_from_double(v, out))
            return true;
        out = 0;
        return std::fabs(v) < 1.0 / 65536.0;
    };
    std::int64_t xf = 0, yf = 0, sxf = 0, syf = 0;
    constexpr std::int64_t room_limit = std::int64_t{1} << 32, scale_limit = 64 << 16;
    if (!to_fixed(x, xf) || !to_fixed(y, yf) || !to_fixed(sx, sxf) || !to_fixed(sy, syf) || xf > room_limit || xf < -room_limit ||
        yf > room_limit || yf < -room_limit || sxf > scale_limit || sxf < -scale_limit || syf > scale_limit || syf < -scale_limit ||
        sxf == 0 || syf == 0)
        return -1;
    const std::int64_t ox = (r.tx - origin_x) * sxf, oy = (r.ty - origin_y) * syf, w = r.tw * sxf, h = r.th * syf;
    { // out of the canvas whichever way it is turned: no farther from its origin than this
        const auto far = [](std::int64_t v) { return v < 0 ? -v : v; };
        const std::int64_t reach = std::max(far(ox), far(ox + w)) + std::max(far(oy), far(oy + h));
        if (reach < room_limit) {
            const std::int64_t across = (reach * far(dsi_fast_ax_)) >> 16, down = (reach * far(dsi_fast_ay_)) >> 16,
                               at_x = ((xf * dsi_fast_ax_) >> 16) + dsi_fast_bx_, at_y = ((yf * dsi_fast_ay_) >> 16) + dsi_fast_by_;
            if (((at_x + across) >> 16) < -1 || ((at_y + down) >> 16) < -1 || ((at_x - across) >> 16) > canvas.width() * 32 + 1 ||
                ((at_y - down) >> 16) > canvas.height() * 32 + 1)
                return 1;
        }
    }
    const DsiTurn &turn = dsi_turn(angle);
    const std::int64_t c = turn.ic, s = turn.is;
    const auto across = [&](std::int64_t dx, std::int64_t dy) { return (((dx * c + dy * s) >> 20) * dsi_fast_ax_) >> 16; };
    const auto down = [&](std::int64_t dx, std::int64_t dy) { return (((dy * c - dx * s) >> 20) * dsi_fast_ay_) >> 16; };
    const std::int64_t left = ((xf * dsi_fast_ax_) >> 16) + dsi_fast_bx_ + across(ox, oy) + 0x8000,
                       top = ((yf * dsi_fast_ay_) >> 16) + dsi_fast_by_ + down(ox, oy) + 0x8000;
    const std::int64_t wx = across(w, 0), wy = down(w, 0), hx = across(0, h), hy = down(0, h);
    const std::array<std::int32_t, 4> cx{static_cast<std::int32_t>(left >> 16), static_cast<std::int32_t>((left + wx) >> 16),
                                         static_cast<std::int32_t>((left + wx + hx) >> 16), static_cast<std::int32_t>((left + hx) >> 16)},
        cy{static_cast<std::int32_t>(top >> 16), static_cast<std::int32_t>((top + wy) >> 16),
           static_cast<std::int32_t>((top + wy + hy) >> 16), static_cast<std::int32_t>((top + hy) >> 16)};
    const auto [x0, x1] = std::minmax({cx[0], cx[1], cx[2], cx[3]});
    const auto [y0, y1] = std::minmax({cy[0], cy[1], cy[2], cy[3]});
    if (x1 <= 0 || y1 <= 0 || x0 >= canvas.width() * 32 || y0 >= canvas.height() * 32)
        return 1;
    if (x0 < -32736 || x1 > 32736 || y0 < -32736 || y1 > 32736)
        return -1;
    struct Memo {
        std::uint32_t region = ~0u, generation = 0;
        DsiImageHandle image;
    };
    static std::array<Memo, 32> memos;
    auto &m = memos[region_index & 31u];
    if (m.region != region_index || m.generation != cache_generation_) {
        m.region = region_index;
        m.generation = cache_generation_;
        m.image = DsiImageHandle{};
        m.image.key = image_cache_key(r);
    }
    double shown_w = 0, shown_h = 0;
    if (dsi_gpu_wants_size(m.image)) {
        shown_w = r.tw * sx * view_sx_ * canvas.render_scale();
        shown_h = r.th * sy * view_sy_ * canvas.render_scale();
    }
    std::array<std::int16_t, 4> xs, ys;
    for (std::size_t k = 0; k < 4; ++k) {
        xs[k] = static_cast<std::int16_t>(cx[k]);
        ys[k] = static_cast<std::int16_t>(cy[k]);
    }
    const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
    return dsi_gpu_image_turned_v16(m.image, xs, ys, shown_w, shown_h, tint, alpha8) ? 1 : 0;
}
bool GameAssets::draw_tile_dsi_fast(Canvas &canvas,
                                    DsiTileFast &fast,
                                    int id,
                                    int source_x,
                                    int source_y,
                                    int width,
                                    int height,
                                    int x,
                                    int y,
                                    std::uint32_t tile_data) {
    constexpr std::uint32_t mirror_mask = 1U << 28;
    constexpr std::uint32_t flip_mask = 1U << 29;
    constexpr std::uint32_t rotate_mask = 1U << 30;
    if (!canvas.gpu_target() || (tile_data & rotate_mask))
        return false;
    if (fast.generation != cache_generation_ + 1 || fast.id != id || fast.source_x != source_x ||
        fast.source_y != source_y || fast.width != width || fast.height != height) {
        fast.generation = cache_generation_ + 1;
        fast.id = id;
        fast.source_x = source_x;
        fast.source_y = source_y;
        fast.width = width;
        fast.height = height;
        fast.usable = false;
        if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size() || width <= 0 || height <= 0)
            return false;
        if (!backgrounds_[static_cast<std::size_t>(id)])
            return false;
        const auto *region = background_regions_[static_cast<std::size_t>(id)];
        if (!region)
            return false;
        const auto &r = *region;
        // Only whole tiles inside the region: draw_tile handles the rest.
        if (source_x < r.tx || source_y < r.ty || source_x + width > r.tx + r.tw ||
            source_y + height > r.ty + r.th || r.page < 0 || static_cast<std::size_t>(r.page) >= pages_.size())
            return false;
        const int cut_x = r.tw > 0 ? r.x + (source_x - r.tx) * r.w / r.tw : r.x + (source_x - r.tx);
        const int cut_y = r.th > 0 ? r.y + (source_y - r.ty) * r.h / r.th : r.y + (source_y - r.ty);
        const int cut_w = r.tw > 0 ? std::max(1, width * r.w / r.tw) : width;
        const int cut_h = r.th > 0 ? std::max(1, height * r.h / r.th) : height;
        const int page_w = pages_[static_cast<std::size_t>(r.page)].width;
        const int page_h = pages_[static_cast<std::size_t>(r.page)].height;
        const bool allow_cut_cache =
            cut_w > 0 && cut_h > 0 &&
            ((cut_w <= 256 && cut_h <= 256) ||
             ((page_w > 512 || page_h > 512) && cut_w <= 512 && cut_h <= 512));
        if (!allow_cut_cache)
            return false;
        // The same key draw_tile uses, so both paths share one texture.
        if (!dsi_cut_key_fits(r.page, cut_x, cut_y, cut_w, cut_h))
            return false;
        fast.cut_key = dsi_cut_key(cache_generation_, r.page, cut_x, cut_y, cut_w, cut_h);
        fast.usable = true;
    }
    if (!fast.usable || !ensure_dsi_fast_view(canvas))
        return false;
    constexpr std::int64_t room_limit = 1 << 20;
    if (x < -room_limit || x > room_limit || y < -room_limit || y > room_limit)
        return false;
    const auto to_v16 = [](std::int64_t fixed) { return (fixed + 0x8000) >> 16; };
    const auto x0 = to_v16(x * dsi_fast_ax_ + dsi_fast_bx_);
    const auto x1 = to_v16(static_cast<std::int64_t>(x + width) * dsi_fast_ax_ + dsi_fast_bx_);
    const auto y0 = to_v16(y * dsi_fast_ay_ + dsi_fast_by_);
    const auto y1 = to_v16(static_cast<std::int64_t>(y + height) * dsi_fast_ay_ + dsi_fast_by_);
    if (x0 < -32768 || x1 > 32767 || y0 < -32768 || y1 > 32767)
        return false;
    return dsi_gpu_cached_quad_v16(fast.cut_key, static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x1),
                                   static_cast<int>(y1), (tile_data & mirror_mask) != 0,
                                   (tile_data & flip_mask) != 0);
}
#endif
void GameAssets::draw_tile(Canvas &canvas,
                           int id,
                           int source_x,
                           int source_y,
                           int width,
                           int height,
                           double x,
                           double y,
                           double sx,
                           double sy,
                           unsigned color,
                           std::uint32_t tile_data) {
    if (id < 0 || static_cast<std::size_t>(id) >= backgrounds_.size())
        throw Error(ErrorKind::vm, "tile background ID out of range");
    const auto ptr = backgrounds_[static_cast<std::size_t>(id)];
    if (!ptr)
        return;
    const auto *region = background_regions_[static_cast<std::size_t>(id)];
    if (!region)
        return;
    const auto &r = *region;
    const int left = std::max(source_x, r.tx), top = std::max(source_y, r.ty),
              right = std::min(source_x + width, r.tx + r.tw),
              bottom = std::min(source_y + height, r.ty + r.th);
    if (right <= left || bottom <= top)
        return;
    const int cut_x = r.tw > 0 ? r.x + (left - r.tx) * r.w / r.tw : r.x + (left - r.tx);
    const int cut_y = r.th > 0 ? r.y + (top - r.ty) * r.h / r.th : r.y + (top - r.ty);
    const int cut_w = r.tw > 0 ? std::max(1, (right - left) * r.w / r.tw) : (right - left);
    const int cut_h = r.th > 0 ? std::max(1, (bottom - top) * r.h / r.th) : (bottom - top);
    Region cut{cut_x, cut_y, cut_w, cut_h, 0, 0, right - left, bottom - top, r.page};
    cut.alpha_mode = r.alpha_mode;
    const auto draw_x = x + (left - source_x) * sx;
    const auto draw_y = y + (top - source_y) * sy;
    constexpr std::uint32_t mirror_mask = 1U << 28;
    constexpr std::uint32_t flip_mask = 1U << 29;
    constexpr std::uint32_t rotate_mask = 1U << 30;
    const auto transform = tile_data & (mirror_mask | flip_mask | rotate_mask);
#if REGML_WII || REGML_DSI || REGML_GX2
    if (canvas.gpu_target() && !(transform & rotate_mask) && r.page >= 0 &&
        static_cast<std::size_t>(r.page) < pages_.size()) {
        if ((color >> 24) == 0 || sx == 0 || sy == 0)
            return;
        const double scale = canvas.render_scale();
        const double dest_x = ((draw_x - view_x_) * view_sx_ + port_x_) * scale;
        const double dest_y = ((draw_y - view_y_) * view_sy_ + port_y_) * scale;
        const double dest_w = static_cast<double>(cut.tw) * sx * view_sx_ * scale;
        const double dest_h = static_cast<double>(cut.th) * sy * view_sy_ * scale;
        if (dest_w == 0 || dest_h == 0)
            return;
        const double right_x = dest_x + dest_w, bottom_y = dest_y + dest_h;
        if (std::max(dest_x, right_x) <= 0 || std::max(dest_y, bottom_y) <= 0 ||
            std::min(dest_x, right_x) >= canvas.width() || std::min(dest_y, bottom_y) >= canvas.height())
            return;
        const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                              (static_cast<std::uint32_t>(r.page) + 1U);
        int page_w = pages_[static_cast<std::size_t>(r.page)].width;
        int page_h = pages_[static_cast<std::size_t>(r.page)].height;
#if REGML_WII
        const bool cached = ensure_wii_gpu_page(r.page, page_key, page_w, page_h);
#elif REGML_DSI
        const bool allow_cut_cache =
            cut.w > 0 && cut.h > 0 &&
            ((cut.w <= 256 && cut.h <= 256) ||
             ((page_w > 512 || page_h > 512) && cut.w <= 512 && cut.h <= 512)) &&
            dsi_cut_key_fits(r.page, cut.x, cut.y, cut.w, cut.h);
        if (allow_cut_cache) {
            const std::uint64_t cut_key = dsi_cut_key(cache_generation_, r.page, cut.x, cut.y, cut.w, cut.h);
            if (!dsi_gpu_has_cached_image(cut_key)) {
                if (read_dsi_texpack_region_rgb5a1(r.page, cut.x, cut.y, cut.w, cut.h, dsi_sub_pixels_u16_)) {
                    dsi_gpu_preload_rgb5a1(dsi_sub_pixels_u16_, cut.w, cut.h, cut_key);
                    trim_dsi_staging(dsi_sub_pixels_u16_);
                } else {
                    const auto &page = load_page(r.page);
                    if (!page.pixels.empty() && page.width > 0 && page.height > 0) {
                        dsi_gpu_preload_image(page.pixels, page.width, cut.x, cut.y, cut.w, cut.h, cut_key);
                    }
                }
            }
            if (dsi_gpu_has_cached_image(cut_key)) {
                float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
                if (transform & mirror_mask) std::swap(u0, u1);
                if (transform & flip_mask) std::swap(v0, v1);
                const unsigned rgb = color & 0xffffffU;
                const unsigned tint = ((rgb & 0xff) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 0xff);
                const double alpha = static_cast<double>(color >> 24) / 255.0;
                if (dsi_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h,
                                             u0, v0, u1, v1, tint, alpha, cut_key)) {
                    return;
                }
            }
        }
        const bool cached = ensure_dsi_gpu_page(r.page, page_key, page_w, page_h);
#else
        bool cached = gx2::gx2_gpu_has_cached_image(page_key);
        if (!cached || page_w <= 0 || page_h <= 0) {
            const auto &page = load_page(r.page);
            page_w = page.width;
            page_h = page.height;
            if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
                gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
                cached = true;
            }
        }
#endif
        if (page_w > 0 && page_h > 0 && cached) {
            const float inv_w = 1.0f / static_cast<float>(page_w);
            const float inv_h = 1.0f / static_cast<float>(page_h);
            constexpr float kTexelInset = 0.01f;
            float u0 = (static_cast<float>(cut.x) + kTexelInset) * inv_w;
            float v0 = (static_cast<float>(cut.y) + kTexelInset) * inv_h;
            float u1 = (static_cast<float>(cut.x + cut.w) - kTexelInset) * inv_w;
            float v1 = (static_cast<float>(cut.y + cut.h) - kTexelInset) * inv_h;
            if (transform & mirror_mask) std::swap(u0, u1);
            if (transform & flip_mask) std::swap(v0, v1);
            const unsigned rgb = color & 0xffffffU;
            const unsigned tint = ((rgb & 0xff) << 16) | (rgb & 0xff00) | ((rgb >> 16) & 0xff);
            const double alpha = static_cast<double>(color >> 24) / 255.0;
#if REGML_WII
            if (wii_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h,
                                         u0, v0, u1, v1, tint, alpha, page_key)) {
                return;
            }
#elif REGML_DSI
            if (dsi_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h,
                                         u0, v0, u1, v1, tint, alpha, page_key)) {
                return;
            }
#else
            if (gx2::gx2_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h,
                                              u0, v0, u1, v1, tint, alpha, page_key)) {
                return;
            }
#endif
        }
    }
#endif
    if (!transform) {
        blit(canvas, cut, draw_x, draw_y, sx, sy, 0, color & 0xffffff,
             static_cast<double>(color >> 24) / 255);
        return;
    }
    if (canvas.gpu_target() && !(transform & rotate_mask)) {
        const bool mirror_x = (transform & mirror_mask) != 0;
        const bool flip_y = (transform & flip_mask) != 0;
        const double tile_w = (right - left) * sx;
        const double tile_h = (bottom - top) * sy;
        blit(canvas, cut, mirror_x ? draw_x + tile_w : draw_x, flip_y ? draw_y + tile_h : draw_y,
             mirror_x ? -sx : sx, flip_y ? -sy : sy, 0, color & 0xffffff,
             static_cast<double>(color >> 24) / 255);
        return;
    }

    double target_x = (draw_x - view_x_) * view_sx_ + port_x_;
    double target_y = (draw_y - view_y_) * view_sy_ + port_y_;
    double target_w = (right - left) * sx * view_sx_;
    double target_h = (bottom - top) * sy * view_sy_;
    bool mirror = (transform & mirror_mask) != 0;
    bool flip = (transform & flip_mask) != 0;
    if (target_w < 0) {
        target_x += target_w;
        target_w = -target_w;
        mirror = !mirror;
    }
    if (target_h < 0) {
        target_y += target_h;
        target_h = -target_h;
        flip = !flip;
    }
    const auto render_scale = canvas.render_scale();
    target_x *= render_scale;
    target_y *= render_scale;
    target_w *= render_scale;
    target_h *= render_scale;
    if (target_w <= 0 || target_h <= 0)
        return;

    const int dest_left =
        static_cast<int>(std::clamp(std::ceil(target_x - 0.5), 0.0, static_cast<double>(canvas.width())));
    const int dest_top =
        static_cast<int>(std::clamp(std::ceil(target_y - 0.5), 0.0, static_cast<double>(canvas.height())));
    const int dest_right = static_cast<int>(
        std::clamp(std::ceil(target_x + target_w - 0.5), 0.0, static_cast<double>(canvas.width())));
    const int dest_bottom = static_cast<int>(
        std::clamp(std::ceil(target_y + target_h - 0.5), 0.0, static_cast<double>(canvas.height())));
    if (dest_left >= dest_right || dest_top >= dest_bottom)
        return;

    int page_x = 0, page_y = 0;
    const auto &page = region_pixels(cut, page_x, page_y);
    if (page.pixels.empty())
        return;
    const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
    const double alpha = static_cast<double>(color >> 24) / 255;
    for (int dy = dest_top; dy < dest_bottom; ++dy) {
        for (int dx = dest_left; dx < dest_right; ++dx) {
            double u = (dx + 0.5 - target_x) / target_w;
            double v = (dy + 0.5 - target_y) / target_h;
            if (transform & rotate_mask) {
                const auto old_u = u;
                u = v;
                v = 1 - old_u;
            }
            if (flip)
                v = 1 - v;
            if (mirror)
                u = 1 - u;
            const int sample_x = left + static_cast<int>(u * (right - left));
            const int sample_y = top + static_cast<int>(v * (bottom - top));
            if (sample_x < left || sample_x >= right || sample_y < top || sample_y >= bottom)
                continue;
            const int pixel_x = page_x + (sample_x - left) * cut.w / cut.tw;
            const int pixel_y = page_y + (sample_y - top) * cut.h / cut.th;
            const auto rgba = page.pixels[static_cast<std::size_t>(pixel_y) * page.width + pixel_x];
            canvas.rgba_pixel_tinted(dx, dy, rgba, tint, alpha);
        }
    }
}
void GameAssets::view(double x, double y, double sx, double sy, double px, double py) {
    if (!std::isfinite(x + y + sx + sy + px + py))
        throw Error(ErrorKind::vm, "nonfinite view transform");
    view_x_ = x;
    view_y_ = y;
    view_sx_ = sx;
    view_sy_ = sy;
    port_x_ = px;
    port_y_ = py;
    ++view_generation_;
}
std::array<double, 2> GameAssets::transform_point(double x, double y) const noexcept {
    return {(x - view_x_) * view_sx_ + port_x_, (y - view_y_) * view_sy_ + port_y_};
}
void GameAssets::draw_circle(Canvas &canvas, double x, double y, double radius, bool outline) const {
#if REGML_BLOCKSDS
    if (dsi_battle_routing && dsi_battle_on()) {
        dsi_battle_ellipse(x - radius, y - radius, x + radius, y + radius, outline, canvas.draw_rgb(), canvas.draw_alpha() / 255.0);
        return;
    }
#endif
    const auto center = transform_point(x, y);
    const double center_x = center[0], center_y = center[1];
    const double radius_x = std::fabs(radius * view_sx_);
    const double radius_y = std::fabs(radius * view_sy_);
    if (std::fabs(radius_x - radius_y) <= 1e-9)
        canvas.circle(center_x, center_y, radius_x, outline);
    else
        canvas.ellipse(center_x - radius_x, center_y - radius_y, center_x + radius_x, center_y + radius_y,
                       outline);
}
void GameAssets::draw_line(Canvas &canvas, double x1, double y1, double x2, double y2, double width) const {
#if REGML_BLOCKSDS
    if (dsi_battle_routing && dsi_battle_on()) {
        dsi_battle_line(x1, y1, x2, y2, width, canvas.draw_rgb(), canvas.draw_alpha() / 255.0);
        return;
    }
    if (dsi_menu_routing) { // only straight lines in these menus
        dsi_menu_rect(x1, y1, x2, y2, canvas.draw_rgb());
        return;
    }
#endif
    const auto start = transform_point(x1, y1), end = transform_point(x2, y2);
    const double scale = std::sqrt(std::fabs(view_sx_ * view_sy_));
    canvas.line(start[0], start[1], end[0], end[1], width * scale);
}
void GameAssets::draw_triangle(
    Canvas &canvas, double x1, double y1, double x2, double y2, double x3, double y3, bool outline) const {
#if REGML_BLOCKSDS
    if (dsi_battle_routing && dsi_battle_on()) {
        dsi_battle_triangle(x1, y1, x2, y2, x3, y3, outline, canvas.draw_rgb(), canvas.draw_alpha() / 255.0);
        return;
    }
#endif
    const auto first = transform_point(x1, y1), second = transform_point(x2, y2),
               third = transform_point(x3, y3);
    canvas.triangle(first[0], first[1], second[0], second[1], third[0], third[1], outline);
}
void GameAssets::draw_ellipse(
    Canvas &canvas, double x1, double y1, double x2, double y2, bool outline) const {
#if REGML_BLOCKSDS
    if (dsi_battle_routing && dsi_battle_on()) {
        dsi_battle_ellipse(x1, y1, x2, y2, outline, canvas.draw_rgb(), canvas.draw_alpha() / 255.0);
        return;
    }
#endif
    const auto first = transform_point(x1, y1), second = transform_point(x2, y2);
    canvas.ellipse(first[0], first[1], second[0], second[1], outline);
}
void GameAssets::draw_round_rectangle(Canvas &canvas,
                                      double x1,
                                      double y1,
                                      double x2,
                                      double y2,
                                      double radius_x,
                                      double radius_y,
                                      bool outline) const {
    const auto first = transform_point(x1, y1), second = transform_point(x2, y2);
    canvas.round_rectangle(first[0], first[1], second[0], second[1], std::fabs(radius_x * view_sx_),
                           std::fabs(radius_y * view_sy_), outline);
}
void GameAssets::rectangle(Canvas &canvas, double x1, double y1, double x2, double y2, bool outline) const {
#if REGML_BLOCKSDS
    if (dsi_battle_routing && dsi_battle_on()) {
        dsi_battle_rect(x1, y1, x2 + 1, y2 + 1, outline, canvas.draw_rgb(), canvas.draw_alpha() / 255.0);
        return;
    }
    if (dsi_menu_routing && !outline) {
        dsi_menu_rect(x1, y1, x2 + 1, y2 + 1, canvas.draw_rgb());
        if (dsi_menu_cover && y2 >= 239) {
            const auto rgb = canvas.draw_rgb();
            canvas.color(0);
            canvas.rectangle((x1 - view_x_) * view_sx_ + port_x_, (y1 - view_y_) * view_sy_ + port_y_,
                             (x2 + 1 - view_x_) * view_sx_ + port_x_, (y2 + 1 - view_y_) * view_sy_ + port_y_, false);
            canvas.color((rgb & 0xFF) << 16 | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF));
        }
        return;
    }
#endif
    canvas.rectangle((x1 - view_x_) * view_sx_ + port_x_, (y1 - view_y_) * view_sy_ + port_y_,
                     (x2 + 1 - view_x_) * view_sx_ + port_x_, (y2 + 1 - view_y_) * view_sy_ + port_y_,
                     outline);
}
const GameAssets::Page &GameAssets::region_pixels(const Region &r, int &source_x, int &source_y) {
#if REGML_DSI
    // The pack has this region and its read has just failed: data.win's PNG would need more memory
    // and a second of the same SD. The picture is left out, and read again the next time.
    if (r.page >= 0 && r.page == dsi_failed_page_) {
        dsi_failed_page_ = -1;
        dsi_picture_left_out(r.page, "texpack");
        release_scratch_region();
        return scratch_region_;
    }
    try {
        return region_pixels_now(r, source_x, source_y);
    } catch (const std::exception &error) {
        dsi_picture_left_out(r.page, error.what());
        evict_cpu_caches();
        return scratch_region_;
    }
#else
    return region_pixels_now(r, source_x, source_y);
#endif
}
const GameAssets::Page &GameAssets::region_pixels_now(const Region &r, int &source_x, int &source_y) {
    source_x = r.x;
    source_y = r.y;
    constexpr std::size_t budget = region_cache_limit_;
    const auto bytes = static_cast<std::size_t>(r.w) * static_cast<std::size_t>(r.h) * sizeof(std::uint32_t);
    const std::array<int, 5> key{r.page, r.x, r.y, r.w, r.h};
    if constexpr (page_cache_limit_ != 0) {
        if (scratch_region_valid_ && scratch_region_key_ == key && !scratch_region_.pixels.empty()) {
            source_x = source_y = 0;
            return scratch_region_;
        }
        if (const auto found = region_cache_.find(key); found != region_cache_.end()) {
            found->second.last_used = ++page_cache_clock_;
            source_x = source_y = 0;
            return found->second;
        }
    }
#if REGML_LOW_MEMORY
    while (region_cache_bytes_ + bytes > budget && !region_cache_.empty()) {
        const auto oldest = std::min_element(region_cache_.begin(), region_cache_.end(),
                                             [](const auto &left, const auto &right) {
                                                 return left.second.last_used < right.second.last_used;
                                             });
        region_cache_bytes_ -= oldest->second.pixels.capacity() * sizeof(std::uint32_t);
        region_cache_.erase(oldest);
    }
    Page cropped;
    cropped.width = r.w;
    cropped.height = r.h;
    cropped.last_used = ++page_cache_clock_;
    const auto &page = pages_.at(static_cast<std::size_t>(r.page));
    try {
        if (page.format == TextureFormat::png && page.external_file.empty()) {
            if (!scratch_region_.pixels.empty())
                release_scratch_region();
            cropped.pixels = read_png_region(package_, page.png, r.x, r.y, r.w, r.h);
        } else {
            const auto &source = load_page(r.page);
            if (r.x < 0 || r.y < 0 || r.w < 0 || r.h < 0 || r.x + r.w > source.width || r.y + r.h > source.height)
                throw Error(ErrorKind::malformed, "texture region outside page");
            if (source.pixels.empty())
                return source;
            cropped.pixels.resize(static_cast<std::size_t>(r.w) * r.h);
            for (int row = 0; row < r.h; ++row)
                std::copy_n(source.pixels.begin() + static_cast<std::ptrdiff_t>(r.y + row) * source.width + r.x,
                            r.w, cropped.pixels.begin() + static_cast<std::ptrdiff_t>(row) * r.w);
        }
    } catch (const std::bad_alloc &) {
        evict_cpu_caches();
        try {
            if (page.format == TextureFormat::png && page.external_file.empty()) {
                cropped.pixels = read_png_region(package_, page.png, r.x, r.y, r.w, r.h);
            } else {
                const auto &source = load_page(r.page);
                if (source.pixels.empty())
                    return source;
                cropped.pixels.resize(static_cast<std::size_t>(r.w) * r.h);
                for (int row = 0; row < r.h; ++row)
                    std::copy_n(source.pixels.begin() + static_cast<std::ptrdiff_t>(r.y + row) * source.width +
                                    r.x,
                                r.w, cropped.pixels.begin() + static_cast<std::ptrdiff_t>(row) * r.w);
            }
        } catch (const std::bad_alloc &) {
            evict_cpu_caches();
            return scratch_region_;
        }
    }
    source_x = source_y = 0;
    if (bytes <= budget) {
        auto [entry, inserted] = region_cache_.emplace(key, std::move(cropped));
        region_cache_bytes_ += entry->second.pixels.capacity() * sizeof(std::uint32_t);
        return entry->second;
    }
    scratch_region_ = std::move(cropped);
    scratch_region_key_ = key;
    scratch_region_valid_ = true;
    return scratch_region_;
#else
    const auto &source = load_page(r.page);
    if (r.x < 0 || r.y < 0 || r.w < 0 || r.h < 0 || r.x + r.w > source.width || r.y + r.h > source.height)
        throw Error(ErrorKind::malformed, "texture region outside page");
    if constexpr (page_cache_limit_ != 0) {
        if (bytes <= budget) {
            Page cached;
            cached.width = r.w;
            cached.height = r.h;
            cached.last_used = ++page_cache_clock_;
            cached.pixels.resize(bytes / sizeof(std::uint32_t));
            for (int row = 0; row < r.h; ++row)
                std::copy_n(source.pixels.begin() + static_cast<std::ptrdiff_t>(r.y + row) * source.width +
                                r.x,
                            r.w, cached.pixels.begin() + static_cast<std::ptrdiff_t>(row) * r.w);
            const auto allocation_bytes = cached.pixels.capacity() * sizeof(std::uint32_t);
            while (region_cache_bytes_ + allocation_bytes > budget && !region_cache_.empty()) {
                const auto oldest = std::min_element(
                    region_cache_.begin(), region_cache_.end(), [](const auto &left, const auto &right) {
                        return left.second.last_used < right.second.last_used;
                    });
                region_cache_bytes_ -= oldest->second.pixels.capacity() * sizeof(std::uint32_t);
                region_cache_.erase(oldest);
            }
            if (region_cache_bytes_ + allocation_bytes <= budget) {
                auto [it, inserted] = region_cache_.emplace(key, std::move(cached));
                region_cache_bytes_ += allocation_bytes;
                source_x = source_y = 0;
                return it->second;
            }
        }
    }
    return source;
#endif
}
#if REGML_BLOCKSDS
// The RGB5A1 texels of a region for the lower battle window, kept in a small cache (least
// recently used goes first); null when they cannot be read.
const std::uint16_t *GameAssets::dsi_battle_texels(const Region &r, int &w, int &h) {
    const auto key = image_cache_key(r);
    // The last few pictures, straight away: hundreds of bullets share one or two.
    static struct {
        std::uint64_t key = 0;
        DsiBattleTexels *entry = nullptr;
    } recent[4];
    static std::uint32_t recent_clock = 0;
    if (recent_clock != s_dsi_battle_texel_drops) {
        recent_clock = s_dsi_battle_texel_drops;
        for (auto &slot : recent)
            slot.entry = nullptr;
    }
    auto &slot = recent[(static_cast<std::uint32_t>(key ^ key >> 32) * 2654435761u) >> 30];
    if (slot.entry && slot.key == key) {
        auto &entry = *slot.entry;
        s_dsi_battle_last = &entry;
        entry.last_use = ++s_dsi_battle_texel_clock;
        w = entry.w;
        h = entry.h;
        return entry.texels.data();
    }
    auto found = s_dsi_battle_texels.find(key);
    if (found == s_dsi_battle_texels.end()) {
        // A region over kDsiBattleTexelLarge (Asriel's 1280 by 480 background) keeps every
        // step-th texel of every step-th row: read whole, it pushed out everything else and was
        // read again from the SD every frame.
        int step = 1;
        while (static_cast<std::size_t>((r.w + step - 1) / step) * ((r.h + step - 1) / step) *
                   sizeof(std::uint16_t) >
               kDsiBattleTexelLarge)
            ++step;
        const int kw = (r.w + step - 1) / step, kh = (r.h + step - 1) / step;
        std::vector<std::uint16_t> texels;
        if (step == 1) {
            if (!read_dsi_texpack_region_rgb5a1(r.page, r.x, r.y, r.w, r.h, texels))
                return nullptr;
        } else {
            try {
                texels.resize(static_cast<std::size_t>(kw) * kh);
                std::vector<std::uint16_t> row;
                for (int y = 0; y < kh; ++y) {
                    if (!read_dsi_texpack_region_rgb5a1(r.page, r.x, r.y + y * step, r.w, 1, row) ||
                        row.size() < static_cast<std::size_t>(r.w))
                        return nullptr;
                    auto *out = texels.data() + static_cast<std::size_t>(y) * kw;
                    for (int x = 0; x < kw; ++x)
                        out[x] = row[static_cast<std::size_t>(x * step)];
                }
            } catch (const std::bad_alloc &) {
                return nullptr;
            }
        }
        const std::size_t bytes = texels.size() * sizeof(std::uint16_t);
        while (!s_dsi_battle_texels.empty() && s_dsi_battle_texel_bytes + bytes > kDsiBattleTexelBytes) {
            auto oldest = s_dsi_battle_texels.begin();
            for (auto it = s_dsi_battle_texels.begin(); it != s_dsi_battle_texels.end(); ++it)
                if (it->second.last_use < oldest->second.last_use)
                    oldest = it;
            s_dsi_battle_texel_bytes -= (oldest->second.texels.size() + oldest->second.packed.data.size()) * sizeof(std::uint16_t);
            s_dsi_battle_texels.erase(oldest);
            ++s_dsi_battle_texel_drops;
            slot.entry = nullptr;
        }
        try {
            found = s_dsi_battle_texels.emplace(key, DsiBattleTexels{std::move(texels), 0, kw, kh, {}}).first;
            s_dsi_battle_texel_bytes += bytes;
        } catch (const std::bad_alloc &) {
            return nullptr;
        }
    }
    auto &entry = found->second;
    if (recent_clock == s_dsi_battle_texel_drops) {
        slot.key = key;
        slot.entry = &entry;
    }
    s_dsi_battle_last = &entry;
    entry.last_use = ++s_dsi_battle_texel_clock;
    w = entry.w;
    h = entry.h;
    return entry.texels.data();
}
// A picture of the attacks, on the lower screen; false: too large a place for the quick sums.
bool GameAssets::draw_battle_region(const Region &r, int ox, int oy, double x, double y, double sx, double sy, double angle,
                                    unsigned color, double alpha) {
    if (r.w <= 0 || r.h <= 0 || !(alpha > 0.25))
        return true; // so faint is not drawn there
    const int placed = dsi_battle_place(r.tw, r.th, ox, oy, x, y, sx, sy, angle);
    if (placed < 0)
        return false;
    if (placed > 0) {
        int kw = 0, kh = 0;
        if (const auto *texels = dsi_battle_texels(r, kw, kh))
        {
            auto &packed = s_dsi_battle_last->packed;
            const std::size_t before = packed.data.size();
            dsi_battle_put(texels, kw, kh, color, alpha < 0.75, 0, &packed);
            s_dsi_battle_texel_bytes += (packed.data.size() - before) * sizeof(std::uint16_t);
        }
    }
    return true;
}
#endif
void GameAssets::blit(Canvas &canvas,
                      const Region &r,
                      double x,
                      double y,
                      double sx,
                      double sy,
                      double angle,
                      unsigned color,
                      double alpha) {
#if REGML_BLOCKSDS
    // The battle box, the heart and the bullets during a battle's attacks: drawn on the lower
    // screen instead, when they fall in its window.
    if (dsi_battle_routing && dsi_battle_on() && draw_battle_region(r, 0, 0, x, y, sx, sy, angle, color, alpha))
        return;
    if (dsi_battle_routing && r.w > 0 && r.h > 0 && dsi_battle_covers(x, y, r.tw * sx, r.th * sy, angle)) {
        int kw = 0, kh = 0;
        const auto *texels = dsi_battle_texels(r, kw, kh);
        if (!texels)
            return;
        dsi_battle_blit(texels, kw, kh, x, y, r.tw * sx, r.th * sy, angle, color, alpha);
        return;
    }
    // A bullet still outside the lower window (coming in from above or the sides) is not
    // drawn above either: during the attacks the bullets only show below.
    if (dsi_battle_routing && dsi_battle_on())
        return;
    if (!dsi_battle_on() && !s_dsi_battle_texels.empty()) {
        s_dsi_battle_texels.clear();
        ++s_dsi_battle_texel_drops;
        s_dsi_battle_texel_bytes = 0;
    }
#endif
    const double render_scale = canvas.render_scale();
    x = ((x - view_x_) * view_sx_ + port_x_) * render_scale;
    y = ((y - view_y_) * view_sy_ + port_y_) * render_scale;
    sx *= view_sx_ * render_scale;
    sy *= view_sy_ * render_scale;
#if !REGML_DSI
    if (!std::isfinite(x + y + sx + sy + angle + alpha))
        throw Error(ErrorKind::vm, "nonfinite sprite transform");
#endif
    if (sx == 0 || sy == 0 || r.w == 0 || r.h == 0 || alpha <= 0)
        return;
    int source_x = 0, source_y = 0;
    const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
#if REGML_WII || REGML_DSI || REGML_GLMODERN || REGML_GX2
    if (canvas.gpu_target()) {
#if REGML_WII || REGML_DSI || REGML_GLMODERN || REGML_GX2
        const double w = r.tw * sx, h = r.th * sy;
        const double cw = canvas.width(), ch = canvas.height();
        if (angle == 0) {
            const double right = x + w, bottom = y + h;
            if (std::max(x, right) <= 0 || std::max(y, bottom) <= 0 || std::min(x, right) >= cw ||
                std::min(y, bottom) >= ch)
                return;
        } else {
#if REGML_DSI
            const DsiTurn &turn = dsi_turn(angle);
            const double cs = turn.c, sn = turn.s;
#else
            const double radians = angle * 3.141592653589793 / 180.0;
            const double cs = std::cos(radians), sn = std::sin(radians);
#endif
            const double w_cs = w * cs, w_sn = w * sn;
            const double h_cs = h * cs, h_sn = h * sn;
            const double xx[] = {x, x + w_cs, x + h_sn, x + w_cs + h_sn};
            const double yy[] = {y, y - w_sn, y + h_cs, y - w_sn + h_cs};
            if (*std::max_element(xx, xx + 4) <= 0 || *std::max_element(yy, yy + 4) <= 0 ||
                *std::min_element(xx, xx + 4) >= cw ||
                *std::min_element(yy, yy + 4) >= ch)
                return;
        }
#endif
        const auto key = image_cache_key(r);
#if REGML_WII
        if (wii_gpu_cached_image(r.w, r.h, x, y, r.tw * sx, r.th * sy, angle, tint, alpha, key))
            return;
        if (r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
            const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                                  (static_cast<std::uint32_t>(r.page) + 1U);
            int page_w = 0, page_h = 0;
            if (ensure_wii_gpu_page(r.page, page_key, page_w, page_h) && page_w > 0 && page_h > 0) {
                const float inv_w = 1.0f / static_cast<float>(page_w);
                const float inv_h = 1.0f / static_cast<float>(page_h);
                const float u0 = static_cast<float>(r.x) * inv_w;
                const float v0 = static_cast<float>(r.y) * inv_h;
                const float u1 = static_cast<float>(r.x + r.w) * inv_w;
                const float v1 = static_cast<float>(r.y + r.h) * inv_h;
                if (wii_gpu_cached_sub_image(x, y, r.tw * sx, r.th * sy,
                                             u0, v0, u1, v1, tint, alpha, page_key, angle)) {
                    return;
                }
            }
        }
        const auto &page = region_pixels(r, source_x, source_y);
        if (!page.pixels.empty()) {
            wii_gpu_image(page.pixels, page.width, source_x, source_y, r.w, r.h, x, y, r.tw * sx, r.th * sy,
                          angle, tint, alpha, key);
            if (&page == &scratch_region_)
                release_scratch_region();
        }
#elif REGML_DSI
        if (dsi_gpu_cached_image(r.w, r.h, x, y, w, h, angle, tint, alpha, key))
            return;
        if (dsi_animated_ && dsi_gpu_restore(key, w, h)) {
            (void)dsi_gpu_cached_image(r.w, r.h, x, y, w, h, angle, tint, alpha, key);
            return;
        }
        {
            int read_w = 0, read_h = 0;
            if (read_dsi_gpu_region(r, dsi_sub_pixels_u16_, read_w, read_h)) {
                dsi_gpu_preload_rgb5a1(dsi_sub_pixels_u16_, read_w, read_h, key);
                trim_dsi_staging(dsi_sub_pixels_u16_);
                (void)dsi_gpu_cached_image(r.w, r.h, x, y, w, h, angle, tint, alpha, key);
                return;
            }
        }
        if (r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
            const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                                  (static_cast<std::uint32_t>(r.page) + 1U);
            int page_w = 0, page_h = 0;
            if (ensure_dsi_gpu_page(r.page, page_key, page_w, page_h) && page_w > 0 && page_h > 0) {
                const float inv_w = 1.0f / static_cast<float>(page_w);
                const float inv_h = 1.0f / static_cast<float>(page_h);
                const float u0 = static_cast<float>(r.x) * inv_w;
                const float v0 = static_cast<float>(r.y) * inv_h;
                const float u1 = static_cast<float>(r.x + r.w) * inv_w;
                const float v1 = static_cast<float>(r.y + r.h) * inv_h;
                if (dsi_gpu_cached_sub_image(x, y, r.tw * sx, r.th * sy,
                                             u0, v0, u1, v1, tint, alpha, page_key, angle)) {
                    return;
                }
            }
        }
        const auto &page = region_pixels(r, source_x, source_y);
        if (!page.pixels.empty()) {
            dsi_gpu_image(page.pixels, page.width, source_x, source_y, r.w, r.h, x, y, r.tw * sx, r.th * sy,
                          angle, tint, alpha, key);
            if (&page == &scratch_region_)
                release_scratch_region();
        }
#elif REGML_GLMODERN
        if (glmodern::gl_gpu_cached_image(r.w, r.h, x, y, r.tw * sx, r.th * sy, angle, tint, alpha, key))
            return;
        const auto &page = region_pixels(r, source_x, source_y);
        glmodern::gl_gpu_image(page.pixels, page.width, source_x, source_y, r.w, r.h, x, y, r.tw * sx, r.th * sy,
                              angle, tint, alpha, key);
#elif REGML_GX2
        if (gx2::gx2_gpu_cached_image(r.w, r.h, x, y, r.tw * sx, r.th * sy, angle, tint, alpha, key))
            return;
        if (r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
            const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                                  (static_cast<std::uint32_t>(r.page) + 1U);
            int page_w = 0, page_h = 0;
            bool cached = gx2::gx2_gpu_has_cached_image(page_key) && page_dimensions(r.page, page_w, page_h);
            if (!cached) {
                const bool have_dims = page_dimensions(r.page, page_w, page_h);
                if (!have_dims || (page_w <= 1024 && page_h <= 1024)) {
                    const auto &page = load_page(r.page);
                    page_w = page.width;
                    page_h = page.height;
                    if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
                        gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
                        cached = gx2::gx2_gpu_has_cached_image(page_key);
                    }
                }
            }
            if (page_w > 0 && page_h > 0 && cached) {
                const float inv_w = 1.0f / static_cast<float>(page_w);
                const float inv_h = 1.0f / static_cast<float>(page_h);
                const float u0 = static_cast<float>(r.x) * inv_w;
                const float v0 = static_cast<float>(r.y) * inv_h;
                const float u1 = static_cast<float>(r.x + r.w) * inv_w;
                const float v1 = static_cast<float>(r.y + r.h) * inv_h;
                if (gx2::gx2_gpu_cached_sub_image(x, y, r.tw * sx, r.th * sy,
                                                  u0, v0, u1, v1, tint, alpha, page_key, angle)) {
                    return;
                }
            }
        }
        const auto &page = region_pixels(r, source_x, source_y);
        if (!page.pixels.empty()) {
            gx2::gx2_gpu_image(page.pixels, page.width, source_x, source_y, r.w, r.h, x, y, r.tw * sx, r.th * sy,
                               angle, tint, alpha, key);
        }
#endif
        return;
    }
#endif
    const auto &page = region_pixels(r, source_x, source_y);
    if (page.pixels.empty())
        return;
#if REGML_240P
    if (canvas.render_scale() < 1 && (std::fabs(sx) * r.tw < r.w || std::fabs(sy) * r.th < r.h)) {
        const double rad = angle * 3.141592653589793 / 180, cs = std::cos(rad), sn = std::sin(rad);
        const double w = r.tw * sx, h = r.th * sy;
        const double xx[] = {x, x + w * cs, x + h * sn, x + w * cs + h * sn};
        const double yy[] = {y, y - w * sn, y + h * cs, y - w * sn + h * cs};
        const int left = static_cast<int>(
            std::clamp(std::floor(*std::min_element(xx, xx + 4)), 0.0, double(canvas.width())));
        const int right = static_cast<int>(
            std::clamp(std::ceil(*std::max_element(xx, xx + 4)), 0.0, double(canvas.width())));
        const int top = static_cast<int>(
            std::clamp(std::floor(*std::min_element(yy, yy + 4)), 0.0, double(canvas.height())));
        const int bottom = static_cast<int>(
            std::clamp(std::ceil(*std::max_element(yy, yy + 4)), 0.0, double(canvas.height())));
        for (int dy = top; dy < bottom; ++dy)
            for (int dx = left; dx < right; ++dx) {
                const double px = dx + 0.5 - x, py = dy + 0.5 - y;
                const double tx = (px * cs - py * sn) / sx, ty = (px * sn + py * cs) / sy;

                const double u = tx * r.w / r.tw - 0.5, v = ty * r.h / r.th - 0.5;
                const int ix = static_cast<int>(std::floor(u)), iy = static_cast<int>(std::floor(v));
                const double fx = u - ix, fy = v - iy;
                std::uint32_t rgba = 0;
                unsigned best = 0;
                for (int yy = 0; yy < 2; ++yy)
                    for (int xx = 0; xx < 2; ++xx) {
                        const int ux = ix + xx, uy = iy + yy;
                        if (ux < 0 || uy < 0 || ux >= r.w || uy >= r.h)
                            continue;
                        const double weight = (xx ? fx : 1 - fx) * (yy ? fy : 1 - fy);
                        if (weight <= 0)
                            continue;
                        const auto p =
                            page.pixels[static_cast<std::size_t>(source_y + uy) * page.width + source_x + ux];
                        // use an actual source color; pick visible strokes over blank or dark pixels
                        const unsigned score = (p >> 24) * (1 + (p >> 16 & 255) + (p >> 8 & 255) + (p & 255));
                        if (score > best) {
                            best = score;
                            rgba = p;
                        }
                    }
                if (!best)
                    continue;
                canvas.rgba_pixel_tinted(dx, dy, rgba, tint, alpha);
            }
        return;
    }
#endif
    // Tiny solid sprites (for example a 4x4 fade pixel stretched over the
    // screen) do not need a source-coordinate map or one span per source run.
    // Cache this property per texture region and send one blended span per row.
    const auto solid_pixel_limit = std::size_t{64};
    const auto region_pixels_count = static_cast<std::size_t>(r.w) * static_cast<std::size_t>(r.h);
    if (angle == 0 && !canvas.pixel_shader_active() && r.w > 0 && r.h > 0 &&
        region_pixels_count <= solid_pixel_limit && r.tx == 0 && r.ty == 0 && r.tw == r.w && r.th == r.h) {
        if (r.solid_mode < 0) {
            const auto first = page.pixels[static_cast<std::size_t>(source_y) * page.width + source_x];
            bool solid = true;
            for (std::size_t index = 1; index < region_pixels_count; ++index) {
                const auto y = index / static_cast<std::size_t>(r.w);
                const auto x = index % static_cast<std::size_t>(r.w);
                if (page.pixels[(static_cast<std::size_t>(source_y) + y) * page.width +
                                static_cast<std::size_t>(source_x) + x] != first) {
                    solid = false;
                    break;
                }
            }
            r.solid_rgba = first;
            r.solid_mode = solid ? 1 : 0;
            if (solid && tint == 0xffffff && r.alpha_mode < 0) {
                const auto source_alpha = first >> 24;
                r.alpha_mode = source_alpha == 255 ? 2 : source_alpha == 0 ? 1 : 0;
            }
        }
        if (r.solid_mode == 1) {
            const double w = r.tw * sx, h = r.th * sy;
            const double x_begin = sx > 0 ? std::ceil(x - 0.5) : std::floor(x + w - 0.5) + 1;
            const double x_end = sx > 0 ? std::ceil(x + w - 0.5) : std::floor(x - 0.5) + 1;
            const double y_begin = sy > 0 ? std::ceil(y - 0.5) : std::floor(y + h - 0.5) + 1;
            const double y_end = sy > 0 ? std::ceil(y + h - 0.5) : std::floor(y - 0.5) + 1;
            const int left = static_cast<int>(std::clamp(x_begin, 0.0, static_cast<double>(canvas.width())));
            const int top = static_cast<int>(std::clamp(y_begin, 0.0, static_cast<double>(canvas.height())));
            const int right = static_cast<int>(std::clamp(x_end, 0.0, static_cast<double>(canvas.width())));
            const int bottom = static_cast<int>(std::clamp(y_end, 0.0, static_cast<double>(canvas.height())));
            for (int row = top; row < bottom; ++row)
                canvas.rgba_span(left, row, right - left, r.solid_rgba, tint, alpha);
            return;
        }
    }
    std::int8_t source_alpha_mode = 0;
    if (tint == 0xffffff) {
        if (r.alpha_mode < 0) {
            r.alpha_mode = 2;
            for (int row = 0; row < r.h && r.alpha_mode != 0; ++row) {
                const auto at =
                    static_cast<std::size_t>(source_y + row) * static_cast<std::size_t>(page.width) +
                    static_cast<std::size_t>(source_x);
                for (int column = 0; column < r.w; ++column) {
                    const auto pixel_alpha = page.pixels[at + static_cast<std::size_t>(column)] >> 24;
                    if (pixel_alpha == 0)
                        r.alpha_mode = 1;
                    else if (pixel_alpha != 255) {
                        r.alpha_mode = 0;
                        break;
                    }
                }
            }
        }
        source_alpha_mode = r.alpha_mode;
    }
    if (angle == 0 && sx == 1 && sy == 1 && r.tw == r.w && r.th == r.h) {
        const auto left = std::clamp(std::ceil(x - 0.5), 0.0, static_cast<double>(canvas.width()));
        const auto top = std::clamp(std::ceil(y - 0.5), 0.0, static_cast<double>(canvas.height()));
        const auto right = std::clamp(std::ceil(x + r.tw - 0.5), 0.0, static_cast<double>(canvas.width()));
        const auto bottom = std::clamp(std::ceil(y + r.th - 0.5), 0.0, static_cast<double>(canvas.height()));
        const int dx = static_cast<int>(left), dy = static_cast<int>(top);
        const int width = static_cast<int>(right) - dx, height = static_cast<int>(bottom) - dy;
        if (width <= 0 || height <= 0)
            return;
        const int crop_x = static_cast<int>(std::floor(dx + 0.5 - x));
        const int crop_y = static_cast<int>(std::floor(dy + 0.5 - y));
        canvas.blit_rgba(page.pixels, page.width, source_x + crop_x, source_y + crop_y, dx, dy, width, height,
                         tint, alpha, source_alpha_mode);
        return;
    }
    if (angle == 0) {
        const double w = r.tw * sx, h = r.th * sy;
        // the flipped axis starts at the origin edge and stops before the far edge
        const double x_begin = sx > 0 ? std::ceil(x - 0.5) : std::floor(x + w - 0.5) + 1;
        const double x_end = sx > 0 ? std::ceil(x + w - 0.5) : std::floor(x - 0.5) + 1;
        const double y_begin = sy > 0 ? std::ceil(y - 0.5) : std::floor(y + h - 0.5) + 1;
        const double y_end = sy > 0 ? std::ceil(y + h - 0.5) : std::floor(y - 0.5) + 1;
        const int left = static_cast<int>(std::clamp(x_begin, 0.0, static_cast<double>(canvas.width())));
        const int top = static_cast<int>(std::clamp(y_begin, 0.0, static_cast<double>(canvas.height())));
        const int right = static_cast<int>(std::clamp(x_end, 0.0, static_cast<double>(canvas.width())));
        const int bottom = static_cast<int>(std::clamp(y_end, 0.0, static_cast<double>(canvas.height())));
        if (left >= right || top >= bottom)
            return;
        const auto sample_width = static_cast<std::size_t>(right - left);
        const auto sample_height = static_cast<std::size_t>(bottom - top);
        if (scaled_x_.size() < sample_width)
            scaled_x_.resize(sample_width);
        if (scaled_y_.size() < sample_height)
            scaled_y_.resize(sample_height);
        for (int dx = left; dx < right; ++dx) {
            const double tx = (dx + 0.5 - x) / sx;
            scaled_x_[static_cast<std::size_t>(dx - left)] =
                std::clamp(source_x + static_cast<int>(tx * r.w / r.tw), 0, page.width - 1);
        }
        for (int dy = top; dy < bottom; ++dy) {
            const double ty = (dy + 0.5 - y) / sy;
            scaled_y_[static_cast<std::size_t>(dy - top)] =
                std::clamp(source_y + static_cast<int>(ty * r.h / r.th), 0, page.height - 1);
        }
        if (tint == 0xffffff && source_alpha_mode == 2 &&
            canvas.blit_rgba_scaled_opaque(
                page.pixels, page.width, std::span<const int>(scaled_x_.data(), sample_width),
                std::span<const int>(scaled_y_.data(), sample_height), left, top, alpha))
            return;
        if (tint == 0xffffff && alpha == 1 && source_alpha_mode == 1 &&
            canvas.blit_rgba_scaled_binary_alpha(
                page.pixels, page.width, std::span<const int>(scaled_x_.data(), sample_width),
                std::span<const int>(scaled_y_.data(), sample_height), left, top))
            return;
        // Inspect the actual nearest-neighbor map: atlas trim ratios can change
        // the repeat count. Short runs stay in the four-pixel compositor;
        // longer runs reuse one transformed source color across the span.
        const auto source_x_map = std::span<const int>(scaled_x_.data(), sample_width);
        const bool repeated_x =
            std::adjacent_find(source_x_map.begin(), source_x_map.end()) != source_x_map.end();
        const bool pixel_shader_active = canvas.pixel_shader_active();
        if (repeated_x && !pixel_shader_active) {
            scaled_runs_.clear();
            for (int dx = left; dx < right;) {
                const int ux = scaled_x_[static_cast<std::size_t>(dx - left)];
                int end = dx + 1;
                while (end < right && scaled_x_[static_cast<std::size_t>(end - left)] == ux)
                    ++end;
                scaled_runs_.push_back({dx - left, end - dx, ux});
                dx = end;
            }
        }
        const bool spans = !pixel_shader_active && repeated_x && scaled_runs_.size() <= sample_width / 4;
        if (!spans && canvas.blit_rgba_scaled_tinted(page.pixels, page.width, source_x_map,
                                                     std::span<const int>(scaled_y_.data(), sample_height),
                                                     left, top, tint, alpha))
            return;
        int previous_source_y = -1;
        const double opacity = std::clamp(alpha, 0.0, 1.0);
        for (int dy = top; dy < bottom; ++dy) {
            const int uy = scaled_y_[static_cast<std::size_t>(dy - top)];
            const auto row = static_cast<std::size_t>(uy) * static_cast<std::size_t>(page.width);
            if (spans) {
                if (uy != previous_source_y) {
                    for (auto &run : scaled_runs_) {
                        const auto pixel = page.pixels[row + static_cast<std::size_t>(run.source_x)];
                        const unsigned a =
                            alpha == 1
                                ? pixel >> 24
                                : static_cast<unsigned>(static_cast<double>(pixel >> 24) * opacity + 0.5);
                        const unsigned red = ((pixel >> 16) & 255) * ((tint >> 16) & 255) / 255;
                        const unsigned green = ((pixel >> 8) & 255) * ((tint >> 8) & 255) / 255;
                        const unsigned blue = (pixel & 255) * (tint & 255) / 255;
                        run.rgba = (a << 24) | (red << 16) | (green << 8) | blue;
                    }
                    previous_source_y = uy;
                }
                for (const auto &run : scaled_runs_)
                    canvas.rgba_span(left + run.offset, dy, run.count, run.rgba, 0xffffff, 1);
                continue;
            }
            for (int dx = left; dx < right; ++dx) {
                const int ux = scaled_x_[static_cast<std::size_t>(dx - left)];
                const auto pixel = page.pixels[row + static_cast<std::size_t>(ux)];
                // Use the canvas compositor for fallback samples. The opaque
                // and binary-alpha copy shortcuts above are only safe when
                // their renderer-state checks pass; a raw pixel assignment
                // here would skip alpha masks, color-write masks, and custom
                // blend modes.
                canvas.rgba_pixel_tinted(dx, dy, pixel, tint, alpha);
            }
        }
        return;
    }
    const auto radians = angle * 3.141592653589793 / 180;
    const auto c = std::cos(radians), s = std::sin(radians);
    const double w = r.tw * sx, h = r.th * sy;
    const double xx[] = {x, x + w * c, x + h * s, x + w * c + h * s};
    const double yy[] = {y, y - w * s, y + h * c, y - w * s + h * c};
    const auto left = static_cast<int>(
        std::clamp(std::floor(*std::min_element(xx, xx + 4)), 0.0, static_cast<double>(canvas.width())));
    const auto right = static_cast<int>(
        std::clamp(std::ceil(*std::max_element(xx, xx + 4)), 0.0, static_cast<double>(canvas.width())));
    const auto top = static_cast<int>(
        std::clamp(std::floor(*std::min_element(yy, yy + 4)), 0.0, static_cast<double>(canvas.height())));
    const auto bottom = static_cast<int>(
        std::clamp(std::ceil(*std::max_element(yy, yy + 4)), 0.0, static_cast<double>(canvas.height())));
    for (int dy = top; dy < bottom; ++dy)
        for (int dx = left; dx < right; ++dx) {
            const auto px = dx + 0.5 - x, py = dy + 0.5 - y;
            const auto tx = (px * c - py * s) / sx, ty = (px * s + py * c) / sy;
            if (tx < 0 || ty < 0 || tx >= r.tw || ty >= r.th)
                continue;
            const int ux = source_x + static_cast<int>(tx * r.w / r.tw),
                      uy = source_y + static_cast<int>(ty * r.h / r.th);
            canvas.rgba_pixel_tinted(
                dx, dy,
                page.pixels[static_cast<std::size_t>(uy) * static_cast<std::size_t>(page.width) +
                            static_cast<std::size_t>(ux)],
                tint, alpha);
        }
}
#if REGML_DSI
// During a battle's attacks blit sends what falls in the lower window there.
static bool dsi_turned_routing() noexcept {
#if REGML_BLOCKSDS
    return dsi_battle_routing;
#else
    return false;
#endif
}
#endif
void GameAssets::draw_sprite(Canvas &canvas,
                             int id,
                             double frame,
                             double x,
                             double y,
                             double sx,
                             double sy,
                             double angle,
                             unsigned color,
                             double alpha) {
    if (!sprite_exists(unpack_sprite_reference(id)))
        return;
    const auto &spr = sprite(id);
    if (spr.frames.empty())
        return;
#if !REGML_DSI
    if (!std::isfinite(frame))
        throw Error(ErrorKind::vm, "nonfinite sprite frame");
#endif
    const auto index = frame_index(frame, spr.frames.size());
    const auto region_index = spr.frames[index];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return;
    const auto &r = regions_[region_index].region;
#if REGML_BLOCKSDS
    if (dsi_menu_routing && dsi_menu_sprite(unpack_sprite_reference(id), static_cast<unsigned>(index), x, y))
        return;
    if (angle == 0 &&
        dsi_subtext_sprite(unpack_sprite_reference(id), static_cast<unsigned>(index), x, y, sx, sy, alpha))
        return;
#endif
#if REGML_BLOCKSDS
    if (dsi_battle_routing && dsi_battle_skip)
        return;
    if (dsi_battle_routing && dsi_battle_on() &&
        draw_battle_region(r, r.tx - spr.ox, r.ty - spr.oy, x, y, sx, sy, angle, color, alpha))
        return;
    if (angle == 0 &&
        draw_sprite_dsi_fast(canvas, r, region_index, spr.ox, spr.oy, x, y, sx, sy, color, alpha) == 1)
        return;
    if (angle != 0 && !dsi_turned_routing() &&
        draw_sprite_dsi_turned(canvas, r, region_index, spr.ox, spr.oy, x, y, sx, sy, angle, color, alpha) == 1)
        return;
#endif
    const double ox = (r.tx - spr.ox) * sx, oy = (r.ty - spr.oy) * sy;
#if REGML_DSI
    struct Animated {
        bool &on;
        ~Animated() { on = false; }
    } animated{dsi_animated_};
    dsi_animated_ = spr.frames.size() >= 8 && r.w * r.h >= 3000;
#endif
    if (angle == 0) {
        blit(canvas, r, x + ox, y + oy, sx, sy, 0, color, alpha);
        return;
    }
#if REGML_DSI
    // Wholly off the canvas however it is turned: blit would find that out from its four corners.
    if (canvas.gpu_target() && !dsi_turned_routing()) {
        const double scale = canvas.render_scale();
        const double reach = ((std::fabs(ox) + r.tw * std::fabs(sx)) * std::fabs(view_sx_) + 1) * scale,
                     drop = ((std::fabs(oy) + r.th * std::fabs(sy)) * std::fabs(view_sy_) + 1) * scale;
        const double far = view_sx_ == view_sy_ ? reach + drop : INFINITY;
        const double cx = ((x - view_x_) * view_sx_ + port_x_) * scale, cy = ((y - view_y_) * view_sy_ + port_y_) * scale;
        if (cx + far <= 0 || cy + far <= 0 || cx - far >= canvas.width() || cy - far >= canvas.height())
            return;
    }
    const DsiTurn &turn = dsi_turn(angle);
    const double cs = turn.c, sn = turn.s;
#else
    const double rad = angle * 3.141592653589793 / 180.0;
    const double cs = std::cos(rad), sn = std::sin(rad);
#endif
    blit(canvas, r, x + ox * cs + oy * sn, y - ox * sn + oy * cs,
         sx, sy, angle, color, alpha);
}
GameAssets::SpriteFrame GameAssets::sprite_frame(int id, double frame) const {
    SpriteFrame piece;
    piece.id = id;
    piece.frame = frame;
    piece.known = true;
#if REGML_BLOCKSDS
    // (Bottom screen copies of sprites, dsi_subtext_sprite, are for dialogue: not what this draws.)
    if (sprite_exists(unpack_sprite_reference(id)) && !sprite(id).frames.empty()) {
        const auto &spr = sprite(id);
        piece.index = spr.frames[frame_index(frame, spr.frames.size())];
        piece.origin_x = spr.ox;
        piece.origin_y = spr.oy;
        if (piece.index != std::numeric_limits<std::uint32_t>::max())
            piece.region = &regions_[piece.index].region;
    }
#endif
    return piece;
}
void GameAssets::draw_frame(Canvas &canvas, const SpriteFrame &piece, double x, double y, double sx, double sy,
                            unsigned color, double alpha) {
#if REGML_BLOCKSDS
    if (piece.region && draw_sprite_dsi_fast(canvas, *static_cast<const Region *>(piece.region), piece.index, piece.origin_x,
                                             piece.origin_y, x, y, sx, sy, color, alpha) == 1)
        return;
#endif
    draw_sprite(canvas, piece.id, piece.frame, x, y, sx, sy, 0, color, alpha);
}
void GameAssets::draw_sprite_stretched(Canvas &canvas,
                                       int id,
                                       double frame,
                                       double x,
                                       double y,
                                       double width,
                                       double height,
                                       unsigned color,
                                       double alpha) {
    if (!sprite_exists(unpack_sprite_reference(id)))
        return;
    const auto &s = sprite(id);
    if (s.width <= 0 || s.height <= 0)
        return;
    draw_sprite(canvas, id, frame, x, y, width / static_cast<double>(s.width),
                height / static_cast<double>(s.height), 0.0, color, alpha);
}
void GameAssets::draw_sprite_pos(
    Canvas &canvas, int id, double frame, const std::array<double, 8> &corners, double alpha) {
    if (!sprite_exists(id))
        return;
    const auto &spr = sprite(id);
    if (spr.frames.empty() || !std::isfinite(frame + alpha) ||
        !std::all_of(corners.begin(), corners.end(), [](double value) { return std::isfinite(value); }))
        return;
    if (alpha <= 0 || spr.width <= 0 || spr.height <= 0)
        return;

    // Chapter transitions commonly stretch a captured full-screen sprite to
    // four axis-aligned corners. Keep that case on the row-based sprite blitter
    // instead of rasterizing two software triangles and bilinearly sampling
    // every output pixel.
    const auto aligned = [](double left, double right) {
        return std::fabs(left - right) <= 1e-9 * std::max({1.0, std::fabs(left), std::fabs(right)});
    };
    if (aligned(corners[1], corners[3]) && aligned(corners[2], corners[4]) &&
        aligned(corners[5], corners[7]) && aligned(corners[6], corners[0])) {
        const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
        if (region_index != std::numeric_limits<std::uint32_t>::max() && region_index < regions_.size()) {
            const auto &region = regions_[region_index].region;
            const double sx = (corners[2] - corners[0]) / spr.width;
            const double sy = (corners[7] - corners[1]) / spr.height;
            if (sx != 0 && sy != 0) {
                blit(canvas, region, corners[0] + region.tx * sx, corners[1] + region.ty * sy, sx, sy, 0,
                     0xffffff, alpha);
                return;
            }
        }
    }

    // PS2 and Wii submit drawing directly to their hardware framebuffers. Keep
    // those paths batched through the existing sprite renderer; software
    // canvases below can rasterize the full, possibly skewed quadrilateral.
    if (canvas.gpu_target()) {
        double left = corners[0], right = corners[0], top = corners[1], bottom = corners[1];
        for (std::size_t i = 2; i < corners.size(); i += 2) {
            left = std::min(left, corners[i]);
            right = std::max(right, corners[i]);
            top = std::min(top, corners[i + 1]);
            bottom = std::max(bottom, corners[i + 1]);
        }
        const double sx = (right - left) / spr.width, sy = (bottom - top) / spr.height;
        draw_sprite(canvas, id, frame, left + spr.ox * sx, top + spr.oy * sy, sx, sy, 0, 0xffffff, alpha);
        return;
    }

    std::array<std::array<double, 2>, 4> points{};
    for (std::size_t i = 0; i < points.size(); ++i) {
        const double x = (corners[i * 2] - view_x_) * view_sx_ + port_x_;
        const double y = (corners[i * 2 + 1] - view_y_) * view_sy_ + port_y_;
        points[i] = {x * canvas.render_scale(), y * canvas.render_scale()};
    }
    double min_x = points[0][0], max_x = points[0][0];
    double min_y = points[0][1], max_y = points[0][1];
    for (const auto &point : points) {
        min_x = std::min(min_x, point[0]);
        max_x = std::max(max_x, point[0]);
        min_y = std::min(min_y, point[1]);
        max_y = std::max(max_y, point[1]);
    }
    const int left =
        static_cast<int>(std::clamp(std::floor(min_x), 0.0, static_cast<double>(canvas.width())));
    const int right =
        static_cast<int>(std::clamp(std::ceil(max_x), 0.0, static_cast<double>(canvas.width())));
    const int top =
        static_cast<int>(std::clamp(std::floor(min_y), 0.0, static_cast<double>(canvas.height())));
    const int bottom =
        static_cast<int>(std::clamp(std::ceil(max_y), 0.0, static_cast<double>(canvas.height())));
    if (left >= right || top >= bottom)
        return;

    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max() || region_index >= regions_.size())
        return;
    const auto &region = regions_[region_index].region;
    if (spr.width <= 0 || spr.height <= 0 || region.tw <= 0 || region.th <= 0 || region.w <= 0 ||
        region.h <= 0)
        return;
    int source_x = 0, source_y = 0;
    const auto &page = region_pixels(region, source_x, source_y);
    if (page.pixels.empty())
        return;
    const auto sample = [&](double u, double v) {
        if (!std::isfinite(u + v))
            throw Error(ErrorKind::vm, "nonfinite texture sample coordinate");
        u = std::clamp(u, 0.0, 1.0);
        v = std::clamp(v, 0.0, 1.0);
        const auto texel = [&](int x, int y) -> std::uint32_t {
            x = std::clamp(x, 0, spr.width - 1);
            y = std::clamp(y, 0, spr.height - 1);
            const double local_x = x + 0.5 - region.tx, local_y = y + 0.5 - region.ty;
            if (local_x < 0 || local_y < 0 || local_x >= region.tw || local_y >= region.th)
                return 0;
            const int sx = source_x + static_cast<int>(local_x * region.w / region.tw);
            const int sy = source_y + static_cast<int>(local_y * region.h / region.th);
            if (sx < 0 || sy < 0 || sx >= page.width || sy >= page.height)
                return 0;
            return page.pixels[static_cast<std::size_t>(sy) * static_cast<std::size_t>(page.width) + sx];
        };
        return texel(static_cast<int>(u * spr.width), static_cast<int>(v * spr.height));
    };

    const auto draw_triangle = [&](std::size_t ia, std::size_t ib, std::size_t ic, std::array<double, 2> uva,
                                   std::array<double, 2> uvb, std::array<double, 2> uvc,
                                   bool skip_shared_edge) {
        const auto &a = points[ia];
        const auto &b = points[ib];
        const auto &c = points[ic];
        const double area = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
        if (std::fabs(area) < 1e-12)
            return;
        const double inverse_area = 1.0 / area;
        const double wb_dx = (c[1] - a[1]) * inverse_area;
        const double wb_dy = (a[0] - c[0]) * inverse_area;
        const double wc_dx = (a[1] - b[1]) * inverse_area;
        const double wc_dy = (b[0] - a[0]) * inverse_area;
        for (int y = top; y < bottom; ++y) {
            const double py = y + 0.5;
            const double first_px = left + 0.5;
            double row_wb = ((first_px - a[0]) * (c[1] - a[1]) - (py - a[1]) * (c[0] - a[0])) * inverse_area;
            double row_wc = ((b[0] - a[0]) * (py - a[1]) - (b[1] - a[1]) * (first_px - a[0])) * inverse_area;
            double wb = row_wb, wc = row_wc;
            for (int x = left; x < right; ++x) {
                const double wa = 1.0 - wb - wc;
                if (wa >= -1e-9 && wb >= -1e-9 && wc >= -1e-9 && (!skip_shared_edge || wc > 1e-9)) {
                    const double u = wa * uva[0] + wb * uvb[0] + wc * uvc[0];
                    const double v = wa * uva[1] + wb * uvb[1] + wc * uvc[1];
                    canvas.rgba_pixel_tinted(x, y, sample(u, v), 0xffffff, alpha);
                }
                wb += wb_dx;
                wc += wc_dx;
            }
        }
    };
    draw_triangle(0, 1, 2, {0, 0}, {1, 0}, {1, 1}, false);
    draw_triangle(0, 2, 3, {0, 0}, {1, 1}, {0, 1}, true);
}
std::uint64_t GameAssets::ensure_sprite_gpu_texture(int id, double frame) {
#if REGML_GLMODERN
    if (!sprite_exists(id) || !std::isfinite(frame))
        return 0;
    const auto &spr = sprite(id);
    if (spr.frames.empty())
        return 0;
    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return 0;
    const auto &entry = regions_[region_index];
    const auto &r = entry.region;
    if (r.w <= 0 || r.h <= 0)
        return 0;
    const std::uint64_t key =
        (static_cast<std::uint64_t>(cache_generation_) << 32) | (region_index + 1U);
    if (!glmodern::gl_gpu_has_cached_image(key)) {
        int source_x = 0, source_y = 0;
        const auto &page = region_pixels(r, source_x, source_y);
        glmodern::gl_gpu_preload_image(page.pixels, page.width, source_x, source_y, r.w, r.h, key);
    }
    return key;
#else
    (void)id;
    (void)frame;
    return 0;
#endif
}
std::uint32_t GameAssets::sample_sprite(int id, double frame, double u, double v, bool repeat) {
    const auto &spr = sprite(id);
    if (spr.frames.empty())
        return 0;
    if (!std::isfinite(frame + u + v))
        throw Error(ErrorKind::vm, "nonfinite texture sample coordinate");
    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return 0;
    const auto &r = regions_[region_index].region;
    if (spr.width <= 0 || spr.height <= 0 || r.tw <= 0 || r.th <= 0 || r.w <= 0 || r.h <= 0)
        return 0;

    auto wrap = [](double value) { return value - std::floor(value); };
    if (repeat) {
        u = wrap(u);
        v = wrap(v);
    } else {
        u = std::clamp(u, 0.0, 1.0);
        v = std::clamp(v, 0.0, 1.0);
    }
    const double pixel_x = u * spr.width - 0.5, pixel_y = v * spr.height - 0.5;
    const int x0 = static_cast<int>(std::floor(pixel_x)), y0 = static_cast<int>(std::floor(pixel_y));
    const double fx = pixel_x - x0, fy = pixel_y - y0;
    int source_x = 0, source_y = 0;
    const auto &page = region_pixels(r, source_x, source_y);
    if (page.pixels.empty())
        return 0;
    auto texel = [&](int x, int y) -> std::uint32_t {
        if (repeat) {
            x = (x % spr.width + spr.width) % spr.width;
            y = (y % spr.height + spr.height) % spr.height;
        } else {
            x = std::clamp(x, 0, spr.width - 1);
            y = std::clamp(y, 0, spr.height - 1);
        }
        const double local_x = x + 0.5 - r.tx, local_y = y + 0.5 - r.ty;
        if (local_x < 0 || local_y < 0 || local_x >= r.tw || local_y >= r.th)
            return 0;
        const int sx = source_x + static_cast<int>(local_x * r.w / r.tw);
        const int sy = source_y + static_cast<int>(local_y * r.h / r.th);
        if (sx < 0 || sy < 0 || sx >= page.width || sy >= page.height)
            return 0;
        return page.pixels[static_cast<std::size_t>(sy) * static_cast<std::size_t>(page.width) + sx];
    };
    const std::array<std::uint32_t, 4> colors = {texel(x0, y0), texel(x0 + 1, y0), texel(x0, y0 + 1),
                                                 texel(x0 + 1, y0 + 1)};
    const std::array<double, 4> weights = {(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
    std::uint32_t result = 0;
    for (unsigned shift : {0U, 8U, 16U, 24U}) {
        double channel = 0;
        for (std::size_t i = 0; i < colors.size(); ++i)
            channel += ((colors[i] >> shift) & 255) * weights[i];
        result |= static_cast<std::uint32_t>(std::lround(channel)) << shift;
    }
    return result;
}
void GameAssets::draw_sprite_part_grid(Canvas &canvas, int id, double frame, double left, double top, double width,
                                       double height, const double *xs, std::size_t columns, const double *ys,
                                       std::size_t rows, unsigned color, double alpha) {
    if (columns == 0 || rows == 0 || columns > 8 || rows > 8)
        return;
#if REGML_DSI
    // Once the image is cached every part is the same quad at other places: one position a column
    // and one a row, then the quads (Hotland's lava draws 300 strips a frame).
    if (canvas.gpu_target() && !dsi_battle_routing && sprite_exists(unpack_sprite_reference(id)) &&
        !sprite(id).frames.empty() && width > 0 && height > 0) {
        const auto &spr = sprite(id);
        const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
        if (region_index != std::numeric_limits<std::uint32_t>::max()) {
            const auto &r = regions_[region_index].region;
            const auto base_key = image_cache_key(r);
            const double l = std::max({left, 0.0, static_cast<double>(r.tx)}),
                         t = std::max({top, 0.0, static_cast<double>(r.ty)});
            const double rr = std::min({left + width, static_cast<double>(spr.width), static_cast<double>(r.tx + r.tw)}),
                         bb = std::min({top + height, static_cast<double>(spr.height), static_cast<double>(r.ty + r.th)});
            bool finite = true;
            for (std::size_t k = 0; k < columns; ++k)
                finite &= std::isfinite(xs[k]);
            for (std::size_t k = 0; k < rows; ++k)
                finite &= std::isfinite(ys[k]);
            if (finite && r.tw > 0 && r.th > 0 && dsi_gpu_has_cached_image(base_key)) {
                if (rr <= l || bb <= t)
                    return;
                const int ix = static_cast<int>(std::floor(l)), iy = static_cast<int>(std::floor(t)),
                          ir = static_cast<int>(std::ceil(rr)), ib = static_cast<int>(std::ceil(bb));
                const double scale = canvas.render_scale();
                constexpr float kTexelInset = 0.01f;
                const float u0 = (static_cast<float>(ix - r.tx) + kTexelInset) / static_cast<float>(r.tw);
                const float v0 = (static_cast<float>(iy - r.ty) + kTexelInset) / static_cast<float>(r.th);
                const float u1 = (static_cast<float>(ir - r.tx) - kTexelInset) / static_cast<float>(r.tw);
                const float v1 = (static_cast<float>(ib - r.ty) - kTexelInset) / static_cast<float>(r.th);
                const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
                double across[8], down[8];
                for (std::size_t k = 0; k < columns; ++k)
                    across[k] = ((xs[k] + (ix - left) - view_x_) * view_sx_ + port_x_) * scale;
                for (std::size_t k = 0; k < rows; ++k)
                    down[k] = ((ys[k] + (iy - top) - view_y_) * view_sy_ + port_y_) * scale;
                if (dsi_gpu_cached_sub_image_grid((ir - ix) * view_sx_ * scale, (ib - iy) * view_sy_ * scale, u0, v0, u1,
                                                  v1, tint, alpha, base_key, across, columns, down, rows))
                    return;
            }
        }
    }
#endif
    double xy[128];
    std::size_t count = 0;
    for (std::size_t c = 0; c < columns; ++c)
        for (std::size_t k = 0; k < rows; ++k) {
            xy[2 * count] = xs[c];
            xy[2 * count + 1] = ys[k];
            ++count;
        }
    draw_sprite_part_many(canvas, id, frame, left, top, width, height, xy, count, color, alpha);
}
void GameAssets::draw_sprite_part_many(Canvas &canvas, int id, double frame, double left, double top, double width,
                                       double height, const double *xy, std::size_t count, unsigned color,
                                       double alpha) {
    if (count == 0)
        return;
    std::size_t next = 0;
#if REGML_DSI
    // The first one goes the usual way (it uploads the image if needed); when that left the part's
    // image cached, the rest are the same quad at other places, sent in one batch.
    if (count > 1 && canvas.gpu_target()) {
        // Already cached: every one goes in the batch (the first need not go the usual way).
        bool first_batched = false;
        if (!dsi_battle_routing && sprite_exists(unpack_sprite_reference(id)) && !sprite(id).frames.empty()) {
            const auto &spr = sprite(id);
            const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
            first_batched = region_index != std::numeric_limits<std::uint32_t>::max() &&
                            dsi_gpu_has_cached_image(image_cache_key(regions_[region_index].region));
        }
        if (!first_batched) {
            draw_sprite_part(canvas, id, frame, left, top, width, height, xy[0], xy[1], 1, 1, color, alpha);
            next = 1;
        }
        const bool ok = sprite_exists(unpack_sprite_reference(id)) && !sprite(id).frames.empty() && width > 0 &&
                        height > 0;
        if (ok) {
            const auto &spr = sprite(id);
            const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
            if (region_index != std::numeric_limits<std::uint32_t>::max()) {
                const auto &r = regions_[region_index].region;
                const double l = std::max({left, 0.0, static_cast<double>(r.tx)}),
                             t = std::max({top, 0.0, static_cast<double>(r.ty)});
                const double rr = std::min({left + width, static_cast<double>(spr.width),
                                            static_cast<double>(r.tx + r.tw)}),
                             bb = std::min({top + height, static_cast<double>(spr.height),
                                            static_cast<double>(r.ty + r.th)});
                if (rr <= l || bb <= t)
                    return;
                const auto base_key = image_cache_key(r);
                if (r.tw > 0 && r.th > 0 && dsi_gpu_has_cached_image(base_key)) {
                    const int ix = static_cast<int>(std::floor(l)), iy = static_cast<int>(std::floor(t)),
                              ir = static_cast<int>(std::ceil(rr)), ib = static_cast<int>(std::ceil(bb));
                    const double scale = canvas.render_scale();
                    const double dest_w = (ir - ix) * view_sx_ * scale, dest_h = (ib - iy) * view_sy_ * scale;
                    constexpr float kTexelInset = 0.01f;
                    const float u0 = (static_cast<float>(ix - r.tx) + kTexelInset) / static_cast<float>(r.tw);
                    const float v0 = (static_cast<float>(iy - r.ty) + kTexelInset) / static_cast<float>(r.th);
                    const float u1 = (static_cast<float>(ir - r.tx) - kTexelInset) / static_cast<float>(r.tw);
                    const float v1 = (static_cast<float>(ib - r.ty) - kTexelInset) / static_cast<float>(r.th);
                    const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
                    double dest[64];
                    std::size_t queued = 0;
                    const auto flush = [&] {
                        if (queued)
                            dsi_gpu_cached_sub_image_many(dest_w, dest_h, u0, v0, u1, v1, tint, alpha, base_key, dest,
                                                          queued);
                        queued = 0;
                    };
                    // Each axis is worked out on its own (the same arithmetic), and callers repeat
                    // coordinates (a column of strips shares x, rows cycle a few y): the last results
                    // are kept by the coordinate's bits, saving the soft-float work on repeats.
                    struct AxisMemo {
                        std::uint64_t bits;
                        double dest;
                        bool off;
                    };
                    AxisMemo memo_x{~0ULL, 0, false}, memo_y[8];
                    for (auto &m : memo_y)
                        m = {~0ULL, 0, false};
                    unsigned memo_y_next = 0;
                    const double canvas_w = canvas.width(), canvas_h = canvas.height();
                    for (; next < count; ++next) {
                        const double x = xy[2 * next], y = xy[2 * next + 1];
                        if (!std::isfinite(x) || !std::isfinite(y)) {
                            flush();
                            draw_sprite_part(canvas, id, frame, left, top, width, height, x, y, 1, 1, color, alpha);
                            continue;
                        }
                        const auto xb = std::bit_cast<std::uint64_t>(x), yb = std::bit_cast<std::uint64_t>(y);
                        if (memo_x.bits != xb) {
                            const double dest_x = ((x + (ix - left) - view_x_) * view_sx_ + port_x_) * scale;
                            const double min_dx = dest_w >= 0 ? dest_x : dest_x + dest_w;
                            const double max_dx = dest_w >= 0 ? dest_x + dest_w : dest_x;
                            memo_x = {xb, dest_x, max_dx <= 0.0 || min_dx >= canvas_w};
                        }
                        const AxisMemo *my = nullptr;
                        for (const auto &m : memo_y)
                            if (m.bits == yb) {
                                my = &m;
                                break;
                            }
                        if (!my) {
                            const double dest_y = ((y + (iy - top) - view_y_) * view_sy_ + port_y_) * scale;
                            const double min_dy = dest_h >= 0 ? dest_y : dest_y + dest_h;
                            const double max_dy = dest_h >= 0 ? dest_y + dest_h : dest_y;
                            auto &slot = memo_y[memo_y_next++ & 7];
                            slot = {yb, dest_y, max_dy <= 0.0 || min_dy >= canvas_h};
                            my = &slot;
                        }
                        if (memo_x.off || my->off)
                            continue;
                        dest[2 * queued] = memo_x.dest;
                        dest[2 * queued + 1] = my->dest;
                        if (++queued == 32)
                            flush();
                    }
                    flush();
                    return;
                }
            }
        }
    }
#endif
    for (; next < count; ++next)
        draw_sprite_part(canvas, id, frame, left, top, width, height, xy[2 * next], xy[2 * next + 1], 1, 1, color,
                         alpha);
}
void GameAssets::draw_sprite_part(Canvas &canvas,
                                  int id,
                                  double frame,
                                  double left,
                                  double top,
                                  double width,
                                  double height,
                                  double x,
                                  double y,
                                  double sx,
                                  double sy,
                                  unsigned color,
                                  double alpha) {
    if (!sprite_exists(unpack_sprite_reference(id)))
        return;
    const auto &spr = sprite(id);
    if (spr.frames.empty())
        return;
    if (!std::isfinite(frame + left + top + width + height + x + y + sx + sy + alpha))
        throw Error(ErrorKind::vm, "nonfinite sprite-part argument");
    if (width <= 0 || height <= 0 || sx == 0 || sy == 0)
        return;
    const auto index = frame_index(frame, spr.frames.size());
    const auto region_index = spr.frames[index];
    if (region_index == std::numeric_limits<std::uint32_t>::max())
        return;
    const auto &r = regions_[region_index].region;
    const double l = std::max({left, 0.0, static_cast<double>(r.tx)}),
                 t = std::max({top, 0.0, static_cast<double>(r.ty)});
    const double rr = std::min(
                     {left + width, static_cast<double>(spr.width), static_cast<double>(r.tx + r.tw)}),
                 bb = std::min(
                     {top + height, static_cast<double>(spr.height), static_cast<double>(r.ty + r.th)});
    if (rr <= l || bb <= t)
        return;
    const int ix = static_cast<int>(std::floor(l)), iy = static_cast<int>(std::floor(t)),
              ir = static_cast<int>(std::ceil(rr)), ib = static_cast<int>(std::ceil(bb));

    const double dest_x = ((x + (ix - left) * sx - view_x_) * view_sx_ + port_x_) * canvas.render_scale();
    const double dest_y = ((y + (iy - top) * sy - view_y_) * view_sy_ + port_y_) * canvas.render_scale();
    const double dest_w = (ir - ix) * sx * view_sx_ * canvas.render_scale();
    const double dest_h = (ib - iy) * sy * view_sy_ * canvas.render_scale();
    const double min_dx = dest_w >= 0 ? dest_x : dest_x + dest_w;
    const double max_dx = dest_w >= 0 ? dest_x + dest_w : dest_x;
    const double min_dy = dest_h >= 0 ? dest_y : dest_y + dest_h;
    const double max_dy = dest_h >= 0 ? dest_y + dest_h : dest_y;
    if (max_dx <= 0.0 || min_dx >= canvas.width() || max_dy <= 0.0 || min_dy >= canvas.height())
        return;

#if REGML_BLOCKSDS
    // A part drawn by an instance that belongs to the lower battle window (Toriel's hands, cut
    // at the box's border) goes through blit, which sends it below.
    if (dsi_battle_routing && dsi_battle_skip)
        return;
    const bool part_below = dsi_battle_routing && dsi_battle_on();
#else
    constexpr bool part_below = false;
#endif
#if REGML_WII || REGML_DSI || REGML_GLMODERN || REGML_GX2
    if (canvas.gpu_target() && r.tw > 0 && r.th > 0 && !part_below) {
        const auto base_key = image_cache_key(r);
        constexpr float kTexelInset = 0.01f;
        const float u0 = (static_cast<float>(ix - r.tx) + kTexelInset) / static_cast<float>(r.tw);
        const float v0 = (static_cast<float>(iy - r.ty) + kTexelInset) / static_cast<float>(r.th);
        const float u1 = (static_cast<float>(ir - r.tx) - kTexelInset) / static_cast<float>(r.tw);
        const float v1 = (static_cast<float>(ib - r.ty) - kTexelInset) / static_cast<float>(r.th);
        const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
#if REGML_WII
        if (!wii_gpu_has_cached_image(base_key)) {
            int src_x = 0, src_y = 0;
            const auto &page = region_pixels(r, src_x, src_y);
            if (!page.pixels.empty()) {
                wii_gpu_preload_image(page.pixels, page.width, src_x, src_y, r.w, r.h, base_key);
                if (&page == &scratch_page_)
                    release_scratch_page();
            }
        }
        if (wii_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, u0, v0, u1, v1, tint, alpha, base_key))
            return;
#elif REGML_DSI
        if (!dsi_gpu_has_cached_image(base_key)) {
            int read_w = 0, read_h = 0;
            if (read_dsi_gpu_region(r, dsi_sub_pixels_u16_, read_w, read_h)) {
                dsi_gpu_preload_rgb5a1(dsi_sub_pixels_u16_, read_w, read_h, base_key);
                trim_dsi_staging(dsi_sub_pixels_u16_);
            } else {
                bool used_page = false;
                if (r.page >= 0 && static_cast<std::size_t>(r.page) < pages_.size()) {
                    const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                                          (static_cast<std::uint32_t>(r.page) + 1U);
                    int page_w = 0, page_h = 0;
                    if (ensure_dsi_gpu_page(r.page, page_key, page_w, page_h) && page_w > 0 && page_h > 0) {
                        const float inv_w = 1.0f / static_cast<float>(page_w);
                        const float inv_h = 1.0f / static_cast<float>(page_h);
                        const float pu0 = (static_cast<float>(r.x) + static_cast<float>(ix - r.tx) * r.w / r.tw +
                                           kTexelInset) *
                                          inv_w;
                        const float pv0 = (static_cast<float>(r.y) + static_cast<float>(iy - r.ty) * r.h / r.th +
                                           kTexelInset) *
                                          inv_h;
                        const float pu1 = (static_cast<float>(r.x) + static_cast<float>(ir - r.tx) * r.w / r.tw -
                                           kTexelInset) *
                                          inv_w;
                        const float pv1 = (static_cast<float>(r.y) + static_cast<float>(ib - r.ty) * r.h / r.th -
                                           kTexelInset) *
                                          inv_h;
                        if (dsi_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, pu0, pv0, pu1, pv1, tint,
                                                     alpha, page_key))
                            return;
                        used_page = true;
                    }
                }
                if (!used_page) {
                    int src_x = 0, src_y = 0;
                    const auto &page = region_pixels(r, src_x, src_y);
                    if (!page.pixels.empty()) {
                        dsi_gpu_preload_image(page.pixels, page.width, src_x, src_y, r.w, r.h, base_key);
                        if (&page == &scratch_region_)
                            release_scratch_region();
                    }
                }
            }
        }
        if (dsi_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, u0, v0, u1, v1, tint, alpha, base_key))
            return;
#elif REGML_GLMODERN
        if (glmodern::gl_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, u0, v0, u1, v1, tint, alpha, base_key))
            return;
#elif REGML_GX2
        if (!gx2::gx2_gpu_has_cached_image(base_key)) {
            int src_x = 0, src_y = 0;
            const auto &page = region_pixels(r, src_x, src_y);
            if (!page.pixels.empty()) {
                gx2::gx2_gpu_preload_image(page.pixels, page.width, src_x, src_y, r.w, r.h, base_key);
            }
        }
        if (gx2::gx2_gpu_cached_sub_image(dest_x, dest_y, dest_w, dest_h, u0, v0, u1, v1, tint, alpha, base_key))
            return;
#endif
    }
#endif

#if REGML_BLOCKSDS
    // Below, a part is read straight from the whole region's texels (cropped the same way as the
    // region below), so a part that moves every frame (Asriel's rainbow strips) does not read the
    // card again.
    if (part_below && r.w > 0 && r.h > 0 && r.tw > 0 && r.th > 0) {
        const double px = x + (ix - left) * sx, py = y + (iy - top) * sy;
        const double ww = (ir - ix) * sx, wh = (ib - iy) * sy;
        const int placed = alpha > 0.25 ? dsi_battle_place(ir - ix, ib - iy, 0, 0, px, py, sx, sy, 0) : 0;
        if (placed == 0 || (placed < 0 && !dsi_battle_covers(px, py, ww, wh, 0)))
            return;
        int kw = 0, kh = 0;
        const auto *texels = dsi_battle_texels(r, kw, kh);
        if (!texels)
            return;
        const int cx = static_cast<int>((ix - r.tx) * kw / r.tw), cy = static_cast<int>((iy - r.ty) * kh / r.th);
        const int cw = static_cast<int>((ir - ix) * kw / r.tw), ch = static_cast<int>((ib - iy) * kh / r.th);
        if (cw <= 0 || ch <= 0 || cx < 0 || cy < 0 || cx + cw > kw || cy + ch > kh)
            return;
        if (placed > 0) {
            // Whole, as most pieces are that are cut to the battle box.
            auto &packed = s_dsi_battle_last->packed;
            const std::size_t before = packed.data.size();
            dsi_battle_put(texels + cy * kw + cx, cw, ch, color, alpha < 0.75, kw, cw == kw && ch == kh ? &packed : nullptr);
            s_dsi_battle_texel_bytes += (packed.data.size() - before) * sizeof(std::uint16_t);
            return;
        }
        dsi_battle_blit(texels + cy * kw + cx, cw, ch, px, py, ww, wh, 0, color, alpha, kw);
        return;
    }
#endif
    Region crop{r.x + static_cast<int>((ix - r.tx) * r.w / r.tw),
                r.y + static_cast<int>((iy - r.ty) * r.h / r.th),
                static_cast<int>((ir - ix) * r.w / r.tw),
                static_cast<int>((ib - iy) * r.h / r.th),
                0,
                0,
                ir - ix,
                ib - iy,
                r.page};
    crop.alpha_mode = r.alpha_mode;
    // draw_sprite_part uses the cropped region's top-left, so the sprite origin doesn't matter
    blit(canvas, crop, x + (ix - left) * sx, y + (iy - top) * sy, sx, sy, 0, color, alpha);
}
void GameAssets::draw_sprite_general(Canvas &canvas,
                                     int id,
                                     double frame,
                                     double left,
                                     double top,
                                     double width,
                                     double height,
                                     double x,
                                     double y,
                                     double sx,
                                     double sy,
                                     double angle,
                                     const std::array<unsigned, 4> &colors,
                                     double alpha) {
    if (!sprite_exists(unpack_sprite_reference(id)))
        return;
    const auto &spr = sprite(id);
    if (spr.frames.empty())
        return;
    if (!std::isfinite(frame + left + top + width + height + x + y + sx + sy + angle + alpha))
        throw Error(ErrorKind::vm, "nonfinite sprite-general argument");
    if (width <= 0 || height <= 0 || sx == 0 || sy == 0 || alpha <= 0)
        return;

    const auto region_index = spr.frames[frame_index(frame, spr.frames.size())];
    if (region_index == std::numeric_limits<std::uint32_t>::max() || region_index >= regions_.size())
        return;
    const auto &region = regions_[region_index].region;
    const double visible_left = std::max({left, 0.0, static_cast<double>(region.tx)});
    const double visible_top = std::max({top, 0.0, static_cast<double>(region.ty)});
    const double visible_right =
        std::min({left + width, static_cast<double>(spr.width), static_cast<double>(region.tx + region.tw)});
    const double visible_bottom =
        std::min({top + height, static_cast<double>(spr.height), static_cast<double>(region.ty + region.th)});
    if (visible_right <= visible_left || visible_bottom <= visible_top || region.tw <= 0 || region.th <= 0 ||
        region.w <= 0 || region.h <= 0)
        return;

    const int source_left = static_cast<int>(std::floor(visible_left));
    const int source_top = static_cast<int>(std::floor(visible_top));
    const int source_right = static_cast<int>(std::ceil(visible_right));
    const int source_bottom = static_cast<int>(std::ceil(visible_bottom));
    const bool uniform_color = std::all_of(colors.begin() + 1, colors.end(),
                                           [&](unsigned color) { return color == colors[0]; });
    if (uniform_color) {
        Region crop{region.x + static_cast<int>((source_left - region.tx) * region.w / region.tw),
                    region.y + static_cast<int>((source_top - region.ty) * region.h / region.th),
                    static_cast<int>((source_right - source_left) * region.w / region.tw),
                    static_cast<int>((source_bottom - source_top) * region.h / region.th),
                    0,
                    0,
                    source_right - source_left,
                    source_bottom - source_top,
                    region.page};
        crop.alpha_mode = region.alpha_mode;
        blit(canvas, crop, x + (source_left - left) * sx, y + (source_top - top) * sy, sx, sy, angle,
             colors[0], alpha);
        return;
    }

    int page_x = 0, page_y = 0;
    const auto &page = region_pixels(region, page_x, page_y);
    if (page.pixels.empty())
        return;
    const double radians = angle * 3.14159265358979323846 / 180.0;
    const double cosine = std::cos(radians), sine = std::sin(radians);
    const double screen_x =
        ((x + (source_left - left) * sx - view_x_) * view_sx_ + port_x_) * canvas.render_scale();
    const double screen_y =
        ((y + (source_top - top) * sy - view_y_) * view_sy_ + port_y_) * canvas.render_scale();
    const double screen_sx = sx * view_sx_ * canvas.render_scale();
    const double screen_sy = sy * view_sy_ * canvas.render_scale();
    const double draw_width = (source_right - source_left) * screen_sx;
    const double draw_height = (source_bottom - source_top) * screen_sy;
    const std::array<double, 4> corner_x = {screen_x, screen_x + draw_width * cosine,
                                            screen_x + draw_height * sine,
                                            screen_x + draw_width * cosine + draw_height * sine};
    const std::array<double, 4> corner_y = {screen_y, screen_y - draw_width * sine,
                                            screen_y + draw_height * cosine,
                                            screen_y - draw_width * sine + draw_height * cosine};
    const int raster_left = static_cast<int>(std::clamp(
        std::floor(*std::min_element(corner_x.begin(), corner_x.end())), 0.0, double(canvas.width())));
    const int raster_right = static_cast<int>(std::clamp(
        std::ceil(*std::max_element(corner_x.begin(), corner_x.end())), 0.0, double(canvas.width())));
    const int raster_top = static_cast<int>(std::clamp(
        std::floor(*std::min_element(corner_y.begin(), corner_y.end())), 0.0, double(canvas.height())));
    const int raster_bottom = static_cast<int>(std::clamp(
        std::ceil(*std::max_element(corner_y.begin(), corner_y.end())), 0.0, double(canvas.height())));
    if (raster_left >= raster_right || raster_top >= raster_bottom)
        return;

    const auto interpolate_color = [&](double u, double v) {
        std::uint32_t result = 0;
        for (unsigned shift : {0U, 8U, 16U}) {
            const double top_channel = ((colors[0] >> shift) & 255) * (1.0 - u) +
                                       ((colors[1] >> shift) & 255) * u;
            const double bottom_channel = ((colors[3] >> shift) & 255) * (1.0 - u) +
                                          ((colors[2] >> shift) & 255) * u;
            const auto channel = static_cast<std::uint32_t>(std::lround(
                top_channel * (1.0 - v) + bottom_channel * v));
            result |= channel << shift;
        }
        return ((result & 0xffU) << 16) | (result & 0xff00U) | ((result >> 16) & 0xffU);
    };

    for (int py = raster_top; py < raster_bottom; ++py) {
        for (int px = raster_left; px < raster_right; ++px) {
            const double dx = px + 0.5 - screen_x;
            const double dy = py + 0.5 - screen_y;
            const double local_x = (dx * cosine - dy * sine) / screen_sx;
            const double local_y = (dx * sine + dy * cosine) / screen_sy;
            if (local_x < 0 || local_y < 0 || local_x >= source_right - source_left ||
                local_y >= source_bottom - source_top)
                continue;
            const double source_px = source_left + local_x;
            const double source_py = source_top + local_y;
            if (source_px < left || source_py < top || source_px >= left + width ||
                source_py >= top + height)
                continue;
            const int logical_x = static_cast<int>(std::floor(source_px));
            const int logical_y = static_cast<int>(std::floor(source_py));
            const int texture_x = page_x + static_cast<int>((logical_x - region.tx) * region.w / region.tw);
            const int texture_y = page_y + static_cast<int>((logical_y - region.ty) * region.h / region.th);
            if (texture_x < 0 || texture_y < 0 || texture_x >= page.width || texture_y >= page.height)
                continue;
            const auto rgba = page.pixels[static_cast<std::size_t>(texture_y) * page.width + texture_x];
            const auto tint = interpolate_color((source_px - left) / width, (source_py - top) / height);
            canvas.rgba_pixel_tinted(px, py, rgba, tint, alpha);
        }
    }
}
double GameAssets::text_width(int font, std::string_view text) const {
    if (font < 0 || static_cast<std::size_t>(font) >= fonts_.size())
        return static_cast<double>(text.size() * 6);
    const auto &f = fonts_[static_cast<std::size_t>(font)];
    double line = 0, max = 0;
    for (char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        if (c == '\n' || c == '#') {
            max = std::max(max, line);
            line = 0;
        } else if (f.has_glyph[c])
            line += f.glyphs[c].shift;
    }
    return std::max(line, max);
}
double GameAssets::text_character_width(int font, unsigned char character) const noexcept {
    if (font < 0 || static_cast<std::size_t>(font) >= fonts_.size())
        return 6;
    const auto &f = fonts_[static_cast<std::size_t>(font)];
    return f.has_glyph[character] ? f.glyphs[character].shift : 0;
}
double GameAssets::text_height(int font) const {
    return font < 0 || static_cast<std::size_t>(font) >= fonts_.size()
               ? 8
               : fonts_[static_cast<std::size_t>(font)].size;
}
void GameAssets::draw_text(Canvas &canvas,
                           int font,
                           double x,
                           double y,
                           std::string_view text,
                           unsigned color,
                           double alpha,
                           int halign,
                           int valign,
                           double sx,
                           double sy,
                           double angle) {
    if (font < 0 || static_cast<std::size_t>(font) >= fonts_.size()) {
        canvas.color(color);
        canvas.alpha(alpha);
        canvas.text((x - view_x_) * view_sx_ + port_x_, (y - view_y_) * view_sy_ + port_y_, text,
                    sx * view_sx_, sy * view_sy_, angle, halign, valign);
        return;
    }
    if (text.empty() || alpha <= 0 || sx == 0 || sy == 0)
        return;
    const auto &f = fonts_[static_cast<std::size_t>(font)];
    const auto &atlas = *f.atlas;
#if REGML_DSI
    // Wholly above or below the view (the credits draw a whole page of names each frame).
    if (angle == 0 && valign == 0 && sy > 0 && view_sy_ > 0 && !dsi_menu_routing) {
        const double height = text_height(font) * sy;
        const double top = (y - view_y_) * view_sy_ + port_y_;
        if (top > canvas.logical_height() + height * view_sy_)
            return;
        if (top < -2 * height * view_sy_) {
            const auto breaks = std::count_if(text.begin(), text.end(), [](char c) { return c == '\n' || c == '#'; });
            if (top + (static_cast<double>(breaks) + 2) * (height + 2 * sy) * view_sy_ < 0)
                return;
        }
    }
#endif
    const double start = halign != 0 ? -text_width(font, text) * halign / 2.0 : 0.0;
    double lx = start, ly = -text_height(font) * valign / 2.0;
#if REGML_DSI
    // Only the lines in view of a long text (Omega Flowey's laughter: 190 lines).
    if (text.size() > 256 && halign == 0 && angle == 0 && valign == 0 && sy > 0 && view_sy_ > 0 && !dsi_menu_routing) {
        const double advance = text_height(font) + 2, step = advance * sy * view_sy_;
        const double top = (y - view_y_) * view_sy_ + port_y_;
        std::size_t from = 0, line = 0, end = text.size();
        for (std::size_t i = 0; step > 0 && i < text.size(); ++i) {
            if (text[i] != '\n' && text[i] != '#')
                continue;
            ++line;
            const double at = top + static_cast<double>(line) * step;
            if (at < -2 * step) {
                from = i + 1;
                ly = static_cast<double>(line) * advance;
            } else if (at > canvas.logical_height() + step) {
                end = i;
                break;
            }
        }
        text = text.substr(from, end - from);
        if (text.empty())
            return;
    }
#endif
#if REGML_BLOCKSDS
    if (dsi_menu_routing && angle == 0 && !dsi_subtext_writer_drawing) {
        double my = ly;
        const double advance = text_height(font) + 2;
        const int room = sx == 1 ? dsi_menu_room(x, y) : 1 << 20;
        for (std::size_t from = 0; from <= text.size(); my += advance) {
            const std::size_t end = std::min(text.find_first_of("\n#", from), text.size());
            // A line longer than its column (the letters keep their size, the columns do not):
            // narrower spaces, then letters a pixel closer.
            int width = 0, spaces = 0, letters = 0;
            for (std::size_t i = from; i < end; ++i) {
                const auto ch = static_cast<unsigned char>(text[i]);
                if (f.has_glyph[ch]) {
                    width += f.glyphs[ch].shift;
                    ++(ch == ' ' ? spaces : letters);
                }
            }
            const int excess = std::max(0, width - room);
            const int from_spaces = std::min(excess, spaces), from_letters = std::min(excess - from_spaces, letters);
            int seen_spaces = 0, seen_letters = 0;
            double mx = start;
            for (std::size_t i = from; i < end; ++i) {
                const auto ch = static_cast<unsigned char>(text[i]);
                if (!f.has_glyph[ch])
                    continue;
                int less = 0;
                if (excess > 0) {
                    less = -(spaces ? from_spaces * seen_spaces / spaces : 0) - (letters ? from_letters * seen_letters / letters : 0);
                    ++(ch == ' ' ? seen_spaces : seen_letters);
                }
                dsi_menu_letter(font, ch, x, y, mx * sx + less, my * sy, static_cast<int>(color & 0xFFFFFF), sx, sy);
                mx += f.glyphs[ch].shift;
            }
            from = end + 1;
        }
        return;
    }
    // Menus and titles: the same letters, sharp on the lower screen (text writers report theirs).
    // A slight tilt (the shaking name on the naming screen) is drawn upright there.
    if (angle > -15 && angle < 15 && sx > 0 && sy > 0 && !dsi_subtext_writer_drawing && !dsi_menu_routing &&
        dsi_subtext_active()) {
        double mx = start, my = ly;
        const double advance = text_height(font) + 2;
        for (char raw : text) {
            const auto ch = static_cast<unsigned char>(raw);
            if (ch == '\n' || ch == '#') {
                mx = start;
                my += advance;
                continue;
            }
            if (!f.has_glyph[ch])
                continue;
            dsi_subtext_menu_letter(font, ch, x + mx * sx, y + my * sy, static_cast<int>(color & 0xFFFFFF), sx, sy);
            mx += f.glyphs[ch].shift;
        }
        // The title menu shows only on the lower screen.
        if (dsi_subtext_menu_only_below(y) || (dsi_subtext_fallback_writer && dsi_subtext_bottom_only()))
            return;
    }
#endif

#if REGML_WII || REGML_DSI || REGML_GX2
    if (canvas.gpu_target() && !f.page_per_glyph && angle == 0 && sx > 0 && sy > 0 && view_sx_ > 0 &&
        view_sy_ > 0 && alpha > 0 && !text.empty() && atlas.page >= 0 &&
        static_cast<std::size_t>(atlas.page) < pages_.size()) {
        const auto page_key = (static_cast<std::uint64_t>(cache_generation_) << 32) |
                              (static_cast<std::uint32_t>(atlas.page) + 1U);
        int page_w = pages_[static_cast<std::size_t>(atlas.page)].width;
        int page_h = pages_[static_cast<std::size_t>(atlas.page)].height;
#if REGML_WII
        const bool cached = ensure_wii_gpu_page(atlas.page, page_key, page_w, page_h);
#elif REGML_DSI
        // Only the glyphs the engine can draw (characters 0-255) go to VRAM. In fnt_main they are a
        // strip at the top of a 256x1024 atlas, which then fits one texture at full size.
        if (f.dsi_box_w == 0) {
            f.dsi_box_w = -1;
            int pw = 0, ph = 0;
            if (page_dimensions(atlas.page, pw, ph)) {
                int ow = pw, oh = ph;
                if (static_cast<std::size_t>(atlas.page) < dsi_texpack_pages_.size() &&
                    dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)].valid) {
                    ow = static_cast<int>(dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)].orig_w);
                    oh = static_cast<int>(dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)].orig_h);
                }
                const float scx = static_cast<float>(pw) / static_cast<float>(std::max(1, ow));
                const float scy = static_cast<float>(ph) / static_cast<float>(std::max(1, oh));
                const float fx = f.has_orig_atlas ? static_cast<float>(f.orig_atlas_x) * scx - static_cast<float>(atlas.x) : 0.0f;
                const float fy = f.has_orig_atlas ? static_cast<float>(f.orig_atlas_y) * scy - static_cast<float>(atlas.y) : 0.0f;
                float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
                for (std::size_t ch = 0; ch < f.glyphs.size(); ++ch) {
                    const auto &g = f.glyphs[ch];
                    if (!f.has_glyph[ch] || g.w == 0 || g.h == 0)
                        continue;
                    x0 = std::min(x0, fx + static_cast<float>(g.x) * scx);
                    y0 = std::min(y0, fy + static_cast<float>(g.y) * scy);
                    x1 = std::max(x1, fx + static_cast<float>(g.x + g.w) * scx);
                    y1 = std::max(y1, fy + static_cast<float>(g.y + g.h) * scy);
                }
                if (x1 > x0 && y1 > y0) {
                    const int bx0 = std::clamp(static_cast<int>(std::floor(x0)), 0, std::max(0, atlas.w - 1));
                    const int by0 = std::clamp(static_cast<int>(std::floor(y0)), 0, std::max(0, atlas.h - 1));
                    const int bx1 = std::clamp(static_cast<int>(std::ceil(x1)), bx0 + 1, std::max(bx0 + 1, atlas.w));
                    const int by1 = std::clamp(static_cast<int>(std::ceil(y1)), by0 + 1, std::max(by0 + 1, atlas.h));
                    f.dsi_box_x = static_cast<std::int16_t>(bx0);
                    f.dsi_box_y = static_cast<std::int16_t>(by0);
                    f.dsi_box_w = static_cast<std::int16_t>(bx1 - bx0);
                    f.dsi_box_h = static_cast<std::int16_t>(by1 - by0);
                }
            }
        }
        const bool boxed = f.dsi_box_w > 0 && f.dsi_box_h > 0;
        const int box_x = boxed ? f.dsi_box_x : 0, box_y = boxed ? f.dsi_box_y : 0;
        const int box_w = boxed ? f.dsi_box_w : atlas.w, box_h = boxed ? f.dsi_box_h : atlas.h;
        // Text shown at 60% of its size or less (a 640x480 battle shows at 40%): one texture of
        // the glyphs each shrunk on its own, drawn one texel per screen pixel. Shrinking the whole
        // atlas and sampling it without filtering would drop strokes, differently in each copy
        // of a letter.
        const auto draw_small_glyphs = [&](const DsiSmallFont &small, const DsiTextMemo &m) {
            const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
            const double scale = m.scale, to_sx = m.to_sx, to_sy = m.to_sy;
            // Screen pixels in 16.16 fixed point: the DS has no FPU, and the per-glyph
            // double arithmetic cost more than the rest of the text.
            const std::int64_t base_x = std::llround(((x - view_x_) * view_sx_ * scale + port_x_ * scale) * to_sx * 65536.0);
            const std::int64_t base_y = std::llround(((y - view_y_) * view_sy_ * scale + port_y_ * scale) * to_sy * 65536.0);
            const std::int64_t kx = m.kx, ky = m.ky;
            const std::int64_t start_fp = start == 0 ? 0 : std::llround(start * 65536.0);
            std::int64_t lx_fp = start_fp;
            std::int64_t ly_fp = ly == 0 ? 0 : std::llround(ly * 65536.0);
            // v16 (1/32 viewport pixel) of a quarter pixel in from screen pixel p:
            // (p + 1/4) * 32 * viewport / screen, screen 256x192. The 3D engine snaps
            // corners down, so each glyph maps one texel to each pixel.
            const auto v16x = [&](std::int64_t p) {
                return static_cast<std::int16_t>(
                    std::clamp<std::int64_t>(((4 * p + 1) * m.v16_per_quarter_x) >> 16, -32768, 32767));
            };
            const auto v16y = [&](std::int64_t p) {
                return static_cast<std::int16_t>(
                    std::clamp<std::int64_t>(((4 * p + 1) * m.v16_per_quarter_y) >> 16, -32768, 32767));
            };
            std::array<DsiGlyphQuad, 32> batch;
            std::size_t used = 0;
            const auto flush = [&] {
                if (used)
                    (void)dsi_gpu_cached_glyphs_v16(m.small_key, std::span<const DsiGlyphQuad>(batch.data(), used), tint, alpha);
                used = 0;
            };
            for (char raw : text) {
                const auto c = static_cast<unsigned char>(raw);
                if (c == '\n' || c == '#') {
                    lx_fp = start_fp;
                    ly_fp += m.line_advance_fp;
                    continue;
                }
                if (!f.has_glyph[c])
                    continue;
                const auto &g = f.glyphs[c];
                const std::uint32_t cell = small.cells[c];
                const int cw = static_cast<int>((cell >> 16) & 0xFFu), ch = static_cast<int>(cell >> 24);
                if (cw > 0 && ch > 0) {
                    const std::int64_t gx = lx_fp + (static_cast<std::int64_t>(g.offset) << 16);
                    const std::int64_t px = (base_x + ((gx * kx) >> 16) + 32768) >> 16;
                    const std::int64_t py = (base_y + ((ly_fp * ky) >> 16) + 32768) >> 16;
                    batch[used++] = DsiGlyphQuad{v16x(px), v16y(py), v16x(px + cw), v16y(py + ch),
                                                 static_cast<std::uint8_t>(cell & 0xFFu),
                                                 static_cast<std::uint8_t>((cell >> 8) & 0xFFu),
                                                 static_cast<std::uint8_t>(cw), static_cast<std::uint8_t>(ch)};
                    if (used == batch.size())
                        flush();
                }
                lx_fp += static_cast<std::int64_t>(g.shift) << 16;
            }
            flush();
        };
        if (boxed) {
            auto &m = dsi_text_memo_;
            if (m.ok && m.generation == cache_generation_ && m.font == font && m.sx == sx && m.sy == sy &&
                m.view_sx == view_sx_ && m.view_sy == view_sy_ && m.small_index < dsi_small_fonts_.size()) {
                int vw = 0, vh = 0;
                dsi_gpu_viewport(vw, vh);
                if (m.vw == vw && m.vh == vh && m.scale == canvas.render_scale() &&
                    dsi_gpu_has_cached_image(m.small_key)) {
                    draw_small_glyphs(dsi_small_fonts_[m.small_index], m);
                    return;
                }
            }
        }
        if (boxed && page_dimensions(atlas.page, page_w, page_h)) {
            int vw = 0, vh = 0;
            dsi_gpu_viewport(vw, vh);
            const double to_sx = 256.0 / std::max(1, vw), to_sy = 192.0 / std::max(1, vh);
            const double scale = canvas.render_scale();
            const double total_sx = sx * view_sx_ * scale, total_sy = sy * view_sy_ * scale;
            const int qx = static_cast<int>(std::lround(total_sx * to_sx * 64.0));
            const int qy = static_cast<int>(std::lround(total_sy * to_sy * 64.0));
            if (qx >= 6 && qy >= 6 && qx <= 60 && qy <= 60) {
                int orig_w = page_w, orig_h = page_h;
                if (static_cast<std::size_t>(atlas.page) < dsi_texpack_pages_.size() &&
                    dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)].valid) {
                    orig_w = static_cast<int>(dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)].orig_w);
                    orig_h = static_cast<int>(dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)].orig_h);
                }
                const float scale_x = static_cast<float>(page_w) / static_cast<float>(std::max(1, orig_w));
                const float scale_y = static_cast<float>(page_h) / static_cast<float>(std::max(1, orig_h));
                const float frac_x =
                    f.has_orig_atlas ? static_cast<float>(f.orig_atlas_x) * scale_x - static_cast<float>(atlas.x) : 0.0f;
                const float frac_y =
                    f.has_orig_atlas ? static_cast<float>(f.orig_atlas_y) * scale_y - static_cast<float>(atlas.y) : 0.0f;
                DsiSmallFont *small = nullptr;
                for (auto &e : dsi_small_fonts_) {
                    if (e.generation == cache_generation_ && e.font == font && e.qx == qx && e.qy == qy) {
                        small = &e;
                        break;
                    }
                }
                if (!small && dsi_small_fonts_.size() < 16) {
                    // Shelf-pack the glyph cells, at most 256 texels wide. They need no gap: each
                    // glyph is drawn one texel per pixel, so its neighbours are never sampled.
                    DsiSmallFont e;
                    e.generation = cache_generation_;
                    e.font = font;
                    e.qx = qx;
                    e.qy = qy;
                    int cx = 0, cy = 0, row_h = 0;
                    bool fits = true;
                    for (std::size_t c = 0; c < 256 && fits; ++c) {
                        const auto &g = f.glyphs[c];
                        if (!f.has_glyph[c] || g.w == 0 || g.h == 0)
                            continue;
                        const int cw = std::max(1, static_cast<int>(std::lround(g.w * qx / 64.0)));
                        const int ch = std::max(1, static_cast<int>(std::lround(g.h * qy / 64.0)));
                        if (cx + cw > 256) {
                            cx = 0;
                            cy += row_h;
                            row_h = 0;
                        }
                        if (cw > 255 || ch > 255 || cy + ch > 256) {
                            fits = false;
                            break;
                        }
                        e.cells[c] = static_cast<std::uint32_t>(cx) | (static_cast<std::uint32_t>(cy) << 8) |
                                     (static_cast<std::uint32_t>(cw) << 16) | (static_cast<std::uint32_t>(ch) << 24);
                        e.width = std::max(e.width, cx + cw);
                        e.height = std::max(e.height, cy + ch);
                        row_h = std::max(row_h, ch);
                        cx += cw;
                    }
                    if (fits && e.width > 0 && e.height > 0) {
                        try {
                            dsi_small_fonts_.push_back(e);
                            small = &dsi_small_fonts_.back();
                        } catch (const std::bad_alloc &) {
                        }
                    }
                }
                const std::uint64_t small_key = small ? ((static_cast<std::uint64_t>(cache_generation_) << 32) |
                                                         0x40000000ULL | (static_cast<std::uint64_t>(qx & 0x3F) << 24) |
                                                         (static_cast<std::uint64_t>(qy & 0x3F) << 18) |
                                                         (static_cast<std::uint32_t>(font) & 0x3FFFFU))
                                                      : 0;
                if (small && !dsi_gpu_has_cached_image(small_key) &&
                    read_dsi_texpack_region_rgb5a1(atlas.page, atlas.x + box_x, atlas.y + box_y, box_w, box_h,
                                                   dsi_sub_pixels_u16_)) {
                    std::vector<std::uint16_t> pixels;
                    try {
                        pixels.assign(static_cast<std::size_t>(small->width) * static_cast<std::size_t>(small->height), 0);
                    } catch (const std::bad_alloc &) {
                    }
                    if (!pixels.empty()) {
                        for (std::size_t c = 0; c < 256; ++c) {
                            const std::uint32_t cell = small->cells[c];
                            const int cw = static_cast<int>((cell >> 16) & 0xFFu), ch = static_cast<int>(cell >> 24);
                            if (cw == 0 || ch == 0)
                                continue;
                            const auto &g = f.glyphs[c];
                            dsi_shrink_glyph(dsi_sub_pixels_u16_.data(), box_w, box_h,
                                             frac_x + static_cast<float>(g.x) * scale_x - static_cast<float>(box_x),
                                             frac_y + static_cast<float>(g.y) * scale_y - static_cast<float>(box_y),
                                             static_cast<float>(g.w) * scale_x, static_cast<float>(g.h) * scale_y,
                                             pixels.data() + (cell >> 8 & 0xFFu) * static_cast<std::size_t>(small->width) +
                                                 (cell & 0xFFu),
                                             small->width, cw, ch);
                        }
                        dsi_gpu_preload_rgb5a1(pixels, small->width, small->height, small_key);
                    }
                    trim_dsi_staging(dsi_sub_pixels_u16_);
                }
                if (small && dsi_gpu_has_cached_image(small_key)) {
                    auto &m = dsi_text_memo_;
                    m.ok = true;
                    m.generation = cache_generation_;
                    m.font = font;
                    m.vw = vw;
                    m.vh = vh;
                    m.sx = sx;
                    m.sy = sy;
                    m.view_sx = view_sx_;
                    m.view_sy = view_sy_;
                    m.scale = scale;
                    m.small_index = static_cast<std::size_t>(small - dsi_small_fonts_.data());
                    m.small_key = small_key;
                    m.to_sx = to_sx;
                    m.to_sy = to_sy;
                    m.line_advance_fp = std::llround((text_height(font) + 2) * 65536.0);
                    m.kx = std::llround(total_sx * to_sx * 65536.0);
                    m.ky = std::llround(total_sy * to_sy * 65536.0);
                    // In 32 bits (viewports are far below 32768 pixels): a 64-bit division by 24
                    // is a slow library call on the ARM9.
                    m.v16_per_quarter_x = static_cast<std::int32_t>((std::clamp(vw, 0, 32767) << 16) / 32);
                    m.v16_per_quarter_y = static_cast<std::int32_t>((std::clamp(vh, 0, 32767) << 16) / 24);
                    draw_small_glyphs(*small, m);
                    return;
                }
            }
        }
        const bool use_font_subatlas = box_w > 0 && box_h > 0 && box_w <= 512 && box_h <= 512;
        const std::uint64_t active_key =
            use_font_subatlas
                ? ((static_cast<std::uint64_t>(cache_generation_) << 32) | 0x80000000ULL |
                   static_cast<std::uint32_t>(font))
                : page_key;
        bool cached = false;
        if (use_font_subatlas) {
            bool tp_ok = false;
            if (!dsi_gpu_has_cached_image(active_key)) {
                tp_ok = read_dsi_texpack_region_rgb5a1(atlas.page, atlas.x + box_x, atlas.y + box_y, box_w, box_h,
                                                       dsi_sub_pixels_u16_);
                if (tp_ok) {
                    (void)page_dimensions(atlas.page, page_w, page_h);
                    dsi_gpu_preload_rgb5a1(dsi_sub_pixels_u16_, box_w, box_h, active_key);
                    trim_dsi_staging(dsi_sub_pixels_u16_);
                } else {
                    const auto &page = load_page(atlas.page);
                    page_w = page.width;
                    page_h = page.height;
                    if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
                        dsi_gpu_preload_image(page.pixels, page.width, atlas.x + box_x, atlas.y + box_y, box_w,
                                              box_h, active_key);
                    }
                }
            } else {
                (void)page_dimensions(atlas.page, page_w, page_h);
            }
            cached = dsi_gpu_has_cached_image(active_key);
            if (!cached) {
                static bool warned_font = false;
                if (!warned_font) {
                    warned_font = true;
                    std::printf("DSi font miss f=%d p=%d %dx%d tp=%d\n",
                                font, atlas.page, atlas.w, atlas.h, tp_ok ? 1 : 0);
                    std::fflush(stdout);
                }
            }
        } else {
            cached = ensure_dsi_gpu_page(atlas.page, page_key, page_w, page_h);
        }
#else
        bool cached = gx2::gx2_gpu_has_cached_image(page_key);
        if (!cached || page_w <= 0 || page_h <= 0) {
            const auto &page = load_page(atlas.page);
            page_w = page.width;
            page_h = page.height;
            if (page_w > 0 && page_h > 0 && !page.pixels.empty()) {
                gx2::gx2_gpu_preload_image(page.pixels, page.width, 0, 0, page_w, page_h, page_key);
                cached = true;
            }
        }
#endif
        if (page_w > 0 && page_h > 0 && cached) {
            const unsigned tint = ((color & 0xff) << 16) | (color & 0xff00) | ((color >> 16) & 0xff);
            const float inv_w = 1.0f / static_cast<float>(page_w);
            const float inv_h = 1.0f / static_cast<float>(page_h);
            int orig_w = page_w, orig_h = page_h;
            if (static_cast<std::size_t>(atlas.page) < dsi_texpack_pages_.size() &&
                dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)].valid) {
                orig_w = static_cast<int>(dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)].orig_w);
                orig_h = static_cast<int>(dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)].orig_h);
            }
            const float inv_orig_w = 1.0f / static_cast<float>(orig_w);
            const float inv_orig_h = 1.0f / static_cast<float>(orig_h);
            const double line_advance = text_height(font) + 2;
            const double scale = canvas.render_scale();
            const double total_sx = sx * view_sx_ * scale;
            const double total_sy = sy * view_sy_ * scale;
            const double base_x = (x - view_x_) * view_sx_ * scale + port_x_ * scale;
            const double base_y = (y - view_y_) * view_sy_ * scale + port_y_ * scale;
#if REGML_DSI
            const float dsi_scale_x = static_cast<float>(page_w) * inv_orig_w;
            const float dsi_scale_y = static_cast<float>(page_h) * inv_orig_h;
            const float dsi_frac_x = f.has_orig_atlas
                                         ? (static_cast<float>(f.orig_atlas_x) * dsi_scale_x -
                                            static_cast<float>(atlas.x))
                                         : 0.0f;
            const float dsi_frac_y = f.has_orig_atlas
                                         ? (static_cast<float>(f.orig_atlas_y) * dsi_scale_y -
                                            static_cast<float>(atlas.y))
                                         : 0.0f;
            const float dsi_inv_atlas_w = use_font_subatlas ? (1.0f / static_cast<float>(box_w)) : inv_w;
            const float dsi_inv_atlas_h = use_font_subatlas ? (1.0f / static_cast<float>(box_h)) : inv_h;
            const float dsi_atlas_x = use_font_subatlas ? -static_cast<float>(box_x) : static_cast<float>(atlas.x);
            const float dsi_atlas_y = use_font_subatlas ? -static_cast<float>(box_y) : static_cast<float>(atlas.y);
#endif
            for (char raw : text) {
                const auto ch = static_cast<unsigned char>(raw);
                if (ch == '\n' || ch == '#') {
                    lx = start;
                    ly += line_advance;
                    continue;
                }
                if (!f.has_glyph[ch])
                    continue;
                const auto &g = f.glyphs[ch];
                if (g.w > 0 && g.h > 0) {
                    const double draw_x = base_x + (lx + g.offset) * total_sx;
                    const double draw_y = base_y + ly * total_sy;
                    const double draw_w = g.w * total_sx;
                    const double draw_h = g.h * total_sy;
#if REGML_WII
                    const float u0 = static_cast<float>(atlas.x) * inv_w + static_cast<float>(g.x) * inv_orig_w;
                    const float v0 = static_cast<float>(atlas.y) * inv_h + static_cast<float>(g.y) * inv_orig_h;
                    const float u1 =
                        static_cast<float>(atlas.x) * inv_w + static_cast<float>(g.x + g.w) * inv_orig_w;
                    const float v1 =
                        static_cast<float>(atlas.y) * inv_h + static_cast<float>(g.y + g.h) * inv_orig_h;
                    if (!wii_gpu_cached_sub_image(draw_x, draw_y, draw_w, draw_h,
                                                  u0, v0, u1, v1, tint, alpha, page_key)) {
                        Region r{atlas.x + g.x, atlas.y + g.y, g.w, g.h, 0, 0, g.w, g.h, atlas.page};
                        r.alpha_mode = g.alpha_mode;
                        blit(canvas, r, x + (lx + g.offset) * sx, y + ly * sy, sx, sy, 0, color, alpha);
                        g.alpha_mode = r.alpha_mode;
                    }
#elif REGML_DSI
                    constexpr float kGlyphInset = 0.0625f;
                    const float sx0 = dsi_frac_x + static_cast<float>(g.x) * dsi_scale_x + kGlyphInset;
                    const float sy0 = dsi_frac_y + static_cast<float>(g.y) * dsi_scale_y + kGlyphInset;
                    const float sx1 =
                        std::max(sx0, dsi_frac_x + static_cast<float>(g.x + g.w) * dsi_scale_x - kGlyphInset);
                    const float sy1 =
                        std::max(sy0, dsi_frac_y + static_cast<float>(g.y + g.h) * dsi_scale_y - kGlyphInset);
                    const float gu0 = (dsi_atlas_x + sx0) * dsi_inv_atlas_w;
                    const float gv0 = (dsi_atlas_y + sy0) * dsi_inv_atlas_h;
                    const float gu1 = (dsi_atlas_x + sx1) * dsi_inv_atlas_w;
                    const float gv1 = (dsi_atlas_y + sy1) * dsi_inv_atlas_h;
                    if (!dsi_gpu_cached_sub_image(draw_x, draw_y, draw_w, draw_h,
                                                  gu0, gv0, gu1, gv1, tint, alpha, active_key)) {
                        const int gx = orig_w != page_w ? static_cast<int>(g.x * page_w / orig_w) : g.x;
                        const int gy = orig_h != page_h ? static_cast<int>(g.y * page_h / orig_h) : g.y;
                        const int gw = orig_w != page_w ? std::max(1, static_cast<int>(g.w * page_w / orig_w)) : g.w;
                        const int gh = orig_h != page_h ? std::max(1, static_cast<int>(g.h * page_h / orig_h)) : g.h;
                        Region r{atlas.x + gx, atlas.y + gy, gw, gh, 0, 0, g.w, g.h, atlas.page};
                        r.alpha_mode = g.alpha_mode;
                        blit(canvas, r, x + (lx + g.offset) * sx, y + ly * sy, sx, sy, 0, color, alpha);
                        g.alpha_mode = r.alpha_mode;
                    }
#else
                    const float u0 = static_cast<float>(atlas.x) * inv_w + static_cast<float>(g.x) * inv_orig_w;
                    const float v0 = static_cast<float>(atlas.y) * inv_h + static_cast<float>(g.y) * inv_orig_h;
                    const float u1 =
                        static_cast<float>(atlas.x) * inv_w + static_cast<float>(g.x + g.w) * inv_orig_w;
                    const float v1 =
                        static_cast<float>(atlas.y) * inv_h + static_cast<float>(g.y + g.h) * inv_orig_h;
                    gx2::gx2_gpu_cached_sub_image(draw_x, draw_y, draw_w, draw_h,
                                                  u0, v0, u1, v1, tint, alpha, page_key);
#endif
                }
                lx += g.shift;
            }
            return;
        }
    }
#endif
    const auto rad = angle * 3.141592653589793 / 180;
    const auto c = angle == 0 ? 1.0 : std::cos(rad), s = angle == 0 ? 0.0 : std::sin(rad);
    const double line_advance = text_height(font) + 2;
    for (char raw : text) {
        const auto ch = static_cast<unsigned char>(raw);
        if (ch == '\n' || ch == '#') {
            lx = start;
            ly += line_advance;
            continue;
        }
        if (!f.has_glyph[ch])
            continue;
        const auto &g = f.glyphs[ch];
        if (g.w > 0 && g.h > 0) {
            int gx = g.x, gy = g.y, gw = g.w, gh = g.h;
#if REGML_DSI
            // Texpack pages are downscaled, but glyph rectangles are in original page pixels.
            if (!f.page_per_glyph && atlas.page >= 0 &&
                static_cast<std::size_t>(atlas.page) < dsi_texpack_pages_.size() &&
                dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)].valid) {
                const auto &tp = dsi_texpack_pages_[static_cast<std::size_t>(atlas.page)];
                if (tp.orig_w != tp.scaled_w) {
                    gx = static_cast<int>(static_cast<std::uint32_t>(g.x) * tp.scaled_w / tp.orig_w);
                    gw = std::max(1, static_cast<int>(static_cast<std::uint32_t>(g.w) * tp.scaled_w / tp.orig_w));
                }
                if (tp.orig_h != tp.scaled_h) {
                    gy = static_cast<int>(static_cast<std::uint32_t>(g.y) * tp.scaled_h / tp.orig_h);
                    gh = std::max(1, static_cast<int>(static_cast<std::uint32_t>(g.h) * tp.scaled_h / tp.orig_h));
                }
            }
#endif
            Region r{atlas.x + gx,
                     atlas.y + gy,
                     gw,
                     gh,
                     0,
                     0,
                     g.w,
                     g.h,
                     f.page_per_glyph ? static_cast<int>(g.page) : atlas.page};
            r.alpha_mode = g.alpha_mode;
            const auto ox = (lx + g.offset) * sx, oy = ly * sy;
            blit(canvas, r, x + ox * c + oy * s, y - ox * s + oy * c, sx, sy, angle, color, alpha);
            g.alpha_mode = r.alpha_mode;
        }
        lx += g.shift;
    }
}
} // namespace regml
