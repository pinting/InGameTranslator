// Entry point shared by d3d9.dll, d3d10.dll, d3d11.dll and d3d12.dll.
//
// Each proxy forwards all of its exports to the real System32 DLL (proxies/exports/*.txt), then installs
// hooks from a worker thread: D3D9 Present/Reset for d3d9.dll, DXGI Present/ResizeBuffers for the
// others (the DXGI detour serves D3D10, D3D11 and D3D12 alike). When several proxies are loaded
// into one process, a per-process named mutex lets only the first one hook each API family.

#include "d3d.h"

#include "logger.h"


#include <cstdio>
#include <cstring>
#include <cwctype>
#include <string>
#include <vector>

namespace igt::dx {

namespace {

HMODULE g_module = nullptr;
HANDLE g_family_guard = nullptr;
DWORD g_start_ticks = 0;
bool g_minhook_ready = false;

std::wstring ModulePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(g_module, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return {};
        if (n < path.size()) return path.substr(0, n);
        path.resize(path.size() * 2);
    }
}

std::wstring ModuleStem() {
    std::wstring path = ModulePath();
    path = path.substr(path.find_last_of(L"\\/") + 1);
    path = path.substr(0, path.find_last_of(L'.'));
    for (wchar_t& c : path) c = static_cast<wchar_t>(std::towlower(c));
    return path;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n > 0 ? n - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

// Only one proxy per process may hook a family ("d3d9" or "dxgi").
bool ClaimFamily(const wchar_t* family) {
    const std::wstring name =
        L"Local\\InGameTranslator-" + std::to_wstring(GetCurrentProcessId()) + L"-" + family;
    g_family_guard = CreateMutexW(nullptr, FALSE, name.c_str());
    if (g_family_guard && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(g_family_guard);
        g_family_guard = nullptr;
    }
    return g_family_guard != nullptr;
}

DWORD WINAPI InitThread(LPVOID) {
    const std::wstring stem = ModuleStem();
    const bool d3d9 = stem == L"d3d9";
    const wchar_t* family = d3d9 ? L"d3d9" : L"dxgi";
    if (!ClaimFamily(family)) {
        IGT_LOG_INFO("%s.dll: %ls hooks already owned by another InGameTranslator proxy", Narrow(stem).c_str(),
                     family);
        return 0;
    }

    if (MH_Initialize() != MH_OK) {
        IGT_LOG_ERROR("MinHook initialization failed");
        return 0;
    }
    g_minhook_ready = true;

    const bool ok = d3d9 ? InstallD3D9Hooks() : InstallDxgiHooks();
    if (ok && MH_EnableHook(MH_ALL_HOOKS) == MH_OK) {
        IGT_LOG_DEBUG("Hooks enabled after %lu ms", GetTickCount() - g_start_ticks);
        IGT_LOG_INFO("%s.dll: %ls hooks installed", Narrow(stem).c_str(), family);
    } else {
        IGT_LOG_ERROR("%s.dll: failed to install %ls hooks", Narrow(stem).c_str(), family);
    }
    return 0;
}

void InitLogging() {
    // Default log file next to the proxy DLL (overridable through the config file / environment).
    Config cfg = LoadConfig();
    if (cfg.log_file.empty()) {
        std::wstring path = ModulePath();
        path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"ingame_translator.log";
        cfg.log_file = Narrow(path);
    }
    InitLogger(cfg.debug_log, cfg.log_file);
}

} // namespace

// Process-lifetime singletons, deliberately leaked: destroying them at exit would touch D3D
// objects and join threads after the runtime has torn them down.
Overlay& SharedOverlay() {
    static Overlay* overlay = new Overlay("Direct3D");
    return *overlay;
}

std::recursive_mutex& PresentMutex() {
    static auto* mutex = new std::recursive_mutex;
    return *mutex;
}

bool TakeOverlayDumpTicket() {
    static bool taken = false;
    Overlay& overlay = SharedOverlay();
    if (taken || overlay.config().dump_overlay_path.empty() || !overlay.HasTranslations()) return false;
    taken = true;
    return true;
}

void DeliverCapture(CapturedFrame frame, CaptureKind kind) {
    Overlay& overlay = SharedOverlay();
    if (kind == CaptureKind::Ocr) {
        overlay.SubmitFrame(std::move(frame));
    } else if (kind == CaptureKind::OverlayDump) {
        const std::string& path = overlay.config().dump_overlay_path;
        const auto bmp = EncodeBMP24(frame.pixels.data(), frame.width, frame.height, frame.row_pitch, frame.format);
        if (FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fwrite(bmp.data(), 1, bmp.size(), f);
            std::fclose(f);
            IGT_LOG_INFO("Dumped frame with overlay to %s", path.c_str());
        }
    }
}

HMODULE LoadSystemLibrary(const wchar_t* name) {
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH); // SysWOW64 for x86 processes on x64 Windows
    if (n == 0 || n >= MAX_PATH) return nullptr;
    return LoadLibraryW((std::wstring(dir, n) + L"\\" + name).c_str());
}

bool Hook(void* target, void* detour, void** original, const char* name) {
    if (!target) return false;
    const MH_STATUS st = MH_CreateHook(target, detour, original);
    if (st == MH_ERROR_ALREADY_CREATED) return true; // same function behind two vtable slots
    if (st != MH_OK) {
        IGT_LOG_ERROR("Hooking %s failed: %s", name, MH_StatusToString(st));
        return false;
    }
    IGT_LOG_DEBUG("Hooked %s at %p", name, target);
    return true;
}

DummyWindow::DummyWindow() {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = g_module;
    wc.lpszClassName = L"InGameTranslatorDummy";
    RegisterClassExW(&wc);
    hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, nullptr, nullptr,
                            g_module, nullptr);
}

DummyWindow::~DummyWindow() {
    if (hwnd_) DestroyWindow(hwnd_);
}

std::optional<PixelFormat> PixelFormatOf(DXGI_FORMAT format) {
    switch (format) {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS: return PixelFormat::BGRA8;
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS: return PixelFormat::RGBA8;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: return PixelFormat::A2B10G10R10;
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return PixelFormat::RGBA16F;
        default: return std::nullopt;
    }
}

bool IsLinearTarget(DXGI_FORMAT format) {
    return format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB || format == DXGI_FORMAT_R16G16B16A16_FLOAT;
}

CapturedFrame MakeFrame(const void* data, size_t row_pitch, uint32_t width, uint32_t height, PixelFormat format,
                        bool forced) {
    CapturedFrame frame;
    frame.width = width;
    frame.height = height;
    frame.format = format;
    frame.forced = forced;
    frame.row_pitch = size_t(width) * BytesPerPixel(format);
    frame.pixels.resize(frame.row_pitch * height);
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(frame.pixels.data() + y * frame.row_pitch, static_cast<const uint8_t*>(data) + y * row_pitch,
                    frame.row_pitch);
    }
    return frame;
}

} // namespace igt::dx

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    using namespace igt::dx;
    switch (reason) {
        case DLL_PROCESS_ATTACH:
            g_module = instance;
            g_start_ticks = GetTickCount();
            DisableThreadLibraryCalls(instance);
            InitLogging();
            // Hooks are installed off the loader lock; the thread starts once DllMain returns.
            if (HANDLE t = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr)) CloseHandle(t);
            break;
        case DLL_PROCESS_DETACH:
            // On process exit (reserved != nullptr) other threads are gone: leave everything as is.
            if (!reserved && g_minhook_ready) {
                MH_DisableHook(MH_ALL_HOOKS);
                MH_Uninitialize();
            }
            if (g_family_guard) CloseHandle(g_family_guard);
            break;
        default: break;
    }
    return TRUE;
}
