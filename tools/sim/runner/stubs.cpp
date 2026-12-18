// No-op DSi GPU/audio/window for the cache simulator build.
#include "platform/dsi/gpu.hpp"
#include "audio/dsi/output.hpp"
#include "platform/dsi/renderer.hpp"
#include <cstdint>
#include <cstdlib>
#include <span>
namespace regml {
std::size_t g_dsi_stat_uploads, g_dsi_stat_disk_reads, g_dsi_stat_ram_hits;

void dsi_gpu_begin() {}
void dsi_gpu_flush() {}
void dsi_gpu_presented() {}
void dsi_gpu_circle(double, double, double, bool, std::uint32_t) {}
void dsi_gpu_box(double, double, double, double, std::uint32_t) {}
void dsi_gpu_box_batch_begin() {}
void dsi_gpu_box_batch_end() {}
void dsi_gpu_triangle(double, double, double, double, double, double, std::uint32_t) {}
bool dsi_gpu_cached_image(int, int, double, double, double, double, double, unsigned, double, std::uint64_t) { return true; }
bool dsi_gpu_cached_sub_image(double, double, double, double, float, float, float, float, unsigned, double, std::uint64_t, double) { return true; }
bool dsi_gpu_cached_quad_v16(std::uint64_t, int, int, int, int, bool, bool) { return true; }
bool dsi_gpu_has_cached_image(std::uint64_t) { return true; }
void dsi_gpu_preload_image(std::span<const std::uint32_t>, int, int, int, int, int, std::uint64_t) {}
void dsi_gpu_preload_rgb5a1(std::span<const std::uint16_t>, int, int, std::uint64_t) {}
void dsi_gpu_invalidate_cached_image(std::uint64_t) {}
std::uint32_t dsi_gpu_surface_pixel(std::uint32_t, int, int) { return 0; }
bool dsi_gpu_readback(int, int, std::span<std::uint32_t>) noexcept { return false; }
void dsi_gpu_image(std::span<const std::uint32_t>, int, int, int, int, int, double, double, double, double, double, unsigned, double, std::uint64_t) {}
void dsi_gpu_set_viewport(int, int) {}
void dsi_gpu_viewport(int &w, int &h) noexcept { w = 640; h = 480; }
void dsi_gpu_set_crop(int, int, int, int) {}
void dsi_gpu_crop(int &x, int &y, int &w, int &h) noexcept { x = y = w = h = 0; }
bool dsi_gpu_cached_glyphs_v16(std::uint64_t, std::span<const DsiGlyphQuad>, unsigned, double) { return false; }
void dsi_gpu_set_blend_enable(bool) {}
void dsi_gpu_set_blend_mode(int, int, int, int, int, int) {}
void dsi_gpu_set_alpha_test(bool, float) {}
void dsi_gpu_set_color_mask(bool, bool, bool, bool) {}
}
namespace regml {
std::uint32_t dsi_free_heap_bytes();
std::uint32_t dsi_free_heap_bytes() { return 8u << 20; }
void dsi_gpu_set_frame_number(std::size_t) {}
std::size_t dsi_gpu_flush_draw_calls() { return 0; }
std::size_t dsi_gpu_frame_draw_calls() { return 0; }
static std::uint32_t next_surface = 1;
std::uint32_t dsi_gpu_surface_create(int, int) { return next_surface++; }
void dsi_gpu_surface_destroy(std::uint32_t) {}
void dsi_gpu_surface_bind(std::uint32_t, int, int) {}
void dsi_gpu_surface_clear(std::uint32_t) {}
bool dsi_gpu_surface_draw(std::uint32_t, double, double, double, double, double, double, double, double, double, unsigned, double) { return true; }
struct DsiAudioOutput::Impl {};
DsiAudioOutput::DsiAudioOutput(GameSession &s, double) : session_(s) {}
DsiAudioOutput::~DsiAudioOutput() {}
void DsiAudioOutput::set_speed(double) noexcept {}
void DsiAudioOutput::pump() {}
DsiVideoWindow::DsiVideoWindow(bool, bool, bool, bool) { std::abort(); }
bool DsiVideoWindow::poll(double *) { std::abort(); }
bool DsiVideoWindow::poll_error_dismiss() { return true; }
void DsiVideoWindow::tick_game(GameSession &, const KeyboardState *, const KeyboardState *) { std::abort(); }
void DsiVideoWindow::present(const Canvas &) {}
GamepadState DsiVideoWindow::gamepad_state() { return {}; }
}
extern "C" {
struct PrintConsole;
void consoleClear(void) {}
void consoleSetWindow(PrintConsole *, int, int, int, int) {}
}
