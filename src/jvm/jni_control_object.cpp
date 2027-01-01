#include "jvm/jni_bridge.h"

#include "core/diagnostics.h"
#include "jvm/jni_internal.h"

#include <jni.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

namespace chrome::jvm {

namespace {

// ============================================================================
// Vector & Transform helpers (RH Y-up, consistent with RE-007/RE-008/RE-024)
// SRC: JavaChromeEngine/ControlObject.java:97-541
// ============================================================================

inline float Vec3Dot(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline void Vec3Cross(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

inline float Vec3Length(const float v[3]) {
    return std::sqrt(Vec3Dot(v, v));
}

inline bool Vec3Normalize(float v[3]) {
    const float len = Vec3Length(v);
    if (len < 1e-6f) {
        return false;
    }
    const float inv = 1.0f / len;
    v[0] *= inv;
    v[1] *= inv;
    v[2] *= inv;
    return true;
}

void LocalVecToWorld(const RuntimeControlObject& co, const float local[3], float world[3]) {
    world[0] = co.basisRight[0] * local[0] + co.basisUp[0] * local[1] + co.basisForward[0] * local[2];
    world[1] = co.basisRight[1] * local[0] + co.basisUp[1] * local[1] + co.basisForward[1] * local[2];
    world[2] = co.basisRight[2] * local[0] + co.basisUp[2] * local[1] + co.basisForward[2] * local[2];
}

void LocalVecToWorldScaled(const RuntimeControlObject& co, const float local[3], float world[3]) {
    // SRC: ChromeEngine2.c:30918-30965 (FUN_1002a080/FUN_1002a0f0: world transform includes scale)
    const float sx = local[0] * co.scale[0];
    const float sy = local[1] * co.scale[1];
    const float sz = local[2] * co.scale[2];
    world[0] = co.basisRight[0] * sx + co.basisUp[0] * sy + co.basisForward[0] * sz;
    world[1] = co.basisRight[1] * sx + co.basisUp[1] * sy + co.basisForward[1] * sz;
    world[2] = co.basisRight[2] * sx + co.basisUp[2] * sy + co.basisForward[2] * sz;
}

void WorldVecToLocal(const RuntimeControlObject& co, const float world[3], float local[3]) {
    local[0] = Vec3Dot(world, co.basisRight);
    local[1] = Vec3Dot(world, co.basisUp);
    local[2] = Vec3Dot(world, co.basisForward);
}

void WorldVecToLocalScaled(const RuntimeControlObject& co, const float world[3], float local[3]) {
    // SRC: ChromeEngine2.c:30918-30965 (FUN_1002a080/FUN_1002a0f0: inverse world transform divides by scale)
    const float invSx = (std::fabs(co.scale[0]) > 1e-6f) ? (1.0f / co.scale[0]) : 1.0f;
    const float invSy = (std::fabs(co.scale[1]) > 1e-6f) ? (1.0f / co.scale[1]) : 1.0f;
    const float invSz = (std::fabs(co.scale[2]) > 1e-6f) ? (1.0f / co.scale[2]) : 1.0f;
    local[0] = Vec3Dot(world, co.basisRight) * invSx;
    local[1] = Vec3Dot(world, co.basisUp) * invSy;
    local[2] = Vec3Dot(world, co.basisForward) * invSz;
}

void UpdateWorldTransformRecursive(RuntimeJniBridge& b,
                                   RuntimeControlObject& co,
                                   int depth = 0,
                                   bool syncToOde = true) {
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080: worldMat = parentWorldMat * localMat — propagates rotation & scale),
    //      55414-55427 (FUN_10058dc0: recurse children, then if physicsType == 9 call FUN_100f8ab0)
    if (depth > 64) {
        return;
    }
    if (!co.hasLocalBasis && co.parentHandle == 0) {
        std::memcpy(co.localBasisRight, co.basisRight, sizeof(co.localBasisRight));
        std::memcpy(co.localBasisUp, co.basisUp, sizeof(co.localBasisUp));
        std::memcpy(co.localBasisForward, co.basisForward, sizeof(co.localBasisForward));
        co.hasLocalBasis = true;
    }
    if (co.parentHandle != 0) {
        if (auto* parent = b.FindControlObject(co.parentHandle)) {
            float parentElemMat[16]{};
            bool usedParentElem = false;
            if (co.attachedToParentElement >= 0) {
                if (auto* parentMesh = b.FindMeshObject(co.parentHandle)) {
                    usedParentElem = b.ComputeMeshElementWorldMatrix(*parentMesh, co.attachedToParentElement, parentElemMat);
                }
            }
            if (usedParentElem) {
                float pR[3] = {parentElemMat[0], parentElemMat[1], parentElemMat[2]};
                float pU[3] = {parentElemMat[4], parentElemMat[5], parentElemMat[6]};
                float pF[3] = {parentElemMat[8], parentElemMat[9], parentElemMat[10]};
                const float pSx = Vec3Length(pR);
                const float pSy = Vec3Length(pU);
                const float pSz = Vec3Length(pF);
                if (!Vec3Normalize(pR)) { pR[0] = 1.0f; pR[1] = 0.0f; pR[2] = 0.0f; }
                if (!Vec3Normalize(pU)) { pU[0] = 0.0f; pU[1] = 1.0f; pU[2] = 0.0f; }
                if (!Vec3Normalize(pF)) { pF[0] = 0.0f; pF[1] = 0.0f; pF[2] = 1.0f; }
                const float sx = (pSx > 1e-6f) ? pSx : 1.0f;
                const float sy = (pSy > 1e-6f) ? pSy : 1.0f;
                const float sz = (pSz > 1e-6f) ? pSz : 1.0f;
                co.worldPos[0] = parentElemMat[12] + pR[0] * (co.localPos[0] * sx) + pU[0] * (co.localPos[1] * sy) + pF[0] * (co.localPos[2] * sz);
                co.worldPos[1] = parentElemMat[13] + pR[1] * (co.localPos[0] * sx) + pU[1] * (co.localPos[1] * sy) + pF[1] * (co.localPos[2] * sz);
                co.worldPos[2] = parentElemMat[14] + pR[2] * (co.localPos[0] * sx) + pU[2] * (co.localPos[1] * sy) + pF[2] * (co.localPos[2] * sz);
                co.scale[0] = sx * co.localScale[0];
                co.scale[1] = sy * co.localScale[1];
                co.scale[2] = sz * co.localScale[2];
                if (co.hasLocalBasis) {
                    const auto mulBasis = [&](const float lb[3], float outB[3]) {
                        outB[0] = pR[0] * lb[0] + pU[0] * lb[1] + pF[0] * lb[2];
                        outB[1] = pR[1] * lb[0] + pU[1] * lb[1] + pF[1] * lb[2];
                        outB[2] = pR[2] * lb[0] + pU[2] * lb[1] + pF[2] * lb[2];
                        Vec3Normalize(outB);
                    };
                    mulBasis(co.localBasisRight, co.basisRight);
                    mulBasis(co.localBasisUp, co.basisUp);
                    mulBasis(co.localBasisForward, co.basisForward);
                }
            } else {
                float offsetWorld[3];
                LocalVecToWorldScaled(*parent, co.localPos, offsetWorld);
                co.worldPos[0] = parent->worldPos[0] + offsetWorld[0];
                co.worldPos[1] = parent->worldPos[1] + offsetWorld[1];
                co.worldPos[2] = parent->worldPos[2] + offsetWorld[2];
                co.scale[0] = parent->scale[0] * co.localScale[0];
                co.scale[1] = parent->scale[1] * co.localScale[1];
                co.scale[2] = parent->scale[2] * co.localScale[2];
                if (co.hasLocalBasis) {
                    LocalVecToWorld(*parent, co.localBasisRight, co.basisRight);
                    LocalVecToWorld(*parent, co.localBasisUp, co.basisUp);
                    LocalVecToWorld(*parent, co.localBasisForward, co.basisForward);
                    Vec3Normalize(co.basisRight);
                    Vec3Normalize(co.basisUp);
                    Vec3Normalize(co.basisForward);
                }
            }
        } else {
            std::memcpy(co.worldPos, co.localPos, sizeof(co.worldPos));
            std::memcpy(co.scale, co.localScale, sizeof(co.scale));
        }
    } else {
        std::memcpy(co.worldPos, co.localPos, sizeof(co.worldPos));
        std::memcpy(co.scale, co.localScale, sizeof(co.scale));
    }

    ++co.worldTransformRevision;
    b.SyncControlObjectCollision(co);
    // Keep active substep ellipsoid spatial grid synchronized across SetPosition / SetPositionWorld / Move / parent moves
    // SRC: ChromeEngine2.c:15050-15155 (FUN_1000a610 CObjectContainer 2D grid)
    if (auto* mod = b.ResolveOwnerModule(&co); mod && mod->ellipsoidGrid.valid) {
        float yOff = 92.5f;
        if (co.handleType == RuntimeHandleType::MeshObject) {
            const auto& mo = static_cast<const RuntimeMeshObject&>(co);
            if (mo.ellipsoid[0] > 0.0f && mo.ellipsoid[1] > 0.0f) {
                yOff = mo.ellipsoid[2];
            }
        }
        mod->ellipsoidGrid.UpdatePosition(co.handleId, co.worldPos[0], co.worldPos[1] + yOff, co.worldPos[2]);
    }

    for (uint32_t childH : co.childHandles) {
        if (auto* child = b.FindControlObject(childH)) {
            UpdateWorldTransformRecursive(b, *child, depth + 1, syncToOde);
        }
    }

    // SRC: ChromeEngine2.c:55423-55425 (FUN_10058dc0: if physicsType == 9 call CODEGravityWalk::OnObjectMatrixChanged)
    if (syncToOde && co.physicsType == 9) {
        b.SyncControlObjectToOde(co);
    }
}

void SyncLocalBasisFromWorld(RuntimeJniBridge& b, RuntimeControlObject& co) {
    // SRC: ChromeEngine2.c:30885-30916 (FUN_10029ff0: localBasis = Inv(parentWorldBasis) * worldBasis)
    if (co.parentHandle != 0) {
        if (auto* parent = b.FindControlObject(co.parentHandle)) {
            float pR[3] = {parent->basisRight[0], parent->basisRight[1], parent->basisRight[2]};
            float pU[3] = {parent->basisUp[0], parent->basisUp[1], parent->basisUp[2]};
            float pF[3] = {parent->basisForward[0], parent->basisForward[1], parent->basisForward[2]};
            if (co.attachedToParentElement >= 0) {
                if (auto* parentMesh = b.FindMeshObject(co.parentHandle)) {
                    float pMat[16]{};
                    if (b.ComputeMeshElementWorldMatrix(*parentMesh, co.attachedToParentElement, pMat)) {
                        pR[0] = pMat[0]; pR[1] = pMat[1]; pR[2] = pMat[2];
                        pU[0] = pMat[4]; pU[1] = pMat[5]; pU[2] = pMat[6];
                        pF[0] = pMat[8]; pF[1] = pMat[9]; pF[2] = pMat[10];
                        if (!Vec3Normalize(pR)) { pR[0] = 1.0f; pR[1] = 0.0f; pR[2] = 0.0f; }
                        if (!Vec3Normalize(pU)) { pU[0] = 0.0f; pU[1] = 1.0f; pU[2] = 0.0f; }
                        if (!Vec3Normalize(pF)) { pF[0] = 0.0f; pF[1] = 0.0f; pF[2] = 1.0f; }
                    }
                }
            }
            auto project = [&](const float wb[3], float outLb[3]) {
                outLb[0] = Vec3Dot(wb, pR);
                outLb[1] = Vec3Dot(wb, pU);
                outLb[2] = Vec3Dot(wb, pF);
                Vec3Normalize(outLb);
            };
            project(co.basisRight, co.localBasisRight);
            project(co.basisUp, co.localBasisUp);
            project(co.basisForward, co.localBasisForward);
            co.hasLocalBasis = true;
            return;
        }
    }
    std::memcpy(co.localBasisRight, co.basisRight, sizeof(co.localBasisRight));
    std::memcpy(co.localBasisUp, co.basisUp, sizeof(co.localBasisUp));
    std::memcpy(co.localBasisForward, co.basisForward, sizeof(co.localBasisForward));
    co.hasLocalBasis = true;
}

void SetBasisFromUpForward(RuntimeControlObject& co, const float upIn[3], const float fwdIn[3]) {
    // SRC: JavaChromeEngine/ControlObject.java:311-336 (RH Y-up orthonormal basis)
    float fwd[3] = {fwdIn[0], fwdIn[1], fwdIn[2]};
    if (!Vec3Normalize(fwd)) {
        fwd[0] = 0.0f; fwd[1] = 0.0f; fwd[2] = 1.0f;
    }
    float upHint[3] = {upIn[0], upIn[1], upIn[2]};
    if (!Vec3Normalize(upHint)) {
        upHint[0] = 0.0f; upHint[1] = 1.0f; upHint[2] = 0.0f;
    }

    float right[3];
    Vec3Cross(upHint, fwd, right);
    if (!Vec3Normalize(right)) {
        const float altUp[3] = {1.0f, 0.0f, 0.0f};
        Vec3Cross(altUp, fwd, right);
        if (!Vec3Normalize(right)) {
            right[0] = 1.0f; right[1] = 0.0f; right[2] = 0.0f;
        }
    }

    float up[3];
    Vec3Cross(fwd, right, up);
    Vec3Normalize(up);

    std::memcpy(co.basisRight, right, sizeof(right));
    std::memcpy(co.basisUp, up, sizeof(up));
    std::memcpy(co.basisForward, fwd, sizeof(fwd));
    if (co.parentHandle == 0) {
        std::memcpy(co.localBasisRight, right, sizeof(right));
        std::memcpy(co.localBasisUp, up, sizeof(up));
        std::memcpy(co.localBasisForward, fwd, sizeof(fwd));
        co.hasLocalBasis = true;
    }
}

void SetLocalBasisFromUpForward(RuntimeControlObject& co, const float upIn[3], const float fwdIn[3]) {
    // SRC: ChromeEngine2.c:272767-272815 (FUN_10203290), JavaChromeEngine/ControlObject.java:311-336
    float fwd[3] = {fwdIn[0], fwdIn[1], fwdIn[2]};
    if (!Vec3Normalize(fwd)) {
        fwd[0] = 0.0f; fwd[1] = 0.0f; fwd[2] = 1.0f;
    }
    float upHint[3] = {upIn[0], upIn[1], upIn[2]};
    if (!Vec3Normalize(upHint)) {
        upHint[0] = 0.0f; upHint[1] = 1.0f; upHint[2] = 0.0f;
    }
    float right[3];
    Vec3Cross(upHint, fwd, right);
    if (!Vec3Normalize(right)) {
        const float altUp[3] = {1.0f, 0.0f, 0.0f};
        Vec3Cross(altUp, fwd, right);
        if (!Vec3Normalize(right)) {
            right[0] = 1.0f; right[1] = 0.0f; right[2] = 0.0f;
        }
    }
    float up[3];
    Vec3Cross(fwd, right, up);
    Vec3Normalize(up);
    std::memcpy(co.localBasisRight, right, sizeof(right));
    std::memcpy(co.localBasisUp, up, sizeof(up));
    std::memcpy(co.localBasisForward, fwd, sizeof(fwd));
    co.hasLocalBasis = true;
    if (co.parentHandle == 0) {
        std::memcpy(co.basisRight, right, sizeof(right));
        std::memcpy(co.basisUp, up, sizeof(up));
        std::memcpy(co.basisForward, fwd, sizeof(fwd));
    }
}

void RotateVecAroundAxis(float v[3], const float axis[3], float cosA, float sinA) {
    // Rodrigues' rotation formula
    float cross[3];
    Vec3Cross(axis, v, cross);
    const float dot = Vec3Dot(axis, v);
    const float oneMinusCos = 1.0f - cosA;
    const float out[3] = {
        v[0] * cosA + cross[0] * sinA + axis[0] * dot * oneMinusCos,
        v[1] * cosA + cross[1] * sinA + axis[1] * dot * oneMinusCos,
        v[2] * cosA + cross[2] * sinA + axis[2] * dot * oneMinusCos,
    };
    std::memcpy(v, out, sizeof(out));
}

void DetachChildInternal(RuntimeJniBridge& b, RuntimeControlObject& parent, RuntimeControlObject& child, bool keepWorldPos, bool syncToOde = true) {
    auto& ch = parent.childHandles;
    ch.erase(std::remove(ch.begin(), ch.end(), child.handleId), ch.end());
    if (child.parentHandle == parent.handleId) {
        child.parentHandle = 0;
        child.attachedToParentElement = -1;
        child.attachedToElementName.clear();
        if (keepWorldPos) {
            std::memcpy(child.localPos, child.worldPos, sizeof(child.localPos));
            std::memcpy(child.localScale, child.scale, sizeof(child.localScale));
            std::memcpy(child.localBasisRight, child.basisRight, sizeof(child.localBasisRight));
            std::memcpy(child.localBasisUp, child.basisUp, sizeof(child.localBasisUp));
            std::memcpy(child.localBasisForward, child.basisForward, sizeof(child.localBasisForward));
            child.hasLocalBasis = true;
        } else {
            if (child.hasLocalBasis) {
                std::memcpy(child.basisRight, child.localBasisRight, sizeof(child.basisRight));
                std::memcpy(child.basisUp, child.localBasisUp, sizeof(child.basisUp));
                std::memcpy(child.basisForward, child.localBasisForward, sizeof(child.basisForward));
            }
        }
        UpdateWorldTransformRecursive(b, child, 0, syncToOde);
    }
}

void WorldPosToParentLocal(RuntimeJniBridge& b,
                           const RuntimeControlObject& co,
                           const float wpos[3],
                           float outLocalPos[3]) {
    // SRC: ChromeEngine2.c:30884-30916 (FUN_10029ff0: localMat = Inv(parentNode->worldMat) * worldMat),
    //      ChromeEngine2.c:55680-55705 (FUN_10059360: CControlObject::SetPosition)
    if (co.parentHandle == 0u) {
        std::memcpy(outLocalPos, wpos, sizeof(float) * 3u);
        return;
    }
    auto* parent = b.FindControlObject(co.parentHandle);
    if (!parent) {
        std::memcpy(outLocalPos, wpos, sizeof(float) * 3u);
        return;
    }
    if (co.attachedToParentElement >= 0) {
        if (auto* parentMesh = b.FindMeshObject(co.parentHandle)) {
            float pMat[16]{};
            if (b.ComputeMeshElementWorldMatrix(*parentMesh, co.attachedToParentElement, pMat)) {
                float pR[3] = {pMat[0], pMat[1], pMat[2]};
                float pU[3] = {pMat[4], pMat[5], pMat[6]};
                float pF[3] = {pMat[8], pMat[9], pMat[10]};
                const float pSx = Vec3Length(pR);
                const float pSy = Vec3Length(pU);
                const float pSz = Vec3Length(pF);
                if (!Vec3Normalize(pR)) { pR[0] = 1.0f; pR[1] = 0.0f; pR[2] = 0.0f; }
                if (!Vec3Normalize(pU)) { pU[0] = 0.0f; pU[1] = 1.0f; pU[2] = 0.0f; }
                if (!Vec3Normalize(pF)) { pF[0] = 0.0f; pF[1] = 0.0f; pF[2] = 1.0f; }
                const float sx = (pSx > 1e-6f) ? pSx : 1.0f;
                const float sy = (pSy > 1e-6f) ? pSy : 1.0f;
                const float sz = (pSz > 1e-6f) ? pSz : 1.0f;
                const float d[3] = {wpos[0] - pMat[12], wpos[1] - pMat[13], wpos[2] - pMat[14]};
                outLocalPos[0] = Vec3Dot(d, pR) / sx;
                outLocalPos[1] = Vec3Dot(d, pU) / sy;
                outLocalPos[2] = Vec3Dot(d, pF) / sz;
                return;
            }
        }
    }
    const float delta[3] = {
        wpos[0] - parent->worldPos[0],
        wpos[1] - parent->worldPos[1],
        wpos[2] - parent->worldPos[2],
    };
    WorldVecToLocalScaled(*parent, delta, outLocalPos);
}

void SetFlagRecursive(RuntimeJniBridge& b, RuntimeControlObject& co, uint32_t flag, int depth = 0) {
    // SRC: ChromeEngine2.c:57411-57423 (FUN_1005fa10: internal hierarchy flag propagation for 0x20000/0x800000)
    if (depth > 64) return;
    co.flags |= flag;
    ++co.worldTransformRevision;
    b.SyncControlObjectCollision(co);
    // Keep active substep ellipsoid spatial grid synchronized across SetPosition / SetPositionWorld / Move / parent moves
    // SRC: ChromeEngine2.c:15050-15155 (FUN_1000a610 CObjectContainer 2D grid)
    if (auto* mod = b.ResolveOwnerModule(&co); mod && mod->ellipsoidGrid.valid) {
        float yOff = 92.5f;
        if (co.handleType == RuntimeHandleType::MeshObject) {
            const auto& mo = static_cast<const RuntimeMeshObject&>(co);
            if (mo.ellipsoid[0] > 0.0f && mo.ellipsoid[1] > 0.0f) {
                yOff = mo.ellipsoid[2];
            }
        }
        mod->ellipsoidGrid.UpdatePosition(co.handleId, co.worldPos[0], co.worldPos[1] + yOff, co.worldPos[2]);
    }
    for (uint32_t childH : co.childHandles) {
        if (auto* child = b.FindControlObject(childH); child && !child->deletedInEngine) {
            SetFlagRecursive(b, *child, flag, depth + 1);
        }
    }
}

void ClearFlagRecursive(RuntimeJniBridge& b, RuntimeControlObject& co, uint32_t flag, int depth = 0) {
    // SRC: ChromeEngine2.c:57426-57442 (FUN_1005fa50: internal hierarchy flag clear for 0x800000 with 0x800 guard)
    if (depth > 64) return;
    uint32_t effMask = flag;
    if ((co.flags & 0x0800u) != 0u) {
        effMask &= ~0x00800000u;
    }
    co.flags &= ~effMask;
    ++co.worldTransformRevision;
    b.SyncControlObjectCollision(co);
    // Keep active substep ellipsoid spatial grid synchronized across SetPosition / SetPositionWorld / Move / parent moves
    // SRC: ChromeEngine2.c:15050-15155 (FUN_1000a610 CObjectContainer 2D grid)
    if (auto* mod = b.ResolveOwnerModule(&co); mod && mod->ellipsoidGrid.valid) {
        float yOff = 92.5f;
        if (co.handleType == RuntimeHandleType::MeshObject) {
            const auto& mo = static_cast<const RuntimeMeshObject&>(co);
            if (mo.ellipsoid[0] > 0.0f && mo.ellipsoid[1] > 0.0f) {
                yOff = mo.ellipsoid[2];
            }
        }
        mod->ellipsoidGrid.UpdatePosition(co.handleId, co.worldPos[0], co.worldPos[1] + yOff, co.worldPos[2]);
    }
    for (uint32_t childH : co.childHandles) {
        if (auto* child = b.FindControlObject(childH); child && !child->deletedInEngine) {
            ClearFlagRecursive(b, *child, flag, depth + 1);
        }
    }
}

void AttachChildInternal(RuntimeJniBridge& b, RuntimeControlObject& parent, RuntimeControlObject& child, bool keepWorldPos, bool syncToOde = true) {
    // SRC: ChromeEngine2.c:30885-30946 (FUN_10029ff0/FUN_1002a080: propagate rotation & scale from parent to child),
    //      ChromeEngine2.c:57446-57461 (FUN_1005fab0: propagate 0x20000 if parent&0x20080, 0x800000 if parent&0x800800)
    if (parent.handleId == child.handleId) {
        return;
    }
    // Prevent parent-child cycles (child cannot be attached to one of its own descendants)
    uint32_t walk = parent.parentHandle;
    for (int guard = 0; walk != 0u && guard < 64; ++guard) {
        if (walk == child.handleId) {
            return;
        }
        const auto* anc = b.FindControlObject(walk);
        walk = anc ? anc->parentHandle : 0u;
    }
    if (child.parentHandle != 0 && child.parentHandle != parent.handleId) {
        if (auto* oldParent = b.FindControlObject(child.parentHandle)) {
            DetachChildInternal(b, *oldParent, child, keepWorldPos, syncToOde);
        }
    }
    child.parentHandle = parent.handleId;
    child.attachedToParentElement = -1;
    child.attachedToElementName.clear();
    if (std::find(parent.childHandles.begin(), parent.childHandles.end(), child.handleId) == parent.childHandles.end()) {
        parent.childHandles.push_back(child.handleId);
    }
    if (keepWorldPos) {
        const float delta[3] = {
            child.worldPos[0] - parent.worldPos[0],
            child.worldPos[1] - parent.worldPos[1],
            child.worldPos[2] - parent.worldPos[2],
        };
        WorldVecToLocalScaled(parent, delta, child.localPos);
        for (int i = 0; i < 3; ++i) {
            child.localScale[i] = (std::fabs(parent.scale[i]) > 1e-6f) ? (child.scale[i] / parent.scale[i]) : child.scale[i];
        }
        SyncLocalBasisFromWorld(b, child);
    } else {
        if (!child.hasLocalBasis) {
            std::memcpy(child.localBasisRight, child.basisRight, sizeof(child.localBasisRight));
            std::memcpy(child.localBasisUp, child.basisUp, sizeof(child.localBasisUp));
            std::memcpy(child.localBasisForward, child.basisForward, sizeof(child.localBasisForward));
            child.hasLocalBasis = true;
        }
    }
    if ((parent.flags & 0x20080u) != 0u) {
        SetFlagRecursive(b, child, 0x20000u);
    }
    if ((parent.flags & 0x800800u) != 0u) {
        SetFlagRecursive(b, child, 0x800000u);
    }
    UpdateWorldTransformRecursive(b, child, 0, syncToOde);
}

RuntimeControlObject* ResolveThisCO(jobject thiz, RuntimeJniBridge*& outBridge) {
    outBridge = RuntimeJniBridge::ActiveInstance();
    if (!outBridge || !thiz) {
        return nullptr;
    }
    return outBridge->FindControlObject(outBridge->ReadThisIdFromJava(thiz));
}

// ============================================================================
// ControlObject Group A: Flags, Grid, Transform 3D, Hierarchy
// SRC: JavaChromeEngine/ControlObject.java:14-748 (RE-024 section 4.3)
// ============================================================================

void JNICALL JniCoSetFlags(JNIEnv*, jobject thiz, jint flags) {
    // SRC: ChromeEngine2.c:57416 (vtable+0x68 CControlObject::SetFlags — non-recursive on this object only)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->flags = static_cast<uint32_t>(flags);
        b->SyncControlObjectCollision(*co);
    }
}

void JNICALL JniCoSetFlag(JNIEnv*, jobject thiz, jint flag) {
    // SRC: ChromeEngine2.c:57411-57461 (FUN_1005fa10 is internal AttachChild/auto-attach propagation for 0x20000/0x800000 only),
    //      JavaChromeGame/NewAI/NewAI.java:740-776 (AITrace pairs obj.GetFlags()/obj.ClearFlag(_BLOCK_TRACE)/obj.SetFlags(old) — non-recursive)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->flags |= static_cast<uint32_t>(flag);
        b->SyncControlObjectCollision(*co);
    }
}
void JNICALL JniCoClearFlag(JNIEnv*, jobject thiz, jint flag) {
    // SRC: ChromeEngine2.c:57426-57442 (FUN_1005fa50 is internal auto-attach clear for 0x800000 only; 0x800 guards 0x800000),
    //      JavaChromeGame/NewAI/NewAI.java:740-776 (AITrace calls obj.ClearFlag(_BLOCK_TRACE) then obj.SetFlags(old) — must NOT strip child flags)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        uint32_t effMask = static_cast<uint32_t>(flag);
        if ((co->flags & 0x0800u) != 0u) {
            effMask &= ~0x00800000u;
        }
        co->flags &= ~effMask;
        b->SyncControlObjectCollision(*co);
    }
}
jint JNICALL JniCoGetFlags(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return static_cast<jint>(co->flags);
    return 0;
}
jboolean JNICALL JniCoIsSetFlag(JNIEnv*, jobject thiz, jint flag) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return ((co->flags & static_cast<uint32_t>(flag)) != 0u) ? JNI_TRUE : JNI_FALSE;
    return JNI_FALSE;
}
jboolean JNICALL JniCoIsClearFlag(JNIEnv*, jobject thiz, jint flag) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return ((co->flags & static_cast<uint32_t>(flag)) == 0u) ? JNI_TRUE : JNI_FALSE;
    return JNI_TRUE;
}

jboolean JNICALL JniCoIsGridIndependent(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->gridIndependent ? JNI_TRUE : JNI_FALSE;
    return JNI_FALSE;
}
void JNICALL JniCoOutOfGridObject(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->gridIndependent = true;
}
void JNICALL JniCoActivateOnModuleGridIndependent(JNIEnv*, jobject thiz) {
    // SRC: code.pak (ControlObject.Appear calls ActivateOnModuleGridIndependent when bDisappearGridIndependent),
    //      ChromeEngine2.c:56386-56400 (FUN_1005a1e0)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->gridIndependent = true;
        co->activeOnModule = true;
        b->SyncControlObjectCollision(*co);
    }
}
void JNICALL JniCoDeactivateOnModuleGridIndependent(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:56386-56400 (FUN_1005a1e0)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->gridIndependent = false;
        co->activeOnModule = false;
        b->SyncControlObjectCollision(*co);
    }
}

void JNICALL JniCoSetPosition(JNIEnv*, jobject thiz, jobject vecObj) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && vecObj && b->ReadJavaVector(vecObj, co->localPos)) {
        UpdateWorldTransformRecursive(*b, *co);
    }
}
void JNICALL JniCoSetPositionWorld(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: ChromeEngine2.c:55680-55705 (FUN_10059360 -> FUN_10059120), 30884-30916 (FUN_10029ff0: local = Inv(parentNode->worldMat) * worldMat)
    RuntimeJniBridge* b = nullptr;
    float wpos[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vecObj && b->ReadJavaVector(vecObj, wpos)) {
        std::memcpy(co->worldPos, wpos, sizeof(wpos));
        WorldPosToParentLocal(*b, *co, wpos, co->localPos);
        UpdateWorldTransformRecursive(*b, *co);
    }
}
void JNICALL JniCoMove(JNIEnv*, jobject thiz, jobject vecObj) {
    RuntimeJniBridge* b = nullptr;
    float delta[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vecObj && b->ReadJavaVector(vecObj, delta)) {
        co->localPos[0] += delta[0];
        co->localPos[1] += delta[1];
        co->localPos[2] += delta[2];
        UpdateWorldTransformRecursive(*b, *co);
    }
}

jobject JNICALL JniCoGetPosition0(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        return static_cast<jobject>(b->CreateJavaVector(co->worldPos[0], co->worldPos[1], co->worldPos[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
void JNICALL JniCoGetPosition1(JNIEnv*, jobject thiz, jobject outVec) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && outVec) {
        b->WriteJavaVector(outVec, co->worldPos);
    }
}
jobject JNICALL JniCoGetLocalPosition0(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        return static_cast<jobject>(b->CreateJavaVector(co->localPos[0], co->localPos[1], co->localPos[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
void JNICALL JniCoGetLocalPosition1(JNIEnv*, jobject thiz, jobject outVec) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && outVec) {
        b->WriteJavaVector(outVec, co->localPos);
    }
}

void JNICALL JniCoSetScale(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: ChromeEngine2.c:55624-55649 (FUN_10059240: local = local * Scale(sx, sy, sz))
    RuntimeJniBridge* b = nullptr;
    float s[3] = {1.0f, 1.0f, 1.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && vecObj && b->ReadJavaVector(vecObj, s)) {
        co->localScale[0] *= s[0];
        co->localScale[1] *= s[1];
        co->localScale[2] *= s[2];
        UpdateWorldTransformRecursive(*b, *co);
    }
}
jobject JNICALL JniCoGetScale(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        return static_cast<jobject>(b->CreateJavaVector(co->scale[0], co->scale[1], co->scale[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(1.0f, 1.0f, 1.0f)) : nullptr;
}

jobject JNICALL JniCoGetForward0(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        return static_cast<jobject>(b->CreateJavaVector(co->basisForward[0], co->basisForward[1], co->basisForward[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 1.0f)) : nullptr;
}
void JNICALL JniCoGetForward1(JNIEnv*, jobject thiz, jobject outVec) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && outVec) b->WriteJavaVector(outVec, co->basisForward);
}
jobject JNICALL JniCoGetRight0(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        return static_cast<jobject>(b->CreateJavaVector(co->basisRight[0], co->basisRight[1], co->basisRight[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(1.0f, 0.0f, 0.0f)) : nullptr;
}
void JNICALL JniCoGetRight1(JNIEnv*, jobject thiz, jobject outVec) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && outVec) b->WriteJavaVector(outVec, co->basisRight);
}
jobject JNICALL JniCoGetUp0(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        return static_cast<jobject>(b->CreateJavaVector(co->basisUp[0], co->basisUp[1], co->basisUp[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 1.0f, 0.0f)) : nullptr;
}
void JNICALL JniCoGetUp1(JNIEnv*, jobject thiz, jobject outVec) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && outVec) b->WriteJavaVector(outVec, co->basisUp);
}

void JNICALL JniCoSetDir(JNIEnv*, jobject thiz, jobject dirVec) {
    // SRC: ChromeEngine2.c:272767-272815 (FUN_10203290), 30885-30946 (FUN_10029ff0/FUN_1002a080)
    RuntimeJniBridge* b = nullptr;
    float dir[3];
    if (auto* co = ResolveThisCO(thiz, b); co && dirVec && b->ReadJavaVector(dirVec, dir)) {
        const float worldUp[3] = {0.0f, 1.0f, 0.0f};
        SetBasisFromUpForward(*co, worldUp, dir);
        SyncLocalBasisFromWorld(*b, *co);
        UpdateWorldTransformRecursive(*b, *co);
    }
}
void JNICALL JniCoSetDirLocal(JNIEnv*, jobject thiz, jobject dirVec) {
    // SRC: ChromeEngine2.c:272767-272815 (FUN_10203290), 30918-30946 (FUN_1002a080)
    RuntimeJniBridge* b = nullptr;
    float dir[3];
    if (auto* co = ResolveThisCO(thiz, b); co && dirVec && b->ReadJavaVector(dirVec, dir)) {
        const float localUp[3] = {0.0f, 1.0f, 0.0f};
        SetLocalBasisFromUpForward(*co, localUp, dir);
        UpdateWorldTransformRecursive(*b, *co);
    }
}
void JNICALL JniCoFromUpForwardPos(JNIEnv*, jobject thiz, jobject upVec, jobject fwdVec, jobject posVec) {
    // SRC: ChromeEngine2.c:30885-30946 (FUN_10029ff0: localMat = Inv(parentWorld) * worldMat, FUN_1002a080: worldMat = parentWorld * localMat),
    //      JavaChromeGame/NewAI/AIHuman/NewAIHuman.java:344-348 (PlaceWeapons passes world GetElementPos/Up/Forward)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        float up[3] = {0.0f, 1.0f, 0.0f};
        float fwd[3] = {0.0f, 0.0f, 1.0f};
        float worldPos[3] = {co->worldPos[0], co->worldPos[1], co->worldPos[2]};
        if (upVec) b->ReadJavaVector(upVec, up);
        if (fwdVec) b->ReadJavaVector(fwdVec, fwd);
        if (posVec) b->ReadJavaVector(posVec, worldPos);
        SetBasisFromUpForward(*co, up, fwd);

        if (co->parentHandle != 0) {
            if (auto* parent = b->FindControlObject(co->parentHandle)) {
                float pMat[16]{};
                bool usedElem = false;
                if (co->attachedToParentElement >= 0) {
                    if (auto* parentMesh = b->FindMeshObject(co->parentHandle)) {
                        usedElem = b->ComputeMeshElementWorldMatrix(*parentMesh, co->attachedToParentElement, pMat);
                    }
                }
                if (usedElem) {
                    float pR[3] = {pMat[0], pMat[1], pMat[2]};
                    float pU[3] = {pMat[4], pMat[5], pMat[6]};
                    float pF[3] = {pMat[8], pMat[9], pMat[10]};
                    if (!Vec3Normalize(pR)) { pR[0] = 1.0f; pR[1] = 0.0f; pR[2] = 0.0f; }
                    if (!Vec3Normalize(pU)) { pU[0] = 0.0f; pU[1] = 1.0f; pU[2] = 0.0f; }
                    if (!Vec3Normalize(pF)) { pF[0] = 0.0f; pF[1] = 0.0f; pF[2] = 1.0f; }
                    const float d[3] = {worldPos[0] - pMat[12], worldPos[1] - pMat[13], worldPos[2] - pMat[14]};
                    co->localPos[0] = d[0] * pR[0] + d[1] * pR[1] + d[2] * pR[2];
                    co->localPos[1] = d[0] * pU[0] + d[1] * pU[1] + d[2] * pU[2];
                    co->localPos[2] = d[0] * pF[0] + d[1] * pF[1] + d[2] * pF[2];
                    auto projectBasis = [&](const float wb[3], float outLb[3]) {
                        outLb[0] = wb[0] * pR[0] + wb[1] * pR[1] + wb[2] * pR[2];
                        outLb[1] = wb[0] * pU[0] + wb[1] * pU[1] + wb[2] * pU[2];
                        outLb[2] = wb[0] * pF[0] + wb[1] * pF[1] + wb[2] * pF[2];
                    };
                    projectBasis(co->basisRight, co->localBasisRight);
                    projectBasis(co->basisUp, co->localBasisUp);
                    projectBasis(co->basisForward, co->localBasisForward);
                    co->hasLocalBasis = true;
                } else {
                    const float d[3] = {worldPos[0] - parent->worldPos[0],
                                        worldPos[1] - parent->worldPos[1],
                                        worldPos[2] - parent->worldPos[2]};
                    WorldVecToLocalScaled(*parent, d, co->localPos);
                    SyncLocalBasisFromWorld(*b, *co);
                }
            } else {
                std::memcpy(co->localPos, worldPos, sizeof(worldPos));
            }
        } else {
            std::memcpy(co->localPos, worldPos, sizeof(worldPos));
        }
        UpdateWorldTransformRecursive(*b, *co);
    }
}

void JNICALL JniCoRotateLocal(JNIEnv*, jobject thiz, jobject axisVec, jfloat angle) {
    // SRC: ChromeEngine2.c:57087-57116 (FUN_1005bbe0: M_local = M_local * R_axis_deg),
    //      code.pak Player.SetHandsPos (RotateLocal(Vector(1,0,0), pitchRad * RAD2DEG) — local axis, angle in degrees)
    RuntimeJniBridge* b = nullptr;
    float localAxis[3];
    if (auto* co = ResolveThisCO(thiz, b); co && axisVec && b->ReadJavaVector(axisVec, localAxis)) {
        if (!Vec3Normalize(localAxis)) return;
        if (!co->hasLocalBasis) {
            SyncLocalBasisFromWorld(*b, *co);
        }
        // Transform localAxis from object-local space into parent-local space via co->localBasis
        float parentSpaceAxis[3] = {
            co->localBasisRight[0] * localAxis[0] + co->localBasisUp[0] * localAxis[1] + co->localBasisForward[0] * localAxis[2],
            co->localBasisRight[1] * localAxis[0] + co->localBasisUp[1] * localAxis[1] + co->localBasisForward[1] * localAxis[2],
            co->localBasisRight[2] * localAxis[0] + co->localBasisUp[2] * localAxis[1] + co->localBasisForward[2] * localAxis[2],
        };
        if (!Vec3Normalize(parentSpaceAxis)) return;
        constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
        const float angleRad = angle * kDegToRad;
        const float c = std::cos(angleRad);
        const float s = std::sin(angleRad);
        RotateVecAroundAxis(co->localBasisRight, parentSpaceAxis, c, s);
        RotateVecAroundAxis(co->localBasisUp, parentSpaceAxis, c, s);
        RotateVecAroundAxis(co->localBasisForward, parentSpaceAxis, c, s);
        if (co->parentHandle == 0) {
            std::memcpy(co->basisRight, co->localBasisRight, sizeof(co->basisRight));
            std::memcpy(co->basisUp, co->localBasisUp, sizeof(co->basisUp));
            std::memcpy(co->basisForward, co->localBasisForward, sizeof(co->basisForward));
        }
        UpdateWorldTransformRecursive(*b, *co);
    }
}
void JNICALL JniCoFlipYLocal(JNIEnv*, jobject, jboolean) {
    // SRC: JavaChromeEngine/ControlObject.java:122-132 (TODO(RE): verify exact matrix flip in ChromeEngine2.c)
    CHROME_STUB("ControlObject::FlipYLocal");
}
void JNICALL JniCoAlignToGround(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:115300-115350 (FUN_100fa760 ALIGN_TO_GROUND), JavaChromeEngine/ControlObject.java:703
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        float up[3] = {0.0f, 1.0f, 0.0f};
        if (auto* mod = b->ResolveOwnerModule(co); mod && mod->terrainSampler.IsValid()) {
            const float h = mod->terrainSampler.SampleHeight(co->worldPos[0], co->worldPos[2]);
            if (std::isfinite(h)) {
                co->worldPos[1] = h;
                if (co->parentHandle == 0u) {
                    co->localPos[1] = h;
                }
            }
            const chrome::scene::Vec3 tn = mod->terrainSampler.SampleNormal(co->worldPos[0], co->worldPos[2]);
            up[0] = tn.x;
            up[1] = tn.y;
            up[2] = tn.z;
        }
        const float fwd[3] = {co->basisForward[0], co->basisForward[1], co->basisForward[2]};
        SetBasisFromUpForward(*co, up, fwd);
        UpdateWorldTransformRecursive(*b, *co);
        b->SyncControlObjectCollision(*co);
    }
}

jobject JNICALL JniCoVectorLocalToWorld(JNIEnv*, jobject thiz, jobject vObj) {
    // SRC: ChromeEngine2.c:30918-30965 (FUN_1002a080/FUN_1002a0f0: includes scale)
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        float out[3];
        LocalVecToWorldScaled(*co, v, out);
        return static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
jobject JNICALL JniCoVectorWorldToLocal(JNIEnv*, jobject thiz, jobject vObj) {
    // SRC: ChromeEngine2.c:30918-30965 (FUN_1002a080/FUN_1002a0f0: includes scale)
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        float out[3];
        WorldVecToLocalScaled(*co, v, out);
        return static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
jobject JNICALL JniCoPointLocalToWorld(JNIEnv*, jobject thiz, jobject pObj) {
    // SRC: ChromeEngine2.c:30918-30965 (FUN_1002a080/FUN_1002a0f0: includes scale)
    RuntimeJniBridge* b = nullptr;
    float p[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && pObj && b->ReadJavaVector(pObj, p)) {
        float out[3];
        LocalVecToWorldScaled(*co, p, out);
        return static_cast<jobject>(b->CreateJavaVector(
            co->worldPos[0] + out[0], co->worldPos[1] + out[1], co->worldPos[2] + out[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
jobject JNICALL JniCoPointWorldToLocal(JNIEnv*, jobject thiz, jobject pObj) {
    // SRC: ChromeEngine2.c:30918-30965 (FUN_1002a080/FUN_1002a0f0: includes scale)
    RuntimeJniBridge* b = nullptr;
    float p[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && pObj && b->ReadJavaVector(pObj, p)) {
        const float delta[3] = {
            p[0] - co->worldPos[0], p[1] - co->worldPos[1], p[2] - co->worldPos[2]
        };
        float out[3];
        WorldVecToLocalScaled(*co, delta, out);
        return static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}

jfloat JNICALL JniCoGetDistance2ToObj(JNIEnv*, jobject thiz, jobject otherObj) {
    RuntimeJniBridge* b = nullptr;
    auto* co = ResolveThisCO(thiz, b);
    if (!co || !otherObj) return 0.0f;
    auto* other = b->FindControlObject(b->ReadThisIdFromJava(otherObj));
    if (!other) return 0.0f;
    const float dx = co->worldPos[0] - other->worldPos[0];
    const float dy = co->worldPos[1] - other->worldPos[1];
    const float dz = co->worldPos[2] - other->worldPos[2];
    return dx * dx + dy * dy + dz * dz;
}
jfloat JNICALL JniCoGetDistanceToObj(JNIEnv* env, jobject thiz, jobject otherObj) {
    return std::sqrt(JniCoGetDistance2ToObj(env, thiz, otherObj));
}
jfloat JNICALL JniCoGetDistance2ToVec(JNIEnv*, jobject thiz, jobject vecObj) {
    RuntimeJniBridge* b = nullptr;
    auto* co = ResolveThisCO(thiz, b);
    float p[3];
    if (!co || !vecObj || !b->ReadJavaVector(vecObj, p)) return 0.0f;
    const float dx = co->worldPos[0] - p[0];
    const float dy = co->worldPos[1] - p[1];
    const float dz = co->worldPos[2] - p[2];
    return dx * dx + dy * dy + dz * dz;
}
jfloat JNICALL JniCoGetDistanceToVec(JNIEnv* env, jobject thiz, jobject vecObj) {
    return std::sqrt(JniCoGetDistance2ToVec(env, thiz, vecObj));
}

void JNICALL JniCoAttachChild(JNIEnv*, jobject thiz, jobject childObj) {
    RuntimeJniBridge* b = nullptr;
    auto* parent = ResolveThisCO(thiz, b);
    if (!parent || !childObj) return;
    if (auto* child = b->FindControlObject(b->ReadThisIdFromJava(childObj))) {
        AttachChildInternal(*b, *parent, *child, false);
    }
}
void JNICALL JniCoAttachChildKeepWorld(JNIEnv*, jobject thiz, jobject childObj) {
    RuntimeJniBridge* b = nullptr;
    auto* parent = ResolveThisCO(thiz, b);
    if (!parent || !childObj) return;
    if (auto* child = b->FindControlObject(b->ReadThisIdFromJava(childObj))) {
        AttachChildInternal(*b, *parent, *child, true);
    }
}
void JNICALL JniCoDetachChild(JNIEnv*, jobject thiz, jobject childObj) {
    RuntimeJniBridge* b = nullptr;
    auto* parent = ResolveThisCO(thiz, b);
    if (!parent || !childObj) return;
    if (auto* child = b->FindControlObject(b->ReadThisIdFromJava(childObj))) {
        DetachChildInternal(*b, *parent, *child, false);
    }
}
void JNICALL JniCoAttachAsChildTo(JNIEnv*, jobject thiz, jobject parentObj) {
    RuntimeJniBridge* b = nullptr;
    auto* child = ResolveThisCO(thiz, b);
    if (!child || !parentObj) return;
    if (auto* parent = b->FindControlObject(b->ReadThisIdFromJava(parentObj))) {
        AttachChildInternal(*b, *parent, *child, false);
    }
}
void JNICALL JniCoAttachAsChildToKeepWorld(JNIEnv*, jobject thiz, jobject parentObj) {
    RuntimeJniBridge* b = nullptr;
    auto* child = ResolveThisCO(thiz, b);
    if (!child || !parentObj) return;
    if (auto* parent = b->FindControlObject(b->ReadThisIdFromJava(parentObj))) {
        AttachChildInternal(*b, *parent, *child, true);
    }
}
void JNICALL JniCoDetachFromParent(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* child = ResolveThisCO(thiz, b);
    if (!child || child->parentHandle == 0) return;
    if (auto* parent = b->FindControlObject(child->parentHandle)) {
        DetachChildInternal(*b, *parent, *child, false);
    }
}
void JNICALL JniCoDetachFromParentKeepWorld(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* child = ResolveThisCO(thiz, b);
    if (!child || child->parentHandle == 0) return;
    if (auto* parent = b->FindControlObject(child->parentHandle)) {
        DetachChildInternal(*b, *parent, *child, true);
    }
}
void JNICALL JniCoDeleteAllChildren(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* parent = ResolveThisCO(thiz, b);
    if (!parent) return;
    const std::vector<uint32_t> children = parent->childHandles;
    for (uint32_t childH : children) {
        b->DestroyJavaObject(childH);
    }
    parent->childHandles.clear();
}
jobject JNICALL JniCoGetParent(JNIEnv* env, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* co = ResolveThisCO(thiz, b);
    if (!co || co->parentHandle == 0) return nullptr;
    jobject globalRef = static_cast<jobject>(b->GetJavaObjectRef(co->parentHandle));
    return globalRef ? env->NewLocalRef(globalRef) : nullptr;
}
jobjectArray JNICALL JniCoGetChildren(JNIEnv* env, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* co = ResolveThisCO(thiz, b);
    if (!b || !b->ControlObjectClassRef()) return nullptr;
    jclass coCls = static_cast<jclass>(b->ControlObjectClassRef());
    if (!co) return env->NewObjectArray(0, coCls, nullptr);

    std::vector<jobject> refs;
    refs.reserve(co->childHandles.size());
    for (uint32_t childH : co->childHandles) {
        if (void* gRef = b->GetJavaObjectRef(childH)) {
            refs.push_back(static_cast<jobject>(gRef));
        }
    }
    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(refs.size()), coCls, nullptr);
    for (size_t i = 0; i < refs.size(); ++i) {
        env->SetObjectArrayElement(arr, static_cast<jsize>(i), refs[i]);
    }
    return arr;
}

// ============================================================================
// ControlObject Group B: Basic physics, speed, collision & visibility state
// SRC: JavaChromeEngine/ControlObject.java:48-428, 891-921, 1139-1177 (RE-024)
// ============================================================================

void JNICALL JniCoSetPhysicsType(JNIEnv*, jobject thiz, jint v) {
    // SRC: ChromeEngine2.c:56465 (vtable+0xd0 SetPhysicsType), 112687 (FUN_100f5d00: _GRAVITYWALK maxFallSpeed=-1e30f),
    //      113375 (FUN_100f6e90: _FALL maxFallSpeed=-1000.0f)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->physicsType = v;
        co->physicsActive = (v != 0);
        if (v == 4) {
            co->maxFallSpeed[1] = -1000.0f;
        } else if (v == 5 || v == 9) {
            // SRC: ChromeEngine2.c:112687 (FUN_100f5d00), 113469 (FUN_100f7550: +0x58=0xf149f2ca=-1e30f)
            co->maxFallSpeed[1] = -1e30f;
        }
        b->SetupControlObjectOdePhysics(*co, v);
    }
}
jint JNICALL JniCoGetPhysicsType(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->physicsType;
    return 0;
}
void JNICALL JniCoSetPhysicsActiveB(JNIEnv*, jobject thiz, jboolean v) {
    // SRC: ChromeEngine2.c:56549-56569 (FUN_1005a9f0: updates +0x1ec & CODEGravityWalk DisableUntilInputImpulse/EnableAfterInputImpulse)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        b->SetControlObjectPhysicsActiveInternal(*co, v == JNI_TRUE);
    }
}
void JNICALL JniCoSetPhysicsActiveF(JNIEnv*, jobject thiz, jfloat v) {
    // SRC: ChromeEngine2.c:56573-56580 (FUN_1005aa50: sets +0x1f8 = time and +0x1ec = 1 unconditionally when physics exists)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (co->physicsType != 0) {
            co->physicsLastUpdateTime = v;
            co->physicsActive = true;
            if (co->physicsType == 9) {
                if (auto* mod = b->ResolveOwnerModule(co); mod && mod->odeWorld) {
                    if (auto* gw = mod->odeWorld->FindGravityWalkForObject(co->handleId)) {
                        gw->SetControlObjectPhysicsActive(true);
                    }
                }
            }
        }
    }
}
jboolean JNICALL JniCoGetPhysicsActive(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->physicsActive ? JNI_TRUE : JNI_FALSE;
    return JNI_FALSE;
}
void JNICALL JniCoSetMass(JNIEnv*, jobject thiz, jfloat v) {
    // SRC: ChromeEngine2.c:114596-114626 (FUN_100f9fd0: CODEGravityWalk scales gravity by co->mass / 115.0f)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->mass = v;
        if (co->physicsType == 9) {
            if (auto* mod = b->ResolveOwnerModule(co); mod && mod->odeWorld) {
                if (auto* gw = mod->odeWorld->FindGravityWalkForObject(co->handleId)) {
                    gw->SetControlObjectMass(v);
                }
            }
        }
    }
}
jfloat JNICALL JniCoGetMass(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->mass;
    return 1.0f;
}
void JNICALL JniCoSetPhysicsEnv(JNIEnv*, jobject thiz, jint v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->physicsEnv = v;
}
jint JNICALL JniCoGetPhysicsEnv(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->physicsEnv;
    return 0;
}
jfloat JNICALL JniCoGetPhysicsLastUpdateTime(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->physicsLastUpdateTime;
    return 0.0f;
}
void JNICALL JniCoSetPhysicsLastUpdateTime(JNIEnv*, jobject thiz, jfloat v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->physicsLastUpdateTime = v;
}

void JNICALL JniCoSetSpeed(JNIEnv*, jobject thiz, jobject vObj, jboolean useWalkDestSpeed) {
    // SRC: ChromeEngine2.c:55951 (FUN_10059860), 55983-56028 (FUN_10059910)
    RuntimeJniBridge* b = nullptr;
    float vel[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, vel)) {
        float loc[3];
        WorldVecToLocal(*co, vel, loc);
        std::memcpy(co->walkDestSpeed, loc, sizeof(loc));
        const bool isGravityWalk = (co->physicsType == 5 || co->physicsType == 9);
        if (!(isGravityWalk && co->walkAccel != 0.0f && useWalkDestSpeed == JNI_TRUE)) {
            std::memcpy(co->speed, vel, sizeof(vel));
        }
    }
}
void JNICALL JniCoSetSpeedDir(JNIEnv*, jobject thiz, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float dir[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, dir) && Vec3Normalize(dir)) {
        const float mag = Vec3Length(co->speed);
        co->speed[0] = dir[0] * mag; co->speed[1] = dir[1] * mag; co->speed[2] = dir[2] * mag;
    }
}
void JNICALL JniCoSetSpeedValue(JNIEnv*, jobject thiz, jfloat val, jboolean useWalkDestSpeed) {
    // SRC: ChromeEngine2.c:55983-56028 (FUN_10059910)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        float dir[3] = {co->speed[0], co->speed[1], co->speed[2]};
        if (!Vec3Normalize(dir)) {
            std::memcpy(dir, co->basisForward, sizeof(dir));
        }
        const float vel[3] = {dir[0] * val, dir[1] * val, dir[2] * val};
        float loc[3];
        WorldVecToLocal(*co, vel, loc);
        std::memcpy(co->walkDestSpeed, loc, sizeof(loc));
        const bool isGravityWalk = (co->physicsType == 5 || co->physicsType == 9);
        if (!(isGravityWalk && co->walkAccel != 0.0f && useWalkDestSpeed == JNI_TRUE)) {
            std::memcpy(co->speed, vel, sizeof(vel));
        }
    }
}
void JNICALL JniCoSetLocalSpeed(JNIEnv*, jobject thiz, jobject vObj, jboolean useWalkDestSpeed) {
    // SRC: ChromeEngine2.c:55983-56028 (FUN_10059910), code.pak Player.UpdateSpeed
    RuntimeJniBridge* b = nullptr;
    float loc[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, loc)) {
        std::memcpy(co->walkDestSpeed, loc, sizeof(loc));
        const bool isGravityWalk = (co->physicsType == 5 || co->physicsType == 9);
        if (!(isGravityWalk && co->walkAccel != 0.0f && useWalkDestSpeed == JNI_TRUE)) {
            LocalVecToWorld(*co, loc, co->speed);
        }
    }
}
void JNICALL JniCoSetWalkAccel(JNIEnv*, jobject thiz, jfloat v) {
    // SRC: ChromeEngine2.c:55992 (+0x18c), 113230 (FUN_100f6c10)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->walkAccel = v;
}
jfloat JNICALL JniCoGetWalkAccel(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:55992 (+0x18c)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->walkAccel;
    return 0.0f;
}
void JNICALL JniCoSetWalkDestSpeed(JNIEnv*, jobject thiz, jobject vObj) {
    // SRC: ChromeEngine2.c:56005 (+0x190..+0x198), 113264 (FUN_100f6c10)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && vObj) b->ReadJavaVector(vObj, co->walkDestSpeed);
}
jobject JNICALL JniCoGetWalkDestSpeed0(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:56005 (+0x190..+0x198)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        return static_cast<jobject>(b->CreateJavaVector(co->walkDestSpeed[0], co->walkDestSpeed[1], co->walkDestSpeed[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
void JNICALL JniCoGetWalkDestSpeed1(JNIEnv*, jobject thiz, jobject outVec) {
    // SRC: ChromeEngine2.c:56005 (+0x190..+0x198)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && outVec) b->WriteJavaVector(outVec, co->walkDestSpeed);
}
void JNICALL JniCoSetFallSpeed(JNIEnv*, jobject thiz, jobject vObj) {
    // SRC: ChromeEngine2.c:113165 (FUN_100f6a80: +0x18..+0x20)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && vObj) b->ReadJavaVector(vObj, co->fallSpeed);
}
jobject JNICALL JniCoGetFallSpeed(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:113141 (FUN_100f6a40: +0x18..+0x20)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        return static_cast<jobject>(b->CreateJavaVector(co->fallSpeed[0], co->fallSpeed[1], co->fallSpeed[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
void JNICALL JniCoSetMaxFallSpeed(JNIEnv*, jobject thiz, jobject vObj) {
    // SRC: ChromeEngine2.c:113153 (FUN_100f6a60: +0x24..+0x2c), 113858-113863 (FUN_100f8da0: CODEGravityWalk +0x54..+0x5c)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && vObj) {
        b->ReadJavaVector(vObj, co->maxFallSpeed);
        if (co->physicsType == 9) {
            if (auto* mod = b->ResolveOwnerModule(co); mod && mod->odeWorld) {
                if (auto* gw = mod->odeWorld->FindGravityWalkForObject(co->handleId)) {
                    gw->SetMaxFallSpeedChrome(co->maxFallSpeed);
                }
            }
        }
    }
}
void JNICALL JniCoJump(JNIEnv*, jobject thiz, jobject vObj) {
    // SRC: ChromeEngine2.c:113880-113890 (FUN_100f8de0: pure jump vector + EnableAfterInputImpulse + forceAirFlag=1)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && vObj) {
        b->ReadJavaVector(vObj, co->jumpSpeed);
        std::memcpy(co->fallSpeed, co->jumpSpeed, sizeof(co->fallSpeed));
        if (co->physicsType == 9) {
            if (auto* mod = b->ResolveOwnerModule(co); mod && mod->odeWorld) {
                if (auto* gw = mod->odeWorld->FindGravityWalkForObject(co->handleId)) {
                    gw->TriggerJumpChrome(co->jumpSpeed);
                    return;
                }
            }
        }
        co->physicsEnv = 0;
    }
}
jobject JNICALL JniCoGetJumpSpeed(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/ControlObject.java (GetJumpSpeed)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        return static_cast<jobject>(b->CreateJavaVector(co->jumpSpeed[0], co->jumpSpeed[1], co->jumpSpeed[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
void JNICALL JniCoSetDestSpeed(JNIEnv*, jobject thiz, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && vObj) b->ReadJavaVector(vObj, co->destSpeed);
}
void JNICALL JniCoSetDestSpeedDir(JNIEnv*, jobject thiz, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float dir[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, dir) && Vec3Normalize(dir)) {
        const float mag = Vec3Length(co->destSpeed);
        co->destSpeed[0] = dir[0] * mag; co->destSpeed[1] = dir[1] * mag; co->destSpeed[2] = dir[2] * mag;
    }
}
void JNICALL JniCoSetDestSpeedValue(JNIEnv*, jobject thiz, jfloat val) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        float dir[3] = {co->destSpeed[0], co->destSpeed[1], co->destSpeed[2]};
        if (!Vec3Normalize(dir)) std::memcpy(dir, co->basisForward, sizeof(dir));
        co->destSpeed[0] = dir[0] * val; co->destSpeed[1] = dir[1] * val; co->destSpeed[2] = dir[2] * val;
    }
}
jboolean JNICALL JniCoMoveByEllipsoid(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: ChromeEngine2.c:211315-212355 (FUN_101a19b0/FUN_101a1e90: swept ellipsoid with callbacks, returns !collided),
    //      JavaChromeEngine/ControlObject.java:1074-1088
    RuntimeJniBridge* b = nullptr;
    float delta[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vecObj && b->ReadJavaVector(vecObj, delta)) {
        float actual[3] = {0.0f, 0.0f, 0.0f};
        const bool hit = b->MoveControlObjectByEllipsoid(*co, delta, false, nullptr, actual, nullptr, false, false, false);
        b->WriteJavaVector(vecObj, actual);
        return hit ? JNI_FALSE : JNI_TRUE;
    }
    return JNI_FALSE;
}
jboolean JNICALL JniCoMoveByEllipsoidPure(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: ChromeEngine2.c:212393-213030 (FUN_101a4130: pure swept ellipsoid without callbacks)
    RuntimeJniBridge* b = nullptr;
    float delta[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vecObj && b->ReadJavaVector(vecObj, delta)) {
        float actual[3] = {0.0f, 0.0f, 0.0f};
        const bool hit = b->MoveControlObjectByEllipsoid(*co, delta, false, nullptr, actual, nullptr, false, true, false);
        b->WriteJavaVector(vecObj, actual);
        return hit ? JNI_FALSE : JNI_TRUE;
    }
    return JNI_FALSE;
}
void JNICALL JniCoSetWorldPosByEllipsoid(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: ChromeEngine2.c:211315-212355 (FUN_101a19b0 with callbacks)
    RuntimeJniBridge* b = nullptr;
    float target[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vecObj && b->ReadJavaVector(vecObj, target)) {
        const float delta[3] = {
            target[0] - co->worldPos[0],
            target[1] - co->worldPos[1],
            target[2] - co->worldPos[2]
        };
        b->MoveControlObjectByEllipsoid(*co, delta, true, nullptr, nullptr, nullptr, false, false, false);
    }
}
void JNICALL JniCoSetWorldPosByEllipsoidPure(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: ChromeEngine2.c:212393-213030 (FUN_101a4130: pure path without callbacks)
    RuntimeJniBridge* b = nullptr;
    float target[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vecObj && b->ReadJavaVector(vecObj, target)) {
        const float delta[3] = {
            target[0] - co->worldPos[0],
            target[1] - co->worldPos[1],
            target[2] - co->worldPos[2]
        };
        b->MoveControlObjectByEllipsoid(*co, delta, true, nullptr, nullptr, nullptr, false, true, false);
    }
}
jobject JNICALL JniCoGetAbsoluteSpeed(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:55845-55870 (FUN_100595e0: sum speed along parent chain to root)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        float sum[3] = {0.0f, 0.0f, 0.0f};
        const RuntimeControlObject* cur = co;
        for (int depth = 0; cur != nullptr && depth < 32; ++depth) {
            sum[0] += cur->speed[0];
            sum[1] += cur->speed[1];
            sum[2] += cur->speed[2];
            cur = (cur->parentHandle != 0u) ? b->FindControlObject(cur->parentHandle) : nullptr;
        }
        return static_cast<jobject>(b->CreateJavaVector(sum[0], sum[1], sum[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
jobject JNICALL JniCoGetSpeed0(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return static_cast<jobject>(b->CreateJavaVector(co->speed[0], co->speed[1], co->speed[2]));
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
void JNICALL JniCoGetSpeed1(JNIEnv*, jobject thiz, jobject outVec) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && outVec) b->WriteJavaVector(outVec, co->speed);
}
jobject JNICALL JniCoGetLocalSpeed0(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        float loc[3];
        WorldVecToLocal(*co, co->speed, loc);
        return static_cast<jobject>(b->CreateJavaVector(loc[0], loc[1], loc[2]));
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}
void JNICALL JniCoGetLocalSpeed1(JNIEnv*, jobject thiz, jobject outVec) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && outVec) {
        float loc[3];
        WorldVecToLocal(*co, co->speed, loc);
        b->WriteJavaVector(outVec, loc);
    }
}
jfloat JNICALL JniCoGetSpeedValue(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return Vec3Length(co->speed);
    return 0.0f;
}
void JNICALL JniCoSetAngSpeed(JNIEnv*, jobject thiz, jfloat v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->angSpeed = v;
}
jfloat JNICALL JniCoGetAngSpeed(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->angSpeed;
    return 0.0f;
}
void JNICALL JniCoSetMaxAngSpeed(JNIEnv*, jobject thiz, jfloat v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->maxAngSpeed = v;
}
void JNICALL JniCoSetMaxClimbAngle(JNIEnv*, jobject thiz, jfloat v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->maxClimbAngle = v;
}
void JNICALL JniCoSetMaxAcceleration(JNIEnv*, jobject thiz, jfloat v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->maxAcceleration = v;
}

void JNICALL JniCoSetCollType(JNIEnv*, jobject thiz, jint v) {
    // SRC: ChromeEngine2.c:55198 (FUN_10058910: unified 32-bit collFlags at +0x200, bits 0..3)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->collFlags = (co->collFlags & ~0x0000000Fu) | (static_cast<uint32_t>(v) & 0x0000000Fu);
    }
}
void JNICALL JniCoSetCollAction(JNIEnv*, jobject thiz, jint v) {
    // SRC: ChromeEngine2.c:55198 (FUN_10058910: unified 32-bit collFlags at +0x200, bits 4..7)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->collFlags = (co->collFlags & ~0x000000F0u) | (static_cast<uint32_t>(v) & 0x000000F0u);
    }
}
void JNICALL JniCoSetCollHandler(JNIEnv*, jobject thiz, jint v) {
    // SRC: ChromeEngine2.c:55198 (FUN_10058910: unified 32-bit collFlags at +0x200, bits 8..11)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->collFlags = (co->collFlags & ~0x00000F00u) | (static_cast<uint32_t>(v) & 0x00000F00u);
    }
}
void JNICALL JniCoSetCollFlags(JNIEnv*, jobject thiz, jint f) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->collFlags |= static_cast<uint32_t>(f);
}
void JNICALL JniCoClearCollFlags(JNIEnv*, jobject thiz, jint f) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->collFlags &= ~static_cast<uint32_t>(f);
}
void JNICALL JniCoReplaceCollFlags(JNIEnv*, jobject thiz, jint f) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->collFlags = static_cast<uint32_t>(f);
}
void JNICALL JniCoRegisterInInteractionMap(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:56585-56594 (FUN_1005aa70 -> FUN_101a6fb0), JavaChromeGame/Levels/Triggers/Barrier.java:45
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->inInteractionMap = true;
    }
}
void JNICALL JniCoUnregisterInInteractionMap(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:56599-56606 (FUN_1005aa90 -> FUN_101a7240 FreeInteractionMapID), JavaChromeGame/Inventory/Inventory.java:442
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->inInteractionMap = false;
        for (uint32_t otherH : co->noInteractHandles) {
            if (auto* other = b->FindControlObject(otherH)) {
                other->noInteractHandles.erase(co->handleId);
            }
        }
        co->noInteractHandles.clear();
    }
}
void JNICALL JniCoSetInteraction(JNIEnv*, jobject thiz, jobject otherObj, jboolean allow) {
    // SRC: ChromeEngine2.c:214170 (FUN_101a72a0 SetInteractionMap), JavaChromeGame/Inventory/Inventory.java:441
    RuntimeJniBridge* b = nullptr;
    auto* co = ResolveThisCO(thiz, b);
    if (!co || !otherObj) return;
    const uint32_t otherH = b->ReadThisIdFromJava(otherObj);
    if (otherH == 0u || otherH == co->handleId) return;
    if (allow == JNI_FALSE) {
        co->noInteractHandles.insert(otherH);
        if (auto* other = b->FindControlObject(otherH)) {
            other->noInteractHandles.insert(co->handleId);
        }
    } else {
        co->noInteractHandles.erase(otherH);
        if (auto* other = b->FindControlObject(otherH)) {
            other->noInteractHandles.erase(co->handleId);
        }
    }
}
jint JNICALL JniCoGetCollFlags(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return static_cast<jint>(co->collFlags);
    return 0;
}

void JNICALL JniCoSetUnImportanceFactor(JNIEnv*, jobject thiz, jfloat v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->unImportanceFactor = v;
}
jfloat JNICALL JniCoGetUnImportanceFactor(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->unImportanceFactor;
    return 1.0f;
}
void JNICALL JniCoSetUnImportanceThreshold(JNIEnv*, jobject thiz, jfloat v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->unImportanceThreshold = v;
}
jfloat JNICALL JniCoGetUnImportance(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:57005-57068 (FUN_1005b0e0/FUN_1005b120: CControlObject +0x29c unImportance)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->unImportance;
    return 0.0f;
}
jfloat JNICALL JniCoGetUnImportanceThreshold(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->unImportanceThreshold;
    return 0.0f;
}
void JNICALL JniCoSetObjectSize(JNIEnv*, jobject thiz, jfloat v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->objectSize = v;
}
jfloat JNICALL JniCoGetObjectSize(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->objectSize;
    return 1.0f;
}
void JNICALL JniCoSetBlobFixedOrientation(JNIEnv*, jobject thiz, jboolean v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->blobFixedOrientation = (v == JNI_TRUE);
}
jboolean JNICALL JniCoGetBlobFixedOrientation(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->blobFixedOrientation ? JNI_TRUE : JNI_FALSE;
    return JNI_FALSE;
}
jboolean JNICALL JniCoIsInFrustum(JNIEnv*, jobject) {
    // SRC: JavaChromeEngine/ControlObject.java:1139-1177 (RE-024 section 4.3: stub -> true)
    CHROME_STUB("ControlObject::IsInFrustum");
    return JNI_TRUE;
}

// ============================================================================
// AI / Walk Destination & Facing Setters (CControlObject+0x1c8..+0x1e4)
// SRC: ChromeEngine2.c:55217-55231, 56125-56145, 112715-113085 (FUN_100f5db0)
// ============================================================================

void JNICALL JniCoSetDestinationPos(JNIEnv*, jobject thiz, jobject posObj) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && posObj) {
        if (b->ReadJavaVector(posObj, co->destinationPos)) {
            co->hasDestinationPos = true;
        }
    }
}

void JNICALL JniCoSetDestinationRadius(JNIEnv*, jobject thiz, jfloat radius) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->destinationRadius = std::max(0.0f, radius);
    }
}

void JNICALL JniCoSetDestination(JNIEnv*, jobject thiz, jobject posObj, jfloat radius) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && posObj) {
        if (b->ReadJavaVector(posObj, co->destinationPos)) {
            co->destinationRadius = std::max(0.0f, radius);
            co->hasDestinationPos = true;
        }
    }
}

void JNICALL JniCoClearDestinationPos(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->hasDestinationPos = false;
    }
}

void JNICALL JniCoSetDestDir(JNIEnv*, jobject thiz, jobject dirObj) {
    // SRC: ChromeEngine2.c:56125-56145 (normalizes dir if len > 0.0001 into +0x1c8..+0x1d0)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && dirObj) {
        float d[3]{};
        if (b->ReadJavaVector(dirObj, d)) {
            const float len = Vec3Length(d);
            if (len > 1e-4f) {
                co->destDir[0] = d[0] / len;
                co->destDir[1] = d[1] / len;
                co->destDir[2] = d[2] / len;
                co->hasDestDir = true;
            }
        }
    }
}

void JNICALL JniCoSetFacingDestDir(JNIEnv* env, jobject thiz, jobject dirObj) {
    // SRC: ChromeEngine2.c:112779-112810 (FUN_100f5db0), JavaChromeGame/NewAI/NewAI.java:1734,1823
    JniCoSetDestDir(env, thiz, dirObj);
}

void JNICALL JniCoClearDestinationDir(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->destDir[0] = co->basisForward[0];
        co->destDir[1] = co->basisForward[1];
        co->destDir[2] = co->basisForward[2];
        co->hasDestDir = false;
    }
}

void JNICALL JniCoSetFacingFlag(JNIEnv*, jobject thiz, jboolean flag) {
    // SRC: ChromeEngine2.c:55220 (+0x1d4), 112779 (FUN_100f5db0)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->facingFlag = (flag == JNI_TRUE);
    }
}

// ============================================================================
// ControlObject Stub Trampolines (non-ODE future subsystems & ODE physics)
// SRC: JavaChromeEngine/ControlObject.java:429-2003 (RE-024 section 4.3)
// ============================================================================

void JNICALL JniCoStubVoid(JNIEnv*, jobject) { CHROME_STUB("ControlObject::StubVoid"); }
jint JNICALL JniCoStubInt(JNIEnv*, jobject) { CHROME_STUB("ControlObject::StubInt"); return 0; }
jfloat JNICALL JniCoStubFloat(JNIEnv*, jobject) { CHROME_STUB("ControlObject::StubFloat"); return 0.0f; }
jboolean JNICALL JniCoStubBool(JNIEnv*, jobject) { CHROME_STUB("ControlObject::StubBool"); return JNI_FALSE; }
jobject JNICALL JniCoStubVector(JNIEnv*, jobject) {
    CHROME_STUB("ControlObject::StubVector");
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
    }
    return nullptr;
}
jobjectArray QueryCoRadiusInternal(JNIEnv* env,
                                   jobject thiz,
                                   jfloat radius,
                                   uint32_t requiredFlags,
                                   const std::string& className,
                                   bool exactClass) {
    // SRC: ChromeEngine2.c:88360-88605 (FUN_100bb4a0 -> FUN_10009b30 spatial query around ControlObject worldPos),
    //      JavaChromeGame/Inventory/Objects/Equipment/Binoculars.java:332
    RuntimeJniBridge* b = nullptr;
    auto* selfCo = ResolveThisCO(thiz, b);
    if (!env || !b || !b->ControlObjectClassRef()) {
        return nullptr;
    }
    jclass coCls = static_cast<jclass>(b->ControlObjectClassRef());
    std::vector<uint32_t> found;
    if (selfCo && !selfCo->deletedInEngine) {
        RuntimeModule* mod = b->ResolveOwnerModule(selfCo);
        if (!mod) {
            mod = b->FindModule(b->ActiveModuleHandle());
        }
        jclass targetCls = nullptr;
        if (!className.empty()) {
            std::string jniName = className;
            std::replace(jniName.begin(), jniName.end(), '.', '/');
            targetCls = env->FindClass(jniName.c_str());
            if (!targetCls || env->ExceptionCheck() == JNI_TRUE) {
                if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
                return env->NewObjectArray(0, coCls, nullptr);
            }
        }
        if (mod) {
            const float r2 = radius * radius;
            for (uint32_t h : mod->controlObjectIds) {
                auto* other = b->FindControlObject(h);
                if (!other || other->deletedInEngine || !other->activeOnModule || !other->javaGlobalRef) {
                    continue;
                }
                if (requiredFlags != 0 && (other->flags & requiredFlags) != requiredFlags) {
                    continue;
                }
                const float dx = other->worldPos[0] - selfCo->worldPos[0];
                const float dy = other->worldPos[1] - selfCo->worldPos[1];
                const float dz = other->worldPos[2] - selfCo->worldPos[2];
                if (dx * dx + dy * dy + dz * dz > r2) {
                    continue;
                }
                if (targetCls != nullptr) {
                    jobject objRef = static_cast<jobject>(other->javaGlobalRef);
                    bool match = false;
                    if (exactClass) {
                        jclass objCls = env->GetObjectClass(objRef);
                        match = (objCls != nullptr && env->IsSameObject(objCls, targetCls) == JNI_TRUE);
                        if (objCls) env->DeleteLocalRef(objCls);
                    } else {
                        match = (env->IsInstanceOf(objRef, targetCls) == JNI_TRUE);
                    }
                    if (!match) {
                        continue;
                    }
                }
                found.push_back(h);
            }
        }
        if (targetCls != nullptr) {
            env->DeleteLocalRef(targetCls);
        }
    }
    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(found.size()), coCls, nullptr);
    if (!arr) {
        return nullptr;
    }
    for (size_t i = 0; i < found.size(); ++i) {
        if (void* ref = b->GetJavaObjectRef(found[i])) {
            env->SetObjectArrayElement(arr, static_cast<jsize>(i), static_cast<jobject>(ref));
        }
    }
    return arr;
}

std::string CoJStringToStd(JNIEnv* env, jstring jstr) {
    if (!env || !jstr) return {};
    const char* chars = env->GetStringUTFChars(jstr, nullptr);
    if (!chars) return {};
    std::string out(chars);
    env->ReleaseStringUTFChars(jstr, chars);
    return out;
}

jobjectArray JNICALL JniCoGetObjectsInRadiusFromClassI(JNIEnv* env, jobject thiz, jfloat radius, jint typeId) {
    // SRC: ChromeEngine2.c:88360-88605 (FUN_100bb4a0)
    std::string clsName;
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        if (const auto it = b->classIdToName_.find(typeId); it != b->classIdToName_.end()) {
            clsName = it->second;
        }
    }
    return QueryCoRadiusInternal(env, thiz, radius, 0u, clsName, false);
}

jobjectArray JNICALL JniCoGetObjectsInRadiusFromClassS(JNIEnv* env, jobject thiz, jfloat radius, jstring jcls) {
    // SRC: ChromeEngine2.c:88360-88605 (FUN_100bb4a0), JavaChromeGame/Inventory/Objects/Equipment/Binoculars.java:332
    return QueryCoRadiusInternal(env, thiz, radius, 0u, CoJStringToStd(env, jcls), false);
}

jobjectArray JNICALL JniCoGetObjectsInRadiusOfClass(JNIEnv* env, jobject thiz, jfloat radius, jstring jcls) {
    // SRC: ChromeEngine2.c:88360-88605 (FUN_100bb4a0)
    return QueryCoRadiusInternal(env, thiz, radius, 0u, CoJStringToStd(env, jcls), true);
}

void JNICALL JniCoDeleteAttachedFXes(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:173008-173090, JavaChromeEngine/ControlObject.java (DeleteAttachedFXes)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const uint32_t h = b->ReadThisIdFromJava(thiz);
        if (auto* mgr = b->ResolveFxManagerForCaller(thiz)) {
            mgr->DeleteAttachedFXes(h);
        }
    }
}

void SaveControlObjectMatrixToChunk(const RuntimeControlObject& co, bool localSpace, RuntimeFileChunk& fc) {
    // SRC: ChromeEngine2.c:56395-56525, docs/re/RE-029-save-load-and-quicksave.md §4.4 (16 floats = 64 B)
    const float* r = (localSpace && co.hasLocalBasis) ? co.localBasisRight : co.basisRight;
    const float* u = (localSpace && co.hasLocalBasis) ? co.localBasisUp : co.basisUp;
    const float* f = (localSpace && co.hasLocalBasis) ? co.localBasisForward : co.basisForward;
    const float* p = localSpace ? co.localPos : co.worldPos;
    const float m[16] = {
        r[0] * co.scale[0], r[1] * co.scale[0], r[2] * co.scale[0], 0.0f,
        u[0] * co.scale[1], u[1] * co.scale[1], u[2] * co.scale[1], 0.0f,
        f[0] * co.scale[2], f[1] * co.scale[2], f[2] * co.scale[2], 0.0f,
        p[0],               p[1],               p[2],               1.0f
    };
    for (int i = 0; i < 16; ++i) {
        fc.SaveFloat(m[i]);
    }
}

void LoadControlObjectMatrixFromChunk(RuntimeControlObject& co, bool localSpace, RuntimeFileChunk& fc, RuntimeJniBridge& b) {
    // SRC: ChromeEngine2.c:56395-56525, docs/re/RE-029-save-load-and-quicksave.md §4.4 (16 floats = 64 B)
    float m[16]{};
    for (int i = 0; i < 16; ++i) {
        m[i] = fc.LoadFloat();
    }
    auto extractAxis = [](float x, float y, float z, float outAxis[3], float& outScale) {
        const float len = std::sqrt(x * x + y * y + z * z);
        if (len > 1e-6f) {
            outAxis[0] = x / len;
            outAxis[1] = y / len;
            outAxis[2] = z / len;
            outScale = len;
        } else {
            outScale = 1.0f;
        }
    };
    if (localSpace) {
        extractAxis(m[0], m[1], m[2], co.localBasisRight, co.scale[0]);
        extractAxis(m[4], m[5], m[6], co.localBasisUp, co.scale[1]);
        extractAxis(m[8], m[9], m[10], co.localBasisForward, co.scale[2]);
        co.localPos[0] = m[12];
        co.localPos[1] = m[13];
        co.localPos[2] = m[14];
        std::memcpy(co.localScale, co.scale, sizeof(co.localScale));
        co.hasLocalBasis = true;
        if (co.parentHandle == 0) {
            std::memcpy(co.basisRight, co.localBasisRight, sizeof(co.basisRight));
            std::memcpy(co.basisUp, co.localBasisUp, sizeof(co.basisUp));
            std::memcpy(co.basisForward, co.localBasisForward, sizeof(co.basisForward));
            std::memcpy(co.worldPos, co.localPos, sizeof(co.worldPos));
        }
        b.UpdateControlObjectWorldTransform(co);
    } else {
        extractAxis(m[0], m[1], m[2], co.basisRight, co.scale[0]);
        extractAxis(m[4], m[5], m[6], co.basisUp, co.scale[1]);
        extractAxis(m[8], m[9], m[10], co.basisForward, co.scale[2]);
        co.worldPos[0] = m[12];
        co.worldPos[1] = m[13];
        co.worldPos[2] = m[14];
        if (co.parentHandle == 0) {
            std::memcpy(co.localPos, co.worldPos, sizeof(co.localPos));
            std::memcpy(co.localScale, co.scale, sizeof(co.localScale));
            std::memcpy(co.localBasisRight, co.basisRight, sizeof(co.localBasisRight));
            std::memcpy(co.localBasisUp, co.basisUp, sizeof(co.localBasisUp));
            std::memcpy(co.localBasisForward, co.basisForward, sizeof(co.localBasisForward));
            co.hasLocalBasis = true;
        } else if (auto* parent = b.FindControlObject(co.parentHandle)) {
            WorldPosToParentLocal(b, co, co.worldPos, co.localPos);
            for (int i = 0; i < 3; ++i) {
                co.localScale[i] = (std::fabs(parent->scale[i]) > 1e-6f) ? (co.scale[i] / parent->scale[i]) : co.scale[i];
            }
            SyncLocalBasisFromWorld(b, co);
        }
        b.UpdateControlObjectWorldTransform(co);
    }
}

void JNICALL JniCoSaveLocalMatrix(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: docs/re/RE-029-save-load-and-quicksave.md §4.4
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && b && chunkObj) {
        if (auto* fc = b->FindFileChunkFromJava(chunkObj)) {
            SaveControlObjectMatrixToChunk(*co, true, *fc);
        }
    }
}

void JNICALL JniCoLoadLocalMatrix(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: docs/re/RE-029-save-load-and-quicksave.md §4.4
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && b && chunkObj) {
        if (auto* fc = b->FindFileChunkFromJava(chunkObj)) {
            LoadControlObjectMatrixFromChunk(*co, true, *fc, *b);
        }
    }
}

void JNICALL JniCoSaveWorldMatrix(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: docs/re/RE-029-save-load-and-quicksave.md §4.4
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && b && chunkObj) {
        if (auto* fc = b->FindFileChunkFromJava(chunkObj)) {
            SaveControlObjectMatrixToChunk(*co, false, *fc);
        }
    }
}

void JNICALL JniCoLoadWorldMatrix(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: docs/re/RE-029-save-load-and-quicksave.md §4.4
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && b && chunkObj) {
        if (auto* fc = b->FindFileChunkFromJava(chunkObj)) {
            LoadControlObjectMatrixFromChunk(*co, false, *fc, *b);
        }
    }
}

void UpdateControlObjectPathMapStamp(RuntimeJniBridge& b,
                                     RuntimeControlObject& co,
                                     bool enable,
                                     int32_t newStampSize,
                                     bool setStampSize,
                                     bool newPreserve,
                                     bool setPreserve) {
    // SRC: JavaChromeEngine/ControlObject.java:545-585, ChromeEngine2.c:122140-122245
    auto* mod = b.ResolveOwnerModule(&co);
    if (mod && mod->pathMap.IsValid() && co.pathStampPlaced) {
        mod->pathMap.RemoveObjectSquareStamp(co.lastPathStampX,
                                             co.lastPathStampZ,
                                             co.stampSize,
                                             co.preservePathMap,
                                             &co.savedPathStampBits);
        co.pathStampPlaced = false;
        co.savedPathStampBits.clear();
        co.savedPathBitmapW = 0;
        co.savedPathBitmapH = 0;
    }
    if (setStampSize && newStampSize > 0) {
        co.stampSize = newStampSize;
    }
    if (setPreserve) {
        co.preservePathMap = newPreserve;
    }
    co.updatingPathMap = enable;
    if (enable && mod && mod->pathMap.IsValid()) {
        mod->pathMap.PutObjectSquareStamp(co.worldPos[0],
                                          co.worldPos[2],
                                          co.stampSize,
                                          co.preservePathMap,
                                          co.preservePathMap ? &co.savedPathStampBits : nullptr);
        if (co.preservePathMap && !co.savedPathStampBits.empty()) {
            co.savedPathBitmapW = co.stampSize;
            co.savedPathBitmapH = co.stampSize;
        }
        co.lastPathStampX = co.worldPos[0];
        co.lastPathStampZ = co.worldPos[2];
        co.pathStampPlaced = true;
    }
}

// ============================================================================
// RE-033: C4WheelPhysics parameters (EPhysics._4WHEEL = 2) & SetUpDownhillAngles
// SRC: JavaChromeEngine/ControlObject.java:481-487, 931-962,
//      ChromeEngine2.c:56531-56544 (FUN_1005a6d0), 94507-94511, 94713, 95434-95594
// ============================================================================

void JNICALL JniCoSetWheelsAngle(JNIEnv*, jobject thiz, jfloat angle) {
    // SRC: ChromeEngine2.c:94507-94511 (+0x10c8)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->vehicleParams.wheelsAngle = angle;
}

void JNICALL JniCoSetFrictionWheels(JNIEnv*, jobject thiz, jfloat val) {
    // SRC: ChromeEngine2.c:94713, 95434-95594 (+0x10e8)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->vehicleParams.frictionWheels = val;
}

void JNICALL JniCoSetFrictionWheels2(JNIEnv*, jobject thiz, jfloat val) {
    // SRC: ChromeEngine2.c:95434-95594 (+0x10ec)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->vehicleParams.frictionWheels2 = val;
}

void JNICALL JniCoSetFrictionCross(JNIEnv*, jobject thiz, jfloat val) {
    // SRC: ChromeEngine2.c:95434-95594 (+0x10f0)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->vehicleParams.frictionCross = val;
}

void JNICALL JniCoSetSpringer(JNIEnv*, jobject thiz, jfloat val) {
    // SRC: ChromeEngine2.c:95434-95594 (+0x10f4)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->vehicleParams.springer = val;
}

void JNICALL JniCoSetAbsorber(JNIEnv*, jobject thiz, jfloat val) {
    // SRC: ChromeEngine2.c:95434-95594 (+0x10f8)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->vehicleParams.absorber = val;
}

void JNICALL JniCoSetMaxSwing(JNIEnv*, jobject thiz, jfloat val) {
    // SRC: ChromeEngine2.c:95434-95594, DLL 0x102a07ac (v * 0.5f)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->vehicleParams.maxSwingHalf = val * 0.5f;
}

void JNICALL JniCoSetUpDownhillAngles(JNIEnv*, jobject thiz, jfloat upStart, jfloat upEnd, jfloat downStart, jfloat downEnd) {
    // SRC: ChromeEngine2.c:56531-56544 (FUN_1005a6d0: -sin(up*deg2rad), +sin(down*deg2rad) -> +0x218..+0x224)
    constexpr float kDeg2Rad = 0.017453292519943295f;
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        co->slopeAngles.uphillStartSin   = -std::sin(upStart * kDeg2Rad);
        co->slopeAngles.uphillEndSin     = -std::sin(upEnd * kDeg2Rad);
        co->slopeAngles.downhillStartSin =  std::sin(downStart * kDeg2Rad);
        co->slopeAngles.downhillEndSin   =  std::sin(downEnd * kDeg2Rad);
    }
}

void JNICALL JniCoUpdatePathMap1(JNIEnv*, jobject thiz, jboolean enable) {
    // SRC: JavaChromeEngine/ControlObject.java:545-565
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        UpdateControlObjectPathMapStamp(*b, *co, enable == JNI_TRUE, co->stampSize, false, co->preservePathMap, false);
    }
}

void JNICALL JniCoUpdatePathMap2(JNIEnv*, jobject thiz, jboolean enable, jint stampSize) {
    // SRC: JavaChromeEngine/ControlObject.java:545-565
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        UpdateControlObjectPathMapStamp(*b, *co, enable == JNI_TRUE, stampSize, true, co->preservePathMap, false);
    }
}

void JNICALL JniCoUpdatePathMap3(JNIEnv*, jobject thiz, jboolean enable, jint stampSize, jboolean preserve) {
    // SRC: JavaChromeEngine/ControlObject.java:545-565
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        UpdateControlObjectPathMapStamp(*b, *co, enable == JNI_TRUE, stampSize, true, preserve == JNI_TRUE, true);
    }
}

void JNICALL JniCoPreservePathMap(JNIEnv*, jobject thiz, jboolean preserve) {
    // SRC: JavaChromeEngine/ControlObject.java:567-573
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) co->preservePathMap = (preserve == JNI_TRUE);
}

jboolean JNICALL JniCoIsUpdatingPathMap(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/ControlObject.java:575-579
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->updatingPathMap ? JNI_TRUE : JNI_FALSE;
    return JNI_FALSE;
}

jint JNICALL JniCoGetStampSize(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/ControlObject.java:581-585
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) return co->stampSize;
    return 1;
}

void JNICALL JniCoSetPortalStub(JNIEnv*, jobject, jobject) {
    // SRC: docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md §4.2 (NOT FOUND in ChromeEngine2.dll)
    CHROME_STUB("ControlObject::SetPortal");
}

void JNICALL JniCoSavePathFinder(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:57340-57380 (FUN_1005f7e0: bool hasSavedBitmap, CBitMap2D (w, h, bitCount, rawBytes),
    //      preservePathMap (+0x244), updatingPathMap (+0x238), stampSize (+0x23c))
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && b && chunkObj) {
        if (auto* fc = b->FindFileChunkFromJava(chunkObj)) {
            const bool hasBitmap = !co->savedPathStampBits.empty() && co->savedPathBitmapW > 0 && co->savedPathBitmapH > 0;
            fc->SaveBool(hasBitmap);
            if (hasBitmap) {
                fc->SaveInt(co->savedPathBitmapW);
                fc->SaveInt(co->savedPathBitmapH);
                const int32_t bitCount = static_cast<int32_t>(co->savedPathStampBits.size() * 8u);
                fc->SaveInt(bitCount);
                fc->SaveBytes(co->savedPathStampBits.data(), co->savedPathStampBits.size());
            }
            fc->SaveBool(co->preservePathMap);
            fc->SaveBool(co->updatingPathMap);
            fc->SaveInt(co->stampSize);
        }
    }
}

void JNICALL JniCoLoadPathFinder(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:57385-57415 (FUN_1005f890: symmetric read with FUN_1005f7e0 -> FUN_10059f00(this, updating, stampSize, preserve))
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && b && chunkObj) {
        if (auto* fc = b->FindFileChunkFromJava(chunkObj)) {
            const bool hasSavedBitmap = fc->LoadBool();
            int32_t loadedW = 0;
            int32_t loadedH = 0;
            std::vector<uint8_t> loadedBits;
            if (hasSavedBitmap) {
                loadedW = fc->LoadInt();
                loadedH = fc->LoadInt();
                const int32_t bmBitCount = fc->LoadInt();
                const int32_t byteCount = (bmBitCount > 0) ? (bmBitCount >> 3) : 0;
                if (byteCount > 0 && byteCount <= fc->GetDataToRead()) {
                    loadedBits.resize(static_cast<size_t>(byteCount));
                    fc->LoadBytes(loadedBits.data(), loadedBits.size());
                }
            }
            const bool preserve = fc->LoadBool();
            const bool updating = fc->LoadBool();
            const int32_t stampSize = fc->LoadInt();
            co->preservePathMap = preserve;
            if (stampSize > 0) co->stampSize = stampSize;
            auto* mod = b->ResolveOwnerModule(co);
            if (mod && mod->pathMap.IsValid() && updating) {
                UpdateControlObjectPathMapStamp(*b, *co, true, co->stampSize, false, preserve, false);
            } else {
                co->updatingPathMap = updating;
            }
            if (hasSavedBitmap) {
                co->savedPathBitmapW = loadedW;
                co->savedPathBitmapH = loadedH;
                co->savedPathStampBits = std::move(loadedBits);
            } else if (!updating) {
                co->savedPathBitmapW = 0;
                co->savedPathBitmapH = 0;
                co->savedPathStampBits.clear();
            }
        }
    }
}

jobjectArray JNICALL JniCoGetObjectsInRadiusOfFlagsFromClass(JNIEnv* env, jobject thiz, jfloat radius, jint flags, jstring jcls) {
    // SRC: ChromeEngine2.c:88360-88605 (FUN_100bb4a0)
    return QueryCoRadiusInternal(env, thiz, radius, static_cast<uint32_t>(flags), CoJStringToStd(env, jcls), false);
}

jobjectArray JNICALL JniCoStubCoArray(JNIEnv* env, jobject) {
    CHROME_STUB("ControlObject::StubCoArray");
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->ControlObjectClassRef()) {
        return env->NewObjectArray(0, static_cast<jclass>(b->ControlObjectClassRef()), nullptr);
    }
    return nullptr;
}

} // namespace

void RuntimeJniBridge::SetControlObjectPhysicsActiveInternal(RuntimeControlObject& co, bool active) {
    // SRC: ChromeEngine2.c:56549-56569 (FUN_1005a9f0: updates +0x1ec & CODEGravityWalk DisableUntilInputImpulse/EnableAfterInputImpulse)
    if (co.physicsType != 0) {
        co.physicsActive = active;
        if (co.physicsType == 9) {
            if (auto* mod = ResolveOwnerModule(&co); mod && mod->odeWorld) {
                if (auto* gw = mod->odeWorld->FindGravityWalkForObject(co.handleId)) {
                    gw->SetControlObjectPhysicsActive(co.physicsActive);
                }
            }
        }
    } else if (!active) {
        co.physicsActive = false;
    }
}

bool RuntimeJniBridge::RegisterControlObjectNatives(std::string& outError) {
    // SRC: JavaChromeEngine/ControlObject.java:1-2070 (RE-024 section 4.3)
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jclass cls = static_cast<jclass>(controlObjectClassRef_);
    if (env == nullptr || cls == nullptr) {
        outError = "ControlObject class ref not cached.";
        return false;
    }

    static const JNINativeMethod kControlObjectMethods[] = {
        // Group A: Flags & Grid
        {const_cast<char*>("SetFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoSetFlags)},
        {const_cast<char*>("SetFlag"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoSetFlag)},
        {const_cast<char*>("ClearFlag"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoClearFlag)},
        {const_cast<char*>("GetFlags"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniCoGetFlags)},
        {const_cast<char*>("IsSetFlag"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniCoIsSetFlag)},
        {const_cast<char*>("IsClearFlag"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniCoIsClearFlag)},
        {const_cast<char*>("IsGridIndependent"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniCoIsGridIndependent)},
        {const_cast<char*>("OutOfGridObject"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoOutOfGridObject)},
        {const_cast<char*>("ActivateOnModuleGridIndependent"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoActivateOnModuleGridIndependent)},
        {const_cast<char*>("DeactivateOnModuleGridIndependent"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoDeactivateOnModuleGridIndependent)},
        // Group A: Transform 3D & Distance
        {const_cast<char*>("SetPosition"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetPosition)},
        {const_cast<char*>("SetPositionWorld"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetPositionWorld)},
        {const_cast<char*>("Move"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoMove)},
        {const_cast<char*>("GetPosition"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetPosition0)},
        {const_cast<char*>("GetPosition"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoGetPosition1)},
        {const_cast<char*>("GetLocalPosition"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetLocalPosition0)},
        {const_cast<char*>("GetLocalPosition"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoGetLocalPosition1)},
        {const_cast<char*>("SetScale"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetScale)},
        {const_cast<char*>("GetScale"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetScale)},
        {const_cast<char*>("GetForwardVector"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetForward0)},
        {const_cast<char*>("GetForwardVector"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoGetForward1)},
        {const_cast<char*>("GetRightVector"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetRight0)},
        {const_cast<char*>("GetRightVector"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoGetRight1)},
        {const_cast<char*>("GetUpVector"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetUp0)},
        {const_cast<char*>("GetUpVector"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoGetUp1)},
        {const_cast<char*>("SetDir"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetDir)},
        {const_cast<char*>("SetDirLocal"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetDirLocal)},
        {const_cast<char*>("FromUpForwardPos"), const_cast<char*>("(LVector;LVector;LVector;)V"), reinterpret_cast<void*>(&JniCoFromUpForwardPos)},
        {const_cast<char*>("RotateLocal"), const_cast<char*>("(LVector;F)V"), reinterpret_cast<void*>(&JniCoRotateLocal)},
        {const_cast<char*>("FlipYLocal"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniCoFlipYLocal)},
        {const_cast<char*>("AlignToGround"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoAlignToGround)},
        {const_cast<char*>("VectorLocalToWorld"), const_cast<char*>("(LVector;)LVector;"), reinterpret_cast<void*>(&JniCoVectorLocalToWorld)},
        {const_cast<char*>("VectorWorldToLocal"), const_cast<char*>("(LVector;)LVector;"), reinterpret_cast<void*>(&JniCoVectorWorldToLocal)},
        {const_cast<char*>("PointLocalToWorld"), const_cast<char*>("(LVector;)LVector;"), reinterpret_cast<void*>(&JniCoPointLocalToWorld)},
        {const_cast<char*>("PointWorldToLocal"), const_cast<char*>("(LVector;)LVector;"), reinterpret_cast<void*>(&JniCoPointWorldToLocal)},
        {const_cast<char*>("GetDistanceTo"), const_cast<char*>("(LControlObject;)F"), reinterpret_cast<void*>(&JniCoGetDistanceToObj)},
        {const_cast<char*>("GetDistance2To"), const_cast<char*>("(LControlObject;)F"), reinterpret_cast<void*>(&JniCoGetDistance2ToObj)},
        {const_cast<char*>("GetDistanceTo"), const_cast<char*>("(LVector;)F"), reinterpret_cast<void*>(&JniCoGetDistanceToVec)},
        {const_cast<char*>("GetDistance2To"), const_cast<char*>("(LVector;)F"), reinterpret_cast<void*>(&JniCoGetDistance2ToVec)},
        // Group A: Hierarchy
        {const_cast<char*>("AttachChild"), const_cast<char*>("(LControlObject;)V"), reinterpret_cast<void*>(&JniCoAttachChild)},
        {const_cast<char*>("AttachChildAndKeepWorldPos"), const_cast<char*>("(LControlObject;)V"), reinterpret_cast<void*>(&JniCoAttachChildKeepWorld)},
        {const_cast<char*>("DetachChild"), const_cast<char*>("(LControlObject;)V"), reinterpret_cast<void*>(&JniCoDetachChild)},
        {const_cast<char*>("AttachAsChildTo"), const_cast<char*>("(LControlObject;)V"), reinterpret_cast<void*>(&JniCoAttachAsChildTo)},
        {const_cast<char*>("AttachAsChildToAndKeepWorldPos"), const_cast<char*>("(LControlObject;)V"), reinterpret_cast<void*>(&JniCoAttachAsChildToKeepWorld)},
        {const_cast<char*>("DetachFromParent"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoDetachFromParent)},
        {const_cast<char*>("DetachFromParentAndKeepWorldPos"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoDetachFromParentKeepWorld)},
        {const_cast<char*>("DeleteAllChildren"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoDeleteAllChildren)},
        {const_cast<char*>("GetParent"), const_cast<char*>("()LControlObject;"), reinterpret_cast<void*>(&JniCoGetParent)},
        {const_cast<char*>("GetChildren"), const_cast<char*>("()[LControlObject;"), reinterpret_cast<void*>(&JniCoGetChildren)},
        // Group B: Physics, Speed, Collision & Visibility fields
        {const_cast<char*>("SetPhysicsType"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoSetPhysicsType)},
        {const_cast<char*>("GetPhysicsType"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniCoGetPhysicsType)},
        {const_cast<char*>("SetPhysicsActive"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniCoSetPhysicsActiveB)},
        {const_cast<char*>("SetPhysicsActive"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetPhysicsActiveF)},
        {const_cast<char*>("GetPhysicsActive"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniCoGetPhysicsActive)},
        {const_cast<char*>("SetMass"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetMass)},
        {const_cast<char*>("GetMass"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCoGetMass)},
        {const_cast<char*>("SetPhysicsEnv"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoSetPhysicsEnv)},
        {const_cast<char*>("GetPhysicsEnv"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniCoGetPhysicsEnv)},
        {const_cast<char*>("GetPhysicsLastUpdateTime"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCoGetPhysicsLastUpdateTime)},
        {const_cast<char*>("SetPhysicsLastUpdateTime"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetPhysicsLastUpdateTime)},
        {const_cast<char*>("SetSpeed"), const_cast<char*>("(LVector;Z)V"), reinterpret_cast<void*>(&JniCoSetSpeed)},
        {const_cast<char*>("SetSpeedDir"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetSpeedDir)},
        {const_cast<char*>("SetSpeedValue"), const_cast<char*>("(FZ)V"), reinterpret_cast<void*>(&JniCoSetSpeedValue)},
        {const_cast<char*>("SetLocalSpeed"), const_cast<char*>("(LVector;Z)V"), reinterpret_cast<void*>(&JniCoSetLocalSpeed)},
        {const_cast<char*>("GetSpeed"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetSpeed0)},
        {const_cast<char*>("GetSpeed"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoGetSpeed1)},
        {const_cast<char*>("GetSpeedNextFrame"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetSpeed0)},
        {const_cast<char*>("GetSpeedNextFrame"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoGetSpeed1)},
        {const_cast<char*>("GetLocalSpeed"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetLocalSpeed0)},
        {const_cast<char*>("GetLocalSpeed"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoGetLocalSpeed1)},
        {const_cast<char*>("GetAbsoluteSpeed"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetAbsoluteSpeed)},
        {const_cast<char*>("GetSpeedValue"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCoGetSpeedValue)},
        {const_cast<char*>("SetAngSpeed"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetAngSpeed)},
        {const_cast<char*>("GetAngSpeed"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCoGetAngSpeed)},
        {const_cast<char*>("GetCurAngSpeed"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCoGetAngSpeed)},
        {const_cast<char*>("SetMaxAngSpeed"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetMaxAngSpeed)},
        {const_cast<char*>("SetMaxClimbAngle"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetMaxClimbAngle)},
        {const_cast<char*>("SetMaxAcceleration"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetMaxAcceleration)},
        {const_cast<char*>("SetCollType"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoSetCollType)},
        {const_cast<char*>("SetCollAction"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoSetCollAction)},
        {const_cast<char*>("SetCollHandler"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoSetCollHandler)},
        {const_cast<char*>("SetCollFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoSetCollFlags)},
        {const_cast<char*>("ClearCollFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoClearCollFlags)},
        {const_cast<char*>("ReplaceCollFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoReplaceCollFlags)},
        {const_cast<char*>("GetCollFlags"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniCoGetCollFlags)},
        {const_cast<char*>("SetUnImportanceFactor"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetUnImportanceFactor)},
        {const_cast<char*>("GetUnImportanceFactor"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCoGetUnImportanceFactor)},
        {const_cast<char*>("SetUnImportanceThreshold"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetUnImportanceThreshold)},
        {const_cast<char*>("GetUnImportanceThreshold"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCoGetUnImportanceThreshold)},
        {const_cast<char*>("SetObjectSize"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetObjectSize)},
        {const_cast<char*>("GetObjectSize"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCoGetObjectSize)},
        {const_cast<char*>("SetBlobFixedOrientation"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniCoSetBlobFixedOrientation)},
        {const_cast<char*>("GetBlobFixedOrientation"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniCoGetBlobFixedOrientation)},
        {const_cast<char*>("IsInFrustum"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniCoIsInFrustum)},
        {const_cast<char*>("GetUnImportance"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCoGetUnImportance)},
        {const_cast<char*>("GetCameraDistance"), const_cast<char*>("()F"), reinterpret_cast<void*>(&detail::JniNamedStubZeroFloat<"ControlObject::GetCameraDistance">)},
        // Group B: Remaining non-ODE stubs (GravityWalk, Combat, Vehicles, PathMap, SaveGame)
        {const_cast<char*>("ApplyFloorShift"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::ApplyFloorShift">)},
        {const_cast<char*>("ClearDestinationDir"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoClearDestinationDir)},
        {const_cast<char*>("ClearDestinationPos"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoClearDestinationPos)},
        {const_cast<char*>("DeleteAttachedFXes"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoDeleteAttachedFXes)},
        {const_cast<char*>("EnablePhysicsSimplifySimulate"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::EnablePhysicsSimplifySimulate">)},
        {const_cast<char*>("GetFallSpeed"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetFallSpeed)},
        {const_cast<char*>("GetJumpSpeed"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetJumpSpeed)},
        {const_cast<char*>("GetObjectsInRadiusFromClass"), const_cast<char*>("(FI)[LControlObject;"), reinterpret_cast<void*>(&JniCoGetObjectsInRadiusFromClassI)},
        {const_cast<char*>("GetObjectsInRadiusFromClass"), const_cast<char*>("(FLjava/lang/String;)[LControlObject;"), reinterpret_cast<void*>(&JniCoGetObjectsInRadiusFromClassS)},
        {const_cast<char*>("GetObjectsInRadiusOfClass"), const_cast<char*>("(FLjava/lang/String;)[LControlObject;"), reinterpret_cast<void*>(&JniCoGetObjectsInRadiusOfClass)},
        {const_cast<char*>("GetObjectsInRadiusOfFlagsFromClass"), const_cast<char*>("(FILjava/lang/String;)[LControlObject;"), reinterpret_cast<void*>(&JniCoGetObjectsInRadiusOfFlagsFromClass)},
        {const_cast<char*>("GetStampSize"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniCoGetStampSize)},
        {const_cast<char*>("GetWalkAccel"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCoGetWalkAccel)},
        {const_cast<char*>("GetWalkDestSpeed"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCoGetWalkDestSpeed0)},
        {const_cast<char*>("GetWalkDestSpeed"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoGetWalkDestSpeed1)},
        {const_cast<char*>("IsUpdatingPathMap"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniCoIsUpdatingPathMap)},
        {const_cast<char*>("Jump"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoJump)},
        {const_cast<char*>("LoadLocalMatrix"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniCoLoadLocalMatrix)},
        {const_cast<char*>("LoadPathFinder"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniCoLoadPathFinder)},
        {const_cast<char*>("LoadWorldMatrix"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniCoLoadWorldMatrix)},
        {const_cast<char*>("MoveByEllipsoid"), const_cast<char*>("(LVector;)Z"), reinterpret_cast<void*>(&JniCoMoveByEllipsoid)},
        {const_cast<char*>("MoveByEllipsoidPure"), const_cast<char*>("(LVector;)Z"), reinterpret_cast<void*>(&JniCoMoveByEllipsoidPure)},
        {const_cast<char*>("PreservePathMap"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniCoPreservePathMap)},
        {const_cast<char*>("RegisterInInteractionMap"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoRegisterInInteractionMap)},
        {const_cast<char*>("SaveAdditionalMap"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::SaveAdditionalMap">)},
        {const_cast<char*>("SaveLocalMatrix"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniCoSaveLocalMatrix)},
        {const_cast<char*>("SavePathFinder"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniCoSavePathFinder)},
        {const_cast<char*>("SaveWorldMatrix"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniCoSaveWorldMatrix)},
        {const_cast<char*>("SetAbsorber"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetAbsorber)},
        {const_cast<char*>("SetBlobMapFile"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::SetBlobMapFile">)},
        {const_cast<char*>("SetBlobMapRotation"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::SetBlobMapRotation">)},
        {const_cast<char*>("SetBlobMapSize"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::SetBlobMapSize">)},
        {const_cast<char*>("SetBlobMapYExtents"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::SetBlobMapYExtents">)},
        {const_cast<char*>("SetBlobMaterial"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::SetBlobMaterial">)},
        {const_cast<char*>("SetDestDir"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetDestDir)},
        {const_cast<char*>("SetDestination"), const_cast<char*>("(LVector;F)V"), reinterpret_cast<void*>(&JniCoSetDestination)},
        {const_cast<char*>("SetDestinationPos"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetDestinationPos)},
        {const_cast<char*>("SetDestinationRadius"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetDestinationRadius)},
        {const_cast<char*>("SetDestSpeed"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetDestSpeed)},
        {const_cast<char*>("SetDestSpeedDir"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetDestSpeedDir)},
        {const_cast<char*>("SetDestSpeedValue"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetDestSpeedValue)},
        {const_cast<char*>("SetFacingDestDir"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetFacingDestDir)},
        {const_cast<char*>("SetFacingFlag"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniCoSetFacingFlag)},
        {const_cast<char*>("SetFallSpeed"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetFallSpeed)},
        {const_cast<char*>("SetFrictionCross"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetFrictionCross)},
        {const_cast<char*>("SetFrictionWheels"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetFrictionWheels)},
        {const_cast<char*>("SetFrictionWheels2"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetFrictionWheels2)},
        {const_cast<char*>("SetInteraction"), const_cast<char*>("(LControlObject;Z)V"), reinterpret_cast<void*>(&JniCoSetInteraction)},
        {const_cast<char*>("SetJumpMode"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::SetJumpMode">)},
        {const_cast<char*>("SetMagicOffset"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::SetMagicOffset">)},
        {const_cast<char*>("SetMaxFallSpeed"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetMaxFallSpeed)},
        {const_cast<char*>("SetMaxSwing"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetMaxSwing)},
        {const_cast<char*>("SetPortal"), const_cast<char*>("(LControlObject;)V"), reinterpret_cast<void*>(&JniCoSetPortalStub)},
        {const_cast<char*>("SetSpringer"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetSpringer)},
        {const_cast<char*>("SetTestParam"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::SetTestParam">)},
        {const_cast<char*>("SetUpDownhillAngles"), const_cast<char*>("(FFFF)V"), reinterpret_cast<void*>(&JniCoSetUpDownhillAngles)},
        {const_cast<char*>("SetWalkAccel"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetWalkAccel)},
        {const_cast<char*>("SetWalkDestSpeed"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetWalkDestSpeed)},
        {const_cast<char*>("SetWheelsAngle"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoSetWheelsAngle)},
        {const_cast<char*>("SetWorldPosByEllipsoid"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetWorldPosByEllipsoid)},
        {const_cast<char*>("SetWorldPosByEllipsoidPure"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCoSetWorldPosByEllipsoidPure)},
        {const_cast<char*>("UnregisterInInteractionMap"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoUnregisterInInteractionMap)},
        {const_cast<char*>("UpdateAdditionalMap"), const_cast<char*>("(ZI)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"ControlObject::UpdateAdditionalMap">)},
        {const_cast<char*>("UpdatePathMap"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniCoUpdatePathMap1)},
        {const_cast<char*>("UpdatePathMap"), const_cast<char*>("(ZI)V"), reinterpret_cast<void*>(&JniCoUpdatePathMap2)},
        {const_cast<char*>("UpdatePathMap"), const_cast<char*>("(ZIZ)V"), reinterpret_cast<void*>(&JniCoUpdatePathMap3)},
    };

    const jint res = env->RegisterNatives(cls, kControlObjectMethods, static_cast<jint>(std::size(kControlObjectMethods)));
    if (res != JNI_OK || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
        outError = "JNI RegisterNatives('ControlObject') failed with code " + std::to_string(res);
        return false;
    }
    return RegisterControlObjectOdeNatives(cls, outError);
}

void RuntimeJniBridge::RefreshControlObjectWorldTransform(RuntimeControlObject& co) {
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080: propagate parent element world matrices to attached children)
    UpdateWorldTransformRecursive(*this, co);
}

void RuntimeJniBridge::SyncControlObjectCollision(RuntimeControlObject& co) {
    // Synchronize activeOnModule (CControlObject+0x60) & EFlags (_COLLISION=1, _BLOCK_TRACE=8, _BLOCK_MOVE=32)
    // SRC: ChromeEngine2.c:14655, 19301, 56386-56400 (FUN_1005a1e0), 57411-57424 (FUN_1005fa10/FUN_1005fa50)
    auto* mo = FindMeshObject(co.handleId);
    if (!mo || mo->collisionInstanceId == 0u) return;
    auto* mod = ResolveOwnerModule(&co);
    if (!mod) return;
    const size_t idx = static_cast<size_t>(mo->collisionInstanceId - 1u);
    // Each CControlObject updates strictly its own spatial entry; never ignore OOB or overwrite another object's instance
    // SRC: ChromeEngine2.c:56371-56400 (FUN_1005a1e0), 14234-14365 (FUN_100093d0), 14369-14427 (FUN_10009630)
    CHROME_VERIFY(idx < mod->collisionWorld.instances.size(),
                  "SyncControlObjectCollision: out-of-bounds collisionInstanceId");
    auto& inst = mod->collisionWorld.instances[idx];
    CHROME_VERIFY(inst.object_id == co.handleId, "SyncControlObjectCollision: collisionInstanceId owner mismatch");
    inst.enabled = co.activeOnModule && !co.deletedInEngine && ((co.flags & 0x0001u) != 0u);
    inst.blocks_trace = ((co.flags & 0x0008u) != 0u);
    inst.blocks_move = ((co.flags & 0x0020u) != 0u);
    // SRC: ChromeEngine2.c:177992, 19300, JavaChromeEngine/Enums/EFlags.java:63 (_FXPARTICLE_COLLISION = 0x2000)
    inst.blocks_fx_particle = ((co.flags & 0x2000u) != 0u);

    // Sync world transform into RuntimeCollisionWorld so moved dynamic objects (dropped items, doors, etc.)
    // collide and trace at their live world position (SRC: ChromeEngine2.c:56386-56400 FUN_1005a1e0).
    const float sx = (co.scale[0] != 0.0f) ? co.scale[0] : 1.0f;
    const float sy = (co.scale[1] != 0.0f) ? co.scale[1] : 1.0f;
    const float sz = (co.scale[2] != 0.0f) ? co.scale[2] : 1.0f;
    const float worldMat[16] = {
        co.basisRight[0] * sx,   co.basisRight[1] * sx,   co.basisRight[2] * sx,   0.0f,
        co.basisUp[0] * sy,      co.basisUp[1] * sy,      co.basisUp[2] * sy,      0.0f,
        co.basisForward[0] * sz, co.basisForward[1] * sz, co.basisForward[2] * sz, 0.0f,
        co.worldPos[0],          co.worldPos[1],          co.worldPos[2],          1.0f
    };
    bool matChanged = false;
    for (int i = 0; i < 16; ++i) {
        if (std::fabs(inst.world_matrix[i] - worldMat[i]) > 1e-4f) {
            matChanged = true;
            break;
        }
    }
    if (matChanged) {
        mod->collisionWorld.SetInstanceTransform(static_cast<uint32_t>(idx), worldMat);
    }
}

namespace {

// SRC: ChromeEngine2.c:98864-98905 (FUN_100d6290: OBJCOL_FLAG_INTERACTIONONLY = 0x200000 + DAT_1044eac0 bitset)
bool CanControlObjectsInteract(const RuntimeControlObject& objA, const RuntimeControlObject& objB) {
    constexpr uint32_t kInteractionOnlyFlag = 0x200000u; // ECollFlags.OBJCOL_FLAG_INTERACTIONONLY
    const bool aOnly = (objA.collFlags & kInteractionOnlyFlag) != 0u;
    const bool bOnly = (objB.collFlags & kInteractionOnlyFlag) != 0u;
    if (bOnly) {
        if (!objA.inInteractionMap || !objB.inInteractionMap) {
            return false;
        }
        return objA.noInteractHandles.find(objB.handleId) == objA.noInteractHandles.end();
    }
    if (aOnly) {
        if (!objB.inInteractionMap || !objA.inInteractionMap) {
            return false;
        }
        return objB.noInteractHandles.find(objA.handleId) == objB.noInteractHandles.end();
    }
    if (objA.noInteractHandles.find(objB.handleId) != objA.noInteractHandles.end()) {
        return false;
    }
    if (objB.noInteractHandles.find(objA.handleId) != objB.noInteractHandles.end()) {
        return false;
    }
    return true;
}

} // namespace

bool RuntimeJniBridge::MoveControlObjectByEllipsoid(RuntimeControlObject& co,
                                                    const float delta[3],
                                                    bool applyPosition,
                                                    bool* outHitGround,
                                                    float* outActualDelta,
                                                    EllipsoidCollisionHit* outHit,
                                                    bool isGravityStep,
                                                    bool isPure,
                                                    bool ignoreParents) {
    // SRC: ChromeEngine2.c:211315-213030 (FUN_101a19b0/FUN_101a1e90/FUN_101a4130 swept ellipsoid-vs-triangle/terrain/ellipsoid),
    //      ChromeEngine2.c:210818-211310 (FUN_101a0990, FUN_101a0a30, FUN_101a0cb0, FUN_101a0f80, FUN_101a1380),
    //      ChromeEngine2.c:35514-35690 (FUN_100324b0 CTerrain::CollectTriangles)
    if (outHitGround) *outHitGround = false;
    if (outHit) *outHit = EllipsoidCollisionHit{};

    const uint32_t selfHandle = co.handleId;
    const float startPos[3] = {co.worldPos[0], co.worldPos[1], co.worldPos[2]};
    float pos[3] = {startPos[0], startPos[1], startPos[2]};
    bool collided = false;

    // SRC: ChromeEngine2.c:211351 (early-out if |delta|^2 < 1e-6)
    if (delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2] < 1e-6f) {
        if (outActualDelta) {
            outActualDelta[0] = 0.0f;
            outActualDelta[1] = 0.0f;
            outActualDelta[2] = 0.0f;
        }
        return false;
    }

    // Exact ellipsoid dimensions from MeshObject.SetEllipsoid(fRadius, fHeight, fYPos)
    // SRC: ChromeEngine2.c:211358-211367 (FUN_101a19b0: rad=(fRadius, fHeight*0.5, fRadius), center offset=(0, fYPos, 0))
    float radius = 35.0f;
    float height = 185.0f;
    float yPos = 92.5f;
    if (const auto* mo = FindMeshObject(selfHandle)) {
        if (mo->ellipsoid[0] > 0.0f && mo->ellipsoid[1] > 0.0f) {
            radius = mo->ellipsoid[0];
            height = mo->ellipsoid[1];
            yPos = mo->ellipsoid[2];
        }
    }
    const float halfH = height * 0.5f;
    const float climbCos = std::cos(std::clamp(co.maxClimbAngle, 5.0f, 89.0f) * (3.14159265f / 180.0f));
    const float rad[3] = {radius, halfH, radius};
    const float invRad[3] = {1.0f / radius, 1.0f / halfH, 1.0f / radius};

    if (auto* mod = ResolveOwnerModule(&co)) {
        float ePos[3] = {startPos[0], startPos[1] + yPos, startPos[2]};
        float vel[3] = {delta[0], delta[1], delta[2]};
        const uint32_t effectiveAction = isGravityStep ? 0x30u : (co.collFlags & 0xF0u);
        bool autoAttachChanged = false;
        uint32_t autoAttachTarget = 0u;
        bool autoAttachSetFlag = false;

        // Optional ancestor set when ignoreParents is true
        std::unordered_set<uint32_t> ignoredParents;
        if (ignoreParents) {
            uint32_t p = co.parentHandle;
            for (int depth = 0; p != 0u && depth < 32; ++depth) {
                ignoredParents.insert(p);
                auto* pco = FindControlObject(p);
                p = pco ? pco->parentHandle : 0u;
            }
        }

        // SRC: ChromeEngine2.c:211386-211465 (OBJCOL_FLAG_NOTERRAIN=0x1000, NOOBJECTS=0x2000, NOTREES=0x4000)
        const bool wantTerrain = mod->terrainSampler.IsValid() &&
                                 (co.collFlags & 0x1000u) == 0u &&
                                 terrainBlocksMove_;
        const bool wantObjects = (co.collFlags & 0x2000u) == 0u && objectsBlockMove_;
        const bool wantTrees   = (co.collFlags & 0x4000u) == 0u && treesBlockMove_;

        const float padX = rad[0] * 1.5f;
        const float padY = rad[1] * 1.5f + ((effectiveAction == 0x30u) ? 0.5f : 0.0f);
        const float padZ = rad[2] * 1.5f;
        const chrome::scene::Vec3 aabbMin{
            std::min(ePos[0], ePos[0] + vel[0]) - padX,
            std::min(ePos[1], ePos[1] + vel[1]) - padY,
            std::min(ePos[2], ePos[2] + vel[2]) - padZ
        };
        const chrome::scene::Vec3 aabbMax{
            std::max(ePos[0], ePos[0] + vel[0]) + padX,
            std::max(ePos[1], ePos[1] + vel[1]) + padY,
            std::max(ePos[2], ePos[2] + vel[2]) + padZ
        };

        auto& tris = physScratchTris_;
        tris.clear();

        // 1a. Collect terrain triangles into the sweep buffer (FUN_100324b0:35589-35635)
        if (wantTerrain) {
            const auto& ts = mod->terrainSampler;
            const float cellX = ts.size_x / static_cast<float>(ts.width - 1u);
            const float cellZ = ts.size_z / static_cast<float>(ts.height - 1u);
            if (cellX > 0.0f && cellZ > 0.0f) {
                int32_t cx0 = static_cast<int32_t>(std::floor(aabbMin.x / cellX));
                int32_t cx1 = static_cast<int32_t>(std::floor(aabbMax.x / cellX));
                int32_t cz0 = static_cast<int32_t>(std::floor(aabbMin.z / cellZ));
                int32_t cz1 = static_cast<int32_t>(std::floor(aabbMax.z / cellZ));
                const int32_t maxCx = static_cast<int32_t>(ts.width) - 2;
                const int32_t maxCz = static_cast<int32_t>(ts.height) - 2;
                if (cx1 >= 0 && cx0 <= maxCx && cz1 >= 0 && cz0 <= maxCz) {
                    cx0 = std::clamp(cx0, 0, maxCx);
                    cx1 = std::clamp(cx1, 0, maxCx);
                    cz0 = std::clamp(cz0, 0, maxCz);
                    cz1 = std::clamp(cz1, 0, maxCz);

                    auto pushTerrainTri = [&](const chrome::scene::Vec3& a,
                                              const chrome::scene::Vec3& b,
                                              const chrome::scene::Vec3& c) {
                        chrome::scene::Vec3 n = chrome::scene::Vec3Cross(
                            chrome::scene::Vec3Sub(b, a), chrome::scene::Vec3Sub(c, a));
                        const float nLen = chrome::scene::Vec3Length(n);
                        if (nLen < 1e-6f) return;
                        n = chrome::scene::Vec3Scale(n, 1.0f / nLen);
                        chrome::scene::WorldTriangle wt{};
                        if (n.y < 0.0f) {
                            wt.v0 = a; wt.v1 = c; wt.v2 = b;
                            wt.normal = chrome::scene::Vec3Scale(n, -1.0f);
                        } else {
                            wt.v0 = a; wt.v1 = b; wt.v2 = c;
                            wt.normal = n;
                        }
                        wt.mat_flags = 0u;
                        wt.surface_id = 0;
                        wt.object_id = 0u;
                        tris.push_back(wt);
                    };

                    for (int32_t cz = cz0; cz <= cz1; ++cz) {
                        const float z0 = static_cast<float>(cz) * cellZ;
                        const float z1 = static_cast<float>(cz + 1) * cellZ;
                        const size_t row0 = static_cast<size_t>(cz) * ts.width;
                        const size_t row1 = static_cast<size_t>(cz + 1) * ts.width;
                        for (int32_t cx = cx0; cx <= cx1; ++cx) {
                            const float h00 = ts.heights[row0 + static_cast<size_t>(cx)] * ts.height_scale;
                            const float h10 = ts.heights[row0 + static_cast<size_t>(cx + 1)] * ts.height_scale;
                            const float h01 = ts.heights[row1 + static_cast<size_t>(cx)] * ts.height_scale;
                            const float h11 = ts.heights[row1 + static_cast<size_t>(cx + 1)] * ts.height_scale;
                            const float cellMinY = std::min({h00, h10, h01, h11});
                            const float cellMaxY = std::max({h00, h10, h01, h11});
                            if (cellMaxY < aabbMin.y || cellMinY > aabbMax.y) {
                                continue;
                            }
                            const float x0 = static_cast<float>(cx) * cellX;
                            const float x1 = static_cast<float>(cx + 1) * cellX;
                            const chrome::scene::Vec3 p00{x0, h00, z0};
                            const chrome::scene::Vec3 p10{x1, h10, z0};
                            const chrome::scene::Vec3 p01{x0, h01, z1};
                            const chrome::scene::Vec3 p11{x1, h11, z1};
                            // Alternating cell diagonal: ((cx ^ cz) & 1) == 0 (FUN_100324b0:35589-35635)
                            if (((cx ^ cz) & 1) == 0) {
                                pushTerrainTri(p00, p01, p11);
                                pushTerrainTri(p00, p11, p10);
                            } else {
                                pushTerrainTri(p00, p01, p10);
                                pushTerrainTri(p10, p01, p11);
                            }
                        }
                    }
                }
            }
        }

        // 1b. Collect static octree + animated element collision triangles from collisionWorld
        // SRC: ChromeEngine2.c:28178-28600 (FUN_10025d90: include anim_meshes, skip hidden/disabled/types 2,3,4)
        const size_t terrainTriCount = tris.size();
        if (!mod->collisionWorld.Empty() && (wantObjects || wantTrees)) {
            chrome::scene::ElementMatrixProvider elemProvider =
                [&](uint32_t objId, uint32_t elemIdx, float outElemWorldMat[16]) -> bool {
                    auto* mo = FindMeshObject(objId);
                    if (!mo || mo->deletedInEngine || !mo->activeOnModule) return false;
                    const auto* mesh = GetCached3da(mo->meshAssetId);
                    if (!mesh || elemIdx >= mesh->elements.size()) return false;
                    if (elemIdx < mo->hiddenElements.size() && mo->hiddenElements[elemIdx]) return false;
                    if (elemIdx < mo->elementCollisionEnabled.size() && !mo->elementCollisionEnabled[elemIdx]) return false;
                    const uint32_t etype = mesh->elements[elemIdx].type;
                    if (etype == 2u || etype == 3u || etype == 4u) return false;
                    return ComputeMeshElementWorldMatrix(*mo, static_cast<int32_t>(elemIdx), outElemWorldMat);
                };
            mod->collisionWorld.CollectTrianglesInAabb(
                aabbMin, aabbMax, tris, selfHandle, wantObjects, wantTrees, elemProvider);
        }

        // 1c. Gather ellipsoid-vs-ellipsoid candidates (active visible _BLOCK_MOVE CMeshObjects without mesh/octree collision)
        // SRC: ChromeEngine2.c:15050-15155 (FUN_1000a610 CObjectContainer::QueryAabb),
        //      210982-211112 (FUN_101a0f80), 211413 (spatial query mask 0x21 = _BLOCK_MOVE|_VISIBLE),
        //      211455 (IsOfType(0x4001) == CMeshObject, ChromeEngine2.c:60207), 211457 (collType 1/2 -> mesh triangles)
        struct EllipsoidCandidate {
            uint32_t objectId = 0;
            float cx = 0.0f, cy = 0.0f, cz = 0.0f;
            float radius = 35.0f;
            float halfH = 92.5f;
        };
        std::vector<EllipsoidCandidate> ellCandidates;
        if (wantObjects) {
            if (mod->ellipsoidGrid.valid) {
                mod->ellipsoidGrid.QueryAabb(aabbMin.x, aabbMin.y, aabbMin.z,
                                             aabbMax.x, aabbMax.y, aabbMax.z,
                                             physScratchEllIndices_);
                for (uint32_t entryIdx : physScratchEllIndices_) {
                    if (entryIdx >= mod->ellipsoidGrid.entries.size()) continue;
                    const auto& ge = mod->ellipsoidGrid.entries[entryIdx];
                    if (ge.objectId == selfHandle) continue;
                    if (ignoreParents && ignoredParents.count(ge.objectId) != 0u) continue;
                    auto* other = FindControlObject(ge.objectId);
                    if (!other || other->deletedInEngine || !other->activeOnModule) continue;
                    if ((other->flags & 0x0021u) != 0x0021u) continue;
                    if (!CanControlObjectsInteract(co, *other)) continue;
                    ellCandidates.push_back({ge.objectId, ge.cx, ge.cy, ge.cz, ge.radius, ge.halfH});
                }
            } else {
                for (uint32_t otherH : mod->controlObjectIds) {
                    if (otherH == selfHandle) continue;
                    if (ignoreParents && ignoredParents.count(otherH) != 0u) continue;
                    auto* other = FindControlObject(otherH);
                    if (!other || other->deletedInEngine || !other->activeOnModule) continue;
                    if ((other->flags & 0x0021u) != 0x0021u) continue; // EFlags._BLOCK_MOVE (0x20) | _VISIBLE (0x01)
                    const auto* omo = FindMeshObject(otherH);
                    if (!omo) continue; // Only CMeshObject (0x4001) participates in ellipsoid-vs-ellipsoid collision
                    const uint32_t otherCollType = other->collFlags & 0x000Fu;
                    if (otherCollType == 1u || otherCollType == 2u) continue; // Mesh/octree handled via triangles
                    if (omo->collisionInstanceId != 0u) continue; // Already represented by octree/anim_mesh in collisionWorld
                    if (!CanControlObjectsInteract(co, *other)) continue;

                    float oRad = 35.0f;
                    float oHalfH = 92.5f;
                    float oYPos = 92.5f;
                    if (omo->ellipsoid[0] > 0.0f && omo->ellipsoid[1] > 0.0f) {
                        oRad = omo->ellipsoid[0];
                        oHalfH = omo->ellipsoid[1] * 0.5f;
                        oYPos = omo->ellipsoid[2];
                    }
                    const float ocx = other->worldPos[0];
                    const float ocy = other->worldPos[1] + oYPos;
                    const float ocz = other->worldPos[2];
                    if (ocx + oRad < aabbMin.x || ocx - oRad > aabbMax.x ||
                        ocy + oHalfH < aabbMin.y || ocy - oHalfH > aabbMax.y ||
                        ocz + oRad < aabbMin.z || ocz - oRad > aabbMax.z) {
                        continue;
                    }
                    ellCandidates.push_back({otherH, ocx, ocy, ocz, oRad, oHalfH});
                }
            }
        }

        const bool recordDiag = (!isGravityStep && !isPure);
        bool diagRecordedHit = false;
        if (recordDiag) {
            co.diagLastTriCount = static_cast<int32_t>(tris.size());
            co.diagLastEllCount = static_cast<int32_t>(ellCandidates.size());
            co.diagLastMoveReqLen = std::sqrt(delta[0] * delta[0] + delta[2] * delta[2]);
            co.diagLastHitKind = "none";
            co.diagLastHitObjId = 0u;
            co.diagLastHitNormal[0] = 0.0f;
            co.diagLastHitNormal[1] = 0.0f;
            co.diagLastHitNormal[2] = 0.0f;
            co.diagLastHitPoint[0] = 0.0f;
            co.diagLastHitPoint[1] = 0.0f;
            co.diagLastHitPoint[2] = 0.0f;
        }

        if (!tris.empty() || !ellCandidates.empty()) {
            // Closest point on segment [a, b] to point p (FUN_101a0e20 called by FUN_101a0cb0)
            // SRC: ChromeEngine2.c:210903-210945 (FUN_101a0cb0)
            auto closestPointOnSegment = [](const float p[3], const float a[3], const float b[3], float out[3]) {
                const float abx = b[0] - a[0], aby = b[1] - a[1], abz = b[2] - a[2];
                const float abLenSq = abx * abx + aby * aby + abz * abz;
                float t = 0.0f;
                if (abLenSq > 0.0f) {
                    t = ((p[0] - a[0]) * abx + (p[1] - a[1]) * aby + (p[2] - a[2]) * abz) / abLenSq;
                    t = std::clamp(t, 0.0f, 1.0f);
                }
                out[0] = a[0] + t * abx;
                out[1] = a[1] + t * aby;
                out[2] = a[2] + t * abz;
            };

            // SRC: ChromeEngine2.c:211473 (outer slide loop: max 4 iterations, local_90 <= 3)
            for (int slideIter = 0; slideIter < 4; ++slideIter) {
                // SRC: ChromeEngine2.c:211600-211605 (case 0x30 downward bias -0.2 & velocity length threshold 1e-6)
                if (effectiveAction == 0x30u) {
                    vel[1] -= 0.2f;
                }
                if (vel[0] * vel[0] + vel[1] * vel[1] + vel[2] * vel[2] < 1e-6f) {
                    if (effectiveAction == 0x30u) {
                        vel[1] += 0.2f;
                    }
                    break;
                }

                // Scale center & velocity into ellipsoid unit-sphere space (ChromeEngine2.c:211648-211653)
                float p[3] = {ePos[0] * invRad[0], ePos[1] * invRad[1], ePos[2] * invRad[2]};
                float v[3] = {vel[0] * invRad[0], vel[1] * invRad[1], vel[2] * invRad[2]};
                const float vLen = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);

                float bestT = 1e20f;
                bool anyHit = false;
                float bestHitPt[3] = {0.0f, 0.0f, 0.0f};
                float bestTriN[3] = {0.0f, 1.0f, 0.0f};
                uint32_t bestObjId = 0u;
                const char* bestHitSource = "none";

                for (size_t ti = 0; ti < tris.size(); ++ti) {
                    const auto& tri = tris[ti];
                    if ((tri.mat_flags & chrome::scene::kSurfaceFlagNoBlockMove) != 0u) {
                        continue;
                    }
                    if (tri.object_id != 0u) {
                        if (ignoreParents && ignoredParents.count(tri.object_id) != 0u) {
                            continue;
                        }
                        // SRC: ChromeEngine2.c:98864-98905 (FUN_100d6290: interaction map & OBJCOL_FLAG_INTERACTIONONLY 0x200000)
                        if (const auto* otherCo = FindControlObject(tri.object_id)) {
                            if (!CanControlObjectsInteract(co, *otherCo)) {
                                continue;
                            }
                        } else if (!co.noInteractHandles.empty() &&
                                   co.noInteractHandles.find(tri.object_id) != co.noInteractHandles.end()) {
                            continue;
                        }
                    }

                    // Transform triangle to ellipsoid space & compute unit normal
                    const float tv0[3] = {tri.v0.x * invRad[0], tri.v0.y * invRad[1], tri.v0.z * invRad[2]};
                    const float tv1[3] = {tri.v1.x * invRad[0], tri.v1.y * invRad[1], tri.v1.z * invRad[2]};
                    const float tv2[3] = {tri.v2.x * invRad[0], tri.v2.y * invRad[1], tri.v2.z * invRad[2]};
                    const float e1[3] = {tv1[0] - tv0[0], tv1[1] - tv0[1], tv1[2] - tv0[2]};
                    const float e2[3] = {tv2[0] - tv0[0], tv2[1] - tv0[1], tv2[2] - tv0[2]};
                    float n[3] = {
                        e1[1] * e2[2] - e1[2] * e2[1],
                        e1[2] * e2[0] - e1[0] * e2[2],
                        e1[0] * e2[1] - e1[1] * e2[0]
                    };
                    const float nLen = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                    if (nLen <= 0.0f) {
                        continue;
                    }
                    n[0] /= nLen;
                    n[1] /= nLen;
                    n[2] /= nLen;

                    // SRC: ChromeEngine2.c:211673-211678 (flip normal if facing same direction as velocity)
                    if (v[0] * n[0] + v[1] * n[1] + v[2] * n[2] > 0.0f) {
                        n[0] = -n[0];
                        n[1] = -n[1];
                        n[2] = -n[2];
                    }

                    // SRC: ChromeEngine2.c:210818, 211679-211705 (FUN_101a0990 signed dist, FUN_101a0a30 plane hit)
                    const float signedDist =
                        (p[0] - tv0[0]) * n[0] + (p[1] - tv0[1]) * n[1] + (p[2] - tv0[2]) * n[2];
                    float planePt[3];
                    if (std::fabs(signedDist) >= 1.0001f) {
                        const float sp[3] = {p[0] - n[0], p[1] - n[1], p[2] - n[2]};
                        const float denom = n[0] * v[0] + n[1] * v[1] + n[2] * v[2];
                        if (std::fabs(denom) < 0.0001f) {
                            continue;
                        }
                        const float tPlane =
                            ((tv0[0] - sp[0]) * n[0] + (tv0[1] - sp[1]) * n[1] + (tv0[2] - sp[2]) * n[2]) / denom;
                        if (tPlane < -0.0001f) {
                            continue;
                        }
                        planePt[0] = sp[0] + tPlane * v[0];
                        planePt[1] = sp[1] + tPlane * v[1];
                        planePt[2] = sp[2] + tPlane * v[2];
                    } else {
                        planePt[0] = p[0] - signedDist * n[0];
                        planePt[1] = p[1] - signedDist * n[1];
                        planePt[2] = p[2] - signedDist * n[2];
                    }

                    // Point-in-triangle check; if outside, clamp to perimeter (FUN_101a0cb0)
                    // SRC: ChromeEngine2.c:211706-211750, 210903-210945
                    auto edgeSidePos = [&](const float a[3], const float b[3]) -> bool {
                        const float ex = b[0] - a[0], ey = b[1] - a[1], ez = b[2] - a[2];
                        const float px = planePt[0] - a[0], py = planePt[1] - a[1], pz = planePt[2] - a[2];
                        const float cx = py * ez - pz * ey;
                        const float cy = pz * ex - px * ez;
                        const float cz = px * ey - py * ex;
                        return (cx * n[0] + cy * n[1] + cz * n[2]) > 0.0f;
                    };
                    const bool s0 = edgeSidePos(tv0, tv1);
                    const bool s1 = edgeSidePos(tv1, tv2);
                    const bool s2 = edgeSidePos(tv2, tv0);
                    if (!(s0 == s1 && s0 == s2)) {
                        float c0[3], c1[3], c2[3];
                        closestPointOnSegment(planePt, tv0, tv1, c0);
                        closestPointOnSegment(planePt, tv1, tv2, c1);
                        closestPointOnSegment(planePt, tv2, tv0, c2);
                        auto distSq3 = [](const float a[3], const float b[3]) {
                            const float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
                            return dx * dx + dy * dy + dz * dz;
                        };
                        const float d0 = distSq3(planePt, c0);
                        const float d1 = distSq3(planePt, c1);
                        const float d2 = distSq3(planePt, c2);
                        if (d1 <= d0 && d1 < d2) {
                            std::memcpy(planePt, c1, sizeof(planePt));
                        } else if (d0 < d1 && d0 < d2) {
                            std::memcpy(planePt, c0, sizeof(planePt));
                        } else {
                            std::memcpy(planePt, c2, sizeof(planePt));
                        }
                    }

                    // Ray from planePt along -v against unit sphere centered at p (FUN_101a4090)
                    // SRC: ChromeEngine2.c:211751-211785, 212369-212385
                    const float negV[3] = {-v[0], -v[1], -v[2]};
                    const float rel[3] = {planePt[0] - p[0], planePt[1] - p[1], planePt[2] - p[2]};
                    const float a = negV[0] * negV[0] + negV[1] * negV[1] + negV[2] * negV[2];
                    const float b = rel[0] * negV[0] + rel[1] * negV[1] + rel[2] * negV[2];
                    const float c = (rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]) - 1.0f;
                    const float disc = b * b - c * a;
                    if (disc < 0.0f || a <= 0.0f) {
                        continue;
                    }
                    float tHit = (-std::sqrt(disc) - b) / a;
                    if (tHit * vLen > -0.5f && tHit < 1.0001f) {
                        if (tHit < 0.0f) {
                            tHit = 0.0f;
                        }
                        if (tHit < bestT) {
                            bestT = tHit;
                            anyHit = true;
                            std::memcpy(bestHitPt, planePt, sizeof(bestHitPt));
                            std::memcpy(bestTriN, n, sizeof(bestTriN));
                            bestObjId = tri.object_id;
                            bestHitSource = (ti < terrainTriCount) ? "terrain"
                                            : (tri.object_id != 0u ? "mesh" : "static/tree");
                        }
                    }
                }

                // Ellipsoid-vs-ellipsoid sweep (FUN_101a0f80:210982-211112)
                for (const auto& cand : ellCandidates) {
                    const float sumR = rad[0] + cand.radius;
                    const float sumY = rad[1] + cand.halfH;
                    const float dy0 = ePos[1] - cand.cy;
                    const float vy = vel[1];
                    float tY0 = 0.0f, tY1 = 1.0f;
                    if (std::fabs(vy) < 1e-6f) {
                        if (std::fabs(dy0) > sumY) continue;
                    } else {
                        const float ta = (-sumY - dy0) / vy;
                        const float tb = (sumY - dy0) / vy;
                        tY0 = std::min(ta, tb);
                        tY1 = std::max(ta, tb);
                    }
                    const float dx0 = ePos[0] - cand.cx;
                    const float dz0 = ePos[2] - cand.cz;
                    const float vx = vel[0];
                    const float vz = vel[2];
                    const float A = vx * vx + vz * vz;
                    const float B = 2.0f * (dx0 * vx + dz0 * vz);
                    const float C = dx0 * dx0 + dz0 * dz0 - sumR * sumR;
                    float tXZ0 = 0.0f, tXZ1 = 1.0f;
                    if (A < 1e-8f) {
                        if (C > 0.0f) continue;
                    } else {
                        const float disc = B * B - 4.0f * A * C;
                        if (disc < 0.0f) continue;
                        const float sq = std::sqrt(disc);
                        tXZ0 = (-B - sq) / (2.0f * A);
                        tXZ1 = (-B + sq) / (2.0f * A);
                    }
                    const float tEnter = std::max({0.0f, tY0, tXZ0});
                    const float tExit = std::min({1.0f, tY1, tXZ1});
                    if (tEnter > tExit || tEnter >= 1.0f || tEnter >= bestT) {
                        continue;
                    }
                    const float cxAt = (ePos[0] + tEnter * vx) - cand.cx;
                    const float cyAt = (ePos[1] + tEnter * vy) - cand.cy;
                    const float czAt = (ePos[2] + tEnter * vz) - cand.cz;
                    float wn[3] = {0.0f, 1.0f, 0.0f};
                    if (tY0 > tXZ0 && tY0 >= 0.0f) {
                        wn[0] = 0.0f;
                        wn[1] = (cyAt >= 0.0f) ? 1.0f : -1.0f;
                        wn[2] = 0.0f;
                    } else {
                        const float rLen = std::sqrt(cxAt * cxAt + czAt * czAt);
                        if (rLen > 1e-5f) {
                            wn[0] = cxAt / rLen;
                            wn[1] = 0.0f;
                            wn[2] = czAt / rLen;
                        } else {
                            wn[0] = 1.0f; wn[1] = 0.0f; wn[2] = 0.0f;
                        }
                    }
                    // Only block when approaching or grazing into the other ellipsoid
                    if (vel[0] * wn[0] + vel[1] * wn[1] + vel[2] * wn[2] >= 0.0f) {
                        continue;
                    }
                    bestT = tEnter;
                    anyHit = true;
                    bestObjId = cand.objectId;
                    bestHitSource = "ellipsoid";
                    const float hitW[3] = {
                        (ePos[0] + tEnter * vx) - wn[0] * rad[0],
                        (ePos[1] + tEnter * vy) - wn[1] * rad[1],
                        (ePos[2] + tEnter * vz) - wn[2] * rad[2]
                    };
                    bestHitPt[0] = hitW[0] * invRad[0];
                    bestHitPt[1] = hitW[1] * invRad[1];
                    bestHitPt[2] = hitW[2] * invRad[2];
                    // Store ellipsoid-space normal so worldN = normalize(bestTriN * invRad) recovers wn
                    float en[3] = {wn[0] * rad[0], wn[1] * rad[1], wn[2] * rad[2]};
                    const float enLen = std::sqrt(en[0] * en[0] + en[1] * en[1] + en[2] * en[2]);
                    if (enLen > 1e-6f) {
                        bestTriN[0] = en[0] / enLen;
                        bestTriN[1] = en[1] / enLen;
                        bestTriN[2] = en[2] / enLen;
                    } else {
                        bestTriN[0] = wn[0]; bestTriN[1] = wn[1]; bestTriN[2] = wn[2];
                    }
                }

                if (!anyHit) {
                    // SRC: ChromeEngine2.c:211808-211825 (no collision: advance full velocity, undo -0.2 bias)
                    ePos[0] = (p[0] + v[0]) * rad[0];
                    ePos[1] = (p[1] + v[1]) * rad[1];
                    ePos[2] = (p[2] + v[2]) * rad[2];
                    if (effectiveAction == 0x30u) {
                        ePos[1] += 0.2f;
                    }
                    break;
                }

                collided = true;
                // World-space triangle normal (ChromeEngine2.c:211854-211867)
                float worldN[3] = {
                    bestTriN[0] * invRad[0],
                    bestTriN[1] * invRad[1],
                    bestTriN[2] * invRad[2]
                };
                const float wnLen = std::sqrt(worldN[0] * worldN[0] + worldN[1] * worldN[1] + worldN[2] * worldN[2]);
                if (wnLen > 0.0f) {
                    worldN[0] /= wnLen;
                    worldN[1] /= wnLen;
                    worldN[2] /= wnLen;
                }

                const float hitWorldPt[3] = {
                    bestHitPt[0] * rad[0],
                    bestHitPt[1] * rad[1],
                    bestHitPt[2] * rad[2]
                };
                const float moveW[3] = {bestT * vel[0], bestT * vel[1], bestT * vel[2]};

                // Ellipsoid normal for OBJCOL_FLAG_ELLNORMAL (0x40000) (FUN_101a1380:211114-211310)
                float ellN[3] = {
                    (hitWorldPt[0] - ePos[0]) * invRad[0],
                    (hitWorldPt[1] - ePos[1]) * invRad[1],
                    (hitWorldPt[2] - ePos[2]) * invRad[2]
                };
                const float ellNLen = std::sqrt(ellN[0] * ellN[0] + ellN[1] * ellN[1] + ellN[2] * ellN[2]);
                if (ellNLen > 1e-6f) {
                    ellN[0] /= ellNLen;
                    ellN[1] /= ellNLen;
                    ellN[2] /= ellNLen;
                } else {
                    std::memcpy(ellN, worldN, sizeof(ellN));
                }

                EllipsoidCollisionHit curHit{};
                curHit.hasHit = true;
                curHit.objectId = bestObjId;
                std::memcpy(curHit.point, hitWorldPt, sizeof(curHit.point));
                std::memcpy(curHit.normal, worldN, sizeof(curHit.normal));
                std::memcpy(curHit.ellNormal, ellN, sizeof(curHit.ellNormal));
                std::memcpy(curHit.moveVec, moveW, sizeof(curHit.moveVec));

                if (outHit && (!outHit->hasHit || (outHit->objectId == 0u && bestObjId != 0u))) {
                    *outHit = curHit;
                }
                if (recordDiag && !diagRecordedHit) {
                    diagRecordedHit = true;
                    co.diagLastHitKind = bestHitSource;
                    co.diagLastHitObjId = bestObjId;
                    std::memcpy(co.diagLastHitNormal, worldN, sizeof(co.diagLastHitNormal));
                    std::memcpy(co.diagLastHitPoint, hitWorldPt, sizeof(co.diagLastHitPoint));
                }

                auto* otherCo = (bestObjId != 0u) ? FindControlObject(bestObjId) : nullptr;

                // PASS_THROUGH (other.collFlags & 0x20000) (SRC: ChromeEngine2.c:211870-211910)
                if (otherCo && (otherCo->collFlags & 0x20000u) != 0u) {
                    ePos[0] += moveW[0] + 0.02f * worldN[0];
                    ePos[1] += moveW[1] + 0.02f * worldN[1];
                    ePos[2] += moveW[2] + 0.02f * worldN[2];
                    const float rem = std::max(0.0f, 1.0f - bestT);
                    vel[0] *= rem;
                    vel[1] *= rem;
                    vel[2] *= rem;
                    if (!isPure) {
                        DispatchControlObjectCollisionHandler(co, curHit, true);
                        if (!FindControlObject(selfHandle) || co.deletedInEngine) break;
                    }
                    continue;
                }

                // AUTOATTACH_PLATFORM (co.collFlags & 0x2000000) (SRC: ChromeEngine2.c:211920-211936 FUN_101a1e90)
                if ((co.collFlags & 0x2000000u) != 0u) {
                    if (otherCo && (otherCo->flags & 0x20480u) != 0u &&
                        (otherCo->collFlags & 0x4000000u) == 0u) {
                        autoAttachChanged = true;
                        autoAttachTarget = otherCo->handleId;
                        autoAttachSetFlag = true;
                    } else {
                        autoAttachChanged = true;
                        autoAttachTarget = 0u;
                        autoAttachSetFlag = false;
                    }
                }

                if (effectiveAction == 0x00u) {
                    // OBJCOL_ACTION_STOP (0x00) (SRC: ChromeEngine2.c:211948-211969)
                    ePos[0] += moveW[0] + 0.02f * worldN[0];
                    ePos[1] += moveW[1] + 0.02f * worldN[1];
                    ePos[2] += moveW[2] + 0.02f * worldN[2];
                    if (worldN[1] >= climbCos && outHitGround) *outHitGround = true;
                    if (!isPure) {
                        DispatchControlObjectCollisionHandler(co, curHit, true);
                    }
                    break;
                } else if (effectiveAction == 0x20u) {
                    // OBJCOL_ACTION_BOUNCE (0x20) (SRC: ChromeEngine2.c:212040-212095, FUN_100596a0)
                    ePos[0] += moveW[0] + 0.02f * worldN[0];
                    ePos[1] += moveW[1] + 0.02f * worldN[1];
                    ePos[2] += moveW[2] + 0.02f * worldN[2];
                    const float rem = std::max(0.0f, 1.0f - bestT);
                    const float remV[3] = {vel[0] * rem, vel[1] * rem, vel[2] * rem};
                    const float dotV = remV[0] * worldN[0] + remV[1] * worldN[1] + remV[2] * worldN[2];
                    vel[0] = remV[0] - 2.0f * dotV * worldN[0];
                    vel[1] = remV[1] - 2.0f * dotV * worldN[1];
                    vel[2] = remV[2] - 2.0f * dotV * worldN[2];
                    // Reflect co.speed as well (FUN_100596a0)
                    const float dotS = co.speed[0] * worldN[0] + co.speed[1] * worldN[1] + co.speed[2] * worldN[2];
                    if (dotS < 0.0f) {
                        co.speed[0] -= 2.0f * dotS * worldN[0];
                        co.speed[1] -= 2.0f * dotS * worldN[1];
                        co.speed[2] -= 2.0f * dotS * worldN[2];
                    }
                    if (!isPure) {
                        DispatchControlObjectCollisionHandler(co, curHit, true);
                        if (!FindControlObject(selfHandle) || co.deletedInEngine) break;
                    }
                    continue;
                } else if (effectiveAction == 0x30u) {
                    // SRC: ChromeEngine2.c:212098-212260 (case 0x30: gravity step, slope slide 0x100000, AUTOATTACH 0x80000)
                    const float moveE[3] = {bestT * v[0], bestT * v[1], bestT * v[2]};
                    ePos[0] = (p[0] + moveE[0]) * rad[0];
                    ePos[1] = (p[1] + moveE[1]) * rad[1];
                    ePos[2] = (p[2] + moveE[2]) * rad[2];
                    if (moveE[1] * rad[1] < -0.2f) {
                        ePos[1] += 0.2f;
                    }
                    ePos[1] += 0.0001f;

                    if ((co.collFlags & 0x100000u) != 0u && worldN[1] < climbCos) {
                        // Slide down steep slope with 0.85 factor (FUN_101a1e90:212160-212210)
                        const float rem = std::max(0.0f, 1.0f - bestT);
                        const float remV[3] = {vel[0] * rem, vel[1] * rem, vel[2] * rem};
                        const float dotN = remV[0] * worldN[0] + remV[1] * worldN[1] + remV[2] * worldN[2];
                        vel[0] = remV[0] - 0.85f * dotN * worldN[0];
                        vel[1] = remV[1] - 0.85f * dotN * worldN[1];
                        vel[2] = remV[2] - 0.85f * dotN * worldN[2];
                        continue;
                    }

                    if ((co.collFlags & 0x80000u) != 0u) {
                        if (otherCo && (otherCo->collFlags & 0x4000000u) == 0u && worldN[1] >= climbCos) {
                            autoAttachChanged = true;
                            autoAttachTarget = otherCo->handleId;
                        } else if (co.parentHandle != 0u) {
                            autoAttachChanged = true;
                            autoAttachTarget = 0u;
                        }
                    }
                    if (outHitGround) *outHitGround = true;
                    break;
                } else {
                    // SRC: ChromeEngine2.c:211970-212038 (case 0x10 OBJCOL_ACTION_SLIDE)
                    const float moveE[3] = {bestT * v[0], bestT * v[1], bestT * v[2]};
                    p[0] += moveE[0];
                    p[1] += moveE[1];
                    p[2] += moveE[2];
                    float slideN[3] = {p[0] - bestHitPt[0], p[1] - bestHitPt[1], p[2] - bestHitPt[2]};
                    const float snLen = std::sqrt(slideN[0] * slideN[0] + slideN[1] * slideN[1] + slideN[2] * slideN[2]);
                    if (snLen > 0.0f) {
                        slideN[0] /= snLen;
                        slideN[1] /= snLen;
                        slideN[2] /= snLen;
                    }
                    p[0] += slideN[0] * 0.005f;
                    p[1] += slideN[1] * 0.005f;
                    p[2] += slideN[2] * 0.005f;

                    const float dest[3] = {
                        (bestHitPt[0] - moveE[0]) + v[0],
                        (bestHitPt[1] - moveE[1]) + v[1],
                        (bestHitPt[2] - moveE[2]) + v[2]
                    };
                    const float distPlane =
                        (dest[0] - bestHitPt[0]) * slideN[0] +
                        (dest[1] - bestHitPt[1]) * slideN[1] +
                        (dest[2] - bestHitPt[2]) * slideN[2];
                    const float newV[3] = {
                        (dest[0] - distPlane * slideN[0]) - bestHitPt[0],
                        (dest[1] - distPlane * slideN[1]) - bestHitPt[1],
                        (dest[2] - distPlane * slideN[2]) - bestHitPt[2]
                    };
                    ePos[0] = p[0] * rad[0];
                    ePos[1] = p[1] * rad[1];
                    ePos[2] = p[2] * rad[2];
                    vel[0] = newV[0] * rad[0];
                    vel[1] = newV[1] * rad[1];
                    vel[2] = newV[2] * rad[2];

                    if (worldN[1] >= climbCos) {
                        if (outHitGround) *outHitGround = true;
                    }

                    // SRC: ChromeEngine2.c:212020-212031 (FUN_101a1e90 case 0x10: only invoke FUN_101a1380 when local_150 != nullptr)
                    if (!isPure && otherCo != nullptr) {
                        DispatchControlObjectCollisionHandler(co, curHit, true);
                        if (!FindControlObject(selfHandle) || co.deletedInEngine) break;
                    }

                    // SRC: ChromeEngine2.c:212036 (stop sliding upward if surface steeper than maxClimbAngle)
                    if (slideN[1] < climbCos && vel[1] > 0.0f) {
                        break;
                    }
                }
            }
        } else {
            ePos[0] += vel[0];
            ePos[1] += vel[1];
            ePos[2] += vel[2];
        }

        pos[0] = ePos[0];
        pos[1] = ePos[1] - yPos;
        pos[2] = ePos[2];
        if (recordDiag && FindControlObject(selfHandle) != nullptr && !co.deletedInEngine) {
            const float adx = pos[0] - startPos[0];
            const float adz = pos[2] - startPos[2];
            co.diagLastMoveActualLen = std::sqrt(adx * adx + adz * adz);
        }

        if (applyPosition && FindControlObject(selfHandle) != nullptr && !co.deletedInEngine) {
            // SRC: ChromeEngine2.c:55680-55704 (FUN_10059360 -> FUN_10059120), 30884-30916 (FUN_10029ff0)
            std::memcpy(co.worldPos, pos, sizeof(pos));
            WorldPosToParentLocal(*this, co, pos, co.localPos);
            UpdateWorldTransformRecursive(*this, co);

            // Apply deferred AUTOATTACH / AUTOATTACH_PLATFORM with proper parent-child hierarchy sync
            // SRC: ChromeEngine2.c:211920-211936 (FUN_101a1e90: vtable+0x78 AttachChild(keepWorld=1), vtable+0x84 DetachFromParent(keepWorld=1), 0x800000 flag)
            if (autoAttachChanged) {
                if (autoAttachTarget != 0u) {
                    if (co.parentHandle != autoAttachTarget) {
                        if (auto* targetParent = FindControlObject(autoAttachTarget);
                            targetParent && !targetParent->deletedInEngine) {
                            AttachChildInternal(*this, *targetParent, co, true);
                        }
                    }
                    if (autoAttachSetFlag) {
                        SetFlagRecursive(*this, co, 0x800000u);
                    }
                } else {
                    if (co.parentHandle != 0u) {
                        if (auto* oldParent = FindControlObject(co.parentHandle)) {
                            DetachChildInternal(*this, *oldParent, co, true);
                        }
                    }
                    if ((co.collFlags & 0x2000000u) != 0u) {
                        ClearFlagRecursive(*this, co, 0x800000u);
                    }
                }
            }
        }
    } else {
        pos[0] = startPos[0] + delta[0];
        pos[1] = startPos[1] + delta[1];
        pos[2] = startPos[2] + delta[2];
        if (applyPosition && FindControlObject(selfHandle) != nullptr && !co.deletedInEngine) {
            std::memcpy(co.worldPos, pos, sizeof(pos));
            WorldPosToParentLocal(*this, co, pos, co.localPos);
            UpdateWorldTransformRecursive(*this, co);
        }
    }

    if (outActualDelta) {
        outActualDelta[0] = pos[0] - startPos[0];
        outActualDelta[1] = pos[1] - startPos[1];
        outActualDelta[2] = pos[2] - startPos[2];
    }
    return collided;
}

void RuntimeJniBridge::StepControlObjectPhysics(RuntimeModule& mod, RuntimeControlObject& coIn, float dtSec, float simTime) {
    // SRC: ChromeEngine2.c:17883-17888, 17958-17961 (CModule::Simulate -> CPhysics::Update(subDt) + OnUpdatePhysics(simTime)),
    //      ChromeEngine2.c:112389-112625 (FUN_100f53f0/FUN_100f5b10 _FLY/_NEWFLY),
    //      ChromeEngine2.c:112681-113075 (FUN_100f5d00/FUN_100f5db0 _GRAVITYWALK),
    //      ChromeEngine2.c:114990-115410 (FUN_100fa760/FUN_100fb540 _WALK)
    if (dtSec <= 0.0f) return;
    const uint32_t coH = coIn.handleId;
    auto* co = &coIn;
    if (co->deletedInEngine || !co->activeOnModule) return;

    const bool skipBuiltinPhysics = (co->flags & 0x80000u) != 0u;
    if (!co->physicsActive && !skipBuiltinPhysics) return;

    const float physicsTimeArg = (simTime >= 0.0f) ? simTime : mod.timer.currentTimeSec;
    const int32_t ptype = co->physicsType;

    auto invokeOnChangeMovement = [&](uint32_t handle, int32_t slopeState) {
        // SRC: ChromeEngine2.c:115355-115382 (FUN_100fa760: event 0x17 OnChangeMovement(int))
        if (!env_) return;
        auto* targetCo = FindControlObject(handle);
        if (!targetCo || targetCo->deletedInEngine || !targetCo->javaGlobalRef) return;
        JNIEnv* env = static_cast<JNIEnv*>(env_);
        jobject target = targetCo->currentStateGlobalRef ? static_cast<jobject>(targetCo->currentStateGlobalRef)
                                                         : static_cast<jobject>(targetCo->javaGlobalRef);
        auto tryCall = [&](jobject objRef) -> bool {
            jclass cls = env->GetObjectClass(objRef);
            if (!cls) return false;
            jmethodID mid = env->GetMethodID(cls, "OnChangeMovement", "(I)V");
            env->DeleteLocalRef(cls);
            if (env->ExceptionCheck() == JNI_TRUE) { env->ExceptionClear(); return false; }
            if (!mid) return false;
            env->CallVoidMethod(objRef, mid, static_cast<jint>(slopeState));
            if (env->ExceptionCheck() == JNI_TRUE) RecordException("OnChangeMovement");
            return true;
        };
        if (!tryCall(target) && target != static_cast<jobject>(targetCo->javaGlobalRef)) {
            tryCall(static_cast<jobject>(targetCo->javaGlobalRef));
        }
    };

    // SRC: ChromeEngine2.c:17873-17896 (CModule::Simulate: runs CPhysics::Update whenever physicsActive && !(flags&0x80000);
    //      no parent==nullptr guard, so actors attached to LiftPlatformBase via AttachAsChildToAndKeepWorldPos can still walk)
    if (!skipBuiltinPhysics && ptype != 0) {
        constexpr float kPi = 3.14159265358979323846f;
        constexpr float kDegToRad = kPi / 180.0f;

        // EPhysics._GRAVITYWALK (5), _ODE_GRAVITYWALK (9), _WALK (1)
        if (ptype == 5 || ptype == 9 || ptype == 1) {
            // 0. Yaw rotation toward destDir (maxAngSpeed) or constant angSpeed (FUN_100f5db0:112779-112849)
            float fwdX = co->basisForward[0];
            float fwdY = co->basisForward[1];
            float fwdZ = co->basisForward[2];
            const float speedLen0 = Vec3Length(co->speed);
            bool speedAlignedWithFwd = false;
            if (co->facingFlag && speedLen0 > 1e-4f) {
                const float sDirX = co->speed[0] / speedLen0;
                const float sDirZ = co->speed[2] / speedLen0;
                if (fwdZ * sDirZ + fwdX * sDirX > 0.0f &&
                    std::fabs(fwdX * sDirZ - fwdZ * sDirX) < 0.001f) {
                    speedAlignedWithFwd = true;
                }
            }
            bool rotated = false;
            bool reachedDestDir = false;
            if (std::fabs(co->angSpeed) > 1e-5f) {
                const float angleRad = co->angSpeed * kDegToRad * dtSec;
                const float sinA = std::sin(angleRad);
                const float cosA = std::cos(angleRad);
                const float oldFx = fwdX;
                fwdX = cosA * fwdX - sinA * fwdZ;
                fwdZ = sinA * oldFx + cosA * fwdZ;
                const float newLen = std::sqrt(fwdX * fwdX + fwdY * fwdY + fwdZ * fwdZ);
                if (newLen > 1e-4f) {
                    co->destDir[0] = fwdX / newLen;
                    co->destDir[1] = fwdY / newLen;
                    co->destDir[2] = fwdZ / newLen;
                }
                rotated = true;
            } else if (co->hasDestDir && co->maxAngSpeed > 1e-5f) {
                const float dX = co->destDir[0];
                const float dZ = co->destDir[2];
                if (dX * dX + dZ * dZ > 1e-6f &&
                    (fwdZ * dZ + fwdX * dX < 0.0f || std::fabs(fwdX * dZ - fwdZ * dX) > 0.001f)) {
                    const float maxStep = co->maxAngSpeed * kDegToRad * dtSec;
                    float dAngle = std::atan2(dZ, dX) - std::atan2(fwdZ, fwdX);
                    if (dAngle > kPi) dAngle -= 2.0f * kPi;
                    else if (dAngle < -kPi) dAngle += 2.0f * kPi;
                    if (std::fabs(dAngle) <= maxStep) {
                        fwdX = dX;
                        fwdZ = dZ;
                        co->hasDestDir = false;
                        reachedDestDir = true;
                    } else {
                        const float step = (dAngle < 0.0f) ? -maxStep : maxStep;
                        const float sinA = std::sin(step);
                        const float cosA = std::cos(step);
                        const float oldFx = fwdX;
                        fwdX = cosA * fwdX - sinA * fwdZ;
                        fwdZ = sinA * oldFx + cosA * fwdZ;
                    }
                    rotated = true;
                }
            }
            if (rotated) {
                const float upVec[3] = {0.0f, 1.0f, 0.0f};
                const float newFwd[3] = {fwdX, 0.0f, fwdZ};
                SetBasisFromUpForward(*co, upVec, newFwd);
                SyncLocalBasisFromWorld(*this, *co);
                UpdateWorldTransformRecursive(*this, *co);
                if (speedAlignedWithFwd) {
                    co->speed[0] = co->basisForward[0] * speedLen0;
                    co->speed[1] = co->basisForward[1] * speedLen0;
                    co->speed[2] = co->basisForward[2] * speedLen0;
                }
            }
            if (reachedDestDir) {
                InvokeHandler(coH, "OnDestinationDir");
                co = FindControlObject(coH);
                if (!co || co->deletedInEngine || !co->physicsActive) {
                    return;
                }
            }

            // 1. Accelerate local speed toward walkDestSpeed ONLY for _GRAVITYWALK (5) / _ODE_GRAVITYWALK (9)
            // SRC: ChromeEngine2.c:113230-113320 (FUN_100f6c10), 115095 (FUN_100fa760 _WALK does NOT apply walkAccel)
            if (ptype != 1 && co->walkAccel > 0.0f) {
                float loc[3];
                WorldVecToLocal(*co, co->speed, loc);
                const float maxStep = co->walkAccel * dtSec;
                for (int i = 0; i < 3; ++i) {
                    const float target = co->walkDestSpeed[i];
                    if (loc[i] < target) {
                        loc[i] = std::min(loc[i] + maxStep, target);
                    } else if (loc[i] > target) {
                        loc[i] = std::max(loc[i] - maxStep, target);
                    }
                }
                LocalVecToWorld(*co, loc, co->speed);
            }

            // 2. ODE GravityWalk fast path
            if (ptype == 9 && mod.odeWorld && mod.odeWorld->IsOdeEnabled()) {
                if (auto* gw = mod.odeWorld->FindGravityWalkForObject(coH)) {
                    co->diagLastHitKind = "ode";
                    co->diagLastHitObjId = 0u;
                    gw->SetControlObjectForward(co->basisForward);
                    gw->SetControlObjectMass(co->mass);
                    gw->SetDesiredVelocityChrome(co->speed, 0.0f);
                    if (co->hasDestinationPos) {
                        const float dx = co->worldPos[0] - co->destinationPos[0];
                        const float dz = co->worldPos[2] - co->destinationPos[2];
                        if (std::sqrt(dx * dx + dz * dz) <= co->destinationRadius) {
                            co->hasDestinationPos = false;
                            InvokeHandler(coH, "OnDestinationPos");
                        }
                    }
                    goto post_physics_cb;
                }
            }

            const float prevPos[3] = {co->worldPos[0], co->worldPos[1], co->worldPos[2]};
            const float speedLen = Vec3Length(co->speed);
            float moveDelta[3] = {0.0f, 0.0f, 0.0f};
            if (speedLen > 1e-4f) {
                const float stepLen = std::min(speedLen * dtSec, 30000.0f);
                const float scale = stepLen / speedLen;
                moveDelta[0] = co->speed[0] * scale;
                moveDelta[1] = co->speed[1] * scale;
                moveDelta[2] = co->speed[2] * scale;

                // Clamp step to destinationPos projection in XZ (FUN_100f5c80, ChromeEngine2.c:112652-112670, 112907-112920)
                if (co->hasDestinationPos) {
                    const float segDx = moveDelta[0];
                    const float segDz = moveDelta[2];
                    const float segLenSq = segDx * segDx + segDz * segDz;
                    if (segLenSq > 1e-8f) {
                        const float dot = (co->destinationPos[0] - co->worldPos[0]) * segDx +
                                          (co->destinationPos[2] - co->worldPos[2]) * segDz;
                        float t = 0.0f;
                        if (dot >= 0.0f) {
                            t = (dot >= segLenSq) ? 1.0f : (dot / segLenSq);
                        }
                        if (t > 0.1f && t < 1.0f) {
                            moveDelta[0] *= t;
                            moveDelta[1] *= t;
                            moveDelta[2] *= t;
                        }
                    }
                }

                MoveControlObjectByEllipsoid(*co, moveDelta, true, nullptr, nullptr, nullptr, false, false, false);
                co = FindControlObject(coH);
                if (!co || co->deletedInEngine || !co->physicsActive) {
                    return;
                }
            }

            // 3. Gravity & vertical floor contact
            if (ptype == 1) {
                // EPhysics._WALK (1): CPhysicsWalk::Update applies direct downward snap mass * dt * -10.0f with mode 0x30
                // SRC: ChromeEngine2.c:115137-115152 (FUN_100fa760: fStack_b4 = *(float*)(obj+0x1f0) * dt * -10.0f, flags|=0x30)
                const float walkDropDelta[3] = {0.0f, co->mass * dtSec * -10.0f, 0.0f};
                bool hitGround = false;
                MoveControlObjectByEllipsoid(*co, walkDropDelta, true, &hitGround, nullptr, nullptr, true, false, false);
                co = FindControlObject(coH);
                if (!co || co->deletedInEngine || !co->physicsActive) return;
                co->physicsEnv = hitGround ? 1 : 0;
            } else {
                // EPhysics._GRAVITYWALK (5) / fallback _ODE_GRAVITYWALK (9): CPhysicsGravityWalk::Update with mode 0x30
                // SRC: ChromeEngine2.c:112687 (maxFallSpeed = -1e30f), 112921-112945 (FUN_100f5db0)
                const float gravity = co->mass * -10.0f;
                const float gravityStep = gravity * dtSec;
                co->fallSpeed[1] += gravityStep;
                if (co->fallSpeed[1] < co->maxFallSpeed[1]) {
                    co->fallSpeed[1] = co->maxFallSpeed[1];
                }
                const float fallDelta[3] = {
                    co->fallSpeed[0] * dtSec,
                    gravityStep + co->fallSpeed[1] * dtSec,
                    co->fallSpeed[2] * dtSec
                };
                bool hitGround = false;
                MoveControlObjectByEllipsoid(*co, fallDelta, true, &hitGround, nullptr, nullptr, true, false, false);
                co = FindControlObject(coH);
                if (!co || co->deletedInEngine || !co->physicsActive) return;
                if (hitGround && (gravity + co->fallSpeed[1] < 0.0f)) {
                    co->fallSpeed[0] = 0.0f;
                    co->fallSpeed[1] = 0.0f;
                    co->fallSpeed[2] = 0.0f;
                    co->physicsEnv = 1; // _ENV_GROUND
                } else if (!hitGround) {
                    co->physicsEnv = 0; // _ENV_AIR
                }
            }

            // 3b. PathMap cell-change check: unstamp prev -> IsPlaceMoveable -> OnPathBlocked / re-stamp
            // SRC: ChromeEngine2.c:112954-112976 (FUN_100f5db0), 115172-115194 (FUN_100fa760),
            //      122633-122649 (FUN_1010c030 same-cell check), 122653-122726 (FUN_1010c0b0 unstamp/stamp),
            //      113090-113130 (FUN_100f6950 IsPlaceMoveable)
            bool applyPosUpdate = true;
            if (co->updatingPathMap && mod.pathMap.IsValid()) {
                const float stampPrevX = co->pathStampPlaced ? co->lastPathStampX : prevPos[0];
                const float stampPrevZ = co->pathStampPlaced ? co->lastPathStampZ : prevPos[2];
                int32_t prevCx = 0, prevCz = 0, newCx = 0, newCz = 0;
                mod.pathMap.WorldToCell(stampPrevX, stampPrevZ, prevCx, prevCz);
                mod.pathMap.WorldToCell(co->worldPos[0], co->worldPos[2], newCx, newCz);
                if (prevCx != newCx || prevCz != newCz) {
                    const int32_t sz = std::max(co->stampSize, 1);
                    if (co->pathStampPlaced) {
                        mod.pathMap.RemoveObjectSquareStamp(co->lastPathStampX, co->lastPathStampZ, sz,
                                                            co->preservePathMap, &co->savedPathStampBits);
                        co->pathStampPlaced = false;
                    }
                    const bool moveable = mod.pathMap.IsCellStampMoveable(newCx, newCz, sz);
                    if (!moveable) {
                        co->diagLastHitKind = "pathmap";
                        co->diagLastHitObjId = 0u;
                        co->diagLastHitNormal[0] = 0.0f;
                        co->diagLastHitNormal[1] = 0.0f;
                        co->diagLastHitNormal[2] = 0.0f;
                        co->diagLastHitPoint[0] = co->worldPos[0];
                        co->diagLastHitPoint[1] = co->worldPos[1];
                        co->diagLastHitPoint[2] = co->worldPos[2];
                        InvokeHandler(coH, "OnPathBlocked");
                        co = FindControlObject(coH);
                        if (!co || co->deletedInEngine || !co->physicsActive) return;
                        // SRC: ChromeEngine2.c:115187-115190, 112969-112972 (co+0x27c & 0x10 reverts move to prevPos)
                        if ((co->flags & 0x10u) != 0u) {
                            applyPosUpdate = false;
                            WorldPosToParentLocal(*this, *co, prevPos, co->localPos);
                            UpdateWorldTransformRecursive(*this, *co);
                        }
                    }
                    if (co->updatingPathMap && mod.pathMap.IsValid() && !co->pathStampPlaced) {
                        const float stampX = applyPosUpdate ? co->worldPos[0] : prevPos[0];
                        const float stampZ = applyPosUpdate ? co->worldPos[2] : prevPos[2];
                        const int32_t curSz = std::max(co->stampSize, 1);
                        mod.pathMap.PutObjectSquareStamp(stampX, stampZ, curSz,
                                                         co->preservePathMap,
                                                         co->preservePathMap ? &co->savedPathStampBits : nullptr);
                        if (co->preservePathMap && !co->savedPathStampBits.empty()) {
                            co->savedPathBitmapW = curSz;
                            co->savedPathBitmapH = curSz;
                        }
                        co->lastPathStampX = stampX;
                        co->lastPathStampZ = stampZ;
                        co->pathStampPlaced = true;
                    }
                }
            }

            // 3c. TerrainType blocking (collFlags & 0x1000000): revert XZ to prevPos and re-sweep Y only (mode 0x30, pure)
            // SRC: ChromeEngine2.c:112979-112995 (FUN_100f5db0), 115198-115215 (FUN_100fa760)
            if (applyPosUpdate && (co->collFlags & 0x1000000u) != 0u && mod.terrainTypeMap.IsValid()) {
                if (mod.terrainTypeMap.GetTerrainTypeSmooth(co->worldPos[0], co->worldPos[2], 0) == 1) {
                    co->diagLastHitKind = "terraintype";
                    co->diagLastHitObjId = 0u;
                    co->diagLastHitNormal[0] = 0.0f;
                    co->diagLastHitNormal[1] = 0.0f;
                    co->diagLastHitNormal[2] = 0.0f;
                    co->diagLastHitPoint[0] = co->worldPos[0];
                    co->diagLastHitPoint[1] = co->worldPos[1];
                    co->diagLastHitPoint[2] = co->worldPos[2];
                    const float vertDelta[3] = {0.0f, co->worldPos[1] - prevPos[1], 0.0f};
                    WorldPosToParentLocal(*this, *co, prevPos, co->localPos);
                    UpdateWorldTransformRecursive(*this, *co);
                    MoveControlObjectByEllipsoid(*co, vertDelta, true, nullptr, nullptr, nullptr, true, true, false);
                    co = FindControlObject(coH);
                    if (!co || co->deletedInEngine || !co->physicsActive) return;
                }
            }

            if (ptype == 1 && applyPosUpdate) {
                // ALIGN_TO_GROUND (0x8000) (SRC: ChromeEngine2.c:115300-115350 FUN_100fa760)
                if ((co->collFlags & 0x8000u) != 0u && mod.terrainSampler.IsValid()) {
                    const chrome::scene::Vec3 tn = mod.terrainSampler.SampleNormal(co->worldPos[0], co->worldPos[2]);
                    const float upV[3] = {tn.x, tn.y, tn.z};
                    const float fwV[3] = {co->basisForward[0], co->basisForward[1], co->basisForward[2]};
                    SetBasisFromUpForward(*co, upV, fwV);
                    SyncLocalBasisFromWorld(*this, *co);
                    UpdateWorldTransformRecursive(*this, *co);
                }

                // OnChangeMovement (event 0x17) for flag 0x10000 with SetUpDownhillAngles thresholds
                // SRC: ChromeEngine2.c:115355-115382 (FUN_100fa760)
                if ((co->collFlags & 0x10000u) != 0u) {
                    const float adx = co->worldPos[0] - prevPos[0];
                    const float ady = co->worldPos[1] - prevPos[1];
                    const float adz = co->worldPos[2] - prevPos[2];
                    const float aLen = std::sqrt(adx * adx + ady * ady + adz * adz);
                    if (aLen > 1e-3f) {
                        // SRC: ChromeEngine2.c:56531-56544 (FUN_1005a6d0), 115359-115371 (FUN_100fa760: 1=uphill, 2=downhill, 0=flat)
                        const float slopeSin = -ady / aLen;
                        int32_t nextState = co->walkSlopeState;
                        if (slopeSin > co->slopeAngles.downhillStartSin) {
                            nextState = 2; // downhill
                        } else if (slopeSin < co->slopeAngles.uphillStartSin) {
                            nextState = 1; // uphill
                        } else if ((nextState == 2 && slopeSin < co->slopeAngles.downhillEndSin) ||
                                   (nextState == 1 && slopeSin > co->slopeAngles.uphillEndSin)) {
                            nextState = 0; // flat
                        }
                        if (nextState != co->walkSlopeState) {
                            co->walkSlopeState = nextState;
                            invokeOnChangeMovement(coH, nextState);
                            co = FindControlObject(coH);
                            if (!co || co->deletedInEngine || !co->physicsActive) return;
                        }
                    }
                }
            }

            // 4. DestinationPos arrival check (FUN_100f5db0, ChromeEngine2.c:113068-113077 -> event 0x11 OnDestinationPos)
            if (co->hasDestinationPos) {
                const float dx = co->worldPos[0] - co->destinationPos[0];
                const float dz = co->worldPos[2] - co->destinationPos[2];
                if (std::sqrt(dx * dx + dz * dz) <= co->destinationRadius) {
                    co->hasDestinationPos = false;
                    InvokeHandler(coH, "OnDestinationPos");
                }
            }
        } else if (ptype == 4) {
            // EPhysics._FALL (4)
            // SRC: ChromeEngine2.c:113364 (FUN_100f6e90 CPhysicsFall, maxFallSpeed.y=-1000.0f)
            const float gravity = co->mass * -10.0f;
            co->speed[1] = std::max(co->speed[1] + gravity * dtSec, co->maxFallSpeed[1]);
            const float delta[3] = {
                co->speed[0] * dtSec,
                co->speed[1] * dtSec,
                co->speed[2] * dtSec
            };
            if (Vec3Length(delta) > 1e-5f) {
                bool hitGround = false;
                const bool collided = MoveControlObjectByEllipsoid(*co, delta, true, &hitGround, nullptr, nullptr, false, false, false);
                co = FindControlObject(coH);
                if (!co || co->deletedInEngine) return;
                if (collided && (co->collFlags & 0xF0u) == 0u) {
                    co->speed[0] = 0.0f;
                    co->speed[1] = 0.0f;
                    co->speed[2] = 0.0f;
                }
            }
        } else if (ptype == 3 || ptype == 6) {
            // EPhysics._FLY (3), _NEWFLY (6)
            // SRC: ChromeEngine2.c:112389-112625 (FUN_100f53f0, FUN_100f5b10: 3D rotation to destDir, facingFlag, clamp 30000, swept move, OnDestinationPos)
            float fwd[3] = {co->basisForward[0], co->basisForward[1], co->basisForward[2]};
            if (!Vec3Normalize(fwd)) { fwd[0] = 0.0f; fwd[1] = 0.0f; fwd[2] = 1.0f; }
            const float speedLen0 = Vec3Length(co->speed);
            bool rotated = false;
            bool reachedDestDir = false;

            if (std::fabs(co->angSpeed) > 1e-5f) {
                const float angleRad = co->angSpeed * kDegToRad * dtSec;
                const float sinA = std::sin(angleRad);
                const float cosA = std::cos(angleRad);
                const float oldFx = fwd[0];
                fwd[0] = cosA * fwd[0] - sinA * fwd[2];
                fwd[2] = sinA * oldFx + cosA * fwd[2];
                Vec3Normalize(fwd);
                std::memcpy(co->destDir, fwd, sizeof(fwd));
                rotated = true;
            } else if (co->hasDestDir && co->maxAngSpeed > 1e-5f) {
                float targetDir[3] = {co->destDir[0], co->destDir[1], co->destDir[2]};
                if (Vec3Normalize(targetDir)) {
                    const float dot = std::clamp(fwd[0] * targetDir[0] + fwd[1] * targetDir[1] + fwd[2] * targetDir[2], -1.0f, 1.0f);
                    const float angle = std::acos(dot);
                    const float maxStep = co->maxAngSpeed * kDegToRad * dtSec;
                    if (angle <= maxStep || angle < 1e-4f) {
                        std::memcpy(fwd, targetDir, sizeof(fwd));
                        co->hasDestDir = false;
                        reachedDestDir = true;
                        rotated = true;
                    } else {
                        // Rotate fwd toward targetDir along great circle by maxStep
                        const float t = maxStep / angle;
                        const float sinA = std::sin(angle);
                        const float w0 = std::sin((1.0f - t) * angle) / sinA;
                        const float w1 = std::sin(t * angle) / sinA;
                        fwd[0] = w0 * fwd[0] + w1 * targetDir[0];
                        fwd[1] = w0 * fwd[1] + w1 * targetDir[1];
                        fwd[2] = w0 * fwd[2] + w1 * targetDir[2];
                        Vec3Normalize(fwd);
                        rotated = true;
                    }
                }
            }

            if (rotated) {
                const float upVec[3] = {0.0f, 1.0f, 0.0f};
                SetBasisFromUpForward(*co, upVec, fwd);
                SyncLocalBasisFromWorld(*this, *co);
                UpdateWorldTransformRecursive(*this, *co);
                if (co->facingFlag && speedLen0 > 1e-4f) {
                    co->speed[0] = co->basisForward[0] * speedLen0;
                    co->speed[1] = co->basisForward[1] * speedLen0;
                    co->speed[2] = co->basisForward[2] * speedLen0;
                }
            }
            if (reachedDestDir) {
                InvokeHandler(coH, "OnDestinationDir");
                co = FindControlObject(coH);
                if (!co || co->deletedInEngine || !co->physicsActive) return;
            }

            const float speedLen = Vec3Length(co->speed);
            if (speedLen > 1e-4f) {
                const float stepLen = std::min(speedLen * dtSec, 30000.0f);
                const float scale = stepLen / speedLen;
                float moveDelta[3] = {co->speed[0] * scale, co->speed[1] * scale, co->speed[2] * scale};
                // 3D projection clamp onto destinationPos (FUN_100f5b10:112580-112625)
                if (co->hasDestinationPos) {
                    const float segLenSq = moveDelta[0] * moveDelta[0] + moveDelta[1] * moveDelta[1] + moveDelta[2] * moveDelta[2];
                    if (segLenSq > 1e-8f) {
                        const float dot = (co->destinationPos[0] - co->worldPos[0]) * moveDelta[0] +
                                          (co->destinationPos[1] - co->worldPos[1]) * moveDelta[1] +
                                          (co->destinationPos[2] - co->worldPos[2]) * moveDelta[2];
                        float t = 0.0f;
                        if (dot >= 0.0f) {
                            t = (dot >= segLenSq) ? 1.0f : (dot / segLenSq);
                        }
                        if (t > 0.1f && t < 1.0f) {
                            moveDelta[0] *= t;
                            moveDelta[1] *= t;
                            moveDelta[2] *= t;
                        }
                    }
                }
                MoveControlObjectByEllipsoid(*co, moveDelta, true, nullptr, nullptr, nullptr, false, false, false);
                co = FindControlObject(coH);
                if (!co || co->deletedInEngine || !co->physicsActive) return;
            }

            if (co->hasDestinationPos) {
                const float dx = co->worldPos[0] - co->destinationPos[0];
                const float dy = co->worldPos[1] - co->destinationPos[1];
                const float dz = co->worldPos[2] - co->destinationPos[2];
                if (std::sqrt(dx * dx + dy * dy + dz * dz) <= co->destinationRadius) {
                    co->hasDestinationPos = false;
                    InvokeHandler(coH, "OnDestinationPos");
                }
            }
        }
    }

post_physics_cb:
    // SRC: ChromeEngine2.dll:0x1005FE4B (OnPhysicsUpdate (FF)V slot 0x0b), 0x1000E1A6-0x1000E1CA & 0x1000E41F-0x1000E445
    //      (CModule::Simulate pushes fAbsoulteTime=simTime, fSimInterval=subDt into FUN_100a0530),
    //      ChromeEngine2.c:17888, 17960, 55165, 78303-78328 (FUN_1009ffc0 cached jmethodID), 78675-78695 (FUN_100a0530),
    //      JavaChromeEngine/ControlObject.java:1230, JavaChromeGame/Player/Player.java:4463-4478
    if (auto* coPost = FindControlObject(coH);
        coPost && !coPost->deletedInEngine && env_ != nullptr && coPost->javaGlobalRef != nullptr) {
        JNIEnv* env = static_cast<JNIEnv*>(env_);
        auto& slot = coPost->cachedOnPhysicsUpdate;
        bool invoked = false;
        if (coPost->currentStateGlobalRef != nullptr) {
            jobject stateObj = static_cast<jobject>(coPost->currentStateGlobalRef);
            if (!slot.stateResolved) {
                jclass stateCls = env->GetObjectClass(stateObj);
                jmethodID mid = nullptr;
                if (stateCls != nullptr) {
                    mid = env->GetMethodID(stateCls, "OnPhysicsUpdate", "(FF)V");
                    env->DeleteLocalRef(stateCls);
                    if (env->ExceptionCheck() == JNI_TRUE) {
                        env->ExceptionClear();
                        mid = nullptr;
                    }
                }
                if (baseStateOnPhysicsUpdateMid_ != nullptr &&
                    static_cast<void*>(mid) == baseStateOnPhysicsUpdateMid_) {
                    mid = nullptr;
                }
                slot.stateMethodId = mid;
                slot.stateResolved = true;
            }
            if (slot.stateMethodId != nullptr) {
                env->CallVoidMethod(stateObj, static_cast<jmethodID>(slot.stateMethodId),
                                    static_cast<jfloat>(physicsTimeArg),
                                    static_cast<jfloat>(dtSec));
                if (env->ExceptionCheck() == JNI_TRUE) {
                    RecordException("OnPhysicsUpdate");
                }
                invoked = true;
            }
        }
        if (!invoked) {
            jobject objRef = static_cast<jobject>(coPost->javaGlobalRef);
            if (!slot.objResolved) {
                jclass objCls = env->GetObjectClass(objRef);
                jmethodID mid = nullptr;
                if (objCls != nullptr) {
                    mid = env->GetMethodID(objCls, "OnPhysicsUpdate", "(FF)V");
                    env->DeleteLocalRef(objCls);
                    if (env->ExceptionCheck() == JNI_TRUE) {
                        env->ExceptionClear();
                        mid = nullptr;
                    }
                }
                if (baseControlObjectOnPhysicsUpdateMid_ != nullptr &&
                    static_cast<void*>(mid) == baseControlObjectOnPhysicsUpdateMid_) {
                    mid = nullptr;
                }
                slot.objMethodId = mid;
                slot.objResolved = true;
            }
            if (slot.objMethodId != nullptr) {
                env->CallVoidMethod(objRef, static_cast<jmethodID>(slot.objMethodId),
                                    static_cast<jfloat>(physicsTimeArg),
                                    static_cast<jfloat>(dtSec));
                if (env->ExceptionCheck() == JNI_TRUE) {
                    RecordException("OnPhysicsUpdate");
                }
            }
        }
    }
}

void RuntimeEllipsoidSpatialGrid::Clear() {
    entries.clear();
    entryQueryStamp.clear();
    for (auto& c : cells) {
        c.clear();
    }
    largeEntries.clear();
    objectIdToEntryIndex.clear();
    gridW = 0;
    gridH = 0;
    queryStamp = 0;
    valid = false;
}

void RuntimeEllipsoidSpatialGrid::Rebuild(const std::vector<EllipsoidGridEntry>& activeEllipsoids) {
    // SRC: ChromeEngine2.c:14757-14870 (FUN_10009f20), 15050-15155 (FUN_1000a610 CObjectContainer 2D XZ grid)
    entries = activeEllipsoids;
    entryQueryStamp.assign(entries.size(), 0u);
    largeEntries.clear();
    objectIdToEntryIndex.clear();
    objectIdToEntryIndex.reserve(entries.size() * 2u + 1u);
    queryStamp = 0u;

    if (entries.empty()) {
        gridW = 0;
        gridH = 0;
        valid = true;
        return;
    }

    float bMinX = 1e30f, bMaxX = -1e30f;
    float bMinZ = 1e30f, bMaxZ = -1e30f;
    for (const auto& e : entries) {
        bMinX = std::min(bMinX, e.cx - e.radius);
        bMaxX = std::max(bMaxX, e.cx + e.radius);
        bMinZ = std::min(bMinZ, e.cz - e.radius);
        bMaxZ = std::max(bMaxZ, e.cz + e.radius);
    }
    minX = bMinX - kCellSize;
    minZ = bMinZ - kCellSize;
    const float spanX = std::max(kCellSize, (bMaxX + kCellSize) - minX);
    const float spanZ = std::max(kCellSize, (bMaxZ + kCellSize) - minZ);
    gridW = std::clamp(static_cast<int32_t>(std::ceil(spanX / kCellSize)), 1, 256);
    gridH = std::clamp(static_cast<int32_t>(std::ceil(spanZ / kCellSize)), 1, 256);
    const size_t totalCells = static_cast<size_t>(gridW) * static_cast<size_t>(gridH);
    if (cells.size() < totalCells) {
        cells.resize(totalCells);
    }
    for (size_t i = 0; i < totalCells; ++i) {
        cells[i].clear();
    }

    const float invCell = 1.0f / kCellSize;
    for (uint32_t i = 0; i < static_cast<uint32_t>(entries.size()); ++i) {
        auto& e = entries[i];
        objectIdToEntryIndex[e.objectId] = i;
        const int32_t cx0 = static_cast<int32_t>(std::floor((e.cx - e.radius - minX) * invCell));
        const int32_t cx1 = static_cast<int32_t>(std::floor((e.cx + e.radius - minX) * invCell));
        const int32_t cz0 = static_cast<int32_t>(std::floor((e.cz - e.radius - minZ) * invCell));
        const int32_t cz1 = static_cast<int32_t>(std::floor((e.cz + e.radius - minZ) * invCell));
        if (cx0 < 0 || cx1 >= gridW || cz0 < 0 || cz1 >= gridH ||
            (cx1 - cx0 + 1) * (cz1 - cz0 + 1) > 16) {
            e.inLarge = true;
            e.cellX0 = cx0; e.cellX1 = cx1; e.cellZ0 = cz0; e.cellZ1 = cz1;
            largeEntries.push_back(i);
            continue;
        }
        e.inLarge = false;
        e.cellX0 = cx0; e.cellX1 = cx1; e.cellZ0 = cz0; e.cellZ1 = cz1;
        for (int32_t cz = cz0; cz <= cz1; ++cz) {
            const size_t rowBase = static_cast<size_t>(cz) * static_cast<size_t>(gridW);
            for (int32_t cx = cx0; cx <= cx1; ++cx) {
                cells[rowBase + static_cast<size_t>(cx)].push_back(i);
            }
        }
    }
    valid = true;
}

void RuntimeEllipsoidSpatialGrid::UpdatePosition(uint32_t objectId, float newCx, float newCy, float newCz) {
    if (!valid || entries.empty()) return;
    auto it = objectIdToEntryIndex.find(objectId);
    if (it == objectIdToEntryIndex.end()) return;
    const uint32_t idx = it->second;
    if (idx >= entries.size()) return;
    auto& e = entries[idx];
    e.cx = newCx;
    e.cy = newCy;
    e.cz = newCz;
    if (e.inLarge || gridW <= 0 || gridH <= 0) return;

    const float invCell = 1.0f / kCellSize;
    const int32_t cx0 = static_cast<int32_t>(std::floor((e.cx - e.radius - minX) * invCell));
    const int32_t cx1 = static_cast<int32_t>(std::floor((e.cx + e.radius - minX) * invCell));
    const int32_t cz0 = static_cast<int32_t>(std::floor((e.cz - e.radius - minZ) * invCell));
    const int32_t cz1 = static_cast<int32_t>(std::floor((e.cz + e.radius - minZ) * invCell));
    if (cx0 < e.cellX0 || cx1 > e.cellX1 || cz0 < e.cellZ0 || cz1 > e.cellZ1) {
        // Object crossed cell boundary mid-substep: promote to largeEntries (O(1), deduplicated by queryStamp)
        e.inLarge = true;
        largeEntries.push_back(idx);
    }
}

void RuntimeEllipsoidSpatialGrid::QueryAabb(float minX_, float minY_, float minZ_,
                                            float maxX_, float maxY_, float maxZ_,
                                            std::vector<uint32_t>& outIndices) {
    // SRC: ChromeEngine2.c:15050-15155 (FUN_1000a610: stamp-based O(1) dedup via queryStamp)
    outIndices.clear();
    if (!valid || entries.empty()) return;

    ++queryStamp;
    if (queryStamp == 0u) {
        std::fill(entryQueryStamp.begin(), entryQueryStamp.end(), 0u);
        queryStamp = 1u;
    }

    auto tryEmit = [&](uint32_t idx) {
        if (entryQueryStamp[idx] == queryStamp) return;
        entryQueryStamp[idx] = queryStamp;
        const auto& e = entries[idx];
        if (e.cx + e.radius < minX_ || e.cx - e.radius > maxX_ ||
            e.cy + e.halfH  < minY_ || e.cy - e.halfH  > maxY_ ||
            e.cz + e.radius < minZ_ || e.cz - e.radius > maxZ_) {
            return;
        }
        outIndices.push_back(idx);
    };

    for (uint32_t idx : largeEntries) {
        tryEmit(idx);
    }

    if (gridW <= 0 || gridH <= 0) return;

    const float invCell = 1.0f / kCellSize;
    int32_t cx0 = static_cast<int32_t>(std::floor((minX_ - minX) * invCell));
    int32_t cx1 = static_cast<int32_t>(std::floor((maxX_ - minX) * invCell));
    int32_t cz0 = static_cast<int32_t>(std::floor((minZ_ - minZ) * invCell));
    int32_t cz1 = static_cast<int32_t>(std::floor((maxZ_ - minZ) * invCell));
    if (cx1 < 0 || cx0 >= gridW || cz1 < 0 || cz0 >= gridH) {
        return;
    }
    cx0 = std::clamp(cx0, 0, gridW - 1);
    cx1 = std::clamp(cx1, 0, gridW - 1);
    cz0 = std::clamp(cz0, 0, gridH - 1);
    cz1 = std::clamp(cz1, 0, gridH - 1);

    for (int32_t cz = cz0; cz <= cz1; ++cz) {
        const size_t rowBase = static_cast<size_t>(cz) * static_cast<size_t>(gridW);
        for (int32_t cx = cx0; cx <= cx1; ++cx) {
            const auto& bucket = cells[rowBase + static_cast<size_t>(cx)];
            for (uint32_t idx : bucket) {
                tryEmit(idx);
            }
        }
    }
}

void RuntimeJniBridge::UpdateControlObjectPhysics(RuntimeModule& mod, float dtSec, float simTime) {
    // SRC: ChromeEngine2.c:17873-17896, 17954-17969 (CModule::Simulate -> unImportance physics throttling + CPhysics::Update + OnUpdatePhysics),
    //      52656/52666 (s_l_max_phys_update_interval = 0x3f000000 = 0.5f s),
    //      15050-15155 (FUN_1000a610 CObjectContainer 2D XZ spatial grid for ellipsoid collisions)
    if (dtSec <= 0.0f) return;
    static constexpr float kMaxPhysUpdateIntervalSec = 0.5f; // ChromeEngine2.c:52656, 52666

    physActiveControlIds_.clear();
    physScratchEllBuild_.clear();
    for (uint32_t coH : mod.controlObjectIds) {
        auto* co = FindControlObject(coH);
        if (!co || co->deletedInEngine || !co->activeOnModule) {
            continue;
        }
        const bool skipBuiltinPhysics = (co->flags & 0x80000u) != 0u;
        if (co->physicsActive || skipBuiltinPhysics) {
            physActiveControlIds_.push_back(coH);
        }
        // Collect ellipsoid-vs-ellipsoid broadphase candidates once per sub-step (mask 0x21, CMeshObject without octree/mesh coll)
        // SRC: ChromeEngine2.c:211413, 211455-211457
        if ((co->flags & 0x0021u) == 0x0021u) {
            const uint32_t collType = co->collFlags & 0x000Fu;
            if (collType != 1u && collType != 2u && co->handleType == RuntimeHandleType::MeshObject) {
                const auto* omo = static_cast<const RuntimeMeshObject*>(co);
                if (omo->collisionInstanceId == 0u) {
                    float oRad = 35.0f;
                    float oHalfH = 92.5f;
                    float oYPos = 92.5f;
                    if (omo->ellipsoid[0] > 0.0f && omo->ellipsoid[1] > 0.0f) {
                        oRad = omo->ellipsoid[0];
                        oHalfH = omo->ellipsoid[1] * 0.5f;
                        oYPos = omo->ellipsoid[2];
                    }
                    EllipsoidGridEntry ge{};
                    ge.objectId = coH;
                    ge.cx = co->worldPos[0];
                    ge.cy = co->worldPos[1] + oYPos;
                    ge.cz = co->worldPos[2];
                    ge.radius = oRad;
                    ge.halfH = oHalfH;
                    physScratchEllBuild_.push_back(ge);
                }
            }
        }
    }

    mod.ellipsoidGrid.Rebuild(physScratchEllBuild_);
    gameState_.lastSimPerf.physActiveCount = static_cast<uint32_t>(physActiveControlIds_.size());

    // Copy active IDs locally in case a Java callback inside StepControlObjectPhysics spawns/destroys objects
    // or invokes nested physics helpers.
    const std::vector<uint32_t> activeIds = physActiveControlIds_;
    for (uint32_t coH : activeIds) {
        auto* co = FindControlObject(coH);
        if (!co || co->deletedInEngine || !co->activeOnModule) {
            continue;
        }
        const bool skipBuiltinPhysics = (co->flags & 0x80000u) != 0u;
        if (!co->physicsActive && !skipBuiltinPhysics) {
            continue;
        }

        if (co->lastPhysUpdateTimeSec < 0.0f || simTime < co->lastPhysUpdateTimeSec) {
            co->lastPhysUpdateTimeSec = simTime - dtSec;
        }
        const float elapsed = simTime - co->lastPhysUpdateTimeSec;

        // SRC: ChromeEngine2.c:17873-17896, 17954-17969 (unImportance throttling; ODE ptype 9/8 kept at full step rate)
        if (co->unImportance > 0.0f && co->physicsType != 9 && co->physicsType != 8) {
            if (elapsed > 2.0f * kMaxPhysUpdateIntervalSec) {
                co->lastPhysUpdateTimeSec = simTime;
                continue;
            }
            if (co->unImportance * kMaxPhysUpdateIntervalSec >= elapsed) {
                continue;
            }
            co->lastPhysUpdateTimeSec = simTime;
            ++gameState_.lastSimPerf.physStepCount;
            StepControlObjectPhysics(mod, *co, elapsed, simTime);
        } else {
            co->lastPhysUpdateTimeSec = simTime;
            ++gameState_.lastSimPerf.physStepCount;
            StepControlObjectPhysics(mod, *co, dtSec, simTime);
        }
    }

    mod.ellipsoidGrid.valid = false;
}

void RuntimeJniBridge::DispatchControlObjectCollisionHandler(RuntimeControlObject& co,
                                                             const EllipsoidCollisionHit& hit,
                                                             bool notifyOther) {
    // SRC: ChromeEngine2.c:211114-211310 (FUN_101a1380: 0x100 OnCollision, 0x200 OnCollisionObject,
    //      0x300 OnCollisionFullInfo, 0x400 OnCollisionFullInfoMove, 0x40000 ELLNORMAL, symmetric notify)
    const uint32_t selfHandle = co.handleId;
    const uint32_t otherHandle = hit.objectId;
    const bool useEllNormal = (co.collFlags & 0x40000u) != 0u;

    auto dispatchSingle = [&](RuntimeControlObject& receiver, const EllipsoidCollisionHit& h) {
        const uint32_t handlerBits = receiver.collFlags & 0x0F00u;
        if (handlerBits == 0u || env_ == nullptr || receiver.javaGlobalRef == nullptr) {
            return;
        }
        if (handlerBits == 0x100u) {
            InvokeHandler(receiver.handleId, "OnCollision");
            return;
        }

        JNIEnv* env = static_cast<JNIEnv*>(env_);
        jobject target = receiver.currentStateGlobalRef ? static_cast<jobject>(receiver.currentStateGlobalRef)
                                                        : static_cast<jobject>(receiver.javaGlobalRef);
        jobject otherRef = nullptr;
        if (h.objectId != 0u) {
            if (auto* otherCo = FindControlObject(h.objectId); otherCo && !otherCo->deletedInEngine) {
                otherRef = static_cast<jobject>(otherCo->javaGlobalRef);
            }
        }

        auto resolveMethod = [&](const char* name, const char* sig, jobject& outTarget) -> jmethodID {
            jclass cls = env->GetObjectClass(target);
            jmethodID mid = nullptr;
            if (cls != nullptr) {
                mid = env->GetMethodID(cls, name, sig);
                env->DeleteLocalRef(cls);
                if (env->ExceptionCheck() == JNI_TRUE) {
                    env->ExceptionClear();
                    mid = nullptr;
                }
            }
            if (mid != nullptr) {
                outTarget = target;
                return mid;
            }
            if (target != static_cast<jobject>(receiver.javaGlobalRef)) {
                jobject baseObj = static_cast<jobject>(receiver.javaGlobalRef);
                jclass baseCls = env->GetObjectClass(baseObj);
                if (baseCls != nullptr) {
                    mid = env->GetMethodID(baseCls, name, sig);
                    env->DeleteLocalRef(baseCls);
                    if (env->ExceptionCheck() == JNI_TRUE) {
                        env->ExceptionClear();
                        mid = nullptr;
                    }
                }
                if (mid != nullptr) {
                    outTarget = baseObj;
                    return mid;
                }
            }
            return nullptr;
        };

        // SRC: ChromeEngine2.c:211210-211294 (FUN_101a1380: 0x40000 ELLNORMAL checked on moving object)
        const float* useNorm = useEllNormal ? h.ellNormal : h.normal;

        jobject invokeTarget = nullptr;
        if (handlerBits == 0x200u) {
            if (jmethodID mid = resolveMethod("OnCollisionObject", "(LControlObject;)V", invokeTarget)) {
                env->CallVoidMethod(invokeTarget, mid, otherRef);
                if (env->ExceptionCheck() == JNI_TRUE) {
                    RecordException("OnCollisionObject");
                }
            }
        } else if (handlerBits == 0x300u) {
            if (jmethodID mid = resolveMethod("OnCollisionFullInfo", "(LControlObject;LVector;LVector;)V", invokeTarget)) {
                jobject ptVec = static_cast<jobject>(CreateJavaVector(h.point[0], h.point[1], h.point[2]));
                jobject normVec = static_cast<jobject>(CreateJavaVector(useNorm[0], useNorm[1], useNorm[2]));
                env->CallVoidMethod(invokeTarget, mid, otherRef, ptVec, normVec);
                if (ptVec) env->DeleteLocalRef(ptVec);
                if (normVec) env->DeleteLocalRef(normVec);
                if (env->ExceptionCheck() == JNI_TRUE) {
                    RecordException("OnCollisionFullInfo");
                }
            }
        } else if (handlerBits == 0x400u) {
            if (jmethodID mid = resolveMethod("OnCollisionFullInfoMove", "(LControlObject;LVector;LVector;LVector;)V", invokeTarget)) {
                jobject ptVec = static_cast<jobject>(CreateJavaVector(h.point[0], h.point[1], h.point[2]));
                jobject normVec = static_cast<jobject>(CreateJavaVector(useNorm[0], useNorm[1], useNorm[2]));
                jobject moveVec = static_cast<jobject>(CreateJavaVector(h.moveVec[0], h.moveVec[1], h.moveVec[2]));
                env->CallVoidMethod(invokeTarget, mid, otherRef, ptVec, normVec, moveVec);
                if (ptVec) env->DeleteLocalRef(ptVec);
                if (normVec) env->DeleteLocalRef(normVec);
                if (moveVec) env->DeleteLocalRef(moveVec);
                if (env->ExceptionCheck() == JNI_TRUE) {
                    RecordException("OnCollisionFullInfoMove");
                }
            }
        }
    };

    dispatchSingle(co, hit);

    if (notifyOther && otherHandle != 0u && otherHandle != selfHandle) {
        if (auto* otherCo = FindControlObject(otherHandle); otherCo && !otherCo->deletedInEngine) {
            // SRC: ChromeEngine2.c:211210-211294 (FUN_101a1380 reuses the exact same hitPoint/normal/moveVec vectors for otherCo)
            EllipsoidCollisionHit otherHit = hit;
            otherHit.hasHit = true;
            otherHit.objectId = selfHandle;
            dispatchSingle(*otherCo, otherHit);
        }
    }
}

void RuntimeJniBridge::UpdateControlObjectWorldTransform(RuntimeControlObject& co, bool syncToOde) {
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080), 55414-55427 (FUN_10058dc0)
    UpdateWorldTransformRecursive(*this, co, 0, syncToOde);
}

void RuntimeJniBridge::SetControlObjectWorldTransform(RuntimeControlObject& co,
                                                      const float worldRight[3],
                                                      const float worldUp[3],
                                                      const float worldForward[3],
                                                      const float worldScale[3],
                                                      const float worldPos[3],
                                                      bool syncToOde) {
    // SRC: ChromeEngine2.c:55542-55564 (FUN_10059120: FUN_10029fb0 + worldMat + FUN_10058dc0),
    //      ChromeEngine2.c:30884-30916 (FUN_10029ff0: localMat = Inv(parentWorld) * worldMat),
    //      ChromeEngine2.c:30918-30946 (FUN_1002a080: worldMat = parentWorld * localMat)
    std::memcpy(co.basisRight, worldRight, sizeof(co.basisRight));
    std::memcpy(co.basisUp, worldUp, sizeof(co.basisUp));
    std::memcpy(co.basisForward, worldForward, sizeof(co.basisForward));
    std::memcpy(co.scale, worldScale, sizeof(co.scale));
    std::memcpy(co.worldPos, worldPos, sizeof(co.worldPos));

    if (co.parentHandle != 0u) {
        WorldPosToParentLocal(*this, co, worldPos, co.localPos);
        SyncLocalBasisFromWorld(*this, co);
        if (auto* parent = FindControlObject(co.parentHandle)) {
            float pSx = parent->scale[0];
            float pSy = parent->scale[1];
            float pSz = parent->scale[2];
            if (co.attachedToParentElement >= 0) {
                if (auto* parentMesh = FindMeshObject(co.parentHandle)) {
                    float pMat[16]{};
                    if (ComputeMeshElementWorldMatrix(*parentMesh, co.attachedToParentElement, pMat)) {
                        const float pR[3] = {pMat[0], pMat[1], pMat[2]};
                        const float pU[3] = {pMat[4], pMat[5], pMat[6]};
                        const float pF[3] = {pMat[8], pMat[9], pMat[10]};
                        pSx = Vec3Length(pR);
                        pSy = Vec3Length(pU);
                        pSz = Vec3Length(pF);
                    }
                }
            }
            co.localScale[0] = (std::fabs(pSx) > 1e-6f) ? (worldScale[0] / pSx) : worldScale[0];
            co.localScale[1] = (std::fabs(pSy) > 1e-6f) ? (worldScale[1] / pSy) : worldScale[1];
            co.localScale[2] = (std::fabs(pSz) > 1e-6f) ? (worldScale[2] / pSz) : worldScale[2];
        } else {
            std::memcpy(co.localScale, worldScale, sizeof(co.localScale));
        }
    } else {
        std::memcpy(co.localPos, worldPos, sizeof(co.localPos));
        std::memcpy(co.localBasisRight, worldRight, sizeof(co.localBasisRight));
        std::memcpy(co.localBasisUp, worldUp, sizeof(co.localBasisUp));
        std::memcpy(co.localBasisForward, worldForward, sizeof(co.localBasisForward));
        co.hasLocalBasis = true;
        std::memcpy(co.localScale, worldScale, sizeof(co.localScale));
    }

    UpdateWorldTransformRecursive(*this, co, 0, syncToOde);
}

void RuntimeJniBridge::AttachControlObjectKeepWorldPos(RuntimeControlObject& parent,
                                                       RuntimeControlObject& child,
                                                       bool syncToOde) {
    // SRC: ChromeEngine2.c:98974-98978 (FUN_100d6450 vtable+0x80 AttachTo(keepWorldPos=1))
    AttachChildInternal(*this, parent, child, true, syncToOde);
}

void RuntimeJniBridge::DetachControlObjectKeepWorldPos(RuntimeControlObject& child, bool syncToOde) {
    // SRC: ChromeEngine2.c:98984-98987 (FUN_100d6450 vtable+0x84 DetachFromParent(keepWorldPos=1))
    if (child.parentHandle == 0u) {
        return;
    }
    if (auto* parent = FindControlObject(child.parentHandle)) {
        DetachChildInternal(*this, *parent, child, true, syncToOde);
    } else {
        child.parentHandle = 0u;
        child.attachedToParentElement = -1;
        child.attachedToElementName.clear();
    }
}

void RuntimeJniBridge::SyncMeshElementAttachedChildren(RuntimeMeshObject& mo) {
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080: propagate animated element matrix to attached children)
    for (uint32_t childH : mo.childHandles) {
        if (auto* child = FindControlObject(childH); child && !child->deletedInEngine && child->attachedToParentElement >= 0) {
            UpdateWorldTransformRecursive(*this, *child);
        }
    }
}

} // namespace chrome::jvm
