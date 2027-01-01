#include "physics/ode_physics.h"

#include "physics/ode_world.h"
#include "script/script_parser.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace chrome::physics {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kRefGravityMass = 115.0f; // SRC: ChromeEngine2.c:114596-114626 (FUN_100f9fd0: 1.0/115.0 = 0.008695652)

} // namespace

// ============================================================================
// RuntimeOdePhysics (x86 counterpart: CODEPhysics, sizeof=0x2fc)
// SRC: ChromeEngine2.c:99124-99240 (FUN_100d6810), 100105-100368 (FUN_100d7bd0/FUN_100d7f50)
// ============================================================================

RuntimeOdePhysics::RuntimeOdePhysics(RuntimeOdeWorld& world, uint32_t ownerControlObjectHandle)
    : world_(world)
    , ownerControlObjectHandle_(ownerControlObjectHandle) {
    SetDefaultCollisionResponse();
}

RuntimeOdePhysics::~RuntimeOdePhysics() {
    DestroyOwnedResources();
}

void RuntimeOdePhysics::DestroyOwnedResources() {
    const auto jointsCopy = jointHandles_;
    for (int32_t h : jointsCopy) {
        world_.DestroyJoint(h);
    }
    const auto groupsCopy = jointGroupHandles_;
    for (int32_t h : groupsCopy) {
        world_.DestroyJointGroup(h);
    }
    const auto geomsCopy = geomHandles_;
    for (int32_t h : geomsCopy) {
        world_.DestroyGeom(h);
    }
    const auto bodiesCopy = bodyHandles_;
    for (int32_t h : bodiesCopy) {
        world_.DestroyBody(h);
    }
    const auto spacesCopy = spaceHandles_;
    for (int32_t h : spacesCopy) {
        world_.DestroySpace(h);
    }
}

bool RuntimeOdePhysics::LoadPhysicsScript(const std::filesystem::path& scrPath, std::string& outError) {
    // SRC: ChromeEngine2.c:107709-108110 (FUN_100e1e50), Data/Physics/ODEPhysics.def
    chrome::script::RuntimeScriptParser parser;
    std::vector<chrome::script::RuntimeScriptNode> nodes;
    if (!parser.ParseFile(scrPath, nodes, outError)) {
        return false;
    }
    ApplyScriptNodes(nodes);
    return true;
}

void RuntimeOdePhysics::ApplyScriptNodes(const std::vector<chrome::script::RuntimeScriptNode>& nodes) {
    for (const auto& node : nodes) {
        if (node.NameEquals("PhysicsParams")) {
            for (const auto& c : node.children) {
                if (c.NameEquals("SetMaxLinearVelocity") && !c.params.empty()) {
                    maxLinearVel_ = c.params[0].AsFloat();
                } else if (c.NameEquals("SetMaxAngularVelocity") && !c.params.empty()) {
                    maxAngularVel_ = c.params[0].AsFloat();
                } else if (c.NameEquals("SetAutoDisableLinearVelocity") && !c.params.empty()) {
                    autoDisableLinearVel_ = c.params[0].AsFloat();
                } else if (c.NameEquals("SetAutoDisableAngularVelocity") && !c.params.empty()) {
                    autoDisableAngularVel_ = c.params[0].AsFloat();
                } else if (c.NameEquals("SetLinearVelocityGate") && !c.params.empty()) {
                    linearVelGate_ = c.params[0].AsFloat();
                } else if (c.NameEquals("SetAngularVelocityGate") && !c.params.empty()) {
                    angularVelGate_ = c.params[0].AsFloat();
                } else if (c.NameEquals("EnableMassPoint") && !c.params.empty()) {
                    massPoint_ = (c.params[0].AsInt() != 0);
                } else if (c.NameEquals("EnableCollisionHullForTrees") && !c.params.empty()) {
                    collisionHullForTrees_ = (c.params[0].AsInt() != 0);
                }
            }
        } else if (node.NameEquals("PhysicsCollisionResponse")) {
            for (const auto& c : node.children) {
                if (c.NameEquals("SetResponse") && c.params.size() >= 2) {
                    const int32_t cls = ParseOdeCollisionGeomClassName(c.params[0].AsString());
                    const int32_t resp = ParseOdeCollisionResponseName(c.params[1].AsString());
                    if (cls >= 0 && cls < 5 && resp >= 0) {
                        collisionResponse_[static_cast<size_t>(cls)] = resp;
                    }
                } else if (c.NameEquals("SetResponseParam") && c.params.size() >= 2) {
                    const int32_t cls = ParseOdeCollisionGeomClassName(c.params[0].AsString());
                    if (cls >= 0 && cls < 5) {
                        collisionResponseParam_[static_cast<size_t>(cls)] = c.params[1].AsFloat();
                    }
                }
            }
        } else if (node.NameEquals("ContactParams") && !node.params.empty()) {
            const int32_t resp = ParseOdeCollisionResponseName(node.params[0].AsString());
            if (resp == static_cast<int32_t>(OdeCollisionResponse::User)) {
                RuntimeOdeWorld::ApplyContactParamsNode(node, userContactSurface_);
            }
        }
    }
}

void RuntimeOdePhysics::SetControlMode(int32_t mode, int32_t centerBodyHandle) {
    // SRC: ChromeEngine2.c:100105-100222 (FUN_100d7bd0)
    controlMode_ = mode;
    centerBodyHandle_ = centerBodyHandle;
}

void RuntimeOdePhysics::SetCollisionResponse(int32_t geomClass, int32_t response) {
    if (geomClass >= 0 && geomClass < 5) {
        collisionResponse_[static_cast<size_t>(geomClass)] = response;
    }
}

int32_t RuntimeOdePhysics::GetCollisionResponse(int32_t geomClass) const {
    if (geomClass >= 0 && geomClass < 5) {
        return collisionResponse_[static_cast<size_t>(geomClass)];
    }
    return static_cast<int32_t>(OdeCollisionResponse::Ignore);
}

void RuntimeOdePhysics::SetCollisionResponseParam(int32_t geomClass, float param) {
    if (geomClass >= 0 && geomClass < 5) {
        collisionResponseParam_[static_cast<size_t>(geomClass)] = param;
    }
}

float RuntimeOdePhysics::GetCollisionResponseParam(int32_t geomClass) const {
    if (geomClass >= 0 && geomClass < 5) {
        return collisionResponseParam_[static_cast<size_t>(geomClass)];
    }
    return 0.0f;
}

void RuntimeOdePhysics::SetDefaultCollisionResponse() {
    collisionResponse_ = {
        static_cast<int32_t>(OdeCollisionResponse::Auto),
        static_cast<int32_t>(OdeCollisionResponse::Auto),
        static_cast<int32_t>(OdeCollisionResponse::Auto),
        static_cast<int32_t>(OdeCollisionResponse::Auto),
        static_cast<int32_t>(OdeCollisionResponse::Ignore),
    };
    collisionResponseParam_ = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
}

void RuntimeOdePhysics::RegisterBody(const std::string& name, int32_t handle) {
    if (handle <= 0) return;
    bodyHandles_.push_back(handle);
    if (!name.empty()) bodyNames_[name] = handle;
}

void RuntimeOdePhysics::UnregisterBody(int32_t handle) {
    bodyHandles_.erase(std::remove(bodyHandles_.begin(), bodyHandles_.end(), handle), bodyHandles_.end());
    for (auto it = bodyNames_.begin(); it != bodyNames_.end();) {
        if (it->second == handle) it = bodyNames_.erase(it);
        else ++it;
    }
    if (centerBodyHandle_ == handle) centerBodyHandle_ = 0;
}

int32_t RuntimeOdePhysics::FindBodyIdByName(const std::string& name) const {
    const auto it = bodyNames_.find(name);
    return (it != bodyNames_.end()) ? it->second : 0;
}

void RuntimeOdePhysics::RegisterGeom(const std::string& name, int32_t handle) {
    if (handle <= 0) return;
    geomHandles_.push_back(handle);
    if (!name.empty()) geomNames_[name] = handle;
}

void RuntimeOdePhysics::UnregisterGeom(int32_t handle) {
    geomHandles_.erase(std::remove(geomHandles_.begin(), geomHandles_.end(), handle), geomHandles_.end());
    for (auto it = geomNames_.begin(); it != geomNames_.end();) {
        if (it->second == handle) it = geomNames_.erase(it);
        else ++it;
    }
}

int32_t RuntimeOdePhysics::FindGeomIdByName(const std::string& name) const {
    const auto it = geomNames_.find(name);
    return (it != geomNames_.end()) ? it->second : 0;
}

void RuntimeOdePhysics::RegisterJoint(const std::string& name, int32_t handle) {
    if (handle <= 0) return;
    jointHandles_.push_back(handle);
    if (!name.empty()) jointNames_[name] = handle;
}

void RuntimeOdePhysics::UnregisterJoint(int32_t handle) {
    jointHandles_.erase(std::remove(jointHandles_.begin(), jointHandles_.end(), handle), jointHandles_.end());
    for (auto it = jointNames_.begin(); it != jointNames_.end();) {
        if (it->second == handle) it = jointNames_.erase(it);
        else ++it;
    }
}

int32_t RuntimeOdePhysics::FindJointIdByName(const std::string& name) const {
    const auto it = jointNames_.find(name);
    return (it != jointNames_.end()) ? it->second : 0;
}

void RuntimeOdePhysics::RegisterJointGroup(const std::string& name, int32_t handle) {
    if (handle <= 0) return;
    jointGroupHandles_.push_back(handle);
    if (!name.empty()) jointGroupNames_[name] = handle;
}

void RuntimeOdePhysics::UnregisterJointGroup(int32_t handle) {
    jointGroupHandles_.erase(std::remove(jointGroupHandles_.begin(), jointGroupHandles_.end(), handle), jointGroupHandles_.end());
    for (auto it = jointGroupNames_.begin(); it != jointGroupNames_.end();) {
        if (it->second == handle) it = jointGroupNames_.erase(it);
        else ++it;
    }
}

int32_t RuntimeOdePhysics::FindJointGroupIdByName(const std::string& name) const {
    const auto it = jointGroupNames_.find(name);
    return (it != jointGroupNames_.end()) ? it->second : 0;
}

void RuntimeOdePhysics::RegisterSpace(const std::string& name, int32_t handle) {
    if (handle <= 0) return;
    spaceHandles_.push_back(handle);
    if (!name.empty()) spaceNames_[name] = handle;
}

void RuntimeOdePhysics::UnregisterSpace(int32_t handle) {
    spaceHandles_.erase(std::remove(spaceHandles_.begin(), spaceHandles_.end(), handle), spaceHandles_.end());
    for (auto it = spaceNames_.begin(); it != spaceNames_.end();) {
        if (it->second == handle) it = spaceNames_.erase(it);
        else ++it;
    }
}

int32_t RuntimeOdePhysics::FindSpaceIdByName(const std::string& name) const {
    const auto it = spaceNames_.find(name);
    return (it != spaceNames_.end()) ? it->second : 0;
}

void RuntimeOdePhysics::PreStep(float) {}
void RuntimeOdePhysics::PreSolve(float) {}
void RuntimeOdePhysics::PostSolve(float) {}

void RuntimeOdePhysics::PostUpdate(float, RuntimeOdeObjectSync& outSync) {
    // SRC: ChromeEngine2.c:100224-100368 (FUN_100d7f50 CODEPhysics::PostUpdate)
    const float linGateOde = linearVelGate_ * kChromeToOdeScale;
    const float maxLinOde = (maxLinearVel_ > 0.0f) ? (maxLinearVel_ * kChromeToOdeScale) : -1.0f;
    const float autoDisLinOde = autoDisableLinearVel_ * kChromeToOdeScale;

    size_t belowCount = 0;
    for (int32_t bh : bodyHandles_) {
        RuntimeOdeBody* body = world_.FindBody(bh);
        if (!body || !body->enabled) {
            ++belowCount;
            continue;
        }
        bool velModified = false;
        bool angModified = false;

        if (linGateOde > 0.0f) {
            for (int i = 0; i < 3; ++i) {
                if (std::fabs(body->linVel[i]) < linGateOde) {
                    body->linVel[i] = 0.0f;
                    velModified = true;
                }
            }
        }
        if (angularVelGate_ > 0.0f) {
            for (int i = 0; i < 3; ++i) {
                if (std::fabs(body->angVel[i]) < angularVelGate_) {
                    body->angVel[i] = 0.0f;
                    angModified = true;
                }
            }
        }
        if (maxLinOde > 0.0f) {
            const float vSq = body->linVel[0] * body->linVel[0] +
                              body->linVel[1] * body->linVel[1] +
                              body->linVel[2] * body->linVel[2];
            if (vSq > maxLinOde * maxLinOde) {
                const float scale = maxLinOde / std::sqrt(vSq);
                body->linVel[0] *= scale;
                body->linVel[1] *= scale;
                body->linVel[2] *= scale;
                velModified = true;
            }
        }
        if (maxAngularVel_ > 0.0f) {
            const float wSq = body->angVel[0] * body->angVel[0] +
                              body->angVel[1] * body->angVel[1] +
                              body->angVel[2] * body->angVel[2];
            if (wSq > maxAngularVel_ * maxAngularVel_) {
                const float scale = maxAngularVel_ / std::sqrt(wSq);
                body->angVel[0] *= scale;
                body->angVel[1] *= scale;
                body->angVel[2] *= scale;
                angModified = true;
            }
        }
        if (velModified) {
            world_.SetBodyLinearVelOde(bh, body->linVel);
        }
        if (angModified) {
            world_.SetBodyAngularVelOde(bh, body->angVel);
        }

        if (autoDisLinOde > 0.0f || autoDisableAngularVel_ > 0.0f) {
            const float vSq = body->linVel[0] * body->linVel[0] +
                              body->linVel[1] * body->linVel[1] +
                              body->linVel[2] * body->linVel[2];
            const float wSq = body->angVel[0] * body->angVel[0] +
                              body->angVel[1] * body->angVel[1] +
                              body->angVel[2] * body->angVel[2];
            if (vSq < autoDisLinOde * autoDisLinOde &&
                wSq < autoDisableAngularVel_ * autoDisableAngularVel_) {
                ++belowCount;
            }
        }
    }
    if ((autoDisLinOde > 0.0f || autoDisableAngularVel_ > 0.0f) &&
        !bodyHandles_.empty() && belowCount == bodyHandles_.size()) {
        for (int32_t bh : bodyHandles_) {
            world_.SetBodyEnabled(bh, false);
        }
    }

    // SyncControlObject (SRC: ChromeEngine2.c:100105-100222 FUN_100d7bd0)
    if (controlMode_ == static_cast<int32_t>(OdeControlMode::CenterBody)) {
        if (const RuntimeOdeBody* b = world_.FindBody(centerBodyHandle_)) {
            outSync.updatePosition = true;
            outSync.updateRotation = !massPoint_;
            outSync.worldPosChrome[0] = b->pos[0] * kOdeToChromeScale;
            outSync.worldPosChrome[1] = b->pos[1] * kOdeToChromeScale;
            outSync.worldPosChrome[2] = b->pos[2] * kOdeToChromeScale;
            std::memcpy(outSync.rotMatrix, b->rot, sizeof(outSync.rotMatrix));
        }
    } else if (controlMode_ == static_cast<int32_t>(OdeControlMode::CenterOfMass)) {
        float totalMass = 0.0f;
        float com[3] = {0.0f, 0.0f, 0.0f};
        for (int32_t bh : bodyHandles_) {
            if (const RuntimeOdeBody* b = world_.FindBody(bh)) {
                const float m = std::max(b->mass, 0.0f);
                com[0] += b->pos[0] * m;
                com[1] += b->pos[1] * m;
                com[2] += b->pos[2] * m;
                totalMass += m;
            }
        }
        if (totalMass > 1e-6f) {
            outSync.updatePosition = true;
            outSync.worldPosChrome[0] = (com[0] / totalMass) * kOdeToChromeScale;
            outSync.worldPosChrome[1] = (com[1] / totalMass) * kOdeToChromeScale;
            outSync.worldPosChrome[2] = (com[2] / totalMass) * kOdeToChromeScale;
        }
    }
}

// ============================================================================
// RuntimeOdeGravityWalk (x86 counterpart: CODEGravityWalk, EPhysics._ODE_GRAVITYWALK = 9)
// SRC: ChromeEngine2.c:113449-113950, 105235-105390, 107002-107058, 114366-114782
// ============================================================================

RuntimeOdeGravityWalk::RuntimeOdeGravityWalk(RuntimeOdeWorld& world, uint32_t ownerControlObjectHandle)
    : RuntimeOdePhysics(world, ownerControlObjectHandle) {
    cosBlockMoveThreshold_ = std::cos(blockMoveThresholdAngleDeg_ * kPi / 180.0f);
    massPoint_ = true;
    collisionHullForTrees_ = true;
}

bool RuntimeOdeGravityWalk::Init(const float worldPosChrome[3],
                                 float radiusChrome,
                                 float heightChrome,
                                 const std::filesystem::path& scrPath,
                                 std::string* outError) {
    // SRC: ChromeEngine2.c:113449-113615 (FUN_100f7550, FUN_100f7700)
    capsuleRadiusChrome_ = (radiusChrome > 1.0f) ? radiusChrome : 35.0f;
    capsuleHeightChrome_ = (heightChrome > 2.0f) ? heightChrome : 185.0f;
    footOffsetChrome_ = capsuleHeightChrome_ * 0.5f;

    if (!scrPath.empty() && std::filesystem::exists(scrPath)) {
        std::string err;
        if (!LoadGravityWalkScript(scrPath, err)) {
            if (outError) *outError = err;
            return false;
        }
    }

    // Create "PlayerBody" (default mass = 100.0f, 0x42c80000 in FUN_100f7700:113580)
    playerBodyHandle_ = world_.CreateBody(this, "PlayerBody");
    world_.SetBodyMassSphereTotal(playerBodyHandle_, 100.0f, capsuleRadiusChrome_ * kChromeToOdeScale);

    // Create "PlayerGeom" (custom ODE Ellipsoid geom attached to PlayerBody in global space)
    // SRC: ChromeEngine2.c:112281-112299 (FUN_100f4ea0), 113590 (FUN_100da030)
    playerGeomHandle_ = world_.CreateEllipsoidGeom(
        this, "PlayerGeom", world_.GlobalSpaceHandle(), capsuleRadiusChrome_, capsuleHeightChrome_);
    world_.SetGeomBody(playerGeomHandle_, playerBodyHandle_);

    SetControlMode(static_cast<int32_t>(OdeControlMode::CenterBody), playerBodyHandle_);
    // SRC: ChromeEngine2.dll:0x100F54FD-0x100F5527 (sync gravityMode with co->mass != 0.0f)
    world_.SetBodyGravityMode(playerBodyHandle_, coMass_ != 0.0f);
    SetWorldPosChrome(worldPosChrome);
    return true;
}

bool RuntimeOdeGravityWalk::LoadGravityWalkScript(const std::filesystem::path& scrPath, std::string& outError) {
    // SRC: ChromeEngine2.c:113680-113950 (FUN_100f8900..FUN_100f8e20), Data/Physics/ODEGravityWalk.scr
    chrome::script::RuntimeScriptParser parser;
    std::vector<chrome::script::RuntimeScriptNode> nodes;
    if (!parser.ParseFile(scrPath, nodes, outError)) {
        return false;
    }

    ApplyScriptNodes(nodes);

    for (const auto& node : nodes) {
        if (node.NameEquals("ODEGravityWalkParams")) {
            for (const auto& c : node.children) {
                if (c.NameEquals("SetBlockMoveThresholdAngleDEG") && !c.params.empty()) {
                    blockMoveThresholdAngleDeg_ = c.params[0].AsFloat();
                    cosBlockMoveThreshold_ = std::cos(blockMoveThresholdAngleDeg_ * kPi / 180.0f);
                } else if (c.NameEquals("SetMaxBlockMoveDelay") && !c.params.empty()) {
                    maxBlockMoveDelay_ = c.params[0].AsFloat();
                } else if (c.NameEquals("JumpMu") && !c.params.empty()) {
                    jumpMu_ = c.params[0].AsFloat();
                } else if (c.NameEquals("JumpMu2") && !c.params.empty()) {
                    jumpMu2_ = c.params[0].AsFloat();
                } else if (c.NameEquals("SqueezeMinDamageForce") && !c.params.empty()) {
                    squeezeMinDamageForce_ = c.params[0].AsFloat();
                } else if (c.NameEquals("SqueezeCoeff") && !c.params.empty()) {
                    squeezeCoeff_ = c.params[0].AsFloat();
                } else if (c.NameEquals("SqueezeDamage") && !c.params.empty()) {
                    squeezeDamage_ = c.params[0].AsFloat();
                } else if (c.NameEquals("FreeFallTimeToDamage") && !c.params.empty()) {
                    freeFallTimeToDamage_ = c.params[0].AsFloat();
                } else if (c.NameEquals("FreeFallDamagePeriod") && !c.params.empty()) {
                    freeFallDamagePeriod_ = c.params[0].AsFloat();
                } else if (c.NameEquals("FreeFallDamageValue") && !c.params.empty()) {
                    freeFallDamageValue_ = c.params[0].AsFloat();
                }
            }
        }
    }
    return true;
}

void RuntimeOdeGravityWalk::SetEllipsoidChrome(float radiusChrome, float heightChrome, float yPosChrome) {
    // SRC: ChromeEngine2.c:101935-101950 (FUN_100da240 ODE_GeomEllipsoidSetParams), 113580 (FUN_100f7700)
    float curPos[3]{};
    GetWorldPosChrome(curPos);
    if (radiusChrome > 1.0f) capsuleRadiusChrome_ = radiusChrome;
    if (heightChrome > 2.0f) capsuleHeightChrome_ = heightChrome;
    footOffsetChrome_ = (yPosChrome > 0.0f) ? yPosChrome : (capsuleHeightChrome_ * 0.5f);
    if (playerGeomHandle_ > 0) {
        world_.SetEllipsoidGeomParams(playerGeomHandle_, capsuleRadiusChrome_, capsuleHeightChrome_);
    }
    SetWorldPosChrome(curPos);
}

void RuntimeOdeGravityWalk::SetControlObjectMass(float mass) {
    // SRC: ChromeEngine2.dll:0x100F54FD-0x100F5527 (CODEGravityWalk::Update calls dBodySetGravityMode(playerBody, co->mass != 0.0f)),
    //      ChromeEngine2.c:114596-114626 (FUN_100f9fd0 gravity scaling when gravityMode == 1)
    coMass_ = mass;
    if (playerBodyHandle_ > 0) {
        world_.SetBodyGravityMode(playerBodyHandle_, coMass_ != 0.0f);
    }
}

void RuntimeOdeGravityWalk::SetControlObjectPhysicsActive(bool active) {
    // SRC: ChromeEngine2.c:56549-56570 (FUN_1005a9f0), 114402-114445 (FUN_100f9be0/FUN_100f9c30)
    coPhysicsActive_ = active;
    if (!active) {
        DisableUntilInputImpulse();
    } else {
        EnableAfterInputImpulse();
    }
}

void RuntimeOdeGravityWalk::SetControlObjectForward(const float fwd[3]) {
    if (!fwd) return;
    coForward_[0] = fwd[0];
    coForward_[1] = fwd[1];
    coForward_[2] = fwd[2];
}

void RuntimeOdeGravityWalk::DisableUntilInputImpulse() {
    // SRC: ChromeEngine2.c:114402-114424 (FUN_100f9be0)
    if (disabledUntilInputImpulse_) {
        return;
    }
    disabledUntilInputImpulse_ = true;
    savedCollisionResponse_ = collisionResponse_;
    for (int i = 0; i < 5; ++i) {
        collisionResponse_[static_cast<size_t>(i)] = static_cast<int32_t>(OdeCollisionResponse::Ignore);
    }
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    world_.SetBodyLinearVelOde(playerBodyHandle_, zero);
    world_.SetBodyEnabled(playerBodyHandle_, false);
}

void RuntimeOdeGravityWalk::EnableAfterInputImpulse() {
    // SRC: ChromeEngine2.c:114426-114445 (FUN_100f9c30: only re-enables when co->physicsActive == true)
    if (!coPhysicsActive_ || !disabledUntilInputImpulse_) {
        return;
    }
    disabledUntilInputImpulse_ = false;
    collisionResponse_ = savedCollisionResponse_;
    world_.SetBodyEnabled(playerBodyHandle_, true);
}

void RuntimeOdeGravityWalk::SetWorldPosChrome(const float posChrome[3]) {
    const float posOde[3] = {
        posChrome[0] * kChromeToOdeScale,
        (posChrome[1] + footOffsetChrome_) * kChromeToOdeScale,
        posChrome[2] * kChromeToOdeScale
    };
    world_.SetBodyPositionOde(playerBodyHandle_, posOde);
}

void RuntimeOdeGravityWalk::GetWorldPosChrome(float outPosChrome[3]) const {
    float posOde[3]{};
    world_.GetBodyPositionOde(playerBodyHandle_, posOde);
    outPosChrome[0] = posOde[0] * kOdeToChromeScale;
    outPosChrome[1] = posOde[1] * kOdeToChromeScale - footOffsetChrome_;
    outPosChrome[2] = posOde[2] * kOdeToChromeScale;
}

void RuntimeOdeGravityWalk::SetDesiredVelocityChrome(const float velChrome[3], float walkAccelChrome) {
    // SRC: ChromeEngine2.dll:0x100F5D25-0x100F5D5A (CODEGravityWalk::Update wakes body if ANY vel x/y/z != 0)
    desiredVelChrome_[0] = velChrome[0];
    desiredVelChrome_[1] = velChrome[1];
    desiredVelChrome_[2] = velChrome[2];
    walkAccelChrome_ = walkAccelChrome;
    if (disabledUntilInputImpulse_ &&
        (velChrome[0] * velChrome[0] + velChrome[1] * velChrome[1] + velChrome[2] * velChrome[2] > 1.0f)) {
        EnableAfterInputImpulse();
    }
}

void RuntimeOdeGravityWalk::SetMaxFallSpeedChrome(const float maxFallSpeedChrome[3]) {
    // SRC: ChromeEngine2.c:113858-113863 (FUN_100f8da0: stores maxFallSpeed at +0x54..+0x5c)
    if (!maxFallSpeedChrome) return;
    maxFallSpeedChrome_[0] = maxFallSpeedChrome[0];
    maxFallSpeedChrome_[1] = maxFallSpeedChrome[1];
    maxFallSpeedChrome_[2] = maxFallSpeedChrome[2];
}

void RuntimeOdeGravityWalk::TriggerJumpChrome(const float jumpVelChrome[3]) {
    // SRC: ChromeEngine2.c:113880-113890 (FUN_100f8de0: pure jump vector + EnableAfterInputImpulse + forceAirFlag=1)
    if (moveBlockedBySlope_) {
        return;
    }
    if (disabledUntilInputImpulse_) {
        EnableAfterInputImpulse();
    }
    if (!coPhysicsActive_ || disabledUntilInputImpulse_) {
        return;
    }
    pendingJumpVelChrome_[0] = jumpVelChrome[0];
    pendingJumpVelChrome_[1] = jumpVelChrome[1];
    pendingJumpVelChrome_[2] = jumpVelChrome[2];
    hasJumpPending_ = true;
    forceAirFlag_ = true;
}

void RuntimeOdeGravityWalk::SetFDir1(const float v[3]) {
    std::memcpy(fdir1_, v, sizeof(fdir1_));
}

void RuntimeOdeGravityWalk::GetFDir1(float outV[3]) const {
    std::memcpy(outV, fdir1_, sizeof(fdir1_));
}

void RuntimeOdeGravityWalk::SetVelocityAccumulator(const float v[3]) {
    std::memcpy(velAccumulator_, v, sizeof(velAccumulator_));
}

void RuntimeOdeGravityWalk::GetVelocityAccumulator(float outV[3]) const {
    std::memcpy(outV, velAccumulator_, sizeof(velAccumulator_));
}

void RuntimeOdeGravityWalk::SetStateBParam(int idx, bool v) {
    if (idx >= 0 && idx < 2) stateBParams_[static_cast<size_t>(idx)] = v;
}

bool RuntimeOdeGravityWalk::GetStateBParam(int idx) const {
    return (idx >= 0 && idx < 2) ? stateBParams_[static_cast<size_t>(idx)] : false;
}

void RuntimeOdeGravityWalk::SetStateFParam(int idx, float v) {
    if (idx >= 0 && idx < 5) stateFParams_[static_cast<size_t>(idx)] = v;
}

float RuntimeOdeGravityWalk::GetStateFParam(int idx) const {
    return (idx >= 0 && idx < 5) ? stateFParams_[static_cast<size_t>(idx)] : 0.0f;
}

void RuntimeOdeGravityWalk::ResetStepContacts() {
    stepHadAnyContact_ = false;
    stepHadWalkableContact_ = false;
    maxStepNormalY_ = -1.0f;
    stepFeedbackCount_ = 0;
    stepFeedbackSumMag_ = 0.0f;
    stepFeedbackSumVec_[0] = stepFeedbackSumVec_[1] = stepFeedbackSumVec_[2] = 0.0f;
    pendingSqueezeDamage_ = 0.0f;
    pendingFreeFallDamage_ = 0.0f;
}

void RuntimeOdeGravityWalk::RecordContactNormal(const float normal[3]) {
    stepHadAnyContact_ = true;
    if (normal[1] > maxStepNormalY_) {
        maxStepNormalY_ = normal[1];
    }
    // SRC: ChromeEngine2.c:113680 (cosBlockMoveThreshold = cos(46 deg))
    if (normal[1] >= cosBlockMoveThreshold_) {
        stepHadWalkableContact_ = true;
    }
}

void RuntimeOdeGravityWalk::RecordContactFeedbackForce(const float forceOde[3]) {
    // SRC: ChromeEngine2.c:114656-114782 (FUN_100fa150 dJointFeedback squeeze accumulation)
    const float mag = std::sqrt(forceOde[0] * forceOde[0] +
                                forceOde[1] * forceOde[1] +
                                forceOde[2] * forceOde[2]);
    ++stepFeedbackCount_;
    stepFeedbackSumMag_ += mag;
    stepFeedbackSumVec_[0] += forceOde[0];
    stepFeedbackSumVec_[1] += forceOde[1];
    stepFeedbackSumVec_[2] += forceOde[2];
}

void RuntimeOdeGravityWalk::UpdateGroundDetection(float dtSec, int32_t contactJointCount) {
    // SRC: ChromeEngine2.c:106980-107058 (FUN_100e0f80, FUN_100e0fd0),
    //      ChromeEngine2.dll:0x100F5E4E-0x100F5E7D (blockMoveTimer only increments when dBodyGetGravityMode != 0)
    if (forceAirFlag_) {
        forceAirFlag_ = false;
        airTime_ = 1.2f;
        onGround_ = false;
        return;
    }

    const bool gravMode = (playerBodyHandle_ > 0) ? world_.GetBodyGravityMode(playerBodyHandle_) : true;
    if (!gravMode) {
        blockMoveTimer_ = 0.0f;
        moveBlockedBySlope_ = false;
        if (contactJointCount > 0) {
            airTime_ = 0.0f;
            onGround_ = true;
            jumpingInAir_ = false;
        } else {
            airTime_ += dtSec;
            if (airTime_ > 0.2f) {
                airTime_ = dtSec + 0.2f;
                onGround_ = false;
            }
        }
        return;
    }

    if (contactJointCount > 0 && stepHadWalkableContact_) {
        airTime_ = 0.0f;
        blockMoveTimer_ = 0.0f;
        moveBlockedBySlope_ = false;
        onGround_ = true;
        jumpingInAir_ = false;
    } else if (contactJointCount > 0 && stepHadAnyContact_) {
        // Steep slope (> 46 deg)
        blockMoveTimer_ += dtSec;
        if (blockMoveTimer_ >= maxBlockMoveDelay_) {
            moveBlockedBySlope_ = true;
            onGround_ = false;
        }
    } else {
        airTime_ += dtSec;
        blockMoveTimer_ += dtSec;
        if (airTime_ > 0.2f) {
            airTime_ = dtSec + 0.2f;
            onGround_ = false;
        }
    }
}

void RuntimeOdeGravityWalk::PreStep(float) {
    // Movement and gravity compensation happen in PreSolve (FUN_100dea40 + FUN_100f9fd0)
}

void RuntimeOdeGravityWalk::PreSolve(float dtSec) {
    // SRC: ChromeEngine2.c:105235-105366 (FUN_100dea40: force F = m*v/dt + fdir1),
    //      114596-114626 (FUN_100f9fd0: gravity scaling co->mass / 115.0f)
    if (disabledUntilInputImpulse_ || dtSec <= 1e-6f) {
        return;
    }
    RuntimeOdeBody* body = world_.FindBody(playerBodyHandle_);
    if (!body || !world_.IsBodyEnabled(playerBodyHandle_)) {
        return;
    }

    // Default fdir1 = horizontal forward vector
    float fd[3] = {coForward_[0], 0.0f, coForward_[2]};
    const float fdLenSq = fd[0] * fd[0] + fd[2] * fd[2];
    if (fdLenSq > 1e-6f) {
        const float inv = 1.0f / std::sqrt(fdLenSq);
        fd[0] *= inv; fd[2] *= inv;
    } else {
        fd[0] = 0.0f; fd[1] = 1.0f; fd[2] = 0.0f;
    }

    const float bodyMass = std::max(body->mass, 1e-3f);
    const bool gravMode = world_.GetBodyGravityMode(playerBodyHandle_);
    float curVel[3]{};
    world_.GetBodyLinearVelOde(playerBodyHandle_, curVel);
    if (!gravMode) {
        curVel[1] = 0.0f;
    }

    const bool hasDesired = (desiredVelChrome_[0] * desiredVelChrome_[0] +
                             desiredVelChrome_[1] * desiredVelChrome_[1] +
                             desiredVelChrome_[2] * desiredVelChrome_[2]) > 1e-4f;

    // SRC: ChromeEngine2.dll:0x100F5FA6-0x100F60F9 (CODEGravityWalk::Update jump velocity integration),
    //      ChromeEngine2.c:112921-112937 (FUN_100f5db0 identical gravityStep + dt*jumpSpeed.y formula),
    //      JavaChromeGame/Player/Player.java:257,4303,4376 (JUMP_STRENGTH=1690 * 1.25 = 2112.5, fMass=115)
    if (hasJumpPending_) {
        if (blockMoveTimer_ == 0.0f) {
            const float gravity = coMass_ * -10.0f;
            const float gravityStep = gravity * dtSec;
            pendingJumpVelChrome_[1] += gravityStep;
            if (pendingJumpVelChrome_[1] < maxFallSpeedChrome_[1]) {
                pendingJumpVelChrome_[1] = maxFallSpeedChrome_[1];
            }
            const float dispX = dtSec * pendingJumpVelChrome_[0];
            const float dispY = gravityStep + dtSec * pendingJumpVelChrome_[1];
            const float dispZ = dtSec * pendingJumpVelChrome_[2];
            const float invDt = 1.0f / dtSec;
            curVel[1] = 0.0f;
            curVel[0] += (dispX * invDt) * kChromeToOdeScale;
            curVel[1] += (dispY * invDt) * kChromeToOdeScale;
            curVel[2] += (dispZ * invDt) * kChromeToOdeScale;
            world_.SetBodyLinearVelOde(playerBodyHandle_, curVel);
            pendingJumpVelChrome_[0] = 0.0f;
            pendingJumpVelChrome_[1] = 0.0f;
            pendingJumpVelChrome_[2] = 0.0f;
            jumpingInAir_ = true;
            onGround_ = false;
        }
        hasJumpPending_ = false;
    }

    if (!moveBlockedBySlope_ && (hasDesired || !gravMode)) {
        float targetVx = desiredVelChrome_[0] * kChromeToOdeScale;
        float targetVz = desiredVelChrome_[2] * kChromeToOdeScale;
        if (onGround_ && walkAccelChrome_ > 0.0f) {
            const float maxDelta = walkAccelChrome_ * kChromeToOdeScale * dtSec;
            const float dx = targetVx - curVel[0];
            const float dz = targetVz - curVel[2];
            const float dLen = std::sqrt(dx * dx + dz * dz);
            if (dLen > maxDelta && dLen > 1e-6f) {
                targetVx = curVel[0] + (dx / dLen) * maxDelta;
                targetVz = curVel[2] + (dz / dLen) * maxDelta;
            }
        }
        const float targetV[3] = {
            targetVx,
            curVel[1] + desiredVelChrome_[1] * kChromeToOdeScale,
            targetVz
        };
        const float zero[3] = {0.0f, 0.0f, 0.0f};
        world_.SetBodyLinearVelOde(playerBodyHandle_, zero);
        const float force[3] = {
            (bodyMass * targetV[0]) / dtSec,
            (bodyMass * targetV[1]) / dtSec,
            (bodyMass * targetV[2]) / dtSec
        };
        world_.AddBodyForceOde(playerBodyHandle_, force, true);
        const float fSq = force[0] * force[0] + force[1] * force[1] + force[2] * force[2];
        if (fSq > 1e-5f) {
            const float invF = 1.0f / std::sqrt(fSq);
            fd[0] = force[0] * invF;
            fd[1] = force[1] * invF;
            fd[2] = force[2] * invF;
        }
    }

    if (fd[0] * fd[0] + fd[1] * fd[1] + fd[2] * fd[2] < 1e-6f) {
        fd[0] = 0.0f; fd[1] = 1.0f; fd[2] = 0.0f;
    }
    std::memcpy(fdir1_, fd, sizeof(fdir1_));

    // Gravity scaling: effective gravity = worldGravity * (co->mass / 115.0f)
    // SRC: ChromeEngine2.c:114596-114626 (FUN_100f9fd0)
    if (gravMode && std::fabs(coMass_ - kRefGravityMass) > 1e-4f) {
        float gChrome[3]{};
        world_.GetGravityChrome(gChrome);
        const float gOde[3] = {
            gChrome[0] * kChromeToOdeScale,
            gChrome[1] * kChromeToOdeScale,
            gChrome[2] * kChromeToOdeScale
        };
        const float compScale = (1.0f - coMass_ * (1.0f / kRefGravityMass)) * bodyMass;
        const float fComp[3] = {
            -gOde[0] * compScale,
            -gOde[1] * compScale,
            -gOde[2] * compScale
        };
        world_.AddBodyForceOde(playerBodyHandle_, fComp, false);
    }
}

void RuntimeOdeGravityWalk::PostSolve(float) {
    // SRC: ChromeEngine2.c:105368-105390 (FUN_100dee70), 114656-114782 (FUN_100fa150 squeeze damage)
    pendingSqueezeDamage_ = 0.0f;
    if (stepFeedbackCount_ <= 1) {
        return;
    }
    const float avgMag = stepFeedbackSumMag_ / static_cast<float>(stepFeedbackCount_);
    if (avgMag <= squeezeMinDamageForce_) {
        return;
    }
    const float sumVecLen = std::sqrt(stepFeedbackSumVec_[0] * stepFeedbackSumVec_[0] +
                                      stepFeedbackSumVec_[1] * stepFeedbackSumVec_[1] +
                                      stepFeedbackSumVec_[2] * stepFeedbackSumVec_[2]);
    const float denom = std::max(sumVecLen, 1e-4f);
    const float ratio = (stepFeedbackSumMag_ * squeezeCoeff_) / denom;
    if (ratio > 1.0f) {
        pendingSqueezeDamage_ = (ratio - 1.0f) * squeezeDamage_;
        pendingSqueezeDir_[0] = stepFeedbackSumVec_[0];
        pendingSqueezeDir_[1] = stepFeedbackSumVec_[1];
        pendingSqueezeDir_[2] = stepFeedbackSumVec_[2];
    }
}

void RuntimeOdeGravityWalk::PostUpdate(float dtSec, RuntimeOdeObjectSync& outSync) {
    // Check terminal velocity BEFORE base PostUpdate clamps linear velocity
    // SRC: ChromeEngine2.c:100224-100368 (FUN_100d7f50/FUN_100d8360), 114366-114399 (FUN_100f9ae0)
    if (maxLinearVel_ > 0.0f && !disabledUntilInputImpulse_) {
        if (const RuntimeOdeBody* body = world_.FindBody(playerBodyHandle_)) {
            const float maxLinOde = maxLinearVel_ * kChromeToOdeScale;
            const float vSq = body->linVel[0] * body->linVel[0] +
                              body->linVel[1] * body->linVel[1] +
                              body->linVel[2] * body->linVel[2];
            if (vSq >= maxLinOde * maxLinOde * 0.999f) {
                freeFallTime_ += dtSec;
                if (freeFallTime_ > freeFallTimeToDamage_) {
                    pendingFreeFallDamage_ = freeFallDamageValue_;
                    freeFallTime_ = std::max(0.0f, freeFallTimeToDamage_ - freeFallDamagePeriod_);
                }
            } else {
                freeFallTime_ = 0.0f;
            }
        }
    } else {
        freeFallTime_ = 0.0f;
    }

    RuntimeOdePhysics::PostUpdate(dtSec, outSync);
    ++doneUpdates_;

    outSync.freeFallDamageToApply = pendingFreeFallDamage_;
    outSync.squeezeDamageToApply = pendingSqueezeDamage_;
    std::memcpy(outSync.squeezeDamageDir, pendingSqueezeDir_, sizeof(outSync.squeezeDamageDir));

    if (!disabledUntilInputImpulse_ && !ignorePositionChange_) {
        GetWorldPosChrome(outSync.worldPosChrome);
        outSync.updatePosition = true;
        outSync.updateRotation = false;
    } else {
        outSync.updatePosition = false;
        outSync.updateRotation = false;
    }

    outSync.hasGravityWalkState = true;
    outSync.onGround = onGround_;
    if (const RuntimeOdeBody* body = world_.FindBody(playerBodyHandle_)) {
        outSync.linearVelChrome[0] = body->linVel[0] * kOdeToChromeScale;
        outSync.linearVelChrome[1] = body->linVel[1] * kOdeToChromeScale;
        outSync.linearVelChrome[2] = body->linVel[2] * kOdeToChromeScale;
    }
}

RuntimeOdePhysics::OdePhysicsSnapshot RuntimeOdePhysics::CapturePhysicsSnapshot(int32_t primaryBodyHandle) const {
    // SRC: ChromeEngine2.c:99630-99925 (FUN_100d7170 CODEPhysics::SGSave)
    OdePhysicsSnapshot snap{};
    snap.collisionResponse = collisionResponse_;
    snap.collisionResponseParam = collisionResponseParam_;
    snap.massPoint = massPoint_;
    snap.collisionHullForTrees = collisionHullForTrees_;
    snap.frozen = frozen_;
    snap.maxLinearVel = maxLinearVel_;
    snap.maxAngularVel = maxAngularVel_;
    snap.autoDisableLinearVel = autoDisableLinearVel_;
    snap.autoDisableAngularVel = autoDisableAngularVel_;
    snap.linearVelGate = linearVelGate_;
    snap.angularVelGate = angularVelGate_;
    snap.airTime = airTime_;
    snap.forceAirFlag = forceAirFlag_;
    snap.freeFallTime = freeFallTime_;

    int32_t bodyH = primaryBodyHandle;
    if (bodyH == 0) {
        bodyH = (centerBodyHandle_ != 0) ? centerBodyHandle_ : (!bodyHandles_.empty() ? bodyHandles_.front() : 0);
    }
    if (bodyH != 0) {
        if (const RuntimeOdeBody* body = world_.FindBody(bodyH)) {
            snap.hasBody = true;
            std::memcpy(snap.pos, body->pos, sizeof(snap.pos));
            std::memcpy(snap.rot, body->rot, sizeof(snap.rot));
            std::memcpy(snap.linVel, body->linVel, sizeof(snap.linVel));
            std::memcpy(snap.angVel, body->angVel, sizeof(snap.angVel));
            std::memcpy(snap.force, body->force, sizeof(snap.force));
            std::memcpy(snap.torque, body->torque, sizeof(snap.torque));
            snap.gravityMode = body->gravityMode;
            snap.autoDisableFlag = (autoDisableLinearVel_ > 0.0f || autoDisableAngularVel_ > 0.0f);
            snap.mass = body->mass;
            snap.enabled = body->enabled;
        }
    }
    return snap;
}

void RuntimeOdePhysics::RestorePhysicsSnapshot(const OdePhysicsSnapshot& snap, int32_t primaryBodyHandle) {
    // SRC: ChromeEngine2.c:99630-99925 (FUN_100d7590 CODEPhysics::SGLoad)
    collisionResponse_ = snap.collisionResponse;
    collisionResponseParam_ = snap.collisionResponseParam;
    massPoint_ = snap.massPoint;
    collisionHullForTrees_ = snap.collisionHullForTrees;
    frozen_ = snap.frozen;
    maxLinearVel_ = snap.maxLinearVel;
    maxAngularVel_ = snap.maxAngularVel;
    autoDisableLinearVel_ = snap.autoDisableLinearVel;
    autoDisableAngularVel_ = snap.autoDisableAngularVel;
    linearVelGate_ = snap.linearVelGate;
    angularVelGate_ = snap.angularVelGate;
    airTime_ = snap.airTime;
    forceAirFlag_ = snap.forceAirFlag;
    freeFallTime_ = snap.freeFallTime;

    int32_t bodyH = primaryBodyHandle;
    if (bodyH == 0) {
        bodyH = (centerBodyHandle_ != 0) ? centerBodyHandle_ : (!bodyHandles_.empty() ? bodyHandles_.front() : 0);
    }
    if (snap.hasBody && bodyH != 0) {
        if (RuntimeOdeBody* body = world_.FindBody(bodyH)) {
            world_.SetBodyPositionOde(bodyH, snap.pos);
            world_.SetBodyRotationOde(bodyH, snap.rot);
            world_.SetBodyLinearVelOde(bodyH, snap.linVel);
            world_.SetBodyAngularVelOde(bodyH, snap.angVel);
            world_.SetBodyForceOde(bodyH, snap.force);
            world_.SetBodyTorqueOde(bodyH, snap.torque);
            world_.SetBodyGravityMode(bodyH, snap.gravityMode);
            if (snap.mass > 1e-4f && std::fabs(body->mass - snap.mass) > 1e-4f) {
                body->mass = snap.mass;
                RuntimeOdeWorld::RecomputeBodyMassInverses(*body);
            }
            world_.SetBodyEnabled(bodyH, snap.enabled);
        }
    }
}

RuntimeOdeGravityWalk::OdeGravityWalkSnapshot RuntimeOdeGravityWalk::CaptureGravityWalkSnapshot() const {
    // SRC: ChromeEngine2.c:114049-114091 (FUN_100f93d0 CODEGravityWalk::SGSave)
    OdeGravityWalkSnapshot snap{};
    snap.base = CapturePhysicsSnapshot(playerBodyHandle_);
    std::memcpy(snap.desiredVelChrome, desiredVelChrome_, sizeof(snap.desiredVelChrome));
    std::memcpy(snap.velAccumulator, velAccumulator_, sizeof(snap.velAccumulator));
    std::memcpy(snap.fdir1, fdir1_, sizeof(snap.fdir1));
    snap.onGround = onGround_;
    snap.moveBlockedBySlope = moveBlockedBySlope_;
    snap.jumpingInAir = jumpingInAir_;
    snap.disabledUntilInputImpulse = disabledUntilInputImpulse_;
    snap.ignorePositionChange = ignorePositionChange_;
    snap.blockMoveTimer = blockMoveTimer_;
    snap.doneUpdates = doneUpdates_;
    snap.capsuleRadiusChrome = capsuleRadiusChrome_;
    snap.capsuleHeightChrome = capsuleHeightChrome_;
    snap.footOffsetChrome = footOffsetChrome_;
    snap.savedCollisionResponse = savedCollisionResponse_;
    snap.stateBParams = stateBParams_;
    snap.stateFParams = stateFParams_;
    return snap;
}

void RuntimeOdeGravityWalk::RestoreGravityWalkSnapshot(const OdeGravityWalkSnapshot& snap) {
    // SRC: ChromeEngine2.c:114049-114091 (FUN_100f93d0), 101894-101930 (FUN_100da1a0/1f0), 114647-114675 (FUN_100fa110/130)
    ResetStepContacts();
    SetEllipsoidChrome(snap.capsuleRadiusChrome, snap.capsuleHeightChrome, snap.footOffsetChrome);
    RestorePhysicsSnapshot(snap.base, playerBodyHandle_);
    std::memcpy(desiredVelChrome_, snap.desiredVelChrome, sizeof(desiredVelChrome_));
    std::memcpy(velAccumulator_, snap.velAccumulator, sizeof(velAccumulator_));
    std::memcpy(fdir1_, snap.fdir1, sizeof(fdir1_));
    onGround_ = snap.onGround;
    moveBlockedBySlope_ = snap.moveBlockedBySlope;
    jumpingInAir_ = snap.jumpingInAir;
    disabledUntilInputImpulse_ = snap.disabledUntilInputImpulse;
    ignorePositionChange_ = snap.ignorePositionChange;
    blockMoveTimer_ = snap.blockMoveTimer;
    doneUpdates_ = snap.doneUpdates;
    savedCollisionResponse_ = snap.savedCollisionResponse;
    stateBParams_ = snap.stateBParams;
    stateFParams_ = snap.stateFParams;
    hasJumpPending_ = false;
    pendingFreeFallDamage_ = 0.0f;
    pendingSqueezeDamage_ = 0.0f;
}

} // namespace chrome::physics
