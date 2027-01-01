#pragma once

#include "level/level_map_loader.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace chrome::nav {

// Single portal connection between two sectors (x86 counterpart: CPortal)
// SRC: ChromeEngine2.c:18425-18500, 58410-58800, docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md §3.2
struct RuntimePortalLink {
    int32_t handleId = 0;          // 1-based stable 32-bit ID returned to Java (0 = not found)
    int32_t elementId = -1;        // element index in chunk 0x1645 (-1 in 0x1644)
    std::string name;              // e.g. "Portal01"
    int32_t srcGroupUniqueId = -1;
    int32_t dstGroupUniqueId = -1; // -1 = outer world sector (outerPortalGroup)
    bool isOpen = true;            // +0x21 (OpenPortal -> true, ClosePortal -> false)
    bool linked = false;           // +0x28
};

// Portal sector backed by CGroupObject (0x4003) or synthetic outer sector
// SRC: ChromeEngine2.c:18425-18500 (CLevel::LinkPortalHierarchy), 22015-22026 (FUN_1001cda0), 58410-58520 (FUN_10078100)
struct RuntimePortalSector {
    int32_t groupUniqueId = -1;
    uint32_t groupHandleId = 0;
    bool hasBounds = false;        // chunk 0x003A (non-degenerate local-space AABB)
    float boundsMin[3] = {0.0f, 0.0f, 0.0f};
    float boundsMax[3] = {0.0f, 0.0f, 0.0f};
    // Column-major world matrix and its inverse (FUN_1002a0f0) for world->local containment test
    // SRC: ChromeEngine2.c:22015-22026 (FUN_1001cda0)
    float worldMatrix[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    float invWorldMatrix[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    bool isOuterSector = false;    // +0x2fd (m_pOuterPortalGroup)
    uint32_t portalFlags = 0u;     // 0x80 (_PORTAL_OBJECT) | 0x400
    std::vector<int32_t> portalHandleIds;
};

// Result of CLevel::UpdatePortalVisibility (FUN_1001cda0) + CGroupObject::TraversePortals (vtable+0x6c)
// SRC: ChromeEngine2.c:21963-22055 (FUN_1001cda0), 58080-58320 (CGroupObject::vtable+0x6c)
struct PortalCameraVisibility {
    bool cameraInside = false;   // CLevelView + 0x27 (FUN_1001f5c0 / FUN_1001f5d0)
    bool outdoorVisible = true;  // CLevelView + 0x58 (FUN_1001cda0 return value)
};

// Visibility portal graph for indoor base sectors (CLevel::LinkPortalHierarchy + CGroupObject/CPortal)
// SRC: ChromeEngine2.c:18425-18500, 25630-25760, 58410-59115,
//      JavaChromeEngine/Module.java:697-722, GroupObject.java:4-15, MeshObject.java:1211
class RuntimePortalSystem {
public:
    static constexpr uint32_t kFlagPortalObject = 0x80u;  // SRC: ChromeEngine2.c:58410-58520
    static constexpr uint32_t kFlagPortalLinked = 0x400u; // SRC: ChromeEngine2.c:58410-58520
    static constexpr int32_t kOuterSectorUniqueId = -1;

    void Clear();

    // Populates sectors & portal links from parsed .map objects and runs LinkPortalHierarchy()
    // SRC: ChromeEngine2.c:18425-18500 (CLevel::LinkPortalHierarchy)
    void BuildFromLevelMap(const chrome::level::RuntimeLevelMap& map,
                           const std::unordered_map<int32_t, uint32_t>* mapIdToHandle = nullptr);

    // Links portals to destination sectors or outerSector (dstGroupUniqueId == -1)
    // SRC: ChromeEngine2.c:18425-18500, 58410-58520
    void LinkPortalHierarchy();

    // Lookup portal handle by owning group uniqueId and portal name (case-insensitive)
    // SRC: JavaChromeEngine/GroupObject.java:4-15, ChromeEngine2.c:58765-58777
    int32_t GetPortalId(int32_t groupUniqueId, const std::string& portalName) const;

    // Open / Close portal (updates link and reciprocal outer link if present)
    // SRC: ChromeEngine2.c:58765-58777 (FUN_10078930)
    bool OpenPortal(int32_t portalHandle);
    bool ClosePortal(int32_t portalHandle);
    bool IsPortalOpen(int32_t portalHandle) const;

    // True if groupUniqueId is a registered portal sector with _PORTAL_OBJECT (0x80) or portals
    // SRC: JavaChromeEngine/GroupObject.java:15, ChromeEngine2.c:58410-58520
    bool IsGroupPortal(int32_t groupUniqueId) const;

    // Finds portal matching a door's elementId / owning group / world position
    // SRC: JavaChromeEngine/MeshObject.java:1211, JavaChromeGame/DoorsObject.java:467-476,
    //      ChromeEngine2.c:59006-59115
    int32_t FindPortalForDoor(int32_t ownerGroupUniqueId,
                              int32_t doorElementId,
                              const float doorWorldPos[3]) const;

    // Tests camera position against indoor sector AABBs (chunk 0x003A)
    // Returns 1 when entering a sector (enable), 0 when leaving (disable), -1 when unchanged.
    // SRC: JavaChromeEngine/Module.java:709-725, ChromeEngine2.c:25630-25760
    int32_t CheckPortalSystemActive(const float camPos[3], bool currentlyActive) const;

    // Returns sector uniqueId containing point, or kOuterSectorUniqueId (-1) if outside all indoor sectors
    // SRC: ChromeEngine2.c:22015-22026 (FUN_1001cda0 local-space chunk 0x003A containment via invWorldMatrix)
    int32_t FindSectorContainingPoint(const float pos[3]) const;

    // Collects all indoor sectors whose local-space 0x003A AABB strictly contains world-space pos
    // SRC: ChromeEngine2.c:22015-22048 (FUN_1001cda0)
    std::vector<int32_t> FindSectorsContainingPoint(const float pos[3]) const;

    // Evaluates whether camera is inside an indoor portal sector and whether the outer sector (-1)
    // is reachable through open portals (CLevelView+0x27 cameraInside, CLevelView+0x58 outdoorVisible).
    // SRC: ChromeEngine2.c:21963-22055 (FUN_1001cda0), 58080-58320 (CGroupObject::vtable+0x6c)
    PortalCameraVisibility EvaluateCameraVisibility(const float camPos[3]) const;

    const RuntimePortalLink* FindPortal(int32_t portalHandle) const;
    const RuntimePortalSector* FindSector(int32_t groupUniqueId) const;
    const std::unordered_map<int32_t, RuntimePortalSector>& Sectors() const { return sectors_; }
    const std::unordered_map<int32_t, RuntimePortalLink>& Portals() const { return portals_; }
    size_t IndoorSectorCount() const;
    size_t PortalCount() const { return portals_.size(); }

private:
    static bool CaseInsensitiveEquals(const std::string& a, const std::string& b);
    static bool PointInsideSector(const float worldPos[3], const RuntimePortalSector& sec);
    static void InvertAffineColMajor4x4(const float m[16], float out[16]);

    int32_t nextPortalHandle_ = 1;
    std::unordered_map<int32_t, RuntimePortalSector> sectors_;
    std::unordered_map<int32_t, RuntimePortalLink> portals_;
};

} // namespace chrome::nav
