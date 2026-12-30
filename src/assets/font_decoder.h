#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace chrome::assets {

#pragma pack(push, 1)
struct DiskFontGlyph {
    int32_t width; // +0x00: glyph width in pixels
    float u1;      // +0x04: left U = x / (float)textureWidth
    float v1;      // +0x08: top V = y / (float)textureHeight
    float u2;      // +0x0C: right U = (x + width) / (float)textureWidth
    float v2;      // +0x10: bottom V = (y + fontHeight) / (float)textureHeight
};
static_assert(sizeof(DiskFontGlyph) == 0x14);

struct DiskFontHeader {
    char fontName[64];          // +0x0000: null-terminated ASCII name
    int32_t textureWidth;       // +0x0040: atlas width (power of 2)
    int32_t textureHeight;      // +0x0044: atlas height (power of 2)
    int32_t fontHeight;         // +0x0048: line height in pixels
    DiskFontGlyph glyphs[256];  // +0x004C..+0x144B: 256 * 20 B = 5120 B
    uint32_t hasPixelData;      // +0x144C: 0 = no pixels, != 0 = 32-bit BGRA bitmap follows
};
static_assert(sizeof(DiskFontHeader) == 0x1450);
#pragma pack(pop)

struct RuntimeFontGlyph {
    int32_t width = 0;
    float u1 = 0.0f;
    float v1 = 0.0f;
    float u2 = 0.0f;
    float v2 = 0.0f;

    // Runtime-only mapping state (in original x86 CFontMap: +0x144C..+0x244B)
    int32_t mapL = 0;
    int32_t mapR = 0;
    float origU1 = 0.0f;
    float origU2 = 0.0f;
};

struct RuntimeBitmapFont {
    std::string fontName;
    uint32_t textureWidth = 0;
    uint32_t textureHeight = 0;
    uint32_t fontHeight = 0;
    bool hasPixelData = false;
    std::array<RuntimeFontGlyph, 256> glyphs{};

    // Pixel data converted from disk BGRA [B, G, R, A] to RGBA8888 [R, G, B, A] (uploaded as VK_FORMAT_R8G8B8A8_UNORM).
    std::vector<uint8_t> rgbaPixels;
};

struct RuntimeFontCharMappingEntry {
    uint8_t ch = 0;
    bool isLeft = true; // true = MapL, false = MapR
    int32_t deltaPx = 0;
};

struct RuntimeFontMappingBlock {
    std::string fontName;
    std::vector<RuntimeFontCharMappingEntry> entries;
};

// Loads binary .fnt bitmap font atlas (CFontMap::Load, FUN_100fcb40).
bool LoadFntFile(const std::filesystem::path& path, RuntimeBitmapFont& outFont, std::string& outError);

// Parses FontMapping.scr using the RE-001 script parser.
bool LoadFontMappingScript(const std::filesystem::path& path,
                           std::vector<RuntimeFontMappingBlock>& outBlocks,
                           std::string& outError);

bool ParseFontMappingScriptString(std::string_view content,
                                  const std::filesystem::path& virtualPath,
                                  std::vector<RuntimeFontMappingBlock>& outBlocks,
                                  std::string& outError);

// Applies MapL/MapR character edge adjustment (CFont::ChangeCharMapping, FUN_10107780).
void ApplyFontCharMapping(RuntimeBitmapFont& font, uint8_t ch, bool isLeft, int32_t deltaPx);

// Applies all entries from a FontMapping block to a loaded font.
void ApplyFontMappingBlock(RuntimeBitmapFont& font, const RuntimeFontMappingBlock& block);

// Overrides a single glyph's pixel width (GameObject.ForceFontCharacterWidth).
void ForceFontCharacterWidth(RuntimeBitmapFont& font, uint8_t ch, int32_t width);

} // namespace chrome::assets
