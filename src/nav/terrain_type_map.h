#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chrome::nav {

// 8-bit indexed surface type map with 1-px clamp border and PCF 2x2 smooth filter
// (x86 counterpart: CTerrainTypeMap)
// SRC: ChromeEngine2.c:23380-23618 (FUN_1001e920, FUN_1001e980, FUN_1001ea40, FUN_1001eb10),
//      JavaChromeEngine/Module.java:530-543, GameObject.java:4218-4235,
//      docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md §3.2
class RuntimeTerrainTypeMap {
public:
    RuntimeTerrainTypeMap() = default;

    void Clear();
    bool IsValid() const { return width_ > 0 && height_ > 0 && !cells_.empty(); }

    // Loads 8-bit indexed PNG (e.g. Level01_tt.png) with raw palette indices (no RGBA conversion)
    // and builds 1-px clamped border ([0..width+1] x [0..height+1]).
    // SRC: ChromeEngine2.c:23380-23462 (FUN_1001e920)
    bool InitFromPngFile(const std::filesystem::path& pngPath,
                         float originX,
                         float originZ,
                         float sizeX,
                         float sizeZ,
                         std::string& outError);

    // Initializes directly from raw 8-bit index buffer (width x height, row-major) for tests/fallbacks
    // SRC: ChromeEngine2.c:23410-23462
    bool InitFromRawIndices(int32_t width,
                            int32_t height,
                            const uint8_t* rawIndices,
                            float originX,
                            float originZ,
                            float sizeX,
                            float sizeZ);

    // Reads surface index at world (x, z); returns 0..255 or -1 if out of bounds.
    // SRC: ChromeEngine2.c:23490-23540 (FUN_1001ea40)
    int32_t GetTerrainType(float x, float z) const;

    // PCF 2x2 smooth filter testing whether surface equals `value`; returns 1, 0, or -1 if out of bounds.
    // SRC: ChromeEngine2.c:23555-23618 (FUN_1001eb10)
    int32_t GetTerrainTypeSmooth(float x, float z, int32_t value) const;

    // Writes surface index at world (x, z) and refreshes border clamp if on edge.
    // SRC: ChromeEngine2.c:23465-23488 (FUN_1001e980)
    void SetTerrainType(float x, float z, int32_t value);

    int32_t Width() const { return width_; }
    int32_t Height() const { return height_; }
    int32_t PaddedWidth() const { return paddedWidth_; }
    int32_t PaddedHeight() const { return paddedHeight_; }
    float OriginX() const { return originX_; }
    float OriginZ() const { return originZ_; }
    float SizeX() const { return sizeX_; }
    float SizeZ() const { return sizeZ_; }
    const std::vector<uint8_t>& Cells() const { return cells_; }

private:
    uint8_t PaddedCell(int32_t px, int32_t pz) const {
        return cells_[static_cast<size_t>(pz) * static_cast<size_t>(paddedWidth_) +
                      static_cast<size_t>(px)];
    }
    void ReplicateBorders();

    int32_t width_ = 0;
    int32_t height_ = 0;
    int32_t paddedWidth_ = 0;
    int32_t paddedHeight_ = 0;
    float sizeX_ = 0.0f;
    float sizeZ_ = 0.0f;
    float originX_ = 0.0f;
    float originZ_ = 0.0f;
    float halfSizeX_ = 0.0f;
    float halfSizeZ_ = 0.0f;
    float centerX_ = 0.0f;
    float centerZ_ = 0.0f;
    float scaleX_ = 0.0f;
    float scaleZ_ = 0.0f;
    std::vector<uint8_t> cells_;
};

} // namespace chrome::nav
