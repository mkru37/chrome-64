#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chrome::assets {

inline constexpr uint32_t kTexMagic = 0xBCDAAF01u;

#pragma pack(push, 1)
struct DiskTexHeader {
    uint32_t magic;  // +0x00: 0xBCDAAF01
    uint32_t format; // +0x04: 1 or 2 = DXT1 ('1TXD'), 3 = DXT3 ('3TXD'), 4 = DXT5 ('5TXD')
    int32_t width;   // +0x08: base mip width (mip 0)
    int32_t height;  // +0x0C: base mip height (mip 0)
};
static_assert(sizeof(DiskTexHeader) == 0x10);

struct DiskTexMipHeader {
    uint32_t flagsOrLevel; // +0x00: 4 B (usually 0 in original files)
    uint32_t dataSize;     // +0x04: exact byte size of compressed mip data
};
static_assert(sizeof(DiskTexMipHeader) == 0x08);

// 18-byte uncompressed TGA header (SaveImage / LoadTga).
// SRC: ChromeEngine2.c:209648-209695, docs/re/RE-029-save-load-and-quicksave.md §3.4
struct DiskTgaHeader {
    uint8_t id_length;
    uint8_t color_map_type;
    uint8_t image_type;      // 2 = uncompressed true-color (24-bit BGR or 32-bit BGRA)
    uint16_t color_map_first;
    uint16_t color_map_length;
    uint8_t color_map_bpp;
    uint16_t x_origin;
    uint16_t y_origin;
    uint16_t width;
    uint16_t height;
    uint8_t bpp;             // 24 or 32
    uint8_t descriptor;      // bit 5 (0x20): 1 = top-down, 0 = bottom-up
};
static_assert(sizeof(DiskTgaHeader) == 0x12);
#pragma pack(pop)

// Matches return codes of FUN_101e7770 in ChromeEngine2.dll
enum class DetectedImageFormat : int32_t {
    Unknown = -1,
    Jpeg = 0,
    Png = 1,
    Tga = 2,
    Tmap = 3,
    Tex = 4,
};

enum class TextureFormat : uint32_t {
    Unknown = 0,
    Gray8,
    RGB8,
    RGBA8,
    DXT1,
    DXT3,
    DXT5,
};

struct RuntimeMipLevel {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t flagsOrLevel = 0;
    std::vector<uint8_t> data;
};

struct RuntimeTexture {
    TextureFormat format = TextureFormat::Unknown;
    uint32_t width = 0;
    uint32_t height = 0;
    bool hasAlpha = false;
    std::vector<RuntimeMipLevel> mips;
};

const char* DetectedImageFormatName(DetectedImageFormat format);
const char* TextureFormatName(TextureFormat format);

// Detects image format from the first >= 16 bytes of a file (FUN_101e7770).
DetectedImageFormat DetectImageFormat(const uint8_t* data, size_t size);
DetectedImageFormat DetectImageFormatFile(const std::filesystem::path& path, std::string& outError);

// Decodes Chrome proprietary .tex file with full DXT1/DXT3/DXT5 mip chain (FUN_101e7fc0).
bool LoadTexFile(const std::filesystem::path& path, RuntimeTexture& outTexture, std::string& outError);

// Decodes 8-bit PNG file into RuntimeTexture (Gray8 / RGB8 / RGBA8) (FUN_101e7b70).
bool LoadPngFile(const std::filesystem::path& path, RuntimeTexture& outTexture, std::string& outError);

// Decodes JPEG file into RuntimeTexture (Gray8 / RGB8 / RGBA8) via WIC (RE-021).
bool LoadJpegFile(const std::filesystem::path& path, RuntimeTexture& outTexture, std::string& outError);

// Decodes uncompressed 24/32-bit TGA file (top-down or bottom-up) into RuntimeTexture (RE-029).
bool LoadTgaFile(const std::filesystem::path& path, RuntimeTexture& outTexture, std::string& outError);

// Auto-detects format and dispatches to the appropriate decoder.
bool LoadImageFile(const std::filesystem::path& path, RuntimeTexture& outTexture, std::string& outError);

// Software BC1 (DXT1) / BC2 (DXT3) / BC3 (DXT5) decompression to RGBA8888.
bool DecodeDxtMipToRgba8(const RuntimeMipLevel& mip,
                         TextureFormat format,
                         std::vector<uint8_t>& outRgba8,
                         std::string& outError);

// Encodes an RGBA8888 buffer to a PNG file via Windows WIC (for F12 / headless frame diagnostics).
bool SaveRgba8Png(const std::filesystem::path& path,
                  uint32_t width,
                  uint32_t height,
                  const uint8_t* rgbaPixels,
                  std::string& outError);

} // namespace chrome::assets
