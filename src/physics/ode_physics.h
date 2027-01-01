#pragma once

#include "physics/ode_types.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

namespace chrome::script {
struct RuntimeScriptNode;
}

namespace chrome::physics {

class RuntimeOdeWorld;
struct RuntimeOdeObjectSync;

// Per-object ODE physics container (x86 counterpart: CODEPhysics, sizeof=0x2fc)
// SRC: ChromeEngine2.c:99124-99240 (FUN_100d6810), 100105-100348 (FUN_100d7bd0/FUN_100d7f50)
class RuntimeOdePhysics {
public:
    RuntimeOdePhysics(RuntimeOdeWorld& world, uint32_t ownerControlObjectHandle);
    virtual ~RuntimeOdePhysics();

    RuntimeOdeWorld& World() { return world_; }
    const RuntimeOdeWorld& World() const { return world_; }
    uint32_t OwnerControlObjectHandle() const { return ownerControlObjectHandle_; }
    virtual bool IsGravityWalk() const { return false; }

    // Script loader for PhysicsParams / PhysicsCollisionResponse / ContactParams
    // SRC: ChromeEngine2.c:107709-108110 (FUN_100e1e50), Data/Physics/ODEPhysics.def
    bool LoadPhysicsScript(const std::filesystem::path& scrPath, std::string& outError);
    void ApplyScriptNodes(const std::vector<chrome::script::RuntimeScriptNode>& nodes);

    // Control mode & center body
    // SRC: ChromeEngine2.c:100105-100222 (FUN_100d7bd0)
    void SetControlMode(int32_t mode, int32_t centerBodyHandle);
    int32_t ControlMode() const { return controlMode_; }
    int32_t CenterBodyHandle() const { return centerBodyHandle_; }

    // Collision flags & notifications
    uint32_t CollisionFlags() const { return collisionFlags_; }
    void SetCollisionFlags(uint32_t flags) { collisionFlags_ |= flags; }
    void ClearCollisionFlags(uint32_t flags) { collisionFlags_ &= ~flags; }

    uint32_t CollisionNotifyFlags() const { return collisionNotifyFlags_; }
    void SetCollisionNotifyFlags(uint32_t flags) { collisionNotifyFlags_ |= flags; }
    void ClearCollisionNotifyFlags(uint32_t flags) { collisionNotifyFlags_ &= ~flags; }

    // Per-class collision response (5 classes in OdeCollisionGeomClass)
    void SetCollisionResponse(int32_t geomClass, int32_t response);
    int32_t GetCollisionResponse(int32_t geomClass) const;
    void SetCollisionResponseParam(int32_t geomClass, float param);
    float GetCollisionResponseParam(int32_t geomClass) const;
    void SetDefaultCollisionResponse();

    const RuntimeOdeContactSurface& UserContactSurface() const { return userContactSurface_; }
    RuntimeOdeContactSurface& UserContactSurface() { return userContactSurface_; }

    // PhysicsParams getters
    float MaxLinearVel() const { return maxLinearVel_; }
    float MaxAngularVel() const { return maxAngularVel_; }
    float AutoDisableLinearVel() const { return autoDisableLinearVel_; }
    float AutoDisableAngularVel() const { return autoDisableAngularVel_; }
    float LinearVelGate() const { return linearVelGate_; }
    float AngularVelGate() const { return angularVelGate_; }
    bool IsMassPoint() const { return massPoint_; }
    bool UseCollisionHullForTrees() const { return collisionHullForTrees_; }
    bool IsFrozen() const { return frozen_; }
    void SetFrozen(bool f) { frozen_ = f; }

    // Named resource registration (mirrors CODEPhysics+0x18 vectors of (name, ptr) in FUN_100d8520)
    // SRC: ChromeEngine2.c:100476-100545 (FUN_100d8520)
    void RegisterBody(const std::string& name, int32_t handle);
    void UnregisterBody(int32_t handle);
    int32_t FindBodyIdByName(const std::string& name) const;
    const std::vector<int32_t>& BodyHandles() const { return bodyHandles_; }

    void RegisterGeom(const std::string& name, int32_t handle);
    void UnregisterGeom(int32_t handle);
    int32_t FindGeomIdByName(const std::string& name) const;
    const std::vector<int32_t>& GeomHandles() const { return geomHandles_; }

    void RegisterJoint(const std::string& name, int32_t handle);
    void UnregisterJoint(int32_t handle);
    int32_t FindJointIdByName(const std::string& name) const;

    void RegisterJointGroup(const std::string& name, int32_t handle);
    void UnregisterJointGroup(int32_t handle);
    int32_t FindJointGroupIdByName(const std::string& name) const;

    void RegisterSpace(const std::string& name, int32_t handle);
    void UnregisterSpace(int32_t handle);
    int32_t FindSpaceIdByName(const std::string& name) const;

    // Step lifecycle hooks invoked by RuntimeOdeWorld::Step
    // SRC: ChromeEngine2.c:107356-107432 (FUN_100e1730), 100224-100368 (FUN_100d7f50)
    virtual void PreStep(float dtSec);
    virtual void PreSolve(float dtSec);
    virtual void PostSolve(float dtSec);
    virtual void PostUpdate(float dtSec, RuntimeOdeObjectSync& outSync);

    void DestroyOwnedResources();

    // Serializable CODEPhysics state snapshot
    // SRC: ChromeEngine2.c:99630-99925 (FUN_100d7170, FUN_100d7590)
    struct OdePhysicsSnapshot {
        std::array<int32_t, 5> collisionResponse{};
        std::array<float, 5> collisionResponseParam{};
        bool massPoint = false;
        bool collisionHullForTrees = false;
        bool frozen = false;
        float maxLinearVel = -1.0f;
        float maxAngularVel = -1.0f;
        float autoDisableLinearVel = 0.0f;
        float autoDisableAngularVel = 0.0f;
        float linearVelGate = 0.0f;
        float angularVelGate = 0.0f;
        float airTime = 0.0f;
        bool forceAirFlag = false;
        float freeFallTime = 0.0f;
        bool hasBody = false;
        float pos[3] = {0.0f, 0.0f, 0.0f};
        float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        float linVel[3] = {0.0f, 0.0f, 0.0f};
        float angVel[3] = {0.0f, 0.0f, 0.0f};
        float force[3] = {0.0f, 0.0f, 0.0f};
        float torque[3] = {0.0f, 0.0f, 0.0f};
        bool gravityMode = true;
        bool autoDisableFlag = false;
        float mass = 1.0f;
        bool enabled = true;
    };

    OdePhysicsSnapshot CapturePhysicsSnapshot(int32_t primaryBodyHandle = 0) const;
    void RestorePhysicsSnapshot(const OdePhysicsSnapshot& snap, int32_t primaryBodyHandle = 0);

protected:
    RuntimeOdeWorld& world_;
    uint32_t ownerControlObjectHandle_ = 0;

    int32_t controlMode_ = static_cast<int32_t>(OdeControlMode::None);
    int32_t centerBodyHandle_ = 0;

    uint32_t collisionFlags_ = 0xFFFFFFFFu;
    uint32_t collisionNotifyFlags_ = 0u;
    std::array<int32_t, 5> collisionResponse_ = {
        static_cast<int32_t>(OdeCollisionResponse::Auto),
        static_cast<int32_t>(OdeCollisionResponse::Auto),
        static_cast<int32_t>(OdeCollisionResponse::Auto),
        static_cast<int32_t>(OdeCollisionResponse::Auto),
        static_cast<int32_t>(OdeCollisionResponse::Ignore),
    };
    std::array<float, 5> collisionResponseParam_ = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    RuntimeOdeContactSurface userContactSurface_{};

    // PhysicsParams (Chrome units: cm/s, rad/s)
    float maxLinearVel_ = -1.0f;
    float maxAngularVel_ = -1.0f;
    float autoDisableLinearVel_ = 0.0f;
    float autoDisableAngularVel_ = 0.0f;
    float linearVelGate_ = 0.0f;
    float angularVelGate_ = 0.0f;
    bool massPoint_ = false;
    bool collisionHullForTrees_ = false;
    bool frozen_ = false;
    float airTime_ = 0.0f;
    bool forceAirFlag_ = false;
    float freeFallTime_ = 0.0f;

    std::vector<int32_t> bodyHandles_;
    std::vector<int32_t> geomHandles_;
    std::vector<int32_t> jointHandles_;
    std::vector<int32_t> jointGroupHandles_;
    std::vector<int32_t> spaceHandles_;

    std::unordered_map<std::string, int32_t> bodyNames_;
    std::unordered_map<std::string, int32_t> geomNames_;
    std::unordered_map<std::string, int32_t> jointNames_;
    std::unordered_map<std::string, int32_t> jointGroupNames_;
    std::unordered_map<std::string, int32_t> spaceNames_;
};

// Player/character ODE GravityWalk physics (x86 counterpart: CODEGravityWalk, EPhysics._ODE_GRAVITYWALK = 9)
// SRC: ChromeEngine2.c:113449-113950 (FUN_100f7550, FUN_100f7700, FUN_100f8900..FUN_100f8de0),
//      105235-105390 (FUN_100dea40/FUN_100dee70), 107002-107058 (FUN_100e0fd0),
//      114366-114445 (FUN_100f9ae0/FUN_100f9be0/FUN_100f9c30), 114596-114782 (FUN_100f9fd0/FUN_100fa150)
class RuntimeOdeGravityWalk final : public RuntimeOdePhysics {
public:
    RuntimeOdeGravityWalk(RuntimeOdeWorld& world, uint32_t ownerControlObjectHandle);
    ~RuntimeOdeGravityWalk() override = default;

    bool IsGravityWalk() const override { return true; }

    // Initializes "PlayerBody" (mass 100.0) and "PlayerGeom" (custom Ellipsoid) and loads ODEGravityWalk.scr
    // SRC: ChromeEngine2.c:113449-113615 (FUN_100f7550, FUN_100f7700)
    bool Init(const float worldPosChrome[3],
              float radiusChrome,
              float heightChrome,
              const std::filesystem::path& scrPath,
              std::string* outError = nullptr);

    // Parses Data/Physics/ODEGravityWalk.scr
    // SRC: ChromeEngine2.c:113680-113950 (FUN_100f8900..FUN_100f8e20)
    bool LoadGravityWalkScript(const std::filesystem::path& scrPath, std::string& outError);

    // Dynamic ellipsoid update from MeshObject.SetEllipsoid(fRadius, fHeight, fYPos)
    // SRC: ChromeEngine2.c:101935-101950 (FUN_100da240), 113580 (FUN_100f7700)
    void SetEllipsoidChrome(float radiusChrome, float heightChrome, float yPosChrome);
    float EllipsoidRadiusChrome() const { return capsuleRadiusChrome_; }
    float EllipsoidHeightChrome() const { return capsuleHeightChrome_; }
    float FootOffsetChrome() const { return footOffsetChrome_; }

    // ControlObject mass for gravity mode (0 -> gravityMode=0) and gravity scaling co->mass / 115.0f
    // SRC: ChromeEngine2.dll:0x100F54FD-0x100F5527 (CODEGravityWalk::Update dBodySetGravityMode(body, co->mass != 0.0f)),
    //      ChromeEngine2.c:114596-114626 (FUN_100f9fd0)
    void SetControlObjectMass(float mass);
    float ControlObjectMass() const { return coMass_; }

    // ControlObject.SetPhysicsActive(bool) guard for DisableUntilInputImpulse / EnableAfterInputImpulse
    // SRC: ChromeEngine2.c:56549-56570 (FUN_1005a9f0), 114402-114445 (FUN_100f9be0/FUN_100f9c30)
    void SetControlObjectPhysicsActive(bool active);
    bool ControlObjectPhysicsActive() const { return coPhysicsActive_; }

    // ControlObject horizontal forward vector for default fdir1 in PreSolve
    // SRC: ChromeEngine2.c:105235-105265 (FUN_100dea40)
    void SetControlObjectForward(const float fwd[3]);

    // Disables PlayerBody & sets all 5 collision responses to Ignore until input impulse
    // SRC: ChromeEngine2.c:114402-114424 (FUN_100f9be0)
    void DisableUntilInputImpulse();

    // Restores PlayerBody & saved 5 collision responses (ONLY if coPhysicsActive_ == true)
    // SRC: ChromeEngine2.c:114426-114445 (FUN_100f9c30)
    void EnableAfterInputImpulse();

    bool IsDisabledUntilInputImpulse() const { return disabledUntilInputImpulse_; }

    // Movement & teleport interface from ControlObject
    void SetWorldPosChrome(const float posChrome[3]);
    void GetWorldPosChrome(float outPosChrome[3]) const;
    void SetDesiredVelocityChrome(const float velChrome[3], float walkAccelChrome = 0.0f);
    void SetMaxFallSpeedChrome(const float maxFallSpeedChrome[3]);
    void TriggerJumpChrome(const float jumpVelChrome[3]);

    // Ground & slope status (updated after collision from contact joints of type dJointTypeContact = 4)
    // SRC: ChromeEngine2.c:106980-107058 (FUN_100e0f80, FUN_100e0fd0)
    bool IsOnGround() const { return onGround_; }
    bool IsMoveBlockedBySlope() const { return moveBlockedBySlope_; }
    float BlockMoveTimer() const { return blockMoveTimer_; }
    bool HasDesiredHorizontalMove() const {
        return (desiredVelChrome_[0] * desiredVelChrome_[0] + desiredVelChrome_[2] * desiredVelChrome_[2]) > 1.0f;
    }
    void GetDesiredVelocityChrome(float outVel[3]) const {
        outVel[0] = desiredVelChrome_[0];
        outVel[1] = desiredVelChrome_[1];
        outVel[2] = desiredVelChrome_[2];
    }
    int32_t PlayerBodyHandle() const { return playerBodyHandle_; }
    int32_t PlayerGeomHandle() const { return playerGeomHandle_; }

    // Scripted ODEGravityWalkParams getters (for CLI verification & gameplay)
    float BlockMoveThresholdAngleDeg() const { return blockMoveThresholdAngleDeg_; }
    float CosBlockMoveThreshold() const { return cosBlockMoveThreshold_; }
    float MaxBlockMoveDelay() const { return maxBlockMoveDelay_; }
    float JumpMu() const { return jumpMu_; }
    float JumpMu2() const { return jumpMu2_; }
    float SqueezeMinDamageForce() const { return squeezeMinDamageForce_; }
    float SqueezeCoeff() const { return squeezeCoeff_; }
    float SqueezeDamage() const { return squeezeDamage_; }
    float FreeFallTimeToDamage() const { return freeFallTimeToDamage_; }
    float FreeFallDamagePeriod() const { return freeFallDamagePeriod_; }
    float FreeFallDamageValue() const { return freeFallDamageValue_; }

    // ODEGW state accessors (for ControlObject.*ODEGW* JNI methods)
    void SetIgnorePositionChange(bool ignore) { ignorePositionChange_ = ignore; }
    bool IgnorePositionChange() const { return ignorePositionChange_; }
    void SetDoneUpdates(int32_t n) { doneUpdates_ = n; }
    int32_t DoneUpdates() const { return doneUpdates_; }
    void SetFDir1(const float v[3]);
    void GetFDir1(float outV[3]) const;
    void SetVelocityAccumulator(const float v[3]);
    void GetVelocityAccumulator(float outV[3]) const;
    void SetStateBParam(int idx, bool v);
    bool GetStateBParam(int idx) const;
    void SetStateFParam(int idx, float v);
    float GetStateFParam(int idx) const;

    // Contact & feedback hooks invoked during RuntimeOdeWorld::Step
    void ResetStepContacts();
    void RecordContactNormal(const float normal[3]);
    void RecordContactFeedbackForce(const float forceOde[3]);
    void UpdateGroundDetection(float dtSec, int32_t contactJointCount);

    void PreStep(float dtSec) override;
    void PreSolve(float dtSec) override;
    void PostSolve(float dtSec) override;
    void PostUpdate(float dtSec, RuntimeOdeObjectSync& outSync) override;

    // Serializable CODEGravityWalk state snapshot
    // SRC: ChromeEngine2.c:114049-114091 (FUN_100f93d0), 101894-101930 (FUN_100da1a0/1f0), 114647-114675 (FUN_100fa110/130)
    struct OdeGravityWalkSnapshot {
        OdePhysicsSnapshot base{};
        float desiredVelChrome[3] = {0.0f, 0.0f, 0.0f};
        float velAccumulator[3] = {0.0f, 0.0f, 0.0f};
        float fdir1[3] = {0.0f, 1.0f, 0.0f};
        bool onGround = true;
        bool moveBlockedBySlope = false;
        bool jumpingInAir = false;
        bool disabledUntilInputImpulse = false;
        bool ignorePositionChange = false;
        float blockMoveTimer = 0.0f;
        int32_t doneUpdates = 0;
        float capsuleRadiusChrome = 35.0f;
        float capsuleHeightChrome = 185.0f;
        float footOffsetChrome = 92.5f;
        std::array<int32_t, 5> savedCollisionResponse{};
        std::array<bool, 2> stateBParams{false, false};
        std::array<float, 5> stateFParams{0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    };

    OdeGravityWalkSnapshot CaptureGravityWalkSnapshot() const;
    void RestoreGravityWalkSnapshot(const OdeGravityWalkSnapshot& snap);

private:
    int32_t playerBodyHandle_ = 0;
    int32_t playerGeomHandle_ = 0;
    float capsuleRadiusChrome_ = 35.0f;
    float capsuleHeightChrome_ = 185.0f;
    float footOffsetChrome_ = 92.5f; // vertical offset from ControlObject origin to body center

    float coMass_ = 115.0f;          // ControlObject::mass (115.0 = 1.0x gravity, FUN_100f9fd0)
    bool coPhysicsActive_ = true;    // ControlObject::physicsActive guard (FUN_1005a9f0 / FUN_100f9c30)
    float coForward_[3] = {0.0f, 0.0f, 1.0f};

    // Parameters from Data/Physics/ODEGravityWalk.scr
    // SRC: ChromeEngine2.c:113680-113950, Data/Physics/ODEGravityWalk.scr:22-33
    float blockMoveThresholdAngleDeg_ = 46.0f;
    float cosBlockMoveThreshold_ = 0.69465837f; // cos(46 deg)
    float maxBlockMoveDelay_ = 0.2f;
    float jumpMu_ = 0.7f;
    float jumpMu2_ = 1000.0f;
    float squeezeMinDamageForce_ = 500000.0f;
    float squeezeCoeff_ = 0.05f;
    float squeezeDamage_ = 100.0f;
    float freeFallTimeToDamage_ = 3.0f;
    float freeFallDamagePeriod_ = 1.0f;
    float freeFallDamageValue_ = 400.0f;

    // Runtime state
    bool disabledUntilInputImpulse_ = false;
    std::array<int32_t, 5> savedCollisionResponse_{};
    float desiredVelChrome_[3] = {0.0f, 0.0f, 0.0f};
    float walkAccelChrome_ = 0.0f;
    // SRC: ChromeEngine2.c:113469 (FUN_100f7550: +0x58=0xf149f2ca=-1e30f), 113858-113863 (FUN_100f8da0)
    float maxFallSpeedChrome_[3] = {0.0f, -1e30f, 0.0f};
    bool hasJumpPending_ = false;
    float pendingJumpVelChrome_[3] = {0.0f, 0.0f, 0.0f};
    bool jumpingInAir_ = false;

    bool stepHadAnyContact_ = false;
    bool stepHadWalkableContact_ = false;
    float maxStepNormalY_ = -1.0f;

    // Per-step dJointFeedback squeeze accumulation (FUN_100fa150:114656-114782)
    int32_t stepFeedbackCount_ = 0;
    float stepFeedbackSumMag_ = 0.0f;
    float stepFeedbackSumVec_[3] = {0.0f, 0.0f, 0.0f};
    float pendingSqueezeDamage_ = 0.0f;
    float pendingSqueezeDir_[3] = {0.0f, 1.0f, 0.0f};

    bool onGround_ = true;
    bool moveBlockedBySlope_ = false;
    float blockMoveTimer_ = 0.0f;
    float pendingFreeFallDamage_ = 0.0f;

    // Network/script state fields exposed via GetODEGW*/SetODEGW*
    bool ignorePositionChange_ = false;
    int32_t doneUpdates_ = 0;
    float fdir1_[3] = {0.0f, 1.0f, 0.0f};
    float velAccumulator_[3] = {0.0f, 0.0f, 0.0f};
    std::array<bool, 2> stateBParams_ = {false, false};
    std::array<float, 5> stateFParams_ = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
};

} // namespace chrome::physics
