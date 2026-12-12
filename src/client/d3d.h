#pragma once

// Shared plumbing for the Direct3D proxy DLLs (d3d9/d3d10/d3d11/d3d12.dll, one code base).

#include "image_encoder.h"
#include "overlay.h"

#include <windows.h>
#include <wrl/client.h>
#include <d3d9.h>
#include <d3d10_1.h> // before d3d11.h, which pulls it in
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <MinHook.h>
#include "imgui_impl_dx9.h"
#include "imgui_impl_dx10.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_dx12.h"

#include <memory>
#include <mutex>
#include <optional>

namespace igt::dx {

using Microsoft::WRL::ComPtr;

// The one overlay of this process (created on first use) and the lock that serializes every
// hooked present/reset across APIs and threads.
Overlay& SharedOverlay();
std::recursive_mutex& PresentMutex();

// Loads a DLL from System32 explicitly: our own proxies may shadow the plain name.
HMODULE LoadSystemLibrary(const wchar_t* name);

// Creates a MinHook detour on `target`, storing the trampoline in `original`.
bool Hook(void* target, void* detour, void** original, const char* name);

template <typename T>
bool Hook(void* target, T detour, T& original, const char* name) {
    return Hook(target, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(&original), name);
}

inline void* VTableEntry(void* object, size_t index) {
    return (*static_cast<void***>(object))[index];
}

// Marks the outermost hooked present on this thread: runtimes may implement one present entry
// point through another, and the overlay must be drawn once per frame.
struct ReentryGuard {
    ReentryGuard() : outermost(!depth()++) {}
    ~ReentryGuard() { --depth(); }
    ReentryGuard(const ReentryGuard&) = delete;
    ReentryGuard& operator=(const ReentryGuard&) = delete;
    const bool outermost;

private:
    static int& depth() {
        thread_local int d = 0;
        return d;
    }
};

// A small hidden window for the dummy devices used to find vtable addresses.
class DummyWindow {
public:
    DummyWindow();
    ~DummyWindow();
    HWND hwnd() const { return hwnd_; }

private:
    HWND hwnd_ = nullptr;
};

// CPU layout of a DXGI back buffer format, if the encoder can read it.
std::optional<PixelFormat> PixelFormatOf(DXGI_FORMAT format);

// True when writes to a render target of this format are stored linearly (sRGB-encoded or
// floating point), so the overlay must pre-linearize its colors.
bool IsLinearTarget(DXGI_FORMAT format);

// Builds a CapturedFrame from mapped rows (tightly repacked).
CapturedFrame MakeFrame(const void* data, size_t row_pitch, uint32_t width, uint32_t height, PixelFormat format,
                        bool forced);

// What a finished readback is for: OCR, or the one-shot dump_overlay debug image (taken after
// the overlay has been drawn).
enum class CaptureKind { None, Ocr, OverlayDump };

// True once per process when dump_overlay is configured and translations are on screen.
bool TakeOverlayDumpTicket();

// Routes a finished readback to the translation client or the dump file.
void DeliverCapture(CapturedFrame frame, CaptureKind kind);

// Hook installers (one per API family).
bool InstallDxgiHooks();
bool InstallD3D9Hooks();

} // namespace igt::dx
