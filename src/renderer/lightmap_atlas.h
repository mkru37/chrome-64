#pragma once

#include "level/lightmap_loader.h"

#include <cstdint>
#include <string>
#include <vector>

namespace chrome::renderer {

inline constexpr uint32_t kLightmapBankSize = 1024u;

struct RuntimeLightmapBank {
    uint32_t width = kLightmapBankSize;
    uint32_t height = kLightmapBankSize;
    std::vector<uint8_t> rgba_pixels; // width * height * 4
    uint32_t cursor_x = 0;
    uint32_t cursor_y = 0;
    uint32_t row_height = 0;
    size_t patch_count = 0;

    void Initialize();
    bool TryAllocate(uint32_t w, uint32_t h, uint32_t& outX, uint32_t& outY);
    void BlitPatchRgb(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t* rgbPixels);
};

struct PackedLightmapPatch {
    uint32_t bank_index = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

class RuntimeLightmapAtlas {
public:
    bool PackPatch(const chrome::level::RuntimeLightmapPatch& patch,
                   PackedLightmapPatch& outLoc,
                   std::string& outError);

    // Packs all patches of a RuntimeLightmapEntity and returns one PackedLightmapPatch per patch.
    bool PackEntity(const chrome::level::RuntimeLightmapEntity& entity,
                    std::vector<PackedLightmapPatch>& outLocations,
                    std::string& outError);

    // Exact CLightmapMgr::Remap (0x10219c60) UV remapping for one surface of an entity.
    static void RemapSurfaceUVs(const chrome::level::RuntimeLightmapSurface& surface,
                                uint32_t surfaceIndex,
                                const std::vector<chrome::level::RuntimeLightmapPatch>& patches,
                                const std::vector<PackedLightmapPatch>& patchLocations,
                                std::vector<float>& outRemappedUv,
                                uint32_t& outDominantBankIndex);

    const std::vector<RuntimeLightmapBank>& Banks() const { return banks_; }
    size_t TotalPatches() const { return totalPatches_; }

private:
    std::vector<RuntimeLightmapBank> banks_;
    size_t totalPatches_ = 0;
};

} // namespace chrome::renderer
