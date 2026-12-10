// Statistical CPU profiler for BlocksDS builds.
//
// Timer 1 interrupts ~1000 times per second; the handler reads the program counter that was
// interrupted (from the frame the BIOS and libnds' IRQ dispatcher leave on the IRQ-mode stack)
// and counts it in a histogram over the code. dsi_profiler_save() writes the non-zero buckets to a
// file that can be resolved to function names with the matching .elf.
#if REGML_DSI && REGML_BLOCKSDS
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <nds.h>

extern "C" char __text_start[];
extern "C" char __text_end[];

namespace regml {
namespace {

constexpr std::uint32_t kBucketShift = 2; // 4 bytes per bucket
constexpr std::uint32_t kItcmBase = 0x01FF8000u;
constexpr std::uint32_t kItcmSize = 0x8000u;

std::uint16_t *g_text_hist = nullptr;
std::uint32_t g_text_base = 0;
std::uint32_t g_text_buckets = 0;
std::uint16_t g_itcm_hist[kItcmSize >> kBucketShift];
volatile std::uint32_t g_samples = 0;
volatile std::uint32_t g_bios_samples = 0; // BIOS: mostly swiWaitForVBlank / halt, i.e. idle
volatile std::uint32_t g_other_samples = 0;

// Returns the IRQ-mode stack pointer. The handler runs in Undefined mode (see interruptDispatcher.s).
__attribute__((target("arm"), naked, noinline)) std::uint32_t irq_mode_sp() {
    __asm__ volatile("mrs r1, cpsr\n"
                     "msr cpsr_c, #0xD2\n" // IRQ mode, IRQ/FIQ disabled
                     "mov r0, sp\n"
                     "msr cpsr_c, r1\n"
                     "bx lr\n");
}

inline void bump(std::uint16_t &slot) {
    if (slot != 0xFFFFu) {
        ++slot;
    }
}

void sample() {
    // IRQ stack: [IRQ bit, spsr_irq, lr to BIOS] pushed by IntrMain, then the BIOS frame
    // [r0, r1, r2, r3, r12, lr_irq]; lr_irq = interrupted instruction + 4.
    const auto *frame = reinterpret_cast<const std::uint32_t *>(irq_mode_sp());
    const std::uint32_t pc = (frame[3 + 5] - 4u) & ~1u;
    ++g_samples;
    if (pc - g_text_base < (g_text_buckets << kBucketShift)) {
        bump(g_text_hist[(pc - g_text_base) >> kBucketShift]);
    } else if (pc - kItcmBase < kItcmSize) {
        bump(g_itcm_hist[(pc - kItcmBase) >> kBucketShift]);
    } else if (pc >= 0xFFFF0000u) {
        ++g_bios_samples;
    } else {
        ++g_other_samples;
    }
}

} // namespace

void dsi_profiler_start() {
    g_text_base = reinterpret_cast<std::uintptr_t>(__text_start) & ~3u;
    g_text_buckets = (reinterpret_cast<std::uintptr_t>(__text_end) - g_text_base + 3u) >> kBucketShift;
    g_text_hist = static_cast<std::uint16_t *>(std::calloc(g_text_buckets, sizeof(std::uint16_t)));
    if (!g_text_hist) {
        g_text_buckets = 0;
        return;
    }
    timerStart(1, ClockDivider_64, TIMER_FREQ_64(1000), sample);
}

std::uint32_t dsi_profiler_samples() {
    return g_samples;
}

// File format (little endian): "RPRF", text_base, bucket_shift, samples, bios, other, n_entries,
// then n_entries x {u32 address, u32 count}.
bool dsi_profiler_save(const char *path) {
    if (!g_text_hist) {
        return false;
    }
    FILE *f = std::fopen(path, "wb");
    if (!f) {
        return false;
    }
    std::uint32_t entries = 0;
    for (std::uint32_t i = 0; i < g_text_buckets; ++i) {
        entries += g_text_hist[i] != 0;
    }
    for (const std::uint16_t c : g_itcm_hist) {
        entries += c != 0;
    }
    const std::uint32_t header[7] = {0x46525052u, g_text_base, kBucketShift, g_samples,
                                     g_bios_samples, g_other_samples, entries};
    bool ok = std::fwrite(header, sizeof(header), 1, f) == 1;
    for (std::uint32_t i = 0; ok && i < g_text_buckets; ++i) {
        if (g_text_hist[i] != 0) {
            const std::uint32_t e[2] = {g_text_base + (i << kBucketShift), g_text_hist[i]};
            ok = std::fwrite(e, sizeof(e), 1, f) == 1;
        }
    }
    for (std::uint32_t i = 0; ok && i < (kItcmSize >> kBucketShift); ++i) {
        if (g_itcm_hist[i] != 0) {
            const std::uint32_t e[2] = {kItcmBase + (i << kBucketShift), g_itcm_hist[i]};
            ok = std::fwrite(e, sizeof(e), 1, f) == 1;
        }
    }
    ok = (std::fclose(f) == 0) && ok;
    return ok;
}

} // namespace regml
#endif
