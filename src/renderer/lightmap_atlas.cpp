#include "renderer/lightmap_atlas.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace chrome::renderer {

void RuntimeLightmapBank::Initialize() {
    width = kLightmapBankSize;
    height = kLightmapBankSize;
    rgba_pixels.assign(static_cast<size_t>(width) * height * 4u, 255u);
    cursor_x = 0;
    cursor_y = 0;
    row_height = 0;
    patch_count = 0;
}

bool RuntimeLightmapBank::TryAllocate(uint32_t w, uint32_t h, uint32_t& outX, uint32_t& outY) {
    if (w == 0 || h == 0 || w > width || h > height) {
        return false;
    }
    if (cursor_x + w > width) {
        cursor_x = 0;
        cursor_y += row_height;
        row_height = 0;
    }
    if (cursor_y + h > height) {
        return false;
    }
    outX = cursor_x;
    outY = cursor_y;
    cursor_x += w;
    row_height = std::max(row_height, h);
    ++patch_count;
    return true;
}

void RuntimeLightmapBank::BlitPatchRgb(uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t* rgbPixels) {
    if (!rgbPixels || x + w > width || y + h > height) {
        return;
    }
    for (uint32_t row = 0; row < h; ++row) {
        const uint8_t* srcRow = rgbPixels + static_cast<size_t>(row) * w * 3u;
        uint8_t* dstRow = rgba_pixels.data() + (static_cast<size_t>(y + row) * width + x) * 4u;
        for (uint32_t col = 0; col < w; ++col) {
            // SRC: ChromeEngine2.c:316400 (FUN_1023dfd0: D3DXLoadSurfaceFromMemory(..., D3DFMT_R8G8B8 = 0x14, ...))
            // DX8 D3DFMT_R8G8B8 on little-endian x86 stores 24-bit pixels as B,G,R in memory;
            // Vulkan VK_FORMAT_R8G8B8A8_UNORM expects R,G,B,A.
            dstRow[col * 4u + 0u] = srcRow[col * 3u + 2u];
            dstRow[col * 4u + 1u] = srcRow[col * 3u + 1u];
            dstRow[col * 4u + 2u] = srcRow[col * 3u + 0u];
            dstRow[col * 4u + 3u] = 255u;
        }
    }
}

bool RuntimeLightmapAtlas::PackPatch(const chrome::level::RuntimeLightmapPatch& patch,
                                     PackedLightmapPatch& outLoc,
                                     std::string& outError) {
    if (patch.width == 0 || patch.height == 0 ||
        patch.width > kLightmapBankSize || patch.height > kLightmapBankSize) {
        outError = "Invalid lightmap patch dimensions";
        return false;
    }
    const size_t expectedBytes = static_cast<size_t>(patch.width) * patch.height * 3u;
    if (patch.rgb_pixels.size() < expectedBytes) {
        outError = "Lightmap patch RGB buffer smaller than width*height*3";
        return false;
    }

    uint32_t x = 0;
    uint32_t y = 0;
    for (size_t i = 0; i < banks_.size(); ++i) {
        if (banks_[i].TryAllocate(patch.width, patch.height, x, y)) {
            banks_[i].BlitPatchRgb(x, y, patch.width, patch.height, patch.rgb_pixels.data());
            outLoc = {static_cast<uint32_t>(i), x, y, patch.width, patch.height};
            ++totalPatches_;
            return true;
        }
    }

    RuntimeLightmapBank newBank;
    newBank.Initialize();
    if (!newBank.TryAllocate(patch.width, patch.height, x, y)) {
        outError = "Failed to allocate lightmap patch in fresh 1024x1024 bank";
        return false;
    }
    newBank.BlitPatchRgb(x, y, patch.width, patch.height, patch.rgb_pixels.data());
    const uint32_t bankIdx = static_cast<uint32_t>(banks_.size());
    banks_.push_back(std::move(newBank));
    outLoc = {bankIdx, x, y, patch.width, patch.height};
    ++totalPatches_;
    return true;
}

bool RuntimeLightmapAtlas::PackEntity(const chrome::level::RuntimeLightmapEntity& entity,
                                      std::vector<PackedLightmapPatch>& outLocations,
                                      std::string& outError) {
    // Original Chrome packs all patches belonging to the same surface_index (+0x20) atomically
    // into a single 1024x1024 bank (sorted by patch height descending), rolling back and opening
    // a new bank if the surface does not fit in the current bank, because CLightmapMgr::GetBank
    // (FUN_10219c20) binds exactly one lightmap bank texture per surface.
    // SRC: ChromeEngine2.c:286725-286801 (FUN_10218e20 CLightmapMgr::LoadEntity),
    //      ChromeEngine2.c:287039-287059 (FUN_10219c20 CLightmapMgr::GetBank)
    outLocations.clear();
    outLocations.resize(entity.patches.size());
    if (entity.patches.empty()) {
        return true;
    }

    // Group patch indices by surface_index preserving first-seen surface order
    std::vector<uint32_t> surfaceOrder;
    std::vector<std::vector<size_t>> surfaceGroups;
    for (size_t i = 0; i < entity.patches.size(); ++i) {
        const auto& patch = entity.patches[i];
        if (patch.width == 0 || patch.height == 0 ||
            patch.width > kLightmapBankSize || patch.height > kLightmapBankSize) {
            outError = "Invalid lightmap patch dimensions";
            return false;
        }
        const size_t expectedBytes = static_cast<size_t>(patch.width) * patch.height * 3u;
        if (patch.rgb_pixels.size() < expectedBytes) {
            outError = "Lightmap patch RGB buffer smaller than width*height*3";
            return false;
        }
        size_t groupIdx = surfaceOrder.size();
        for (size_t g = 0; g < surfaceOrder.size(); ++g) {
            if (surfaceOrder[g] == patch.surface_index) {
                groupIdx = g;
                break;
            }
        }
        if (groupIdx == surfaceOrder.size()) {
            surfaceOrder.push_back(patch.surface_index);
            surfaceGroups.emplace_back();
        }
        surfaceGroups[groupIdx].push_back(i);
    }

    auto tryPackGroupInBank = [&](size_t bankIdx, const std::vector<size_t>& group) -> bool {
        RuntimeLightmapBank& bank = banks_[bankIdx];
        const uint32_t savedX = bank.cursor_x;
        const uint32_t savedY = bank.cursor_y;
        const uint32_t savedRowH = bank.row_height;
        const size_t savedCount = bank.patch_count;

        std::vector<std::pair<uint32_t, uint32_t>> coords;
        coords.reserve(group.size());
        for (size_t patchIdx : group) {
            const auto& patch = entity.patches[patchIdx];
            uint32_t x = 0, y = 0;
            if (!bank.TryAllocate(patch.width, patch.height, x, y)) {
                bank.cursor_x = savedX;
                bank.cursor_y = savedY;
                bank.row_height = savedRowH;
                bank.patch_count = savedCount;
                return false;
            }
            coords.emplace_back(x, y);
        }

        for (size_t k = 0; k < group.size(); ++k) {
            const size_t patchIdx = group[k];
            const auto& patch = entity.patches[patchIdx];
            const uint32_t x = coords[k].first;
            const uint32_t y = coords[k].second;
            bank.BlitPatchRgb(x, y, patch.width, patch.height, patch.rgb_pixels.data());
            outLocations[patchIdx] = {static_cast<uint32_t>(bankIdx), x, y, patch.width, patch.height};
            ++totalPatches_;
        }
        return true;
    };

    for (auto& group : surfaceGroups) {
        // Sort patches of this surface by height descending (matching FUN_10218e20 key = -height)
        std::stable_sort(group.begin(), group.end(), [&](size_t a, size_t b) {
            return entity.patches[a].height > entity.patches[b].height;
        });

        bool packed = false;
        for (size_t b = 0; b < banks_.size(); ++b) {
            if (tryPackGroupInBank(b, group)) {
                packed = true;
                break;
            }
        }
        if (!packed) {
            RuntimeLightmapBank newBank;
            newBank.Initialize();
            const size_t newBankIdx = banks_.size();
            banks_.push_back(std::move(newBank));
            if (!tryPackGroupInBank(newBankIdx, group)) {
                // Fallback if an extraordinary single surface exceeds 1024x1024 total area
                for (size_t patchIdx : group) {
                    PackedLightmapPatch loc{};
                    if (!PackPatch(entity.patches[patchIdx], loc, outError)) {
                        return false;
                    }
                    outLocations[patchIdx] = loc;
                }
            }
        }
    }
    return true;
}

void RuntimeLightmapAtlas::RemapSurfaceUVs(const chrome::level::RuntimeLightmapSurface& surface,
                                           uint32_t surfaceIndex,
                                           const std::vector<chrome::level::RuntimeLightmapPatch>& patches,
                                           const std::vector<PackedLightmapPatch>& patchLocations,
                                           std::vector<float>& outRemappedUv,
                                           uint32_t& outDominantBankIndex) {
    const uint32_t vCount = surface.vertex_count;
    outRemappedUv.assign(static_cast<size_t>(vCount) * 2u, 0.5f);
    outDominantBankIndex = 0;

    // Copy original channel 3 UVs (lightmap UV channel in Chrome)
    const auto& srcUv = surface.uvs[3];
    if (srcUv.size() >= static_cast<size_t>(vCount) * 2u) {
        std::memcpy(outRemappedUv.data(), srcUv.data(), static_cast<size_t>(vCount) * 2u * sizeof(float));
    }

    std::vector<uint8_t> visited(vCount, 0);
    const float invAtlas = 1.0f / static_cast<float>(kLightmapBankSize);
    bool bankSet = false;

    const size_t patchCount = std::min(patches.size(), patchLocations.size());
    for (size_t p = 0; p < patchCount; ++p) {
        const auto& patch = patches[p];
        if (patch.surface_index != surfaceIndex) {
            continue;
        }
        const auto& loc = patchLocations[p];
        if (!bankSet) {
            outDominantBankIndex = loc.bank_index;
            bankSet = true;
        }

        const bool isConst = (loc.width == 1u && loc.height == 1u);
        for (uint16_t faceIdx : patch.face_indices) {
            const size_t triBase = static_cast<size_t>(faceIdx) * 3u;
            if (triBase + 2u >= surface.indices.size()) {
                continue;
            }
            for (size_t corner = 0; corner < 3u; ++corner) {
                const uint16_t vi = surface.indices[triBase + corner];
                if (vi >= vCount || visited[vi]) {
                    continue;
                }
                visited[vi] = 1;

                const float rawU = outRemappedUv[static_cast<size_t>(vi) * 2u + 0u];
                const float rawV = outRemappedUv[static_cast<size_t>(vi) * 2u + 1u];
                const float u = std::isfinite(rawU) ? std::clamp(rawU, 0.0f, 1.0f) : 0.5f;
                const float v = std::isfinite(rawV) ? std::clamp(rawV, 0.0f, 1.0f) : 0.5f;

                float uPrime = 0.0f;
                float vPrime = 0.0f;
                if (isConst) {
                    // CLightmapMgr::Remap (0x10219c60): 1x1 constant patch
                    uPrime = (static_cast<float>(loc.x) + 0.5f) * invAtlas;
                    vPrime = (static_cast<float>(loc.y) + 0.5f) * invAtlas;
                } else {
                    // CLightmapMgr::Remap (0x10219c60): 1px safety border for bilinear filtering
                    const float innerW = static_cast<float>(loc.width > 2u ? (loc.width - 2u) : 1u);
                    const float innerH = static_cast<float>(loc.height > 2u ? (loc.height - 2u) : 1u);
                    uPrime = (innerW * u + static_cast<float>(loc.x) + 1.0f) * invAtlas;
                    vPrime = (innerH * v + static_cast<float>(loc.y) + 1.0f) * invAtlas;
                }

                outRemappedUv[static_cast<size_t>(vi) * 2u + 0u] = std::clamp(uPrime, 0.0f, 1.0f);
                outRemappedUv[static_cast<size_t>(vi) * 2u + 1u] = std::clamp(vPrime, 0.0f, 1.0f);
            }
        }
    }

    // Sanitize any unreferenced/unvisited vertices so all UVs remain finite and in [0, 1]
    for (uint32_t vi = 0; vi < vCount; ++vi) {
        if (!visited[vi]) {
            outRemappedUv[static_cast<size_t>(vi) * 2u + 0u] = 0.5f;
            outRemappedUv[static_cast<size_t>(vi) * 2u + 1u] = 0.5f;
        }
    }
}

} // namespace chrome::renderer
