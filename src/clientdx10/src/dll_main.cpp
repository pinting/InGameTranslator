#include <windows.h>
#include "hook.h"
#include "universal_proxy_dll.h"
#include "renderer.h"

#include <memory>

static std::unique_ptr<DX10Renderer> g_renderer;
static std::unique_ptr<DirectX10Hook> g_hook;

static DWORD WINAPI InitThread(LPVOID)
{
    g_renderer = std::make_unique<DX10Renderer>();
    g_hook = std::make_unique<DirectX10Hook>(g_renderer.get());
    g_hook->Hook();
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/)
{
    if (ul_reason_for_call == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hModule);
        UPD::MuteLogging();
        CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
    }
    else if (ul_reason_for_call == DLL_PROCESS_DETACH)
    {
        g_hook.reset();
        g_renderer.reset();
    }
    return TRUE;
}
