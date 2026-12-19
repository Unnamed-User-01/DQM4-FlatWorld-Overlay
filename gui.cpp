#define WIN32_LEAN_AND_MEAN
#include "gui.h"
#include "render_hook.h"
#include "third_party/imgui/imgui.h"
#include <atomic>
#include <mutex>
#include <string>
#include <cmath>
#include <cstdio>
#include <algorithm>

namespace {

static std::mutex        g_GuiMutex;
static GuiCallbacks      g_Cb{};
static std::atomic<bool> g_MenuOpen{ false };
static bool              g_JustOpened = false;
static int               g_ActiveTab = 0;

static ModConfig         g_EditCfg{};
static bool              g_EditActive = true;
static ModConfig         g_SnapshotCfg{};
static bool              g_SnapshotActive = true;
static bool              g_DirtySinceSave = false;
static std::string       g_StatusText;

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

static void ApplyLiveLocked(bool applyAll) {
    g_EditCfg.Enabled = g_EditActive;
    g_DirtySinceSave = true;
    if (g_Cb.ApplyConfig) {
        g_Cb.ApplyConfig(g_EditCfg, g_EditActive, applyAll);
    }
}

static bool DrawLabeledIntSlider(const char* label, const char* id, int* val, int minV, int maxV, const char* fmtVal, float labelW, float valW) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(labelW);
    const float avail = ImGui::GetContentRegionAvail().x;
    const float sldW = (std::max)(110.0f, avail - valW - 10.0f);
    ImGui::SetNextItemWidth(sldW);
    bool changed = ImGui::SliderInt(id, val, minV, maxV, "");
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - valW);
    ImGui::TextUnformatted(fmtVal);
    return changed;
}

} // namespace

void InitSettingsGui(const GuiCallbacks& cb) {
    std::lock_guard<std::mutex> lk(g_GuiMutex);
    g_Cb = cb;
}

void ToggleSettingsMenu() {
    std::lock_guard<std::mutex> lk(g_GuiMutex);
    if (!g_Cb.GetCurrentConfig) return;
    if (g_MenuOpen.load(std::memory_order_relaxed)) {
        g_MenuOpen.store(false, std::memory_order_relaxed);
        if (g_DirtySinceSave && g_Cb.ApplyConfig) {
            g_Cb.ApplyConfig(g_SnapshotCfg, g_SnapshotActive, true);
        }
        g_DirtySinceSave = false;
    } else {
        bool active = true;
        if (g_Cb.GetCurrentConfig) {
            g_SnapshotCfg = g_Cb.GetCurrentConfig(&active);
            g_SnapshotActive = active;
            g_EditCfg = g_SnapshotCfg;
            g_EditActive = active;
        }
        g_DirtySinceSave = false;
        g_StatusText = "Live preview active. Press Save to write DQM4FlatWorld.ini.";
        g_JustOpened = true;
        g_MenuOpen.store(true, std::memory_order_relaxed);
    }
}

void CloseSettingsMenu(bool restoreIfUnsaved) {
    std::lock_guard<std::mutex> lk(g_GuiMutex);
    if (!g_MenuOpen.load(std::memory_order_relaxed)) return;
    g_MenuOpen.store(false, std::memory_order_relaxed);
    if (restoreIfUnsaved && g_DirtySinceSave && g_Cb.ApplyConfig) {
        g_Cb.ApplyConfig(g_SnapshotCfg, g_SnapshotActive, true);
    }
    g_DirtySinceSave = false;
}

void SwitchSettingsMenuTab(int tabIdx) {
    std::lock_guard<std::mutex> lk(g_GuiMutex);
    g_ActiveTab = (tabIdx == 1) ? 1 : 0;
}

bool IsSettingsMenuOpen() {
    return g_MenuOpen.load(std::memory_order_relaxed);
}

void ShutdownSettingsWindow() {
    g_MenuOpen.store(false, std::memory_order_relaxed);
}

void RenderSettingsMenuImGui() {
    std::lock_guard<std::mutex> lk(g_GuiMutex);
    if (!g_MenuOpen.load(std::memory_order_relaxed)) return;

    ImGuiIO& io = ImGui::GetIO();
    const float viewW = io.DisplaySize.x;
    const float viewH = io.DisplaySize.y;
    const float uiScale = (std::min)((std::max)(viewH / 1080.0f, 0.88f), 1.45f);
    const float fontSize = 15.5f * uiScale;

    ImFont* regFont  = GetModFontRegular();
    ImFont* boldFont = GetModFontBold();

    const float winW = (std::min)(590.0f * uiScale, viewW - 32.0f);
    if (g_JustOpened) {
        ImGui::SetNextWindowPos(ImVec2(viewW * 0.5f, viewH * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowFocus();
        g_JustOpened = false;
    }
    ImGui::SetNextWindowSize(ImVec2(winW, 0.0f), ImGuiCond_Always);

    if (regFont) ImGui::PushFont(regFont, fontSize);

    bool openFlag = true;
    const ImGuiWindowFlags wFlags =
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoSavedSettings;

    if (ImGui::Begin("DQM4 Flat World & Monster Overlay v4.3.0###DQM4Settings", &openFlag, wFlags)) {
        // Handle gamepad B button cleanly (exits active slider first; closes menu only when idle)
        if (!ImGui::IsAnyItemActive() && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
            openFlag = false;
        }

        // Top 2-tab switcher (mouse click OR LB / RB on controller!)
        const float halfW = (ImGui::GetContentRegionAvail().x - 8.0f) * 0.5f;
        const float tabH = 30.0f * uiScale;
        auto drawTabBtn = [&](int idx, const char* txt) {
            const bool sel = (g_ActiveTab == idx);
            if (sel) {
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.48f, 0.78f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.26f, 0.54f, 0.84f, 1.0f));
            }
            if (boldFont) ImGui::PushFont(boldFont, fontSize);
            if (ImGui::Button(txt, ImVec2(halfW, tabH))) {
                g_ActiveTab = idx;
            }
            if (boldFont) ImGui::PopFont();
            if (sel) ImGui::PopStyleColor(2);
        };

        drawTabBtn(0, g_ActiveTab == 0 ? "[ Flat World & Graphics ]" : "Flat World & Graphics");
        ImGui::SameLine(0.0f, 8.0f);
        drawTabBtn(1, g_ActiveTab == 1 ? "[ Monster Overlay ]" : "Monster Overlay");

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const float labelW = 248.0f * uiScale;
        const float valW   = 68.0f * uiScale;
        const float col2X  = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x * 0.48f;
        char valBuf[48];

        if (g_ActiveTab == 0) {
            // =================================================================
            // TAB 0: Flat World & Graphics
            // =================================================================
            bool anyChange = false;
            bool heavyChange = false;

            if (ImGui::Checkbox("Enable Flat World Mod", &g_EditActive)) { anyChange = true; heavyChange = true; }
            ImGui::SameLine(col2X);
            if (ImGui::Checkbox("Curve Edge Fix (Partial Curve)", &g_EditCfg.CurveEdgeFix)) { anyChange = true; }

            if (ImGui::Checkbox("Terrain Full Detail (LOD 0)", &g_EditCfg.TerrainFullDetail)) { anyChange = true; heavyChange = true; }
            ImGui::SameLine(col2X);
            if (ImGui::Checkbox("Load Everything (Infinite Draw)", &g_EditCfg.InfiniteDrawDistance)) { anyChange = true; heavyChange = true; }

            ImGui::Spacing();

            // 1. World Curvature
            int curvePct = static_cast<int>(lroundf(g_EditCfg.CurveScale * 100.0f));
            snprintf(valBuf, sizeof(valBuf), "%d %%", curvePct);
            if (DrawLabeledIntSlider("World Curvature (0% = Flat)", "##curve", &curvePct, 0, 150, valBuf, labelW, valW)) {
                g_EditCfg.CurveScale = curvePct * 0.01f;
                anyChange = true;
            }

            // 2. Flat Distance Before Curve
            int planePct = static_cast<int>(lroundf(g_EditCfg.PlaneDistanceScale * 100.0f));
            snprintf(valBuf, sizeof(valBuf), "%.2fx", planePct * 0.01f);
            if (DrawLabeledIntSlider("Flat Distance Before Curve", "##plane", &planePct, 50, 300, valBuf, labelW, valW)) {
                g_EditCfg.PlaneDistanceScale = planePct * 0.01f;
                anyChange = true;
            }

            // 3. Horizon Fog Opacity
            int fogOpPct = static_cast<int>(lroundf(g_EditCfg.FogOpacityScale * 100.0f));
            if (fogOpPct == 0) snprintf(valBuf, sizeof(valBuf), "Off");
            else               snprintf(valBuf, sizeof(valBuf), "%d %%", fogOpPct);
            if (DrawLabeledIntSlider("Horizon Fog Opacity (0% = Off)", "##fogop", &fogOpPct, 0, 200, valBuf, labelW, valW)) {
                g_EditCfg.FogOpacityScale = fogOpPct * 0.01f;
                anyChange = true;
            }

            // 4. Horizon Fog Distance
            int fogDistPct = static_cast<int>(lroundf(g_EditCfg.FogDistanceScale * 100.0f));
            if (fogOpPct == 0) snprintf(valBuf, sizeof(valBuf), "Fog Off");
            else               snprintf(valBuf, sizeof(valBuf), "%.2fx", fogDistPct * 0.01f);
            if (DrawLabeledIntSlider("Horizon Fog Distance", "##fogdist", &fogDistPct, 50, 600, valBuf, labelW, valW)) {
                g_EditCfg.FogDistanceScale = fogDistPct * 0.01f;
                anyChange = true;
            }

            // 5. Terrain Rim Lighting
            int rimPct = static_cast<int>(lroundf(g_EditCfg.RimLightScale * 100.0f));
            snprintf(valBuf, sizeof(valBuf), "%d %%", rimPct);
            if (DrawLabeledIntSlider("Terrain Rim Lighting", "##rim", &rimPct, 0, 100, valBuf, labelW, valW)) {
                g_EditCfg.RimLightScale = rimPct * 0.01f;
                anyChange = true;
            }

            // 6. Depth of Field
            int dofPct = static_cast<int>(lroundf(g_EditCfg.DofScale * 100.0f));
            if (dofPct == 0) snprintf(valBuf, sizeof(valBuf), "Off");
            else             snprintf(valBuf, sizeof(valBuf), "%d %%", dofPct);
            if (DrawLabeledIntSlider("Depth of Field (0% = Off)", "##dof", &dofPct, 0, 100, valBuf, labelW, valW)) {
                g_EditCfg.DofScale = dofPct * 0.01f;
                anyChange = true;
            }

            // 7. Field of View Offset
            int fovDeg = static_cast<int>(lroundf(g_EditCfg.FovOffset));
            if (fovDeg == 0) snprintf(valBuf, sizeof(valBuf), "0 deg");
            else             snprintf(valBuf, sizeof(valBuf), "%+d deg", fovDeg);
            if (DrawLabeledIntSlider("Field of View Offset", "##fov", &fovDeg, -10, 30, valBuf, labelW, valW)) {
                g_EditCfg.FovOffset = static_cast<float>(fovDeg);
                anyChange = true;
            }

            // 8. Draw, Shadow & Spawn Distance
            int drawPct = static_cast<int>(lroundf(g_EditCfg.DrawDistanceScale * 100.0f));
            if (g_EditCfg.InfiniteDrawDistance) snprintf(valBuf, sizeof(valBuf), "Infinite");
            else                                snprintf(valBuf, sizeof(valBuf), "%.2fx", drawPct * 0.01f);
            if (DrawLabeledIntSlider("Draw, Shadow & Spawn Distance", "##drawdist", &drawPct, 100, 1000, valBuf, labelW, valW)) {
                g_EditCfg.DrawDistanceScale = drawPct * 0.01f;
                anyChange = true;
                heavyChange = true;
            }

            if (anyChange) {
                ApplyLiveLocked(heavyChange);
                g_StatusText = "Live preview updated (unsaved).";
            }
        } else {
            // =================================================================
            // TAB 1: Field Monster Info Overlay
            // =================================================================
            bool anyChange = false;

            if (ImGui::Checkbox("Enable Field Monster Info Overlay", &g_EditCfg.OverlayEnabled)) {
                anyChange = true;
            }

            ImGui::Spacing();
            if (boldFont) ImGui::PushFont(boldFont, fontSize);
            ImGui::TextUnformatted("Display Trigger (Controller LB / Keyboard Left Alt):");
            if (boldFont) ImGui::PopFont();

            if (ImGui::RadioButton("Hold LB / Alt", g_EditCfg.OverlayTriggerMode == 0)) {
                g_EditCfg.OverlayTriggerMode = 0; anyChange = true;
            }
            ImGui::SameLine();
            if (ImGui::RadioButton("Toggle LB / Alt", g_EditCfg.OverlayTriggerMode == 1)) {
                g_EditCfg.OverlayTriggerMode = 1; anyChange = true;
            }
            ImGui::SameLine();
            if (ImGui::RadioButton("Always Visible", g_EditCfg.OverlayTriggerMode == 2)) {
                g_EditCfg.OverlayTriggerMode = 2; anyChange = true;
            }

            ImGui::Spacing();
            if (ImGui::Checkbox("Show Monster Drops (when recruited)", &g_EditCfg.OverlayShowLoot)) {
                anyChange = true;
            }
            ImGui::SameLine(col2X);
            if (ImGui::Checkbox("Compact Mode (single-line pill)", &g_EditCfg.OverlayCompactMode)) {
                anyChange = true;
            }

            ImGui::Spacing();
            int distM = static_cast<int>(lroundf(g_EditCfg.OverlayMaxDistance));
            snprintf(valBuf, sizeof(valBuf), "%d m", distM);
            if (DrawLabeledIntSlider("Overlay Max Distance", "##ovldist", &distM, 10, 100, valBuf, labelW, valW)) {
                g_EditCfg.OverlayMaxDistance = static_cast<float>(distM);
                anyChange = true;
            }

            int scPct = static_cast<int>(lroundf(g_EditCfg.OverlayScale * 100.0f));
            snprintf(valBuf, sizeof(valBuf), "%d %%", scPct);
            if (DrawLabeledIntSlider("Overlay UI Scale", "##ovlscale", &scPct, 75, 150, valBuf, labelW, valW)) {
                g_EditCfg.OverlayScale = scPct * 0.01f;
                anyChange = true;
            }

            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.68f, 0.74f, 0.84f, 1.0f));
            ImGui::TextWrapped(
                "Shows level, localized name, size, family, rank, owned count & Monsterpedia status above nearby field monsters.\n"
                "Common & Rare drops appear automatically once a species is recruited (spoiler-free).\n"
                "Rendered directly inside the game window (100%% compatible with Fullscreen & Steam Deck Gaming Mode).");
            ImGui::PopStyleColor();

            if (anyChange) {
                ApplyLiveLocked(false);
                g_StatusText = "Overlay updated live (unsaved).";
            }
        }

        // Status line
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.43f, 0.84f, 0.57f, 1.0f));
        ImGui::TextUnformatted(g_StatusText.c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();

        // Bottom 2x3 action buttons
        const float btnGap = 8.0f;
        const float btnW   = (ImGui::GetContentRegionAvail().x - btnGap * 2.0f) / 3.0f;
        const float btnH   = 28.0f * uiScale;

        if (ImGui::Button("Saved Settings", ImVec2(btnW, btnH))) {
            if (g_Cb.GetSavedConfig) {
                g_EditCfg = g_Cb.GetSavedConfig();
                g_EditActive = g_EditCfg.Enabled;
                ApplyLiveLocked(true);
                g_StatusText = "Loaded saved settings from DQM4FlatWorld.ini.";
            }
        }
        ImGui::SameLine(0.0f, btnGap);
        if (ImGui::Button("Mod Default", ImVec2(btnW, btnH))) {
            int keepKey = g_EditCfg.MenuKey;
            g_EditCfg = MakeDefaultModConfig();
            g_EditCfg.MenuKey = keepKey;
            g_EditActive = true;
            ApplyLiveLocked(true);
            g_StatusText = "Applied Mod Default settings (press Save to keep).";
        }
        ImGui::SameLine(0.0f, btnGap);
        if (ImGui::Button("Vanilla", ImVec2(btnW, btnH))) {
            int keepKey = g_EditCfg.MenuKey;
            g_EditCfg = MakeVanillaConfig();
            g_EditCfg.MenuKey = keepKey;
            g_EditActive = false;
            ApplyLiveLocked(true);
            g_StatusText = "Applied Vanilla preset (press Save to keep).";
        }

        if (ImGui::Button("OK", ImVec2(btnW, btnH))) {
            g_EditCfg.Enabled = g_EditActive;
            if (g_Cb.ApplyConfig) g_Cb.ApplyConfig(g_EditCfg, g_EditActive, true);
            g_SnapshotCfg = g_EditCfg;
            g_SnapshotActive = g_EditActive;
            g_DirtySinceSave = false;
            g_MenuOpen.store(false, std::memory_order_relaxed);
        }
        ImGui::SameLine(0.0f, btnGap);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.48f, 0.34f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.58f, 0.42f, 1.0f));
        if (ImGui::Button("Save", ImVec2(btnW, btnH))) {
            g_EditCfg.Enabled = g_EditActive;
            if (g_Cb.ApplyConfig) g_Cb.ApplyConfig(g_EditCfg, g_EditActive, true);
            bool ok = g_Cb.SaveConfig ? g_Cb.SaveConfig(g_EditCfg) : false;
            g_SnapshotCfg = g_EditCfg;
            g_SnapshotActive = g_EditActive;
            g_DirtySinceSave = false;
            g_StatusText = ok ? "Saved to DQM4FlatWorld.ini!" : "ERROR: Failed to write DQM4FlatWorld.ini";
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine(0.0f, btnGap);
        if (ImGui::Button("Cancel", ImVec2(btnW, btnH))) {
            openFlag = false;
        }

        // Subtle footer shortcut legend (helpful for Steam Deck & PC)
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.60f, 0.70f, 0.95f));
        std::string menuKeyStr = FormatMenuKeyName(g_EditCfg.MenuKey);
        if (menuKeyStr == "None") {
            ImGui::TextUnformatted("L3+RB: Toggle Menu   |   LB / RB: Switch Tabs   |   Esc / B: Close");
        } else {
            ImGui::Text("%s / L3+RB: Toggle Menu   |   LB / RB: Switch Tabs   |   Esc / B: Close", menuKeyStr.c_str());
        }
        ImGui::PopStyleColor();
    }
    ImGui::End();

    if (regFont) ImGui::PopFont();

    if (!openFlag) {
        g_MenuOpen.store(false, std::memory_order_relaxed);
        if (g_DirtySinceSave && g_Cb.ApplyConfig) {
            g_Cb.ApplyConfig(g_SnapshotCfg, g_SnapshotActive, true);
        }
        g_DirtySinceSave = false;
    }
}
