#pragma once

#include "physics/ode_physics.h"
#include "physics/ode_world.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace chrome::physics {

// Per-joint configuration parsed from Data/Physics/ODEBiped.scr -> Joints()
// SRC: Data/Physics/ODEBiped.scr:24-187, ChromeEngine2.c:198608-198820 (FUN_1018af00)
struct RuntimeOdeBipedJointDef {
    std::string name; // e.g. "PELVIS L_THIGH"
    int32_t dof = 3;  // 1, 2 or 3
    float stops[6] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f}; // lo1, hi1, lo2, hi2, lo3, hi3
    float anchor1[3] = {0.0f, 0.0f, 0.0f};
    float anchor2[3] = {0.0f, 0.0f, 0.0f};
    float frictionForce = 1.0f;
    float stopErp = 0.15f;
    float stopCfm = 0.001f;
    float cfm = 0.00001f;
    float fudgeFactor = 0.9f;
};

// Parsed configuration from Data/Physics/ODEBiped.scr
// SRC: Data/Physics/ODEBiped.scr:1-216, ChromeEngine2.c:198608-198820 (FUN_1018af00)
struct RuntimeOdeBipedConfig {
    // BipedParams()
    float maxBodyForce = 9000000.0f;
    float forceStrengthRatio = 2.5f;
    float forceUpAmplifyRatio = 20.0f;

    // PhysicsParams()
    float maxLinearVel = 2000.0f;
    float maxAngularVel = 20.0f;
    float autoDisableLinearVel = 1.5f;
    float autoDisableAngularVel = 1.5f;

    // Collision responses for TorsoSpace / LimbsSpace / Off (5 geom classes)
    // SRC: Data/Physics/ODEBiped.scr:59-101 (Slide = 3, Ignore = 0)
    std::array<int32_t, 5> torsoResponses = {3, 3, 3, 3, 0};
    std::array<float, 5> torsoParams = {800.0f, 800.0f, 800.0f, 800.0f, 0.0f};
    std::array<int32_t, 5> limbsResponses = {3, 3, 3, 3, 3};
    std::array<float, 5> limbsParams = {600.0f, 600.0f, 600.0f, 600.0f, 600.0f};

    // BonesWeightDistribution() (11 bones)
    std::vector<std::pair<std::string, float>> boneWeights;

    // Joints() (10 joints)
    std::vector<RuntimeOdeBipedJointDef> joints;
};

// Single ragdoll bone binding (bone name <-> ODE body & geom)
// SRC: ChromeEngine2.c:198810-198960 (FUN_1018af00: +0x1ac body, +0x204 geom, +0x2c8 local AABB center in cm)
struct RuntimeOdeBipedBone {
    std::string boneName;
    int32_t meshElementId = -1;
    int32_t bodyHandle = 0;
    int32_t geomHandle = 0;
    bool isTorso = false;
    float massKg = 1.0f;
    float aabbCenterCm[3] = {0.0f, 0.0f, 0.0f};
    float geomSizeCm[3] = {20.0f, 20.0f, 20.0f};
};

// Exact ODE <-> MeshElement matrix sync helpers
// SRC: ChromeEngine2.c:101363-101395 (FUN_100d97f0 ODE_BodySynchronizeWithMeshElement),
//      101398-101465 (FUN_100d98a0 ODE_MeshElementSynchronizeWithBody)
void SyncOdeBodyFromMeshElementMatrix(const float worldMatColMajor[16], RuntimeOdeBody& outBody);
void SyncMeshElementMatrixFromOdeBody(const RuntimeOdeBody& body, float outWorldMatColMajor[16]);

// Parses Data/Physics/ODEBiped.scr
// SRC: Data/Physics/ODEBiped.scr:1-216, ChromeEngine2.c:198608-198820 (FUN_1018af00)
bool LoadOdeBipedScript(const std::filesystem::path& scrPath,
                        RuntimeOdeBipedConfig& outConfig,
                        std::string& outError);

// Zero-allocation pose sync output for CODEBiped (uses pre-resolved meshElementId from FUN_1018af00)
// SRC: ChromeEngine2.c:198810-198960 (FUN_1018af00 +0x150), 200854-201020 (FUN_1018f6d0/FUN_1018f730)
struct OdeBipedBonePoseOut {
    int32_t meshElementId = -1;
    std::array<float, 16> worldMat{};
};

// 11-bone ragdoll controller (x86 counterpart: CODEBiped, EPhysics._ODE_BIPED = 7)
// SRC: JavaChromeEngine/MeshObject.java:556,669,1800,
//      ChromeEngine2.c:63035-63075 (FUN_10080370 case 7),
//      199274-199540 (FUN_1018c530/cc40/cc80),
//      200670-201020 (FUN_1018f250/f430/f4f0/f560/f6d0/f730)
class RuntimeOdeBiped {
public:
    RuntimeOdeBiped() = default;
    ~RuntimeOdeBiped();

    RuntimeOdeBiped(const RuntimeOdeBiped&) = delete;
    RuntimeOdeBiped& operator=(const RuntimeOdeBiped&) = delete;

    // Creates 2 RuntimeOdePhysics instances (TorsoSpace & LimbsSpace), BipedJointGroup,
    // 11 bone bodies weighted by fBodyMass (Sphere/Box/CCylinder+GeomTransform from .3da AABB)
    // + 4 auxiliary hand/foot spheres, and 10 joints (4 Hinge + 6 Ball+Euler AMotor) from ODEBiped.scr.
    // SRC: ChromeEngine2.c:198810-199440 (FUN_1018af00/c530), 200250-200425 (FUN_1018d930), 200670-200900
    bool Create(RuntimeOdeWorld& world,
                uint32_t ownerControlObjectHandle,
                float bodyMass,
                const std::filesystem::path& scrPath,
                const std::unordered_map<std::string, std::array<float, 16>>* initialBoneMatrices = nullptr,
                std::string* outError = nullptr,
                const std::unordered_map<std::string, std::array<float, 6>>* initialBoneLocalAabbs = nullptr);

    // Releases TorsoSpace, LimbsSpace, joints & bodies while preserving frozen final pose
    // SRC: ChromeEngine2.c:200800-200860 (FUN_1018f4f0)
    void ReleaseOdeResources();

    // Copies body poses to bone world matrices; freezes & releases ODE resources when all bodies auto-disable
    // SRC: ChromeEngine2.c:200920-201020 (FUN_1018f6d0 / FUN_1018f730)
    void UpdatePoseSync(std::unordered_map<std::string, std::array<float, 16>>& outBoneWorldMatrices);

    // Resolves a bone's meshElementId once at creation/restore time (avoids per-frame name lookups)
    // SRC: ChromeEngine2.c:198810-198960 (FUN_1018af00 +0x150)
    void SetBoneMeshElementId(const std::string& boneName, int32_t meshElementId);

    // Zero-allocation pose sync using pre-resolved meshElementId; returns false immediately if already frozen.
    // SRC: ChromeEngine2.c:100334-100340 (FUN_100d7f50), 100635-100650 (FUN_100d87d0), 200776-201020 (FUN_1018f4f0/f6d0/f730)
    bool UpdatePoseSyncDirect(std::vector<OdeBipedBonePoseOut>& outPoses);

    // Applies directional/radial death impact impulse to ragdoll bodies (PhysicsDirExplosion / PhysicsExplosion)
    // SRC: ChromeEngine2.c:62780-62825 (FUN_1007fdd0 / FUN_1007fe90), 201276-201296, JavaChromeGame/Physics.java:79-135
    void ApplyDirectionalExplosion(const float hitPosChrome[3],
                                   const float dir[3],
                                   float strength,
                                   float duration,
                                   float radiusChrome);
    void ApplyRadialExplosion(const float hitPosChrome[3],
                              float strength,
                              float duration,
                              float radiusChrome);

    bool IsCreated() const { return created_; }
    bool IsFrozen() const { return frozen_; }
    float BodyMass() const { return bodyMass_; }
    uint64_t SimulatedSteps() const { return simulatedSteps_; }
    std::string FormatDebugSnapshot() const;
    const RuntimeOdeBipedConfig& Config() const { return config_; }
    const std::vector<RuntimeOdeBipedBone>& Bones() const { return bones_; }
    const std::vector<int32_t>& JointHandles() const { return jointHandles_; }
    const std::vector<int32_t>& AMotorJointHandles() const { return amotorJointHandles_; }
    const std::vector<int32_t>& AuxGeomHandles() const { return auxGeomHandles_; }
    int32_t TorsoSpaceHandle() const { return torsoSpaceHandle_; }
    int32_t LimbsSpaceHandle() const { return limbsSpaceHandle_; }
    int32_t JointGroupHandle() const { return jointGroupHandle_; }
    RuntimeOdePhysics* TorsoPhysics() const { return torsoPhysics_.get(); }
    RuntimeOdePhysics* LimbsPhysics() const { return limbsPhysics_.get(); }

    // Serializable CODEBiped ragdoll state snapshot
    // SRC: ChromeEngine2.c:63421-63424 (FUN_10080d80 +0x708), 200776-201020 (FUN_1018f4f0/f6d0)
    struct OdeBipedBoneSnapshot {
        std::string boneName;
        int32_t meshElementId = -1;
        std::array<float, 16> worldMat{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
        bool hasLiveBody = false;
        float pos[3] = {0.0f, 0.0f, 0.0f};
        float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        float linVel[3] = {0.0f, 0.0f, 0.0f};
        float angVel[3] = {0.0f, 0.0f, 0.0f};
        bool enabled = false;
    };
    struct OdeBipedSnapshot {
        float bodyMass = 80.0f;
        bool frozen = true;
        uint64_t simulatedSteps = 0u;
        std::vector<OdeBipedBoneSnapshot> bones;
    };

    OdeBipedSnapshot CaptureSnapshot() const;
    void RestoreFrozenSnapshot(const OdeBipedSnapshot& snap);
    bool RestoreLiveSnapshot(RuntimeOdeWorld& world,
                             uint32_t ownerControlObjectHandle,
                             const std::filesystem::path& scrPath,
                             const OdeBipedSnapshot& snap,
                             const std::unordered_map<std::string, std::array<float, 6>>* initialBoneLocalAabbs = nullptr);

private:
    struct ActiveExplosion {
        bool directional = true;
        float hitPosChrome[3] = {0.0f, 0.0f, 0.0f};
        float dir[3] = {0.0f, 0.0f, 1.0f};
        float strength = 0.0f;
        float radiusChrome = 0.0f;
        float remainingDurationSec = 0.0f;
        bool hasHitPos = false;
    };

    void ApplyExplosionForcesOnce(const ActiveExplosion& exp);

    RuntimeOdeWorld* world_ = nullptr;
    uint32_t ownerControlObjectHandle_ = 0;
    float bodyMass_ = 80.0f;
    bool created_ = false;
    bool frozen_ = false;
    uint64_t lastSyncedStepCount_ = 0u;
    uint64_t simulatedSteps_ = 0u;
    ActiveExplosion activeExplosion_{};

    RuntimeOdeBipedConfig config_{};
    std::unique_ptr<RuntimeOdePhysics> torsoPhysics_;
    std::unique_ptr<RuntimeOdePhysics> limbsPhysics_;
    int32_t torsoSpaceHandle_ = 0;
    int32_t limbsSpaceHandle_ = 0;
    int32_t jointGroupHandle_ = 0;

    std::vector<RuntimeOdeBipedBone> bones_;
    std::vector<int32_t> jointHandles_;
    std::vector<int32_t> amotorJointHandles_;
    std::vector<int32_t> auxGeomHandles_;
    std::unordered_map<std::string, std::array<float, 16>> frozenBoneMatrices_;
};

} // namespace chrome::physics
