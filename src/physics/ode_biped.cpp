#include "physics/ode_biped.h"

#include "script/script_parser.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace chrome::physics {

namespace {

constexpr float kPi = 3.14159265358979323846f;

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

int32_t ParseGeomClassIndex(const std::string& name) {
    return ParseOdeCollisionGeomClassName(name);
}

int32_t ParseResponseIndex(const std::string& name) {
    return ParseOdeCollisionResponseName(name);
}

// Maps joint endpoint token from ODEBiped.scr (e.g. "L_THIGH") to bone name (e.g. "L Thigh")
// SRC: Data/Physics/ODEBiped.scr:105-215
std::string JointTokenToBoneName(const std::string& token) {
    const std::string low = ToLowerAscii(token);
    if (low == "pelvis") return "Pelvis";
    if (low == "spine1") return "Spine1";
    if (low == "head") return "Head";
    if (low == "l_upperarm") return "L Upperarm";
    if (low == "l_forearm") return "L Forearm";
    if (low == "r_upperarm") return "R Upperarm";
    if (low == "r_forearm") return "R Forearm";
    if (low == "l_thigh") return "L Thigh";
    if (low == "r_thigh") return "R Thigh";
    if (low == "l_calf") return "L Calf";
    if (low == "r_calf") return "R Calf";
    return token;
}

// Maps 11 ragdoll bones to TorsoSpace (true, ODEObjectsSamePhysics=Ignore) vs LimbsSpace (false, distal limbs)
// SRC: ChromeEngine2.c:201134-201175 (FUN_101903b0/FUN_10190400: cases 0,2,5,7,0xb,0xe,0xf -> TorsoSpace; 8,0xc,0x12,0x13 -> LimbsSpace)
bool IsTorsoBone(const std::string& boneName) {
    const std::string low = ToLowerAscii(boneName);
    return low == "pelvis" || low == "spine1" || low == "head" ||
           low == "l upperarm" || low == "r upperarm" ||
           low == "l thigh" || low == "r thigh";
}

bool IsSphereOnlyBone(const std::string& boneName) {
    // SRC: ChromeEngine2.c:198810-198860 (FUN_1018af00: Pelvis (0) and Head (5) always use Sphere)
    const std::string low = ToLowerAscii(boneName);
    return low == "pelvis" || low == "head";
}

RuntimeOdeBipedJointDef& FindOrAddJointDef(std::vector<RuntimeOdeBipedJointDef>& joints,
                                           const std::string& name) {
    for (auto& j : joints) {
        if (ToLowerAscii(j.name) == ToLowerAscii(name)) {
            return j;
        }
    }
    RuntimeOdeBipedJointDef def{};
    def.name = name;
    joints.push_back(std::move(def));
    return joints.back();
}

inline void MulMat3Vec3(const float R[9], const float v[3], float out[3]) {
    out[0] = R[0] * v[0] + R[1] * v[1] + R[2] * v[2];
    out[1] = R[3] * v[0] + R[4] * v[1] + R[5] * v[2];
    out[2] = R[6] * v[0] + R[7] * v[1] + R[8] * v[2];
}

inline void MulMat3Mat3(const float A[9], const float B[9], float out[9]) {
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out[r * 3 + c] = A[r * 3 + 0] * B[0 * 3 + c] +
                             A[r * 3 + 1] * B[1 * 3 + c] +
                             A[r * 3 + 2] * B[2 * 3 + c];
        }
    }
}

// Reference orientation matrix param_4 for 3DOF AMotor joints
// SRC: ChromeEngine2.c:199274-199440 (FUN_1018c530), 200250-200425 (FUN_1018d930)
void GetJointReferenceOrientation(const std::string& jNameLow, float outRef[9]) {
    if (jNameLow == "pelvis l_thigh" || jNameLow == "pelvis r_thigh") {
        // diag(-1, -1, 1)
        outRef[0] = -1.0f; outRef[1] =  0.0f; outRef[2] = 0.0f;
        outRef[3] =  0.0f; outRef[4] = -1.0f; outRef[5] = 0.0f;
        outRef[6] =  0.0f; outRef[7] =  0.0f; outRef[8] = 1.0f;
    } else if (jNameLow == "spine1 l_upperarm") {
        // X=(0,1,0), Y=(1,0,0), Z=(0,0,-1)
        outRef[0] = 0.0f; outRef[1] = 1.0f; outRef[2] =  0.0f;
        outRef[3] = 1.0f; outRef[4] = 0.0f; outRef[5] =  0.0f;
        outRef[6] = 0.0f; outRef[7] = 0.0f; outRef[8] = -1.0f;
    } else if (jNameLow == "spine1 r_upperarm") {
        // X=(0,-1,0), Y=(-1,0,0), Z=(0,0,-1)
        outRef[0] =  0.0f; outRef[1] = -1.0f; outRef[2] =  0.0f;
        outRef[3] = -1.0f; outRef[4] =  0.0f; outRef[5] =  0.0f;
        outRef[6] =  0.0f; outRef[7] =  0.0f; outRef[8] = -1.0f;
    } else {
        // Identity (PELVIS SPINE1, SPINE1 HEAD)
        outRef[0] = 1.0f; outRef[1] = 0.0f; outRef[2] = 0.0f;
        outRef[3] = 0.0f; outRef[4] = 1.0f; outRef[5] = 0.0f;
        outRef[6] = 0.0f; outRef[7] = 0.0f; outRef[8] = 1.0f;
    }
}

} // namespace

void SyncOdeBodyFromMeshElementMatrix(const float worldMatColMajor[16], RuntimeOdeBody& outBody) {
    // SRC: ChromeEngine2.c:101363-101395 (FUN_100d97f0 ODE_BodySynchronizeWithMeshElement:
    //      pos in cm -> m via * 0.01f, 3x3 rotation transposed from column-major Chrome mat -> row-major ODE rot + quat)
    if (!worldMatColMajor) return;
    outBody.pos[0] = worldMatColMajor[12] * kChromeToOdeScale;
    outBody.pos[1] = worldMatColMajor[13] * kChromeToOdeScale;
    outBody.pos[2] = worldMatColMajor[14] * kChromeToOdeScale;

    outBody.rot[0] = worldMatColMajor[0];
    outBody.rot[1] = worldMatColMajor[4];
    outBody.rot[2] = worldMatColMajor[8];
    outBody.rot[3] = worldMatColMajor[1];
    outBody.rot[4] = worldMatColMajor[5];
    outBody.rot[5] = worldMatColMajor[9];
    outBody.rot[6] = worldMatColMajor[2];
    outBody.rot[7] = worldMatColMajor[6];
    outBody.rot[8] = worldMatColMajor[10];

    RuntimeOdeWorld::RotMatrixToQuat(outBody.rot, outBody.quat);
}

void SyncMeshElementMatrixFromOdeBody(const RuntimeOdeBody& body, float outWorldMatColMajor[16]) {
    // SRC: ChromeEngine2.c:101398-101465 (FUN_100d98a0 ODE_MeshElementSynchronizeWithBody:
    //      pos in m -> cm via * 100.0f, transposed 3x3 ODE rotation -> column-major 4x4 mesh element matrix)
    if (!outWorldMatColMajor) return;
    outWorldMatColMajor[0] = body.rot[0];
    outWorldMatColMajor[1] = body.rot[3];
    outWorldMatColMajor[2] = body.rot[6];
    outWorldMatColMajor[3] = 0.0f;

    outWorldMatColMajor[4] = body.rot[1];
    outWorldMatColMajor[5] = body.rot[4];
    outWorldMatColMajor[6] = body.rot[7];
    outWorldMatColMajor[7] = 0.0f;

    outWorldMatColMajor[8] = body.rot[2];
    outWorldMatColMajor[9] = body.rot[5];
    outWorldMatColMajor[10] = body.rot[8];
    outWorldMatColMajor[11] = 0.0f;

    outWorldMatColMajor[12] = body.pos[0] * kOdeToChromeScale;
    outWorldMatColMajor[13] = body.pos[1] * kOdeToChromeScale;
    outWorldMatColMajor[14] = body.pos[2] * kOdeToChromeScale;
    outWorldMatColMajor[15] = 1.0f;
}

bool LoadOdeBipedScript(const std::filesystem::path& scrPath,
                        RuntimeOdeBipedConfig& outConfig,
                        std::string& outError) {
    // SRC: Data/Physics/ODEBiped.scr:1-216, ChromeEngine2.c:198608-198820 (FUN_1018af00)
    outConfig = RuntimeOdeBipedConfig{};
    chrome::script::RuntimeScriptParser parser;
    std::vector<chrome::script::RuntimeScriptNode> nodes;
    if (!parser.ParseFile(scrPath, nodes, outError)) {
        return false;
    }

    auto parseCollisionSection = [](const chrome::script::RuntimeScriptNode& section,
                                    std::array<int32_t, 5>& responses,
                                    std::array<float, 5>& params) {
        for (const auto& c : section.children) {
            if (c.NameEquals("SetResponse") && c.params.size() >= 2) {
                const int32_t gc = ParseGeomClassIndex(c.params[0].AsString());
                if (gc >= 0 && gc < 5) {
                    responses[static_cast<size_t>(gc)] = ParseResponseIndex(c.params[1].AsString());
                }
            } else if (c.NameEquals("SetResponseParam") && c.params.size() >= 2) {
                const int32_t gc = ParseGeomClassIndex(c.params[0].AsString());
                if (gc >= 0 && gc < 5) {
                    params[static_cast<size_t>(gc)] = c.params[1].AsFloat();
                }
            }
        }
    };

    for (const auto& node : nodes) {
        if (node.NameEquals("BipedParams")) {
            for (const auto& c : node.children) {
                if (c.NameEquals("SetMaxBodyForce") && !c.params.empty()) {
                    outConfig.maxBodyForce = c.params[0].AsFloat();
                } else if (c.NameEquals("SetForceStrengthRatio") && !c.params.empty()) {
                    outConfig.forceStrengthRatio = c.params[0].AsFloat();
                } else if (c.NameEquals("SetForceUpAmplifyRatio") && !c.params.empty()) {
                    outConfig.forceUpAmplifyRatio = c.params[0].AsFloat();
                }
            }
        } else if (node.NameEquals("PhysicsParams")) {
            for (const auto& c : node.children) {
                if (c.NameEquals("SetMaxLinearVelocity") && !c.params.empty()) {
                    outConfig.maxLinearVel = c.params[0].AsFloat();
                } else if (c.NameEquals("SetMaxAngularVelocity") && !c.params.empty()) {
                    outConfig.maxAngularVel = c.params[0].AsFloat();
                } else if (c.NameEquals("SetAutoDisableLinearVelocity") && !c.params.empty()) {
                    outConfig.autoDisableLinearVel = c.params[0].AsFloat();
                } else if (c.NameEquals("SetAutoDisableAngularVelocity") && !c.params.empty()) {
                    outConfig.autoDisableAngularVel = c.params[0].AsFloat();
                }
            }
        } else if (node.NameEquals("CollisionResponseTorso")) {
            parseCollisionSection(node, outConfig.torsoResponses, outConfig.torsoParams);
        } else if (node.NameEquals("CollisionResponseLimbs")) {
            parseCollisionSection(node, outConfig.limbsResponses, outConfig.limbsParams);
        } else if (node.NameEquals("BonesWeightDistribution")) {
            for (const auto& c : node.children) {
                if (c.NameEquals("SetBoneWeight") && c.params.size() >= 2) {
                    outConfig.boneWeights.emplace_back(c.params[0].AsString(), c.params[1].AsFloat());
                }
            }
        } else if (node.NameEquals("Joints")) {
            for (const auto& c : node.children) {
                if (c.NameEquals("Set3DOFStops") && c.params.size() >= 7) {
                    auto& j = FindOrAddJointDef(outConfig.joints, c.params[0].AsString());
                    j.dof = 3;
                    for (int i = 0; i < 6; ++i) j.stops[i] = c.params[static_cast<size_t>(i + 1)].AsFloat();
                } else if (c.NameEquals("Set2DOFStops") && c.params.size() >= 5) {
                    auto& j = FindOrAddJointDef(outConfig.joints, c.params[0].AsString());
                    j.dof = 2;
                    for (int i = 0; i < 4; ++i) j.stops[i] = c.params[static_cast<size_t>(i + 1)].AsFloat();
                } else if (c.NameEquals("Set1DOFStops") && c.params.size() >= 3) {
                    auto& j = FindOrAddJointDef(outConfig.joints, c.params[0].AsString());
                    j.dof = 1;
                    j.stops[0] = c.params[1].AsFloat();
                    j.stops[1] = c.params[2].AsFloat();
                } else if (c.NameEquals("SetAnchorPosition") && c.params.size() >= 7) {
                    auto& j = FindOrAddJointDef(outConfig.joints, c.params[0].AsString());
                    j.anchor1[0] = c.params[1].AsFloat();
                    j.anchor1[1] = c.params[2].AsFloat();
                    j.anchor1[2] = c.params[3].AsFloat();
                    j.anchor2[0] = c.params[4].AsFloat();
                    j.anchor2[1] = c.params[5].AsFloat();
                    j.anchor2[2] = c.params[6].AsFloat();
                } else if (c.NameEquals("SetFrictionForce") && c.params.size() >= 2) {
                    auto& j = FindOrAddJointDef(outConfig.joints, c.params[0].AsString());
                    j.frictionForce = c.params[1].AsFloat();
                } else if (c.NameEquals("SetStopERP") && c.params.size() >= 2) {
                    auto& j = FindOrAddJointDef(outConfig.joints, c.params[0].AsString());
                    j.stopErp = c.params[1].AsFloat();
                } else if (c.NameEquals("SetStopCFM") && c.params.size() >= 2) {
                    auto& j = FindOrAddJointDef(outConfig.joints, c.params[0].AsString());
                    j.stopCfm = c.params[1].AsFloat();
                } else if (c.NameEquals("SetCFM") && c.params.size() >= 2) {
                    auto& j = FindOrAddJointDef(outConfig.joints, c.params[0].AsString());
                    j.cfm = c.params[1].AsFloat();
                } else if (c.NameEquals("SetFudgeFactor") && c.params.size() >= 2) {
                    auto& j = FindOrAddJointDef(outConfig.joints, c.params[0].AsString());
                    j.fudgeFactor = c.params[1].AsFloat();
                }
            }
        }
    }
    return true;
}

RuntimeOdeBiped::~RuntimeOdeBiped() {
    ReleaseOdeResources();
}

bool RuntimeOdeBiped::Create(RuntimeOdeWorld& world,
                             uint32_t ownerControlObjectHandle,
                             float bodyMass,
                             const std::filesystem::path& scrPath,
                             const std::unordered_map<std::string, std::array<float, 16>>* initialBoneMatrices,
                             std::string* outError,
                             const std::unordered_map<std::string, std::array<float, 6>>* initialBoneLocalAabbs) {
    // SRC: ChromeEngine2.c:198810-199440 (FUN_1018af00/c530), 200250-200425 (FUN_1018d930),
    //      200670-200900 (FUN_1018f250/f430), Data/Physics/ODEBiped.scr:1-216
    ReleaseOdeResources();
    world_ = &world;
    ownerControlObjectHandle_ = ownerControlObjectHandle;
    bodyMass_ = (bodyMass > 1.0f) ? bodyMass : 80.0f;
    frozen_ = false;
    lastSyncedStepCount_ = world.StepCount();
    simulatedSteps_ = 0u;
    activeExplosion_ = ActiveExplosion{};
    frozenBoneMatrices_.clear();

    if (!scrPath.empty() && std::filesystem::exists(scrPath)) {
        std::string err;
        if (!LoadOdeBipedScript(scrPath, config_, err)) {
            if (outError) *outError = err;
            return false;
        }
    } else if (config_.boneWeights.empty()) {
        // Default 11-bone weights from Data/Physics/ODEBiped.scr:200-214
        config_.boneWeights = {
            {"Pelvis", 30.0f}, {"Spine1", 40.0f}, {"Head", 10.0f},
            {"L Upperarm", 15.0f}, {"L Forearm", 10.0f},
            {"R Upperarm", 15.0f}, {"R Forearm", 10.0f},
            {"L Thigh", 30.0f}, {"R Thigh", 30.0f},
            {"L Calf", 20.0f}, {"R Calf", 20.0f}
        };
    }

    // Create 2 RuntimeOdePhysics instances: TorsoSpace & LimbsSpace
    // SRC: ChromeEngine2.c:199274-199350 (FUN_1018c530), 200690-200705 (FUN_1018f250)
    torsoPhysics_ = std::make_unique<RuntimeOdePhysics>(world, ownerControlObjectHandle);
    limbsPhysics_ = std::make_unique<RuntimeOdePhysics>(world, ownerControlObjectHandle);
    world.RegisterAuxPhysics(torsoPhysics_.get());
    world.RegisterAuxPhysics(limbsPhysics_.get());
    if (!scrPath.empty() && std::filesystem::exists(scrPath)) {
        std::string physErr;
        torsoPhysics_->LoadPhysicsScript(scrPath, physErr);
        limbsPhysics_->LoadPhysicsScript(scrPath, physErr);
    }
    for (int i = 0; i < 5; ++i) {
        torsoPhysics_->SetCollisionResponse(i, config_.torsoResponses[static_cast<size_t>(i)]);
        torsoPhysics_->SetCollisionResponseParam(i, config_.torsoParams[static_cast<size_t>(i)]);
        limbsPhysics_->SetCollisionResponse(i, config_.limbsResponses[static_cast<size_t>(i)]);
        limbsPhysics_->SetCollisionResponseParam(i, config_.limbsParams[static_cast<size_t>(i)]);
    }

    torsoSpaceHandle_ = world.CreateSpace(torsoPhysics_.get(), "TorsoSpace", world.GlobalSpaceHandle(), OdeGeomClass::SimpleSpace);
    limbsSpaceHandle_ = world.CreateSpace(limbsPhysics_.get(), "LimbsSpace", world.GlobalSpaceHandle(), OdeGeomClass::SimpleSpace);
    jointGroupHandle_ = world.CreateJointGroup(torsoPhysics_.get(), "BipedJointGroup");

    float weightSum = 0.0f;
    for (const auto& bw : config_.boneWeights) {
        weightSum += std::max(bw.second, 0.0f);
    }
    if (weightSum <= 1e-6f) weightSum = 1.0f;

    std::unordered_map<std::string, size_t> boneToIndex;
    bones_.clear();
    bones_.reserve(config_.boneWeights.size());
    auxGeomHandles_.clear();

    // Helper: create auxiliary hand/foot sphere in GeomTransform attached to forearm/calf body
    // SRC: ChromeEngine2.c:198965-199250 (FUN_1018af00: L/R Forearm -> Hand*1.5, L/R Calf -> Foot*1.0,
    //      offset computed from aux bone world AABB center = auxMat.pos + R_aux * auxAabbCenterCm)
    auto attachAuxSphere = [&](int32_t parentBodyHandle,
                               const std::string& auxName,
                               float radiusScale,
                               float fallbackOffsetCm) {
        float maxDimCm = 12.0f;
        float auxCenterCm[3] = {0.0f, 0.0f, 0.0f};
        float localOffOde[3] = {0.0f, -fallbackOffsetCm * kChromeToOdeScale, 0.0f};
        if (initialBoneLocalAabbs) {
            if (auto it = initialBoneLocalAabbs->find(auxName); it != initialBoneLocalAabbs->end()) {
                const auto& a = it->second;
                auxCenterCm[0] = (a[0] + a[3]) * 0.5f;
                auxCenterCm[1] = (a[1] + a[4]) * 0.5f;
                auxCenterCm[2] = (a[2] + a[5]) * 0.5f;
                const float dx = std::max(a[3] - a[0], 1.0f);
                const float dy = std::max(a[4] - a[1], 1.0f);
                const float dz = std::max(a[5] - a[2], 1.0f);
                maxDimCm = std::max({dx, dy, dz});
            }
        }
        if (initialBoneMatrices) {
            if (auto it = initialBoneMatrices->find(auxName); it != initialBoneMatrices->end()) {
                if (const auto* pb = world.FindBody(parentBodyHandle)) {
                    const auto& am = it->second;
                    // FUN_100ecce0: R_aux * auxCenterCm + auxOriginCm
                    const float auxWorldCm[3] = {
                        am[12] + am[0] * auxCenterCm[0] + am[4] * auxCenterCm[1] + am[8]  * auxCenterCm[2],
                        am[13] + am[1] * auxCenterCm[0] + am[5] * auxCenterCm[1] + am[9]  * auxCenterCm[2],
                        am[14] + am[2] * auxCenterCm[0] + am[6] * auxCenterCm[1] + am[10] * auxCenterCm[2]
                    };
                    const float diff[3] = {
                        auxWorldCm[0] * kChromeToOdeScale - pb->pos[0],
                        auxWorldCm[1] * kChromeToOdeScale - pb->pos[1],
                        auxWorldCm[2] * kChromeToOdeScale - pb->pos[2]
                    };
                    // FUN_100ecc60: R_parent^T * diff
                    localOffOde[0] = pb->rot[0] * diff[0] + pb->rot[3] * diff[1] + pb->rot[6] * diff[2];
                    localOffOde[1] = pb->rot[1] * diff[0] + pb->rot[4] * diff[1] + pb->rot[7] * diff[2];
                    localOffOde[2] = pb->rot[2] * diff[0] + pb->rot[5] * diff[1] + pb->rot[8] * diff[2];
                }
            }
        }
        const float sphereRadiusCm = std::max(2.0f, maxDimCm * 0.5f * radiusScale);
        const int32_t childSphere = world.CreateSphereGeom(limbsPhysics_.get(), auxName + "_Sphere", 0, sphereRadiusCm);
        world.SetGeomPositionOde(childSphere, localOffOde);
        const int32_t txGeom = world.CreateTransformGeom(limbsPhysics_.get(), auxName + "_Geom", limbsSpaceHandle_);
        world.SetGeomTransformChild(txGeom, childSphere);
        world.SetGeomBody(txGeom, parentBodyHandle);
        auxGeomHandles_.push_back(txGeom);
    };

    for (const auto& bw : config_.boneWeights) {
        const bool isTorso = IsTorsoBone(bw.first);
        RuntimeOdePhysics* geomOwnerPhys = isTorso ? torsoPhysics_.get() : limbsPhysics_.get();
        const int32_t spaceHandle = isTorso ? torsoSpaceHandle_ : limbsSpaceHandle_;

        // All 11 ragdoll bodies belong to torsoPhysics_ for unified auto-disable check
        // SRC: ChromeEngine2.c:198805-198810 (FUN_1018af00), 200805-200875 (FUN_1018f560/f6d0)
        const int32_t bodyHandle = world.CreateBody(torsoPhysics_.get(), bw.first);
        const float boneMassKg = std::max(0.1f, bodyMass_ * (bw.second / weightSum));

        // Extract local AABB center (+0x2c8) and dimensions in cm (fallback 20x20x20 cm if AABB unavailable)
        // SRC: ChromeEngine2.c:198826-198878 (FUN_1018af00)
        float dx = 20.0f, dy = 20.0f, dz = 20.0f;
        float aabbCenterCm[3] = {0.0f, 0.0f, 0.0f};
        if (initialBoneLocalAabbs) {
            if (auto it = initialBoneLocalAabbs->find(bw.first); it != initialBoneLocalAabbs->end()) {
                const auto& a = it->second;
                aabbCenterCm[0] = (a[0] + a[3]) * 0.5f;
                aabbCenterCm[1] = (a[1] + a[4]) * 0.5f;
                aabbCenterCm[2] = (a[2] + a[5]) * 0.5f;
                dx = std::max(a[3] - a[0], 1.0f);
                dy = std::max(a[4] - a[1], 1.0f);
                dz = std::max(a[5] - a[2], 1.0f);
            }
        }

        // Determine longest axis (1:X, 2:Y, 3:Z), radius r, and cylinder length len
        int32_t axis = 1;
        float maxDim = dx;
        float rCm = 0.5f * std::max(dy, dz);
        if (dy >= dx && dy >= dz) {
            axis = 2; maxDim = dy; rCm = 0.5f * std::max(dx, dz);
        } else if (dz >= dx && dz >= dy) {
            axis = 3; maxDim = dz; rCm = 0.5f * std::max(dx, dy);
        }
        const float lenCm = std::max(0.0f, maxDim - 2.0f * rCm);

        // Compute geom full dimensions matching FUN_1018eb40 (ChromeEngine2.c:200553-200620)
        float geomSizeCm[3] = {dx, dy, dz};
        int32_t geomHandle = 0;
        if (IsSphereOnlyBone(bw.first)) {
            // Pelvis (0) & Head (5): Sphere + dMassSetSphereTotal; FUN_1018eb40 returns (2*r, 2*r, 2*r)
            const float radCm = std::max(2.0f, maxDim * 0.5f);
            geomSizeCm[0] = geomSizeCm[1] = geomSizeCm[2] = 2.0f * radCm;
            world.SetBodyMassSphereTotal(bodyHandle, boneMassKg, radCm * kChromeToOdeScale);
            geomHandle = world.CreateSphereGeom(geomOwnerPhys, bw.first + "_Geom", spaceHandle, radCm);
        } else if (lenCm <= rCm) {
            // Short bone: Box + dMassSetBoxTotal; FUN_1018eb40 returns (dx, dy, dz)
            geomSizeCm[0] = dx; geomSizeCm[1] = dy; geomSizeCm[2] = dz;
            world.SetBodyMassBoxTotal(bodyHandle, boneMassKg,
                                      dx * kChromeToOdeScale, dy * kChromeToOdeScale, dz * kChromeToOdeScale);
            const float dims[3] = {dx, dy, dz};
            geomHandle = world.CreateBoxGeom(geomOwnerPhys, bw.first + "_Geom", spaceHandle, dims);
        } else {
            // Long limb: CappedCylinder wrapped in GeomTransform mapping Z -> axis
            // FUN_1018eb40 returns 2*r on minor axes and 2*r + len (= maxDim) on major axis
            const float dMinor = 2.0f * rCm;
            const float dMajor = 2.0f * rCm + lenCm;
            geomSizeCm[0] = (axis == 1) ? dMajor : dMinor;
            geomSizeCm[1] = (axis == 2) ? dMajor : dMinor;
            geomSizeCm[2] = (axis == 3) ? dMajor : dMinor;
            world.SetBodyMassCappedCylinderTotal(bodyHandle, boneMassKg, axis,
                                                 rCm * kChromeToOdeScale, lenCm * kChromeToOdeScale);
            const int32_t capH = world.CreateCappedCylinderGeom(geomOwnerPhys, bw.first + "_Cap", 0, rCm, lenCm);
            if (axis == 1) {
                // Swap X <-> Z
                const float rotXZ[9] = {0.0f, 0.0f, 1.0f,  0.0f, 1.0f, 0.0f,  -1.0f, 0.0f, 0.0f};
                world.SetGeomRotationOde(capH, rotXZ);
            } else if (axis == 2) {
                // Swap Y <-> Z
                const float rotYZ[9] = {1.0f, 0.0f, 0.0f,  0.0f, 0.0f, 1.0f,  0.0f, -1.0f, 0.0f};
                world.SetGeomRotationOde(capH, rotYZ);
            }
            geomHandle = world.CreateTransformGeom(geomOwnerPhys, bw.first + "_Geom", spaceHandle);
            world.SetGeomTransformChild(geomHandle, capH);
        }

        // Place ODE body at boneWorldOrigin + R_bone * aabbCenterCm (in meters)
        // SRC: ChromeEngine2.c:198944-198956 (FUN_1018af00: FUN_100ecce0(aabbCenter, M) + M.pos -> dBodySetPosition)
        if (initialBoneMatrices) {
            if (auto it = initialBoneMatrices->find(bw.first); it != initialBoneMatrices->end()) {
                if (RuntimeOdeBody* body = world.FindBody(bodyHandle)) {
                    SyncOdeBodyFromMeshElementMatrix(it->second.data(), *body);
                    float worldCenterOffCm[3]{};
                    MulMat3Vec3(body->rot, aabbCenterCm, worldCenterOffCm);
                    body->pos[0] += worldCenterOffCm[0] * kChromeToOdeScale;
                    body->pos[1] += worldCenterOffCm[1] * kChromeToOdeScale;
                    body->pos[2] += worldCenterOffCm[2] * kChromeToOdeScale;
                    world.SetBodyPositionOde(bodyHandle, body->pos);
                    world.SetBodyRotationOde(bodyHandle, body->rot);
                }
            }
        }
        world.SetGeomBody(geomHandle, bodyHandle);

        // Attach auxiliary hand/foot spheres (SRC: ChromeEngine2.c:198965-199250 FUN_1018af00)
        const std::string lowName = ToLowerAscii(bw.first);
        if (lowName == "l forearm") {
            attachAuxSphere(bodyHandle, "L Hand", 1.5f, 20.0f);
        } else if (lowName == "r forearm") {
            attachAuxSphere(bodyHandle, "R Hand", 1.5f, 20.0f);
        } else if (lowName == "l calf") {
            attachAuxSphere(bodyHandle, "L Foot", 1.0f, 35.0f);
        } else if (lowName == "r calf") {
            attachAuxSphere(bodyHandle, "R Foot", 1.0f, 35.0f);
        }

        RuntimeOdeBipedBone bone{};
        bone.boneName = bw.first;
        bone.bodyHandle = bodyHandle;
        bone.geomHandle = geomHandle;
        bone.isTorso = isTorso;
        bone.massKg = boneMassKg;
        std::memcpy(bone.aabbCenterCm, aabbCenterCm, sizeof(aabbCenterCm));
        std::memcpy(bone.geomSizeCm, geomSizeCm, sizeof(geomSizeCm));
        boneToIndex[lowName] = bones_.size();
        bones_.push_back(bone);
    }

    // Create 10 joints from ODEBiped.scr -> Joints()
    // 4x 1DOF Hinge (FUN_1018cce0) + 6x 3DOF Ball + Euler AMotor (FUN_1018d930)
    // Temporarily aligns body2 to reference pose (R_ref2 = R_body1 * param_4, anchor2 == anchor1)
    // before dJointAttach + SetAnchor/SetAxis/SetAMotorAxis, then restores body2 to its animation pose.
    // SRC: ChromeEngine2.c:199274-199440 (FUN_1018c530), 199681-199845 (FUN_1018cce0),
    //      200130-200395 (FUN_1018d930), 200503-200620 (FUN_1018e950/eb40)
    jointHandles_.clear();
    amotorJointHandles_.clear();
    for (const auto& jdef : config_.joints) {
        const size_t sp = jdef.name.find(' ');
        if (sp == std::string::npos) continue;
        const std::string b1Name = JointTokenToBoneName(jdef.name.substr(0, sp));
        const std::string b2Name = JointTokenToBoneName(jdef.name.substr(sp + 1));
        const std::string b1Low = ToLowerAscii(b1Name);
        const std::string b2Low = ToLowerAscii(b2Name);
        auto it1 = boneToIndex.find(b1Low);
        auto it2 = boneToIndex.find(b2Low);
        if (it1 == boneToIndex.end() || it2 == boneToIndex.end()) continue;

        const RuntimeOdeBipedBone& bone1 = bones_[it1->second];
        const RuntimeOdeBipedBone& bone2 = bones_[it2->second];
        const RuntimeOdeBody* b1 = world.FindBody(bone1.bodyHandle);
        const RuntimeOdeBody* b2 = world.FindBody(bone2.bodyHandle);
        if (!b1 || !b2) continue;

        // Save body2 original animation pose before temporary reference alignment
        const float origPos2[3] = {b2->pos[0], b2->pos[1], b2->pos[2]};
        float origRot2[9]{};
        std::memcpy(origRot2, b2->rot, sizeof(origRot2));

        // Compute joint anchor from body1 using FULL geom dimensions (FUN_1018e950 + FUN_1018eb40)
        // SRC: ChromeEngine2.c:200503-200620 (anchor1/anchor2 are fractions of full geomSize, NO extra *0.5)
        const bool hasA1 = (std::fabs(jdef.anchor1[0]) + std::fabs(jdef.anchor1[1]) + std::fabs(jdef.anchor1[2])) > 1e-4f;
        const bool hasA2 = (std::fabs(jdef.anchor2[0]) + std::fabs(jdef.anchor2[1]) + std::fabs(jdef.anchor2[2])) > 1e-4f;
        float loc1Ode[3] = {0.0f, 0.0f, 0.0f};
        float loc2Ode[3] = {0.0f, 0.0f, 0.0f};
        float anchorWorldOde[3] = {b2->pos[0], b2->pos[1], b2->pos[2]};
        if (hasA1 || hasA2) {
            loc1Ode[0] = jdef.anchor1[0] * bone1.geomSizeCm[0] * kChromeToOdeScale;
            loc1Ode[1] = jdef.anchor1[1] * bone1.geomSizeCm[1] * kChromeToOdeScale;
            loc1Ode[2] = jdef.anchor1[2] * bone1.geomSizeCm[2] * kChromeToOdeScale;
            loc2Ode[0] = jdef.anchor2[0] * bone2.geomSizeCm[0] * kChromeToOdeScale;
            loc2Ode[1] = jdef.anchor2[1] * bone2.geomSizeCm[1] * kChromeToOdeScale;
            loc2Ode[2] = jdef.anchor2[2] * bone2.geomSizeCm[2] * kChromeToOdeScale;
            float off1Ode[3]{};
            MulMat3Vec3(b1->rot, loc1Ode, off1Ode);
            anchorWorldOde[0] = b1->pos[0] + off1Ode[0];
            anchorWorldOde[1] = b1->pos[1] + off1Ode[1];
            anchorWorldOde[2] = b1->pos[2] + off1Ode[2];
        }

        // Temporarily align body2 to reference orientation (R_ref2 = R_b1 * param_4) and anchor2 == anchorWorldOde
        // SRC: ChromeEngine2.c:199725-199785 (FUN_1018cce0), 200180-200235 (FUN_1018d930)
        const std::string jNameLow = ToLowerAscii(jdef.name);
        float refM[9]{};
        GetJointReferenceOrientation(jNameLow, refM);
        float refRot2[9]{};
        MulMat3Mat3(b1->rot, refM, refRot2);
        float off2RefOde[3]{};
        MulMat3Vec3(refRot2, loc2Ode, off2RefOde);
        const float refPos2[3] = {
            anchorWorldOde[0] - off2RefOde[0],
            anchorWorldOde[1] - off2RefOde[1],
            anchorWorldOde[2] - off2RefOde[2]
        };
        world.SetBodyPositionOde(bone2.bodyHandle, refPos2);
        world.SetBodyRotationOde(bone2.bodyHandle, refRot2);

        if (jdef.dof == 1) {
            // 1DOF Hinge joint (L/R_THIGH..CALF, L/R_UPPERARM..FOREARM)
            // SRC: ChromeEngine2.c:199567-199850 (FUN_1018cce0)
            const int32_t jh = world.CreateJoint(torsoPhysics_.get(), jdef.name, jointGroupHandle_, OdeJointType::Hinge);
            world.AttachJoint(jh, bone1.bodyHandle, bone2.bodyHandle);
            world.SetJointHingeAnchorOde(jh, anchorWorldOde);

            const bool isRightElbow = (jNameLow == "r_upperarm r_forearm");
            const float localAxis[3] = {0.0f, isRightElbow ? -1.0f : 1.0f, 0.0f};
            float worldAxis[3]{};
            MulMat3Vec3(b1->rot, localAxis, worldAxis);
            world.SetJointHingeAxis(jh, worldAxis);

            // SRC: ChromeEngine2.c:199818-199832 (FUN_1018cce0), ChromeEngine2.dll:0x10189F01-0x1018A06B
            const float lo = std::min(jdef.stops[0], jdef.stops[1]) * kPi;
            const float hi = std::max(jdef.stops[0], jdef.stops[1]) * kPi;
            world.SetJointParam(jh, static_cast<int32_t>(OdeJointParam::LoStop), lo);
            world.SetJointParam(jh, static_cast<int32_t>(OdeJointParam::HiStop), hi);
            world.SetJointParam(jh, static_cast<int32_t>(OdeJointParam::Bounce), 0.0f);
            world.SetJointParam(jh, static_cast<int32_t>(OdeJointParam::Vel), 0.0f);
            world.SetJointParam(jh, static_cast<int32_t>(OdeJointParam::FMax), jdef.frictionForce);
            world.SetJointParam(jh, static_cast<int32_t>(OdeJointParam::Cfm), jdef.cfm);
            world.SetJointParam(jh, static_cast<int32_t>(OdeJointParam::StopErp), jdef.stopErp);
            world.SetJointParam(jh, static_cast<int32_t>(OdeJointParam::StopCfm), jdef.stopCfm);
            world.SetJointParam(jh, static_cast<int32_t>(OdeJointParam::FudgeFactor), jdef.fudgeFactor);

            if (RuntimeOdeJoint* j = world.FindJoint(jh)) {
                std::memcpy(j->anchor1Local, loc1Ode, sizeof(loc1Ode));
                std::memcpy(j->anchor2Local, loc2Ode, sizeof(loc2Ode));
                j->hasAnchorOffsets = true;
            }
            jointHandles_.push_back(jh);
        } else {
            // 3DOF Ball + Euler AMotor joint pair
            // SRC: ChromeEngine2.c:199274-199440 (FUN_1018c530), 200250-200425 (FUN_1018d930)
            const int32_t ballH = world.CreateJoint(torsoPhysics_.get(), jdef.name, jointGroupHandle_, OdeJointType::Ball);
            world.AttachJoint(ballH, bone1.bodyHandle, bone2.bodyHandle);
            world.SetJointBallAnchorOde(ballH, anchorWorldOde);

            if (RuntimeOdeJoint* j = world.FindJoint(ballH)) {
                std::memcpy(j->anchor1Local, loc1Ode, sizeof(loc1Ode));
                std::memcpy(j->anchor2Local, loc2Ode, sizeof(loc2Ode));
                j->hasAnchorOffsets = true;
            }
            jointHandles_.push_back(ballH);

            // Euler AMotor configured while body2 is at refRot2 = R_b1 * param_4
            // SRC: ChromeEngine2.c:200308-200332 (FUN_1018d930: both wAxis0 & wAxis2 transformed by R_b1)
            const int32_t amH = world.CreateJoint(torsoPhysics_.get(), jdef.name + "_AMotor", jointGroupHandle_, OdeJointType::AMotor);
            world.AttachJoint(amH, bone1.bodyHandle, bone2.bodyHandle);
            world.SetJointAMotorMode(amH, static_cast<int32_t>(OdeAMotorMode::Euler));
            world.SetJointAMotorNumAxes(amH, 3);

            float axis0Local[3] = {0.0f, 1.0f, 0.0f};
            float axis2Local[3] = {1.0f, 0.0f, 0.0f};
            if (jNameLow == "spine1 l_upperarm" || jNameLow == "spine1 r_upperarm") {
                axis0Local[0] = 0.0f; axis0Local[1] = 0.0f; axis0Local[2] = 1.0f;
                axis2Local[0] = 0.0f; axis2Local[1] = 1.0f; axis2Local[2] = 0.0f;
            }
            float wAxis0[3]{}, wAxis2[3]{};
            MulMat3Vec3(b1->rot, axis0Local, wAxis0);
            MulMat3Vec3(b1->rot, axis2Local, wAxis2);
            world.SetJointAMotorAxis(amH, 0, 1, wAxis0);
            world.SetJointAMotorAxis(amH, 2, 2, wAxis2);

            const int32_t loParams[3] = {
                static_cast<int32_t>(OdeJointParam::LoStop),
                static_cast<int32_t>(OdeJointParam::LoStop2),
                static_cast<int32_t>(OdeJointParam::LoStop3)
            };
            const int32_t hiParams[3] = {
                static_cast<int32_t>(OdeJointParam::HiStop),
                static_cast<int32_t>(OdeJointParam::HiStop2),
                static_cast<int32_t>(OdeJointParam::HiStop3)
            };
            const int32_t fmaxParams[3] = {
                static_cast<int32_t>(OdeJointParam::FMax),
                static_cast<int32_t>(OdeJointParam::FMax2),
                static_cast<int32_t>(OdeJointParam::FMax3)
            };
            const int32_t velParams[3] = {
                static_cast<int32_t>(OdeJointParam::Vel),
                static_cast<int32_t>(OdeJointParam::Vel2),
                static_cast<int32_t>(OdeJointParam::Vel3)
            };
            const int32_t erpParams[3] = {
                static_cast<int32_t>(OdeJointParam::StopErp),
                static_cast<int32_t>(OdeJointParam::StopErp2),
                static_cast<int32_t>(OdeJointParam::StopErp3)
            };
            const int32_t scfmParams[3] = {
                static_cast<int32_t>(OdeJointParam::StopCfm),
                static_cast<int32_t>(OdeJointParam::StopCfm2),
                static_cast<int32_t>(OdeJointParam::StopCfm3)
            };
            const int32_t cfmParams[3] = {
                static_cast<int32_t>(OdeJointParam::Cfm),
                static_cast<int32_t>(OdeJointParam::Cfm2),
                static_cast<int32_t>(OdeJointParam::Cfm3)
            };
            const int32_t bounceParams[3] = {
                static_cast<int32_t>(OdeJointParam::Bounce),
                static_cast<int32_t>(OdeJointParam::Bounce2),
                static_cast<int32_t>(OdeJointParam::Bounce3)
            };
            const int32_t fudgeParams[3] = {
                static_cast<int32_t>(OdeJointParam::FudgeFactor),
                static_cast<int32_t>(OdeJointParam::FudgeFactor2),
                static_cast<int32_t>(OdeJointParam::FudgeFactor3)
            };
            // SRC: ChromeEngine2.c:200334-200383 (FUN_1018d930), ChromeEngine2.dll:0x1018AC24-0x1018B06D
            for (int a = 0; a < 3; ++a) {
                const float lo = (a < jdef.dof) ? std::min(jdef.stops[a * 2], jdef.stops[a * 2 + 1]) * kPi : 0.0f;
                const float hi = (a < jdef.dof) ? std::max(jdef.stops[a * 2], jdef.stops[a * 2 + 1]) * kPi : 0.0f;
                world.SetJointParam(amH, loParams[a], lo);
                world.SetJointParam(amH, hiParams[a], hi);
                world.SetJointParam(amH, velParams[a], 0.0f);
                world.SetJointParam(amH, fmaxParams[a], jdef.frictionForce);
                world.SetJointParam(amH, bounceParams[a], 0.0f);
                world.SetJointParam(amH, fudgeParams[a], jdef.fudgeFactor);
                world.SetJointParam(amH, cfmParams[a], jdef.cfm);
                world.SetJointParam(amH, erpParams[a], jdef.stopErp);
                world.SetJointParam(amH, scfmParams[a], jdef.stopCfm);
            }
            amotorJointHandles_.push_back(amH);
        }

        // Restore body2 back to its original animation pose after joint creation
        // SRC: ChromeEngine2.c:199825-199842 (FUN_1018cce0), 200383-200394 (FUN_1018d930)
        world.SetBodyPositionOde(bone2.bodyHandle, origPos2);
        world.SetBodyRotationOde(bone2.bodyHandle, origRot2);
    }

    created_ = true;
    return true;
}

void RuntimeOdeBiped::ReleaseOdeResources() {
    // SRC: ChromeEngine2.c:200800-200860 (FUN_1018f4f0)
    if (limbsPhysics_) {
        if (world_) world_->UnregisterAuxPhysics(limbsPhysics_.get());
        limbsPhysics_->DestroyOwnedResources();
        limbsPhysics_.reset();
    }
    if (torsoPhysics_) {
        if (world_) world_->UnregisterAuxPhysics(torsoPhysics_.get());
        torsoPhysics_->DestroyOwnedResources();
        torsoPhysics_.reset();
    }
    torsoSpaceHandle_ = 0;
    limbsSpaceHandle_ = 0;
    jointGroupHandle_ = 0;
    jointHandles_.clear();
    amotorJointHandles_.clear();
    auxGeomHandles_.clear();
}

void RuntimeOdeBiped::UpdatePoseSync(std::unordered_map<std::string, std::array<float, 16>>& outBoneWorldMatrices) {
    // SRC: ChromeEngine2.c:107356-107432 (FUN_100e1730), 200854-201020 (FUN_1018f6d0/FUN_1018f730)
    if (!created_) return;
    if (frozen_) {
        for (const auto& kv : frozenBoneMatrices_) {
            outBoneWorldMatrices[kv.first] = kv.second;
        }
        return;
    }
    if (!world_) return;

    const uint64_t curStep = world_->StepCount();
    const uint64_t stepsDelta = (curStep >= lastSyncedStepCount_) ? (curStep - lastSyncedStepCount_) : 0u;
    lastSyncedStepCount_ = curStep;

    if (stepsDelta > 0u) {
        simulatedSteps_ += stepsDelta;
        activeExplosion_.remainingDurationSec = 0.0f;
    }

    bool allDisabled = !bones_.empty();
    for (const auto& bone : bones_) {
        const RuntimeOdeBody* body = world_->FindBody(bone.bodyHandle);
        if (!body) continue;
        if (body->enabled) {
            allDisabled = false;
        }
        std::array<float, 16> mat{};
        SyncMeshElementMatrixFromOdeBody(*body, mat.data());
        // Subtract rotated local AABB center (+0x2c8) to recover bone pivot world position
        // SRC: ChromeEngine2.c:198944-198956 (FUN_1018af00), 199715-199722 (FUN_1018cce0), 200173-200178 (FUN_1018d930)
        float worldCenterOffCm[3]{};
        MulMat3Vec3(body->rot, bone.aabbCenterCm, worldCenterOffCm);
        mat[12] -= worldCenterOffCm[0];
        mat[13] -= worldCenterOffCm[1];
        mat[14] -= worldCenterOffCm[2];
        outBoneWorldMatrices[bone.boneName] = mat;
        frozenBoneMatrices_[bone.boneName] = mat;
    }

    if (allDisabled) {
        frozen_ = true;
        ReleaseOdeResources();
    }
}

void RuntimeOdeBiped::SetBoneMeshElementId(const std::string& boneName, int32_t meshElementId) {
    // SRC: ChromeEngine2.c:198810-198960 (FUN_1018af00 +0x150: element indices resolved once at Create)
    const std::string key = ToLowerAscii(boneName);
    for (auto& bone : bones_) {
        if (ToLowerAscii(bone.boneName) == key) {
            bone.meshElementId = meshElementId;
            return;
        }
    }
}

bool RuntimeOdeBiped::UpdatePoseSyncDirect(std::vector<OdeBipedBonePoseOut>& outPoses) {
    // Zero-allocation pose sync for active CODEBiped ragdolls; skips frozen bipeds immediately.
    // SRC: ChromeEngine2.c:100334-100340 (FUN_100d7f50), 100635-100650 (FUN_100d87d0),
    //      200776-201020 (FUN_1018f4f0/f6d0/f730)
    outPoses.clear();
    if (!created_ || frozen_ || !world_) {
        return false;
    }

    const uint64_t curStep = world_->StepCount();
    const uint64_t stepsDelta = (curStep >= lastSyncedStepCount_) ? (curStep - lastSyncedStepCount_) : 0u;
    lastSyncedStepCount_ = curStep;

    if (stepsDelta > 0u) {
        simulatedSteps_ += stepsDelta;
        activeExplosion_.remainingDurationSec = 0.0f;
    }

    outPoses.reserve(bones_.size());
    bool allDisabled = !bones_.empty();
    for (const auto& bone : bones_) {
        const RuntimeOdeBody* body = world_->FindBody(bone.bodyHandle);
        if (!body) continue;
        if (body->enabled) {
            allDisabled = false;
        }
        OdeBipedBonePoseOut pose{};
        pose.meshElementId = bone.meshElementId;
        SyncMeshElementMatrixFromOdeBody(*body, pose.worldMat.data());
        // Subtract rotated local AABB center (+0x2c8) to recover bone pivot world position
        // SRC: ChromeEngine2.c:198944-198956 (FUN_1018af00), 199715-199722 (FUN_1018cce0), 200173-200178 (FUN_1018d930)
        float worldCenterOffCm[3]{};
        MulMat3Vec3(body->rot, bone.aabbCenterCm, worldCenterOffCm);
        pose.worldMat[12] -= worldCenterOffCm[0];
        pose.worldMat[13] -= worldCenterOffCm[1];
        pose.worldMat[14] -= worldCenterOffCm[2];
        outPoses.push_back(pose);
    }

    if (allDisabled) {
        frozenBoneMatrices_.clear();
        size_t poseIdx = 0u;
        for (const auto& bone : bones_) {
            if (!world_->FindBody(bone.bodyHandle)) continue;
            if (poseIdx < outPoses.size()) {
                frozenBoneMatrices_[bone.boneName] = outPoses[poseIdx].worldMat;
                ++poseIdx;
            }
        }
        frozen_ = true;
        ReleaseOdeResources();
    }
    return true;
}

void RuntimeOdeBiped::ApplyExplosionForcesOnce(const ActiveExplosion& exp) {
    // SRC: Data/Physics/ODEBiped.scr:8-11,38-53, ChromeEngine2.c:62780-62825 (FUN_1007fdd0/fe90), 201276-201296
    if (!created_ || frozen_ || !world_ || bones_.empty()) return;

    const float hitOde[3] = {
        exp.hasHitPos ? exp.hitPosChrome[0] * kChromeToOdeScale : 0.0f,
        exp.hasHitPos ? exp.hitPosChrome[1] * kChromeToOdeScale : 0.0f,
        exp.hasHitPos ? exp.hitPosChrome[2] * kChromeToOdeScale : 0.0f
    };
    const float radOde = std::max(0.0f, exp.radiusChrome * kChromeToOdeScale);
    const float maxForceN = config_.maxBodyForce * kChromeToOdeScale;
    const float forceMagN = std::clamp(std::fabs(exp.strength) * config_.forceStrengthRatio * kChromeToOdeScale,
                                       0.0f, maxForceN);

    // SRC: ChromeEngine2.dll:0x1018B973-0x1018BA0F (ApplyDirectionalExplosion: clamp f.y < 0 -> 0, f.y > 0 -> *forceUpAmplifyRatio)
    auto applyForceVector = [&](int32_t bodyHandle, const float dirUnit[3], float scale) {
        float fy = dirUnit[1] * forceMagN * scale;
        if (fy < 0.0f) {
            fy = 0.0f;
        } else if (fy > 0.0f) {
            fy *= config_.forceUpAmplifyRatio;
        }
        float f[3] = {
            dirUnit[0] * forceMagN * scale,
            fy,
            dirUnit[2] * forceMagN * scale
        };
        const float fLen = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
        if (fLen > maxForceN && fLen > 1e-5f) {
            const float c = maxForceN / fLen;
            f[0] *= c; f[1] *= c; f[2] *= c;
        }
        world_->AddBodyForceOde(bodyHandle, f, true);
    };

    if (exp.directional) {
        float d[3] = {exp.dir[0], exp.dir[1], exp.dir[2]};
        const float dLen = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (dLen > 1e-5f) {
            d[0] /= dLen; d[1] /= dLen; d[2] /= dLen;
        } else {
            d[0] = 0.0f; d[1] = 0.0f; d[2] = 1.0f;
        }

        size_t closestIdx = 0;
        float closestDistSq = 1e30f;
        bool hitAny = false;
        for (size_t i = 0; i < bones_.size(); ++i) {
            RuntimeOdeBody* body = world_->FindBody(bones_[i].bodyHandle);
            if (!body) continue;
            world_->SetBodyEnabled(bones_[i].bodyHandle, true);
            const float dx = body->pos[0] - hitOde[0];
            const float dy = body->pos[1] - hitOde[1];
            const float dz = body->pos[2] - hitOde[2];
            const float distSq = dx * dx + dy * dy + dz * dz;
            if (distSq < closestDistSq) {
                closestDistSq = distSq;
                closestIdx = i;
            }
            if (exp.hasHitPos && radOde > 0.0f && distSq <= radOde * radOde) {
                const float falloff = 1.0f - (std::sqrt(distSq) / radOde);
                applyForceVector(bones_[i].bodyHandle, d, std::max(falloff, 0.0f));
                hitAny = true;
            }
        }
        if (!hitAny && closestIdx < bones_.size()) {
            applyForceVector(bones_[closestIdx].bodyHandle, d, 1.0f);
        }
    } else {
        if (!exp.hasHitPos) return;
        for (const auto& bone : bones_) {
            RuntimeOdeBody* body = world_->FindBody(bone.bodyHandle);
            if (!body) continue;
            world_->SetBodyEnabled(bone.bodyHandle, true);
            float dir[3] = {
                body->pos[0] - hitOde[0],
                body->pos[1] - hitOde[1],
                body->pos[2] - hitOde[2]
            };
            const float dist = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
            if (dist > 1e-4f) {
                dir[0] /= dist; dir[1] /= dist; dir[2] /= dist;
            } else {
                dir[0] = 0.0f; dir[1] = 1.0f; dir[2] = 0.0f;
            }
            const float falloff = (radOde > 0.0f) ? std::max(0.0f, 1.0f - (dist / radOde)) : 1.0f;
            if (falloff <= 0.0f) continue;
            applyForceVector(bone.bodyHandle, dir, falloff);
        }
    }
}

void RuntimeOdeBiped::ApplyDirectionalExplosion(const float hitPosChrome[3],
                                                const float dir[3],
                                                float strength,
                                                float duration,
                                                float radiusChrome) {
    // SRC: Data/Physics/ODEBiped.scr:8-11,38-53, ChromeEngine2.c:62780-62800 (FUN_1007fdd0), 201276-201296
    if (!created_ || frozen_ || !world_ || bones_.empty() || !dir) return;
    activeExplosion_ = ActiveExplosion{};
    activeExplosion_.directional = true;
    activeExplosion_.hasHitPos = (hitPosChrome != nullptr);
    if (hitPosChrome) {
        activeExplosion_.hitPosChrome[0] = hitPosChrome[0];
        activeExplosion_.hitPosChrome[1] = hitPosChrome[1];
        activeExplosion_.hitPosChrome[2] = hitPosChrome[2];
    }
    activeExplosion_.dir[0] = dir[0];
    activeExplosion_.dir[1] = dir[1];
    activeExplosion_.dir[2] = dir[2];
    activeExplosion_.strength = strength;
    activeExplosion_.radiusChrome = radiusChrome;
    activeExplosion_.remainingDurationSec = std::max(duration, 0.015625f);
    ApplyExplosionForcesOnce(activeExplosion_);
}

void RuntimeOdeBiped::ApplyRadialExplosion(const float hitPosChrome[3],
                                           float strength,
                                           float duration,
                                           float radiusChrome) {
    // SRC: Data/Physics/ODEBiped.scr:8-11,38-53, ChromeEngine2.c:62804-62825 (FUN_1007fe90), 201276-201296
    if (!created_ || frozen_ || !world_ || bones_.empty() || !hitPosChrome) return;
    activeExplosion_ = ActiveExplosion{};
    activeExplosion_.directional = false;
    activeExplosion_.hasHitPos = true;
    activeExplosion_.hitPosChrome[0] = hitPosChrome[0];
    activeExplosion_.hitPosChrome[1] = hitPosChrome[1];
    activeExplosion_.hitPosChrome[2] = hitPosChrome[2];
    activeExplosion_.strength = strength;
    activeExplosion_.radiusChrome = radiusChrome;
    activeExplosion_.remainingDurationSec = std::max(duration, 0.015625f);
    ApplyExplosionForcesOnce(activeExplosion_);
}

std::string RuntimeOdeBiped::FormatDebugSnapshot() const {
    if (!created_) return "not_created";
    char buf[512]{};
    if (frozen_ || !world_) {
        std::snprintf(buf, sizeof(buf), "steps=%llu frozen=1 bones=%zu",
                      static_cast<unsigned long long>(simulatedSteps_), bones_.size());
        return buf;
    }

    size_t enabledCount = 0;
    auto fmtBone = [&](const char* targetName, char* out, size_t outSz) {
        for (const auto& b : bones_) {
            if (ToLowerAscii(b.boneName) == ToLowerAscii(targetName)) {
                if (const RuntimeOdeBody* body = world_->FindBody(b.bodyHandle)) {
                    const float speedCm = std::sqrt(body->linVel[0] * body->linVel[0] +
                                                    body->linVel[1] * body->linVel[1] +
                                                    body->linVel[2] * body->linVel[2]) * kOdeToChromeScale;
                    const float angRad = std::sqrt(body->angVel[0] * body->angVel[0] +
                                                   body->angVel[1] * body->angVel[1] +
                                                   body->angVel[2] * body->angVel[2]);
                    std::snprintf(out, outSz, "%s=(%.1f,%.1f,%.1f) v=%.1fcm/s w=%.2frad/s",
                                  targetName,
                                  body->pos[0] * kOdeToChromeScale,
                                  body->pos[1] * kOdeToChromeScale,
                                  body->pos[2] * kOdeToChromeScale,
                                  speedCm, angRad);
                    return;
                }
            }
        }
        std::snprintf(out, outSz, "%s=N/A", targetName);
    };

    for (const auto& b : bones_) {
        if (const RuntimeOdeBody* body = world_->FindBody(b.bodyHandle); body && body->enabled) {
            ++enabledCount;
        }
    }

    float maxJointErrCm = 0.0f;
    for (int32_t jh : jointHandles_) {
        const RuntimeOdeJoint* j = world_->FindJoint(jh);
        if (!j || !j->hasAnchorOffsets) continue;
        const RuntimeOdeBody* b1 = world_->FindBody(j->body1);
        const RuntimeOdeBody* b2 = world_->FindBody(j->body2);
        if (!b1 || !b2) continue;
        float r1[3]{}, r2[3]{};
        MulMat3Vec3(b1->rot, j->anchor1Local, r1);
        MulMat3Vec3(b2->rot, j->anchor2Local, r2);
        const float dx = (b2->pos[0] + r2[0]) - (b1->pos[0] + r1[0]);
        const float dy = (b2->pos[1] + r2[1]) - (b1->pos[1] + r1[1]);
        const float dz = (b2->pos[2] + r2[2]) - (b1->pos[2] + r1[2]);
        maxJointErrCm = std::max(maxJointErrCm, std::sqrt(dx * dx + dy * dy + dz * dz) * kOdeToChromeScale);
    }

    char pBuf[128]{}, hBuf[128]{}, cBuf[128]{};
    fmtBone("Pelvis", pBuf, sizeof(pBuf));
    fmtBone("Head", hBuf, sizeof(hBuf));
    fmtBone("L Calf", cBuf, sizeof(cBuf));
    std::snprintf(buf, sizeof(buf),
                  "steps=%llu enabled=%zu/%zu maxJointErr=%.2fcm expRem=%.3fs | %s | %s | %s",
                  static_cast<unsigned long long>(simulatedSteps_),
                  enabledCount, bones_.size(), maxJointErrCm, activeExplosion_.remainingDurationSec,
                  pBuf, hBuf, cBuf);
    return buf;
}

RuntimeOdeBiped::OdeBipedSnapshot RuntimeOdeBiped::CaptureSnapshot() const {
    // SRC: ChromeEngine2.c:63421-63424 (FUN_10080d80 +0x708), 200776-201020 (FUN_1018f4f0/f6d0)
    OdeBipedSnapshot snap{};
    snap.bodyMass = bodyMass_;
    snap.frozen = frozen_;
    snap.simulatedSteps = simulatedSteps_;
    snap.bones.reserve(bones_.size());
    for (const auto& b : bones_) {
        OdeBipedBoneSnapshot bs{};
        bs.boneName = b.boneName;
        bs.meshElementId = b.meshElementId;
        if (auto it = frozenBoneMatrices_.find(b.boneName); it != frozenBoneMatrices_.end()) {
            bs.worldMat = it->second;
        }
        if (!frozen_ && world_ && b.bodyHandle != 0) {
            if (const RuntimeOdeBody* body = world_->FindBody(b.bodyHandle)) {
                bs.hasLiveBody = true;
                SyncMeshElementMatrixFromOdeBody(*body, bs.worldMat.data());
                // SRC: ChromeEngine2.c:198944-198956 (FUN_1018af00), 199715-199722 (FUN_1018cce0)
                float worldCenterOffCm[3]{};
                MulMat3Vec3(body->rot, b.aabbCenterCm, worldCenterOffCm);
                bs.worldMat[12] -= worldCenterOffCm[0];
                bs.worldMat[13] -= worldCenterOffCm[1];
                bs.worldMat[14] -= worldCenterOffCm[2];
                std::memcpy(bs.pos, body->pos, sizeof(bs.pos));
                std::memcpy(bs.rot, body->rot, sizeof(bs.rot));
                std::memcpy(bs.linVel, body->linVel, sizeof(bs.linVel));
                std::memcpy(bs.angVel, body->angVel, sizeof(bs.angVel));
                bs.enabled = body->enabled;
            }
        }
        snap.bones.push_back(std::move(bs));
    }
    return snap;
}

void RuntimeOdeBiped::RestoreFrozenSnapshot(const OdeBipedSnapshot& snap) {
    // SRC: ChromeEngine2.c:63421-63424 (FUN_10080d80), 200800-200860 (FUN_1018f4f0 frozen pose without ODE solver)
    ReleaseOdeResources();
    bodyMass_ = snap.bodyMass;
    created_ = true;
    frozen_ = true;
    simulatedSteps_ = snap.simulatedSteps;
    bones_.clear();
    frozenBoneMatrices_.clear();
    bones_.reserve(snap.bones.size());
    for (const auto& bs : snap.bones) {
        RuntimeOdeBipedBone b{};
        b.boneName = bs.boneName;
        b.meshElementId = bs.meshElementId;
        b.bodyHandle = 0;
        b.geomHandle = 0;
        bones_.push_back(std::move(b));
        frozenBoneMatrices_[bs.boneName] = bs.worldMat;
    }
}

bool RuntimeOdeBiped::RestoreLiveSnapshot(
    RuntimeOdeWorld& world,
    uint32_t ownerControlObjectHandle,
    const std::filesystem::path& scrPath,
    const OdeBipedSnapshot& snap,
    const std::unordered_map<std::string, std::array<float, 6>>* initialBoneLocalAabbs) {
    // SRC: ChromeEngine2.c:63421-63424 (FUN_10080d80), 199274-199540 (FUN_1018c530), 200670-201020
    std::unordered_map<std::string, std::array<float, 16>> initMats;
    for (const auto& bs : snap.bones) {
        initMats[bs.boneName] = bs.worldMat;
    }
    std::string err;
    if (!Create(world, ownerControlObjectHandle, snap.bodyMass, scrPath, &initMats, &err, initialBoneLocalAabbs)) {
        RestoreFrozenSnapshot(snap);
        return false;
    }
    simulatedSteps_ = snap.simulatedSteps;
    for (const auto& bs : snap.bones) {
        for (auto& b : bones_) {
            if (ToLowerAscii(b.boneName) == ToLowerAscii(bs.boneName)) {
                b.meshElementId = bs.meshElementId;
                if (bs.hasLiveBody && b.bodyHandle != 0) {
                    world.SetBodyPositionOde(b.bodyHandle, bs.pos);
                    world.SetBodyRotationOde(b.bodyHandle, bs.rot);
                    world.SetBodyLinearVelOde(b.bodyHandle, bs.linVel);
                    world.SetBodyAngularVelOde(b.bodyHandle, bs.angVel);
                    world.SetBodyEnabled(b.bodyHandle, bs.enabled);
                }
                break;
            }
        }
    }
    return true;
}

} // namespace chrome::physics
