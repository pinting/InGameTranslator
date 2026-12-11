#pragma once

#include "config.h"

#include <string>
#include <vector>

namespace igt {

struct InputActions {
    bool trigger_translate = false; // G key (or "scan" command): capture or clear
    bool trigger_toggle = false;    // H key (or "toggle" command): switch source/translation
    bool trigger_clear = false;     // explicit "clear" command
};

class InputController {
public:
    InputController();
    ~InputController();

    InputController(const InputController&) = delete;
    InputController& operator=(const InputController&) = delete;

    void Init(const Config& cfg);
    void Shutdown();

    // Non-blocking poll called once per presented frame.
    InputActions Poll();

private:
    bool initialized_ = false;
    Config cfg_;

#ifdef _WIN32
    int translate_vk_ = 'G';
    int toggle_vk_ = 'H';
    bool prev_translate_down_ = false;
    bool prev_toggle_down_ = false;
#else
    // Dynamically loaded X11 (no hard libX11.so link dependency)
    void* x11_lib_ = nullptr;
    void* x11_display_ = nullptr;
    unsigned int translate_keycode_ = 0;
    unsigned int toggle_keycode_ = 0;
    bool prev_translate_down_ = false;
    bool prev_toggle_down_ = false;

    // Unix datagram control socket (works on Wayland, X11, and headless)
    int ctrl_sock_fd_ = -1;
    std::string ctrl_sock_path_;

    // Optional evdev keyboard file descriptors (for pure Wayland if user has permission)
    std::vector<int> evdev_fds_;
    unsigned short translate_evdev_code_ = 0;
    unsigned short toggle_evdev_code_ = 0;
#endif
};

} // namespace igt
