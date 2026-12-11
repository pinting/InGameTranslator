#pragma once

#include <windows.h>
#include <d3d9.h>

class DX9Renderer;

class DirectX9Hook
{
public:
    explicit DirectX9Hook(DX9Renderer* renderer);
    bool Hook();

private:
    static inline DX9Renderer* renderer_ = nullptr;
    static inline uintptr_t endSceneReturnAddr_ = 0;
    static inline uintptr_t resetReturnAddr_ = 0;

    static HRESULT WINAPI EndSceneDetour(IDirect3DDevice9* pDevice);
    static HRESULT WINAPI ResetDetour(IDirect3DDevice9* pDevice, D3DPRESENT_PARAMETERS* pPresentationParameters);
};
