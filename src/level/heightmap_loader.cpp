#include "level/heightmap_loader.h"

#include "core/diagnostics.h"

#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>

namespace chrome::level {

bool LoadHeightMapMemory(const uint8_t* data, size_t size, RuntimeHeightMap& outMap, std::string& outError) {
    outMap = {};
    if (!data || size < sizeof(DiskHeightHeader)) {
        outError = "Heightmap buffer is too small for DiskHeightHeader";
        return false;
    }

    DiskHeightHeader hdr{};
    std::memcpy(&hdr, data, sizeof(DiskHeightHeader));

    if (hdr.width == 0 || hdr.height == 0 || hdr.width > 16385 || hdr.height > 16385) {
        outError = "Invalid heightmap dimensions: " + std::to_string(hdr.width) + "x" + std::to_string(hdr.height);
        return false;
    }

    const uint64_t sampleCount = static_cast<uint64_t>(hdr.width) * static_cast<uint64_t>(hdr.height);
    const uint64_t expectedSize = sizeof(DiskHeightHeader) + sampleCount * sizeof(float);
    if (static_cast<uint64_t>(size) != expectedSize) {
        outError = "Heightmap size mismatch: got " + std::to_string(size) + " bytes, expected " + std::to_string(expectedSize);
        return false;
    }

    outMap.width = hdr.width;
    outMap.height = hdr.height;
    outMap.heights.resize(static_cast<size_t>(sampleCount));
    std::memcpy(outMap.heights.data(), data + sizeof(DiskHeightHeader), static_cast<size_t>(sampleCount * sizeof(float)));

    float minH = std::numeric_limits<float>::infinity();
    float maxH = -std::numeric_limits<float>::infinity();
    for (float h : outMap.heights) {
        if (!std::isfinite(h)) {
            outError = "Heightmap contains non-finite float sample";
            return false;
        }
        if (h < minH) minH = h;
        if (h > maxH) maxH = h;
    }
    outMap.min_h = minH;
    outMap.max_h = maxH;
    return true;
}

bool LoadHeightMapFile(const std::filesystem::path& path, RuntimeHeightMap& outMap, std::string& outError) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        outError = "Failed to open heightmap file: " + path.string();
        return false;
    }
    const std::streamsize fileSize = file.tellg();
    if (fileSize < 0) {
        outError = "Failed to query heightmap file size: " + path.string();
        return false;
    }
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> buffer(static_cast<size_t>(fileSize));
    if (fileSize > 0 && !file.read(reinterpret_cast<char*>(buffer.data()), fileSize)) {
        outError = "Failed to read heightmap file: " + path.string();
        return false;
    }

    return LoadHeightMapMemory(buffer.data(), buffer.size(), outMap, outError);
}

} // namespace chrome::level
