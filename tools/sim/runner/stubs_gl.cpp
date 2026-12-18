// No-op DSi GPU/audio/window for the cache simulator build.
#include "platform/dsi/gpu.hpp"
#include "audio/dsi/output.hpp"
#include "platform/dsi/renderer.hpp"
#include <cstdint>
#include <cstdlib>
#include <span>
#include <malloc.h>
#include <cstdio>
namespace regml {

}
namespace regml {
std::uint32_t dsi_free_heap_bytes();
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

extern "C" std::size_t sim_heap_remaining(void);
namespace regml { std::uint32_t dsi_free_heap_bytes() { struct mallinfo m = mallinfo(); return (std::uint32_t)(m.fordblks + sim_heap_remaining()); } }
extern "C" {
void CP15_CleanAndFlushDCacheRange(const void *, unsigned) {}
void swiWaitForVBlank(void) {}
void powerOn(unsigned) {}
void powerOff(unsigned) {}
void __sassert(const char *f, int l, const char *c, const char *m) { std::printf("SASSERT %s:%d %s %s\n", f, l, c, m); std::fflush(stdout); std::abort(); }
int cosLerp(int) { std::abort(); }
int sinLerp(int) { std::abort(); }
int tanLerp(int) { std::abort(); }
void crossf32(int *, int *, int *) { std::abort(); }
void normalizef32(int *) { std::abort(); }
void dmaSetParams(unsigned char, const void *, void *, unsigned) { std::abort(); }
unsigned vramSetBanks_EFG(int, int, int) { return 0; }
}
extern "C" {
struct PrintConsole;
void consoleClear(void) {}
void consoleSetWindow(PrintConsole *, int, int, int, int) {}
}
