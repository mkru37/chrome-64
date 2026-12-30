#pragma once

#include "renderer/vulkan_renderer.h"
#include "renderer/vulkan_types.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chrome::renderer {

// Self-contained ReShade-style interactive Vulkan 2D Graphics Studio & Debug Overlay (F11).
// Pure presentation-layer diagnostic/tuning tool: zero gameplay state, zero external UI library dependencies.
class GraphicsDebugOverlay {
public:
    GraphicsDebugOverlay() = default;

    bool IsOpen() const { return open_; }
    void SetOpen(bool open) {
        open_ = open;
        if (!open_) {
            activeSliderId_ = -1;
            draggingPanel_ = false;
            draggingSplitLine_ = false;
        }
    }
    void ToggleOpen() { SetOpen(!open_); }

    // Ensures built-in 5x7 crisp bitmap font atlas is uploaded to the Vulkan renderer (lazy, once).
    bool EnsureInitialized(RuntimeVulkanRenderer& renderer, std::string& outError);
    void Shutdown(RuntimeVulkanRenderer& renderer);

    // Mouse input in swapchain pixel coordinates (called while overlay is open).
    void OnMouseMove(float px, float py);
    void OnMouseButton(bool leftDown);
    void OnMouseWheel(float wheelDeltaY);

    // Builds interactive widgets, applies mouse interaction directly to lightingMode & params,
    // and populates outQuads in native swapchain pixel coordinates.
    void UpdateAndBuildQuads(uint32_t swapWidth,
                             uint32_t swapHeight,
                             float fps,
                             float frameMs,
                             float dtSec,
                             LightingMode& ioLightingMode,
                             GraphicsEnhancementParams& ioParams,
                             const std::filesystem::path& iniPath,
                             std::vector<VulkanHudQuad>& outQuads);

    // Persists / restores Graphics Studio parameters to chrome64_graphics.ini.
    static bool SavePresetIni(const std::filesystem::path& path,
                              LightingMode mode,
                              const GraphicsEnhancementParams& params);
    static bool LoadPresetIni(const std::filesystem::path& path,
                              LightingMode& ioMode,
                              GraphicsEnhancementParams& ioParams);

private:
    void DrawRect(std::vector<VulkanHudQuad>& quads,
                  float x, float y, float w, float h,
                  float r, float g, float b, float a) const;
    void DrawBorder(std::vector<VulkanHudQuad>& quads,
                    float x, float y, float w, float h,
                    float thickness,
                    float r, float g, float b, float a) const;
    void DrawText(std::vector<VulkanHudQuad>& quads,
                  float x, float y, float scale,
                  const char* text,
                  float r, float g, float b, float a = 1.0f) const;
    float MeasureTextWidth(const char* text, float scale) const;

    bool open_ = false;
    bool initialized_ = false;
    uint32_t fontTexHandle_ = 0;
    uint32_t fontMatBinding_ = 0;
    uint32_t whiteMatBinding_ = 0;

    float panelX_ = 18.0f;
    float panelY_ = 18.0f;
    float mouseX_ = 0.0f;
    float mouseY_ = 0.0f;
    bool mouseDown_ = false;
    bool mouseJustPressed_ = false;
    bool mouseJustReleased_ = false;

    int32_t activeSliderId_ = -1;
    bool draggingPanel_ = false;
    float dragOffsetX_ = 0.0f;
    float dragOffsetY_ = 0.0f;
    bool draggingSplitLine_ = false;

    std::string statusBanner_;
    float statusTimerSec_ = 0.0f;
};

} // namespace chrome::renderer
