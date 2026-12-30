#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace chrome::nav {

// Binary header of LevelXX.pfm (x86 counterpart: CPathFinder::ReadFromFile / Save)
// SRC: ChromeEngine2.c:122536-122549 (FUN_1010bd40), docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md §3.1
#pragma pack(push, 1)
struct DiskPfmHeader {
    int32_t width;      // +0x00: number of columns (e.g. 3128 in Level01.pfm)
    int32_t height;     // +0x04: number of rows (e.g. 3127 in Level01.pfm)
    float   cellSizeX;  // +0x08: cell size X in cm (48.0f)
    float   cellSizeZ;  // +0x0C: cell size Z in cm (48.0f)
    float   originX;    // +0x10: map origin X in cm (-48.0f)
    float   originZ;    // +0x14: map origin Z in cm (-48.0f)
};
#pragma pack(pop)
static_assert(sizeof(DiskPfmHeader) == 0x18);

// 2D bitmask stamp loaded via Module.LoadStamp or synthesized for object footprint
// SRC: ChromeEngine2.c:121554-121610 (CBitMap2D), JavaChromeEngine/Module.java:498-525
struct RuntimePathStamp {
    int32_t handleId = 0;
    std::string sourcePath;
    int32_t width = 1;
    int32_t height = 1;
    int32_t strideBytes = 1;
    std::vector<uint8_t> bits; // 1 = occupied cell in stamp
};

// PathMap.ini tree stamp size table (Data/PathMap.ini)
// SRC: Data/PathMap.ini:1-29, ChromeEngine2.c:123470-123560
struct RuntimePathMapIni {
    int32_t defaultMeshMapSize = 3;
    std::unordered_map<std::string, int32_t> treeMeshMapSizes; // normalized lowercase path -> size (-1 = trace)
};

// 2D world point returned by FindPath
struct PathPointXZ {
    float x = 0.0f;
    float z = 0.0f;
};

// 1-bit grid navigation map & A* pathfinder (x86 counterpart: CPathFinder + CBitMap2D)
// SRC: ChromeEngine2.c:121554-121610 (FUN_10109bc0/FUN_10109c60),
//      122060-122588 (FUN_1010b1a0..FUN_1010beb0), 113634-113670 (FUN_100f8860)
class RuntimePathMap {
public:
    RuntimePathMap() = default;

    void Clear();
    bool IsValid() const { return width_ > 0 && height_ > 0 && !bits_.empty(); }

    // Loads LevelXX.pfm from disk or memory buffer
    // SRC: ChromeEngine2.c:122517-122588 (FUN_1010bd40)
    bool LoadFromFile(const std::filesystem::path& path, std::string& outError);
    bool LoadFromMemory(const uint8_t* data, size_t size, std::string& outError);

    // Saves current bitmask grid to .pfm format
    // SRC: ChromeEngine2.c:122560-122588 (FUN_1010beb0)
    bool SaveToFile(const std::filesystem::path& path, std::string& outError) const;

    // Parses Data/PathMap.ini
    // SRC: Data/PathMap.ini:1-29, ChromeEngine2.c:123470-123560
    bool LoadPathMapIni(const std::filesystem::path& iniPath, std::string& outError);
    const RuntimePathMapIni& IniConfig() const { return iniConfig_; }

    // Grid metadata
    int32_t Width() const { return width_; }
    int32_t Height() const { return height_; }
    int32_t StrideBits() const { return strideBits_; }
    int32_t StrideBytes() const { return strideBytes_; }
    float CellSizeX() const { return cellSizeX_; }
    float CellSizeZ() const { return cellSizeZ_; }
    float OriginX() const { return originX_; }
    float OriginZ() const { return originZ_; }
    const std::vector<uint8_t>& Bits() const { return bits_; }

    // Coordinate conversion (Chrome cm <-> grid cell)
    // SRC: ChromeEngine2.c:122060-122120 (FUN_1010b1a0)
    void WorldToCell(float worldX, float worldZ, int32_t& outCx, int32_t& outCz) const;
    void CellToWorld(int32_t cx, int32_t cz, float& outWorldX, float& outWorldZ) const;
    bool InBounds(int32_t cx, int32_t cz) const {
        return cx >= 0 && cx < width_ && cz >= 0 && cz < height_;
    }

    // Raw 1-bit cell access (0 = free/moveable, 1 = blocked/occupied)
    // SRC: ChromeEngine2.c:121554-121610 (CBitMap2D)
    bool IsCellBlocked(int32_t cx, int32_t cz) const;
    void SetCellBlocked(int32_t cx, int32_t cz, bool blocked);

    // Square footprint query: [-stampSize/2 .. (stampSize-1)/2]
    // SRC: ChromeEngine2.c:113634-113670 (FUN_100f8860), JavaChromeEngine/GameObject.java:1838-1848
    bool IsPlaceMoveable(float worldX, float worldZ, int32_t stampSize = 1) const;
    bool IsCellStampMoveable(int32_t cx, int32_t cz, int32_t stampSize) const;

    // Dynamic object square stamp operations with optional preserve-bits snapshot
    // SRC: JavaChromeEngine/ControlObject.java:545-585, ChromeEngine2.c:122140-122245
    void PutObjectSquareStamp(float worldX,
                              float worldZ,
                              int32_t stampSize,
                              bool preserve,
                              std::vector<uint8_t>* outSavedBits);
    void RemoveObjectSquareStamp(float worldX,
                                 float worldZ,
                                 int32_t stampSize,
                                 bool preserve,
                                 const std::vector<uint8_t>* savedBits);

    // Module.LoadStamp / IsOverlapped / PutStamp / RemoveStamp
    // SRC: JavaChromeEngine/Module.java:498-525, ChromeEngine2.c:122140-122245
    int32_t LoadStamp(const std::filesystem::path& resolvedPath, const std::string& rawPath);
    const RuntimePathStamp* FindStamp(int32_t stampHandle) const;
    bool IsOverlapped(float worldX, float worldZ, int32_t stampHandle) const;
    void PutStamp(float worldX, float worldZ, int32_t stampHandle);
    void RemoveStamp(float worldX, float worldZ, int32_t stampHandle);

    // Bounded local A* pathfinder on 1-bit grid (PathFinderMaxSteps = 0x14 = 20 -> 41x41 flat grid)
    // SRC: ChromeEngine2.c:121872 (FUN_1010a3a0(this, 0x14)), 122051-122510 (FUN_1010b1a0/FUN_1010b590),
    //      JavaChromeEngine/GameObject.java:1850-1853
    static constexpr int32_t kDefaultMaxSteps = 20;
    bool FindPath(float startX,
                  float startZ,
                  float endX,
                  float endZ,
                  int32_t stampSize,
                  std::vector<PathPointXZ>& outPath,
                  bool temporarilyClearStartStamp = false,
                  int32_t maxSteps = kDefaultMaxSteps);

private:
    struct SearchNode {
        int32_t parentIdx = -1;
        int32_t g = 0;
        int32_t f = 0;
        uint8_t inOpen = 0;
        uint8_t inClosed = 0;
    };

    int32_t width_ = 0;
    int32_t height_ = 0;
    int32_t strideBits_ = 0;
    int32_t strideBytes_ = 0;
    float cellSizeX_ = 48.0f;
    float cellSizeZ_ = 48.0f;
    float invCellSizeX_ = 1.0f / 48.0f;
    float invCellSizeZ_ = 1.0f / 48.0f;
    float originX_ = 0.0f;
    float originZ_ = 0.0f;
    std::vector<uint8_t> bits_;

    // Preallocated scratch buffers for FUN_1010b590 (zero heap allocations per FindPath)
    mutable std::vector<SearchNode> searchGrid_;
    mutable std::vector<int32_t> openHeap_;

    int32_t nextStampHandle_ = 1;
    std::unordered_map<int32_t, RuntimePathStamp> stamps_;
    RuntimePathMapIni iniConfig_{};
};

} // namespace chrome::nav
