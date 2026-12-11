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

extern "C" char __itcm_start[]; // linker script

namespace regml {
namespace {

constexpr std::uint32_t kBucketShift = 4; // 16 bytes per bucket: ~230 KB of RAM for the histogram
// Where the linker put ITCM: 0x01FF0000 with BlocksDS, not the 0x01FF8000 mirror devkitARM uses.
const std::uint32_t kItcmBase = reinterpret_cast<std::uint32_t>(__itcm_start);
constexpr std::uint32_t kItcmSize = 0x8000u;

std::uint16_t *g_text_hist = nullptr;
std::uint32_t g_text_base = 0;
std::uint32_t g_text_buckets = 0;
std::uint16_t g_itcm_hist[kItcmSize >> kBucketShift];
volatile std::uint32_t g_samples = 0;
volatile std::uint32_t g_bios_samples = 0; // BIOS halt or CP15 wait-for-interrupt, i.e. idle
volatile std::uint32_t g_other_samples = 0;

// Function table filled in after linking by tools/dsi_embed_symbols.py (it finds the magic in the
// .nds and writes sorted {start address, name offset} pairs plus the names). While it is still
// zero, the report falls back to raw code addresses.
constexpr std::uint32_t kSymCapacity = 4800;
constexpr std::uint32_t kSymNameBytes = 112 * 1024;
struct SymbolBlob {
    char magic[16];
    std::uint32_t count;
    std::uint32_t entries[kSymCapacity][2];
    char names[kSymNameBytes];
};
__attribute__((used, aligned(4))) const SymbolBlob g_symbols = {{'R', 'G', 'M', 'L', '_', 'S', 'Y', 'M', 'T',
                                                                'A', 'B', '_', 'v', '1', '_', '_'},
                                                               0,
                                                               {},
                                                               {}};

// Index of the function containing addr, or -1.
int symbol_index(std::uint32_t addr) {
    const volatile std::uint32_t *count_ptr = &g_symbols.count; // patched after linking
    const std::uint32_t count = *count_ptr;
    if (count == 0 || count > kSymCapacity) {
        return -1;
    }
    std::uint32_t lo = 0, hi = count;
    while (lo < hi) {
        const std::uint32_t mid = (lo + hi) / 2;
        const volatile std::uint32_t *e = g_symbols.entries[mid];
        if (e[0] <= addr) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo == 0 ? -1 : static_cast<int>(lo - 1);
}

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
    // cothread_sleep halts in CP15_WaitForInterrupt when every thread waits (VBlank, SD card
    // transfers on the ARM7): count that as idle rather than as code.
    if (pc - reinterpret_cast<std::uint32_t>(&CP15_WaitForInterrupt) < 16u) {
        ++g_bios_samples;
        return;
    }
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

// Prints the busiest code addresses of the last window on the console (to photograph and resolve
// with addr2line), then clears the histogram for the next window.
void dsi_profiler_report_and_reset() {
    constexpr int kTop = 8;
    std::uint32_t top_addr[kTop] = {};
    std::uint32_t top_count[kTop] = {};
    auto consider = [&](std::uint32_t addr, std::uint32_t count) {
        if (count <= top_count[kTop - 1]) {
            return;
        }
        int i = kTop - 1;
        while (i > 0 && top_count[i - 1] < count) {
            top_addr[i] = top_addr[i - 1];
            top_count[i] = top_count[i - 1];
            --i;
        }
        top_addr[i] = addr;
        top_count[i] = count;
    };
    const std::uint32_t total = g_samples ? g_samples : 1;
    bool printed = false;
    const volatile std::uint32_t *count_ptr = &g_symbols.count;
    const std::uint32_t sym_count = *count_ptr;
    if (sym_count != 0 && sym_count <= kSymCapacity) {
        // Per function: sum every 16-byte bucket into the function that contains it.
        auto *per_func = static_cast<std::uint32_t *>(std::calloc(sym_count, sizeof(std::uint32_t)));
        if (per_func) {
            auto add = [&](std::uint32_t addr, std::uint32_t count) {
                const int idx = symbol_index(addr);
                if (idx >= 0) {
                    per_func[idx] += count;
                }
            };
            for (std::uint32_t i = 0; i < g_text_buckets; ++i) {
                if (g_text_hist[i]) {
                    add(g_text_base + (i << kBucketShift), g_text_hist[i]);
                }
            }
            for (std::uint32_t i = 0; i < (kItcmSize >> kBucketShift); ++i) {
                if (g_itcm_hist[i]) {
                    add(kItcmBase + (i << kBucketShift), g_itcm_hist[i]);
                }
            }
            for (std::uint32_t i = 0; i < sym_count; ++i) {
                consider(i, per_func[i]);
            }
            std::free(per_func);
            std::printf("PERF idle=%lu%% n=%lu\n", static_cast<unsigned long>(g_bios_samples * 100u / total),
                        static_cast<unsigned long>(g_samples));
            for (int i = 0; i < kTop && top_count[i]; ++i) {
                const volatile std::uint32_t *e = g_symbols.entries[top_addr[i]];
                const std::uint32_t name_off = e[1];
                char name[27];
                std::uint32_t n = 0;
                for (; n < sizeof(name) - 1 && name_off + n < kSymNameBytes; ++n) {
                    const char c = *static_cast<const volatile char *>(&g_symbols.names[name_off + n]);
                    if (!c) {
                        break;
                    }
                    name[n] = c;
                }
                name[n] = '\0';
                std::printf("%2lu%% %s\n", static_cast<unsigned long>(top_count[i] * 100u / total), name);
                if (i < 3) {
                    // Hottest 64-byte block inside the function, to find the source line with -g.
                    const std::uint32_t start = e[0];
                    const std::uint32_t end =
                        top_addr[i] + 1 < sym_count
                            ? *static_cast<const volatile std::uint32_t *>(&g_symbols.entries[top_addr[i] + 1][0])
                            : start + 64;
                    std::uint32_t best_addr = 0, best = 0;
                    for (std::uint32_t block = start & ~63u; block < end; block += 64) {
                        std::uint32_t sum = 0;
                        for (std::uint32_t a = block; a < block + 64; a += (1u << kBucketShift)) {
                            if (a - g_text_base < (g_text_buckets << kBucketShift)) {
                                sum += g_text_hist[(a - g_text_base) >> kBucketShift];
                            }
                        }
                        if (sum > best) {
                            best = sum;
                            best_addr = block;
                        }
                    }
                    if (best) {
                        std::printf("    @%06lX %lu%%\n", static_cast<unsigned long>(best_addr & 0xFFFFFFu),
                                    static_cast<unsigned long>(best * 100u / total));
                    }
                }
            }
            printed = true;
        }
    }
    if (!printed) {
        // 64-byte blocks: one function usually spans a few, so the top list names distinct hot spots.
        constexpr std::uint32_t kBlock = 4;
        for (std::uint32_t i = 0; i < g_text_buckets; i += kBlock) {
            std::uint32_t sum = 0;
            for (std::uint32_t j = i; j < i + kBlock && j < g_text_buckets; ++j) {
                sum += g_text_hist[j];
            }
            if (sum) {
                consider(g_text_base + (i << kBucketShift), sum);
            }
        }
        for (std::uint32_t i = 0; i < (kItcmSize >> kBucketShift); i += kBlock) {
            std::uint32_t sum = 0;
            for (std::uint32_t j = i; j < i + kBlock; ++j) {
                sum += g_itcm_hist[j];
            }
            if (sum) {
                consider(kItcmBase + (i << kBucketShift), sum);
            }
        }
        std::printf("PERF idle=%lu%% n=%lu\n", static_cast<unsigned long>(g_bios_samples * 100u / total),
                    static_cast<unsigned long>(g_samples));
        for (int i = 0; i < kTop; i += 2) {
            std::printf("%08lX %2lu%%  %08lX %2lu%%\n", static_cast<unsigned long>(top_addr[i]),
                        static_cast<unsigned long>(top_count[i] * 100u / total),
                        static_cast<unsigned long>(top_addr[i + 1]),
                        static_cast<unsigned long>(top_count[i + 1] * 100u / total));
        }
    }
    std::fflush(stdout);
    for (std::uint32_t i = 0; i < g_text_buckets; ++i) {
        g_text_hist[i] = 0;
    }
    for (auto &c : g_itcm_hist) {
        c = 0;
    }
    g_samples = 0;
    g_bios_samples = 0;
    g_other_samples = 0;
}

} // namespace regml
#endif
