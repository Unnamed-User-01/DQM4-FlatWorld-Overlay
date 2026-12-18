#pragma once
#include <windows.h>
#include <string>

struct ImFont;

using FnRenderLog = void(*)(const char* fmt, ...);

// Installs DXGI (D3D12 + D3D11) Present/ResizeBuffers, D3D12 ExecuteCommandLists, and XInput hooks.
// Safe to call from ModWorkerThread; runs dummy swapchain probe asynchronously on a dedicated init thread.
void StartRenderHook(FnRenderLog logFn);
void ShutdownRenderHook();

// Configurable keyboard shortcut for the in-game settings menu (default: VK_F9; 0 = disabled)
void SetMenuHotkey(int vk);
int  GetMenuHotkey();
int  ParseMenuKeyString(const wchar_t* text, int fallbackVk = VK_F9);
std::string FormatMenuKeyName(int vk);

// Dynamic fonts (ImGui 1.93+ dynamic atlas: crisp at any font size across all 9 languages, Windows & SteamOS/Proton)
ImFont* GetModFontRegular();
ImFont* GetModFontBold();

// True when gamepad was the most recent input device used in the settings menu (for UI hints)
bool IsMenuGamepadMode();
