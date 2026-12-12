// Runs the per-frame game logic on a stack in DTCM.
//
// The game runs on a cothread whose 512 KB stack lives in main RAM (see main.cpp). The ARM9 data
// cache is 4 KB, read-allocate only, so stack frames there keep missing: every push is a write
// miss and every pop after a few calls is a line fill. DTCM has no wait states and needs no cache.
//
// The frame step (GameSession::tick) therefore runs on the DTCM user stack area: BlocksDS puts the
// user stack at the top of DTCM, between the start of DTCM and the DTCM data area, and lets it grow
// down into the main RAM below DTCM, which the heap never uses. main() moves its own thread off that
// area (dsi_fast_stack_claim), so nothing else lives there. When a deep script call chain gets close
// to the start of DTCM, execute() moves the rest of the chain back onto the free part of the main
// RAM stack (dsi_fast_stack_spill). Library code that runs deeper than the margin (SD writes,
// exception unwinding) just continues below DTCM into that free main RAM, only slower.
#include "platform/dsi/fast_stack.hpp"

#if REGML_DSI && REGML_BLOCKSDS
#include <cstdint>

extern "C" char __dtcm_start[];

namespace regml {
namespace {

// Headroom kept below the deepest frame that may still run on the DTCM stack: one more script
// frame and a builtin frame.
constexpr std::uintptr_t kSpillMargin = 4 * 1024;
// Below DTCM the area only counts as "low" for this long; the spill stack is far lower in the heap.
constexpr std::uintptr_t kBelowDtcm = 256 * 1024;

std::uintptr_t fast_top = 0;
std::uintptr_t spill_top = 0;
bool on_fast_stack = false;

inline std::uintptr_t stack_pointer() {
    std::uintptr_t sp;
    asm volatile("mov %0, sp" : "=r"(sp));
    return sp;
}

} // namespace
} // namespace regml

extern "C" void regml_dsi_call_on_stack(void *stack_top, void (*function)(void *), void *argument);

namespace regml {

void dsi_fast_stack_claim(void (*function)(void *), void *argument, void *main_stack_top) {
    // Everything below main()'s frame, down to the start of DTCM, becomes the frame-step stack.
    fast_top = (stack_pointer() - 256) & ~std::uintptr_t{7};
    regml_dsi_call_on_stack(main_stack_top, function, argument);
}

void dsi_fast_stack_run(void (*function)(void *), void *argument) {
    if (on_fast_stack || fast_top == 0) {
        function(argument);
        return;
    }
    // Everything below the current frame of the main RAM stack is free while the frame step runs;
    // spilled call chains start there.
    spill_top = (stack_pointer() - 64) & ~std::uintptr_t{7};
    struct Restore {
        ~Restore() { on_fast_stack = false; }
    } restore;
    on_fast_stack = true;
    regml_dsi_call_on_stack(reinterpret_cast<void *>(fast_top), function, argument);
}

bool dsi_fast_stack_low() {
    if (!on_fast_stack)
        return false;
    const auto sp = stack_pointer();
    const auto base = reinterpret_cast<std::uintptr_t>(__dtcm_start);
    return sp < base + kSpillMargin && sp >= base - kBelowDtcm;
}

void dsi_fast_stack_spill(void (*function)(void *), void *argument) {
    regml_dsi_call_on_stack(reinterpret_cast<void *>(spill_top), function, argument);
}

} // namespace regml

// regml_dsi_call_on_stack(stack_top, function, argument): calls function(argument) with sp set to
// stack_top and restores sp afterwards. The unwind annotations (.movsp) let C++ exceptions thrown by
// function unwind back through the switch.
asm(R"(
    .pushsection .text.regml_dsi_call_on_stack, "ax", %progbits
    .balign 2
    .global regml_dsi_call_on_stack
    .type regml_dsi_call_on_stack, %function
    .thumb
    .thumb_func
regml_dsi_call_on_stack:
    .fnstart
    push {r4, lr}
    .save {r4, lr}
    mov r4, sp
    .movsp r4
    mov sp, r0
    mov r0, r2
    blx r1
    mov sp, r4
    pop {r4, pc}
    .fnend
    .size regml_dsi_call_on_stack, . - regml_dsi_call_on_stack
    .popsection
)");

// Exception unwinding finds a function's unwind entry by binary search over the .ARM.exidx table,
// which must be sorted by address. The linker sorts the table in output order, and the ITCM code
// (0x01FF0000, below the main RAM code) is placed after .text, so its entries end up at the end of
// the table and the search never finds them: an exception thrown through execute() (a script error,
// or RAM running out inside a script) ended in std::terminate. libgcc asks this optional hook for
// the table: answer with the sorted run that holds the address.
extern "C" char __exidx_start[];
extern "C" char __exidx_end[];
extern "C" std::uintptr_t __gnu_Unwind_Find_exidx(std::uintptr_t pc, int *nrec) {
    struct Run {
        const std::uint32_t *first;
        int count;
        std::uintptr_t lowest;
    };
    static Run runs[8];
    static int run_count = 0;
    const auto *table = reinterpret_cast<const std::uint32_t *>(__exidx_start);
    const int entries = static_cast<int>((__exidx_end - __exidx_start) / 8);
    auto function_of = [&](int index) {
        const std::uint32_t *entry = table + index * 2;
        const auto offset = static_cast<std::int32_t>(entry[0] << 1) >> 1;
        return reinterpret_cast<std::uintptr_t>(entry) + static_cast<std::uintptr_t>(offset);
    };
    if (run_count == 0) {
        // Split the table into runs that are each sorted. Too many runs (not expected) leaves the
        // rest of the table in the last one, as libgcc would search it.
        int start = 0;
        for (int i = 1; i <= entries; ++i) {
            if (i == entries || (function_of(i) < function_of(i - 1) && run_count < 7)) {
                runs[run_count++] = {table + start * 2, i - start, start < entries ? function_of(start) : 0};
                start = i;
            }
        }
    }
    // The run whose first function is the highest one at or below pc.
    const Run *best = nullptr;
    for (int i = 0; i < run_count; ++i)
        if (runs[i].count > 0 && runs[i].lowest <= pc && (!best || runs[i].lowest > best->lowest))
            best = &runs[i];
    if (!best) {
        *nrec = entries;
        return reinterpret_cast<std::uintptr_t>(table);
    }
    *nrec = best->count;
    return reinterpret_cast<std::uintptr_t>(best->first);
}
#endif
