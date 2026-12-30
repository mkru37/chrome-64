#include "renderer/graphics_debug_overlay.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace chrome::renderer {

namespace {

// Compact 5x7 ASCII bitmap font (printable chars 0x20..0x7E, 95 glyphs, 5 columns x 7 rows, LSB = top row).
// Packed at runtime into a 128x64 RGBA8 Vulkan texture (16x6 grid of 8x8 cells).
constexpr uint8_t kFont5x7[95][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x00,0x00,0x5F,0x00,0x00}, // '!'
    {0x00,0x07,0x00,0x07,0x00}, // '"'
    {0x14,0x7F,0x14,0x7F,0x14}, // '#'
    {0x24,0x2A,0x7F,0x2A,0x12}, // '$'
    {0x23,0x13,0x08,0x64,0x62}, // '%'
    {0x36,0x49,0x55,0x22,0x50}, // '&'
    {0x00,0x05,0x03,0x00,0x00}, // '\''
    {0x00,0x1C,0x22,0x41,0x00}, // '('
    {0x00,0x41,0x22,0x1C,0x00}, // ')'
    {0x14,0x08,0x3E,0x08,0x14}, // '*'
    {0x08,0x08,0x3E,0x08,0x08}, // '+'
    {0x00,0x50,0x30,0x00,0x00}, // ','
    {0x08,0x08,0x08,0x08,0x08}, // '-'
    {0x00,0x60,0x60,0x00,0x00}, // '.'
    {0x20,0x10,0x08,0x04,0x02}, // '/'
    {0x3E,0x51,0x49,0x45,0x3E}, // '0'
    {0x00,0x42,0x7F,0x40,0x00}, // '1'
    {0x42,0x61,0x51,0x49,0x46}, // '2'
    {0x21,0x41,0x45,0x4B,0x31}, // '3'
    {0x18,0x14,0x12,0x7F,0x10}, // '4'
    {0x27,0x45,0x45,0x45,0x39}, // '5'
    {0x3C,0x4A,0x49,0x49,0x30}, // '6'
    {0x01,0x71,0x09,0x05,0x03}, // '7'
    {0x36,0x49,0x49,0x49,0x36}, // '8'
    {0x06,0x49,0x49,0x29,0x1E}, // '9'
    {0x00,0x36,0x36,0x00,0x00}, // ':'
    {0x00,0x56,0x36,0x00,0x00}, // ';'
    {0x08,0x14,0x22,0x41,0x00}, // '<'
    {0x14,0x14,0x14,0x14,0x14}, // '='
    {0x00,0x41,0x22,0x14,0x08}, // '>'
    {0x02,0x01,0x51,0x09,0x06}, // '?'
    {0x32,0x49,0x79,0x41,0x3E}, // '@'
    {0x7E,0x11,0x11,0x11,0x7E}, // 'A'
    {0x7F,0x49,0x49,0x49,0x36}, // 'B'
    {0x3E,0x41,0x41,0x41,0x22}, // 'C'
    {0x7F,0x41,0x41,0x22,0x1C}, // 'D'
    {0x7F,0x49,0x49,0x49,0x41}, // 'E'
    {0x7F,0x09,0x09,0x09,0x01}, // 'F'
    {0x3E,0x41,0x49,0x49,0x7A}, // 'G'
    {0x7F,0x08,0x08,0x08,0x7F}, // 'H'
    {0x00,0x41,0x7F,0x41,0x00}, // 'I'
    {0x20,0x40,0x41,0x3F,0x01}, // 'J'
    {0x7F,0x08,0x14,0x22,0x41}, // 'K'
    {0x7F,0x40,0x40,0x40,0x40}, // 'L'
    {0x7F,0x02,0x0C,0x02,0x7F}, // 'M'
    {0x7F,0x04,0x08,0x10,0x7F}, // 'N'
    {0x3E,0x41,0x41,0x41,0x3E}, // 'O'
    {0x7F,0x09,0x09,0x09,0x06}, // 'P'
    {0x3E,0x41,0x51,0x21,0x5E}, // 'Q'
    {0x7F,0x09,0x19,0x29,0x46}, // 'R'
    {0x46,0x49,0x49,0x49,0x31}, // 'S'
    {0x01,0x01,0x7F,0x01,0x01}, // 'T'
    {0x3F,0x40,0x40,0x40,0x3F}, // 'U'
    {0x1F,0x20,0x40,0x20,0x1F}, // 'V'
    {0x3F,0x40,0x38,0x40,0x3F}, // 'W'
    {0x63,0x14,0x08,0x14,0x63}, // 'X'
    {0x07,0x08,0x70,0x08,0x07}, // 'Y'
    {0x61,0x51,0x49,0x45,0x43}, // 'Z'
    {0x00,0x7F,0x41,0x41,0x00}, // '['
    {0x02,0x04,0x08,0x10,0x20}, // '\\'
    {0x00,0x41,0x41,0x7F,0x00}, // ']'
    {0x04,0x02,0x01,0x02,0x04}, // '^'
    {0x40,0x40,0x40,0x40,0x40}, // '_'
    {0x00,0x01,0x02,0x04,0x00}, // '`'
    {0x20,0x54,0x54,0x54,0x78}, // 'a'
    {0x7F,0x48,0x44,0x44,0x38}, // 'b'
    {0x38,0x44,0x44,0x44,0x20}, // 'c'
    {0x38,0x44,0x44,0x48,0x7F}, // 'd'
    {0x38,0x54,0x54,0x54,0x18}, // 'e'
    {0x08,0x7E,0x09,0x01,0x02}, // 'f'
    {0x0C,0x52,0x52,0x52,0x3E}, // 'g'
    {0x7F,0x08,0x04,0x04,0x78}, // 'h'
    {0x00,0x44,0x7D,0x40,0x00}, // 'i'
    {0x20,0x40,0x44,0x3D,0x00}, // 'j'
    {0x7F,0x10,0x28,0x44,0x00}, // 'k'
    {0x00,0x41,0x7F,0x40,0x00}, // 'l'
    {0x7C,0x04,0x18,0x04,0x78}, // 'm'
    {0x7C,0x08,0x04,0x04,0x78}, // 'n'
    {0x38,0x44,0x44,0x44,0x38}, // 'o'
    {0x7C,0x14,0x14,0x14,0x08}, // 'p'
    {0x08,0x14,0x14,0x18,0x7C}, // 'q'
    {0x7C,0x08,0x04,0x04,0x08}, // 'r'
    {0x48,0x54,0x54,0x54,0x20}, // 's'
    {0x04,0x3F,0x44,0x40,0x20}, // 't'
    {0x3C,0x40,0x40,0x20,0x7C}, // 'u'
    {0x1C,0x20,0x40,0x20,0x1C}, // 'v'
    {0x3C,0x40,0x30,0x40,0x3C}, // 'w'
    {0x44,0x28,0x10,0x28,0x44}, // 'x'
    {0x0C,0x50,0x50,0x50,0x3C}, // 'y'
    {0x44,0x64,0x54,0x4C,0x44}, // 'z'
    {0x00,0x08,0x36,0x41,0x00}, // '{'
    {0x00,0x00,0x7F,0x00,0x00}, // '|'
    {0x00,0x41,0x36,0x08,0x00}, // '}'
    {0x08,0x04,0x08,0x10,0x08}, // '~'
};

constexpr uint32_t kAtlasW = 128u;
constexpr uint32_t kAtlasH = 64u;
constexpr uint32_t kCellSize = 8u;
constexpr uint32_t kCols = 16u;

bool PointInRect(float px, float py, float x, float y, float w, float h) {
    return px >= x && px <= (x + w) && py >= y && py <= (y + h);
}

const char* ToneMapModeLabel(ToneMapMode m) {
    switch (m) {
        case ToneMapMode::ShoulderC1: return "Shoulder C1";
        case ToneMapMode::AcesFilmic: return "ACES Filmic";
        case ToneMapMode::Linear:     return "Linear";
        default:                      return "Shoulder C1";
    }
}

} // namespace

bool GraphicsDebugOverlay::EnsureInitialized(RuntimeVulkanRenderer& renderer, std::string& outError) {
    if (initialized_) {
        return true;
    }
    whiteMatBinding_ = renderer.WhiteMaterialBinding();

    std::vector<uint8_t> rgba(static_cast<size_t>(kAtlasW) * kAtlasH * 4u, 0u);
    for (uint32_t g = 0; g < 95u; ++g) {
        const uint32_t cx = (g % kCols) * kCellSize;
        const uint32_t cy = (g / kCols) * kCellSize;
        for (uint32_t col = 0; col < 5u; ++col) {
            const uint8_t bits = kFont5x7[g][col];
            for (uint32_t row = 0; row < 7u; ++row) {
                if ((bits & (1u << row)) != 0u) {
                    const uint32_t px = cx + 1u + col;
                    const uint32_t py = cy + row;
                    const size_t idx = (static_cast<size_t>(py) * kAtlasW + px) * 4u;
                    rgba[idx + 0u] = 255u;
                    rgba[idx + 1u] = 255u;
                    rgba[idx + 2u] = 255u;
                    rgba[idx + 3u] = 255u;
                }
            }
        }
    }

    if (!renderer.UploadTextureRgba8(kAtlasW, kAtlasH, rgba.data(), false, fontTexHandle_, outError)) {
        return false;
    }
    if (!renderer.CreateMaterialBinding(fontTexHandle_, 0u, 0u, fontMatBinding_, outError)) {
        renderer.ReleaseTexture(fontTexHandle_);
        fontTexHandle_ = 0;
        return false;
    }
    initialized_ = true;
    return true;
}

void GraphicsDebugOverlay::Shutdown(RuntimeVulkanRenderer& renderer) {
    if (!initialized_) return;
    if (fontMatBinding_ != 0u) {
        renderer.ReleaseMaterialBinding(fontMatBinding_);
        fontMatBinding_ = 0u;
    }
    if (fontTexHandle_ != 0u) {
        renderer.ReleaseTexture(fontTexHandle_);
        fontTexHandle_ = 0u;
    }
    initialized_ = false;
}

void GraphicsDebugOverlay::OnMouseMove(float px, float py) {
    mouseX_ = px;
    mouseY_ = py;
}

void GraphicsDebugOverlay::OnMouseButton(bool leftDown) {
    if (leftDown && !mouseDown_) {
        mouseJustPressed_ = true;
    } else if (!leftDown && mouseDown_) {
        mouseJustReleased_ = true;
    }
    mouseDown_ = leftDown;
}

void GraphicsDebugOverlay::OnMouseWheel(float /*wheelDeltaY*/) {}

void GraphicsDebugOverlay::DrawRect(std::vector<VulkanHudQuad>& quads,
                                    float x, float y, float w, float h,
                                    float r, float g, float b, float a) const {
    VulkanHudQuad q{};
    q.x0 = x;
    q.y0 = y;
    q.x1 = x + w;
    q.y1 = y + h;
    q.r = r;
    q.g = g;
    q.b = b;
    q.a = a;
    q.material_binding = whiteMatBinding_;
    quads.push_back(q);
}

void GraphicsDebugOverlay::DrawBorder(std::vector<VulkanHudQuad>& quads,
                                      float x, float y, float w, float h,
                                      float t,
                                      float r, float g, float b, float a) const {
    DrawRect(quads, x, y, w, t, r, g, b, a);
    DrawRect(quads, x, y + h - t, w, t, r, g, b, a);
    DrawRect(quads, x, y + t, t, h - 2.0f * t, r, g, b, a);
    DrawRect(quads, x + w - t, y + t, t, h - 2.0f * t, r, g, b, a);
}

float GraphicsDebugOverlay::MeasureTextWidth(const char* text, float scale) const {
    if (!text) return 0.0f;
    return static_cast<float>(std::strlen(text)) * 6.0f * scale;
}

void GraphicsDebugOverlay::DrawText(std::vector<VulkanHudQuad>& quads,
                                    float x, float y, float scale,
                                    const char* text,
                                    float r, float g, float b, float a) const {
    if (!text || !initialized_) return;
    float cx = std::floor(x);
    const float cy = std::floor(y);
    const float stepX = 6.0f * scale;
    const float glyphW = 7.0f * scale;
    const float glyphH = 7.0f * scale;
    constexpr float invW = 1.0f / static_cast<float>(kAtlasW);
    constexpr float invH = 1.0f / static_cast<float>(kAtlasH);

    for (const char* p = text; *p != '\0'; ++p) {
        const unsigned char uc = static_cast<unsigned char>(*p);
        if (uc >= 32u && uc <= 126u && uc != ' ') {
            const uint32_t gIdx = static_cast<uint32_t>(uc - 32u);
            const uint32_t gx = (gIdx % kCols) * kCellSize;
            const uint32_t gy = (gIdx / kCols) * kCellSize;
            VulkanHudQuad q{};
            q.x0 = cx;
            q.y0 = cy;
            q.x1 = cx + glyphW;
            q.y1 = cy + glyphH;
            q.u0 = (static_cast<float>(gx) + 0.5f) * invW;
            q.v0 = static_cast<float>(gy) * invH;
            q.u1 = (static_cast<float>(gx + 7u) + 0.5f) * invW;
            q.v1 = static_cast<float>(gy + 7u) * invH;
            q.r = r;
            q.g = g;
            q.b = b;
            q.a = a;
            q.material_binding = fontMatBinding_;
            quads.push_back(q);
        }
        cx += stepX;
    }
}

void GraphicsDebugOverlay::UpdateAndBuildQuads(uint32_t swapWidth,
                                               uint32_t swapHeight,
                                               float fps,
                                               float frameMs,
                                               float dtSec,
                                               LightingMode& ioLightingMode,
                                               GraphicsEnhancementParams& ioParams,
                                               const std::filesystem::path& iniPath,
                                               std::vector<VulkanHudQuad>& outQuads) {
    outQuads.clear();
    if (!open_ || !initialized_ || swapWidth == 0u || swapHeight == 0u) {
        mouseJustPressed_ = false;
        mouseJustReleased_ = false;
        return;
    }

    if (statusTimerSec_ > 0.0f) {
        statusTimerSec_ = std::max(0.0f, statusTimerSec_ - dtSec);
        if (statusTimerSec_ <= 0.0f) {
            statusBanner_.clear();
        }
    }

    const float sw = static_cast<float>(swapWidth);
    const float sh = static_cast<float>(swapHeight);
    const float uiScale = std::clamp(sh / 1080.0f, 0.90f, 1.45f);
    const float fontScale = std::max(1.0f, std::round(1.45f * uiScale));
    const float pad = std::round(10.0f * uiScale);
    const float panelW = std::round(375.0f * uiScale);
    const float headerH = std::round(28.0f * uiScale);
    const float rowH = std::round(21.0f * uiScale);
    const float btnH = std::round(22.0f * uiScale);
    const float secH = std::round(18.0f * uiScale);

    // Pre-calculate exact panel height
    const float panelH =
        headerH + pad * 0.6f +
        (btnH + 6.0f * uiScale) +               // Master Dynamic + Reset/Save/Load
        secH + 3.0f * (btnH + 4.0f * uiScale) + // Debug Views 3x3
        2.0f * (rowH + 3.0f * uiScale) +        // Split Screen + Depth Range
        secH + 5.0f * (rowH + 2.0f * uiScale) + // Shadows (5)
        secH + 4.0f * (rowH + 2.0f * uiScale) + // GTAO (4)
        secH + 4.0f * (rowH + 2.0f * uiScale) + // SSGI (4)
        secH + 4.0f * (rowH + 2.0f * uiScale) + // Bloom & Emissive (4)
        secH + 5.0f * (rowH + 2.0f * uiScale) + // Specular & ToneMap (5)
        (22.0f * uiScale) + pad;                // Footer

    // Clamp panel within screen bounds
    panelX_ = std::clamp(panelX_, 6.0f, std::max(6.0f, sw - panelW - 6.0f));
    panelY_ = std::clamp(panelY_, 6.0f, std::max(6.0f, sh - panelH - 6.0f));

    if (mouseJustReleased_) {
        activeSliderId_ = -1;
        draggingPanel_ = false;
        draggingSplitLine_ = false;
    }

    // Direct 3D-screen dragging of ReShade split divider line
    if (ioParams.splitScreen) {
        const float splitPx = ioParams.splitPosition * sw;
        const bool overPanel = PointInRect(mouseX_, mouseY_, panelX_, panelY_, panelW, panelH);
        const bool nearSplit = !overPanel && std::fabs(mouseX_ - splitPx) < 14.0f * uiScale;
        if (mouseJustPressed_ && nearSplit && activeSliderId_ < 0 && !draggingPanel_) {
            draggingSplitLine_ = true;
        }
        if (draggingSplitLine_ && mouseDown_) {
            ioParams.splitPosition = std::clamp(mouseX_ / sw, 0.05f, 0.95f);
        }
        // Subtle drag badge on the split line
        const float badgeW = 28.0f * uiScale;
        const float badgeH = 18.0f * uiScale;
        const float bx = ioParams.splitPosition * sw - badgeW * 0.5f;
        const float by = sh * 0.5f - badgeH * 0.5f;
        const bool hl = nearSplit || draggingSplitLine_;
        DrawRect(outQuads, bx, by, badgeW, badgeH, hl ? 0.16f : 0.07f, hl ? 0.62f : 0.12f, hl ? 0.78f : 0.18f, 0.90f);
        DrawBorder(outQuads, bx, by, badgeW, badgeH, 1.0f, 0.45f, 0.95f, 1.0f, 0.95f);
        DrawText(outQuads, bx + 4.0f * uiScale, by + (badgeH - 7.0f * fontScale) * 0.5f, fontScale, "<|>", 0.95f, 0.98f, 1.0f);
    }

    // Panel dragging by header bar
    const float closeBtnW = 24.0f * uiScale;
    const bool overClose = PointInRect(mouseX_, mouseY_, panelX_ + panelW - closeBtnW - 4.0f, panelY_ + 3.0f, closeBtnW, headerH - 6.0f);
    if (mouseJustPressed_ && !overClose &&
        PointInRect(mouseX_, mouseY_, panelX_, panelY_, panelW, headerH)) {
        draggingPanel_ = true;
        dragOffsetX_ = mouseX_ - panelX_;
        dragOffsetY_ = mouseY_ - panelY_;
    }
    if (draggingPanel_ && mouseDown_) {
        panelX_ = std::clamp(mouseX_ - dragOffsetX_, 6.0f, std::max(6.0f, sw - panelW - 6.0f));
        panelY_ = std::clamp(mouseY_ - dragOffsetY_, 6.0f, std::max(6.0f, sh - panelH - 6.0f));
    }

    // Main translucent dark slate panel + border
    DrawRect(outQuads, panelX_, panelY_, panelW, panelH, 0.06f, 0.075f, 0.095f, 0.90f);
    DrawBorder(outQuads, panelX_, panelY_, panelW, panelH, 1.5f, 0.22f, 0.58f, 0.74f, 0.92f);

    // Header bar
    DrawRect(outQuads, panelX_ + 1.5f, panelY_ + 1.5f, panelW - 3.0f, headerH - 1.5f, 0.09f, 0.28f, 0.42f, 0.96f);
    const float textYOff = (headerH - 7.0f * fontScale) * 0.5f;
    DrawText(outQuads, panelX_ + pad, panelY_ + textYOff, fontScale, "CHROME64 GRAPHICS STUDIO", 0.94f, 0.98f, 1.0f);

    char perfTxt[48] = {};
    std::snprintf(perfTxt, sizeof(perfTxt), "%.0fFPS %.1fms", fps, frameMs);
    const float perfW = MeasureTextWidth(perfTxt, fontScale);
    DrawText(outQuads, panelX_ + panelW - closeBtnW - perfW - 12.0f * uiScale, panelY_ + textYOff, fontScale,
             perfTxt, 0.70f, 0.95f, 0.85f);

    // Close [X] button
    const float closeX = panelX_ + panelW - closeBtnW - 4.0f;
    const float closeY = panelY_ + 3.0f;
    const float closeH = headerH - 6.0f;
    DrawRect(outQuads, closeX, closeY, closeBtnW, closeH,
             overClose ? 0.80f : 0.45f, overClose ? 0.22f : 0.14f, overClose ? 0.22f : 0.16f, 0.95f);
    DrawText(outQuads, closeX + (closeBtnW - 6.0f * fontScale) * 0.5f, closeY + (closeH - 7.0f * fontScale) * 0.5f,
             fontScale, "X", 1.0f, 1.0f, 1.0f);
    if (mouseJustPressed_ && overClose) {
        SetOpen(false);
        mouseJustPressed_ = false;
        mouseJustReleased_ = false;
        return;
    }

    float y = panelY_ + headerH + pad * 0.6f;
    const float innerX = panelX_ + pad;
    const float innerW = panelW - 2.0f * pad;
    int32_t nextSliderId = 1;

    // Reusable UI helpers
    auto drawButton = [&](float x, float by, float w, float h, const char* label,
                          bool active, float ar, float ag, float ab) -> bool {
        const bool hov = PointInRect(mouseX_, mouseY_, x, by, w, h);
        const float r = active ? ar : (hov ? 0.20f : 0.13f);
        const float g = active ? ag : (hov ? 0.25f : 0.16f);
        const float b = active ? ab : (hov ? 0.32f : 0.21f);
        DrawRect(outQuads, x, by, w, h, r, g, b, 0.95f);
        DrawBorder(outQuads, x, by, w, h, 1.0f, active ? 0.55f : 0.26f, active ? 0.92f : 0.34f, active ? 1.0f : 0.42f, 0.9f);
        const float tw = MeasureTextWidth(label, fontScale);
        DrawText(outQuads, x + (w - tw) * 0.5f, by + (h - 7.0f * fontScale) * 0.5f, fontScale, label,
                 active ? 1.0f : 0.86f, active ? 1.0f : 0.90f, active ? 1.0f : 0.95f);
        return mouseJustPressed_ && hov && activeSliderId_ < 0 && !draggingPanel_;
    };

    auto drawSectionHeader = [&](const char* title) {
        DrawRect(outQuads, innerX, y + secH - 2.0f, innerW, 1.0f, 0.22f, 0.48f, 0.64f, 0.75f);
        DrawText(outQuads, innerX, y + (secH - 7.0f * fontScale) * 0.4f, fontScale, title, 0.42f, 0.86f, 1.0f);
        y += secH;
    };

    auto drawCheckbox = [&](const char* label, bool& value) {
        const float boxS = std::round(13.0f * uiScale);
        const float bx = innerX;
        const float by = y + (rowH - boxS) * 0.5f;
        const bool hov = PointInRect(mouseX_, mouseY_, innerX, y, innerW, rowH);
        if (hov) {
            DrawRect(outQuads, innerX - 2.0f, y, innerW + 4.0f, rowH, 0.14f, 0.19f, 0.26f, 0.55f);
        }
        DrawRect(outQuads, bx, by, boxS, boxS, value ? 0.16f : 0.10f, value ? 0.66f : 0.13f, value ? 0.52f : 0.17f, 0.95f);
        DrawBorder(outQuads, bx, by, boxS, boxS, 1.0f, 0.40f, 0.72f, 0.82f, 0.9f);
        if (value) {
            DrawRect(outQuads, bx + 3.0f, by + 3.0f, boxS - 6.0f, boxS - 6.0f, 0.88f, 1.0f, 0.95f, 1.0f);
        }
        DrawText(outQuads, bx + boxS + 7.0f * uiScale, y + (rowH - 7.0f * fontScale) * 0.5f, fontScale,
                 label, value ? 0.95f : 0.68f, value ? 0.98f : 0.72f, value ? 1.0f : 0.76f);
        if (mouseJustPressed_ && hov && activeSliderId_ < 0 && !draggingPanel_) {
            value = !value;
        }
        y += rowH + 2.0f * uiScale;
    };

    auto drawSlider = [&](const char* label, float& value, float minV, float maxV, const char* fmt) {
        const int32_t sid = nextSliderId++;
        const float labelW = std::round(145.0f * uiScale);
        const float valW = std::round(56.0f * uiScale);
        const float trackX = innerX + labelW;
        const float trackW = std::max(40.0f, innerW - labelW - valW - 6.0f * uiScale);
        const float trackH = std::round(10.0f * uiScale);
        const float trackY = y + (rowH - trackH) * 0.5f;

        const bool hov = PointInRect(mouseX_, mouseY_, trackX - 4.0f, y, trackW + 8.0f, rowH);
        if (mouseJustPressed_ && hov && !draggingPanel_) {
            activeSliderId_ = sid;
        }
        if (activeSliderId_ == sid && mouseDown_) {
            const float t = std::clamp((mouseX_ - trackX) / trackW, 0.0f, 1.0f);
            value = minV + t * (maxV - minV);
        }
        value = std::clamp(value, minV, maxV);
        const float frac = (maxV > minV) ? std::clamp((value - minV) / (maxV - minV), 0.0f, 1.0f) : 0.0f;

        DrawText(outQuads, innerX + 2.0f, y + (rowH - 7.0f * fontScale) * 0.5f, fontScale, label, 0.84f, 0.89f, 0.94f);
        DrawRect(outQuads, trackX, trackY, trackW, trackH, 0.11f, 0.14f, 0.19f, 0.95f);
        DrawRect(outQuads, trackX, trackY, trackW * frac, trackH,
                 (activeSliderId_ == sid || hov) ? 0.24f : 0.16f,
                 (activeSliderId_ == sid || hov) ? 0.72f : 0.56f,
                 (activeSliderId_ == sid || hov) ? 0.92f : 0.76f, 0.95f);
        DrawBorder(outQuads, trackX, trackY, trackW, trackH, 1.0f, 0.28f, 0.42f, 0.54f, 0.90f);
        // Thumb knob
        const float knobW = std::round(6.0f * uiScale);
        DrawRect(outQuads, trackX + trackW * frac - knobW * 0.5f, trackY - 2.0f, knobW, trackH + 4.0f,
                 0.92f, 0.97f, 1.0f, 1.0f);

        char vbuf[32] = {};
        std::snprintf(vbuf, sizeof(vbuf), fmt, value);
        const float vw = MeasureTextWidth(vbuf, fontScale);
        DrawText(outQuads, innerX + innerW - vw, y + (rowH - 7.0f * fontScale) * 0.5f, fontScale,
                 vbuf, 0.94f, 0.96f, 0.82f);
        y += rowH + 2.0f * uiScale;
    };

    // --- Row 0: Master Dynamic Toggle + Reset / Save / Load ---
    const bool isDyn = (ioLightingMode == LightingMode::Dynamic);
    const float gap = 5.0f * uiScale;
    const float masterW = std::round(innerW * 0.42f);
    const float smallBtnW = (innerW - masterW - 3.0f * gap) / 3.0f;
    if (drawButton(innerX, y, masterW, btnH, isDyn ? "DYNAMIC: ON" : "STATIC DX8", isDyn, 0.14f, 0.58f, 0.36f)) {
        ioLightingMode = isDyn ? LightingMode::Static : LightingMode::Dynamic;
    }
    if (drawButton(innerX + masterW + gap, y, smallBtnW, btnH, "RESET", false, 0.2f, 0.4f, 0.6f)) {
        ioParams = GraphicsEnhancementParams{};
        statusBanner_ = "Defaults restored";
        statusTimerSec_ = 2.0f;
    }
    if (drawButton(innerX + masterW + 2.0f * gap + smallBtnW, y, smallBtnW, btnH, "SAVE", false, 0.2f, 0.5f, 0.3f)) {
        if (SavePresetIni(iniPath, ioLightingMode, ioParams)) {
            statusBanner_ = "Saved chrome64_graphics.ini";
        } else {
            statusBanner_ = "Save failed!";
        }
        statusTimerSec_ = 2.5f;
    }
    if (drawButton(innerX + masterW + 3.0f * gap + 2.0f * smallBtnW, y, smallBtnW, btnH, "LOAD", false, 0.2f, 0.4f, 0.6f)) {
        if (LoadPresetIni(iniPath, ioLightingMode, ioParams)) {
            statusBanner_ = "Loaded chrome64_graphics.ini";
        } else {
            statusBanner_ = "No preset file yet";
        }
        statusTimerSec_ = 2.5f;
    }
    y += btnH + 6.0f * uiScale;

    // --- Section: Debug View Selector (3x3 ReShade-style grid) ---
    drawSectionHeader("DEBUG VIEW & SPLIT-SCREEN");
    static constexpr const char* kViewLabels[9] = {
        "Final", "Depth", "Normals",
        "GTAO", "SSGI", "Bloom",
        "Sun CSM", "Base HDR", "Depth+FX"
    };
    const float cellW = (innerW - 2.0f * gap) / 3.0f;
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            const int idx = row * 3 + col;
            const bool active = (static_cast<int>(ioParams.debugView) == idx);
            if (drawButton(innerX + static_cast<float>(col) * (cellW + gap), y, cellW, btnH,
                           kViewLabels[idx], active, 0.14f, 0.56f, 0.74f)) {
                ioParams.debugView = static_cast<GraphicsDebugView>(idx);
            }
        }
        y += btnH + 4.0f * uiScale;
    }

    // Split-Screen toggle + divider position on one compact pair of rows
    {
        const float halfW = (innerW - gap) * 0.44f;
        if (drawButton(innerX, y, halfW, rowH,
                       ioParams.splitScreen ? "Split A/B: ON" : "Split A/B: OFF",
                       ioParams.splitScreen, 0.16f, 0.56f, 0.68f)) {
            ioParams.splitScreen = !ioParams.splitScreen;
        }
        // Inline split position slider on the right half
        const int32_t sid = nextSliderId++;
        const float sx = innerX + halfW + gap;
        const float swTrack = innerW - halfW - gap - 42.0f * uiScale;
        const float trackH = std::round(10.0f * uiScale);
        const float sy = y + (rowH - trackH) * 0.5f;
        const bool hov = PointInRect(mouseX_, mouseY_, sx - 4.0f, y, swTrack + 8.0f, rowH);
        if (mouseJustPressed_ && hov && !draggingPanel_) activeSliderId_ = sid;
        if (activeSliderId_ == sid && mouseDown_) {
            ioParams.splitPosition = std::clamp(0.05f + ((mouseX_ - sx) / std::max(10.0f, swTrack)) * 0.90f, 0.05f, 0.95f);
        }
        const float frac = std::clamp((ioParams.splitPosition - 0.05f) / 0.90f, 0.0f, 1.0f);
        DrawRect(outQuads, sx, sy, swTrack, trackH, 0.11f, 0.14f, 0.19f, 0.95f);
        DrawRect(outQuads, sx, sy, swTrack * frac, trackH, 0.22f, 0.68f, 0.86f, 0.95f);
        DrawBorder(outQuads, sx, sy, swTrack, trackH, 1.0f, 0.28f, 0.42f, 0.54f, 0.90f);
        char spBuf[16] = {};
        std::snprintf(spBuf, sizeof(spBuf), "%3.0f%%", ioParams.splitPosition * 100.0f);
        DrawText(outQuads, innerX + innerW - MeasureTextWidth(spBuf, fontScale),
                 y + (rowH - 7.0f * fontScale) * 0.5f, fontScale, spBuf, 0.94f, 0.96f, 0.82f);
        y += rowH + 3.0f * uiScale;
    }
    drawSlider("Depth Vis Range", ioParams.depthVisMaxCm, 400.0f, 20000.0f, "%.0fcm");
    y += 1.0f * uiScale;

    // --- Section 1: Shadows (CSM & Local Omni/Spot) ---
    drawSectionHeader("SHADOWS (CSM & LOCAL OMNI/SPOT)");
    drawCheckbox("Sun CSM Shadows (4 Cascades)", ioParams.enableSunCsm);
    drawSlider("Sun Shadow Str", ioParams.sunShadowStrength, 0.0f, 1.0f, "%.2f");
    drawSlider("Interior Shd Flr", ioParams.bldgShadowFloor, 0.40f, 1.0f, "%.2f");
    drawCheckbox("Local Omni/Spot Shadows (x4)", ioParams.enableLocalShadows);
    drawSlider("Local Shd Floor", ioParams.localShadowFloor, 0.0f, 0.60f, "%.2f");

    // --- Section 2: GTAO ---
    drawSectionHeader("GTAO (CONTACT AMBIENT OCCLUSION)");
    drawCheckbox("Enable GTAO", ioParams.enableGtao);
    drawSlider("GTAO Strength", ioParams.gtaoStrength, 0.0f, 3.0f, "%.2f");
    drawSlider("GTAO Radius", ioParams.gtaoRadiusCm, 20.0f, 300.0f, "%.0fcm");
    drawSlider("GTAO Min Floor", ioParams.gtaoMinFloor, 0.05f, 0.90f, "%.2f");

    // --- Section 3: SSGI ---
    drawSectionHeader("SSGI (GLOBAL ILLUMINATION BOUNCE)");
    drawCheckbox("Enable SSGI", ioParams.enableSsgi);
    drawSlider("SSGI Intensity", ioParams.ssgiIntensity, 0.0f, 3.0f, "%.2f");
    drawSlider("SSGI Falloff", ioParams.ssgiFalloffCm, 80.0f, 900.0f, "%.0fcm");
    drawSlider("SSGI Emis Gain", ioParams.ssgiEmissiveGain, 0.0f, 4.0f, "%.2f");

    // --- Section 4: HDR Bloom & Emissive ---
    drawSectionHeader("HDR BLOOM & SELF-ILLUMINATION");
    drawCheckbox("Enable HDR Bloom", ioParams.enableBloom);
    drawSlider("Bloom Intensity", ioParams.bloomIntensity, 0.0f, 1.5f, "%.2f");
    drawSlider("Bloom Threshold", ioParams.bloomThreshold, 0.35f, 2.0f, "%.2f");
    drawSlider("Emissive Boost", ioParams.emissiveHdrBoost, 1.0f, 4.0f, "%.2fx");

    // --- Section 5: Specular & Tone Mapping ---
    drawSectionHeader("SPECULAR & TONE MAPPING");
    drawCheckbox("Enable Specular (SpecularMask)", ioParams.enableSpecular);
    drawSlider("Specular Mult", ioParams.specularIntensity, 0.0f, 3.0f, "%.2f");
    {
        char tmLabel[48] = {};
        std::snprintf(tmLabel, sizeof(tmLabel), "ToneMap: %s", ToneMapModeLabel(ioParams.toneMapMode));
        if (drawButton(innerX, y, innerW, rowH, tmLabel, true, 0.16f, 0.30f, 0.44f)) {
            const uint8_t next = (static_cast<uint8_t>(ioParams.toneMapMode) + 1u) % 3u;
            ioParams.toneMapMode = static_cast<ToneMapMode>(next);
        }
        y += rowH + 2.0f * uiScale;
    }
    drawSlider("Exposure", ioParams.exposure, 0.50f, 2.0f, "%.2f");
    drawSlider("Gamma Mult", ioParams.userGamma, 0.50f, 2.20f, "%.2f");

    // Footer status / keybind legend
    const char* footerTxt = !statusBanner_.empty()
                                ? statusBanner_.c_str()
                                : "F11/ESC: Close | F10: Static/Dyn | F12: Shot";
    const float fr = !statusBanner_.empty() ? 0.45f : 0.60f;
    const float fg = !statusBanner_.empty() ? 0.98f : 0.72f;
    const float fb = !statusBanner_.empty() ? 0.65f : 0.80f;
    DrawText(outQuads, innerX, y + 4.0f * uiScale, fontScale, footerTxt, fr, fg, fb);

    mouseJustPressed_ = false;
    mouseJustReleased_ = false;
}

bool GraphicsDebugOverlay::SavePresetIni(const std::filesystem::path& path,
                                         LightingMode mode,
                                         const GraphicsEnhancementParams& p) {
    std::ofstream ofs(path);
    if (!ofs.is_open()) return false;
    ofs << "# Chrome64 Graphics Studio Preset\n";
    ofs << "dynamic_mode=" << (mode == LightingMode::Dynamic ? 1 : 0) << "\n";
    ofs << "enable_sun_csm=" << (p.enableSunCsm ? 1 : 0) << "\n";
    ofs << "sun_shadow_strength=" << p.sunShadowStrength << "\n";
    ofs << "bldg_shadow_floor=" << p.bldgShadowFloor << "\n";
    ofs << "enable_local_shadows=" << (p.enableLocalShadows ? 1 : 0) << "\n";
    ofs << "local_shadow_floor=" << p.localShadowFloor << "\n";
    ofs << "enable_gtao=" << (p.enableGtao ? 1 : 0) << "\n";
    ofs << "gtao_strength=" << p.gtaoStrength << "\n";
    ofs << "gtao_radius_cm=" << p.gtaoRadiusCm << "\n";
    ofs << "gtao_min_floor=" << p.gtaoMinFloor << "\n";
    ofs << "enable_ssgi=" << (p.enableSsgi ? 1 : 0) << "\n";
    ofs << "ssgi_intensity=" << p.ssgiIntensity << "\n";
    ofs << "ssgi_falloff_cm=" << p.ssgiFalloffCm << "\n";
    ofs << "ssgi_emissive_gain=" << p.ssgiEmissiveGain << "\n";
    ofs << "enable_bloom=" << (p.enableBloom ? 1 : 0) << "\n";
    ofs << "bloom_intensity=" << p.bloomIntensity << "\n";
    ofs << "bloom_threshold=" << p.bloomThreshold << "\n";
    ofs << "emissive_hdr_boost=" << p.emissiveHdrBoost << "\n";
    ofs << "enable_specular=" << (p.enableSpecular ? 1 : 0) << "\n";
    ofs << "specular_intensity=" << p.specularIntensity << "\n";
    ofs << "tonemap_mode=" << static_cast<int>(p.toneMapMode) << "\n";
    ofs << "exposure=" << p.exposure << "\n";
    ofs << "user_gamma=" << p.userGamma << "\n";
    ofs << "depth_vis_max_cm=" << p.depthVisMaxCm << "\n";
    return ofs.good();
}

bool GraphicsDebugOverlay::LoadPresetIni(const std::filesystem::path& path,
                                         LightingMode& ioMode,
                                         GraphicsEnhancementParams& ioParams) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return false;
    std::string line;
    bool loadedAny = false;
    while (std::getline(ifs, line)) {
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq);
        const std::string val = line.substr(eq + 1);
        try {
            if (key == "dynamic_mode") ioMode = (std::stoi(val) != 0) ? LightingMode::Dynamic : LightingMode::Static;
            else if (key == "enable_sun_csm") ioParams.enableSunCsm = (std::stoi(val) != 0);
            else if (key == "sun_shadow_strength") ioParams.sunShadowStrength = std::clamp(std::stof(val), 0.0f, 1.0f);
            else if (key == "bldg_shadow_floor") ioParams.bldgShadowFloor = std::clamp(std::stof(val), 0.40f, 1.0f);
            else if (key == "enable_local_shadows") ioParams.enableLocalShadows = (std::stoi(val) != 0);
            else if (key == "local_shadow_floor") ioParams.localShadowFloor = std::clamp(std::stof(val), 0.0f, 0.60f);
            else if (key == "enable_gtao") ioParams.enableGtao = (std::stoi(val) != 0);
            else if (key == "gtao_strength") ioParams.gtaoStrength = std::clamp(std::stof(val), 0.0f, 3.0f);
            else if (key == "gtao_radius_cm") ioParams.gtaoRadiusCm = std::clamp(std::stof(val), 20.0f, 300.0f);
            else if (key == "gtao_min_floor") ioParams.gtaoMinFloor = std::clamp(std::stof(val), 0.05f, 0.90f);
            else if (key == "enable_ssgi") ioParams.enableSsgi = (std::stoi(val) != 0);
            else if (key == "ssgi_intensity") ioParams.ssgiIntensity = std::clamp(std::stof(val), 0.0f, 3.0f);
            else if (key == "ssgi_falloff_cm") ioParams.ssgiFalloffCm = std::clamp(std::stof(val), 80.0f, 900.0f);
            else if (key == "ssgi_emissive_gain") ioParams.ssgiEmissiveGain = std::clamp(std::stof(val), 0.0f, 4.0f);
            else if (key == "enable_bloom") ioParams.enableBloom = (std::stoi(val) != 0);
            else if (key == "bloom_intensity") ioParams.bloomIntensity = std::clamp(std::stof(val), 0.0f, 1.5f);
            else if (key == "bloom_threshold") ioParams.bloomThreshold = std::clamp(std::stof(val), 0.35f, 2.0f);
            else if (key == "emissive_hdr_boost") ioParams.emissiveHdrBoost = std::clamp(std::stof(val), 1.0f, 4.0f);
            else if (key == "enable_specular") ioParams.enableSpecular = (std::stoi(val) != 0);
            else if (key == "specular_intensity") ioParams.specularIntensity = std::clamp(std::stof(val), 0.0f, 3.0f);
            else if (key == "tonemap_mode") ioParams.toneMapMode = static_cast<ToneMapMode>(std::clamp(std::stoi(val), 0, 2));
            else if (key == "exposure") ioParams.exposure = std::clamp(std::stof(val), 0.50f, 2.0f);
            else if (key == "user_gamma") ioParams.userGamma = std::clamp(std::stof(val), 0.50f, 2.20f);
            else if (key == "depth_vis_max_cm") ioParams.depthVisMaxCm = std::clamp(std::stof(val), 400.0f, 20000.0f);
            loadedAny = true;
        } catch (...) {
        }
    }
    return loadedAny;
}

} // namespace chrome::renderer
