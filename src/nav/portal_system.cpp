#include "nav/portal_system.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace chrome::nav {

bool RuntimePortalSystem::CaseInsensitiveEquals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

void RuntimePortalSystem::InvertAffineColMajor4x4(const float m[16], float out[16]) {
    // Column-major 4x4 affine inverse (mirrors CMatrix::Invert / FUN_1002a0f0 used by FUN_1001cda0)
    // SRC: ChromeEngine2.c:22015-22026 (FUN_1001cda0 -> FUN_1002a0f0)
    const float a00 = m[0], a01 = m[4], a02 = m[8];
    const float a10 = m[1], a11 = m[5], a12 = m[9];
    const float a20 = m[2], a21 = m[6], a22 = m[10];

    const float c00 =  (a11 * a22 - a12 * a21);
    const float c01 = -(a10 * a22 - a12 * a20);
    const float c02 =  (a10 * a21 - a11 * a20);
    const float c10 = -(a01 * a22 - a02 * a21);
    const float c11 =  (a00 * a22 - a02 * a20);
    const float c12 = -(a00 * a21 - a01 * a20);
    const float c20 =  (a01 * a12 - a02 * a11);
    const float c21 = -(a00 * a12 - a02 * a10);
    const float c22 =  (a00 * a11 - a01 * a10);

    const float det = a00 * c00 + a01 * c01 + a02 * c02;
    if (std::fabs(det) < 1e-8f) {
        const float ident[16] = {
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
        };
        std::memcpy(out, ident, sizeof(ident));
        return;
    }

    const float invDet = 1.0f / det;
    out[0]  = c00 * invDet; out[1]  = c01 * invDet; out[2]  = c02 * invDet; out[3]  = 0.0f;
    out[4]  = c10 * invDet; out[5]  = c11 * invDet; out[6]  = c12 * invDet; out[7]  = 0.0f;
    out[8]  = c20 * invDet; out[9]  = c21 * invDet; out[10] = c22 * invDet; out[11] = 0.0f;

    const float tx = m[12], ty = m[13], tz = m[14];
    out[12] = -(out[0] * tx + out[4] * ty + out[8]  * tz);
    out[13] = -(out[1] * tx + out[5] * ty + out[9]  * tz);
    out[14] = -(out[2] * tx + out[6] * ty + out[10] * tz);
    out[15] = 1.0f;
}

bool RuntimePortalSystem::PointInsideSector(const float worldPos[3], const RuntimePortalSector& sec) {
    // Transform worldPos into sector local space via invWorldMatrix and test strict 0x003A bounds
    // SRC: ChromeEngine2.c:22015-22026 (FUN_1001cda0: pfVar10=invWorldMatrix, strict min < local < max)
    const float* m = sec.invWorldMatrix;
    const float lx = m[0] * worldPos[0] + m[4] * worldPos[1] + m[8]  * worldPos[2] + m[12];
    const float ly = m[1] * worldPos[0] + m[5] * worldPos[1] + m[9]  * worldPos[2] + m[13];
    const float lz = m[2] * worldPos[0] + m[6] * worldPos[1] + m[10] * worldPos[2] + m[14];
    return lx > sec.boundsMin[0] && lx < sec.boundsMax[0] &&
           ly > sec.boundsMin[1] && ly < sec.boundsMax[1] &&
           lz > sec.boundsMin[2] && lz < sec.boundsMax[2];
}

void RuntimePortalSystem::Clear() {
    nextPortalHandle_ = 1;
    sectors_.clear();
    portals_.clear();
}

void RuntimePortalSystem::BuildFromLevelMap(const chrome::level::RuntimeLevelMap& map,
                                            const std::unordered_map<int32_t, uint32_t>* mapIdToHandle) {
    // SRC: ChromeEngine2.c:18425-18500 (CLevel::LinkPortalHierarchy),
    //      58625-58760 (CGroupObject::LoadChunk: 0x003A, 0x1644, 0x1645)
    Clear();

    for (const auto& obj : map.objects) {
        const bool isGroupBase = (obj.base_type == static_cast<uint32_t>(chrome::level::MapBaseType::GroupObject));
        const bool hasPortalFlag = obj.has_control_flags && ((obj.control_flags & kFlagPortalObject) != 0u);
        if (!isGroupBase && obj.portals.empty() && !hasPortalFlag) {
            continue;
        }
        // Only register as portal sector if it has portal links, _PORTAL_OBJECT flag, or group bounds
        if (obj.portals.empty() && !hasPortalFlag && !(isGroupBase && obj.has_extents)) {
            continue;
        }

        const int32_t uid = static_cast<int32_t>(obj.object_id);
        RuntimePortalSector& sector = sectors_[uid];
        sector.groupUniqueId = uid;
        if (mapIdToHandle) {
            if (auto it = mapIdToHandle->find(uid); it != mapIdToHandle->end()) {
                sector.groupHandleId = it->second;
            }
        }
        if (obj.has_world_matrix) {
            // SRC: ChromeEngine2.c:22015-22026 (FUN_1001cda0 uses invWorldMatrix FUN_1002a0f0 for chunk 0x003A bounds)
            std::memcpy(sector.worldMatrix, obj.world_matrix, sizeof(sector.worldMatrix));
            InvertAffineColMajor4x4(sector.worldMatrix, sector.invWorldMatrix);
        }
        if (obj.has_extents) {
            const float minX = std::min(obj.extents[0], obj.extents[3]);
            const float minY = std::min(obj.extents[1], obj.extents[4]);
            const float minZ = std::min(obj.extents[2], obj.extents[5]);
            const float maxX = std::max(obj.extents[0], obj.extents[3]);
            const float maxY = std::max(obj.extents[1], obj.extents[4]);
            const float maxZ = std::max(obj.extents[2], obj.extents[5]);
            if (maxX > minX && maxY > minY && maxZ > minZ) {
                sector.hasBounds = true;
                sector.boundsMin[0] = minX;
                sector.boundsMin[1] = minY;
                sector.boundsMin[2] = minZ;
                sector.boundsMax[0] = maxX;
                sector.boundsMax[1] = maxY;
                sector.boundsMax[2] = maxZ;
            }
        }
        sector.isOuterSector = false;
        sector.portalFlags = kFlagPortalObject;

        for (const auto& pe : obj.portals) {
            RuntimePortalLink link{};
            link.handleId = nextPortalHandle_++;
            link.elementId = pe.element_id;
            link.name = pe.name;
            link.srcGroupUniqueId = uid;
            link.dstGroupUniqueId = pe.dst_group_unique_id;
            link.isOpen = true;
            link.linked = false;
            sector.portalHandleIds.push_back(link.handleId);
            portals_[link.handleId] = std::move(link);
        }
    }

    LinkPortalHierarchy();
}

void RuntimePortalSystem::LinkPortalHierarchy() {
    // SRC: ChromeEngine2.c:18425-18500 (CLevel::LinkPortalHierarchy, level+0xb7c outerPortalGroup),
    //      58410-58520 (FUN_10078100: sets flags 0x80 and 0x400)
    RuntimePortalSector& outer = sectors_[kOuterSectorUniqueId];
    outer.groupUniqueId = kOuterSectorUniqueId;
    outer.isOuterSector = true;
    outer.hasBounds = false;
    outer.portalFlags = kFlagPortalObject | kFlagPortalLinked;

    for (auto& kv : sectors_) {
        if (!kv.second.isOuterSector) {
            kv.second.portalFlags |= (kFlagPortalObject | kFlagPortalLinked);
        }
    }

    // Collect portal handles first so we don't mutate map while iterating
    std::vector<int32_t> existingHandles;
    existingHandles.reserve(portals_.size());
    for (const auto& kv : portals_) {
        existingHandles.push_back(kv.first);
    }

    for (int32_t handle : existingHandles) {
        auto it = portals_.find(handle);
        if (it == portals_.end()) continue;
        RuntimePortalLink& link = it->second;
        if (link.dstGroupUniqueId == kOuterSectorUniqueId) {
            link.linked = true;
            if (std::find(outer.portalHandleIds.begin(), outer.portalHandleIds.end(), handle) ==
                outer.portalHandleIds.end()) {
                outer.portalHandleIds.push_back(handle);
            }
        } else if (sectors_.find(link.dstGroupUniqueId) != sectors_.end()) {
            link.linked = true;
        }
    }
}

int32_t RuntimePortalSystem::GetPortalId(int32_t groupUniqueId, const std::string& portalName) const {
    // SRC: JavaChromeEngine/GroupObject.java:4-15, ChromeEngine2.c:58765-58777
    if (portalName.empty()) {
        return 0;
    }
    if (auto sit = sectors_.find(groupUniqueId); sit != sectors_.end()) {
        for (int32_t ph : sit->second.portalHandleIds) {
            if (const auto* link = FindPortal(ph)) {
                if (CaseInsensitiveEquals(link->name, portalName)) {
                    return link->handleId;
                }
            }
        }
    }
    // Fallback global lookup by portal name if caller passed a child/alias group
    for (const auto& kv : portals_) {
        if (CaseInsensitiveEquals(kv.second.name, portalName)) {
            return kv.first;
        }
    }
    return 0;
}

bool RuntimePortalSystem::OpenPortal(int32_t portalHandle) {
    // SRC: ChromeEngine2.c:58765-58777 (FUN_10078930)
    auto it = portals_.find(portalHandle);
    if (it == portals_.end()) {
        return false;
    }
    it->second.isOpen = true;
    return true;
}

bool RuntimePortalSystem::ClosePortal(int32_t portalHandle) {
    // SRC: ChromeEngine2.c:58765-58777 (FUN_10078930)
    auto it = portals_.find(portalHandle);
    if (it == portals_.end()) {
        return false;
    }
    it->second.isOpen = false;
    return true;
}

bool RuntimePortalSystem::IsPortalOpen(int32_t portalHandle) const {
    auto it = portals_.find(portalHandle);
    return (it != portals_.end()) ? it->second.isOpen : false;
}

bool RuntimePortalSystem::IsGroupPortal(int32_t groupUniqueId) const {
    // SRC: JavaChromeEngine/GroupObject.java:15, ChromeEngine2.c:58410-58520
    auto it = sectors_.find(groupUniqueId);
    if (it == sectors_.end() || it->second.isOuterSector) {
        return false;
    }
    return ((it->second.portalFlags & kFlagPortalObject) != 0u) || !it->second.portalHandleIds.empty();
}

int32_t RuntimePortalSystem::FindPortalForDoor(int32_t ownerGroupUniqueId,
                                               int32_t doorElementId,
                                               const float doorWorldPos[3]) const {
    // SRC: JavaChromeEngine/MeshObject.java:1211, JavaChromeGame/DoorsObject.java:467-476,
    //      ChromeEngine2.c:59006-59115
    // 1. Exact match by (ownerGroupUniqueId, elementId)
    if (ownerGroupUniqueId >= 0) {
        if (auto sit = sectors_.find(ownerGroupUniqueId); sit != sectors_.end()) {
            for (int32_t ph : sit->second.portalHandleIds) {
                if (const auto* link = FindPortal(ph)) {
                    if (doorElementId >= 0 && link->elementId == doorElementId) {
                        return link->handleId;
                    }
                }
            }
            if (!sit->second.portalHandleIds.empty()) {
                return sit->second.portalHandleIds.front();
            }
        }
    }

    // 2. Match by elementId across any sector
    if (doorElementId >= 0) {
        for (const auto& kv : portals_) {
            if (kv.second.elementId == doorElementId) {
                return kv.first;
            }
        }
    }

    // 3. Spatial fallback: sector containing doorWorldPos
    if (doorWorldPos) {
        const int32_t sectorUid = FindSectorContainingPoint(doorWorldPos);
        if (sectorUid != kOuterSectorUniqueId) {
            if (auto sit = sectors_.find(sectorUid); sit != sectors_.end() && !sit->second.portalHandleIds.empty()) {
                return sit->second.portalHandleIds.front();
            }
        }
    }
    return 0;
}

int32_t RuntimePortalSystem::FindSectorContainingPoint(const float pos[3]) const {
    // SRC: ChromeEngine2.c:22015-22026 (FUN_1001cda0: local-space chunk 0x003A containment via invWorldMatrix)
    if (!pos) return kOuterSectorUniqueId;
    for (const auto& kv : sectors_) {
        const auto& sec = kv.second;
        if (sec.isOuterSector || !sec.hasBounds) continue;
        if (PointInsideSector(pos, sec)) {
            return sec.groupUniqueId;
        }
    }
    return kOuterSectorUniqueId;
}

std::vector<int32_t> RuntimePortalSystem::FindSectorsContainingPoint(const float pos[3]) const {
    // SRC: ChromeEngine2.c:22015-22048 (FUN_1001cda0 collects all portal sectors containing camPos)
    std::vector<int32_t> result;
    if (!pos) return result;
    for (const auto& kv : sectors_) {
        const auto& sec = kv.second;
        if (sec.isOuterSector || !sec.hasBounds) continue;
        if (PointInsideSector(pos, sec)) {
            result.push_back(sec.groupUniqueId);
        }
    }
    return result;
}

PortalCameraVisibility RuntimePortalSystem::EvaluateCameraVisibility(const float camPos[3]) const {
    // SRC: ChromeEngine2.c:21963-22055 (FUN_1001cda0: CLevel::UpdatePortalVisibility),
    //      58080-58320 (CGroupObject::vtable+0x6c: recursive traversal through open linked portals
    //      checking sector+0x2fd isOuterSector with cycle guard +0x2fc)
    PortalCameraVisibility vis{};
    if (!camPos) {
        return vis;
    }

    const std::vector<int32_t> startSectors = FindSectorsContainingPoint(camPos);
    if (startSectors.empty()) {
        vis.cameraInside = false;
        vis.outdoorVisible = true;
        return vis;
    }

    vis.cameraInside = true;
    vis.outdoorVisible = false;

    std::unordered_set<int32_t> visited;
    std::vector<int32_t> stack = startSectors;
    while (!stack.empty()) {
        const int32_t uid = stack.back();
        stack.pop_back();
        if (!visited.insert(uid).second) {
            continue;
        }
        const auto* sec = FindSector(uid);
        if (!sec) {
            continue;
        }
        if (sec->isOuterSector) {
            vis.outdoorVisible = true;
            return vis;
        }
        for (int32_t ph : sec->portalHandleIds) {
            const auto* link = FindPortal(ph);
            if (!link || !link->linked || !link->isOpen) {
                continue;
            }
            if (link->dstGroupUniqueId == kOuterSectorUniqueId) {
                vis.outdoorVisible = true;
                return vis;
            }
            if (visited.find(link->dstGroupUniqueId) == visited.end()) {
                stack.push_back(link->dstGroupUniqueId);
            }
        }
    }
    return vis;
}

int32_t RuntimePortalSystem::CheckPortalSystemActive(const float camPos[3], bool currentlyActive) const {
    // SRC: JavaChromeEngine/Module.java:709-725 (-1 = unchanged, 0 = disabled, 1 = enabled),
    //      ChromeEngine2.c:25630-25760
    const bool insideIndoor = (FindSectorContainingPoint(camPos) != kOuterSectorUniqueId);
    if (insideIndoor && !currentlyActive) {
        return 1;
    }
    if (!insideIndoor && currentlyActive) {
        return 0;
    }
    return -1;
}

const RuntimePortalLink* RuntimePortalSystem::FindPortal(int32_t portalHandle) const {
    auto it = portals_.find(portalHandle);
    return (it != portals_.end()) ? &it->second : nullptr;
}

const RuntimePortalSector* RuntimePortalSystem::FindSector(int32_t groupUniqueId) const {
    auto it = sectors_.find(groupUniqueId);
    return (it != sectors_.end()) ? &it->second : nullptr;
}

size_t RuntimePortalSystem::IndoorSectorCount() const {
    size_t count = 0;
    for (const auto& kv : sectors_) {
        if (!kv.second.isOuterSector) {
            ++count;
        }
    }
    return count;
}

} // namespace chrome::nav
