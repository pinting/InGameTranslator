#pragma once

#include "config.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace igt {

enum class Hotkey { Translate, Toggle, Mode, Interact, Clear, Count };

struct InputActions {
    std::array<bool, static_cast<size_t>(Hotkey::Count)> pressed{};
    bool force_scan = false; // control socket "force_scan"
    bool auto_on = false;    // control socket "auto"
    bool auto_off = false;   // control socket "pause"

    bool mouse_valid = false;
    float mouse_x = 0.0f; // in surface (back buffer) pixels
    float mouse_y = 0.0f;
    bool mouse_left = false;

    bool operator[](Hotkey k) const { return pressed[static_cast<size_t>(k)]; }
};

struct PollRequest {
    bool mouse = false;
    void* window = nullptr;   // HWND on Windows (used for focus checks and mouse mapping)
    uint32_t surface_w = 0;   // back buffer size, to map window coordinates to surface pixels
    uint32_t surface_h = 0;
};

// Non-blocking hotkey / mouse / control-socket poller, called once per presented frame.
// Windows: GetAsyncKeyState (only while the game owns the foreground window).
// Linux:   X11 keymap (dlopen'ed), optional evdev, and a UNIX control socket for Wayland.
class InputController {
public:
    explicit InputController(const Config& cfg);
    ~InputController();

    InputController(const InputController&) = delete;
    InputController& operator=(const InputController&) = delete;

    InputActions Poll(const PollRequest& req);

private:
    static constexpr size_t kKeys = static_cast<size_t>(Hotkey::Count);
    std::array<bool, kKeys> was_down_{};

#ifdef _WIN32
    std::array<int, kKeys> vk_{};
#else
    void PollControlSocket(InputActions& out);
    static void HandleControlCommand(std::string_view cmd, InputActions& out);
    void PollEvdev(InputActions& out);

    void* x11_lib_ = nullptr;
    void* x11_display_ = nullptr;
    std::array<unsigned int, kKeys> x11_keycode_{};
    std::array<unsigned short, kKeys> evdev_code_{};
    std::vector<int> evdev_fds_;
    int ctrl_fd_ = -1;
    std::string ctrl_path_;
#endif
};

} // namespace igt
