#pragma once
#include <windows.h>

struct ModConfig {
    // --- Flat World & Graphics ---
    bool  Enabled = true;
    float CurveScale = 0.05f;
    bool  CurveEdgeFix = true;
    float PlaneDistanceScale = 2.50f;

    float FogOpacityScale = 0.15f;   // 0.00 = Off, 1.00 = Vanilla, up to 2.00
    float FogDistanceScale = 1.00f;  // 0.50 to 6.00 (GradientDistance multiplier)
    float RimLightScale = 0.00f;
    float DofScale = 0.00f;
    float FovOffset = 0.00f;         // -10.0 to +30.0 degrees

    bool  TerrainFullDetail = true;
    bool  InfiniteDrawDistance = false;
    float DrawDistanceScale = 4.00f;

    // --- Monster Overlay ---
    bool  OverlayEnabled = true;
    int   OverlayTriggerMode = 0;    // 0 = Hold LB / Alt, 1 = Toggle LB / Alt, 2 = Always On
    bool  OverlayShowLoot = true;    // Show Normal & Rare drops when recruited in Monsterpedia
    bool  OverlayCompactMode = false;// Compact pill vs full info card
    float OverlayMaxDistance = 40.0f;// Meters (10m - 100m)
    float OverlayScale = 1.00f;      // 0.75 - 1.50 UI scale

    // --- Controls ---
    int   MenuKey = VK_F9;           // Windows virtual-key code for settings menu toggle (0 = disabled)

    // --- Debug ---
    bool  LogAllMPCs = false;
};

struct GuiCallbacks {
    ModConfig (*GetCurrentConfig)(bool* outModActive);
    ModConfig (*GetSavedConfig)();
    void (*ApplyConfig)(const ModConfig& cfg, bool modActive, bool applyAll);
    bool (*SaveConfig)(const ModConfig& cfg);
};

// In-process Dear ImGui settings menu (mouse + keyboard + gamepad / Steam Deck compatible)
void InitSettingsGui(const GuiCallbacks& cb);
void ToggleSettingsMenu();
void CloseSettingsMenu(bool restoreIfUnsaved);
void SwitchSettingsMenuTab(int tabIdx);
bool IsSettingsMenuOpen();
void RenderSettingsMenuImGui();
void ShutdownSettingsWindow();
