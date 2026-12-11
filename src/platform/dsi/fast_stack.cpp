// Runs the per-frame game logic on a stack in DTCM.
//
// The game runs on a cothread whose 512 KB stack lives in main RAM (see main.cpp). The ARM9 data
// cache is 4 KB, read-allocate only, so stack frames there keep missing: every push is a write
// miss and every pop after a few calls is a line fill. DTCM has no wait states and needs no cache.
// The frame step (GameSession::tick) therefore runs on a stack carved out of DTCM. When a deep
// script call chain gets close to the end of that stack, execute() moves the rest of the chain back
// onto the free part of the main RAM stack (dsi_fast_stack_spill), so depth is never limited by the
// small DTCM.
#include "platform/dsi/fast_stack.hpp"

#if REGML_DSI && REGML_BLOCKSDS
#include <cstdint>

namespace regml {
namespace {

// The DTCM data area (__dtcm_data_size in Makefile.blocksds) has to hold this array plus the other
// .sbss variables; Makefile.blocksds checks that after linking.
constexpr std::size_t kFastStackBytes = 11 * 1024;
// Headroom kept below the deepest frame that may still run on the DTCM stack: one more script
// frame, a builtin frame and whatever library code (SD reads, printf, exception unwinding) runs
// under it.
constexpr std::size_t kSpillMargin = 4 * 1024;

alignas(8) __attribute__((section(".sbss.regml_fast_stack"))) unsigned char fast_stack[kFastStackBytes];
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

void dsi_fast_stack_run(void (*function)(void *), void *argument) {
    if (on_fast_stack) {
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
    regml_dsi_call_on_stack(fast_stack + kFastStackBytes, function, argument);
}

bool dsi_fast_stack_low() {
    if (!on_fast_stack)
        return false;
    const auto sp = stack_pointer();
    const auto base = reinterpret_cast<std::uintptr_t>(fast_stack);
    return sp >= base && sp < base + kSpillMargin;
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
#endif
