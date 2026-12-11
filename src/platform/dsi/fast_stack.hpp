#pragma once

#if REGML_DSI && REGML_BLOCKSDS
namespace regml {
// Runs function(argument) on the DTCM stack (directly if already on it).
void dsi_fast_stack_run(void (*function)(void *), void *argument);
// True when running on the DTCM stack and close to its end.
bool dsi_fast_stack_low();
// Runs function(argument) on the free part of the main RAM stack; only valid while
// dsi_fast_stack_low() is true.
void dsi_fast_stack_spill(void (*function)(void *), void *argument);
} // namespace regml
#endif
