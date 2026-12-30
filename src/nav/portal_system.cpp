#include "nav/portal_system.h"

#include <algorithm>
#include <cctype>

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

bool RuntimePortalSystem::PointInsideAabb(const float p[3], const float bmin[3], const float bmax[3]) {
    return p[0] >= bmin[0] && p[0] <= bmax[0] &&
           p[1] >= bmin[1] && p[1] <= bmax[1] &&
           p[2] >= bmin[2] && p[2] <= bmax[2];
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
        if (obj.has_extents) {
            sector.hasBounds = true;
            sector.boundsMin[0] = std::min(obj.extents[0], obj.extents[3]);
            sector.boundsMin[1] = std::min(obj.extents[1], obj.extents[4]);
            sector.boundsMin[2] = std::min(obj.extents[2], obj.extents[5]);
            sector.boundsMax[0] = std::max(obj.extents[0], obj.extents[3]);
            sector.boundsMax[1] = std::max(obj.extents[1], obj.extents[4]);
            sector.boundsMax[2] = std::max(obj.extents[2], obj.extents[5]);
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
    // SRC: ChromeEngine2.c:25630-25760 (chunk 0x003A AABB containment)
    if (!pos) return kOuterSectorUniqueId;
    for (const auto& kv : sectors_) {
        const auto& sec = kv.second;
        if (sec.isOuterSector || !sec.hasBounds) continue;
        if (PointInsideAabb(pos, sec.boundsMin, sec.boundsMax)) {
            return sec.groupUniqueId;
        }
    }
    return kOuterSectorUniqueId;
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
