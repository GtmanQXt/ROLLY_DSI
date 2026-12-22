#pragma once
#if REGML_DSI
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace regml {

void dsi_gpu_begin();
void dsi_gpu_flush();
void dsi_gpu_presented();

void dsi_gpu_circle(double x, double y, double radius, bool outline, std::uint32_t rgba);
// A circle in vertex units (32 per viewport pixel), from integer math only.
void dsi_gpu_circle_v16(std::int32_t cx, std::int32_t cy, std::int32_t r, bool outline, std::uint32_t rgba);
void dsi_gpu_circles_v16(const std::int32_t *cx, const std::int32_t *cy, std::size_t count, std::int32_t r,
                         std::uint32_t rgba);
void dsi_gpu_box(double x, double y, double width, double height, std::uint32_t rgba);
void dsi_gpu_box_batch_begin();
void dsi_gpu_box_batch_end();
void dsi_gpu_triangle(double x1, double y1, double x2, double y2, double x3, double y3, std::uint32_t rgba);

bool dsi_gpu_cached_image(int width,
                          int height,
                          double x,
                          double y,
                          double draw_width,
                          double draw_height,
                          double angle,
                          unsigned tint,
                          double opacity,
                          std::uint64_t key);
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
                              double angle = 0.0);
bool dsi_gpu_has_cached_image(std::uint64_t key);
// The frames of a big animation (Omega Flowey's stalks: 62 of 360x223) do not all fit in VRAM. The
// next dsi_gpu_preload_rgb5a1 of key keeps the texels it shrank in RAM, if there is plenty free,
// and dsi_gpu_restore uploads those again: no read from the SD, no shrinking. dw and dh are
// the size it is about to be drawn at, for a frame not seen before.
bool dsi_gpu_restore(std::uint64_t key, double dw, double dh) noexcept;
void dsi_gpu_kept_clear() noexcept; // on a room change, or when RAM runs short
// dsi_gpu_cached_sub_image for many positions of the same image part and size (lookup, colour
// and texel coordinates done once). Returns false, drawing nothing, if the image is not cached.
bool dsi_gpu_cached_sub_image_grid(double dw, double dh, float u0, float v0, float u1, float v1, unsigned tint,
                                   double opacity, std::uint64_t key, const double *xs, std::size_t columns,
                                   const double *ys, std::size_t rows); // at each x, each y (at most 8 of each)
bool dsi_gpu_cached_sub_image_many(double dw, double dh, float u0, float v0, float u1, float v1, unsigned tint,
                                   double opacity, std::uint64_t key, const double *xy, std::size_t count);
// Draws an untinted, opaque, unscaled cached image as a quad whose corners are already in
// v16 units (1/32 pixel). Returns false if the image is not cached, so the caller can upload it.
bool dsi_gpu_cached_quad_v16(std::uint64_t key, int x0, int y0, int x1, int y1, bool mirror, bool flip);
// A cached image found once and kept by the caller: valid while no texture has been dropped.
struct DsiImageHandle {
    std::uint64_t key = 0;
    void *texture = nullptr;
    std::uint32_t epoch = 0;
};
// dsi_gpu_cached_image without rotation, with the corners already in v16 units (x1 < x0 mirrors).
// width and height are the size in viewport units, alpha is 0 to 255. Returns false, drawing
// nothing, if the image is not cached.
bool dsi_gpu_image_v16(DsiImageHandle &image, int x0, int y0, int x1, int y1, double width, double height,
                       unsigned tint, unsigned alpha);
// The same for a turned image: its four corners, clockwise from the image's top left.
bool dsi_gpu_image_turned_v16(DsiImageHandle &image, const std::array<std::int16_t, 4> &xs, const std::array<std::int16_t, 4> &ys,
                              double width, double height, unsigned tint, unsigned alpha);
// Whether an image's size on the screen is still to be measured this frame (width and height above).
bool dsi_gpu_wants_size(const DsiImageHandle &image) noexcept;
// One glyph of a text: corners in v16 units (1/32 pixel of the viewport), texels in whole texels
// of the cached image.
struct DsiGlyphQuad {
    std::int16_t x0, y0, x1, y1;
    std::uint8_t tx, ty, tw, th;
};
// Draws the glyphs of one text from a cached image, tinted and faded alike. Returns false if the
// image is not cached.
bool dsi_gpu_cached_glyphs_v16(std::uint64_t key, std::span<const DsiGlyphQuad> quads, unsigned tint,
                               double opacity);
void dsi_gpu_preload_image(std::span<const std::uint32_t> pixels,
                           int stride,
                           int left,
                           int top,
                           int width,
                           int height,
                           std::uint64_t key);
void dsi_gpu_preload_rgb5a1(std::span<const std::uint16_t> pixels,
                              int width,
                              int height,
                              std::uint64_t key);
void dsi_gpu_invalidate_cached_image(std::uint64_t key);

std::uint32_t dsi_gpu_pixel(int x, int y);
std::uint32_t dsi_gpu_surface_pixel(std::uint32_t surface_id, int x, int y);
bool dsi_gpu_readback(int width, int height, std::span<std::uint32_t> pixels) noexcept;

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
                   std::uint64_t key = 0);

void dsi_gpu_set_viewport(int width, int height);
// Size of the canvas the 3D engine shows on its 256x192 pixels.
void dsi_gpu_viewport(int &width, int &height) noexcept;

void dsi_gpu_set_blend_enable(bool enabled);
void dsi_gpu_set_blend_mode(int src_rgb, int dst_rgb, int src_a, int dst_a, int eq_rgb = 0, int eq_a = 0);
void dsi_gpu_set_alpha_test(bool enabled, float ref = 0.0f);
void dsi_gpu_set_color_mask(bool r, bool g, bool b, bool a);

void dsi_gpu_set_frame_number(std::size_t frame);
std::size_t dsi_gpu_flush_draw_calls();
std::size_t dsi_gpu_frame_draw_calls();
// Diagnostics for the on-screen F-line: texture uploads to VRAM, uploads that found no room
// (the image is skipped that frame), texpack regions read from the SD card and texpack regions
// served from the RAM copy. The F-line prints and resets them.
extern std::size_t g_dsi_stat_uploads;
extern std::size_t g_dsi_stat_upload_fails;
extern std::size_t g_dsi_stat_disk_reads;
extern std::size_t g_dsi_stat_ram_hits;
// The 3D engine's limits, for the F-line: most polygons and vertices a frame used (the console
// holds 2048 and 6144; past them shapes vanish, which flickers) and the fewest lines its line
// buffer kept ahead while drawing (0 means lines came out late: black stripes).
extern std::size_t g_dsi_stat_max_polys;
extern std::size_t g_dsi_stat_max_verts;
extern std::size_t g_dsi_stat_min_lines;
std::uint32_t dsi_gpu_last_texture_id();
std::vector<std::uint32_t> dsi_gpu_textures_used();

std::uint32_t dsi_gpu_surface_create(int width, int height);
void dsi_gpu_surface_destroy(std::uint32_t surface_id);
void dsi_gpu_surface_bind(std::uint32_t surface_id, int width, int height);
void dsi_gpu_surface_clear(std::uint32_t argb);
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
                          double opacity);

} // namespace regml
#endif
