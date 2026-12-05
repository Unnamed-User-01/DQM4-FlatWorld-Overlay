#define WIN32_LEAN_AND_MEAN
#include "overlay.h"
#include <objbase.h>
#ifdef DrawText
#undef DrawText
#endif
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dcomp.h>
#include <dwrite.h>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <unordered_map>
#include <mutex>
#include <atomic>

namespace {

// Minimal XInput structs so we load xinput1_4 / 1_3 / 9_1_0 dynamically without linking xinput.lib
struct XInputGamepad {
    WORD  wButtons;
    BYTE  bLeftTrigger;
    BYTE  bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};
struct XInputState {
    DWORD         dwPacketNumber;
    XInputGamepad Gamepad;
};
using FnXInputGetState = DWORD(WINAPI*)(DWORD dwUserIndex, XInputState* pState);
constexpr WORD kXInputLB = 0x0100; // XINPUT_GAMEPAD_LEFT_SHOULDER

using FnD2D1CreateFactory      = HRESULT(WINAPI*)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
using FnDWriteCreateFactory    = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
using FnD3D11CreateDevice      = HRESULT(WINAPI*)(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
using FnDCompositionCreateDev  = HRESULT(WINAPI*)(IDXGIDevice*, REFIID, void**);

static HANDLE g_OverlayThread = nullptr;
static HANDLE g_FrameReadyEvent = nullptr;
static std::atomic<bool> g_Shutdown{ false };
static std::atomic<bool> g_OverlayActiveFast{ false };
static std::atomic<bool> g_FieldAllowed{ false };
static std::atomic<ULONGLONG> g_LastFieldHeartbeat{ 0 };
static std::atomic<int32_t> g_OverlayLang{ 1 }; // Default EN until Game Thread reports GetLanguage()
static std::mutex g_LabelMutex;
static OverlayOfficialLabels g_OfficialLabels;

struct OverlayLocalizedStrings {
    const wchar_t* levelFallback;
    const wchar_t* rankFallback;
    const wchar_t* sizeSmall;
    const wchar_t* sizeLarge;
    const wchar_t* recruited;
    const wchar_t* seen;
    const wchar_t* unseen;
    const wchar_t* dropFallback;
    const wchar_t* rareFallback;
    const wchar_t* colonSep;
    const wchar_t* unknownName;
    const wchar_t* unknownFamily;
};

static const OverlayLocalizedStrings& GetOverlayStrings(int32_t langId) {
    // DQM4 Language enum: 0=JA, 1=EN, 2=FR, 3=IT, 4=DE, 5=ES, 6=ZH-TW, 7=ZH-CN, 8=KO
    static const OverlayLocalizedStrings kLangs[9] = {
        // 0: JA-JP
        { L"Lv.", L"\u30E9\u30F3\u30AF", L"S", L"L", L"\u2713 \u4EF2\u9593\u6E08", L"\u25CF \u78BA\u8A8D\u6E08", L"\u2605 \u672A\u767A\u898B", L"\u901A\u5E38", L"\u30EC\u30A2", L": ", L"\u30E2\u30F3\u30B9\u30BF\u30FC", L"\u4E0D\u660E" },
        // 1: EN-GB
        { L"Lv.", L"Rank", L"S", L"L", L"\u2713 Recruited", L"\u25CF Seen", L"\u2605 New", L"Common", L"Rare", L": ", L"Monster", L"Unknown" },
        // 2: FR-FR
        { L"Niv.", L"Rang", L"P", L"G", L"\u2713 Recrut\u00E9", L"\u25CF Vu", L"\u2605 Nouveau", L"Habituel", L"Rare", L" : ", L"Monstre", L"Inconnu" },
        // 3: IT-IT
        { L"Lv.", L"Rango", L"P", L"G", L"\u2713 Reclutato", L"\u25CF Visto", L"\u2605 Nuovo", L"Comune", L"Raro", L": ", L"Mostro", L"Sconosciuto" },
        // 4: DE-DE
        { L"Lv.", L"Rang", L"S", L"L", L"\u2713 Rekrutiert", L"\u25CF Gesehen", L"\u2605 Neu", L"Normal", L"Selten", L": ", L"Monster", L"Unbekannt" },
        // 5: ES-ES
        { L"Nv.", L"Rango", L"P", L"G", L"\u2713 Reclutado", L"\u25CF Visto", L"\u2605 Nuevo", L"Com\u00FAn", L"Raro", L": ", L"Monstruo", L"Desconocido" },
        // 6: ZH-TW
        { L"Lv.", L"\u4F4D\u968E", L"S", L"L", L"\u2713 \u5DF2\u62DB\u52DF", L"\u25CF \u5DF2\u9047\u898B", L"\u2605 \u65B0\u767C\u73FE", L"\u666E\u901A", L"\u7A00\u6709", L": ", L"\u602A\u7269", L"\u672A\u77E5" },
        // 7: ZH-CN
        { L"Lv.", L"\u4F4D\u9636", L"S", L"L", L"\u2713 \u5DF2\u62DB\u52DF", L"\u25CF \u5DF2\u9047\u89C1", L"\u2605 \u65B0\u53D1\u73B0", L"\u666E\u901A", L"\u7A00\u6709", L": ", L"\u602A\u7269", L"\u672A\u77E5" },
        // 8: KO-KR
        { L"Lv.", L"\uB7AD\uD06C", L"S", L"L", L"\u2713 \uB3D9\uB8CC", L"\u25CF \uBC1C\uACAC", L"\u2605 \uC2E0\uADDC", L"\uC77C\uBC18", L"\uB808\uC5B4", L": ", L"\uBAAC\uC2A4\uD130", L"\uBBF8\uC0C1" },
    };
    if (langId >= 0 && langId < 9) return kLangs[langId];
    return kLangs[1];
}

// Overlay settings (updated from main thread / GUI)
static std::mutex g_CfgMutex;
static bool  g_OvlEnabled     = true;
static int   g_OvlTriggerMode = 0;      // 0 = Hold, 1 = Toggle, 2 = Always
static bool  g_OvlShowLoot    = true;
static bool  g_OvlCompact     = false;
static float g_OvlMaxDistCm   = 4000.0f;
static float g_OvlScale       = 1.00f;

// Shared camera & monster data
static std::mutex g_DataMutex;
static OverlayCamera g_Camera{};
static std::vector<OverlayMonsterInfo> g_Monsters;

static HMODULE g_hXInput = nullptr;
static FnXInputGetState g_XInputGetState = nullptr;
static HMODULE g_hD2D1 = nullptr;
static HMODULE g_hDWrite = nullptr;
static HMODULE g_hD3D11 = nullptr;
static HMODULE g_hDComp = nullptr;

static void InitDynamicLibs() {
    if (!g_XInputGetState) {
        const wchar_t* dlls[] = { L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll" };
        for (const wchar_t* name : dlls) {
            g_hXInput = LoadLibraryW(name);
            if (g_hXInput) {
                g_XInputGetState = reinterpret_cast<FnXInputGetState>(GetProcAddress(g_hXInput, "XInputGetState"));
                if (g_XInputGetState) break;
            }
        }
    }
    if (!g_hD2D1)   g_hD2D1   = LoadLibraryW(L"d2d1.dll");
    if (!g_hDWrite) g_hDWrite = LoadLibraryW(L"dwrite.dll");
    if (!g_hD3D11)  g_hD3D11  = LoadLibraryW(L"d3d11.dll");
    if (!g_hDComp)  g_hDComp  = LoadLibraryW(L"dcomp.dll");
}

static bool IsTriggerPressedNow() {
    if ((GetAsyncKeyState(VK_LMENU) & 0x8000) != 0) return true;
    if (g_XInputGetState) {
        for (DWORD idx = 0; idx < 4; ++idx) {
            XInputState st{};
            if (g_XInputGetState(idx, &st) == ERROR_SUCCESS) {
                if ((st.Gamepad.wButtons & kXInputLB) != 0) return true;
            }
        }
    }
    return false;
}

static HWND FindGameMainWindow() {
    struct FindCtx {
        DWORD pid;
        HWND  best;
        LONG  bestArea;
    } ctx{ GetCurrentProcessId(), nullptr, 0 };

    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<FindCtx*>(lp);
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != c->pid) return TRUE;
        if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
        wchar_t cls[64] = { 0 };
        GetClassNameW(h, cls, 64);
        if (wcscmp(cls, L"DQM4FlatWorldSettingsWnd") == 0 ||
            wcscmp(cls, L"DQM4MonsterOverlayWnd") == 0) return TRUE;
        RECT rc{};
        if (GetClientRect(h, &rc)) {
            LONG area = (rc.right - rc.left) * (rc.bottom - rc.top);
            if (area > c->bestArea && (rc.right - rc.left) >= 640 && (rc.bottom - rc.top) >= 360) {
                c->bestArea = area;
                c->best = h;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.best;
}

static bool IsGameWindowFocused(HWND gameHwnd) {
    if (!gameHwnd || !IsWindowVisible(gameHwnd) || IsIconic(gameHwnd)) return false;
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (fg == gameHwnd) return true;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    return fgPid == GetCurrentProcessId();
}

// UE5 Camera World-to-Screen projection (supports both 16:9 and Hor+ Ultrawide!)
static bool ProjectWorldToScreen(
    const OverlayCamera& cam,
    double wx, double wy, double wz,
    float viewW, float viewH,
    float& outX, float& outY, float& outDistCm)
{
    if (!cam.valid || viewW < 100.0f || viewH < 100.0f) return false;

    const double dx = wx - cam.x;
    const double dy = wy - cam.y;
    const double dz = wz - cam.z;
    const double distSq = dx * dx + dy * dy + dz * dz;
    outDistCm = static_cast<float>(std::sqrt(distSq));

    constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
    const double sp = std::sin(cam.pitch * kDeg2Rad);
    const double cp = std::cos(cam.pitch * kDeg2Rad);
    const double sy = std::sin(cam.yaw   * kDeg2Rad);
    const double cy = std::cos(cam.yaw   * kDeg2Rad);
    const double sr = std::sin(cam.roll  * kDeg2Rad);
    const double cr = std::cos(cam.roll  * kDeg2Rad);

    // UE5 FRotationMatrix axes (X=Forward, Y=Right, Z=Up)
    const double fwdX = cp * cy;
    const double fwdY = cp * sy;
    const double fwdZ = sp;

    const double rgtX = sr * sp * cy - cr * sy;
    const double rgtY = sr * sp * sy + cr * cy;
    const double rgtZ = -sr * cp;

    const double upX  = -(cr * sp * cy + sr * sy);
    const double upY  = cy * sr - cr * sp * sy;
    const double upZ  = cr * cp;

    const double xCam = dx * fwdX + dy * fwdY + dz * fwdZ;
    if (xCam <= 25.0) return false; // Behind camera or clipped

    const double yCam = dx * rgtX + dy * rgtY + dz * rgtZ;
    const double zCam = dx * upX  + dy * upY  + dz * upZ;

    double fovDeg = cam.fovDeg;
    if (fovDeg < 20.0 || fovDeg > 160.0) fovDeg = 64.0;
    const double tanHalfFov = std::tan(fovDeg * 0.5 * kDeg2Rad);
    if (tanHalfFov <= 0.001) return false;

    // UE5 default AspectRatio_MaintainXFOV: MinimalViewInfo.FOV is the full horizontal FOV across viewW
    // (works identically for 16:9, 16:10, 21:9, and 32:9 displays!)
    const double focal = (static_cast<double>(viewW) * 0.5) / tanHalfFov;

    outX = static_cast<float>(viewW * 0.5 + (yCam / xCam) * focal);
    outY = static_cast<float>(viewH * 0.5 - (zCam / xCam) * focal);

    return (outX > -180.0f && outX < viewW + 180.0f && outY > -280.0f && outY < viewH + 140.0f);
}

static const wchar_t* GetRankLetter(int32_t rank) {
    static const wchar_t* kRanks[9] = { L"G", L"F", L"E", L"D", L"C", L"B", L"A", L"S", L"X" };
    if (rank >= 0 && rank < 9) return kRanks[rank];
    return L"?";
}

static D2D1_COLOR_F GetRankColor(int32_t rank) {
    switch (rank) {
    case 0: return D2D1::ColorF(0.76f, 0.49f, 0.24f, 1.0f); // G - Bronze
    case 1: return D2D1::ColorF(0.80f, 0.56f, 0.28f, 1.0f); // F - Copper
    case 2: return D2D1::ColorF(0.68f, 0.72f, 0.78f, 1.0f); // E - Pewter
    case 3: return D2D1::ColorF(0.78f, 0.83f, 0.90f, 1.0f); // D - Silver
    case 4: return D2D1::ColorF(0.42f, 0.76f, 0.95f, 1.0f); // C - Sky Silver
    case 5: return D2D1::ColorF(0.95f, 0.76f, 0.24f, 1.0f); // B - Gold
    case 6: return D2D1::ColorF(0.98f, 0.62f, 0.18f, 1.0f); // A - Deep Gold
    case 7: return D2D1::ColorF(0.96f, 0.32f, 0.42f, 1.0f); // S - Crimson Gold
    case 8: return D2D1::ColorF(0.78f, 0.42f, 0.98f, 1.0f); // X - Prismatic Violet
    default: return D2D1::ColorF(0.70f, 0.70f, 0.75f, 1.0f);
    }
}

static D2D1_COLOR_F GetLineageColor(int32_t lineage) {
    // Distinct authentic DQM family tile colors (0..7)
    switch (lineage) {
    case 0: return D2D1::ColorF(0.18f, 0.56f, 0.92f, 1.0f); // Slime - Blue
    case 1: return D2D1::ColorF(0.80f, 0.25f, 0.24f, 1.0f); // Dragon - Crimson
    case 2: return D2D1::ColorF(0.24f, 0.66f, 0.34f, 1.0f); // Nature - Forest Green
    case 3: return D2D1::ColorF(0.72f, 0.44f, 0.18f, 1.0f); // Beast - Warm Brown (matches screenshot!)
    case 4: return D2D1::ColorF(0.46f, 0.52f, 0.60f, 1.0f); // Material - Steel
    case 5: return D2D1::ColorF(0.56f, 0.24f, 0.74f, 1.0f); // Demon - Purple
    case 6: return D2D1::ColorF(0.34f, 0.28f, 0.56f, 1.0f); // Undead - Indigo
    case 7: return D2D1::ColorF(0.82f, 0.64f, 0.16f, 1.0f); // ??? - Royal Gold
    default: return D2D1::ColorF(0.42f, 0.46f, 0.54f, 1.0f);
    }
}

static void DrawFamilyIcon(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, float x, float y, float sz, int32_t lineage) {
    // Rounded colored square tile
    D2D1_ROUNDED_RECT tile{ D2D1::RectF(x, y, x + sz, y + sz), sz * 0.22f, sz * 0.22f };
    brush->SetColor(GetLineageColor(lineage));
    rt->FillRoundedRectangle(tile, brush);

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f));
    const float cx = x + sz * 0.5f;
    const float cy = y + sz * 0.5f;
    const float r  = sz * 0.28f;

    switch (lineage) {
    case 0: { // Slime silhouette (teardrop + eyes)
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + r * 0.35f), r * 1.05f, r * 0.78f), brush);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy - r * 0.55f), r * 0.28f, r * 0.45f), brush);
        break;
    }
    case 1: { // Dragon (bold diamond fang/wing)
        rt->DrawLine(D2D1::Point2F(cx - r, cy - r * 0.7f), D2D1::Point2F(cx, cy + r * 0.9f), brush, sz * 0.13f);
        rt->DrawLine(D2D1::Point2F(cx + r, cy - r * 0.7f), D2D1::Point2F(cx, cy + r * 0.9f), brush, sz * 0.13f);
        rt->DrawLine(D2D1::Point2F(cx - r * 0.8f, cy - r * 0.1f), D2D1::Point2F(cx + r * 0.8f, cy - r * 0.1f), brush, sz * 0.11f);
        break;
    }
    case 2: { // Nature (leaf)
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy - r * 0.1f), r * 0.85f, r * 0.65f), brush);
        rt->DrawLine(D2D1::Point2F(cx - r * 0.8f, cy + r * 0.9f), D2D1::Point2F(cx + r * 0.5f, cy - r * 0.6f), brush, sz * 0.11f);
        break;
    }
    case 3: { // Beast (paw pad + 3 toes, matching the screenshot!)
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + r * 0.45f), r * 0.78f, r * 0.58f), brush);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - r * 0.75f, cy - r * 0.35f), r * 0.28f, r * 0.34f), brush);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy - r * 0.70f), r * 0.28f, r * 0.36f), brush);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + r * 0.75f, cy - r * 0.35f), r * 0.28f, r * 0.34f), brush);
        break;
    }
    case 4: { // Material (cube / gear block)
        rt->FillRectangle(D2D1::RectF(cx - r * 0.8f, cy - r * 0.8f, cx + r * 0.8f, cy + r * 0.8f), brush);
        brush->SetColor(GetLineageColor(lineage));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 0.32f, r * 0.32f), brush);
        break;
    }
    case 5: { // Demon (horns + face)
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + r * 0.25f), r * 0.75f, r * 0.65f), brush);
        rt->DrawLine(D2D1::Point2F(cx - r * 0.5f, cy - r * 0.2f), D2D1::Point2F(cx - r * 1.0f, cy - r * 0.95f), brush, sz * 0.13f);
        rt->DrawLine(D2D1::Point2F(cx + r * 0.5f, cy - r * 0.2f), D2D1::Point2F(cx + r * 1.0f, cy - r * 0.95f), brush, sz * 0.13f);
        break;
    }
    case 6: { // Undead (skull)
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy - r * 0.15f), r * 0.85f, r * 0.72f), brush);
        rt->FillRectangle(D2D1::RectF(cx - r * 0.48f, cy + r * 0.35f, cx + r * 0.48f, cy + r * 0.95f), brush);
        brush->SetColor(GetLineageColor(lineage));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - r * 0.32f, cy - r * 0.15f), r * 0.20f, r * 0.22f), brush);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + r * 0.32f, cy - r * 0.15f), r * 0.20f, r * 0.22f), brush);
        break;
    }
    default: { // ??? (bold star / cross)
        rt->DrawLine(D2D1::Point2F(cx - r, cy), D2D1::Point2F(cx + r, cy), brush, sz * 0.14f);
        rt->DrawLine(D2D1::Point2F(cx, cy - r), D2D1::Point2F(cx, cy + r), brush, sz * 0.14f);
        rt->DrawLine(D2D1::Point2F(cx - r * 0.65f, cy - r * 0.65f), D2D1::Point2F(cx + r * 0.65f, cy + r * 0.65f), brush, sz * 0.10f);
        rt->DrawLine(D2D1::Point2F(cx + r * 0.65f, cy - r * 0.65f), D2D1::Point2F(cx - r * 0.65f, cy + r * 0.65f), brush, sz * 0.10f);
        break;
    }
    }
}

// Language-independent owned-copy counter pill: [storage box icon + "×N"]
// Counts all currently owned copies across Main Party + Reserve + Monster Paddock.
static void DrawOwnedCountPill(
    ID2D1RenderTarget* rt, ID2D1SolidColorBrush* brush, IDWriteTextFormat* fmtBadge,
    float x, float y, float w, float h, float sc,
    int32_t ownedCount, const std::wstring& cntTxt)
{
    const bool hasAny = (ownedCount > 0);
    const D2D1_COLOR_F bgCol = hasAny
        ? D2D1::ColorF(0.12f, 0.34f, 0.30f, 0.94f)
        : D2D1::ColorF(0.16f, 0.18f, 0.24f, 0.88f);
    const D2D1_COLOR_F bdCol = hasAny
        ? D2D1::ColorF(0.32f, 0.82f, 0.66f, 0.78f)
        : D2D1::ColorF(0.45f, 0.50f, 0.60f, 0.45f);
    const D2D1_COLOR_F fgCol = hasAny
        ? D2D1::ColorF(0.95f, 1.00f, 0.98f, 1.00f)
        : D2D1::ColorF(0.68f, 0.72f, 0.80f, 0.92f);

    D2D1_ROUNDED_RECT pill{ D2D1::RectF(x, y, x + w, y + h), 4.0f * sc, 4.0f * sc };
    brush->SetColor(bgCol);
    rt->FillRoundedRectangle(pill, brush);
    brush->SetColor(bdCol);
    rt->DrawRoundedRectangle(pill, brush, 0.9f * sc);

    // Crisp storage chest / monster-box vector icon on the left side of the pill
    const float boxSz = 10.0f * sc;
    const float bx    = x + 4.5f * sc;
    const float by    = y + (h - boxSz) * 0.5f;
    const float lidH  = boxSz * 0.28f;
    const float bodyT = by + lidH + boxSz * 0.09f;
    brush->SetColor(fgCol);
    rt->FillRoundedRectangle(D2D1::RoundedRect(
        D2D1::RectF(bx, by + boxSz * 0.04f, bx + boxSz, by + boxSz * 0.04f + lidH),
        boxSz * 0.12f, boxSz * 0.12f), brush);
    rt->FillRoundedRectangle(D2D1::RoundedRect(
        D2D1::RectF(bx + boxSz * 0.07f, bodyT, bx + boxSz * 0.93f, by + boxSz * 0.96f),
        boxSz * 0.12f, boxSz * 0.12f), brush);
    // Center clasp notch
    const float bcx = bx + boxSz * 0.50f;
    brush->SetColor(bgCol);
    rt->FillRoundedRectangle(D2D1::RoundedRect(
        D2D1::RectF(bcx - boxSz * 0.16f, bodyT + boxSz * 0.12f, bcx + boxSz * 0.16f, bodyT + boxSz * 0.29f),
        boxSz * 0.06f, boxSz * 0.06f), brush);

    // Count text ("×0", "×1", "×3", ...)
    brush->SetColor(fgCol);
    rt->DrawText(cntTxt.c_str(), (UINT32)cntTxt.size(), fmtBadge,
        D2D1::RectF(bx + boxSz + 2.0f * sc, y, x + w - 3.0f * sc, y + h), brush);
}

struct ProjectedCard {
    OverlayMonsterInfo info;
    float sx = 0.0f;
    float sy = 0.0f;
    float distCm = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float left = 0.0f;
    float top = 0.0f;
};

// Cached text width helper: eliminates ~80 IDWriteTextLayout COM allocations per frame!
static std::unordered_map<std::wstring, float> g_TextWidthCache;

static float MeasureTextW(IDWriteFactory* dw, IDWriteTextFormat* fmt, wchar_t fmtTag, const std::wstring& text) {
    if (text.empty() || !dw || !fmt) return 0.0f;
    std::wstring key;
    key.reserve(text.size() + 2);
    key.push_back(fmtTag);
    key.push_back(L'|');
    key.append(text);
    auto it = g_TextWidthCache.find(key);
    if (it != g_TextWidthCache.end()) return it->second;

    IDWriteTextLayout* layout = nullptr;
    float width = (float)text.size() * 8.0f;
    if (SUCCEEDED(dw->CreateTextLayout(text.c_str(), (UINT32)text.size(), fmt, 1000.0f, 100.0f, &layout)) && layout) {
        DWRITE_TEXT_METRICS m{};
        layout->GetMetrics(&m);
        width = m.widthIncludingTrailingWhitespace;
        layout->Release();
    }
    if (g_TextWidthCache.size() > 2048) g_TextWidthCache.clear();
    g_TextWidthCache.emplace(std::move(key), width);
    return width;
}

static LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI OverlayThreadProc(LPVOID) {
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    InitDynamicLibs();
    if (!g_hD2D1 || !g_hDWrite || !g_hD3D11 || !g_hDComp) {
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 0;
    }

    auto fnD2DCreate    = reinterpret_cast<FnD2D1CreateFactory>(GetProcAddress(g_hD2D1, "D2D1CreateFactory"));
    auto fnDWriteCreate = reinterpret_cast<FnDWriteCreateFactory>(GetProcAddress(g_hDWrite, "DWriteCreateFactory"));
    auto fnD3D11Create  = reinterpret_cast<FnD3D11CreateDevice>(GetProcAddress(g_hD3D11, "D3D11CreateDevice"));
    auto fnDCompCreate  = reinterpret_cast<FnDCompositionCreateDev>(GetProcAddress(g_hDComp, "DCompositionCreateDevice"));
    if (!fnD2DCreate || !fnDWriteCreate || !fnD3D11Create || !fnDCompCreate) {
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 0;
    }

    // 1. Hardware D3D11 device + DXGI device/factory (100% GPU rendered, zero CPU DIB / UpdateLayeredWindow copy!)
    ID3D11Device* d3dDevice = nullptr;
    ID3D11DeviceContext* d3dCtx = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };
    if (FAILED(fnD3D11Create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_SINGLETHREADED,
            levels, _countof(levels), D3D11_SDK_VERSION, &d3dDevice, &fl, &d3dCtx)) || !d3dDevice) {
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 0;
    }

    IDXGIDevice* dxgiDevice = nullptr;
    IDXGIAdapter* dxgiAdapter = nullptr;
    IDXGIFactory2* dxgiFactory = nullptr;
    if (FAILED(d3dDevice->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDevice)) ||
        FAILED(dxgiDevice->GetAdapter(&dxgiAdapter)) ||
        FAILED(dxgiAdapter->GetParent(__uuidof(IDXGIFactory2), (void**)&dxgiFactory))) {
        if (dxgiAdapter) dxgiAdapter->Release();
        if (dxgiDevice)  dxgiDevice->Release();
        if (d3dCtx)      d3dCtx->Release();
        d3dDevice->Release();
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 0;
    }

    // 2. Hardware Direct2D 1.1 device & device context + DirectWrite factory
    ID2D1Factory1* d2dFactory = nullptr;
    ID2D1Device* d2dDevice = nullptr;
    ID2D1DeviceContext* rt = nullptr;
    IDWriteFactory* dwFactory = nullptr;
    if (FAILED(fnD2DCreate(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), nullptr, (void**)&d2dFactory)) || !d2dFactory ||
        FAILED(d2dFactory->CreateDevice(dxgiDevice, &d2dDevice)) || !d2dDevice ||
        FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &rt)) || !rt ||
        FAILED(fnDWriteCreate(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&dwFactory)) || !dwFactory) {
        if (dwFactory)   dwFactory->Release();
        if (rt)          rt->Release();
        if (d2dDevice)   d2dDevice->Release();
        if (d2dFactory)  d2dFactory->Release();
        dxgiFactory->Release();
        dxgiAdapter->Release();
        dxgiDevice->Release();
        if (d3dCtx)      d3dCtx->Release();
        d3dDevice->Release();
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 0;
    }
    rt->SetDpi(96.0f, 96.0f);
    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    ID2D1SolidColorBrush* brush = nullptr;
    rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush);

    // 3. DirectComposition transparent click-through window (WS_EX_NOREDIRECTIONBITMAP = zero GDI surface!)
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = OverlayWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DQM4MonsterOverlayWnd";
    RegisterClassExW(&wc);

    HWND ovlHwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        wc.lpszClassName, L"", WS_POPUP,
        0, 0, 100, 100, nullptr, nullptr, wc.hInstance, nullptr);

    IDCompositionDevice* dcompDevice = nullptr;
    IDCompositionTarget* dcompTarget = nullptr;
    IDCompositionVisual* dcompVisual = nullptr;
    if (!ovlHwnd ||
        FAILED(fnDCompCreate(dxgiDevice, __uuidof(IDCompositionDevice), (void**)&dcompDevice)) || !dcompDevice ||
        FAILED(dcompDevice->CreateTargetForHwnd(ovlHwnd, TRUE, &dcompTarget)) || !dcompTarget ||
        FAILED(dcompDevice->CreateVisual(&dcompVisual)) || !dcompVisual) {
        if (dcompVisual) dcompVisual->Release();
        if (dcompTarget) dcompTarget->Release();
        if (dcompDevice) dcompDevice->Release();
        if (ovlHwnd)     DestroyWindow(ovlHwnd);
        if (brush)       brush->Release();
        dwFactory->Release();
        rt->Release();
        d2dDevice->Release();
        d2dFactory->Release();
        dxgiFactory->Release();
        dxgiAdapter->Release();
        dxgiDevice->Release();
        if (d3dCtx)      d3dCtx->Release();
        d3dDevice->Release();
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 0;
    }

    IDWriteTextFormat* fmtTitle = nullptr;
    IDWriteTextFormat* fmtSub   = nullptr;
    IDWriteTextFormat* fmtBadge = nullptr;
    IDWriteTextFormat* fmtLoot  = nullptr;
    float curFontScale = -1.0f;

    auto rebuildFonts = [&](float sc) {
        if (fabsf(sc - curFontScale) < 0.01f) return;
        curFontScale = sc;
        g_TextWidthCache.clear();
        if (fmtTitle) fmtTitle->Release();
        if (fmtSub)   fmtSub->Release();
        if (fmtBadge) fmtBadge->Release();
        if (fmtLoot)  fmtLoot->Release();
        fmtTitle = fmtSub = fmtBadge = fmtLoot = nullptr;

        dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 14.0f * sc, L"", &fmtTitle);
        dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f * sc, L"", &fmtSub);
        dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,      DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.0f * sc, L"", &fmtBadge);
        dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.5f * sc, L"", &fmtLoot);
        if (fmtBadge) {
            fmtBadge->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            fmtBadge->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    };

    IDXGISwapChain1* swapChain = nullptr;
    ID2D1Bitmap1* targetBmp = nullptr;
    int bufW = 0, bufH = 0;
    int lastWndX = -99999, lastWndY = -99999, lastWndW = 0, lastWndH = 0;

    auto bindBackBuffer = [&]() -> bool {
        if (!swapChain) return false;
        IDXGISurface* surface = nullptr;
        if (FAILED(swapChain->GetBuffer(0, __uuidof(IDXGISurface), (void**)&surface)) || !surface) return false;
        D2D1_BITMAP_PROPERTIES1 bmpProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        HRESULT hr = rt->CreateBitmapFromDxgiSurface(surface, &bmpProps, &targetBmp);
        surface->Release();
        if (FAILED(hr) || !targetBmp) return false;
        rt->SetTarget(targetBmp);
        return true;
    };

    auto ensureSwapChain = [&](int w, int h) -> bool {
        if (w <= 0 || h <= 0) return false;
        if (swapChain && targetBmp && bufW == w && bufH == h) return true;

        rt->SetTarget(nullptr);
        if (targetBmp) { targetBmp->Release(); targetBmp = nullptr; }

        if (!swapChain) {
            DXGI_SWAP_CHAIN_DESC1 scDesc{};
            scDesc.Width       = static_cast<UINT>(w);
            scDesc.Height      = static_cast<UINT>(h);
            scDesc.Format      = DXGI_FORMAT_B8G8R8A8_UNORM;
            scDesc.SampleDesc  = { 1, 0 };
            scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            scDesc.BufferCount = 2;
            scDesc.Scaling     = DXGI_SCALING_STRETCH;
            scDesc.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            scDesc.AlphaMode   = DXGI_ALPHA_MODE_PREMULTIPLIED;
            if (FAILED(dxgiFactory->CreateSwapChainForComposition(dxgiDevice, &scDesc, nullptr, &swapChain)) || !swapChain) {
                return false;
            }
            dcompVisual->SetContent(swapChain);
            dcompTarget->SetRoot(dcompVisual);
            dcompDevice->Commit();
        } else {
            if (FAILED(swapChain->ResizeBuffers(2, static_cast<UINT>(w), static_cast<UINT>(h), DXGI_FORMAT_B8G8R8A8_UNORM, 0))) {
                return false;
            }
        }

        if (!bindBackBuffer()) return false;
        bufW = w;
        bufH = h;
        return true;
    };

    struct SmoothCardPos {
        float x = 0.0f;
        float y = 0.0f;
        ULONGLONG lastSeenMs = 0;
    };
    std::unordered_map<uint64_t, SmoothCardPos> smoothMap;
    LARGE_INTEGER qpcFreq{}, lastRenderQpc{};
    QueryPerformanceFrequency(&qpcFreq);
    QueryPerformanceCounter(&lastRenderQpc);

    bool prevTrigger = false;
    bool toggleState = false;
    bool overlayVisible = false;
    HWND cachedGameHwnd = nullptr;
    ULONGLONG lastHwndCheck = 0;

    while (!g_Shutdown.load(std::memory_order_relaxed)) {
        // Pump any messages on our overlay window
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        bool enabled = true, showLoot = true, compact = false;
        int  trigMode = 0;
        float maxDistCm = 4000.0f, uiScale = 1.0f;
        {
            std::lock_guard<std::mutex> lk(g_CfgMutex);
            enabled   = g_OvlEnabled;
            trigMode  = g_OvlTriggerMode;
            showLoot  = g_OvlShowLoot;
            compact   = g_OvlCompact;
            maxDistCm = g_OvlMaxDistCm;
            uiScale   = g_OvlScale;
        }

        ULONGLONG now = GetTickCount64();
        if (!cachedGameHwnd || !IsWindow(cachedGameHwnd) || (now - lastHwndCheck) >= 1500) {
            cachedGameHwnd = FindGameMainWindow();
            lastHwndCheck = now;
        }

        const bool fieldOk = g_FieldAllowed.load(std::memory_order_relaxed) &&
            ((now - g_LastFieldHeartbeat.load(std::memory_order_relaxed)) < 600);
        const bool focused = IsGameWindowFocused(cachedGameHwnd);
        const bool trigNow = enabled && focused && IsTriggerPressedNow();
        // Only allow LB / Alt to toggle when actively exploring a field map (ignore menu tab presses!)
        if (fieldOk && trigMode == 1 && trigNow && !prevTrigger) {
            toggleState = !toggleState;
        }
        prevTrigger = trigNow;

        bool wantShow = false;
        if (enabled && focused && fieldOk) {
            if (trigMode == 0)      wantShow = trigNow;
            else if (trigMode == 1) wantShow = toggleState;
            else                    wantShow = true;
        }

        g_OverlayActiveFast.store(wantShow, std::memory_order_relaxed);

        if (!wantShow) {
            if (overlayVisible) {
                if (swapChain && targetBmp) {
                    rt->BeginDraw();
                    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
                    rt->EndDraw();
                    swapChain->Present(0, 0);
                }
                ShowWindow(ovlHwnd, SW_HIDE);
                overlayVisible = false;
                smoothMap.clear();
            }
            Sleep(20);
            continue;
        }

        // Compute exact frame delta for frame-rate-independent smoothing
        LARGE_INTEGER curQpc{};
        QueryPerformanceCounter(&curQpc);
        double elapsedSec = (qpcFreq.QuadPart > 0)
            ? static_cast<double>(curQpc.QuadPart - lastRenderQpc.QuadPart) / static_cast<double>(qpcFreq.QuadPart)
            : 0.016;
        // Pace smoothly up to ~120 Hz on GPU DirectComposition without busy-spinning at 200+ FPS
        if (overlayVisible && elapsedSec < 0.008) {
            DWORD waitMs = static_cast<DWORD>((0.008 - elapsedSec) * 1000.0);
            if (waitMs < 1) waitMs = 1;
            Sleep(waitMs);
            QueryPerformanceCounter(&curQpc);
            elapsedSec = (qpcFreq.QuadPart > 0)
                ? static_cast<double>(curQpc.QuadPart - lastRenderQpc.QuadPart) / static_cast<double>(qpcFreq.QuadPart)
                : 0.016;
        }
        lastRenderQpc = curQpc;
        float dtSec = static_cast<float>(elapsedSec);
        if (dtSec < 0.004f) dtSec = 0.004f;
        if (dtSec > 0.100f) dtSec = 0.100f;

        // Sync overlay position & size to game client rect
        RECT clientRc{};
        POINT ptTopLeft{ 0, 0 };
        if (!GetClientRect(cachedGameHwnd, &clientRc) || !ClientToScreen(cachedGameHwnd, &ptTopLeft)) {
            Sleep(16);
            continue;
        }
        const int cw = clientRc.right - clientRc.left;
        const int ch = clientRc.bottom - clientRc.top;
        if (cw < 200 || ch < 200 || !ensureSwapChain(cw, ch)) {
            Sleep(16);
            continue;
        }

        rebuildFonts(uiScale);

        // Snapshot latest camera & monsters
        OverlayCamera cam;
        std::vector<OverlayMonsterInfo> monsters;
        {
            std::lock_guard<std::mutex> lk(g_DataMutex);
            cam = g_Camera;
            monsters = g_Monsters;
        }

        // Project visible monsters within maxDistCm
        std::vector<ProjectedCard> cards;
        cards.reserve(monsters.size());
        const float sc = uiScale;

        for (const auto& m : monsters) {
            float sx = 0.0f, sy = 0.0f, distCm = 0.0f;
            if (!ProjectWorldToScreen(cam, m.worldX, m.worldY, m.worldZ, (float)cw, (float)ch, sx, sy, distCm)) {
                continue;
            }
            if (distCm > maxDistCm) continue;
            ProjectedCard pc;
            pc.info = m;
            pc.sx = sx;
            pc.sy = sy;
            pc.distCm = distCm;
            cards.push_back(std::move(pc));
        }

        // Sort closest first to pick top 24 nearest, then sort farthest-to-closest for painter's order
        std::sort(cards.begin(), cards.end(), [](const ProjectedCard& a, const ProjectedCard& b) {
            return a.distCm < b.distCm;
        });
        if (cards.size() > 24) cards.resize(24);

        // Compute card sizes using active game language + official game UIText labels
        const int32_t curLang = g_OverlayLang.load(std::memory_order_relaxed);
        const auto& loc = GetOverlayStrings(curLang);
        OverlayOfficialLabels offLbl;
        {
            std::lock_guard<std::mutex> lk(g_LabelMutex);
            offLbl = g_OfficialLabels;
        }
        const std::wstring lvLabel   = !offLbl.levelLabel.empty()      ? offLbl.levelLabel      : std::wstring(loc.levelFallback);
        const std::wstring rankLabel = !offLbl.rankLabel.empty()       ? offLbl.rankLabel       : std::wstring(loc.rankFallback);
        const std::wstring dropLabel = !offLbl.normalDropLabel.empty() ? offLbl.normalDropLabel : std::wstring(loc.dropFallback);
        const std::wstring rareLabel = !offLbl.rareDropLabel.empty()   ? offLbl.rareDropLabel   : std::wstring(loc.rareFallback);
        const std::wstring dropPrefix = dropLabel + loc.colonSep;
        const std::wstring rarePrefix = std::wstring(L"\u2605 ") + rareLabel + loc.colonSep;
        const float rankLblW = MeasureTextW(dwFactory, fmtSub, L'S', rankLabel);

        const float padX = 9.0f * sc;
        const float padY = 6.0f * sc;
        const float gap  = 5.0f * sc;
        for (auto& c : cards) {
            wchar_t lvNumBuf[24];
            swprintf_s(lvNumBuf, L"%d ", c.info.level > 0 ? c.info.level : 1);
            std::wstring titleTxt = lvLabel + (curLang == 2 ? L" " : L"") + lvNumBuf + (c.info.name.empty() ? loc.unknownName : c.info.name);
            const float titleW = MeasureTextW(dwFactory, fmtTitle, L'T', titleTxt);
            const float sizeW  = 18.0f * sc;
            const float rankW  = 20.0f * sc;
            const float iconSz = 16.0f * sc;
            wchar_t ownBuf[16];
            swprintf_s(ownBuf, L"\u00D7%d", c.info.ownedCount > 0 ? c.info.ownedCount : 0);
            const std::wstring ownTxt(ownBuf);
            const float ownW = 4.5f * sc + 10.0f * sc + 2.0f * sc + MeasureTextW(dwFactory, fmtBadge, L'B', ownTxt) + 5.0f * sc;

            if (compact) {
                const float statusDotW = 16.0f * sc;
                c.w = padX * 2.0f + iconSz + gap + titleW + gap + sizeW + gap + rankW + gap + ownW + gap + statusDotW;
                c.h = 26.0f * sc;
            } else {
                const wchar_t* stTxt = c.info.recruited ? loc.recruited : (c.info.seen ? loc.seen : loc.unseen);
                const float stW = MeasureTextW(dwFactory, fmtBadge, L'B', stTxt) + 12.0f * sc;
                float row1W = titleW + gap + sizeW + gap * 1.4f + stW;

                std::wstring famTxt = c.info.lineageName.empty() ? loc.unknownFamily : c.info.lineageName;
                float row2W = iconSz + gap + MeasureTextW(dwFactory, fmtSub, L'S', famTxt) + gap * 1.8f + ownW + gap * 1.6f + rankLblW + 4.0f * sc + rankW + 4.0f * sc;

                float row3W = 0.0f;
                bool hasLootRow = showLoot && c.info.recruited && (!c.info.normalDrop.empty() || !c.info.rareDrop.empty());
                int lootLines = 0;
                if (hasLootRow) {
                    if (!c.info.normalDrop.empty()) {
                        row3W = (std::max)(row3W, MeasureTextW(dwFactory, fmtLoot, L'L', dropPrefix + c.info.normalDrop));
                        ++lootLines;
                    }
                    if (!c.info.rareDrop.empty()) {
                        row3W = (std::max)(row3W, MeasureTextW(dwFactory, fmtLoot, L'L', rarePrefix + c.info.rareDrop));
                        ++lootLines;
                    }
                }
                c.w = padX * 2.0f + (std::max)({ row1W, row2W, row3W });
                c.h = padY * 2.0f + 19.0f * sc + 18.0f * sc + (lootLines > 0 ? (6.0f * sc + lootLines * 15.0f * sc) : 0.0f);
            }
            c.left = c.sx - c.w * 0.5f;
            c.top  = c.sy - c.h - 10.0f * sc;
            // Clamp inside screen bounds gently
            if (c.left < 6.0f) c.left = 6.0f;
            if (c.left + c.w > cw - 6.0f) c.left = (float)cw - 6.0f - c.w;
            if (c.top < 6.0f) c.top = 6.0f;
            if (c.top + c.h > ch - 6.0f) c.top = (float)ch - 6.0f - c.h;
        }

        // Gentle overlap resolution (deterministic: if two monsters are at similar distance, actorKey keeps order stable)
        std::sort(cards.begin(), cards.end(), [](const ProjectedCard& a, const ProjectedCard& b) {
            if (fabsf(a.distCm - b.distCm) > 150.0f) return a.distCm < b.distCm;
            return a.info.actorKey < b.info.actorKey;
        });
        for (size_t i = 0; i < cards.size(); ++i) {
            for (size_t j = 0; j < i; ++j) {
                const auto& a = cards[j];
                auto& b = cards[i];
                bool overlapX = (b.left < a.left + a.w + 4.0f) && (b.left + b.w + 4.0f > a.left);
                bool overlapY = (b.top  < a.top  + a.h + 4.0f) && (b.top  + b.h + 4.0f > a.top);
                if (overlapX && overlapY) {
                    b.top = a.top - b.h - 4.0f;
                    if (b.top < 6.0f) b.top = a.top + a.h + 4.0f;
                }
            }
        }

        // Adaptive screen-space smoothing + micro-deadzone + integer pixel snapping:
        //  - Small bobbing/walk (< 12 px): silky damped tracking + 0.65 px deadzone (zero text shimmer!)
        //  - Fast camera pan (> 24 px): fast lock-on (zero sluggish trailing!)
        //  - Integer pixel snap (roundf): razor-sharp DirectWrite glyphs every frame
        for (auto& c : cards) {
            if (c.info.actorKey != 0) {
                auto it = smoothMap.find(c.info.actorKey);
                if (it == smoothMap.end() || (now - it->second.lastSeenMs) > 350) {
                    smoothMap[c.info.actorKey] = { c.left, c.top, now };
                } else {
                    auto& sm = it->second;
                    const float dx = c.left - sm.x;
                    const float dy = c.top  - sm.y;
                    const float dist = std::hypotf(dx, dy);
                    if (dist >= 0.65f) {
                        // Scale time constant tau from 0.055s (gentle micro-damping) down to 0.012s (fast pan lock-on)
                        float t = (dist - 0.65f) / 28.0f;
                        if (t < 0.0f) t = 0.0f;
                        if (t > 1.0f) t = 1.0f;
                        const float tau = 0.055f * (1.0f - t) + 0.012f * t;
                        float alpha = 1.0f - std::expf(-dtSec / tau);
                        if (alpha < 0.12f) alpha = 0.12f;
                        if (alpha > 0.92f) alpha = 0.92f;
                        sm.x += dx * alpha;
                        sm.y += dy * alpha;
                    }
                    sm.lastSeenMs = now;
                    c.left = sm.x;
                    c.top  = sm.y;
                }
            }
            c.left = std::roundf(c.left);
            c.top  = std::roundf(c.top);
            c.w    = std::ceilf(c.w);
            c.h    = std::ceilf(c.h);
        }

        // Prune stale smoothed entries periodically
        if (smoothMap.size() > 64) {
            for (auto it = smoothMap.begin(); it != smoothMap.end(); ) {
                if ((now - it->second.lastSeenMs) > 1000) it = smoothMap.erase(it);
                else ++it;
            }
        }

        // Render farthest first so closest cards draw cleanly on top (100% GPU Direct2D -> DXGI SwapChain!)
        std::reverse(cards.begin(), cards.end());

        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0, 0, 0));

        for (const auto& c : cards) {
            const float x = c.left;
            const float y = c.top;
            const float r = 7.0f * sc;

            // Card background + status-tinted accent border
            D2D1_ROUNDED_RECT bgRect{ D2D1::RectF(x, y, x + c.w, y + c.h), r, r };
            brush->SetColor(D2D1::ColorF(0.07f, 0.08f, 0.12f, 0.86f));
            rt->FillRoundedRectangle(bgRect, brush);

            D2D1_COLOR_F borderCol = c.info.recruited
                ? D2D1::ColorF(0.28f, 0.80f, 0.52f, 0.85f)  // Emerald green (Recruited)
                : (c.info.seen
                    ? D2D1::ColorF(0.38f, 0.68f, 0.96f, 0.80f) // Sky blue (Seen)
                    : D2D1::ColorF(0.96f, 0.64f, 0.24f, 0.90f)); // Warm gold/orange (New!)
            brush->SetColor(borderCol);
            rt->DrawRoundedRectangle(bgRect, brush, 1.3f * sc);

            wchar_t lvNumBuf[24];
            swprintf_s(lvNumBuf, L"%d ", c.info.level > 0 ? c.info.level : 1);
            std::wstring titleTxt = lvLabel + (curLang == 2 ? L" " : L"") + lvNumBuf + (c.info.name.empty() ? loc.unknownName : c.info.name);
            const float titleW = MeasureTextW(dwFactory, fmtTitle, L'T', titleTxt);
            const float sizeW  = 18.0f * sc;
            const float sizeH  = 16.0f * sc;
            const float rankW  = 20.0f * sc;
            const float iconSz = 16.0f * sc;
            const wchar_t* szTxt = (c.info.size == 1) ? loc.sizeLarge : loc.sizeSmall;
            wchar_t ownBuf[16];
            swprintf_s(ownBuf, L"\u00D7%d", c.info.ownedCount > 0 ? c.info.ownedCount : 0);
            const std::wstring ownTxt(ownBuf);
            const float ownW = 4.5f * sc + 10.0f * sc + 2.0f * sc + MeasureTextW(dwFactory, fmtBadge, L'B', ownTxt) + 5.0f * sc;

            if (compact) {
                float cx = x + padX;
                const float midY = y + (c.h - iconSz) * 0.5f;
                DrawFamilyIcon(rt, brush, cx, midY, iconSz, c.info.lineage);
                cx += iconSz + gap;

                brush->SetColor(D2D1::ColorF(0.97f, 0.98f, 1.0f, 1.0f));
                rt->DrawText(titleTxt.c_str(), (UINT32)titleTxt.size(), fmtTitle,
                    D2D1::RectF(cx, y + 3.0f * sc, cx + titleW + 6.0f, y + c.h), brush);
                cx += titleW + gap;

                // Size pill
                D2D1_ROUNDED_RECT szPill{ D2D1::RectF(cx, midY, cx + sizeW, midY + sizeH), 4.0f * sc, 4.0f * sc };
                brush->SetColor(c.info.size == 1 ? D2D1::ColorF(0.92f, 0.48f, 0.14f, 1.0f) : D2D1::ColorF(0.36f, 0.48f, 0.98f, 1.0f));
                rt->FillRoundedRectangle(szPill, brush);
                brush->SetColor(D2D1::ColorF(1, 1, 1, 1));
                rt->DrawText(szTxt, (UINT32)wcslen(szTxt), fmtBadge, szPill.rect, brush);
                cx += sizeW + gap;

                // Rank pill
                D2D1_ROUNDED_RECT rkPill{ D2D1::RectF(cx, midY, cx + rankW, midY + sizeH), 4.0f * sc, 4.0f * sc };
                brush->SetColor(GetRankColor(c.info.rank));
                rt->FillRoundedRectangle(rkPill, brush);
                brush->SetColor(D2D1::ColorF(0.08f, 0.08f, 0.10f, 1.0f));
                const wchar_t* rkTxt = GetRankLetter(c.info.rank);
                rt->DrawText(rkTxt, (UINT32)wcslen(rkTxt), fmtBadge, rkPill.rect, brush);
                cx += rankW + gap;

                // Owned count pill ([box] ×N)
                DrawOwnedCountPill(rt, brush, fmtBadge, cx, midY, ownW, sizeH, sc, c.info.ownedCount, ownTxt);
                cx += ownW + gap;

                // Status glyph
                const wchar_t* stGlyph = c.info.recruited ? L"\u2713" : (c.info.seen ? L"\u25CF" : L"\u2605");
                brush->SetColor(borderCol);
                rt->DrawText(stGlyph, 1, fmtTitle, D2D1::RectF(cx, y + 2.0f * sc, cx + 18.0f * sc, y + c.h), brush);
            } else {
                // Row 1: Lv.X Name [S/L or P/G]   [Status Pill]
                float ry = y + padY;
                float cx = x + padX;
                brush->SetColor(D2D1::ColorF(0.97f, 0.98f, 1.0f, 1.0f));
                rt->DrawText(titleTxt.c_str(), (UINT32)titleTxt.size(), fmtTitle,
                    D2D1::RectF(cx, ry - 1.0f * sc, cx + titleW + 6.0f, ry + 20.0f * sc), brush);
                cx += titleW + gap;

                D2D1_ROUNDED_RECT szPill{ D2D1::RectF(cx, ry + 1.0f * sc, cx + sizeW, ry + 1.0f * sc + sizeH), 4.0f * sc, 4.0f * sc };
                brush->SetColor(c.info.size == 1 ? D2D1::ColorF(0.92f, 0.48f, 0.14f, 1.0f) : D2D1::ColorF(0.36f, 0.48f, 0.98f, 1.0f));
                rt->FillRoundedRectangle(szPill, brush);
                brush->SetColor(D2D1::ColorF(1, 1, 1, 1));
                rt->DrawText(szTxt, (UINT32)wcslen(szTxt), fmtBadge, szPill.rect, brush);

                // Status pill aligned right
                const wchar_t* stTxt = c.info.recruited ? loc.recruited : (c.info.seen ? loc.seen : loc.unseen);
                const float stW = MeasureTextW(dwFactory, fmtBadge, L'B', stTxt) + 12.0f * sc;
                D2D1_ROUNDED_RECT stPill{ D2D1::RectF(x + c.w - padX - stW, ry + 1.0f * sc, x + c.w - padX, ry + 1.0f * sc + sizeH), 4.0f * sc, 4.0f * sc };
                D2D1_COLOR_F stBg = c.info.recruited
                    ? D2D1::ColorF(0.14f, 0.44f, 0.28f, 0.95f)
                    : (c.info.seen ? D2D1::ColorF(0.16f, 0.34f, 0.56f, 0.95f) : D2D1::ColorF(0.58f, 0.32f, 0.10f, 0.95f));
                brush->SetColor(stBg);
                rt->FillRoundedRectangle(stPill, brush);
                brush->SetColor(D2D1::ColorF(1, 1, 1, 1));
                rt->DrawText(stTxt, (UINT32)wcslen(stTxt), fmtBadge, stPill.rect, brush);

                // Row 2: [Family Icon] FamilyName   [box ×N]   Rank [G..X]
                ry += 20.0f * sc;
                cx = x + padX;
                DrawFamilyIcon(rt, brush, cx, ry, iconSz, c.info.lineage);
                cx += iconSz + gap;

                const float rkPillLeft = x + c.w - padX - rankW;
                const float rkLblLeft  = rkPillLeft - 4.0f * sc - rankLblW;
                const float ownLeft    = rkLblLeft - gap * 1.6f - ownW;

                std::wstring famTxt = c.info.lineageName.empty() ? loc.unknownFamily : c.info.lineageName;
                brush->SetColor(D2D1::ColorF(0.84f, 0.87f, 0.93f, 1.0f));
                rt->DrawText(famTxt.c_str(), (UINT32)famTxt.size(), fmtSub,
                    D2D1::RectF(cx, ry - 0.5f * sc, ownLeft - gap, ry + 18.0f * sc), brush);

                DrawOwnedCountPill(rt, brush, fmtBadge, ownLeft, ry, ownW, sizeH, sc, c.info.ownedCount, ownTxt);

                brush->SetColor(D2D1::ColorF(0.70f, 0.74f, 0.82f, 1.0f));
                rt->DrawText(rankLabel.c_str(), (UINT32)rankLabel.size(), fmtSub,
                    D2D1::RectF(rkLblLeft, ry - 0.5f * sc, rkPillLeft - 2.0f * sc, ry + 18.0f * sc), brush);

                D2D1_ROUNDED_RECT rkPill{ D2D1::RectF(rkPillLeft, ry, x + c.w - padX, ry + sizeH), 4.0f * sc, 4.0f * sc };
                brush->SetColor(GetRankColor(c.info.rank));
                rt->FillRoundedRectangle(rkPill, brush);
                brush->SetColor(D2D1::ColorF(0.08f, 0.08f, 0.10f, 1.0f));
                const wchar_t* rkTxt = GetRankLetter(c.info.rank);
                rt->DrawText(rkTxt, (UINT32)wcslen(rkTxt), fmtBadge, rkPill.rect, brush);

                // Row 3: Drops (Recruited only! Uses official MonsterLibrary Common/Rare labels)
                bool hasLootRow = showLoot && c.info.recruited && (!c.info.normalDrop.empty() || !c.info.rareDrop.empty());
                if (hasLootRow) {
                    ry += 19.0f * sc;
                    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
                    rt->DrawLine(D2D1::Point2F(x + padX, ry), D2D1::Point2F(x + c.w - padX, ry), brush, 1.0f);
                    ry += 3.0f * sc;

                    if (!c.info.normalDrop.empty()) {
                        std::wstring txt = dropPrefix + c.info.normalDrop;
                        brush->SetColor(D2D1::ColorF(0.90f, 0.93f, 0.97f, 1.0f));
                        rt->DrawText(txt.c_str(), (UINT32)txt.size(), fmtLoot,
                            D2D1::RectF(x + padX, ry, x + c.w - padX, ry + 16.0f * sc), brush);
                        ry += 15.0f * sc;
                    }
                    if (!c.info.rareDrop.empty()) {
                        std::wstring txt = rarePrefix + c.info.rareDrop;
                        brush->SetColor(D2D1::ColorF(1.0f, 0.84f, 0.34f, 1.0f));
                        rt->DrawText(txt.c_str(), (UINT32)txt.size(), fmtLoot,
                            D2D1::RectF(x + padX, ry, x + c.w - padX, ry + 16.0f * sc), brush);
                    }
                }
            }
        }

        rt->EndDraw();

        // Sync DirectComposition window bounds ONLY when shown or moved/resized (zero redundant SetWindowPos!)
        if (!overlayVisible || ptTopLeft.x != lastWndX || ptTopLeft.y != lastWndY || cw != lastWndW || ch != lastWndH) {
            SetWindowPos(ovlHwnd, HWND_TOPMOST, ptTopLeft.x, ptTopLeft.y, cw, ch, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            lastWndX = ptTopLeft.x;
            lastWndY = ptTopLeft.y;
            lastWndW = cw;
            lastWndH = ch;
            overlayVisible = true;
        }

        // GPU flip-model present (zero CPU copy, zero GDI stall!)
        swapChain->Present(0, 0);

        // Wake immediately on next published game frame (lockstep pacing, max 16ms fallback)
        if (g_FrameReadyEvent) {
            WaitForSingleObject(g_FrameReadyEvent, 16);
        } else {
            Sleep(16);
        }
    }

    g_OverlayActiveFast.store(false, std::memory_order_relaxed);
    rt->SetTarget(nullptr);
    if (targetBmp)   targetBmp->Release();
    if (swapChain)   swapChain->Release();
    if (fmtTitle)    fmtTitle->Release();
    if (fmtSub)      fmtSub->Release();
    if (fmtBadge)    fmtBadge->Release();
    if (fmtLoot)     fmtLoot->Release();
    if (brush)       brush->Release();
    if (dcompVisual) dcompVisual->Release();
    if (dcompTarget) dcompTarget->Release();
    if (dcompDevice) dcompDevice->Release();
    DestroyWindow(ovlHwnd);
    dwFactory->Release();
    rt->Release();
    d2dDevice->Release();
    d2dFactory->Release();
    dxgiFactory->Release();
    dxgiAdapter->Release();
    dxgiDevice->Release();
    if (d3dCtx)      d3dCtx->Release();
    d3dDevice->Release();
    if (SUCCEEDED(comHr)) CoUninitialize();
    return 0;
}

} // namespace

void StartMonsterOverlay() {
    if (g_OverlayThread) return;
    g_Shutdown.store(false, std::memory_order_relaxed);
    if (!g_FrameReadyEvent) {
        g_FrameReadyEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    }
    g_OverlayThread = CreateThread(nullptr, 0, OverlayThreadProc, nullptr, 0, nullptr);
}

void ShutdownMonsterOverlay() {
    g_Shutdown.store(true, std::memory_order_relaxed);
    if (g_FrameReadyEvent) SetEvent(g_FrameReadyEvent);
    if (g_OverlayThread) {
        WaitForSingleObject(g_OverlayThread, 1000);
        CloseHandle(g_OverlayThread);
        g_OverlayThread = nullptr;
    }
    if (g_FrameReadyEvent) {
        CloseHandle(g_FrameReadyEvent);
        g_FrameReadyEvent = nullptr;
    }
}

void UpdateOverlayConfig(const ModConfig& cfg) {
    std::lock_guard<std::mutex> lk(g_CfgMutex);
    g_OvlEnabled     = cfg.OverlayEnabled;
    g_OvlTriggerMode = cfg.OverlayTriggerMode;
    g_OvlShowLoot    = cfg.OverlayShowLoot;
    g_OvlCompact     = cfg.OverlayCompactMode;
    g_OvlMaxDistCm   = (cfg.OverlayMaxDistance < 5.0f ? 5.0f : cfg.OverlayMaxDistance) * 100.0f;
    g_OvlScale       = cfg.OverlayScale;
    if (g_OvlScale < 0.70f) g_OvlScale = 0.70f;
    if (g_OvlScale > 1.60f) g_OvlScale = 1.60f;
}

void SetOverlayFieldAllowed(bool allowed) {
    g_FieldAllowed.store(allowed, std::memory_order_relaxed);
    g_LastFieldHeartbeat.store(GetTickCount64(), std::memory_order_relaxed);
}

void SetOverlayLanguage(int32_t langId, const OverlayOfficialLabels& officialLabels) {
    if (langId >= 0 && langId < 9) {
        g_OverlayLang.store(langId, std::memory_order_relaxed);
    }
    std::lock_guard<std::mutex> lk(g_LabelMutex);
    g_OfficialLabels = officialLabels;
}

bool IsMonsterOverlayActive() {
    return g_OverlayActiveFast.load(std::memory_order_relaxed);
}

void PublishOverlayFrame(const OverlayCamera& cam, std::vector<OverlayMonsterInfo>&& monsters) {
    {
        std::lock_guard<std::mutex> lk(g_DataMutex);
        g_Camera = cam;
        g_Monsters = std::move(monsters);
    }
    if (g_FrameReadyEvent) {
        SetEvent(g_FrameReadyEvent);
    }
}
