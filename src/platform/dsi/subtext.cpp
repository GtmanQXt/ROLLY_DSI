#include "subtext.hpp"

#if REGML_BLOCKSDS
#include "dsi_fontpack.hpp"
#include "dsi_names.hpp"
#include "platform/dsi/gpu.hpp"
#include "platform/dsi/sd_read.hpp"
#include <algorithm>
#include <limits>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <nds.h>
#include <new>
#include <unistd.h>
#include <vector>

namespace regml {
namespace {

// The dialogue takes the top 128 rows of the lower screen; the console keeps the bottom 8 text rows.
constexpr int kWidth = 256;
constexpr int kRows = 128;
constexpr int kConsoleFirstRow = 16;
constexpr int kMargin = 8;
constexpr int kBorder = 2;
// A 16-bit bitmap on the sub engine's BG3, 64 KB into VRAM C (the console uses 44-56 KB); its
// rows 0-127 fill the rest of the bank, and window 0 keeps rows 128-191 to the console.
constexpr int kBitmapBase = 4;
constexpr std::uint16_t kWhite = 0xFFFF;
// Lines taller than this many pixels are shrunk: Undertale's overworld text has 18.
constexpr int kMaxLine = 20;
constexpr int kWidestText = 640; // the widest line the game can show
// Menus (text drawn outside a writer) and choices keep the game's size, as dialogue does: at 1.25
// their one-pixel strokes had to be blended and looked blurred.
constexpr int kMenuZoom = 256; // in 1/256 units
constexpr int kTitleZoom = 512; // the title menu, alone on the lower screen
constexpr double kTitleCopyrightY = 220; // room y of the title's copyright line
constexpr int kShopDivider = 168; // where a shop window's right part starts on the lower screen
// The writer id that menu letters use.
constexpr char kMenuTag = 0;

struct GlyphInfo {
    std::uint8_t w = 0, h = 0;
    std::int16_t shift = 0, offset = 0;
    std::uint32_t bits = 0; // into Font::bits
};
struct Font {
    bool loaded = false;
    unsigned last_used = 0; // frame, so fonts out of use give their memory back
    std::array<std::int16_t, 256> index{};
    std::vector<GlyphInfo> glyphs;
    std::vector<std::uint8_t> bits;
};
struct FaceSprite {
    std::uint32_t sprite = 0;
    std::int16_t ox = 0, oy = 0;
    std::uint16_t frames = 0;
    std::uint8_t kind = 0; // 0 portrait, 1 menu icon (the cursor heart)
    std::uint32_t frames_at = 0;
};
struct FaceFrame {
    std::uint32_t sprite = 0, frame = 0;
    std::int16_t x = 0, y = 0;
    std::uint16_t w = 0, h = 0;
    std::vector<std::uint16_t> pixels;
};
struct Letter {
    const void *writer;
    int x, y;
    int font;
    std::uint32_t character;
    int color;
    int scale_x, scale_y; // 1/256 units
    bool operator==(const Letter &o) const noexcept {
        return writer == o.writer && x == o.x && y == o.y && font == o.font && character == o.character &&
               color == o.color && scale_x == o.scale_x && scale_y == o.scale_y;
    }
};
struct Face {
    int face; // into State::faces
    std::uint32_t frame;
    int x, y; // where the sprite's top-left corner lands, room units
    int scale_x, scale_y;
    bool operator==(const Face &o) const noexcept {
        return face == o.face && frame == o.frame && x == o.x && y == o.y && scale_x == o.scale_x &&
               scale_y == o.scale_y;
    }
};
struct Writer {
    const void *id;
    int origin_x, origin_y, line_height;
    int end_x = 0;     // where its lines wrap
    bool menu = false; // the letters of draw_text calls: menus, titles, the battle status line
};
// Where a writer's text goes on screen.
struct Placement {
    const void *id;
    int left, top, fit, base_x, base_y;
    int squeeze; // like fit, for the distances across: a line a little too wide keeps its letters whole
    bool operator==(const Placement &o) const noexcept {
        return id == o.id && left == o.left && top == o.top && fit == o.fit && base_x == o.base_x &&
               base_y == o.base_y && squeeze == o.squeeze;
    }
};
struct Rect {
    int x, y, w, h;
};

// The text over the battle goes to the upper screen instead when a character is drawn where it
// would be on the lower one (Mad Dummy, whose body is not the enemy's own object): composed here
// and drawn by the 3D engine, in tiles so typing uploads only the few that changed.
constexpr int kTileWide = 64, kTileRows = 16, kAcross = kWidth / kTileWide, kTiles = kAcross * kRows / kTileRows;
constexpr int kAboveTop = 8; // the upper screen's row where the text box starts
// A tile's texture, plus the hash of its pixels: equal tiles (the empty ones) share one.
constexpr std::uint64_t kAboveKey = 0xFFFFA60000000000ULL;
struct Above {
    bool on = false;
    bool body = false;   // this step drew a character over the battle box below
    std::uint32_t touched = 0; // the tiles drawn on since they were last compared
    std::vector<std::uint16_t> pixels;
    std::array<std::uint32_t, kTiles> hash{};
} g_above;
static_assert(kTiles == 32);
// Pixels [x, x + w) by [y, y + h) are about to be drawn on.
void touch(int x, int y, int w, int h) noexcept {
    if (!g_above.on || w <= 0 || h <= 0)
        return;
    const int x0 = std::max(x, 0) / kTileWide, x1 = std::min(x + w - 1, kWidth - 1) / kTileWide;
    const int y0 = std::max(y, 0) / kTileRows, y1 = std::min(y + h - 1, kRows - 1) / kTileRows;
    for (int ty = y0; ty <= y1; ++ty)
        for (int tx = x0; tx <= x1; ++tx)
            g_above.touched |= 1u << (ty * kAcross + tx);
}

volatile std::uint16_t *screen() noexcept {
    if (g_above.on)
        return g_above.pixels.data();
    return reinterpret_cast<volatile std::uint16_t *>(BG_BMP_RAM_SUB(kBitmapBase));
}

struct State {
    int fd = -1;
    std::string path;
    bool dialogue_on_top = false; // dialogos-arriba.txt next to data.win: keep the upper copy too
    bool title_menu = false;     // room_intromenu
    bool fallback_seen = false;  // a bytecode writer drew menu text this step
    bool had_fallback = false;   // ... in the last step
    bool had_writer = false;      // a text writer drew in the last step
    bool force_redraw = false;    // the battle window came or went: redraw the text in full
    std::vector<std::uint32_t> font_offsets;
    std::vector<Font> fonts;
    std::vector<FaceSprite> faces;
    std::vector<FaceFrame> face_cache; // the few portrait frames in use
    std::vector<Letter> letters, shown_letters;
    std::vector<Writer> writers;
    std::vector<Face> face_draws, shown_faces;
    std::vector<Face> icons, shown_icons; // menu icons drawn this step
    std::vector<Face> icon_draws;         // those beside the menu text
    std::vector<std::size_t> icon_writer; // ... and the writer each one goes beside
    bool icon_beside_writer = false;      // the heart is beside a battle menu's options below
    std::vector<Placement> placements, shown_placements;
    std::vector<Rect> face_rects;
    int box_bottom = 0, shown_box_bottom = 0;
    int box_right = kWidth, shown_box_right = kWidth;
    // The widest a writer's message has been so far, so its text does not shrink halfway through.
    struct Widest {
        const void *id;
        std::size_t letters;
        int span;
    };
    std::vector<Widest> widest, next_widest;
    unsigned frame = 0;
    std::vector<std::uint16_t> sums, counts; // shrinking a glyph
    std::vector<std::size_t> reflow_index; // reflow's scratch

    bool read_at(std::uint32_t offset, void *dst, std::size_t bytes) noexcept {
        return dsi_read_at(fd, path.c_str(), offset, dst, bytes);
    }
    static std::uint16_t le16(const std::uint8_t *p) noexcept {
        return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
    }
    static std::uint32_t le32(const std::uint8_t *p) noexcept {
        return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    }

    // Loads one font's glyphs the first time it is drawn (a few KB each).
    const Font *font(int id) {
        if (id < 0 || static_cast<std::size_t>(id) >= fonts.size())
            return nullptr;
        auto &f = fonts[static_cast<std::size_t>(id)];
        f.last_used = frame;
        if (f.loaded)
            return f.glyphs.empty() ? nullptr : &f;
        f.index.fill(-1);
        const auto at = font_offsets[static_cast<std::size_t>(id)];
        std::uint8_t head[4];
        if (!at) {
            f.loaded = true;
            return nullptr;
        }
        // A read that fails, or no memory for the table: tried again the next time it is drawn.
        if (!read_at(at, head, sizeof head))
            return nullptr;
        const auto count = le16(head);
        std::vector<std::uint8_t> table(static_cast<std::size_t>(count) * dsi_fontpack_glyph_bytes);
        if (!read_at(at + 4, table.data(), table.size()))
            return nullptr;
        std::uint32_t first = 0xFFFFFFFFu, last = 0;
        for (std::size_t g = 0; g < count; ++g) {
            const auto *e = table.data() + g * dsi_fontpack_glyph_bytes;
            const std::uint32_t bytes = ((e[1] + 1u) / 2u) * e[2];
            first = std::min(first, le32(e + 8));
            last = std::max(last, le32(e + 8) + bytes);
        }
        if (count == 0 || last < first || last - first > 256 * 1024) {
            f.loaded = true;
            return nullptr;
        }
        f.bits.resize(last - first);
        if (!read_at(first, f.bits.data(), f.bits.size())) {
            f.bits.clear();
            return nullptr;
        }
        f.glyphs.resize(count);
        for (std::size_t g = 0; g < count; ++g) {
            const auto *e = table.data() + g * dsi_fontpack_glyph_bytes;
            auto &glyph = f.glyphs[g];
            glyph.w = e[1];
            glyph.h = e[2];
            glyph.shift = static_cast<std::int16_t>(le16(e + 4));
            glyph.offset = static_cast<std::int16_t>(le16(e + 6));
            glyph.bits = le32(e + 8) - first;
            f.index[e[0]] = static_cast<std::int16_t>(g);
        }
        f.loaded = true;
        return &f;
    }

    int find_face(std::uint32_t sprite) const noexcept {
        // Bullets ask twice each, and most follow one of the same sprite.
        if (sprite == asked_sprite && faces.size() == asked_faces)
            return asked_answer;
        asked_sprite = sprite;
        asked_faces = faces.size();
        return asked_answer = look_for_face(sprite);
    }
    mutable std::uint32_t asked_sprite = 0xFFFFFFFF;
    mutable std::size_t asked_faces = 0;
    mutable int asked_answer = -1;
    int look_for_face(std::uint32_t sprite) const noexcept {
        const auto it = std::lower_bound(faces.begin(), faces.end(), sprite,
                                         [](const FaceSprite &f, std::uint32_t s) { return f.sprite < s; });
        return it != faces.end() && it->sprite == sprite ? static_cast<int>(it - faces.begin()) : -1;
    }
    // One portrait frame, read from the card the first time and kept while in use (2 KB each).
    const FaceFrame *face_frame(int face, std::uint32_t frame) {
        const auto &sprite = faces[static_cast<std::size_t>(face)];
        for (const auto &cached : face_cache)
            if (cached.sprite == sprite.sprite && cached.frame == frame)
                return cached.pixels.empty() ? nullptr : &cached;
        if (face_cache.size() >= 8)
            face_cache.erase(face_cache.begin());
        face_cache.push_back(FaceFrame{sprite.sprite, frame, 0, 0, 0, 0, {}});
        auto &out = face_cache.back();
        std::uint8_t e[dsi_fontpack_frame_bytes];
        if (frame >= sprite.frames || !read_at(sprite.frames_at + frame * dsi_fontpack_frame_bytes, e, sizeof e))
            return nullptr;
        out.x = static_cast<std::int16_t>(le16(e));
        out.y = static_cast<std::int16_t>(le16(e + 2));
        out.w = le16(e + 4);
        out.h = le16(e + 6);
        const auto data = le32(e + 8);
        if (!data || out.w == 0 || out.h == 0 || out.w > 256 || out.h > 256)
            return nullptr;
        out.pixels.resize(static_cast<std::size_t>(out.w) * out.h);
        if (!read_at(data, out.pixels.data(), out.pixels.size() * 2)) {
            out.pixels.clear();
            return nullptr;
        }
        return &out;
    }
};

State *g_state = nullptr;

// The battle window: BG2, an 8-bit bitmap at the start of VRAM C (48 KB; the console moved to
// 48-64 KB for it) under the text on BG3. Its palette is 3-3-2 RGB, so palette index 0 is black.
// The largest; a wide box is shown smaller to fit. At a half, a pixel of the game's sprites (drawn
// at twice their size) is one of the screen: none is doubled or lost, as at 0.6.
constexpr double kBattleScale = 0.5;
struct Battle {
    bool on = false;
    bool drawn = false; // set this step: copy the buffer at present
    double cx = 0, cy = 0;
    double sy = 96; // where cy shows: lower while a text box is up, so it does not cover the box
    int box_top = 0; // the box's upper side, a row of the lower screen
    double scale = kBattleScale; // lower-screen pixels per room unit: smaller for a wide box
    // The same for dsi_battle_place: 16.16, the scale 2.30 and one over it 8.24.
    std::int32_t cx16 = 0, cy16 = 0, sy16 = 0, scale30 = 0, inverse24 = 0;
    std::vector<std::uint8_t> buf; // 256x192 palette indices, drawn in RAM and copied at present
    // Rows drawn this step, and those the screen still shows from the last copy: only they are
    // cleared and copied.
    int top = 192, bottom = 0;
    int shown_top = 0, shown_bottom = 192;
    std::array<std::uint16_t, 256> saved_palette{};
};
Battle g_battle;

// A menu's own window (dsi_menu_begin): what it draws in a step is noted down, and drawn again in
// the lower screen's BG2 bitmap (the battle window's) when it changed.
struct MenuCommand {
    enum Kind : std::uint8_t { rectangle, letter, icon } kind;
    std::int16_t x, y;  // lower-screen pixels
    std::int16_t w, h;  // a rectangle's size, a letter's scale (1/256)
    std::int32_t id;    // font or face
    std::uint32_t what; // character or frame
    std::int32_t color; // 0xBBGGRR
    bool operator==(const MenuCommand &) const = default;
};
struct MenuWindow {
    bool on = false;
    bool full = false; // too many commands: this step's are not complete
    double x0 = 0, y0 = 0, kx = 1, ky = 1, left = 0, top = 0;
    int divider = 0, inset = 0;
    std::vector<MenuCommand> commands, shown;
    std::array<std::uint16_t, 256> saved_palette{};
};
MenuWindow g_menu;

// The text frame's inside is opaque over the battle or menu window, transparent otherwise.
std::uint16_t text_background() noexcept {
    return g_battle.on || g_menu.on ? 0x8000 : 0;
}

void fill(int x, int y, int w, int h, std::uint16_t color) noexcept {
    touch(x, y, w, h);
    auto *px = screen();
    const int x1 = std::min(kWidth, x + w), y1 = std::min(kRows, y + h);
    for (int ty = std::max(y, 0); ty < y1; ++ty)
        for (int tx = std::max(x, 0); tx < x1; ++tx)
            px[ty * kWidth + tx] = color;
}

void clear_all() noexcept {
    touch(0, 0, kWidth, kRows);
    auto *px = reinterpret_cast<volatile std::uint32_t *>(screen());
    for (int i = 0; i < kWidth * kRows / 2; ++i)
        px[i] = 0;
}

std::uint16_t text_color(int bgr, int level) noexcept {
    // Black text (Flowey's and the monsters' speech bubbles are white) turns white here.
    const int luma = ((bgr & 0xFF) * 3 + ((bgr >> 8) & 0xFF) * 6 + ((bgr >> 16) & 0xFF)) / 10;
    if (luma < 48)
        bgr = 0xFFFFFF;
    const auto c = [&](int v) { return (v * level / 15) >> 3; };
    return static_cast<std::uint16_t>(0x8000 | c(bgr & 0xFF) | (c((bgr >> 8) & 0xFF) << 5) |
                                      (c((bgr >> 16) & 0xFF) << 10));
}

bool inside(int x, int y) noexcept {
    return x >= kBorder && x < kWidth - kBorder && y >= kBorder && y < kRows - kBorder;
}

const Writer *writer_of(const State &s, const void *id) noexcept {
    for (const auto &w : s.writers)
        if (w.id == id)
            return &w;
    return nullptr;
}

void draw_letter(State &s, const Letter &l, const Placement &p) {
    const auto *f = s.font(l.font);
    const auto *writer = writer_of(s, l.writer);
    if (!f || !writer || f->index[l.character & 255] < 0)
        return;
    const auto &g = f->glyphs[static_cast<std::size_t>(f->index[l.character & 255])];
    const int sx = l.scale_x * p.fit / 256, sy = l.scale_y * p.fit / 256;
    if (sx <= 0 || sy <= 0 || g.w == 0 || g.h == 0)
        return;
    const int dx = p.base_x + ((l.x - writer->origin_x - p.left) * p.squeeze + 128) / 256 + (g.offset * sx + 128) / 256;
    const int dy = p.base_y + ((l.y - writer->origin_y - p.top) * p.fit + 128) / 256;
    const int dw = std::max(1, (g.w * sx + 128) / 256), dh = std::max(1, (g.h * sy + 128) / 256);
    touch(dx, dy, dw, dh);
    static std::array<std::uint16_t, 16> colors{};
    static int colors_of = -1;
    if (colors_of != (l.color & 0xFFFFFF)) {
        colors_of = l.color & 0xFFFFFF;
        for (int level = 1; level < 16; ++level)
            colors[static_cast<std::size_t>(level)] = text_color(colors_of, level);
    }
    auto *px = screen();
    // The letter's shades at this size, kept: a page of text is the same few dozen letters, and
    // working them out divides for every pixel.
    struct Shaped {
        std::uint32_t key = 0; // font, character
        std::uint16_t w = 0, h = 0;
        std::array<std::uint8_t, 280> level;
    };
    static std::vector<Shaped> shaped;
    const std::size_t area = static_cast<std::size_t>(dw) * static_cast<std::size_t>(dh);
    const std::uint32_t key = (static_cast<std::uint32_t>(l.font) << 8 | (l.character & 255)) + 1;
    Shaped *keep = nullptr;
    if (area <= 280 && l.font >= 0 && l.font < 0x10000) {
        if (shaped.empty())
            shaped.resize(96);
        keep = &shaped[(key * 2654435761u >> 16) % 96];
        if (keep->key == key && keep->w == dw && keep->h == dh) {
            const auto *level = keep->level.data();
            const int x0 = std::max(0, kBorder - dx), x1 = std::min(dw, kWidth - kBorder - dx);
            const int y0 = std::max(0, kBorder - dy), y1 = std::min(dh, kRows - kBorder - dy);
            for (int y = y0; y < y1; ++y) {
                const auto *from = level + y * dw;
                auto *to = px + (dy + y) * kWidth + dx;
                for (int x = x0; x < x1; ++x)
                    if (from[x])
                        to[x] = colors[from[x]];
            }
            return;
        }
        keep->key = key;
        keep->w = static_cast<std::uint16_t>(dw);
        keep->h = static_cast<std::uint16_t>(dh);
        std::memset(keep->level.data(), 0, area);
    }
    const auto put = [&](int x, int y, int v) {
        if (keep)
            keep->level[static_cast<std::size_t>(y * dw + x)] = static_cast<std::uint8_t>(v);
        const int tx = dx + x, ty = dy + y;
        if (v && inside(tx, ty))
            px[ty * kWidth + tx] = colors[static_cast<std::size_t>(v)];
    };
    const int row_bytes = (g.w + 1) / 2;
    const auto *bits = f->bits.data() + g.bits;
    const auto coverage = [&](int x, int y) { return (bits[y * row_bytes + x / 2] >> ((x & 1) * 4)) & 15; };
    if (dw >= g.w && dh >= g.h) {
        if (dw % g.w == 0 && dh % g.h == 0) {
            for (int y = 0; y < dh; ++y)
                for (int x = 0; x < dw; ++x)
                    put(x, y, coverage(x * g.w / dw, y * g.h / dh));
            return;
        }
        // A zoom that is not a whole number: nearest neighbour would make some strokes one pixel
        // wider than others, so blend the four nearest source pixels (8.8 fixed point).
        for (int y = 0; y < dh; ++y) {
            const int fy = std::max(0, ((2 * y + 1) * g.h * 128) / dh - 128);
            const int y0 = std::min(g.h - 1, fy >> 8), y1 = std::min(g.h - 1, y0 + 1), wy = fy & 255;
            for (int x = 0; x < dw; ++x) {
                const int fx = std::max(0, ((2 * x + 1) * g.w * 128) / dw - 128);
                const int x0 = std::min(g.w - 1, fx >> 8), x1 = std::min(g.w - 1, x0 + 1), wx = fx & 255;
                const int top = coverage(x0, y0) * (256 - wx) + coverage(x1, y0) * wx;
                const int bottom = coverage(x0, y1) * (256 - wx) + coverage(x1, y1) * wx;
                const int v = (top * (256 - wy) + bottom * wy + 32768) >> 16;
                put(x, y, std::min(15, v));
            }
        }
        return;
    }
    // Shrinking: average the source pixels of each target pixel, so thin strokes stay visible as
    // grey instead of dropping out, then lift the greys a little.
    static constexpr std::array<std::uint8_t, 16> lift{0, 4, 5, 7, 8, 9, 10, 10, 11, 12, 12, 13, 14, 14, 15, 15};
    const std::size_t cells = static_cast<std::size_t>(dw) * static_cast<std::size_t>(dh);
    s.sums.assign(cells, 0);
    s.counts.assign(cells, 0);
    for (int y = 0; y < g.h; ++y)
        for (int x = 0; x < g.w; ++x) {
            const auto cell =
                static_cast<std::size_t>(std::min(dh - 1, y * dh / g.h) * dw + std::min(dw - 1, x * dw / g.w));
            s.sums[cell] = static_cast<std::uint16_t>(s.sums[cell] + coverage(x, y));
            ++s.counts[cell];
        }
    for (int y = 0; y < dh; ++y)
        for (int x = 0; x < dw; ++x) {
            const auto cell = static_cast<std::size_t>(y * dw + x);
            if (s.counts[cell])
                put(x, y, lift[static_cast<std::size_t>((s.sums[cell] + s.counts[cell] / 2) / s.counts[cell])]);
        }
}

// A portrait's bounds in room units, relative to a writer's origin.
// Bounds of a writer's letters, relative to where its text starts; unchanged when it has none.
void letter_bounds(State &s, const Writer &writer, int &left, int &top, int &right, int &bottom) {
    int l0 = std::numeric_limits<int>::max(), t0 = l0, r0 = std::numeric_limits<int>::min(), b0 = r0;
    for (const auto &l : s.letters) {
        if (l.writer != writer.id)
            continue;
        const auto *f = s.font(l.font);
        if (!f || f->index[l.character & 255] < 0)
            continue;
        const auto &g = f->glyphs[static_cast<std::size_t>(f->index[l.character & 255])];
        const int x0 = l.x - writer.origin_x + g.offset * l.scale_x / 256, y0 = l.y - writer.origin_y;
        l0 = std::min(l0, x0);
        t0 = std::min(t0, y0);
        r0 = std::max(r0, x0 + g.w * l.scale_x / 256);
        b0 = std::max(b0, y0 + g.h * l.scale_y / 256);
    }
    if (l0 <= r0 && t0 <= b0)
        left = l0, top = t0, right = r0, bottom = b0;
}

Rect face_bounds(State &s, const Face &face, const Writer &writer) {
    const auto *frame = s.face_frame(face.face, face.frame);
    if (!frame)
        return {0, 0, 0, 0};
    return {face.x - writer.origin_x + frame->x * face.scale_x / 256,
            face.y - writer.origin_y + frame->y * face.scale_y / 256, frame->w * face.scale_x / 256,
            frame->h * face.scale_y / 256};
}

// Draws sprites (portraits beside the first writer's text, or menu icons) placed like a writer's
// text, remembering where they went when rects is given.
void draw_sprites(State &s, const std::vector<Face> &list, const Placement &p, const Writer &writer,
                  std::vector<Rect> *rects) {
    auto *px = screen();
    for (const auto &face : list) {
        const auto *frame = s.face_frame(face.face, face.frame);
        if (!frame)
            continue;
        const auto b = face_bounds(s, face, writer);
        const int dx = p.base_x + ((b.x - p.left) * p.squeeze + 128) / 256;
        const int dy = p.base_y + ((b.y - p.top) * p.fit + 128) / 256;
        const int dw = std::max(1, (b.w * p.fit + 128) / 256), dh = std::max(1, (b.h * p.fit + 128) / 256);
        touch(dx, dy, dw, dh);
        for (int y = 0; y < dh; ++y)
            for (int x = 0; x < dw; ++x) {
                const int tx = dx + x, ty = dy + y;
                const auto c = frame->pixels[static_cast<std::size_t>(y * frame->h / dh) * frame->w +
                                             static_cast<std::size_t>(x * frame->w / dw)];
                if ((c & 0x8000) && inside(tx, ty))
                    px[ty * kWidth + tx] = c;
            }
        if (rects)
            rects->push_back({dx, dy, dw, dh});
    }
}

void draw_faces(State &s, const Placement &p, const Writer &writer) {
    draw_sprites(s, s.face_draws, p, writer, &s.face_rects);
}

// Text written for a narrow speech bubble (the monsters' in battle: two or three words a line)
// came out below as a tall column that ran past the box. Its words go again into lines as wide
// as the lower screen. Every frame from the game's own letters, so the result is the same each
// time and typing still draws only the new letters (but for a word moving to the next line).
void reflow(State &s) {
    const int avail = kWidth - 2 * kMargin;
    std::vector<std::size_t> &idx = s.reflow_index;
    for (const auto &writer : s.writers) {
        // In battle the bubbles' letters come as menu text (their writer is drawn by its bytecode).
        if (!g_battle.on)
            continue;
        const int fit = writer.line_height > kMaxLine ? kMaxLine * 256 / writer.line_height : 256;
        const int limit = avail * 256 / fit - 4; // room units that fit the lower screen
        idx.clear();
        for (std::size_t k = 0; k < s.letters.size(); ++k)
            if (s.letters[k].writer == writer.id)
                idx.push_back(k);
        if (idx.size() < 2)
            continue;
        // A letter's usual advance: the most common step to the next letter on its line.
        const int min_line = std::max(2, writer.line_height / 2);
        int adv = 0;
        {
            std::array<int, 64> votes{};
            for (std::size_t n = 1; n < idx.size(); ++n) {
                const auto &a = s.letters[idx[n - 1]], &b = s.letters[idx[n]];
                const int d = b.x - a.x;
                if (std::abs(b.y - a.y) < min_line && d > 0 && d < 64)
                    ++votes[static_cast<std::size_t>(d)];
            }
            for (int d = 1; d < 64; ++d)
                if (votes[static_cast<std::size_t>(d)] > votes[static_cast<std::size_t>(adv)])
                    adv = d;
            if (adv == 0)
                adv = std::max(4, writer.line_height / 2);
        }
        // Where the text starts: a menu has no origin, so its first letter's line and leftmost letter.
        int base_x = writer.origin_x, base_y = writer.origin_y;
        if (writer.menu) {
            base_x = std::numeric_limits<int>::max();
            for (const auto k : idx)
                base_x = std::min(base_x, s.letters[k].x);
            base_y = s.letters[idx[0]].y;
        }
        // Only a narrow message of several lines (the bubbles break them by hand, every two or
        // three words): the battle's own text box is already as wide as the screen, and a menu's
        // options ("* Check", "* Talk") keep their lines.
        int line_step = 0;
        {
            int lines = 1, widest = 0;
            bool options = false;
            for (std::size_t n = 0; n < idx.size(); ++n) {
                const auto &l = s.letters[idx[n]];
                const bool line_start = n == 0 || std::abs(l.y - s.letters[idx[n - 1]].y) >= min_line ||
                                        l.x < s.letters[idx[n - 1]].x;
                if (n > 0 && line_start) {
                    ++lines;
                    const int d = std::abs(l.y - s.letters[idx[n - 1]].y);
                    if (d >= min_line && (line_step == 0 || d < line_step))
                        line_step = d;
                }
                if (line_start && l.character == '*' && n + 1 < idx.size() &&
                    (s.letters[idx[n + 1]].character == ' ' || s.letters[idx[n + 1]].x - l.x > adv + adv / 2))
                    options = true;
                widest = std::max(widest, l.x - base_x + adv);
            }
            if (lines < 2 || options || widest * 2 > limit)
                continue;
        }
        if (writer.line_height > 0)
            line_step = writer.line_height;
        else if (line_step == 0)
            line_step = adv * 2;
        int cx = 0, line = 0;
        std::size_t n = 0;
        int line_y = s.letters[idx[0]].y; // the original line's first letter, for the shake offsets
        while (n < idx.size()) {
            auto &first = s.letters[idx[n]];
            if (first.character == ' ') {
                first.x = base_x + cx;
                first.y = base_y + line * line_step;
                ++n;
                continue;
            }
            // One word: until a space, a new line or a gap of a space (menu text has no spaces).
            std::size_t end = n + 1;
            while (end < idx.size()) {
                const auto &a = s.letters[idx[end - 1]], &b = s.letters[idx[end]];
                if (b.character == ' ' || std::abs(b.y - a.y) >= min_line || b.x < a.x || 2 * (b.x - a.x) > 3 * adv)
                    break;
                ++end;
            }
            if (n > 0) {
                const auto &prev = s.letters[idx[n - 1]];
                if (std::abs(first.y - prev.y) >= min_line || first.x < prev.x)
                    line_y = first.y;
            }
            const int x0 = first.x, y0 = line_y;
            const int width = s.letters[idx[end - 1]].x - x0 + adv;
            if (cx > 0 && cx + width > limit) {
                ++line;
                cx = 0;
            }
            for (std::size_t m = n; m < end; ++m) {
                auto &l = s.letters[idx[m]];
                l.x = base_x + cx + (l.x - x0);
                l.y = base_y + line * line_step + std::clamp(l.y - y0, -line_step / 2, line_step / 2);
            }
            cx += width + adv;
            n = end;
        }
    }
}

void lay_out(State &s) {
    s.placements.clear();
    s.icon_draws.clear();
    s.icon_writer.clear();
    s.next_widest.clear();
    int cursor = kBorder + 4, first_span = 0;
    for (std::size_t wi = 0; wi < s.writers.size(); ++wi) {
        const auto &writer = s.writers[wi];
        // Bounds of this writer's letters (and, for the first one, the portraits), relative to
        // where its text starts. A menu has no start: just the bounds of its letters.
        int left = 0, top = 0, right = 0, bottom = writer.line_height * 3;
        if (writer.menu) {
            left = top = std::numeric_limits<int>::max();
            right = bottom = std::numeric_limits<int>::min();
        }
        std::size_t letter_count = 0;
        for (const auto &l : s.letters) {
            if (l.writer != writer.id)
                continue;
            ++letter_count;
            const auto *f = s.font(l.font);
            if (!f || f->index[l.character & 255] < 0)
                continue;
            const auto &g = f->glyphs[static_cast<std::size_t>(f->index[l.character & 255])];
            const int x0 = l.x - writer.origin_x + g.offset * l.scale_x / 256;
            const int y0 = l.y - writer.origin_y;
            left = std::min(left, x0);
            right = std::max(right, x0 + g.w * l.scale_x / 256);
            // A choice's last space can wrap to a line of its own, which made the frame taller.
            if (l.character == ' ')
                continue;
            top = std::min(top, y0);
            bottom = std::max(bottom, y0 + g.h * l.scale_y / 256);
        }
        if (writer.menu && (left > right || top > bottom)) {
            // No letter the fontpack has: an empty placement, so placements match writers.
            left = top = 0;
            right = bottom = 1;
        } else if (writer.menu || (!g_battle.on && letter_count > 0)) {
            // The cursor heart, where it is beside the menu text (or beside a battle menu's
            // options, which a text writer draws).
            int text_left = left, text_top = top, text_right = right, text_bottom = bottom;
            if (!writer.menu)
                letter_bounds(s, writer, text_left, text_top, text_right, text_bottom);
            const int near_left = text_left - 40, near_right = text_right + 40, near_top = text_top - 12,
                      near_bottom = text_bottom + 12;
            for (const auto &icon : s.icons) {
                const auto b = face_bounds(s, icon, writer);
                if (b.w <= 0 || b.x + b.w < near_left || b.x > near_right || b.y + b.h < near_top ||
                    b.y > near_bottom)
                    continue;
                s.icon_draws.push_back(icon);
                s.icon_writer.push_back(wi);
                left = std::min(left, b.x);
                top = std::min(top, b.y);
                right = std::max(right, b.x + b.w);
                bottom = std::max(bottom, b.y + b.h);
            }
        }
        // The portrait sits beside the first text, also when a writer's choices made it menu
        // text (it is drawn there; left out of the bounds it would cover the letters).
        if (wi == 0)
            for (const auto &face : s.face_draws) {
                const auto b = face_bounds(s, face, writer);
                if (b.w <= 0)
                    continue;
                left = std::min(left, b.x);
                top = std::min(top, b.y);
                right = std::max(right, b.x + b.w);
                bottom = std::max(bottom, b.y + b.h);
            }
        // Original size, unless the lines are taller than kMaxLine (the 640x480 battle text) or
        // the text is wider than the screen.
        const int avail = kWidth - 2 * kMargin;
        int span = std::max(1, right - left);
        if (!writer.menu) {
            // Battle text (taller lines than kMaxLine) is shrunk to its full width from the first
            // letter, so it keeps one size while it types out.
            // Some texts have no end (9999: the Game Over's), which made their letters a dot.
            if (writer.line_height > kMaxLine && writer.end_x > writer.origin_x &&
                writer.end_x - writer.origin_x <= kWidestText)
                span = std::max(span, writer.end_x - writer.origin_x);
            // Fewer letters than last time: a new message, which starts from its own width.
            for (const auto &w : s.widest)
                if (w.id == writer.id && letter_count >= w.letters)
                    span = std::max(span, w.span);
            s.next_widest.push_back({writer.id, letter_count, span});
        }
        int fit = 256;
        int base_x = kMargin;
        if (writer.menu) {
            // A little larger than in the game, as long as it fits what is left of the screen.
            const int height = std::max(1, bottom - top);
            const int avail_height = std::max(16, kRows - kBorder - 4 - cursor);
            fit = std::min({s.title_menu ? kTitleZoom : kMenuZoom, avail * 256 / span, avail_height * 256 / height});
            fit = std::max(fit, 64);
            // Only whole sizes above the game's: between them the letters are blended, blurred.
            if (fit > 256)
                fit &= ~255;
            // A choice stays where its question was typed.
            base_x = s.had_fallback ? kMargin : std::max(kMargin, (kWidth - span * fit / 256) / 2);
        } else if (writer.line_height > kMaxLine) {
            fit = kMaxLine * 256 / writer.line_height;
        }
        if (span * fit > avail * 256)
            fit = avail * 256 / span;
        if (!writer.menu) {
            // Never past the frame: a long message shrinks to the rows that are left.
            const int avail_height = std::max(16, kRows - kBorder - 4 - cursor);
            const int height = std::max(1, bottom - top);
            if (height * fit > avail_height * 256)
                fit = std::max(64, avail_height * 256 / height);
        }
        // Slightly too wide: the letters a little closer instead of smaller, which blurs them.
        const int squeeze = fit;
        if (fit < 256 && fit >= 208 && writer.line_height <= kMaxLine && cursor + bottom - top <= kRows - kBorder - 4)
            fit = 256;
        // Two shopkeepers talking at once, each in a half of the window: side by side here too, so
        // the menu under them stays in sight.
        int at = cursor;
        if (g_menu.on && wi == 1 && !writer.menu && !s.writers[0].menu && squeeze == 256 && s.placements[0].squeeze == 256 &&
            span <= kWidth / 2 - 12 && first_span <= kWidth / 2 - 12 &&
            std::abs(writer.origin_x - s.writers[0].origin_x) > 60) {
            const bool right_side = writer.origin_x > s.writers[0].origin_x;
            base_x = right_side ? kWidth / 2 + 4 : kMargin;
            s.placements[0].base_x = right_side ? kMargin : kWidth / 2 + 4;
            at = s.placements[0].base_y;
        }
        if (wi == 0)
            first_span = span;
        s.placements.push_back(Placement{writer.id, left, top, fit, base_x, at, squeeze});
        cursor = std::max(cursor, at + ((bottom - top) * fit + 255) / 256 + 6);
    }
    // What a shopkeeper says in the narrow part of the window (its right one): the frame leaves the
    // item's description, over that part, in sight.
    s.box_right = g_menu.on && s.writers.size() == 1 && !s.writers[0].menu && s.writers[0].origin_x >= 200 &&
                          first_span <= kShopDivider - 2 * kMargin
                      ? kShopDivider
                      : kWidth;
    s.box_bottom = s.writers.empty() ? 0 : std::min(kRows, cursor + 2);
    s.widest.swap(s.next_widest);
    s.icon_beside_writer = std::any_of(s.icon_writer.begin(), s.icon_writer.end(),
                                       [&](std::size_t wi) { return !s.writers[wi].menu; });
}

// Whether the text goes above; the change redraws it whole on its new screen.
void place_text(State &s) {
    const bool want = g_battle.on && !s.writers.empty() && (g_above.on || g_above.body);
    if (want == g_above.on)
        return;
    if (want) {
        try {
            g_above.pixels.assign(static_cast<std::size_t>(kWidth) * kRows, 0);
        } catch (const std::bad_alloc &) {
            return; // it stays below
        }
        clear_all();
        g_above.hash.fill(0);
        g_above.touched = 0;
    } else {
        for (const auto hash : g_above.hash)
            if (hash != 0)
                dsi_gpu_invalidate_cached_image(kAboveKey + hash);
        std::vector<std::uint16_t>().swap(g_above.pixels);
    }
    g_above.on = want;
    s.force_redraw = true;
}

// The text box over what the game drew on the upper screen this step, a texel a pixel.
void draw_above(const State &s) {
    if (!g_above.on)
        return;
    const int rows = std::min(kRows, s.shown_box_bottom);
    for (int k = 0; k < kTiles; ++k) {
        if (!(g_above.touched >> k & 1u) || k / kAcross * kTileRows >= rows)
            continue;
        g_above.touched &= ~(1u << k);
        std::uint32_t hash = 2166136261u;
        for (int y = 0; y < kTileRows; ++y) {
            const auto *from = g_above.pixels.data() + (k / kAcross * kTileRows + y) * kWidth + k % kAcross * kTileWide;
            for (int x = 0; x < kTileWide; x += 2)
                hash = (hash ^ (from[x] | static_cast<std::uint32_t>(from[x + 1]) << 16)) * 16777619u, hash ^= hash >> 15;
        }
        if (hash != g_above.hash[static_cast<std::size_t>(k)]) {
            const auto old = std::exchange(g_above.hash[static_cast<std::size_t>(k)], hash);
            if (old != 0 && std::find(g_above.hash.begin(), g_above.hash.end(), old) == g_above.hash.end())
                dsi_gpu_invalidate_cached_image(kAboveKey + old);
        }
    }
    int vw = 0, vh = 0;
    dsi_gpu_viewport(vw, vh);
    // A quarter pixel in from the screen's pixel, as draw_text's small glyphs: the corners snap down.
    const auto at_x = [&](int p) { return static_cast<std::int16_t>((4 * p + 1) * vw / 32); };
    const auto at_y = [&](int p) { return static_cast<std::int16_t>((4 * p + 1) * vh / 24); };
    for (int k = 0; k / kAcross * kTileRows < rows && k < kTiles; ++k) {
        const auto key = kAboveKey + g_above.hash[static_cast<std::size_t>(k)];
        const int left = k % kAcross * kTileWide, top = k / kAcross * kTileRows, high = std::min(kTileRows, rows - top);
        if (!dsi_gpu_has_cached_image(key)) {
            std::array<std::uint16_t, kTileWide * kTileRows> tile;
            for (int y = 0; y < kTileRows; ++y)
                std::memcpy(tile.data() + y * kTileWide, g_above.pixels.data() + (top + y) * kWidth + left, kTileWide * 2);
            dsi_gpu_preload_rgb5a1(tile, kTileWide, kTileRows, key);
        }
        const DsiGlyphQuad quad{at_x(left), at_y(kAboveTop + top), at_x(left + kTileWide), at_y(kAboveTop + top + high),
                                0, 0, kTileWide, static_cast<std::uint8_t>(high)};
        (void)dsi_gpu_cached_glyphs_v16(key, std::span<const DsiGlyphQuad>(&quad, 1), 0xFFFFFF, 1.0);
    }
}

void redraw(State &s) {
    clear_all();
    s.face_rects.clear();
    if (s.writers.empty())
        return;
    if (g_battle.on || g_menu.on)
        fill(0, 0, s.box_right, s.box_bottom, text_background());
    draw_faces(s, s.placements[0], s.writers[0]);
    for (std::size_t k = 0; k < s.icon_draws.size(); ++k) {
        const auto wi = s.icon_writer[k];
        if (wi < s.writers.size() && wi < s.placements.size())
            draw_sprites(s, std::vector<Face>{s.icon_draws[k]}, s.placements[wi], s.writers[wi], nullptr);
    }
    for (const auto &l : s.letters)
        for (std::size_t wi = 0; wi < s.writers.size(); ++wi)
            if (s.writers[wi].id == l.writer)
                draw_letter(s, l, s.placements[wi]);
    // A frame like the game's text box.
    const int bottom = s.box_bottom;
    fill(0, 0, s.box_right, kBorder, kWhite);
    fill(0, bottom - kBorder, s.box_right, kBorder, kWhite);
    fill(0, 0, kBorder, bottom, kWhite);
    fill(s.box_right - kBorder, 0, kBorder, bottom, kWhite);
}

} // namespace

void dsi_subtext_init(const std::filesystem::path &dir) {
    if (g_state)
        return;
    const auto path = dsi_pack_file(dir, "fontpack").string();
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        std::printf("Sin dialogos abajo: falta %s\n", path.c_str());
        return;
    }
    try {
        auto state = std::make_unique<State>();
        state->fd = fd;
        state->path = path;
        std::uint8_t head[dsi_fontpack_header_bytes];
        if (!state->read_at(0, head, sizeof head) ||
            std::memcmp(head, dsi_fontpack_magic.data(), dsi_fontpack_magic.size()) != 0) {
            std::printf("rolly-dsi.fontpack es de otra version: generalo de nuevo\n");
            ::close(fd);
            return;
        }
        const auto count = State::le32(head + 8);
        const auto faces_at = State::le32(head + 12);
        if (count > 4096) {
            ::close(fd);
            return;
        }
        std::vector<std::uint8_t> table(static_cast<std::size_t>(count) * 4);
        if (!state->read_at(dsi_fontpack_header_bytes, table.data(), table.size())) {
            ::close(fd);
            return;
        }
        state->font_offsets.resize(count);
        for (std::size_t i = 0; i < count; ++i)
            state->font_offsets[i] = State::le32(table.data() + i * 4);
        state->fonts.resize(count);
        std::uint8_t face_head[4];
        if (faces_at && state->read_at(faces_at, face_head, sizeof face_head)) {
            const auto face_count = std::min<std::uint32_t>(State::le32(face_head), 4096);
            std::vector<std::uint8_t> entries(face_count * dsi_fontpack_face_bytes);
            if (state->read_at(faces_at + 4, entries.data(), entries.size()))
                for (std::uint32_t i = 0; i < face_count; ++i) {
                    const auto *e = entries.data() + i * dsi_fontpack_face_bytes;
                    state->faces.push_back(FaceSprite{State::le32(e), static_cast<std::int16_t>(State::le16(e + 4)),
                                                      static_cast<std::int16_t>(State::le16(e + 6)),
                                                      State::le16(e + 8), e[10], State::le32(e + 12)});
                }
            std::sort(state->faces.begin(), state->faces.end(),
                      [](const FaceSprite &a, const FaceSprite &b) { return a.sprite < b.sprite; });
        }
        state->letters.reserve(256);
        state->shown_letters.reserve(256);
        {
            const int top = ::open((dir / "dialogos-arriba.txt").string().c_str(), O_RDONLY);
            state->dialogue_on_top = top >= 0;
            if (top >= 0)
                ::close(top);
        }
        std::printf(state->dialogue_on_top ? "Dialogos arriba y abajo\n" : "Dialogos solo abajo\n");
        g_state = state.release();
    } catch (const std::bad_alloc &) {
        ::close(fd);
        return;
    }
    // Lower screen: the console keeps its text layer on top, the dialogue bitmap goes under it.
    // Its map moves from 44 KB to 62 KB, which leaves the first 48 KB of VRAM C to the battle window.
    consoleInit(nullptr, 0, BgType_Text4bpp, BgSize_T_256x256, 31, 3, false, true);
    consoleClear();
    consoleSetWindow(nullptr, 0, kConsoleFirstRow, 32, 24 - kConsoleFirstRow);
    REG_BG3CNT_SUB = static_cast<std::uint16_t>(BG_BMP16_256x256 | BG_BMP_BASE(kBitmapBase) | BG_PRIORITY(3));
    REG_BG3PA_SUB = 1 << 8;
    REG_BG3PB_SUB = 0;
    REG_BG3PC_SUB = 0;
    REG_BG3PD_SUB = 1 << 8;
    REG_BG3X_SUB = 0;
    REG_BG3Y_SUB = 0;
    clear_all();
    // Window 0 covers the console rows and shows only the console there; elsewhere both layers.
    // (Registers: left << 8 | right, top << 8 | bottom; layer bits 0-3 are BG0-BG3.)
    REG_WIN0H_SUB = 0 << 8 | 255;
    REG_WIN0V_SUB = static_cast<std::uint16_t>(kRows << 8 | 192);
    REG_WININ_SUB = 1 << 0;
    REG_WINOUT_SUB = 1 << 0 | 1 << 3;
    REG_DISPCNT_SUB = MODE_5_2D | DISPLAY_BG0_ACTIVE | DISPLAY_BG3_ACTIVE | DISPLAY_WIN0_ON;
    std::printf("Dialogos abajo: %u caras\n", static_cast<unsigned>(g_state->faces.size()));
}

void dsi_subtext_frame_begin() noexcept {
    if (!g_state)
        return;
    g_state->letters.clear();
    g_state->writers.clear();
    g_state->face_draws.clear();
    g_state->icons.clear();
    g_menu.commands.clear();
    g_menu.full = false;
    // Drop the glyphs of fonts unused for about ten seconds (they load again when needed).
    if ((++g_state->frame & 63) == 0)
        for (auto &f : g_state->fonts)
            if (f.loaded && g_state->frame - f.last_used > 600) {
                f.loaded = false;
                std::vector<GlyphInfo>().swap(f.glyphs);
                std::vector<std::uint8_t>().swap(f.bits);
            }
}

void dsi_subtext_letter(const void *writer, double origin_x, double origin_y, double line_height, double end_x,
                        int font,
                        unsigned character, double x, double y, int color, double scale_x, double scale_y,
                        double angle) noexcept {
    auto *s = g_state;
    if (!s || angle != 0 || !(scale_x > 0) || !(scale_y > 0) || s->letters.size() >= 2048)
        return;
    const auto round = [](double v) { return static_cast<int>(std::lround(std::isfinite(v) ? v : 0)); };
    try {
        if (!writer_of(*s, writer))
            s->writers.push_back(Writer{writer, round(origin_x), round(origin_y), std::max(0, round(line_height)),
                                        round(end_x)});
        s->letters.push_back(Letter{writer, round(x), round(y), font, character, color,
                                    round(std::min(scale_x, 8.0) * 256), round(std::min(scale_y, 8.0) * 256)});
    } catch (const std::bad_alloc &) {
    }
}

void dsi_subtext_letter_whole(const void *writer, int font, unsigned character, int x, int y, int color, double scale_x,
                              double scale_y) noexcept {
    auto *s = g_state;
    if (!s || s->letters.size() >= 2048)
        return;
    // A run of letters shares its scale: rounded once.
    static double last_x = 0, last_y = 0;
    static int whole_x = 0, whole_y = 0;
    if (scale_x != last_x || scale_y != last_y) {
        const auto round = [](double v) { return v > 0 ? static_cast<int>(std::lround(std::min(v, 8.0) * 256)) : 0; };
        whole_x = round(scale_x);
        whole_y = round(scale_y);
        last_x = scale_x;
        last_y = scale_y;
    }
    if (!(scale_x > 0) || !(scale_y > 0))
        return;
    try {
        s->letters.push_back(Letter{writer, x, y, font, character, color, whole_x, whole_y});
    } catch (const std::bad_alloc &) {
    }
}

bool dsi_subtext_needs_writer(const void *writer) noexcept {
    return g_state && !writer_of(*g_state, writer);
}

bool dsi_subtext_writer_drawing = false;
bool dsi_subtext_fallback_writer = false;

void dsi_subtext_menu_letter(int font, unsigned character, double x, double y, int color, double scale_x,
                             double scale_y) noexcept {
    auto *s = g_state;
    if (!s || dsi_subtext_writer_drawing || character == ' ' || !(scale_x > 0) || !(scale_y > 0) ||
        s->letters.size() >= 2048)
        return;
    if (s->title_menu && y >= kTitleCopyrightY)
        return;
    // The battle's status line and menus stay above while the battle window is below.
    if (g_battle.on && !dsi_subtext_fallback_writer)
        return;
    if (dsi_subtext_fallback_writer)
        s->fallback_seen = true;
    const auto round = [](double v) { return static_cast<int>(std::lround(std::isfinite(v) ? v : 0)); };
    try {
        if (!writer_of(*s, &kMenuTag)) {
            Writer menu{&kMenuTag, 0, 0, 0, 0};
            menu.menu = true;
            s->writers.push_back(menu);
        }
        s->letters.push_back(Letter{&kMenuTag, round(x), round(y), font, character, color,
                                    round(std::min(scale_x, 8.0) * 256), round(std::min(scale_y, 8.0) * 256)});
    } catch (const std::bad_alloc &) {
    }
}

bool dsi_subtext_sprite(int sprite, unsigned frame, double x, double y, double scale_x, double scale_y,
                        double alpha) noexcept {
    auto *s = g_state;
    if (!s || s->faces.empty() || sprite < 0 || !(alpha > 0) || !(scale_x > 0) || !(scale_y > 0))
        return false;
    const int face = s->find_face(static_cast<std::uint32_t>(sprite));
    if (face < 0)
        return false;
    const auto &f = s->faces[static_cast<std::size_t>(face)];
    const auto round = [](double v) { return static_cast<int>(std::lround(std::isfinite(v) ? v : 0)); };
    auto &list = f.kind == 1 ? s->icons : s->face_draws;
    // A portrait (not the menu heart) beside a dialogue shows only below.
    // Always, not only while a writer is up: between pages a frame has no writer yet, and
    // checking for one made the portrait blink on the upper screen.
    // The choice heart beside a writer's choices (drawn through its bytecode) too.
    // The heart beside a battle menu's options (shown below) too, outside the attacks.
    const bool only_below =
        !s->dialogue_on_top && (f.kind != 1 || s->had_fallback || (s->icon_beside_writer && !g_battle.on));
    if (list.size() >= 8)
        return only_below;
    try {
        list.push_back(Face{face, frame, round(x - f.ox * scale_x), round(y - f.oy * scale_y),
                            round(std::min(scale_x, 8.0) * 256), round(std::min(scale_y, 8.0) * 256)});
    } catch (const std::bad_alloc &) {
    }
    return only_below;
}

bool dsi_subtext_bottom_only() noexcept {
    return g_state && !g_state->dialogue_on_top;
}

bool dsi_subtext_dialogue_shown() noexcept {
    return g_state && g_state->had_writer;
}

void dsi_subtext_set_title_menu(bool on) noexcept {
    if (g_state)
        g_state->title_menu = on;
}

bool dsi_subtext_menu_only_below(double y) noexcept {
    return g_state && g_state->title_menu && !g_state->dialogue_on_top && y < kTitleCopyrightY;
}

bool dsi_subtext_is_face(int sprite) noexcept {
    const auto *s = g_state;
    if (!s || sprite < 0)
        return false;
    const int face = s->find_face(static_cast<std::uint32_t>(sprite));
    return face >= 0 && s->faces[static_cast<std::size_t>(face)].kind != 1;
}

namespace {
void text_layout() noexcept;
void battle_layout() noexcept;

void close_menu(State &s) noexcept {
    if (!g_menu.on)
        return;
    g_menu.on = false;
    std::vector<MenuCommand>().swap(g_menu.shown);
    for (int i = 0; i < 256; ++i)
        BG_PALETTE_SUB[i] = g_menu.saved_palette[static_cast<std::size_t>(i)];
    text_layout();
    s.force_redraw = true;
}

// Draws the noted commands into buf (256x192 indices into palette, whose first is black).
void draw_menu(State &s, std::vector<std::uint8_t> &buf, std::array<std::uint16_t, 256> &palette) {
    int colors = 1;
    palette.fill(0);
    const auto index_of = [&](std::uint16_t color) {
        color &= 0x7FFF;
        for (int i = 0; i < colors; ++i)
            if (palette[static_cast<std::size_t>(i)] == color)
                return static_cast<std::uint8_t>(i);
        if (colors == 256)
            return std::uint8_t{255};
        palette[static_cast<std::size_t>(colors)] = color;
        return static_cast<std::uint8_t>(colors++);
    };
    for (const auto &c : g_menu.commands) {
        if (c.kind == MenuCommand::rectangle) {
            const auto color = index_of(static_cast<std::uint16_t>(
                ((c.color & 0xFF) >> 3) | (((c.color >> 8) & 0xFF) >> 3) << 5 | (((c.color >> 16) & 0xFF) >> 3) << 10));
            const int x0 = std::max<int>(c.x, 0), x1 = std::min<int>(c.x + c.w, kWidth);
            const int y0 = std::max<int>(c.y, 0), y1 = std::min<int>(c.y + c.h, 192);
            for (int y = y0; y < y1 && x0 < x1; ++y)
                std::memset(buf.data() + y * kWidth + x0, color, static_cast<std::size_t>(x1 - x0));
            continue;
        }
        if (c.kind == MenuCommand::icon) {
            const auto *frame = s.face_frame(c.id, c.what);
            if (!frame)
                continue;
            for (int y = 0; y < frame->h; ++y)
                for (int x = 0; x < frame->w; ++x) {
                    const int tx = c.x + frame->x + x, ty = c.y + frame->y + y;
                    const auto pixel = frame->pixels[static_cast<std::size_t>(y) * frame->w + static_cast<std::size_t>(x)];
                    if ((pixel & 0x8000) && tx >= 0 && tx < kWidth && ty >= 0 && ty < 192)
                        buf[static_cast<std::size_t>(ty * kWidth + tx)] = index_of(pixel);
                }
            continue;
        }
        const auto *f = s.font(c.id);
        if (!f || f->index[c.what & 255] < 0)
            continue;
        const auto &g = f->glyphs[static_cast<std::size_t>(f->index[c.what & 255])];
        const int dw = g.w * c.w / 256, dh = g.h * c.h / 256;
        const int dx = c.x + g.offset * c.w / 256;
        const auto *bits = f->bits.data() + g.bits;
        std::array<std::uint8_t, 16> shades{};
        for (int y = 0; y < dh; ++y)
            for (int x = 0; x < dw; ++x) {
                const int sx = x * g.w / dw, sy = y * g.h / dh, tx = dx + x, ty = c.y + y;
                const int level = (bits[sy * ((g.w + 1) / 2) + sx / 2] >> ((sx & 1) * 4)) & 15;
                if (!level || tx < 0 || tx >= kWidth || ty < 0 || ty >= 192)
                    continue;
                auto &shade = shades[static_cast<std::size_t>(level)];
                if (!shade)
                    shade = index_of(text_color(c.color, level));
                buf[static_cast<std::size_t>(ty * kWidth + tx)] = shade;
            }
    }
}

void present_menu(State &s) noexcept {
    auto &m = g_menu;
    // Boxes with no text in them (a shop's empty window while the keeper talks) are not a menu.
    if (g_battle.on || m.full || std::none_of(m.commands.begin(), m.commands.end(), [](const MenuCommand &c) {
            return c.kind == MenuCommand::letter;
        })) {
        close_menu(s);
        return;
    }
    if (m.on && m.commands == m.shown)
        return;
    try {
        std::vector<std::uint8_t> buf(static_cast<std::size_t>(kWidth) * 192, 0);
        std::array<std::uint16_t, 256> palette;
        draw_menu(s, buf, palette);
        m.shown = m.commands;
        if (!m.on)
            for (int i = 0; i < 256; ++i)
                m.saved_palette[static_cast<std::size_t>(i)] = BG_PALETTE_SUB[i];
        DC_FlushRange(buf.data(), static_cast<std::uint32_t>(buf.size()));
        dmaCopyWords(3, buf.data(), BG_BMP_RAM_SUB(0), static_cast<std::uint32_t>(buf.size()));
        for (int i = 0; i < 256; ++i)
            BG_PALETTE_SUB[i] = palette[static_cast<std::size_t>(i)];
        if (!m.on) {
            m.on = true;
            battle_layout();
            s.force_redraw = true;
        }
    } catch (const std::bad_alloc &) {
        close_menu(s);
    }
}

void add_menu_command(const MenuCommand &c) noexcept {
    if (g_menu.commands.size() >= 1024) {
        g_menu.full = true;
        return;
    }
    try {
        g_menu.commands.push_back(c);
    } catch (const std::bad_alloc &) {
        g_menu.full = true;
    }
}
std::int16_t menu_pixel(double v) noexcept {
    return static_cast<std::int16_t>(std::floor(std::clamp(v, -2000.0, 2000.0) + 0.5));
}
// Where text or the heart at room x starts: in the left column, a little to the left.
std::int16_t menu_text_x(double x) noexcept {
    const auto px = menu_pixel((x - g_menu.x0) * g_menu.kx + g_menu.left);
    return px < g_menu.divider ? static_cast<std::int16_t>(px - g_menu.inset) : px;
}
} // namespace

bool dsi_menu_routing = false;
bool dsi_menu_hidden = false;
bool dsi_menu_cover = false;

void dsi_menu_begin(double x0, double y0, double kx, double ky, double left, double top, int divider,
                    int inset) noexcept {
    g_menu.divider = divider;
    g_menu.inset = inset;
    g_menu.x0 = x0;
    g_menu.y0 = y0;
    g_menu.kx = kx;
    g_menu.ky = ky;
    g_menu.left = left;
    g_menu.top = top;
    dsi_menu_routing = true;
}

void dsi_menu_rect(double x1, double y1, double x2, double y2, unsigned rgb) noexcept {
    if (dsi_menu_hidden || !std::isfinite(x1 + y1 + x2 + y2))
        return;
    if (x1 > x2)
        std::swap(x1, x2);
    if (y1 > y2)
        std::swap(y1, y2);
    const auto &m = g_menu;
    const auto l = menu_pixel((x1 - m.x0) * m.kx + m.left), r = menu_pixel((x2 - m.x0) * m.kx + m.left);
    const auto t = menu_pixel((y1 - m.y0) * m.ky + m.top), b = menu_pixel((y2 - m.y0) * m.ky + m.top);
    add_menu_command({MenuCommand::rectangle, l, t, static_cast<std::int16_t>(std::max(1, r - l)),
                      static_cast<std::int16_t>(std::max(1, b - t)), 0, 0,
                      static_cast<std::int32_t>((rgb & 0xFF) << 16 | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF))});
}

int dsi_menu_room(double x, double y) noexcept {
    if (!std::isfinite(x + y))
        return kWidth;
    const int start = menu_text_x(x);
    // (The last line, how to leave, goes across both columns.)
    const bool column = start < g_menu.divider && (y - g_menu.y0) * g_menu.ky + g_menu.top < 168;
    return (column ? g_menu.divider - 1 : kWidth - 4) - start;
}

void dsi_menu_letter(int font, unsigned character, double x, double y, double dx, double dy, int color,
                     double scale_x, double scale_y) noexcept {
    if (dsi_menu_hidden || character == ' ' || !std::isfinite(x + y + dx + dy))
        return;
    const auto &m = g_menu;
    const auto scale = [](double v) { return static_cast<std::int16_t>(std::clamp(v, 0.0, 8.0) * 256 + 0.5); };
    add_menu_command({MenuCommand::letter,
                      static_cast<std::int16_t>(menu_text_x(x) + menu_pixel(dx)),
                      static_cast<std::int16_t>(menu_pixel((y - m.y0) * m.ky + m.top) + menu_pixel(dy)), scale(scale_x),
                      scale(scale_y), font, character, color});
}

bool dsi_menu_sprite(int sprite, unsigned frame, double x, double y) noexcept {
    auto *s = g_state;
    if (!s || sprite < 0 || !std::isfinite(x + y))
        return false;
    const int face = s->find_face(static_cast<std::uint32_t>(sprite));
    if (face < 0 || s->faces[static_cast<std::size_t>(face)].kind != 1)
        return false;
    const auto &f = s->faces[static_cast<std::size_t>(face)];
    const auto &m = g_menu;
    if (!dsi_menu_hidden)
        add_menu_command({MenuCommand::icon, static_cast<std::int16_t>(menu_text_x(x) - f.ox),
                          static_cast<std::int16_t>(menu_pixel((y - m.y0) * m.ky + m.top) - f.oy), 256, 256, face,
                          frame, 0});
    return true;
}

namespace {
void present_text(State &state) noexcept;
}
bool dsi_subtext_above() noexcept {
    return g_above.on;
}
void dsi_subtext_present() noexcept {
    if (!g_state)
        return;
    present_text(*g_state);
    try {
        draw_above(*g_state);
    } catch (const std::bad_alloc &) {
    }
}
namespace {
void present_text(State &state) noexcept {
    auto *s = &state;
    if (g_battle.on && g_battle.drawn && !g_battle.buf.empty()) {
        g_battle.drawn = false;
        auto &b = g_battle;
        const int top = std::min(b.top, b.shown_top), bottom = std::max(b.bottom, b.shown_bottom);
        if (top < bottom) {
            const auto *src = b.buf.data() + top * kWidth;
            const auto bytes = static_cast<std::uint32_t>((bottom - top) * kWidth);
            DC_FlushRange(src, bytes);
            dmaCopyWords(3, src, reinterpret_cast<std::uint8_t *>(BG_BMP_RAM_SUB(0)) + top * kWidth, bytes);
        }
        b.shown_top = b.top;
        b.shown_bottom = b.bottom;
    }
    present_menu(*s);
    place_text(*s);
    // Portraits only show with a text writer on screen.
    s->had_fallback = s->fallback_seen;
    s->fallback_seen = false;
    s->had_writer = std::any_of(s->writers.begin(), s->writers.end(), [](const Writer &w) { return !w.menu; });
    if (s->writers.empty())
        s->face_draws.clear();
    try {
        reflow(*s);
    } catch (const std::bad_alloc &) {
    }
    if (!s->force_redraw && s->letters == s->shown_letters && s->face_draws == s->shown_faces &&
        s->icons == s->shown_icons)
        return;
    try {
        // Menu text goes below the dialogue.
        std::stable_partition(s->writers.begin(), s->writers.end(), [](const Writer &w) { return !w.menu; });
        lay_out(*s);
        // A new line can make the frame taller without moving the text: redraw it all then.
        const bool typing = !s->force_redraw && s->placements == s->shown_placements && s->box_bottom == s->shown_box_bottom &&
                            s->box_right == s->shown_box_right &&
                            !s->writers.empty() && s->icons == s->shown_icons &&
                            s->letters.size() >= s->shown_letters.size() &&
                            std::equal(s->shown_letters.begin(), s->shown_letters.end(), s->letters.begin());
        if (typing) {
            // Only the new letters, and the portrait when it changed (its mouth moves).
            if (!(s->face_draws == s->shown_faces)) {
                for (const auto &r : s->face_rects)
                    fill(std::max(r.x, kBorder), std::max(r.y, kBorder), r.w, r.h, text_background());
                s->face_rects.clear();
                draw_faces(*s, s->placements[0], s->writers[0]);
            }
            for (std::size_t i = s->shown_letters.size(); i < s->letters.size(); ++i)
                for (std::size_t wi = 0; wi < s->writers.size(); ++wi)
                    if (s->writers[wi].id == s->letters[i].writer)
                        draw_letter(*s, s->letters[i], s->placements[wi]);
        } else {
            redraw(*s);
        }
        s->shown_letters = s->letters;
        s->shown_faces = s->face_draws;
        s->shown_icons = s->icons;
        s->shown_placements = s->placements;
        s->shown_box_bottom = s->box_bottom;
        s->shown_box_right = s->box_right;
        s->force_redraw = false;
    } catch (const std::bad_alloc &) {
    }
}
} // namespace

bool dsi_subtext_active() noexcept {
    return g_state != nullptr;
}

bool dsi_battle_routing = false;

namespace {
// The lower screen's usual layout: text rows 0-127 over the console's last 8 rows.
void text_layout() noexcept {
    REG_BG3CNT_SUB = static_cast<std::uint16_t>(BG_BMP16_256x256 | BG_BMP_BASE(kBitmapBase) | BG_PRIORITY(3));
    REG_WIN0H_SUB = 0 << 8 | 255;
    REG_WIN0V_SUB = static_cast<std::uint16_t>(kRows << 8 | 192);
    REG_WININ_SUB = 1 << 0;
    REG_WINOUT_SUB = 1 << 0 | 1 << 3;
    REG_DISPCNT_SUB = MODE_5_2D | DISPLAY_BG0_ACTIVE | DISPLAY_BG3_ACTIVE | DISPLAY_WIN0_ON;
}
// The battle layout: the battle window fills the screen, the text (rows 0-127) over it.
void battle_layout() noexcept {
    REG_BG2CNT_SUB = static_cast<std::uint16_t>(BG_BMP8_256x256 | BG_BMP_BASE(0) | BG_PRIORITY(1));
    REG_BG2PA_SUB = 1 << 8;
    REG_BG2PB_SUB = 0;
    REG_BG2PC_SUB = 0;
    REG_BG2PD_SUB = 1 << 8;
    REG_BG2X_SUB = 0;
    REG_BG2Y_SUB = 0;
    REG_BG3CNT_SUB = static_cast<std::uint16_t>(BG_BMP16_256x256 | BG_BMP_BASE(kBitmapBase) | BG_PRIORITY(0));
    // Window 0 (rows 0-127) shows the text over the battle; below it only the battle (BG3's
    // rows past 127 would read past the end of VRAM C).
    REG_WIN0H_SUB = 0 << 8 | 255;
    REG_WIN0V_SUB = static_cast<std::uint16_t>(0 << 8 | kRows);
    REG_WININ_SUB = 1 << 2 | 1 << 3;
    REG_WINOUT_SUB = 1 << 2;
    REG_DISPCNT_SUB = MODE_5_2D | DISPLAY_BG2_ACTIVE | DISPLAY_BG3_ACTIVE | DISPLAY_WIN0_ON;
}
// Room units to lower-screen pixels.
double battle_x(double x) noexcept {
    return (x - g_battle.cx) * g_battle.scale + kWidth / 2.0;
}
double battle_y(double y) noexcept {
    return (y - g_battle.cy) * g_battle.scale + g_battle.sy;
}
struct Box {
    double left, top, right, bottom;
};
// dsi_battle_covers and dsi_battle_blit ask for the same box one after the other: the last
// answer is kept (until the window moves) so the soft-float sums run once.
struct BoxMemo {
    double in[5];
    Box out;
    bool valid = false;
} g_box_memo;
Box battle_box_compute(double x, double y, double ww, double wh, double angle) noexcept;
Box battle_box(double x, double y, double ww, double wh, double angle) noexcept {
    const double in[5] = {x, y, ww, wh, angle};
    if (g_box_memo.valid && std::memcmp(in, g_box_memo.in, sizeof in) == 0)
        return g_box_memo.out;
    std::memcpy(g_box_memo.in, in, sizeof in);
    g_box_memo.out = battle_box_compute(x, y, ww, wh, angle);
    g_box_memo.valid = true;
    return g_box_memo.out;
}
Box battle_box_compute(double x, double y, double ww, double wh, double angle) noexcept {
    if (angle == 0)
        return {battle_x(std::min(x, x + ww)), battle_y(std::min(y, y + wh)), battle_x(std::max(x, x + ww)),
                battle_y(std::max(y, y + wh))};
    // cos and sin by angle in degrees: a turn's rotated bullets keep their angles, and the
    // division to radians alone costs 4 us in soft float.
    struct AngleTrig {
        double angle, c, s;
    };
    static AngleTrig cache[256];
    std::uint64_t bits;
    std::memcpy(&bits, &angle, sizeof bits);
    auto &slot = cache[((static_cast<std::uint32_t>(bits) ^ static_cast<std::uint32_t>(bits >> 32)) * 2654435761u) >> 24];
    if (slot.angle != angle) {
        const double rad = angle * 3.141592653589793 / 180.0;
        slot = {angle, std::cos(rad), std::sin(rad)};
    }
    const double c = slot.c, s = slot.s;
    const double xx[] = {x, x + ww * c, x + wh * s, x + ww * c + wh * s};
    const double yy[] = {y, y - ww * s, y + wh * c, y - ww * s + wh * c};
    return {battle_x(*std::min_element(xx, xx + 4)), battle_y(*std::min_element(yy, yy + 4)),
            battle_x(*std::max_element(xx, xx + 4)), battle_y(*std::max_element(yy, yy + 4))};
}
} // namespace

bool dsi_battle_skip = false;
int dsi_frame_late = 0;

void dsi_battle_set(bool on, double left, double top, double right, double bottom) noexcept {
    const bool skipped = dsi_battle_skip, was_on = g_battle.on;
    dsi_battle_skip = false;
    auto *s = g_state;
    if (!s || s->dialogue_on_top)
        on = false;
    if (on && !g_battle.on) {
        try {
            g_battle.buf.assign(static_cast<std::size_t>(kWidth) * 192, 0);
        } catch (const std::bad_alloc &) {
            return;
        }
        close_menu(*s);
        for (int i = 0; i < 256; ++i) {
            g_battle.saved_palette[static_cast<std::size_t>(i)] = BG_PALETTE_SUB[i];
            const int r = (i >> 5) & 7, g = (i >> 2) & 7, b = i & 3;
            BG_PALETTE_SUB[i] = static_cast<std::uint16_t>(RGB15(r * 31 / 7, g * 31 / 7, b * 31 / 3));
        }
        g_battle.on = true;
        g_battle.top = 192;
        g_battle.bottom = 0;
        g_battle.shown_top = 0;
        g_battle.shown_bottom = 192;
        battle_layout();
        s->force_redraw = true;
    } else if (!on && g_battle.on) {
        g_battle.on = false;
        std::vector<std::uint8_t>().swap(g_battle.buf);
        for (int i = 0; i < 256; ++i)
            BG_PALETTE_SUB[i] = g_battle.saved_palette[static_cast<std::size_t>(i)];
        text_layout();
        s->force_redraw = true;
    }
    if (!g_battle.on)
        return;
    if (!std::isfinite(left + top + right + bottom))
        left = right = 320, top = bottom = 320;
    g_box_memo.valid = false;
    g_battle.cx = std::round((left + right) / 2);
    g_battle.cy = std::round((top + bottom) / 2);
    // Below the text box (enemy speech) when one is up, as long as the box still fits.
    // The box and a margin fit the screen's width (Papyrus's wide box), at most kBattleScale.
    g_battle.scale = std::min({kBattleScale, (kWidth - 8) / std::max(1.0, right - left + 10),
                               (192 - 8) / std::max(1.0, bottom - top + 10)});
    const double half = (bottom - top) / 2 * g_battle.scale;
    // The box near the bottom of the screen, so the enemy above it fits too; no higher than the
    // top of the room.
    g_battle.sy = std::max(96.0, std::round(std::min(192 - 6 - half, g_battle.cy * g_battle.scale)));
    if (s->shown_box_bottom > 0 && !g_above.on)
        g_battle.sy = std::round(std::max(g_battle.sy, std::min(s->shown_box_bottom + 4 + half, 192 - 2 - half)));
    g_battle.cx16 = static_cast<std::int32_t>(std::clamp(g_battle.cx, -4000.0, 4000.0) * 65536);
    g_battle.cy16 = static_cast<std::int32_t>(std::clamp(g_battle.cy, -4000.0, 4000.0) * 65536);
    g_battle.sy16 = static_cast<std::int32_t>(g_battle.sy * 65536);
    g_battle.scale30 = static_cast<std::int32_t>(g_battle.scale * 1073741824.0);
    g_battle.inverse24 = static_cast<std::int32_t>(std::min(16777216.0 / g_battle.scale, 2147483647.0));
    // More than 3 ms behind: this step's picture is left out. The text's redraws need the window whole.
    if (was_on && !skipped && !s->force_redraw && dsi_frame_late > 98) {
        dsi_battle_skip = true;
        return;
    }
    g_above.body = false;
    g_battle.box_top = static_cast<int>((top - g_battle.cy) * g_battle.scale + g_battle.sy);
    // The rows drawn last step (the buffer is all black but for them).
    if (g_battle.top < g_battle.bottom)
        std::memset(g_battle.buf.data() + g_battle.top * kWidth, 0,
                    static_cast<std::size_t>((g_battle.bottom - g_battle.top) * kWidth));
    g_battle.top = 192;
    g_battle.bottom = 0;
    g_battle.drawn = true;
}

bool dsi_battle_on() noexcept {
    return g_battle.on;
}

bool dsi_battle_covers(double x, double y, double world_w, double world_h, double angle) noexcept {
    if (!g_battle.on || dsi_battle_skip || !std::isfinite(x + y + world_w + world_h + angle))
        return false;
    const auto b = battle_box(x, y, world_w, world_h, angle);
    return b.right > 0 && b.bottom > 0 && b.left < kWidth && b.top < 192;
}

// Narrows [k0, k1) to the k where 0 <= a + k * d < limit; false when nothing is left.
// 16.16 texel coordinates of an on-screen sprite stay far below 2^30, so 32-bit division does.
static inline bool battle_span(std::int32_t a32, std::int32_t d32, std::uint32_t limit, int &k0, int &k1) noexcept {
    constexpr std::int32_t kBig = 1 << 30;
    if (a32 > kBig || a32 < -kBig || d32 > kBig || d32 < -kBig || limit > static_cast<std::uint32_t>(kBig)) {
        // Too large for the 32-bit steps below: test each pixel's coordinate as the loop would.
        const std::int64_t a = a32, d = d32;
        while (k0 < k1 && static_cast<std::uint32_t>(a + d * k0) >= limit)
            ++k0;
        while (k1 > k0 && static_cast<std::uint32_t>(a + d * (k1 - 1)) >= limit)
            --k1;
        return k0 < k1;
    }
    const std::int32_t a = a32, d = d32;
    const auto lim = static_cast<std::int32_t>(limit);
    if (d == 0)
        return a >= 0 && a < lim && k0 < k1;
    int lo, hi; // valid k: lo <= k < hi
    if (d > 0) {
        if (a >= lim)
            return false;
        lo = a >= 0 ? 0 : (-a + d - 1) / d;
        hi = (lim - 1 - a) / d + 1;
    } else {
        if (a < 0)
            return false;
        const std::int32_t e = -d;
        lo = a <= lim - 1 ? 0 : (a - (lim - 1) + e - 1) / e;
        hi = a / e + 1;
    }
    k0 = std::max(k0, lo);
    k1 = std::min(k1, hi);
    return k0 < k1;
}

namespace {
__attribute__((target("arm"))) void battle_stretch(const unsigned short *texels, int stride, int left, int top, int right,
                                                   int bottom, std::int32_t row_u, std::int32_t row_v, std::int32_t du_dx,
                                                   std::int32_t dv_dy, std::uint32_t limit_u, std::uint32_t limit_v, unsigned tint,
                                                   bool dither) noexcept {
    int k0 = 0, k1 = right - left;
    if (!battle_span(row_u, du_dx, limit_u, k0, k1))
        return;
    // Where each texel's pixels end.
    struct Run {
        std::uint16_t column, end;
    };
    Run runs[kWidth];
    int count = 0;
    std::int32_t u = row_u + k0 * du_dx;
    for (int dx = left + k0; dx < left + k1; ++dx, u += du_dx) {
        const auto column = static_cast<std::uint16_t>(u >> 16);
        if (count == 0 || runs[count - 1].column != column)
            runs[count++].column = column;
        runs[count - 1].end = static_cast<std::uint16_t>(dx + 1);
    }
    const unsigned tr = (tint & 0xFF) + 1, tg = ((tint >> 8) & 0xFF) + 1, tb = ((tint >> 16) & 0xFF) + 1;
    std::int32_t v = row_v;
    for (int dy = top; dy < bottom; ++dy, v += dv_dy) {
        if (static_cast<std::uint32_t>(v) >= limit_v)
            continue;
        const unsigned short *const row = texels + (v >> 16) * stride;
        std::uint8_t *const out = g_battle.buf.data() + dy * kWidth;
        // The pixels kept of each four when half of them are drawn: those of an even column on an even row.
        const std::uint32_t keep = dither ? (dy & 1 ? 0x00FF00FFu : 0xFF00FF00u) : 0;
        int dx = left + k0;
        for (int k = 0; k < count; ++k) {
            const unsigned t = row[runs[k].column];
            const int end = runs[k].end;
            if (!(t & 0x8000)) {
                dx = end;
                continue;
            }
            const unsigned r = (t & 31) * tr >> 8, g = ((t >> 5) & 31) * tg >> 8, b = ((t >> 10) & 31) * tb >> 8;
            const std::uint32_t color = (((r >> 2) << 5) | ((g >> 2) << 2) | (b >> 3)) * 0x01010101u;
            const auto pixel = [&] {
                if (!dither || !((dx ^ dy) & 1))
                    out[dx] = static_cast<std::uint8_t>(color);
                ++dx;
            };
            while (dx < end && (reinterpret_cast<std::uintptr_t>(out + dx) & 3))
                pixel();
            for (; dx + 4 <= end; dx += 4) {
                auto *const word = reinterpret_cast<std::uint32_t *>(out + dx);
                *word = keep ? (*word & keep) | (color & ~keep) : color;
            }
            while (dx < end)
                pixel();
        }
    }
}
DsiBattlePacked *g_packed = nullptr; // of the picture being drawn
bool battle_pack(const unsigned short *texels, int stride, int w, int h, std::int32_t du, std::int32_t dv, unsigned tint,
                 DsiBattlePacked &packed) noexcept {
    if (packed.du != du || packed.dv != dv || packed.tint != tint) {
        packed.du = du;
        packed.dv = dv;
        packed.tint = tint;
        packed.uses = 0;
        packed.data.clear();
    }
    if (!packed.data.empty())
        return true;
    if (packed.uses == 255 || ++packed.uses < 3)
        return false;
    packed.uses = 255;
    const int wide = static_cast<int>(((static_cast<std::int64_t>(w) << 16) + du - 1) / du),
              rows = static_cast<int>(((static_cast<std::int64_t>(h) << 16) + dv - 1) / dv);
    if (wide > 1024 || rows > 1024 || wide * rows > 32768)
        return false;
    const unsigned tr = (tint & 0xFF) + 1, tg = ((tint >> 8) & 0xFF) + 1, tb = ((tint >> 16) & 0xFF) + 1;
    // Each pixel takes the texel at the middle of what it covers.
    const auto column = [&](int x) { return std::min(static_cast<int>((static_cast<std::int64_t>(x) * du + du / 2) >> 16), w - 1); };
    try {
        std::vector<unsigned short> data;
        for (int pass = 0; pass < 2; ++pass) {
            std::size_t at = static_cast<std::size_t>(rows);
            for (int y = 0; y < rows; ++y) {
                const unsigned short *const row =
                    texels + std::min(static_cast<int>((static_cast<std::int64_t>(y) * dv + dv / 2) >> 16), h - 1) * stride;
                const std::size_t count_at = at++;
                unsigned runs = 0;
                for (int x = 0; x < wide;) {
                    if (!(row[column(x)] & 0x8000)) {
                        ++x;
                        continue;
                    }
                    int end = x + 1;
                    while (end < wide && row[column(end)] & 0x8000)
                        ++end;
                    ++runs;
                    if (pass) {
                        data[at] = static_cast<unsigned short>(x);
                        data[at + 1] = static_cast<unsigned short>(end - x);
                        auto *to = reinterpret_cast<std::uint8_t *>(data.data() + at + 2);
                        for (int k = x; k < end; ++k) {
                            const unsigned c = row[column(k)];
                            const unsigned r = (c & 31) * tr >> 8, g = ((c >> 5) & 31) * tg >> 8, bl = ((c >> 10) & 31) * tb >> 8;
                            *to++ = static_cast<std::uint8_t>(((r >> 2) << 5) | ((g >> 2) << 2) | (bl >> 3));
                        }
                    }
                    at += 2 + static_cast<std::size_t>(end - x + 1) / 2;
                    x = end;
                }
                if (pass) {
                    data[static_cast<std::size_t>(y)] = static_cast<unsigned short>(count_at);
                    data[count_at] = static_cast<unsigned short>(runs);
                }
            }
            if (at > 65535)
                return false;
            if (!pass)
                data.resize(at);
        }
        packed.data = std::move(data);
    } catch (const std::bad_alloc &) {
        return false;
    }
    packed.rows = rows;
    packed.uses = 3;
    return true;
}
// battle_copy from the packed picture: column is the texel column of the first pixel.
[[gnu::noinline]] __attribute__((target("arm"))) void battle_copy_packed(const unsigned short *packed, int column, int next, int left,
                                                                         int top, int width, int bottom, int row, int rows) noexcept {
    // The columns shown, whichever way.
    const int low = next > 0 ? column : column - width + 1, high = low + width;
    std::uint8_t *out = g_battle.buf.data() + top * kWidth + (next > 0 ? left - column : left + column);
    bottom = std::min(bottom, top + rows - row);
    for (int dy = top; dy < bottom; ++dy, ++row, out += kWidth) {
        const unsigned short *run = packed + packed[row];
        for (unsigned left_runs = *run++; left_runs; --left_runs) {
            const int start = run[0], length = run[1];
            const auto *from = reinterpret_cast<const std::uint8_t *>(run + 2);
            run += 2 + ((length + 1) >> 1);
            const int a = std::max(start, low), b = std::min(start + length, high);
            if (a >= b)
                continue;
            from += a - start;
            const auto *const stop = from + (b - a);
            if (next > 0) {
                std::uint8_t *to = out + a;
                if (b - a >= 24) {
                    std::memcpy(to, from, static_cast<std::size_t>(b - a));
                    continue;
                }
                do
                    *to++ = *from++;
                while (from != stop);
            } else {
                std::uint8_t *to = out - a;
                do
                    *to-- = *from++;
                while (from != stop);
            }
        }
    }
}
// A sprite at a texel a pixel, not turned, tinted or faded. Apart from battle_raster, whose many
// loops leave few registers for each.
[[gnu::noinline]] __attribute__((target("arm"))) void battle_copy(const unsigned short *texels, int stride, int next, int left,
                                                                  int top, int width, int bottom, std::int32_t v, std::int32_t dv,
                                                                  std::uint32_t limit_v) noexcept {
    for (int dy = top; dy < bottom; ++dy, v += dv) {
        if (static_cast<std::uint32_t>(v) >= limit_v)
            continue;
        const unsigned short *from = texels + (v >> 16) * stride;
        std::uint8_t *to = g_battle.buf.data() + dy * kWidth + left;
        for (std::uint8_t *const stop = to + width; to < stop; ++to, from += next) {
            const unsigned t = *from;
            if (t & 0x8000)
                *to = static_cast<std::uint8_t>(((t & 0x1C) << 3) | ((t >> 5) & 0x1C) | ((t >> 13) & 3));
        }
    }
}
// While set, stretched pictures are noted down, the front one first, and drawn together when it
// ends (see dsi_battle_behind): a line at a time over all of them, each pixel worked out once, in
// a line on the stack (DTCM). One after the other, each went over every row of a buffer in main
// RAM, and Asriel's rainbow has some 25 of them.
struct BehindStrip {
    const unsigned short *texels;
    int stride;
    std::int16_t top, bottom, runs, run_count; // rows; its place in g_behind_runs
    std::int32_t v, dv;                        // the texel row of the first, 16.16, and the step
};
struct BehindRun { // the pixels up to end show this texel column
    std::uint16_t column, end;
};
constexpr int kBehindStrips = 80, kBehindRuns = 1536;
BehindStrip g_behind_strips[kBehindStrips];
BehindRun g_behind_runs[kBehindRuns];
int g_behind_count = 0, g_behind_run_count = 0;
unsigned g_behind_tint = 0;
bool g_behind_dither = false;
bool g_behind = false;
int g_behind_mirror = 0; // not 0: the pixel x shows also at this less x, and only the left half was drawn
__attribute__((target("arm"))) void battle_behind_flush() noexcept {
    const int count = std::exchange(g_behind_count, 0);
    g_behind_run_count = 0;
    if (count == 0)
        return;
    const unsigned tr = (g_behind_tint & 0xFF) + 1, tg = ((g_behind_tint >> 8) & 0xFF) + 1, tb = ((g_behind_tint >> 16) & 0xFF) + 1;
    std::uint8_t lut_r[32], lut_g[32], lut_b[32];
    for (unsigned k = 0; k < 32; ++k) {
        lut_r[k] = static_cast<std::uint8_t>(((k * tr >> 8) >> 2) << 5);
        lut_g[k] = static_cast<std::uint8_t>(((k * tg >> 8) >> 2) << 2);
        lut_b[k] = static_cast<std::uint8_t>((k * tb >> 8) >> 3);
    }
    std::uint32_t masks[16]; // each of four bits as a byte
    for (std::uint32_t k = 0; k < 16; ++k)
        masks[k] = ((k | k << 7 | k << 14 | k << 21) & 0x01010101u) * 255;
    int top = 192, bottom = 0;
    for (int k = 0; k < count; ++k) {
        top = std::min<int>(top, g_behind_strips[k].top);
        bottom = std::max<int>(bottom, g_behind_strips[k].bottom);
    }
    alignas(4) std::uint8_t colors[kWidth];
    std::uint32_t taken[kWidth / 32];
    // Up to the middle when the other half mirrors it.
    const int mirror = g_behind_mirror, middle = mirror ? (mirror + 1) / 2 : kWidth, words = (middle + 31) >> 5;
    const std::uint32_t past = middle & 31 ? ~0u << (middle & 31) : 0;
    // Two rows at a time: a texel is about two rows high or more.
    for (int dy = top; dy < bottom; dy += 2) {
        for (auto &word : taken)
            word = 0;
        taken[words - 1] = past;
        int open_words = words;
        for (int k = 0; k < count && open_words; ++k) {
            const auto &s = g_behind_strips[k];
            if (dy < s.top || dy >= s.bottom)
                continue;
            const unsigned short *const row = s.texels + ((s.v + (dy - s.top) * s.dv) >> 16) * s.stride;
            const BehindRun *run = g_behind_runs + s.runs;
            int dx = run->end; // the first only says where they start
            for (const BehindRun *const stop = run++ + s.run_count; run < stop; ++run) {
                const int end = std::min<int>(run->end, middle);
                if (dx >= end)
                    break;
                std::uint32_t open = 0;
                if (dx >> 5 == (end - 1) >> 5) { // nearly always inside a word
                    open = (~0u >> (32 - (end - dx))) << (dx & 31) & ~taken[dx >> 5];
                    if (!open) {
                        dx = end;
                        continue;
                    }
                }
                const unsigned t = row[run->column];
                if (!(t & 0x8000)) {
                    dx = end;
                    continue;
                }
                const auto color = static_cast<std::uint8_t>(lut_r[t & 31] | lut_g[(t >> 5) & 31] | lut_b[(t >> 10) & 31]);
                if (open) {
                    if ((taken[dx >> 5] |= open) == ~0u)
                        --open_words;
                    for (std::uint32_t bits = open >> (dx & 31); bits; bits >>= 1, ++dx)
                        if (bits & 1)
                            colors[dx] = color;
                } else {
                    for (; dx < end; ++dx)
                        if (!(taken[dx >> 5] >> (dx & 31) & 1)) {
                            if ((taken[dx >> 5] |= 1u << (dx & 31)) == ~0u)
                                --open_words;
                            colors[dx] = color;
                        }
                }
                dx = end;
            }
        }
        if (mirror) {
            taken[words - 1] &= ~past;
            if (open_words == 0) {
                for (int x = middle; x < kWidth; ++x)
                    colors[x] = colors[mirror - x];
                taken[words - 1] |= past;
                for (int w = words; w < kWidth / 32; ++w)
                    taken[w] = ~0u;
            } else {
                const std::uint8_t *from = colors + mirror - middle;
                for (auto *to = colors + middle; to < colors + kWidth; ++to)
                    *to = *from--;
                for (int w = middle >> 5; w < kWidth / 32; ++w) {
                    // Its bits are those from mirror - 32w - 31 up, the other way round.
                    const int low = mirror - w * 32 - 31, at = low >> 5, shift = low & 31;
                    std::uint32_t bits = at < 0 ? 0 : taken[at] >> shift;
                    if (shift)
                        bits |= taken[at + 1] << (32 - shift);
                    bits = (bits >> 16) | (bits << 16);
                    bits = ((bits >> 8) & 0x00FF00FF) | ((bits & 0x00FF00FF) << 8);
                    bits = ((bits >> 4) & 0x0F0F0F0F) | ((bits & 0x0F0F0F0F) << 4);
                    bits = ((bits >> 2) & 0x33333333) | ((bits & 0x33333333) << 2);
                    bits = ((bits >> 1) & 0x55555555) | ((bits & 0x55555555) << 1);
                    taken[w] |= bits & (~0u << (std::max(middle - w * 32, 0) & 31));
                }
            }
        }
        for (int y = dy; y < std::min(dy + 2, bottom); ++y) {
            // Half of the pixels when it is faint: those of an odd column on an odd row.
            const std::uint32_t lattice = !g_behind_dither ? ~0u : y & 1 ? 0xFF00FF00u : 0x00FF00FFu;
            auto *to = reinterpret_cast<std::uint32_t *>(g_battle.buf.data() + y * kWidth);
            const auto *from = reinterpret_cast<const std::uint32_t *>(colors);
            for (const auto word : taken) {
                if (word == ~0u) {
                    for (int n = 0; n < 8; ++n)
                        to[n] = (to[n] & ~lattice) | (from[n] & lattice);
                } else if (word) {
                    for (int n = 0; n < 8; ++n) {
                        const std::uint32_t four = masks[word >> n * 4 & 15] & lattice;
                        to[n] = (to[n] & ~four) | (from[n] & four);
                    }
                }
                to += 8;
                from += 8;
            }
        }
    }
}
__attribute__((target("arm"))) void battle_raster_behind(const unsigned short *texels, int stride, int left, int top, int right,
                                                         int bottom, std::int32_t row_u, std::int32_t row_v, std::int32_t du_dx,
                                                         std::int32_t dv_dy, std::uint32_t limit_u, std::uint32_t limit_v,
                                                         unsigned tint, bool dither) noexcept {
    int k0 = 0, k1 = right - left, r0 = 0, r1 = bottom - top;
    if (!battle_span(row_u, du_dx, limit_u, k0, k1) || !battle_span(row_v, dv_dy, limit_v, r0, r1))
        return;
    if (g_behind_count == kBehindStrips || g_behind_run_count + (k1 - k0) + 1 > kBehindRuns ||
        (g_behind_count && (tint != g_behind_tint || dither != g_behind_dither)))
        battle_behind_flush(); // what comes after would be over it: not so with one picture's strips
    g_behind_tint = tint;
    g_behind_dither = dither;
    auto &s = g_behind_strips[g_behind_count++];
    s = {texels, stride, static_cast<std::int16_t>(top + r0), static_cast<std::int16_t>(top + r1),
         static_cast<std::int16_t>(g_behind_run_count), 0, row_v + r0 * dv_dy, dv_dy};
    BehindRun *run = g_behind_runs + g_behind_run_count;
    run->end = static_cast<std::uint16_t>(left + k0);
    std::int32_t u = row_u + k0 * du_dx;
    int column = u >> 16;
    for (int dx = left + k0, last = left + k1; dx < last; ++dx, u += du_dx)
        if (u >> 16 != column) {
            *++run = {static_cast<std::uint16_t>(column), static_cast<std::uint16_t>(dx)};
            column = u >> 16;
        }
    *++run = {static_cast<std::uint16_t>(column), static_cast<std::uint16_t>(left + k1)};
    s.run_count = static_cast<std::int16_t>(run + 1 - (g_behind_runs + g_behind_run_count));
    g_behind_run_count += s.run_count;
}
// Draws the pixels [left, right) by [top, bottom) of the battle window from a texture: the texel
// (16.16) of the first pixel's centre and its steps along a row and a column.
// ARM code: the per-pixel loops run several times faster than in Thumb.
__attribute__((target("arm"))) void battle_raster(const unsigned short *texels, int stride, int w, int h, int left, int top,
                                                  int right, int bottom, std::int32_t row_u, std::int32_t row_v,
                                                  std::int32_t du_dx, std::int32_t du_dy, std::int32_t dv_dx,
                                                  std::int32_t dv_dy, unsigned tint, bool dither) noexcept {
    g_battle.top = std::min(g_battle.top, top);
    g_battle.bottom = std::max(g_battle.bottom, bottom);
    // GameMaker's colour is 0xBBGGRR; a white tint changes nothing.
    const bool tinted = (tint & 0xFFFFFF) != 0xFFFFFF;
    const bool turned = du_dy != 0 || dv_dx != 0;
    const auto limit_u = static_cast<std::uint32_t>(w) << 16, limit_v = static_cast<std::uint32_t>(h) << 16;
    const auto to_index = [](unsigned t) {
        return static_cast<std::uint8_t>(((t & 0x1C) << 3) | ((t >> 5) & 0x1C) | ((t >> 13) & 3));
    };
    if (g_behind && !turned && du_dx != 0) {
        battle_raster_behind(texels, stride, left, top, right, bottom, row_u, row_v, du_dx, dv_dy, limit_u, limit_v, tint, dither);
        return;
    }
    if (!turned && du_dx > 0 && du_dx < 0x5000) {
        // Few texels stretched wide (veils over the whole screen, the box's sides): the pixels of
        // a texel are filled together, four at a time.
        battle_stretch(texels, stride, left, top, right, bottom, row_u, row_v, du_dx, dv_dy, limit_u, limit_v, tint, dither);
        return;
    }
    if (g_packed && !turned && !dither && du_dx != 0 && dv_dy > 0) {
        const std::int32_t du = std::abs(du_dx);
        if (battle_pack(texels, stride, w, h, du, dv_dy, tint & 0xFFFFFF, *g_packed)) {
            int k0 = 0, k1 = right - left, r0 = 0, r1 = bottom - top;
            if (!battle_span(row_u, du_dx, limit_u, k0, k1) || !battle_span(row_v, dv_dy, limit_v, r0, r1))
                return;
            // Nearly always 0, the picture's edge: no division.
            const auto over = [](std::int32_t at, std::int32_t step) {
                return at < step ? 0 : static_cast<int>(static_cast<std::uint32_t>(at) / static_cast<std::uint32_t>(step));
            };
            battle_copy_packed(g_packed->data.data(), over(row_u + k0 * du_dx, du), du_dx > 0 ? 1 : -1, left + k0, top + r0, k1 - k0,
                               top + r1, over(row_v + r0 * dv_dy, dv_dy), g_packed->rows);
            return;
        }
    }
    if (!turned && !tinted && !dither) {
        // Most bullets: no turn, tint or fade. One texel row per pixel row.
        // The pixel columns whose texel column is inside the texture, found once.
        std::int32_t v = row_v;
        int first = left, last = right;
        if (du_dx != 0) {
            int k0 = 0, k1 = right - left;
            if (!battle_span(row_u, du_dx, limit_u, k0, k1))
                return;
            first = left + k0;
            last = left + k1;
        } else if (static_cast<std::uint32_t>(row_u) >= limit_u) {
            return;
        }
        const std::int32_t u_first = row_u + (first - left) * du_dx;
        // Usually a texel a pixel (kBattleScale), forwards or mirrored: just the next one.
        const int next = du_dx > 0 ? 1 : -1, across = last - first - 1;
        if (std::abs(du_dx * next - 65536) < 128 && ((u_first + across * du_dx) >> 16) == (u_first >> 16) + across * next) {
            battle_copy(texels + (u_first >> 16), stride, next, first, top, last - first, bottom, v, dv_dy, limit_v);
            return;
        }
        for (int dy = top; dy < bottom; ++dy, v += dv_dy) {
            if (static_cast<std::uint32_t>(v) >= limit_v)
                continue;
            const unsigned short *row = texels + (v >> 16) * stride;
            std::uint8_t *o = g_battle.buf.data() + dy * kWidth + first;
            std::uint8_t *const end = o + (last - first);
            for (std::int32_t u = u_first; o < end; ++o, u += du_dx) {
                const unsigned t = row[u >> 16];
                if (t & 0x8000)
                    *o = to_index(t);
            }
        }
        return;
    }
    const unsigned tr = (tint & 0xFF) + 1, tg = ((tint >> 8) & 0xFF) + 1, tb = ((tint >> 16) & 0xFF) + 1;
    // One loop per case, so nothing in it is a soft-float compare (GCC re-evaluated alpha < 0.75
    // for every pixel when dither was a plain bool).
    const auto run = [&]<bool Dither, bool Tinted>() {
        std::uint8_t *const buf = g_battle.buf.data();
        std::int32_t ru = row_u, rv = row_v;
        const int span = right - left;
        for (int dy = top; dy < bottom; ++dy, ru += du_dy, rv += dv_dy) {
            // The run of this row's pixels whose texel is inside the texture (u and v are linear
            // in the column), so the loop below needs no bounds test.
            int k0 = 0, k1 = span;
            if (!battle_span(ru, du_dx, limit_u, k0, k1) || !battle_span(rv, dv_dx, limit_v, k0, k1))
                continue;
            std::int32_t u = ru + k0 * du_dx, v = rv + k0 * dv_dx;
            std::uint8_t *out = buf + dy * kWidth;
            // Faded: every other pixel, the ones whose column is odd or even as the row is.
            int dx = left + k0;
            if (Dither && ((dx ^ dy) & 1)) {
                ++dx;
                u += du_dx;
                v += dv_dx;
            }
            constexpr int kStep = Dither ? 2 : 1;
            const std::int32_t u_step = du_dx * kStep, v_step = dv_dx * kStep;
            for (; dx < left + k1; dx += kStep, u += u_step, v += v_step) {
                const unsigned t = texels[(v >> 16) * stride + (u >> 16)];
                if (!(t & 0x8000))
                    continue;
                unsigned r = t & 31, g = (t >> 5) & 31, bl = (t >> 10) & 31;
                if (!Tinted) {
                    out[dx] = to_index(t);
                    continue;
                }
                if (Tinted) {
                    r = r * tr >> 8;
                    g = g * tg >> 8;
                    bl = bl * tb >> 8;
                }
                out[dx] = static_cast<std::uint8_t>(((r >> 2) << 5) | ((g >> 2) << 2) | (bl >> 3));
            }
        }
    };
    if (!turned && du_dx != 0) {
        // Not turned (Asriel's rainbow strips, faded or tinted bullets): the texel column of each
        // pixel column is the same on every row, so the columns inside the texture are found
        // once, and the colour goes through three small tables instead of a tint per pixel.
        static std::uint8_t lut_r[32], lut_g[32], lut_b[32];
        static unsigned lut_tint = 0xFFFFFFFF; // the tint they were worked out for (24 bits: none yet)
        const unsigned wanted = tint & 0xFFFFFF;
        if (lut_tint != wanted)
        for (unsigned k = 0; k < 32; ++k) {
            const unsigned r = tinted ? k * tr >> 8 : k, g = tinted ? k * tg >> 8 : k, bl = tinted ? k * tb >> 8 : k;
            lut_r[k] = static_cast<std::uint8_t>((r >> 2) << 5);
            lut_g[k] = static_cast<std::uint8_t>((g >> 2) << 2);
            lut_b[k] = static_cast<std::uint8_t>(bl >> 3);
        }
        lut_tint = wanted;
        // Pixel columns whose u is in [0, limit_u); u falls along the row when mirrored.
        int k0 = 0, k1 = right - left;
        if (!battle_span(row_u, du_dx, limit_u, k0, k1))
            return;
        const int first = left + k0, last = left + k1;
        std::uint8_t *const buf = g_battle.buf.data();
        std::int32_t v = row_v;
        const std::int32_t u_first = row_u + (first - left) * du_dx;
        for (int dy = top; dy < bottom; ++dy, v += dv_dy) {
            if (static_cast<std::uint32_t>(v) >= limit_v)
                continue;
            const unsigned short *row = texels + (v >> 16) * stride;
            std::uint8_t *out = buf + dy * kWidth;
            int dx = first;
            std::int32_t u = u_first;
            int step = 1;
            std::int32_t ustep = du_dx;
            if (dither) {
                if ((dx ^ dy) & 1) {
                    ++dx;
                    u += du_dx;
                }
                step = 2;
                ustep = du_dx * 2;
            }
            for (; dx < last; dx += step, u += ustep) {
                const unsigned t = row[u >> 16];
                if (t & 0x8000)
                    out[dx] = static_cast<std::uint8_t>(lut_r[t & 31] | lut_g[(t >> 5) & 31] | lut_b[(t >> 10) & 31]);
            }
        }
        return;
    }
    if (dither)
        tinted ? run.template operator()<true, true>() : run.template operator()<true, false>();
    else
        tinted ? run.template operator()<false, true>() : run.template operator()<false, false>();
}
// Degrees to the cosine and sine, 2.30: a turn's rotated bullets keep their angles.
struct BattleTurn {
    double angle = 0;
    std::int32_t c = 1 << 30, s = 0;
};
const BattleTurn &battle_turn(double angle) noexcept {
    static BattleTurn cache[256];
    const auto bits = std::bit_cast<std::uint64_t>(angle);
    auto &slot = cache[((static_cast<std::uint32_t>(bits) ^ static_cast<std::uint32_t>(bits >> 32)) * 2654435761u) >> 24];
    if (slot.angle != angle) {
        const double rad = angle * 3.141592653589793 / 180.0;
        slot = {angle, static_cast<std::int32_t>(std::lround(std::cos(rad) * 1073741824.0)),
                static_cast<std::int32_t>(std::lround(std::sin(rad) * 1073741824.0))};
    }
    return slot;
}
// A double under 16384 as 16.16, without the soft-float library; bad is set for a larger one.
__attribute__((target("arm"), always_inline)) inline std::int32_t battle_fix(double value, bool &bad) noexcept {
    const auto bits = std::bit_cast<std::uint64_t>(value);
    const auto high = static_cast<std::uint32_t>(bits >> 32);
    const int e = static_cast<int>((high >> 20) & 0x7FF) - 1023;
    if (e >= 14) {
        bad = true;
        return 0;
    }
    if (e < -16)
        return 0;
    const std::uint32_t mantissa = ((high & 0xFFFFF) | 0x100000) << 11 | static_cast<std::uint32_t>(bits) >> 21;
    const auto size = static_cast<std::int32_t>(mantissa >> (15 - e));
    return high >> 31 ? -size : size;
}
struct BattlePlace {
    std::int32_t x = 0, y = 0, w = 0, h = 0; // the picture's corner and size, room units 16.16
    int left = 0, top = 0, right = 0, bottom = 0;
    const BattleTurn *turn = nullptr; // null: not turned
} g_place;
} // namespace

bool dsi_battle_reaches(int left, int top, int right, int bottom) noexcept {
    // The window's box in room units: 128 pixels each way, and from its top to 192.
    const auto units = [](std::int32_t pixels16) {
        return static_cast<std::int32_t>(static_cast<std::int64_t>(pixels16) * g_battle.inverse24 >> 24);
    };
    const std::int32_t half = units((kWidth / 2) << 16);
    return right >= (g_battle.cx16 - half) >> 8 && left <= (g_battle.cx16 + half) >> 8 &&
           bottom >= (g_battle.cy16 - units(g_battle.sy16)) >> 8 && top <= (g_battle.cy16 + units((192 << 16) - g_battle.sy16)) >> 8;
}
// Where a picture of tw by th texels goes, its corner ox, oy texels from the point x, y it turns
// about. 0: outside the window; 1: inside, dsi_battle_put draws it; -1: numbers too large for
// this, dsi_battle_covers and dsi_battle_blit do it. (Those two took 0.16 ms a bullet in software
// floats, most of a turn's frame when there are many.)
__attribute__((target("arm"))) int dsi_battle_place(int tw, int th, int ox, int oy, double x, double y, double sx, double sy,
                                                    double angle) noexcept {
    if (!g_battle.on || dsi_battle_skip)
        return 0;
    bool bad = false;
    const std::int32_t px = battle_fix(x, bad), py = battle_fix(y, bad), fx = battle_fix(sx, bad), fy = battle_fix(sy, bad);
    const std::int64_t ww = static_cast<std::int64_t>(fx) * tw, hh = static_cast<std::int64_t>(fy) * th,
                       oxx = static_cast<std::int64_t>(fx) * ox, oyy = static_cast<std::int64_t>(fy) * oy;
    constexpr std::int64_t kLimit = std::int64_t{1} << 29;
    const auto small = [](std::int64_t v) { return v < kLimit && v > -kLimit; };
    if (bad || !small(ww) || !small(hh) || !small(oxx) || !small(oyy) || !small(px) || !small(py))
        return -1;
    auto &p = g_place;
    p.w = static_cast<std::int32_t>(ww);
    p.h = static_cast<std::int32_t>(hh);
    if (p.w == 0 || p.h == 0)
        return 0;
    std::int32_t x0, y0, x1, y1;
    if (angle == 0) {
        p.turn = nullptr;
        p.x = px + static_cast<std::int32_t>(oxx);
        p.y = py + static_cast<std::int32_t>(oyy);
        x0 = std::min(p.x, p.x + p.w);
        x1 = std::max(p.x, p.x + p.w);
        y0 = std::min(p.y, p.y + p.h);
        y1 = std::max(p.y, p.y + p.h);
    } else {
        const auto &t = battle_turn(angle);
        p.turn = &t;
        const auto by = [](std::int64_t v, std::int32_t k) { return static_cast<std::int32_t>(v * k >> 30); };
        p.x = px + by(oxx, t.c) + by(oyy, t.s);
        p.y = py - by(oxx, t.s) + by(oyy, t.c);
        const std::int32_t wc = by(ww, t.c), ws = by(ww, t.s), hc = by(hh, t.c), hs = by(hh, t.s);
        x0 = p.x + std::min(wc, std::int32_t{0}) + std::min(hs, std::int32_t{0});
        x1 = p.x + std::max(wc, std::int32_t{0}) + std::max(hs, std::int32_t{0});
        y0 = p.y + std::min<std::int32_t>(-ws, std::int32_t{0}) + std::min(hc, std::int32_t{0});
        y1 = p.y + std::max<std::int32_t>(-ws, std::int32_t{0}) + std::max(hc, std::int32_t{0});
    }
    const auto screen = [](std::int32_t at, std::int32_t centre, std::int32_t shown) {
        return static_cast<std::int32_t>(static_cast<std::int64_t>(at - centre) * g_battle.scale30 >> 30) + shown;
    };
    p.left = std::max<std::int32_t>(0, screen(x0, g_battle.cx16, (kWidth / 2) << 16) >> 16);
    p.right = std::min<std::int32_t>(kWidth, (screen(x1, g_battle.cx16, (kWidth / 2) << 16) + 65535) >> 16);
    if (p.left >= p.right)
        return 0;
    p.top = std::max<std::int32_t>(0, screen(y0, g_battle.cy16, g_battle.sy16) >> 16);
    p.bottom = std::min<std::int32_t>(192, (screen(y1, g_battle.cy16, g_battle.sy16) + 65535) >> 16);
    return p.top < p.bottom ? 1 : 0;
}

namespace {
void note_body(int left, int top, int right, int bottom) noexcept;
}
__attribute__((target("arm"))) void dsi_battle_put(const unsigned short *texels, int w, int h, unsigned tint,
                                                   bool dither, int stride, DsiBattlePacked *packed) noexcept {
    if (g_battle.buf.empty() || !texels || w <= 0 || h <= 0)
        return;
    g_packed = packed;
    const auto &p = g_place;
    if (p.right - p.left >= 20)
        note_body(p.left, p.top, p.right, p.bottom);
    // Texels per room unit, 12.20: bullets of a kind share it, and the division is a slow one.
    struct Ratio {
        int texels = 0;
        std::int32_t size = 0, ratio = 0;
    };
    static Ratio ratios[128]; // each of Asgore's embers has a size of its own
    const auto ratio = [](int count, std::int32_t size) {
        auto &slot = ratios[(static_cast<unsigned>(size) ^ static_cast<unsigned>(count) << 7) * 2654435761u >> 25];
        if (slot.texels != count || slot.size != size)
            slot = {count, size, static_cast<std::int32_t>(std::clamp<std::int64_t>((static_cast<std::int64_t>(count) << 36) / size,
                                                                                   -0x7FFFFFFF, 0x7FFFFFFF))};
        return slot.ratio;
    };
    const std::int32_t ku = ratio(w, p.w), kv = ratio(h, p.h);
    const auto du = static_cast<std::int32_t>(static_cast<std::int64_t>(g_battle.inverse24) * ku >> 28),
               dv = static_cast<std::int32_t>(static_cast<std::int64_t>(g_battle.inverse24) * kv >> 28);
    // The first pixel's centre, from the picture's corner.
    const std::int32_t px = static_cast<std::int32_t>(static_cast<std::int64_t>(2 * p.left + 1 - kWidth) * g_battle.inverse24 >> 9) +
                            g_battle.cx16 - p.x,
                       py = static_cast<std::int32_t>((static_cast<std::int64_t>((2 * p.top + 1) << 15) - g_battle.sy16) *
                                                          g_battle.inverse24 >> 24) +
                            g_battle.cy16 - p.y;
    const auto texel = [](std::int32_t at, std::int32_t k) { return static_cast<std::int32_t>(static_cast<std::int64_t>(at) * k >> 20); };
    if (!p.turn) {
        battle_raster(texels, stride > 0 ? stride : w, w, h, p.left, p.top, p.right, p.bottom, texel(px, ku), texel(py, kv), du, 0, 0, dv, tint, dither);
        g_packed = nullptr;
        return;
    }
    const auto by = [](std::int32_t v, std::int32_t k) { return static_cast<std::int32_t>(static_cast<std::int64_t>(v) * k >> 30); };
    const std::int32_t c = p.turn->c, sn = p.turn->s;
    battle_raster(texels, stride > 0 ? stride : w, w, h, p.left, p.top, p.right, p.bottom, texel(by(px, c) - by(py, sn), ku),
                  texel(by(px, sn) + by(py, c), kv), by(du, c), -by(du, sn), by(dv, sn), by(dv, c), tint, dither);
    g_packed = nullptr;
}

namespace {
// A picture the size of a character, most of it over the battle box.
void note_body(int left, int top, int right, int bottom) noexcept {
    if (right - left >= 20 && bottom - top >= 16 && top + bottom < 2 * g_battle.box_top)
        g_above.body = true;
}
} // namespace
void dsi_battle_blit(const unsigned short *texels, int w, int h, double x, double y, double world_w, double world_h,
                     double angle, unsigned tint, double alpha, int stride) noexcept {
    if (stride <= 0)
        stride = w;
    if (!g_battle.on || g_battle.buf.empty() || !texels || w <= 0 || h <= 0 || !(alpha > 0.25) ||
        !std::isfinite(x + y + world_w + world_h + angle) || std::fabs(world_w) < 1e-6 ||
        std::fabs(world_h) < 1e-6)
        return;
    const auto b = battle_box(x, y, world_w, world_h, angle);
    const int left = std::max(0, static_cast<int>(std::floor(b.left)));
    const int top = std::max(0, static_cast<int>(std::floor(b.top)));
    const int right = std::min(kWidth, static_cast<int>(std::ceil(b.right)));
    const int bottom = std::min(192, static_cast<int>(std::ceil(b.bottom)));
    if (left >= right || top >= bottom)
        return;
    note_body(left, top, right, bottom);
    double c = 1, sn = 0;
    if (angle != 0) {
        const double rad = angle * 3.141592653589793 / 180.0;
        c = std::cos(rad);
        sn = std::sin(rad);
    }
    const double inv = 1.0 / g_battle.scale;
    const double ku = w / world_w * 65536.0, kv = h / world_h * 65536.0;
    const double px = (left + 0.5 - kWidth / 2.0) * inv + g_battle.cx - x;
    const double py = (top + 0.5 - g_battle.sy) * inv + g_battle.cy - y;
    // Half-faded sprites (fading bullets, blasters) draw every other pixel.
    battle_raster(texels, stride, w, h, left, top, right, bottom, static_cast<std::int32_t>(std::floor((px * c - py * sn) * ku)),
                  static_cast<std::int32_t>(std::floor((px * sn + py * c) * kv)), static_cast<std::int32_t>(c * inv * ku),
                  static_cast<std::int32_t>(-sn * inv * ku), static_cast<std::int32_t>(sn * inv * kv),
                  static_cast<std::int32_t>(c * inv * kv), tint, alpha < 0.75);
}

namespace {
// Fills a convex polygon given in lower-screen pixels: the pixels whose centre is inside, and at
// least one pixel per row for shapes thinner than a pixel.
void battle_fill_poly_slow(const double *xs, const double *ys, int n, unsigned rgb, double alpha) noexcept;
// The same in 16.16 fixed point (the doubles are software floats on the DSi: Asriel's trails spent
// a quarter of a frame here); shapes reaching far off the screen go the slow way.
void battle_fill_fixed(const std::int32_t *X, const std::int32_t *Y, int n, unsigned rgb, bool dither) noexcept;
__attribute__((target("arm"))) void battle_fill_poly(const double *xs, const double *ys, int n, unsigned rgb,
                                                     double alpha) noexcept {
    if (!g_battle.on || g_battle.buf.empty() || n < 3 || !(alpha > 0.25))
        return;
    if (n > 24)
        return battle_fill_poly_slow(xs, ys, n, rgb, alpha);
    std::int32_t X[24], Y[24];
    for (int k = 0; k < n; ++k) {
        if (!(std::fabs(xs[k]) < 16000.0) || !(std::fabs(ys[k]) < 16000.0))
            return battle_fill_poly_slow(xs, ys, n, rgb, alpha);
        X[k] = static_cast<std::int32_t>(std::lround(xs[k] * 65536.0));
        Y[k] = static_cast<std::int32_t>(std::lround(ys[k] * 65536.0));
    }
    battle_fill_fixed(X, Y, n, rgb, alpha < 0.75);
}
__attribute__((target("arm"))) void battle_fill_fixed(const std::int32_t *X, const std::int32_t *Y, int n, unsigned rgb,
                                                      bool dither) noexcept {
    std::int32_t min_y = Y[0], max_y = Y[0];
    for (int k = 1; k < n; ++k) {
        min_y = std::min(min_y, Y[k]);
        max_y = std::max(max_y, Y[k]);
    }
    int top = (min_y + 32768) >> 16, bottom = (max_y - 32768 + 65535) >> 16;
    if (bottom <= top) {
        top = static_cast<int>((static_cast<std::int64_t>(min_y) + max_y) >> 17);
        bottom = top + 1;
    }
    top = std::max(0, top);
    bottom = std::min(192, bottom);
    if (top >= bottom)
        return;
    struct Edge {
        std::int32_t ax, ay, bx, lo_y, hi_y;
        std::int64_t slope; // x step per unit of y, 16.16
        bool flat;
    } edges[24];
    for (int k = 0; k < n; ++k) {
        const int j = k + 1 == n ? 0 : k + 1;
        auto &e = edges[k];
        e.ax = X[k];
        e.ay = Y[k];
        e.bx = X[j];
        e.lo_y = std::min(Y[k], Y[j]);
        e.hi_y = std::max(Y[k], Y[j]);
        e.flat = Y[k] == Y[j];
        // A line's two long sides go the same way.
        if (n == 4 && k >= 2 && X[j] - X[k] == X[k - 2] - X[k - 1] && Y[j] - Y[k] == Y[k - 2] - Y[k - 1])
            e.slope = edges[k - 2].slope;
        else
            e.slope = e.flat ? 0 : (static_cast<std::int64_t>(X[j] - X[k]) << 16) / (Y[j] - Y[k]);
    }
    const auto index = static_cast<std::uint8_t>((((rgb >> 21) & 7) << 5) | (((rgb >> 13) & 7) << 2) | ((rgb >> 6) & 3));
    bool any = false;
    for (int dy = top; dy < bottom; ++dy) {
        const std::int32_t cy = std::clamp<std::int32_t>((dy << 16) + 32768, min_y, max_y);
        std::int32_t lo = INT32_MAX, hi = INT32_MIN;
        for (int k = 0; k < n; ++k) {
            const auto &e = edges[k];
            if (cy < e.lo_y || cy > e.hi_y)
                continue;
            if (e.flat) {
                lo = std::min({lo, e.ax, e.bx});
                hi = std::max({hi, e.ax, e.bx});
                continue;
            }
            const auto ix = static_cast<std::int32_t>(e.ax + ((static_cast<std::int64_t>(cy - e.ay) * e.slope) >> 16));
            lo = std::min(lo, ix);
            hi = std::max(hi, ix);
        }
        if (lo > hi)
            continue;
        int left = (lo + 32768) >> 16, right = static_cast<int>((static_cast<std::int64_t>(hi) - 32768 + 65535) >> 16);
        if (right <= left) {
            left = static_cast<int>((static_cast<std::int64_t>(lo) + hi) >> 17);
            right = left + 1;
        }
        left = std::max(0, left);
        right = std::min(kWidth, right);
        if (left >= right)
            continue;
        std::uint8_t *out = g_battle.buf.data() + dy * kWidth;
        if (dither) {
            int dx = left + ((left ^ dy) & 1);
            for (; dx < right && (dx & 3) > 1; dx += 2)
                out[dx] = index;
            // Two of each four pixels at a time (dx is now at the first or second of four).
            const std::uint32_t put = dx & 1 ? 0xFF00FF00u : 0x00FF00FFu, color = (index * 0x01010101u) & put;
            for (; dx + 4 <= right; dx += 4) {
                auto *const word = reinterpret_cast<std::uint32_t *>(out + (dx & ~3));
                *word = (*word & ~put) | color;
            }
            for (; dx < right; dx += 2)
                out[dx] = index;
        } else {
            std::memset(out + left, index, static_cast<std::size_t>(right - left));
        }
        any = true;
    }
    if (any) {
        g_battle.top = std::min(g_battle.top, top);
        g_battle.bottom = std::max(g_battle.bottom, bottom);
    }
}
void battle_fill_poly_slow(const double *xs, const double *ys, int n, unsigned rgb, double alpha) noexcept {
    if (!g_battle.on || g_battle.buf.empty() || n < 3 || !(alpha > 0.25))
        return;
    double min_y = ys[0], max_y = ys[0];
    for (int k = 1; k < n; ++k) {
        min_y = std::min(min_y, ys[k]);
        max_y = std::max(max_y, ys[k]);
    }
    if (!std::isfinite(min_y + max_y))
        return;
    int top = static_cast<int>(std::floor(min_y + 0.5)), bottom = static_cast<int>(std::ceil(max_y - 0.5));
    if (bottom <= top) {
        top = static_cast<int>(std::floor((min_y + max_y) / 2));
        bottom = top + 1;
    }
    top = std::max(0, top);
    bottom = std::min(192, bottom);
    if (top >= bottom)
        return;
    const auto index = static_cast<std::uint8_t>((((rgb >> 21) & 7) << 5) | (((rgb >> 13) & 7) << 2) | ((rgb >> 6) & 3));
    const bool dither = alpha < 0.75;
    bool any = false;
    for (int dy = top; dy < bottom; ++dy) {
        // The polygon's extent along this row (its centre line, clamped to the shape's height).
        const double cy = std::clamp(dy + 0.5, min_y, max_y);
        double lo = INFINITY, hi = -INFINITY;
        for (int k = 0; k < n; ++k) {
            const double ax = xs[k], ay = ys[k], bx = xs[(k + 1) % n], by = ys[(k + 1) % n];
            if ((cy < std::min(ay, by)) || (cy > std::max(ay, by)))
                continue;
            if (ay == by) {
                lo = std::min({lo, ax, bx});
                hi = std::max({hi, ax, bx});
                continue;
            }
            const double ix = ax + (cy - ay) * (bx - ax) / (by - ay);
            lo = std::min(lo, ix);
            hi = std::max(hi, ix);
        }
        if (!(lo <= hi))
            continue;
        int left = static_cast<int>(std::floor(lo + 0.5)), right = static_cast<int>(std::ceil(hi - 0.5));
        if (right <= left) {
            left = static_cast<int>(std::floor((lo + hi) / 2));
            right = left + 1;
        }
        left = std::max(0, left);
        right = std::min(kWidth, right);
        std::uint8_t *out = g_battle.buf.data() + dy * kWidth;
        for (int dx = left; dx < right; ++dx)
            if (!dither || !((dx ^ dy) & 1))
                out[dx] = index;
        any = any || left < right;
    }
    if (any) {
        g_battle.top = std::min(g_battle.top, top);
        g_battle.bottom = std::max(g_battle.bottom, bottom);
    }
}
// The line below in whole numbers; false when some are too large or too small for it.
__attribute__((target("arm"))) bool battle_line_fixed(double x1, double y1, double x2, double y2, double width_px, unsigned rgb,
                                                      bool dither) noexcept {
    bool bad = false;
    const auto screen = [](std::int32_t at, std::int32_t centre, std::int32_t shown) {
        return static_cast<std::int32_t>(static_cast<std::int64_t>(at - centre) * g_battle.scale30 >> 30) + shown;
    };
    const std::int32_t ax = screen(battle_fix(x1, bad), g_battle.cx16, (kWidth / 2) << 16),
                       ay = screen(battle_fix(y1, bad), g_battle.cy16, g_battle.sy16),
                       bx = screen(battle_fix(x2, bad), g_battle.cx16, (kWidth / 2) << 16),
                       by = screen(battle_fix(y2, bad), g_battle.cy16, g_battle.sy16);
    const std::int32_t half = std::max<std::int32_t>(65536, battle_fix(width_px, bad)) >> 5; // 20.12
    constexpr std::int32_t kFar = 1 << 29;
    if (bad || half > (24 << 12) || std::abs(ax) >= kFar || std::abs(ay) >= kFar || std::abs(bx) >= kFar || std::abs(by) >= kFar)
        return false;
    std::int32_t dx = bx - ax, dy = by - ay;
    std::uint32_t size = static_cast<std::uint32_t>(std::max(std::abs(dx), std::abs(dy)));
    if (size < 16)
        return false;
    for (; size >= 32768; size >>= 1)
        dx >>= 1, dy >>= 1;
    for (; size < 16384; size <<= 1)
        dx *= 2, dy *= 2;
    std::uint32_t rest = static_cast<std::uint32_t>(dx * dx) + static_cast<std::uint32_t>(dy * dy), len = 0;
    for (std::uint32_t bit = 1u << 30; bit; bit >>= 2) {
        const std::uint32_t trial = len + bit;
        len >>= 1;
        if (rest >= trial) {
            rest -= trial;
            len += bit;
        }
    }
    const auto part = [&](std::int32_t v) { // v * half / len, 16.16
        const auto q = static_cast<std::int32_t>(static_cast<std::uint32_t>(std::abs(v)) * static_cast<std::uint32_t>(half) / len) * 16;
        return v < 0 ? -q : q;
    };
    const std::int32_t nx = -part(dy), ny = part(dx);
    const std::int32_t X[] = {ax + nx, bx + nx, bx - nx, ax - nx}, Y[] = {ay + ny, by + ny, by - ny, ay - ny};
    battle_fill_fixed(X, Y, 4, rgb, dither);
    return true;
}
// A line as a quad at least one pixel wide; ends in room units, width in pixels.
void battle_line_px(double x1, double y1, double x2, double y2, double width_px, unsigned rgb, double alpha) noexcept {
    if (!g_battle.on || g_battle.buf.empty() || !(alpha > 0.25) || battle_line_fixed(x1, y1, x2, y2, width_px, rgb, alpha < 0.75))
        return;
    const double ax = battle_x(x1), ay = battle_y(y1), bx = battle_x(x2), by = battle_y(y2);
    double dx = bx - ax, dy = by - ay;
    const double len = std::sqrt(dx * dx + dy * dy);
    const double half = std::max(1.0, width_px) / 2;
    if (len < 1e-9) {
        const double xs[] = {ax - half, ax + half, ax + half, ax - half};
        const double ys[] = {ay - half, ay - half, ay + half, ay + half};
        battle_fill_poly(xs, ys, 4, rgb, alpha);
        return;
    }
    const double nx = -dy / len * half, ny = dx / len * half;
    const double xs[] = {ax + nx, bx + nx, bx - nx, ax - nx};
    const double ys[] = {ay + ny, by + ny, by - ny, ay - ny};
    battle_fill_poly(xs, ys, 4, rgb, alpha);
}
} // namespace

bool dsi_battle_mirror(double x) noexcept {
    bool bad = false;
    const std::int32_t at = static_cast<std::int32_t>(static_cast<std::int64_t>(battle_fix(x, bad) - g_battle.cx16) * g_battle.scale30 >> 30);
    const int sum = (at * 2 + (kWidth << 16) + 32768) >> 16;
    if (bad || sum < kWidth || sum > kWidth + 64)
        return false;
    g_behind_mirror = sum - 1;
    return true;
}
void dsi_battle_behind(bool on) noexcept {
    if (!on && g_battle.on && !g_battle.buf.empty())
        battle_behind_flush();
    g_behind_count = g_behind_run_count = 0;
    g_behind_mirror = 0;
    g_behind = on;
}
void dsi_battle_rect(double left, double top, double right, double bottom, bool outline, unsigned rgb,
                     double alpha) noexcept {
    if (!g_battle.on || dsi_battle_skip || !std::isfinite(left + top + right + bottom))
        return;
    if (left > right)
        std::swap(left, right);
    if (top > bottom)
        std::swap(top, bottom);
    if (outline) {
        // One room unit wide, at least a pixel.
        dsi_battle_rect(left, top, right, top + 1, false, rgb, alpha);
        dsi_battle_rect(left, bottom - 1, right, bottom, false, rgb, alpha);
        dsi_battle_rect(left, top, left + 1, bottom, false, rgb, alpha);
        dsi_battle_rect(right - 1, top, right, bottom, false, rgb, alpha);
        return;
    }
    const double l = battle_x(left), r = battle_x(right), t = battle_y(top), b = battle_y(bottom);
    const double xs[] = {l, r, r, l};
    const double ys[] = {t, t, b, b};
    battle_fill_poly(xs, ys, 4, rgb, alpha);
}

void dsi_battle_line(double x1, double y1, double x2, double y2, double width, unsigned rgb, double alpha) noexcept {
    if (!g_battle.on || dsi_battle_skip || !std::isfinite(x1 + y1 + x2 + y2 + width))
        return;
    battle_line_px(x1, y1, x2, y2, std::fabs(width) * g_battle.scale, rgb, alpha);
}

void dsi_battle_triangle(double x1, double y1, double x2, double y2, double x3, double y3, bool outline,
                         unsigned rgb, double alpha) noexcept {
    if (!g_battle.on || dsi_battle_skip || !std::isfinite(x1 + y1 + x2 + y2 + x3 + y3))
        return;
    if (outline) {
        battle_line_px(x1, y1, x2, y2, 1, rgb, alpha);
        battle_line_px(x2, y2, x3, y3, 1, rgb, alpha);
        battle_line_px(x3, y3, x1, y1, 1, rgb, alpha);
        return;
    }
    const double xs[] = {battle_x(x1), battle_x(x2), battle_x(x3)};
    const double ys[] = {battle_y(y1), battle_y(y2), battle_y(y3)};
    battle_fill_poly(xs, ys, 3, rgb, alpha);
}

void dsi_battle_ellipse(double left, double top, double right, double bottom, bool outline, unsigned rgb,
                        double alpha) noexcept {
    if (!g_battle.on || dsi_battle_skip || !std::isfinite(left + top + right + bottom))
        return;
    constexpr int kSides = 24;
    const double cx = (left + right) / 2, cy = (top + bottom) / 2;
    const double rx = std::fabs(right - left) / 2, ry = std::fabs(bottom - top) / 2;
    double xs[kSides], ys[kSides];
    for (int k = 0; k < kSides; ++k) {
        const double a = k * (2 * 3.141592653589793 / kSides);
        xs[k] = cx + rx * std::cos(a);
        ys[k] = cy + ry * std::sin(a);
    }
    if (outline) {
        for (int k = 0; k < kSides; ++k)
            battle_line_px(xs[k], ys[k], xs[(k + 1) % kSides], ys[(k + 1) % kSides], 1, rgb, alpha);
        return;
    }
    for (int k = 0; k < kSides; ++k) {
        xs[k] = battle_x(xs[k]);
        ys[k] = battle_y(ys[k]);
    }
    battle_fill_poly(xs, ys, kSides, rgb, alpha);
}

void dsi_subtext_release_console() noexcept {
    if (!g_state)
        return;
    if (g_battle.on) {
        for (int i = 0; i < 256; ++i)
            BG_PALETTE_SUB[i] = g_battle.saved_palette[static_cast<std::size_t>(i)];
        g_battle.on = false;
        std::vector<std::uint8_t>().swap(g_battle.buf);
    }
    close_menu(*g_state);
    REG_DISPCNT_SUB = MODE_0_2D | DISPLAY_BG0_ACTIVE;
    consoleSetWindow(nullptr, 0, 0, 32, 24);
    consoleClear();
    g_state->letters.clear();
    g_state->shown_letters.clear();
}

} // namespace regml

// sin and cos, remembered (the link wraps them: -Wl,--wrap=sin,--wrap=cos). picolibc's take
// about 17 us each on the DSi, and the same angles come back many times a frame: a sprite's
// collision box and its drawing turn it by the same image_angle, bullets of one attack share
// one. The value is the library's own, so nothing changes but the time.
extern "C" double __real_sin(double);
extern "C" double __real_cos(double);
namespace {
struct TrigMemo {
    // 512: Mettaton's lightning turn has up to 180 bullets, each at its own angle.
    static constexpr unsigned kBits = 9, kSlots = 1u << kBits;
    std::uint64_t key[kSlots]{};
    double value[kSlots]{};
    constexpr explicit TrigMemo(double at_zero) {
        for (unsigned k = 0; k < kSlots; ++k) {
            key[k] = 0; // +0.0, whose value is set below
            value[k] = at_zero;
        }
    }
    template <double (*F)(double)> double get(double x) {
        std::uint64_t bits;
        std::memcpy(&bits, &x, sizeof bits);
        const auto mixed = static_cast<std::uint32_t>(bits) ^ static_cast<std::uint32_t>(bits >> 32);
        const unsigned slot = (mixed * 2654435761u) >> (32 - kBits);
        if (key[slot] == bits)
            return value[slot];
        const double result = F(x);
        key[slot] = bits;
        value[slot] = result;
        return result;
    }
};
constinit TrigMemo g_sin_memo{0.0}, g_cos_memo{1.0};
} // namespace
extern "C" double __wrap_sin(double x) { return g_sin_memo.get<__real_sin>(x); }
extern "C" double __wrap_cos(double x) { return g_cos_memo.get<__real_cos>(x); }
#else
namespace regml {
void dsi_subtext_init(const std::filesystem::path &) {}
void dsi_subtext_frame_begin() noexcept {}
void dsi_subtext_letter(const void *, double, double, double, double, int, unsigned, double, double, int, double,
                        double, double) noexcept {}
bool dsi_subtext_needs_writer(const void *) noexcept { return false; }
void dsi_subtext_letter_whole(const void *, int, unsigned, int, int, int, double, double) noexcept {}
bool dsi_subtext_writer_drawing = false;
bool dsi_subtext_fallback_writer = false;
void dsi_subtext_menu_letter(int, unsigned, double, double, int, double, double) noexcept {}
bool dsi_subtext_sprite(int, unsigned, double, double, double, double, double) noexcept { return false; }
bool dsi_subtext_bottom_only() noexcept { return false; }
bool dsi_subtext_dialogue_shown() noexcept { return false; }
bool dsi_subtext_above() noexcept { return false; }
bool dsi_subtext_is_face(int) noexcept { return false; }
void dsi_subtext_set_title_menu(bool) noexcept {}
bool dsi_subtext_menu_only_below(double) noexcept { return false; }
void dsi_subtext_present() noexcept {}
bool dsi_subtext_active() noexcept {
    return false;
}
void dsi_subtext_release_console() noexcept {}
void dsi_battle_set(bool, double, double, double, double) noexcept {}
bool dsi_battle_on() noexcept { return false; }
bool dsi_battle_skip = false;
int dsi_frame_late = 0;
bool dsi_battle_routing = false;
bool dsi_menu_routing = false;
bool dsi_menu_hidden = false;
bool dsi_menu_cover = false;
void dsi_menu_begin(double, double, double, double, double, double, int, int) noexcept {}
int dsi_menu_room(double, double) noexcept { return 256; }
void dsi_menu_rect(double, double, double, double, unsigned) noexcept {}
void dsi_menu_letter(int, unsigned, double, double, double, double, int, double, double) noexcept {}
bool dsi_menu_sprite(int, unsigned, double, double) noexcept { return false; }
void dsi_battle_behind(bool) noexcept {}
bool dsi_battle_mirror(double) noexcept { return false; }
bool dsi_battle_covers(double, double, double, double, double) noexcept { return false; }
bool dsi_battle_reaches(int, int, int, int) noexcept { return true; }
int dsi_battle_place(int, int, int, int, double, double, double, double, double) noexcept { return 0; }
void dsi_battle_put(const unsigned short *, int, int, unsigned, bool, int, DsiBattlePacked *) noexcept {}
void dsi_battle_rect(double, double, double, double, bool, unsigned, double) noexcept {}
void dsi_battle_line(double, double, double, double, double, unsigned, double) noexcept {}
void dsi_battle_triangle(double, double, double, double, double, double, bool, unsigned, double) noexcept {}
void dsi_battle_ellipse(double, double, double, double, bool, unsigned, double) noexcept {}
void dsi_battle_blit(const unsigned short *, int, int, double, double, double, double, double, unsigned,
                     double, int) noexcept {}
} // namespace regml
#endif
