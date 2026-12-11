#include <Windows.h>
#include "DirectXHook.h"
#include "UniversalProxyDLL.h"
#include "dx11_renderer.h"

DWORD WINAPI HookThread(LPVOID /*lpParam*/) {
    static DX11Renderer renderer;
    static DirectXHook dxHook(&renderer);
    dxHook.Hook();
    return 0;
}

BOOL WINAPI DllMain(HMODULE module, DWORD reason, LPVOID /*reserved*/) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        UPD::MuteLogging();
        UPD::CreateProxy(module);
        HANDLE thread = CreateThread(nullptr, 0, &HookThread, nullptr, 0, nullptr);
        if (thread) {
            CloseHandle(thread);
        }
    }
    return TRUE;
}
