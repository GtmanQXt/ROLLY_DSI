#include "gpu.hpp"

#if REGML_DSI
#include "lookup.hpp"
#include "turn.hpp"
#include <cstdio>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <list>
#include <nds.h>
#include <new>
#include <unordered_map>
#include <vector>

namespace regml {
std::uint32_t dsi_free_heap_recent(std::uint32_t frames);
void dsi_heap_taken(std::size_t bytes) noexcept;
namespace {

constexpr double kPi = 3.14159265358979323846;

// DS 3D vertices use 4.12 fixed-point (v16, range [-8.0, +7.99975]).
// Scaling modelview by 128 allows viewport coordinates up to ~1023 pixels.
constexpr int kCoordScale = 128;
constexpr double kV16PerPixel = 4096.0 / static_cast<double>(kCoordScale);
constexpr v16 kMinDepthV16 = -3686; // -0.90 in 4.12
constexpr v16 kMaxDepthV16 = 3686;  // +0.90 in 4.12

constexpr std::size_t kMaxTexVramBytes = 352 * 1024;
constexpr std::size_t kMaxSingleTexBytes = 128 * 1024;
constexpr std::size_t kMaxCachedTextures = 512;

struct CachedTexture {
    int gl_id = 0;
    int tex_w = 0;
    int tex_h = 0;
    int orig_w = 0;
    int orig_h = 0;
    int used_w = 0;
    int used_h = 0;
    std::size_t bytes = 0;
    std::size_t last_used_frame = 0;
    std::list<std::uint64_t>::iterator lru_it;
    // Largest size, in screen pixels (of the 256x192 output), the whole image has been drawn at; 0 = not seen yet.
    int need_w = 0, need_h = 0;
    bool resize_pending = false;
    // Uploaded smaller than wanted because VRAM was short: not enlarged again (it would fail and
    // be read every frame).
    bool vram_limited = false;
    bool kept = false; // its texels are in RAM too: the first to go from VRAM
    // The frame its draw size was last measured in. Not last_used_frame: a texture uploaded this
    // frame counts as used, and one evicted before the frame ends would never learn its size.
    std::size_t measured_frame = 0;
    // The frame it was uploaded in: a vram_limited texture is tried again at full size a few
    // frames later (see note_draw_size).
    std::size_t uploaded_frame = 0;
    // The bits a texel its size was chosen for (see texel_bits).
    int bits = 16;
};

struct Color4 {
    std::uint8_t r = 255;
    std::uint8_t g = 255;
    std::uint8_t b = 255;
    std::uint8_t a = 255;
};

bool s_hw_initialized = false;
bool s_in_frame = false;
int s_viewport_w = render_width;
int s_viewport_h = render_height;
bool s_blend_enabled = true;
bool s_alpha_test_enabled = false;
float s_alpha_test_ref = 0.0f;
std::uint32_t s_poly_id = 1;
v16 s_current_depth = kMinDepthV16;

std::size_t s_frame_seq = 1;
std::size_t s_current_frame = 0;
std::size_t s_frame_draw_calls = 0;
// Whether this frame set the rear plane's colour (else it goes back to black).
bool s_rear_plane_set = false;
std::size_t s_flush_draw_calls = 0;
std::uint32_t s_last_texture_id = 0;
std::vector<std::uint32_t> s_textures_used;

std::unordered_map<std::uint64_t, CachedTexture> s_tex_cache;
std::list<std::uint64_t> s_tex_lru;
std::size_t s_tex_vram_bytes = 0;
std::uint64_t s_last_cache_key = 0;
CachedTexture *s_last_cache_tex = nullptr;
std::uint32_t s_tex_epoch = 1; // counts the textures dropped (see DsiImageHandle)
int s_bound_gl_id = -1;
std::uint32_t s_bound_poly_fmt = 0xFFFFFFFFu;
std::uint32_t s_bound_color = 0xFFFFFFFFu;
std::vector<int> s_pending_delete_textures;
std::vector<int> s_prev_delete_textures;
// Screen sizes of images whose texture was dropped, so the next upload of the same image uses
// only as many texels as it shows (key -> need_w << 16 | need_h).
std::unordered_map<std::uint64_t, std::uint32_t> s_size_hints;
// How many times a texture uploaded smaller for lack of VRAM was tried again at full size.
std::unordered_map<std::uint64_t, std::uint8_t> s_vram_retries;
// A texture loaded on a room change shares VRAM with the last room's, which the 3D engine may
// still be drawing: it is tried again this many frames later, up to kVramRetries times.
constexpr std::size_t kVramRetryFrames = 8;
constexpr std::uint8_t kVramRetries = 3;
std::vector<std::uint64_t> s_resize_keys;
constexpr std::size_t kMaxSizeHints = 1024;

[[nodiscard]] inline v16 to_v16(float coord) noexcept {
    const float scaled = coord * static_cast<float>(kV16PerPixel);
    const long v = static_cast<long>(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
    return static_cast<v16>(std::clamp(v, -32768L, 32767L));
}

[[nodiscard]] inline t16 to_t16(float texel) noexcept {
    const float scaled = texel * 16.0f;
    const long v = static_cast<long>(scaled >= 0.0f ? scaled + 0.5f : scaled - 0.5f);
    return static_cast<t16>(std::clamp(v, -32768L, 32767L));
}

[[nodiscard]] v16 next_depth() noexcept {
    const v16 d = s_current_depth;
    if (s_current_depth < kMaxDepthV16) {
        ++s_current_depth;
    }
    return d;
}

[[nodiscard]] Color4 unpack_argb(std::uint32_t argb) noexcept {
    return {
        static_cast<std::uint8_t>((argb >> 16) & 0xFFu),
        static_cast<std::uint8_t>((argb >> 8) & 0xFFu),
        static_cast<std::uint8_t>(argb & 0xFFu),
        static_cast<std::uint8_t>((argb >> 24) & 0xFFu),
    };
}

[[nodiscard]] Color4 unpack_tint_opacity(unsigned tint, double opacity) noexcept {
    const auto a = static_cast<std::uint8_t>(std::clamp(static_cast<float>(opacity), 0.0f, 1.0f) * 255.0f + 0.5f);
    return {
        static_cast<std::uint8_t>((tint >> 16) & 0xFFu),
        static_cast<std::uint8_t>((tint >> 8) & 0xFFu),
        static_cast<std::uint8_t>(tint & 0xFFu),
        a,
    };
}

[[nodiscard]] std::uint32_t make_poly_fmt(std::uint8_t alpha8, bool &visible) noexcept {
    if (!s_blend_enabled) {
        visible = true;
        return POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
    }
    const std::uint32_t alpha5 = (static_cast<std::uint32_t>(alpha8) * 31u + 127u) / 255u;
    if (alpha5 == 0u) {
        // POLY_ALPHA(0) renders wireframe on DS hardware; skip invisible geometry instead.
        visible = false;
        return 0u;
    }
    visible = true;
    if (alpha5 < 31u) {
        const std::uint32_t id = s_poly_id;
        s_poly_id = (s_poly_id >= 62u) ? 1u : (s_poly_id + 1u);
        return POLY_ALPHA(alpha5) | POLY_CULL_NONE | POLY_ID(id);
    }
    return POLY_ALPHA(31) | POLY_CULL_NONE | POLY_ID(0);
}

[[nodiscard]] int next_pow2_clamped(int val, int min_dim, int max_dim) noexcept {
    int p = min_dim;
    while (p < val && p < max_dim) {
        p <<= 1;
    }
    return std::clamp(p, min_dim, max_dim);
}

// Texture size for an image of width x height that shows at most cap_w x cap_h pixels on screen
// (0 = unknown). The DS samples without filtering, so texels beyond the screen size only cost
// VRAM: a 640x480 battle shows at 40%, and its full-size textures do not all fit.
void choose_tex_size(int width, int height, int cap_w, int cap_h, int &tex_w, int &tex_h, int bits = 16) noexcept {
    const int want_w = cap_w > 0 ? std::min(width, std::max(cap_w, 8)) : width;
    const int want_h = cap_h > 0 ? std::min(height, std::max(cap_h, 8)) : height;
    tex_w = next_pow2_clamped(want_w, 8, 512);
    tex_h = next_pow2_clamped(want_h, 8, 512);
    while (static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h) * static_cast<std::size_t>(bits) / 8u >
               kMaxSingleTexBytes &&
           (tex_w > 8 || tex_h > 8)) {
        if (tex_w >= tex_h && tex_w > 8) {
            tex_w >>= 1;
        } else if (tex_h > 8) {
            tex_h >>= 1;
        }
    }
}

// True when an image of size texels shows at cap pixels or fewer, at most 85% of its size (a
// 640x480 battle shows at 40%, a 320x240 view shown whole at 80%). The texture then holds the image at exactly the size it shows,
// shrunk by shrink_soft: the DS samples without filtering, and dropping 3 texels in 5 breaks
// the strokes of letters.
[[nodiscard]] bool strong_shrink(int size, int cap) noexcept {
    return cap > 0 && cap * 20 <= size * 17;
}

// The texels of an image of width x height that a texture of tex_w x tex_h holds for an image
// that shows at cap_w x cap_h pixels (0 = unknown).
void choose_used_size(int width, int height, int cap_w, int cap_h, int tex_w, int tex_h, int &used_w,
                      int &used_h) noexcept {
    used_w = std::min(width, tex_w);
    used_h = std::min(height, tex_h);
    if (strong_shrink(width, cap_w))
        used_w = std::min(used_w, cap_w);
    if (strong_shrink(height, cap_h))
        used_h = std::min(used_h, cap_h);
}

// x / n without the DSi's software division, for the colour averages of the shrinking code:
// x * (2^18 / n + 1) >> 18 equals x / n for every n <= 64 and x <= max(7936, 33 n) (checked
// exhaustively), which covers a sum of 5-bit channels plus rounding.
constexpr std::array<std::uint32_t, 65> make_reciprocals() {
    std::array<std::uint32_t, 65> table{};
    for (unsigned n = 1; n < table.size(); ++n)
        table[n] = (1u << 18) / n + 1u;
    return table;
}
constexpr auto kReciprocals = make_reciprocals();
inline unsigned small_div(unsigned x, unsigned n) noexcept {
    return n < kReciprocals.size() ? (x * kReciprocals[n]) >> 18 : x / n;
}

// Shrinks width x height texels, read by fetch(x, y) as RGB5A1, to used_w x used_h in dst (rows
// tex_w apart). Each texel looks at 4x4 points of its footprint: at least 4 opaque ones make it
// opaque, in their average colour dimmed by how much of it they cover. Strokes thinner than a
// texel stay visible, with grey edges where a filtered image would have them.
template <typename Fetch>
void shrink_soft(int width, int height, int used_w, int used_h, int tex_w, std::uint16_t *dst,
                 const Fetch &fetch) noexcept {
    // The 4 sample columns of each texel, worked out once instead of per row (textures are at
    // most 512 wide; anything wider works them out per texel).
    static std::array<std::uint16_t, 512 * 4> columns;
    const bool use_columns = used_w <= 512;
    const auto column = [&](int dx, int i) {
        return std::min(width - 1, ((dx * 8 + i * 2 + 1) * width) / (used_w * 8));
    };
    for (int dx = 0; use_columns && dx < used_w; ++dx)
        for (int i = 0; i < 4; ++i)
            columns[static_cast<std::size_t>(dx) * 4 + static_cast<std::size_t>(i)] =
                static_cast<std::uint16_t>(column(dx, i));
    for (int dy = 0; dy < used_h; ++dy) {
        int sy[4];
        for (int j = 0; j < 4; ++j)
            sy[j] = std::min(height - 1, ((dy * 8 + j * 2 + 1) * height) / (used_h * 8));
        std::uint16_t *row = dst + static_cast<std::size_t>(dy) * static_cast<std::size_t>(tex_w);
        for (int dx = 0; dx < used_w; ++dx) {
            unsigned r = 0, g = 0, b = 0, n = 0;
            for (int i = 0; i < 4; ++i) {
                const int sx = use_columns ? columns[static_cast<std::size_t>(dx) * 4 + static_cast<std::size_t>(i)]
                                           : column(dx, i);
                for (int j = 0; j < 4; ++j) {
                    const std::uint16_t c = fetch(sx, sy[j]);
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
            // Average colour, times min(1, 1.6 * coverage) with coverage n / 16.
            const unsigned level = std::min(16u, n * 8u / 5u);
            const auto dim = [&](unsigned sum) { return (small_div(sum * level, n) + 8u) / 16u; };
            row[dx] = static_cast<std::uint16_t>(0x8000u | dim(r) | (dim(g) << 5) | (dim(b) << 10));
        }
    }
}

// shrink_soft for RGB5A1 source texels already in memory, as dsi_gpu_preload_rgb5a1 has them:
// the same samples and the same arithmetic, but the 4 sample rows are pointers worked out once
// per output row, and red and blue are summed in one register (16 samples of 5 bits stay below
// bit 10, where blue starts). Compiled as ARM code, which does this loop in about half the
// cycles of Thumb-1. A battle's backgrounds and sprites (640x480 in Undertale) are shrunk with
// this when they are first drawn.
__attribute__((target("arm"), noinline)) void shrink_soft_rgb5a1(const std::uint16_t *pixels, int width, int height,
                                                                int used_w, int used_h, int tex_w,
                                                                std::uint16_t *dst) noexcept {
    static std::array<std::uint16_t, 512 * 4> columns;
    if (used_w > 512) {
        shrink_soft(width, height, used_w, used_h, tex_w, dst, [&](int sx, int sy) -> std::uint16_t {
            return pixels[static_cast<std::size_t>(sy) * static_cast<std::size_t>(width) + static_cast<std::size_t>(sx)];
        });
        return;
    }
    for (int dx = 0; dx < used_w; ++dx)
        for (int i = 0; i < 4; ++i)
            columns[static_cast<std::size_t>(dx) * 4 + static_cast<std::size_t>(i)] = static_cast<std::uint16_t>(
                std::min(width - 1, ((dx * 8 + i * 2 + 1) * width) / (used_w * 8)));
    for (int dy = 0; dy < used_h; ++dy) {
        const std::uint16_t *rows[4];
        for (int j = 0; j < 4; ++j)
            rows[j] = pixels + static_cast<std::size_t>(std::min(height - 1, ((dy * 8 + j * 2 + 1) * height) /
                                                                                  (used_h * 8))) *
                                   static_cast<std::size_t>(width);
        std::uint16_t *row = dst + static_cast<std::size_t>(dy) * static_cast<std::size_t>(tex_w);
        const std::uint16_t *col = columns.data();
        for (int dx = 0; dx < used_w; ++dx, col += 4) {
            unsigned rb = 0, g = 0, n = 0;
            for (int i = 0; i < 4; ++i) {
                const unsigned sx = col[i];
                for (int j = 0; j < 4; ++j) {
                    const unsigned c = rows[j][sx];
                    if (c & 0x8000u) {
                        ++n;
                        rb += c & 0x7C1Fu;
                        g += c & 0x03E0u;
                    }
                }
            }
            if (n < 4) {
                row[dx] = 0;
                continue;
            }
            const unsigned r = rb & 0x3FFu, b = rb >> 10;
            g >>= 5;
            const unsigned level = std::min(16u, n * 8u / 5u);
            const auto dim = [&](unsigned sum) { return (small_div(sum * level, n) + 8u) / 16u; };
            row[dx] = static_cast<std::uint16_t>(0x8000u | dim(r) | (dim(g) << 5) | (dim(b) << 10));
        }
    }
}

// Shrinking by block averages: each texel is the average of the opaque source texels of its
// block (so edges do not darken), which keeps thin lines and text that picking one texel would
// drop; it stays transparent unless at least half of the block is opaque. In ARM code, with the
// source columns worked out once per texture (the DSi divides in software) and red and blue
// summed in one register while the block has at most 32 texels.
__attribute__((target("arm"), noinline)) void shrink_box_rgb5a1(const std::uint16_t *pixels, int width, int height,
                                                               int used_w, int used_h, int tex_w,
                                                               std::uint16_t *dst) noexcept {
    static std::array<std::uint16_t, 512 * 2> columns;
    const bool use_columns = used_w <= 512;
    const auto first_column = [&](int dx) { return dx * width / used_w; };
    const auto end_column = [&](int dx, int sx0) { return std::max(sx0 + 1, (dx + 1) * width / used_w); };
    for (int dx = 0; use_columns && dx < used_w; ++dx) {
        const int sx0 = first_column(dx);
        columns[static_cast<std::size_t>(dx) * 2] = static_cast<std::uint16_t>(sx0);
        columns[static_cast<std::size_t>(dx) * 2 + 1] = static_cast<std::uint16_t>(end_column(dx, sx0));
    }
    for (int dy = 0; dy < used_h; ++dy) {
        std::uint16_t *dst_row = dst + static_cast<std::size_t>(dy) * static_cast<std::size_t>(tex_w);
        const int sy0 = dy * height / used_h;
        const int sy1 = std::max(sy0 + 1, (dy + 1) * height / used_h);
        for (int dx = 0; dx < used_w; ++dx) {
            const int sx0 = use_columns ? columns[static_cast<std::size_t>(dx) * 2] : first_column(dx);
            const int sx1 = use_columns ? columns[static_cast<std::size_t>(dx) * 2 + 1] : end_column(dx, sx0);
            const unsigned total = static_cast<unsigned>((sx1 - sx0) * (sy1 - sy0));
            unsigned r = 0, g = 0, b = 0, opaque = 0;
            if (total <= 32) {
                unsigned rb = 0;
                for (int sy = sy0; sy < sy1; ++sy) {
                    const std::uint16_t *src = pixels + static_cast<std::size_t>(sy) * static_cast<std::size_t>(width);
                    for (int sx = sx0; sx < sx1; ++sx) {
                        const unsigned c = src[sx];
                        if (c & 0x8000u) {
                            ++opaque;
                            rb += c & 0x7C1Fu;
                            g += c & 0x03E0u;
                        }
                    }
                }
                r = rb & 0x3FFu;
                b = rb >> 10;
                g >>= 5;
            } else {
                for (int sy = sy0; sy < sy1; ++sy) {
                    const std::uint16_t *src = pixels + static_cast<std::size_t>(sy) * static_cast<std::size_t>(width);
                    for (int sx = sx0; sx < sx1; ++sx) {
                        const unsigned c = src[sx];
                        if (c & 0x8000u) {
                            ++opaque;
                            r += c & 31u;
                            g += (c >> 5) & 31u;
                            b += (c >> 10) & 31u;
                        }
                    }
                }
            }
            dst_row[dx] = (opaque * 2 >= total && opaque > 0)
                              ? static_cast<std::uint16_t>(0x8000u | small_div(r + opaque / 2, opaque) |
                                                           (small_div(g + opaque / 2, opaque) << 5) |
                                                           (small_div(b + opaque / 2, opaque) << 10))
                              : 0u;
        }
    }
}

void size_hint(std::uint64_t key, int &cap_w, int &cap_h) noexcept {
    cap_w = cap_h = 0;
    const auto it = s_size_hints.find(key);
    if (it != s_size_hints.end()) {
        cap_w = static_cast<int>(it->second >> 16);
        cap_h = static_cast<int>(it->second & 0xFFFFu);
    }
}

[[nodiscard]] int to_ds_tex_size_enum(int dim) noexcept {
    switch (dim) {
    case 8: return TEXTURE_SIZE_8;
    case 16: return TEXTURE_SIZE_16;
    case 32: return TEXTURE_SIZE_32;
    case 64: return TEXTURE_SIZE_64;
    case 128: return TEXTURE_SIZE_128;
    case 256: return TEXTURE_SIZE_256;
    case 512: return TEXTURE_SIZE_512;
    default: return TEXTURE_SIZE_8;
    }
}

[[nodiscard]] std::uint16_t argb_to_rgb5a1(std::uint32_t px) noexcept {
    const std::uint32_t a = (px >> 24) & 0xFFu;
    if (a < 128u) {
        return 0u;
    }
    const std::uint32_t r = (px >> 19) & 0x1Fu;
    const std::uint32_t g = (px >> 11) & 0x1Fu;
    const std::uint32_t b = (px >> 3) & 0x1Fu;
    return static_cast<std::uint16_t>(RGB15(r, g, b) | BIT(15));
}

void apply_alpha_test_hw() noexcept {
    glEnable(GL_ALPHA_TEST);
    if (!s_alpha_test_enabled) {
        // Keep alpha test enabled with threshold 0 so A=0 texels in RGB5A1 textures
        // never write depth or draw black cutouts when blending is disabled.
        glAlphaFunc(0);
        return;
    }
    const int ref5 = static_cast<int>(std::clamp(s_alpha_test_ref, 0.0f, 1.0f) * 31.0f + 0.5f);
    glAlphaFunc(std::clamp(ref5, 0, 31));
}

void apply_matrices() noexcept {
    // Express the orthographic bounds in kCoordScale-divided units (1/128th of a pixel)
    // so glOrthof32's 20.12 fixed-point reciprocal keeps full precision for 640x480.
    const int ortho_w = std::max(1, (s_viewport_w << 12) / kCoordScale);
    // A hair under the full height (about half a screen pixel), so the polygons that reach the
    // bottom edge also cover the screen's last row: the console left it to the rear plane (the
    // room colour, a yellow line under Snowdin's town).
    const int ortho_h = std::max(1, (s_viewport_h << 12) / kCoordScale - std::max(1, (s_viewport_h << 12) / kCoordScale / 384));
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof32(0, ortho_w, ortho_h, 0, inttof32(-1), inttof32(1));
    glMatrixMode(GL_TEXTURE);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

void ensure_hw_initialized() noexcept {
    if (s_hw_initialized) {
        return;
    }
    lcdMainOnTop();
    videoSetMode(MODE_0_3D);

    vramSetBankA(VRAM_A_TEXTURE);
    vramSetBankB(VRAM_B_TEXTURE);
    vramSetBankD(VRAM_D_TEXTURE);
    // Palettes of the 16 and 256 colour textures (see prepare_texels).
    vramSetBankE(VRAM_E_TEX_PALETTE);
    vramSetBankF(VRAM_F_TEX_PALETTE_SLOT4);
    vramSetBankG(VRAM_G_TEX_PALETTE_SLOT5);

    glInit();
    glLockVRAMBank(VRAM_C);
    glEnable(GL_TEXTURE_2D | (s_blend_enabled ? GL_BLEND : 0));
    apply_alpha_test_hw();
    glClearColor(2, 2, 6, 31);
    glClearPolyID(63);
    glClearDepth(0x7FFF);
    glViewport(0, 0, 255, 191);
    apply_matrices();
    glFlush(0);
    swiWaitForVBlank();

    s_hw_initialized = true;
}

// Upload staging buffers stay small between uploads: a big one is freed right after use, so a
// single large texture does not keep hundreds of KB of the heap for the rest of the game.
constexpr std::size_t kKeepStagingElems = 16 * 1024;
// A texture's texels as the DS keeps them in VRAM: with at most 15 opaque colours, 4 bits a
// texel; with at most 255, 8 bits; else RGB5A1. Index 0 is transparent. Snowdin's buildings and
// most sprites have few colours: a quarter or half of the VRAM lets them stay at full size
// where 16-bit texels did not fit (a house drawn from a 64x64 texture).
bool evict_one_stale_lru() noexcept;

// Bits a texel the image will need in VRAM: 4 with at most 15 opaque colours, 8 with at most
// 255, else 16 (as prepare_texels decides; a shrunk texture can have more colours, which only
// costs VRAM).
int texel_bits(const std::uint16_t *pixels, std::size_t n) noexcept {
    std::array<std::uint16_t, 512> keys{};
    int count = 1;
    std::uint16_t last = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint16_t c = pixels[i];
        if (!(c & 0x8000u) || c == last)
            continue;
        last = c;
        unsigned h = (static_cast<unsigned>(c) * 40503u >> 7) & 511u;
        while (keys[h] != 0 && keys[h] != c)
            h = (h + 1) & 511u;
        if (keys[h] == 0) {
            if (count == 256)
                return 16;
            keys[h] = c;
            ++count;
        }
    }
    return count <= 16 ? 4 : 8;
}

struct PreparedTexels {
    const void *data = nullptr;
    GL_TEXTURE_TYPE_ENUM type = GL_RGBA;
    int colors = 0; // palette entries; 0 for RGB5A1
    std::size_t bytes = 0;
};
std::vector<std::uint8_t> s_index_buf;
std::array<std::uint16_t, 256> s_palette{};

PreparedTexels prepare_texels(const std::uint16_t *texels, int tex_w, int tex_h) noexcept {
    const std::size_t n = static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h);
    const PreparedTexels direct{texels, GL_RGBA, 0, n * sizeof(std::uint16_t)};
    if (n < 64 || (n & 1u))
        return direct;
    try {
        s_index_buf.resize(n);
    } catch (const std::bad_alloc &) {
        return direct;
    }
    std::uint8_t *index = s_index_buf.data();
    // Open addressing on the colour (opaque ones have bit 15 set, so 0 means empty).
    std::array<std::uint16_t, 512> keys{};
    std::array<std::uint8_t, 512> values{};
    int count = 1;
    s_palette[0] = 0;
    std::uint16_t last = 0;
    std::uint8_t last_index = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint16_t c = texels[i];
        if (!(c & 0x8000u)) {
            index[i] = 0;
            continue;
        }
        if (c == last) {
            index[i] = last_index;
            continue;
        }
        unsigned h = (static_cast<unsigned>(c) * 40503u >> 7) & 511u;
        while (keys[h] != 0 && keys[h] != c)
            h = (h + 1) & 511u;
        if (keys[h] == 0) {
            if (count == 256)
                return direct;
            keys[h] = c;
            values[h] = static_cast<std::uint8_t>(count);
            s_palette[static_cast<std::size_t>(count)] = c & 0x7FFFu;
            ++count;
        }
        last = c;
        last_index = values[h];
        index[i] = last_index;
    }
    if (count <= 16) {
        // Two texels a byte, the first in the low nibble; in place, as byte i reads 2i and 2i+1.
        for (std::size_t i = 0; i < n / 2; ++i)
            index[i] = static_cast<std::uint8_t>(index[2 * i] | (index[2 * i + 1] << 4));
        for (int k = count; k < 16; ++k)
            s_palette[static_cast<std::size_t>(k)] = 0;
        return {index, GL_RGB16, 16, n / 2};
    }
    const int colors = (count + 7) & ~7;
    for (int k = count; k < colors; ++k)
        s_palette[static_cast<std::size_t>(k)] = 0;
    return {index, GL_RGB256, colors, n};
}

// Uploads prepared texels into the bound texture; RGB5A1 again when its palette finds no room.
// Out of VRAM, only textures unused for two frames may go (see upload_rgb5a1_texture).
int upload_prepared(const PreparedTexels &prep, const std::uint16_t *direct, int size_x, int size_y,
                    std::size_t &bytes) noexcept {
    const int param = TEXGEN_OFF | (prep.colors ? GL_TEXTURE_COLOR0_TRANSPARENT : 0);
    DC_FlushRange(const_cast<void *>(prep.data), prep.bytes);
    int ok = glTexImage2D(0, 0, prep.type, size_x, size_y, 0, param, prep.data);
    while (ok == 0 && evict_one_stale_lru())
        ok = glTexImage2D(0, 0, prep.type, size_x, size_y, 0, param, prep.data);
    bytes = prep.bytes;
#ifdef REGML_DSI_SIMTRACE
    std::printf("TEXUP f=%u type=%d colors=%d bytes=%u ok=%d vram=%uK\n", (unsigned)s_frame_seq, (int)prep.type,
                prep.colors, (unsigned)prep.bytes, ok, (unsigned)(s_tex_vram_bytes / 1024));
#endif
    if (ok == 0 || !prep.colors)
        return ok;
    if (glColorTableEXT(0, 0, prep.colors, 0, 0, s_palette.data()) != 0)
        return ok;
    if (!direct)
        return 0;
    const std::size_t direct_bytes = (prep.type == GL_RGB16 ? prep.bytes * 4 : prep.bytes * 2);
    DC_FlushRange(const_cast<std::uint16_t *>(direct), direct_bytes);
    ok = glTexImage2D(0, 0, GL_RGBA, size_x, size_y, 0, TEXGEN_OFF, direct);
    while (ok == 0 && evict_one_stale_lru())
        ok = glTexImage2D(0, 0, GL_RGBA, size_x, size_y, 0, TEXGEN_OFF, direct);
    bytes = direct_bytes;
    return ok;
}

void trim_staging(std::vector<std::uint16_t> &buffer) noexcept {
    if (buffer.capacity() > kKeepStagingElems)
        std::vector<std::uint16_t>().swap(buffer);
}

void flush_pending_deletes() noexcept {
    // Wait one full rasterization frame before reusing VRAM of retired textures.
    if (!s_prev_delete_textures.empty()) {
        glDeleteTextures(static_cast<int>(s_prev_delete_textures.size()), s_prev_delete_textures.data());
        s_prev_delete_textures.clear();
    }
    s_prev_delete_textures.swap(s_pending_delete_textures);
}

void remember_size(std::uint64_t key, const CachedTexture &tex) noexcept {
    if (tex.need_w <= 0 || tex.need_h <= 0)
        return;
    try {
        if (s_size_hints.size() >= kMaxSizeHints && !s_size_hints.contains(key))
            s_size_hints.clear();
        s_size_hints[key] = static_cast<std::uint32_t>(std::min(tex.need_w, 0xFFFF)) << 16 |
                            static_cast<std::uint32_t>(std::min(tex.need_h, 0xFFFF));
    } catch (const std::bad_alloc &) {
        s_size_hints.clear();
    }
}

bool evict_one_stale_lru() noexcept {
    for (auto it = s_tex_lru.rbegin(); it != s_tex_lru.rend(); ++it) {
        const auto found = s_tex_cache.find(*it);
        if (found == s_tex_cache.end()) {
            s_tex_lru.erase(std::next(it).base());
            return true;
        }
        if (found->second.last_used_frame + 2 <= s_frame_seq) {
            int gl_id = found->second.gl_id;
            if (s_last_cache_key == *it) {
                s_last_cache_key = 0;
                s_last_cache_tex = nullptr;
            }
            s_tex_vram_bytes = (s_tex_vram_bytes >= found->second.bytes) ? (s_tex_vram_bytes - found->second.bytes) : 0;
            remember_size(found->first, found->second);
            ++s_tex_epoch;
            s_tex_cache.erase(found);
            s_tex_lru.erase(std::next(it).base());
            if (gl_id > 0) {
                glDeleteTextures(1, &gl_id);
            }
            return true;
        }
    }
    return false;
}

void evict_one_lru() noexcept {
    if (evict_one_stale_lru() || s_tex_lru.empty()) {
        return;
    }
    const std::uint64_t oldest_key = s_tex_lru.back();
    s_tex_lru.pop_back();
    if (s_last_cache_key == oldest_key) {
        s_last_cache_key = 0;
        s_last_cache_tex = nullptr;
    }
    const auto it = s_tex_cache.find(oldest_key);
    if (it != s_tex_cache.end()) {
        if (it->second.gl_id > 0)
            s_pending_delete_textures.push_back(it->second.gl_id);
        s_tex_vram_bytes = (s_tex_vram_bytes >= it->second.bytes) ? (s_tex_vram_bytes - it->second.bytes) : 0;
        remember_size(it->first, it->second);
        ++s_tex_epoch;
        s_tex_cache.erase(it);
    }
}

// True when the texture's size no longer suits how big the image shows: it holds at least twice
// the texels needed, or fewer than the screen shows and a bigger texture is allowed.
[[nodiscard]] bool wants_resize(const CachedTexture &tex) noexcept {
    if (tex.need_w <= 0 || tex.need_h <= 0 || tex.vram_limited)
        return false;
    // A little bigger (a stalk that breathes, a screen's static) is not worth reading it again.
    if (tex.kept && tex.need_w <= tex.used_w + 2 + tex.used_w / 8 && tex.need_h <= tex.used_h + 2 + tex.used_h / 8)
        return false;
    int want_w = 0, want_h = 0, want_used_w = 0, want_used_h = 0;
    choose_tex_size(tex.orig_w, tex.orig_h, tex.need_w, tex.need_h, want_w, want_h, tex.bits);
    choose_used_size(tex.orig_w, tex.orig_h, tex.need_w, tex.need_h, want_w, want_h, want_used_w, want_used_h);
    return want_w * want_h * 2 <= tex.tex_w * tex.tex_h || want_w > tex.tex_w || want_h > tex.tex_h ||
           want_used_w * want_used_h * 4 <= tex.used_w * tex.used_h * 3 || want_used_w > tex.used_w ||
           want_used_h > tex.used_h;
}

// Notes the on-screen size of a draw of the whole image at dw x dh, or of the fraction
// frac_u x frac_v of it; measured once a frame per texture.
void note_draw_size(std::uint64_t key, CachedTexture &tex, double dw, double dh, float frac_u, float frac_v) noexcept {
    if (tex.measured_frame == s_frame_seq && !tex.resize_pending)
        return;
    tex.measured_frame = s_frame_seq;
    if (tex.vram_limited && !tex.resize_pending && s_frame_seq >= tex.uploaded_frame + kVramRetryFrames) {
        const auto tries = s_vram_retries.find(key);
        if (tries == s_vram_retries.end() || tries->second < kVramRetries) {
            try {
                s_resize_keys.push_back(key);
                tex.resize_pending = true;
            } catch (const std::bad_alloc &) {
            }
        }
    }
    const float fu = std::fabs(frac_u), fv = std::fabs(frac_v);
    if (!(fu > 0.0f) || !(fv > 0.0f))
        return;
    // dw and dh are in viewport units; the 3D engine shows the viewport on 256x192 pixels.
    const float to_screen_x = 256.0f / static_cast<float>(std::max(1, s_viewport_w));
    const float to_screen_y = 192.0f / static_cast<float>(std::max(1, s_viewport_h));
    const float sw = std::fabs(static_cast<float>(dw)) * to_screen_x / fu;
    const float sh = std::fabs(static_cast<float>(dh)) * to_screen_y / fv;
    if (!(sw < 4096.0f) || !(sh < 4096.0f))
        return;
    // Rounded up, but 16.01 (a 20-pixel tile at 80%, computed in floats) is 16.
    const int need_w = static_cast<int>(sw + 0.95f), need_h = static_cast<int>(sh + 0.95f);
    if (need_w <= tex.need_w && need_h <= tex.need_h)
        return;
    tex.need_w = std::max(tex.need_w, need_w);
    tex.need_h = std::max(tex.need_h, need_h);
    if (!tex.resize_pending && wants_resize(tex)) {
        try {
            s_resize_keys.push_back(key);
            tex.resize_pending = true;
        } catch (const std::bad_alloc &) {
        }
    }
}

// At the end of a frame, drops the textures whose size no longer suits; the next draw uploads
// them again at the size they show. Their GL names are freed a frame later, as for the LRU.
void resize_textures() noexcept {
    for (const auto key : s_resize_keys) {
        const auto it = s_tex_cache.find(key);
        if (it == s_tex_cache.end() || !it->second.resize_pending)
            continue;
        it->second.resize_pending = false;
        if (it->second.vram_limited) {
            try {
                if (s_vram_retries.size() >= 256 && !s_vram_retries.contains(key))
                    s_vram_retries.clear();
                ++s_vram_retries[key];
            } catch (const std::bad_alloc &) {
                s_vram_retries.clear();
                continue;
            }
        } else if (!wants_resize(it->second)) {
            continue;
        }
        if (s_last_cache_key == key) {
            s_last_cache_key = 0;
            s_last_cache_tex = nullptr;
        }
        if (it->second.gl_id > 0)
            s_pending_delete_textures.push_back(it->second.gl_id);
        s_tex_lru.erase(it->second.lru_it);
        s_tex_vram_bytes = (s_tex_vram_bytes >= it->second.bytes) ? (s_tex_vram_bytes - it->second.bytes) : 0;
        remember_size(key, it->second);
        ++s_tex_epoch;
        s_tex_cache.erase(it);
    }
    s_resize_keys.clear();
}

bool upload_rgb5a1_texture(std::span<const std::uint32_t> pixels,
                           int stride,
                           int left,
                           int top,
                           int width,
                           int height,
                           int &out_gl_id,
                           int &out_tex_w,
                           int &out_tex_h,
                           int &out_used_w,
                           int &out_used_h,
                           std::size_t &out_bytes,
                           int cap_w = 0,
                           int cap_h = 0) {
    if (width <= 0 || height <= 0 || stride <= 0 || pixels.empty()) {
        return false;
    }
    ensure_hw_initialized();

    int tex_w = 0, tex_h = 0;
    choose_tex_size(width, height, cap_w, cap_h, tex_w, tex_h);

    int gl_id = 0;
    glGenTextures(1, &gl_id);
    if (gl_id <= 0) {
        return false;
    }
    s_bound_gl_id = gl_id;
    glBindTexture(0, gl_id);

    const std::size_t total_src = pixels.size();
    static std::vector<std::uint16_t> buf;

    for (int attempt = 0; attempt < 6; ++attempt) {
        int used_w = 0, used_h = 0;
        choose_used_size(width, height, cap_w, cap_h, tex_w, tex_h, used_w, used_h);
        const bool soft = (used_w < width || used_h < height) && (strong_shrink(width, cap_w) || strong_shrink(height, cap_h));
        const std::size_t tex_bytes =
            static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h) * sizeof(std::uint16_t);

        while (!s_tex_lru.empty() &&
               (s_tex_cache.size() >= kMaxCachedTextures || s_tex_vram_bytes + tex_bytes > kMaxTexVramBytes)) {
            if (!evict_one_stale_lru()) {
                evict_one_lru();
            }
        }

        const std::size_t tex_pixels = static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h);
        if (used_w == tex_w && used_h == tex_h) {
            buf.resize(tex_pixels);
        } else {
            buf.assign(tex_pixels, 0u);
        }
        const bool resample_x = (used_w != width);
        const bool resample_y = (used_h != height);
        const bool fast_bounds = !resample_x && !resample_y && left >= 0 && top >= 0 && left + used_w <= stride;

        if (soft) {
            shrink_soft(width, height, used_w, used_h, tex_w, buf.data(), [&](int sx, int sy) -> std::uint16_t {
                const int col = left + sx, row = top + sy;
                if (col < 0 || col >= stride || row < 0)
                    return 0;
                const std::size_t idx =
                    static_cast<std::size_t>(row) * static_cast<std::size_t>(stride) + static_cast<std::size_t>(col);
                return idx < total_src ? argb_to_rgb5a1(pixels[idx]) : 0;
            });
        }
        for (int dy = 0; dy < (soft ? 0 : used_h); ++dy) {
            const int sy = resample_y ? (dy * height / used_h) : dy;
            const int row = top + sy;
            if (row < 0) {
                continue;
            }
            const std::size_t row_off = static_cast<std::size_t>(row) * static_cast<std::size_t>(stride);
            if (row_off >= total_src) {
                break;
            }
            std::uint16_t *dst_row = buf.data() + static_cast<std::size_t>(dy) * static_cast<std::size_t>(tex_w);
            if (fast_bounds && row_off + static_cast<std::size_t>(left + used_w) <= total_src) {
                const std::uint32_t *src_row = pixels.data() + row_off + static_cast<std::size_t>(left);
                for (int dx = 0; dx < used_w; ++dx) {
                    dst_row[dx] = argb_to_rgb5a1(src_row[dx]);
                }
            } else {
                for (int dx = 0; dx < used_w; ++dx) {
                    const int sx = resample_x ? (dx * width / used_w) : dx;
                    const int col = left + sx;
                    if (col < 0 || col >= stride) {
                        continue;
                    }
                    const std::size_t idx = row_off + static_cast<std::size_t>(col);
                    if (idx < total_src) {
                        dst_row[dx] = argb_to_rgb5a1(pixels[idx]);
                    }
                }
            }
        }

        const int size_x = to_ds_tex_size_enum(tex_w);
        const int size_y = to_ds_tex_size_enum(tex_h);
        // Out of VRAM: free only textures unused for two frames. The 3D engine draws a frame's
        // polygons while the next one runs, so VRAM of a texture used in this frame or the one
        // on screen must not be overwritten: its polygons would show the new texture instead.
        std::size_t uploaded_bytes = tex_bytes;
        const int ok = upload_prepared(prepare_texels(buf.data(), tex_w, tex_h), buf.data(), size_x, size_y,
                                       uploaded_bytes);
        trim_staging(buf);
        if (ok != 0) {
            ++g_dsi_stat_uploads;
            out_gl_id = gl_id;
            out_tex_w = tex_w;
            out_tex_h = tex_h;
            out_used_w = used_w;
            out_used_h = used_h;
            out_bytes = uploaded_bytes;
            return true;
        }
        if (tex_w <= 8 && tex_h <= 8) {
            break;
        }
        if (tex_w >= tex_h && tex_w > 8) {
            tex_w >>= 1;
        } else if (tex_h > 8) {
            tex_h >>= 1;
        }
    }

    ++g_dsi_stat_upload_fails;
    glDeleteTextures(1, &gl_id);
    return false;
}

void draw_textured_quad_internal(int gl_id,
                                 int used_w,
                                 int used_h,
                                 double x,
                                 double y,
                                 double dw,
                                 double dh,
                                 float u0,
                                 float v0,
                                 float u1,
                                 float v1,
                                 double angle,
                                 unsigned tint,
                                 double opacity) noexcept {
    if (dw == 0.0 || dh == 0.0 || gl_id <= 0) {
        return;
    }
    float fx = static_cast<float>(x);
    float fy = static_cast<float>(y);
    float fdw = static_cast<float>(dw);
    float fdh = static_cast<float>(dh);
    const float fvw = static_cast<float>(s_viewport_w);
    const float fvh = static_cast<float>(s_viewport_h);
    if (angle == 0.0) {
        const float min_x = std::min(fx, fx + fdw);
        const float max_x = std::max(fx, fx + fdw);
        const float min_y = std::min(fy, fy + fdh);
        const float max_y = std::max(fy, fy + fdh);
        if (max_x <= 0.0f || min_x >= fvw || max_y <= 0.0f || min_y >= fvh) {
            return;
        }
        if (min_x < -1023.0f || max_x > 1023.0f) {
            const float cx0 = std::clamp(fx, 0.0f, fvw);
            const float cx1 = std::clamp(fx + fdw, 0.0f, fvw);
            if (cx0 == cx1) {
                return;
            }
            const float t0 = (cx0 - fx) / fdw;
            const float t1 = (cx1 - fx) / fdw;
            const float nu0 = u0 + (u1 - u0) * t0;
            const float nu1 = u0 + (u1 - u0) * t1;
            u0 = nu0;
            u1 = nu1;
            fx = cx0;
            fdw = cx1 - cx0;
        }
        if (min_y < -1023.0f || max_y > 1023.0f) {
            const float cy0 = std::clamp(fy, 0.0f, fvh);
            const float cy1 = std::clamp(fy + fdh, 0.0f, fvh);
            if (cy0 == cy1) {
                return;
            }
            const float t0 = (cy0 - fy) / fdh;
            const float t1 = (cy1 - fy) / fdh;
            const float nv0 = v0 + (v1 - v0) * t0;
            const float nv1 = v0 + (v1 - v0) * t1;
            v0 = nv0;
            v1 = nv1;
            fy = cy0;
            fdh = cy1 - cy0;
        }
    }
    ensure_hw_initialized();
    const Color4 c = unpack_tint_opacity(tint, opacity);
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(c.a, visible);
    if (!visible) {
        return;
    }

    if (s_bound_gl_id != gl_id) {
        s_bound_gl_id = gl_id;
        glBindTexture(0, gl_id);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        glPolyFmt(fmt);
    }
    const std::uint32_t color_key =
        (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        glColor3b(c.r, c.g, c.b);
    }

    const t16 s0 = to_t16(u0 * static_cast<float>(used_w));
    const t16 t0 = to_t16(v0 * static_cast<float>(used_h));
    const t16 s1 = to_t16(u1 * static_cast<float>(used_w));
    const t16 t1 = to_t16(v1 * static_cast<float>(used_h));
    const v16 z = next_depth();

    glBegin(GL_QUAD);
    if (angle == 0.0) {
        const v16 vx0 = to_v16(fx);
        const v16 vy0 = to_v16(fy);
        const v16 vx1 = to_v16(fx + fdw);
        const v16 vy1 = to_v16(fy + fdh);
        glTexCoord2t16(s0, t0);
        glVertex3v16(vx0, vy0, z);
        glTexCoord2t16(s1, t0);
        glVertex3v16(vx1, vy0, z);
        glTexCoord2t16(s1, t1);
        glVertex3v16(vx1, vy1, z);
        glTexCoord2t16(s0, t1);
        glVertex3v16(vx0, vy1, z);
    } else {
        const DsiTurn &turn = dsi_turn(angle);
        const float cs = turn.fc;
        const float sn = turn.fs;
        const float wx = fdw * cs;
        const float wy = -fdw * sn;
        const float hx = fdh * sn;
        const float hy = fdh * cs;
        glTexCoord2t16(s0, t0);
        glVertex3v16(to_v16(fx), to_v16(fy), z);
        glTexCoord2t16(s1, t0);
        glVertex3v16(to_v16(fx + wx), to_v16(fy + wy), z);
        glTexCoord2t16(s1, t1);
        glVertex3v16(to_v16(fx + wx + hx), to_v16(fy + wy + hy), z);
        glTexCoord2t16(s0, t1);
        glVertex3v16(to_v16(fx + hx), to_v16(fy + hy), z);
    }
    glEnd();

    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
    s_last_texture_id = static_cast<std::uint32_t>(gl_id);
}

inline void touch_lru(CachedTexture &tex) noexcept {
    if (tex.last_used_frame != s_frame_seq) {
        tex.last_used_frame = s_frame_seq;
        s_tex_lru.splice(tex.kept ? s_tex_lru.end() : s_tex_lru.begin(), s_tex_lru, tex.lru_it);
    }
}

inline CachedTexture *lookup_cached_tex(std::uint64_t key) noexcept {
    if (key == 0) {
        return nullptr;
    }
    if (s_last_cache_key == key && s_last_cache_tex != nullptr) {
        return s_last_cache_tex;
    }
    const auto it = s_tex_cache.find(key);
    if (it == s_tex_cache.end()) {
        return nullptr;
    }
    s_last_cache_key = key;
    s_last_cache_tex = &it->second;
    return s_last_cache_tex;
}

} // namespace

void dsi_gpu_begin() {
    ensure_hw_initialized();
    if (!s_in_frame) {
        s_in_frame = true;
        s_poly_id = 1;
        s_current_depth = kMinDepthV16;
        s_frame_draw_calls = 0;
        s_flush_draw_calls = 0;
        s_bound_gl_id = -1;
        s_bound_poly_fmt = 0xFFFFFFFFu;
        s_bound_color = 0xFFFFFFFFu;
        s_textures_used.clear();
        apply_matrices();
    }
}

void dsi_gpu_flush() {
    // Geometry commands are queued directly to GX FIFO; glFlush happens in present().
    if (!s_rear_plane_set) {
        glClearColor(0, 0, 0, 31);
    }
    s_rear_plane_set = false;
}

void dsi_gpu_presented() {
    s_in_frame = false;
    ++s_frame_seq;
    resize_textures();
    flush_pending_deletes();
    s_poly_id = 1;
    s_current_depth = kMinDepthV16;
}

void dsi_gpu_box(double x, double y, double width, double height, std::uint32_t rgba) {
    if (width <= 0.0 || height <= 0.0) {
        return;
    }
    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    const float fw = static_cast<float>(width);
    const float fh = static_cast<float>(height);
    const float fvw = static_cast<float>(s_viewport_w);
    const float fvh = static_cast<float>(s_viewport_h);
    const float cx0 = std::clamp(fx, 0.0f, fvw);
    const float cy0 = std::clamp(fy, 0.0f, fvh);
    const float cx1 = std::clamp(fx + fw, 0.0f, fvw);
    const float cy1 = std::clamp(fy + fh, 0.0f, fvh);
    if (cx1 <= cx0 || cy1 <= cy0) {
        return;
    }
    ensure_hw_initialized();
    const Color4 c = unpack_argb(rgba);
    // The frame's first draw filling the whole screen with an opaque colour (the room colour
    // clear) is the rear plane's job: the 3D engine paints it for free, where a polygon adds a
    // full-width layer to every line (with many layers on a line the line buffer runs late,
    // which shows as black stripes).
    if (s_frame_draw_calls == 0 && cx0 <= 0.0f && cy0 <= 0.0f && cx1 >= fvw && cy1 >= fvh && c.a == 255) {
        glClearColor(c.r >> 3, c.g >> 3, c.b >> 3, 31);
        s_rear_plane_set = true;
        return;
    }
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(c.a, visible);
    if (!visible) {
        return;
    }

    if (s_bound_gl_id != 0) {
        s_bound_gl_id = 0;
        glBindTexture(0, 0);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        glPolyFmt(fmt);
    }
    const std::uint32_t color_key =
        (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        glColor3b(c.r, c.g, c.b);
    }

    const v16 x0 = to_v16(cx0);
    const v16 y0 = to_v16(cy0);
    const v16 x1 = to_v16(cx1);
    const v16 y1 = to_v16(cy1);
    const v16 z = next_depth();

    glBegin(GL_QUAD);
    glVertex3v16(x0, y0, z);
    glVertex3v16(x1, y0, z);
    glVertex3v16(x1, y1, z);
    glVertex3v16(x0, y1, z);
    glEnd();

    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
}

void dsi_gpu_box_batch_begin() {}

void dsi_gpu_box_batch_end() {}

void dsi_gpu_triangle(double x1, double y1, double x2, double y2, double x3, double y3, std::uint32_t rgba) {
    ensure_hw_initialized();
    const Color4 c = unpack_argb(rgba);
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(c.a, visible);
    if (!visible) {
        return;
    }

    if (s_bound_gl_id != 0) {
        s_bound_gl_id = 0;
        glBindTexture(0, 0);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        glPolyFmt(fmt);
    }
    const std::uint32_t color_key =
        (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        glColor3b(c.r, c.g, c.b);
    }
    const v16 z = next_depth();

    glBegin(GL_TRIANGLES);
    glVertex3v16(to_v16(x1), to_v16(y1), z);
    glVertex3v16(to_v16(x2), to_v16(y2), z);
    glVertex3v16(to_v16(x3), to_v16(y3), z);
    glEnd();

    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
}

namespace {
constexpr int kCircleSegments = 16;
// Q14 unit circle; sin(a) = cos(a - 90 degrees).
constexpr std::int16_t kCircleCosQ[kCircleSegments] = {
    16384, 15137, 11585, 6270, 0, -6270, -11585, -15137,
    -16384, -15137, -11585, -6270, 0, 6270, 11585, 15137,
};
constexpr float kCos16[kCircleSegments] = {
    1.0000000f,  0.9238795f,  0.7071068f,  0.3826834f,
    0.0000000f, -0.3826834f, -0.7071068f, -0.9238795f,
   -1.0000000f, -0.9238795f, -0.7071068f, -0.3826834f,
    0.0000000f,  0.3826834f,  0.7071068f,  0.9238795f,
};
constexpr float kSin16[kCircleSegments] = {
    0.0000000f,  0.3826834f,  0.7071068f,  0.9238795f,
    1.0000000f,  0.9238795f,  0.7071068f,  0.3826834f,
    0.0000000f, -0.3826834f, -0.7071068f, -0.9238795f,
   -1.0000000f, -0.9238795f, -0.7071068f, -0.3826834f,
};
// Untextured polygon state for a circle; false when it would not show.
bool begin_circle_state(std::uint32_t rgba, v16 &z) {
    ensure_hw_initialized();
    const Color4 c = unpack_argb(rgba);
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(c.a, visible);
    if (!visible) {
        return false;
    }
    if (s_bound_gl_id != 0) {
        s_bound_gl_id = 0;
        glBindTexture(0, 0);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        glPolyFmt(fmt);
    }
    const std::uint32_t color_key =
        (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        glColor3b(c.r, c.g, c.b);
    }
    z = next_depth();
    return true;
}
} // namespace

// Integer vertices (v16 units, 32 per viewport pixel): the float version spent most of its time
// in soft-float adds and multiplies (Snowdin's snow patches draw 400 small circles a frame).
__attribute__((target("arm"))) void dsi_gpu_circle_v16(std::int32_t cx, std::int32_t cy, std::int32_t r, bool outline, std::uint32_t rgba) {
    if (r <= 0 || r > 32767 || cx < -65536 || cx > 65536 || cy < -65536 || cy > 65536) {
        return;
    }
    v16 z = 0;
    if (!begin_circle_state(rgba, z)) {
        return;
    }
    const auto clamp16 = [](std::int32_t v) -> v16 {
        return static_cast<v16>(std::clamp<std::int32_t>(v, -32768, 32767));
    };
    const auto point = [&](std::int32_t radius, int i, v16 &px, v16 &py) {
        const std::int32_t c = kCircleCosQ[i], s = kCircleCosQ[(i + 12) & 15];
        px = clamp16(cx + ((radius * c + (c >= 0 ? 8192 : -8192)) / 16384));
        py = clamp16(cy + ((radius * s + (s >= 0 ? 8192 : -8192)) / 16384));
    };
    // Under 6 pixels of radius on the 256x192 screen (the canvas is scaled down to it), eight
    // points round it as well as sixteen.
    const int step = static_cast<std::int64_t>(r) * 256 < 6 * static_cast<std::int64_t>(kV16PerPixel) * s_viewport_w
                         ? 2
                         : 1;
    if (!outline && step == 2 && cx - r >= -32768 && cx + r <= 32767 && cy - r >= -32768 && cy + r <= 32767) {
        // The same octagon as below, with its eight points from one multiply: the table's
        // 45-degree entries are +-11585 and the others 0 or +-16384, rounded the same way.
        const std::int32_t b = (r * 11585 + 8192) / 16384;
        const v16 x0 = static_cast<v16>(cx - r), x1 = static_cast<v16>(cx - b), x2 = static_cast<v16>(cx),
                  x3 = static_cast<v16>(cx + b), x4 = static_cast<v16>(cx + r);
        const v16 y0 = static_cast<v16>(cy - r), y1 = static_cast<v16>(cy - b), y2 = static_cast<v16>(cy),
                  y3 = static_cast<v16>(cy + b), y4 = static_cast<v16>(cy + r);
        // Points 0..7 at 0, 45, ..., 315 degrees: (x4,y2) (x3,y3) (x2,y4) (x1,y3) (x0,y2) (x1,y1) (x2,y0) (x3,y1).
        glBegin(GL_QUAD);
        glVertex3v16(x4, y2, z);
        glVertex3v16(x3, y3, z);
        glVertex3v16(x2, y4, z);
        glVertex3v16(x1, y3, z);
        glVertex3v16(x4, y2, z);
        glVertex3v16(x1, y3, z);
        glVertex3v16(x0, y2, z);
        glVertex3v16(x3, y1, z);
        glVertex3v16(x0, y2, z);
        glVertex3v16(x1, y1, z);
        glVertex3v16(x2, y0, z);
        glVertex3v16(x3, y1, z);
        glEnd();
    } else if (!outline && step == 2) {
        // An octagon: three quads (12 vertices) cover the same area as the eight-triangle fan.
        std::array<v16, 8> px{}, py{};
        for (int k = 0; k < 8; ++k)
            point(r, k * 2, px[static_cast<std::size_t>(k)], py[static_cast<std::size_t>(k)]);
        static constexpr std::uint8_t kQuads[3][4] = {{0, 1, 2, 3}, {0, 3, 4, 7}, {4, 5, 6, 7}};
        glBegin(GL_QUAD);
        for (const auto &quad : kQuads)
            for (const auto k : quad)
                glVertex3v16(px[k], py[k], z);
        glEnd();
    } else if (!outline) {
        const v16 vx = clamp16(cx), vy = clamp16(cy);
        glBegin(GL_TRIANGLES);
        for (int i = 0; i < kCircleSegments; i += step) {
            v16 x0, y0, x1, y1;
            point(r, i, x0, y0);
            point(r, (i + step) & 15, x1, y1);
            glVertex3v16(vx, vy, z);
            glVertex3v16(x0, y0, z);
            glVertex3v16(x1, y1, z);
        }
        glEnd();
    } else {
        const std::int32_t inner = std::max<std::int32_t>(0, r - static_cast<std::int32_t>(kV16PerPixel));
        glBegin(GL_QUAD);
        for (int i = 0; i < kCircleSegments; i += step) {
            const int j = (i + step) & 15;
            v16 ax, ay, bx, by, ex, ey, fx2, fy2;
            point(inner, i, ax, ay);
            point(r, i, bx, by);
            point(r, j, ex, ey);
            point(inner, j, fx2, fy2);
            glVertex3v16(ax, ay, z);
            glVertex3v16(bx, by, z);
            glVertex3v16(ex, ey, z);
            glVertex3v16(fx2, fy2, z);
        }
        glEnd();
    }
    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
}

// Filled circles of one radius and color, in order: what dsi_gpu_circle_v16 draws for each,
// with the polygon state set once (Snowdin's snow patches draw 25 at a time).
__attribute__((target("arm"))) void dsi_gpu_circles_v16(const std::int32_t *cx, const std::int32_t *cy,
                                                         std::size_t count, std::int32_t r, std::uint32_t rgba) {
    if (count == 0 || r <= 0 || r > 32767)
        return;
    const bool octagon =
        static_cast<std::int64_t>(r) * 256 < 6 * static_cast<std::int64_t>(kV16PerPixel) * s_viewport_w;
    if (!octagon) {
        for (std::size_t i = 0; i < count; ++i)
            dsi_gpu_circle_v16(cx[i], cy[i], r, false, rgba);
        return;
    }
    const std::int32_t b = (r * 11585 + 8192) / 16384;
    bool have_state = false;
    v16 z = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const std::int32_t x = cx[i], y = cy[i];
        if (x - r < -32768 || x + r > 32767 || y - r < -32768 || y + r > 32767) {
            dsi_gpu_circle_v16(x, y, r, false, rgba);
            continue;
        }
        if (!have_state) {
            if (!begin_circle_state(rgba, z))
                return;
            have_state = true;
        } else {
            z = next_depth();
        }
        const v16 x0 = static_cast<v16>(x - r), x1 = static_cast<v16>(x - b), x2 = static_cast<v16>(x),
                  x3 = static_cast<v16>(x + b), x4 = static_cast<v16>(x + r);
        const v16 y0 = static_cast<v16>(y - r), y1 = static_cast<v16>(y - b), y2 = static_cast<v16>(y),
                  y3 = static_cast<v16>(y + b), y4 = static_cast<v16>(y + r);
        glBegin(GL_QUAD);
        glVertex3v16(x4, y2, z);
        glVertex3v16(x3, y3, z);
        glVertex3v16(x2, y4, z);
        glVertex3v16(x1, y3, z);
        glVertex3v16(x4, y2, z);
        glVertex3v16(x1, y3, z);
        glVertex3v16(x0, y2, z);
        glVertex3v16(x3, y1, z);
        glVertex3v16(x0, y2, z);
        glVertex3v16(x1, y1, z);
        glVertex3v16(x2, y0, z);
        glVertex3v16(x3, y1, z);
        glEnd();
        ++s_frame_draw_calls;
        ++s_flush_draw_calls;
    }
}

void dsi_gpu_circle(double x, double y, double radius, bool outline, std::uint32_t rgba) {
    if (radius <= 0.0) {
        return;
    }
    const auto fixed = [](double value) -> std::int32_t {
        const double scaled = value * kV16PerPixel;
        if (!(scaled > -65536.0 && scaled < 65536.0))
            return scaled > 0 ? 65536 : -65536;
        return static_cast<std::int32_t>(scaled >= 0.0 ? scaled + 0.5 : scaled - 0.5);
    };
    const double radius_units = radius * kV16PerPixel;
    const std::int32_t cx = fixed(x), cy = fixed(y);
    if (radius_units <= 32767.0 && std::abs(cx) <= 40000 && std::abs(cy) <= 40000) {
        dsi_gpu_circle_v16(cx, cy, static_cast<std::int32_t>(radius_units + 0.5), outline, rgba);
        return;
    }
    // Far outside the vertex range: floats, clamped the same way.
    v16 z = 0;
    if (!begin_circle_state(rgba, z)) {
        return;
    }
    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    const float fr = static_cast<float>(radius);
    const float inner = std::max(0.0f, fr - 1.0f);
    glBegin(outline ? GL_QUAD : GL_TRIANGLES);
    for (int i = 0; i < kCircleSegments; ++i) {
        const int j = (i + 1) & 15;
        if (!outline) {
            glVertex3v16(to_v16(fx), to_v16(fy), z);
            glVertex3v16(to_v16(fx + fr * kCos16[i]), to_v16(fy + fr * kSin16[i]), z);
            glVertex3v16(to_v16(fx + fr * kCos16[j]), to_v16(fy + fr * kSin16[j]), z);
        } else {
            glVertex3v16(to_v16(fx + inner * kCos16[i]), to_v16(fy + inner * kSin16[i]), z);
            glVertex3v16(to_v16(fx + fr * kCos16[i]), to_v16(fy + fr * kSin16[i]), z);
            glVertex3v16(to_v16(fx + fr * kCos16[j]), to_v16(fy + fr * kSin16[j]), z);
            glVertex3v16(to_v16(fx + inner * kCos16[j]), to_v16(fy + inner * kSin16[j]), z);
        }
    }
    glEnd();
    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
}

void dsi_gpu_invalidate_cached_image(std::uint64_t key) {
    if (key == 0) {
        return;
    }
    if (s_last_cache_key == key) {
        s_last_cache_key = 0;
        s_last_cache_tex = nullptr;
    }
    const auto it = s_tex_cache.find(key);
    if (it == s_tex_cache.end()) {
        return;
    }
    if (it->second.gl_id > 0) {
        if (it->second.last_used_frame + 2 <= s_frame_seq) {
            int gl_id = it->second.gl_id;
            glDeleteTextures(1, &gl_id);
        } else {
            s_pending_delete_textures.push_back(it->second.gl_id);
        }
    }
    s_tex_vram_bytes = (s_tex_vram_bytes >= it->second.bytes) ? (s_tex_vram_bytes - it->second.bytes) : 0;
    s_tex_lru.erase(it->second.lru_it);
    ++s_tex_epoch;
    s_tex_cache.erase(it);
}

std::size_t g_dsi_stat_uploads = 0;
std::size_t g_dsi_stat_upload_fails = 0;
std::size_t g_dsi_stat_disk_reads = 0;
std::size_t g_dsi_stat_ram_hits = 0;
std::size_t g_dsi_stat_max_polys = 0;
std::size_t g_dsi_stat_max_verts = 0;
std::size_t g_dsi_stat_min_lines = 99;

bool dsi_gpu_has_cached_image(std::uint64_t key) {
    return lookup_cached_tex(key) != nullptr;
}

void dsi_gpu_preload_image(std::span<const std::uint32_t> pixels,
                           int stride,
                           int left,
                           int top,
                           int width,
                           int height,
                           std::uint64_t key) {
    if (key == 0) {
        return;
    }
    const auto existing = s_tex_cache.find(key);
    if (existing != s_tex_cache.end()) {
        touch_lru(existing->second);
        return;
    }

    int gl_id = 0;
    int tex_w = 0;
    int tex_h = 0;
    int used_w = 0;
    int used_h = 0;
    std::size_t bytes = 0;
    int cap_w = 0, cap_h = 0;
    size_hint(key, cap_w, cap_h);
    int want_tex_w = 0, want_tex_h = 0;
    choose_tex_size(width, height, cap_w, cap_h, want_tex_w, want_tex_h);
    if (!upload_rgb5a1_texture(pixels, stride, left, top, width, height, gl_id, tex_w, tex_h, used_w, used_h, bytes,
                               cap_w, cap_h)) {
        return;
    }

    s_tex_lru.push_front(key);
    const auto placed = s_tex_cache.emplace(
        key, CachedTexture{gl_id, tex_w, tex_h, width, height, used_w, used_h, bytes, s_frame_seq, s_tex_lru.begin()});
    placed.first->second.need_w = cap_w;
    placed.first->second.need_h = cap_h;
    placed.first->second.vram_limited = tex_w != want_tex_w || tex_h != want_tex_h;
    placed.first->second.uploaded_frame = s_frame_seq;
    s_tex_vram_bytes += bytes;
}

namespace {
// See dsi_gpu_restore in gpu.hpp.
struct KeptTexels {
    std::uint8_t *data = nullptr; // the palette, then used_h rows of used_w texels as VRAM takes them
    int width = 0, height = 0, cap_w = 0, cap_h = 0, tex_w = 0, tex_h = 0, used_w = 0, used_h = 0, bits = 16;
    GL_TEXTURE_TYPE_ENUM type = GL_RGBA;
    int colors = 0;
    [[nodiscard]] int depth() const noexcept { return type == GL_RGBA ? 16 : type == GL_RGB16 ? 4 : 8; }
    [[nodiscard]] std::size_t row_bytes(int texels) const noexcept { return static_cast<std::size_t>(texels * depth() + 7) / 8; }
    [[nodiscard]] std::size_t palette_bytes() const noexcept { return static_cast<std::size_t>(colors) * sizeof(std::uint16_t); }
    [[nodiscard]] std::size_t bytes() const noexcept { return palette_bytes() + row_bytes(used_w) * static_cast<std::size_t>(used_h); }
};
std::unordered_map<std::uint64_t, KeptTexels> s_kept;
std::size_t s_kept_bytes = 0;
std::size_t s_keep_again_frame = 0; // RAM was short: not looked at (10 ms) for every texture
std::uint64_t s_keep_key = 0;
constexpr std::size_t kMaxKeptBytes = 2048u * 1024u;
constexpr std::size_t kKeptSpareBytes = 2048u * 1024u; // left free for the game

void keep_texels(std::uint64_t key, const KeptTexels &shape, const PreparedTexels &prep) noexcept {
    const std::size_t bytes = shape.bytes();
    if (s_kept.contains(key) || s_kept_bytes + bytes > kMaxKeptBytes || s_frame_seq < s_keep_again_frame)
        return;
    if (dsi_free_heap_recent(90) < kKeptSpareBytes + bytes) {
        s_keep_again_frame = s_frame_seq + 120;
        return;
    }
    KeptTexels kept = shape;
    kept.data = static_cast<std::uint8_t *>(std::malloc(bytes)); // no new-handler: this can do without
    if (!kept.data)
        return;
    const std::size_t palette = shape.palette_bytes(), row = shape.row_bytes(shape.used_w), stride = shape.row_bytes(shape.tex_w);
    if (palette)
        std::memcpy(kept.data, s_palette.data(), palette);
    const auto *from = static_cast<const std::uint8_t *>(prep.data);
    for (int y = 0; y < shape.used_h; ++y)
        std::memcpy(kept.data + palette + static_cast<std::size_t>(y) * row, from + static_cast<std::size_t>(y) * stride, row);
    try {
        s_kept.emplace(key, kept);
        s_kept_bytes += bytes;
        dsi_heap_taken(bytes);
    } catch (const std::bad_alloc &) {
        std::free(kept.data);
    }
}

// At most 255 opaque colours, for 8 bits a texel: the less used ones become the nearest of the
// 255 most used. For the big animations kept in RAM, whose 16-bit texels (64 KB a frame of Omega
// Flowey's stalks) did not all fit in VRAM and were read again and again.
void fit_palette(std::uint16_t *texels, std::size_t n) noexcept {
    constexpr std::size_t slots = 4096;
    struct Entry {
        std::uint16_t color, count;
    };
    try {
        std::vector<Entry> table(slots);
        std::size_t used = 0;
        const auto slot = [&](std::uint16_t c) {
            std::size_t h = (static_cast<unsigned>(c) * 40503u >> 4) & (slots - 1);
            while (table[h].color != 0 && table[h].color != c)
                h = (h + 1) & (slots - 1);
            return h;
        };
        for (std::size_t i = 0; i < n; ++i) {
            if (!(texels[i] & 0x8000u))
                continue;
            auto &e = table[slot(texels[i])];
            if (e.color == 0) {
                if (used >= slots * 3 / 4)
                    return;
                e.color = texels[i];
                ++used;
            }
            if (e.count < 0xFFFF)
                ++e.count;
        }
        if (used <= 255)
            return;
        std::vector<Entry> all;
        all.reserve(used);
        for (const auto &e : table)
            if (e.color)
                all.push_back(e);
        std::nth_element(all.begin(), all.begin() + 255, all.end(),
                         [](const Entry &a, const Entry &b) { return a.count != b.count ? a.count > b.count : a.color < b.color; });
        // By green, so that the search can stop early.
        const auto green = [](unsigned c) { return static_cast<int>(c >> 5 & 31u); };
        std::array<std::uint16_t, 255> palette;
        for (std::size_t k = 0; k < palette.size(); ++k)
            palette[k] = all[k].color;
        std::sort(palette.begin(), palette.end(), [&](unsigned a, unsigned b) { return green(a) != green(b) ? green(a) < green(b) : a < b; });
        std::array<int, 33> first{};
        for (int g = 0, k = 0; g <= 32; ++g) {
            while (k < 255 && green(palette[static_cast<std::size_t>(k)]) < g)
                ++k;
            first[static_cast<std::size_t>(g)] = k;
        }
        for (auto &e : table)
            e.count = e.color;
        for (std::size_t j = 255; j < all.size(); ++j) {
            const unsigned c = all[j].color;
            const int r0 = static_cast<int>(c & 31u), g0 = green(c), b0 = static_cast<int>(c >> 10 & 31u);
            int best = 1 << 30;
            std::uint16_t nearest = palette[0];
            for (int d = 0; d < 32 && 4 * d * d < best; ++d)
                for (int side = d ? 0 : 1; side < 2; ++side) {
                    const int g = side ? g0 + d : g0 - d;
                    if (g < 0 || g > 31)
                        continue;
                    for (int k = first[static_cast<std::size_t>(g)]; k < first[static_cast<std::size_t>(g) + 1]; ++k) {
                        const unsigned p = palette[static_cast<std::size_t>(k)];
                        const int dr = static_cast<int>(p & 31u) - r0, db = static_cast<int>(p >> 10 & 31u) - b0;
                        const int distance = 2 * dr * dr + 4 * d * d + db * db;
                        if (distance < best) {
                            best = distance;
                            nearest = static_cast<std::uint16_t>(p);
                        }
                    }
                }
            table[slot(static_cast<std::uint16_t>(c))].count = nearest;
        }
        for (std::size_t i = 0; i < n; ++i)
            if (texels[i] & 0x8000u)
                texels[i] = table[slot(texels[i])].count;
    } catch (const std::bad_alloc &) {
    }
}
} // namespace

void dsi_gpu_kept_clear() noexcept {
    for (auto &entry : s_kept)
        std::free(entry.second.data);
    std::unordered_map<std::uint64_t, KeptTexels>().swap(s_kept);
    s_kept_bytes = 0;
}

bool dsi_gpu_restore(std::uint64_t key, double dw, double dh) noexcept {
    s_keep_key = 0;
    if (key == 0 || s_tex_cache.contains(key))
        return false;
    int cap_w = 0, cap_h = 0;
    size_hint(key, cap_w, cap_h);
    if (cap_w == 0) {
        // Its first time: as note_draw_size would find after an upload at full size.
        const double w = std::fabs(dw) * 256.0 / std::max(1, s_viewport_w), h = std::fabs(dh) * 192.0 / std::max(1, s_viewport_h);
        if (w >= 8.0 && h >= 8.0 && w < 1024.0 && h < 1024.0) {
            CachedTexture seen{};
            seen.need_w = cap_w = static_cast<int>(w + 0.95);
            seen.need_h = cap_h = static_cast<int>(h + 0.95);
            remember_size(key, seen);
        }
    }
    s_keep_key = key;
    const auto found = s_kept.find(key);
    if (found == s_kept.end())
        return false;
    const KeptTexels kept = found->second;
    if (std::abs(kept.cap_w - cap_w) > 2 + kept.used_w / 8 || std::abs(kept.cap_h - cap_h) > 2 + kept.used_h / 8) { // shows at another size now
        s_kept_bytes -= kept.bytes();
        std::free(kept.data);
        s_kept.erase(found);
        return false;
    }
    ensure_hw_initialized();
    int gl_id = 0;
    glGenTextures(1, &gl_id);
    if (gl_id <= 0)
        return false;
    try {
        const std::size_t palette = kept.palette_bytes(), row = kept.row_bytes(kept.used_w), stride = kept.row_bytes(kept.tex_w);
        std::size_t bytes = stride * static_cast<std::size_t>(kept.tex_h);
        s_index_buf.assign(bytes, 0);
        for (int y = 0; y < kept.used_h; ++y)
            std::memcpy(s_index_buf.data() + static_cast<std::size_t>(y) * stride,
                        kept.data + palette + static_cast<std::size_t>(y) * row, row);
        if (palette)
            std::memcpy(s_palette.data(), kept.data, palette);
        while (!s_tex_lru.empty() &&
               (s_tex_cache.size() >= kMaxCachedTextures || s_tex_vram_bytes + bytes > kMaxTexVramBytes))
            if (!evict_one_stale_lru())
                evict_one_lru();
        s_bound_gl_id = gl_id;
        glBindTexture(0, gl_id);
        const int ok = upload_prepared({s_index_buf.data(), kept.type, kept.colors, bytes}, nullptr,
                                       to_ds_tex_size_enum(kept.tex_w), to_ds_tex_size_enum(kept.tex_h), bytes);
        if (s_index_buf.capacity() > kKeepStagingElems * 2)
            std::vector<std::uint8_t>().swap(s_index_buf);
        if (ok != 0) {
            ++g_dsi_stat_uploads;
            s_tex_lru.push_front(key);
            auto &tex = s_tex_cache
                            .emplace(key, CachedTexture{gl_id, kept.tex_w, kept.tex_h, kept.width, kept.height, kept.used_w,
                                                        kept.used_h, bytes, s_frame_seq, s_tex_lru.begin()})
                            .first->second;
            tex.need_w = cap_w;
            tex.need_h = cap_h;
            tex.uploaded_frame = s_frame_seq;
            tex.bits = kept.bits;
            tex.kept = true;
            s_tex_vram_bytes += bytes;
            return true;
        }
    } catch (const std::bad_alloc &) {
    }
    s_bound_gl_id = -1;
    glDeleteTextures(1, &gl_id);
    return false;
}

void dsi_gpu_preload_rgb5a1(std::span<const std::uint16_t> pixels,
                              int width,
                              int height,
                              std::uint64_t key) {
    if (key == 0 || width <= 0 || height <= 0 || pixels.size() < static_cast<std::size_t>(width) * height) {
        return;
    }
    const auto existing = s_tex_cache.find(key);
    if (existing != s_tex_cache.end()) {
        touch_lru(existing->second);
        return;
    }
    ensure_hw_initialized();

    int cap_w = 0, cap_h = 0;
    size_hint(key, cap_w, cap_h);
    int tex_w = 0, tex_h = 0;
    // An image of few colours keeps 4 or 8 bits a texel (prepare_texels), so it may use a larger
    // texture: Snowdin's 522x192 sky fits at full size in 8 bits.
    const int bits = texel_bits(pixels.data(), static_cast<std::size_t>(width) * height);
    choose_tex_size(width, height, cap_w, cap_h, tex_w, tex_h, bits);
    const int first_tex_w = tex_w, first_tex_h = tex_h;

    int gl_id = 0;
    glGenTextures(1, &gl_id);
    if (gl_id <= 0) {
        return;
    }
    s_bound_gl_id = gl_id;
    glBindTexture(0, gl_id);

    const bool soft = strong_shrink(width, cap_w) || strong_shrink(height, cap_h);
    int used_w = 0, used_h = 0;
    std::size_t tex_bytes = 0;
    static std::vector<std::uint16_t> pad_buf;
    // Out of VRAM even after the stale textures went (it can be in pieces): try again at half
    // the size, as upload_rgb5a1_texture does, rather than fail and read it again every frame.
    for (;;) {
        choose_used_size(width, height, cap_w, cap_h, tex_w, tex_h, used_w, used_h);
        tex_bytes = static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h) * sizeof(std::uint16_t);
        while (!s_tex_lru.empty() &&
               (s_tex_cache.size() >= kMaxCachedTextures || s_tex_vram_bytes + tex_bytes > kMaxTexVramBytes)) {
            if (!evict_one_stale_lru()) {
                evict_one_lru();
            }
        }
        const std::uint16_t *upload_ptr = pixels.data();
        if (used_w != tex_w || used_h != tex_h || used_w != width || used_h != height) {
            pad_buf.assign(static_cast<std::size_t>(tex_w) * static_cast<std::size_t>(tex_h), 0u);
            const bool resample_x = (used_w != width);
            const bool resample_y = (used_h != height);
            const bool soft_shrink = soft && (resample_x || resample_y);
            if (soft_shrink)
                shrink_soft_rgb5a1(pixels.data(), width, height, used_w, used_h, tex_w, pad_buf.data());
            if (!soft_shrink && !resample_x && !resample_y) {
                for (int dy = 0; dy < used_h; ++dy)
                    std::copy_n(pixels.data() + static_cast<std::size_t>(dy) * static_cast<std::size_t>(width), used_w,
                                pad_buf.data() + static_cast<std::size_t>(dy) * static_cast<std::size_t>(tex_w));
            } else if (!soft_shrink) {
                shrink_box_rgb5a1(pixels.data(), width, height, used_w, used_h, tex_w, pad_buf.data());
            }
            upload_ptr = pad_buf.data();
        }
        const int size_x = to_ds_tex_size_enum(tex_w);
        const int size_y = to_ds_tex_size_enum(tex_h);
        std::size_t uploaded_bytes = tex_bytes;
        const bool keep = key == s_keep_key && upload_ptr == pad_buf.data() && tex_w == first_tex_w && tex_h == first_tex_h &&
                          used_w * used_h < width * height;
        if (keep)
            fit_palette(pad_buf.data(), pad_buf.size());
        const PreparedTexels prep = prepare_texels(upload_ptr, tex_w, tex_h);
        if (keep)
            keep_texels(key, {nullptr, width, height, cap_w, cap_h, tex_w, tex_h, used_w, used_h, bits, prep.type, prep.colors}, prep);
        const int ok = upload_prepared(prep, upload_ptr, size_x, size_y,
                                       uploaded_bytes);
        if (ok != 0) {
            tex_bytes = uploaded_bytes;
            break;
        }
        if (tex_w <= 8 && tex_h <= 8) {
            trim_staging(pad_buf);
            ++g_dsi_stat_upload_fails;
            glDeleteTextures(1, &gl_id);
            return;
        }
        if (tex_w >= tex_h && tex_w > 8)
            tex_w >>= 1;
        else if (tex_h > 8)
            tex_h >>= 1;
        else
            tex_w >>= 1;
    }
    trim_staging(pad_buf);
    ++g_dsi_stat_uploads;

    s_tex_lru.push_front(key);
    const auto placed = s_tex_cache.emplace(
        key, CachedTexture{gl_id, tex_w, tex_h, width, height, used_w, used_h, tex_bytes, s_frame_seq, s_tex_lru.begin()});
    placed.first->second.need_w = cap_w;
    placed.first->second.need_h = cap_h;
    placed.first->second.vram_limited = tex_w != first_tex_w || tex_h != first_tex_h;
    placed.first->second.uploaded_frame = s_frame_seq;
    placed.first->second.bits = bits;
    placed.first->second.kept = s_kept.contains(key);
#ifdef REGML_DSI_SIMTRACE
    if (used_w < width || used_h < height || placed.first->second.vram_limited)
        std::printf("TEXSMALL f=%u key=%llx img=%dx%d cap=%dx%d tex=%dx%d first=%dx%d used=%dx%d vram=%uK\n",
                    (unsigned)s_frame_seq, (unsigned long long)key, width, height, cap_w, cap_h, tex_w, tex_h,
                    first_tex_w, first_tex_h, used_w, used_h, (unsigned)(s_tex_vram_bytes / 1024));
#endif
    s_tex_vram_bytes += tex_bytes;
}

bool dsi_gpu_cached_image(int width,
                          int height,
                          double x,
                          double y,
                          double draw_width,
                          double draw_height,
                          double angle,
                          unsigned tint,
                          double opacity,
                          std::uint64_t key) {
    (void)width;
    (void)height;
    CachedTexture *tex = lookup_cached_tex(key);
    if (!tex) {
        return false;
    }
    note_draw_size(key, *tex, draw_width, draw_height, 1.0f, 1.0f);
    touch_lru(*tex);
    draw_textured_quad_internal(tex->gl_id, tex->used_w, tex->used_h, x, y, draw_width,
                                draw_height, 0.0f, 0.0f, 1.0f, 1.0f, angle, tint, opacity);
    return true;
}

bool dsi_gpu_cached_sub_image(double x,
                              double y,
                              double dw,
                              double dh,
                              float u0,
                              float v0,
                              float u1,
                              float v1,
                              unsigned tint,
                              double opacity,
                              std::uint64_t key,
                              double angle) {
    CachedTexture *tex = lookup_cached_tex(key);
    if (!tex) {
        return false;
    }
    note_draw_size(key, *tex, dw, dh, u1 - u0, v1 - v0);
    touch_lru(*tex);
    draw_textured_quad_internal(tex->gl_id, tex->used_w, tex->used_h, x, y, dw, dh, u0, v0, u1, v1,
                                angle, tint, opacity);
    return true;
}

bool dsi_gpu_cached_sub_image_grid(double dw, double dh, float u0, float v0, float u1, float v1, unsigned tint,
                                   double opacity, std::uint64_t key, const double *xs, std::size_t columns,
                                   const double *ys, std::size_t rows) {
    CachedTexture *tex = lookup_cached_tex(key);
    if (!tex || columns > 8 || rows > 8)
        return false;
    // The same arithmetic as dsi_gpu_cached_sub_image_many, once per column and once per row.
    struct Span {
        v16 from, to;
    };
    Span across[8], down[8];
    std::size_t nx = 0, ny = 0;
    const auto spans = [](const double *at, std::size_t count, float extent, float limit, Span *out, std::size_t &used) {
        for (std::size_t k = 0; k < count; ++k) {
            const float f = static_cast<float>(at[k]);
            const float lo = std::min(f, f + extent), hi = std::max(f, f + extent);
            if (hi <= 0.0f || lo >= limit)
                continue;
            if (lo < -1023.0f || hi > 1023.0f)
                return false;
            out[used++] = {to_v16(f), to_v16(f + extent)};
        }
        return true;
    };
    if (!spans(xs, columns, static_cast<float>(dw), static_cast<float>(s_viewport_w), across, nx) ||
        !spans(ys, rows, static_cast<float>(dh), static_cast<float>(s_viewport_h), down, ny))
        return false;
    note_draw_size(key, *tex, dw, dh, u1 - u0, v1 - v0);
    touch_lru(*tex);
    if (dw == 0.0 || dh == 0.0 || tex->gl_id <= 0 || nx == 0 || ny == 0)
        return true;
    const int gl_id = tex->gl_id;
    ensure_hw_initialized();
    const Color4 c = unpack_tint_opacity(tint, opacity);
    const t16 s0 = to_t16(u0 * static_cast<float>(tex->used_w)), t0 = to_t16(v0 * static_cast<float>(tex->used_h));
    const t16 s1 = to_t16(u1 * static_cast<float>(tex->used_w)), t1 = to_t16(v1 * static_cast<float>(tex->used_h));
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(c.a, visible);
    if (!visible)
        return true;
    if (s_bound_gl_id != gl_id) {
        s_bound_gl_id = gl_id;
        glBindTexture(0, gl_id);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        glPolyFmt(fmt);
    }
    const std::uint32_t color_key =
        (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        glColor3b(c.r, c.g, c.b);
    }
    for (std::size_t i = 0; i < nx; ++i)
        for (std::size_t j = 0; j < ny; ++j) {
            const v16 z = next_depth();
            glBegin(GL_QUAD);
            glTexCoord2t16(s0, t0);
            glVertex3v16(across[i].from, down[j].from, z);
            glTexCoord2t16(s1, t0);
            glVertex3v16(across[i].to, down[j].from, z);
            glTexCoord2t16(s1, t1);
            glVertex3v16(across[i].to, down[j].to, z);
            glTexCoord2t16(s0, t1);
            glVertex3v16(across[i].from, down[j].to, z);
            glEnd();
        }
    s_frame_draw_calls += nx * ny;
    s_flush_draw_calls += nx * ny;
    s_last_texture_id = static_cast<std::uint32_t>(gl_id);
    return true;
}
bool dsi_gpu_cached_sub_image_many(double dw, double dh, float u0, float v0, float u1, float v1, unsigned tint,
                                   double opacity, std::uint64_t key, const double *xy, std::size_t count) {
    CachedTexture *tex = lookup_cached_tex(key);
    if (!tex) {
        return false;
    }
    note_draw_size(key, *tex, dw, dh, u1 - u0, v1 - v0);
    touch_lru(*tex);
    if (dw == 0.0 || dh == 0.0 || tex->gl_id <= 0 || count == 0) {
        return true;
    }
    const int gl_id = tex->gl_id;
    const float fdw = static_cast<float>(dw), fdh = static_cast<float>(dh);
    const float fvw = static_cast<float>(s_viewport_w), fvh = static_cast<float>(s_viewport_h);
    ensure_hw_initialized();
    const Color4 c = unpack_tint_opacity(tint, opacity);
    const t16 s0 = to_t16(u0 * static_cast<float>(tex->used_w)), t0 = to_t16(v0 * static_cast<float>(tex->used_h));
    const t16 s1 = to_t16(u1 * static_cast<float>(tex->used_w)), t1 = to_t16(v1 * static_cast<float>(tex->used_h));
    const std::uint32_t color_key =
        (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    // Per axis, kept by the coordinate's bits: batches repeat coordinates (a column of strips
    // shares x), and each float step here is a library call.
    struct AxisMemo {
        std::uint64_t bits = ~0ULL;
        bool off = false, far = false;
        v16 v0 = 0, v1 = 0;
    };
    AxisMemo mx, my[8];
    unsigned my_next = 0;
    const auto axis = [](AxisMemo &m, std::uint64_t bits, double value, float extent, float limit) {
        const float f = static_cast<float>(value);
        const float lo = std::min(f, f + extent), hi = std::max(f, f + extent);
        m.bits = bits;
        m.off = hi <= 0.0f || lo >= limit;
        m.far = lo < -1023.0f || hi > 1023.0f;
        if (!m.off && !m.far) {
            m.v0 = to_v16(f);
            m.v1 = to_v16(f + extent);
        }
    };
    for (std::size_t n = 0; n < count; ++n) {
        std::uint64_t xb, yb;
        std::memcpy(&xb, &xy[2 * n], sizeof xb);
        std::memcpy(&yb, &xy[2 * n + 1], sizeof yb);
        if (mx.bits != xb)
            axis(mx, xb, xy[2 * n], fdw, fvw);
        AxisMemo *ym = nullptr;
        for (auto &m : my)
            if (m.bits == yb) {
                ym = &m;
                break;
            }
        if (!ym) {
            ym = &my[my_next++ & 7];
            axis(*ym, yb, xy[2 * n + 1], fdh, fvh);
        }
        if (mx.off || ym->off) {
            continue;
        }
        if (mx.far || ym->far) {
            draw_textured_quad_internal(gl_id, tex->used_w, tex->used_h, xy[2 * n], xy[2 * n + 1], dw, dh, u0, v0,
                                        u1, v1, 0.0, tint, opacity);
            continue;
        }
        bool visible = false;
        const std::uint32_t fmt = make_poly_fmt(c.a, visible);
        if (!visible) {
            return true;
        }
        if (s_bound_gl_id != gl_id) {
            s_bound_gl_id = gl_id;
            glBindTexture(0, gl_id);
        }
        if (s_bound_poly_fmt != fmt) {
            s_bound_poly_fmt = fmt;
            glPolyFmt(fmt);
        }
        if (s_bound_color != color_key) {
            s_bound_color = color_key;
            glColor3b(c.r, c.g, c.b);
        }
        const v16 z = next_depth();
        const v16 vx0 = mx.v0, vy0 = ym->v0, vx1 = mx.v1, vy1 = ym->v1;
        glBegin(GL_QUAD);
        glTexCoord2t16(s0, t0);
        glVertex3v16(vx0, vy0, z);
        glTexCoord2t16(s1, t0);
        glVertex3v16(vx1, vy0, z);
        glTexCoord2t16(s1, t1);
        glVertex3v16(vx1, vy1, z);
        glTexCoord2t16(s0, t1);
        glVertex3v16(vx0, vy1, z);
        glEnd();
        ++s_frame_draw_calls;
        ++s_flush_draw_calls;
        s_last_texture_id = static_cast<std::uint32_t>(gl_id);
    }
    return true;
}

namespace {
// One axis of a whole image: its two vertices (v16 units) and texture coordinates (1/16 texel).
// The hardware draws from whole pixel to whole pixel and samples at the pixels' corners, right
// on the edge of two texels when they are as big as a pixel, as the texpack makes them. So:
// - sample half a texel in (away from the first edge, also in a mirrored image), except in an
//   image enlarged over twice, where that would pass the last texel;
// - an image left a pixel smaller than its texture by the rounding gets that pixel back: it lost
//   a whole row or column of texels, such as Frisk's eyes.
inline void align_axis(int &v0, int &v1, int used, int viewport, int &c0, int &c1) noexcept {
    const int unit = viewport >> 3; // of a screen pixel: 32 a viewport pixel, 256 screen pixels wide
    c0 = 0;
    c1 = used << 4;
    const bool back = v1 < v0;
    const int size = back ? v0 - v1 : v1 - v0;
    if (unit <= 0 || size > 2 * used * unit)
        return;
    c0 += back ? -8 : 8;
    c1 += back ? -8 : 8;
    if (size >= used * unit || size <= (used - 2) * unit)
        return;
    int &low = back ? v1 : v0, &high = back ? v0 : v1;
    constexpr int far = 1024; // screen pixels: keeps the divisions' operands positive
    const unsigned step = static_cast<unsigned>(unit), base = static_cast<unsigned>(far * unit);
    const int pixels = static_cast<int>((static_cast<unsigned>(high) + base) / step) -
                       static_cast<int>((static_cast<unsigned>(low) + base) / step);
    if (pixels == used - 1 && high + unit <= 32767)
        high += unit;
}
} // namespace

// Finds the image and sets its texture, colour and opacity. Null when there is nothing to draw:
// done is then whether that is because it does not show, and not because it is not cached.
[[gnu::always_inline]] static inline CachedTexture *begin_image(DsiImageHandle &image, double width, double height, unsigned tint,
                                                                unsigned alpha, bool &done) {
    done = false;
    if (image.epoch != s_tex_epoch || image.texture == nullptr) {
        image.texture = lookup_cached_tex(image.key);
        image.epoch = s_tex_epoch;
        if (image.texture == nullptr) {
            return nullptr;
        }
    }
    auto &tex = *static_cast<CachedTexture *>(image.texture);
    if (tex.measured_frame != s_frame_seq || tex.resize_pending) {
        note_draw_size(image.key, tex, width, height, 1.0f, 1.0f);
    }
    touch_lru(tex);
    if (tex.gl_id <= 0) {
        done = true;
        return nullptr;
    }
    ensure_hw_initialized();
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(static_cast<std::uint8_t>(alpha), visible);
    if (!visible) {
        done = true;
        return nullptr;
    }
    if (s_bound_gl_id != tex.gl_id) {
        s_bound_gl_id = tex.gl_id;
        glBindTexture(0, tex.gl_id);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        glPolyFmt(fmt);
    }
    if (s_bound_color != (tint & 0xFFFFFFu)) {
        s_bound_color = tint & 0xFFFFFFu;
        glColor3b((tint >> 16) & 0xFFu, (tint >> 8) & 0xFFu, tint & 0xFFu);
    }
    done = true;
    return &tex;
}

bool dsi_gpu_image_v16(DsiImageHandle &image, int x0, int y0, int x1, int y1, double width, double height,
                       unsigned tint, unsigned alpha) {
    bool done = false;
    CachedTexture *const found = begin_image(image, width, height, tint, alpha, done);
    if (!found)
        return done;
    auto &tex = *found;
    int cs0, cs1, ct0, ct1;
    align_axis(x0, x1, tex.used_w, s_viewport_w, cs0, cs1);
    align_axis(y0, y1, tex.used_h, s_viewport_w, ct0, ct1); // square pixels: 256x192 of a 4:3 view
    const t16 s0 = static_cast<t16>(cs0), s1 = static_cast<t16>(std::min(cs1, 32767));
    const t16 t0 = static_cast<t16>(ct0), t1 = static_cast<t16>(std::min(ct1, 32767));
    const v16 z = next_depth();
    glBegin(GL_QUAD);
    glTexCoord2t16(s0, t0);
    glVertex3v16(static_cast<v16>(x0), static_cast<v16>(y0), z);
    glTexCoord2t16(s1, t0);
    glVertex3v16(static_cast<v16>(x1), static_cast<v16>(y0), z);
    glTexCoord2t16(s1, t1);
    glVertex3v16(static_cast<v16>(x1), static_cast<v16>(y1), z);
    glTexCoord2t16(s0, t1);
    glVertex3v16(static_cast<v16>(x0), static_cast<v16>(y1), z);
    glEnd();
    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
    s_last_texture_id = static_cast<std::uint32_t>(tex.gl_id);
    return true;
}

bool dsi_gpu_wants_size(const DsiImageHandle &image) noexcept {
    if (image.epoch != s_tex_epoch || image.texture == nullptr)
        return true;
    const auto &tex = *static_cast<const CachedTexture *>(image.texture);
    return tex.measured_frame != s_frame_seq || tex.resize_pending;
}

bool dsi_gpu_image_turned_v16(DsiImageHandle &image, const std::array<std::int16_t, 4> &xs, const std::array<std::int16_t, 4> &ys,
                              double width, double height, unsigned tint, unsigned alpha) {
    bool done = false;
    CachedTexture *const tex = begin_image(image, width, height, tint, alpha, done);
    if (!tex)
        return done;
    const t16 s = static_cast<t16>(std::min(tex->used_w * 16, 32767)), t = static_cast<t16>(std::min(tex->used_h * 16, 32767));
    const v16 z = next_depth();
    glBegin(GL_QUAD);
    glTexCoord2t16(0, 0);
    glVertex3v16(xs[0], ys[0], z);
    glTexCoord2t16(s, 0);
    glVertex3v16(xs[1], ys[1], z);
    glTexCoord2t16(s, t);
    glVertex3v16(xs[2], ys[2], z);
    glTexCoord2t16(0, t);
    glVertex3v16(xs[3], ys[3], z);
    glEnd();
    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
    s_last_texture_id = static_cast<std::uint32_t>(tex->gl_id);
    return true;
}

bool dsi_gpu_cached_quad_v16(std::uint64_t key, int x0, int y0, int x1, int y1, bool mirror, bool flip) {
    CachedTexture *tex = lookup_cached_tex(key);
    if (!tex || tex->gl_id <= 0) {
        return false;
    }
    touch_lru(*tex);
    const int max_x = s_viewport_w * static_cast<int>(kV16PerPixel);
    const int max_y = s_viewport_h * static_cast<int>(kV16PerPixel);
    if (x1 <= 0 || y1 <= 0 || x0 >= max_x || y0 >= max_y || x1 <= x0 || y1 <= y0) {
        return true;
    }
    ensure_hw_initialized();
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(255, visible);
    if (!visible) {
        return true;
    }
    if (s_bound_gl_id != tex->gl_id) {
        s_bound_gl_id = tex->gl_id;
        glBindTexture(0, tex->gl_id);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        glPolyFmt(fmt);
    }
    if (s_bound_color != 0xFFFFFFu) {
        s_bound_color = 0xFFFFFFu;
        glColor3b(255, 255, 255);
    }
    t16 s0 = 0, s1 = static_cast<t16>(tex->used_w << 4);
    t16 t0 = 0, t1 = static_cast<t16>(tex->used_h << 4);
    if (mirror) std::swap(s0, s1);
    if (flip) std::swap(t0, t1);
    // Half a texel in, as in align_axis (a tile's size stays: its neighbours touch it).
    const int unit = s_viewport_w >> 3;
    if (x1 - x0 <= 2 * tex->used_w * unit) {
        s0 = static_cast<t16>(s0 + (mirror ? -8 : 8));
        s1 = static_cast<t16>(s1 + (mirror ? -8 : 8));
    }
    if (y1 - y0 <= 2 * tex->used_h * unit) {
        t0 = static_cast<t16>(t0 + (flip ? -8 : 8));
        t1 = static_cast<t16>(t1 + (flip ? -8 : 8));
    }
    const v16 z = next_depth();
    const auto vx0 = static_cast<v16>(x0), vy0 = static_cast<v16>(y0);
    const auto vx1 = static_cast<v16>(x1), vy1 = static_cast<v16>(y1);
    glBegin(GL_QUAD);
    glTexCoord2t16(s0, t0);
    glVertex3v16(vx0, vy0, z);
    glTexCoord2t16(s1, t0);
    glVertex3v16(vx1, vy0, z);
    glTexCoord2t16(s1, t1);
    glVertex3v16(vx1, vy1, z);
    glTexCoord2t16(s0, t1);
    glVertex3v16(vx0, vy1, z);
    glEnd();
    ++s_frame_draw_calls;
    ++s_flush_draw_calls;
    s_last_texture_id = static_cast<std::uint32_t>(tex->gl_id);
    return true;
}

bool dsi_gpu_cached_glyphs_v16(std::uint64_t key, std::span<const DsiGlyphQuad> quads, unsigned tint,
                               double opacity) {
    CachedTexture *tex = lookup_cached_tex(key);
    if (!tex || tex->gl_id <= 0) {
        return false;
    }
    touch_lru(*tex);
    if (quads.empty()) {
        return true;
    }
    ensure_hw_initialized();
    const Color4 c = unpack_tint_opacity(tint, opacity);
    bool visible = false;
    const std::uint32_t fmt = make_poly_fmt(c.a, visible);
    if (!visible) {
        return true;
    }
    if (s_bound_gl_id != tex->gl_id) {
        s_bound_gl_id = tex->gl_id;
        glBindTexture(0, tex->gl_id);
    }
    if (s_bound_poly_fmt != fmt) {
        s_bound_poly_fmt = fmt;
        glPolyFmt(fmt);
    }
    const std::uint32_t color_key =
        (static_cast<std::uint32_t>(c.r) << 16) | (static_cast<std::uint32_t>(c.g) << 8) | c.b;
    if (s_bound_color != color_key) {
        s_bound_color = color_key;
        glColor3b(c.r, c.g, c.b);
    }
    const int max_x = s_viewport_w * static_cast<int>(kV16PerPixel);
    const int max_y = s_viewport_h * static_cast<int>(kV16PerPixel);
    // Texels of the image map to the texels the texture holds (fewer if it was uploaded smaller).
    const int orig_w = std::max(1, tex->orig_w), orig_h = std::max(1, tex->orig_h);
    const int used_w = tex->used_w, used_h = tex->used_h;
    const auto to_s = [&](int texel) {
        return static_cast<t16>(used_w == orig_w ? texel << 4 : (texel * used_w * 16) / orig_w);
    };
    const auto to_t = [&](int texel) {
        return static_cast<t16>(used_h == orig_h ? texel << 4 : (texel * used_h * 16) / orig_h);
    };
    bool begun = false;
    for (const auto &q : quads) {
        if (q.x1 <= 0 || q.y1 <= 0 || q.x0 >= max_x || q.y0 >= max_y || q.x1 <= q.x0 || q.y1 <= q.y0) {
            continue;
        }
        if (!begun) {
            glBegin(GL_QUAD);
            begun = true;
        }
        const t16 s0 = to_s(q.tx), s1 = to_s(q.tx + q.tw);
        const t16 t0 = to_t(q.ty), t1 = to_t(q.ty + q.th);
        const v16 z = next_depth();
        glTexCoord2t16(s0, t0);
        glVertex3v16(q.x0, q.y0, z);
        glTexCoord2t16(s1, t0);
        glVertex3v16(q.x1, q.y0, z);
        glTexCoord2t16(s1, t1);
        glVertex3v16(q.x1, q.y1, z);
        glTexCoord2t16(s0, t1);
        glVertex3v16(q.x0, q.y1, z);
        ++s_frame_draw_calls;
        ++s_flush_draw_calls;
    }
    if (begun) {
        glEnd();
    }
    s_last_texture_id = static_cast<std::uint32_t>(tex->gl_id);
    return true;
}

void dsi_gpu_image(std::span<const std::uint32_t> pixels,
                   int stride,
                   int left,
                   int top,
                   int width,
                   int height,
                   double x,
                   double y,
                   double draw_width,
                   double draw_height,
                   double angle,
                   unsigned tint,
                   double opacity,
                   std::uint64_t key) {
    if (key != 0) {
        if (!dsi_gpu_has_cached_image(key)) {
            dsi_gpu_preload_image(pixels, stride, left, top, width, height, key);
        }
        (void)dsi_gpu_cached_image(width, height, x, y, draw_width, draw_height, angle, tint, opacity, key);
        return;
    }

    int gl_id = 0;
    int tex_w = 0;
    int tex_h = 0;
    int used_w = 0;
    int used_h = 0;
    std::size_t bytes = 0;
    if (!upload_rgb5a1_texture(pixels, stride, left, top, width, height, gl_id, tex_w, tex_h, used_w, used_h, bytes)) {
        return;
    }
    draw_textured_quad_internal(gl_id, used_w, used_h, x, y, draw_width, draw_height, 0.0f, 0.0f, 1.0f, 1.0f, angle,
                                tint, opacity);
    s_pending_delete_textures.push_back(gl_id);
}

void dsi_gpu_set_viewport(int width, int height) {
    s_viewport_w = std::max(1, width);
    s_viewport_h = std::max(1, height);
    if (s_hw_initialized) {
        glViewport(0, 0, 255, 191);
        apply_matrices();
    }
}

void dsi_gpu_viewport(int &width, int &height) noexcept {
    width = s_viewport_w;
    height = s_viewport_h;
}

void dsi_gpu_set_blend_enable(bool enabled) {
    s_blend_enabled = enabled;
    if (s_hw_initialized) {
        if (enabled) {
            glEnable(GL_BLEND);
        } else {
            glDisable(GL_BLEND);
        }
    }
}

void dsi_gpu_set_blend_mode(int src_rgb, int dst_rgb, int src_a, int dst_a, int eq_rgb, int eq_a) {
    (void)src_rgb;
    (void)dst_rgb;
    (void)src_a;
    (void)dst_a;
    (void)eq_rgb;
    (void)eq_a;
}

void dsi_gpu_set_alpha_test(bool enabled, float ref) {
    s_alpha_test_enabled = enabled;
    s_alpha_test_ref = ref;
    if (!s_hw_initialized) {
        return;
    }
    apply_alpha_test_hw();
}

void dsi_gpu_set_color_mask(bool r, bool g, bool b, bool a) {
    (void)r;
    (void)g;
    (void)b;
    (void)a;
}

void dsi_gpu_set_frame_number(std::size_t frame) {
    s_current_frame = frame;
}

std::size_t dsi_gpu_flush_draw_calls() {
    return s_flush_draw_calls;
}

std::size_t dsi_gpu_frame_draw_calls() {
    return s_frame_draw_calls;
}

std::uint32_t dsi_gpu_last_texture_id() {
    return s_last_texture_id;
}

std::vector<std::uint32_t> dsi_gpu_textures_used() {
    return s_textures_used;
}

std::uint32_t dsi_gpu_pixel(int x, int y) {
    (void)x;
    (void)y;
    return 0xff000000u;
}

std::uint32_t dsi_gpu_surface_pixel(std::uint32_t surface_id, int x, int y) {
    (void)surface_id;
    (void)x;
    (void)y;
    return 0xff000000u;
}

bool dsi_gpu_readback(int width, int height, std::span<std::uint32_t> pixels) noexcept {
    (void)width;
    (void)height;
    (void)pixels;
    return false;
}

std::uint32_t dsi_gpu_surface_create(int width, int height) {
    (void)width;
    (void)height;
    return 0u;
}

void dsi_gpu_surface_destroy(std::uint32_t surface_id) {
    (void)surface_id;
}

void dsi_gpu_surface_bind(std::uint32_t surface_id, int width, int height) {
    (void)surface_id;
    (void)width;
    (void)height;
}

void dsi_gpu_surface_clear(std::uint32_t argb) {
    (void)argb;
}

bool dsi_gpu_surface_draw(std::uint32_t surface_id,
                          double left,
                          double top,
                          double width,
                          double height,
                          double x,
                          double y,
                          double dw,
                          double dh,
                          double angle,
                          unsigned tint,
                          double opacity) {
    (void)surface_id;
    (void)left;
    (void)top;
    (void)width;
    (void)height;
    (void)x;
    (void)y;
    (void)dw;
    (void)dh;
    (void)angle;
    (void)tint;
    (void)opacity;
    return false;
}

} // namespace regml
#endif


