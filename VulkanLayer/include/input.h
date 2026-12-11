#pragma once

#include "config.h"

#include <string>
#include <vector>

namespace igt {

struct InputActions {
    bool trigger_translate = false;  // G key (or "scan"): toggle auto-scan or trigger manual scan
    bool trigger_force_scan = false; // explicit "force_scan": bypass frame-diff
    bool trigger_toggle = false;     // H key (or "toggle"): toggle source text visibility
    bool trigger_clear = false;      // F9 key (or "clear"): clear feed & overlay
    bool trigger_mode = false;       // M key (or "mode"): cycle ImGuiFeed -> Both -> Overlay
    bool trigger_interact = false;   // F8 key (or "interact"): toggle ImGui mouse interaction
    bool set_auto_on = false;        // "auto" command
    bool set_auto_off = false;       // "pause" command

    bool mouse_valid = false;
    float mouse_x = 0.0f;
    float mouse_y = 0.0f;
    bool mouse_left = false;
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
    InputActions Poll(bool poll_mouse = false);

private:
    bool initialized_ = false;
    Config cfg_;

#ifdef _WIN32
    int translate_vk_ = 'G';
    int toggle_vk_ = 'H';
    int mode_vk_ = 'M';
    int interact_vk_ = 0x77; // VK_F8
    int clear_vk_ = 0x78;    // VK_F9
    bool prev_translate_down_ = false;
    bool prev_toggle_down_ = false;
    bool prev_mode_down_ = false;
    bool prev_interact_down_ = false;
    bool prev_clear_down_ = false;
#else
    void* x11_lib_ = nullptr;
    void* x11_display_ = nullptr;
    unsigned int translate_keycode_ = 0;
    unsigned int toggle_keycode_ = 0;
    unsigned int mode_keycode_ = 0;
    unsigned int interact_keycode_ = 0;
    unsigned int clear_keycode_ = 0;
    bool prev_translate_down_ = false;
    bool prev_toggle_down_ = false;
    bool prev_mode_down_ = false;
    bool prev_interact_down_ = false;
    bool prev_clear_down_ = false;

    int ctrl_sock_fd_ = -1;
    std::string ctrl_sock_path_;

    std::vector<int> evdev_fds_;
    unsigned short translate_evdev_code_ = 0;
    unsigned short toggle_evdev_code_ = 0;
    unsigned short mode_evdev_code_ = 0;
    unsigned short interact_evdev_code_ = 0;
    unsigned short clear_evdev_code_ = 0;
#endif
};

} // namespace igt
