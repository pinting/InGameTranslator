#include "input.h"

#include "logger.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace igt {

namespace {

std::string_view Trim(std::string_view s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string_view::npos) return {};
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

std::string Upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

// Returns 1..24 for "F1".."F24", 0 otherwise.
int FunctionKeyNumber(const std::string& upper) {
    if (upper.size() < 2 || upper.size() > 3 || upper[0] != 'F') return 0;
    const int n = std::atoi(upper.c_str() + 1);
    return (n >= 1 && n <= 24) ? n : 0;
}

} // namespace

#ifdef _WIN32

namespace {

int KeyNameToVk(const std::string& name) {
    const std::string u = Upper(name);
    if (u.size() == 1 && std::isalnum(static_cast<unsigned char>(u[0]))) return u[0];
    if (const int f = FunctionKeyNumber(u)) return VK_F1 + f - 1;
    if (u == "SPACE") return VK_SPACE;
    if (u == "INSERT") return VK_INSERT;
    if (u == "HOME") return VK_HOME;
    if (u == "END") return VK_END;
    if (u == "PAUSE") return VK_PAUSE;
    return 0;
}

bool GameHasFocus() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

} // namespace

InputController::InputController(const Config& cfg) {
    vk_ = KeyNameToVk(cfg.mode_key);
    IGT_LOG_INFO("Win32 hotkey: %s", cfg.mode_key.c_str());
}

InputController::~InputController() = default;

InputActions InputController::Poll() {
    InputActions out;
    const bool down = GameHasFocus() && vk_ && (GetAsyncKeyState(vk_) & 0x8000) != 0;
    out.cycle = down && !was_down_;
    was_down_ = down;
    return out;
}

#else // ------------------------------------------------------------------------------- Linux

namespace {

struct X11Api {
    void* (*OpenDisplay)(const char*) = nullptr;
    int (*CloseDisplay)(void*) = nullptr;
    unsigned long (*StringToKeysym)(const char*) = nullptr;
    unsigned char (*KeysymToKeycode)(void*, unsigned long) = nullptr;
    int (*QueryKeymap)(void*, char[32]) = nullptr;
};
X11Api g_x11;

template <typename Fn>
void LoadSym(void* lib, const char* name, Fn& out) {
    out = reinterpret_cast<Fn>(::dlsym(lib, name));
}

unsigned int ResolveX11Keycode(void* display, const std::string& name) {
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    for (const std::string& candidate : {name, lower, Upper(name)}) {
        if (const unsigned long sym = g_x11.StringToKeysym(candidate.c_str())) {
            if (const unsigned char kc = g_x11.KeysymToKeycode(display, sym)) return kc;
        }
    }
    return 0;
}

unsigned short KeyNameToEvdev(const std::string& name) {
    static const unsigned short kAlpha[26] = {KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I,
                                              KEY_J, KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R,
                                              KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z};
    static const unsigned short kFn[12] = {KEY_F1, KEY_F2, KEY_F3, KEY_F4,  KEY_F5,  KEY_F6,
                                           KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12};
    const std::string u = Upper(name);
    if (u.size() == 1 && u[0] >= 'A' && u[0] <= 'Z') return kAlpha[u[0] - 'A'];
    if (const int f = FunctionKeyNumber(u); f >= 1 && f <= 12) return kFn[f - 1];
    if (u == "INSERT") return KEY_INSERT;
    if (u == "HOME") return KEY_HOME;
    if (u == "END") return KEY_END;
    return 0;
}

} // namespace

InputController::InputController(const Config& cfg) {
    const char* display_name = std::getenv("DISPLAY");
    if (display_name && *display_name) {
        x11_lib_ = ::dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (x11_lib_) {
            LoadSym(x11_lib_, "XOpenDisplay", g_x11.OpenDisplay);
            LoadSym(x11_lib_, "XCloseDisplay", g_x11.CloseDisplay);
            LoadSym(x11_lib_, "XStringToKeysym", g_x11.StringToKeysym);
            LoadSym(x11_lib_, "XKeysymToKeycode", g_x11.KeysymToKeycode);
            LoadSym(x11_lib_, "XQueryKeymap", g_x11.QueryKeymap);
        }
        if (g_x11.OpenDisplay && g_x11.QueryKeymap && g_x11.StringToKeysym && g_x11.KeysymToKeycode) {
            x11_display_ = g_x11.OpenDisplay(nullptr);
        }
        if (x11_display_) {
            x11_keycode_ = ResolveX11Keycode(x11_display_, cfg.mode_key);
            IGT_LOG_INFO("X11 hotkey enabled on DISPLAY=%s", display_name);
        }
    }

    if (!cfg.control_socket.empty() && cfg.control_socket.size() < sizeof(sockaddr_un::sun_path)) {
        const int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, cfg.control_socket.c_str(), sizeof(addr.sun_path) - 1);
        ::unlink(cfg.control_socket.c_str());
        if (fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            ::chmod(cfg.control_socket.c_str(), 0666);
            ctrl_fd_ = fd;
            ctrl_path_ = cfg.control_socket;
            IGT_LOG_INFO("Control socket listening at %s", ctrl_path_.c_str());
        } else {
            IGT_LOG_WARN("Failed to bind control socket %s: %s", cfg.control_socket.c_str(), std::strerror(errno));
            if (fd >= 0) ::close(fd);
        }
    }

    if (cfg.allow_evdev) {
        evdev_code_ = KeyNameToEvdev(cfg.mode_key);
        if (DIR* dir = ::opendir("/dev/input")) {
            while (const dirent* ent = ::readdir(dir)) {
                if (std::strncmp(ent->d_name, "event", 5) != 0) continue;
                const std::string path = std::string("/dev/input/") + ent->d_name;
                const int efd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
                if (efd >= 0) evdev_fds_.push_back(efd);
            }
            ::closedir(dir);
        }
    }
}

InputController::~InputController() {
    if (x11_display_ && g_x11.CloseDisplay) g_x11.CloseDisplay(x11_display_);
    if (x11_lib_) ::dlclose(x11_lib_);
    if (ctrl_fd_ >= 0) ::close(ctrl_fd_);
    if (!ctrl_path_.empty()) ::unlink(ctrl_path_.c_str());
    for (int fd : evdev_fds_) ::close(fd);
}

InputActions InputController::Poll() {
    InputActions out;

    if (x11_display_) {
        char keys[32] = {};
        g_x11.QueryKeymap(x11_display_, keys);
        const unsigned int kc = x11_keycode_;
        const bool down = kc > 0 && kc < 256 && (keys[kc / 8] & (1 << (kc % 8))) != 0;
        out.cycle = down && !was_down_;
        was_down_ = down;
    }

    PollControlSocket(out);
    PollEvdev(out);
    return out;
}

void InputController::PollControlSocket(InputActions& out) {
    if (ctrl_fd_ < 0) return;
    char buf[256];
    ssize_t n = 0;
    while ((n = ::recv(ctrl_fd_, buf, sizeof(buf), 0)) > 0) {
        // One datagram may carry several commands separated by newlines or ';'.
        std::string_view rest(buf, static_cast<size_t>(n));
        while (!rest.empty()) {
            const size_t end = std::min(rest.find_first_of("\n;"), rest.size());
            HandleControlCommand(Trim(rest.substr(0, end)), out);
            rest.remove_prefix(std::min(end + 1, rest.size()));
        }
    }
}

void InputController::HandleControlCommand(std::string_view cmd, InputActions& out) {
    if (cmd.empty()) return;
    const std::string u = Upper(std::string(cmd));
    if (u == "MODE" || u == "M") out.cycle = true;
    else if (u == "CLEAR") out.clear = true;
    else if (u == "FORCE_SCAN" || u == "FORCE") out.force_scan = true;
    else if (u == "AUTO" || u == "RESUME") out.auto_on = true;
    else if (u == "PAUSE" || u == "STOP") out.auto_off = true;
    else IGT_LOG_WARN("Unknown control command '%s'", u.c_str());
}

void InputController::PollEvdev(InputActions& out) {
    input_event ev{};
    for (int fd : evdev_fds_) {
        while (::read(fd, &ev, sizeof(ev)) == static_cast<ssize_t>(sizeof(ev))) {
            if (ev.type != EV_KEY || ev.value != 1) continue;
            if (evdev_code_ && ev.code == evdev_code_) out.cycle = true;
        }
    }
}

#endif

} // namespace igt
