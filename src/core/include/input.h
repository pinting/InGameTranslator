#pragma once

#include "config.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace igt {

struct InputActions {
    bool cycle = false;      // M: next corner / GUI mode
    bool clear = false;      // control socket "clear"
    bool force_scan = false; // control socket "force_scan"
    bool auto_on = false;    // control socket "auto"
    bool auto_off = false;   // control socket "pause"
};

// Non-blocking hotkey / control-socket poller, called once per presented frame.
// Windows: GetAsyncKeyState (only while the game owns the foreground window).
// Linux:   X11 keymap (dlopen'ed), optional evdev, and a UNIX control socket for Wayland.
class InputController {
public:
    explicit InputController(const Config& cfg);
    ~InputController();

    InputController(const InputController&) = delete;
    InputController& operator=(const InputController&) = delete;

    InputActions Poll();

private:
    bool was_down_ = false;

#ifdef _WIN32
    int vk_ = 0;
#else
    void PollControlSocket(InputActions& out);
    static void HandleControlCommand(std::string_view cmd, InputActions& out);
    void PollEvdev(InputActions& out);

    void* x11_lib_ = nullptr;
    void* x11_display_ = nullptr;
    unsigned int x11_keycode_ = 0;
    unsigned short evdev_code_ = 0;
    std::vector<int> evdev_fds_;
    int ctrl_fd_ = -1;
    std::string ctrl_path_;
#endif
};

} // namespace igt
