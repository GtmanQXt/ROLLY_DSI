// Emergency memory reserve for BlocksDS builds.
//
// The DSi has 16 MB and Undertale leaves 1-3 MB of it free, in pieces. When an allocation does
// not fit, operator new calls the new-handler below before it gives up: the handler frees a block
// kept aside at start-up, so that allocation (and the next few) succeed instead of ending the
// game. At the start of the next frame the game sees the reserve is gone, drops every cache that
// only saves reads from the SD card (decoded scripts, picture and texture caches, collision
// routes); the reserve is taken again once there is room for it. While it is held, the only cost
// is one test a frame.
#if REGML_DSI && REGML_BLOCKSDS
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>

namespace regml {
std::uint32_t dsi_free_heap_bytes();
namespace {

constexpr std::size_t kReserveBytes = 384u * 1024u;
// The reserve is only taken back when this much would still be free besides it, so a scene that
// needs the RAM does not free and retake it every frame.
constexpr std::size_t kRearmSpareBytes = 512u * 1024u;
void *g_reserve = nullptr;
bool g_tripped = false;
unsigned g_trips = 0, g_poll = 0;

void out_of_memory_handler() {
    if (!g_reserve)
        throw std::bad_alloc(); // the caller's own recovery takes over
    std::free(g_reserve);
    g_reserve = nullptr;
    g_tripped = true;
    ++g_trips;
    // returning makes operator new try again
}

} // namespace

void dsi_memory_guard_install() {
    if (!g_reserve)
        g_reserve = std::malloc(kReserveBytes);
    std::set_new_handler(out_of_memory_handler);
}

bool dsi_memory_guard_tripped() noexcept {
    return g_tripped;
}

void dsi_memory_guard_flushed() noexcept {
    g_tripped = false;
    g_poll = 0;
    std::printf("Poca RAM: caches liberadas (%u)\n", g_trips);
}

// Once a frame (also counts frames for g_dsi_frame_epoch). Free while the reserve is held; without it, every 32nd frame looks whether there
// is room to take it again (mallinfo walks the heap, so not every frame).
std::uint32_t g_dsi_frame_epoch = 0;

void dsi_memory_guard_poll() noexcept {
    ++g_dsi_frame_epoch;
    if (g_reserve || (++g_poll & 31u) != 0)
        return;
    if (dsi_free_heap_bytes() >= kReserveBytes + kRearmSpareBytes)
        g_reserve = std::malloc(kReserveBytes);
}

namespace {
std::uint32_t s_heap_seen = 0, s_heap_epoch = 0;
bool s_heap_known = false;
} // namespace

// The free heap as last looked at, less what its askers took since (dsi_heap_taken), while that
// is under `frames` old: the walk of a fragmented heap costs 10 ms and more. For caches that can
// do without; running out still drops them (above).
std::uint32_t dsi_free_heap_recent(std::uint32_t frames) {
    if (!s_heap_known || g_dsi_frame_epoch - s_heap_epoch >= frames) {
        s_heap_seen = dsi_free_heap_bytes();
        s_heap_epoch = g_dsi_frame_epoch;
        s_heap_known = true;
    }
    return s_heap_seen;
}
void dsi_heap_taken(std::size_t bytes) noexcept {
    s_heap_seen = s_heap_seen > bytes ? s_heap_seen - static_cast<std::uint32_t>(bytes) : 0;
}

} // namespace regml
#endif
