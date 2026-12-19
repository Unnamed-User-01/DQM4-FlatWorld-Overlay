#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <share.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cmath>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <atomic>
#include <algorithm>
#include "gui.h"
#include "overlay.h"
#include "render_hook.h"

// =============================================================================
// winhttp.dll proxy table (92 exports)
// =============================================================================
static const char* kWinHttpExports[92] = {
    "DllCanUnloadNow",
    "DllGetClassObject",
    "Private1",
    "SvchostPushServiceGlobals",
    "WinHttpAddRequestHeaders",
    "WinHttpAddRequestHeadersEx",
    "WinHttpAutoProxySvcMain",
    "WinHttpCheckPlatform",
    "WinHttpCloseHandle",
    "WinHttpConnect",
    "WinHttpConnectionDeletePolicyEntries",
    "WinHttpConnectionDeletePolicyEntriesByAppSid",
    "WinHttpConnectionDeleteProxyInfo",
    "WinHttpConnectionFreeNameList",
    "WinHttpConnectionFreeProxyInfo",
    "WinHttpConnectionFreeProxyList",
    "WinHttpConnectionGetNameList",
    "WinHttpConnectionGetProxyInfo",
    "WinHttpConnectionGetProxyList",
    "WinHttpConnectionOnlyConvert",
    "WinHttpConnectionOnlyReceive",
    "WinHttpConnectionOnlySend",
    "WinHttpConnectionSetPolicyEntries",
    "WinHttpConnectionSetProxyInfo",
    "WinHttpConnectionUpdateIfIndexTable",
    "WinHttpCrackUrl",
    "WinHttpCreateProxyList",
    "WinHttpCreateProxyManager",
    "WinHttpCreateProxyResolver",
    "WinHttpCreateProxyResult",
    "WinHttpCreateUiCompatibleProxyString",
    "WinHttpCreateUrl",
    "WinHttpDetectAutoProxyConfigUrl",
    "WinHttpFreeProxyResult",
    "WinHttpFreeProxyResultEx",
    "WinHttpFreeProxySettings",
    "WinHttpFreeProxySettingsEx",
    "WinHttpFreeQueryConnectionGroupResult",
    "WinHttpGetDefaultProxyConfiguration",
    "WinHttpGetIEProxyConfigForCurrentUser",
    "WinHttpGetProxyForUrl",
    "WinHttpGetProxyForUrlEx",
    "WinHttpGetProxyForUrlEx2",
    "WinHttpGetProxyForUrlHvsi",
    "WinHttpGetProxyResult",
    "WinHttpGetProxyResultEx",
    "WinHttpGetProxySettingsEx",
    "WinHttpGetProxySettingsResultEx",
    "WinHttpGetProxySettingsVersion",
    "WinHttpGetTunnelSocket",
    "WinHttpOpen",
    "WinHttpOpenRequest",
    "WinHttpPacJsWorkerMain",
    "WinHttpProbeConnectivity",
    "WinHttpProtocolCompleteUpgrade",
    "WinHttpProtocolReceive",
    "WinHttpProtocolSend",
    "WinHttpQueryAuthSchemes",
    "WinHttpQueryConnectionGroup",
    "WinHttpQueryDataAvailable",
    "WinHttpQueryHeaders",
    "WinHttpQueryHeadersEx",
    "WinHttpQueryOption",
    "WinHttpReadData",
    "WinHttpReadDataEx",
    "WinHttpReadProxySettings",
    "WinHttpReadProxySettingsHvsi",
    "WinHttpReceiveResponse",
    "WinHttpRefreshProxySettings",
    "WinHttpRegisterProxyChangeNotification",
    "WinHttpResetAutoProxy",
    "WinHttpResolverGetProxyForUrl",
    "WinHttpSaveProxyCredentials",
    "WinHttpSendRequest",
    "WinHttpSetCredentials",
    "WinHttpSetDefaultProxyConfiguration",
    "WinHttpSetOption",
    "WinHttpSetProxySettingsPerUser",
    "WinHttpSetSecureLegacyServersAppCompat",
    "WinHttpSetStatusCallback",
    "WinHttpSetTimeouts",
    "WinHttpTimeFromSystemTime",
    "WinHttpTimeToSystemTime",
    "WinHttpUnregisterProxyChangeNotification",
    "WinHttpWebSocketClose",
    "WinHttpWebSocketCompleteUpgrade",
    "WinHttpWebSocketQueryCloseStatus",
    "WinHttpWebSocketReceive",
    "WinHttpWebSocketSend",
    "WinHttpWebSocketShutdown",
    "WinHttpWriteData",
    "WinHttpWriteProxySettings",
};

extern "C" FARPROC g_OrigProcs[92] = { 0 };
static HMODULE g_RealWinHttp = nullptr;
static HMODULE g_SelfModule = nullptr;

// =============================================================================
// Logging & Config
// =============================================================================
static wchar_t g_DllDir[MAX_PATH] = { 0 };
static wchar_t g_IniPath[MAX_PATH] = { 0 };
static wchar_t g_LogPath[MAX_PATH] = { 0 };
static std::mutex g_LogMutex;
static FILE* g_LogFile = nullptr;

static void LogMsg(const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_LogMutex);
    if (!g_LogFile) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(g_LogFile, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list args;
    va_start(args, fmt);
    vfprintf(g_LogFile, fmt, args);
    va_end(args);
    fprintf(g_LogFile, "\n");
    fflush(g_LogFile);
}

static ModConfig g_Cfg;
static bool g_ModActive = true;
static std::mutex g_StateMutex;
static std::atomic<float> g_FogOpacityFast{ 0.15f };
static std::atomic<float> g_FogDistFast{ 1.0f };
static std::atomic<float> g_DofScaleFast{ 0.0f };
static std::atomic<float> g_FovOffsetFast{ 0.0f };
static std::atomic<float> g_SpawnDistScaleFast{ 4.0f };
static std::atomic<bool>  g_OverlayEnabledFast{ true };
static std::atomic<bool>  g_CurrentMapHasCurve{ false };
static std::atomic<bool>  g_InMonsterMarathon{ false };
static std::atomic<bool>  g_EdgeFixFast{ false };
static std::atomic<bool>  g_OccHooksInstalled{ false };
static std::atomic<float> g_OccPlaneDistFast{ 5000.0f };
static std::atomic<float> g_OccCurveFactorFast{ 0.000006f };
static float g_LiveVanillaPlaneDist  = 2500.0f;
static float g_LiveVanillaCurveCoeff = 0.00012f;
static float g_LiveVanillaTotalMult  = 1.0f;

// Shared globals & MASM thunks for surgical distance-aware downward-only (-Z) HW + HZB occlusion hooks
struct alignas(8) FBoxSphereBoundsD {
    double OriginX, OriginY, OriginZ;
    double ExtentX, ExtentY, ExtentZ;
    double SphereRadius;
};
static_assert(sizeof(FBoxSphereBoundsD) == 0x38, "FBoxSphereBoundsD size mismatch");

extern "C" {
    volatile uint8_t g_OccHookActive = 0;
    const float*     g_ExpandOccFloatPtr = nullptr;
    void*            g_HwOccResume = nullptr;
    void*            g_HzbOccResume = nullptr;
    void OccHookHW();
    void OccHookHZB();

    const FBoxSphereBoundsD* __cdecl AdjustOcclusionBounds(
        const FBoxSphereBoundsD* orig, const double* viewOrigin)
    {
        if (!orig || !viewOrigin) return orig;

        const double dx = orig->OriginX - viewOrigin[0];
        const double dy = orig->OriginY - viewOrigin[1];
        const double distSq2D = dx * dx + dy * dy;

        const double planeDist = static_cast<double>(g_OccPlaneDistFast.load(std::memory_order_relaxed));
        const double effStart  = (planeDist > 500.0) ? (planeDist - 500.0) : 0.0;
        const double maxReach  = effStart - orig->SphereRadius;
        if (maxReach > 0.0 && distSq2D <= maxReach * maxReach) {
            return orig; // Inside flat PlaneDistance zone: 0 cm bloat -> 100% vanilla HW + HZB occlusion!
        }

        const double dist = std::sqrt(distSq2D) + orig->SphereRadius;
        if (dist <= effStart) return orig;

        const double over = dist - effStart;
        const double kFactor = static_cast<double>(g_OccCurveFactorFast.load(std::memory_order_relaxed));
        // 1.75x safety factor covers camera-height curve boost; clamped to 35m max
        double drop = 1.75 * kFactor * over * over;
        if (drop < 50.0) return orig;
        if (drop > 3500.0) drop = 3500.0;

        // Downward-only (-Z) expansion:
        //   Max.Z' = OriginZ + ExtentZ (0 cm upward sky bloat!)
        //   Min.Z' = OriginZ - ExtentZ - drop (exact downward curve coverage!)
        //   ExtentX, ExtentY untouched (0 cm horizontal bloat!)
        const double halfDrop = 0.5 * drop;
        static thread_local FBoxSphereBoundsD tlsBounds;
        tlsBounds.OriginX      = orig->OriginX;
        tlsBounds.OriginY      = orig->OriginY;
        tlsBounds.OriginZ      = orig->OriginZ - halfDrop;
        tlsBounds.ExtentX      = orig->ExtentX;
        tlsBounds.ExtentY      = orig->ExtentY;
        tlsBounds.ExtentZ      = orig->ExtentZ + halfDrop;
        tlsBounds.SphereRadius = orig->SphereRadius + halfDrop;
        return &tlsBounds;
    }
}

static void SyncFastVisualFlagsLocked() {
    const bool active = g_ModActive && g_Cfg.Enabled;
    g_FogOpacityFast.store(active ? g_Cfg.FogOpacityScale : 1.0f, std::memory_order_relaxed);
    g_FogDistFast.store(active ? g_Cfg.FogDistanceScale : 1.0f, std::memory_order_relaxed);
    g_DofScaleFast.store(active ? g_Cfg.DofScale : 1.0f, std::memory_order_relaxed);
    g_FovOffsetFast.store(active ? g_Cfg.FovOffset : 0.0f, std::memory_order_relaxed);
    const float spawnScale = !active ? 1.0f : (g_Cfg.InfiniteDrawDistance ? 10.0f : (g_Cfg.DrawDistanceScale < 1.0f ? 1.0f : g_Cfg.DrawDistanceScale));
    g_SpawnDistScaleFast.store(spawnScale, std::memory_order_relaxed);
    g_OverlayEnabledFast.store(g_Cfg.OverlayEnabled, std::memory_order_relaxed);
    const bool edgeFix = active && !g_InMonsterMarathon.load(std::memory_order_relaxed) &&
        g_CurrentMapHasCurve.load(std::memory_order_relaxed) &&
        g_Cfg.CurveEdgeFix && (g_Cfg.CurveScale < 0.999f);
    g_EdgeFixFast.store(edgeFix, std::memory_order_relaxed);

    const float effPlane = (std::max)(0.0f, g_LiveVanillaPlaneDist * g_Cfg.PlaneDistanceScale);
    const float effK     = (std::max)(0.0f, g_LiveVanillaTotalMult * g_Cfg.CurveScale * g_LiveVanillaCurveCoeff);
    g_OccPlaneDistFast.store(effPlane, std::memory_order_relaxed);
    g_OccCurveFactorFast.store(effK, std::memory_order_relaxed);
    g_OccHookActive = (edgeFix && g_OccHooksInstalled.load(std::memory_order_relaxed)) ? 1 : 0;
}

static bool HasIniKey(const wchar_t* section, const wchar_t* key) {
    wchar_t buf[32] = { 0 };
    GetPrivateProfileStringW(section, key, L"__MISSING__", buf, 32, g_IniPath);
    return wcscmp(buf, L"__MISSING__") != 0;
}

static float ReadIniFloat(const wchar_t* section, const wchar_t* key, float defVal) {
    wchar_t buf[64] = { 0 };
    wchar_t defStr[64] = { 0 };
    swprintf_s(defStr, L"%.4f", defVal);
    GetPrivateProfileStringW(section, key, defStr, buf, 64, g_IniPath);
    return (float)_wtof(buf);
}

static int ReadIniInt(const wchar_t* section, const wchar_t* key, int defVal) {
    return (int)GetPrivateProfileIntW(section, key, defVal, g_IniPath);
}

static ModConfig ReadConfigFromIni() {
    ModConfig c;
    c.Enabled = ReadIniInt(L"Settings", L"Enabled", 1) != 0;
    wchar_t menuKeyBuf[64] = { 0 };
    GetPrivateProfileStringW(L"Settings", L"MenuKey", L"F9", menuKeyBuf, 64, g_IniPath);
    c.MenuKey = ParseMenuKeyString(menuKeyBuf, VK_F9);
    c.CurveScale = ReadIniFloat(L"Settings", L"CurveScale", 0.05f);
    if (c.CurveScale < 0.0f) c.CurveScale = 0.0f;
    if (c.CurveScale > 2.0f) c.CurveScale = 2.0f;
    c.CurveEdgeFix = ReadIniInt(L"Settings", L"CurveEdgeFix", 1) != 0;
    c.PlaneDistanceScale = ReadIniFloat(L"Settings", L"PlaneDistanceScale", 2.50f);
    if (c.PlaneDistanceScale < 0.1f) c.PlaneDistanceScale = 0.1f;

    if (HasIniKey(L"Visuals", L"FogOpacityScale")) {
        c.FogOpacityScale = ReadIniFloat(L"Visuals", L"FogOpacityScale", 0.15f);
    } else if (HasIniKey(L"Visuals", L"DisableFog")) {
        // Backwards compatibility with v2.14 DisableFog=1/0
        c.FogOpacityScale = (ReadIniInt(L"Visuals", L"DisableFog", 1) != 0) ? 0.00f : 1.00f;
    } else {
        c.FogOpacityScale = 0.15f;
    }
    if (c.FogOpacityScale < 0.0f) c.FogOpacityScale = 0.0f;
    if (c.FogOpacityScale > 2.0f) c.FogOpacityScale = 2.0f;

    c.FogDistanceScale = ReadIniFloat(L"Visuals", L"FogDistanceScale", 1.00f);
    if (c.FogDistanceScale < 0.5f) c.FogDistanceScale = 0.5f;
    if (c.FogDistanceScale > 6.0f) c.FogDistanceScale = 6.0f;

    c.RimLightScale = ReadIniFloat(L"Visuals", L"RimLightScale", 0.00f);
    if (c.RimLightScale < 0.0f) c.RimLightScale = 0.0f;
    if (c.RimLightScale > 2.0f) c.RimLightScale = 2.0f;

    c.DofScale = ReadIniFloat(L"Visuals", L"DofScale", 0.00f);
    if (c.DofScale < 0.0f) c.DofScale = 0.0f;
    if (c.DofScale > 1.0f) c.DofScale = 1.0f;

    c.FovOffset = ReadIniFloat(L"Visuals", L"FovOffset", 0.00f);
    if (c.FovOffset < -10.0f) c.FovOffset = -10.0f;
    if (c.FovOffset >  30.0f) c.FovOffset =  30.0f;

    c.TerrainFullDetail = ReadIniInt(L"Visuals", L"TerrainFullDetail", 1) != 0;
    c.InfiniteDrawDistance = ReadIniInt(L"Visuals", L"InfiniteDrawDistance", 0) != 0;

    float legacyStream = ReadIniFloat(L"Visuals", L"StreamingDistanceScale", 4.00f);
    float legacyStatic = ReadIniFloat(L"Visuals", L"StaticMeshDistanceScale", legacyStream);
    c.DrawDistanceScale = ReadIniFloat(L"Visuals", L"DrawDistanceScale", legacyStatic);
    if (c.DrawDistanceScale < 1.0f) c.DrawDistanceScale = 1.0f;
    if (c.DrawDistanceScale > 10.0f) c.DrawDistanceScale = 10.0f;

    c.OverlayEnabled = ReadIniInt(L"Overlay", L"Enabled", 1) != 0;
    c.OverlayTriggerMode = ReadIniInt(L"Overlay", L"TriggerMode", 0);
    if (c.OverlayTriggerMode < 0 || c.OverlayTriggerMode > 2) c.OverlayTriggerMode = 0;
    c.OverlayShowLoot = ReadIniInt(L"Overlay", L"ShowLoot", 1) != 0;
    c.OverlayCompactMode = ReadIniInt(L"Overlay", L"CompactMode", 0) != 0;
    c.OverlayMaxDistance = ReadIniFloat(L"Overlay", L"MaxDistance", 40.0f);
    if (c.OverlayMaxDistance < 10.0f)  c.OverlayMaxDistance = 10.0f;
    if (c.OverlayMaxDistance > 100.0f) c.OverlayMaxDistance = 100.0f;
    c.OverlayScale = ReadIniFloat(L"Overlay", L"Scale", 1.00f);
    if (c.OverlayScale < 0.75f) c.OverlayScale = 0.75f;
    if (c.OverlayScale > 1.50f) c.OverlayScale = 1.50f;

    c.LogAllMPCs = ReadIniInt(L"Debug", L"LogAllMPCs", 0) != 0;
    return c;
}

static void WriteDefaultIniIfMissing() {
    if (GetFileAttributesW(g_IniPath) != INVALID_FILE_ATTRIBUTES) return;
    FILE* f = _wfsopen(g_IniPath, L"wb", _SH_DENYWR);
    if (!f) return;
    static const char kDefaultIni[] =
        "; =============================================================================\r\n"
        "; DQM4 Flat World & Monster Overlay Mod v4.3.0 - Configuration\r\n"
        "; Dragon Quest Monsters: The Withered World (PC / Steam / Steam Deck)\r\n"
        "; =============================================================================\r\n"
        "; In-game menu:\r\n"
        ";   Press F9 (or your custom MenuKey below) or L3 + RB (controller) to open/close.\r\n"
        ";   Hold/tap LB (Run 2) or Left Alt to show overhead field monster info.\r\n"
        "; =============================================================================\r\n"
        "\r\n"
        "[Settings]\r\n"
        "; Enable mod on startup (1 = enabled, 0 = vanilla)\r\n"
        "Enabled=1\r\n"
        "\r\n"
        "; Keyboard shortcut to open/close the in-game settings menu (default: F9)\r\n"
        "; Supported names: F1-F24, Insert, Delete, Home, End, PageUp, PageDown, Pause,\r\n"
        ";                  ScrollLock, Tilde, Num0-Num9, A-Z, 0-9, None, or hex VK (e.g. 0x79)\r\n"
        "MenuKey=F9\r\n"
        "\r\n"
        "; World curvature strength: 0.00 = completely flat, 0.05 = default, 1.00 = vanilla\r\n"
        "CurveScale=0.05\r\n"
        "\r\n"
        "; Curve Edge Fix (1 = enabled, 0 = off): prevents far cliffs/trees blinking near edges\r\n"
        "CurveEdgeFix=1\r\n"
        "\r\n"
        "; Flat distance multiplier before world curvature begins (2.50 = default)\r\n"
        "PlaneDistanceScale=2.50\r\n"
        "\r\n"
        "[Visuals]\r\n"
        "; Distant horizon fog opacity (0.00 = off, 0.15 = default, 1.00 = vanilla, up to 2.00)\r\n"
        "FogOpacityScale=0.15\r\n"
        "\r\n"
        "; Distant horizon fog start distance multiplier (0.50 to 6.00)\r\n"
        "FogDistanceScale=1.00\r\n"
        "\r\n"
        "; Terrain rim lighting strength (0.00 = off, 1.00 = vanilla)\r\n"
        "RimLightScale=0.00\r\n"
        "\r\n"
        "; Depth of Field blur strength (0.00 = off, 1.00 = vanilla)\r\n"
        "DofScale=0.00\r\n"
        "\r\n"
        "; Field of View offset in degrees (-10.00 to +30.00, 0.00 = vanilla)\r\n"
        "FovOffset=0.00\r\n"
        "\r\n"
        "; Force highest terrain LOD everywhere (1 = yes, 0 = auto)\r\n"
        "TerrainFullDetail=1\r\n"
        "\r\n"
        "; Load everything at infinite distance (1 = yes, 0 = use DrawDistanceScale)\r\n"
        "InfiniteDrawDistance=0\r\n"
        "\r\n"
        "; Unified draw, shadow & monster spawn distance multiplier (1.00 to 10.00)\r\n"
        "DrawDistanceScale=4.00\r\n"
        "\r\n"
        "[Overlay]\r\n"
        "; Enable overhead Field Monster Info Overlay (1 = enabled, 0 = disabled)\r\n"
        "Enabled=1\r\n"
        "\r\n"
        "; Trigger mode for LB / Left Alt: 0 = Hold, 1 = Toggle, 2 = Always visible\r\n"
        "TriggerMode=0\r\n"
        "\r\n"
        "; Show Common & Rare drops once recruited in Monsterpedia (1 = yes, 0 = no)\r\n"
        "ShowLoot=1\r\n"
        "\r\n"
        "; Compact single-line pill style (1 = compact, 0 = full card)\r\n"
        "CompactMode=0\r\n"
        "\r\n"
        "; Maximum display distance in meters (10.0 to 100.0)\r\n"
        "MaxDistance=40.00\r\n"
        "\r\n"
        "; Overlay UI scale multiplier (0.75 to 1.50)\r\n"
        "Scale=1.00\r\n"
        "\r\n"
        "[Debug]\r\n"
        "LogAllMPCs=0\r\n";
    fwrite(kDefaultIni, 1, sizeof(kDefaultIni) - 1, f);
    fclose(f);
    LogMsg("Created default DQM4FlatWorld.ini");
}

static void LoadConfig() {
    WriteDefaultIniIfMissing();
    ModConfig c = ReadConfigFromIni();
    {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        g_Cfg = c;
        g_ModActive = c.Enabled;
        SyncFastVisualFlagsLocked();
    }
    UpdateOverlayConfig(c);
    SetMenuHotkey(c.MenuKey);

    std::string menuKeyName = FormatMenuKeyName(c.MenuKey);
    LogMsg("Config loaded: Enabled=%d MenuKey=%s CurveScale=%.2f EdgeFix=%d PlaneDist=%.2f FogOpacity=%.2f FogDist=%.2f Rim=%.2f Dof=%.2f Fov=%+.0f FullTerrain=%d Infinite=%d DrawDist=%.2f | Overlay=%d Mode=%d Loot=%d Compact=%d Dist=%.0fm Scale=%.2f",
        c.Enabled ? 1 : 0, menuKeyName.c_str(), c.CurveScale, c.CurveEdgeFix ? 1 : 0, c.PlaneDistanceScale,
        c.FogOpacityScale, c.FogDistanceScale, c.RimLightScale, c.DofScale, c.FovOffset,
        c.TerrainFullDetail ? 1 : 0, c.InfiniteDrawDistance ? 1 : 0, c.DrawDistanceScale,
        c.OverlayEnabled ? 1 : 0, c.OverlayTriggerMode, c.OverlayShowLoot ? 1 : 0,
        c.OverlayCompactMode ? 1 : 0, c.OverlayMaxDistance, c.OverlayScale);
}

static bool SaveConfigToIni(const ModConfig& c) {
    auto writeInt = [&](const wchar_t* sec, const wchar_t* key, int val) -> bool {
        wchar_t buf[32];
        swprintf_s(buf, L"%d", val);
        return WritePrivateProfileStringW(sec, key, buf, g_IniPath) != FALSE;
    };
    auto writeFloat = [&](const wchar_t* sec, const wchar_t* key, float val) -> bool {
        wchar_t buf[32];
        swprintf_s(buf, L"%.2f", val);
        return WritePrivateProfileStringW(sec, key, buf, g_IniPath) != FALSE;
    };

    bool ok = true;
    ok &= writeInt  (L"Settings", L"Enabled",              c.Enabled ? 1 : 0);
    {
        std::string keyNameA = FormatMenuKeyName(c.MenuKey);
        wchar_t keyNameW[64] = { 0 };
        MultiByteToWideChar(CP_UTF8, 0, keyNameA.c_str(), -1, keyNameW, 64);
        ok &= (WritePrivateProfileStringW(L"Settings", L"MenuKey", keyNameW, g_IniPath) != FALSE);
    }
    ok &= writeFloat(L"Settings", L"CurveScale",           c.CurveScale);
    ok &= writeInt  (L"Settings", L"CurveEdgeFix",         c.CurveEdgeFix ? 1 : 0);
    ok &= writeFloat(L"Settings", L"PlaneDistanceScale",   c.PlaneDistanceScale);
    ok &= writeFloat(L"Visuals",  L"FogOpacityScale",      c.FogOpacityScale);
    ok &= writeFloat(L"Visuals",  L"FogDistanceScale",     c.FogDistanceScale);
    ok &= writeFloat(L"Visuals",  L"RimLightScale",        c.RimLightScale);
    ok &= writeFloat(L"Visuals",  L"DofScale",             c.DofScale);
    ok &= writeFloat(L"Visuals",  L"FovOffset",            c.FovOffset);
    ok &= writeInt  (L"Visuals",  L"TerrainFullDetail",    c.TerrainFullDetail ? 1 : 0);
    ok &= writeInt  (L"Visuals",  L"InfiniteDrawDistance", c.InfiniteDrawDistance ? 1 : 0);
    ok &= writeFloat(L"Visuals",  L"DrawDistanceScale",    c.DrawDistanceScale);
    ok &= writeInt  (L"Overlay",  L"Enabled",              c.OverlayEnabled ? 1 : 0);
    ok &= writeInt  (L"Overlay",  L"TriggerMode",          c.OverlayTriggerMode);
    ok &= writeInt  (L"Overlay",  L"ShowLoot",             c.OverlayShowLoot ? 1 : 0);
    ok &= writeInt  (L"Overlay",  L"CompactMode",          c.OverlayCompactMode ? 1 : 0);
    ok &= writeFloat(L"Overlay",  L"MaxDistance",          c.OverlayMaxDistance);
    ok &= writeFloat(L"Overlay",  L"Scale",                c.OverlayScale);
    LogMsg("Saved configuration to DQM4FlatWorld.ini (%s)", ok ? "OK" : "FAILED");
    return ok;
}

// =============================================================================
// UE5 Minimal Types & Engine Function Pointers
// =============================================================================
struct FString {
    wchar_t* Data;
    int32_t Num;
    int32_t Max;
};

#pragma pack(push, 4)
struct FCollectionScalarParameter {
    uint64_t ParameterName; // FName (8 bytes, 4-byte aligned in UE5)
    uint32_t Id[4];         // FGuid (16 bytes)
    float DefaultValue;     // +0x18 (4 bytes)
};
struct FCollectionVectorParameter {
    uint64_t ParameterName; // FName (8 bytes, 4-byte aligned in UE5)
    uint32_t Id[4];         // FGuid (16 bytes)
    float R, G, B, A;       // +0x18 (16 bytes, FLinearColor)
};
#pragma pack(pop)
static_assert(sizeof(FCollectionScalarParameter) == 0x1C, "FCollectionScalarParameter size mismatch");
static_assert(sizeof(FCollectionVectorParameter) == 0x28, "FCollectionVectorParameter size mismatch");

struct FUObjectItem {
    void* Object;
    int32_t Flags;
    int32_t ClusterRootIndex;
    int32_t SerialNumber;
    int32_t Pad;
};
static_assert(sizeof(FUObjectItem) == 0x18, "FUObjectItem size mismatch");

struct FLinearColor {
    float R, G, B, A;
};

using FnSetScalarParameterValue = bool(__fastcall*)(void* inst, uint64_t paramName, float value);
using FnSetVectorParameterValue = bool(__fastcall*)(void* inst, uint64_t paramName, const FLinearColor* value);
using FnGetScalarParameterValue = bool(__fastcall*)(void* inst, uint64_t paramName, float* outValue);
using FnGetVectorParameterValue = bool(__fastcall*)(void* inst, uint64_t paramName, FLinearColor* outValue);
using FnUpdateRenderState       = void(__fastcall*)(void* inst, uint8_t bRecreateUniformBuffer);
using FnWeakObjectPtrGet        = void*(__fastcall*)(const void* weakPtr);
using FnWeakObjectPtrIsValid    = uint8_t(__fastcall*)(const void* weakPtr);
using FnNameToString            = void*(__fastcall*)(const uint64_t* fnamePtr, FString* outStr);
using FnNameCtor                = void*(__fastcall*)(uint64_t* outName, const wchar_t* str, int32_t findType);
using FnMemoryFree              = void(__fastcall*)(void* ptr);
using FnPrimSetCullDistance       = void(__fastcall*)(void* primComp, float newCullDistance);
using FnPrimSetCachedMaxDraw      = void(__fastcall*)(void* primComp, float newCachedMaxDraw);
using FnIsmSetCullDistances       = void(__fastcall*)(void* ismComp, int32_t startCull, int32_t endCull);
using FnPPRebuild                 = void(__fastcall*)(void* mgr, void* ppComp, void* arg3);
using FnPPSwapFog                 = void(__fastcall*)(void* mgr, void* matPtrPtr);
using FnPPSetWeight               = void(__fastcall*)(void* mgr, void** ppCompPtr, void* nameStr, float weight);
using FnSpawnerCheck              = uint8_t(__fastcall*)(void* ctrl, float arg2, void* arg3, uint8_t arg4, void* arg5, void* arg6, void* arg7);
using FnMidSetScalar              = void(__fastcall*)(void* mid, uint64_t paramName, float value);
using FnLandscapeSetForcedLOD     = void(__fastcall*)(void* landComp, int32_t inForcedLod);
using FnGetCameraView             = void(__fastcall*)(void* camComp, float deltaTime, void* desiredView);
using FnGetViewFrustumBounds      = void(__fastcall*)(void* outFrustum, const double* viewProjMatrix, uint8_t bUseNearPlane, uint8_t bUseFarPlane, const void* overrideNearPlane);
using FnWidgetIsVisible           = uint8_t(__fastcall*)(void* widget);
using FnViewportSubsysGet         = void*(__fastcall*)(void* gameInst);
using FnViewportSubsysHasWidget   = uint8_t(__fastcall*)(void* subsys, void* userWidget);
using FnTextToString              = const FString*(__fastcall*)(const void* ftextPtr);
using FnGetMonsterLibrary         = void*(__fastcall*)();
using FnIsMonsterLibraryFlag      = uint8_t(__fastcall*)(void* lib, int32_t monsterKindId);
using FnGetOwnedMonsterCount      = int32_t(__fastcall*)(void* allMonsters, int32_t monsterKindId);
using FnGetLanguage               = int32_t(__fastcall*)();

static FnSetScalarParameterValue  g_OrigSetScalar = nullptr;
static FnSetVectorParameterValue  g_OrigSetVector = nullptr;
static FnGetScalarParameterValue  g_OrigGetScalar = nullptr;
static FnGetVectorParameterValue  g_OrigGetVector = nullptr;
static FnUpdateRenderState        g_OrigUpdateRenderState = nullptr;
static FnWeakObjectPtrGet         g_WeakGet = nullptr;
static FnWeakObjectPtrIsValid     g_WeakIsValid = nullptr;
static FnNameToString             g_NameToString = nullptr;
static FnNameCtor                 g_NameCtor = nullptr;
static FnMemoryFree               g_MemoryFree = nullptr;
static FnPrimSetCullDistance      g_PrimSetCullDistance = nullptr;
static FnPrimSetCachedMaxDraw     g_PrimSetCachedMaxDraw = nullptr;
static FnIsmSetCullDistances      g_IsmSetCullDistances = nullptr;
static FnPPRebuild                g_OrigPPRebuild = nullptr;
static FnPPSwapFog                g_OrigPPSwapFog = nullptr;
static FnPPSetWeight              g_OrigPPSetWeight = nullptr;
static FnSpawnerCheck             g_OrigSpawnerCheck = nullptr;
static FnMidSetScalar             g_MidSetScalar = nullptr;
static FnLandscapeSetForcedLOD    g_LandscapeSetForcedLOD = nullptr;
static FnGetCameraView            g_OrigGetCameraView = nullptr;
static FnGetViewFrustumBounds     g_OrigGetViewFrustumBounds = nullptr;
static FnWidgetIsVisible          g_WidgetIsVisible = nullptr;
static FnViewportSubsysGet        g_ViewportSubsysGet = nullptr;
static FnViewportSubsysHasWidget  g_ViewportSubsysHasWidget = nullptr;
static FnTextToString             g_TextToString = nullptr;
static FnGetMonsterLibrary        g_GetMonsterLibrary = nullptr;
static FnIsMonsterLibraryFlag     g_IsMonsterSeen = nullptr;
static FnIsMonsterLibraryFlag     g_IsMonsterRecruited = nullptr;
static FnGetOwnedMonsterCount     g_GetOwnedMonsterCount = nullptr;
static size_t                     g_LibToAllMonstersOffset = 0;
static FnGetLanguage              g_GetLanguage = nullptr;

static void**    g_ConsoleManagerPtr      = nullptr; // IConsoleManager**
static void***   g_UObjectChunksPtr       = nullptr; // FUObjectItem*** (GUObjectArray.ObjObjects.Objects)
static int32_t*  g_UObjectNumPtr          = nullptr; // int32_t*        (GUObjectArray.ObjObjects.NumElements)
static void**    g_DtFieldMonsterStatus   = nullptr; // DT_FieldMonsterStatus singleton (820 entries, stride 0x1A0)
static void**    g_DtMonsterKind          = nullptr; // DT_MonsterKind singleton        (619 entries, stride 0x210)
static void**    g_DtMonsterKindName      = nullptr; // DT_MonsterKindName singleton    (619 entries, stride 0x20, JP FText at +0x18)
static void**    g_DtMonsterLineageName   = nullptr; // DT_MonsterLineageName singleton (8 entries,   stride 0x20, JP FText at +0x18)
static void**    g_DtItemName             = nullptr; // DT_UITextItemName singleton     (466 entries, stride 0x20, JP FText at +0x18)
static void**    g_DtAccessoryName        = nullptr; // DT_UITextAccessoryName singleton(66 entries,  stride 0x20, JP FText at +0x18)
static void**    g_PosMonsterKindName     = nullptr; // Localization/PartOfSpeech/DT_MonsterKindName    (619 entries, stride 0x18)
static void**    g_PosMonsterLineageName  = nullptr; // Localization/PartOfSpeech/DT_MonsterLineageName (8 entries,   stride 0x18)
static void**    g_PosItemName            = nullptr; // Localization/PartOfSpeech/DT_UITextItemName     (466 entries, stride 0x28)
static void**    g_PosAccessoryName       = nullptr; // Localization/PartOfSpeech/DT_UITextAccessoryName(66 entries,  stride 0x28)
static void**    g_DtUiTextMonsterLibrary = nullptr; // Localized DT_UITextMonsterLibrary (10 entries, stride 0x20, FText +0x18: [3]=Common, [4]=Rare)
static void**    g_DtUiTextCommon         = nullptr; // Localized DT_UITextCommon         (83 entries, stride 0x20, FText +0x18: [12]=Lv., [14]=Rank)

// =============================================================================
// Pattern Scanning & Inline Hook Engine
// =============================================================================
struct SectionRange {
    uint8_t* start;
    size_t size;
};

static bool GetCodeSection(HMODULE mod, SectionRange& out) {
    auto* base = reinterpret_cast<uint8_t*>(mod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (memcmp(sec->Name, ".data1", 6) == 0 || memcmp(sec->Name, ".text", 5) == 0) {
            out.start = base + sec->VirtualAddress;
            out.size = sec->Misc.VirtualSize;
            return true;
        }
    }
    return false;
}

static uint8_t* PatternScan(const SectionRange& sec, const int16_t* pat, size_t len, size_t* outCount = nullptr) {
    uint8_t* firstMatch = nullptr;
    size_t count = 0;
    const uint8_t first = static_cast<uint8_t>(pat[0]);
    const size_t limit = sec.size >= len ? sec.size - len : 0;
    for (size_t i = 0; i <= limit; ++i) {
        if (sec.start[i] != first) continue;
        bool ok = true;
        for (size_t j = 1; j < len; ++j) {
            if (pat[j] >= 0 && sec.start[i + j] != static_cast<uint8_t>(pat[j])) {
                ok = false;
                break;
            }
        }
        if (ok) {
            if (!firstMatch) firstMatch = sec.start + i;
            ++count;
        }
    }
    if (outCount) *outCount = count;
    return firstMatch;
}

static uint8_t* ResolveRel32(uint8_t* instrAfterDisp, int32_t disp) {
    return instrAfterDisp + disp;
}

static bool InstallDetour(uint8_t* target, void* detour, size_t stolenLen, void** outTrampoline) {
    if (stolenLen < 14) return false;

    uint8_t* tramp = reinterpret_cast<uint8_t*>(
        VirtualAlloc(nullptr, stolenLen + 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) return false;

    // Copy prologue bytes (verified zero RIP-relative instructions)
    memcpy(tramp, target, stolenLen);

    // Append absolute jump back to target + stolenLen
    uint8_t* jmpBack = tramp + stolenLen;
    jmpBack[0] = 0xFF;
    jmpBack[1] = 0x25;
    *(uint32_t*)(jmpBack + 2) = 0;
    *(uint64_t*)(jmpBack + 6) = reinterpret_cast<uint64_t>(target + stolenLen);

    DWORD oldProt = 0;
    if (!VirtualProtect(target, stolenLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }

    target[0] = 0xFF;
    target[1] = 0x25;
    *(uint32_t*)(target + 2) = 0;
    *(uint64_t*)(target + 6) = reinterpret_cast<uint64_t>(detour);
    for (size_t i = 14; i < stolenLen; ++i) target[i] = 0x90;

    DWORD dummy = 0;
    VirtualProtect(target, stolenLen, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), target, stolenLen);
    FlushInstructionCache(GetCurrentProcess(), tramp, stolenLen + 16);

    *outTrampoline = tramp;
    return true;
}

static bool InstallMidJump(uint8_t* target, void* detour, size_t stealLen) {
    if (!target || !detour || stealLen < 14) return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(target, stealLen, PAGE_EXECUTE_READWRITE, &oldProt)) return false;
    target[0] = 0xFF;
    target[1] = 0x25;
    *reinterpret_cast<int32_t*>(target + 2) = 0;
    *reinterpret_cast<uint64_t*>(target + 6) = reinterpret_cast<uint64_t>(detour);
    for (size_t i = 14; i < stealLen; ++i) {
        target[i] = 0x90;
    }
    DWORD dummy = 0;
    VirtualProtect(target, stealLen, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), target, stealLen);
    return true;
}

// =============================================================================
// String Helpers
// =============================================================================
static std::wstring FNameToWString(uint64_t fname) {
    if (!g_NameToString || !g_MemoryFree || fname == 0) return L"";
    FString fs = { nullptr, 0, 0 };
    g_NameToString(&fname, &fs);
    std::wstring res;
    if (fs.Data && fs.Num > 0) {
        res.assign(fs.Data, (size_t)(fs.Num - 1));
    }
    if (fs.Data) {
        g_MemoryFree(fs.Data);
    }
    return res;
}

static std::string WStringToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return "";
    std::string out((size_t)needed, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &out[0], needed, nullptr, nullptr);
    return out;
}

static bool ContainsInsensitive(const std::wstring& hay, const wchar_t* needle) {
    std::wstring h = hay;
    std::wstring n(needle);
    for (auto& ch : h) ch = towlower(ch);
    for (auto& ch : n) ch = towlower(ch);
    return h.find(n) != std::wstring::npos;
}

static std::unordered_map<std::wstring, float> g_VanillaFloatCVars;
static std::unordered_map<std::wstring, int>   g_VanillaIntCVars;
static std::unordered_map<std::wstring, float> g_LastAppliedFloatCVars;
static std::unordered_map<std::wstring, int>   g_LastAppliedIntCVars;

// =============================================================================
// UE5 Console Variable Getter / Setter (SEH-protected)
// =============================================================================
static void* FindUECVarSafe(const wchar_t* name) {
    if (!g_ConsoleManagerPtr) return nullptr;
    __try {
        void* mgr = *g_ConsoleManagerPtr;
        if (!mgr) return nullptr;
        void** mgrVt = *(void***)mgr;
        using FnFindVar = void*(__fastcall*)(void* mgr, const wchar_t* name, uint8_t bTrack);
        auto fnFind = reinterpret_cast<FnFindVar>(mgrVt[0xC0 / 8]);
        return fnFind(mgr, name, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static bool GetUECVarFloatSafe(const wchar_t* name, float* outVal) {
    void* cvar = FindUECVarSafe(name);
    if (!cvar) return false;
    __try {
        void** vt = *(void***)cvar;
        using FnAsFloat = float*(__fastcall*)(void* cvar);
        auto fnAsFloat = reinterpret_cast<FnAsFloat>(vt[0x70 / 8]);
        float* data = fnAsFloat(cvar);
        if (!data) return false;
        *outVal = data[0]; // GameThread shadowed value
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool GetUECVarIntSafe(const wchar_t* name, int* outVal) {
    void* cvar = FindUECVarSafe(name);
    if (!cvar) return false;
    __try {
        void** vt = *(void***)cvar;
        using FnAsInt = int*(__fastcall*)(void* cvar);
        auto fnAsInt = reinterpret_cast<FnAsInt>(vt[0x68 / 8]);
        int* data = fnAsInt(cvar);
        if (!data) return false;
        *outVal = data[0]; // GameThread shadowed value
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SetUECVarSafe(const wchar_t* name, const wchar_t* valStr) {
    void* cvar = FindUECVarSafe(name);
    if (!cvar) return false;
    __try {
        void** varVt = *(void***)cvar;
        using FnSetStr = void(__fastcall*)(void* cvar, const wchar_t* val, uint32_t setBy, uint64_t tag);
        auto fnSet = reinterpret_cast<FnSetStr>(varVt[0xA8 / 8]);
        // 0x0D000000 = ECVF_SetByConsole
        fnSet(cvar, valStr, 0x0D000000u, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SetUECVarFloatDirectSafe(const wchar_t* name, float val) {
    // Directly updates TConsoleVariableData<float> GameThread & RenderThread shadowed values
    // without invoking OnChanged sinks mid-UpdateRenderState (avoids foliage cluster rebuild crashes!)
    void* cvar = FindUECVarSafe(name);
    if (!cvar) return false;
    __try {
        void** vt = *(void***)cvar;
        using FnAsFloat = float*(__fastcall*)(void* cvar);
        auto fnAsFloat = reinterpret_cast<FnAsFloat>(vt[0x70 / 8]);
        float* data = fnAsFloat(cvar);
        if (!data) return false;
        data[0] = val; // GameThread
        data[1] = val; // RenderThread
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void ApplyCVarsOnGameThread(bool fogOnly = false, bool forceReapply = false) {
    ModConfig cfg;
    bool active = true;
    {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        cfg = g_Cfg;
        active = g_ModActive && g_Cfg.Enabled;
    }

    wchar_t buf[64];

    auto getVanillaFloat = [&](const wchar_t* name, float fallbackVanilla) -> float {
        std::wstring key(name);
        auto it = g_VanillaFloatCVars.find(key);
        if (it != g_VanillaFloatCVars.end()) return it->second;
        float cur = fallbackVanilla;
        if (GetUECVarFloatSafe(name, &cur)) {
            g_VanillaFloatCVars[key] = cur;
            LogMsg("Captured vanilla CVar %s = %.4f", WStringToUtf8(name).c_str(), cur);
        } else {
            g_VanillaFloatCVars[key] = fallbackVanilla;
            cur = fallbackVanilla;
        }
        return cur;
    };

    auto getVanillaInt = [&](const wchar_t* name, int fallbackVanilla) -> int {
        std::wstring key(name);
        auto it = g_VanillaIntCVars.find(key);
        if (it != g_VanillaIntCVars.end()) return it->second;
        int cur = fallbackVanilla;
        if (GetUECVarIntSafe(name, &cur)) {
            g_VanillaIntCVars[key] = cur;
            LogMsg("Captured vanilla CVar %s = %d", WStringToUtf8(name).c_str(), cur);
        } else {
            g_VanillaIntCVars[key] = fallbackVanilla;
            cur = fallbackVanilla;
        }
        return cur;
    };

    auto applyFloat = [&](const wchar_t* name, float targetVal, float fallbackVanilla, bool directOnly = false) {
        std::wstring key(name);
        float van = getVanillaFloat(name, fallbackVanilla);
        float valToSet = active ? targetVal : van;
        auto lit = g_LastAppliedFloatCVars.find(key);
        if (!forceReapply && lit != g_LastAppliedFloatCVars.end() && fabsf(lit->second - valToSet) < 0.0001f) {
            return;
        }
        bool ok = false;
        if (directOnly) {
            ok = SetUECVarFloatDirectSafe(name, valToSet);
        } else {
            swprintf_s(buf, L"%.4f", valToSet);
            ok = SetUECVarSafe(name, buf);
        }
        if (ok) g_LastAppliedFloatCVars[key] = valToSet;
        LogMsg("CVar %s = %.4f [%s] (%s)", WStringToUtf8(name).c_str(), valToSet, active ? "MOD" : "VANILLA", ok ? "OK" : "failed");
    };

    auto applyInt = [&](const wchar_t* name, int targetVal, int fallbackVanilla, bool forceWhenFogOnly = false) {
        std::wstring key(name);
        int van = getVanillaInt(name, fallbackVanilla);
        int valToSet = (active || forceWhenFogOnly) ? targetVal : van;
        auto lit = g_LastAppliedIntCVars.find(key);
        if (!forceReapply && lit != g_LastAppliedIntCVars.end() && lit->second == valToSet) {
            return;
        }
        swprintf_s(buf, L"%d", valToSet);
        bool ok = SetUECVarSafe(name, buf);
        if (ok) g_LastAppliedIntCVars[key] = valToSet;
        LogMsg("CVar %s = %d [%s] (%s)", WStringToUtf8(name).c_str(), valToSet, (active || forceWhenFogOnly) ? "MOD" : "VANILLA", ok ? "OK" : "failed");
    };

    if (!fogOnly) {
        // Depth of Field CVars (0% disables native UE5 DOF completely; 1-100% scales blur size)
        int   vanDofQual = getVanillaInt(L"r.DepthOfFieldQuality", 2);
        float vanDofMax  = getVanillaFloat(L"r.DepthOfField.MaxSize", 100.0f);
        applyInt(L"r.DepthOfFieldQuality", (cfg.DofScale <= 0.001f) ? 0 : vanDofQual, vanDofQual);
        applyFloat(L"r.DepthOfField.MaxSize", vanDofMax * cfg.DofScale, vanDofMax, false);

        bool inf = cfg.InfiniteDrawDistance;
        float effScale = inf ? 10.0f : (cfg.DrawDistanceScale < 1.0f ? 1.0f : cfg.DrawDistanceScale);

        // Scale from exact captured vanilla values (game ships r.ViewDistanceScale=2.0, r.StaticMeshLODDistanceScale=0.5)
        // NOTE: foliage.LODDistanceScale is intentionally left untouched (raising it breaks Use_CameraDithering on bamboo/plants!)
        // NOTE: Texture streaming pool CVars (r.Streaming.FullyLoadUsedTextures / r.MipMapLODBias / r.Streaming.Boost) are
        //       intentionally left untouched so UE5 respects VRAM limits on Steam Deck (16GB unified RAM) & 8GB GPUs!
        float vanViewDist = getVanillaFloat(L"r.ViewDistanceScale", 2.0f);
        float vanMeshLod  = getVanillaFloat(L"r.StaticMeshLODDistanceScale", 0.5f);
        float vanLandLod  = getVanillaFloat(L"r.LandscapeLODDistributionScale", 1.0f);
        float vanFoliage  = getVanillaFloat(L"foliage.CullDistanceScale", 1.0f);
        float vanGrass    = getVanillaFloat(L"grass.CullDistanceScale", 1.0f);

        applyFloat(L"r.ViewDistanceScale", vanViewDist * effScale, vanViewDist, false);
        applyFloat(L"r.StaticMeshLODDistanceScale", inf ? 0.05f : (vanMeshLod / effScale), vanMeshLod, false);
        applyFloat(L"r.LandscapeLODDistributionScale", vanLandLod * (inf ? 8.0f : (std::min)(effScale, 8.0f)), vanLandLod, false);
        applyFloat(L"foliage.CullDistanceScale", vanFoliage * effScale, vanFoliage, false);
        applyFloat(L"grass.CullDistanceScale", vanGrass * effScale, vanGrass, false);

        // Surgical Curve Edge Fix (v4.2.0):
        //   1) HookGetViewFrustumBounds widens TOP plane (x3.00) while keeping Side/Bot tight (x1.05) -> ~90% less off-screen foliage!
        //   2) OccHookHW + OccHookHZB expand occlusion bboxes ONLY downward (-Z) and ONLY beyond PlaneDistance
        //      (0 cm bloat on nearby bamboo, 0 cm upward sky bloat, 0 cm X/Y bloat; leaves global ExpandAllOcclusionTestedBBoxesAmount=0!)
        //   3) r.CullInstances = 0 skips tight GPU [-1,+1] clip for distant HISM trees near top edge
        const bool inMarathon  = g_InMonsterMarathon.load(std::memory_order_relaxed);
        const bool mapHasCurve = g_CurrentMapHasCurve.load(std::memory_order_relaxed);
        const bool edgeFix     = active && !inMarathon && mapHasCurve && cfg.CurveEdgeFix && (cfg.CurveScale < 0.999f);
        const bool useFallbackGlobalOcc = edgeFix && !g_OccHooksInstalled.load(std::memory_order_relaxed);

        int   vanFoliageDisCull = getVanillaInt(L"foliage.DisableCull", 0);
        int   vanCullInst       = getVanillaInt(L"r.CullInstances", 1);
        int   vanFrustumCull    = getVanillaInt(L"r.Visibility.FrustumCull.Enabled", 1);
        int   vanOcclusion      = getVanillaInt(L"r.AllowOcclusionQueries", 1);
        float vanExpandOcc      = getVanillaFloat(L"r.ExpandAllOcclusionTestedBBoxesAmount", 0.0f);

        applyInt(L"foliage.DisableCull", inf ? 1 : vanFoliageDisCull, vanFoliageDisCull);
        applyInt(L"r.Visibility.FrustumCull.Enabled", vanFrustumCull, vanFrustumCull);
        applyInt(L"r.AllowOcclusionQueries", vanOcclusion, vanOcclusion);
        applyFloat(L"r.ExpandAllOcclusionTestedBBoxesAmount", useFallbackGlobalOcc ? 2000.0f : vanExpandOcc, vanExpandOcc, false);
        applyInt(L"r.CullInstances", edgeFix ? 0 : vanCullInst, vanCullInst);

        // Distant shadows (keeps CSM sun shadows crisp on distant terrain/trees/monsters,
        // while capping Per-Object inset shadows & sub-8px shadow maps to save GPU/VRAM in towns, castles & forests!)
        float shadowDistMult = inf ? 5.0f : (std::min)(effScale, 5.0f);
        float perObjMult     = inf ? 2.5f : (std::min)(effScale, 2.0f);
        float vanShadowDist  = getVanillaFloat(L"r.Shadow.DistanceScale", 1.0f);
        float vanRadiusThr   = getVanillaFloat(L"r.Shadow.RadiusThreshold", 0.01f);
        float vanPerObjScale = getVanillaFloat(L"r.Shadow.PerObjectCastDistanceRadiusScale", 10.0f);
        float vanPerObjMin   = getVanillaFloat(L"r.Shadow.PerObjectCastDistanceMin", 2000.0f);
        float vanCsmTrans    = getVanillaFloat(L"r.Shadow.CSM.TransitionScale", 1.0f);
        int   vanMinRes      = getVanillaInt(L"r.Shadow.MinResolution", 16);
        int   vanFadeRes     = getVanillaInt(L"r.Shadow.FadeResolution", 32);
        int   vanCascades    = getVanillaInt(L"r.Shadow.CSM.MaxCascades", 4);

        applyFloat(L"r.Shadow.DistanceScale", vanShadowDist * shadowDistMult, vanShadowDist, false);
        applyFloat(L"r.Shadow.RadiusThreshold", (std::max)(0.005f, vanRadiusThr / perObjMult), vanRadiusThr, false);
        applyInt(L"r.Shadow.MinResolution", (std::max)(8, (int)lroundf((float)vanMinRes / perObjMult)), vanMinRes);
        applyInt(L"r.Shadow.FadeResolution", (std::max)(16, (int)lroundf((float)vanFadeRes / perObjMult)), vanFadeRes);
        applyFloat(L"r.Shadow.PerObjectCastDistanceRadiusScale", vanPerObjScale * perObjMult, vanPerObjScale, false);
        applyFloat(L"r.Shadow.PerObjectCastDistanceMin", vanPerObjMin * perObjMult, vanPerObjMin, false);
        applyInt(L"r.Shadow.CSM.MaxCascades", (inf || effScale >= 2.0f) ? (std::max)(vanCascades, 4) : vanCascades, vanCascades);
        applyFloat(L"r.Shadow.CSM.TransitionScale", (inf || effScale >= 2.0f) ? (std::max)(vanCsmTrans, 2.0f) : vanCsmTrans, vanCsmTrans, false);
    }

    // Fog CVars (r.Fog + r.VolumetricFog): disabled ONLY when Fog Opacity is 0% (Off)
    bool fogOff = active && (cfg.FogOpacityScale <= 0.001f);
    applyInt(L"r.Fog", fogOff ? 0 : 1, 1, fogOnly);
    applyInt(L"r.VolumetricFog", fogOff ? 0 : 1, 1, fogOnly);
}

// =============================================================================
// UObject Safe Helpers (SEH-protected)
// =============================================================================
static bool SafeReadUObjectFName(void* obj, uint64_t* outFName) {
    __try {
        if (!obj) return false;
        *outFName = *(uint64_t*)((uint8_t*)obj + 0x18);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeGetUObjectAt(FUObjectItem** chunks, int32_t idx, void** outObj) {
    __try {
        FUObjectItem* chunk = chunks[idx >> 16];
        if (!chunk) return false;
        const FUObjectItem& item = chunk[idx & 0xFFFF];
        if (!item.Object || (item.Flags & 0x10200000)) return false;
        *outObj = item.Object;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeGetUObjectWithSerialAt(FUObjectItem** chunks, int32_t idx, void** outObj, int32_t* outSerial) {
    __try {
        FUObjectItem* chunk = chunks[idx >> 16];
        if (!chunk) return false;
        const FUObjectItem& item = chunk[idx & 0xFFFF];
        if (!item.Object || (item.Flags & 0x10200000)) return false;
        *outObj    = item.Object;
        *outSerial = item.SerialNumber;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeIsSlotStillAlive(FUObjectItem** chunks, int32_t numElements, void* obj, int32_t idx, int32_t serial) {
    if (!chunks || !obj || idx < 0 || idx >= numElements) return false;
    __try {
        FUObjectItem* chunk = chunks[idx >> 16];
        if (!chunk) return false;
        const FUObjectItem& item = chunk[idx & 0xFFFF];
        if (item.Object != obj || (item.Flags & 0x10200000)) return false;
        if (serial != 0 && item.SerialNumber != serial) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadUObjectClassFName(void* obj, uint64_t* outClassFName) {
    __try {
        if (!obj) return false;
        void* cls = *(void**)((uint8_t*)obj + 0x10); // UObject::ClassPrivate
        if (!cls) return false;
        *outClassFName = *(uint64_t*)((uint8_t*)cls + 0x18);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// =============================================================================
// Unified Native Component Draw Distance Scaler (SEH-protected, subclass-aware)
// - Walks UClass::SuperStruct (+0x40) once per UClass* to catch ALL subclasses:
//     * UInstancedStaticMeshComponent & subclasses (ISM, HISM, FoliageISM, GrassISM, HLODISM):
//         1) Per-instance culling via ISM::SetCullDistances (+0x6D0/+0x6D4; 0,0 = true infinite!)
//         2) Component-level culling via LDMaxDrawDistance (+0x25C) + SetCachedMaxDrawDistance (+0x260)
//     * UStaticMeshComponent & subclasses (StaticMesh, SplineMesh, ControlPointMesh, etc.):
//         LDMaxDrawDistance (+0x25C) + direct SetCachedMaxDrawDistance (+0x260; 0.0f = true infinite!)
//     * UHeightCullingComponent & subclasses:
//         highDist (+0xC0), lowDist (+0xC4), target->vt[+0x2B8]
// - Never touches USkeletalMeshComponent or FFieldMapParameterTable (prevents significance flicker!)
// =============================================================================
static constexpr float kInfiniteHccFloat = 999999.0f;

enum class CompKind : uint8_t {
    None = 0,
    StaticMesh,     // UStaticMeshComponent and non-ISM subclasses (SplineMeshComponent, etc.)
    InstancedMesh,  // UInstancedStaticMeshComponent and subclasses (HISM, FoliageISM, GrassISM, HLODISM)
    HeightCulling,  // UHeightCullingComponent and subclasses
    Landscape       // ULandscapeComponent (ForcedLOD)
};

struct CachedCompClassKind {
    uint32_t nameIdx = 0;
    CompKind kind    = CompKind::None;
};

struct VanillaPrimCull {
    void*   obj        = nullptr;
    int32_t idx        = -1;
    int32_t serial     = 0;
    float   ldDist     = 0.0f;
    float   cachedDist = 0.0f;
};
struct VanillaIsmCull {
    void*   obj       = nullptr;
    int32_t idx       = -1;
    int32_t serial    = 0;
    int32_t startDist = 0;
    int32_t endDist   = 0;
};
struct VanillaHccCull {
    void*   obj      = nullptr;
    int32_t idx      = -1;
    int32_t serial   = 0;
    float   highDist = 0.0f;
    float   lowDist  = 0.0f;
};
struct VanillaLandscapeLod {
    void*   obj       = nullptr;
    int32_t idx       = -1;
    int32_t serial    = 0;
    int32_t forcedLod = -1;
};

static std::unordered_map<void*, CachedCompClassKind>      g_ClassKindCache;
static std::unordered_map<uint64_t, VanillaPrimCull>       g_VanillaPrimCull;
static std::unordered_map<uint64_t, VanillaIsmCull>        g_VanillaIsmCull;
static std::unordered_map<uint64_t, VanillaHccCull>        g_VanillaHccCull;
static std::unordered_map<uint64_t, VanillaLandscapeLod>   g_VanillaLandscapeLod;
static bool      g_LoggedSubclassSummary = false;
static int32_t   g_LastSeenUObjectNum = 0;
static ULONGLONG g_LastSublevelRescanTick = 0;

static void PruneDeadComponentCachesSafe() {
    if (!g_UObjectChunksPtr || !g_UObjectNumPtr) return;
    int32_t numElements = *g_UObjectNumPtr;
    FUObjectItem** chunks = reinterpret_cast<FUObjectItem**>(*g_UObjectChunksPtr);
    if (!chunks || numElements <= 0 || numElements > 4000000) return;

    auto pruneMap = [&](auto& mp) -> size_t {
        size_t removed = 0;
        for (auto it = mp.begin(); it != mp.end(); ) {
            if (!SafeIsSlotStillAlive(chunks, numElements, it->second.obj, it->second.idx, it->second.serial)) {
                it = mp.erase(it);
                ++removed;
            } else {
                ++it;
            }
        }
        return removed;
    };

    const size_t rPrim = pruneMap(g_VanillaPrimCull);
    const size_t rIsm  = pruneMap(g_VanillaIsmCull);
    const size_t rHcc  = pruneMap(g_VanillaHccCull);
    const size_t rLand = pruneMap(g_VanillaLandscapeLod);
    const size_t total = rPrim + rIsm + rHcc + rLand;
    if (total > 0) {
        LogMsg("Pruned %zu unloaded component cache entries (SM=%zu ISM=%zu HCC=%zu Land=%zu)",
            total, rPrim, rIsm, rHcc, rLand);
    }
    if (g_ClassKindCache.size() > 8192) {
        g_ClassKindCache.clear();
    }
}

static bool SafeIsNonCdoUObject(void* obj) {
    __try {
        uint32_t flags = *reinterpret_cast<uint32_t*>((uint8_t*)obj + 0x08);
        return (flags & 0x00000030u) == 0; // Skip RF_ClassDefaultObject | RF_ArchetypeObject
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadUObjectClassAndName(void* obj, void** outCls, uint32_t* outClsNameIdx) {
    __try {
        if (!obj) return false;
        void* cls = *reinterpret_cast<void**>((uint8_t*)obj + 0x10);
        if (!cls) return false;
        *outCls = cls;
        *outClsNameIdx = *reinterpret_cast<uint32_t*>((uint8_t*)cls + 0x18);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static CompKind SafeClassifyUClass(void* cls, uint32_t fnSM, uint32_t fnISM, uint32_t fnHCC, uint32_t fnLand) {
    __try {
        void* cur = cls;
        for (int depth = 0; cur && depth < 16; ++depth) {
            uint32_t cmpIdx = *reinterpret_cast<uint32_t*>((uint8_t*)cur + 0x18);
            if (fnISM  && cmpIdx == fnISM)  return CompKind::InstancedMesh;
            if (fnSM   && cmpIdx == fnSM)   return CompKind::StaticMesh;
            if (fnHCC  && cmpIdx == fnHCC)  return CompKind::HeightCulling;
            if (fnLand && cmpIdx == fnLand) return CompKind::Landscape;
            // UStruct::SuperStruct at +0x40 (verified in UE5 StructBaseChain layout)
            void* super = *reinterpret_cast<void**>((uint8_t*)cur + 0x40);
            if (!super || super == cur || (reinterpret_cast<uintptr_t>(super) & 7u) != 0) break;
            cur = super;
        }
        return CompKind::None;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return CompKind::None;
    }
}

static bool SafeReadLandscapeForcedLOD(void* comp, int32_t* outLod) {
    __try {
        *outLod = *reinterpret_cast<int32_t*>((uint8_t*)comp + 0x6A4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeCallLandscapeSetForcedLOD(void* comp, int32_t newLod) {
    if (!g_LandscapeSetForcedLOD) return false;
    __try {
        g_LandscapeSetForcedLOD(comp, newLod);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadPrimCull(void* comp, float* outLd, float* outCached) {
    __try {
        *outLd     = *reinterpret_cast<float*>((uint8_t*)comp + 0x25C);
        *outCached = *reinterpret_cast<float*>((uint8_t*)comp + 0x260);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeApplyPrimCull(void* comp, float newLd, float newCached) {
    __try {
        *reinterpret_cast<float*>((uint8_t*)comp + 0x25C) = newLd;
        if (g_PrimSetCachedMaxDraw) {
            g_PrimSetCachedMaxDraw(comp, newCached);
            return true;
        }
        if (g_PrimSetCullDistance) {
            g_PrimSetCullDistance(comp, newCached);
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadIsmCull(void* comp, int32_t* outStart, int32_t* outEnd) {
    __try {
        *outStart = *reinterpret_cast<int32_t*>((uint8_t*)comp + 0x6D0);
        *outEnd   = *reinterpret_cast<int32_t*>((uint8_t*)comp + 0x6D4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeCallIsmSetCull(void* comp, int32_t newStart, int32_t newEnd) {
    if (!g_IsmSetCullDistances) return false;
    __try {
        g_IsmSetCullDistances(comp, newStart, newEnd);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadHcc(void* comp, float* outHigh, float* outLow, void** outTarget) {
    __try {
        *outHigh   = *reinterpret_cast<float*>((uint8_t*)comp + 0xC0);
        *outLow    = *reinterpret_cast<float*>((uint8_t*)comp + 0xC4);
        *outTarget = *reinterpret_cast<void**>((uint8_t*)comp + 0xC8);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeApplyHcc(void* comp, float newHigh, float newLow, void* target) {
    __try {
        *reinterpret_cast<float*>((uint8_t*)comp + 0xC0) = newHigh;
        *reinterpret_cast<float*>((uint8_t*)comp + 0xC4) = newLow;
        if (target) {
            void** vt = *reinterpret_cast<void***>(target);
            if (vt && vt[0x2B8 / 8]) {
                using FnTargetSetCull = void(__fastcall*)(void* t, float dist);
                auto fn = reinterpret_cast<FnTargetSetCull>(vt[0x2B8 / 8]);
                fn(target, newLow > 0.0f ? newLow : newHigh);
            }
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool UpdatePrimComponentCull(void* obj, int32_t idx, int32_t serial, bool infiniteDraw, float drawScale) {
    float ld = 0.0f, cached = 0.0f;
    if (!SafeReadPrimCull(obj, &ld, &cached)) return false;

    uint64_t key = reinterpret_cast<uint64_t>(obj) ^ ((uint64_t)idx << 32);
    auto it = g_VanillaPrimCull.find(key);
    if (it == g_VanillaPrimCull.end() || it->second.obj != obj || it->second.serial != serial) {
        // Only capture components that actually have a finite vanilla draw distance
        bool validLd     = std::isfinite(ld)     && ld     > 1.0f && ld     < 10000000.0f;
        bool validCached = std::isfinite(cached) && cached > 1.0f && cached < 10000000.0f;
        if (!validLd && !validCached) return false;
        VanillaPrimCull rec{ obj, idx, serial, validLd ? ld : 0.0f, validCached ? cached : 0.0f };
        g_VanillaPrimCull[key] = rec;
        it = g_VanillaPrimCull.find(key);
    }

    float targetLd = 0.0f;
    float targetCached = 0.0f;
    if (infiniteDraw) {
        // 0.0f = UE5 native infinite draw distance (completely disables primitive distance culling!)
        targetLd = 0.0f;
        targetCached = 0.0f;
    } else if (drawScale <= 1.001f) {
        // Exact vanilla restore
        targetLd = it->second.ldDist;
        targetCached = it->second.cachedDist;
    } else {
        float baseCached = (it->second.cachedDist > 1.0f) ? it->second.cachedDist : it->second.ldDist;
        targetLd     = (it->second.ldDist > 1.0f) ? (it->second.ldDist * drawScale) : 0.0f;
        targetCached = baseCached * drawScale;
    }

    if (fabsf(ld - targetLd) > 1.0f || fabsf(cached - targetCached) > 1.0f) {
        return SafeApplyPrimCull(obj, targetLd, targetCached);
    }
    return false;
}

struct MatchedDistanceComp {
    void*    obj    = nullptr;
    void*    clsPtr = nullptr;
    int32_t  idx    = -1;
    int32_t  serial = 0;
    CompKind kind   = CompKind::None;
};

static bool ScanDistanceSliceSafe(
    FUObjectItem* chunk, int32_t baseIdx, int32_t& curI, int32_t endI,
    uint32_t fnSM, uint32_t fnISM, uint32_t fnHCC, uint32_t fnLand,
    void*& lastNoneCls, std::vector<MatchedDistanceComp>& outMatches)
{
    __try {
        for (; curI < endI; ++curI) {
            const FUObjectItem& item = chunk[curI];
            void* obj = item.Object;
            if (!obj || (item.Flags & 0x10200000)) continue;
            void* clsPtr = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(obj) + 0x10);
            if (!clsPtr || clsPtr == lastNoneCls) continue;

            const uint32_t clsNameIdx = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(clsPtr) + 0x18);
            CompKind kind = CompKind::None;
            auto cit = g_ClassKindCache.find(clsPtr);
            if (cit != g_ClassKindCache.end() && cit->second.nameIdx == clsNameIdx) {
                kind = cit->second.kind;
            } else {
                kind = SafeClassifyUClass(clsPtr, fnSM, fnISM, fnHCC, fnLand);
                g_ClassKindCache[clsPtr] = CachedCompClassKind{ clsNameIdx, kind };
            }

            if (kind == CompKind::None) {
                lastNoneCls = clsPtr;
                continue;
            }

            const uint32_t objFlags = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(obj) + 0x08);
            if ((objFlags & 0x00000030u) != 0) continue; // Skip CDO / Archetype

            outMatches.push_back(MatchedDistanceComp{ obj, clsPtr, baseIdx + curI, item.SerialNumber, kind });
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static int ApplyAllDistanceOverridesSafe(bool infiniteDraw, float drawScale, bool terrainFullDetail, int32_t startIdx = 0) {
    if (!g_UObjectChunksPtr || !g_UObjectNumPtr || !g_NameCtor) return 0;
    int32_t numElements = *g_UObjectNumPtr;
    FUObjectItem** chunks = reinterpret_cast<FUObjectItem**>(*g_UObjectChunksPtr);
    if (!chunks || numElements <= 0 || numElements > 4000000) return 0;
    g_LastSeenUObjectNum = numElements;

    if (startIdx < 0) startIdx = 0;
    if (startIdx >= numElements) return 0;

    static uint32_t fnSM = 0, fnISM = 0, fnHCC = 0, fnLand = 0;
    if (fnSM == 0 && fnISM == 0) {
        uint64_t clsSM = 0, clsISM = 0, clsHCC = 0, clsLand = 0;
        g_NameCtor(&clsSM,   L"StaticMeshComponent", 0);
        g_NameCtor(&clsISM,  L"InstancedStaticMeshComponent", 0);
        g_NameCtor(&clsHCC,  L"HeightCullingComponent", 0);
        g_NameCtor(&clsLand, L"LandscapeComponent", 0);
        fnSM   = static_cast<uint32_t>(clsSM   & 0xFFFFFFFFULL);
        fnISM  = static_cast<uint32_t>(clsISM  & 0xFFFFFFFFULL);
        fnHCC  = static_cast<uint32_t>(clsHCC  & 0xFFFFFFFFULL);
        fnLand = static_cast<uint32_t>(clsLand & 0xFFFFFFFFULL);
    }

    std::vector<MatchedDistanceComp> matches;
    matches.reserve(startIdx == 0 ? 4096 : 256);

    const int32_t firstChunk = startIdx >> 16;
    const int32_t lastChunk  = (numElements - 1) >> 16;
    for (int32_t c = firstChunk; c <= lastChunk; ++c) {
        FUObjectItem* chunk = chunks[c];
        if (!chunk) continue;
        const int32_t baseIdx = c << 16;
        const int32_t localStart = (c == firstChunk) ? (startIdx & 0xFFFF) : 0;
        const int32_t localEnd   = (std::min)(65536, numElements - baseIdx);
        void* lastNoneCls = nullptr;
        for (int32_t s = localStart; s < localEnd; s += 256) {
            const int32_t e = (std::min)(s + 256, localEnd);
            int32_t curI = s;
            int faults = 0;
            while (curI < e && faults < 8) {
                if (ScanDistanceSliceSafe(chunk, baseIdx, curI, e, fnSM, fnISM, fnHCC, fnLand, lastNoneCls, matches)) {
                    break;
                }
                ++curI;
                ++faults;
            }
        }
    }

    int cntSM = 0, cntISM = 0, cntIsmPrim = 0, cntHCC = 0, cntLand = 0;
    std::unordered_map<uint64_t, int> subclassCounts;
    const bool logSummary = (!g_LoggedSubclassSummary && startIdx == 0);

    for (const auto& m : matches) {
        void* obj        = m.obj;
        const int32_t idx    = m.idx;
        const int32_t serial = m.serial;
        const CompKind kind  = m.kind;

        if (logSummary) {
            uint64_t cfn = 0;
            if (SafeReadUObjectFName(m.clsPtr, &cfn)) subclassCounts[cfn]++;
        }

        // 0. ULandscapeComponent (Terrain Full Detail -> ForcedLOD = 0)
        if (kind == CompKind::Landscape) {
            int32_t curLod = -1;
            if (SafeReadLandscapeForcedLOD(obj, &curLod)) {
                uint64_t key = reinterpret_cast<uint64_t>(obj) ^ ((uint64_t)idx << 32);
                auto it = g_VanillaLandscapeLod.find(key);
                if (it == g_VanillaLandscapeLod.end() || it->second.obj != obj || it->second.serial != serial) {
                    g_VanillaLandscapeLod[key] = VanillaLandscapeLod{ obj, idx, serial, curLod };
                    it = g_VanillaLandscapeLod.find(key);
                }
                int32_t targetLod = terrainFullDetail ? 0 : it->second.forcedLod;
                if (curLod != targetLod) {
                    if (SafeCallLandscapeSetForcedLOD(obj, targetLod)) ++cntLand;
                }
            }
            continue;
        }

        // 1. UHeightCullingComponent & subclasses
        if (kind == CompKind::HeightCulling) {
            float hi = 0.0f, lo = 0.0f;
            void* target = nullptr;
            if (!SafeReadHcc(obj, &hi, &lo, &target)) continue;

            uint64_t key = reinterpret_cast<uint64_t>(obj) ^ ((uint64_t)idx << 32);
            auto it = g_VanillaHccCull.find(key);
            if (it == g_VanillaHccCull.end() || it->second.obj != obj || it->second.serial != serial) {
                if ((!std::isfinite(hi) || hi <= 0.0f) && (!std::isfinite(lo) || lo <= 0.0f)) continue;
                g_VanillaHccCull[key] = VanillaHccCull{ obj, idx, serial, hi, lo };
                it = g_VanillaHccCull.find(key);
            }
            float newHi = infiniteDraw ? kInfiniteHccFloat : (it->second.highDist * drawScale);
            float newLo = infiniteDraw ? kInfiniteHccFloat : (it->second.lowDist  * drawScale);
            if (fabsf(hi - newHi) > 1.0f || fabsf(lo - newLo) > 1.0f) {
                if (SafeApplyHcc(obj, newHi, newLo, target)) ++cntHCC;
            }
            continue;
        }

        // 2. UInstancedStaticMeshComponent & ALL subclasses (ISM, HISM, FoliageISM, GrassISM, HLODISM)
        if (kind == CompKind::InstancedMesh) {
            // 2a. Per-instance cull distances (+0x6D0/+0x6D4)
            int32_t sDist = 0, eDist = 0;
            if (SafeReadIsmCull(obj, &sDist, &eDist)) {
                uint64_t key = reinterpret_cast<uint64_t>(obj) ^ ((uint64_t)idx << 32);
                auto it = g_VanillaIsmCull.find(key);
                if ((it == g_VanillaIsmCull.end() || it->second.obj != obj || it->second.serial != serial) &&
                    eDist > 0 && eDist <= 10000000) {
                    g_VanillaIsmCull[key] = VanillaIsmCull{ obj, idx, serial, sDist, eDist };
                    it = g_VanillaIsmCull.find(key);
                }
                if (it != g_VanillaIsmCull.end() && it->second.obj == obj && it->second.serial == serial) {
                    // (0, 0) = UE5 native no-cull with ZERO distance dither fade!
                    int32_t newS = infiniteDraw ? 0 : (int32_t)lroundf((float)it->second.startDist * drawScale);
                    int32_t newE = infiniteDraw ? 0 : (int32_t)lroundf((float)it->second.endDist   * drawScale);
                    if (sDist != newS || eDist != newE) {
                        if (SafeCallIsmSetCull(obj, newS, newE)) ++cntISM;
                    }
                }
            }
            // 2b. Component-level LDMaxDrawDistance / CachedMaxDrawDistance (+0x25C/+0x260)!
            if (UpdatePrimComponentCull(obj, idx, serial, infiniteDraw, drawScale)) {
                ++cntIsmPrim;
            }
            continue;
        }

        // 3. UStaticMeshComponent & ALL non-ISM subclasses (StaticMesh, SplineMesh, ControlPointMesh, etc.)
        if (kind == CompKind::StaticMesh) {
            if (UpdatePrimComponentCull(obj, idx, serial, infiniteDraw, drawScale)) {
                ++cntSM;
            }
        }
    }

    if (!g_LoggedSubclassSummary && !subclassCounts.empty()) {
        g_LoggedSubclassSummary = true;
        std::string summary;
        for (const auto& kv : subclassCounts) {
            if (!summary.empty()) summary += ", ";
            summary += WStringToUtf8(FNameToWString(kv.first)) + "=" + std::to_string(kv.second);
        }
        LogMsg("Discovered mesh/culling subclasses: %s", summary.c_str());
    }

    if (cntSM > 0 || cntISM > 0 || cntIsmPrim > 0 || cntHCC > 0 || cntLand > 0) {
        LogMsg("Distances/Terrain applied (inf=%d scale=x%.2f fullLand=%d): SM=%d ISM=%d ISM_Prim=%d HCC=%d LandLOD=%d",
            infiniteDraw ? 1 : 0, drawScale, terrainFullDetail ? 1 : 0,
            cntSM, cntISM, cntIsmPrim, cntHCC, cntLand);
    }
    return cntSM + cntISM + cntIsmPrim + cntHCC + cntLand;
}

// =============================================================================
// PostProcessVolume / PostProcessComponent Blendables (PPMI_Depth_Fog & DOF)
// =============================================================================
struct FWeightedBlendable {
    float Weight;
    uint32_t Pad;
    void* Object;
};
static_assert(sizeof(FWeightedBlendable) == 0x10, "FWeightedBlendable size mismatch");

// Map (ppOwnerObj, blendableObject) -> original vanilla weight
static std::unordered_map<uint64_t, float> g_VanillaPPWeights;
static std::unordered_set<uint64_t> g_LoggedPPBlendables;
static std::unordered_map<uint64_t, uint8_t> g_BlendableKindCache; // 0=Other, 1=Fog, 2=DOF, 3=Both

static bool SafeReadBlendablesArray(void* ppObj, size_t arrayOffset, FWeightedBlendable** outData, int32_t* outNum) {
    __try {
        auto* data = *(FWeightedBlendable**)((uint8_t*)ppObj + arrayOffset);
        int32_t num = *(int32_t*)((uint8_t*)ppObj + arrayOffset + 8);
        if (!data || num <= 0 || num > 128) return false;
        *outData = data;
        *outNum = num;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadBlendableEntry(FWeightedBlendable* data, int32_t i, float* outWeight, void** outObj, uint64_t* outObjFName) {
    __try {
        *outWeight = data[i].Weight;
        void* o = data[i].Object;
        *outObj = o;
        if (!o) return false;
        *outObjFName = *(uint64_t*)((uint8_t*)o + 0x18);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeWriteBlendableWeight(FWeightedBlendable* data, int32_t i, float newWeight) {
    __try {
        data[i].Weight = newWeight;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadPtrAt(void* base, size_t off, void** outPtr) {
    __try {
        if (!base) return false;
        void* p = *reinterpret_cast<void**>((uint8_t*)base + off);
        if (!p) return false;
        *outPtr = p;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadFloatAt(void* base, size_t off, float* outVal) {
    __try {
        if (!base) return false;
        *outVal = *reinterpret_cast<float*>((uint8_t*)base + off);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeWriteFloatAt(void* base, size_t off, float val) {
    __try {
        if (!base) return false;
        *reinterpret_cast<float*>((uint8_t*)base + off) = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Live monster spawn-distance hook: scales [ctrl+0xD8] (enable_spawn_by_distance_to_player)
// only for the duration of the check, then restores vanilla immediately (zero side effects!)
static std::atomic<bool> g_LoggedSpawnerHook{ false };

static uint8_t __fastcall HookSpawnerCheck(void* ctrl, float arg2, void* arg3, uint8_t arg4, void* arg5, void* arg6, void* arg7) {
    const float scale = g_SpawnDistScaleFast.load(std::memory_order_relaxed);
    float origDist = 0.0f;
    bool patched = false;
    if (ctrl && scale > 1.001f) {
        if (SafeReadFloatAt(ctrl, 0xD8, &origDist) &&
            std::isfinite(origDist) && origDist > 100.0f && origDist < 5000000.0f) {
            const float newDist = origDist * scale;
            if (SafeWriteFloatAt(ctrl, 0xD8, newDist)) {
                patched = true;
                if (!g_LoggedSpawnerHook.exchange(true, std::memory_order_relaxed)) {
                    LogMsg("Monster SpawnerCheck hook active: vanilla spawnDist=%.0f -> %.0f (x%.2f)", origDist, newDist, scale);
                }
            }
        }
    }
    uint8_t res = g_OrigSpawnerCheck(ctrl, arg2, arg3, arg4, arg5, arg6, arg7);
    if (patched) {
        SafeWriteFloatAt(ctrl, 0xD8, origDist);
    }
    return res;
}

// =============================================================================
// Live Monster Overlay Data Provider (SEH-protected, Game Thread, Zero Idle Cost)
// =============================================================================
struct CachedSpeciesMeta {
    int32_t lineage = 0;
    int32_t rank = 0;
    std::wstring name;
    std::wstring lineageName;
    std::wstring normalDrop;
    std::wstring rareDrop;
};

struct CachedFieldMonsterActor {
    void*   actor = nullptr;
    int32_t internalIndex = -1;
    int32_t serialNumber = 0;
    void*   fmsEntryOverride = nullptr;
};

struct CachedLibraryStatus {
    bool      seen = false;
    bool      recruited = false;
    int32_t   ownedCount = 0;
    ULONGLONG lastTick = 0;
};

struct CachedPtrFlag {
    uint32_t nameIdx = 0;
    bool     value = false;
};

static std::unordered_map<int32_t, CachedSpeciesMeta> g_SpeciesCache;
static std::unordered_map<int32_t, CachedLibraryStatus> g_LibraryCache;
static std::unordered_map<void*, CachedPtrFlag> g_GameCharClassCache;
static std::unordered_map<void*, CachedPtrFlag> g_CamSkipCache;
static std::vector<CachedFieldMonsterActor> g_CachedFieldMonsters;
static ULONGLONG g_LastMonsterActorScanTick = 0;
static int32_t   g_CachedOverlayLang = -1;
static bool      g_LoggedOverlaySample = false;
static std::unordered_set<void*> g_LoggedSkippedActors;
static int       g_SkipDiagLogCount = 0;
static std::unordered_set<void*> g_LoggedDroppedActors;
static int       g_DropDiagLogCount = 0;
static int       g_FecRescueLogCount = 0;

static bool SafeIsWidgetInViewport(void* widget);
static bool SafeIsWidgetVisible(void* widget);

static int32_t SafeReadGameLanguage() {
    if (!g_GetLanguage) return 1;
    __try {
        int32_t lang = g_GetLanguage();
        if (lang >= 0 && lang < 9) return lang;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 1;
    }
}

static void StripTextMarkup(std::wstring& s) {
    if (s.find(L'<') == std::wstring::npos) return;
    std::wstring clean;
    clean.reserve(s.size());
    bool inTag = false;
    for (wchar_t ch : s) {
        if (ch == L'<') { inTag = true; continue; }
        if (ch == L'>') { inTag = false; continue; }
        if (!inTag) clean.push_back(ch);
    }
    if (!clean.empty()) s = std::move(clean);
}

static bool SafeReadFTextTableString(void** tableGlobal, int32_t idx, int32_t maxCount, std::wstring& outStr) {
    outStr.clear();
    if (!tableGlobal || !g_TextToString || idx < 0 || idx >= maxCount) return false;
    __try {
        uint8_t* tbl = reinterpret_cast<uint8_t*>(*tableGlobal);
        if (!tbl) return false;
        const void* ftextPtr = tbl + 0x18 + static_cast<size_t>(idx) * 0x20;
        const FString* fs = g_TextToString(ftextPtr);
        if (!fs || !fs->Data || fs->Num <= 1 || fs->Num > 256) return false;
        outStr.assign(fs->Data, static_cast<size_t>(fs->Num - 1));
        StripTextMarkup(outStr);
        return !outStr.empty();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outStr.clear();
        return false;
    }
}

// Reads localized display string from Localization/PartOfSpeech/DT_* (verified from exe+0x580F840):
//   entry at table + 0x08 + id * 0x28:
//     +0x08 = uint8_t* langArray (stride 0xC0 per language 0..8)
//     +0x10 = int32_t  langCount
//   lang 1..5 (EN, FR, IT, DE, ES): FString at langArray + lang * 0xC0 + 0xA8
//   lang 6..8 (ZH-TW, ZH-CN, KO):   FString at langArray + lang * 0xC0 + 0x38
static bool SafeReadPartOfSpeechString(void** posTableGlobal, int32_t idx, int32_t maxCount, int32_t lang, std::wstring& outStr) {
    outStr.clear();
    if (!posTableGlobal || idx < 0 || idx >= maxCount || lang < 1 || lang > 8) return false;
    __try {
        uint8_t* tbl = reinterpret_cast<uint8_t*>(*posTableGlobal);
        if (!tbl) return false;
        uint8_t* entry = tbl + 0x08 + static_cast<size_t>(idx) * 0x28;
        uint8_t* langArr = *reinterpret_cast<uint8_t**>(entry + 0x08);
        int32_t  langNum = *reinterpret_cast<int32_t*>(entry + 0x10);
        if (!langArr || langNum <= lang || langNum > 32) return false;
        const size_t strOff = (lang <= 5) ? 0xA8 : 0x38;
        const FString* fs = reinterpret_cast<const FString*>(langArr + static_cast<size_t>(lang) * 0xC0 + strOff);
        if (!fs->Data || fs->Num <= 1 || fs->Num > 256) return false;
        outStr.assign(fs->Data, static_cast<size_t>(fs->Num - 1));
        StripTextMarkup(outStr);
        return !outStr.empty();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outStr.clear();
        return false;
    }
}

static bool SafeReadLocalizedString(void** jpTableGlobal, void** posTableGlobal, int32_t idx, int32_t maxCount, int32_t lang, std::wstring& outStr) {
    if (lang >= 1 && lang <= 8 && SafeReadPartOfSpeechString(posTableGlobal, idx, maxCount, lang, outStr)) {
        return true;
    }
    return SafeReadFTextTableString(jpTableGlobal, idx, maxCount, outStr);
}

static bool SafeReadMonsterKindRaw(
    int32_t kindId,
    int32_t* outRank, int32_t* outLineage,
    int32_t* outNormItem, uint8_t* outHasNormItem,
    int32_t* outNormAcc,  uint8_t* outHasNormAcc,
    int32_t* outRareItem, uint8_t* outHasRareItem,
    int32_t* outRareAcc,  uint8_t* outHasRareAcc)
{
    if (!g_DtMonsterKind || kindId <= 0 || kindId >= 0x26B) return false;
    __try {
        uint8_t* tbl = reinterpret_cast<uint8_t*>(*g_DtMonsterKind);
        if (!tbl) return false;
        uint8_t* entry = tbl + 0x08 + static_cast<size_t>(kindId) * 0x210;
        *outRank        = *reinterpret_cast<int32_t*>(entry + 0x40);
        *outLineage     = *reinterpret_cast<int32_t*>(entry + 0x44);
        // Normal FDropEntry (+0x1B8): +0x04 itemId, +0x08 hasItem, +0x0C accId, +0x10 hasAcc
        *outNormItem    = *reinterpret_cast<int32_t*>(entry + 0x1BC);
        *outHasNormItem = *reinterpret_cast<uint8_t*>(entry + 0x1C0);
        *outNormAcc     = *reinterpret_cast<int32_t*>(entry + 0x1C4);
        *outHasNormAcc  = *reinterpret_cast<uint8_t*>(entry + 0x1C8);
        // Rare FDropEntry (+0x1CC): +0x04 itemId, +0x08 hasItem, +0x0C accId, +0x10 hasAcc
        *outRareItem    = *reinterpret_cast<int32_t*>(entry + 0x1D0);
        *outHasRareItem = *reinterpret_cast<uint8_t*>(entry + 0x1D4);
        *outRareAcc     = *reinterpret_cast<int32_t*>(entry + 0x1D8);
        *outHasRareAcc  = *reinterpret_cast<uint8_t*>(entry + 0x1DC);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static const CachedSpeciesMeta* GetOrCacheSpeciesMeta(int32_t kindId, int32_t lang) {
    auto it = g_SpeciesCache.find(kindId);
    if (it != g_SpeciesCache.end()) return &it->second;

    int32_t rank = 0, lineage = 0;
    int32_t nItem = 0, nAcc = 0, rItem = 0, rAcc = 0;
    uint8_t hnItem = 0, hnAcc = 0, hrItem = 0, hrAcc = 0;
    if (!SafeReadMonsterKindRaw(kindId, &rank, &lineage, &nItem, &hnItem, &nAcc, &hnAcc, &rItem, &hrItem, &rAcc, &hrAcc)) {
        return nullptr;
    }

    CachedSpeciesMeta meta{};
    meta.rank    = rank;
    meta.lineage = lineage;
    SafeReadLocalizedString(g_DtMonsterKindName,    g_PosMonsterKindName,    kindId,  0x26B, lang, meta.name);
    SafeReadLocalizedString(g_DtMonsterLineageName, g_PosMonsterLineageName, lineage, 8,     lang, meta.lineageName);

    if (hnItem)      SafeReadLocalizedString(g_DtItemName,      g_PosItemName,      nItem, 0x1D2, lang, meta.normalDrop);
    else if (hnAcc)  SafeReadLocalizedString(g_DtAccessoryName, g_PosAccessoryName, nAcc,  0x42,  lang, meta.normalDrop);

    if (hrItem)      SafeReadLocalizedString(g_DtItemName,      g_PosItemName,      rItem, 0x1D2, lang, meta.rareDrop);
    else if (hrAcc)  SafeReadLocalizedString(g_DtAccessoryName, g_PosAccessoryName, rAcc,  0x42,  lang, meta.rareDrop);

    auto res = g_SpeciesCache.emplace(kindId, std::move(meta));
    return &res.first->second;
}

static bool SafeIsGameCharacterClass(void* cls, uint32_t clsNameIdx, uint32_t fnGameChar) {
    auto it = g_GameCharClassCache.find(cls);
    if (it != g_GameCharClassCache.end() && it->second.nameIdx == clsNameIdx) {
        return it->second.value;
    }
    bool match = false;
    bool faulted = false;
    __try {
        void* cur = cls;
        for (int d = 0; cur && d < 24; ++d) {
            uint32_t cmpIdx = *reinterpret_cast<uint32_t*>((uint8_t*)cur + 0x18);
            if (cmpIdx == fnGameChar) { match = true; break; }
            void* super = *reinterpret_cast<void**>((uint8_t*)cur + 0x40);
            if (!super || super == cur || (reinterpret_cast<uintptr_t>(super) & 7u) != 0) break;
            cur = super;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        match = false;
        faulted = true;
    }
    if (!faulted) {
        if (g_GameCharClassCache.size() > 2048) g_GameCharClassCache.clear();
        g_GameCharClassCache[cls] = { clsNameIdx, match };
    }
    return match;
}

static int       g_MonsterDiagLogCount = 0;

static bool SafeReadCompWorldPos(void* comp, double* outX, double* outY, double* outZ) {
    if (!comp) return false;
    __try {
        const double x = *reinterpret_cast<double*>((uint8_t*)comp + 0x200);
        const double y = *reinterpret_cast<double*>((uint8_t*)comp + 0x208);
        const double z = *reinterpret_cast<double*>((uint8_t*)comp + 0x210);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
        if (fabs(x) < 1.0 && fabs(y) < 1.0 && fabs(z) < 1.0) return false;
        *outX = x; *outY = y; *outZ = z;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadCapsuleHalfHeight(void* comp, float* outHalfH) {
    if (!comp) return false;
    __try {
        const float h = *reinterpret_cast<float*>((uint8_t*)comp + 0x540);
        if (!std::isfinite(h) || h < 15.0f || h > 500.0f) return false;
        *outHalfH = h;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadCompScaleZ(void* comp, double* outScaleZ) {
    if (!comp) return false;
    __try {
        // USceneComponent::ComponentToWorld (+0x1E0): Rotation (+0x1E0), Translation (+0x200), Scale3D (+0x218 -> Z @ +0x228)
        const double sz = *reinterpret_cast<double*>((uint8_t*)comp + 0x228);
        if (!std::isfinite(sz) || sz < 0.25 || sz > 5.0) return false;
        *outScaleZ = sz;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadActorCoreFields(
    void* actor,
    uint8_t* outCharType, int32_t* outFmsId, uint8_t* outHasPlacement, int32_t* outRtSize,
    void** outRootComp, void** outOverHead, void** outMeshComp, void** outCapsComp)
{
    if (!actor) return false;
    __try {
        *outCharType     = *reinterpret_cast<uint8_t*>((uint8_t*)actor + 0x730);
        *outFmsId        = *reinterpret_cast<int32_t*>((uint8_t*)actor + 0x814);
        *outHasPlacement = *reinterpret_cast<uint8_t*>((uint8_t*)actor + 0x820);
        *outRtSize       = *reinterpret_cast<int32_t*>((uint8_t*)actor + 0x98C);
        *outRootComp     = *reinterpret_cast<void**>((uint8_t*)actor + 0x1B8);
        *outOverHead     = *reinterpret_cast<void**>((uint8_t*)actor + 0x890);
        *outMeshComp     = *reinterpret_cast<void**>((uint8_t*)actor + 0x328);
        *outCapsComp     = *reinterpret_cast<void**>((uint8_t*)actor + 0x338);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeCheckFieldEnemyActor(
    void* actor, bool hasFecOverride,
    int32_t* outFmsId, int32_t* outRuntimeSize,
    double* outX, double* outY, double* outZ,
    bool* outUsedFallback = nullptr, const char** outFailReason = nullptr)
{
    if (outUsedFallback) *outUsedFallback = false;
    if (outFailReason)   *outFailReason   = nullptr;

    uint8_t charType = 0, hasPlacement = 0;
    int32_t fmsId = -1, rtSize = 0;
    void* rootComp = nullptr;
    void* overHead = nullptr;
    void* meshComp = nullptr;
    void* capsComp = nullptr;
    if (!SafeReadActorCoreFields(actor, &charType, &fmsId, &hasPlacement, &rtSize, &rootComp, &overHead, &meshComp, &capsComp)) {
        if (outFailReason) *outFailReason = "actor_read_fault";
        return false;
    }

    // AGameCharacter::_character_type (+0x730) == ECharacterType::FieldEnemy (2),
    // or active FieldMonsterPlacement (+0x820 == 1) with valid fmsId > 0 (excluding FarmMonster=3 & Npc=4),
    // or rescued via live UFieldEnemyComponent owning this actor.
    const bool isFieldEnemy = (charType == 2) ||
        (hasPlacement == 1 && fmsId > 0 && charType != 3 && charType != 4) ||
        hasFecOverride;
    if (!isFieldEnemy) {
        if (outFailReason) *outFailReason = "not_field_enemy";
        return false;
    }
    if (!hasFecOverride && (fmsId < 0 || fmsId >= 0x334)) {
        if (outFailReason) *outFailReason = "fms_out_of_range";
        return false;
    }

    // Read RootComponent (+0x1B8) first as ground-truth anchor, then validate _over_head_capsule (+0x890)
    // against the monster's actual CapsuleComponent half-height so sky-high/stale Safari Park capsules
    // (dz = 5m..12m above the monster!) are rejected and cleanly fall back to RootComponent!
    double rx = 0.0, ry = 0.0, rz = 0.0;
    const bool rootValid = SafeReadCompWorldPos(rootComp, &rx, &ry, &rz);

    double capsHalfH = 0.0;
    bool hasCapsH = false;
    void* capsTarget = capsComp ? capsComp : rootComp;
    if (capsTarget) {
        float rawHalfH = 0.0f;
        if (SafeReadCapsuleHalfHeight(capsTarget, &rawHalfH)) {
            double scaleZ = 1.0;
            SafeReadCompScaleZ(capsTarget, &scaleZ);
            const double scaledH = static_cast<double>(rawHalfH) * scaleZ;
            if (scaledH >= 15.0 && scaledH <= 600.0) {
                capsHalfH = scaledH;
                hasCapsH = true;
            }
        }
    }

    const double fallbackHeight = hasCapsH ? (capsHalfH + 55.0) : 140.0;
    const double maxOverHeadDz  = hasCapsH ? (capsHalfH + 140.0) : 260.0;

    bool overHeadValid = false;
    double ox = 0.0, oy = 0.0, oz = 0.0;
    if (SafeReadCompWorldPos(overHead, &ox, &oy, &oz)) {
        if (!rootValid) {
            overHeadValid = true;
        } else {
            const double hdx = ox - rx;
            const double hdy = oy - ry;
            const double hDistSq = hdx * hdx + hdy * hdy;
            const double dz = oz - rz;
            if (hDistSq < 180.0 * 180.0 && dz >= -20.0 && dz <= maxOverHeadDz) {
                overHeadValid = true;
            }
        }
    }

    double wx = 0.0, wy = 0.0, wz = 0.0;
    if (overHeadValid) {
        wx = ox;
        wy = oy;
        wz = oz + 35.0;
    } else if (rootValid) {
        wx = rx;
        wy = ry;
        wz = rz + fallbackHeight;
        if (outUsedFallback && overHead != nullptr) *outUsedFallback = true;
    } else {
        double mx = 0.0, my = 0.0, mz = 0.0;
        if (!SafeReadCompWorldPos(meshComp, &mx, &my, &mz)) {
            if (outFailReason) *outFailReason = "no_valid_pos";
            return false;
        }
        wx = mx;
        wy = my;
        wz = mz + 140.0;
        if (outUsedFallback) *outUsedFallback = true;
    }

    *outFmsId       = fmsId;
    *outRuntimeSize = rtSize;
    *outX = wx; *outY = wy; *outZ = wz;
    return true;
}

static bool SafeReadFmsEntryPtr(void* entryPtr, int32_t* outKindId, int32_t* outLevel, int32_t* outOvrSize, uint8_t* outHasOvrSize) {
    if (!entryPtr || reinterpret_cast<uintptr_t>(entryPtr) < 0x10000ULL) return false;
    __try {
        uint8_t* entry = reinterpret_cast<uint8_t*>(entryPtr);
        const int32_t kindId  = *reinterpret_cast<int32_t*>(entry + 0x20);
        const int32_t level   = *reinterpret_cast<int32_t*>(entry + 0x24);
        const int32_t ovrSize = *reinterpret_cast<int32_t*>(entry + 0x184);
        const uint8_t hasOvr  = *reinterpret_cast<uint8_t*>(entry + 0x188);
        if (kindId <= 0 || kindId >= 0x26B) return false;
        *outKindId     = kindId;
        *outLevel      = (level > 0 && level <= 999) ? level : 1;
        *outOvrSize    = ovrSize;
        *outHasOvrSize = hasOvr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeReadFmsEntry(int32_t fmsId, int32_t* outKindId, int32_t* outLevel, int32_t* outOvrSize, uint8_t* outHasOvrSize) {
    if (!g_DtFieldMonsterStatus || fmsId < 0 || fmsId >= 0x334) return false;
    __try {
        uint8_t* tbl = reinterpret_cast<uint8_t*>(*g_DtFieldMonsterStatus);
        if (!tbl) return false;
        uint8_t* entry = tbl + 0x08 + static_cast<size_t>(fmsId) * 0x1A0;
        *outKindId     = *reinterpret_cast<int32_t*>(entry + 0x20);
        *outLevel      = *reinterpret_cast<int32_t*>(entry + 0x24);
        *outOvrSize    = *reinterpret_cast<int32_t*>(entry + 0x184);
        *outHasOvrSize = *reinterpret_cast<uint8_t*>(entry + 0x188);
        return (*outKindId > 0 && *outKindId < 0x26B);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeQueryMonsterLibrary(int32_t kindId, bool* outSeen, bool* outRecruited, int32_t* outOwnedCount) {
    *outSeen = false;
    *outRecruited = false;
    *outOwnedCount = 0;
    if (!g_GetMonsterLibrary || !g_IsMonsterSeen || !g_IsMonsterRecruited) return false;
    __try {
        void* lib = g_GetMonsterLibrary();
        if (!lib || reinterpret_cast<uintptr_t>(lib) < 0x10000ULL) return false;
        *outRecruited = (g_IsMonsterRecruited(lib, kindId) != 0);
        *outSeen      = *outRecruited || (g_IsMonsterSeen(lib, kindId) != 0);
        if (g_GetOwnedMonsterCount && g_LibToAllMonstersOffset > 0) {
            void* allMonsters = reinterpret_cast<uint8_t*>(lib) - g_LibToAllMonstersOffset;
            const int32_t cnt = g_GetOwnedMonsterCount(allMonsters, kindId);
            if (cnt >= 0 && cnt <= 1000) *outOwnedCount = cnt;
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeVerifyActorAlive(const CachedFieldMonsterActor& a) {
    if (!a.actor || a.internalIndex < 0 || !g_UObjectChunksPtr || !g_UObjectNumPtr) return false;
    __try {
        int32_t numElements = *g_UObjectNumPtr;
        FUObjectItem** chunks = reinterpret_cast<FUObjectItem**>(*g_UObjectChunksPtr);
        if (!chunks || a.internalIndex >= numElements) return false;
        FUObjectItem* chunk = chunks[a.internalIndex >> 16];
        if (!chunk) return false;
        const FUObjectItem& item = chunk[a.internalIndex & 0xFFFF];
        if (item.Object != a.actor || (item.Flags & 0x10200000)) return false;
        if (a.serialNumber != 0 && item.SerialNumber != a.serialNumber) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// UE5 EObjectFlags to skip: RF_ClassDefaultObject (0x10) | RF_ArchetypeObject (0x20) |
// RF_BeginDestroyed (0x8000) | RF_FinishDestroyed (0x10000).
// IMPORTANT: NEVER include 0x40 (RF_Transient), which is set on dynamically spawned actors!
static constexpr uint32_t kSkipObjectFlags = 0x00018030u;

struct SkippedCharCandidate {
    void*    actor = nullptr;
    void*    clsPtr = nullptr;
    uint32_t objFlags = 0;
    uint8_t  charType = 0;
    uint8_t  hasPlacement = 0;
    int32_t  fmsId = -1;
    double   rx = 0.0, ry = 0.0, rz = 0.0;
};

struct FecRescueCandidate {
    void* ownerActor = nullptr;
    void* fmsEntryPtr = nullptr;
};

static bool SafeLookupUObjectSlot(FUObjectItem** chunks, int32_t numElements, void* obj, int32_t* outIndex, int32_t* outSerial) {
    if (!chunks || !obj) return false;
    __try {
        const uint32_t flags = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(obj) + 0x08);
        if (flags & kSkipObjectFlags) return false;
        const int32_t idx = *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(obj) + 0x0C);
        if (idx < 0 || idx >= numElements) return false;
        FUObjectItem* chunk = chunks[idx >> 16];
        if (!chunk) return false;
        const FUObjectItem& item = chunk[idx & 0xFFFF];
        if (item.Object != obj || (item.Flags & 0x10200000)) return false;
        *outIndex = idx;
        *outSerial = item.SerialNumber;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool ScanMonsterSliceSafe(
    FUObjectItem* chunk, int32_t baseIdx, int32_t& curI, int32_t endI,
    uint32_t fnGameChar, uint32_t fnFieldEnemyComp, void*& lastRejectedCls,
    std::vector<CachedFieldMonsterActor>& outList,
    std::vector<FecRescueCandidate>& outFecRescues,
    std::vector<SkippedCharCandidate>* outSkipped)
{
    __try {
        for (; curI < endI; ++curI) {
            const FUObjectItem& item = chunk[curI];
            void* obj = item.Object;
            if (!obj || (item.Flags & 0x10200000)) continue;
            void* clsPtr = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(obj) + 0x10);
            if (!clsPtr || clsPtr == lastRejectedCls) continue;

            // Validate cached UClass* against its live FName comparison index so GC-recycled
            // Blueprint UClass* addresses can never suffer stale false-negative cache hits!
            const uint32_t clsNameIdx = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(clsPtr) + 0x18);

            // Secondary discovery: live UFieldEnemyComponent (Owner @ +0xC0, fmsEntryPtr @ +0x3B0 / +0x3B8)
            if (fnFieldEnemyComp != 0 && clsNameIdx == fnFieldEnemyComp) {
                const uint32_t objFlags = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(obj) + 0x08);
                if ((objFlags & kSkipObjectFlags) == 0) {
                    void* owner = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(obj) + 0xC0);
                    const uint8_t hasFms = *reinterpret_cast<uint8_t*>(reinterpret_cast<uint8_t*>(obj) + 0x3B8);
                    void* fmsPtr = hasFms ? *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(obj) + 0x3B0) : nullptr;
                    if (owner && fmsPtr) {
                        outFecRescues.push_back({ owner, fmsPtr });
                    }
                }
                continue;
            }

            auto it = g_GameCharClassCache.find(clsPtr);
            bool isChar = false;
            if (it != g_GameCharClassCache.end() && it->second.nameIdx == clsNameIdx) {
                isChar = it->second.value;
            } else {
                isChar = SafeIsGameCharacterClass(clsPtr, clsNameIdx, fnGameChar);
            }
            if (!isChar) {
                lastRejectedCls = clsPtr;
                continue;
            }

            // Skip CDO / Archetype / BeginDestroyed / FinishDestroyed (never skip RF_Transient 0x40!)
            const uint32_t objFlags = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(obj) + 0x08);
            if (objFlags & kSkipObjectFlags) continue;

            // Fast inline check: FieldEnemy (2), or active FieldMonsterPlacement (+0x820 == 1) excluding Farm/Npc
            const uint8_t charType     = *reinterpret_cast<uint8_t*>(reinterpret_cast<uint8_t*>(obj) + 0x730);
            const int32_t fmsId        = *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(obj) + 0x814);
            const uint8_t hasPlacement = *reinterpret_cast<uint8_t*>(reinterpret_cast<uint8_t*>(obj) + 0x820);
            const bool isFieldEnemy    = (charType == 2) || (hasPlacement == 1 && fmsId > 0 && charType != 3 && charType != 4);
            if (!isFieldEnemy || fmsId < 0 || fmsId >= 0x334) {
                // Capture non-party-follower skipped AGameCharacters for lightweight nearby diagnostic
                // (explicitly skip player's 4 active Followers: charType==1 && hasPlacement==0 && fmsId==0)
                const bool isPartyFollower = (charType == 1 && hasPlacement == 0 && fmsId == 0);
                if (outSkipped && outSkipped->size() < 32 && !isPartyFollower) {
                    void* rc = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(obj) + 0x1B8);
                    double rx = 0.0, ry = 0.0, rz = 0.0;
                    if (rc) {
                        rx = *reinterpret_cast<double*>(reinterpret_cast<uint8_t*>(rc) + 0x200);
                        ry = *reinterpret_cast<double*>(reinterpret_cast<uint8_t*>(rc) + 0x208);
                        rz = *reinterpret_cast<double*>(reinterpret_cast<uint8_t*>(rc) + 0x210);
                    }
                    outSkipped->push_back({ obj, clsPtr, objFlags, charType, hasPlacement, fmsId, rx, ry, rz });
                }
                continue;
            }

            if ((objFlags & 0x00000040u) != 0 && g_MonsterDiagLogCount < 6) {
                ++g_MonsterDiagLogCount;
                LogMsg("Overlay Diag: rescued RF_Transient field monster (fmsId=%d charType=%u flags=0x%X)", fmsId, (unsigned)charType, objFlags);
            }

            outList.push_back({ obj, baseIdx + curI, item.SerialNumber, nullptr });
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void ScanMonsterChunkSafe(
    FUObjectItem* chunk, int32_t baseIdx, int32_t count,
    uint32_t fnGameChar, uint32_t fnFieldEnemyComp,
    std::vector<CachedFieldMonsterActor>& outList,
    std::vector<FecRescueCandidate>& outFecRescues,
    std::vector<SkippedCharCandidate>* outSkipped)
{
    void* lastRejectedCls = nullptr;
    // Sub-batch by 256 objects per SEH frame, advancing past any single faulting slot so no actor is ever skipped!
    for (int32_t startI = 0; startI < count; startI += 256) {
        const int32_t endI = (std::min)(startI + 256, count);
        int32_t curI = startI;
        int faultsInSlice = 0;
        while (curI < endI && faultsInSlice < 8) {
            if (ScanMonsterSliceSafe(chunk, baseIdx, curI, endI, fnGameChar, fnFieldEnemyComp, lastRejectedCls, outList, outFecRescues, outSkipped)) {
                break;
            }
            ++curI;
            ++faultsInSlice;
        }
    }
}

static void RefreshCachedFieldMonstersSafe(const OverlayCamera& cam) {
    if (!g_UObjectChunksPtr || !g_UObjectNumPtr || !g_NameCtor) return;
    static uint32_t fnGameChar = 0;
    static uint32_t fnFieldEnemyComp = 0;
    if (fnGameChar == 0) {
        uint64_t fn = 0;
        g_NameCtor(&fn, L"GameCharacter", 0);
        fnGameChar = static_cast<uint32_t>(fn & 0xFFFFFFFFULL);
    }
    if (fnFieldEnemyComp == 0) {
        uint64_t fn = 0;
        g_NameCtor(&fn, L"FieldEnemyComponent", 0);
        fnFieldEnemyComp = static_cast<uint32_t>(fn & 0xFFFFFFFFULL);
    }
    if (fnGameChar == 0) return;

    int32_t numElements = *g_UObjectNumPtr;
    FUObjectItem** chunks = reinterpret_cast<FUObjectItem**>(*g_UObjectChunksPtr);
    if (!chunks || numElements <= 0 || numElements > 4000000) return;

    g_CachedFieldMonsters.clear();
    std::vector<FecRescueCandidate> fecRescues;
    std::vector<SkippedCharCandidate> skipped;
    std::vector<SkippedCharCandidate>* skippedPtr = (g_SkipDiagLogCount < 16) ? &skipped : nullptr;

    const int32_t numChunks = (numElements + 65535) >> 16;
    for (int32_t c = 0; c < numChunks; ++c) {
        FUObjectItem* chunk = chunks[c];
        if (!chunk) continue;
        const int32_t baseIdx = c << 16;
        const int32_t count = (std::min)(65536, numElements - baseIdx);
        ScanMonsterChunkSafe(chunk, baseIdx, count, fnGameChar, fnFieldEnemyComp, g_CachedFieldMonsters, fecRescues, skippedPtr);
    }

    // Merge any live UFieldEnemyComponent owners that weren't already matched by the AGameCharacter check
    // (or attach fmsEntryOverride in case actor->fmsId is 0 while UFieldEnemyComponent has a live entry!)
    if (!fecRescues.empty()) {
        std::unordered_map<void*, size_t> existingIdx;
        existingIdx.reserve(g_CachedFieldMonsters.size());
        for (size_t i = 0; i < g_CachedFieldMonsters.size(); ++i) {
            existingIdx[g_CachedFieldMonsters[i].actor] = i;
        }
        for (const auto& r : fecRescues) {
            auto eit = existingIdx.find(r.ownerActor);
            if (eit != existingIdx.end()) {
                if (!g_CachedFieldMonsters[eit->second].fmsEntryOverride) {
                    g_CachedFieldMonsters[eit->second].fmsEntryOverride = r.fmsEntryPtr;
                }
                continue;
            }
            int32_t ownerIdx = -1, ownerSerial = 0;
            if (!SafeLookupUObjectSlot(chunks, numElements, r.ownerActor, &ownerIdx, &ownerSerial)) continue;
            existingIdx[r.ownerActor] = g_CachedFieldMonsters.size();
            g_CachedFieldMonsters.push_back({ r.ownerActor, ownerIdx, ownerSerial, r.fmsEntryPtr });
            if (g_FecRescueLogCount < 8) {
                ++g_FecRescueLogCount;
                uint64_t objFn = 0;
                SafeReadUObjectFName(r.ownerActor, &objFn);
                int32_t kId = 0, lv = 0, oSz = 0;
                uint8_t hOvr = 0;
                SafeReadFmsEntryPtr(r.fmsEntryPtr, &kId, &lv, &oSz, &hOvr);
                LogMsg("Overlay Diag: rescued monster via UFieldEnemyComponent (obj='%s' kind=%d lv=%d)",
                    WStringToUtf8(FNameToWString(objFn)).c_str(), kId, lv);
            }
        }
    }

    // Log any nearby non-player skipped AGameCharacter once (helps pinpoint Safari/Farm/Event monsters!)
    if (!skipped.empty() && cam.valid && g_SkipDiagLogCount < 16) {
        std::unordered_set<void*> rescuedSet;
        for (const auto& m : g_CachedFieldMonsters) rescuedSet.insert(m.actor);

        for (const auto& sc : skipped) {
            if (g_SkipDiagLogCount >= 16) break;
            if (rescuedSet.count(sc.actor)) continue;
            if (g_LoggedSkippedActors.count(sc.actor)) continue;
            if (!std::isfinite(sc.rx) || !std::isfinite(sc.ry) || !std::isfinite(sc.rz)) continue;
            if (fabs(sc.rx) < 1.0 && fabs(sc.ry) < 1.0 && fabs(sc.rz) < 1.0) continue;
            const double dx = sc.rx - cam.x, dy = sc.ry - cam.y, dz = sc.rz - cam.z;
            const double distCm = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (distCm > 2800.0) continue; // within 28m of camera
            uint64_t clsFn = 0, objFn = 0;
            SafeReadUObjectFName(sc.clsPtr, &clsFn);
            SafeReadUObjectFName(sc.actor, &objFn);
            std::wstring clsName = FNameToWString(clsFn);
            std::wstring objName = FNameToWString(objFn);
            if (ContainsInsensitive(clsName, L"Player") || ContainsInsensitive(objName, L"Player")) continue;
            // Skip human NPCs (charType==4) unless it's a monster Blueprint (BP_M...)
            if (sc.charType == 4 && !ContainsInsensitive(clsName, L"BP_M")) continue;
            g_LoggedSkippedActors.insert(sc.actor);
            ++g_SkipDiagLogCount;
            LogMsg("Overlay SkipDiag: cls='%s' obj='%s' dist=%.1fm charType=%u hasPlace=%u fmsId=%d flags=0x%X",
                WStringToUtf8(clsName).c_str(), WStringToUtf8(objName).c_str(),
                distCm / 100.0, (unsigned)sc.charType, (unsigned)sc.hasPlacement, sc.fmsId, sc.objFlags);
        }
    }
}

// Field HUD / Menu State Detector:
// Ensures Monster Overlay only activates & accepts LB/Alt toggle while exploring a field map
// (auto-hides and ignores LB presses in Y Menu, Map, Battle, Title Screen, Cutscenes, Minigames, etc.)
struct CachedWidgetRef {
    void*   ptr = nullptr;
    int32_t internalIndex = -1;
    int32_t serialNumber = 0;
};
static CachedWidgetRef              g_CachedFieldHudWidget{};
static std::vector<CachedWidgetRef> g_CachedBlockingWidgets;
static ULONGLONG g_LastFieldStateCheckTick = 0;
static ULONGLONG g_LastFieldStateScanTick  = 0;
static int       g_LastFieldAllowedLogged  = -1;
static int       g_FieldStateLogCount      = 0;

static bool SafeVerifyWidgetAlive(const CachedWidgetRef& w) {
    if (!w.ptr || w.internalIndex < 0 || !g_UObjectChunksPtr || !g_UObjectNumPtr) return false;
    __try {
        int32_t numElements = *g_UObjectNumPtr;
        FUObjectItem** chunks = reinterpret_cast<FUObjectItem**>(*g_UObjectChunksPtr);
        if (!chunks || w.internalIndex >= numElements) return false;
        FUObjectItem* chunk = chunks[w.internalIndex >> 16];
        if (!chunk) return false;
        const FUObjectItem& item = chunk[w.internalIndex & 0xFFFF];
        if (item.Object != w.ptr || (item.Flags & 0x10200000)) return false;
        if (w.serialNumber != 0 && item.SerialNumber != w.serialNumber) return false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void ScanFieldUiSliceSafe(
    FUObjectItem* chunk, int32_t baseIdx, int32_t startI, int32_t endI,
    uint32_t cmpFieldHud, const uint32_t* cmpBlock, int numBlocking,
    void*& lastMissCls, CachedWidgetRef& outHud, std::vector<CachedWidgetRef>& outBlocking)
{
    __try {
        for (int32_t i = startI; i < endI; ++i) {
            const FUObjectItem& item = chunk[i];
            void* obj = item.Object;
            if (!obj || (item.Flags & 0x10200000)) continue;
            void* cls = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(obj) + 0x10);
            if (!cls || cls == lastMissCls) continue;
            const uint32_t cmp = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(cls) + 0x18);

            if (cmpFieldHud != 0 && cmp == cmpFieldHud) {
                uint32_t objFlags = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(obj) + 0x08);
                if ((objFlags & kSkipObjectFlags) == 0) {
                    if (!outHud.ptr || (SafeIsWidgetInViewport(obj) && SafeIsWidgetVisible(obj))) {
                        outHud = { obj, baseIdx + i, item.SerialNumber };
                    }
                }
                continue;
            }

            bool matchedBlock = false;
            for (int b = 0; b < numBlocking; ++b) {
                if (cmpBlock[b] != 0 && cmp == cmpBlock[b]) {
                    matchedBlock = true;
                    uint32_t objFlags = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(obj) + 0x08);
                    if ((objFlags & kSkipObjectFlags) == 0) {
                        outBlocking.push_back({ obj, baseIdx + i, item.SerialNumber });
                    }
                    break;
                }
            }
            if (!matchedBlock) lastMissCls = cls;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static void ScanFieldUiChunkSafe(
    FUObjectItem* chunk, int32_t baseIdx, int32_t count,
    uint32_t cmpFieldHud, const uint32_t* cmpBlock, int numBlocking,
    CachedWidgetRef& outHud, std::vector<CachedWidgetRef>& outBlocking)
{
    void* lastMissCls = nullptr;
    for (int32_t startI = 0; startI < count; startI += 256) {
        const int32_t endI = (std::min)(startI + 256, count);
        ScanFieldUiSliceSafe(chunk, baseIdx, startI, endI, cmpFieldHud, cmpBlock, numBlocking, lastMissCls, outHud, outBlocking);
    }
}

static int32_t g_LastFieldUiScanObjNum = 0;

static void RefreshFieldUiWidgetsSafe() {
    if (!g_UObjectChunksPtr || !g_UObjectNumPtr || !g_NameCtor) return;

    // Cache FName indices once resolved (FNames never unload in UE5!)
    static uint32_t cmpFieldHud = 0;
    if (cmpFieldHud == 0) {
        uint64_t fnFieldHud = 0;
        g_NameCtor(&fnFieldHud, L"W_Field_C", 0);
        cmpFieldHud = static_cast<uint32_t>(fnFieldHud & 0xFFFFFFFFULL);
    }

    static const wchar_t* kBlockingClasses[] = {
        L"W_MenuMain_C",
        L"W_MenuMain_System_C",
        L"W_MenuMain_Fellow_C",
        L"W_MenuMain_AdventureRecord_C",
        L"W_MenuMain_CharacterSelect_C",
        L"W_Map_C",
        L"W_Title_C",
        L"W_Battle_Common_Front_C",
        L"W_BattleResultBack_C",
        L"W_FieldMeatMenu_C",
        L"W_ExpeditionMinigame_C",
        L"W_ExpeditionMinigame_Start_C",
        L"W_ExpeditionMinigame_Result_C"
    };
    constexpr int kNumBlocking = static_cast<int>(_countof(kBlockingClasses));
    static uint32_t cmpBlock[kNumBlocking] = { 0 };
    for (int i = 0; i < kNumBlocking; ++i) {
        if (cmpBlock[i] == 0) {
            uint64_t fn = 0;
            g_NameCtor(&fn, kBlockingClasses[i], 0);
            cmpBlock[i] = static_cast<uint32_t>(fn & 0xFFFFFFFFULL);
        }
    }

    int32_t numElements = *g_UObjectNumPtr;
    FUObjectItem** chunks = reinterpret_cast<FUObjectItem**>(*g_UObjectChunksPtr);
    if (!chunks || numElements <= 0 || numElements > 4000000) return;
    g_LastFieldUiScanObjNum = numElements;

    g_CachedFieldHudWidget = {};
    g_CachedBlockingWidgets.clear();

    const int32_t numChunks = (numElements + 65535) >> 16;
    for (int32_t c = 0; c < numChunks; ++c) {
        FUObjectItem* chunk = chunks[c];
        if (!chunk) continue;
        const int32_t baseIdx = c << 16;
        const int32_t count = (std::min)(65536, numElements - baseIdx);
        ScanFieldUiChunkSafe(chunk, baseIdx, count, cmpFieldHud, cmpBlock, kNumBlocking, g_CachedFieldHudWidget, g_CachedBlockingWidgets);
    }
}

static void UpdateOverlayFieldAllowedOnGameThread() {
    if (!g_OverlayEnabledFast.load(std::memory_order_relaxed)) {
        SetOverlayFieldAllowed(false);
        return;
    }

    const ULONGLONG now = GetTickCount64();
    if ((now - g_LastFieldStateCheckTick) < 50) return;
    g_LastFieldStateCheckTick = now;

    // Fast-path: while W_Field_C is cached & alive, we only need a 50ns visibility check (no GUObjectArray scan!).
    // When overlay is idle and W_Field_C is alive, only rescan every 5s (or earlier if UObject count grew significantly).
    bool hudAlive = SafeVerifyWidgetAlive(g_CachedFieldHudWidget);
    const bool ovlActive = IsMonsterOverlayActive();
    const int32_t curObjNum = g_UObjectNumPtr ? *g_UObjectNumPtr : 0;
    const bool objCountJumped = (curObjNum > g_LastFieldUiScanObjNum + 64);
    const ULONGLONG rescanInterval = !hudAlive ? 1000ULL : (ovlActive ? 2000ULL : (objCountJumped ? 2500ULL : 5000ULL));
    if ((now - g_LastFieldStateScanTick) >= rescanInterval) {
        g_LastFieldStateScanTick = now;
        RefreshFieldUiWidgetsSafe();
        hudAlive = SafeVerifyWidgetAlive(g_CachedFieldHudWidget);
    }

    bool hudVisible = hudAlive &&
        SafeIsWidgetInViewport(g_CachedFieldHudWidget.ptr) &&
        SafeIsWidgetVisible(g_CachedFieldHudWidget.ptr);

    bool menuBlocking = false;
    if (hudVisible) {
        for (const auto& bw : g_CachedBlockingWidgets) {
            if (SafeVerifyWidgetAlive(bw) && SafeIsWidgetInViewport(bw.ptr) && SafeIsWidgetVisible(bw.ptr)) {
                menuBlocking = true;
                break;
            }
        }
    }

    const bool allowed = hudVisible && !menuBlocking && !g_InMonsterMarathon.load(std::memory_order_relaxed);
    SetOverlayFieldAllowed(allowed);

    const int stateInt = allowed ? 1 : 0;
    if (stateInt != g_LastFieldAllowedLogged && g_FieldStateLogCount < 8) {
        g_LastFieldAllowedLogged = stateInt;
        ++g_FieldStateLogCount;
        LogMsg("Overlay field state: %s (fieldHud=%d menuBlock=%d)",
            allowed ? "ACTIVE (on field)" : "PAUSED (menu/non-field)",
            hudVisible ? 1 : 0, menuBlocking ? 1 : 0);
    }
}

static void TickMonsterOverlayOnGameThread(const OverlayCamera& cam) {
    if (!IsMonsterOverlayActive()) return;
    ULONGLONG now = GetTickCount64();

    // Keep game language & official UI labels in sync (supports live language changes!)
    const int32_t lang = SafeReadGameLanguage();
    if (lang != g_CachedOverlayLang) {
        g_CachedOverlayLang = lang;
        g_SpeciesCache.clear();
        g_LoggedOverlaySample = false;

        OverlayOfficialLabels offLbl{};
        SafeReadFTextTableString(g_DtUiTextCommon,         12, 83, offLbl.levelLabel);
        SafeReadFTextTableString(g_DtUiTextCommon,         14, 83, offLbl.rankLabel);
        SafeReadFTextTableString(g_DtUiTextMonsterLibrary,  3, 10, offLbl.normalDropLabel);
        SafeReadFTextTableString(g_DtUiTextMonsterLibrary,  4, 10, offLbl.rareDropLabel);
        SetOverlayLanguage(lang, offLbl);

        LogMsg("Overlay Official Labels (lang=%d): Lv='%s' Rank='%s' Drop='%s' Rare='%s'",
            lang,
            WStringToUtf8(offLbl.levelLabel).c_str(),
            WStringToUtf8(offLbl.rankLabel).c_str(),
            WStringToUtf8(offLbl.normalDropLabel).c_str(),
            WStringToUtf8(offLbl.rareDropLabel).c_str());
    }

    // Rescan GUObjectArray for newly spawned field monsters every 750ms (chunk-level SEH: < 0.2ms!)
    if ((now - g_LastMonsterActorScanTick) >= 750) {
        g_LastMonsterActorScanTick = now;
        RefreshCachedFieldMonstersSafe(cam);
    }

    // Capture live monster world positions on EVERY camera frame (~1us for ~10 actors)
    // so camera + monsters are 100% frame-synchronized (zero 30Hz/60Hz jitter!).
    // Monsterpedia (seen/recruited) is cached and refreshed at 4 Hz per species.
    std::vector<OverlayMonsterInfo> out;
    out.reserve(g_CachedFieldMonsters.size());

    for (const auto& ca : g_CachedFieldMonsters) {
        if (!SafeVerifyActorAlive(ca)) continue;

        int32_t fmsId = 0, rtSize = 0;
        double wx = 0, wy = 0, wz = 0;
        bool usedFallback = false;
        const char* failReason = nullptr;
        if (!SafeCheckFieldEnemyActor(ca.actor, ca.fmsEntryOverride != nullptr, &fmsId, &rtSize, &wx, &wy, &wz, &usedFallback, &failReason)) {
            if (g_DropDiagLogCount < 12 && !g_LoggedDroppedActors.count(ca.actor)) {
                g_LoggedDroppedActors.insert(ca.actor);
                ++g_DropDiagLogCount;
                uint64_t objFn = 0;
                SafeReadUObjectFName(ca.actor, &objFn);
                LogMsg("Overlay DropDiag: check failed (%s) obj='%s' fmsId=%d fec=%d",
                    failReason ? failReason : "unknown", WStringToUtf8(FNameToWString(objFn)).c_str(),
                    fmsId, ca.fmsEntryOverride ? 1 : 0);
            }
            continue;
        }

        int32_t kindId = 0, level = 1, ovrSize = 0;
        uint8_t hasOvrSize = 0;
        bool fmsOk = SafeReadFmsEntry(fmsId, &kindId, &level, &ovrSize, &hasOvrSize);
        if (!fmsOk && ca.fmsEntryOverride) {
            fmsOk = SafeReadFmsEntryPtr(ca.fmsEntryOverride, &kindId, &level, &ovrSize, &hasOvrSize);
        }
        if (!fmsOk) {
            if (g_DropDiagLogCount < 12 && !g_LoggedDroppedActors.count(ca.actor)) {
                g_LoggedDroppedActors.insert(ca.actor);
                ++g_DropDiagLogCount;
                uint64_t objFn = 0;
                SafeReadUObjectFName(ca.actor, &objFn);
                LogMsg("Overlay DropDiag: FMS invalid obj='%s' fmsId=%d kind=%d fec=%d",
                    WStringToUtf8(FNameToWString(objFn)).c_str(), fmsId, kindId, ca.fmsEntryOverride ? 1 : 0);
            }
            continue;
        }

        if (usedFallback && g_MonsterDiagLogCount < 6) {
            ++g_MonsterDiagLogCount;
            LogMsg("Overlay Diag: used RootComponent fallback for invalid _over_head_capsule (fmsId=%d kind=%d)", fmsId, kindId);
        }

        const CachedSpeciesMeta* meta = GetOrCacheSpeciesMeta(kindId, lang);
        if (!meta) continue;

        int32_t finalSize = hasOvrSize ? ovrSize : rtSize;
        if (finalSize != 0 && finalSize != 1) finalSize = 0;

        auto& libEntry = g_LibraryCache[kindId];
        if (libEntry.lastTick == 0 || (now - libEntry.lastTick) >= 250) {
            bool s = false, r = false;
            int32_t owned = 0;
            if (SafeQueryMonsterLibrary(kindId, &s, &r, &owned)) {
                libEntry.seen = s;
                libEntry.recruited = r;
                libEntry.ownedCount = owned;
            }
            libEntry.lastTick = now;
        }

        OverlayMonsterInfo info;
        info.actorKey    = reinterpret_cast<uint64_t>(ca.actor) ^ (static_cast<uint64_t>(static_cast<uint32_t>(ca.serialNumber)) << 32);
        info.worldX      = wx;
        info.worldY      = wy;
        info.worldZ      = wz;
        info.kindId      = kindId;
        info.level       = level;
        info.size        = finalSize;
        info.lineage     = meta->lineage;
        info.rank        = meta->rank;
        info.seen        = libEntry.seen;
        info.recruited   = libEntry.recruited;
        info.ownedCount  = libEntry.ownedCount;
        info.name        = meta->name;
        info.lineageName = meta->lineageName;
        info.normalDrop  = meta->normalDrop;
        info.rareDrop    = meta->rareDrop;
        out.push_back(std::move(info));
    }

    if (!g_LoggedOverlaySample && !out.empty()) {
        g_LoggedOverlaySample = true;
        std::string famList;
        for (int l = 0; l < 8; ++l) {
            std::wstring fn;
            if (SafeReadLocalizedString(g_DtMonsterLineageName, g_PosMonsterLineageName, l, 8, lang, fn)) {
                if (!famList.empty()) famList += ", ";
                famList += std::to_string(l) + "=" + WStringToUtf8(fn);
            }
        }
        LogMsg("Overlay Language=%d | Lineages: %s", lang, famList.c_str());
        for (size_t i = 0; i < (std::min)(out.size(), (size_t)3); ++i) {
            const auto& m = out[i];
            LogMsg("Overlay Sample Monster[%zu]: kind=%d '%s' Lv.%d size=%d lineage=%d('%s') rank=%d seen=%d recruited=%d owned=%d drop='%s' rare='%s'",
                i, m.kindId, WStringToUtf8(m.name).c_str(), m.level, m.size, m.lineage,
                WStringToUtf8(m.lineageName).c_str(), m.rank, m.seen ? 1 : 0, m.recruited ? 1 : 0, m.ownedCount,
                WStringToUtf8(m.normalDrop).c_str(), WStringToUtf8(m.rareDrop).c_str());
        }
    }

    PublishOverlayFrame(cam, std::move(out));
}

static bool SafeReadCameraView(void* desiredView, OverlayCamera* outCam) {
    __try {
        outCam->x      = *reinterpret_cast<double*>((uint8_t*)desiredView + 0x00);
        outCam->y      = *reinterpret_cast<double*>((uint8_t*)desiredView + 0x08);
        outCam->z      = *reinterpret_cast<double*>((uint8_t*)desiredView + 0x10);
        outCam->pitch  = *reinterpret_cast<double*>((uint8_t*)desiredView + 0x18);
        outCam->yaw    = *reinterpret_cast<double*>((uint8_t*)desiredView + 0x20);
        outCam->roll   = *reinterpret_cast<double*>((uint8_t*)desiredView + 0x28);
        outCam->fovDeg = *reinterpret_cast<float*>((uint8_t*)desiredView + 0x30);
        outCam->valid  = std::isfinite(outCam->x) && std::isfinite(outCam->fovDeg) &&
                         outCam->fovDeg >= 25.0f && outCam->fovDeg <= 145.0f;
        return outCam->valid;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool IsSkippedCaptureCamera(void* camComp) {
    uint64_t fn = 0;
    if (!SafeReadUObjectFName(camComp, &fn)) return false;
    const uint32_t nameIdx = static_cast<uint32_t>(fn & 0xFFFFFFFFULL);
    auto it = g_CamSkipCache.find(camComp);
    if (it != g_CamSkipCache.end() && it->second.nameIdx == nameIdx) return it->second.value;
    bool skip = false;
    std::wstring nm = FNameToWString(fn);
    if (ContainsInsensitive(nm, L"capture") || ContainsInsensitive(nm, L"radar") || ContainsInsensitive(nm, L"photo")) {
        skip = true;
    }
    if (g_CamSkipCache.size() > 256) g_CamSkipCache.clear();
    g_CamSkipCache[camComp] = { nameIdx, skip };
    return skip;
}

// =============================================================================
// Live Field of View Hook & Overlay Camera Capture (UCameraComponent::GetCameraView)
// Zero polling, zero drift, preserves zoom levels and UltrawideFix when FovOffset == 0
// =============================================================================
static std::atomic<bool> g_LoggedFovHook{ false };

static void __fastcall HookGetCameraView(void* camComp, float deltaTime, void* desiredView) {
    g_OrigGetCameraView(camComp, deltaTime, desiredView);
    const float fovOff = g_FovOffsetFast.load(std::memory_order_relaxed);
    if (fabsf(fovOff) > 0.01f && desiredView) {
        float curFov = 0.0f;
        if (SafeReadFloatAt(desiredView, 0x30, &curFov) &&
            std::isfinite(curFov) && curFov > 5.0f && curFov < 170.0f) {
            float newFov = curFov + fovOff;
            if (newFov < 25.0f)  newFov = 25.0f;
            if (newFov > 135.0f) newFov = 135.0f;
            SafeWriteFloatAt(desiredView, 0x30, newFov);
            if (!g_LoggedFovHook.exchange(true, std::memory_order_relaxed)) {
                LogMsg("Camera FOV hook active: vanilla=%.1f -> %.1f (%+.0f deg)", curFov, newFov, fovOff);
            }
        }
    }

    // Track whether the player is actively on a field map (blocks LB toggle & hides overlay in menus/battle/title)
    UpdateOverlayFieldAllowedOnGameThread();

    // Feed frame-synced camera & monsters to the overlay ONLY while overlay is actively shown (zero idle cost!)
    if (IsMonsterOverlayActive() && desiredView && camComp && !IsSkippedCaptureCamera(camComp)) {
        OverlayCamera cam{};
        if (SafeReadCameraView(desiredView, &cam)) {
            TickMonsterOverlayOnGameThread(cam);
        }
    }
}

// =============================================================================
// Low-Cost Curve Edge Fix: Asymmetric Perspective ViewFrustum Expansion
// Hooks GetViewFrustumBounds core (exe+0x3C104A0), which feeds BOTH:
//   - FSceneView::ViewFrustum (StaticMesh, Landscape, Skeletal, Niagara, etc.)
//   - FHierarchicalStaticMeshSceneProxy (HISM / FoliageISM bamboo clusters!)
// Keeps all native UE5 cullers ON (behind-camera frustum, hardware occlusion,
// foliage distance/cluster culling) while expanding the TOP plane (+2.80) and
// slightly widening Left/Right (+-1.35) & Bottom (-1.30) for perspective views.
// Orthographic shadow cascades (wLenSq == 0) are left 100% untouched.
// =============================================================================
static std::atomic<bool> g_LoggedFrustumHook{ false };

static void __fastcall HookGetViewFrustumBounds(
    void* outFrustum,
    const double* viewProjMatrix,
    uint8_t bUseNearPlane,
    uint8_t bUseFarPlane,
    const void* overrideNearPlane)
{
    if (g_EdgeFixFast.load(std::memory_order_relaxed) && viewProjMatrix) {
        // Distinguish Perspective camera views (including HISM LocalToWorld * ViewProj)
        // from Orthographic directional shadow cascades (where col 3 is [0, 0, 0, 1]).
        const double w0 = viewProjMatrix[3];
        const double w1 = viewProjMatrix[7];
        const double w2 = viewProjMatrix[11];
        const double wLenSq = w0 * w0 + w1 * w1 + w2 * w2;
        if (std::isfinite(wLenSq) && wLenSq >= 1e-4) {
            // World curvature only bends distant geometry DOWNWARD (-Z), so objects can only
            // enter the viewport through the TOP plane. Keep Side/Bot tight (1.05) to eliminate
            // ~90% of off-screen left/right/bottom foliage waste (especially on Ultrawide!).
            constexpr double kSideLim = 1.05;
            constexpr double kTopLim  = 3.00;
            constexpr double kBotLim  = -1.05;
            constexpr double kMidY    = 0.5 * (kTopLim + kBotLim);
            constexpr double kHalfY   = 0.5 * (kTopLim - kBotLim);

            alignas(16) double m2[16];
            for (int r = 0; r < 4; ++r) {
                const int i = r * 4;
                const double w = viewProjMatrix[i + 3];
                m2[i + 0] = viewProjMatrix[i + 0] / kSideLim;
                m2[i + 1] = (viewProjMatrix[i + 1] - kMidY * w) / kHalfY;
                m2[i + 2] = viewProjMatrix[i + 2];
                m2[i + 3] = w;
            }
            if (!g_LoggedFrustumHook.exchange(true, std::memory_order_relaxed)) {
                LogMsg("Curve Edge Fix ViewFrustum hook active (Top x%.2f, Bot x%.2f, Side x%.2f)", kTopLim, -kBotLim, kSideLim);
            }
            g_OrigGetViewFrustumBounds(outFrustum, m2, bUseNearPlane, bUseFarPlane, overrideNearPlane);
            return;
        }
    }
    g_OrigGetViewFrustumBounds(outFrustum, viewProjMatrix, bUseNearPlane, bUseFarPlane, overrideNearPlane);
}

// =============================================================================
// Monster Marathon (DLC Expedition Minigame) Auto-Restore
// Zero-cost fast path when BP_ExpeditionMinigame_C is not even loaded in FName pool!
// =============================================================================
static ULONGLONG g_LastMarathonCheckTick = 0;
static bool      g_MarathonSeenScreen = false;
static bool      g_MarathonEndedHere = false;
static int       g_MarathonQuiet = 0;

static bool SafeIsWidgetInViewport(void* widget) {
    if (!widget || !g_ViewportSubsysGet || !g_ViewportSubsysHasWidget) return false;
    __try {
        // Exact logic from UUserWidget::execIsInViewport (exe+0x371BFD0)
        if ((*(uint8_t*)((uint8_t*)widget + 0xD9) & 0x20u) == 0) return false;
        void** vt = *reinterpret_cast<void***>(widget);
        if (!vt || !vt[0x180 / 8]) return false;
        using FnGetGameInst = void*(__fastcall*)(void* w);
        void* gameInst = reinterpret_cast<FnGetGameInst>(vt[0x180 / 8])(widget);
        if (!gameInst) return false;
        void* subsys = g_ViewportSubsysGet(gameInst);
        if (!subsys) return false;
        return g_ViewportSubsysHasWidget(subsys, widget) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeIsWidgetVisible(void* widget) {
    if (!widget || !g_WidgetIsVisible) return false;
    __try {
        return g_WidgetIsVisible(widget) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void ScanMarathonSliceSafe(
    FUObjectItem* chunk, int32_t startI, int32_t endI,
    uint32_t cmpActor, const uint32_t* cmpScreens,
    void*& lastMissCls, int& actorCount, int& shownCount)
{
    __try {
        for (int32_t i = startI; i < endI; ++i) {
            const FUObjectItem& item = chunk[i];
            void* obj = item.Object;
            if (!obj || (item.Flags & 0x10200000)) continue;
            void* cls = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(obj) + 0x10);
            if (!cls || cls == lastMissCls) continue;
            const uint32_t cmp = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(cls) + 0x18);

            if (cmp == cmpActor) {
                const uint32_t objFlags = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(obj) + 0x08);
                if ((objFlags & 0x00000030u) == 0) ++actorCount;
                continue;
            }
            bool matchedScreen = false;
            for (int k = 0; k < 5; ++k) {
                if (cmpScreens[k] != 0 && cmp == cmpScreens[k]) {
                    matchedScreen = true;
                    const uint32_t objFlags = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(obj) + 0x08);
                    if ((objFlags & 0x00000030u) == 0 && SafeIsWidgetVisible(obj) && SafeIsWidgetInViewport(obj)) {
                        ++shownCount;
                    }
                    break;
                }
            }
            if (!matchedScreen) lastMissCls = cls;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Returns true if g_InMonsterMarathon state changed
static bool CheckMonsterMarathonSafe() {
    if (!g_UObjectChunksPtr || !g_UObjectNumPtr || !g_NameCtor) return false;

    // Zero-cost fast path: FNAME_Find (0) returns 0 if the DLC minigame class was never loaded!
    // Once resolved, cache all 6 FName indices so we never hit UE5's global FName table again.
    static uint32_t cmpActor = 0;
    if (cmpActor == 0) {
        uint64_t fnActor = 0;
        g_NameCtor(&fnActor, L"BP_ExpeditionMinigame_C", 0);
        cmpActor = static_cast<uint32_t>(fnActor & 0xFFFFFFFFULL);
    }
    if (cmpActor == 0) {
        if (g_InMonsterMarathon.load(std::memory_order_relaxed)) {
            g_InMonsterMarathon.store(false, std::memory_order_relaxed);
            g_MarathonSeenScreen = false;
            g_MarathonEndedHere = false;
            g_MarathonQuiet = 0;
            LogMsg("Monster Marathon ended (class unloaded): mod curve restored");
            return true;
        }
        return false;
    }

    static const wchar_t* kScreenClasses[5] = {
        L"W_ExpeditionMinigame_C",
        L"W_ExpeditionMinigame_Start_C",
        L"W_ExpeditionMinigame_Result_C",
        L"W_ExpeditionMinigame_Result_Acquisition_C",
        L"W_ExpeditionMinigame_AcquiredItems_C"
    };
    static uint32_t cmpScreens[5] = { 0 };
    for (int k = 0; k < 5; ++k) {
        if (cmpScreens[k] == 0) {
            uint64_t fn = 0;
            g_NameCtor(&fn, kScreenClasses[k], 0);
            cmpScreens[k] = static_cast<uint32_t>(fn & 0xFFFFFFFFULL);
        }
    }

    int32_t numElements = *g_UObjectNumPtr;
    FUObjectItem** chunks = reinterpret_cast<FUObjectItem**>(*g_UObjectChunksPtr);
    if (!chunks || numElements <= 0 || numElements > 4000000) return false;

    int actorCount = 0;
    int shownCount = 0;
    const int32_t numChunks = (numElements + 65535) >> 16;
    for (int32_t c = 0; c < numChunks; ++c) {
        FUObjectItem* chunk = chunks[c];
        if (!chunk) continue;
        const int32_t count = (std::min)(65536, numElements - (c << 16));
        void* lastMissCls = nullptr;
        for (int32_t s = 0; s < count; s += 256) {
            const int32_t e = (std::min)(s + 256, count);
            ScanMarathonSliceSafe(chunk, s, e, cmpActor, cmpScreens, lastMissCls, actorCount, shownCount);
        }
    }

    bool prevOn = g_InMonsterMarathon.load(std::memory_order_relaxed);
    bool newOn = false;
    if (actorCount == 0) {
        newOn = false;
        g_MarathonSeenScreen = false;
        g_MarathonQuiet = 0;
        g_MarathonEndedHere = false;
    } else if (shownCount > 0) {
        newOn = true;
        g_MarathonSeenScreen = true;
        g_MarathonQuiet = 0;
    } else if (!g_MarathonSeenScreen) {
        newOn = prevOn || !g_MarathonEndedHere;
    } else {
        ++g_MarathonQuiet;
        newOn = (g_MarathonQuiet < 2);
        if (!newOn) {
            g_MarathonSeenScreen = false;
            g_MarathonEndedHere = true;
        }
    }

    if (newOn == prevOn) return false;
    g_InMonsterMarathon.store(newOn, std::memory_order_relaxed);
    LogMsg(newOn
        ? "Monster Marathon started: temporarily restoring vanilla curve & culling"
        : "Monster Marathon ended: re-applying mod curve & culling");
    return true;
}

// =============================================================================
// UMaterialInstanceDynamic Smooth Fog Parameter Tuning (FogOpacity & GradientDistance)
// =============================================================================
struct MidScalarTrack {
    float vanillaVal = 0.0f;
    float writtenVal = 0.0f;
    bool  hasWritten = false;
};
static std::unordered_map<uint64_t, MidScalarTrack> g_FogMidTrack;
static std::unordered_set<uint64_t> g_LoggedFogMidParams;

static bool SafeIsMaterialInstanceDynamic(void* obj) {
    if (!obj || !g_NameCtor) return false;
    static uint32_t fnMid = 0;
    if (fnMid == 0) {
        uint64_t fn = 0;
        g_NameCtor(&fn, L"MaterialInstanceDynamic", 0);
        fnMid = static_cast<uint32_t>(fn & 0xFFFFFFFFULL);
    }
    if (fnMid == 0) return false;
    uint64_t clsName = 0;
    if (!SafeReadUObjectClassFName(obj, &clsName)) return false;
    return static_cast<uint32_t>(clsName & 0xFFFFFFFFULL) == fnMid;
}

static bool SafeGetMidScalarParam(void* mid, uint64_t paramFName, float* outVal) {
    if (!mid || paramFName == 0 || !outVal) return false;
    __try {
        void** vt = *reinterpret_cast<void***>(mid);
        if (!vt || !vt[0x3D8 / 8]) return false;

        // Exact layout verified from UMaterialInstance::execK2_GetScalarParameterValue (exe+0x3F0D4F0)
        struct alignas(8) FHashedParamInfo {
            uint32_t ComparisonIndex;
            uint32_t Zero;
            uint32_t Number;
            int32_t  Index;
            uint8_t  Association;
            uint8_t  Pad[7];
        };
        FHashedParamInfo info{};
        info.ComparisonIndex = static_cast<uint32_t>(paramFName & 0xFFFFFFFFULL);
        info.Zero            = 0;
        info.Number          = static_cast<uint32_t>(paramFName >> 32);
        info.Index           = -1;
        info.Association     = 2; // EMaterialParameterAssociation::GlobalParameter

        alignas(16) uint8_t metaBuf[128] = { 0 };
        metaBuf[0x20] = 0xFF;
        *reinterpret_cast<int32_t*>(metaBuf + 0x28) = -1;
        metaBuf[0x2C] = 0;

        using FnGetParamVal = uint8_t(__fastcall*)(void* inst, int32_t paramType, const void* paramInfo, void* outMeta, uint32_t flags);
        auto fn = reinterpret_cast<FnGetParamVal>(vt[0x3D8 / 8]);
        if (!fn(mid, 0 /* Scalar */, &info, metaBuf, 3 /* All */)) return false;

        float val = *reinterpret_cast<float*>(metaBuf);
        if (!std::isfinite(val)) return false;
        *outVal = val;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeSetMidScalarParam(void* mid, uint64_t paramFName, float val) {
    if (!mid || paramFName == 0 || !g_MidSetScalar) return false;
    __try {
        g_MidSetScalar(mid, paramFName, val);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static int ApplyFogMidParams(void* matObj, float fogOpacity, float fogDist) {
    if (!matObj || !g_MidSetScalar || !g_NameCtor) return 0;
    if (!SafeIsMaterialInstanceDynamic(matObj)) return 0;

    static uint64_t fnFogOpacity = 0;
    static uint64_t fnGradDist   = 0;
    if (fnFogOpacity == 0) g_NameCtor(&fnFogOpacity, L"FogOpacity", 0);
    if (fnGradDist   == 0) g_NameCtor(&fnGradDist,   L"GradientDistance", 0);

    int touched = 0;
    auto applyOne = [&](uint64_t pfn, const char* pname, float mult) {
        if (pfn == 0) return;
        float cur = 0.0f;
        if (!SafeGetMidScalarParam(matObj, pfn, &cur)) return;

        uint64_t tkey = reinterpret_cast<uint64_t>(matObj) ^ (pfn * 2654435761ULL);
        auto& tr = g_FogMidTrack[tkey];
        if (!tr.hasWritten || fabsf(cur - tr.writtenVal) > 0.0005f) {
            tr.vanillaVal = cur;
        }

        const bool fogOff = (fogOpacity <= 0.001f);
        float target = fogOff ? tr.vanillaVal : (tr.vanillaVal * mult);
        if (fabsf(cur - target) > 0.0005f) {
            if (SafeSetMidScalarParam(matObj, pfn, target)) {
                tr.writtenVal = target;
                tr.hasWritten = !fogOff && (fabsf(mult - 1.0f) > 0.001f);
                ++touched;
                if (g_LoggedFogMidParams.insert(tkey).second) {
                    LogMsg("Fog MID %s: vanilla=%.4f -> %.4f (x%.2f)", pname, tr.vanillaVal, target, mult);
                }
            }
        } else {
            tr.writtenVal = target;
            tr.hasWritten = !fogOff && (fabsf(mult - 1.0f) > 0.001f);
        }
    };

    applyOne(fnFogOpacity, "FogOpacity",       fogOpacity);
    applyOne(fnGradDist,   "GradientDistance", fogDist);
    return touched;
}

static int ApplyBlendablesOnPP(void* obj, size_t arrOff, float fogOpacity, float fogDist, float dofScale) {
    if (!obj) return 0;
    FWeightedBlendable* arrData = nullptr;
    int32_t arrNum = 0;
    if (!SafeReadBlendablesArray(obj, arrOff, &arrData, &arrNum)) return 0;

    const bool disableFog = (fogOpacity <= 0.001f);
    int touched = 0;
    for (int32_t i = 0; i < arrNum; ++i) {
        float curW = 0.0f;
        void* matObj = nullptr;
        uint64_t matFName = 0;
        if (!SafeReadBlendableEntry(arrData, i, &curW, &matObj, &matFName)) continue;

        uint8_t kindMask = 0;
        auto kit = g_BlendableKindCache.find(matFName);
        if (kit != g_BlendableKindCache.end()) {
            kindMask = kit->second;
        } else {
            std::wstring matName = FNameToWString(matFName);
            if (ContainsInsensitive(matName, L"fog")) kindMask |= 1;
            if (ContainsInsensitive(matName, L"dof")) kindMask |= 2;
            g_BlendableKindCache.emplace(matFName, kindMask);
        }

        uint64_t key = (reinterpret_cast<uint64_t>(obj) ^ (reinterpret_cast<uint64_t>(matObj) * 2654435761ULL));
        if (g_LoggedPPBlendables.insert(key).second) {
            uint64_t ppName = 0;
            SafeReadUObjectFName(obj, &ppName);
            LogMsg("Discovered PostProcess blendable on '%s': '%s' (Weight=%.3f)",
                WStringToUtf8(FNameToWString(ppName)).c_str(),
                WStringToUtf8(FNameToWString(matFName)).c_str(), curW);
        }

        const bool isFogMat = (kindMask & 1) != 0;
        const bool isDofMat = (kindMask & 2) != 0;
        if (!isFogMat && !isDofMat) continue;

        // Capture vanilla weight ONCE per (ppComp, material) pair so smooth slider drags never corrupt vanilla
        auto it = g_VanillaPPWeights.find(key);
        if (it == g_VanillaPPWeights.end()) {
            it = g_VanillaPPWeights.emplace(key, curW > 0.001f ? curW : 1.0f).first;
        }

        float targetW = it->second;
        if (isFogMat && disableFog) targetW = 0.0f;
        if (isDofMat)               targetW = it->second * dofScale;

        if (fabsf(curW - targetW) > 0.0005f) {
            if (SafeWriteBlendableWeight(arrData, i, targetW)) {
                LogMsg("PostProcess '%s' Weight: %.3f -> %.3f", WStringToUtf8(FNameToWString(matFName)).c_str(), curW, targetW);
                ++touched;
            }
        }

        // Smooth FogOpacity & GradientDistance on MID_PPMI_Depth_Fog_*
        if (isFogMat) {
            touched += ApplyFogMidParams(matObj, fogOpacity, fogDist);
        }
    }
    return touched;
}

// Event-driven PostProcess hooks: zero per-frame work, zero polling, zero fog/DOF flash on zone transitions!
static void __fastcall HookPPRebuild(void* mgr, void* ppComp, void* arg3) {
    g_OrigPPRebuild(mgr, ppComp, arg3);
    const float fogOp    = g_FogOpacityFast.load(std::memory_order_relaxed);
    const float fogDist  = g_FogDistFast.load(std::memory_order_relaxed);
    const float dofScale = g_DofScaleFast.load(std::memory_order_relaxed);
    if (fabsf(fogOp - 1.0f) <= 0.001f && fabsf(fogDist - 1.0f) <= 0.001f && dofScale >= 0.999f) return;
    if (ppComp) {
        ApplyBlendablesOnPP(ppComp, 0x9A0, fogOp, fogDist, dofScale);
    }
    void* mainPP = nullptr;
    if (SafeReadPtrAt(mgr, 0x5F8, &mainPP) && mainPP != ppComp) {
        ApplyBlendablesOnPP(mainPP, 0x9A0, fogOp, fogDist, dofScale);
    }
}

static void __fastcall HookPPSwapFog(void* mgr, void* matPtrPtr) {
    g_OrigPPSwapFog(mgr, matPtrPtr);
    const float fogOp    = g_FogOpacityFast.load(std::memory_order_relaxed);
    const float fogDist  = g_FogDistFast.load(std::memory_order_relaxed);
    const float dofScale = g_DofScaleFast.load(std::memory_order_relaxed);
    if (fabsf(fogOp - 1.0f) <= 0.001f && fabsf(fogDist - 1.0f) <= 0.001f && dofScale >= 0.999f) return;
    void* mainPP = nullptr;
    if (SafeReadPtrAt(mgr, 0x5F8, &mainPP)) {
        ApplyBlendablesOnPP(mainPP, 0x9A0, fogOp, fogDist, dofScale);
    }
}

static void __fastcall HookPPSetWeight(void* mgr, void** ppCompPtr, void* nameStr, float weight) {
    g_OrigPPSetWeight(mgr, ppCompPtr, nameStr, weight);
    const float fogOp    = g_FogOpacityFast.load(std::memory_order_relaxed);
    const float fogDist  = g_FogDistFast.load(std::memory_order_relaxed);
    const float dofScale = g_DofScaleFast.load(std::memory_order_relaxed);
    if (fabsf(fogOp - 1.0f) <= 0.001f && fabsf(fogDist - 1.0f) <= 0.001f && dofScale >= 0.999f) return;
    void* ppComp = nullptr;
    if (SafeReadPtrAt(ppCompPtr, 0, &ppComp)) {
        ApplyBlendablesOnPP(ppComp, 0x9A0, fogOp, fogDist, dofScale);
    }
}

struct MatchedPP {
    void*  obj    = nullptr;
    size_t arrOff = 0;
};

static void ScanPostProcessSliceSafe(
    FUObjectItem* chunk, int32_t startI, int32_t endI,
    uint32_t fnPPV, uint32_t fnPPC, void*& lastMissCls, std::vector<MatchedPP>& outMatches)
{
    __try {
        for (int32_t i = startI; i < endI; ++i) {
            const FUObjectItem& item = chunk[i];
            void* obj = item.Object;
            if (!obj || (item.Flags & 0x10200000)) continue;
            void* cls = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(obj) + 0x10);
            if (!cls || cls == lastMissCls) continue;
            const uint32_t cmp = *reinterpret_cast<uint32_t*>(reinterpret_cast<uint8_t*>(cls) + 0x18);

            if (fnPPV != 0 && cmp == fnPPV) {
                outMatches.push_back(MatchedPP{ obj, 0x2F0 + 0x750 });
            } else if (fnPPC != 0 && cmp == fnPPC) {
                outMatches.push_back(MatchedPP{ obj, 0x250 + 0x750 });
            } else {
                lastMissCls = cls;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static int ApplyPostProcessOverridesSafe(float fogOpacity, float fogDist, float dofScale) {
    if (!g_UObjectChunksPtr || !g_UObjectNumPtr || !g_NameCtor) return 0;
    int32_t numElements = *g_UObjectNumPtr;
    FUObjectItem** chunks = reinterpret_cast<FUObjectItem**>(*g_UObjectChunksPtr);
    if (!chunks || numElements <= 0 || numElements > 4000000) return 0;

    static uint32_t fnPPV = 0, fnPPC = 0;
    if (fnPPV == 0 && fnPPC == 0) {
        uint64_t clsPPV = 0, clsPPC = 0;
        g_NameCtor(&clsPPV, L"PostProcessVolume", 0);
        g_NameCtor(&clsPPC, L"PostProcessComponent", 0);
        fnPPV = static_cast<uint32_t>(clsPPV & 0xFFFFFFFFULL);
        fnPPC = static_cast<uint32_t>(clsPPC & 0xFFFFFFFFULL);
    }
    if (fnPPV == 0 && fnPPC == 0) return 0;

    std::vector<MatchedPP> matches;
    matches.reserve(32);

    const int32_t numChunks = (numElements + 65535) >> 16;
    for (int32_t c = 0; c < numChunks; ++c) {
        FUObjectItem* chunk = chunks[c];
        if (!chunk) continue;
        const int32_t count = (std::min)(65536, numElements - (c << 16));
        void* lastMissCls = nullptr;
        for (int32_t s = 0; s < count; s += 256) {
            const int32_t e = (std::min)(s + 256, count);
            ScanPostProcessSliceSafe(chunk, s, e, fnPPV, fnPPC, lastMissCls, matches);
        }
    }

    int touched = 0;
    for (const auto& m : matches) {
        touched += ApplyBlendablesOnPP(m.obj, m.arrOff, fogOpacity, fogDist, dofScale);
    }
    return touched;
}

// =============================================================================
// MPC Tracking & Curvature / Rim / DOF Override Logic
// =============================================================================
enum class MpcKind : uint8_t {
    Other = 0,
    FieldCurve,
    GaussianDOF,
    RimOwner
};

enum class ScalarRole : uint8_t {
    None = 0,
    TotalOffsetMult,
    CurveCoeff,
    PlaneDist,
    DistantSink,
    RimStrength,
    DepthFog,
    DofScale,
    DofEnable
};

struct MpcParamDesc {
    uint64_t fname = 0;
    std::wstring name;
    float defaultValue = 0.0f;
    ScalarRole role = ScalarRole::None;
};

struct MpcCollectionInfo {
    uint64_t colFName = 0;
    std::wstring name;
    MpcKind kind = MpcKind::Other;
    bool hasTotalOffsetMultiplier = false;
    bool hasRimStrength = false;
    bool hasDepthFog = false;
    uint64_t fogColorFName = 0;
    uint64_t distantViewColorFName = 0;
    std::vector<MpcParamDesc> scalars;
    std::unordered_map<uint64_t, ScalarRole> scalarRoles;
};

struct TrackedMpcInst {
    void*    ptr = nullptr;
    int32_t  internalIndex = -1;
    int32_t  serialNumber = 0;
    uint64_t objFName = 0;
    uint64_t classFName = 0;
};

static std::unordered_map<void*, MpcCollectionInfo> g_Collections;
static std::unordered_map<void*, std::unordered_map<uint64_t, float>> g_VanillaValues;
static std::unordered_map<void*, std::unordered_map<uint64_t, float>> g_LastAppliedValues;
static std::unordered_map<void*, std::unordered_map<uint64_t, FLinearColor>> g_VanillaVectorValues;
static std::unordered_map<void*, std::unordered_map<uint64_t, FLinearColor>> g_LastAppliedVectors;
static std::unordered_set<uint64_t> g_LoggedVecParams;
static std::unordered_set<void*> g_InitializedInstances;
static std::unordered_map<void*, TrackedMpcInst> g_TrackedInstances; // GC-safe tracked MPC instances

// Lock-free fast-path cache of active tracked MPC instances (typically 1-3 alive at once)
static constexpr int kTrackedFastSlots = 8;
static std::atomic<void*> g_TrackedFastPtrs[kTrackedFastSlots]{};
static std::atomic<bool>  g_TrackedFastOverflow{ false };

static void SyncTrackedFastCacheLocked() {
    int i = 0;
    for (const auto& kv : g_TrackedInstances) {
        if (i < kTrackedFastSlots) {
            g_TrackedFastPtrs[i].store(kv.first, std::memory_order_relaxed);
            ++i;
        }
    }
    const bool overflow = (static_cast<int>(g_TrackedInstances.size()) > kTrackedFastSlots);
    for (; i < kTrackedFastSlots; ++i) {
        g_TrackedFastPtrs[i].store(nullptr, std::memory_order_relaxed);
    }
    g_TrackedFastOverflow.store(overflow, std::memory_order_release);
}

static bool IsLikelyTrackedInstanceFast(void* inst) {
    if (!inst) return false;
    if (g_TrackedFastOverflow.load(std::memory_order_acquire)) return true;
    for (int i = 0; i < kTrackedFastSlots; ++i) {
        if (g_TrackedFastPtrs[i].load(std::memory_order_relaxed) == inst) return true;
    }
    return false;
}

static std::atomic<bool> g_PendingReapplyMPC{ false };
static std::atomic<bool> g_PendingReapplyFog{ false };
static std::atomic<bool> g_PendingReapplyAll{ false };
static std::atomic<bool> g_PendingCVars{ true };
static thread_local bool g_InOurOverride = false;

static void* ResolveCollection(void* inst) {
    if (!inst || !g_WeakGet) return nullptr;
    __try {
        return g_WeakGet((uint8_t*)inst + 0x2C);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static bool IsInstanceWorldValid(void* inst) {
    if (!inst || !g_WeakIsValid) return false;
    __try {
        return g_WeakIsValid((uint8_t*)inst + 0x34) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeCaptureTrackedMeta(void* inst, TrackedMpcInst* outMeta) {
    if (!inst || !g_UObjectChunksPtr || !g_UObjectNumPtr) return false;
    __try {
        int32_t idx = *reinterpret_cast<int32_t*>((uint8_t*)inst + 0x0C);
        int32_t numElements = *g_UObjectNumPtr;
        FUObjectItem** chunks = reinterpret_cast<FUObjectItem**>(*g_UObjectChunksPtr);
        if (!chunks || idx < 0 || idx >= numElements) return false;
        FUObjectItem* chunk = chunks[idx >> 16];
        if (!chunk) return false;
        const FUObjectItem& item = chunk[idx & 0xFFFF];
        if (item.Object != inst || (item.Flags & 0x10200000)) return false;

        void* cls = *reinterpret_cast<void**>((uint8_t*)inst + 0x10);
        if (!cls) return false;

        outMeta->ptr           = inst;
        outMeta->internalIndex = idx;
        outMeta->serialNumber  = item.SerialNumber;
        outMeta->objFName      = *reinterpret_cast<uint64_t*>((uint8_t*)inst + 0x18);
        outMeta->classFName    = *reinterpret_cast<uint64_t*>((uint8_t*)cls + 0x18);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeIsTrackedInstanceAlive(const TrackedMpcInst& meta) {
    // Verify purely via GUObjectArray FIRST before ever dereferencing meta.ptr!
    if (!meta.ptr || meta.internalIndex < 0 || !g_UObjectChunksPtr || !g_UObjectNumPtr) return false;
    __try {
        int32_t numElements = *g_UObjectNumPtr;
        FUObjectItem** chunks = reinterpret_cast<FUObjectItem**>(*g_UObjectChunksPtr);
        if (!chunks || meta.internalIndex >= numElements) return false;
        FUObjectItem* chunk = chunks[meta.internalIndex >> 16];
        if (!chunk) return false;
        const FUObjectItem& item = chunk[meta.internalIndex & 0xFFFF];
        if (item.Object != meta.ptr) return false;
        if (item.Flags & 0x10200000) return false; // Unreachable / PendingKill / Garbage
        if (meta.serialNumber != 0 && item.SerialNumber != meta.serialNumber) return false;

        // Now safe to verify object header matches exact MPC instance
        void* cls = *reinterpret_cast<void**>((uint8_t*)meta.ptr + 0x10);
        if (!cls) return false;
        if (*reinterpret_cast<uint64_t*>((uint8_t*)cls + 0x18) != meta.classFName) return false;
        if (*reinterpret_cast<uint64_t*>((uint8_t*)meta.ptr + 0x18) != meta.objFName) return false;
        return IsInstanceWorldValid(meta.ptr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void RegisterTrackedInstanceLocked(void* inst) {
    if (!inst) return;
    auto it = g_TrackedInstances.find(inst);
    if (it != g_TrackedInstances.end()) return;
    TrackedMpcInst meta{};
    if (SafeCaptureTrackedMeta(inst, &meta)) {
        g_TrackedInstances.emplace(inst, meta);
        SyncTrackedFastCacheLocked();
    }
}

static bool SafeCallSetScalar(void* inst, uint64_t fname, float val) {
    __try {
        return g_OrigSetScalar(inst, fname, val);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool SafeCallSetVector(void* inst, uint64_t fname, const FLinearColor* val) {
    __try {
        return g_OrigSetVector(inst, fname, val);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static ScalarRole ClassifyScalarParam(MpcKind kind, const std::wstring& paramName) {
    if (kind == MpcKind::FieldCurve) {
        if (paramName == L"TotalOffsetMultiplier") return ScalarRole::TotalOffsetMult;
        if (paramName == L"CurveCoefficient" ||
            paramName == L"CurveCoefficientMin" ||
            paramName == L"AdditionalCurveCoefficientRatePerCameraHeightUnit") return ScalarRole::CurveCoeff;
        if (paramName == L"PlaneDistance" || paramName == L"PlaneDistanceMax") return ScalarRole::PlaneDist;
        if (paramName == L"DistantViewSinkDistance") return ScalarRole::DistantSink;
    }
    if (paramName == L"LandscapeRim Strength") return ScalarRole::RimStrength;
    if (paramName == L"DepthFog")              return ScalarRole::DepthFog;
    if (kind == MpcKind::GaussianDOF) {
        if (ContainsInsensitive(paramName, L"stencil") || ContainsInsensitive(paramName, L"steicil")) {
            return ScalarRole::None;
        }
        if (ContainsInsensitive(paramName, L"blur") ||
            ContainsInsensitive(paramName, L"strength") ||
            ContainsInsensitive(paramName, L"intensity") ||
            ContainsInsensitive(paramName, L"weight") ||
            ContainsInsensitive(paramName, L"alpha") ||
            ContainsInsensitive(paramName, L"rate") ||
            ContainsInsensitive(paramName, L"radius") ||
            ContainsInsensitive(paramName, L"scale") ||
            ContainsInsensitive(paramName, L"power") ||
            ContainsInsensitive(paramName, L"amount")) {
            return ScalarRole::DofScale;
        }
        if (ContainsInsensitive(paramName, L"enable")) {
            return ScalarRole::DofEnable;
        }
    }
    return ScalarRole::None;
}

static MpcCollectionInfo* InspectCollectionLocked(void* col) {
    uint64_t colFName = 0;
    if (!SafeReadUObjectFName(col, &colFName)) return nullptr;

    auto it = g_Collections.find(col);
    if (it != g_Collections.end() && it->second.colFName == colFName) return &it->second;

    MpcCollectionInfo info;
    info.colFName = colFName;
    info.name = FNameToWString(colFName);

    if (info.name == L"MPC_Field_Curve") info.kind = MpcKind::FieldCurve;
    else if (info.name == L"MPC_GaussianFileterDOF") info.kind = MpcKind::GaussianDOF;

    // ScalarParameters TArray<FCollectionScalarParameter> at col + 0x38 (Data), +0x40 (Num)
    auto* arrData = *(FCollectionScalarParameter**)((uint8_t*)col + 0x38);
    int32_t arrNum = *(int32_t*)((uint8_t*)col + 0x40);
    if (arrData && arrNum > 0 && arrNum < 1024) {
        info.scalars.reserve((size_t)arrNum);
        for (int32_t i = 0; i < arrNum; ++i) {
            MpcParamDesc pd;
            pd.fname = arrData[i].ParameterName;
            pd.name = FNameToWString(pd.fname);
            pd.defaultValue = arrData[i].DefaultValue;
            if (pd.name == L"TotalOffsetMultiplier") {
                info.hasTotalOffsetMultiplier = true;
                if (info.kind == MpcKind::Other) info.kind = MpcKind::FieldCurve;
            }
            if (pd.name == L"CurveCoefficient") {
                if (info.kind == MpcKind::Other) info.kind = MpcKind::FieldCurve;
            }
            if (pd.name == L"LandscapeRim Strength") {
                info.hasRimStrength = true;
                if (info.kind == MpcKind::Other) info.kind = MpcKind::RimOwner;
            }
            if (pd.name == L"DepthFog") {
                info.hasDepthFog = true;
            }
            info.scalars.push_back(std::move(pd));
        }
        // Pre-classify every scalar ONCE so hot-path SetScalar does zero string ops or allocations!
        for (auto& pd : info.scalars) {
            pd.role = ClassifyScalarParam(info.kind, pd.name);
            if (pd.role != ScalarRole::None) {
                info.scalarRoles[pd.fname] = pd.role;
            }
        }
    }

    // Pre-cache FogColor / DistantViewColor FNames ONCE so hot-path SetVector does zero allocations!
    auto* vecData = *(FCollectionVectorParameter**)((uint8_t*)col + 0x48);
    int32_t vecNum = *(int32_t*)((uint8_t*)col + 0x50);
    if (!vecData || vecNum < 0 || vecNum >= 1024) vecNum = 0;
    if (info.kind == MpcKind::FieldCurve && vecNum > 0) {
        for (int32_t i = 0; i < vecNum; ++i) {
            std::wstring vname = FNameToWString(vecData[i].ParameterName);
            if (vname == L"FogColor")               info.fogColorFName = vecData[i].ParameterName;
            else if (vname == L"DistantViewColor")  info.distantViewColorFName = vecData[i].ParameterName;
        }
    }

    if (g_Cfg.LogAllMPCs) {
        LogMsg("Discovered MPC '%s' (%zu scalar, %d vector params):", WStringToUtf8(info.name).c_str(), info.scalars.size(), vecNum);
        for (const auto& s : info.scalars) {
            LogMsg("    [Scalar] %s = %.6f", WStringToUtf8(s.name).c_str(), s.defaultValue);
        }
        for (int32_t i = 0; i < vecNum; ++i) {
            std::wstring vname = FNameToWString(vecData[i].ParameterName);
            LogMsg("    [Vector] %s = (%.4f, %.4f, %.4f, %.4f)",
                WStringToUtf8(vname).c_str(), vecData[i].R, vecData[i].G, vecData[i].B, vecData[i].A);
        }
    }

    g_Collections[col] = std::move(info);
    return &g_Collections[col];
}

static bool IsTrackedMpc(const MpcCollectionInfo* info) {
    return info && (info->kind != MpcKind::Other || info->hasRimStrength || info->hasDepthFog);
}

static bool ComputeOverrideByRole(const MpcCollectionInfo& col, ScalarRole role, float vanillaVal, const ModConfig& cfg, bool modActive, float& outVal) {
    if (role == ScalarRole::None) return false;
    const bool active      = modActive && cfg.Enabled;
    const bool curveActive = active && !g_InMonsterMarathon.load(std::memory_order_relaxed);

    switch (role) {
    case ScalarRole::TotalOffsetMult:
        outVal = curveActive ? (vanillaVal * cfg.CurveScale) : vanillaVal;
        return true;
    case ScalarRole::CurveCoeff:
        if (!curveActive) { outVal = vanillaVal; return true; }
        if (cfg.CurveScale <= 0.0001f) { outVal = 0.0f; return true; }
        outVal = col.hasTotalOffsetMultiplier ? vanillaVal : (vanillaVal * cfg.CurveScale);
        return true;
    case ScalarRole::PlaneDist:
        outVal = curveActive ? (vanillaVal * cfg.PlaneDistanceScale) : vanillaVal;
        return true;
    case ScalarRole::DistantSink:
        outVal = curveActive ? (vanillaVal * cfg.CurveScale) : vanillaVal;
        return true;
    case ScalarRole::RimStrength:
        outVal = active ? (vanillaVal * cfg.RimLightScale) : vanillaVal;
        return true;
    case ScalarRole::DepthFog:
        outVal = (active && cfg.FogOpacityScale <= 0.001f) ? 0.0f : vanillaVal;
        return true;
    case ScalarRole::DofScale:
        outVal = active ? (vanillaVal * cfg.DofScale) : vanillaVal;
        return true;
    case ScalarRole::DofEnable:
        outVal = (active && cfg.DofScale <= 0.001f) ? 0.0f : vanillaVal;
        return true;
    default:
        return false;
    }
}

static bool ComputeMapHasCurveLocked(const MpcCollectionInfo& info, const std::unordered_map<uint64_t, float>& vanMap) {
    if (info.kind != MpcKind::FieldCurve) return false;
    float totalMult  = 1.0f;
    float curveCoeff = 1.0f;
    bool  hasTotal   = false;
    bool  hasCoeff   = false;
    for (const auto& pd : info.scalars) {
        auto readVal = [&]() -> float {
            auto vit = vanMap.find(pd.fname);
            return (vit != vanMap.end()) ? vit->second : pd.defaultValue;
        };
        if (pd.role == ScalarRole::TotalOffsetMult) {
            totalMult = readVal();
            hasTotal  = true;
        } else if (pd.name == L"CurveCoefficient") {
            curveCoeff = readVal();
            hasCoeff   = true;
        }
    }
    if (!hasTotal && !hasCoeff) return false;
    if (hasTotal && totalMult <= 0.001f) return false;
    if (hasCoeff && curveCoeff <= 1e-7f) return false;
    return true;
}

static void UpdateMapHasCurveLocked(const MpcCollectionInfo& info, const std::unordered_map<uint64_t, float>& vanMap) {
    if (info.kind != MpcKind::FieldCurve) return;

    // Sync live vanilla PlaneDistance, CurveCoefficient, and TotalOffsetMultiplier for surgical -Z occlusion hook
    bool paramsChanged = false;
    for (const auto& pd : info.scalars) {
        auto vit = vanMap.find(pd.fname);
        const float val = (vit != vanMap.end()) ? vit->second : pd.defaultValue;
        if (pd.name == L"PlaneDistance" && val >= 0.0f && fabsf(val - g_LiveVanillaPlaneDist) > 1.0f) {
            g_LiveVanillaPlaneDist = val;
            paramsChanged = true;
        } else if (pd.name == L"CurveCoefficient" && val >= 0.0f && fabsf(val - g_LiveVanillaCurveCoeff) > 1e-7f) {
            g_LiveVanillaCurveCoeff = val;
            paramsChanged = true;
        } else if (pd.role == ScalarRole::TotalOffsetMult && val >= 0.0f && fabsf(val - g_LiveVanillaTotalMult) > 0.001f) {
            g_LiveVanillaTotalMult = val;
            paramsChanged = true;
        }
    }

    const bool hasCurve = ComputeMapHasCurveLocked(info, vanMap);
    const bool curveStateChanged = (g_CurrentMapHasCurve.exchange(hasCurve, std::memory_order_relaxed) != hasCurve);
    if (curveStateChanged || paramsChanged) {
        SyncFastVisualFlagsLocked();
    }
    if (curveStateChanged) {
        g_PendingCVars.store(true, std::memory_order_relaxed);
        LogMsg("Map curve state: %s (CurveEdgeFix %s | PlaneDist=%.0f CurveCoeff=%.6f)",
            hasCurve ? "CURVED" : "FLAT/INDOOR",
            g_EdgeFixFast.load(std::memory_order_relaxed) ? "ON" : "OFF",
            g_LiveVanillaPlaneDist, g_LiveVanillaCurveCoeff);
    }
}

static void EvictDeadTrackedInstancesLocked() {
    bool changed = false;
    for (auto it = g_TrackedInstances.begin(); it != g_TrackedInstances.end(); ) {
        if (!SafeIsTrackedInstanceAlive(it->second)) {
            void* deadPtr = it->first;
            LogMsg("Evicted stale/GC'd MPC instance 0x%p (idx=%d)", deadPtr, it->second.internalIndex);
            g_VanillaValues.erase(deadPtr);
            g_LastAppliedValues.erase(deadPtr);
            g_VanillaVectorValues.erase(deadPtr);
            g_LastAppliedVectors.erase(deadPtr);
            g_InitializedInstances.erase(deadPtr);
            it = g_TrackedInstances.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (changed) {
        SyncTrackedFastCacheLocked();
    }
}

static void ApplyAllOverridesToInstance(void* inst, bool forceAll = false) {
    if (!inst || !IsInstanceWorldValid(inst)) return;
    void* col = ResolveCollection(inst);
    if (!col) return;

    struct PendingSet {
        uint64_t fname;
        float val;
    };
    std::vector<PendingSet> toApply;

    struct PendingVecSet {
        uint64_t fname;
        FLinearColor val;
    };
    std::vector<PendingVecSet> toApplyVec;

    {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        MpcCollectionInfo* info = InspectCollectionLocked(col);
        if (!IsTrackedMpc(info)) return;

        auto& vanMap  = g_VanillaValues[inst];
        auto& lastMap = g_LastAppliedValues[inst];
        for (const auto& pd : info->scalars) {
            float vanillaVal = pd.defaultValue;
            auto vit = vanMap.find(pd.fname);
            if (vit != vanMap.end()) {
                vanillaVal = vit->second;
            } else {
                vanMap[pd.fname] = vanillaVal;
            }

            float targetVal = vanillaVal;
            if (ComputeOverrideByRole(*info, pd.role, vanillaVal, g_Cfg, g_ModActive, targetVal)) {
                auto lit = lastMap.find(pd.fname);
                if (forceAll || lit == lastMap.end() || fabsf(lit->second - targetVal) > 1e-7f) {
                    lastMap[pd.fname] = targetVal;
                    toApply.push_back({ pd.fname, targetVal });
                }
            }
        }
        UpdateMapHasCurveLocked(*info, vanMap);

        // Also reapply FogColor / DistantViewColor vectors ONLY when changed
        auto vecIt = g_VanillaVectorValues.find(inst);
        if (vecIt != g_VanillaVectorValues.end()) {
            const bool fogOff = (g_ModActive && g_Cfg.Enabled && g_Cfg.FogOpacityScale <= 0.001f);
            auto& lastVecMap = g_LastAppliedVectors[inst];
            for (const auto& kv : vecIt->second) {
                FLinearColor c = kv.second;
                if (fogOff) {
                    c.A = 0.0f;
                }
                auto lvit = lastVecMap.find(kv.first);
                bool changed = forceAll || lvit == lastVecMap.end() ||
                    fabsf(lvit->second.R - c.R) > 0.0001f ||
                    fabsf(lvit->second.G - c.G) > 0.0001f ||
                    fabsf(lvit->second.B - c.B) > 0.0001f ||
                    fabsf(lvit->second.A - c.A) > 0.0001f;
                if (changed) {
                    lastVecMap[kv.first] = c;
                    toApplyVec.push_back({ kv.first, c });
                }
            }
        }
    }

    if (!toApply.empty() || !toApplyVec.empty()) {
        g_InOurOverride = true;
        for (const auto& item : toApply) {
            SafeCallSetScalar(inst, item.fname, item.val);
        }
        if (g_OrigSetVector) {
            for (const auto& item : toApplyVec) {
                SafeCallSetVector(inst, item.fname, &item.val);
            }
        }
        g_InOurOverride = false;
    }
}

static bool __fastcall HookGetScalarParameterValue(void* inst, uint64_t paramName, float* outValue) {
    bool ok = g_OrigGetScalar(inst, paramName, outValue);
    if (!ok || !inst || !outValue || g_InOurOverride || !IsLikelyTrackedInstanceFast(inst)) {
        return ok;
    }

    // Return the true vanilla scalar value so save/restore around battles & cutscenes
    // never saves our scaled value (e.g. 0.04) and compounds/corrupts curvature!
    std::lock_guard<std::mutex> lock(g_StateMutex);
    auto instIt = g_VanillaValues.find(inst);
    if (instIt != g_VanillaValues.end()) {
        auto valIt = instIt->second.find(paramName);
        if (valIt != instIt->second.end()) {
            *outValue = valIt->second;
        }
    }
    return ok;
}

static bool __fastcall HookGetVectorParameterValue(void* inst, uint64_t paramName, FLinearColor* outValue) {
    bool ok = g_OrigGetVector(inst, paramName, outValue);
    if (!ok || !inst || !outValue || g_InOurOverride || !IsLikelyTrackedInstanceFast(inst)) {
        return ok;
    }

    // Return the true vanilla vector value (e.g. FogColor / DistantViewColor with vanilla alpha)
    std::lock_guard<std::mutex> lock(g_StateMutex);
    auto instIt = g_VanillaVectorValues.find(inst);
    if (instIt != g_VanillaVectorValues.end()) {
        auto valIt = instIt->second.find(paramName);
        if (valIt != instIt->second.end()) {
            *outValue = valIt->second;
        }
    }
    return ok;
}

static bool __fastcall HookSetVectorParameterValue(void* inst, uint64_t paramName, const FLinearColor* value) {
    if (g_InOurOverride || !inst || !value) {
        return g_OrigSetVector(inst, paramName, value);
    }

    FLinearColor modified = *value;
    bool useModified = false;
    void* col = ResolveCollection(inst);
    if (col) {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        MpcCollectionInfo* info = InspectCollectionLocked(col);
        if (info && info->kind == MpcKind::FieldCurve &&
            ((info->fogColorFName != 0 && paramName == info->fogColorFName) ||
             (info->distantViewColorFName != 0 && paramName == info->distantViewColorFName))) {
            RegisterTrackedInstanceLocked(inst);
            g_VanillaVectorValues[inst][paramName] = *value;
            if (g_LoggedVecParams.insert(paramName).second) {
                LogMsg("Captured live vector %s = (%.4f, %.4f, %.4f, %.4f)",
                    WStringToUtf8(FNameToWString(paramName)).c_str(), value->R, value->G, value->B, value->A);
            }
            if (g_ModActive && g_Cfg.Enabled && g_Cfg.FogOpacityScale <= 0.001f) {
                modified.A = 0.0f;
                useModified = true;
            }
            g_LastAppliedVectors[inst][paramName] = useModified ? modified : *value;
        }
    }

    return g_OrigSetVector(inst, paramName, useModified ? &modified : value);
}

// =============================================================================
// Hooked UE5 Functions (always called on Game Thread)
// =============================================================================
static bool __fastcall HookSetScalarParameterValue(void* inst, uint64_t paramName, float value) {
    if (g_InOurOverride || !inst) {
        return g_OrigSetScalar(inst, paramName, value);
    }

    float finalValue = value;
    void* col = ResolveCollection(inst);
    if (col) {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        MpcCollectionInfo* info = InspectCollectionLocked(col);
        if (IsTrackedMpc(info)) {
            RegisterTrackedInstanceLocked(inst);
            g_VanillaValues[inst][paramName] = value;

            auto rit = info->scalarRoles.find(paramName);
            if (rit != info->scalarRoles.end()) {
                if (rit->second == ScalarRole::TotalOffsetMult ||
                    rit->second == ScalarRole::CurveCoeff ||
                    rit->second == ScalarRole::PlaneDist) {
                    UpdateMapHasCurveLocked(*info, g_VanillaValues[inst]);
                }
                float overridden = value;
                if (ComputeOverrideByRole(*info, rit->second, value, g_Cfg, g_ModActive, overridden)) {
                    finalValue = overridden;
                }
            }
            g_LastAppliedValues[inst][paramName] = finalValue;
        }
    }

    return g_OrigSetScalar(inst, paramName, finalValue);
}

static void __fastcall HookUpdateRenderState(void* inst, uint8_t bRecreateUniformBuffer) {
    if (g_InOurOverride) {
        g_OrigUpdateRenderState(inst, bRecreateUniformBuffer);
        return;
    }

    bool shouldInitThisInst = false;
    bool isFieldCurve = false;
    void* col = ResolveCollection(inst);
    if (col) {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        MpcCollectionInfo* info = InspectCollectionLocked(col);
        if (IsTrackedMpc(info)) {
            RegisterTrackedInstanceLocked(inst);
            if (info->kind == MpcKind::FieldCurve) isFieldCurve = true;
            if (g_InitializedInstances.insert(inst).second) {
                shouldInitThisInst = true;
            }
        }
    }

    // Let UE5 complete the current UpdateRenderState FIRST (no nested SetScalar inside UpdateRenderState!)
    g_OrigUpdateRenderState(inst, bRecreateUniformBuffer);

    if (shouldInitThisInst) {
        ApplyAllOverridesToInstance(inst, true);
    }

    // Low-cost Monster Marathon DLC check (every 500ms during marathon, every 2500ms outside; <50ns if DLC unloaded)
    {
        ULONGLONG nowM = GetTickCount64();
        const ULONGLONG marathonInterval = g_InMonsterMarathon.load(std::memory_order_relaxed) ? 500ULL : 2500ULL;
        if ((nowM - g_LastMarathonCheckTick) >= marathonInterval) {
            g_LastMarathonCheckTick = nowM;
            if (CheckMonsterMarathonSafe()) {
                {
                    std::lock_guard<std::mutex> lock(g_StateMutex);
                    SyncFastVisualFlagsLocked();
                }
                g_PendingReapplyAll.store(true, std::memory_order_relaxed);
            }
        }
    }

    // Apply initial or map-curve-transition CVars on game thread (lock-free relaxed check avoids per-frame atomic RMW)
    if (g_PendingCVars.load(std::memory_order_relaxed) && g_PendingCVars.exchange(false)) {
        ApplyCVarsOnGameThread();
    }

    // Apply CVars (overrides map-load shadow/view resets), PostProcess blendables & unified draw distances ONCE per level entry
    if (isFieldCurve && shouldInitThisInst) {
        bool active = true, infDraw = false, fullTerrain = false;
        float dScale = 1.0f, fogOp = 1.0f, fogDist = 1.0f, dofScale = 1.0f;
        {
            std::lock_guard<std::mutex> lock(g_StateMutex);
            EvictDeadTrackedInstancesLocked();
            active      = g_ModActive && g_Cfg.Enabled;
            fogOp       = active ? g_Cfg.FogOpacityScale  : 1.0f;
            fogDist     = active ? g_Cfg.FogDistanceScale : 1.0f;
            dofScale    = active ? g_Cfg.DofScale         : 1.0f;
            fullTerrain = active && g_Cfg.TerrainFullDetail;
            infDraw     = active && g_Cfg.InfiniteDrawDistance;
            dScale      = active ? g_Cfg.DrawDistanceScale : 1.0f;
        }
        PruneDeadComponentCachesSafe();
        ApplyCVarsOnGameThread(false, true);
        ApplyPostProcessOverridesSafe(fogOp, fogDist, dofScale);
        ApplyAllDistanceOverridesSafe(infDraw, dScale, fullTerrain);
    }

    // Handle live GUI reapply on Game Thread (relaxed load fast-path -> zero atomic RMW on normal frames!)
    if (g_PendingReapplyMPC.load(std::memory_order_relaxed) ||
        g_PendingReapplyAll.load(std::memory_order_relaxed) ||
        g_PendingReapplyFog.load(std::memory_order_relaxed)) {
        const bool doAll = g_PendingReapplyAll.exchange(false);
        const bool doFog = g_PendingReapplyFog.exchange(false);
        const bool doMpc = g_PendingReapplyMPC.exchange(false) || doAll || doFog;
        if (doMpc) {
            std::vector<void*> instList;
            bool active = true, infDraw = false, fullTerrain = false;
            float dScale = 1.0f, fogOp = 1.0f, fogDist = 1.0f, dofScale = 1.0f;
            {
                std::lock_guard<std::mutex> lock(g_StateMutex);
                EvictDeadTrackedInstancesLocked();
                instList.reserve(g_TrackedInstances.size());
                for (const auto& kv : g_TrackedInstances) {
                    instList.push_back(kv.first);
                }
                active      = g_ModActive && g_Cfg.Enabled;
                fogOp       = active ? g_Cfg.FogOpacityScale  : 1.0f;
                fogDist     = active ? g_Cfg.FogDistanceScale : 1.0f;
                dofScale    = active ? g_Cfg.DofScale         : 1.0f;
                fullTerrain = active && g_Cfg.TerrainFullDetail;
                infDraw     = active && g_Cfg.InfiniteDrawDistance;
                dScale      = active ? g_Cfg.DrawDistanceScale : 1.0f;
            }

            for (void* tracked : instList) {
                ApplyAllOverridesToInstance(tracked, false);
            }

            if (doAll) {
                ApplyCVarsOnGameThread(false);
                ApplyPostProcessOverridesSafe(fogOp, fogDist, dofScale);
                ApplyAllDistanceOverridesSafe(infDraw, dScale, fullTerrain);
            } else if (doFog) {
                ApplyCVarsOnGameThread(true);
                ApplyPostProcessOverridesSafe(fogOp, fogDist, dofScale);
            }
        }
    }

    // Lock-free fast-path: only lock & incrementally scan newly streamed UObjects [prevNum .. curNum)
    if (g_UObjectNumPtr) {
        ULONGLONG now = GetTickCount64();
        if ((now - g_LastSublevelRescanTick) >= 3000) {
            const int32_t prevNum = g_LastSeenUObjectNum;
            const int32_t curNum  = *g_UObjectNumPtr;
            if (curNum > prevNum + 400) {
                g_LastSublevelRescanTick = now;
                bool active = false, infDraw = false, fullTerrain = false;
                float dScale = 1.0f;
                {
                    std::lock_guard<std::mutex> lock(g_StateMutex);
                    active      = g_ModActive && g_Cfg.Enabled;
                    fullTerrain = active && g_Cfg.TerrainFullDetail;
                    infDraw     = active && g_Cfg.InfiniteDrawDistance;
                    dScale      = active ? g_Cfg.DrawDistanceScale : 1.0f;
                }
                if (active && (infDraw || dScale > 1.01f || fullTerrain)) {
                    ApplyAllDistanceOverridesSafe(infDraw, dScale, fullTerrain, prevNum);
                } else {
                    g_LastSeenUObjectNum = curNum;
                }
            }
        }
    }
}

// =============================================================================
// GUI Callbacks
// =============================================================================
static ModConfig GuiGetCurrentConfig(bool* outModActive) {
    std::lock_guard<std::mutex> lock(g_StateMutex);
    if (outModActive) *outModActive = g_ModActive;
    return g_Cfg;
}

static ModConfig GuiGetSavedConfig() {
    return ReadConfigFromIni();
}

static void GuiApplyConfig(const ModConfig& cfg, bool modActive, bool applyAll) {
    bool needDistOrLand = false;
    bool needPostProc   = false;
    bool needCVars      = false;
    bool needMpc        = false;
    {
        std::lock_guard<std::mutex> lock(g_StateMutex);
        const ModConfig prev = g_Cfg;
        const bool prevActive = g_ModActive && prev.Enabled;
        const bool newActive  = modActive;

        needDistOrLand = (prevActive != newActive) ||
            (prev.InfiniteDrawDistance != cfg.InfiniteDrawDistance) ||
            (prev.TerrainFullDetail    != cfg.TerrainFullDetail) ||
            (fabsf(prev.DrawDistanceScale - cfg.DrawDistanceScale) > 0.001f);

        needPostProc = (prevActive != newActive) ||
            (fabsf(prev.FogOpacityScale  - cfg.FogOpacityScale)  > 0.001f) ||
            (fabsf(prev.FogDistanceScale - cfg.FogDistanceScale) > 0.001f) ||
            (fabsf(prev.DofScale         - cfg.DofScale)         > 0.001f);

        needCVars = needDistOrLand || needPostProc ||
            (prev.CurveEdgeFix != cfg.CurveEdgeFix) ||
            (fabsf(prev.CurveScale - cfg.CurveScale) > 0.001f);

        needMpc = (prevActive != newActive) || needPostProc ||
            (fabsf(prev.CurveScale         - cfg.CurveScale)         > 0.0005f) ||
            (fabsf(prev.PlaneDistanceScale - cfg.PlaneDistanceScale) > 0.0005f) ||
            (fabsf(prev.RimLightScale      - cfg.RimLightScale)      > 0.0005f);

        g_Cfg = cfg;
        g_Cfg.Enabled = modActive;
        g_ModActive = modActive;
        SyncFastVisualFlagsLocked();
    }
    UpdateOverlayConfig(cfg);
    SetMenuHotkey(cfg.MenuKey);

    if (applyAll && needDistOrLand) {
        g_PendingReapplyAll.store(true);
    } else {
        if (needDistOrLand) {
            g_PendingReapplyAll.store(true);
        } else {
            if (needCVars)    g_PendingCVars.store(true);
            if (needPostProc) g_PendingReapplyFog.store(true);
            else if (needMpc) g_PendingReapplyMPC.store(true);
        }
    }
}

static bool GuiSaveConfig(const ModConfig& cfg) {
    return SaveConfigToIni(cfg);
}

// =============================================================================
// Worker Thread: Hook Installation & Live Hotkey Polling
// =============================================================================
static DWORD WINAPI ModWorkerThread(LPVOID) {
    // Open log file with read-sharing so it can be inspected while the game runs
    g_LogFile = _wfsopen(g_LogPath, L"w", _SH_DENYWR);
    LogMsg("============================================================");
    LogMsg("DQM4 Flat World & Monster Overlay v4.3.0 starting...");

    LoadConfig();
    // Start DXGI/D3D12 render hook early in parallel with UE5 pattern scanning so CreateSwapChainForHwnd
    // is hooked BEFORE UE5 creates UnrealWindow's swapchain (maximum compatibility with ReShade, SpecialK, RTSS, Streamline, etc.)
    StartRenderHook(LogMsg);
    if (!g_Cfg.Enabled) {
        std::string keyName = FormatMenuKeyName(g_Cfg.MenuKey);
        LogMsg("Mod starts disabled (Enabled=0 in DQM4FlatWorld.ini). Press %s or L3+RB in-game to open settings.", keyName.c_str());
    }

    HMODULE exeMod = GetModuleHandleW(nullptr);
    SectionRange codeSec{};
    if (!GetCodeSection(exeMod, codeSec)) {
        LogMsg("ERROR: Could not locate executable code section!");
        return 0;
    }
    LogMsg("Executable base=0x%p, code section=0x%p (size=0x%zX)", exeMod, codeSec.start, codeSec.size);

    // Verified byte patterns
    const int16_t patSetScalar[] = {
        0xF3, 0x0F, 0x11, 0x54, 0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10,
        0x53, 0x55, 0x56, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x8B, 0xE9, 0x48,
        0x83, 0xC1, 0x34, 0xE8, -1, -1, -1, -1, 0x84, 0xC0
    };
    const int16_t patSetVector[] = {
        0x48, 0x89, 0x5C, 0x24, 0x20, 0x48, 0x89, 0x54, 0x24, 0x10,
        0x55, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x70, 0x48, 0x8B, 0xE9,
        0x49, 0x8B, 0xF8, 0x48, 0x83, 0xC1, 0x34, 0xE8
    };
    const int16_t patGetScalar[] = {
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18,
        0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xE9, 0x4D, 0x8B, 0xF0,
        0x48, 0x83, 0xC1, 0x2C, 0x48, 0x8B, 0xFA, 0xE8, -1, -1, -1, -1,
        0x45, 0x33, 0xFF, 0x41, 0x8B, 0xD7, 0x44, 0x8B, 0x48, 0x40
    };
    const int16_t patGetVector[] = {
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18,
        0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xE9, 0x4D, 0x8B, 0xF0,
        0x48, 0x83, 0xC1, 0x2C, 0x48, 0x8B, 0xFA, 0xE8, -1, -1, -1, -1,
        0x45, 0x33, 0xFF, 0x41, 0x8B, 0xD7, 0x44, 0x8B, 0x48, 0x50
    };
    const int16_t patUpdateRender[] = {
        0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x50, 0x48, 0x8B, 0xD9,
        0x0F, 0xB6, 0xF2, 0x48, 0x83, 0xC1, 0x34, 0xE8, -1, -1, -1, -1,
        0x84, 0xC0, 0x0F, 0x84
    };
    const int16_t patNameToString[] = {
        0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57,
        0x48, 0x83, 0xEC, 0x30, 0x83, 0x79, 0x04, 0x00, 0x48, 0x8B, 0xFA, 0x8B, 0x19
    };
    const int16_t patNameCtor[] = {
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48,
        0x8B, 0xD9, 0x41, 0x8B, 0xF8, 0x33, 0xC9, 0x4C, 0x8B, 0xDA, 0x44, 0x8B, 0xD1
    };
    const int16_t patMemoryFree[] = {
        0x48, 0x85, 0xC9, 0x74, 0x2E, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48,
        0x8B, 0xD9, 0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0x48, 0x85, 0xC9, 0x75
    };
    const int16_t patConsoleMgr[] = {
        0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0x48, 0x85, 0xC9, 0x75, 0x0C,
        0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0x48, 0x8B, 0x01,
        0x48, 0x8D, 0x15, -1, -1, -1, -1, 0x41, 0xB0, 0x01, 0xFF, 0x90, 0xC0, 0x00, 0x00, 0x00,
        0x33, 0xC9, 0x41, 0xB8, 0x00, 0x00, 0x00, 0x0D
    };
    const int16_t patPrimSetCull[] = {
        0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0x57, 0xDB, 0x48, 0x8B, 0xD9,
        0x0F, 0x2F, 0xCB, 0x72, 0x66, 0xF3, 0x0F, 0x10, 0x91, 0x5C, 0x02, 0x00, 0x00,
        0x0F, 0x2E, 0xCA, 0x74, 0x59, 0xF3, 0x0F, 0x10, 0x81, 0x60, 0x02, 0x00, 0x00
    };
    const int16_t patPrimSetCached[] = {
        0x40, 0x56, 0x48, 0x83, 0xEC, 0x40, 0xF6, 0x81, 0x6A, 0x02, 0x00, 0x00, 0x08,
        0x48, 0x8B, 0xF1, 0x0F, 0x29, 0x74, 0x24, 0x30, 0x0F, 0x28, 0xF1, 0x75, 0x0A,
        0x48, 0x83, 0xB9, 0x18, 0x05, 0x00, 0x00, 0x00, 0x74, 0x03, 0x0F, 0x57, 0xF6,
        0xF3, 0x0F, 0x10, 0x81, 0x60, 0x02, 0x00, 0x00
    };
    const int16_t patIsmSetCull[] = {
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20,
        0x41, 0x8B, 0xF8, 0x8B, 0xF2, 0x48, 0x8B, 0xD9,
        0x39, 0x91, 0xD0, 0x06, 0x00, 0x00, 0x75, 0x09, 0x44, 0x39, 0x81, 0xD4, 0x06, 0x00, 0x00
    };
    const int16_t patPPRebuild[] = {
        0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x57,
        0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30,
        0x48, 0x8D, 0xBA, 0xA0, 0x09, 0x00, 0x00
    };
    const int16_t patPPSwapFog[] = {
        0x48, 0x89, 0x5C, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x33, 0xC0,
        0x48, 0x89, 0x4C, 0x24, 0x58, 0x48, 0x8B, 0xFA, 0x48, 0x8B, 0xD9,
        0x48, 0x39, 0x02, 0x75, 0x23
    };
    const int16_t patPPSetWeight[] = {
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x57,
        0x41, 0x56, 0x48, 0x83, 0xEC, 0x60, 0x0F, 0x29, 0x74, 0x24, 0x50,
        0x0F, 0x28, 0xF3, 0x4D, 0x8B, 0xF0, 0x33, 0xED, 0x48, 0x8B, 0x02
    };
    const int16_t patSpawnerCheck[] = {
        0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x55, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57,
        0x48, 0x8D, 0x68, 0xA8, 0x48, 0x81, 0xEC, 0x30, 0x01, 0x00, 0x00,
        0x0F, 0x29, 0x70, 0xC8, 0x0F, 0x29, 0x78, 0xB8, 0x44, 0x0F, 0x29, 0x40, 0xA8
    };
    const int16_t patMidSetScalar[] = {
        0x48, 0x8B, 0xC4, 0x53, 0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00, 0x00,
        0x48, 0x89, 0x54, 0x24, 0x30, 0x48, 0x8B, 0xD9, 0x0F, 0x29, 0x70, 0xE8,
        0x48, 0x8D, 0x48, 0x88, 0x0F, 0x28, 0xF2, 0xC6, 0x40, 0x80, 0x02,
        0xC7, 0x40, 0x84, 0xFF, 0xFF, 0xFF, 0xFF
    };
    const int16_t patLandSetForcedLOD[] = {
        0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x85, 0xD2, 0x78, 0x32,
        0x8B, 0x81, 0x2C, 0x05, 0x00, 0x00, 0x41, 0xB8, 0x01, 0x00, 0x00, 0x00,
        0x83, 0xC0, 0x01, 0x44, 0x0F, 0x45, 0xC0
    };
    const int16_t patGetCameraView[] = {
        0x4C, 0x8B, 0xDC, 0x55, 0x57, 0x49, 0x8D, 0xAB, 0x18, 0xFE, 0xFF, 0xFF,
        0x48, 0x81, 0xEC, 0xD8, 0x02, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1,
        0x48, 0x33, 0xC4, 0x48, 0x89, 0x85, 0x20, 0x01, 0x00, 0x00,
        0x49, 0x89, 0x5B, 0x20, 0x49, 0x8B, 0xF8
    };
    // GetViewFrustumBounds core (exe+0x3C104A0): builds View.ViewFrustum & HISM cluster frustums (17-byte clean prologue)
    const int16_t patGetViewFrustumBounds[] = {
        0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x18, 0x55, 0x56, 0x57,
        0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00,
        0x0F, 0x29, 0x70, 0xD8, 0x48, 0x8D, 0xB1, 0xD4, 0x00, 0x00, 0x00
    };
    // HW Occlusion bounds load (exe+0x2C02D4F, 17-byte clean jump-target block)
    const int16_t patOccHW[] = {
        0x44, 0x0F, 0x10, 0x09,
        0xF3, 0x44, 0x0F, 0x10, 0x25, -1, -1, -1, -1,
        0x45, 0x0F, 0x5A, 0xE4,
        0x41, 0x0F, 0x28, 0xF9,
        0x41, 0x0F, 0x28, 0xF1,
        0xF2, 0x44, 0x0F, 0x58, 0xE0,
        0x66, 0x41, 0x0F, 0x15, 0xF9
    };
    // HZB Occlusion bounds load (exe+0x2C03B95, 17-byte clean jump-target block)
    const int16_t patOccHZB[] = {
        0x44, 0x0F, 0x10, 0x11,
        0xF3, 0x44, 0x0F, 0x10, 0x1D, -1, -1, -1, -1,
        0x45, 0x0F, 0x5A, 0xDB,
        0x41, 0x0F, 0x28, 0xFA,
        0x41, 0x0F, 0x28, 0xCA,
        0xF2, 0x41, 0x0F, 0x5C, 0x4E, 0x50,
        0xF2, 0x44, 0x0F, 0x58, 0xD8
    };
    const int16_t patWidgetIsVisible[] = {
        0x40, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8D, 0x54, 0x24, 0x20,
        0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x44, 0x24, 0x20, 0x48, 0x85, 0xC0,
        0x74, 0x0A, 0xF6, 0x40, 0x39, 0x19, 0x40, 0x0F, 0x95, 0xC7, 0xEB, 0x03, 0x40, 0x32, 0xFF
    };
    const int16_t patExecIsInViewport[] = {
        0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20,
        0x48, 0x8B, 0x42, 0x20, 0x45, 0x33, 0xC9, 0x48, 0x85, 0xC0,
        0x49, 0x8B, 0xF8, 0x48, 0x8B, 0xD9, 0x41, 0x0F, 0x95, 0xC1,
        0x4C, 0x03, 0xC8, 0x4C, 0x89, 0x4A, 0x20, 0xF6, 0x81, 0xD9, 0x00, 0x00, 0x00, 0x20
    };
    const int16_t patTextToString[] = {
        0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9,
        0xE8, -1, -1, -1, -1, 0x48, 0x8B, 0x0B, 0x48, 0x8B, 0x01,
        0x48, 0x83, 0xC4, 0x20, 0x5B, 0x48, 0xFF, 0x60, 0x28
    };
    const int16_t patGetMonsterLib[] = {
        0x48, 0x83, 0xEC, 0x28, 0xE8, -1, -1, -1, -1,
        0x48, 0x8B, 0x40, 0x08, 0x48, 0x05, 0xA0, 0x05, 0x00, 0x00,
        0x48, 0x83, 0xC4, 0x28, 0xC3
    };
    const int16_t patIsMonsterRecruited[] = {
        0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x89, 0x54, 0x24, 0x38,
        0x48, 0x8B, 0xD9, 0x48, 0x8D, 0x54, 0x24, 0x38, 0xE8, -1, -1, -1, -1,
        0x84, 0xC0, 0x74, 0x1B, 0x48, 0x8D, 0x54, 0x24, 0x38, 0x48, 0x8B, 0xCB,
        0xE8, -1, -1, -1, -1, 0x8B, 0x08, 0x83, 0xF9, 0x02, 0x0F, 0x9D, 0xC0
    };
    const int16_t patIsMonsterSeen[] = {
        0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x89, 0x54, 0x24, 0x38,
        0x48, 0x8B, 0xD9, 0x48, 0x8D, 0x54, 0x24, 0x38, 0xE8, -1, -1, -1, -1,
        0x84, 0xC0, 0x74, 0x1B, 0x48, 0x8D, 0x54, 0x24, 0x38, 0x48, 0x8B, 0xCB,
        0xE8, -1, -1, -1, -1, 0x8B, 0x08, 0x83, 0xF9, 0x01, 0x0F, 0x9D, 0xC0
    };
    const int16_t patDtFmsRef[] = {
        0x4C, 0x63, 0x81, 0x14, 0x08, 0x00, 0x00, 0x33, 0xD2,
        0x4C, 0x8B, 0x0D, -1, -1, -1, -1,
        0x41, 0x81, 0xF8, 0x34, 0x03, 0x00, 0x00, 0x49, 0x0F, 0x42, 0xD0,
        0x48, 0x69, 0xC2, 0xA0, 0x01, 0x00, 0x00
    };
    const int16_t patDtMonsterKindRef[] = {
        0x48, 0x8B, 0x15, -1, -1, -1, -1, 0x48, 0x63, 0xC8, 0x48, 0x83, 0xC2, 0x08,
        0x33, 0xC0, 0x48, 0x81, 0xF9, 0x6B, 0x02, 0x00, 0x00, 0x48, 0x0F, 0x43, 0xC8,
        0x48, 0x69, 0xC9, 0x10, 0x02, 0x00, 0x00
    };
    const int16_t patDtKindNameRef[] = {
        0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0x48, 0x83, 0xC1, 0x18,
        0x48, 0x63, 0x53, 0x08, 0x33, 0xFF, 0x44, 0x8B, 0xC7,
        0x81, 0xFA, 0x6B, 0x02, 0x00, 0x00, 0x4C, 0x0F, 0x42, 0xC2, 0x49, 0xC1, 0xE0, 0x05
    };
    const int16_t patDtLineageNameRef[] = {
        0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0x48, 0x83, 0xC1, 0x18,
        0x48, 0x63, 0x57, 0x08, 0x33, 0xDB, 0x44, 0x8B, 0xC3,
        0x83, 0xFA, 0x08, 0x4C, 0x0F, 0x42, 0xC2, 0x49, 0xC1, 0xE0, 0x05
    };
    const int16_t patDtItemNameRef[] = {
        0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0x48, 0x83, 0xC1, 0x18,
        0x48, 0x63, 0x53, 0x08, 0x33, 0xFF, 0x44, 0x8B, 0xC7,
        0x81, 0xFA, 0xD2, 0x01, 0x00, 0x00, 0x4C, 0x0F, 0x42, 0xC2, 0x49, 0xC1, 0xE0, 0x05
    };
    const int16_t patDtAccNameRef[] = {
        0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0x48, 0x83, 0xC1, 0x18,
        0x48, 0x63, 0x53, 0x08, 0x33, 0xFF, 0x44, 0x8B, 0xC7,
        0x83, 0xFA, 0x42, 0x4C, 0x0F, 0x42, 0xC2, 0x49, 0xC1, 0xE0, 0x05
    };
    const int16_t patGetLanguage[] = {
        0x48, 0x83, 0xEC, 0x28, 0xE8, -1, -1, -1, -1,
        0x48, 0x8B, 0x00, 0x8B, 0x80, 0x90, 0x00, 0x00, 0x00,
        0x48, 0x83, 0xC4, 0x28, 0xC3
    };
    const int16_t patPosKindNameRef[] = {
        0x4C, 0x8B, 0x05, -1, -1, -1, -1, 0x49, 0x83, 0xC0, 0x08,
        0x48, 0x63, 0x4B, 0x08, 0x48, 0x8B, 0xD7, 0x81, 0xF9, 0x6B, 0x02, 0x00, 0x00
    };
    const int16_t patPosLineageNameRef[] = {
        0x48, 0x8B, 0x15, -1, -1, -1, -1, 0x48, 0x83, 0xC2, 0x08,
        0x48, 0x63, 0x4F, 0x08, 0x83, 0xF9, 0x08, 0x48, 0x0F, 0x42, 0xD9
    };
    const int16_t patPosItemNameRef[] = {
        0x48, 0x8B, 0x15, -1, -1, -1, -1, 0x48, 0x83, 0xC2, 0x08,
        0x48, 0x63, 0x4B, 0x08, 0x81, 0xF9, 0xD2, 0x01, 0x00, 0x00, 0x48, 0x0F, 0x42, 0xF9
    };
    const int16_t patPosAccNameRef[] = {
        0x48, 0x8B, 0x15, -1, -1, -1, -1, 0x48, 0x83, 0xC2, 0x08,
        0x48, 0x63, 0x4B, 0x08, 0x83, 0xF9, 0x42, 0x48, 0x0F, 0x42, 0xF9
    };
    const int16_t patUiLibRef[] = {
        0x48, 0x8B, 0x2D, -1, -1, -1, -1, 0x48, 0x8D, 0x4C, 0x24, 0x40,
        0xE8, -1, -1, -1, -1, 0x90, 0x48, 0x8B, 0x8D, 0x38, 0x01, 0x00, 0x00
    };
    const int16_t patUiCommonRef[] = {
        0x41, 0xB8, 0x60, 0x0A, 0x00, 0x00, 0x48, 0x8B, 0xCF, 0xE8, -1, -1, -1, -1,
        0x48, 0x8D, 0x05, -1, -1, -1, -1, 0x48, 0x89, 0x44, 0x24, 0x20,
        0x4C, 0x8D, 0x0D, -1, -1, -1, -1, 0xBA, 0x20, 0x00, 0x00, 0x00, 0x44, 0x8D, 0x42, 0x33
    };
    // AllMonsters::GetOwnedMonsterCountByKindId (exe+0x588F950): counts copies across Main Party + Reserve + Paddock
    const int16_t patGetOwnedMonsterCount[] = {
        0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x48, 0x83, 0xEC, 0x20,
        0x48, 0x8B, 0x19, 0x8B, 0xEA, 0x48, 0x8B, 0xF1, 0x48, 0x8B, 0x1B, 0x80, 0x7B, 0x19, 0x00, 0x75, 0x65,
        0x48, 0x8B, 0x4B, 0x28, 0x48, 0x85, 0xC9, 0x74, 0x0A, 0x48, 0x8B, 0x01, 0xFF, 0x50, 0x08, 0x3B, 0xC5, 0x74, 0x64
    };

    // Wait briefly if executable code is still being initialized
    uint8_t* addrSetScalar = nullptr;
    for (int attempt = 0; attempt < 200; ++attempt) {
        addrSetScalar = PatternScan(codeSec, patSetScalar, _countof(patSetScalar));
        if (addrSetScalar) break;
        Sleep(50);
    }

    uint8_t* addrSetVector       = PatternScan(codeSec, patSetVector,        _countof(patSetVector));
    uint8_t* addrGetScalar       = PatternScan(codeSec, patGetScalar,        _countof(patGetScalar));
    uint8_t* addrGetVector       = PatternScan(codeSec, patGetVector,        _countof(patGetVector));
    uint8_t* addrUpdateRender    = PatternScan(codeSec, patUpdateRender,     _countof(patUpdateRender));
    uint8_t* addrNameToString    = PatternScan(codeSec, patNameToString,     _countof(patNameToString));
    uint8_t* addrNameCtor        = PatternScan(codeSec, patNameCtor,         _countof(patNameCtor));
    uint8_t* addrMemoryFree      = PatternScan(codeSec, patMemoryFree,       _countof(patMemoryFree));
    uint8_t* addrConsoleRef      = PatternScan(codeSec, patConsoleMgr,       _countof(patConsoleMgr));
    uint8_t* addrPrimSetCull     = PatternScan(codeSec, patPrimSetCull,      _countof(patPrimSetCull));
    uint8_t* addrPrimCached      = PatternScan(codeSec, patPrimSetCached,    _countof(patPrimSetCached));
    uint8_t* addrIsmSetCull      = PatternScan(codeSec, patIsmSetCull,       _countof(patIsmSetCull));
    uint8_t* addrPPRebuild       = PatternScan(codeSec, patPPRebuild,        _countof(patPPRebuild));
    uint8_t* addrPPSwapFog       = PatternScan(codeSec, patPPSwapFog,        _countof(patPPSwapFog));
    uint8_t* addrPPSetWeight     = PatternScan(codeSec, patPPSetWeight,      _countof(patPPSetWeight));
    uint8_t* addrSpawnerCheck    = PatternScan(codeSec, patSpawnerCheck,     _countof(patSpawnerCheck));
    uint8_t* addrMidSetScalar    = PatternScan(codeSec, patMidSetScalar,     _countof(patMidSetScalar));
    uint8_t* addrLandSetForced   = PatternScan(codeSec, patLandSetForcedLOD, _countof(patLandSetForcedLOD));
    uint8_t* addrGetCameraView   = PatternScan(codeSec, patGetCameraView,    _countof(patGetCameraView));
    uint8_t* addrGetViewFrustum  = PatternScan(codeSec, patGetViewFrustumBounds, _countof(patGetViewFrustumBounds));
    uint8_t* addrOccHW           = PatternScan(codeSec, patOccHW,                _countof(patOccHW));
    uint8_t* addrOccHZB          = PatternScan(codeSec, patOccHZB,               _countof(patOccHZB));
    uint8_t* addrWidgetIsVisible = PatternScan(codeSec, patWidgetIsVisible,    _countof(patWidgetIsVisible));
    uint8_t* addrExecInViewport  = PatternScan(codeSec, patExecIsInViewport,   _countof(patExecIsInViewport));
    uint8_t* addrTextToString    = PatternScan(codeSec, patTextToString,       _countof(patTextToString));
    uint8_t* addrGetMonsterLib   = PatternScan(codeSec, patGetMonsterLib,      _countof(patGetMonsterLib));
    uint8_t* addrIsRecruited     = PatternScan(codeSec, patIsMonsterRecruited, _countof(patIsMonsterRecruited));
    uint8_t* addrIsSeen          = PatternScan(codeSec, patIsMonsterSeen,      _countof(patIsMonsterSeen));
    uint8_t* addrDtFmsRef        = PatternScan(codeSec, patDtFmsRef,           _countof(patDtFmsRef));
    uint8_t* addrDtMkRef         = PatternScan(codeSec, patDtMonsterKindRef,   _countof(patDtMonsterKindRef));
    uint8_t* addrDtKindNameRef   = PatternScan(codeSec, patDtKindNameRef,      _countof(patDtKindNameRef));
    uint8_t* addrDtLinNameRef    = PatternScan(codeSec, patDtLineageNameRef,   _countof(patDtLineageNameRef));
    uint8_t* addrDtItemNameRef   = PatternScan(codeSec, patDtItemNameRef,      _countof(patDtItemNameRef));
    uint8_t* addrDtAccNameRef    = PatternScan(codeSec, patDtAccNameRef,       _countof(patDtAccNameRef));
    uint8_t* addrGetLanguage     = PatternScan(codeSec, patGetLanguage,        _countof(patGetLanguage));
    uint8_t* addrPosKindNameRef  = PatternScan(codeSec, patPosKindNameRef,     _countof(patPosKindNameRef));
    uint8_t* addrPosLinNameRef   = PatternScan(codeSec, patPosLineageNameRef,  _countof(patPosLineageNameRef));
    uint8_t* addrPosItemNameRef  = PatternScan(codeSec, patPosItemNameRef,     _countof(patPosItemNameRef));
    uint8_t* addrPosAccNameRef   = PatternScan(codeSec, patPosAccNameRef,      _countof(patPosAccNameRef));
    uint8_t* addrUiLibRef        = PatternScan(codeSec, patUiLibRef,           _countof(patUiLibRef));
    uint8_t* addrUiCommonRef     = PatternScan(codeSec, patUiCommonRef,        _countof(patUiCommonRef));
    uint8_t* addrGetOwnedCount   = PatternScan(codeSec, patGetOwnedMonsterCount, _countof(patGetOwnedMonsterCount));

    if (!addrPrimCached && addrPrimSetCull && addrPrimSetCull[0x3D] == 0xE8) {
        addrPrimCached = ResolveRel32(addrPrimSetCull + 0x3D + 5, *(int32_t*)(addrPrimSetCull + 0x3D + 1));
    }

    if (!addrSetScalar || !addrUpdateRender || !addrNameToString || !addrMemoryFree) {
        LogMsg("ERROR: Pattern scan failed! SetScalar=%p UpdateRender=%p NameToString=%p MemFree=%p",
            addrSetScalar, addrUpdateRender, addrNameToString, addrMemoryFree);
        return 0;
    }

    // Extract FWeakObjectPtr::IsValid (SetScalar + 0x19: E8 rel32) & FWeakObjectPtr::Get (SetScalar + 0x26: E8 rel32)
    uint8_t* addrWeakIsValid = ResolveRel32(addrSetScalar + 0x19 + 5, *(int32_t*)(addrSetScalar + 0x19 + 1));
    uint8_t* addrWeakGet     = ResolveRel32(addrSetScalar + 0x26 + 5, *(int32_t*)(addrSetScalar + 0x26 + 1));

    g_WeakIsValid           = reinterpret_cast<FnWeakObjectPtrIsValid>(addrWeakIsValid);
    g_WeakGet               = reinterpret_cast<FnWeakObjectPtrGet>(addrWeakGet);
    g_NameToString          = reinterpret_cast<FnNameToString>(addrNameToString);
    g_NameCtor              = reinterpret_cast<FnNameCtor>(addrNameCtor);
    g_MemoryFree            = reinterpret_cast<FnMemoryFree>(addrMemoryFree);
    g_PrimSetCullDistance   = reinterpret_cast<FnPrimSetCullDistance>(addrPrimSetCull);
    g_PrimSetCachedMaxDraw  = reinterpret_cast<FnPrimSetCachedMaxDraw>(addrPrimCached);
    g_IsmSetCullDistances   = reinterpret_cast<FnIsmSetCullDistances>(addrIsmSetCull);
    g_MidSetScalar          = reinterpret_cast<FnMidSetScalar>(addrMidSetScalar);
    g_LandscapeSetForcedLOD = reinterpret_cast<FnLandscapeSetForcedLOD>(addrLandSetForced);
    g_WidgetIsVisible       = reinterpret_cast<FnWidgetIsVisible>(addrWidgetIsVisible);
    g_TextToString          = reinterpret_cast<FnTextToString>(addrTextToString);
    g_GetMonsterLibrary     = reinterpret_cast<FnGetMonsterLibrary>(addrGetMonsterLib);
    g_IsMonsterRecruited    = reinterpret_cast<FnIsMonsterLibraryFlag>(addrIsRecruited);
    g_IsMonsterSeen         = reinterpret_cast<FnIsMonsterLibraryFlag>(addrIsSeen);
    g_GetOwnedMonsterCount  = reinterpret_cast<FnGetOwnedMonsterCount>(addrGetOwnedCount);
    if (addrGetMonsterLib && addrGetMonsterLib[0x0D] == 0x48 && addrGetMonsterLib[0x0E] == 0x05) {
        const int32_t libOff = *reinterpret_cast<const int32_t*>(addrGetMonsterLib + 0x0F);
        if (libOff > 0 && libOff < 0x10000) g_LibToAllMonstersOffset = static_cast<size_t>(libOff);
    }
    g_GetLanguage           = reinterpret_cast<FnGetLanguage>(addrGetLanguage);

    if (addrDtFmsRef)       g_DtFieldMonsterStatus  = reinterpret_cast<void**>(ResolveRel32(addrDtFmsRef + 9 + 7,      *(int32_t*)(addrDtFmsRef + 9 + 3)));
    if (addrDtMkRef)        g_DtMonsterKind         = reinterpret_cast<void**>(ResolveRel32(addrDtMkRef + 7,           *(int32_t*)(addrDtMkRef + 3)));
    if (addrDtKindNameRef)  g_DtMonsterKindName     = reinterpret_cast<void**>(ResolveRel32(addrDtKindNameRef + 7,     *(int32_t*)(addrDtKindNameRef + 3)));
    if (addrDtLinNameRef)   g_DtMonsterLineageName  = reinterpret_cast<void**>(ResolveRel32(addrDtLinNameRef + 7,      *(int32_t*)(addrDtLinNameRef + 3)));
    if (addrDtItemNameRef)  g_DtItemName            = reinterpret_cast<void**>(ResolveRel32(addrDtItemNameRef + 7,     *(int32_t*)(addrDtItemNameRef + 3)));
    if (addrDtAccNameRef)   g_DtAccessoryName       = reinterpret_cast<void**>(ResolveRel32(addrDtAccNameRef + 7,      *(int32_t*)(addrDtAccNameRef + 3)));
    if (addrPosKindNameRef) g_PosMonsterKindName    = reinterpret_cast<void**>(ResolveRel32(addrPosKindNameRef + 7,    *(int32_t*)(addrPosKindNameRef + 3)));
    if (addrPosLinNameRef)  g_PosMonsterLineageName = reinterpret_cast<void**>(ResolveRel32(addrPosLinNameRef + 7,     *(int32_t*)(addrPosLinNameRef + 3)));
    if (addrPosItemNameRef) g_PosItemName           = reinterpret_cast<void**>(ResolveRel32(addrPosItemNameRef + 7,    *(int32_t*)(addrPosItemNameRef + 3)));
    if (addrPosAccNameRef)  g_PosAccessoryName      = reinterpret_cast<void**>(ResolveRel32(addrPosAccNameRef + 7,     *(int32_t*)(addrPosAccNameRef + 3)));
    if (addrUiLibRef)       g_DtUiTextMonsterLibrary = reinterpret_cast<void**>(ResolveRel32(addrUiLibRef + 7,         *(int32_t*)(addrUiLibRef + 3)));
    if (addrUiCommonRef && addrUiCommonRef[0x40] == 0x48 && addrUiCommonRef[0x41] == 0x8B && addrUiCommonRef[0x42] == 0x0D) {
        g_DtUiTextCommon = reinterpret_cast<void**>(ResolveRel32(addrUiCommonRef + 0x40 + 7, *(int32_t*)(addrUiCommonRef + 0x40 + 3)));
    }

    // Extract UGameViewportSubsystem::Get (+0x3A) and HasWidget (+0x4A) from UUserWidget::execIsInViewport
    if (addrExecInViewport && addrExecInViewport[0x3A] == 0xE8 && addrExecInViewport[0x4A] == 0xE8) {
        g_ViewportSubsysGet       = reinterpret_cast<FnViewportSubsysGet>(ResolveRel32(addrExecInViewport + 0x3A + 5, *(int32_t*)(addrExecInViewport + 0x3A + 1)));
        g_ViewportSubsysHasWidget = reinterpret_cast<FnViewportSubsysHasWidget>(ResolveRel32(addrExecInViewport + 0x4A + 5, *(int32_t*)(addrExecInViewport + 0x4A + 1)));
    }

    // Extract GConsoleManager from `mov rcx, [rip+disp32]` at addrConsoleRef
    if (addrConsoleRef) {
        g_ConsoleManagerPtr = reinterpret_cast<void**>(
            ResolveRel32(addrConsoleRef + 7, *(int32_t*)(addrConsoleRef + 3)));
    }

    // Extract GUObjectArray NumElements (+0x0F: 3B 05 disp32) and Objects (+0x24: 48 8B 05 disp32) from FWeakObjectPtr::Get
    if (addrWeakGet[0x0F] == 0x3B && addrWeakGet[0x10] == 0x05 &&
        addrWeakGet[0x24] == 0x48 && addrWeakGet[0x25] == 0x8B && addrWeakGet[0x26] == 0x05) {
        g_UObjectNumPtr    = reinterpret_cast<int32_t*>(ResolveRel32(addrWeakGet + 0x0F + 6, *(int32_t*)(addrWeakGet + 0x0F + 2)));
        g_UObjectChunksPtr = reinterpret_cast<void***>(ResolveRel32(addrWeakGet + 0x24 + 7, *(int32_t*)(addrWeakGet + 0x24 + 3)));
    }

    auto rva = [&](void* p) -> uint64_t {
        return p ? (uint64_t)((uint8_t*)p - (uint8_t*)exeMod) : 0;
    };

    LogMsg("Resolved SetScalarParameterValue:  exe+0x%llX", rva(addrSetScalar));
    LogMsg("Resolved UpdateRenderState:        exe+0x%llX", rva(addrUpdateRender));
    LogMsg("Resolved FWeakObjectPtr::IsValid:  exe+0x%llX", rva(addrWeakIsValid));
    LogMsg("Resolved FWeakObjectPtr::Get:      exe+0x%llX", rva(addrWeakGet));
    LogMsg("Resolved FName::ToString:          exe+0x%llX", rva(addrNameToString));
    LogMsg("Resolved FMemory::Free:            exe+0x%llX", rva(addrMemoryFree));
    LogMsg("Resolved GConsoleManager:          exe+0x%llX", rva(g_ConsoleManagerPtr));
    LogMsg("Resolved Prim::SetCullDistance:    exe+0x%llX", rva(addrPrimSetCull));
    LogMsg("Resolved Prim::SetCachedMaxDraw:   exe+0x%llX", rva(addrPrimCached));
    LogMsg("Resolved ISM::SetCullDistances:    exe+0x%llX", rva(addrIsmSetCull));
    LogMsg("Resolved MID::SetScalarParam:      exe+0x%llX", rva(addrMidSetScalar));
    LogMsg("Resolved Landscape::SetForcedLOD:  exe+0x%llX", rva(addrLandSetForced));
    LogMsg("Resolved Widget::IsVisible:        exe+0x%llX (Viewport: 0x%llX / 0x%llX)",
        rva(addrWidgetIsVisible), rva((void*)g_ViewportSubsysGet), rva((void*)g_ViewportSubsysHasWidget));
    LogMsg("Resolved Overlay APIs:             FText=0x%llX Lib=0x%llX Seen=0x%llX Rec=0x%llX Owned=0x%llX(off=0x%zX) Lang=0x%llX",
        rva(addrTextToString), rva(addrGetMonsterLib), rva(addrIsSeen), rva(addrIsRecruited),
        rva(addrGetOwnedCount), g_LibToAllMonstersOffset, rva(addrGetLanguage));
    LogMsg("Resolved Overlay Tables:           FMS=0x%llX MK=0x%llX POS(Name=0x%llX Lin=0x%llX Item=0x%llX Acc=0x%llX) UI(Lib=0x%llX Com=0x%llX)",
        rva(g_DtFieldMonsterStatus), rva(g_DtMonsterKind), rva(g_PosMonsterKindName),
        rva(g_PosMonsterLineageName), rva(g_PosItemName), rva(g_PosAccessoryName),
        rva(g_DtUiTextMonsterLibrary), rva(g_DtUiTextCommon));
    LogMsg("Resolved GUObjectArray Objects:    exe+0x%llX (Num: exe+0x%llX)", rva(g_UObjectChunksPtr), rva(g_UObjectNumPtr));

    // Install detours
    if (!InstallDetour(addrSetScalar, (void*)HookSetScalarParameterValue, 18, (void**)&g_OrigSetScalar)) {
        LogMsg("ERROR: Failed to hook SetScalarParameterValue!");
        return 0;
    }
    if (addrSetVector) {
        if (InstallDetour(addrSetVector, (void*)HookSetVectorParameterValue, 17, (void**)&g_OrigSetVector)) {
            LogMsg("Resolved & hooked SetVectorParameterValue: exe+0x%llX", rva(addrSetVector));
        }
    }
    if (addrGetScalar) {
        if (InstallDetour(addrGetScalar, (void*)HookGetScalarParameterValue, 15, (void**)&g_OrigGetScalar)) {
            LogMsg("Resolved & hooked GetScalarParameterValue: exe+0x%llX", rva(addrGetScalar));
        }
    }
    if (addrGetVector) {
        if (InstallDetour(addrGetVector, (void*)HookGetVectorParameterValue, 15, (void**)&g_OrigGetVector)) {
            LogMsg("Resolved & hooked GetVectorParameterValue: exe+0x%llX", rva(addrGetVector));
        }
    }
    if (!InstallDetour(addrUpdateRender, (void*)HookUpdateRenderState, 14, (void**)&g_OrigUpdateRenderState)) {
        LogMsg("ERROR: Failed to hook UpdateRenderState!");
        return 0;
    }
    if (addrPPRebuild) {
        if (InstallDetour(addrPPRebuild, (void*)HookPPRebuild, 14, (void**)&g_OrigPPRebuild)) {
            LogMsg("Resolved & hooked PostProcess Rebuild:     exe+0x%llX", rva(addrPPRebuild));
        }
    }
    if (addrPPSwapFog) {
        if (InstallDetour(addrPPSwapFog, (void*)HookPPSwapFog, 17, (void**)&g_OrigPPSwapFog)) {
            LogMsg("Resolved & hooked PostProcess SwapFog:     exe+0x%llX", rva(addrPPSwapFog));
        }
    }
    if (addrPPSetWeight) {
        if (InstallDetour(addrPPSetWeight, (void*)HookPPSetWeight, 14, (void**)&g_OrigPPSetWeight)) {
            LogMsg("Resolved & hooked PostProcess SetWeight:   exe+0x%llX", rva(addrPPSetWeight));
        }
    }
    if (addrSpawnerCheck) {
        if (InstallDetour(addrSpawnerCheck, (void*)HookSpawnerCheck, 14, (void**)&g_OrigSpawnerCheck)) {
            LogMsg("Resolved & hooked Monster SpawnerCheck:    exe+0x%llX", rva(addrSpawnerCheck));
        }
    }
    if (addrGetCameraView) {
        if (InstallDetour(addrGetCameraView, (void*)HookGetCameraView, 19, (void**)&g_OrigGetCameraView)) {
            LogMsg("Resolved & hooked Camera::GetCameraView:   exe+0x%llX", rva(addrGetCameraView));
        }
    }
    if (addrGetViewFrustum) {
        if (InstallDetour(addrGetViewFrustum, (void*)HookGetViewFrustumBounds, 17, (void**)&g_OrigGetViewFrustumBounds)) {
            LogMsg("Resolved & hooked GetViewFrustumBounds:    exe+0x%llX", rva(addrGetViewFrustum));
        }
    }
    if (addrOccHW && addrOccHZB) {
        g_ExpandOccFloatPtr = reinterpret_cast<const float*>(
            ResolveRel32(addrOccHW + 13, *reinterpret_cast<const int32_t*>(addrOccHW + 9)));
        g_HwOccResume  = addrOccHW  + 17;
        g_HzbOccResume = addrOccHZB + 17;
        if (g_ExpandOccFloatPtr &&
            InstallMidJump(addrOccHW,  (void*)OccHookHW,  17) &&
            InstallMidJump(addrOccHZB, (void*)OccHookHZB, 17)) {
            g_OccHooksInstalled.store(true, std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lock(g_StateMutex);
                SyncFastVisualFlagsLocked();
            }
            LogMsg("Resolved & hooked Surgical -Z Occlusion:   HW=exe+0x%llX HZB=exe+0x%llX (CVar=exe+0x%llX)",
                rva(addrOccHW), rva(addrOccHZB), rva((void*)g_ExpandOccFloatPtr));
        }
    }

    LogMsg("Hooks installed successfully! Ready for gameplay.");
    {
        std::string keyName = FormatMenuKeyName(GetMenuHotkey());
        LogMsg("Hotkeys: %s / L3+RB = Settings Menu  |  LB / Left Alt = Monster Info Overlay", keyName.c_str());
    }

    GuiCallbacks guiCb{ GuiGetCurrentConfig, GuiGetSavedConfig, GuiApplyConfig, GuiSaveConfig };
    InitSettingsGui(guiCb);
    StartMonsterOverlay();

    return 0;
}

// =============================================================================
// DllMain
// =============================================================================
static bool LoadRealWinHttp() {
    wchar_t sysDir[MAX_PATH] = { 0 };
    UINT len = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH - 16) return false;
    wcscat_s(sysDir, L"\\winhttp.dll");
    g_RealWinHttp = LoadLibraryW(sysDir);
    if (!g_RealWinHttp) return false;

    for (int i = 0; i < 92; ++i) {
        g_OrigProcs[i] = GetProcAddress(g_RealWinHttp, kWinHttpExports[i]);
    }
    return true;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_SelfModule = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);

        if (!LoadRealWinHttp()) {
            return FALSE;
        }

        // Only activate inside DragonQuestMonsters4-Win64-Shipping.exe
        wchar_t exePath[MAX_PATH] = { 0 };
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        if (!wcsstr(exePath, L"DragonQuestMonsters4")) {
            return TRUE;
        }

        // Resolve DLL directory for INI and Log
        GetModuleFileNameW(hinstDLL, g_DllDir, MAX_PATH);
        wchar_t* slash = wcsrchr(g_DllDir, L'\\');
        if (slash) *(slash + 1) = L'\0';
        swprintf_s(g_IniPath, L"%sDQM4FlatWorld.ini", g_DllDir);
        swprintf_s(g_LogPath, L"%sDQM4FlatWorld.log", g_DllDir);

        HANDLE hThread = CreateThread(nullptr, 0, ModWorkerThread, nullptr, 0, nullptr);
        if (hThread) CloseHandle(hThread);
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        g_OccHookActive = 0;
        ShutdownRenderHook();
        ShutdownMonsterOverlay();
        ShutdownSettingsWindow();
        if (g_LogFile) {
            fclose(g_LogFile);
            g_LogFile = nullptr;
        }
        if (g_RealWinHttp) {
            FreeLibrary(g_RealWinHttp);
            g_RealWinHttp = nullptr;
        }
    }
    return TRUE;
}
