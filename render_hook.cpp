#define WIN32_LEAN_AND_MEAN
#include "render_hook.h"
#include "gui.h"
#include "overlay.h"

#include <dxgi1_4.h>
#include <d3d11.h>
#include <d3d12.h>
#include <atomic>
#include <mutex>
#include <vector>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cwctype>

#include "third_party/minhook/MinHook.h"
#include "third_party/imgui/imgui.h"
#include "third_party/imgui/backends/imgui_impl_win32.h"
#include "third_party/imgui/backends/imgui_impl_dx11.h"
#include "third_party/imgui/backends/imgui_impl_dx12.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

// Minimal XInput structs (zero xinput.lib link dependency)
struct ModXInputGamepad {
    WORD  wButtons;
    BYTE  bLeftTrigger;
    BYTE  bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};
struct ModXInputState {
    DWORD            dwPacketNumber;
    ModXInputGamepad Gamepad;
};
using FnXInputGetState = DWORD(WINAPI*)(DWORD dwUserIndex, ModXInputState* pState);

constexpr WORD kBtnDPadUp    = 0x0001;
constexpr WORD kBtnDPadDown  = 0x0002;
constexpr WORD kBtnDPadLeft  = 0x0004;
constexpr WORD kBtnDPadRight = 0x0008;
constexpr WORD kBtnStart     = 0x0010;
constexpr WORD kBtnBack      = 0x0020;
constexpr WORD kBtnL3        = 0x0040;
constexpr WORD kBtnR3        = 0x0080;
constexpr WORD kBtnLB        = 0x0100;
constexpr WORD kBtnRB        = 0x0200;
constexpr WORD kBtnA         = 0x1000;
constexpr WORD kBtnB         = 0x2000;
constexpr WORD kBtnX         = 0x4000;
constexpr WORD kBtnY         = 0x8000;

using FnPresent                = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags);
using FnPresent1               = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1* pSwapChain, UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS* pPresentParameters);
using FnResizeBuffers          = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags);
using FnCreateSwapChainForHwnd = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2* pFactory, IUnknown* pDevice, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc, const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc, IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain);
using FnExecuteCommandLists    = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue* pQueue, UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists);

static FnRenderLog g_Log = nullptr;
#define RLOG(...) do { if (g_Log) g_Log(__VA_ARGS__); } while (0)

enum class RenderApi : int {
    None = 0,
    D3D12,
    D3D11
};

static std::atomic<bool> g_ShuttingDown{ false };
static std::atomic<bool> g_HooksInstalled{ false };
static HANDLE g_InitThread = nullptr;

// Original hooked pointers
static FnPresent                g_OrigPresent = nullptr;
static FnPresent1               g_OrigPresent1 = nullptr;
static FnResizeBuffers          g_OrigResizeBuffers = nullptr;
static FnPresent                g_OrigPresentAlt = nullptr;
static FnPresent1               g_OrigPresent1Alt = nullptr;
static FnResizeBuffers          g_OrigResizeBuffersAlt = nullptr;
static FnPresent                g_OrigPresentWrap = nullptr;
static FnPresent1               g_OrigPresent1Wrap = nullptr;
static FnResizeBuffers          g_OrigResizeBuffersWrap = nullptr;
static FnCreateSwapChainForHwnd g_OrigCreateSwapChainForHwnd = nullptr;
static FnExecuteCommandLists    g_OrigExecuteCommandLists = nullptr;
static void*                    g_HookedExecListsTarget = nullptr;
static FnXInputGetState         g_OrigXInputGetState = nullptr;
static void*                    g_HookedXInputTarget = nullptr;
static thread_local bool        g_InPresentHook = false;

// Track hooked DXGI vtable addresses so CreateSwapChainForHwnd can dynamically hook COM proxy wrappers (ReShade/SpecialK/Streamline)
static std::mutex               g_WrapHookMutex;
static void*                    g_HookedAddrs[12] = {};
static int                      g_HookedAddrCount = 0;

// Active renderer state (render thread owns ImGui & GPU resources)
static std::mutex       g_RenderMutex;
static RenderApi        g_Api = RenderApi::None;
static bool             g_ImGuiReady = false;
static bool             g_RtvsDirty = false;
static IDXGISwapChain*  g_ActiveSwapChain = nullptr;
static IDXGISwapChain3* g_D3D12SwapChain3 = nullptr;
static HWND             g_GameHwnd = nullptr;
static WNDPROC          g_OrigWndProc = nullptr;
static ImFont*          g_FontRegular = nullptr;
static ImFont*          g_FontBold = nullptr;
static std::vector<std::vector<uint8_t>> g_SharedCjkFontData;
static std::atomic<bool> g_GamepadMode{ false };

// D3D12 state
struct D3D12FrameContext {
    ID3D12CommandAllocator*     CommandAllocator = nullptr;
    ID3D12Resource*             BackBuffer = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE RtvHandle{};
    UINT64                      FenceValue = 0;
};
static constexpr UINT kMaxBuffers = 8;
static constexpr UINT kSrvHeapSize = 64;

static std::atomic<ID3D12Device*>       g_CapturedD3D12Device{ nullptr };
static std::atomic<ID3D12CommandQueue*> g_CapturedD3D12Queue{ nullptr };
static std::atomic<bool>                g_QueueCaptureDone{ false };
static std::atomic<uint32_t>            g_ExecListsSeen{ 0 };
static std::atomic<uint32_t>            g_ExecListsDirectSeen{ 0 };
static std::atomic<uint32_t>            g_ExecListsDevMismatch{ 0 };
static ID3D12Device*               g_D3D12Device = nullptr;
static ID3D12CommandQueue*         g_D3D12Queue = nullptr;
static ID3D12DescriptorHeap*       g_D3D12RtvHeap = nullptr;
static ID3D12DescriptorHeap*       g_D3D12SrvHeap = nullptr;
static ID3D12GraphicsCommandList*  g_D3D12CmdList = nullptr;
static ID3D12Fence*                g_D3D12Fence = nullptr;
static HANDLE                      g_D3D12FenceEvent = nullptr;
static UINT64                      g_D3D12FenceValue = 0;
static UINT                        g_D3D12BufferCount = 0;
static UINT                        g_D3D12RtvInc = 0;
static UINT                        g_D3D12SrvInc = 0;
static DXGI_FORMAT                 g_D3D12RtvFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
static D3D12FrameContext           g_D3D12Frames[kMaxBuffers]{};
static std::mutex                  g_SrvAllocMutex;
static uint64_t                    g_SrvUsedMask = 0;

// D3D11 state
static ID3D11Device*           g_D3D11Device = nullptr;
static ID3D11DeviceContext*    g_D3D11Context = nullptr;
static ID3D11RenderTargetView* g_D3D11Rtv = nullptr;

// XInput shared state
static std::mutex       g_XInputMutex;
static ModXInputGamepad g_LatestGamepad{};
static ULONGLONG        g_LatestGamepadTick = 0;
static thread_local bool g_InOurXInputPoll = false;
static bool             g_PrevMenuCombo = false;
static bool             g_PrevPadLB = false;
static bool             g_PrevPadRB = false;

// Configurable keyboard menu hotkey state (WndProc + GetAsyncKeyState fallback)
static std::atomic<int>  g_MenuHotkeyVk{ VK_F9 };
static std::atomic<bool> g_MenuKeyPressedFromWndProc{ false };
static bool              g_PrevMenuKeyDown = false;
static ULONGLONG         g_LastMenuKeyToggleTick = 0;

// Frame timing
static LARGE_INTEGER g_QpcFreq{};
static LARGE_INTEGER g_LastPresentQpc{};
static bool          g_QpcInit = false;

// =============================================================================
// SRV Descriptor Heap Allocator for Dear ImGui 1.93+ Dynamic Font Atlas (DX12)
// =============================================================================
static void SrvDescriptorAlloc(
    ImGui_ImplDX12_InitInfo* /*info*/,
    D3D12_CPU_DESCRIPTOR_HANDLE* outCpu,
    D3D12_GPU_DESCRIPTOR_HANDLE* outGpu)
{
    std::lock_guard<std::mutex> lk(g_SrvAllocMutex);
    UINT idx = 0;
    for (UINT i = 0; i < kSrvHeapSize; ++i) {
        if ((g_SrvUsedMask & (1ULL << i)) == 0) {
            g_SrvUsedMask |= (1ULL << i);
            idx = i;
            break;
        }
    }
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = g_D3D12SrvHeap->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = g_D3D12SrvHeap->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += static_cast<SIZE_T>(idx) * g_D3D12SrvInc;
    gpu.ptr += static_cast<UINT64>(idx) * g_D3D12SrvInc;
    *outCpu = cpu;
    *outGpu = gpu;
}

static void SrvDescriptorFree(
    ImGui_ImplDX12_InitInfo* /*info*/,
    D3D12_CPU_DESCRIPTOR_HANDLE cpu,
    D3D12_GPU_DESCRIPTOR_HANDLE /*gpu*/)
{
    std::lock_guard<std::mutex> lk(g_SrvAllocMutex);
    if (!g_D3D12SrvHeap || g_D3D12SrvInc == 0) return;
    D3D12_CPU_DESCRIPTOR_HANDLE base = g_D3D12SrvHeap->GetCPUDescriptorHandleForHeapStart();
    if (cpu.ptr >= base.ptr) {
        UINT idx = static_cast<UINT>((cpu.ptr - base.ptr) / g_D3D12SrvInc);
        if (idx < kSrvHeapSize) {
            g_SrvUsedMask &= ~(1ULL << idx);
        }
    }
}

// =============================================================================
// Multi-Language Font Loading (Windows + SteamOS / Proton)
// ImGui 1.93+ loads glyphs dynamically on demand (zero boot freeze, low VRAM)
// =============================================================================
static bool FileExistsA(const char* path) {
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES) && ((attr & FILE_ATTRIBUTE_DIRECTORY) == 0);
}

static bool ReadFontFileToBuffer(const char* path, std::vector<uint8_t>& outBuf) {
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (64LL * 1024 * 1024)) {
        CloseHandle(h);
        return false;
    }
    outBuf.resize(static_cast<size_t>(sz.QuadPart));
    DWORD readBytes = 0;
    const bool ok = ReadFile(h, outBuf.data(), static_cast<DWORD>(outBuf.size()), &readBytes, nullptr) &&
                    (readBytes == static_cast<DWORD>(outBuf.size()));
    CloseHandle(h);
    if (!ok) outBuf.clear();
    return ok;
}

static void LoadSharedCjkBuffersOnce() {
    if (!g_SharedCjkFontData.empty()) return;

    auto tryLoadOne = [&](const char* const* candidates) -> bool {
        for (int i = 0; candidates[i] != nullptr; ++i) {
            if (!FileExistsA(candidates[i])) continue;
            std::vector<uint8_t> buf;
            if (ReadFontFileToBuffer(candidates[i], buf)) {
                RLOG("ImGui cached shared CJK font: %s (%.1f MB)",
                    candidates[i], static_cast<double>(buf.size()) / (1024.0 * 1024.0));
                g_SharedCjkFontData.push_back(std::move(buf));
                return true;
            }
        }
        return false;
    };

    // SteamOS / Proton: a single NotoSansCJK TTC covers JA + ZH-CN + ZH-TW + KO
    static const char* kNotoCjk[] = {
        "Z:\\usr\\share\\fonts\\noto-cjk\\NotoSansCJK-Regular.ttc",
        "Z:\\usr\\share\\fonts\\opentype\\noto\\NotoSansCJK-Regular.ttc",
        "Z:\\usr\\share\\fonts\\noto\\NotoSansCJK-Regular.ttc",
        nullptr
    };
    if (tryLoadOne(kNotoCjk)) return;

    // Windows: load at most one font per CJK script (skip redundant Meiryo if YuGothic exists!)
    // and share the single in-memory buffer across both Regular & Bold (~80-90 MB RAM saved!)
    static const char* kWinJa[]   = { "C:\\Windows\\Fonts\\YuGothM.ttc", "C:\\Windows\\Fonts\\meiryo.ttc", nullptr };
    static const char* kWinZhCn[] = { "C:\\Windows\\Fonts\\msyh.ttc", nullptr };
    static const char* kWinZhTw[] = { "C:\\Windows\\Fonts\\msjh.ttc", nullptr };
    static const char* kWinKo[]   = { "C:\\Windows\\Fonts\\malgun.ttf", nullptr };
    tryLoadOne(kWinJa);
    tryLoadOne(kWinZhCn);
    tryLoadOne(kWinZhTw);
    tryLoadOne(kWinKo);
}

static ImFont* LoadFontFamilyWithSharedCjk(const char* const* basePaths, float defaultSize) {
    ImGuiIO& io = ImGui::GetIO();
    ImFont* font = nullptr;

    for (int i = 0; basePaths[i] != nullptr; ++i) {
        if (FileExistsA(basePaths[i])) {
            ImFontConfig cfg{};
            cfg.OversampleH = 2;
            cfg.OversampleV = 2;
            font = io.Fonts->AddFontFromFileTTF(basePaths[i], defaultSize, &cfg);
            if (font) {
                RLOG("ImGui loaded base font: %s", basePaths[i]);
                break;
            }
        }
    }

    if (!font) {
        font = io.Fonts->AddFontDefault();
        RLOG("ImGui using built-in default font fallback");
    }

    for (auto& buf : g_SharedCjkFontData) {
        if (buf.empty()) continue;
        ImFontConfig mergeCfg{};
        mergeCfg.MergeMode = true;
        mergeCfg.OversampleH = 1;
        mergeCfg.OversampleV = 1;
        mergeCfg.FontDataOwnedByAtlas = false;
        io.Fonts->AddFontFromMemoryTTF(buf.data(), static_cast<int>(buf.size()), defaultSize, &mergeCfg);
    }
    return font;
}

static void SetupImGuiStyleAndFonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Do not create imgui.ini in game directory
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

    static const char* kRegBase[] = {
        "C:\\Windows\\Fonts\\segoeui.ttf",
        "C:\\Windows\\Fonts\\arial.ttf",
        "Z:\\usr\\share\\fonts\\noto\\NotoSans-Regular.ttf",
        "Z:\\usr\\share\\fonts\\truetype\\noto\\NotoSans-Regular.ttf",
        "Z:\\usr\\share\\fonts\\truetype\\dejavu\\DejaVuSans.ttf",
        "Z:\\usr\\share\\fonts\\TTF\\DejaVuSans.ttf",
        "Z:\\usr\\share\\fonts\\liberation\\LiberationSans-Regular.ttf",
        nullptr
    };
    static const char* kBoldBase[] = {
        "C:\\Windows\\Fonts\\segoeuib.ttf",
        "C:\\Windows\\Fonts\\arialbd.ttf",
        "Z:\\usr\\share\\fonts\\noto\\NotoSans-Bold.ttf",
        "Z:\\usr\\share\\fonts\\truetype\\noto\\NotoSans-Bold.ttf",
        "Z:\\usr\\share\\fonts\\truetype\\dejavu\\DejaVuSans-Bold.ttf",
        "Z:\\usr\\share\\fonts\\TTF\\DejaVuSans-Bold.ttf",
        "Z:\\usr\\share\\fonts\\liberation\\LiberationSans-Bold.ttf",
        nullptr
    };

    LoadSharedCjkBuffersOnce();
    g_FontRegular = LoadFontFamilyWithSharedCjk(kRegBase,  16.0f);
    g_FontBold    = LoadFontFamilyWithSharedCjk(kBoldBase, 16.0f);

    // Sleek dark modern theme matching our previous DQM4 Flat World settings window
    ImGui::StyleColorsDark();
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowRounding    = 8.0f;
    st.ChildRounding     = 6.0f;
    st.FrameRounding     = 5.0f;
    st.PopupRounding     = 6.0f;
    st.ScrollbarRounding = 6.0f;
    st.GrabRounding      = 5.0f;
    st.TabRounding       = 5.0f;
    st.WindowBorderSize  = 1.2f;
    st.FrameBorderSize   = 0.0f;
    st.WindowPadding     = ImVec2(16.0f, 14.0f);
    st.FramePadding      = ImVec2(8.0f, 5.0f);
    st.ItemSpacing       = ImVec2(8.0f, 7.0f);

    ImVec4* c = st.Colors;
    c[ImGuiCol_WindowBg]             = ImVec4(0.10f, 0.11f, 0.14f, 0.94f);
    c[ImGuiCol_Border]               = ImVec4(0.32f, 0.38f, 0.48f, 0.65f);
    c[ImGuiCol_TitleBg]              = ImVec4(0.08f, 0.09f, 0.12f, 0.98f);
    c[ImGuiCol_TitleBgActive]        = ImVec4(0.12f, 0.15f, 0.21f, 0.98f);
    c[ImGuiCol_FrameBg]              = ImVec4(0.17f, 0.19f, 0.24f, 1.00f);
    c[ImGuiCol_FrameBgHovered]       = ImVec4(0.22f, 0.26f, 0.34f, 1.00f);
    c[ImGuiCol_FrameBgActive]        = ImVec4(0.26f, 0.32f, 0.42f, 1.00f);
    c[ImGuiCol_CheckMark]            = ImVec4(0.42f, 0.84f, 0.58f, 1.00f);
    c[ImGuiCol_SliderGrab]           = ImVec4(0.34f, 0.64f, 0.96f, 1.00f);
    c[ImGuiCol_SliderGrabActive]     = ImVec4(0.46f, 0.76f, 1.00f, 1.00f);
    c[ImGuiCol_Button]               = ImVec4(0.20f, 0.24f, 0.31f, 1.00f);
    c[ImGuiCol_ButtonHovered]        = ImVec4(0.28f, 0.35f, 0.47f, 1.00f);
    c[ImGuiCol_ButtonActive]         = ImVec4(0.24f, 0.52f, 0.78f, 1.00f);
    c[ImGuiCol_Header]               = ImVec4(0.24f, 0.42f, 0.64f, 0.80f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(0.30f, 0.50f, 0.76f, 0.90f);
    c[ImGuiCol_HeaderActive]         = ImVec4(0.34f, 0.56f, 0.84f, 1.00f);
    c[ImGuiCol_Tab]                  = ImVec4(0.16f, 0.19f, 0.25f, 1.00f);
    c[ImGuiCol_TabHovered]           = ImVec4(0.28f, 0.46f, 0.70f, 0.95f);
    c[ImGuiCol_TabSelected]          = ImVec4(0.24f, 0.48f, 0.76f, 1.00f);
    c[ImGuiCol_NavHighlight]         = ImVec4(0.44f, 0.82f, 1.00f, 1.00f);
    c[ImGuiCol_Separator]            = ImVec4(0.30f, 0.35f, 0.44f, 0.55f);
}

// =============================================================================
// XInput Hook (L3+RB Menu Toggle, LB Overlay Trigger, & Gamepad Isolation)
// =============================================================================
static DWORD WINAPI HookXInputGetState(DWORD dwUserIndex, ModXInputState* pState) {
    if (!g_OrigXInputGetState) return ERROR_DEVICE_NOT_CONNECTED;
    DWORD res = g_OrigXInputGetState(dwUserIndex, pState);
    if (g_InOurXInputPoll) return res;

    if (res == ERROR_SUCCESS && pState && dwUserIndex == 0) {
        {
            std::lock_guard<std::mutex> lk(g_XInputMutex);
            g_LatestGamepad = pState->Gamepad;
            g_LatestGamepadTick = GetTickCount64();
        }
        if (IsSettingsMenuOpen()) {
            // Isolate controller inputs so the game never moves or opens menus behind our UI
            memset(&pState->Gamepad, 0, sizeof(ModXInputGamepad));
        }
    }
    return res;
}

static void TryInstallXInputHook() {
    if (g_HookedXInputTarget) return;
    static const wchar_t* kXInputDlls[] = { L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll" };
    for (const wchar_t* dll : kXInputDlls) {
        HMODULE hMod = GetModuleHandleW(dll);
        if (!hMod) continue;
        void* fn = reinterpret_cast<void*>(GetProcAddress(hMod, "XInputGetState"));
        if (!fn) continue;
        if (MH_CreateHook(fn, reinterpret_cast<void*>(&HookXInputGetState), reinterpret_cast<void**>(&g_OrigXInputGetState)) == MH_OK) {
            if (MH_EnableHook(fn) == MH_OK) {
                g_HookedXInputTarget = fn;
                RLOG("Hooked XInputGetState (%ls) for gamepad menu & Steam Deck support", dll);
                return;
            }
        }
    }
}

static bool ReadCurrentGamepadState(ModXInputGamepad& outPad) {
    memset(&outPad, 0, sizeof(outPad));
    ULONGLONG now = GetTickCount64();
    {
        std::lock_guard<std::mutex> lk(g_XInputMutex);
        if (g_LatestGamepadTick != 0 && (now - g_LatestGamepadTick) <= 100) {
            outPad = g_LatestGamepad;
            return true;
        }
    }
    // Fallback direct poll if the game didn't poll XInput on this frame (e.g. pause/title)
    if (g_OrigXInputGetState) {
        g_InOurXInputPoll = true;
        ModXInputState st{};
        DWORD r = g_OrigXInputGetState(0, &st);
        g_InOurXInputPoll = false;
        if (r == ERROR_SUCCESS) {
            outPad = st.Gamepad;
            return true;
        }
    }
    return false;
}

static float NormalizeStick(SHORT val, int deadzone) {
    int v = static_cast<int>(val);
    if (v > deadzone)  return static_cast<float>(v - deadzone) / static_cast<float>(32767 - deadzone);
    if (v < -deadzone) return static_cast<float>(v + deadzone) / static_cast<float>(32768 - deadzone);
    return 0.0f;
}

static void FeedGamepadToImGui(const ModXInputGamepad& pad) {
    ImGuiIO& io = ImGui::GetIO();
    const WORD b = pad.wButtons;

    if (b != 0 || abs(pad.sThumbLX) > 10000 || abs(pad.sThumbLY) > 10000) {
        g_GamepadMode.store(true, std::memory_order_relaxed);
    }

    io.AddKeyEvent(ImGuiKey_GamepadDpadUp,    (b & kBtnDPadUp) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadDpadDown,  (b & kBtnDPadDown) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadDpadLeft,  (b & kBtnDPadLeft) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadDpadRight, (b & kBtnDPadRight) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown,  (b & kBtnA) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadFaceRight, (b & kBtnB) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadFaceLeft,  (b & kBtnX) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadFaceUp,    (b & kBtnY) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadL1,        (b & kBtnLB) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadR1,        (b & kBtnRB) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadStart,     (b & kBtnStart) != 0);
    io.AddKeyEvent(ImGuiKey_GamepadBack,      (b & kBtnBack) != 0);

    const float lx = NormalizeStick(pad.sThumbLX, 7849);
    const float ly = NormalizeStick(pad.sThumbLY, 7849);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickLeft,  lx < -0.01f, lx < 0.0f ? -lx : 0.0f);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickRight, lx >  0.01f, lx > 0.0f ?  lx : 0.0f);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickUp,    ly >  0.01f, ly > 0.0f ?  ly : 0.0f);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadLStickDown,  ly < -0.01f, ly < 0.0f ? -ly : 0.0f);
}

// =============================================================================
// Subclassed Game WndProc (F9 toggle, Escape close, & Mouse/Key Isolation)
// =============================================================================
static LRESULT CALLBACK HookGameWndProc(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp) {
    const int menuVk = g_MenuHotkeyVk.load(std::memory_order_relaxed);
    if (menuVk > 0) {
        if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) &&
            static_cast<int>(wp) == menuVk && ((lp & (1LL << 30)) == 0)) {
            g_MenuKeyPressedFromWndProc.store(true, std::memory_order_release);
            return 0;
        }
        if ((msg == WM_KEYUP || msg == WM_SYSKEYUP) && static_cast<int>(wp) == menuVk) {
            return 0;
        }
    }

    if (IsSettingsMenuOpen()) {
        if (msg == WM_KEYDOWN && wp == VK_ESCAPE && ((lp & (1LL << 30)) == 0)) {
            CloseSettingsMenu(true);
            return 0;
        }
        if (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MOUSEWHEEL) {
            g_GamepadMode.store(false, std::memory_order_relaxed);
        }

        if (g_ImGuiReady) {
            ImGui_ImplWin32_WndProcHandler(hWnd, msg, wp, lp);
        }

        if (msg == WM_SETCURSOR) {
            SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));
            return TRUE;
        }

        // Eat mouse, raw input, and keyboard messages while settings menu is open
        switch (msg) {
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_INPUT:
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
        case WM_CHAR:
            return 0;
        default:
            break;
        }
    }

    return CallWindowProcW(g_OrigWndProc, hWnd, msg, wp, lp);
}

static void AttachWndProc(HWND hwnd) {
    if (!hwnd || g_OrigWndProc) return;
    g_GameHwnd = hwnd;
    g_OrigWndProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(HookGameWndProc)));
    RLOG("Attached WndProc hook to game window 0x%p", hwnd);
}

static void DetachWndProc() {
    if (g_GameHwnd && g_OrigWndProc && IsWindow(g_GameHwnd)) {
        SetWindowLongPtrW(g_GameHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_OrigWndProc));
    }
    g_OrigWndProc = nullptr;
}

// =============================================================================
// D3D12 Helpers
// =============================================================================
static void WaitForD3D12GpuIdle() {
    if (!g_D3D12Queue || !g_D3D12Fence || !g_D3D12FenceEvent) return;
    const UINT64 target = ++g_D3D12FenceValue;
    if (SUCCEEDED(g_D3D12Queue->Signal(g_D3D12Fence, target))) {
        if (g_D3D12Fence->GetCompletedValue() < target) {
            g_D3D12Fence->SetEventOnCompletion(target, g_D3D12FenceEvent);
            WaitForSingleObject(g_D3D12FenceEvent, 2000);
        }
    }
}

static void ReleaseD3D12BackBuffers() {
    for (UINT i = 0; i < kMaxBuffers; ++i) {
        if (g_D3D12Frames[i].BackBuffer) {
            g_D3D12Frames[i].BackBuffer->Release();
            g_D3D12Frames[i].BackBuffer = nullptr;
        }
    }
}

static bool CreateD3D12BackBuffers(IDXGISwapChain* pSwapChain) {
    DXGI_SWAP_CHAIN_DESC sd{};
    if (FAILED(pSwapChain->GetDesc(&sd))) return false;
    UINT count = sd.BufferCount;
    if (count < 2) count = 2;
    if (count > kMaxBuffers) count = kMaxBuffers;
    g_D3D12BufferCount = count;

    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = g_D3D12RtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < count; ++i) {
        ID3D12Resource* bb = nullptr;
        if (FAILED(pSwapChain->GetBuffer(i, IID_PPV_ARGS(&bb))) || !bb) {
            ReleaseD3D12BackBuffers();
            return false;
        }
        if (i == 0) {
            g_D3D12RtvFormat = bb->GetDesc().Format;
        }
        g_D3D12Device->CreateRenderTargetView(bb, nullptr, rtvHandle);
        g_D3D12Frames[i].BackBuffer = bb;
        g_D3D12Frames[i].RtvHandle  = rtvHandle;
        rtvHandle.ptr += g_D3D12RtvInc;
    }
    g_RtvsDirty = false;
    return true;
}

static void DetachExecuteCommandListsHook() {
    // Non-destructive fast-path: keep the MinHook trampoline intact so we never clobber
    // another mod/overlay (e.g. HPBar, ReShade, SpecialK) that chained onto ExecuteCommandLists after us.
    g_QueueCaptureDone.store(true, std::memory_order_relaxed);
}

static bool InitD3D12Renderer(IDXGISwapChain* pSwapChain, ID3D12Device* dev, ID3D12CommandQueue* queue) {
    static int s_FailCount = 0;
    if (s_FailCount >= 3) return false;
    auto failStep = [&](const char* step, HRESULT hr) -> bool {
        if (++s_FailCount == 1) {
            RLOG("InitD3D12Renderer FAILED at %s (hr=0x%08X, fmt=%d)", step, static_cast<unsigned>(hr), static_cast<int>(g_D3D12RtvFormat));
        }
        return false;
    };

    DXGI_SWAP_CHAIN_DESC sd{};
    HRESULT hr = pSwapChain->GetDesc(&sd);
    if (FAILED(hr) || !sd.OutputWindow) return failStep("GetDesc", hr);

    g_D3D12Device = dev;
    g_D3D12Device->AddRef();
    g_D3D12Queue = queue;
    g_D3D12Queue->AddRef();

    g_D3D12BufferCount = sd.BufferCount;
    if (g_D3D12BufferCount < 2) g_D3D12BufferCount = 2;
    if (g_D3D12BufferCount > kMaxBuffers) g_D3D12BufferCount = kMaxBuffers;

    // RTV descriptor heap
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = kMaxBuffers;
    rtvDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    hr = g_D3D12Device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&g_D3D12RtvHeap));
    if (FAILED(hr)) return failStep("CreateRtvHeap", hr);
    g_D3D12RtvInc = g_D3D12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    // Shader-visible SRV descriptor heap (for ImGui 1.93+ dynamic font textures)
    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
    srvDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.NumDescriptors = kSrvHeapSize;
    srvDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = g_D3D12Device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&g_D3D12SrvHeap));
    if (FAILED(hr)) return failStep("CreateSrvHeap", hr);
    g_D3D12SrvInc = g_D3D12Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    g_SrvUsedMask = 0;

    // Per-frame command allocators
    for (UINT i = 0; i < kMaxBuffers; ++i) {
        hr = g_D3D12Device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_D3D12Frames[i].CommandAllocator));
        if (FAILED(hr)) return failStep("CreateCommandAllocator", hr);
        g_D3D12Frames[i].FenceValue = 0;
    }

    hr = g_D3D12Device->CreateCommandList(
        0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_D3D12Frames[0].CommandAllocator, nullptr,
        IID_PPV_ARGS(&g_D3D12CmdList));
    if (FAILED(hr)) return failStep("CreateCommandList", hr);
    g_D3D12CmdList->Close();

    hr = g_D3D12Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_D3D12Fence));
    if (FAILED(hr)) return failStep("CreateFence", hr);
    g_D3D12FenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_D3D12FenceValue = 0;

    if (!CreateD3D12BackBuffers(pSwapChain)) return failStep("CreateBackBuffers", E_FAIL);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    SetupImGuiStyleAndFonts();

    if (!ImGui_ImplWin32_Init(sd.OutputWindow)) return failStep("ImGui_ImplWin32_Init", E_FAIL);

    ImGui_ImplDX12_InitInfo initInfo{};
    initInfo.Device               = g_D3D12Device;
    initInfo.CommandQueue         = g_D3D12Queue;
    initInfo.NumFramesInFlight    = static_cast<int>(g_D3D12BufferCount);
    initInfo.RTVFormat            = g_D3D12RtvFormat;
    initInfo.DSVFormat            = DXGI_FORMAT_UNKNOWN;
    initInfo.SrvDescriptorHeap    = g_D3D12SrvHeap;
    initInfo.SrvDescriptorAllocFn = SrvDescriptorAlloc;
    initInfo.SrvDescriptorFreeFn  = SrvDescriptorFree;
    if (!ImGui_ImplDX12_Init(&initInfo)) return failStep("ImGui_ImplDX12_Init", E_FAIL);

    AttachWndProc(sd.OutputWindow);
    g_ActiveSwapChain = pSwapChain;
    pSwapChain->QueryInterface(IID_PPV_ARGS(&g_D3D12SwapChain3));
    g_Api = RenderApi::D3D12;
    g_ImGuiReady = true;
    DetachExecuteCommandListsHook();
    RLOG("ImGui D3D12 renderer initialized (Buffers=%u, Format=%d, %ux%u)",
        g_D3D12BufferCount, static_cast<int>(g_D3D12RtvFormat), sd.BufferDesc.Width, sd.BufferDesc.Height);
    return true;
}

// =============================================================================
// D3D11 Helpers (-dx11 / DXVK fallback)
// =============================================================================
static bool CreateD3D11Rtv(IDXGISwapChain* pSwapChain) {
    if (g_D3D11Rtv) { g_D3D11Rtv->Release(); g_D3D11Rtv = nullptr; }
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(pSwapChain->GetBuffer(0, IID_PPV_ARGS(&bb))) || !bb) return false;
    HRESULT hr = g_D3D11Device->CreateRenderTargetView(bb, nullptr, &g_D3D11Rtv);
    bb->Release();
    g_RtvsDirty = FAILED(hr);
    return SUCCEEDED(hr);
}

static bool InitD3D11Renderer(IDXGISwapChain* pSwapChain, ID3D11Device* dev) {
    static int s_FailCount = 0;
    if (s_FailCount >= 3) return false;
    auto failStep = [&](const char* step) -> bool {
        if (++s_FailCount == 1) RLOG("InitD3D11Renderer FAILED at %s", step);
        return false;
    };

    DXGI_SWAP_CHAIN_DESC sd{};
    if (FAILED(pSwapChain->GetDesc(&sd)) || !sd.OutputWindow) return failStep("GetDesc");

    g_D3D11Device = dev;
    g_D3D11Device->AddRef();
    g_D3D11Device->GetImmediateContext(&g_D3D11Context);
    if (!g_D3D11Context || !CreateD3D11Rtv(pSwapChain)) return failStep("CreateRtv");

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    SetupImGuiStyleAndFonts();

    if (!ImGui_ImplWin32_Init(sd.OutputWindow)) return failStep("ImGui_ImplWin32_Init");
    if (!ImGui_ImplDX11_Init(g_D3D11Device, g_D3D11Context)) return failStep("ImGui_ImplDX11_Init");

    AttachWndProc(sd.OutputWindow);
    g_ActiveSwapChain = pSwapChain;
    g_Api = RenderApi::D3D11;
    g_ImGuiReady = true;
    DetachExecuteCommandListsHook();
    RLOG("ImGui D3D11 renderer initialized (%ux%u)", sd.BufferDesc.Width, sd.BufferDesc.Height);
    return true;
}

// =============================================================================
// Hooked DXGI / D3D12 Entry Points
// =============================================================================
static bool IsUnrealGameWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return false;
    wchar_t cls[64] = { 0 };
    if (GetClassNameW(hwnd, cls, 64) > 0) {
        return wcscmp(cls, L"UnrealWindow") == 0;
    }
    return false;
}

static HWND FindUnrealGameWindow() {
    struct FindCtx { DWORD pid; HWND found; };
    FindCtx ctx{ GetCurrentProcessId(), nullptr };
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<FindCtx*>(lp);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == c->pid) {
            wchar_t cls[64] = { 0 };
            if (GetClassNameW(hwnd, cls, 64) > 0 && wcscmp(cls, L"UnrealWindow") == 0) {
                c->found = hwnd;
                return FALSE;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

static void STDMETHODCALLTYPE HookExecuteCommandLists(
    ID3D12CommandQueue* pQueue,
    UINT NumCommandLists,
    ID3D12CommandList* const* ppCommandLists)
{
    if (!g_QueueCaptureDone.load(std::memory_order_relaxed) && !g_ShuttingDown.load(std::memory_order_relaxed)) {
        g_ExecListsSeen.fetch_add(1, std::memory_order_relaxed);
        ID3D12Device* wantedDev = g_CapturedD3D12Device.load(std::memory_order_relaxed);
        if (wantedDev && !g_CapturedD3D12Queue.load(std::memory_order_relaxed) && pQueue) {
            if (pQueue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                g_ExecListsDirectSeen.fetch_add(1, std::memory_order_relaxed);
                ID3D12Device* qDev = nullptr;
                if (SUCCEEDED(pQueue->GetDevice(IID_PPV_ARGS(&qDev))) && qDev) {
                    bool sameDev = (qDev == wantedDev);
                    if (!sameDev) {
                        IUnknown* unkA = nullptr;
                        IUnknown* unkB = nullptr;
                        if (SUCCEEDED(qDev->QueryInterface(IID_PPV_ARGS(&unkA))) &&
                            SUCCEEDED(wantedDev->QueryInterface(IID_PPV_ARGS(&unkB)))) {
                            sameDev = (unkA == unkB);
                        }
                        if (unkA) unkA->Release();
                        if (unkB) unkB->Release();
                    }
                    if (sameDev) {
                        ID3D12CommandQueue* expected = nullptr;
                        if (g_CapturedD3D12Queue.compare_exchange_strong(expected, pQueue)) {
                            pQueue->AddRef();
                            g_QueueCaptureDone.store(true, std::memory_order_relaxed);
                        }
                    } else {
                        g_ExecListsDevMismatch.fetch_add(1, std::memory_order_relaxed);
                    }
                    qDev->Release();
                }
            }
        }
    }
    g_OrigExecuteCommandLists(pQueue, NumCommandLists, ppCommandLists);
}

static void OnSwapChainResizeBuffers(IDXGISwapChain* pSwapChain) {
    std::lock_guard<std::mutex> lk(g_RenderMutex);
    if (g_ImGuiReady && pSwapChain == g_ActiveSwapChain) {
        if (g_Api == RenderApi::D3D12) {
            WaitForD3D12GpuIdle();
            ReleaseD3D12BackBuffers();
            g_RtvsDirty = true;
        } else if (g_Api == RenderApi::D3D11) {
            if (g_D3D11Rtv) { g_D3D11Rtv->Release(); g_D3D11Rtv = nullptr; }
            g_RtvsDirty = true;
        }
    }
}

static HRESULT STDMETHODCALLTYPE HookResizeBuffers(
    IDXGISwapChain* pSwapChain,
    UINT BufferCount,
    UINT Width,
    UINT Height,
    DXGI_FORMAT NewFormat,
    UINT SwapChainFlags)
{
    OnSwapChainResizeBuffers(pSwapChain);
    return g_OrigResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

static HRESULT STDMETHODCALLTYPE HookResizeBuffersAlt(
    IDXGISwapChain* pSwapChain,
    UINT BufferCount,
    UINT Width,
    UINT Height,
    DXGI_FORMAT NewFormat,
    UINT SwapChainFlags)
{
    OnSwapChainResizeBuffers(pSwapChain);
    return g_OrigResizeBuffersAlt(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

static void OnSwapChainPresent(IDXGISwapChain* pSwapChain) {
    std::lock_guard<std::mutex> lk(g_RenderMutex);

    // Lazily hook XInput once UE5 delay-loads xinput1_4.dll
    if (!g_HookedXInputTarget) {
        TryInstallXInputHook();
    }

    // One-time initialization strictly on the main Unreal Engine game window (never UE4SS console / helper windows!)
    if (!g_ImGuiReady) {
        DXGI_SWAP_CHAIN_DESC sd{};
        if (SUCCEEDED(pSwapChain->GetDesc(&sd)) && sd.OutputWindow &&
            sd.BufferDesc.Width >= 640 && sd.BufferDesc.Height >= 360) {
            if (!IsUnrealGameWindow(sd.OutputWindow)) {
                static HWND s_SkippedHwnds[4] = {};
                bool seen = false;
                for (HWND h : s_SkippedHwnds) { if (h == sd.OutputWindow) { seen = true; break; } }
                if (!seen) {
                    for (HWND& h : s_SkippedHwnds) {
                        if (!h) {
                            h = sd.OutputWindow;
                            char clsA[64] = { 0 };
                            GetClassNameA(sd.OutputWindow, clsA, sizeof(clsA));
                            RLOG("Skipping non-game swapchain window 0x%p (class='%s', %ux%u)",
                                sd.OutputWindow, clsA, sd.BufferDesc.Width, sd.BufferDesc.Height);
                            break;
                        }
                    }
                }
                return;
            }
            ID3D12Device* dev12 = nullptr;
            if (SUCCEEDED(pSwapChain->GetDevice(IID_PPV_ARGS(&dev12))) && dev12) {
                if (!g_CapturedD3D12Device.load(std::memory_order_relaxed)) {
                    g_CapturedD3D12Device.store(dev12, std::memory_order_relaxed);
                }
                ID3D12CommandQueue* q = g_CapturedD3D12Queue.load(std::memory_order_relaxed);
                if (q) {
                    InitD3D12Renderer(pSwapChain, dev12, q);
                } else {
                    static uint32_t s_WaitQueueFrames = 0;
                    if (++s_WaitQueueFrames == 60) {
                        RLOG("WARNING: Present reached UnrealWindow (%ux%u, fmt=%d) but D3D12 CommandQueue not captured yet (ExecLists=%u, Direct=%u, DevMismatch=%u)",
                            sd.BufferDesc.Width, sd.BufferDesc.Height, static_cast<int>(sd.BufferDesc.Format),
                            g_ExecListsSeen.load(std::memory_order_relaxed),
                            g_ExecListsDirectSeen.load(std::memory_order_relaxed),
                            g_ExecListsDevMismatch.load(std::memory_order_relaxed));
                    }
                }
                dev12->Release();
            } else {
                ID3D11Device* dev11 = nullptr;
                if (SUCCEEDED(pSwapChain->GetDevice(IID_PPV_ARGS(&dev11))) && dev11) {
                    InitD3D11Renderer(pSwapChain, dev11);
                    dev11->Release();
                } else {
                    static bool s_LoggedNoDev = false;
                    if (!s_LoggedNoDev) {
                        s_LoggedNoDev = true;
                        RLOG("WARNING: Present on UnrealWindow (%ux%u) failed GetDevice for both D3D12 and D3D11",
                            sd.BufferDesc.Width, sd.BufferDesc.Height);
                    }
                }
            }
        }
        return;
    }

    if (pSwapChain != g_ActiveSwapChain) {
        return;
    }

    // Handle post-ResizeBuffers RTV recreation
    if (g_RtvsDirty) {
        if (g_Api == RenderApi::D3D12) {
            const DXGI_FORMAT prevFmt = g_D3D12RtvFormat;
            if (!CreateD3D12BackBuffers(pSwapChain)) {
                return;
            }
            if (g_D3D12RtvFormat != prevFmt) {
                ImGui_ImplDX12_Shutdown();
                ImGui_ImplDX12_InitInfo initInfo{};
                initInfo.Device               = g_D3D12Device;
                initInfo.CommandQueue         = g_D3D12Queue;
                initInfo.NumFramesInFlight    = static_cast<int>(g_D3D12BufferCount);
                initInfo.RTVFormat            = g_D3D12RtvFormat;
                initInfo.DSVFormat            = DXGI_FORMAT_UNKNOWN;
                initInfo.SrvDescriptorHeap    = g_D3D12SrvHeap;
                initInfo.SrvDescriptorAllocFn = SrvDescriptorAlloc;
                initInfo.SrvDescriptorFreeFn  = SrvDescriptorFree;
                ImGui_ImplDX12_Init(&initInfo);
            }
        } else if (g_Api == RenderApi::D3D11) {
            if (!CreateD3D11Rtv(pSwapChain)) {
                return;
            }
        }
    }

    // Poll controller for L3+RB menu toggle and LB monster overlay trigger
    ModXInputGamepad pad{};
    const bool hasPad = ReadCurrentGamepadState(pad);
    const WORD btns = hasPad ? pad.wButtons : 0;

    // Keyboard menu toggle: combines WndProc capture + zero-cost GetAsyncKeyState foreground fallback
    // (works reliably even if UE4SS or another overlay hooks/consumes WndProc first; 150ms debounce prevents double-toggle)
    const int menuVk = g_MenuHotkeyVk.load(std::memory_order_relaxed);
    const bool wndPressed = g_MenuKeyPressedFromWndProc.exchange(false, std::memory_order_acq_rel);
    const bool fgGame = (!g_GameHwnd || GetForegroundWindow() == g_GameHwnd);
    const bool keyDownNow = (menuVk > 0 && fgGame) && ((GetAsyncKeyState(menuVk) & 0x8000) != 0);
    if (wndPressed || (keyDownNow && !g_PrevMenuKeyDown)) {
        const ULONGLONG nowTick = GetTickCount64();
        if (nowTick - g_LastMenuKeyToggleTick >= 150) {
            g_LastMenuKeyToggleTick = nowTick;
            g_GamepadMode.store(false, std::memory_order_relaxed);
            ToggleSettingsMenu();
        }
    }
    g_PrevMenuKeyDown = keyDownNow;

    // L3 + RB toggles settings menu (ergonomic Steam Deck / controller shortcut without colliding with R3/Select/LB)
    const bool menuComboNow = ((btns & (kBtnL3 | kBtnRB)) == (kBtnL3 | kBtnRB));
    if (menuComboNow && !g_PrevMenuCombo) {
        g_GamepadMode.store(true, std::memory_order_relaxed);
        ToggleSettingsMenu();
    }
    g_PrevMenuCombo = menuComboNow;

    const bool menuOpen = IsSettingsMenuOpen();
    if (menuOpen && hasPad) {
        const bool lbNow = (btns & kBtnLB) != 0;
        const bool rbNow = (btns & kBtnRB) != 0 && !menuComboNow;
        if (lbNow && !g_PrevPadLB) SwitchSettingsMenuTab(0);
        if (rbNow && !g_PrevPadRB) SwitchSettingsMenuTab(1);
        g_PrevPadLB = lbNow;
        g_PrevPadRB = rbNow;
    } else {
        g_PrevPadLB = (btns & kBtnLB) != 0;
        g_PrevPadRB = (btns & kBtnRB) != 0;
    }

    // Update Monster Info Overlay active state (suppress LB while settings menu is open so tab-switching never toggles it)
    const bool lbForOverlay = !menuOpen && ((btns & kBtnLB) != 0);
    const bool altForOverlay = !menuOpen && ((GetAsyncKeyState(VK_LMENU) & 0x8000) != 0);
    const bool ovlActive = UpdateOverlayTriggerState(lbForOverlay || altForOverlay, g_GameHwnd);

    // Zero-cost fast path: when both menu and monster overlay are hidden, do ZERO GPU work!
    if (!menuOpen && !ovlActive) {
        return;
    }

    // Exact frame delta for silky monster card tracking
    if (!g_QpcInit) {
        QueryPerformanceFrequency(&g_QpcFreq);
        QueryPerformanceCounter(&g_LastPresentQpc);
        g_QpcInit = true;
    }
    LARGE_INTEGER curQpc{};
    QueryPerformanceCounter(&curQpc);
    float dtSec = (g_QpcFreq.QuadPart > 0)
        ? static_cast<float>(static_cast<double>(curQpc.QuadPart - g_LastPresentQpc.QuadPart) / static_cast<double>(g_QpcFreq.QuadPart))
        : 0.016f;
    g_LastPresentQpc = curQpc;
    if (dtSec < 0.001f) dtSec = 0.001f;
    if (dtSec > 0.100f) dtSec = 0.100f;

    // Begin Dear ImGui frame
    if (g_Api == RenderApi::D3D12) ImGui_ImplDX12_NewFrame();
    else                           ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();

    ImGuiIO& io = ImGui::GetIO();
    io.MouseDrawCursor = menuOpen && !g_GamepadMode.load(std::memory_order_relaxed);
    if (menuOpen && hasPad) {
        FeedGamepadToImGui(pad);
    }

    ImGui::NewFrame();

    const float viewW = io.DisplaySize.x;
    const float viewH = io.DisplaySize.y;

    if (ovlActive && viewW >= 200.0f && viewH >= 200.0f) {
        RenderMonsterOverlayImGui(ImGui::GetBackgroundDrawList(), viewW, viewH, dtSec);
    }
    if (menuOpen) {
        RenderSettingsMenuImGui();
    }

    ImGui::Render();

    // Submit ImGui draw commands directly into the game's backbuffer (in-process, Steam Deck & Fullscreen compatible!)
    if (g_Api == RenderApi::D3D12 && g_D3D12SwapChain3) {
        const UINT bbIdx = g_D3D12SwapChain3->GetCurrentBackBufferIndex();

        if (bbIdx < g_D3D12BufferCount && g_D3D12Frames[bbIdx].BackBuffer) {
            D3D12FrameContext& fctx = g_D3D12Frames[bbIdx];
            if (fctx.FenceValue != 0 && g_D3D12Fence->GetCompletedValue() < fctx.FenceValue) {
                g_D3D12Fence->SetEventOnCompletion(fctx.FenceValue, g_D3D12FenceEvent);
                WaitForSingleObject(g_D3D12FenceEvent, 2000);
            }

            if (SUCCEEDED(fctx.CommandAllocator->Reset()) &&
                SUCCEEDED(g_D3D12CmdList->Reset(fctx.CommandAllocator, nullptr))) {
                D3D12_RESOURCE_BARRIER barrier{};
                barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                barrier.Transition.pResource   = fctx.BackBuffer;
                barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
                barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_RENDER_TARGET;
                g_D3D12CmdList->ResourceBarrier(1, &barrier);

                g_D3D12CmdList->OMSetRenderTargets(1, &fctx.RtvHandle, FALSE, nullptr);
                g_D3D12CmdList->SetDescriptorHeaps(1, &g_D3D12SrvHeap);

                ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_D3D12CmdList);

                barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
                barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_PRESENT;
                g_D3D12CmdList->ResourceBarrier(1, &barrier);

                if (SUCCEEDED(g_D3D12CmdList->Close())) {
                    ID3D12CommandList* lists[1] = { g_D3D12CmdList };
                    // Always dispatch through the queue's own vtable (safe with COM wrapper queues like ReShade/SpecialK/Streamline)
                    g_D3D12Queue->ExecuteCommandLists(1, lists);
                    fctx.FenceValue = ++g_D3D12FenceValue;
                    g_D3D12Queue->Signal(g_D3D12Fence, fctx.FenceValue);
                }
            }
        }
    } else if (g_Api == RenderApi::D3D11 && g_D3D11Rtv) {
        ID3D11RenderTargetView* prevRtv = nullptr;
        ID3D11DepthStencilView* prevDsv = nullptr;
        g_D3D11Context->OMGetRenderTargets(1, &prevRtv, &prevDsv);

        g_D3D11Context->OMSetRenderTargets(1, &g_D3D11Rtv, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        g_D3D11Context->OMSetRenderTargets(1, &prevRtv, prevDsv);
        if (prevRtv) prevRtv->Release();
        if (prevDsv) prevDsv->Release();
    }
}

static HRESULT STDMETHODCALLTYPE HookPresent(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    if (!g_InPresentHook && !g_ShuttingDown.load(std::memory_order_relaxed) && pSwapChain && !(Flags & DXGI_PRESENT_TEST)) {
        g_InPresentHook = true;
        OnSwapChainPresent(pSwapChain);
        HRESULT hr = g_OrigPresent(pSwapChain, SyncInterval, Flags);
        g_InPresentHook = false;
        return hr;
    }
    return g_OrigPresent(pSwapChain, SyncInterval, Flags);
}

static HRESULT STDMETHODCALLTYPE HookPresent1(
    IDXGISwapChain1* pSwapChain,
    UINT SyncInterval,
    UINT PresentFlags,
    const DXGI_PRESENT_PARAMETERS* pPresentParameters)
{
    if (!g_InPresentHook && !g_ShuttingDown.load(std::memory_order_relaxed) && pSwapChain && !(PresentFlags & DXGI_PRESENT_TEST)) {
        g_InPresentHook = true;
        OnSwapChainPresent(pSwapChain);
        HRESULT hr = g_OrigPresent1(pSwapChain, SyncInterval, PresentFlags, pPresentParameters);
        g_InPresentHook = false;
        return hr;
    }
    return g_OrigPresent1(pSwapChain, SyncInterval, PresentFlags, pPresentParameters);
}

static HRESULT STDMETHODCALLTYPE HookPresentAlt(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    if (!g_InPresentHook && !g_ShuttingDown.load(std::memory_order_relaxed) && pSwapChain && !(Flags & DXGI_PRESENT_TEST)) {
        g_InPresentHook = true;
        OnSwapChainPresent(pSwapChain);
        HRESULT hr = g_OrigPresentAlt(pSwapChain, SyncInterval, Flags);
        g_InPresentHook = false;
        return hr;
    }
    return g_OrigPresentAlt(pSwapChain, SyncInterval, Flags);
}

static HRESULT STDMETHODCALLTYPE HookPresent1Alt(
    IDXGISwapChain1* pSwapChain,
    UINT SyncInterval,
    UINT PresentFlags,
    const DXGI_PRESENT_PARAMETERS* pPresentParameters)
{
    if (!g_InPresentHook && !g_ShuttingDown.load(std::memory_order_relaxed) && pSwapChain && !(PresentFlags & DXGI_PRESENT_TEST)) {
        g_InPresentHook = true;
        OnSwapChainPresent(pSwapChain);
        HRESULT hr = g_OrigPresent1Alt(pSwapChain, SyncInterval, PresentFlags, pPresentParameters);
        g_InPresentHook = false;
        return hr;
    }
    return g_OrigPresent1Alt(pSwapChain, SyncInterval, PresentFlags, pPresentParameters);
}

static HRESULT STDMETHODCALLTYPE HookPresentWrap(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    if (!g_InPresentHook && !g_ShuttingDown.load(std::memory_order_relaxed) && pSwapChain && !(Flags & DXGI_PRESENT_TEST)) {
        g_InPresentHook = true;
        OnSwapChainPresent(pSwapChain);
        HRESULT hr = g_OrigPresentWrap(pSwapChain, SyncInterval, Flags);
        g_InPresentHook = false;
        return hr;
    }
    return g_OrigPresentWrap(pSwapChain, SyncInterval, Flags);
}

static HRESULT STDMETHODCALLTYPE HookPresent1Wrap(
    IDXGISwapChain1* pSwapChain,
    UINT SyncInterval,
    UINT PresentFlags,
    const DXGI_PRESENT_PARAMETERS* pPresentParameters)
{
    if (!g_InPresentHook && !g_ShuttingDown.load(std::memory_order_relaxed) && pSwapChain && !(PresentFlags & DXGI_PRESENT_TEST)) {
        g_InPresentHook = true;
        OnSwapChainPresent(pSwapChain);
        HRESULT hr = g_OrigPresent1Wrap(pSwapChain, SyncInterval, PresentFlags, pPresentParameters);
        g_InPresentHook = false;
        return hr;
    }
    return g_OrigPresent1Wrap(pSwapChain, SyncInterval, PresentFlags, pPresentParameters);
}

static HRESULT STDMETHODCALLTYPE HookResizeBuffersWrap(
    IDXGISwapChain* pSwapChain,
    UINT BufferCount,
    UINT Width,
    UINT Height,
    DXGI_FORMAT NewFormat,
    UINT SwapChainFlags)
{
    OnSwapChainResizeBuffers(pSwapChain);
    return g_OrigResizeBuffersWrap(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

static bool IsAddrAlreadyHookedLocked(void* addr) {
    if (!addr) return true;
    for (int i = 0; i < g_HookedAddrCount; ++i) {
        if (g_HookedAddrs[i] == addr) return true;
    }
    return false;
}

static void RecordHookedAddrLocked(void* addr) {
    if (addr && g_HookedAddrCount < static_cast<int>(_countof(g_HookedAddrs))) {
        g_HookedAddrs[g_HookedAddrCount++] = addr;
    }
}

static void HookRealSwapChainWrapperIfDistinct(void* fnPresent, void* fnPresent1, void* fnResize) {
    std::lock_guard<std::mutex> lk(g_WrapHookMutex);
    void* hookedP  = nullptr;
    void* hookedP1 = nullptr;
    void* hookedR  = nullptr;

    if (!g_OrigPresentWrap && !IsAddrAlreadyHookedLocked(fnPresent)) {
        if (MH_CreateHook(fnPresent, reinterpret_cast<void*>(&HookPresentWrap),
                reinterpret_cast<void**>(&g_OrigPresentWrap)) == MH_OK &&
            MH_EnableHook(fnPresent) == MH_OK) {
            RecordHookedAddrLocked(fnPresent);
            hookedP = fnPresent;
        }
    }
    if (!g_OrigPresent1Wrap && !IsAddrAlreadyHookedLocked(fnPresent1)) {
        if (MH_CreateHook(fnPresent1, reinterpret_cast<void*>(&HookPresent1Wrap),
                reinterpret_cast<void**>(&g_OrigPresent1Wrap)) == MH_OK &&
            MH_EnableHook(fnPresent1) == MH_OK) {
            RecordHookedAddrLocked(fnPresent1);
            hookedP1 = fnPresent1;
        }
    }
    if (!g_OrigResizeBuffersWrap && !IsAddrAlreadyHookedLocked(fnResize)) {
        if (MH_CreateHook(fnResize, reinterpret_cast<void*>(&HookResizeBuffersWrap),
                reinterpret_cast<void**>(&g_OrigResizeBuffersWrap)) == MH_OK &&
            MH_EnableHook(fnResize) == MH_OK) {
            RecordHookedAddrLocked(fnResize);
            hookedR = fnResize;
        }
    }
    if (hookedP || hookedP1 || hookedR) {
        RLOG("Detected wrapped SwapChain on UnrealWindow -> hooked wrapper vtable (Present=%p Present1=%p Resize=%p)",
            hookedP, hookedP1, hookedR);
    }
}

static HRESULT STDMETHODCALLTYPE HookCreateSwapChainForHwnd(
    IDXGIFactory2* pFactory,
    IUnknown* pDevice,
    HWND hWnd,
    const DXGI_SWAP_CHAIN_DESC1* pDesc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc,
    IDXGIOutput* pRestrictToOutput,
    IDXGISwapChain1** ppSwapChain)
{
    HRESULT hr = g_OrigCreateSwapChainForHwnd(
        pFactory, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);

    if (!g_ShuttingDown.load(std::memory_order_relaxed) &&
        SUCCEEDED(hr) && ppSwapChain && *ppSwapChain && hWnd && IsUnrealGameWindow(hWnd)) {
        // 1. Capture exact D3D12 CommandQueue directly from pDevice (works across multi-GPU & COM wrappers)
        if (pDevice) {
            ID3D12CommandQueue* cmdQueue = nullptr;
            if (SUCCEEDED(pDevice->QueryInterface(IID_PPV_ARGS(&cmdQueue))) && cmdQueue) {
                if (cmdQueue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
                    ID3D12CommandQueue* expected = nullptr;
                    if (g_CapturedD3D12Queue.compare_exchange_strong(expected, cmdQueue)) {
                        cmdQueue->AddRef();
                        g_QueueCaptureDone.store(true, std::memory_order_relaxed);
                        RLOG("Captured D3D12 CommandQueue directly from CreateSwapChainForHwnd (queue=%p, hwnd=0x%p)",
                            cmdQueue, hWnd);
                    }
                }
                cmdQueue->Release();
            }
        }

        // 2. If ReShade / SpecialK / Streamline / RTSS wrapped the real UnrealWindow swapchain with a proxy vtable,
        //    automatically hook that wrapper vtable too!
        void** realVt = *reinterpret_cast<void***>(*ppSwapChain);
        if (realVt) {
            HookRealSwapChainWrapperIfDistinct(realVt[8], realVt[22], realVt[13]);
        }
    }
    return hr;
}

// =============================================================================
// Dummy SwapChain VTable Discovery (works on Windows 10/11 AND SteamOS/Proton!)
// =============================================================================
static bool ProbeD3D12VTables(HWND dummyHwnd, void** outPresent, void** outPresent1, void** outResize, void** outExecLists, void** outCreateSC) {
    HMODULE hDxgi  = LoadLibraryW(L"dxgi.dll");
    HMODULE hD3d12 = LoadLibraryW(L"d3d12.dll");
    if (!hDxgi || !hD3d12) return false;

    using FnCreateDxgiFactory = HRESULT(WINAPI*)(REFIID, void**);
    using FnD3D12CreateDev    = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
    auto fnFactory = reinterpret_cast<FnCreateDxgiFactory>(GetProcAddress(hDxgi, "CreateDXGIFactory1"));
    auto fnCreate  = reinterpret_cast<FnD3D12CreateDev>(GetProcAddress(hD3d12, "D3D12CreateDevice"));
    if (!fnFactory || !fnCreate) return false;

    IDXGIFactory4* factory = nullptr;
    ID3D12Device* dev = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    IDXGISwapChain1* sc = nullptr;
    bool ok = false;

    if (SUCCEEDED(fnFactory(IID_PPV_ARGS(&factory))) && factory &&
        SUCCEEDED(fnCreate(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev))) && dev) {
        void** facVt = *reinterpret_cast<void***>(factory);
        if (outCreateSC && facVt) {
            *outCreateSC = facVt[15]; // IDXGIFactory2::CreateSwapChainForHwnd
        }
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))) && queue) {
            DXGI_SWAP_CHAIN_DESC1 sd{};
            sd.Width       = 100;
            sd.Height      = 100;
            sd.Format      = DXGI_FORMAT_R8G8B8A8_UNORM;
            sd.SampleDesc  = { 1, 0 };
            sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            sd.BufferCount = 2;
            sd.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            if (SUCCEEDED(factory->CreateSwapChainForHwnd(queue, dummyHwnd, &sd, nullptr, nullptr, &sc)) && sc) {
                void** scVt = *reinterpret_cast<void***>(sc);
                void** qVt  = *reinterpret_cast<void***>(queue);
                *outPresent   = scVt[8];
                *outResize    = scVt[13];
                *outPresent1  = scVt[22];
                *outExecLists = qVt[10];
                ok = true;
            }
        }
    }

    if (sc)      sc->Release();
    if (queue)   queue->Release();
    if (dev)     dev->Release();
    if (factory) factory->Release();
    return ok;
}

static bool ProbeD3D11VTables(HWND dummyHwnd, void** outPresent, void** outPresent1, void** outResize) {
    HMODULE hD3d11 = LoadLibraryW(L"d3d11.dll");
    if (!hD3d11) return false;

    using FnD3D11CreateDevAndSC = HRESULT(WINAPI*)(
        IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
        const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
    auto fnCreate = reinterpret_cast<FnD3D11CreateDevAndSC>(GetProcAddress(hD3d11, "D3D11CreateDeviceAndSwapChain"));
    if (!fnCreate) return false;

    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount       = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage       = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow      = dummyHwnd;
    sd.SampleDesc.Count  = 1;
    sd.Windowed          = TRUE;
    sd.SwapEffect        = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };
    bool ok = false;

    if (SUCCEEDED(fnCreate(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, _countof(levels),
            D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx)) && sc) {
        void** scVt = *reinterpret_cast<void***>(sc);
        *outPresent = scVt[8];
        *outResize  = scVt[13];
        IDXGISwapChain1* sc1 = nullptr;
        if (SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc1))) && sc1) {
            void** sc1Vt = *reinterpret_cast<void***>(sc1);
            *outPresent1 = sc1Vt[22];
            sc1->Release();
        }
        ok = true;
    }

    if (ctx) ctx->Release();
    if (dev) dev->Release();
    if (sc)  sc->Release();
    return ok;
}

static DWORD WINAPI RenderHookInitThread(LPVOID) {
    // Wait until UE5 loads dxgi.dll + d3d12.dll (polling every 50 ms so CreateSwapChainForHwnd is hooked BEFORE UE5 creates UnrealWindow's swapchain!).
    // Waiting specifically for d3d12.dll prevents UE4SS's early D3D11 console from prematurely triggering a D3D11-only probe.
    // Falls back to d3d11.dll only if d3d12.dll still has not loaded after 10 seconds.
    for (int i = 0; i < 200 && !g_ShuttingDown.load(std::memory_order_relaxed); ++i) {
        if (GetModuleHandleW(L"dxgi.dll") && GetModuleHandleW(L"d3d12.dll")) {
            break;
        }
        Sleep(50);
    }
    if (g_ShuttingDown.load(std::memory_order_relaxed)) return 0;

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = DefWindowProcW;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DQM4DummyDxProbeWnd";
    RegisterClassExW(&wc);

    HWND dummyHwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
        0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);
    if (!dummyHwnd) {
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 0;
    }

    void* addrPresent     = nullptr;
    void* addrPresent1    = nullptr;
    void* addrResize      = nullptr;
    void* addrExecLists   = nullptr;
    void* addrCreateSC    = nullptr;
    void* addrPresentAlt  = nullptr;
    void* addrPresent1Alt = nullptr;
    void* addrResizeAlt   = nullptr;

    const bool hasD3D12 = (GetModuleHandleW(L"d3d12.dll") != nullptr);
    const bool hasD3D11 = (GetModuleHandleW(L"d3d11.dll") != nullptr);
    const bool preferD3D11 = hasD3D11 && !hasD3D12;
    if (preferD3D11) {
        if (!ProbeD3D11VTables(dummyHwnd, &addrPresent, &addrPresent1, &addrResize)) {
            ProbeD3D12VTables(dummyHwnd, &addrPresent, &addrPresent1, &addrResize, &addrExecLists, &addrCreateSC);
        }
    } else {
        if (ProbeD3D12VTables(dummyHwnd, &addrPresent, &addrPresent1, &addrResize, &addrExecLists, &addrCreateSC)) {
            if (hasD3D11) {
                ProbeD3D11VTables(dummyHwnd, &addrPresentAlt, &addrPresent1Alt, &addrResizeAlt);
                if (addrPresentAlt  == addrPresent)  addrPresentAlt  = nullptr;
                if (addrPresent1Alt == addrPresent1 || addrPresent1Alt == addrPresent) addrPresent1Alt = nullptr;
                if (addrResizeAlt   == addrResize)   addrResizeAlt   = nullptr;
            }
        } else {
            ProbeD3D11VTables(dummyHwnd, &addrPresent, &addrPresent1, &addrResize);
        }
    }

    DestroyWindow(dummyHwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    if (!addrPresent || !addrResize) {
        RLOG("ERROR: Failed to probe DXGI SwapChain vtables!");
        return 0;
    }

    if (MH_Initialize() != MH_OK && MH_Initialize() != MH_ERROR_ALREADY_INITIALIZED) {
        RLOG("ERROR: MH_Initialize failed!");
        return 0;
    }

    bool ok = true;
    {
        std::lock_guard<std::mutex> lk(g_WrapHookMutex);
        if (addrCreateSC) {
            if (MH_CreateHook(addrCreateSC, reinterpret_cast<void*>(&HookCreateSwapChainForHwnd),
                    reinterpret_cast<void**>(&g_OrigCreateSwapChainForHwnd)) == MH_OK) {
                MH_EnableHook(addrCreateSC);
            }
        }
        if (addrExecLists) {
            if (MH_CreateHook(addrExecLists, reinterpret_cast<void*>(&HookExecuteCommandLists),
                    reinterpret_cast<void**>(&g_OrigExecuteCommandLists)) == MH_OK) {
                if (MH_EnableHook(addrExecLists) == MH_OK) {
                    g_HookedExecListsTarget = addrExecLists;
                }
            }
        }
        if (MH_CreateHook(addrResize, reinterpret_cast<void*>(&HookResizeBuffers),
                reinterpret_cast<void**>(&g_OrigResizeBuffers)) == MH_OK) {
            MH_EnableHook(addrResize);
            RecordHookedAddrLocked(addrResize);
        } else {
            ok = false;
        }
        if (MH_CreateHook(addrPresent, reinterpret_cast<void*>(&HookPresent),
                reinterpret_cast<void**>(&g_OrigPresent)) == MH_OK) {
            MH_EnableHook(addrPresent);
            RecordHookedAddrLocked(addrPresent);
        } else {
            ok = false;
        }
        if (addrPresent1 && addrPresent1 != addrPresent) {
            if (MH_CreateHook(addrPresent1, reinterpret_cast<void*>(&HookPresent1),
                    reinterpret_cast<void**>(&g_OrigPresent1)) == MH_OK) {
                MH_EnableHook(addrPresent1);
                RecordHookedAddrLocked(addrPresent1);
            }
        }
        if (addrResizeAlt) {
            if (MH_CreateHook(addrResizeAlt, reinterpret_cast<void*>(&HookResizeBuffersAlt),
                    reinterpret_cast<void**>(&g_OrigResizeBuffersAlt)) == MH_OK) {
                MH_EnableHook(addrResizeAlt);
                RecordHookedAddrLocked(addrResizeAlt);
            }
        }
        if (addrPresentAlt) {
            if (MH_CreateHook(addrPresentAlt, reinterpret_cast<void*>(&HookPresentAlt),
                    reinterpret_cast<void**>(&g_OrigPresentAlt)) == MH_OK) {
                MH_EnableHook(addrPresentAlt);
                RecordHookedAddrLocked(addrPresentAlt);
            }
        }
        if (addrPresent1Alt && addrPresent1Alt != addrPresentAlt) {
            if (MH_CreateHook(addrPresent1Alt, reinterpret_cast<void*>(&HookPresent1Alt),
                    reinterpret_cast<void**>(&g_OrigPresent1Alt)) == MH_OK) {
                MH_EnableHook(addrPresent1Alt);
                RecordHookedAddrLocked(addrPresent1Alt);
            }
        }
    }

    TryInstallXInputHook();

    g_HooksInstalled.store(ok, std::memory_order_relaxed);
    RLOG("DXGI Render Hooks installed (%s): CreateSC=%p Present=%p Present1=%p Resize=%p ExecLists=%p AltPresent=%p",
        ok ? "OK" : "PARTIAL", addrCreateSC, addrPresent, addrPresent1, addrResize, addrExecLists, addrPresentAlt);
    return 0;
}

} // namespace

void StartRenderHook(FnRenderLog logFn) {
    g_Log = logFn;
    g_ShuttingDown.store(false, std::memory_order_relaxed);
    if (!g_InitThread) {
        g_InitThread = CreateThread(nullptr, 0, RenderHookInitThread, nullptr, 0, nullptr);
    }
}

void ShutdownRenderHook() {
    g_ShuttingDown.store(true, std::memory_order_relaxed);
    if (g_InitThread) {
        WaitForSingleObject(g_InitThread, 1000);
        CloseHandle(g_InitThread);
        g_InitThread = nullptr;
    }
    DetachWndProc();
    if (g_HooksInstalled.exchange(false)) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
    }
    std::lock_guard<std::mutex> lk(g_RenderMutex);
    if (g_ImGuiReady) {
        if (g_Api == RenderApi::D3D12) {
            WaitForD3D12GpuIdle();
            ImGui_ImplDX12_Shutdown();
        } else if (g_Api == RenderApi::D3D11) {
            ImGui_ImplDX11_Shutdown();
        }
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_ImGuiReady = false;
    }
    ReleaseD3D12BackBuffers();
    for (UINT i = 0; i < kMaxBuffers; ++i) {
        if (g_D3D12Frames[i].CommandAllocator) { g_D3D12Frames[i].CommandAllocator->Release(); g_D3D12Frames[i].CommandAllocator = nullptr; }
    }
    if (g_D3D12CmdList)    { g_D3D12CmdList->Release(); g_D3D12CmdList = nullptr; }
    if (g_D3D12Fence)      { g_D3D12Fence->Release();   g_D3D12Fence = nullptr; }
    if (g_D3D12FenceEvent) { CloseHandle(g_D3D12FenceEvent); g_D3D12FenceEvent = nullptr; }
    if (g_D3D12SrvHeap)    { g_D3D12SrvHeap->Release(); g_D3D12SrvHeap = nullptr; }
    if (g_D3D12RtvHeap)    { g_D3D12RtvHeap->Release(); g_D3D12RtvHeap = nullptr; }
    if (g_D3D12SwapChain3) { g_D3D12SwapChain3->Release(); g_D3D12SwapChain3 = nullptr; }
    if (g_D3D12Queue)      { g_D3D12Queue->Release();   g_D3D12Queue = nullptr; }
    if (g_D3D12Device)     { g_D3D12Device->Release();  g_D3D12Device = nullptr; }
    if (g_D3D11Rtv)        { g_D3D11Rtv->Release();     g_D3D11Rtv = nullptr; }
    if (g_D3D11Context)    { g_D3D11Context->Release(); g_D3D11Context = nullptr; }
    if (g_D3D11Device)     { g_D3D11Device->Release();  g_D3D11Device = nullptr; }
    g_SharedCjkFontData.clear();
    g_SharedCjkFontData.shrink_to_fit();
}

ImFont* GetModFontRegular() { return g_FontRegular; }
ImFont* GetModFontBold()    { return g_FontBold ? g_FontBold : g_FontRegular; }
bool    IsMenuGamepadMode() { return g_GamepadMode.load(std::memory_order_relaxed); }

void SetMenuHotkey(int vk) {
    if (vk < 0 || vk > 254) vk = VK_F9;
    g_MenuHotkeyVk.store(vk, std::memory_order_relaxed);
}

int GetMenuHotkey() {
    return g_MenuHotkeyVk.load(std::memory_order_relaxed);
}

int ParseMenuKeyString(const wchar_t* text, int fallbackVk) {
    if (!text) return fallbackVk;
    std::wstring s;
    for (const wchar_t* p = text; *p; ++p) {
        if (!iswspace(*p)) s.push_back(static_cast<wchar_t>(towupper(*p)));
    }
    if (s.empty()) return fallbackVk;

    if (s == L"NONE" || s == L"OFF" || s == L"DISABLED" || s == L"0") return 0;

    // Function keys F1..F24
    if (s.size() >= 2 && s[0] == L'F' && iswdigit(s[1])) {
        wchar_t* endp = nullptr;
        long n = wcstol(s.c_str() + 1, &endp, 10);
        if (endp && *endp == L'\0' && n >= 1 && n <= 24) {
            return VK_F1 + static_cast<int>(n - 1);
        }
    }

    // Numpad Num0..Num9 / Numpad0..Numpad9
    if ((s.rfind(L"NUM", 0) == 0 && s.size() == 4 && iswdigit(s[3])) ||
        (s.rfind(L"NUMPAD", 0) == 0 && s.size() == 7 && iswdigit(s[6]))) {
        wchar_t d = s.back();
        return VK_NUMPAD0 + (d - L'0');
    }

    struct KeyAlias { const wchar_t* name; int vk; };
    static constexpr KeyAlias kAliases[] = {
        { L"INSERT",      VK_INSERT   }, { L"INS",        VK_INSERT   },
        { L"DELETE",      VK_DELETE   }, { L"DEL",        VK_DELETE   },
        { L"HOME",        VK_HOME     },
        { L"END",         VK_END      },
        { L"PAGEUP",      VK_PRIOR    }, { L"PGUP",       VK_PRIOR    },
        { L"PAGEDOWN",    VK_NEXT     }, { L"PGDN",       VK_NEXT     },
        { L"PAUSE",       VK_PAUSE    }, { L"BREAK",      VK_PAUSE    },
        { L"SCROLLLOCK",  VK_SCROLL   }, { L"SCROLL",     VK_SCROLL   },
        { L"PRINTSCREEN", VK_SNAPSHOT }, { L"PRTSC",      VK_SNAPSHOT },
        { L"TAB",         VK_TAB      },
        { L"BACKSPACE",   VK_BACK     },
        { L"TILDE",       VK_OEM_3    }, { L"GRAVE",      VK_OEM_3    }, { L"`", VK_OEM_3 }, { L"~", VK_OEM_3 },
        { L"MINUS",       VK_OEM_MINUS}, { L"-",          VK_OEM_MINUS},
        { L"PLUS",        VK_OEM_PLUS }, { L"EQUALS",     VK_OEM_PLUS }, { L"=", VK_OEM_PLUS },
        { L"[",           VK_OEM_4    }, { L"]",          VK_OEM_6    }, { L"\\", VK_OEM_5 },
        { L"NUM*",        VK_MULTIPLY }, { L"NUMMULTIPLY",VK_MULTIPLY },
        { L"NUM+",        VK_ADD      }, { L"NUMADD",     VK_ADD      },
        { L"NUM-",        VK_SUBTRACT }, { L"NUMSUBTRACT",VK_SUBTRACT },
        { L"NUM/",        VK_DIVIDE   }, { L"NUMDIVIDE",  VK_DIVIDE   },
        { L"NUM.",        VK_DECIMAL  }, { L"NUMDECIMAL", VK_DECIMAL  },
    };
    for (const auto& a : kAliases) {
        if (s == a.name) return a.vk;
    }

    // Single ASCII letter A-Z or digit 0-9
    if (s.size() == 1) {
        wchar_t ch = s[0];
        if ((ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9')) {
            return static_cast<int>(ch);
        }
    }

    // Hex (0x..) or decimal virtual-key code
    wchar_t* endp = nullptr;
    int base = (s.size() > 2 && s[0] == L'0' && s[1] == L'X') ? 16 : 10;
    long v = wcstol(s.c_str(), &endp, base);
    if (endp && *endp == L'\0' && v >= 1 && v <= 254) {
        return static_cast<int>(v);
    }

    return fallbackVk;
}

std::string FormatMenuKeyName(int vk) {
    if (vk <= 0) return "None";
    if (vk >= VK_F1 && vk <= VK_F24) {
        return "F" + std::to_string(vk - VK_F1 + 1);
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return "Num" + std::to_string(vk - VK_NUMPAD0);
    }
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        return std::string(1, static_cast<char>(vk));
    }
    switch (vk) {
    case VK_INSERT:    return "Insert";
    case VK_DELETE:    return "Delete";
    case VK_HOME:      return "Home";
    case VK_END:       return "End";
    case VK_PRIOR:     return "PageUp";
    case VK_NEXT:      return "PageDown";
    case VK_PAUSE:     return "Pause";
    case VK_SCROLL:    return "ScrollLock";
    case VK_SNAPSHOT:  return "PrintScreen";
    case VK_TAB:       return "Tab";
    case VK_BACK:      return "Backspace";
    case VK_OEM_3:     return "Tilde";
    case VK_OEM_MINUS: return "Minus";
    case VK_OEM_PLUS:  return "Plus";
    case VK_MULTIPLY:  return "Num*";
    case VK_ADD:       return "Num+";
    case VK_SUBTRACT:  return "Num-";
    case VK_DIVIDE:    return "Num/";
    case VK_DECIMAL:   return "Num.";
    default: {
        char buf[16];
        snprintf(buf, sizeof(buf), "0x%02X", vk & 0xFF);
        return std::string(buf);
    }
    }
}
