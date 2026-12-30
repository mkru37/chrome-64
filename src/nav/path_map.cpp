#include "nav/path_map.h"

#include "script/script_parser.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <queue>

namespace chrome::nav {

namespace {

std::string NormalizeLowerPath(std::string s) {
    for (char& c : s) {
        if (c == '\\') c = '/';
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

// Compute square stamp offsets [-stampSize/2 .. (stampSize-1)/2]
// SRC: ChromeEngine2.c:113634-113670 (FUN_100f8860)
void ComputeStampRange(int32_t stampSize, int32_t& outMinOff, int32_t& outMaxOff) {
    const int32_t sz = (stampSize < 1) ? 1 : stampSize;
    outMinOff = -(sz / 2);
    outMaxOff = (sz - 1) / 2;
}

} // namespace

void RuntimePathMap::Clear() {
    width_ = 0;
    height_ = 0;
    strideBits_ = 0;
    strideBytes_ = 0;
    cellSizeX_ = 48.0f;
    cellSizeZ_ = 48.0f;
    invCellSizeX_ = 1.0f / 48.0f;
    invCellSizeZ_ = 1.0f / 48.0f;
    originX_ = 0.0f;
    originZ_ = 0.0f;
    bits_.clear();
    stamps_.clear();
    nextStampHandle_ = 1;
}

bool RuntimePathMap::LoadFromMemory(const uint8_t* data, size_t size, std::string& outError) {
    // SRC: ChromeEngine2.c:122517-122588 (FUN_1010bd40 CPathFinder::ReadFromFile),
    //      121554-121610 (FUN_10109bc0/FUN_10109c60: strideBits = (w+7)&~7, strideBytes = (w+7)>>3)
    Clear();
    if (!data || size < sizeof(DiskPfmHeader)) {
        outError = "PFM buffer too small for DiskPfmHeader (24 bytes)";
        return false;
    }

    DiskPfmHeader hdr{};
    std::memcpy(&hdr, data, sizeof(DiskPfmHeader));

    if (hdr.width <= 0 || hdr.height <= 0 ||
        !std::isfinite(hdr.cellSizeX) || !std::isfinite(hdr.cellSizeZ) ||
        hdr.cellSizeX <= 0.0f || hdr.cellSizeZ <= 0.0f ||
        !std::isfinite(hdr.originX) || !std::isfinite(hdr.originZ)) {
        outError = "Invalid DiskPfmHeader values";
        return false;
    }

    const int32_t strideBits = (hdr.width + 7) & ~7;
    const int32_t strideBytes = (hdr.width + 7) >> 3;
    const size_t expectedBitBytes = static_cast<size_t>(strideBytes) * static_cast<size_t>(hdr.height);
    if (size < sizeof(DiskPfmHeader) + expectedBitBytes) {
        outError = "PFM buffer truncated: expected " +
                   std::to_string(sizeof(DiskPfmHeader) + expectedBitBytes) +
                   " bytes, got " + std::to_string(size);
        return false;
    }

    width_ = hdr.width;
    height_ = hdr.height;
    strideBits_ = strideBits;
    strideBytes_ = strideBytes;
    cellSizeX_ = hdr.cellSizeX;
    cellSizeZ_ = hdr.cellSizeZ;
    invCellSizeX_ = 1.0f / cellSizeX_;
    invCellSizeZ_ = 1.0f / cellSizeZ_;
    originX_ = hdr.originX;
    originZ_ = hdr.originZ;
    bits_.assign(data + sizeof(DiskPfmHeader), data + sizeof(DiskPfmHeader) + expectedBitBytes);
    return true;
}

bool RuntimePathMap::LoadFromFile(const std::filesystem::path& path, std::string& outError) {
    // SRC: ChromeEngine2.c:122517-122588 (FUN_1010bd40)
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        outError = "Failed to open PFM file: " + path.string();
        return false;
    }
    const std::streamsize fileSize = in.tellg();
    if (fileSize < static_cast<std::streamsize>(sizeof(DiskPfmHeader))) {
        outError = "PFM file shorter than DiskPfmHeader: " + path.string();
        return false;
    }
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(fileSize));
    if (!in.read(reinterpret_cast<char*>(buf.data()), fileSize)) {
        outError = "Failed to read PFM file: " + path.string();
        return false;
    }
    return LoadFromMemory(buf.data(), buf.size(), outError);
}

bool RuntimePathMap::SaveToFile(const std::filesystem::path& path, std::string& outError) const {
    // SRC: ChromeEngine2.c:122560-122588 (FUN_1010beb0 CPathFinder::Save)
    if (!IsValid()) {
        outError = "Cannot save empty RuntimePathMap";
        return false;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        outError = "Failed to open PFM file for writing: " + path.string();
        return false;
    }
    DiskPfmHeader hdr{};
    hdr.width = width_;
    hdr.height = height_;
    hdr.cellSizeX = cellSizeX_;
    hdr.cellSizeZ = cellSizeZ_;
    hdr.originX = originX_;
    hdr.originZ = originZ_;
    out.write(reinterpret_cast<const char*>(&hdr), sizeof(DiskPfmHeader));
    out.write(reinterpret_cast<const char*>(bits_.data()), static_cast<std::streamsize>(bits_.size()));
    if (!out.good()) {
        outError = "Failed to write PFM payload to: " + path.string();
        return false;
    }
    return true;
}

bool RuntimePathMap::LoadPathMapIni(const std::filesystem::path& iniPath, std::string& outError) {
    // SRC: Data/PathMap.ini:1-29, ChromeEngine2.c:123470-123560
    iniConfig_ = RuntimePathMapIni{};
    chrome::script::RuntimeScriptParser parser;
    std::vector<chrome::script::RuntimeScriptNode> nodes;
    if (!parser.ParseFile(iniPath, nodes, outError)) {
        return false;
    }
    for (const auto& node : nodes) {
        if (node.NameEquals("DefaultMeshMapSize") && !node.params.empty()) {
            iniConfig_.defaultMeshMapSize = node.params[0].AsInt();
        } else if (node.NameEquals("TreeMeshMapSize") && node.params.size() >= 2) {
            iniConfig_.treeMeshMapSizes[NormalizeLowerPath(node.params[0].AsString())] =
                node.params[1].AsInt();
        }
    }
    return true;
}

void RuntimePathMap::WorldToCell(float worldX, float worldZ, int32_t& outCx, int32_t& outCz) const {
    // SRC: ChromeEngine2.c:122060-122120 (FUN_1010b1a0)
    outCx = static_cast<int32_t>(std::floor((worldX - originX_) * invCellSizeX_));
    outCz = static_cast<int32_t>(std::floor((worldZ - originZ_) * invCellSizeZ_));
}

void RuntimePathMap::CellToWorld(int32_t cx, int32_t cz, float& outWorldX, float& outWorldZ) const {
    // SRC: ChromeEngine2.c:122060-122120 (FUN_1010b1a0), docs/re/RE-033 §3.2
    outWorldX = originX_ + (static_cast<float>(cx) + 0.5f) * cellSizeX_;
    outWorldZ = originZ_ + (static_cast<float>(cz) + 0.5f) * cellSizeZ_;
}

bool RuntimePathMap::IsCellBlocked(int32_t cx, int32_t cz) const {
    // SRC: ChromeEngine2.c:121554-121610 (CBitMap2D: bit 0 = free, 1 = occupied)
    if (!InBounds(cx, cz)) {
        return true;
    }
    const size_t byteIdx = static_cast<size_t>(cz) * static_cast<size_t>(strideBytes_) +
                           static_cast<size_t>(cx >> 3);
    const uint8_t mask = static_cast<uint8_t>(1u << (cx & 7));
    return (bits_[byteIdx] & mask) != 0u;
}

void RuntimePathMap::SetCellBlocked(int32_t cx, int32_t cz, bool blocked) {
    // SRC: ChromeEngine2.c:121554-121610 (CBitMap2D)
    if (!InBounds(cx, cz)) {
        return;
    }
    const size_t byteIdx = static_cast<size_t>(cz) * static_cast<size_t>(strideBytes_) +
                           static_cast<size_t>(cx >> 3);
    const uint8_t mask = static_cast<uint8_t>(1u << (cx & 7));
    if (blocked) {
        bits_[byteIdx] |= mask;
    } else {
        bits_[byteIdx] &= static_cast<uint8_t>(~mask);
    }
}

bool RuntimePathMap::IsCellStampMoveable(int32_t cx, int32_t cz, int32_t stampSize) const {
    // SRC: ChromeEngine2.c:113634-113670 (FUN_100f8860: square [-stampSize/2 .. (stampSize-1)/2])
    if (!IsValid()) {
        return true;
    }
    int32_t minOff = 0, maxOff = 0;
    ComputeStampRange(stampSize, minOff, maxOff);
    for (int32_t dz = minOff; dz <= maxOff; ++dz) {
        for (int32_t dx = minOff; dx <= maxOff; ++dx) {
            if (IsCellBlocked(cx + dx, cz + dz)) {
                return false;
            }
        }
    }
    return true;
}

bool RuntimePathMap::IsPlaceMoveable(float worldX, float worldZ, int32_t stampSize) const {
    // SRC: ChromeEngine2.c:113634-113670 (FUN_100f8860), JavaChromeEngine/GameObject.java:1838-1848
    if (!IsValid()) {
        return true;
    }
    int32_t cx = 0, cz = 0;
    WorldToCell(worldX, worldZ, cx, cz);
    return IsCellStampMoveable(cx, cz, stampSize);
}

void RuntimePathMap::PutObjectSquareStamp(float worldX,
                                          float worldZ,
                                          int32_t stampSize,
                                          bool preserve,
                                          std::vector<uint8_t>* outSavedBits) {
    // SRC: JavaChromeEngine/ControlObject.java:545-585, ChromeEngine2.c:122140-122245
    if (!IsValid()) {
        return;
    }
    int32_t cx = 0, cz = 0;
    WorldToCell(worldX, worldZ, cx, cz);
    int32_t minOff = 0, maxOff = 0;
    ComputeStampRange(stampSize, minOff, maxOff);

    if (preserve && outSavedBits) {
        const size_t side = static_cast<size_t>(maxOff - minOff + 1);
        outSavedBits->assign(side * side, 0u);
        size_t idx = 0;
        for (int32_t dz = minOff; dz <= maxOff; ++dz) {
            for (int32_t dx = minOff; dx <= maxOff; ++dx) {
                (*outSavedBits)[idx++] = IsCellBlocked(cx + dx, cz + dz) ? 1u : 0u;
                SetCellBlocked(cx + dx, cz + dz, true);
            }
        }
        return;
    }

    for (int32_t dz = minOff; dz <= maxOff; ++dz) {
        for (int32_t dx = minOff; dx <= maxOff; ++dx) {
            SetCellBlocked(cx + dx, cz + dz, true);
        }
    }
}

void RuntimePathMap::RemoveObjectSquareStamp(float worldX,
                                             float worldZ,
                                             int32_t stampSize,
                                             bool preserve,
                                             const std::vector<uint8_t>* savedBits) {
    // SRC: JavaChromeEngine/ControlObject.java:545-585, ChromeEngine2.c:122140-122245
    if (!IsValid()) {
        return;
    }
    int32_t cx = 0, cz = 0;
    WorldToCell(worldX, worldZ, cx, cz);
    int32_t minOff = 0, maxOff = 0;
    ComputeStampRange(stampSize, minOff, maxOff);
    const size_t side = static_cast<size_t>(maxOff - minOff + 1);
    const bool useSaved = preserve && savedBits && savedBits->size() == side * side;

    size_t idx = 0;
    for (int32_t dz = minOff; dz <= maxOff; ++dz) {
        for (int32_t dx = minOff; dx <= maxOff; ++dx) {
            const bool restoreBlocked = useSaved ? ((*savedBits)[idx] != 0u) : false;
            SetCellBlocked(cx + dx, cz + dz, restoreBlocked);
            ++idx;
        }
    }
}

int32_t RuntimePathMap::LoadStamp(const std::filesystem::path& resolvedPath, const std::string& rawPath) {
    // SRC: JavaChromeEngine/Module.java:498-525, ChromeEngine2.c:122140-122245 (FUN_1010b4a0/b510)
    // Reuse existing stamp if already loaded for the same raw path
    const std::string key = NormalizeLowerPath(rawPath);
    for (const auto& kv : stamps_) {
        if (kv.second.sourcePath == key) {
            return kv.first;
        }
    }

    RuntimePathStamp stamp{};
    stamp.handleId = nextStampHandle_++;
    stamp.sourcePath = key;

    // Attempt to read binary .pfm-compatible stamp or simple bitmask file if present
    if (!resolvedPath.empty() && std::filesystem::exists(resolvedPath)) {
        std::string err;
        RuntimePathMap tmp;
        if (tmp.LoadFromFile(resolvedPath, err)) {
            stamp.width = tmp.Width();
            stamp.height = tmp.Height();
            stamp.strideBytes = tmp.StrideBytes();
            stamp.bits = tmp.Bits();
            stamps_[stamp.handleId] = std::move(stamp);
            return stamp.handleId;
        }
    }

    // Fallback: allocate square stamp using PathMap.ini tree size or default 1x1 cell
    int32_t sz = 1;
    if (auto it = iniConfig_.treeMeshMapSizes.find(key); it != iniConfig_.treeMeshMapSizes.end() && it->second > 0) {
        sz = it->second;
    }
    stamp.width = sz;
    stamp.height = sz;
    stamp.strideBytes = (sz + 7) >> 3;
    stamp.bits.assign(static_cast<size_t>(stamp.strideBytes) * static_cast<size_t>(stamp.height), 0xFFu);
    stamps_[stamp.handleId] = std::move(stamp);
    return stamp.handleId;
}

const RuntimePathStamp* RuntimePathMap::FindStamp(int32_t stampHandle) const {
    auto it = stamps_.find(stampHandle);
    return (it != stamps_.end()) ? &it->second : nullptr;
}

bool RuntimePathMap::IsOverlapped(float worldX, float worldZ, int32_t stampHandle) const {
    // SRC: JavaChromeEngine/Module.java:502-508, ChromeEngine2.c:122140-122245 (FUN_1010b4a0)
    if (!IsValid()) {
        return false;
    }
    const RuntimePathStamp* stamp = FindStamp(stampHandle);
    if (!stamp || stamp->width <= 0 || stamp->height <= 0) {
        return false;
    }
    int32_t cx = 0, cz = 0;
    WorldToCell(worldX, worldZ, cx, cz);
    const int32_t halfW = stamp->width / 2;
    const int32_t halfH = stamp->height / 2;

    for (int32_t sz = 0; sz < stamp->height; ++sz) {
        for (int32_t sx = 0; sx < stamp->width; ++sx) {
            const size_t sByte = static_cast<size_t>(sz) * static_cast<size_t>(stamp->strideBytes) +
                                 static_cast<size_t>(sx >> 3);
            const uint8_t sMask = static_cast<uint8_t>(1u << (sx & 7));
            if (sByte < stamp->bits.size() && (stamp->bits[sByte] & sMask) != 0u) {
                if (IsCellBlocked(cx + sx - halfW, cz + sz - halfH)) {
                    return true;
                }
            }
        }
    }
    return false;
}

void RuntimePathMap::PutStamp(float worldX, float worldZ, int32_t stampHandle) {
    // SRC: JavaChromeEngine/Module.java:510-515, ChromeEngine2.c:122140-122245 (FUN_1010b510)
    if (!IsValid()) {
        return;
    }
    const RuntimePathStamp* stamp = FindStamp(stampHandle);
    if (!stamp || stamp->width <= 0 || stamp->height <= 0) {
        return;
    }
    int32_t cx = 0, cz = 0;
    WorldToCell(worldX, worldZ, cx, cz);
    const int32_t halfW = stamp->width / 2;
    const int32_t halfH = stamp->height / 2;

    for (int32_t sz = 0; sz < stamp->height; ++sz) {
        for (int32_t sx = 0; sx < stamp->width; ++sx) {
            const size_t sByte = static_cast<size_t>(sz) * static_cast<size_t>(stamp->strideBytes) +
                                 static_cast<size_t>(sx >> 3);
            const uint8_t sMask = static_cast<uint8_t>(1u << (sx & 7));
            if (sByte < stamp->bits.size() && (stamp->bits[sByte] & sMask) != 0u) {
                SetCellBlocked(cx + sx - halfW, cz + sz - halfH, true);
            }
        }
    }
}

void RuntimePathMap::RemoveStamp(float worldX, float worldZ, int32_t stampHandle) {
    // SRC: JavaChromeEngine/Module.java:517-522, ChromeEngine2.c:122140-122245 (FUN_1010b590)
    if (!IsValid()) {
        return;
    }
    const RuntimePathStamp* stamp = FindStamp(stampHandle);
    if (!stamp || stamp->width <= 0 || stamp->height <= 0) {
        return;
    }
    int32_t cx = 0, cz = 0;
    WorldToCell(worldX, worldZ, cx, cz);
    const int32_t halfW = stamp->width / 2;
    const int32_t halfH = stamp->height / 2;

    for (int32_t sz = 0; sz < stamp->height; ++sz) {
        for (int32_t sx = 0; sx < stamp->width; ++sx) {
            const size_t sByte = static_cast<size_t>(sz) * static_cast<size_t>(stamp->strideBytes) +
                                 static_cast<size_t>(sx >> 3);
            const uint8_t sMask = static_cast<uint8_t>(1u << (sx & 7));
            if (sByte < stamp->bits.size() && (stamp->bits[sByte] & sMask) != 0u) {
                SetCellBlocked(cx + sx - halfW, cz + sz - halfH, false);
            }
        }
    }
}

bool RuntimePathMap::FindPath(float startX,
                              float startZ,
                              float endX,
                              float endZ,
                              int32_t stampSize,
                              std::vector<PathPointXZ>& outPath,
                              bool temporarilyClearStartStamp,
                              int32_t maxSteps) {
    // Bounded local-window A* on CBitMap2D (PathFinderMaxSteps = 0x14 = 20 -> 41x41 flat grid,
    // integer step cost g+1, Manhattan heuristic, early exit on goal OR window border).
    // SRC: ChromeEngine2.c:121872 (FUN_1010a3a0(this, 0x14)), 122051-122510 (FUN_1010b1a0/FUN_1010b590/FUN_1010bb60),
    //      JavaChromeEngine/GameObject.java:1850-1853
    outPath.clear();
    if (!IsValid()) {
        return false;
    }

    int32_t sx = 0, sz = 0, ex = 0, ez = 0;
    WorldToCell(startX, startZ, sx, sz);
    WorldToCell(endX, endZ, ex, ez);
    if (!InBounds(sx, sz) || !InBounds(ex, ez)) {
        return false;
    }

    // Temporarily clear caller's own stamp at start position if requested, then restore on exit
    // SRC: ChromeEngine2.c:122089-122146 (FUN_1010b1a0)
    std::vector<uint8_t> savedStartBits;
    int32_t minOff = 0, maxOff = 0;
    ComputeStampRange(stampSize, minOff, maxOff);
    if (temporarilyClearStartStamp) {
        const size_t side = static_cast<size_t>(maxOff - minOff + 1);
        savedStartBits.assign(side * side, 0u);
        size_t idx = 0;
        for (int32_t dz = minOff; dz <= maxOff; ++dz) {
            for (int32_t dx = minOff; dx <= maxOff; ++dx) {
                savedStartBits[idx++] = IsCellBlocked(sx + dx, sz + dz) ? 1u : 0u;
                SetCellBlocked(sx + dx, sz + dz, false);
            }
        }
    }

    auto restoreStartStamp = [&]() {
        if (!temporarilyClearStartStamp) return;
        size_t idx = 0;
        for (int32_t dz = minOff; dz <= maxOff; ++dz) {
            for (int32_t dx = minOff; dx <= maxOff; ++dx) {
                SetCellBlocked(sx + dx, sz + dz, savedStartBits[idx++] != 0u);
            }
        }
    };

    if (sx == ex && sz == ez) {
        outPath.push_back({startX, startZ});
        outPath.push_back({endX, endZ});
        restoreStartStamp();
        return true;
    }

    // Local window [-R .. +R] centered at (sx, sz), side = 2*R + 1 (default R = 20 -> 41x41 = 1681 nodes)
    // SRC: ChromeEngine2.c:121913-121940 (FUN_1010a3a0), 122284-122324 (FUN_1010b590)
    const int32_t radius = std::max<int32_t>(1, maxSteps);
    const int32_t side = radius * 2 + 1;
    const size_t gridCount = static_cast<size_t>(side) * static_cast<size_t>(side);
    searchGrid_.resize(gridCount);
    std::memset(searchGrid_.data(), 0, gridCount * sizeof(SearchNode));

    openHeap_.clear();
    if (openHeap_.capacity() < gridCount + 1u) {
        openHeap_.reserve(gridCount + 1u);
    }
    openHeap_.push_back(-1); // 1-based binary min-heap (matches FUN_1010b590 this+0x20)

    auto heapPush = [&](int32_t nodeIdx) {
        // SRC: ChromeEngine2.c:122368-122379 (FUN_1010b590 min-heap sift-up)
        const int32_t fVal = searchGrid_[static_cast<size_t>(nodeIdx)].f;
        openHeap_.push_back(nodeIdx);
        size_t pos = openHeap_.size() - 1u;
        while (pos > 1u) {
            const size_t parent = pos >> 1;
            const int32_t parentNode = openHeap_[parent];
            if (searchGrid_[static_cast<size_t>(parentNode)].f < fVal) {
                break;
            }
            openHeap_[pos] = parentNode;
            pos = parent;
        }
        openHeap_[pos] = nodeIdx;
    };

    auto heapPop = [&]() -> int32_t {
        // SRC: ChromeEngine2.c:122313-122315 (FUN_1010c860 min-heap pop)
        const int32_t topIdx = openHeap_[1];
        const int32_t lastIdx = openHeap_.back();
        openHeap_.pop_back();
        const size_t n = openHeap_.size() - 1u;
        if (n >= 1u) {
            const int32_t lastF = searchGrid_[static_cast<size_t>(lastIdx)].f;
            size_t pos = 1u;
            while (true) {
                size_t left = pos << 1;
                if (left > n) break;
                size_t best = left;
                if (left + 1u <= n &&
                    searchGrid_[static_cast<size_t>(openHeap_[left + 1u])].f <
                        searchGrid_[static_cast<size_t>(openHeap_[left])].f) {
                    best = left + 1u;
                }
                if (lastF <= searchGrid_[static_cast<size_t>(openHeap_[best])].f) {
                    break;
                }
                openHeap_[pos] = openHeap_[best];
                pos = best;
            }
            openHeap_[pos] = lastIdx;
        }
        return topIdx;
    };

    auto manhattan = [](int32_t ax, int32_t az, int32_t bx, int32_t bz) -> int32_t {
        return std::abs(ax - bx) + std::abs(az - bz);
    };

    const int32_t startIdx = radius * side + radius;
    const int32_t startH = manhattan(sx, sz, ex, ez);
    searchGrid_[static_cast<size_t>(startIdx)].parentIdx = -1;
    searchGrid_[static_cast<size_t>(startIdx)].g = 0;
    searchGrid_[static_cast<size_t>(startIdx)].f = startH;
    searchGrid_[static_cast<size_t>(startIdx)].inOpen = 1;
    heapPush(startIdx);

    static constexpr int32_t kDirs[8][2] = {
        { 1,  0}, {-1,  0}, { 0,  1}, { 0, -1},
        { 1,  1}, { 1, -1}, {-1,  1}, {-1, -1}
    };

    int32_t bestIdx = startIdx;
    int32_t bestH = startH;

    // SRC: ChromeEngine2.c:122311-122439 (FUN_1010b590 A* main loop)
    while (openHeap_.size() > 1u) {
        const int32_t curIdx = heapPop();
        SearchNode& curNode = searchGrid_[static_cast<size_t>(curIdx)];
        curNode.inOpen = 0;

        const int32_t lx = curIdx % side;
        const int32_t lz = curIdx / side;
        const int32_t wx = (sx - radius) + lx;
        const int32_t wz = (sz - radius) + lz;

        const int32_t curH = manhattan(wx, wz, ex, ez);
        if (curH < bestH) {
            bestH = curH;
            bestIdx = curIdx;
        }

        // Stop immediately on reaching goal OR touching the local window border (lx==0 || lx==2*R || lz==0 || lz==2*R)
        // SRC: ChromeEngine2.c:122320-122323 (FUN_1010b590)
        if (wx == ex && wz == ez) {
            bestIdx = curIdx;
            break;
        }
        if (lx == 0 || lx == radius * 2 || lz == 0 || lz == radius * 2) {
            if (curH <= bestH) {
                bestIdx = curIdx;
            }
            break;
        }

        const int32_t nextG = curNode.g + 1;

        for (int d = 0; d < 8; ++d) {
            const int32_t dx = kDirs[d][0];
            const int32_t dz = kDirs[d][1];
            const int32_t nlx = lx + dx;
            const int32_t nlz = lz + dz;
            const int32_t nwx = wx + dx;
            const int32_t nwz = wz + dz;
            if (!InBounds(nwx, nwz)) {
                continue;
            }
            if (!IsCellStampMoveable(nwx, nwz, stampSize)) {
                continue;
            }
            // Prevent diagonal corner cutting across blocked orthogonal neighbors
            // SRC: ChromeEngine2.c:122392-122430 (FUN_1010b590)
            if (d >= 4) {
                if (!IsCellStampMoveable(wx + dx, wz, stampSize) ||
                    !IsCellStampMoveable(wx, wz + dz, stampSize)) {
                    continue;
                }
            }

            const int32_t nIdx = nlz * side + nlx;
            SearchNode& nNode = searchGrid_[static_cast<size_t>(nIdx)];
            if ((nNode.inOpen == 0 && nNode.inClosed == 0) || nextG < nNode.g) {
                nNode.parentIdx = curIdx;
                nNode.g = nextG;
                nNode.f = nextG + manhattan(nwx, nwz, ex, ez);
                if (nNode.inClosed != 0) {
                    nNode.inClosed = 0;
                }
                if (nNode.inOpen == 0) {
                    nNode.inOpen = 1;
                    heapPush(nIdx);
                }
            }
        }

        curNode.inClosed = 1;
    }

    restoreStartStamp();

    if (bestIdx == startIdx) {
        return false;
    }

    // Reconstruct cell path and collapse collinear segments (FUN_1010bb60)
    // SRC: ChromeEngine2.c:122443-122510 (FUN_1010bb60)
    std::vector<std::pair<int32_t, int32_t>> cells;
    int32_t walk = bestIdx;
    int32_t guard = static_cast<int32_t>(gridCount) + 1;
    while (walk >= 0 && guard-- > 0) {
        const int32_t wlx = walk % side;
        const int32_t wlz = walk / side;
        cells.emplace_back((sx - radius) + wlx, (sz - radius) + wlz);
        if (walk == startIdx) break;
        walk = searchGrid_[static_cast<size_t>(walk)].parentIdx;
    }
    std::reverse(cells.begin(), cells.end());

    outPath.reserve(cells.size());
    for (size_t i = 0; i < cells.size(); ++i) {
        if (i > 0 && i + 1 < cells.size()) {
            const int32_t dx1 = cells[i].first - cells[i - 1].first;
            const int32_t dz1 = cells[i].second - cells[i - 1].second;
            const int32_t dx2 = cells[i + 1].first - cells[i].first;
            const int32_t dz2 = cells[i + 1].second - cells[i].second;
            if (dx1 == dx2 && dz1 == dz2) {
                continue;
            }
        }
        float wx = 0.0f, wz = 0.0f;
        CellToWorld(cells[i].first, cells[i].second, wx, wz);
        outPath.push_back({wx, wz});
    }
    return !outPath.empty();
}

} // namespace chrome::nav
