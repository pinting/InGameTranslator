// Drop-in vulkan-1.dll for Windows games (native Vulkan or DXVK / VKD3D-Proton).
//
// Placed next to the game executable it is found before the system loader. Every export is a
// forwarder to C:\Windows\System32\vulkan-1.dll (see exports/vulkan-1.txt); the only thing this DLL does
// is point the real loader at the VK_LAYER_INGAME_TRANSLATOR manifest in its own folder before the
// loader is first used. No registry changes or installation needed.

#include <windows.h>

#include <string>

namespace {

constexpr wchar_t kLayerName[] = L"VK_LAYER_INGAME_TRANSLATOR";

std::wstring GetEnv(const wchar_t* name) {
    wchar_t buf[4096];
    const DWORD n = GetEnvironmentVariableW(name, buf, ARRAYSIZE(buf));
    return (n > 0 && n < ARRAYSIZE(buf)) ? std::wstring(buf, n) : std::wstring();
}

// Adds `item` to a ';'-separated list variable unless it is already present.
void AddToList(const wchar_t* name, const std::wstring& item, bool prepend) {
    std::wstring value = GetEnv(name);
    if ((L";" + value + L";").find(L";" + item + L";") != std::wstring::npos) return;
    value = value.empty() ? item : (prepend ? item + L";" + value : value + L";" + item);
    SetEnvironmentVariableW(name, value.c_str());
}

void RegisterLayer(HMODULE self) {
    if (!GetEnv(L"DISABLE_INGAME_TRANSLATOR").empty()) return;

    wchar_t path[MAX_PATH];
    const DWORD len = GetModuleFileNameW(self, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;
    std::wstring dir(path, len);
    dir.resize(dir.find_last_of(L"\\/"));

    // Loader >= 1.3.234 searches VK_ADD_LAYER_PATH in addition to the registry. Older loaders only
    // know VK_LAYER_PATH, which replaces the registry search, so it is only extended when present.
    AddToList(L"VK_ADD_LAYER_PATH", dir, true);
    if (!GetEnv(L"VK_LAYER_PATH").empty()) AddToList(L"VK_LAYER_PATH", dir, true);
    AddToList(L"VK_INSTANCE_LAYERS", kLayerName, false);
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        RegisterLayer(instance);
    }
    return TRUE;
}
