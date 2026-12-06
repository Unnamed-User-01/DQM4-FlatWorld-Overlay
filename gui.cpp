#define WIN32_LEAN_AND_MEAN
#include "gui.h"
#include <commctrl.h>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <vector>

#pragma comment(lib, "comctl32.lib")

namespace {

constexpr UINT WM_TOGGLE_GUI    = WM_APP + 1;
constexpr UINT WM_SYNC_FROM_MOD = WM_APP + 2;

enum ControlId : int {
    // Tab switcher buttons
    IDC_TAB_FLATWORLD = 901,
    IDC_TAB_OVERLAY,

    // --- Tab 0: Flat World & Graphics checkboxes ---
    IDC_CHK_ENABLED = 1001,
    IDC_CHK_EDGEFIX,
    IDC_CHK_FULLTERRAIN,
    IDC_CHK_INFINITE,

    // --- Tab 1: Monster Overlay checkboxes ---
    IDC_CHK_OVL_ENABLED,
    IDC_CHK_OVL_LOOT,
    IDC_CHK_OVL_COMPACT,

    // Paired clickable white STATIC labels (must stay 1-to-1 with IDC_CHK_*)
    IDC_LBL_CHK_ENABLED = 1051,
    IDC_LBL_CHK_EDGEFIX,
    IDC_LBL_CHK_FULLTERRAIN,
    IDC_LBL_CHK_INFINITE,
    IDC_LBL_CHK_OVL_ENABLED,
    IDC_LBL_CHK_OVL_LOOT,
    IDC_LBL_CHK_OVL_COMPACT,

    // --- Tab 1: Trigger mode selector buttons ---
    IDC_RAD_TRIG_HOLD = 1081,
    IDC_RAD_TRIG_TOGGLE,
    IDC_RAD_TRIG_ALWAYS,
    IDC_LBL_RAD_HOLD = 1086,
    IDC_LBL_RAD_TOGGLE,
    IDC_LBL_RAD_ALWAYS,

    // --- Sliders (Tab 0 & Tab 1) ---
    IDC_SLD_CURVE = 1101,
    IDC_SLD_PLANE,
    IDC_SLD_FOG_OPACITY,
    IDC_SLD_FOG_DIST,
    IDC_SLD_RIM,
    IDC_SLD_DOF,
    IDC_SLD_FOV,
    IDC_SLD_DRAWDIST,
    IDC_SLD_OVL_DIST,
    IDC_SLD_OVL_SCALE,

    IDC_VAL_CURVE = 1201,
    IDC_VAL_PLANE,
    IDC_VAL_FOG_OPACITY,
    IDC_VAL_FOG_DIST,
    IDC_VAL_RIM,
    IDC_VAL_DOF,
    IDC_VAL_FOV,
    IDC_VAL_DRAWDIST,
    IDC_VAL_OVL_DIST,
    IDC_VAL_OVL_SCALE,

    // --- Shared bottom buttons ---
    IDC_BTN_SAVED = 1301,
    IDC_BTN_DEFAULT,
    IDC_BTN_VANILLA,
    IDC_BTN_OK,
    IDC_BTN_SAVE,
    IDC_BTN_CANCEL,
    IDC_LBL_STATUS,
    IDC_LBL_OVL_HINT,
    IDC_LBL_OVL_MODE,
};

enum class SliderUnit : uint8_t {
    Percent,
    PercentZeroOff,
    Multiplier,
    Degrees,
    Meters
};

struct SliderSpec {
    int tab; // 0 = Flat World, 1 = Monster Overlay
    int sldId;
    int valId;
    const wchar_t* label;
    int minPos;
    int maxPos;
    float scale;   // value = pos * scale
    SliderUnit unit;
};

static const SliderSpec kSliders[] = {
    { 0, IDC_SLD_CURVE,       IDC_VAL_CURVE,       L"World Curvature (0% = Flat)",     0,  150, 0.01f, SliderUnit::Percent        },
    { 0, IDC_SLD_PLANE,       IDC_VAL_PLANE,       L"Flat Distance Before Curve",     50,  300, 0.01f, SliderUnit::Multiplier     },
    { 0, IDC_SLD_FOG_OPACITY, IDC_VAL_FOG_OPACITY, L"Horizon Fog Opacity (0% = Off)",  0,  200, 0.01f, SliderUnit::PercentZeroOff },
    { 0, IDC_SLD_FOG_DIST,    IDC_VAL_FOG_DIST,    L"Horizon Fog Distance",           50,  600, 0.01f, SliderUnit::Multiplier     },
    { 0, IDC_SLD_RIM,         IDC_VAL_RIM,         L"Terrain Rim Lighting",            0,  100, 0.01f, SliderUnit::Percent        },
    { 0, IDC_SLD_DOF,         IDC_VAL_DOF,         L"Depth of Field (0% = Off)",       0,  100, 0.01f, SliderUnit::PercentZeroOff },
    { 0, IDC_SLD_FOV,         IDC_VAL_FOV,         L"Field of View Offset",          -10,   30, 1.00f, SliderUnit::Degrees        },
    { 0, IDC_SLD_DRAWDIST,    IDC_VAL_DRAWDIST,    L"Draw, Shadow & Spawn Distance", 100, 1000, 0.01f, SliderUnit::Multiplier     },

    { 1, IDC_SLD_OVL_DIST,    IDC_VAL_OVL_DIST,    L"Overlay Max Distance",           10,  100, 1.00f, SliderUnit::Meters         },
    { 1, IDC_SLD_OVL_SCALE,   IDC_VAL_OVL_SCALE,   L"Overlay UI Scale",               75,  150, 0.01f, SliderUnit::Percent        },
};

static GuiCallbacks g_Cb{};
static HANDLE g_GuiThread = nullptr;
static DWORD  g_GuiThreadId = 0;
static HWND   g_Hwnd = nullptr;
static HFONT  g_Font = nullptr;
static HFONT  g_FontBold = nullptr;
static HBRUSH g_BgBrush = nullptr;

static std::vector<HWND> g_Tab0Controls;
static std::vector<HWND> g_Tab1Controls;
static int               g_ActiveTab = 0;
static int               g_TriggerMode = 0;

static ModConfig g_SnapshotCfg{};
static bool      g_SnapshotActive = true;
static bool      g_SuppressEvents = false;

static COLORREF kColBg     = RGB(28, 30, 36);
static COLORREF kColText   = RGB(238, 241, 247);
static COLORREF kColMuted  = RGB(165, 175, 192);
static COLORREF kColAccent = RGB(110, 210, 145);

static ModConfig MakeDefaultModConfig() {
    ModConfig c;
    c.Enabled = true;
    c.CurveScale = 0.05f;
    c.CurveEdgeFix = true;
    c.PlaneDistanceScale = 2.50f;
    c.FogOpacityScale = 0.15f;
    c.FogDistanceScale = 1.00f;
    c.RimLightScale = 0.00f;
    c.DofScale = 0.00f;
    c.FovOffset = 0.00f;
    c.TerrainFullDetail = true;
    c.InfiniteDrawDistance = false;
    c.DrawDistanceScale = 4.00f;

    c.OverlayEnabled = true;
    c.OverlayTriggerMode = 0;
    c.OverlayShowLoot = true;
    c.OverlayCompactMode = false;
    c.OverlayMaxDistance = 40.0f;
    c.OverlayScale = 1.00f;
    c.LogAllMPCs = false;
    return c;
}

static ModConfig MakeVanillaConfig() {
    ModConfig c;
    c.Enabled = false;
    c.CurveScale = 1.00f;
    c.CurveEdgeFix = false;
    c.PlaneDistanceScale = 1.00f;
    c.FogOpacityScale = 1.00f;
    c.FogDistanceScale = 1.00f;
    c.RimLightScale = 1.00f;
    c.DofScale = 1.00f;
    c.FovOffset = 0.00f;
    c.TerrainFullDetail = false;
    c.InfiniteDrawDistance = false;
    c.DrawDistanceScale = 1.00f;

    c.OverlayEnabled = false;
    c.OverlayTriggerMode = 0;
    c.OverlayShowLoot = true;
    c.OverlayCompactMode = false;
    c.OverlayMaxDistance = 40.0f;
    c.OverlayScale = 1.00f;
    c.LogAllMPCs = false;
    return c;
}

static void SetStatus(HWND hwnd, const wchar_t* msg) {
    SetDlgItemTextW(hwnd, IDC_LBL_STATUS, msg);
}

static void SwitchTab(HWND hwnd, int tab) {
    g_ActiveTab = (tab == 1) ? 1 : 0;
    for (HWND h : g_Tab0Controls) ShowWindow(h, g_ActiveTab == 0 ? SW_SHOW : SW_HIDE);
    for (HWND h : g_Tab1Controls) ShowWindow(h, g_ActiveTab == 1 ? SW_SHOW : SW_HIDE);

    SetDlgItemTextW(hwnd, IDC_TAB_FLATWORLD, g_ActiveTab == 0 ? L"[ Flat World && Graphics ]" : L"Flat World && Graphics");
    SetDlgItemTextW(hwnd, IDC_TAB_OVERLAY,   g_ActiveTab == 1 ? L"[ Monster Overlay ]"       : L"Monster Overlay");
    InvalidateRect(hwnd, nullptr, TRUE);
}

static void SetTriggerModeUi(HWND hwnd, int mode) {
    if (mode < 0 || mode > 2) mode = 0;
    g_TriggerMode = mode;
    CheckDlgButton(hwnd, IDC_RAD_TRIG_HOLD,   mode == 0 ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_RAD_TRIG_TOGGLE, mode == 1 ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_RAD_TRIG_ALWAYS, mode == 2 ? BST_CHECKED : BST_UNCHECKED);
}

static void UpdateSliderLabel(HWND hwnd, const SliderSpec& sp, int pos, bool infOverride, bool fogOffOverride) {
    if (infOverride && sp.sldId == IDC_SLD_DRAWDIST) {
        SetDlgItemTextW(hwnd, sp.valId, L"Infinite");
        return;
    }
    if (fogOffOverride && sp.sldId == IDC_SLD_FOG_DIST) {
        SetDlgItemTextW(hwnd, sp.valId, L"Fog Off");
        return;
    }
    wchar_t buf[64];
    switch (sp.unit) {
    case SliderUnit::Percent:
        swprintf_s(buf, L"%d %%", pos);
        break;
    case SliderUnit::PercentZeroOff:
        if (pos == 0) swprintf_s(buf, L"Off");
        else          swprintf_s(buf, L"%d %%", pos);
        break;
    case SliderUnit::Multiplier:
        swprintf_s(buf, L"%.2fx", pos * sp.scale);
        break;
    case SliderUnit::Degrees:
        if (pos == 0) swprintf_s(buf, L"0\u00B0");
        else          swprintf_s(buf, L"%+d\u00B0", pos);
        break;
    case SliderUnit::Meters:
        swprintf_s(buf, L"%d m", pos);
        break;
    }
    SetDlgItemTextW(hwnd, sp.valId, buf);
}

static void RefreshDynamicLabels(HWND hwnd) {
    bool inf    = (IsDlgButtonChecked(hwnd, IDC_CHK_INFINITE) == BST_CHECKED);
    int  fogPos = (int)SendDlgItemMessageW(hwnd, IDC_SLD_FOG_OPACITY, TBM_GETPOS, 0, 0);
    bool fogOff = (fogPos <= 0);
    for (const auto& sp : kSliders) {
        if (sp.sldId == IDC_SLD_DRAWDIST || sp.sldId == IDC_SLD_FOG_DIST) {
            int pos = (int)SendDlgItemMessageW(hwnd, sp.sldId, TBM_GETPOS, 0, 0);
            UpdateSliderLabel(hwnd, sp, pos, inf, fogOff);
        }
    }
}

static void WriteConfigToControls(HWND hwnd, const ModConfig& c, bool modActive) {
    g_SuppressEvents = true;

    CheckDlgButton(hwnd, IDC_CHK_ENABLED,     (c.Enabled && modActive) ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHK_EDGEFIX,     c.CurveEdgeFix           ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHK_FULLTERRAIN, c.TerrainFullDetail      ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHK_INFINITE,    c.InfiniteDrawDistance   ? BST_CHECKED : BST_UNCHECKED);

    CheckDlgButton(hwnd, IDC_CHK_OVL_ENABLED, c.OverlayEnabled         ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHK_OVL_LOOT,    c.OverlayShowLoot        ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHK_OVL_COMPACT, c.OverlayCompactMode     ? BST_CHECKED : BST_UNCHECKED);
    SetTriggerModeUi(hwnd, c.OverlayTriggerMode);

    const bool fogOff = (c.FogOpacityScale <= 0.001f);

    auto setSld = [&](int sldId, float val) {
        for (const auto& sp : kSliders) {
            if (sp.sldId == sldId) {
                int pos = (int)lroundf(val / sp.scale);
                if (pos < sp.minPos) pos = sp.minPos;
                if (pos > sp.maxPos) pos = sp.maxPos;
                SendDlgItemMessageW(hwnd, sldId, TBM_SETPOS, TRUE, pos);
                UpdateSliderLabel(hwnd, sp, pos, c.InfiniteDrawDistance, fogOff);
                break;
            }
        }
    };

    setSld(IDC_SLD_CURVE,       c.CurveScale);
    setSld(IDC_SLD_PLANE,       c.PlaneDistanceScale);
    setSld(IDC_SLD_FOG_OPACITY, c.FogOpacityScale);
    setSld(IDC_SLD_FOG_DIST,    c.FogDistanceScale);
    setSld(IDC_SLD_RIM,         c.RimLightScale);
    setSld(IDC_SLD_DOF,         c.DofScale);
    setSld(IDC_SLD_FOV,         c.FovOffset);
    setSld(IDC_SLD_DRAWDIST,    c.DrawDistanceScale);
    setSld(IDC_SLD_OVL_DIST,    c.OverlayMaxDistance);
    setSld(IDC_SLD_OVL_SCALE,   c.OverlayScale);

    g_SuppressEvents = false;
}

static ModConfig ReadConfigFromControls(HWND hwnd, bool* outActive) {
    ModConfig c = g_SnapshotCfg;
    bool active = (IsDlgButtonChecked(hwnd, IDC_CHK_ENABLED) == BST_CHECKED);
    c.Enabled = active;
    if (outActive) *outActive = active;

    c.CurveEdgeFix         = (IsDlgButtonChecked(hwnd, IDC_CHK_EDGEFIX)     == BST_CHECKED);
    c.TerrainFullDetail    = (IsDlgButtonChecked(hwnd, IDC_CHK_FULLTERRAIN) == BST_CHECKED);
    c.InfiniteDrawDistance = (IsDlgButtonChecked(hwnd, IDC_CHK_INFINITE)    == BST_CHECKED);

    c.OverlayEnabled       = (IsDlgButtonChecked(hwnd, IDC_CHK_OVL_ENABLED) == BST_CHECKED);
    c.OverlayShowLoot      = (IsDlgButtonChecked(hwnd, IDC_CHK_OVL_LOOT)    == BST_CHECKED);
    c.OverlayCompactMode   = (IsDlgButtonChecked(hwnd, IDC_CHK_OVL_COMPACT) == BST_CHECKED);
    c.OverlayTriggerMode   = g_TriggerMode;

    auto getSld = [&](int sldId) -> float {
        for (const auto& sp : kSliders) {
            if (sp.sldId == sldId) {
                int pos = (int)SendDlgItemMessageW(hwnd, sldId, TBM_GETPOS, 0, 0);
                return pos * sp.scale;
            }
        }
        return 0.0f;
    };

    c.CurveScale         = getSld(IDC_SLD_CURVE);
    c.PlaneDistanceScale = getSld(IDC_SLD_PLANE);
    c.FogOpacityScale    = getSld(IDC_SLD_FOG_OPACITY);
    c.FogDistanceScale   = getSld(IDC_SLD_FOG_DIST);
    c.RimLightScale      = getSld(IDC_SLD_RIM);
    c.DofScale           = getSld(IDC_SLD_DOF);
    c.FovOffset          = getSld(IDC_SLD_FOV);
    c.DrawDistanceScale  = getSld(IDC_SLD_DRAWDIST);
    c.OverlayMaxDistance = getSld(IDC_SLD_OVL_DIST);
    c.OverlayScale       = getSld(IDC_SLD_OVL_SCALE);
    return c;
}

static void EnableDarkTitleBar(HWND hwnd) {
    HMODULE hDwm = LoadLibraryW(L"dwmapi.dll");
    if (!hDwm) return;
    using FnDwmSetAttr = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    auto fn = reinterpret_cast<FnDwmSetAttr>(GetProcAddress(hDwm, "DwmSetWindowAttribute"));
    if (fn) {
        BOOL dark = TRUE;
        fn(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
    }
    FreeLibrary(hDwm);
}

static void CreateControls(HWND hwnd) {
    g_Tab0Controls.clear();
    g_Tab1Controls.clear();

    g_Font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    g_FontBold = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    auto setF = [&](HWND h, bool bold = false) {
        SendMessageW(h, WM_SETFONT, (WPARAM)(bold ? g_FontBold : g_Font), TRUE);
    };
    auto addTab = [&](int tab, HWND h) {
        if (tab == 0) g_Tab0Controls.push_back(h);
        else          g_Tab1Controls.push_back(h);
    };

    auto mkCheck = [&](int tab, int chkId, int lblId, const wchar_t* text, int x, int y, int totalW, DWORD btnStyle = BS_AUTOCHECKBOX) {
        HWND hBox = CreateWindowExW(0, L"BUTTON", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | btnStyle,
            x, y + 1, 18, 20, hwnd, (HMENU)(INT_PTR)chkId, nullptr, nullptr);
        HWND hLbl = CreateWindowExW(0, L"STATIC", text,
            WS_CHILD | WS_VISIBLE | SS_NOTIFY | SS_NOPREFIX,
            x + 21, y + 2, totalW - 21, 20, hwnd, (HMENU)(INT_PTR)lblId, nullptr, nullptr);
        setF(hBox);
        setF(hLbl);
        addTab(tab, hBox);
        addTab(tab, hLbl);
    };

    const int padX = 16;
    const int winW = 560;
    int y = 12;

    // Header
    HWND hTitle = CreateWindowExW(0, L"STATIC", L"DQM4 Flat World & Monster Overlay - Live Configuration",
        WS_CHILD | WS_VISIBLE | SS_NOPREFIX, padX, y, winW - 32, 22, hwnd, nullptr, nullptr, nullptr);
    setF(hTitle, true);
    y += 28;

    // Top 2-tab switcher
    const int tabGap = 10;
    const int tabW = (winW - 2 * padX - tabGap) / 2;
    HWND hTab0 = CreateWindowExW(0, L"BUTTON", L"[ Flat World && Graphics ]",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        padX, y, tabW, 28, hwnd, (HMENU)IDC_TAB_FLATWORLD, nullptr, nullptr);
    HWND hTab1 = CreateWindowExW(0, L"BUTTON", L"Monster Overlay",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        padX + tabW + tabGap, y, tabW, 28, hwnd, (HMENU)IDC_TAB_OVERLAY, nullptr, nullptr);
    setF(hTab0, true);
    setF(hTab1, true);
    y += 38;

    const int contentTopY = y;

    // =========================================================================
    // TAB 0: Flat World & Graphics
    // =========================================================================
    int y0 = contentTopY;
    mkCheck(0, IDC_CHK_ENABLED,     IDC_LBL_CHK_ENABLED,     L"Enable Flat World Mod",         padX,       y0, 204);
    mkCheck(0, IDC_CHK_EDGEFIX,     IDC_LBL_CHK_EDGEFIX,     L"Curve Edge Fix (Partial Curve)",padX + 218, y0, 310);
    y0 += 26;
    mkCheck(0, IDC_CHK_FULLTERRAIN, IDC_LBL_CHK_FULLTERRAIN, L"Terrain Full Detail (LOD 0)",   padX,       y0, 212);
    mkCheck(0, IDC_CHK_INFINITE,    IDC_LBL_CHK_INFINITE,    L"Load Everything (Infinite Draw)",padX + 218, y0, 310);
    y0 += 32;

    const int lblW = 224;
    const int sldW = 228;
    const int valW = 68;
    for (const auto& sp : kSliders) {
        if (sp.tab != 0) continue;
        HWND hLbl = CreateWindowExW(0, L"STATIC", sp.label,
            WS_CHILD | WS_VISIBLE | SS_NOPREFIX, padX, y0 + 4, lblW, 20, hwnd, nullptr, nullptr, nullptr);
        HWND hSld = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
            WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS,
            padX + lblW + 4, y0, sldW, 26, hwnd, (HMENU)(INT_PTR)sp.sldId, nullptr, nullptr);
        HWND hVal = CreateWindowExW(0, L"STATIC", L"0",
            WS_CHILD | WS_VISIBLE | SS_RIGHT | SS_NOPREFIX,
            padX + lblW + sldW + 8, y0 + 4, valW, 20, hwnd, (HMENU)(INT_PTR)sp.valId, nullptr, nullptr);
        setF(hLbl);
        setF(hVal, true);
        SendMessageW(hSld, TBM_SETRANGEMIN, FALSE, (LPARAM)sp.minPos);
        SendMessageW(hSld, TBM_SETRANGEMAX, TRUE,  (LPARAM)sp.maxPos);
        SendMessageW(hSld, TBM_SETPAGESIZE, 0, (sp.unit == SliderUnit::Degrees) ? 5 : 25);
        addTab(0, hLbl);
        addTab(0, hSld);
        addTab(0, hVal);
        y0 += 32;
    }

    // =========================================================================
    // TAB 1: Monster Overlay
    // =========================================================================
    int y1 = contentTopY + 4;
    mkCheck(1, IDC_CHK_OVL_ENABLED, IDC_LBL_CHK_OVL_ENABLED, L"Enable Monster Info Overlay",              padX, y1, 320);
    y1 += 30;
    mkCheck(1, IDC_CHK_OVL_LOOT,    IDC_LBL_CHK_OVL_LOOT,    L"Show Normal & Rare Drops (Recruited Only)",padX, y1, 360);
    y1 += 30;
    mkCheck(1, IDC_CHK_OVL_COMPACT, IDC_LBL_CHK_OVL_COMPACT, L"Compact Mode (Minimal Single-Line Badge)", padX, y1, 360);
    y1 += 38;

    HWND hModeLbl = CreateWindowExW(0, L"STATIC", L"Activation Mode  (Controller: LB / Run 2   |   Keyboard: Left Alt):",
        WS_CHILD | WS_VISIBLE | SS_NOPREFIX, padX, y1, winW - 32, 20, hwnd, (HMENU)IDC_LBL_OVL_MODE, nullptr, nullptr);
    setF(hModeLbl, true);
    addTab(1, hModeLbl);
    y1 += 26;

    mkCheck(1, IDC_RAD_TRIG_HOLD,   IDC_LBL_RAD_HOLD,   L"Hold LB / Alt",   padX,       y1, 160, BS_RADIOBUTTON);
    mkCheck(1, IDC_RAD_TRIG_TOGGLE, IDC_LBL_RAD_TOGGLE, L"Toggle LB / Alt", padX + 175, y1, 170, BS_RADIOBUTTON);
    mkCheck(1, IDC_RAD_TRIG_ALWAYS, IDC_LBL_RAD_ALWAYS, L"Always Visible",  padX + 360, y1, 160, BS_RADIOBUTTON);
    y1 += 38;

    for (const auto& sp : kSliders) {
        if (sp.tab != 1) continue;
        HWND hLbl = CreateWindowExW(0, L"STATIC", sp.label,
            WS_CHILD | WS_VISIBLE | SS_NOPREFIX, padX, y1 + 4, lblW, 20, hwnd, nullptr, nullptr, nullptr);
        HWND hSld = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
            WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS,
            padX + lblW + 4, y1, sldW, 26, hwnd, (HMENU)(INT_PTR)sp.sldId, nullptr, nullptr);
        HWND hVal = CreateWindowExW(0, L"STATIC", L"0",
            WS_CHILD | WS_VISIBLE | SS_RIGHT | SS_NOPREFIX,
            padX + lblW + sldW + 8, y1 + 4, valW, 20, hwnd, (HMENU)(INT_PTR)sp.valId, nullptr, nullptr);
        setF(hLbl);
        setF(hVal, true);
        SendMessageW(hSld, TBM_SETRANGEMIN, FALSE, (LPARAM)sp.minPos);
        SendMessageW(hSld, TBM_SETRANGEMAX, TRUE,  (LPARAM)sp.maxPos);
        SendMessageW(hSld, TBM_SETPAGESIZE, 0, 10);
        addTab(1, hLbl);
        addTab(1, hSld);
        addTab(1, hVal);
        y1 += 36;
    }

    y1 += 10;
    HWND hHint = CreateWindowExW(0, L"STATIC",
        L"Displays monster name, level, size (S/L), family icon, rank, Monsterpedia status\n"
        L"(New / Seen / Recruited) and normal + rare drops once recruited.\n"
        L"Tip: Use Borderless Windowed mode for the transparent overlay.",
        WS_CHILD | WS_VISIBLE | SS_NOPREFIX, padX, y1, winW - 32, 60, hwnd, (HMENU)IDC_LBL_OVL_HINT, nullptr, nullptr);
    setF(hHint);
    addTab(1, hHint);

    // =========================================================================
    // Shared Bottom Area (Status + Presets + Actions)
    // =========================================================================
    int yBot = y0 + 6;

    HWND hStat = CreateWindowExW(0, L"STATIC", L"Changes apply live  |  Press F9 to toggle  |  Esc to cancel",
        WS_CHILD | WS_VISIBLE | SS_NOPREFIX, padX, yBot, winW - 32, 20, hwnd, (HMENU)IDC_LBL_STATUS, nullptr, nullptr);
    setF(hStat);
    yBot += 26;

    const int btnH = 29;
    const int gap = 10;
    const int btnW = (winW - 2 * padX - 2 * gap) / 3;

    auto mkBtn = [&](int id, const wchar_t* text, int bx, int by) {
        HWND b = CreateWindowExW(0, L"BUTTON", text,
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            bx, by, btnW, btnH, hwnd, (HMENU)(INT_PTR)id, nullptr, nullptr);
        setF(b);
    };

    mkBtn(IDC_BTN_SAVED,   L"Saved Settings", padX,                  yBot);
    mkBtn(IDC_BTN_DEFAULT, L"Mod Default",    padX + btnW + gap,     yBot);
    mkBtn(IDC_BTN_VANILLA, L"Vanilla",        padX + 2*(btnW + gap), yBot);
    yBot += btnH + 8;

    mkBtn(IDC_BTN_OK,     L"OK",     padX,                  yBot);
    mkBtn(IDC_BTN_SAVE,   L"Save",   padX + btnW + gap,     yBot);
    mkBtn(IDC_BTN_CANCEL, L"Cancel", padX + 2*(btnW + gap), yBot);

    SwitchTab(hwnd, 0);
}

static void CloseAndRestoreIfNeeded(HWND hwnd, bool restoreSnapshot) {
    if (restoreSnapshot && g_Cb.ApplyConfig) {
        g_Cb.ApplyConfig(g_SnapshotCfg, g_SnapshotActive, true);
    }
    ShowWindow(hwnd, SW_HIDE);
}

static void HandleControlChanged(HWND hwnd, bool needAll) {
    if (g_Cb.ApplyConfig) {
        bool active = true;
        ModConfig c = ReadConfigFromControls(hwnd, &active);
        g_Cb.ApplyConfig(c, active, needAll);
        SetStatus(hwnd, L"Applied live (unsaved - click Save to keep permanently).");
    }
}

static LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        CreateControls(hwnd);
        EnableDarkTitleBar(hwnd);
        return 0;

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC hdc = (HDC)wp;
        HWND ctrl = (HWND)lp;
        SetBkMode(hdc, OPAQUE);
        SetBkColor(hdc, kColBg);
        int id = GetDlgCtrlID(ctrl);
        if (id == IDC_LBL_STATUS)        SetTextColor(hdc, kColAccent);
        else if (id == IDC_LBL_OVL_HINT) SetTextColor(hdc, kColMuted);
        else                             SetTextColor(hdc, kColText);
        return (LRESULT)g_BgBrush;
    }

    case WM_ERASEBKGND: {
        HDC hdc = (HDC)wp;
        RECT rc;
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, g_BgBrush);
        return 1;
    }

    case WM_HSCROLL: {
        if (g_SuppressEvents) return 0;
        HWND sld = (HWND)lp;
        int id = GetDlgCtrlID(sld);
        WORD req = LOWORD(wp);
        for (const auto& sp : kSliders) {
            if (sp.sldId == id) {
                if (id == IDC_SLD_DRAWDIST &&
                    IsDlgButtonChecked(hwnd, IDC_CHK_INFINITE) == BST_CHECKED) {
                    g_SuppressEvents = true;
                    CheckDlgButton(hwnd, IDC_CHK_INFINITE, BST_UNCHECKED);
                    g_SuppressEvents = false;
                }
                int pos = (int)SendMessageW(sld, TBM_GETPOS, 0, 0);
                bool inf = (IsDlgButtonChecked(hwnd, IDC_CHK_INFINITE) == BST_CHECKED);
                int fogPos = (int)SendDlgItemMessageW(hwnd, IDC_SLD_FOG_OPACITY, TBM_GETPOS, 0, 0);
                bool fogOff = (fogPos <= 0);
                UpdateSliderLabel(hwnd, sp, pos, inf, fogOff);
                if (id == IDC_SLD_FOG_OPACITY || id == IDC_SLD_DRAWDIST) {
                    RefreshDynamicLabels(hwnd);
                }
                if (g_Cb.ApplyConfig) {
                    static ULONGLONG s_LastApplyTick = 0;
                    ULONGLONG now = GetTickCount64();
                    bool isFinal = (req == TB_ENDTRACK || req == TB_THUMBPOSITION);
                    if (isFinal || (now - s_LastApplyTick) >= 40) {
                        s_LastApplyTick = now;
                        HandleControlChanged(hwnd, id == IDC_SLD_DRAWDIST);
                    }
                }
                break;
            }
        }
        return 0;
    }

    case WM_COMMAND: {
        if (g_SuppressEvents) return 0;
        int id = LOWORD(wp);
        int code = HIWORD(wp);

        // Tab buttons
        if (code == BN_CLICKED && id == IDC_TAB_FLATWORLD) { SwitchTab(hwnd, 0); return 0; }
        if (code == BN_CLICKED && id == IDC_TAB_OVERLAY)   { SwitchTab(hwnd, 1); return 0; }

        // Clicking a paired white STATIC label toggles its checkbox
        if (code == STN_CLICKED && id >= IDC_LBL_CHK_ENABLED && id <= IDC_LBL_CHK_OVL_COMPACT) {
            int chkId = IDC_CHK_ENABLED + (id - IDC_LBL_CHK_ENABLED);
            bool cur = (IsDlgButtonChecked(hwnd, chkId) == BST_CHECKED);
            g_SuppressEvents = true;
            CheckDlgButton(hwnd, chkId, cur ? BST_UNCHECKED : BST_CHECKED);
            g_SuppressEvents = false;
            if (chkId == IDC_CHK_INFINITE) RefreshDynamicLabels(hwnd);
            HandleControlChanged(hwnd, chkId <= IDC_CHK_INFINITE);
            return 0;
        }

        if (code == BN_CLICKED && id >= IDC_CHK_ENABLED && id <= IDC_CHK_OVL_COMPACT) {
            if (id == IDC_CHK_INFINITE) RefreshDynamicLabels(hwnd);
            HandleControlChanged(hwnd, id <= IDC_CHK_INFINITE);
            return 0;
        }

        // Trigger mode radio buttons (or their white labels)
        if ((code == BN_CLICKED && id >= IDC_RAD_TRIG_HOLD && id <= IDC_RAD_TRIG_ALWAYS) ||
            (code == STN_CLICKED && id >= IDC_LBL_RAD_HOLD && id <= IDC_LBL_RAD_ALWAYS)) {
            int mode = (id >= IDC_LBL_RAD_HOLD) ? (id - IDC_LBL_RAD_HOLD) : (id - IDC_RAD_TRIG_HOLD);
            g_SuppressEvents = true;
            SetTriggerModeUi(hwnd, mode);
            g_SuppressEvents = false;
            HandleControlChanged(hwnd, false);
            return 0;
        }

        if (id == IDC_BTN_SAVED && code == BN_CLICKED) {
            ModConfig saved = g_Cb.GetSavedConfig ? g_Cb.GetSavedConfig() : g_SnapshotCfg;
            WriteConfigToControls(hwnd, saved, saved.Enabled);
            if (g_Cb.ApplyConfig) g_Cb.ApplyConfig(saved, saved.Enabled, true);
            SetStatus(hwnd, L"Loaded saved settings from DQM4FlatWorld.ini.");
            return 0;
        }

        if (id == IDC_BTN_DEFAULT && code == BN_CLICKED) {
            ModConfig def = MakeDefaultModConfig();
            WriteConfigToControls(hwnd, def, true);
            if (g_Cb.ApplyConfig) g_Cb.ApplyConfig(def, true, true);
            SetStatus(hwnd, L"Mod defaults applied (click Save to keep permanently).");
            return 0;
        }

        if (id == IDC_BTN_VANILLA && code == BN_CLICKED) {
            ModConfig van = MakeVanillaConfig();
            WriteConfigToControls(hwnd, van, false);
            if (g_Cb.ApplyConfig) g_Cb.ApplyConfig(van, false, true);
            SetStatus(hwnd, L"Vanilla settings applied (click Save to keep permanently).");
            return 0;
        }

        if (id == IDC_BTN_OK && code == BN_CLICKED) {
            bool active = true;
            ModConfig c = ReadConfigFromControls(hwnd, &active);
            g_SnapshotCfg = c;
            g_SnapshotActive = active;
            if (g_Cb.ApplyConfig) g_Cb.ApplyConfig(c, active, true);
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }

        if (id == IDC_BTN_SAVE && code == BN_CLICKED) {
            bool active = true;
            ModConfig c = ReadConfigFromControls(hwnd, &active);
            c.Enabled = active;
            g_SnapshotCfg = c;
            g_SnapshotActive = active;
            if (g_Cb.ApplyConfig) g_Cb.ApplyConfig(c, active, true);
            bool saved = g_Cb.SaveConfig ? g_Cb.SaveConfig(c) : false;
            SetStatus(hwnd, saved
                ? L"Saved to DQM4FlatWorld.ini!"
                : L"Error writing DQM4FlatWorld.ini.");
            return 0;
        }

        if (id == IDC_BTN_CANCEL && code == BN_CLICKED) {
            CloseAndRestoreIfNeeded(hwnd, true);
            return 0;
        }
        return 0;
    }

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            CloseAndRestoreIfNeeded(hwnd, true);
            return 0;
        }
        break;

    case WM_CLOSE:
        CloseAndRestoreIfNeeded(hwnd, true);
        return 0;

    case WM_TOGGLE_GUI: {
        if (IsWindowVisible(hwnd)) {
            ShowWindow(hwnd, SW_HIDE);
        } else {
            if (g_Cb.GetCurrentConfig) {
                g_SnapshotCfg = g_Cb.GetCurrentConfig(&g_SnapshotActive);
                WriteConfigToControls(hwnd, g_SnapshotCfg, g_SnapshotActive);
            }
            SetStatus(hwnd, L"Changes apply live  |  Press F9 to toggle  |  Esc to cancel");
            ClipCursor(nullptr);
            ShowWindow(hwnd, SW_SHOWNORMAL);
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            SetForegroundWindow(hwnd);
        }
        return 0;
    }

    case WM_SYNC_FROM_MOD: {
        if (IsWindowVisible(hwnd) && g_Cb.GetCurrentConfig) {
            bool active = true;
            ModConfig cur = g_Cb.GetCurrentConfig(&active);
            WriteConfigToControls(hwnd, cur, active);
        }
        return 0;
    }

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI GuiThreadProc(LPVOID) {
    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    g_BgBrush = CreateSolidBrush(kColBg);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = SettingsWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = g_BgBrush;
    wc.lpszClassName = L"DQM4FlatWorldSettingsWnd";
    RegisterClassExW(&wc);

    const int clientW = 560;
    const int clientH = 508;
    RECT rc{ 0, 0, clientW, clientH };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    DWORD exStyle = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    AdjustWindowRectEx(&rc, style, FALSE, exStyle);

    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int x = 40;
    int y = 40;

    g_Hwnd = CreateWindowExW(exStyle, wc.lpszClassName,
        L"DQM4 Flat World & Monster Overlay v3.5.7", style, x, y, w, h,
        nullptr, nullptr, wc.hInstance, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE) {
            CloseAndRestoreIfNeeded(g_Hwnd, true);
            continue;
        }
        if (!IsDialogMessageW(g_Hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (g_Font) DeleteObject(g_Font);
    if (g_FontBold) DeleteObject(g_FontBold);
    if (g_BgBrush) DeleteObject(g_BgBrush);
    g_Hwnd = nullptr;
    return 0;
}

} // namespace

void ToggleSettingsWindow(const GuiCallbacks& cb) {
    g_Cb = cb;
    if (!g_GuiThread) {
        g_GuiThread = CreateThread(nullptr, 0, GuiThreadProc, nullptr, 0, &g_GuiThreadId);
        for (int i = 0; i < 40 && !g_Hwnd; ++i) Sleep(25);
    }
    if (g_Hwnd) {
        PostMessageW(g_Hwnd, WM_TOGGLE_GUI, 0, 0);
    }
}

void NotifySettingsWindowExternalChange() {
    if (g_Hwnd && IsWindowVisible(g_Hwnd)) {
        PostMessageW(g_Hwnd, WM_SYNC_FROM_MOD, 0, 0);
    }
}

void ShutdownSettingsWindow() {
    if (g_Hwnd) {
        PostMessageW(g_Hwnd, WM_DESTROY, 0, 0);
    }
}
