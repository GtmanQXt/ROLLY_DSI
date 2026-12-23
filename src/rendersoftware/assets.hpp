#pragma once
#include "canvas.hpp"
#include "package.hpp"
#include <cmath>
#include <array>
#include <bitset>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
namespace regml {
class GmrtProject;
class GameAssets {
  public:
    explicit GameAssets(const Package &package, const std::filesystem::path &directory = {});
    GameAssets(const Package &package, const GmrtProject &project);
    struct Sprite {
        std::string_view name;
        int width = 0, height = 0, ox = 0, oy = 0, left = 0, right = 0, top = 0, bottom = 0;
        int bbox_mode = 0, auto_left = 0, auto_right = 0, auto_top = 0, auto_bottom = 0;
        std::span<const std::uint32_t> frames;
        bool precise = false;
        bool dynamic = false, valid = true;
        bool blank = false; // DSi: a screen copy, one transparent texel stretched
        std::size_t mask_offset = 0, mask_count = 0;
    };
    struct SpriteFrameInfo {
        int x = 0, y = 0, width = 0, height = 0, texture = -1;
        int original_width = 0, original_height = 0, crop_width = 0, crop_height = 0;
        int x_offset = 0, y_offset = 0;
    };
    const Sprite &sprite(int id) const;
    [[nodiscard]] std::optional<SpriteFrameInfo> sprite_frame_info(int id, std::size_t frame) const;
    bool set_sprite_offset(int id, int x, int y);
    int create_sprite_from_surface(const Canvas &surface,
                                   int x,
                                   int y,
                                   int width,
                                   int height,
                                   bool remove_background,
                                   bool smooth,
                                   int origin_x,
                                   int origin_y);
    int create_sprite_from_file(
        const std::filesystem::path &path, bool remove_background, bool smooth, int origin_x, int origin_y);
    [[nodiscard]] std::size_t sprite_count() const noexcept { return sprites_.size(); }
    bool mask_pixel(int id, double frame, int x, int y) const;
    [[nodiscard]] std::span<const std::uint8_t> mask_frame(int id, std::size_t frame) const;
    [[nodiscard]] bool sprite_exists(int id) const noexcept {
        id = unpack_sprite_reference(id);
        return id >= 0 && static_cast<std::size_t>(id) < sprites_.size() &&
               sprites_[static_cast<std::size_t>(id)].valid;
    }
    [[nodiscard]] std::string_view sprite_name(int id) const { return sprite(id).name; }
    [[nodiscard]] std::size_t font_count() const noexcept { return fonts_.size(); }
    [[nodiscard]] std::string_view font_name(int id) const {
        return id < 0 || static_cast<std::size_t>(id) >= fonts_.size() ? std::string_view{}
                                                                         : fonts_[static_cast<std::size_t>(id)].name;
    }
    [[nodiscard]] std::array<double, 8> sprite_uvs(int id, double frame);
    void texture_texel_size(int id, double frame, double &width, double &height);
    int duplicate_sprite(int id);
    bool delete_sprite(int id);
    bool set_sprite_bbox(int id, int left, int top, int right, int bottom);
    bool set_sprite_bbox_mode(int id, int mode);
    [[nodiscard]] int sprite_bbox_mode(int id) const;
    [[nodiscard]] std::pair<int, int> background_size(int id) const;
    struct TileSource {
        int x = 0, y = 0, width = 0, height = 0;
    };
    [[nodiscard]] std::optional<TileSource>
    background_tile_source(int id,
                           std::uint32_t tile,
                           std::uint64_t elapsed_us = 0,
                           std::optional<std::size_t> animation_frame = std::nullopt) const;
    void prefetch(int id);
    void prefetch(int id, double frame);
    void gpu_preload_sprite(int id, double frame);
    bool prefetch_texture_group(std::string_view name);
    void flush_texture_group(std::string_view name);
    void draw_background(Canvas &canvas, int id, double x, double y);
    void draw_background_stretched(Canvas &canvas, int id, double x, double y, double width, double height);
    void draw_background_part_ext(Canvas &canvas,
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
                                  double alpha);
    void draw_tile(Canvas &canvas,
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
                   std::uint32_t tile_data = 0);
    // A sprite's frame looked up once, for the natives that draw it many times in one event.
    struct SpriteFrame {
        const void *region = nullptr; // null: draw_sprite as usual
        std::uint32_t index = 0;
        int id = -1, origin_x = 0, origin_y = 0;
        double frame = 0;
        bool known = false;
    };
    SpriteFrame sprite_frame(int id, double frame) const;
    // draw_sprite without rotation.
    void draw_frame(Canvas &canvas, const SpriteFrame &piece, double x, double y, double sx, double sy, unsigned color,
                    double alpha);
#if REGML_DSI
    // What draw_tile_dsi_fast works out once per tile and keeps between frames.
    struct DsiTileFast {
        std::uint64_t cut_key = 0;
        std::uint32_t generation = 0;
        int id = -1, source_x = 0, source_y = 0, width = 0, height = 0;
        bool usable = false;
    };
    // A filled circle at room coordinates on the DSi GPU, in integers. False: use draw_circle.
    // True when a circle there is wholly off the screen (false when it may show, or is not known).
    bool outside_view_dsi_fast(const Canvas &canvas, double x, double y, double radius) {
        update_outside(canvas);
        if (!outside_usable_ || !(std::fabs(x) < 1e6 && std::fabs(y) < 1e6 && radius >= 0 && radius < 1e6))
            return false;
        const int ix = static_cast<int>(x), iy = static_cast<int>(y), r = static_cast<int>(radius) + 1;
        return ix + r < outside_x0_ || ix - r > outside_x1_ || iy + r < outside_y0_ || iy - r > outside_y1_;
    }
    // The room columns the view shows (a little more); false when not known.
    bool view_columns_dsi_fast(const Canvas &canvas, int &left, int &right) {
        update_outside(canvas);
        left = outside_x0_;
        right = outside_x1_;
        return outside_usable_;
    }
    void update_outside(const Canvas &canvas) {
        if (view_generation_ != outside_generation_ || canvas.width() != outside_w_ || canvas.height() != outside_h_) {
            outside_generation_ = view_generation_;
            outside_w_ = canvas.width();
            outside_h_ = canvas.height();
            const bool plain = view_sx_ > 0 && view_sy_ > 0;
            const double left = (-port_x_) / view_sx_ + view_x_, right = (outside_w_ - port_x_) / view_sx_ + view_x_;
            const double top = (-port_y_) / view_sy_ + view_y_, bottom = (outside_h_ - port_y_) / view_sy_ + view_y_;
            outside_usable_ = plain && std::fabs(left) < 1e6 && std::fabs(right) < 1e6 && std::fabs(top) < 1e6 &&
                              std::fabs(bottom) < 1e6;
            if (outside_usable_) {
                outside_x0_ = static_cast<int>(left) - 2;
                outside_x1_ = static_cast<int>(right) + 2;
                outside_y0_ = static_cast<int>(top) - 2;
                outside_y1_ = static_cast<int>(bottom) + 2;
            }
        }
    }
    bool draw_circle_dsi_fast(Canvas &canvas, double x, double y, double radius);
    // Filled circles of one radius at (xs[i], ys[i]), in order; false (nothing drawn) when the
    // fast path does not apply.
    bool draw_circles_dsi_fast(Canvas &canvas, const double *xs, const double *ys, std::size_t count, double radius);
    bool ensure_dsi_fast_view(const Canvas &canvas);
    // An unscaled, untinted, opaque tile at whole-pixel room coordinates, drawn with integer
    // math only. Returns false when the tile needs draw_tile instead.
    bool draw_tile_dsi_fast(Canvas &canvas,
                            DsiTileFast &fast,
                            int id,
                            int source_x,
                            int source_y,
                            int width,
                            int height,
                            int x,
                            int y,
                            std::uint32_t tile_data);
#endif
    // Changes whenever view() is called, so callers can cache what they derive from it.
    [[nodiscard]] std::uint32_t view_generation() const noexcept { return view_generation_; }
    void draw_sprite(Canvas &canvas,
                     int id,
                     double frame,
                     double x,
                     double y,
                     double sx = 1,
                     double sy = 1,
                     double angle = 0,
                     unsigned color = 0xffffff,
                     double alpha = 1);
    void draw_sprite_stretched(Canvas &canvas,
                               int id,
                               double frame,
                               double x,
                               double y,
                               double width,
                               double height,
                               unsigned color = 0xffffff,
                               double alpha = 1);
    void
    draw_sprite_pos(Canvas &canvas, int id, double frame, const std::array<double, 8> &corners, double alpha);
    [[nodiscard]] std::uint32_t sample_sprite(int id, double frame, double u, double v, bool repeat = true);
    [[nodiscard]] std::uint64_t ensure_sprite_gpu_texture(int id, double frame);
    // draw_sprite_part at scale 1 for count positions (xy holds x0, y0, x1, y1, ...), in order.
    // The same at each x of xs and, for each, each y of ys (at most 8 of each).
    void draw_sprite_part_grid(Canvas &canvas, int id, double frame, double left, double top, double width,
                               double height, const double *xs, std::size_t columns, const double *ys,
                               std::size_t rows, unsigned color, double alpha);
    void draw_sprite_part_many(Canvas &canvas, int id, double frame, double left, double top, double width,
                               double height, const double *xy, std::size_t count, unsigned color, double alpha);
    void draw_sprite_part(Canvas &canvas,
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
                          double alpha);
    void draw_sprite_general(Canvas &canvas,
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
                             double alpha);
    void draw_text(Canvas &canvas,
                   int font,
                   double x,
                   double y,
                   std::string_view text,
                   unsigned color,
                   double alpha,
                   int halign = 0,
                   int valign = 0,
                   double sx = 1,
                   double sy = 1,
                   double angle = 0);
    double text_width(int font, std::string_view text) const;
    double text_character_width(int font, unsigned char character) const noexcept;
    double text_height(int font) const;
    int add_sprite_font(int sprite, std::string_view string_map, bool proportional, int separation);
    void view(double x, double y, double sx, double sy, double px, double py);
    [[nodiscard]] std::array<double, 6> view_state() const noexcept {
        return {view_x_, view_y_, view_sx_, view_sy_, port_x_, port_y_};
    }
    std::array<double, 2> transform_point(double x, double y) const noexcept;
    [[nodiscard]] double view_scale_x() const noexcept { return view_sx_; }
    [[nodiscard]] double view_scale_y() const noexcept { return view_sy_; }
    void draw_circle(Canvas &canvas, double x, double y, double radius, bool outline) const;
    void draw_line(Canvas &canvas, double x1, double y1, double x2, double y2, double width = 1) const;
    void draw_triangle(
        Canvas &canvas, double x1, double y1, double x2, double y2, double x3, double y3, bool outline) const;
    void draw_ellipse(Canvas &canvas, double x1, double y1, double x2, double y2, bool outline) const;
    void draw_round_rectangle(Canvas &canvas,
                              double x1,
                              double y1,
                              double x2,
                              double y2,
                              double radius_x,
                              double radius_y,
                              bool outline) const;
    void rectangle(Canvas &canvas, double x1, double y1, double x2, double y2, bool outline) const;
    void evict_cpu_caches() noexcept;
    // evict_cpu_caches() plus every other cache that only saves reads (after an allocation failed).
    // Between frames only: forgets the collision masks read so far, if they hold more than `keep`.
    void trim_masks(std::size_t keep) noexcept {
#if REGML_LAZY_MASKS
        if (lazy_mask_bytes_ > keep) {
            std::unordered_map<std::uint64_t, std::vector<std::uint8_t>>{}.swap(lazy_mask_frames_);
            lazy_mask_bytes_ = 0;
        }
#else
        (void)keep;
#endif
    }
    void release_memory() noexcept;

  private:
    static int unpack_sprite_reference(int id) noexcept {
        if (id < 0)
            return id;
        const auto reference = static_cast<std::uint32_t>(id);
        return (reference >> 24) == 1 ? static_cast<int>(reference & 0x00ffffffU) : id;
    }
    enum class TextureFormat : std::uint8_t { png, qoi, bzip2_qoi };
    struct Page {
        int width = 0, height = 0;
        std::size_t png = 0;
        std::size_t data_size = 0;
        TextureFormat format = TextureFormat::png;
        std::filesystem::path external_file;
        std::size_t last_used = 0;
        std::vector<std::uint32_t> pixels;
        bool generated = false;
    };
    struct Region {
        int x = 0, y = 0, w = 0, h = 0, tx = 0, ty = 0, tw = 0, th = 0, page = 0;
        mutable std::int8_t alpha_mode = -1;
        mutable std::int8_t solid_mode = -1;
        mutable std::uint32_t solid_rgba = 0;
    };
    struct RegionEntry {
        std::uint32_t pointer = 0;
        Region region;
    };
    struct Tileset {
        int width = 0, height = 0, border_x = 0, border_y = 0, columns = 0, count = 0, frames_per_tile = 1;
        std::uint64_t frame_length_us = 0;
        std::vector<std::uint32_t> tile_ids;
    };
    struct Glyph {
        std::uint16_t x = 0, y = 0, w = 0, h = 0;
        std::int16_t shift = 0, offset = 0;
        std::uint16_t page = 0;
        mutable std::int8_t alpha_mode = -1;
    };
    static_assert(sizeof(Glyph) <= 16, "font glyph metadata should stay compact");
    struct Font {
        std::string_view name;
        std::size_t region = 0;
        int size = 0;
        std::array<Glyph, 256> glyphs{};
        std::bitset<256> has_glyph{};
        const Region *atlas = nullptr;
        std::uint16_t orig_atlas_x = 0, orig_atlas_y = 0;
        bool has_orig_atlas = false;
        bool page_per_glyph = false;
#if REGML_DSI
        // Texels of the atlas (texpack scale) that hold the glyphs of characters 0-255:
        // w == 0 not measured yet, w < 0 none.
        mutable std::int16_t dsi_box_x = 0, dsi_box_y = 0, dsi_box_w = 0, dsi_box_h = 0;
#endif
    };
    static_assert(sizeof(std::bitset<256>) <= 32, "glyph presence should stay bit-packed");
#if REGML_DSI
    static constexpr std::size_t max_dynamic_sprites_ = 64;
#else
    static constexpr std::size_t max_dynamic_sprites_ = 4096;
#endif
    static constexpr std::size_t max_dynamic_sprite_bytes_ = 16ULL * 1024 * 1024;
    const Package &package_;
    std::uint32_t cache_generation_ = 0;
    double view_x_ = 0, view_y_ = 0, view_sx_ = 1, view_sy_ = 1, port_x_ = 0, port_y_ = 0;
    std::uint32_t view_generation_ = 1;
#if REGML_DSI
    // View transform in 16.16 fixed point of v16 units (1/32 pixel), for draw_tile_dsi_fast.
    int draw_sprite_dsi_turned(Canvas &canvas, const Region &region, std::uint32_t region_index, int origin_x, int origin_y,
                               double x, double y, double sx, double sy, double angle, unsigned color, double alpha);
    int draw_sprite_dsi_fast(Canvas &canvas, const Region &region, std::uint32_t region_index, int origin_x,
                             int origin_y, double x, double y, double sx, double sy, unsigned color, double alpha);
    std::uint32_t outside_generation_ = 0;
    int outside_w_ = 0, outside_h_ = 0, outside_x0_ = 0, outside_x1_ = 0, outside_y0_ = 0, outside_y1_ = 0;
    bool outside_usable_ = false;
    std::uint32_t dsi_fast_view_generation_ = 0;
    std::uint64_t dsi_fast_scale_bits_ = 0;
    bool dsi_fast_view_usable_ = false;
    std::int64_t dsi_fast_ax_ = 0, dsi_fast_bx_ = 0, dsi_fast_ay_ = 0, dsi_fast_by_ = 0;
#endif
    std::vector<Sprite> sprites_;
    std::vector<std::uint32_t> sprite_frame_regions_;
    std::vector<std::uint8_t> mask_data_;
#ifndef REGML_LAZY_MASKS
#define REGML_LAZY_MASKS REGML_DSI
#endif
#if REGML_LAZY_MASKS
    // Collision masks read from data.win one frame at a time, the first time each is tested
    // (Sprite::mask_offset is the place in the file). All of Undertale's took 1.9 MB of the DSi's
    // RAM, and a room tests a few dozen.
    bool lazy_masks_ = false;
    mutable std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> lazy_mask_frames_;
    mutable std::size_t lazy_mask_bytes_ = 0;
#endif
    std::vector<Page> pages_;
    Page scratch_page_;
    Page scratch_region_;
    int scratch_page_id_ = -1;
    std::array<int, 5> scratch_region_key_{};
    bool scratch_region_valid_ = false;
    std::vector<RegionEntry> regions_;
    std::vector<const Region *> background_regions_;
    std::vector<Tileset> tilesets_;
    std::vector<Font> fonts_;
    std::vector<std::unique_ptr<Region>> dynamic_font_atlases_;
    std::size_t dynamic_sprite_count_ = 0;
    std::size_t dynamic_sprite_bytes_ = 0;
    std::vector<int> free_blank_sprites_; // deleted blank sprites, reused by the next screen copy
    std::vector<std::size_t> backgrounds_;
    struct DsiTexpackPage {
        std::uint32_t orig_w = 0, orig_h = 0, scaled_w = 0, scaled_h = 0;
        std::uint64_t data_offset = 0;
        std::uint32_t data_bytes = 0;
        bool valid = false;
    };
    struct DsiTexpackRect {
        std::uint32_t page = 0;
        std::uint16_t rx = 0, ry = 0, rw = 0, rh = 0;
        std::uint64_t data_offset = 0;
    };
    std::filesystem::path dsi_texpack_path_;
    std::vector<DsiTexpackPage> dsi_texpack_pages_;
    std::vector<DsiTexpackRect> dsi_texpack_rects_;
#if REGML_WII
    static constexpr std::size_t page_cache_limit_ = 2ULL * 1024 * 1024;
    static constexpr std::size_t region_cache_limit_ = 512ULL * 1024;
#elif REGML_DSI
    static constexpr std::size_t page_cache_limit_ = 256ULL * 1024;
    static constexpr std::size_t region_cache_limit_ = 64ULL * 1024;
#elif REGML_WIIU
    // Wii U has enough memory to retain large decoded texture pages. A tiny
    // low-memory cache repeatedly inflates the same font atlas once per glyph
    // during transformed text draws, stalling transitions for seconds.
    static constexpr std::size_t page_cache_limit_ = 32ULL * 1024 * 1024;
    static constexpr std::size_t region_cache_limit_ = 8ULL * 1024 * 1024;
#elif REGML_LOW_MEMORY
    static constexpr std::size_t page_cache_limit_ = 2ULL * 1024 * 1024;
    static constexpr std::size_t region_cache_limit_ = 512ULL * 1024;
#else
    static constexpr std::size_t page_cache_limit_ = 0;
    static constexpr std::size_t region_cache_limit_ = 0;
#endif
    std::size_t page_cache_bytes_ = 0, page_cache_clock_ = 0;
    std::vector<std::uint32_t> page_buffer_;
    mutable std::vector<std::uint32_t> dsi_sub_pixels_;
    mutable std::vector<std::uint16_t> dsi_sub_pixels_u16_;
#if REGML_DSI
    // Fonts drawn much smaller than their size on the top screen: each glyph shrunk on its own
    // into a small atlas, drawn one texel per pixel (see draw_text).
    struct DsiSmallFont {
        std::uint32_t generation = 0;
        int font = -1;
        int qx = 0, qy = 0;
        int width = 0, height = 0;
        std::array<std::uint32_t, 256> cells{};
    };
    mutable std::vector<DsiSmallFont> dsi_small_fonts_;
    // What draw_text derived for the last small-font text: text writers draw one letter
    // per call, all with the same font and scale.
    struct DsiTextMemo {
        bool ok = false;
        std::uint32_t generation = 0;
        int font = -1, vw = 0, vh = 0;
        double sx = 0, sy = 0, view_sx = 0, view_sy = 0, scale = 0;
        std::size_t small_index = 0;
        std::uint64_t small_key = 0;
        double to_sx = 0, to_sy = 0;
        std::int64_t kx = 0, ky = 0, line_advance_fp = 0, v16_per_quarter_x = 0, v16_per_quarter_y = 0;
    };
    mutable DsiTextMemo dsi_text_memo_;
#endif
    struct RegionKeyHash {
        std::size_t operator()(const std::array<int, 5> &key) const noexcept {
            std::size_t hash = 0;
            for (const auto value : key)
                hash = (hash * 16777619U) ^ static_cast<std::size_t>(value);
            return hash;
        }
    };
    std::unordered_map<std::array<int, 5>, Page, RegionKeyHash> region_cache_;
    std::size_t region_cache_bytes_ = 0;
    const Page &region_pixels(const Region &region, int &source_x, int &source_y);
    const Page &region_pixels_now(const Region &region, int &source_x, int &source_y);
    std::vector<int> scaled_x_;
    std::vector<int> scaled_y_;
    struct ScaledRun {
        int offset, count, source_x;
        std::uint32_t rgba = 0;
    };
    std::vector<ScaledRun> scaled_runs_;
    [[nodiscard]] std::uint32_t find_region_index(std::size_t pointer) const noexcept;
    [[nodiscard]] const Region *find_region(std::size_t pointer) const noexcept;
    std::uint64_t image_cache_key(const Region &region) const noexcept;
    bool page_dimensions(int id, int &width, int &height);
#if REGML_WII
    bool ensure_wii_gpu_page(int page_id, std::uint64_t page_key, int &page_w, int &page_h);
#elif REGML_DSI
    bool ensure_dsi_gpu_page(int page_id, std::uint64_t page_key, int &page_w, int &page_h);
#if REGML_BLOCKSDS
    const std::uint16_t *dsi_battle_texels(const Region &r, int &w, int &h);
    bool draw_battle_region(const Region &r, int ox, int oy, double x, double y, double sx, double sy, double angle,
                            unsigned color, double alpha);
#endif
    bool read_dsi_texpack_region_rgb5a1(int page_id,
                                          int rx,
                                          int ry,
                                          int rw,
                                          int rh,
                                          std::vector<std::uint16_t> &out);
    // The region's RGB5A1 texels for a GPU texture; one too big to read in one piece keeps every
    // step-th texel of every step-th row (w and h say what was read).
    int dsi_failed_page_ = -1; // the page whose last read from the texpack failed
    bool dsi_animated_ = false; // draw_sprite is drawing one of many frames (see dsi_gpu_restore)
    bool read_dsi_gpu_region(const Region &r, std::vector<std::uint16_t> &out, int &w, int &h);
    bool read_dsi_texpack_region(int page_id,
                                 int rx,
                                 int ry,
                                 int rw,
                                 int rh,
                                 std::vector<std::uint32_t> &out);
#endif
    Page &load_page(int id);
    Page &load_page_now(int id);
    void release_scratch_page() noexcept;
    void release_scratch_region() noexcept;
    void release_page_pixels(int id, const Page &page) noexcept;
    void blit(Canvas &canvas,
              const Region &r,
              double x,
              double y,
              double sx,
              double sy,
              double angle,
              unsigned color,
              double alpha);
};
} // namespace regml
