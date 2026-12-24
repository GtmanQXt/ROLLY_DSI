#pragma once
// Lower-screen dialogue: the letters Undertale's text writer draws each frame are drawn again,
// sharp and at their original size, on the DSi's lower screen (the upper one shrinks the game's
// 320x240 view to 256x192, which blurs small text). Needs rolly-dsi.fontpack next to data.win.
#include <filesystem>
#include <vector>

namespace regml {

// Opens <dir>/rolly-dsi.fontpack and sets up the lower screen; without the file it does nothing.
void dsi_subtext_init(const std::filesystem::path &dir);
// Called before each game step: forget the letters of the previous one.
void dsi_subtext_frame_begin() noexcept;
// One letter drawn by a text writer. writer identifies the writer instance; (origin_x, origin_y) is
// where its text starts, line_height its line spacing and end_x where its lines wrap, all in room
// units, as is (x, y). color is GameMaker's 0xBBGGRR.
void dsi_subtext_letter(const void *writer, double origin_x, double origin_y, double line_height, double end_x,
                        int font, unsigned character, double x, double y, int color, double scale_x, double scale_y,
                        double angle) noexcept;
// The same for a writer already known this frame, unturned, at a whole place.
void dsi_subtext_letter_whole(const void *writer, int font, unsigned character, int x, int y, int color, double scale_x,
                              double scale_y) noexcept;
// Whether dsi_subtext_letter would use the origin, line height and end it is given for this writer
// (the first letter of each writer in a step); later letters may pass anything there.
bool dsi_subtext_needs_writer(const void *writer) noexcept;
// Set while a text writer draws its letters, so its draw_text calls are not taken for menu text.
extern bool dsi_subtext_writer_drawing;
// Set while a text writer draws through its bytecode (choices and other codes the native writer
// leaves to it): its letters come as menu text, shown below only when dialogue is below only.
extern bool dsi_subtext_fallback_writer;
// One letter of text drawn outside a writer (menus, titles): shown below the dialogue, a little
// larger when it fits. (x, y) is its pen position in room units.
void dsi_subtext_menu_letter(int font, unsigned character, double x, double y, int color, double scale_x,
                             double scale_y) noexcept;
// A sprite drawn this step; portraits (sprites the fontpack has) go beside the text, the cursor
// heart beside menu text. (x, y) is
// where the sprite's origin is drawn, in room units.
// Returns true when the sprite is a dialogue portrait that should not be drawn on the upper screen.
bool dsi_subtext_sprite(int sprite, unsigned frame, double x, double y, double scale_x, double scale_y,
                        double alpha) noexcept;
// Dialogue shows only on the lower screen: its letters, box and portraits are not drawn above.
// On unless dialogos-arriba.txt is next to data.win (or rolly-dsi.fontpack is missing).
bool dsi_subtext_bottom_only() noexcept;
// Whether a text writer (a dialogue, not a menu) drew in the last step.
bool dsi_subtext_dialogue_shown() noexcept;
// Whether the sprite is a portrait the lower screen can show (a spr_face* in the fontpack).
bool dsi_subtext_is_face(int sprite) noexcept;
// The title menu (room_intromenu): its text shows larger below and not above, except the
// copyright line at the bottom, which stays above only.
void dsi_subtext_set_title_menu(bool on) noexcept;
// Whether menu text at room y belongs only to the lower screen.
bool dsi_subtext_menu_only_below(double y) noexcept;
// Called after each game step: redraws the lower screen when its letters changed.
void dsi_subtext_present() noexcept;
// Whether the battle's text is on the upper screen, as a character is drawn where it goes below.
bool dsi_subtext_above() noexcept;
// Whether rolly-dsi.fontpack was loaded.
bool dsi_subtext_active() noexcept;
// Gives the whole lower screen back to the console (error messages).
void dsi_subtext_release_console() noexcept;

// A menu with boxes of its own (the overworld's: items, stats, phone; the storage box, saving, the
// shops, the lifts) shows on the lower screen instead of above. While dsi_menu_routing is set, the
// rectangles, text and cursor heart drawn go there: room position (x0, y0) at pixel (left, top),
// positions times kx, ky, letters at the game's own size. dsi_menu_hidden: drawn nowhere (the
// boxes left behind a dialogue). Unset dsi_menu_routing when the menu has drawn.
// dsi_menu_cover: such a rectangle reaching the bottom of the room's 240 rows is also drawn above, in
// black: it hid what the shops' pictures have there.
extern bool dsi_menu_routing, dsi_menu_hidden, dsi_menu_cover;
// divider: the pixel where a second column starts; text in the first starts inset pixels earlier.
void dsi_menu_begin(double x0, double y0, double kx, double ky, double left, double top, int divider = 0,
                    int inset = 0) noexcept;
// The pixels a text starting at room (x, y) has up to the end of its column.
int dsi_menu_room(double x, double y) noexcept;
// Covers [x1, x2) x [y1, y2).
void dsi_menu_rect(double x1, double y1, double x2, double y2, unsigned rgb) noexcept;
// (x, y) is where the text starts, (dx, dy) how far into it the letter is.
void dsi_menu_letter(int font, unsigned character, double x, double y, double dx, double dy, int color,
                     double scale_x, double scale_y) noexcept;
// False when it is not the heart: draw it above.
bool dsi_menu_sprite(int sprite, unsigned frame, double x, double y) noexcept;

// The battle box on the lower screen. While a battle's box is small enough (its attack phase),
// the box, the heart and the bullets are drawn below, 0.6 times their room size (the upper screen
// shows them at 0.4), around the box (left, top, right, bottom in room units); enemy speech shows
// above it. Called once a step before the instances draw; on = false gives the screen back to the text.
void dsi_battle_set(bool on, double left, double top, double right, double bottom) noexcept;
bool dsi_battle_on() noexcept;
// True for a step whose picture of the lower battle window is left out (the last one stays), as the
// game runs late: bullets, box and heart move on, unseen. Never two steps running.
extern bool dsi_battle_skip;
// How late the game runs, in ticks of TIMER0 (32.73 a millisecond): kept by DsiVideoWindow::present.
extern int dsi_frame_late;
// Set while an instance that belongs below (not an enemy, the menu or a text) draws.
extern bool dsi_battle_routing;
// Whether a sprite drawn at room (x, y), world_w by world_h, turned by angle degrees, shows in
// the lower window (so it is drawn there and not above).
bool dsi_battle_covers(double x, double y, double world_w, double world_h, double angle) noexcept;
// Whether the window reaches a box, room units times 256.
bool dsi_battle_reaches(int left, int top, int right, int bottom) noexcept;
int dsi_battle_place(int tw, int th, int ox, int oy, double x, double y, double sx, double sy, double angle) noexcept;
// A picture's opaque pixels at the size and tint it is shown, in the window's colours: for each row
// where its runs are (in shorts), how many, and for each the column, the length and the pixels.
// Made once it has been drawn so three times running.
struct DsiBattlePacked {
    std::vector<unsigned short> data;
    int du = 0, dv = 0; // texels per pixel, 16.16
    unsigned tint = 0;
    int rows = 0;
    unsigned char uses = 0; // 255: cannot be packed
};
void dsi_battle_put(const unsigned short *texels, int w, int h, unsigned tint, bool dither, int stride = 0,
                    DsiBattlePacked *packed = nullptr) noexcept;
// Draws such a sprite below: texels is w by h RGB5A1 (bit 15 opaque), tint GameMaker's 0xBBGGRR.
void dsi_battle_blit(const unsigned short *texels, int w, int h, double x, double y, double world_w,
                     double world_h, double angle, unsigned tint, double alpha, int stride = 0) noexcept;

// Shapes drawn by an instance that belongs below, in room units; rgb is 0xRRGGBB, alpha 0-1.
// A rectangle covers [left, right) x [top, bottom); width is a line's thickness.
// Sprites not turned drawn while this is on go behind those drawn since it was turned on: a pile
// of strips drawn from the front down writes each pixel once (Asriel's rainbow: 28 ms a frame).
void dsi_battle_behind(bool on) noexcept;
// After turning it on: what is drawn shows mirrored about room x too, so only the left half is to
// be drawn. False when the window reaches further to the right of it than to the left.
bool dsi_battle_mirror(double x) noexcept;
void dsi_battle_rect(double left, double top, double right, double bottom, bool outline, unsigned rgb,
                     double alpha) noexcept;
void dsi_battle_line(double x1, double y1, double x2, double y2, double width, unsigned rgb, double alpha) noexcept;
void dsi_battle_triangle(double x1, double y1, double x2, double y2, double x3, double y3, bool outline,
                         unsigned rgb, double alpha) noexcept;
void dsi_battle_ellipse(double left, double top, double right, double bottom, bool outline, unsigned rgb,
                        double alpha) noexcept;

} // namespace regml
