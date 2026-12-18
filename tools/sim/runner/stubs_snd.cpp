// No-op DSi GPU/audio/window for the cache simulator build.
#include "platform/dsi/gpu.hpp"
#include "audio/dsi/output.hpp"
#include "platform/dsi/renderer.hpp"
#include <cstdint>
#include <cstdlib>
#include <span>
#include <malloc.h>
#include <cstdio>
#ifndef SNDLOG_ON
#define SNDLOG_ON 1
#endif
namespace regml {

}
namespace regml {
std::uint32_t dsi_free_heap_bytes();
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

// Sound hardware model: 16 channels, a one-shot frees its channel when its time is up.
extern "C" std::uint64_t sim_now_ticks(void);
static std::uint64_t g_busy_until[16];
static unsigned g_plays, g_kills, g_vols, g_freqs;
extern "C" {
void soundEnable(void) {}
int soundPlaySampleChannel(int, const void *data, int format, unsigned dataSize, unsigned short freq, unsigned char volume,
                           unsigned char pan, bool loop, unsigned short loopPoint) {
    const std::uint64_t now = sim_now_ticks();
    int ch = -1;
    for (int i = 0; i < 16; ++i) if (g_busy_until[i] <= now) { ch = i; break; }
    const std::uint64_t samples = format == 2 ? (dataSize - 4) * 2 : (format == 1 ? dataSize / 2 : dataSize);
    if (ch >= 0) g_busy_until[ch] = loop ? ~0ull : now + samples * 32728 / freq + 1;
    ++g_plays;
    if (SNDLOG_ON) std::printf("play %p fmt=%d bytes=%u freq=%u vol=%u loop=%d lp=%u -> ch %d\n", data, format, dataSize, freq, volume, (int)loop, loopPoint, ch);
    (void)pan;
    return ch;
}
void soundKill(int ch) { ++g_kills; if (ch >= 0 && ch < 16) g_busy_until[ch] = 0; if (SNDLOG_ON) std::printf("kill ch %d\n", ch); }
void soundSetVolume(int, unsigned char) { ++g_vols; }
void soundSetFreq(int, unsigned short) { ++g_freqs; }
void DC_FlushRange(const void *, unsigned) {}
unsigned sim_sound_stats(unsigned *k, unsigned *v, unsigned *f) { *k = g_kills; *v = g_vols; *f = g_freqs; return g_plays; }
}
namespace regml { std::uint64_t dsi_timer_ticks() noexcept { return sim_now_ticks(); } }
extern "C" {
struct PrintConsole;
void consoleClear(void) {}
void consoleSetWindow(PrintConsole *, int, int, int, int) {}
}
