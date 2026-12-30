#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace chrome::physics {

// Unit conversion between Chrome world space (cm) and ODE simulation space (m)
// SRC: ChromeEngine2.c:107298-107307 (FUN_100e1670: dWorldGetGravity multiplied by 100.0f)
constexpr float kChromeToOdeScale = 0.01f;
constexpr float kOdeToChromeScale = 100.0f;

// Physics type enum (mirrors JavaChromeEngine/Enums/EPhysics.java:1-55)
// SRC: JavaChromeEngine/Enums/EPhysics.java:4-13
enum class OdePhysicsType : int32_t {
    None            = 0x00,
    Walk            = 0x01,
    FourWheel       = 0x02,
    Fly             = 0x03,
    Fall            = 0x04,
    GravityWalk     = 0x05,
    NewFly          = 0x06,
    RigidBody       = 0x07,
    Ode             = 0x08,
    OdeGravityWalk  = 0x09,
};

// Geometry classes (mirrors JavaChromeEngine/Enums/EODEGeomClass.java:1-48)
// SRC: JavaChromeEngine/Enums/EODEGeomClass.java:9-23
enum class OdeGeomClass : int32_t {
    Sphere        = 0,
    Box           = 1,
    CappedCylinder = 2,
    Cylinder      = 3,
    Plane         = 4,
    Ray           = 5,
    GeomTransform = 6,
    TriMesh       = 7,
    SimpleSpace   = 8,
    HashSpace     = 9,
    Ellipsoid     = 10, // SRC: ChromeEngine2.c:112281-112299 (FUN_100f4ea0 custom dCreateGeomClass)
};

// Collision target classes (mirrors JavaChromeEngine/Enums/EODECollisionGeomClass.java:1-35)
// SRC: JavaChromeEngine/Enums/EODECollisionGeomClass.java:7-12
enum class OdeCollisionGeomClass : int32_t {
    Terrain               = 0,
    Trees                 = 1,
    NonOdeObjects         = 2,
    OdeObjects            = 3,
    OdeObjectsSamePhysics = 4,
    Count                 = 5,
};

// Collision response modes (mirrors JavaChromeEngine/Enums/EODECollisionResponse.java:1-33)
// SRC: JavaChromeEngine/Enums/EODECollisionResponse.java:7-12
enum class OdeCollisionResponse : int32_t {
    Ignore = 0,
    Auto   = 1,
    Bounce = 2,
    Slide  = 3,
    Stick  = 4,
    User   = 5,
};

// ControlObject synchronization mode (mirrors JavaChromeEngine/Enums/EODEControlMode.java:1-28)
// SRC: JavaChromeEngine/Enums/EODEControlMode.java:6-10, ChromeEngine2.c:100105-100222 (FUN_100d7bd0)
enum class OdeControlMode : int32_t {
    None         = 0,
    CenterBody   = 1,
    CenterOfMass = 2,
};

// Joint types (mirrors JavaChromeEngine/Enums/EODEJointTypes.java:1-47)
// SRC: JavaChromeEngine/Enums/EODEJointTypes.java:7-16
enum class OdeJointType : int32_t {
    None      = 0,
    Ball      = 1,
    Hinge     = 2,
    Slider    = 3,
    Contact   = 4,
    Universal = 5,
    Hinge2    = 6,
    Fixed     = 7,
    Null      = 8,
    AMotor    = 9,
};

// Joint parameter IDs (mirrors JavaChromeEngine/Enums/EODEJointParameters.java:1-112)
// SRC: JavaChromeEngine/Enums/EODEJointParameters.java:7-43
enum class OdeJointParam : int32_t {
    LoStop        = 0x000,
    HiStop        = 0x001,
    Vel           = 0x002,
    FMax          = 0x003,
    FudgeFactor   = 0x004,
    Bounce        = 0x005,
    Cfm           = 0x006,
    StopErp       = 0x007,
    StopCfm       = 0x008,
    SuspensionErp = 0x009,
    SuspensionCfm = 0x00a,

    LoStop2        = 0x100,
    HiStop2        = 0x101,
    Vel2           = 0x102,
    FMax2          = 0x103,
    FudgeFactor2   = 0x104,
    Bounce2        = 0x105,
    Cfm2           = 0x106,
    StopErp2       = 0x107,
    StopCfm2       = 0x108,
    SuspensionErp2 = 0x109,
    SuspensionCfm2 = 0x10a,

    LoStop3        = 0x200,
    HiStop3        = 0x201,
    Vel3           = 0x202,
    FMax3          = 0x203,
    FudgeFactor3   = 0x204,
    Bounce3        = 0x205,
    Cfm3           = 0x206,
    StopErp3       = 0x207,
    StopCfm3       = 0x208,
    SuspensionErp3 = 0x209,
    SuspensionCfm3 = 0x20a,
};

// AMotor mode (mirrors JavaChromeEngine/Enums/EODEAMotorMode.java:1-22)
// SRC: JavaChromeEngine/Enums/EODEAMotorMode.java:6-7
enum class OdeAMotorMode : int32_t {
    User  = 0,
    Euler = 1,
};

// ODE dContact mode bitmask flags (parsed from SetModeFlag in ODEWorld.scr / ODEGravityWalk.scr)
// SRC: ChromeEngine2.c:108065-108110 (FUN_100e1e50 ContactParams), Data/Physics/ODEWorld.scr
namespace OdeContactMode {
constexpr uint32_t kMu2        = 0x0001u;
constexpr uint32_t kFDir1      = 0x0002u;
constexpr uint32_t kBounce     = 0x0004u;
constexpr uint32_t kSoftErp    = 0x0008u;
constexpr uint32_t kSoftCfm    = 0x0010u;
constexpr uint32_t kMotion1    = 0x0020u;
constexpr uint32_t kMotion2    = 0x0040u;
constexpr uint32_t kSlip1      = 0x0080u;
constexpr uint32_t kSlip2      = 0x0100u;
constexpr uint32_t kApprox1_1  = 0x1000u;
constexpr uint32_t kApprox1_2  = 0x2000u;
constexpr uint32_t kApprox1    = 0x3000u;
} // namespace OdeContactMode

// Contact surface parameters (x86 counterpart: 0x38 B entry at CODEPhysicsManager+0x16c)
// SRC: ChromeEngine2.c:108065-108110 (FUN_100e1e50 ContactParams)
struct RuntimeOdeContactSurface {
    uint32_t modeFlags = 0u;
    float mu = 0.0f;
    float mu2 = 0.0f;
    float bounce = 0.0f;
    float bounceVel = 0.0f;
    float softErp = 0.25f;
    float softCfm = 1e-6f;
    float motion1 = 0.0f;
    float motion2 = 0.0f;
    float slip1 = 0.0f;
    float slip2 = 0.0f;
};

// Global ODE world configuration (loaded from Data/Physics/ODEWorld.scr)
// SRC: ChromeEngine2.c:107175-107288 (FUN_100e13c0), 107709-108110 (FUN_100e1e50)
struct RuntimeOdeWorldConfig {
    bool enableOde = true;
    bool enableRender = false;
    bool enableAutoUpdate = true;
    float gravity[3] = {0.0f, -2999.0f, 0.0f}; // cm/s^2
    float erp = 0.55f;                         // default before ODEWorld.scr overrides to 0.45f
    float cfm = 1e-6f;                         // default before ODEWorld.scr overrides to 1e-9f
    bool enableUpdateInterlace = false;
    bool enableFixedUpdateTime = true;
    float fixedUpdateTime = 0.015625f;         // 1/64 s (64 Hz)
    float minUpdateTime = 0.002f;
    float maxUpdateTime = 0.015f;
    bool enableStepFast = false;
    int32_t minStepFastIterations = 3;
    int32_t maxStepFastIterations = 17;
    int32_t jointCountThreshold = 150;
    int32_t jointCountDivisor = 5;
    bool enableSkipContactConnected = true;
    float linearAbsorberCoeff = 0.0f;
    float angularAbsorberCoeff = 0.0f;
    float terrainCacheDist = 60.0f;            // cm
    float staticObjectsCacheDist = 60.0f;      // cm
    float treesCacheDist = 60.0f;              // cm
    // Indexed by OdeCollisionResponse (0..5; active profiles: Bounce=2, Slide=3, Stick=4, User=5)
    RuntimeOdeContactSurface defaultContacts[6]{};
};

// Typed 32-bit handle categories for x64-safe JNI marshalling (0 = invalid / null)
// SRC: docs/re/RE-030-ode-physics-engine.md §3.2, ChromeEngine2.c:100476-100545 (FUN_100d8520)
enum class RuntimeOdeHandleKind : uint8_t {
    None       = 0,
    Body       = 1,
    Geom       = 2,
    Joint      = 3,
    JointGroup = 4,
    Space      = 5,
};

// x64-safe 32-bit handle allocator replacing raw 32-bit ODE pointers (dBodyID/dGeomID/dJointID/...)
// SRC: docs/re/RE-030-ode-physics-engine.md §3.2
class RuntimeOdeHandleTable {
public:
    int32_t Allocate(RuntimeOdeHandleKind kind, void* ptr) {
        if (!ptr || kind == RuntimeOdeHandleKind::None) {
            return 0;
        }
        const int32_t id = nextId_++;
        if (nextId_ <= 0) {
            nextId_ = 1;
        }
        entries_[id] = Entry{kind, ptr};
        return id;
    }

    void Release(int32_t handle) {
        if (handle > 0) {
            entries_.erase(handle);
        }
    }

    void Clear() {
        entries_.clear();
        nextId_ = 1;
    }

    template <typename T>
    T* Resolve(int32_t handle, RuntimeOdeHandleKind expectedKind) const {
        if (handle <= 0) {
            return nullptr;
        }
        const auto it = entries_.find(handle);
        if (it == entries_.end() || it->second.kind != expectedKind) {
            return nullptr;
        }
        return static_cast<T*>(it->second.ptr);
    }

    RuntimeOdeHandleKind GetKind(int32_t handle) const {
        if (handle <= 0) {
            return RuntimeOdeHandleKind::None;
        }
        const auto it = entries_.find(handle);
        if (it == entries_.end()) {
            return RuntimeOdeHandleKind::None;
        }
        return it->second.kind;
    }

    size_t Count() const { return entries_.size(); }

private:
    struct Entry {
        RuntimeOdeHandleKind kind = RuntimeOdeHandleKind::None;
        void* ptr = nullptr;
    };

    int32_t nextId_ = 1;
    std::unordered_map<int32_t, Entry> entries_;
};

// Parses a ContactParams(...) script node into RuntimeOdeContactSurface
// SRC: ChromeEngine2.c:108065-108110 (FUN_100e1e50 ContactParams)
uint32_t ParseOdeContactModeFlag(const std::string& flagName);
int32_t ParseOdeCollisionGeomClassName(const std::string& name);
int32_t ParseOdeCollisionResponseName(const std::string& name);

} // namespace chrome::physics
