#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include "gui.h"

struct ImDrawList;

struct OverlayCamera {
    double x = 0.0, y = 0.0, z = 0.0;
    double pitch = 0.0, yaw = 0.0, roll = 0.0;
    float  fovDeg = 64.0f;
    bool   valid = false;
};

struct OverlayMonsterInfo {
    uint64_t actorKey = 0;  // Stable per-monster key for smooth screen-space tracking
    double  worldX = 0.0, worldY = 0.0, worldZ = 0.0;
    int32_t kindId = -1;
    int32_t level = 0;
    int32_t size = 0;       // 0 = S (Small), 1 = L (Large)
    int32_t lineage = 0;    // 0..7
    int32_t rank = 0;       // 0..8 (G, F, E, D, C, B, A, S, X)
    bool    seen = false;
    bool    recruited = false;
    int32_t ownedCount = 0; // Currently owned copies across Main Party + Reserve + Monster Paddock
    std::wstring name;
    std::wstring lineageName;
    std::wstring normalDrop;
    std::wstring rareDrop;
};

struct OverlayOfficialLabels {
    std::wstring levelLabel;      // DT_UITextCommon[12] ("Niv." / "Lv." / ...)
    std::wstring rankLabel;       // DT_UITextCommon[14] ("Rang" / "Rank" / ...)
    std::wstring normalDropLabel; // DT_UITextMonsterLibrary[3] ("Habituel" / "Common" / ...)
    std::wstring rareDropLabel;   // DT_UITextMonsterLibrary[4] ("Rare" / ...)
};

// Lifecycle (now in-process via render_hook + Dear ImGui; zero background overlay thread!)
void StartMonsterOverlay();
void ShutdownMonsterOverlay();

// Configuration & live state updates (thread-safe, lock-free fast-path for camera/active check)
void UpdateOverlayConfig(const ModConfig& cfg);
void SetOverlayFieldAllowed(bool allowed);
void SetOverlayLanguage(int32_t langId, const OverlayOfficialLabels& officialLabels); // 0=JA..8=KO
bool IsMonsterOverlayActive(); // True only when enabled, in active field gameplay, triggered, and game is focused

// Called by render_hook on every Present frame (nanosecond fast-path when inactive)
bool UpdateOverlayTriggerState(bool triggerPressed, HWND gameHwnd);

// Called by render_hook when active to draw all overhead monster cards directly into ImDrawList
void RenderMonsterOverlayImGui(ImDrawList* dl, float viewW, float viewH, float dtSec);

// Publishes camera + monster world positions from the EXACT same game frame (eliminates camera/monster desync!)
void PublishOverlayFrame(const OverlayCamera& cam, std::vector<OverlayMonsterInfo>&& monsters);
