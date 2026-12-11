#include <windows.h>
#include "hook.h"
#include "universal_proxy_dll.h"
#include "renderer.h"
#include "logger.h"

#include <memory>
#include <string>

static std::unique_ptr<DX9Renderer> g_renderer;
static std::unique_ptr<DirectX9Hook> g_hook;
static HMODULE g_hModule = nullptr;

static std::string GetLogFilePath()
{
    char path[MAX_PATH] = {};
    if (g_hModule && GetModuleFileNameA(g_hModule, path, MAX_PATH) > 0)
    {
        std::string fullPath(path);
        size_t pos = fullPath.find_last_of("\\/");
        if (pos != std::string::npos)
        {
            return fullPath.substr(0, pos + 1) + "igt_dx9.log";
        }
    }
    return "igt_dx9.log";
}

static DWORD WINAPI InitThread(LPVOID)
{
    IGT_LOG_INFO("DX9 InitThread started");
    g_renderer = std::make_unique<DX9Renderer>();
    g_hook = std::make_unique<DirectX9Hook>(g_renderer.get());
    bool ok = g_hook->Hook();
    IGT_LOG_INFO("DX9 InitThread finished (hook=%s)", ok ? "true" : "false");
    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID /*lpReserved*/)
{
    if (ul_reason_for_call == DLL_PROCESS_ATTACH)
    {
        g_hModule = hModule;
        DisableThreadLibraryCalls(hModule);
        igt::InitLogger(true, GetLogFilePath());
        IGT_LOG_INFO("DX9 DllMain DLL_PROCESS_ATTACH");
        UPD::MuteLogging();
        CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
    }
    else if (ul_reason_for_call == DLL_PROCESS_DETACH)
    {
        IGT_LOG_INFO("DX9 DllMain DLL_PROCESS_DETACH");
        g_hook.reset();
        g_renderer.reset();
    }
    return TRUE;
}
