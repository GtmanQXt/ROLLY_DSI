#include "renderer.hpp"
#include "game.hpp"
#include "gpu.hpp"
#include "fast_stack.hpp"
#include "subtext.hpp"

#if REGML_DSI
#include <algorithm>
#include <array>
#if !REGML_BLOCKSDS
#include <calico/system/tick.h>
#endif
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <nds.h>

namespace regml {
#if REGML_BLOCKSDS
bool dsi_profiler_save(const char *path);
std::uint32_t dsi_profiler_samples();
void dsi_profiler_report_and_reset();
extern std::string g_dsi_profile_path;
#endif
namespace {

#if REGML_BLOCKSDS
inline bool pmMainLoop() noexcept { return true; }
#endif


constexpr std::size_t kKeyLeft = 37;
constexpr std::size_t kKeyUp = 38;
constexpr std::size_t kKeyRight = 39;
constexpr std::size_t kKeyDown = 40;
constexpr std::size_t kKeyConfirm = 'Z';
constexpr std::size_t kKeyCancel = 'X';
constexpr std::size_t kKeyMenu = 'C';
constexpr std::size_t kKeyEnter = 13;
constexpr std::size_t kKeyShift = 16;
constexpr std::size_t kKeyCtrl = 17;

constexpr std::size_t kMappedKeys[10] = {
    kKeyLeft, kKeyUp, kKeyRight, kKeyDown, kKeyConfirm, kKeyCancel, kKeyMenu, kKeyEnter, kKeyShift, kKeyCtrl,
};

void sync_dsi_input(std::uint32_t k,
                    KeyboardState &held,
                    KeyboardState &pressed,
                    KeyboardState &previous,
                    GamepadState &gamepad_state,
                    std::array<bool, 16> &gamepad_previous,
                    bool record_pressed) noexcept {
    const bool left = (k & KEY_LEFT) != 0u;
    const bool up = (k & KEY_UP) != 0u;
    const bool right = (k & KEY_RIGHT) != 0u;
    const bool down = (k & KEY_DOWN) != 0u;
    const bool a = (k & KEY_A) != 0u;
    const bool b = (k & KEY_B) != 0u;
    const bool xy = (k & (KEY_X | KEY_Y)) != 0u;
    const bool start = (k & KEY_START) != 0u;
    const bool select = (k & KEY_SELECT) != 0u;

    held[kKeyLeft] = left;
    held[kKeyUp] = up;
    held[kKeyRight] = right;
    held[kKeyDown] = down;
    held[kKeyConfirm] = a;
    held[kKeyCancel] = b;
    held[kKeyMenu] = xy;
    held[kKeyEnter] = a || start;
    held[kKeyShift] = b || select;
    held[kKeyCtrl] = xy;

    for (const std::size_t key : kMappedKeys) {
        const bool is_held = held[key];
        if (record_pressed) {
            pressed[key] = pressed[key] || (is_held && !previous[key]);
        }
        previous[key] = is_held;
    }

    const std::array<bool, 16> next_buttons = {
        a,
        b,
        (k & KEY_X) != 0u,
        (k & KEY_Y) != 0u,
        (k & KEY_L) != 0u,
        (k & KEY_R) != 0u,
        false,
        false,
        select,
        start,
        false,
        false,
        up,
        down,
        left,
        right,
    };

    gamepad_state.connected = true;
    for (std::size_t i = 0; i < gamepad_state.buttons.size(); ++i) {
        gamepad_state.buttons[i] = next_buttons[i];
        if (record_pressed) {
            gamepad_state.pressed[i] = gamepad_state.pressed[i] || (next_buttons[i] && !gamepad_previous[i]);
        }
        gamepad_previous[i] = next_buttons[i];
    }
    gamepad_state.axes = {
        left ? -1.0 : (right ? 1.0 : 0.0),
        up ? -1.0 : (down ? 1.0 : 0.0),
        0.0,
        0.0,
    };
}

} // namespace

DsiVideoWindow::DsiVideoWindow(bool hidden, bool escape_quits, bool speed_controls, bool opengl)
    : speed_controls_(speed_controls) {
    (void)hidden;
    (void)escape_quits;
    (void)opengl;
    dsi_gpu_begin();
    // Baseline currently held keys so held launch buttons do not fire pressed edges on frame 0.
    scanKeys();
    sync_dsi_input(keysHeld(), held_, pressed_, previous_, gamepad_state_, gamepad_previous_, false);
    TIMER0_DATA = 0;
    TIMER0_CR = TIMER_ENABLE | TIMER_DIV_1024;
    frame_start_ticks_ = TIMER0_DATA;
}

bool DsiVideoWindow::poll(double *speed_multiplier) {
    if (!pmMainLoop()) {
        return false;
    }
    scanKeys();
    const std::uint32_t down_keys = keysDown();
    if (speed_multiplier) {
        if (speed_controls_) {
            if ((down_keys & KEY_L) != 0u) {
                *speed_multiplier = std::clamp(*speed_multiplier * 0.5, 0.25, 16.0);
                std::printf("Speed: %.2fx\n", *speed_multiplier);
                std::fflush(stdout);
            } else if ((down_keys & KEY_R) != 0u) {
                *speed_multiplier = std::clamp(*speed_multiplier * 2.0, 0.25, 16.0);
                std::printf("Speed: %.2fx\n", *speed_multiplier);
                std::fflush(stdout);
            }
        }
        speed_multiplier_ = *speed_multiplier;
    }
    sync_dsi_input(keysHeld(), held_, pressed_, previous_, gamepad_state_, gamepad_previous_, true);

    return true;
}

bool DsiVideoWindow::poll_error_dismiss() {
    speed_multiplier_ = 1.0;
    if (!poll()) {
        return true;
    }
    const auto pressed = take_pressed();
    const auto gamepad = take_gamepad();
    return std::any_of(pressed.begin(), pressed.end(), [](bool key) { return key; }) ||
           std::any_of(gamepad.pressed.begin(), gamepad.pressed.end(), [](bool btn) { return btn; });
}

void DsiVideoWindow::tick_game(GameSession &session,
                               const KeyboardState *replay,
                               const KeyboardState *replay_pressed) {
    dsi_gpu_begin();
    target_fps_ = std::max(1.0, session.speed());
    session.canvas().gpu_target(true);
    session.set_gamepad_state(take_gamepad());
    // The touch screen is the mouse: the bottom screen maps 1:1 onto the game
    // picture on the top screen. Without touch the pointer stays where it was.
    if ((keysHeld() & KEY_TOUCH) != 0u) {
        touchPosition touch;
        touchRead(&touch);
        const auto &canvas = session.canvas();
        touch_x_ = touch.px * static_cast<double>(canvas.logical_width()) / 256.0;
        touch_y_ = touch.py * static_cast<double>(canvas.logical_height()) / 192.0;
        touching_ = true;
    } else {
        touching_ = false;
    }
    session.set_mouse_state(touch_x_, touch_y_, touching_ ? 1U : 0U);
    const auto pressed = take_pressed();
    struct TickCall {
        GameSession &session;
        KeyboardState held;
        KeyboardState pressed;
    } call{session, replay ? *replay : held_, replay ? (replay_pressed ? *replay_pressed : KeyboardState{}) : pressed};
#if REGML_BLOCKSDS
    dsi_fast_stack_run(
        [](void *data) {
            auto &tick = *static_cast<TickCall *>(data);
            tick.session.tick(tick.held, tick.pressed);
        },
        &call);
#else
    call.session.tick(call.held, call.pressed);
#endif
}

void DsiVideoWindow::present(const Canvas &canvas) {
    (void)canvas;
    dsi_gpu_flush();
    {
        // The geometry engine finishes this frame's list before the counts are read.
        while (GFX_STATUS & BIT(27)) {
        }
        g_dsi_stat_max_polys = std::max<std::size_t>(g_dsi_stat_max_polys, GFX_POLYGON_RAM_USAGE);
        g_dsi_stat_max_verts = std::max<std::size_t>(g_dsi_stat_max_verts, GFX_VERTEX_RAM_USAGE);
        // How the previous frame's drawing went (the engine draws a list during the next frame).
        g_dsi_stat_min_lines = std::min<std::size_t>(g_dsi_stat_min_lines, GFX_RDLINES_COUNT & 0x3f);
    }
    glFlush(GL_TRANS_MANUALSORT);
    // When the frame already took longer than its time slot, do not also sleep until VBlank:
    // the buffer swap still happens at the next VBlank, and the geometry engine stalls the
    // first draw of the next frame until then, so the CPU can run the game logic meanwhile.
    // That saves half a VBlank (~8 ms) per frame on average while the game runs below speed.
    {
        const double hz = std::max(1.0, target_fps_ * std::max(1.0, speed_multiplier_));
        const double slot_ms = 1000.0 / hz;
#if REGML_BLOCKSDS
        // In a battle's attacks a late game catches up: steps that skip a picture (dsi_battle_skip)
        // do not wait while it is behind, up to 40 ms (a file's read is not made up for).
        const auto now = static_cast<std::uint16_t>(TIMER0_DATA - static_cast<std::uint16_t>(frame_start_ticks_));
        const int behind = dsi_frame_late + static_cast<int>(now) - static_cast<int>(slot_ms * 32.7285);
        if (dsi_battle_on() && dsi_frame_late > 0 && behind >= 0) {
            dsi_frame_late = std::min(behind, 1309);
            frame_start_ticks_ = TIMER0_DATA;
            dsi_gpu_presented();
            return;
        }
        dsi_frame_late = dsi_battle_on() ? std::clamp(behind, 0, 1309) : 0;
#endif
        const std::uint16_t elapsed = static_cast<std::uint16_t>(TIMER0_DATA - static_cast<std::uint16_t>(frame_start_ticks_));
        if (static_cast<double>(elapsed) < slot_ms * 32.7285) {
            swiWaitForVBlank();
        }
    }
    if (speed_multiplier_ <= 1.0) {
        const double hz = std::max(1.0, target_fps_ * speed_multiplier_);
        const int target_vblanks = std::clamp(static_cast<int>(60.0 / hz + 0.5), 1, 4);
        if (target_vblanks > 1) {
            const double target_ms = std::max(0.0, (1000.0 / hz) - 2.0);
            const std::uint16_t target_ticks = static_cast<std::uint16_t>(target_ms * 32.7285);
            const std::uint16_t start_timer = static_cast<std::uint16_t>(frame_start_ticks_);
            for (int vblanks = 1; vblanks < target_vblanks; ++vblanks) {
                const std::uint16_t elapsed = static_cast<std::uint16_t>(TIMER0_DATA - start_timer);
                if (elapsed >= target_ticks) {
                    break;
                }
                swiWaitForVBlank();
            }
        }
    }
    frame_start_ticks_ = TIMER0_DATA;
    dsi_gpu_presented();
#if REGML_BLOCKSDS
    // Every ~20 s of CPU time (profiler samples run at 1 kHz): save the histogram, then print and reset it.
    if (!g_dsi_profile_path.empty() && dsi_profiler_samples() >= 20000u) {
        const bool saved = dsi_profiler_save(g_dsi_profile_path.c_str());
        if (!saved) {
            std::printf("Perfil: ERROR al guardar\n");
        }
        dsi_profiler_report_and_reset();
    }
#endif
}

GamepadState DsiVideoWindow::gamepad_state() {
    return take_gamepad();
}

KeyboardState DsiVideoWindow::take_pressed() noexcept {
    KeyboardState result{};
    for (const std::size_t key : kMappedKeys) {
        result[key] = pressed_[key];
        pressed_[key] = false;
    }
    return result;
}

GamepadState DsiVideoWindow::take_gamepad() noexcept {
    GamepadState result = gamepad_state_;
    gamepad_state_.pressed.fill(false);
    return result;
}

} // namespace regml
#endif
