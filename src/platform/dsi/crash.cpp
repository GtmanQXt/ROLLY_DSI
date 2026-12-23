// Crash screen for BlocksDS builds: like libnds' guru meditation, but it keeps the runner's log on the
// bottom screen and shows on the top screen the registers, free memory and the likely call chain
// (code addresses found on the stack), which can be resolved with addr2line against the .elf.
#if REGML_DSI && REGML_BLOCKSDS
#include <cstdint>
#include <malloc.h>
#include <nds.h>

extern "C" char __text_start[];
extern "C" char __text_end[];

namespace regml {
namespace {

PrintConsole g_crash_console;

__attribute__((target("arm"), noinline)) std::uint32_t read_cpsr() {
    std::uint32_t v;
    __asm__ volatile("mrs %0, cpsr" : "=r"(v));
    return v;
}

void put(const char *s) {
    consolePrintString(s);
}

void hex(const char *label, std::uint32_t value) {
    static const char digits[] = "0123456789ABCDEF";
    char buf[9];
    for (int i = 0; i < 8; ++i)
        buf[i] = digits[(value >> (28 - i * 4)) & 0xF];
    buf[8] = '\0';
    put(label);
    put(buf);
}

std::uint32_t free_heap_bytes() {
    const struct mallinfo mi = mallinfo();
    const auto untouched = reinterpret_cast<std::uintptr_t>(getHeapLimit()) -
                           reinterpret_cast<std::uintptr_t>(getHeapEnd());
    return static_cast<std::uint32_t>(untouched + static_cast<std::uintptr_t>(mi.fordblks));
}

bool is_code(std::uint32_t addr) {
    const auto a = addr & ~1u;
    return a >= reinterpret_cast<std::uintptr_t>(__text_start) && a < reinterpret_cast<std::uintptr_t>(__text_end);
}

[[noreturn]] void crash_handler() {
    REG_IME = 0;
    const std::uint32_t mode = read_cpsr() & CPSR_MODE_MASK;
    const bool thumb = (*(EXCEPTION_STACK_TOP - 3) & CPSR_FLAG_T) != 0;
    const char *what = mode == CPSR_MODE_ABORT       ? "DATA ABORT"
                       : mode == CPSR_MODE_UNDEFINED ? "UNDEFINED INSTRUCTION"
                                                     : "UNKNOWN EXCEPTION";
    const std::uint32_t pc = static_cast<std::uint32_t>(exceptionRegisters[15]) -
                             (mode == CPSR_MODE_ABORT ? 8u : (thumb ? 2u : 4u));
    const std::uint32_t sp = static_cast<std::uint32_t>(exceptionRegisters[13]);

    // Top screen becomes a text console; the bottom one keeps the runner's log (last stage, room...).
    videoSetMode(MODE_0_2D);
    vramSetBankA(VRAM_A_MAIN_BG);
    consoleInit(&g_crash_console, 0, BgType_Text4bpp, BgSize_T_256x256, 31, 0, true, true);
    consoleSelect(&g_crash_console);
    BG_PALETTE[0] = RGB15(12, 0, 0);
    BG_PALETTE[255] = RGB15(31, 31, 31);

    put("ROLLY DSi - ");
    put(what);
    put(thumb ? " (thumb)\n" : " (arm)\n");
    put(isDSiMode() ? "Modo DSi" : "Modo DS");
    hex("  libre: ", free_heap_bytes());
    put("\n");
    hex("pc ", pc);
    hex(" lr ", static_cast<std::uint32_t>(exceptionRegisters[14]));
    put("\n");
    hex("sp ", sp);
    put("\n");
    for (int i = 0; i <= 12; i += 2) {
        hex(i < 10 ? "r0" : "r", static_cast<std::uint32_t>(i) & (i < 10 ? 0xF : 0xFF));
        hex(" ", static_cast<std::uint32_t>(exceptionRegisters[i]));
        if (i < 12) {
            hex(i + 1 < 10 ? " r0" : " r", static_cast<std::uint32_t>(i + 1));
            hex(" ", static_cast<std::uint32_t>(exceptionRegisters[i + 1]));
        }
        put("\n");
    }
    put("Pila (codigo):\n");
    int found = 0;
    if ((sp & 3u) == 0 && sp >= 0x02000000u && sp < 0x03000000u) {
        const auto *stack = reinterpret_cast<const std::uint32_t *>(sp);
        for (int i = 0; i < 1024 && found < 18 && sp + i * 4u < 0x03000000u; ++i) {
            if (is_code(stack[i])) {
                hex("", stack[i]);
                put((++found % 3) == 0 ? "\n" : " ");
            }
        }
    }
    put("\n\nSaca foto de las 2 pantallas");
    while (true) {
    }
}

} // namespace

std::uint32_t dsi_free_heap_bytes() {
    return free_heap_bytes();
}

void dsi_install_crash_handler() {
    setExceptionHandler(crash_handler);
}

} // namespace regml
#endif
