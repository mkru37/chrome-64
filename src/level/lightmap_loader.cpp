#include "level/lightmap_loader.h"

#include <cstring>

namespace chrome::level {

namespace {

class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    size_t Position() const { return pos_; }
    size_t Remaining() const { return size_ - pos_; }
    bool AtEnd() const { return pos_ >= size_; }

    template <typename T>
    bool Read(T& outVal) {
        if (Remaining() < sizeof(T)) return false;
        std::memcpy(&outVal, data_ + pos_, sizeof(T));
        pos_ += sizeof(T);
        return true;
    }

    bool ReadBytes(void* dst, size_t byteCount) {
        if (Remaining() < byteCount) return false;
        if (byteCount > 0) {
            std::memcpy(dst, data_ + pos_, byteCount);
            pos_ += byteCount;
        }
        return true;
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t pos_ = 0;
};

std::string ReadFixedString32(const char buf[32]) {
    size_t len = 0;
    while (len < 32 && buf[len] != '\0') {
        ++len;
    }
    return std::string(buf, len);
}

} // namespace

bool LoadLightmapMemory(const uint8_t* data, size_t size, RuntimeLightmapFile& outLmap, std::string& outError) {
    outLmap = {};
    outLmap.total_bytes = size;

    if (!data || size < sizeof(DiskLmapHeader)) {
        outError = "Lightmap buffer too small for DiskLmapHeader";
        return false;
    }

    ByteReader br(data, size);
    DiskLmapHeader hdr{};
    if (!br.Read(hdr)) {
        outError = "Failed to read DiskLmapHeader";
        return false;
    }

    if (hdr.magic != kLmapMagic) {
        outError = "Invalid .lmap magic (expected 0x12FE1001)";
        return false;
    }

    outLmap.object_id = hdr.object_id;
    outLmap.magic = hdr.magic;

    while (!br.AtEnd()) {
        RuntimeLightmapEntity entity{};
        char rawName[32]{};
        if (!br.ReadBytes(rawName, sizeof(rawName))) {
            outError = "Truncated .lmap entity element_name";
            return false;
        }
        entity.element_name = ReadFixedString32(rawName);

        uint32_t surfaceCount = 0;
        if (!br.Read(surfaceCount) || surfaceCount > 4096) {
            outError = "Invalid or truncated .lmap surface_count in entity '" + entity.element_name + "'";
            return false;
        }

        entity.surfaces.reserve(surfaceCount);
        for (uint32_t s = 0; s < surfaceCount; ++s) {
            RuntimeLightmapSurface surf{};
            if (!br.Read(surf.material_index) ||
                !br.Read(surf.vertex_count) ||
                !br.Read(surf.index_count)) {
                outError = "Truncated .lmap surface header in entity '" + entity.element_name + "'";
                return false;
            }

            const uint64_t posBytes = static_cast<uint64_t>(surf.vertex_count) * 3 * sizeof(float);
            const uint64_t normBytes = static_cast<uint64_t>(surf.vertex_count) * 3 * sizeof(float);
            const uint64_t uvChanBytes = static_cast<uint64_t>(surf.vertex_count) * 2 * sizeof(float);
            const uint64_t idxBytes = static_cast<uint64_t>(surf.index_count) * sizeof(uint16_t);
            const uint64_t totalSurfBytes = posBytes + normBytes + 4 * uvChanBytes + idxBytes;
            if (totalSurfBytes > br.Remaining()) {
                outError = "Truncated .lmap surface geometry in entity '" + entity.element_name + "'";
                return false;
            }

            surf.positions.resize(static_cast<size_t>(surf.vertex_count) * 3);
            if (!br.ReadBytes(surf.positions.data(), static_cast<size_t>(posBytes))) return false;

            surf.normals.resize(static_cast<size_t>(surf.vertex_count) * 3);
            if (!br.ReadBytes(surf.normals.data(), static_cast<size_t>(normBytes))) return false;

            for (size_t c = 0; c < 4; ++c) {
                surf.uvs[c].resize(static_cast<size_t>(surf.vertex_count) * 2);
                if (!br.ReadBytes(surf.uvs[c].data(), static_cast<size_t>(uvChanBytes))) return false;
            }

            surf.indices.resize(surf.index_count);
            if (!br.ReadBytes(surf.indices.data(), static_cast<size_t>(idxBytes))) return false;

            entity.surfaces.push_back(std::move(surf));
        }

        uint32_t patchCount = 0;
        if (!br.Read(patchCount) || patchCount > 65536) {
            outError = "Invalid or truncated .lmap patch_count in entity '" + entity.element_name + "'";
            return false;
        }

        entity.patches.reserve(patchCount);
        for (uint32_t p = 0; p < patchCount; ++p) {
            RuntimeLightmapPatch patch{};
            uint16_t faceCount = 0;
            if (!br.Read(patch.width) || !br.Read(patch.height) || !br.Read(faceCount)) {
                outError = "Truncated .lmap patch header in entity '" + entity.element_name + "'";
                return false;
            }
            if (patch.width == 0 || patch.height == 0 || patch.width > 4096 || patch.height > 4096) {
                outError = "Invalid .lmap patch dimensions in entity '" + entity.element_name + "'";
                return false;
            }

            patch.face_indices.resize(faceCount);
            if (!br.ReadBytes(patch.face_indices.data(), static_cast<size_t>(faceCount) * sizeof(uint16_t))) {
                outError = "Truncated .lmap patch face_indices in entity '" + entity.element_name + "'";
                return false;
            }

            if (!br.Read(patch.surface_index)) {
                outError = "Truncated .lmap patch surface_index in entity '" + entity.element_name + "'";
                return false;
            }

            const uint64_t rgbBytes = static_cast<uint64_t>(patch.width) * static_cast<uint64_t>(patch.height) * 3;
            if (rgbBytes > br.Remaining()) {
                outError = "Truncated .lmap patch RGB pixels in entity '" + entity.element_name + "'";
                return false;
            }
            patch.rgb_pixels.resize(static_cast<size_t>(rgbBytes));
            if (!br.ReadBytes(patch.rgb_pixels.data(), static_cast<size_t>(rgbBytes))) return false;

            entity.patches.push_back(std::move(patch));
        }

        outLmap.entities.push_back(std::move(entity));
    }

    outLmap.bytes_consumed = br.Position();
    return outLmap.bytes_consumed == size;
}

size_t ComputeLightmapPatchCount(const RuntimeLightmapFile& lmap) {
    size_t total = 0;
    for (const auto& entity : lmap.entities) {
        total += entity.patches.size();
    }
    return total;
}

} // namespace chrome::level
