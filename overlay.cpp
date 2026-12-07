#define WIN32_LEAN_AND_MEAN
#include "overlay.h"
#include "render_hook.h"
#include "third_party/imgui/imgui.h"
#include <cmath>
#include <cstring>
#include <cstdio>
#include <algorithm>
#include <unordered_map>
#include <mutex>
#include <atomic>

namespace {

static std::atomic<bool>      g_OverlayActiveFast{ false };
static std::atomic<bool>      g_FieldAllowed{ false };
static std::atomic<ULONGLONG> g_LastFieldHeartbeat{ 0 };
static std::atomic<int32_t>   g_OverlayLang{ 1 }; // Default EN until Game Thread reports GetLanguage()
static std::mutex             g_LabelMutex;
static OverlayOfficialLabels  g_OfficialLabels;

struct OverlayLocalizedStrings {
    const wchar_t* levelFallback;
    const wchar_t* rankFallback;
    const char*    sizeSmall;
    const char*    sizeLarge;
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
    // Note: status symbols (check/dot/star) are drawn vectorially via ImDrawList so they never fail on SteamOS/Linux fonts!
    static const OverlayLocalizedStrings kLangs[9] = {
        // 0: JA-JP
        { L"Lv.", L"\u30E9\u30F3\u30AF", "S", "L", L"\u4EF2\u9593\u6E08", L"\u78BA\u8A8D\u6E08", L"\u672A\u767A\u898B", L"\u901A\u5E38", L"\u30EC\u30A2", L": ", L"\u30E2\u30F3\u30B9\u30BF\u30FC", L"\u4E0D\u660E" },
        // 1: EN-GB
        { L"Lv.", L"Rank", "S", "L", L"Recruited", L"Seen", L"New", L"Common", L"Rare", L": ", L"Monster", L"Unknown" },
        // 2: FR-FR
        { L"Niv.", L"Rang", "P", "G", L"Recrut\u00E9", L"Vu", L"Nouveau", L"Habituel", L"Rare", L" : ", L"Monstre", L"Inconnu" },
        // 3: IT-IT
        { L"Lv.", L"Rango", "P", "G", L"Reclutato", L"Visto", L"Nuovo", L"Comune", L"Raro", L": ", L"Mostro", L"Sconosciuto" },
        // 4: DE-DE
        { L"Lv.", L"Rang", "K", "G", L"Rekrutiert", L"Gesehen", L"Neu", L"Normal", L"Selten", L": ", L"Monster", L"Unbekannt" },
        // 5: ES-ES
        { L"Nv.", L"Rango", "P", "G", L"Reclutado", L"Visto", L"Nuevo", L"Com\u00FAn", L"Raro", L": ", L"Monstruo", L"Desconocido" },
        // 6: ZH-TW
        { L"Lv.", L"\u4F4D\u968E", "S", "L", L"\u5DF2\u62DB\u52DF", L"\u5DF2\u9047\u898B", L"\u65B0\u767C\u73FE", L"\u666E\u901A", L"\u7A00\u6709", L": ", L"\u602A\u7269", L"\u672A\u77E5" },
        // 7: ZH-CN
        { L"Lv.", L"\u4F4D\u9636", "S", "L", L"\u5DF2\u62DB\u52DF", L"\u5DF2\u9047\u89C1", L"\u65B0\u53D1\u73B0", L"\u666E\u901A", L"\u7A00\u6709", L": ", L"\u602A\u7269", L"\u672A\u77E5" },
        // 8: KO-KR
        { L"Lv.", L"\uB7AD\uD06C", "S", "L", L"\uB3D9\uB8CC", L"\uBC1C\uACAC", L"\uC2E0\uADDC", L"\uC77C\uBC18", L"\uB808\uC5B4", L": ", L"\uBAAC\uC2A4\uD130", L"\uBBF8\uC0C1" },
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

// Render-thread local state
static bool g_PrevTrigger = false;
static bool g_ToggleState = false;
static bool g_WasVisible  = false;

struct SmoothCardPos {
    float x = 0.0f;
    float y = 0.0f;
    ULONGLONG lastSeenMs = 0;
};
static std::unordered_map<uint64_t, SmoothCardPos> g_SmoothMap;

static std::string WideToUtf8(const std::wstring& ws) {
    if (ws.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), &out[0], needed, nullptr, nullptr);
    return out;
}

static bool IsGameWindowFocused(HWND gameHwnd) {
    if (!gameHwnd || !IsWindowVisible(gameHwnd) || IsIconic(gameHwnd)) return false;
    HWND fg = GetForegroundWindow();
    if (!fg) return true; // In Proton/Gamescope GetForegroundWindow can occasionally be null while focused
    if (fg == gameHwnd) return true;
    DWORD fgPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    return fgPid == GetCurrentProcessId();
}

// UE5 Camera World-to-Screen projection (supports 16:9, 16:10 Steam Deck, 21:9, and 32:9 Ultrawide!)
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
    if (xCam <= 25.0) return false;

    const double yCam = dx * rgtX + dy * rgtY + dz * rgtZ;
    const double zCam = dx * upX  + dy * upY  + dz * upZ;

    double fovDeg = cam.fovDeg;
    if (fovDeg < 20.0 || fovDeg > 160.0) fovDeg = 64.0;
    const double tanHalfFov = std::tan(fovDeg * 0.5 * kDeg2Rad);
    if (tanHalfFov <= 0.001) return false;

    const double focal = (static_cast<double>(viewW) * 0.5) / tanHalfFov;
    outX = static_cast<float>(viewW * 0.5 + (yCam / xCam) * focal);
    outY = static_cast<float>(viewH * 0.5 - (zCam / xCam) * focal);

    return (outX > -180.0f && outX < viewW + 180.0f && outY > -280.0f && outY < viewH + 140.0f);
}

static inline ImU32 ColF(float r, float g, float b, float a = 1.0f) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, a));
}

static const char* GetRankLetter(int32_t rank) {
    static const char* kRanks[9] = { "G", "F", "E", "D", "C", "B", "A", "S", "X" };
    if (rank >= 0 && rank < 9) return kRanks[rank];
    return "?";
}

static ImU32 GetRankColor(int32_t rank) {
    switch (rank) {
    case 0: return ColF(0.76f, 0.49f, 0.24f, 1.0f); // G - Bronze
    case 1: return ColF(0.80f, 0.56f, 0.28f, 1.0f); // F - Copper
    case 2: return ColF(0.68f, 0.72f, 0.78f, 1.0f); // E - Pewter
    case 3: return ColF(0.78f, 0.83f, 0.90f, 1.0f); // D - Silver
    case 4: return ColF(0.42f, 0.76f, 0.95f, 1.0f); // C - Sky Silver
    case 5: return ColF(0.95f, 0.76f, 0.24f, 1.0f); // B - Gold
    case 6: return ColF(0.98f, 0.62f, 0.18f, 1.0f); // A - Deep Gold
    case 7: return ColF(0.96f, 0.32f, 0.42f, 1.0f); // S - Crimson Gold
    case 8: return ColF(0.78f, 0.42f, 0.98f, 1.0f); // X - Prismatic Violet
    default: return ColF(0.70f, 0.70f, 0.75f, 1.0f);
    }
}

static ImU32 GetLineageColor(int32_t lineage) {
    switch (lineage) {
    case 0: return ColF(0.18f, 0.56f, 0.92f, 1.0f); // Slime - Blue
    case 1: return ColF(0.80f, 0.25f, 0.24f, 1.0f); // Dragon - Crimson
    case 2: return ColF(0.24f, 0.66f, 0.34f, 1.0f); // Nature - Forest Green
    case 3: return ColF(0.72f, 0.44f, 0.18f, 1.0f); // Beast - Warm Brown
    case 4: return ColF(0.46f, 0.52f, 0.60f, 1.0f); // Material - Steel
    case 5: return ColF(0.56f, 0.24f, 0.74f, 1.0f); // Demon - Purple
    case 6: return ColF(0.34f, 0.28f, 0.56f, 1.0f); // Undead - Indigo
    case 7: return ColF(0.82f, 0.64f, 0.16f, 1.0f); // ??? - Royal Gold
    default: return ColF(0.42f, 0.46f, 0.54f, 1.0f);
    }
}

// Crisp vector icons for status & rare star (zero dependence on Unicode font coverage on Linux/SteamOS!)
static void DrawVectorCheck(ImDrawList* dl, float cx, float cy, float sz, ImU32 col) {
    const float r = sz * 0.42f;
    ImVec2 p1(cx - r * 0.85f, cy + r * 0.05f);
    ImVec2 p2(cx - r * 0.18f, cy + r * 0.72f);
    ImVec2 p3(cx + r * 0.95f, cy - r * 0.70f);
    dl->AddLine(p1, p2, col, (std::max)(1.5f, sz * 0.19f));
    dl->AddLine(p2, p3, col, (std::max)(1.5f, sz * 0.19f));
}

static void DrawVectorStar(ImDrawList* dl, float cx, float cy, float outerR, ImU32 col) {
    const float innerR = outerR * 0.44f;
    ImVec2 pts[10];
    constexpr float kPi = 3.14159265f;
    for (int i = 0; i < 10; ++i) {
        float ang = -kPi * 0.5f + i * (kPi / 5.0f);
        float rad = (i % 2 == 0) ? outerR : innerR;
        pts[i] = ImVec2(cx + std::cosf(ang) * rad, cy + std::sinf(ang) * rad);
    }
    // Star is concave, draw 5 triangles from center to each outer/inner pair (100% convex!)
    ImVec2 center(cx, cy);
    for (int i = 0; i < 10; ++i) {
        dl->AddTriangleFilled(center, pts[i], pts[(i + 1) % 10], col);
    }
}

static void DrawStatusSymbol(ImDrawList* dl, float cx, float cy, float sz, bool recruited, bool seen, ImU32 col) {
    if (recruited) {
        DrawVectorCheck(dl, cx, cy, sz, col);
    } else if (seen) {
        dl->AddCircleFilled(ImVec2(cx, cy), sz * 0.34f, col, 14);
    } else {
        DrawVectorStar(dl, cx, cy, sz * 0.48f, col);
    }
}

static void DrawFamilyIcon(ImDrawList* dl, float x, float y, float sz, int32_t lineage) {
    const ImU32 tileCol = GetLineageColor(lineage);
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + sz, y + sz), tileCol, sz * 0.22f);

    const ImU32 fg = ColF(1.0f, 1.0f, 1.0f, 0.96f);
    const float cx = x + sz * 0.5f;
    const float cy = y + sz * 0.5f;
    const float r  = sz * 0.28f;

    switch (lineage) {
    case 0: { // Slime silhouette (teardrop)
        dl->AddEllipseFilled(ImVec2(cx, cy + r * 0.35f), ImVec2(r * 1.05f, r * 0.78f), fg, 0.0f, 16);
        dl->AddEllipseFilled(ImVec2(cx, cy - r * 0.55f), ImVec2(r * 0.28f, r * 0.45f), fg, 0.0f, 12);
        break;
    }
    case 1: { // Dragon (bold diamond fang/wing)
        dl->AddLine(ImVec2(cx - r, cy - r * 0.7f), ImVec2(cx, cy + r * 0.9f), fg, sz * 0.13f);
        dl->AddLine(ImVec2(cx + r, cy - r * 0.7f), ImVec2(cx, cy + r * 0.9f), fg, sz * 0.13f);
        dl->AddLine(ImVec2(cx - r * 0.8f, cy - r * 0.1f), ImVec2(cx + r * 0.8f, cy - r * 0.1f), fg, sz * 0.11f);
        break;
    }
    case 2: { // Nature (leaf)
        dl->AddEllipseFilled(ImVec2(cx, cy - r * 0.1f), ImVec2(r * 0.85f, r * 0.65f), fg, 0.0f, 16);
        dl->AddLine(ImVec2(cx - r * 0.8f, cy + r * 0.9f), ImVec2(cx + r * 0.5f, cy - r * 0.6f), fg, sz * 0.11f);
        break;
    }
    case 3: { // Beast (paw pad + 3 toes)
        dl->AddEllipseFilled(ImVec2(cx, cy + r * 0.45f), ImVec2(r * 0.78f, r * 0.58f), fg, 0.0f, 14);
        dl->AddEllipseFilled(ImVec2(cx - r * 0.75f, cy - r * 0.35f), ImVec2(r * 0.28f, r * 0.34f), fg, 0.0f, 12);
        dl->AddEllipseFilled(ImVec2(cx, cy - r * 0.70f), ImVec2(r * 0.28f, r * 0.36f), fg, 0.0f, 12);
        dl->AddEllipseFilled(ImVec2(cx + r * 0.75f, cy - r * 0.35f), ImVec2(r * 0.28f, r * 0.34f), fg, 0.0f, 12);
        break;
    }
    case 4: { // Material (cube / gear block)
        dl->AddRectFilled(ImVec2(cx - r * 0.8f, cy - r * 0.8f), ImVec2(cx + r * 0.8f, cy + r * 0.8f), fg);
        dl->AddCircleFilled(ImVec2(cx, cy), r * 0.32f, tileCol, 12);
        break;
    }
    case 5: { // Demon (horns + face)
        dl->AddEllipseFilled(ImVec2(cx, cy + r * 0.25f), ImVec2(r * 0.75f, r * 0.65f), fg, 0.0f, 14);
        dl->AddLine(ImVec2(cx - r * 0.5f, cy - r * 0.2f), ImVec2(cx - r * 1.0f, cy - r * 0.95f), fg, sz * 0.13f);
        dl->AddLine(ImVec2(cx + r * 0.5f, cy - r * 0.2f), ImVec2(cx + r * 1.0f, cy - r * 0.95f), fg, sz * 0.13f);
        break;
    }
    case 6: { // Undead (skull)
        dl->AddEllipseFilled(ImVec2(cx, cy - r * 0.15f), ImVec2(r * 0.85f, r * 0.72f), fg, 0.0f, 16);
        dl->AddRectFilled(ImVec2(cx - r * 0.48f, cy + r * 0.35f), ImVec2(cx + r * 0.48f, cy + r * 0.95f), fg);
        dl->AddEllipseFilled(ImVec2(cx - r * 0.32f, cy - r * 0.15f), ImVec2(r * 0.20f, r * 0.22f), tileCol, 0.0f, 10);
        dl->AddEllipseFilled(ImVec2(cx + r * 0.32f, cy - r * 0.15f), ImVec2(r * 0.20f, r * 0.22f), tileCol, 0.0f, 10);
        break;
    }
    default: { // ??? (bold star / cross)
        dl->AddLine(ImVec2(cx - r, cy), ImVec2(cx + r, cy), fg, sz * 0.14f);
        dl->AddLine(ImVec2(cx, cy - r), ImVec2(cx, cy + r), fg, sz * 0.14f);
        dl->AddLine(ImVec2(cx - r * 0.65f, cy - r * 0.65f), ImVec2(cx + r * 0.65f, cy + r * 0.65f), fg, sz * 0.10f);
        dl->AddLine(ImVec2(cx + r * 0.65f, cy - r * 0.65f), ImVec2(cx - r * 0.65f, cy + r * 0.65f), fg, sz * 0.10f);
        break;
    }
    }
}

static void DrawCenteredText(ImDrawList* dl, ImFont* font, float fontSize, float x, float y, float w, float h, ImU32 col, const char* txt) {
    ImVec2 sz = font->CalcTextSizeA(fontSize, 2000.0f, 0.0f, txt);
    const float tx = std::roundf(x + (w - sz.x) * 0.5f);
    const float ty = std::roundf(y + (h - sz.y) * 0.5f);
    dl->AddText(font, fontSize, ImVec2(tx, ty), col, txt);
}

static void DrawOwnedCountPill(
    ImDrawList* dl, ImFont* boldFont, float badgeFontSz,
    float x, float y, float w, float h, float sc,
    int32_t ownedCount, const std::string& cntTxt)
{
    const bool hasAny = (ownedCount > 0);
    const ImU32 bgCol = hasAny ? ColF(0.12f, 0.34f, 0.30f, 0.94f) : ColF(0.16f, 0.18f, 0.24f, 0.88f);
    const ImU32 bdCol = hasAny ? ColF(0.32f, 0.82f, 0.66f, 0.78f) : ColF(0.45f, 0.50f, 0.60f, 0.45f);
    const ImU32 fgCol = hasAny ? ColF(0.95f, 1.00f, 0.98f, 1.00f) : ColF(0.68f, 0.72f, 0.80f, 0.92f);

    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), bgCol, 4.0f * sc);
    dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), bdCol, 4.0f * sc, 0, 0.9f * sc);

    // Crisp storage chest / monster-box vector icon
    const float boxSz = 10.0f * sc;
    const float bx    = x + 4.5f * sc;
    const float by    = y + (h - boxSz) * 0.5f;
    const float lidH  = boxSz * 0.28f;
    const float bodyT = by + lidH + boxSz * 0.09f;
    dl->AddRectFilled(ImVec2(bx, by + boxSz * 0.04f), ImVec2(bx + boxSz, by + boxSz * 0.04f + lidH), fgCol, boxSz * 0.12f);
    dl->AddRectFilled(ImVec2(bx + boxSz * 0.07f, bodyT), ImVec2(bx + boxSz * 0.93f, by + boxSz * 0.96f), fgCol, boxSz * 0.12f);
    const float bcx = bx + boxSz * 0.50f;
    dl->AddRectFilled(ImVec2(bcx - boxSz * 0.16f, bodyT + boxSz * 0.12f), ImVec2(bcx + boxSz * 0.16f, bodyT + boxSz * 0.29f), bgCol, boxSz * 0.06f);

    DrawCenteredText(dl, boldFont, badgeFontSz, bx + boxSz + 1.5f * sc, y, (x + w - 2.5f * sc) - (bx + boxSz + 1.5f * sc), h, fgCol, cntTxt.c_str());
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
    std::string titleUtf8;
    std::string famUtf8;
    std::string ownUtf8;
    std::string stUtf8;
    std::string normDropUtf8;
    std::string rareDropUtf8;
    float titleW = 0.0f;
    float ownW = 0.0f;
    float stW = 0.0f;
};

} // namespace

void StartMonsterOverlay() {
    // No separate thread needed: rendered synchronously inside the game's DXGI Present via Dear ImGui!
}

void ShutdownMonsterOverlay() {
    g_OverlayActiveFast.store(false, std::memory_order_relaxed);
    g_SmoothMap.clear();
}

void UpdateOverlayConfig(const ModConfig& cfg) {
    std::lock_guard<std::mutex> lk(g_CfgMutex);
    g_OvlEnabled     = cfg.OverlayEnabled;
    g_OvlTriggerMode = cfg.OverlayTriggerMode;
    g_OvlShowLoot    = cfg.OverlayShowLoot;
    g_OvlCompact     = cfg.OverlayCompactMode;
    g_OvlMaxDistCm   = cfg.OverlayMaxDistance * 100.0f;
    g_OvlScale       = cfg.OverlayScale;
}

void SetOverlayFieldAllowed(bool allowed) {
    g_FieldAllowed.store(allowed, std::memory_order_relaxed);
    g_LastFieldHeartbeat.store(GetTickCount64(), std::memory_order_relaxed);
}

void SetOverlayLanguage(int32_t langId, const OverlayOfficialLabels& officialLabels) {
    g_OverlayLang.store((langId >= 0 && langId < 9) ? langId : 1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lk(g_LabelMutex);
    g_OfficialLabels = officialLabels;
}

bool IsMonsterOverlayActive() {
    return g_OverlayActiveFast.load(std::memory_order_relaxed);
}

void PublishOverlayFrame(const OverlayCamera& cam, std::vector<OverlayMonsterInfo>&& monsters) {
    std::lock_guard<std::mutex> lk(g_DataMutex);
    g_Camera = cam;
    g_Monsters = std::move(monsters);
}

bool UpdateOverlayTriggerState(bool triggerPressed, HWND gameHwnd) {
    bool enabled = true;
    int  trigMode = 0;
    {
        std::lock_guard<std::mutex> lk(g_CfgMutex);
        enabled  = g_OvlEnabled;
        trigMode = g_OvlTriggerMode;
    }

    const ULONGLONG now = GetTickCount64();
    const bool fieldOk = g_FieldAllowed.load(std::memory_order_relaxed) &&
        ((now - g_LastFieldHeartbeat.load(std::memory_order_relaxed)) < 600);
    const bool focused = IsGameWindowFocused(gameHwnd);
    const bool trigNow = enabled && focused && triggerPressed;

    if (fieldOk && trigMode == 1 && trigNow && !g_PrevTrigger) {
        g_ToggleState = !g_ToggleState;
    }
    g_PrevTrigger = trigNow;

    bool wantShow = false;
    if (enabled && focused && fieldOk) {
        if (trigMode == 0)      wantShow = trigNow;
        else if (trigMode == 1) wantShow = g_ToggleState;
        else                    wantShow = true;
    }

    g_OverlayActiveFast.store(wantShow, std::memory_order_relaxed);
    if (!wantShow && g_WasVisible) {
        g_SmoothMap.clear();
        g_WasVisible = false;
    }
    return wantShow;
}

void RenderMonsterOverlayImGui(ImDrawList* dl, float viewW, float viewH, float dtSec) {
    if (!dl || viewW < 200.0f || viewH < 200.0f) return;

    ImFont* regFont  = GetModFontRegular();
    ImFont* boldFont = GetModFontBold();
    if (!regFont) regFont = ImGui::GetFont();
    if (!boldFont) boldFont = regFont;
    if (!regFont) return;

    bool showLoot = true, compact = false;
    float maxDistCm = 4000.0f, uiScale = 1.0f;
    {
        std::lock_guard<std::mutex> lk(g_CfgMutex);
        showLoot  = g_OvlShowLoot;
        compact   = g_OvlCompact;
        maxDistCm = g_OvlMaxDistCm;
        uiScale   = g_OvlScale;
    }

    OverlayCamera cam;
    std::vector<OverlayMonsterInfo> monsters;
    {
        std::lock_guard<std::mutex> lk(g_DataMutex);
        cam = g_Camera;
        monsters = g_Monsters;
    }
    if (!cam.valid || monsters.empty()) return;

    g_WasVisible = true;
    const ULONGLONG now = GetTickCount64();

    // Scale gently with screen height so cards stay crisp on Steam Deck (800p), 1080p, 1440p, and 4K
    const float sc = uiScale * (std::min)((std::max)(viewH / 1080.0f, 0.85f), 1.65f);
    const float titleFontSz = 15.0f * sc;
    const float subFontSz   = 13.0f * sc;
    const float badgeFontSz = 12.0f * sc;
    const float lootFontSz  = 12.5f * sc;

    auto measureW = [](ImFont* f, float sz, const std::string& s) -> float {
        if (s.empty()) return 0.0f;
        return f->CalcTextSizeA(sz, 2000.0f, 0.0f, s.c_str()).x;
    };

    // Project visible monsters within maxDistCm
    std::vector<ProjectedCard> cards;
    cards.reserve(monsters.size());
    for (const auto& m : monsters) {
        float sx = 0.0f, sy = 0.0f, distCm = 0.0f;
        if (!ProjectWorldToScreen(cam, m.worldX, m.worldY, m.worldZ, viewW, viewH, sx, sy, distCm)) {
            continue;
        }
        if (distCm > maxDistCm) continue;
        ProjectedCard pc;
        pc.info   = m;
        pc.sx     = sx;
        pc.sy     = sy;
        pc.distCm = distCm;
        cards.push_back(std::move(pc));
    }
    if (cards.empty()) return;

    std::sort(cards.begin(), cards.end(), [](const ProjectedCard& a, const ProjectedCard& b) {
        return a.distCm < b.distCm;
    });
    if (cards.size() > 24) cards.resize(24);

    // Active game language + official game UIText labels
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
    const std::string  rankLblUtf8 = WideToUtf8(rankLabel);
    const std::string  dropPrefUtf8 = WideToUtf8(dropLabel + loc.colonSep);
    const std::string  rarePrefUtf8 = WideToUtf8(rareLabel + loc.colonSep);
    const float rankLblW = measureW(regFont, subFontSz, rankLblUtf8);

    const float padX   = 9.0f * sc;
    const float padY   = 6.0f * sc;
    const float gap    = 5.0f * sc;
    const float sizeW  = 18.0f * sc;
    const float sizeH  = 16.5f * sc;
    const float rankW  = 20.0f * sc;
    const float iconSz = 16.0f * sc;
    const float starW  = 11.0f * sc;

    for (auto& c : cards) {
        wchar_t lvNumBuf[24];
        swprintf_s(lvNumBuf, L"%d ", c.info.level > 0 ? c.info.level : 1);
        std::wstring titleW = lvLabel + (curLang == 2 ? L" " : L"") + lvNumBuf + (c.info.name.empty() ? loc.unknownName : c.info.name);
        c.titleUtf8 = WideToUtf8(titleW);
        c.titleW    = measureW(boldFont, titleFontSz, c.titleUtf8);

        char ownBuf[20];
        snprintf(ownBuf, sizeof(ownBuf), "\xC3\x97%d", c.info.ownedCount > 0 ? c.info.ownedCount : 0);
        c.ownUtf8 = ownBuf;
        c.ownW    = 4.5f * sc + 10.0f * sc + 2.0f * sc + measureW(boldFont, badgeFontSz, c.ownUtf8) + 5.5f * sc;

        if (compact) {
            const float statusDotW = 14.0f * sc;
            c.w = padX * 2.0f + iconSz + gap + c.titleW + gap + sizeW + gap + rankW + gap + c.ownW + gap + statusDotW;
            c.h = 26.0f * sc;
        } else {
            const wchar_t* stTxt = c.info.recruited ? loc.recruited : (c.info.seen ? loc.seen : loc.unseen);
            c.stUtf8 = WideToUtf8(stTxt);
            c.stW    = 6.0f * sc + 10.0f * sc + 4.0f * sc + measureW(boldFont, badgeFontSz, c.stUtf8) + 6.0f * sc;
            float row1W = c.titleW + gap + sizeW + gap * 1.6f + c.stW;

            c.famUtf8 = WideToUtf8(c.info.lineageName.empty() ? loc.unknownFamily : c.info.lineageName);
            float row2W = iconSz + gap + measureW(regFont, subFontSz, c.famUtf8) + gap * 1.8f + c.ownW + gap * 1.6f + rankLblW + 4.0f * sc + rankW + 4.0f * sc;

            float row3W = 0.0f;
            bool hasLootRow = showLoot && c.info.recruited && (!c.info.normalDrop.empty() || !c.info.rareDrop.empty());
            int lootLines = 0;
            if (hasLootRow) {
                if (!c.info.normalDrop.empty()) {
                    c.normDropUtf8 = dropPrefUtf8 + WideToUtf8(c.info.normalDrop);
                    row3W = (std::max)(row3W, measureW(regFont, lootFontSz, c.normDropUtf8));
                    ++lootLines;
                }
                if (!c.info.rareDrop.empty()) {
                    c.rareDropUtf8 = rarePrefUtf8 + WideToUtf8(c.info.rareDrop);
                    row3W = (std::max)(row3W, starW + 3.0f * sc + measureW(regFont, lootFontSz, c.rareDropUtf8));
                    ++lootLines;
                }
            }
            c.w = padX * 2.0f + (std::max)({ row1W, row2W, row3W });
            c.h = padY * 2.0f + 19.5f * sc + 18.5f * sc + (lootLines > 0 ? (6.5f * sc + lootLines * 15.5f * sc) : 0.0f);
        }

        c.left = c.sx - c.w * 0.5f;
        c.top  = c.sy - c.h - 10.0f * sc;
        if (c.left < 6.0f) c.left = 6.0f;
        if (c.left + c.w > viewW - 6.0f) c.left = viewW - 6.0f - c.w;
        if (c.top < 6.0f) c.top = 6.0f;
        if (c.top + c.h > viewH - 6.0f) c.top = viewH - 6.0f - c.h;
    }

    // Gentle deterministic overlap resolution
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

    // Adaptive screen-space smoothing + micro-deadzone + integer pixel snapping
    for (auto& c : cards) {
        if (c.info.actorKey != 0) {
            auto it = g_SmoothMap.find(c.info.actorKey);
            if (it == g_SmoothMap.end() || (now - it->second.lastSeenMs) > 350) {
                g_SmoothMap[c.info.actorKey] = { c.left, c.top, now };
            } else {
                auto& sm = it->second;
                const float dx = c.left - sm.x;
                const float dy = c.top  - sm.y;
                const float dist = std::hypotf(dx, dy);
                if (dist >= 0.65f) {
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

    if (g_SmoothMap.size() > 64) {
        for (auto it = g_SmoothMap.begin(); it != g_SmoothMap.end(); ) {
            if ((now - it->second.lastSeenMs) > 1000) it = g_SmoothMap.erase(it);
            else ++it;
        }
    }

    // Painter's order: draw farthest first so nearest cards cleanly overlap on top
    std::reverse(cards.begin(), cards.end());

    const ImU32 cardBg    = ColF(0.07f, 0.08f, 0.12f, 0.87f);
    const ImU32 colWhite  = ColF(0.98f, 0.99f, 1.00f, 1.00f);
    const ImU32 colDark   = ColF(0.08f, 0.08f, 0.10f, 1.00f);
    const ImU32 colSub    = ColF(0.84f, 0.87f, 0.93f, 1.00f);
    const ImU32 colMuted  = ColF(0.70f, 0.74f, 0.82f, 1.00f);
    const ImU32 colDrop   = ColF(0.90f, 0.93f, 0.97f, 1.00f);
    const ImU32 colRare   = ColF(0.99f, 0.84f, 0.36f, 1.00f);
    const ImU32 colDiv    = ColF(1.00f, 1.00f, 1.00f, 0.16f);

    for (const auto& c : cards) {
        const float x = c.left;
        const float y = c.top;
        const float r = 7.0f * sc;

        const ImU32 borderCol = c.info.recruited
            ? ColF(0.28f, 0.80f, 0.52f, 0.88f)   // Emerald green (Recruited)
            : (c.info.seen
                ? ColF(0.38f, 0.68f, 0.96f, 0.84f) // Sky blue (Seen)
                : ColF(0.96f, 0.64f, 0.24f, 0.92f)); // Warm gold/orange (New!)

        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + c.w, y + c.h), cardBg, r);
        dl->AddRect(ImVec2(x, y), ImVec2(x + c.w, y + c.h), borderCol, r, 0, 1.35f * sc);

        const char* szTxt = (c.info.size == 1) ? loc.sizeLarge : loc.sizeSmall;
        const ImU32 szBg  = (c.info.size == 1) ? ColF(0.92f, 0.48f, 0.14f, 1.0f) : ColF(0.36f, 0.48f, 0.98f, 1.0f);
        const char* rkTxt = GetRankLetter(c.info.rank);
        const ImU32 rkBg  = GetRankColor(c.info.rank);

        if (compact) {
            float cx = x + padX;
            const float midY = y + (c.h - iconSz) * 0.5f;
            DrawFamilyIcon(dl, cx, midY, iconSz, c.info.lineage);
            cx += iconSz + gap;

            const float titleTy = std::roundf(y + (c.h - titleFontSz) * 0.5f);
            dl->AddText(boldFont, titleFontSz, ImVec2(cx, titleTy), colWhite, c.titleUtf8.c_str());
            cx += c.titleW + gap;

            const float pillY = y + (c.h - sizeH) * 0.5f;
            dl->AddRectFilled(ImVec2(cx, pillY), ImVec2(cx + sizeW, pillY + sizeH), szBg, 4.0f * sc);
            DrawCenteredText(dl, boldFont, badgeFontSz, cx, pillY, sizeW, sizeH, colWhite, szTxt);
            cx += sizeW + gap;

            dl->AddRectFilled(ImVec2(cx, pillY), ImVec2(cx + rankW, pillY + sizeH), rkBg, 4.0f * sc);
            DrawCenteredText(dl, boldFont, badgeFontSz, cx, pillY, rankW, sizeH, colDark, rkTxt);
            cx += rankW + gap;

            DrawOwnedCountPill(dl, boldFont, badgeFontSz, cx, pillY, c.ownW, sizeH, sc, c.info.ownedCount, c.ownUtf8);
            cx += c.ownW + gap;

            DrawStatusSymbol(dl, cx + 6.5f * sc, y + c.h * 0.5f, 12.0f * sc, c.info.recruited, c.info.seen, borderCol);
        } else {
            // Row 1: Lv.X Name [S/L or P/G]     [Status Pill]
            float ry = y + padY;
            float cx = x + padX;
            dl->AddText(boldFont, titleFontSz, ImVec2(cx, ry + 0.5f * sc), colWhite, c.titleUtf8.c_str());
            cx += c.titleW + gap;

            dl->AddRectFilled(ImVec2(cx, ry + 0.5f * sc), ImVec2(cx + sizeW, ry + 0.5f * sc + sizeH), szBg, 4.0f * sc);
            DrawCenteredText(dl, boldFont, badgeFontSz, cx, ry + 0.5f * sc, sizeW, sizeH, colWhite, szTxt);

            // Right-aligned status pill with crisp vector icon
            const float stX = x + c.w - padX - c.stW;
            const float stY = ry + 0.5f * sc;
            const ImU32 stBg = c.info.recruited
                ? ColF(0.14f, 0.44f, 0.28f, 0.95f)
                : (c.info.seen ? ColF(0.16f, 0.34f, 0.56f, 0.95f) : ColF(0.58f, 0.32f, 0.10f, 0.95f));
            dl->AddRectFilled(ImVec2(stX, stY), ImVec2(stX + c.stW, stY + sizeH), stBg, 4.0f * sc);
            DrawStatusSymbol(dl, stX + 10.5f * sc, stY + sizeH * 0.5f, 9.5f * sc, c.info.recruited, c.info.seen, colWhite);
            const float stTxtY = std::roundf(stY + (sizeH - badgeFontSz) * 0.5f);
            dl->AddText(boldFont, badgeFontSz, ImVec2(stX + 18.5f * sc, stTxtY), colWhite, c.stUtf8.c_str());

            // Row 2: [Family Icon] FamilyName     [box xN]   Rank [G..X]
            ry += 20.5f * sc;
            cx = x + padX;
            DrawFamilyIcon(dl, cx, ry, iconSz, c.info.lineage);
            cx += iconSz + gap;

            const float rkPillLeft = x + c.w - padX - rankW;
            const float rkLblLeft  = rkPillLeft - 4.0f * sc - rankLblW;
            const float ownLeft    = rkLblLeft - gap * 1.6f - c.ownW;

            const float subTxtY = std::roundf(ry + (sizeH - subFontSz) * 0.5f);
            dl->AddText(regFont, subFontSz, ImVec2(cx, subTxtY), colSub, c.famUtf8.c_str());

            DrawOwnedCountPill(dl, boldFont, badgeFontSz, ownLeft, ry, c.ownW, sizeH, sc, c.info.ownedCount, c.ownUtf8);

            dl->AddText(regFont, subFontSz, ImVec2(rkLblLeft, subTxtY), colMuted, rankLblUtf8.c_str());
            dl->AddRectFilled(ImVec2(rkPillLeft, ry), ImVec2(rkPillLeft + rankW, ry + sizeH), rkBg, 4.0f * sc);
            DrawCenteredText(dl, boldFont, badgeFontSz, rkPillLeft, ry, rankW, sizeH, colDark, rkTxt);

            // Row 3: Common & Rare drops (recruited only!)
            if (!c.normDropUtf8.empty() || !c.rareDropUtf8.empty()) {
                ry += 19.5f * sc;
                dl->AddLine(ImVec2(x + padX, ry), ImVec2(x + c.w - padX, ry), colDiv, 1.0f);
                ry += 3.5f * sc;

                if (!c.normDropUtf8.empty()) {
                    dl->AddText(regFont, lootFontSz, ImVec2(x + padX, ry), colDrop, c.normDropUtf8.c_str());
                    ry += 15.5f * sc;
                }
                if (!c.rareDropUtf8.empty()) {
                    DrawVectorStar(dl, x + padX + starW * 0.45f, ry + lootFontSz * 0.52f, 4.8f * sc, colRare);
                    dl->AddText(regFont, lootFontSz, ImVec2(x + padX + starW + 2.0f * sc, ry), colRare, c.rareDropUtf8.c_str());
                }
            }
        }
    }
}
