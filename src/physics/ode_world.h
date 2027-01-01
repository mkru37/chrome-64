#pragma once

#include "physics/ode_types.h"
#include "scene/collision_world.h"
#include "scene/runtime_camera.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace chrome::script {
struct RuntimeScriptNode;
}

namespace chrome::physics {

class RuntimeOdePhysics;
class RuntimeOdeGravityWalk;
class RuntimeOdeWorld;

// Runtime ODE rigid body (x86 counterpart: dBodyID, units stored internally in meters/rad)
// Backed by real ODE dBodyID (dSINGLE) in ode_world.cpp; mirror fields stay synced across Step().
// SRC: ChromeEngine2.c:100476-100545 (FUN_100d8520), 107298-107307 (FUN_100e1670)
struct RuntimeOdeBody {
    int32_t handle = 0;
    void* odeBody = nullptr; // dBodyID
    std::string name;
    RuntimeOdePhysics* ownerPhysics = nullptr;

    bool enabled = true;
    bool gravityMode = true;
    int32_t finiteRotationMode = 0;
    float finiteRotationAxis[3] = {0.0f, 0.0f, 0.0f};

    // Pose & velocities in ODE space (meters, rad/s)
    float pos[3] = {0.0f, 0.0f, 0.0f};
    float rot[9] = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f
    };
    float quat[4] = {1.0f, 0.0f, 0.0f, 0.0f}; // (w, x, y, z) ODE convention
    float linVel[3] = {0.0f, 0.0f, 0.0f};
    float angVel[3] = {0.0f, 0.0f, 0.0f};

    // Accumulated forces/torques in ODE space (N, N*m)
    float force[3] = {0.0f, 0.0f, 0.0f};
    float torque[3] = {0.0f, 0.0f, 0.0f};

    // Mass properties (kg, meters)
    float mass = 1.0f;
    float invMass = 1.0f;
    float centerOfGravity[3] = {0.0f, 0.0f, 0.0f};
    float inertia[9] = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f
    };
    float invInertia[9] = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f
    };

    // Snapshot of last synced ODE mirror values to detect direct struct mutations before Step()
    bool mirrorValid = false;
    bool lastEnabled = true;
    bool lastGravityMode = true;
    float lastPos[3] = {0.0f, 0.0f, 0.0f};
    float lastRot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float lastQuat[4] = {1, 0, 0, 0};
    float lastLinVel[3] = {0.0f, 0.0f, 0.0f};
    float lastAngVel[3] = {0.0f, 0.0f, 0.0f};
    float lastForce[3] = {0.0f, 0.0f, 0.0f};
    float lastTorque[3] = {0.0f, 0.0f, 0.0f};
    float lastMass = 1.0f;
    float lastInertia[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};

    std::vector<int32_t> attachedJoints;
};

// Runtime ODE geometry (x86 counterpart: dGeomID, dimensions stored in meters)
// SRC: JavaChromeEngine/Enums/EODEGeomClass.java:9-23, ControlObject.java:1320-1430,
//      ChromeEngine2.c:112281-112299 (FUN_100f4ea0 Ellipsoid)
struct RuntimeOdeGeom {
    int32_t handle = 0;
    void* odeGeom = nullptr; // dGeomID
    std::string name;
    RuntimeOdePhysics* ownerPhysics = nullptr;

    OdeGeomClass geomClass = OdeGeomClass::Sphere;
    bool enabled = true;
    int32_t bodyHandle = 0;
    int32_t spaceHandle = 0;
    uint32_t categoryBits = 0xFFFFFFFFu;
    uint32_t collideBits = 0xFFFFFFFFu;

    // Local/world pose when unattached (or synced from body when attached), in meters
    float pos[3] = {0.0f, 0.0f, 0.0f};
    float rot[9] = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f
    };

    // Shape-specific parameters (meters)
    float radius = 0.5f;                       // Sphere, CappedCylinder, Ellipsoid
    float length = 1.0f;                       // CappedCylinder, Ray, Ellipsoid heightM
    float boxLengths[3] = {1.0f, 1.0f, 1.0f};  // Box
    float planeParams[4] = {0.0f, 1.0f, 0.0f, 0.0f}; // Plane (a, b, c, d)
    float rayOrigin[3] = {0.0f, 0.0f, 0.0f};   // Ray
    float rayDir[3] = {0.0f, 0.0f, 1.0f};      // Ray

    // GeomTransform parameters
    int32_t transformChildGeom = 0;
    int32_t transformCleanup = 0;
    int32_t transformInfo = 0;
};

// Runtime ODE space (SimpleSpace or HashSpace; x86 counterpart: dSpaceID)
// SRC: ChromeEngine2.c:107175-107288 (FUN_100e13c0 dHashSpaceCreate)
struct RuntimeOdeSpace {
    int32_t handle = 0;
    void* odeSpace = nullptr; // dSpaceID
    std::string name;
    RuntimeOdePhysics* ownerPhysics = nullptr;
    OdeGeomClass spaceClass = OdeGeomClass::SimpleSpace;
    int32_t parentSpaceHandle = 0;
    int32_t cleanupMode = 1;
    int32_t hashMinLevel = -3;
    int32_t hashMaxLevel = 10;
    std::vector<int32_t> geoms;
};

// Runtime ODE joint group (x86 counterpart: dJointGroupID)
// SRC: ChromeEngine2.c:107175-107288 (FUN_100e13c0 dJointGroupCreate)
struct RuntimeOdeJointGroup {
    int32_t handle = 0;
    void* odeGroup = nullptr; // dJointGroupID
    std::string name;
    RuntimeOdePhysics* ownerPhysics = nullptr;
    std::vector<int32_t> joints;
};

// Runtime ODE joint (Ball, Hinge, Slider, Contact, Universal, Hinge2, Fixed, AMotor)
// SRC: JavaChromeEngine/Enums/EODEJointTypes.java:7-16, EODEJointParameters.java:7-43
struct RuntimeOdeJoint {
    int32_t handle = 0;
    void* odeJoint = nullptr; // dJointID
    std::string name;
    RuntimeOdePhysics* ownerPhysics = nullptr;
    OdeJointType type = OdeJointType::None;
    int32_t groupHandle = 0;
    int32_t body1 = 0;
    int32_t body2 = 0;

    // Anchors & axes in ODE world meters / unit vectors
    float anchor[3] = {0.0f, 0.0f, 0.0f};
    bool hasAnchorOffsets = false;
    float anchor1Local[3] = {0.0f, 0.0f, 0.0f};
    float anchor2Local[3] = {0.0f, 0.0f, 0.0f};
    float axis1[3] = {1.0f, 0.0f, 0.0f};
    float axis2[3] = {0.0f, 1.0f, 0.0f};
    float axis3[3] = {0.0f, 0.0f, 1.0f};
    int32_t axisRel[3] = {0, 0, 0};

    // AMotor state
    int32_t amotorMode = 0;
    int32_t amotorNumAxes = 0;
    float amotorAngles[3] = {0.0f, 0.0f, 0.0f};

    // Arbitrary EODEJointParameters storage
    std::unordered_map<int32_t, float> params;
};

// Collision notification payload passed to Java ControlObject.OnCollisionODE
// SRC: JavaChromeEngine/ControlObject.java:1310 (OnCollisionODE)
struct RuntimeOdeCollisionEvent {
    uint32_t ourControlObjectHandle = 0;
    int32_t ourGeomHandle = 0;
    uint32_t otherControlObjectHandle = 0;
    int32_t otherGeomHandle = 0;
    int32_t collisionGeomClass = 0; // OdeCollisionGeomClass
    float hitPointChrome[3] = {0.0f, 0.0f, 0.0f};
};

// Sync snapshot pushed from CODEPhysics to ControlObject (in Chrome cm)
// SRC: ChromeEngine2.c:100105-100222 (FUN_100d7bd0), 114366-114399 (FUN_100f9ae0), 114656-114782 (FUN_100fa150)
struct RuntimeOdeObjectSync {
    uint32_t controlObjectHandle = 0;
    bool updatePosition = false;
    bool updateRotation = false;
    float worldPosChrome[3] = {0.0f, 0.0f, 0.0f};
    float rotMatrix[9] = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f
    };
    bool hasGravityWalkState = false;
    bool onGround = true;
    float linearVelChrome[3] = {0.0f, 0.0f, 0.0f};
    float freeFallDamageToApply = 0.0f;
    float squeezeDamageToApply = 0.0f;
    float squeezeDamageDir[3] = {0.0f, 1.0f, 0.0f};
    bool notifyOdePostUpdate = true;
    // Per-step NonODE (Static & Moving) and contact-joint summary for OBJCOL_FLAG_AUTOATTACH (0x80000)
    // SRC: ChromeEngine2.c:98395-98462 (FUN_100d39e0 MovingNonODEObjects, max depth at +0x20),
    //      98620-98695 (FUN_100d4220 StaticObjects, max depth at +0x20),
    //      98906-98988 (FUN_100d6360/FUN_100d6450), 107015-107058 (FUN_100e0fd0),
    //      109899-109908 (FUN_100ea8d0), 110190-110200 (FUN_100eae10)
    bool hadStaticNonOdeContact = false;
    uint32_t bestStaticNonOdeObjectHandle = 0;
    float bestStaticNonOdeNormalY = -1.0f;
    bool hadMovingNonOdeContact = false;
    uint32_t bestMovingNonOdeObjectHandle = 0;
    float bestMovingNonOdeNormalY = -1.0f;
    bool hadAnyContactJoint = false;
};

// Global ODE Physics Manager (x86 counterpart: CODEPhysicsManager)
// Backed by real Open Dynamics Engine (ODE 0.16.6, dSINGLE, BSD-3-Clause).
// SRC: ChromeEngine2.c:107175-107432 (FUN_100e13c0 Init, FUN_100e1730 Step, FUN_100e1e50 LoadScript)
class RuntimeOdeWorld {
public:
    using CollisionCallback = std::function<void(const RuntimeOdeCollisionEvent&)>;
    using SyncCallback = std::function<void(const RuntimeOdeObjectSync&)>;
    // SRC: ChromeEngine2.c:98257-98272, 98840-98905 (FUN_100d6250 non-ODE filter, FUN_100d6290 interaction filter)
    using NonOdeObjectFilterCallback = std::function<bool(uint32_t ownerControlObjectHandle, uint32_t targetObjectHandle)>;
    // Distinguishes static .map buildings/floors from moving/animated NonODEObjects (doors/lifts) in geomTriCache
    // SRC: ChromeEngine2.c:108787 (StaticObjects), 111374 (MovingNonODEObjects), Data/Physics/ODEWorld.scr:37-42
    using OdeMovingNonOdePredicate = std::function<bool(uint32_t objectHandle)>;

    RuntimeOdeWorld();
    ~RuntimeOdeWorld();

    // Initializes real ODE dWorldID, dHashSpace, dJointGroup, custom Ellipsoid class, and ODEWorld.scr
    // SRC: ChromeEngine2.c:107175-107290 (FUN_100e13c0)
    bool Init(const std::filesystem::path& dataDir = {}, std::string* outError = nullptr);
    void Destroy();

    // Parses Data/Physics/ODEWorld.scr via RuntimeScriptParser
    // SRC: ChromeEngine2.c:107709-108110 (FUN_100e1e50)
    bool LoadWorldScript(const std::filesystem::path& scrPath, std::string& outError);

    // Binds external terrain & static collision world (non-owning pointers)
    void SetTerrainSampler(const chrome::scene::RuntimeTerrainSampler* sampler) { terrainSampler_ = sampler; }
    void SetCollisionWorld(const chrome::scene::RuntimeCollisionWorld* world);
    // Invalidates per-geom StaticObjectsDistance(60) triangle cache when static element collision changes (e.g. broken glass)
    // SRC: ChromeEngine2.c:28286 (FUN_10025d90), 108787 (StaticObjects), 156106 (FUN_1013d940), Data/Physics/ODEWorld.scr:37-42
    void InvalidateGeomTriCache();
    void SetCollisionCallback(CollisionCallback cb) { collisionCallback_ = std::move(cb); }
    void SetSyncCallback(SyncCallback cb) { syncCallback_ = std::move(cb); }
    void SetNonOdeObjectFilter(NonOdeObjectFilterCallback cb) { nonOdeObjectFilter_ = std::move(cb); }
    // Animated element world-matrix provider for NonODEObjects (doors, lifts, gates)
    // SRC: ChromeEngine2.c:28178-28600 (FUN_10025d90), 111374 (MovingNonODEObjects)
    void SetElementMatrixProvider(chrome::scene::ElementMatrixProvider cb) { elemMatProvider_ = std::move(cb); }
    void SetMovingNonOdePredicate(OdeMovingNonOdePredicate pred) { movingNonOdePredicate_ = std::move(pred); }

    // Fixed-timestep update called from CLevel::Update (64 Hz = 0.015625 s), no double timeScale
    // SRC: ChromeEngine2.c:18192-18255 (FUN_1000e890, FUN_1000e900)
    void Update(float dtSec, float timeScale = 1.0f);

    // Single deterministic ODE step (dtSec in seconds): PreStep -> Collide -> GroundCheck -> PreSolve -> dWorldStep -> PostSolve -> PostUpdate
    // SRC: ChromeEngine2.c:107356-107432 (FUN_100e1730)
    void Step(float dtSec);
    uint64_t StepCount() const { return stepCount_; }
    uint64_t GeomTriCacheRebuildCount() const { return geomTriCacheRebuildCount_; }

    // World configuration getters/setters (Chrome units: cm/s^2, seconds)
    RuntimeOdeWorldConfig& Config() { return config_; }
    const RuntimeOdeWorldConfig& Config() const { return config_; }
    const std::filesystem::path& DataDir() const { return dataDir_; }

    void SetGravityChrome(const float g[3]);
    void GetGravityChrome(float outG[3]) const;
    void SetErp(float erp);
    float GetErp() const { return config_.erp; }
    void SetCfm(float cfm);
    float GetCfm() const { return config_.cfm; }
    void SetAutoUpdate(bool enable) { config_.enableAutoUpdate = enable; }
    bool GetAutoUpdate() const { return config_.enableAutoUpdate; }
    void SetStepSize(float stepSec);
    float GetStepSize() const { return config_.fixedUpdateTime; }
    bool IsOdeEnabled() const { return config_.enableOde; }
    void SetOdeEnabled(bool enable) { config_.enableOde = enable; }
    bool IsRenderEnabled() const { return config_.enableRender; }
    void SetRenderEnabled(bool enable) { config_.enableRender = enable; }

    int32_t GlobalSpaceHandle() const { return globalSpaceHandle_; }
    int32_t CollisionJointGroupHandle() const { return collisionJointGroupHandle_; }
    const RuntimeOdeHandleTable& HandleTable() const { return handles_; }

    // Physics instance management (per ControlObject)
    RuntimeOdePhysics* CreatePhysicsForObject(uint32_t controlObjectHandle);
    RuntimeOdeGravityWalk* CreateGravityWalkForObject(uint32_t controlObjectHandle,
                                                      const float worldPosChrome[3],
                                                      float radiusChrome = 35.0f,
                                                      float heightChrome = 185.0f);
    RuntimeOdePhysics* FindPhysicsForObject(uint32_t controlObjectHandle) const;
    RuntimeOdeGravityWalk* FindGravityWalkForObject(uint32_t controlObjectHandle) const;
    void DestroyPhysicsForObject(uint32_t controlObjectHandle);

    // Registers auxiliary non-owning RuntimeOdePhysics (e.g. CODEBiped Torso/Limbs) so Step() runs PostUpdate every substep
    // SRC: ChromeEngine2.c:107420-107432 (FUN_100e1730), 199274-199350 (FUN_1018c530)
    void RegisterAuxPhysics(RuntimeOdePhysics* phys);
    void UnregisterAuxPhysics(RuntimeOdePhysics* phys);

    // Body API (real ODE dBodyID-backed)
    int32_t CreateBody(RuntimeOdePhysics* owner, const std::string& name);
    void DestroyBody(int32_t bodyHandle);
    RuntimeOdeBody* FindBody(int32_t bodyHandle) const;
    void SetBodyEnabled(int32_t bodyHandle, bool enabled);
    bool IsBodyEnabled(int32_t bodyHandle) const;
    void SetBodyGravityMode(int32_t bodyHandle, bool mode);
    bool GetBodyGravityMode(int32_t bodyHandle) const;
    void SetBodyPositionOde(int32_t bodyHandle, const float posOde[3]);
    void GetBodyPositionOde(int32_t bodyHandle, float outPosOde[3]) const;
    void SetBodyRotationOde(int32_t bodyHandle, const float R[9]);
    void GetBodyRotationOde(int32_t bodyHandle, float outR[9]) const;
    void SetBodyQuaternionOde(int32_t bodyHandle, const float q[4]);
    void GetBodyQuaternionOde(int32_t bodyHandle, float outQ[4]) const;
    void SetBodyLinearVelOde(int32_t bodyHandle, const float vOde[3]);
    void GetBodyLinearVelOde(int32_t bodyHandle, float outVOde[3]) const;
    void SetBodyAngularVelOde(int32_t bodyHandle, const float wOde[3]);
    void GetBodyAngularVelOde(int32_t bodyHandle, float outWOde[3]) const;
    void AddBodyForceOde(int32_t bodyHandle, const float fOde[3], bool autoWake = true);
    void AddBodyTorqueOde(int32_t bodyHandle, const float tOde[3], bool autoWake = true);
    void AddBodyRelForceOde(int32_t bodyHandle, const float fLocOde[3], bool autoWake = true);
    void AddBodyRelTorqueOde(int32_t bodyHandle, const float tLocOde[3], bool autoWake = true);
    void AddBodyForceAtPosOde(int32_t bodyHandle, const float fOde[3], const float pOde[3], bool autoWake = true);
    void AddBodyForceAtRelPosOde(int32_t bodyHandle, const float fOde[3], const float pLocOde[3], bool autoWake = true);
    void AddBodyRelForceAtPosOde(int32_t bodyHandle, const float fLocOde[3], const float pOde[3], bool autoWake = true);
    void AddBodyRelForceAtRelPosOde(int32_t bodyHandle, const float fLocOde[3], const float pLocOde[3], bool autoWake = true);
    void SetBodyForceOde(int32_t bodyHandle, const float fOde[3]);
    void GetBodyForceOde(int32_t bodyHandle, float outFOde[3]) const;
    void SetBodyTorqueOde(int32_t bodyHandle, const float tOde[3]);
    void GetBodyTorqueOde(int32_t bodyHandle, float outTOde[3]) const;
    void SetBodyMassSphereTotal(int32_t bodyHandle, float totalMass, float radiusOde);
    void SetBodyMassBoxTotal(int32_t bodyHandle, float totalMass, float lxOde, float lyOde, float lzOde);
    void SetBodyMassCappedCylinderTotal(int32_t bodyHandle, float totalMass, int32_t direction, float radiusOde, float lengthOde);
    void SetBodyMassParameters(int32_t bodyHandle, float totalMass, const float cgOde[3], const float I[9]);
    int32_t GetBodyNumContactJoints(int32_t bodyHandle) const;
    void SyncBodyMirrorToOde(RuntimeOdeBody& body);
    void SyncBodyOdeToMirror(RuntimeOdeBody& body);

    // Geom API (real ODE dGeomID-backed, including custom Ellipsoid class)
    int32_t CreateSphereGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, float radiusChrome);
    int32_t CreateBoxGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, const float lengthsChrome[3]);
    int32_t CreateCappedCylinderGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, float radiusChrome, float lengthChrome);
    int32_t CreateEllipsoidGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, float radiusChrome, float heightChrome);
    int32_t CreatePlaneGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, float a, float b, float c, float dChrome);
    int32_t CreateRayGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, float lengthChrome);
    int32_t CreateTransformGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle);
    void DestroyGeom(int32_t geomHandle);
    RuntimeOdeGeom* FindGeom(int32_t geomHandle) const;
    void SetGeomBody(int32_t geomHandle, int32_t bodyHandle);
    void SetGeomEnabled(int32_t geomHandle, bool enabled);
    void SetGeomPositionOde(int32_t geomHandle, const float posOde[3]);
    void GetGeomPositionOde(int32_t geomHandle, float outPosOde[3]) const;
    void SetGeomRotationOde(int32_t geomHandle, const float R[9]);
    void GetGeomRotationOde(int32_t geomHandle, float outR[9]) const;
    void SetGeomCategoryBits(int32_t geomHandle, uint32_t bits);
    void SetGeomCollideBits(int32_t geomHandle, uint32_t bits);
    void SetSphereGeomRadius(int32_t geomHandle, float radiusChrome);
    void SetBoxGeomLengths(int32_t geomHandle, const float lengthsChrome[3]);
    void SetCappedCylinderGeomParams(int32_t geomHandle, float radiusChrome, float lengthChrome);
    void SetEllipsoidGeomParams(int32_t geomHandle, float radiusChrome, float heightChrome);
    void SetPlaneGeomParams(int32_t geomHandle, float a, float b, float c, float dChrome);
    void SetRayGeomLength(int32_t geomHandle, float lengthChrome);
    void SetRayGeom(int32_t geomHandle, const float originChrome[3], const float dir[3]);
    void SetGeomTransformChild(int32_t transformGeomHandle, int32_t childGeomHandle);
    void SetGeomTransformCleanup(int32_t transformGeomHandle, int32_t mode);
    void SetGeomTransformInfo(int32_t transformGeomHandle, int32_t mode);
    void ComputeGeomWorldPose(const RuntimeOdeGeom& geom, float outPosOde[3], float outRot[9]) const;
    void ComputeGeomAabbChrome(const RuntimeOdeGeom& geom, float outMinChrome[3], float outMaxChrome[3]) const;

    // Space API
    int32_t CreateSpace(RuntimeOdePhysics* owner, const std::string& name, int32_t parentSpaceHandle, OdeGeomClass spaceClass);
    void DestroySpace(int32_t spaceHandle);
    RuntimeOdeSpace* FindSpace(int32_t spaceHandle) const;
    void SpaceAdd(int32_t spaceHandle, int32_t geomHandle);
    void SpaceRemove(int32_t spaceHandle, int32_t geomHandle);
    bool SpaceQuery(int32_t spaceHandle, int32_t geomHandle) const;

    // JointGroup API
    int32_t CreateJointGroup(RuntimeOdePhysics* owner, const std::string& name);
    void DestroyJointGroup(int32_t groupHandle);
    void EmptyJointGroup(int32_t groupHandle);
    RuntimeOdeJointGroup* FindJointGroup(int32_t groupHandle) const;

    // Joint API (real ODE dJointID-backed: Ball, Hinge, Slider, Universal, Hinge2, Fixed, AMotor)
    int32_t CreateJoint(RuntimeOdePhysics* owner, const std::string& name, int32_t groupHandle, OdeJointType type);
    void DestroyJoint(int32_t jointHandle);
    RuntimeOdeJoint* FindJoint(int32_t jointHandle) const;
    void AttachJoint(int32_t jointHandle, int32_t body1Handle, int32_t body2Handle);
    void SetJointBallAnchorOde(int32_t jointHandle, const float anchorOde[3]);
    void GetJointBallAnchorOde(int32_t jointHandle, float outAnchorOde[3]) const;
    void SetJointHingeAnchorOde(int32_t jointHandle, const float anchorOde[3]);
    void GetJointHingeAnchorOde(int32_t jointHandle, float outAnchorOde[3]) const;
    void SetJointHingeAxis(int32_t jointHandle, const float axis[3]);
    void GetJointHingeAxis(int32_t jointHandle, float outAxis[3]) const;
    float GetJointHingeAngle(int32_t jointHandle) const;
    float GetJointHingeAngleRate(int32_t jointHandle) const;
    void SetJointSliderAxis(int32_t jointHandle, const float axis[3]);
    void GetJointSliderAxis(int32_t jointHandle, float outAxis[3]) const;
    float GetJointSliderPosition(int32_t jointHandle) const;
    float GetJointSliderPositionRate(int32_t jointHandle) const;
    void SetJointUniversalAnchorOde(int32_t jointHandle, const float anchorOde[3]);
    void SetJointUniversalAxis1(int32_t jointHandle, const float axis[3]);
    void SetJointUniversalAxis2(int32_t jointHandle, const float axis[3]);
    void SetJointHinge2AnchorOde(int32_t jointHandle, const float anchorOde[3]);
    void SetJointHinge2Axis1(int32_t jointHandle, const float axis[3]);
    void SetJointHinge2Axis2(int32_t jointHandle, const float axis[3]);
    float GetJointHinge2Angle1(int32_t jointHandle) const;
    float GetJointHinge2Angle1Rate(int32_t jointHandle) const;
    float GetJointHinge2Angle2Rate(int32_t jointHandle) const;
    void SetJointFixed(int32_t jointHandle);
    void SetJointAMotorMode(int32_t jointHandle, int32_t mode);
    void SetJointAMotorNumAxes(int32_t jointHandle, int32_t num);
    void SetJointAMotorAxis(int32_t jointHandle, int32_t anum, int32_t rel, const float axis[3]);
    void SetJointAMotorAngle(int32_t jointHandle, int32_t anum, float angle);
    float GetJointAMotorAngle(int32_t jointHandle, int32_t anum) const;
    float GetJointAMotorAngleRate(int32_t jointHandle, int32_t anum) const;
    void SetJointParam(int32_t jointHandle, int32_t paramId, float value);
    float GetJointParam(int32_t jointHandle, int32_t paramId) const;
    bool AreBodiesConnected(int32_t body1Handle, int32_t body2Handle) const;
    bool AreBodiesConnectedExcluding(int32_t body1Handle, int32_t body2Handle, OdeJointType excludedType) const;

    // Helper for applying a ContactParams script node
    static void ApplyContactParamsNode(const chrome::script::RuntimeScriptNode& node,
                                       RuntimeOdeContactSurface& outSurface);

    // Math helpers for rotation matrices & quaternions
    static void QuatToRotMatrix(const float q[4], float outR[9]);
    static void RotMatrixToQuat(const float R[9], float outQ[4]);
    static void RecomputeBodyMassInverses(RuntimeOdeBody& body);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    bool ResolveContactSurface(const RuntimeOdePhysics* p1,
                               const RuntimeOdePhysics* p2,
                               OdeCollisionGeomClass targetClass,
                               RuntimeOdeContactSurface& outSurface,
                               float outFDir1[3],
                               bool& outUseFDir1) const;
    void NotifyCollision(const RuntimeOdePhysics* physics,
                         int32_t ourGeom,
                         uint32_t otherControlObject,
                         int32_t otherGeom,
                         OdeCollisionGeomClass targetClass,
                         const float hitPointOde[3]);

    std::filesystem::path dataDir_;
    RuntimeOdeWorldConfig config_{};
    float stepAccumulatorSec_ = 0.0f;
    uint64_t stepCount_ = 0u;
    uint64_t geomTriCacheRebuildCount_ = 0u;

    RuntimeOdeHandleTable handles_;
    int32_t globalSpaceHandle_ = 0;
    int32_t collisionJointGroupHandle_ = 0;

    std::unordered_map<int32_t, std::unique_ptr<RuntimeOdeBody>> bodies_;
    std::unordered_map<int32_t, std::unique_ptr<RuntimeOdeGeom>> geoms_;
    std::unordered_map<int32_t, std::unique_ptr<RuntimeOdeSpace>> spaces_;
    std::unordered_map<int32_t, std::unique_ptr<RuntimeOdeJointGroup>> jointGroups_;
    std::unordered_map<int32_t, std::unique_ptr<RuntimeOdeJoint>> joints_;

    std::unordered_map<uint32_t, std::unique_ptr<RuntimeOdePhysics>> physicsObjects_;
    std::vector<RuntimeOdePhysics*> auxPhysics_;

    const chrome::scene::RuntimeTerrainSampler* terrainSampler_ = nullptr;
    const chrome::scene::RuntimeCollisionWorld* collisionWorld_ = nullptr;
    CollisionCallback collisionCallback_;
    SyncCallback syncCallback_;
    NonOdeObjectFilterCallback nonOdeObjectFilter_;
    OdeMovingNonOdePredicate movingNonOdePredicate_;
    chrome::scene::ElementMatrixProvider elemMatProvider_;
};

} // namespace chrome::physics
