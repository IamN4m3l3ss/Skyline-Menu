#pragma once
// Loader-owned graphics and input interception, installed from DllMain (before the host creates its device) and kept
// for the process. Only pointers are swapped, no code is patched:
//   the host imports  CreateDXGIFactory1/2 -> the factory's CreateSwapChainForHwnd (vtable slot 15)
//                     -> the swapchain's Present (slot 8) / Present1 (slot 22)
//   the host imports  GetAsyncKeyState, XInputGetState -> the menu's input filter
// (the host: creates its swapchain with factory.CreateSwapChainForHwnd(graphics queue) and
// presents with Present(0, flags); polls GetAsyncKeyState and XInputGetState.)
#include "skyline_abi.h"

namespace gfx {

void InstallImports();                            // from DllMain: before the host makes its factory
void HookFactories();  // any time after InstallImports, not under the loader lock
void SetLog(void (*log)(int level, const char* text));  // after the log opens; logs what InstallImports did
bool SetPresentHandler(SkyPresentFn present, SkySwapChainResetFn reset, void* user);
void GetInfo(SkyGfxInfo* out);
void SetInputBlock(const uint8_t* keys, uint16_t padButtons, uint32_t padFlags);
bool ReleaseRange(uintptr_t lo, uintptr_t hi);  // clears handlers in an unloading core; false = still running

}  // namespace gfx
