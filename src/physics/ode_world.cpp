#include "physics/ode_world.h"

#include "physics/ode_physics.h"
#include "script/script_parser.h"

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 5054)
#endif
#include <ode/ode.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#pragma warning(disable: 4996) // Original Chrome 2003 ODE 0.5 APIs (dCreateGeomTransform, dJointSetHinge2Axis*)
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <deque>
#include <mutex>

namespace chrome::physics {

namespace {

constexpr float kPi = 3.14159265358979323846f;

std::once_flag g_odeInitOnce;
int g_ellipsoidGeomClassId = -1;

// Custom ODE geom class data for CODEGravityWalk player ellipsoid
// SRC: ChromeEngine2.c:112281-112299 (FUN_100f4ea0), 101935-101950 (FUN_100da240)
struct ChromeEllipsoidData {
    float radiusM = 0.35f;
    float heightM = 1.85f;
};

void EllipsoidGetAABB(dGeomID g, dReal aabb[6]) {
    const dReal* pos = dGeomGetPosition(g);
    const auto* data = static_cast<const ChromeEllipsoidData*>(dGeomGetClassData(g));
    const dReal r = data ? static_cast<dReal>(std::max(data->radiusM, 0.01f)) : static_cast<dReal>(0.35f);
    const dReal hy = data ? static_cast<dReal>(std::max(data->heightM * 0.5f, 0.01f)) : static_cast<dReal>(0.925f);
    aabb[0] = pos[0] - r;
    aabb[1] = pos[0] + r;
    aabb[2] = pos[1] - hy;
    aabb[3] = pos[1] + hy;
    aabb[4] = pos[2] - r;
    aabb[5] = pos[2] + r;
}

int CollideEllipsoidPlane(dGeomID o1, dGeomID o2, int flags, dContactGeom* contact, int skip) {
    if ((flags & 0xFFFF) < 1 || !contact) return 0;
    const auto* data = static_cast<const ChromeEllipsoidData*>(dGeomGetClassData(o1));
    const float rx = data ? std::max(data->radiusM, 0.01f) : 0.35f;
    const float ry = data ? std::max(data->heightM * 0.5f, 0.01f) : 0.925f;
    const dReal* pos = dGeomGetPosition(o1);
    dVector4 plane;
    dGeomPlaneGetParams(o2, plane);

    const float nx = static_cast<float>(plane[0]);
    const float ny = static_cast<float>(plane[1]);
    const float nz = static_cast<float>(plane[2]);
    const float d = static_cast<float>(plane[3]);

    const float supportR = std::sqrt(nx * nx * rx * rx + ny * ny * ry * ry + nz * nz * rx * rx);
    const float dist = nx * static_cast<float>(pos[0]) + ny * static_cast<float>(pos[1]) + nz * static_cast<float>(pos[2]) - d;
    if (dist >= supportR) {
        return 0;
    }

    const float invSup = (supportR > 1e-6f) ? (1.0f / supportR) : 0.0f;
    contact->pos[0] = pos[0] - (rx * rx * nx) * invSup;
    contact->pos[1] = pos[1] - (ry * ry * ny) * invSup;
    contact->pos[2] = pos[2] - (rx * rx * nz) * invSup;
    contact->normal[0] = nx;
    contact->normal[1] = ny;
    contact->normal[2] = nz;
    contact->depth = supportR - dist;
    contact->g1 = o1;
    contact->g2 = o2;
    contact->side1 = -1;
    contact->side2 = -1;
    (void)skip;
    return 1;
}

int CollideEllipsoidSphere(dGeomID o1, dGeomID o2, int flags, dContactGeom* contact, int skip) {
    if ((flags & 0xFFFF) < 1 || !contact) return 0;
    const auto* data = static_cast<const ChromeEllipsoidData*>(dGeomGetClassData(o1));
    const float rx = data ? std::max(data->radiusM, 0.01f) : 0.35f;
    const float ry = data ? std::max(data->heightM * 0.5f, 0.01f) : 0.925f;
    const dReal* p1 = dGeomGetPosition(o1);
    const dReal* p2 = dGeomGetPosition(o2);
    const float r2 = static_cast<float>(dGeomSphereGetRadius(o2));

    float dx = static_cast<float>(p1[0] - p2[0]);
    float dy = static_cast<float>(p1[1] - p2[1]);
    float dz = static_cast<float>(p1[2] - p2[2]);
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    float nx = 0.0f, ny = 1.0f, nz = 0.0f;
    if (dist > 1e-6f) {
        nx = dx / dist;
        ny = dy / dist;
        nz = dz / dist;
    }
    const float sup1 = std::sqrt(nx * nx * rx * rx + ny * ny * ry * ry + nz * nz * rx * rx);
    const float depth = (sup1 + r2) - dist;
    if (depth <= 0.0f) return 0;

    contact->pos[0] = p2[0] + nx * r2;
    contact->pos[1] = p2[1] + ny * r2;
    contact->pos[2] = p2[2] + nz * r2;
    contact->normal[0] = nx;
    contact->normal[1] = ny;
    contact->normal[2] = nz;
    contact->depth = depth;
    contact->g1 = o1;
    contact->g2 = o2;
    contact->side1 = -1;
    contact->side2 = -1;
    (void)skip;
    return 1;
}

int CollideEllipsoidBox(dGeomID o1, dGeomID o2, int flags, dContactGeom* contact, int skip) {
    if ((flags & 0xFFFF) < 1 || !contact) return 0;
    const auto* data = static_cast<const ChromeEllipsoidData*>(dGeomGetClassData(o1));
    const float rx = data ? std::max(data->radiusM, 0.01f) : 0.35f;
    const float ry = data ? std::max(data->heightM * 0.5f, 0.01f) : 0.925f;
    const dReal* p1 = dGeomGetPosition(o1);
    const dReal* p2 = dGeomGetPosition(o2);
    const dReal* R2 = dGeomGetRotation(o2);
    dVector3 lens;
    dGeomBoxGetLengths(o2, lens);
    const float hx = static_cast<float>(lens[0]) * 0.5f;
    const float hy = static_cast<float>(lens[1]) * 0.5f;
    const float hz = static_cast<float>(lens[2]) * 0.5f;

    const float rel[3] = {
        static_cast<float>(p1[0] - p2[0]),
        static_cast<float>(p1[1] - p2[1]),
        static_cast<float>(p1[2] - p2[2])
    };
    const float loc[3] = {
        static_cast<float>(R2[0]) * rel[0] + static_cast<float>(R2[4]) * rel[1] + static_cast<float>(R2[8]) * rel[2],
        static_cast<float>(R2[1]) * rel[0] + static_cast<float>(R2[5]) * rel[1] + static_cast<float>(R2[9]) * rel[2],
        static_cast<float>(R2[2]) * rel[0] + static_cast<float>(R2[6]) * rel[1] + static_cast<float>(R2[10]) * rel[2]
    };
    const float cl[3] = {
        std::clamp(loc[0], -hx, hx),
        std::clamp(loc[1], -hy, hy),
        std::clamp(loc[2], -hz, hz)
    };
    const float closestW[3] = {
        static_cast<float>(p2[0] + R2[0] * cl[0] + R2[1] * cl[1] + R2[2] * cl[2]),
        static_cast<float>(p2[1] + R2[4] * cl[0] + R2[5] * cl[1] + R2[6] * cl[2]),
        static_cast<float>(p2[2] + R2[8] * cl[0] + R2[9] * cl[1] + R2[10] * cl[2])
    };
    const float dx = static_cast<float>(p1[0]) - closestW[0];
    const float dy = static_cast<float>(p1[1]) - closestW[1];
    const float dz = static_cast<float>(p1[2]) - closestW[2];
    const float ex = dx / rx;
    const float ey = dy / ry;
    const float ez = dz / rx;
    const float eDistSq = ex * ex + ey * ey + ez * ez;
    if (eDistSq >= 1.0f) return 0;

    float nx = 0.0f, ny = 1.0f, nz = 0.0f;
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (dist > 1e-6f) {
        nx = dx / dist;
        ny = dy / dist;
        nz = dz / dist;
    }
    const float supR = std::sqrt(nx * nx * rx * rx + ny * ny * ry * ry + nz * nz * rx * rx);
    const float depth = supR - dist;
    if (depth <= 0.0f) return 0;

    contact->pos[0] = closestW[0];
    contact->pos[1] = closestW[1];
    contact->pos[2] = closestW[2];
    contact->normal[0] = nx;
    contact->normal[1] = ny;
    contact->normal[2] = nz;
    contact->depth = depth;
    contact->g1 = o1;
    contact->g2 = o2;
    contact->side1 = -1;
    contact->side2 = -1;
    (void)skip;
    return 1;
}

dColliderFn* EllipsoidGetColliderFn(int num) {
    if (num == dPlaneClass) return &CollideEllipsoidPlane;
    if (num == dSphereClass) return &CollideEllipsoidSphere;
    if (num == dBoxClass) return &CollideEllipsoidBox;
    return nullptr;
}

void EnsureOdeInitialized() {
    std::call_once(g_odeInitOnce, []() {
        dInitODE2(0);
        // Register custom Ellipsoid geom class (SRC: ChromeEngine2.c:112281-112299 FUN_100f4ea0)
        dGeomClass cls{};
        cls.bytes = static_cast<int>(sizeof(ChromeEllipsoidData));
        cls.collider = &EllipsoidGetColliderFn;
        cls.aabb = &EllipsoidGetAABB;
        cls.aabb_test = nullptr;
        cls.dtor = nullptr;
        g_ellipsoidGeomClassId = dCreateGeomClass(&cls);
    });
}

std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

inline void Mat3ToOdeMat3(const float R[9], dMatrix3 out) {
    out[0] = R[0]; out[1] = R[1]; out[2] = R[2];  out[3] = 0.0f;
    out[4] = R[3]; out[5] = R[4]; out[6] = R[5];  out[7] = 0.0f;
    out[8] = R[6]; out[9] = R[7]; out[10] = R[8]; out[11] = 0.0f;
}

inline void OdeMat3ToMat3(const dReal* R, float out[9]) {
    out[0] = static_cast<float>(R[0]); out[1] = static_cast<float>(R[1]); out[2] = static_cast<float>(R[2]);
    out[3] = static_cast<float>(R[4]); out[4] = static_cast<float>(R[5]); out[5] = static_cast<float>(R[6]);
    out[6] = static_cast<float>(R[8]); out[7] = static_cast<float>(R[9]); out[8] = static_cast<float>(R[10]);
}

inline float Vec3Dot(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline void Vec3Cross(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

inline float Vec3LenSq(const float a[3]) {
    return a[0] * a[0] + a[1] * a[1] + a[2] * a[2];
}

inline bool Vec3Normalize(float v[3]) {
    const float lenSq = Vec3LenSq(v);
    if (lenSq < 1e-12f) {
        return false;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    v[0] *= invLen;
    v[1] *= invLen;
    v[2] *= invLen;
    return true;
}

inline void MulMat3Vec3(const float R[9], const float v[3], float out[3]) {
    out[0] = R[0] * v[0] + R[1] * v[1] + R[2] * v[2];
    out[1] = R[3] * v[0] + R[4] * v[1] + R[5] * v[2];
    out[2] = R[6] * v[0] + R[7] * v[1] + R[8] * v[2];
}

void ClosestPointOnTriangle(const float p[3],
                            const float a[3],
                            const float b[3],
                            const float c[3],
                            float out[3]) {
    const float ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float ac[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const float ap[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};

    const float d1 = Vec3Dot(ab, ap);
    const float d2 = Vec3Dot(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f) {
        out[0] = a[0]; out[1] = a[1]; out[2] = a[2];
        return;
    }

    const float bp[3] = {p[0] - b[0], p[1] - b[1], p[2] - b[2]};
    const float d3 = Vec3Dot(ab, bp);
    const float d4 = Vec3Dot(ac, bp);
    if (d3 >= 0.0f && d4 <= d3) {
        out[0] = b[0]; out[1] = b[1]; out[2] = b[2];
        return;
    }

    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) {
        const float v = d1 / (d1 - d3);
        out[0] = a[0] + v * ab[0];
        out[1] = a[1] + v * ab[1];
        out[2] = a[2] + v * ab[2];
        return;
    }

    const float cp[3] = {p[0] - c[0], p[1] - c[1], p[2] - c[2]};
    const float d5 = Vec3Dot(ab, cp);
    const float d6 = Vec3Dot(ac, cp);
    if (d6 >= 0.0f && d5 <= d6) {
        out[0] = c[0]; out[1] = c[1]; out[2] = c[2];
        return;
    }

    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) {
        const float w = d2 / (d2 - d6);
        out[0] = a[0] + w * ac[0];
        out[1] = a[1] + w * ac[1];
        out[2] = a[2] + w * ac[2];
        return;
    }

    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f) {
        const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        out[0] = b[0] + w * (c[0] - b[0]);
        out[1] = b[1] + w * (c[1] - b[1]);
        out[2] = b[2] + w * (c[2] - b[2]);
        return;
    }

    const float denom = 1.0f / (va + vb + vc);
    const float v = vb * denom;
    const float w = vc * denom;
    out[0] = a[0] + ab[0] * v + ac[0] * w;
    out[1] = a[1] + ab[1] * v + ac[1] * w;
    out[2] = a[2] + ab[2] * v + ac[2] * w;
}

void FillOdeSurfaceParameters(const RuntimeOdeContactSurface& surf,
                              const float fdir1[3],
                              bool useFDir1,
                              dContact& outContact) {
    outContact.surface.mode = 0;
    if (surf.modeFlags & OdeContactMode::kMu2) outContact.surface.mode |= dContactMu2;
    if ((surf.modeFlags & OdeContactMode::kFDir1) || useFDir1) outContact.surface.mode |= dContactFDir1;
    if (surf.modeFlags & OdeContactMode::kBounce) outContact.surface.mode |= dContactBounce;
    if (surf.modeFlags & OdeContactMode::kSoftErp) outContact.surface.mode |= dContactSoftERP;
    if (surf.modeFlags & OdeContactMode::kSoftCfm) outContact.surface.mode |= dContactSoftCFM;
    if (surf.modeFlags & OdeContactMode::kMotion1) outContact.surface.mode |= dContactMotion1;
    if (surf.modeFlags & OdeContactMode::kMotion2) outContact.surface.mode |= dContactMotion2;
    if (surf.modeFlags & OdeContactMode::kSlip1) outContact.surface.mode |= dContactSlip1;
    if (surf.modeFlags & OdeContactMode::kSlip2) outContact.surface.mode |= dContactSlip2;
    if (surf.modeFlags & OdeContactMode::kApprox1_1) outContact.surface.mode |= dContactApprox1_1;
    if (surf.modeFlags & OdeContactMode::kApprox1_2) outContact.surface.mode |= dContactApprox1_2;

    outContact.surface.mu = (surf.mu > 1e8f) ? dInfinity : surf.mu;
    outContact.surface.mu2 = (surf.mu2 > 1e8f) ? dInfinity : surf.mu2;
    outContact.surface.bounce = surf.bounce;
    outContact.surface.bounce_vel = surf.bounceVel;
    outContact.surface.soft_erp = surf.softErp;
    outContact.surface.soft_cfm = surf.softCfm;
    outContact.surface.motion1 = surf.motion1;
    outContact.surface.motion2 = surf.motion2;
    outContact.surface.slip1 = surf.slip1;
    outContact.surface.slip2 = surf.slip2;

    if (useFDir1) {
        outContact.fdir1[0] = fdir1[0];
        outContact.fdir1[1] = fdir1[1];
        outContact.fdir1[2] = fdir1[2];
    } else {
        outContact.fdir1[0] = 0.0f;
        outContact.fdir1[1] = 0.0f;
        outContact.fdir1[2] = 0.0f;
    }
}

void SnapshotBodyMirror(RuntimeOdeBody& b) {
    b.mirrorValid = true;
    b.lastEnabled = b.enabled;
    b.lastGravityMode = b.gravityMode;
    std::memcpy(b.lastPos, b.pos, sizeof(b.lastPos));
    std::memcpy(b.lastRot, b.rot, sizeof(b.lastRot));
    std::memcpy(b.lastQuat, b.quat, sizeof(b.lastQuat));
    std::memcpy(b.lastLinVel, b.linVel, sizeof(b.lastLinVel));
    std::memcpy(b.lastAngVel, b.angVel, sizeof(b.lastAngVel));
    std::memcpy(b.lastForce, b.force, sizeof(b.lastForce));
    std::memcpy(b.lastTorque, b.torque, sizeof(b.lastTorque));
    b.lastMass = b.mass;
    std::memcpy(b.lastInertia, b.inertia, sizeof(b.lastInertia));
}

} // namespace

// ============================================================================
// Script string parsers for ODEWorld.scr / ODEPhysics.def / ODEGravityWalk.scr
// SRC: ChromeEngine2.c:108065-108110 (FUN_100e1e50), Data/Physics/ODEPhysics.def
// ============================================================================

uint32_t ParseOdeContactModeFlag(const std::string& flagName) {
    const std::string low = ToLowerAscii(flagName);
    if (low == "dcontactmu2") return OdeContactMode::kMu2;
    if (low == "dcontactfdir1") return OdeContactMode::kFDir1;
    if (low == "dcontactbounce") return OdeContactMode::kBounce;
    if (low == "dcontactsofterp") return OdeContactMode::kSoftErp;
    if (low == "dcontactsoftcfm") return OdeContactMode::kSoftCfm;
    if (low == "dcontactmotion1") return OdeContactMode::kMotion1;
    if (low == "dcontactmotion2") return OdeContactMode::kMotion2;
    if (low == "dcontactslip1") return OdeContactMode::kSlip1;
    if (low == "dcontactslip2") return OdeContactMode::kSlip2;
    if (low == "dcontactapprox1_1") return OdeContactMode::kApprox1_1;
    if (low == "dcontactapprox1_2") return OdeContactMode::kApprox1_2;
    if (low == "dcontactapprox1") return OdeContactMode::kApprox1;
    return 0u;
}

int32_t ParseOdeCollisionGeomClassName(const std::string& name) {
    const std::string low = ToLowerAscii(name);
    if (low == "terrain") return static_cast<int32_t>(OdeCollisionGeomClass::Terrain);
    if (low == "trees") return static_cast<int32_t>(OdeCollisionGeomClass::Trees);
    if (low == "nonodeobjects") return static_cast<int32_t>(OdeCollisionGeomClass::NonOdeObjects);
    if (low == "odeobjects") return static_cast<int32_t>(OdeCollisionGeomClass::OdeObjects);
    if (low == "odeobjectssamephysics") return static_cast<int32_t>(OdeCollisionGeomClass::OdeObjectsSamePhysics);
    return -1;
}

int32_t ParseOdeCollisionResponseName(const std::string& name) {
    const std::string low = ToLowerAscii(name);
    if (low == "ignore") return static_cast<int32_t>(OdeCollisionResponse::Ignore);
    if (low == "auto") return static_cast<int32_t>(OdeCollisionResponse::Auto);
    if (low == "bounce") return static_cast<int32_t>(OdeCollisionResponse::Bounce);
    if (low == "slide") return static_cast<int32_t>(OdeCollisionResponse::Slide);
    if (low == "stick") return static_cast<int32_t>(OdeCollisionResponse::Stick);
    if (low == "user") return static_cast<int32_t>(OdeCollisionResponse::User);
    return -1;
}

// ============================================================================
// RuntimeOdeWorld::Impl (real ODE 0.16.6 dSINGLE state)
// ============================================================================

struct RuntimeOdeWorld::Impl {
    dWorldID odeWorld = nullptr;
    dSpaceID globalOdeSpace = nullptr;
    dJointGroupID collisionOdeGroup = nullptr;

    struct GwFeedbackLink {
        RuntimeOdeGravityWalk* gw = nullptr;
        bool bodyIsFirst = true;
        dJointFeedback* fb = nullptr;
    };
    std::deque<dJointFeedback> stepFeedbacks;
    std::vector<GwFeedbackLink> gwFeedbackLinks;

    // Per-geom static/non-ODE triangle cache padded by StaticObjectsDistance (60 cm)
    // SRC: Data/Physics/ODEWorld.scr:37-42 (CacheParams StaticObjectsDistance(60)), ChromeEngine2.c:108787
    struct GeomTriCacheEntry {
        float minCm[3]{0.0f, 0.0f, 0.0f};
        float maxCm[3]{0.0f, 0.0f, 0.0f};
        uint32_t ownerObjHandle = 0u;
        const chrome::scene::RuntimeCollisionWorld* worldPtr = nullptr;
        uint64_t cachedStep = 0u;
        bool valid = false;
        bool hasAnimObjects = false;
        std::vector<chrome::scene::WorldTriangle> tris;
    };
    std::unordered_map<int32_t, GeomTriCacheEntry> geomTriCache;

    void AddContactJointWithFeedback(RuntimeOdeWorld& self,
                                     dBodyID b1,
                                     dBodyID b2,
                                     RuntimeOdeGravityWalk* gw1,
                                     RuntimeOdeGravityWalk* gw2,
                                     const dContact& contact) {
        // SRC: ChromeEngine2.c:107060-107148 (FUN_100e1170 AddContactJoint + dJointFeedback for physicsType == 9)
        if (!odeWorld || !collisionOdeGroup) return;
        dJointID cj = dJointCreateContact(odeWorld, collisionOdeGroup, &contact);
        dJointAttach(cj, b1, b2);
        if (gw1 || gw2) {
            stepFeedbacks.emplace_back();
            dJointFeedback& fb = stepFeedbacks.back();
            std::memset(&fb, 0, sizeof(fb));
            dJointSetFeedback(cj, &fb);
            if (gw1) {
                gwFeedbackLinks.push_back({gw1, true, &fb});
            }
            if (gw2) {
                gwFeedbackLinks.push_back({gw2, false, &fb});
            }
        }
        (void)self;
    }

    static void NearCallback(void* data, dGeomID o1, dGeomID o2) {
        auto* world = static_cast<RuntimeOdeWorld*>(data);
        if (!world || !o1 || !o2) return;

        if (dGeomIsSpace(o1) || dGeomIsSpace(o2)) {
            // Only collide the two spaces against each other here; each sub-space is self-collided
            // once in Step() to avoid O(N) duplicate limb-vs-limb contact joints when N spaces exist.
            // SRC: ChromeEngine2.c:107379-107383 (FUN_100e1730 -> dSpaceCollide)
            dSpaceCollide2(o1, o2, data, &NearCallback);
            return;
        }

        dBodyID b1 = dGeomGetBody(o1);
        dBodyID b2 = dGeomGetBody(o2);
        if (!b1 && !b2) return;
        if (b1 && b2 && b1 == b2) return;
        if (b1 && !dBodyIsEnabled(b1) && (!b2 || !dBodyIsEnabled(b2))) return;
        if (b2 && !dBodyIsEnabled(b2) && (!b1 || !dBodyIsEnabled(b1))) return;

        if (world->config_.enableSkipContactConnected && b1 && b2 &&
            dAreConnectedExcluding(b1, b2, dJointTypeContact)) {
            return;
        }

        auto* g1 = static_cast<RuntimeOdeGeom*>(dGeomGetData(o1));
        auto* g2 = static_cast<RuntimeOdeGeom*>(dGeomGetData(o2));
        RuntimeOdePhysics* p1 = g1 ? g1->ownerPhysics : nullptr;
        RuntimeOdePhysics* p2 = g2 ? g2->ownerPhysics : nullptr;

        const bool sameOwnerObj = (p1 && p2 && p1->OwnerControlObjectHandle() != 0u &&
                                   p1->OwnerControlObjectHandle() == p2->OwnerControlObjectHandle());
        const OdeCollisionGeomClass targetClass =
            (!b1 || !b2) ? OdeCollisionGeomClass::NonOdeObjects
                         : (sameOwnerObj ? OdeCollisionGeomClass::OdeObjectsSamePhysics
                                         : OdeCollisionGeomClass::OdeObjects);

        RuntimeOdeContactSurface surf{};
        float fdir1[3] = {0.0f, 1.0f, 0.0f};
        bool useFDir1 = false;
        if (!world->ResolveContactSurface(p1, p2, targetClass, surf, fdir1, useFDir1)) {
            return;
        }

        constexpr int kMaxContacts = 8;
        dContactGeom cgeoms[kMaxContacts];
        const int numC = dCollide(o1, o2, kMaxContacts, cgeoms, static_cast<int>(sizeof(dContactGeom)));
        if (numC <= 0) return;

        auto* gw1 = (p1 && p1->IsGravityWalk()) ? static_cast<RuntimeOdeGravityWalk*>(p1) : nullptr;
        auto* gw2 = (p2 && p2->IsGravityWalk()) ? static_cast<RuntimeOdeGravityWalk*>(p2) : nullptr;

        for (int i = 0; i < numC; ++i) {
            dContact c{};
            c.geom = cgeoms[i];
            // EnableMassPoint (+0x225): collapse contact position to geom center so contact forces produce zero torque
            // SRC: ChromeEngine2.dll:0x100DF38C-0x100DF3E8 (NearCallback / FUN_100e07a0),
            //      ChromeEngine2.c:105557-105566 (FUN_100def50 EnableMassPoint +0x225),
            //      Data/Physics/ODEGravityWalk.scr:43 (EnableMassPoint(1))
            if (p1 && p1->IsMassPoint() && c.geom.g1) {
                const dReal* gp = dGeomGetPosition(c.geom.g1);
                c.geom.pos[0] = gp[0];
                c.geom.pos[1] = gp[1];
                c.geom.pos[2] = gp[2];
            } else if (p2 && p2->IsMassPoint() && c.geom.g2) {
                const dReal* gp = dGeomGetPosition(c.geom.g2);
                c.geom.pos[0] = gp[0];
                c.geom.pos[1] = gp[1];
                c.geom.pos[2] = gp[2];
            }
            FillOdeSurfaceParameters(surf, fdir1, useFDir1, c);
            world->impl_->AddContactJointWithFeedback(*world, b1, b2, gw1, gw2, c);

            if (gw1) {
                const float n1[3] = {
                    static_cast<float>(c.geom.normal[0]),
                    static_cast<float>(c.geom.normal[1]),
                    static_cast<float>(c.geom.normal[2])
                };
                gw1->RecordContactNormal(n1);
            }
            if (gw2) {
                const float n2[3] = {
                    -static_cast<float>(c.geom.normal[0]),
                    -static_cast<float>(c.geom.normal[1]),
                    -static_cast<float>(c.geom.normal[2])
                };
                gw2->RecordContactNormal(n2);
            }
        }

        const float hitOde[3] = {
            static_cast<float>(cgeoms[0].pos[0]),
            static_cast<float>(cgeoms[0].pos[1]),
            static_cast<float>(cgeoms[0].pos[2])
        };
        if (p1) {
            world->NotifyCollision(p1, g1 ? g1->handle : 0,
                                   p2 ? p2->OwnerControlObjectHandle() : 0u,
                                   g2 ? g2->handle : 0, targetClass, hitOde);
        }
        if (p2) {
            world->NotifyCollision(p2, g2 ? g2->handle : 0,
                                   p1 ? p1->OwnerControlObjectHandle() : 0u,
                                   g1 ? g1->handle : 0, targetClass, hitOde);
        }
    }
};

// ============================================================================
// RuntimeOdeWorld
// ============================================================================

RuntimeOdeWorld::RuntimeOdeWorld()
    : impl_(std::make_unique<Impl>()) {}

RuntimeOdeWorld::~RuntimeOdeWorld() {
    Destroy();
}

void RuntimeOdeWorld::ApplyContactParamsNode(const chrome::script::RuntimeScriptNode& node,
                                             RuntimeOdeContactSurface& outSurface) {
    // SRC: ChromeEngine2.c:108065-108110 (FUN_100e1e50 ContactParams), Data/Physics/ODEWorld.scr:50-104
    outSurface = RuntimeOdeContactSurface{};
    for (const auto& c : node.children) {
        if (c.NameEquals("ZeroFlags")) {
            outSurface.modeFlags = 0u;
        } else if (c.NameEquals("SetModeFlag") && !c.params.empty()) {
            outSurface.modeFlags |= ParseOdeContactModeFlag(c.params[0].AsString());
        } else if ((c.NameEquals("Mu") || c.NameEquals("SetMu")) && !c.params.empty()) {
            outSurface.mu = c.params[0].AsFloat();
        } else if ((c.NameEquals("Mu2") || c.NameEquals("SetMu2")) && !c.params.empty()) {
            outSurface.mu2 = c.params[0].AsFloat();
        } else if ((c.NameEquals("Bounce") || c.NameEquals("SetBounce")) && !c.params.empty()) {
            outSurface.bounce = c.params[0].AsFloat();
        } else if ((c.NameEquals("BounceVel") || c.NameEquals("SetBounceVel")) && !c.params.empty()) {
            outSurface.bounceVel = c.params[0].AsFloat();
        } else if ((c.NameEquals("SoftERP") || c.NameEquals("SetSoftERP")) && !c.params.empty()) {
            outSurface.softErp = c.params[0].AsFloat();
        } else if ((c.NameEquals("SoftCFM") || c.NameEquals("SetSoftCFM")) && !c.params.empty()) {
            outSurface.softCfm = c.params[0].AsFloat();
        } else if ((c.NameEquals("Motion1") || c.NameEquals("SetMotion1")) && !c.params.empty()) {
            outSurface.motion1 = c.params[0].AsFloat();
        } else if ((c.NameEquals("Motion2") || c.NameEquals("SetMotion2")) && !c.params.empty()) {
            outSurface.motion2 = c.params[0].AsFloat();
        } else if ((c.NameEquals("Slip1") || c.NameEquals("SetSlip1")) && !c.params.empty()) {
            outSurface.slip1 = c.params[0].AsFloat();
        } else if ((c.NameEquals("Slip2") || c.NameEquals("SetSlip2")) && !c.params.empty()) {
            outSurface.slip2 = c.params[0].AsFloat();
        }
    }
}

bool RuntimeOdeWorld::Init(const std::filesystem::path& dataDir, std::string* outError) {
    // SRC: ChromeEngine2.c:107175-107290 (FUN_100e13c0 CODEPhysicsManager::Init)
    Destroy();
    EnsureOdeInitialized();
    dataDir_ = dataDir;
    config_ = RuntimeOdeWorldConfig{};

    // Default contact profiles prior to ODEWorld.scr
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Bounce)].modeFlags =
        OdeContactMode::kBounce | OdeContactMode::kSoftErp | OdeContactMode::kSoftCfm | OdeContactMode::kApprox1;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Bounce)].mu = 999999999.0f;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Bounce)].bounce = 0.0f;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Bounce)].softErp = 0.25f;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Bounce)].softCfm = 1e-6f;

    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Slide)].modeFlags =
        OdeContactMode::kMu2 | OdeContactMode::kSoftErp | OdeContactMode::kSoftCfm | OdeContactMode::kApprox1;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Slide)].mu = 400.0f;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Slide)].mu2 = 400.0f;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Slide)].softErp = 0.25f;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Slide)].softCfm = 1e-6f;

    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Stick)].modeFlags =
        OdeContactMode::kSoftErp | OdeContactMode::kSoftCfm | OdeContactMode::kApprox1;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Stick)].mu = 999999999.0f;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Stick)].softErp = 0.55f;
    config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Stick)].softCfm = 1e-6f;

    impl_->odeWorld = dWorldCreate();

    globalSpaceHandle_ = CreateSpace(nullptr, "GlobalSpace", 0, OdeGeomClass::HashSpace);
    if (auto* gs = FindSpace(globalSpaceHandle_)) {
        impl_->globalOdeSpace = static_cast<dSpaceID>(gs->odeSpace);
    }
    collisionJointGroupHandle_ = CreateJointGroup(nullptr, "CollisionJointGroup");
    if (auto* jg = FindJointGroup(collisionJointGroupHandle_)) {
        impl_->collisionOdeGroup = static_cast<dJointGroupID>(jg->odeGroup);
    }

    if (!dataDir_.empty()) {
        const auto worldScr = dataDir_ / "Physics" / "ODEWorld.scr";
        if (std::filesystem::exists(worldScr)) {
            std::string err;
            if (!LoadWorldScript(worldScr, err)) {
                if (outError) {
                    *outError = err;
                }
                return false;
            }
        }
    }

    // Apply world parameters to real ODE dWorldID
    dWorldSetGravity(impl_->odeWorld,
                     config_.gravity[0] * kChromeToOdeScale,
                     config_.gravity[1] * kChromeToOdeScale,
                     config_.gravity[2] * kChromeToOdeScale);
    dWorldSetERP(impl_->odeWorld, config_.erp);
    dWorldSetCFM(impl_->odeWorld, config_.cfm);
    dWorldSetContactSurfaceLayer(impl_->odeWorld, 0.001f);
    dWorldSetQuickStepW(impl_->odeWorld, 0.9f);
    return true;
}

void RuntimeOdeWorld::Destroy() {
    auxPhysics_.clear();
    physicsObjects_.clear();
    if (impl_) {
        impl_->geomTriCache.clear();
    }

    // Destroy real ODE objects before clearing maps
    for (auto& [h, j] : joints_) {
        if (j && j->odeJoint && j->groupHandle == 0) {
            dJointDestroy(static_cast<dJointID>(j->odeJoint));
        }
    }
    joints_.clear();

    for (auto& [h, jg] : jointGroups_) {
        if (jg && jg->odeGroup) {
            dJointGroupDestroy(static_cast<dJointGroupID>(jg->odeGroup));
        }
    }
    jointGroups_.clear();
    impl_->collisionOdeGroup = nullptr;

    // Destroy geoms (non-space geoms; spaces cleaned up below)
    for (auto& [h, g] : geoms_) {
        if (g && g->odeGeom) {
            dGeomDestroy(static_cast<dGeomID>(g->odeGeom));
            g->odeGeom = nullptr;
        }
    }
    geoms_.clear();

    // Destroy child spaces before global space
    for (auto& [h, sp] : spaces_) {
        if (sp && sp->odeSpace && h != globalSpaceHandle_) {
            dSpaceSetCleanup(static_cast<dSpaceID>(sp->odeSpace), 0);
            dSpaceDestroy(static_cast<dSpaceID>(sp->odeSpace));
            sp->odeSpace = nullptr;
        }
    }
    if (auto it = spaces_.find(globalSpaceHandle_); it != spaces_.end() && it->second && it->second->odeSpace) {
        dSpaceSetCleanup(static_cast<dSpaceID>(it->second->odeSpace), 0);
        dSpaceDestroy(static_cast<dSpaceID>(it->second->odeSpace));
        it->second->odeSpace = nullptr;
    }
    spaces_.clear();
    impl_->globalOdeSpace = nullptr;

    for (auto& [h, b] : bodies_) {
        if (b && b->odeBody) {
            dBodyDestroy(static_cast<dBodyID>(b->odeBody));
            b->odeBody = nullptr;
        }
    }
    bodies_.clear();

    if (impl_->odeWorld) {
        dWorldDestroy(impl_->odeWorld);
        impl_->odeWorld = nullptr;
    }
    impl_->stepFeedbacks.clear();
    impl_->gwFeedbackLinks.clear();

    handles_.Clear();
    globalSpaceHandle_ = 0;
    collisionJointGroupHandle_ = 0;
    stepAccumulatorSec_ = 0.0f;
}

bool RuntimeOdeWorld::LoadWorldScript(const std::filesystem::path& scrPath, std::string& outError) {
    // SRC: ChromeEngine2.c:107709-108110 (FUN_100e1e50), Data/Physics/ODEWorld.scr
    chrome::script::RuntimeScriptParser parser;
    std::vector<chrome::script::RuntimeScriptNode> nodes;
    if (!parser.ParseFile(scrPath, nodes, outError)) {
        return false;
    }

    for (const auto& node : nodes) {
        if (node.NameEquals("WorldParams")) {
            for (const auto& c : node.children) {
                if (c.NameEquals("EnableODE") && !c.params.empty()) {
                    config_.enableOde = (c.params[0].AsInt() != 0);
                } else if (c.NameEquals("EnableRender") && !c.params.empty()) {
                    config_.enableRender = (c.params[0].AsInt() != 0);
                } else if (c.NameEquals("EnableAutoUpdate") && !c.params.empty()) {
                    config_.enableAutoUpdate = (c.params[0].AsInt() != 0);
                } else if (c.NameEquals("SetGravity") && c.params.size() >= 3) {
                    config_.gravity[0] = c.params[0].AsFloat();
                    config_.gravity[1] = c.params[1].AsFloat();
                    config_.gravity[2] = c.params[2].AsFloat();
                } else if (c.NameEquals("SetERP") && !c.params.empty()) {
                    config_.erp = c.params[0].AsFloat();
                } else if (c.NameEquals("SetCFM") && !c.params.empty()) {
                    config_.cfm = c.params[0].AsFloat();
                } else if (c.NameEquals("EnableUpdateInterlace") && !c.params.empty()) {
                    config_.enableUpdateInterlace = (c.params[0].AsInt() != 0);
                } else if (c.NameEquals("EnableFixedUpdateTime") && !c.params.empty()) {
                    config_.enableFixedUpdateTime = (c.params[0].AsInt() != 0);
                } else if (c.NameEquals("SetFixedUpdateTime") && !c.params.empty()) {
                    const float ft = c.params[0].AsFloat();
                    if (ft > 1e-5f) config_.fixedUpdateTime = ft;
                } else if (c.NameEquals("SetMinUpdateTime") && !c.params.empty()) {
                    config_.minUpdateTime = c.params[0].AsFloat();
                } else if (c.NameEquals("SetMaxUpdateTime") && !c.params.empty()) {
                    config_.maxUpdateTime = c.params[0].AsFloat();
                } else if (c.NameEquals("EnableStepFast") && !c.params.empty()) {
                    config_.enableStepFast = (c.params[0].AsInt() != 0);
                } else if (c.NameEquals("SetMinStepFastIterations") && !c.params.empty()) {
                    config_.minStepFastIterations = c.params[0].AsInt();
                } else if (c.NameEquals("SetMaxStepFastIterations") && !c.params.empty()) {
                    config_.maxStepFastIterations = c.params[0].AsInt();
                } else if (c.NameEquals("SetJointCountThreshold") && !c.params.empty()) {
                    config_.jointCountThreshold = c.params[0].AsInt();
                } else if (c.NameEquals("SetJointCountDivisor") && !c.params.empty()) {
                    config_.jointCountDivisor = std::max(1, c.params[0].AsInt());
                } else if (c.NameEquals("EnableSkipContactConnected") && !c.params.empty()) {
                    config_.enableSkipContactConnected = (c.params[0].AsInt() != 0);
                } else if ((c.NameEquals("SetLinearAbsorberCoefficient") || c.NameEquals("SetLinearAbsorberCoeff")) && !c.params.empty()) {
                    config_.linearAbsorberCoeff = c.params[0].AsFloat();
                } else if ((c.NameEquals("SetAngularAbsorberCoefficient") || c.NameEquals("SetAngularAbsorberCoeff")) && !c.params.empty()) {
                    config_.angularAbsorberCoeff = c.params[0].AsFloat();
                }
            }
        } else if (node.NameEquals("CacheParams")) {
            for (const auto& c : node.children) {
                if ((c.NameEquals("TerrainDistance") || c.NameEquals("SetTerrainCacheDist")) && !c.params.empty()) {
                    config_.terrainCacheDist = c.params[0].AsFloat();
                } else if ((c.NameEquals("StaticObjectsDistance") || c.NameEquals("SetStaticObjectsCacheDist")) && !c.params.empty()) {
                    config_.staticObjectsCacheDist = c.params[0].AsFloat();
                } else if ((c.NameEquals("TreesDistance") || c.NameEquals("SetTreesCacheDist")) && !c.params.empty()) {
                    config_.treesCacheDist = c.params[0].AsFloat();
                }
            }
        } else if (node.NameEquals("ContactParams") && !node.params.empty()) {
            const int32_t resp = ParseOdeCollisionResponseName(node.params[0].AsString());
            if (resp >= 0 && resp < 6) {
                ApplyContactParamsNode(node, config_.defaultContacts[resp]);
            }
        }
    }

    if (impl_->odeWorld) {
        dWorldSetGravity(impl_->odeWorld,
                         config_.gravity[0] * kChromeToOdeScale,
                         config_.gravity[1] * kChromeToOdeScale,
                         config_.gravity[2] * kChromeToOdeScale);
        dWorldSetERP(impl_->odeWorld, config_.erp);
        dWorldSetCFM(impl_->odeWorld, config_.cfm);
    }
    return true;
}

void RuntimeOdeWorld::SetGravityChrome(const float g[3]) {
    config_.gravity[0] = g[0];
    config_.gravity[1] = g[1];
    config_.gravity[2] = g[2];
    if (impl_->odeWorld) {
        dWorldSetGravity(impl_->odeWorld,
                         g[0] * kChromeToOdeScale,
                         g[1] * kChromeToOdeScale,
                         g[2] * kChromeToOdeScale);
    }
}

void RuntimeOdeWorld::GetGravityChrome(float outG[3]) const {
    if (impl_->odeWorld) {
        dVector3 g;
        dWorldGetGravity(impl_->odeWorld, g);
        outG[0] = static_cast<float>(g[0]) * kOdeToChromeScale;
        outG[1] = static_cast<float>(g[1]) * kOdeToChromeScale;
        outG[2] = static_cast<float>(g[2]) * kOdeToChromeScale;
    } else {
        outG[0] = config_.gravity[0];
        outG[1] = config_.gravity[1];
        outG[2] = config_.gravity[2];
    }
}

void RuntimeOdeWorld::SetErp(float erp) {
    config_.erp = erp;
    if (impl_->odeWorld) dWorldSetERP(impl_->odeWorld, erp);
}

void RuntimeOdeWorld::SetCfm(float cfm) {
    config_.cfm = cfm;
    if (impl_->odeWorld) dWorldSetCFM(impl_->odeWorld, cfm);
}

void RuntimeOdeWorld::SetStepSize(float stepSec) {
    if (stepSec > 1e-5f) {
        config_.fixedUpdateTime = stepSec;
    }
}

RuntimeOdePhysics* RuntimeOdeWorld::CreatePhysicsForObject(uint32_t controlObjectHandle) {
    DestroyPhysicsForObject(controlObjectHandle);
    auto phys = std::make_unique<RuntimeOdePhysics>(*this, controlObjectHandle);
    RuntimeOdePhysics* ptr = phys.get();
    physicsObjects_[controlObjectHandle] = std::move(phys);
    return ptr;
}

RuntimeOdeGravityWalk* RuntimeOdeWorld::CreateGravityWalkForObject(uint32_t controlObjectHandle,
                                                                   const float worldPosChrome[3],
                                                                   float radiusChrome,
                                                                   float heightChrome) {
    DestroyPhysicsForObject(controlObjectHandle);
    auto gw = std::make_unique<RuntimeOdeGravityWalk>(*this, controlObjectHandle);
    const std::filesystem::path gwScr = dataDir_.empty() ? std::filesystem::path{} : (dataDir_ / "Physics" / "ODEGravityWalk.scr");
    gw->Init(worldPosChrome, radiusChrome, heightChrome, gwScr, nullptr);
    RuntimeOdeGravityWalk* ptr = gw.get();
    physicsObjects_[controlObjectHandle] = std::move(gw);
    return ptr;
}

RuntimeOdePhysics* RuntimeOdeWorld::FindPhysicsForObject(uint32_t controlObjectHandle) const {
    const auto it = physicsObjects_.find(controlObjectHandle);
    return (it != physicsObjects_.end()) ? it->second.get() : nullptr;
}

RuntimeOdeGravityWalk* RuntimeOdeWorld::FindGravityWalkForObject(uint32_t controlObjectHandle) const {
    RuntimeOdePhysics* p = FindPhysicsForObject(controlObjectHandle);
    return (p && p->IsGravityWalk()) ? static_cast<RuntimeOdeGravityWalk*>(p) : nullptr;
}

void RuntimeOdeWorld::DestroyPhysicsForObject(uint32_t controlObjectHandle) {
    physicsObjects_.erase(controlObjectHandle);
}

void RuntimeOdeWorld::SetCollisionWorld(const chrome::scene::RuntimeCollisionWorld* world) {
    collisionWorld_ = world;
    InvalidateGeomTriCache();
}

void RuntimeOdeWorld::InvalidateGeomTriCache() {
    // SRC: ChromeEngine2.c:28286 (FUN_10025d90), 108787 (StaticObjects), 156106 (FUN_1013d940), Data/Physics/ODEWorld.scr:37-42
    if (impl_) {
        impl_->geomTriCache.clear();
    }
}

void RuntimeOdeWorld::RegisterAuxPhysics(RuntimeOdePhysics* phys) {
    // SRC: ChromeEngine2.c:107420-107432 (FUN_100e1730), 199274-199350 (FUN_1018c530)
    if (!phys) return;
    if (std::find(auxPhysics_.begin(), auxPhysics_.end(), phys) == auxPhysics_.end()) {
        auxPhysics_.push_back(phys);
    }
}

void RuntimeOdeWorld::UnregisterAuxPhysics(RuntimeOdePhysics* phys) {
    if (!phys) return;
    auxPhysics_.erase(std::remove(auxPhysics_.begin(), auxPhysics_.end(), phys), auxPhysics_.end());
}

// ============================================================================
// Body API (real ODE dBodyID-backed)
// ============================================================================

void RuntimeOdeWorld::SyncBodyMirrorToOde(RuntimeOdeBody& b) {
    if (!b.odeBody) return;
    dBodyID id = static_cast<dBodyID>(b.odeBody);
    if (!b.mirrorValid) {
        SyncBodyOdeToMirror(b);
        return;
    }
    if (b.enabled != b.lastEnabled) {
        if (b.enabled) dBodyEnable(id);
        else dBodyDisable(id);
    }
    if (b.gravityMode != b.lastGravityMode) {
        dBodySetGravityMode(id, b.gravityMode ? 1 : 0);
    }
    if (std::memcmp(b.pos, b.lastPos, sizeof(b.pos)) != 0) {
        dBodySetPosition(id, b.pos[0], b.pos[1], b.pos[2]);
    }
    const bool rotChanged = (std::memcmp(b.rot, b.lastRot, sizeof(b.rot)) != 0);
    const bool quatChanged = (std::memcmp(b.quat, b.lastQuat, sizeof(b.quat)) != 0);
    if (rotChanged) {
        dMatrix3 R;
        Mat3ToOdeMat3(b.rot, R);
        dBodySetRotation(id, R);
        const dReal* q = dBodyGetQuaternion(id);
        b.quat[0] = static_cast<float>(q[0]); b.quat[1] = static_cast<float>(q[1]);
        b.quat[2] = static_cast<float>(q[2]); b.quat[3] = static_cast<float>(q[3]);
    } else if (quatChanged) {
        dQuaternion q = {b.quat[0], b.quat[1], b.quat[2], b.quat[3]};
        dBodySetQuaternion(id, q);
        OdeMat3ToMat3(dBodyGetRotation(id), b.rot);
    }
    if (std::memcmp(b.linVel, b.lastLinVel, sizeof(b.linVel)) != 0) {
        dBodySetLinearVel(id, b.linVel[0], b.linVel[1], b.linVel[2]);
    }
    if (std::memcmp(b.angVel, b.lastAngVel, sizeof(b.angVel)) != 0) {
        dBodySetAngularVel(id, b.angVel[0], b.angVel[1], b.angVel[2]);
    }
    if (std::memcmp(b.force, b.lastForce, sizeof(b.force)) != 0) {
        dBodySetForce(id, b.force[0], b.force[1], b.force[2]);
    }
    if (std::memcmp(b.torque, b.lastTorque, sizeof(b.torque)) != 0) {
        dBodySetTorque(id, b.torque[0], b.torque[1], b.torque[2]);
    }
    if (std::fabs(b.mass - b.lastMass) > 1e-6f ||
        std::memcmp(b.inertia, b.lastInertia, sizeof(b.inertia)) != 0) {
        const float m = std::max(b.mass, 1e-4f);
        dMass dm;
        dMassSetParameters(&dm, m,
                           b.centerOfGravity[0], b.centerOfGravity[1], b.centerOfGravity[2],
                           std::max(b.inertia[0], 1e-5f), std::max(b.inertia[4], 1e-5f), std::max(b.inertia[8], 1e-5f),
                           b.inertia[1], b.inertia[2], b.inertia[5]);
        if (dMassCheck(&dm)) {
            dBodySetMass(id, &dm);
        } else {
            dMassSetSphereTotal(&dm, m, 0.2f);
            dBodySetMass(id, &dm);
        }
    }
    SnapshotBodyMirror(b);
}

void RuntimeOdeWorld::SyncBodyOdeToMirror(RuntimeOdeBody& b) {
    if (!b.odeBody) return;
    dBodyID id = static_cast<dBodyID>(b.odeBody);
    b.enabled = (dBodyIsEnabled(id) != 0);
    b.gravityMode = (dBodyGetGravityMode(id) != 0);
    const dReal* p = dBodyGetPosition(id);
    b.pos[0] = static_cast<float>(p[0]); b.pos[1] = static_cast<float>(p[1]); b.pos[2] = static_cast<float>(p[2]);
    OdeMat3ToMat3(dBodyGetRotation(id), b.rot);
    const dReal* q = dBodyGetQuaternion(id);
    b.quat[0] = static_cast<float>(q[0]); b.quat[1] = static_cast<float>(q[1]);
    b.quat[2] = static_cast<float>(q[2]); b.quat[3] = static_cast<float>(q[3]);
    const dReal* lv = dBodyGetLinearVel(id);
    b.linVel[0] = static_cast<float>(lv[0]); b.linVel[1] = static_cast<float>(lv[1]); b.linVel[2] = static_cast<float>(lv[2]);
    const dReal* av = dBodyGetAngularVel(id);
    b.angVel[0] = static_cast<float>(av[0]); b.angVel[1] = static_cast<float>(av[1]); b.angVel[2] = static_cast<float>(av[2]);
    const dReal* f = dBodyGetForce(id);
    b.force[0] = static_cast<float>(f[0]); b.force[1] = static_cast<float>(f[1]); b.force[2] = static_cast<float>(f[2]);
    const dReal* t = dBodyGetTorque(id);
    b.torque[0] = static_cast<float>(t[0]); b.torque[1] = static_cast<float>(t[1]); b.torque[2] = static_cast<float>(t[2]);
    dMass dm;
    dBodyGetMass(id, &dm);
    b.mass = static_cast<float>(dm.mass);
    b.centerOfGravity[0] = static_cast<float>(dm.c[0]);
    b.centerOfGravity[1] = static_cast<float>(dm.c[1]);
    b.centerOfGravity[2] = static_cast<float>(dm.c[2]);
    OdeMat3ToMat3(dm.I, b.inertia);
    RecomputeBodyMassInverses(b);
    SnapshotBodyMirror(b);
}

int32_t RuntimeOdeWorld::CreateBody(RuntimeOdePhysics* owner, const std::string& name) {
    if (!impl_->odeWorld) return 0;
    auto body = std::make_unique<RuntimeOdeBody>();
    body->name = name;
    body->ownerPhysics = owner;
    dBodyID odeB = dBodyCreate(impl_->odeWorld);
    body->odeBody = odeB;
    dBodySetData(odeB, body.get());
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::Body, body.get());
    body->handle = h;
    SyncBodyOdeToMirror(*body);
    bodies_[h] = std::move(body);
    if (owner) {
        owner->RegisterBody(name, h);
    }
    return h;
}

void RuntimeOdeWorld::DestroyBody(int32_t bodyHandle) {
    const auto it = bodies_.find(bodyHandle);
    if (it == bodies_.end()) return;

    for (auto& [gh, g] : geoms_) {
        if (g && g->bodyHandle == bodyHandle) {
            if (g->odeGeom) dGeomSetBody(static_cast<dGeomID>(g->odeGeom), nullptr);
            g->bodyHandle = 0;
        }
    }
    for (auto& [jh, j] : joints_) {
        if (j && (j->body1 == bodyHandle || j->body2 == bodyHandle)) {
            if (j->body1 == bodyHandle) j->body1 = 0;
            if (j->body2 == bodyHandle) j->body2 = 0;
        }
    }
    if (it->second->ownerPhysics) {
        it->second->ownerPhysics->UnregisterBody(bodyHandle);
    }
    if (it->second->odeBody) {
        dBodyDestroy(static_cast<dBodyID>(it->second->odeBody));
        it->second->odeBody = nullptr;
    }
    handles_.Release(bodyHandle);
    bodies_.erase(it);
}

RuntimeOdeBody* RuntimeOdeWorld::FindBody(int32_t bodyHandle) const {
    return handles_.Resolve<RuntimeOdeBody>(bodyHandle, RuntimeOdeHandleKind::Body);
}

void RuntimeOdeWorld::SetBodyEnabled(int32_t bodyHandle, bool enabled) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        if (enabled) dBodyEnable(static_cast<dBodyID>(b->odeBody));
        else dBodyDisable(static_cast<dBodyID>(b->odeBody));
        b->enabled = enabled;
        b->lastEnabled = enabled;
    }
}

bool RuntimeOdeWorld::IsBodyEnabled(int32_t bodyHandle) const {
    if (const auto* b = FindBody(bodyHandle); b && b->odeBody) {
        return dBodyIsEnabled(static_cast<dBodyID>(b->odeBody)) != 0;
    }
    return false;
}

void RuntimeOdeWorld::SetBodyGravityMode(int32_t bodyHandle, bool mode) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodySetGravityMode(static_cast<dBodyID>(b->odeBody), mode ? 1 : 0);
        b->gravityMode = mode;
        b->lastGravityMode = mode;
    }
}

bool RuntimeOdeWorld::GetBodyGravityMode(int32_t bodyHandle) const {
    if (const auto* b = FindBody(bodyHandle); b && b->odeBody) {
        return dBodyGetGravityMode(static_cast<dBodyID>(b->odeBody)) != 0;
    }
    return true;
}

void RuntimeOdeWorld::SetBodyPositionOde(int32_t bodyHandle, const float posOde[3]) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodySetPosition(static_cast<dBodyID>(b->odeBody), posOde[0], posOde[1], posOde[2]);
        std::memcpy(b->pos, posOde, sizeof(b->pos));
        std::memcpy(b->lastPos, posOde, sizeof(b->lastPos));
    }
}

void RuntimeOdeWorld::GetBodyPositionOde(int32_t bodyHandle, float outPosOde[3]) const {
    if (const auto* b = FindBody(bodyHandle); b && b->odeBody) {
        const dReal* p = dBodyGetPosition(static_cast<dBodyID>(b->odeBody));
        outPosOde[0] = static_cast<float>(p[0]);
        outPosOde[1] = static_cast<float>(p[1]);
        outPosOde[2] = static_cast<float>(p[2]);
    } else {
        outPosOde[0] = outPosOde[1] = outPosOde[2] = 0.0f;
    }
}

void RuntimeOdeWorld::SetBodyRotationOde(int32_t bodyHandle, const float R[9]) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dMatrix3 m;
        Mat3ToOdeMat3(R, m);
        dBodySetRotation(static_cast<dBodyID>(b->odeBody), m);
        std::memcpy(b->rot, R, sizeof(b->rot));
        std::memcpy(b->lastRot, R, sizeof(b->lastRot));
        const dReal* q = dBodyGetQuaternion(static_cast<dBodyID>(b->odeBody));
        b->quat[0] = static_cast<float>(q[0]); b->quat[1] = static_cast<float>(q[1]);
        b->quat[2] = static_cast<float>(q[2]); b->quat[3] = static_cast<float>(q[3]);
        std::memcpy(b->lastQuat, b->quat, sizeof(b->lastQuat));
    }
}

void RuntimeOdeWorld::GetBodyRotationOde(int32_t bodyHandle, float outR[9]) const {
    if (const auto* b = FindBody(bodyHandle); b && b->odeBody) {
        OdeMat3ToMat3(dBodyGetRotation(static_cast<dBodyID>(b->odeBody)), outR);
    } else {
        outR[0] = 1; outR[1] = 0; outR[2] = 0;
        outR[3] = 0; outR[4] = 1; outR[5] = 0;
        outR[6] = 0; outR[7] = 0; outR[8] = 1;
    }
}

void RuntimeOdeWorld::SetBodyQuaternionOde(int32_t bodyHandle, const float q[4]) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dQuaternion dq = {q[0], q[1], q[2], q[3]};
        dBodySetQuaternion(static_cast<dBodyID>(b->odeBody), dq);
        std::memcpy(b->quat, q, sizeof(b->quat));
        std::memcpy(b->lastQuat, q, sizeof(b->lastQuat));
        OdeMat3ToMat3(dBodyGetRotation(static_cast<dBodyID>(b->odeBody)), b->rot);
        std::memcpy(b->lastRot, b->rot, sizeof(b->lastRot));
    }
}

void RuntimeOdeWorld::GetBodyQuaternionOde(int32_t bodyHandle, float outQ[4]) const {
    if (const auto* b = FindBody(bodyHandle); b && b->odeBody) {
        const dReal* q = dBodyGetQuaternion(static_cast<dBodyID>(b->odeBody));
        outQ[0] = static_cast<float>(q[0]); outQ[1] = static_cast<float>(q[1]);
        outQ[2] = static_cast<float>(q[2]); outQ[3] = static_cast<float>(q[3]);
    } else {
        outQ[0] = 1; outQ[1] = 0; outQ[2] = 0; outQ[3] = 0;
    }
}

void RuntimeOdeWorld::SetBodyLinearVelOde(int32_t bodyHandle, const float vOde[3]) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodySetLinearVel(static_cast<dBodyID>(b->odeBody), vOde[0], vOde[1], vOde[2]);
        std::memcpy(b->linVel, vOde, sizeof(b->linVel));
        std::memcpy(b->lastLinVel, vOde, sizeof(b->lastLinVel));
    }
}

void RuntimeOdeWorld::GetBodyLinearVelOde(int32_t bodyHandle, float outVOde[3]) const {
    if (const auto* b = FindBody(bodyHandle); b && b->odeBody) {
        const dReal* v = dBodyGetLinearVel(static_cast<dBodyID>(b->odeBody));
        outVOde[0] = static_cast<float>(v[0]);
        outVOde[1] = static_cast<float>(v[1]);
        outVOde[2] = static_cast<float>(v[2]);
    } else {
        outVOde[0] = outVOde[1] = outVOde[2] = 0.0f;
    }
}

void RuntimeOdeWorld::SetBodyAngularVelOde(int32_t bodyHandle, const float wOde[3]) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodySetAngularVel(static_cast<dBodyID>(b->odeBody), wOde[0], wOde[1], wOde[2]);
        std::memcpy(b->angVel, wOde, sizeof(b->angVel));
        std::memcpy(b->lastAngVel, wOde, sizeof(b->lastAngVel));
    }
}

void RuntimeOdeWorld::GetBodyAngularVelOde(int32_t bodyHandle, float outWOde[3]) const {
    if (const auto* b = FindBody(bodyHandle); b && b->odeBody) {
        const dReal* w = dBodyGetAngularVel(static_cast<dBodyID>(b->odeBody));
        outWOde[0] = static_cast<float>(w[0]);
        outWOde[1] = static_cast<float>(w[1]);
        outWOde[2] = static_cast<float>(w[2]);
    } else {
        outWOde[0] = outWOde[1] = outWOde[2] = 0.0f;
    }
}

void RuntimeOdeWorld::AddBodyForceOde(int32_t bodyHandle, const float fOde[3], bool autoWake) {
    // SRC: ChromeEngine2.c:101149-101260 (FUN_100d92b0..9520: auto-wake disabled body)
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodyID id = static_cast<dBodyID>(b->odeBody);
        if (autoWake && !dBodyIsEnabled(id)) {
            dBodyEnable(id);
            b->enabled = true;
            b->lastEnabled = true;
        }
        dBodyAddForce(id, fOde[0], fOde[1], fOde[2]);
        const dReal* f = dBodyGetForce(id);
        b->force[0] = static_cast<float>(f[0]); b->force[1] = static_cast<float>(f[1]); b->force[2] = static_cast<float>(f[2]);
        std::memcpy(b->lastForce, b->force, sizeof(b->lastForce));
    }
}

void RuntimeOdeWorld::AddBodyTorqueOde(int32_t bodyHandle, const float tOde[3], bool autoWake) {
    // SRC: ChromeEngine2.c:101149-101260 (FUN_100d92b0..9520: auto-wake disabled body)
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodyID id = static_cast<dBodyID>(b->odeBody);
        if (autoWake && !dBodyIsEnabled(id)) {
            dBodyEnable(id);
            b->enabled = true;
            b->lastEnabled = true;
        }
        dBodyAddTorque(id, tOde[0], tOde[1], tOde[2]);
        const dReal* t = dBodyGetTorque(id);
        b->torque[0] = static_cast<float>(t[0]); b->torque[1] = static_cast<float>(t[1]); b->torque[2] = static_cast<float>(t[2]);
        std::memcpy(b->lastTorque, b->torque, sizeof(b->lastTorque));
    }
}

void RuntimeOdeWorld::AddBodyRelForceOde(int32_t bodyHandle, const float fLocOde[3], bool autoWake) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodyID id = static_cast<dBodyID>(b->odeBody);
        if (autoWake && !dBodyIsEnabled(id)) {
            dBodyEnable(id);
            b->enabled = true;
            b->lastEnabled = true;
        }
        dBodyAddRelForce(id, fLocOde[0], fLocOde[1], fLocOde[2]);
        const dReal* f = dBodyGetForce(id);
        b->force[0] = static_cast<float>(f[0]); b->force[1] = static_cast<float>(f[1]); b->force[2] = static_cast<float>(f[2]);
        std::memcpy(b->lastForce, b->force, sizeof(b->lastForce));
    }
}

void RuntimeOdeWorld::AddBodyRelTorqueOde(int32_t bodyHandle, const float tLocOde[3], bool autoWake) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodyID id = static_cast<dBodyID>(b->odeBody);
        if (autoWake && !dBodyIsEnabled(id)) {
            dBodyEnable(id);
            b->enabled = true;
            b->lastEnabled = true;
        }
        dBodyAddRelTorque(id, tLocOde[0], tLocOde[1], tLocOde[2]);
        const dReal* t = dBodyGetTorque(id);
        b->torque[0] = static_cast<float>(t[0]); b->torque[1] = static_cast<float>(t[1]); b->torque[2] = static_cast<float>(t[2]);
        std::memcpy(b->lastTorque, b->torque, sizeof(b->lastTorque));
    }
}

void RuntimeOdeWorld::AddBodyForceAtPosOde(int32_t bodyHandle, const float fOde[3], const float pOde[3], bool autoWake) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodyID id = static_cast<dBodyID>(b->odeBody);
        if (autoWake && !dBodyIsEnabled(id)) {
            dBodyEnable(id);
            b->enabled = true;
            b->lastEnabled = true;
        }
        dBodyAddForceAtPos(id, fOde[0], fOde[1], fOde[2], pOde[0], pOde[1], pOde[2]);
        SyncBodyOdeToMirror(*b);
    }
}

void RuntimeOdeWorld::AddBodyForceAtRelPosOde(int32_t bodyHandle, const float fOde[3], const float pLocOde[3], bool autoWake) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodyID id = static_cast<dBodyID>(b->odeBody);
        if (autoWake && !dBodyIsEnabled(id)) {
            dBodyEnable(id);
            b->enabled = true;
            b->lastEnabled = true;
        }
        dBodyAddForceAtRelPos(id, fOde[0], fOde[1], fOde[2], pLocOde[0], pLocOde[1], pLocOde[2]);
        SyncBodyOdeToMirror(*b);
    }
}

void RuntimeOdeWorld::AddBodyRelForceAtPosOde(int32_t bodyHandle, const float fLocOde[3], const float pOde[3], bool autoWake) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodyID id = static_cast<dBodyID>(b->odeBody);
        if (autoWake && !dBodyIsEnabled(id)) {
            dBodyEnable(id);
            b->enabled = true;
            b->lastEnabled = true;
        }
        dBodyAddRelForceAtPos(id, fLocOde[0], fLocOde[1], fLocOde[2], pOde[0], pOde[1], pOde[2]);
        SyncBodyOdeToMirror(*b);
    }
}

void RuntimeOdeWorld::AddBodyRelForceAtRelPosOde(int32_t bodyHandle, const float fLocOde[3], const float pLocOde[3], bool autoWake) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodyID id = static_cast<dBodyID>(b->odeBody);
        if (autoWake && !dBodyIsEnabled(id)) {
            dBodyEnable(id);
            b->enabled = true;
            b->lastEnabled = true;
        }
        dBodyAddRelForceAtRelPos(id, fLocOde[0], fLocOde[1], fLocOde[2], pLocOde[0], pLocOde[1], pLocOde[2]);
        SyncBodyOdeToMirror(*b);
    }
}

void RuntimeOdeWorld::SetBodyForceOde(int32_t bodyHandle, const float fOde[3]) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodySetForce(static_cast<dBodyID>(b->odeBody), fOde[0], fOde[1], fOde[2]);
        std::memcpy(b->force, fOde, sizeof(b->force));
        std::memcpy(b->lastForce, fOde, sizeof(b->lastForce));
    }
}

void RuntimeOdeWorld::GetBodyForceOde(int32_t bodyHandle, float outFOde[3]) const {
    if (const auto* b = FindBody(bodyHandle); b && b->odeBody) {
        const dReal* f = dBodyGetForce(static_cast<dBodyID>(b->odeBody));
        outFOde[0] = static_cast<float>(f[0]); outFOde[1] = static_cast<float>(f[1]); outFOde[2] = static_cast<float>(f[2]);
    } else {
        outFOde[0] = outFOde[1] = outFOde[2] = 0.0f;
    }
}

void RuntimeOdeWorld::SetBodyTorqueOde(int32_t bodyHandle, const float tOde[3]) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dBodySetTorque(static_cast<dBodyID>(b->odeBody), tOde[0], tOde[1], tOde[2]);
        std::memcpy(b->torque, tOde, sizeof(b->torque));
        std::memcpy(b->lastTorque, tOde, sizeof(b->lastTorque));
    }
}

void RuntimeOdeWorld::GetBodyTorqueOde(int32_t bodyHandle, float outTOde[3]) const {
    if (const auto* b = FindBody(bodyHandle); b && b->odeBody) {
        const dReal* t = dBodyGetTorque(static_cast<dBodyID>(b->odeBody));
        outTOde[0] = static_cast<float>(t[0]); outTOde[1] = static_cast<float>(t[1]); outTOde[2] = static_cast<float>(t[2]);
    } else {
        outTOde[0] = outTOde[1] = outTOde[2] = 0.0f;
    }
}

void RuntimeOdeWorld::SetBodyMassSphereTotal(int32_t bodyHandle, float totalMass, float radiusOde) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dMass dm;
        dMassSetSphereTotal(&dm, std::max(totalMass, 1e-4f), std::max(radiusOde, 1e-3f));
        dBodySetMass(static_cast<dBodyID>(b->odeBody), &dm);
        SyncBodyOdeToMirror(*b);
    }
}

void RuntimeOdeWorld::SetBodyMassBoxTotal(int32_t bodyHandle, float totalMass, float lxOde, float lyOde, float lzOde) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dMass dm;
        dMassSetBoxTotal(&dm, std::max(totalMass, 1e-4f),
                         std::max(lxOde, 1e-3f), std::max(lyOde, 1e-3f), std::max(lzOde, 1e-3f));
        dBodySetMass(static_cast<dBodyID>(b->odeBody), &dm);
        SyncBodyOdeToMirror(*b);
    }
}

void RuntimeOdeWorld::SetBodyMassCappedCylinderTotal(int32_t bodyHandle, float totalMass, int32_t direction, float radiusOde, float lengthOde) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        const int dir = (direction >= 1 && direction <= 3) ? direction : 3;
        dMass dm;
        dMassSetCapsuleTotal(&dm, std::max(totalMass, 1e-4f), dir,
                             std::max(radiusOde, 1e-3f), std::max(lengthOde, 1e-4f));
        dBodySetMass(static_cast<dBodyID>(b->odeBody), &dm);
        SyncBodyOdeToMirror(*b);
    }
}

void RuntimeOdeWorld::SetBodyMassParameters(int32_t bodyHandle, float totalMass, const float cgOde[3], const float I[9]) {
    if (auto* b = FindBody(bodyHandle); b && b->odeBody) {
        dMass dm;
        dMassSetParameters(&dm, std::max(totalMass, 1e-4f),
                           cgOde[0], cgOde[1], cgOde[2],
                           std::max(I[0], 1e-5f), std::max(I[4], 1e-5f), std::max(I[8], 1e-5f),
                           I[1], I[2], I[5]);
        if (dMassCheck(&dm)) {
            dBodySetMass(static_cast<dBodyID>(b->odeBody), &dm);
        } else {
            dMassSetSphereTotal(&dm, std::max(totalMass, 1e-4f), 0.2f);
            dBodySetMass(static_cast<dBodyID>(b->odeBody), &dm);
        }
        SyncBodyOdeToMirror(*b);
    }
}

int32_t RuntimeOdeWorld::GetBodyNumContactJoints(int32_t bodyHandle) const {
    // SRC: ChromeEngine2.c:107002-107020 (FUN_100e0fd0: dBodyGetNumJoints -> dJointGetType == 4)
    const auto* b = FindBody(bodyHandle);
    if (!b || !b->odeBody) return 0;
    dBodyID id = static_cast<dBodyID>(b->odeBody);
    const int n = dBodyGetNumJoints(id);
    int32_t contacts = 0;
    for (int i = 0; i < n; ++i) {
        dJointID j = dBodyGetJoint(id, i);
        if (j && dJointGetType(j) == dJointTypeContact) {
            ++contacts;
        }
    }
    return contacts;
}

// ============================================================================
// Geom API (real ODE dGeomID-backed)
// ============================================================================

int32_t RuntimeOdeWorld::CreateSphereGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, float radiusChrome) {
    dSpaceID sp = nullptr;
    if (auto* s = FindSpace(spaceHandle)) sp = static_cast<dSpaceID>(s->odeSpace);
    const float rM = std::max(radiusChrome * kChromeToOdeScale, 1e-3f);
    auto geom = std::make_unique<RuntimeOdeGeom>();
    geom->name = name;
    geom->ownerPhysics = owner;
    geom->geomClass = OdeGeomClass::Sphere;
    geom->radius = rM;
    geom->spaceHandle = sp ? spaceHandle : 0;
    dGeomID odeG = dCreateSphere(sp, rM);
    geom->odeGeom = odeG;
    dGeomSetData(odeG, geom.get());
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::Geom, geom.get());
    geom->handle = h;
    geoms_[h] = std::move(geom);
    if (owner) owner->RegisterGeom(name, h);
    if (auto* s = FindSpace(spaceHandle); s && sp) s->geoms.push_back(h);
    return h;
}

int32_t RuntimeOdeWorld::CreateBoxGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, const float lengthsChrome[3]) {
    dSpaceID sp = nullptr;
    if (auto* s = FindSpace(spaceHandle)) sp = static_cast<dSpaceID>(s->odeSpace);
    const float lx = std::max(lengthsChrome[0] * kChromeToOdeScale, 1e-3f);
    const float ly = std::max(lengthsChrome[1] * kChromeToOdeScale, 1e-3f);
    const float lz = std::max(lengthsChrome[2] * kChromeToOdeScale, 1e-3f);
    auto geom = std::make_unique<RuntimeOdeGeom>();
    geom->name = name;
    geom->ownerPhysics = owner;
    geom->geomClass = OdeGeomClass::Box;
    geom->boxLengths[0] = lx; geom->boxLengths[1] = ly; geom->boxLengths[2] = lz;
    geom->spaceHandle = sp ? spaceHandle : 0;
    dGeomID odeG = dCreateBox(sp, lx, ly, lz);
    geom->odeGeom = odeG;
    dGeomSetData(odeG, geom.get());
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::Geom, geom.get());
    geom->handle = h;
    geoms_[h] = std::move(geom);
    if (owner) owner->RegisterGeom(name, h);
    if (auto* s = FindSpace(spaceHandle); s && sp) s->geoms.push_back(h);
    return h;
}

int32_t RuntimeOdeWorld::CreateCappedCylinderGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, float radiusChrome, float lengthChrome) {
    dSpaceID sp = nullptr;
    if (auto* s = FindSpace(spaceHandle)) sp = static_cast<dSpaceID>(s->odeSpace);
    const float rM = std::max(radiusChrome * kChromeToOdeScale, 1e-3f);
    const float lM = std::max(lengthChrome * kChromeToOdeScale, 1e-4f);
    auto geom = std::make_unique<RuntimeOdeGeom>();
    geom->name = name;
    geom->ownerPhysics = owner;
    geom->geomClass = OdeGeomClass::CappedCylinder;
    geom->radius = rM;
    geom->length = lM;
    geom->spaceHandle = sp ? spaceHandle : 0;
    dGeomID odeG = dCreateCapsule(sp, rM, lM);
    geom->odeGeom = odeG;
    dGeomSetData(odeG, geom.get());
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::Geom, geom.get());
    geom->handle = h;
    geoms_[h] = std::move(geom);
    if (owner) owner->RegisterGeom(name, h);
    if (auto* s = FindSpace(spaceHandle); s && sp) s->geoms.push_back(h);
    return h;
}

int32_t RuntimeOdeWorld::CreateEllipsoidGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, float radiusChrome, float heightChrome) {
    // SRC: ChromeEngine2.c:112281-112299 (FUN_100f4ea0 custom Ellipsoid dCreateGeomClass)
    EnsureOdeInitialized();
    dSpaceID sp = nullptr;
    if (auto* s = FindSpace(spaceHandle)) sp = static_cast<dSpaceID>(s->odeSpace);
    const float rM = std::max(radiusChrome * kChromeToOdeScale, 0.01f);
    const float hM = std::max(heightChrome * kChromeToOdeScale, 0.02f);
    auto geom = std::make_unique<RuntimeOdeGeom>();
    geom->name = name;
    geom->ownerPhysics = owner;
    geom->geomClass = OdeGeomClass::Ellipsoid;
    geom->radius = rM;
    geom->length = hM;
    geom->spaceHandle = sp ? spaceHandle : 0;
    dGeomID odeG = dCreateGeom(g_ellipsoidGeomClassId);
    auto* data = static_cast<ChromeEllipsoidData*>(dGeomGetClassData(odeG));
    if (data) {
        data->radiusM = rM;
        data->heightM = hM;
    }
    if (sp) dSpaceAdd(sp, odeG);
    geom->odeGeom = odeG;
    dGeomSetData(odeG, geom.get());
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::Geom, geom.get());
    geom->handle = h;
    geoms_[h] = std::move(geom);
    if (owner) owner->RegisterGeom(name, h);
    if (auto* s = FindSpace(spaceHandle); s && sp) s->geoms.push_back(h);
    return h;
}

int32_t RuntimeOdeWorld::CreatePlaneGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, float a, float b, float c, float dChrome) {
    dSpaceID sp = nullptr;
    if (auto* s = FindSpace(spaceHandle)) sp = static_cast<dSpaceID>(s->odeSpace);
    auto geom = std::make_unique<RuntimeOdeGeom>();
    geom->name = name;
    geom->ownerPhysics = owner;
    geom->geomClass = OdeGeomClass::Plane;
    geom->planeParams[0] = a;
    geom->planeParams[1] = b;
    geom->planeParams[2] = c;
    geom->planeParams[3] = dChrome * kChromeToOdeScale;
    geom->spaceHandle = sp ? spaceHandle : 0;
    dGeomID odeG = dCreatePlane(sp, a, b, c, dChrome * kChromeToOdeScale);
    geom->odeGeom = odeG;
    dGeomSetData(odeG, geom.get());
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::Geom, geom.get());
    geom->handle = h;
    geoms_[h] = std::move(geom);
    if (owner) owner->RegisterGeom(name, h);
    if (auto* s = FindSpace(spaceHandle); s && sp) s->geoms.push_back(h);
    return h;
}

int32_t RuntimeOdeWorld::CreateRayGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle, float lengthChrome) {
    dSpaceID sp = nullptr;
    if (auto* s = FindSpace(spaceHandle)) sp = static_cast<dSpaceID>(s->odeSpace);
    const float lM = std::max(lengthChrome * kChromeToOdeScale, 1e-4f);
    auto geom = std::make_unique<RuntimeOdeGeom>();
    geom->name = name;
    geom->ownerPhysics = owner;
    geom->geomClass = OdeGeomClass::Ray;
    geom->length = lM;
    geom->spaceHandle = sp ? spaceHandle : 0;
    dGeomID odeG = dCreateRay(sp, lM);
    geom->odeGeom = odeG;
    dGeomSetData(odeG, geom.get());
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::Geom, geom.get());
    geom->handle = h;
    geoms_[h] = std::move(geom);
    if (owner) owner->RegisterGeom(name, h);
    if (auto* s = FindSpace(spaceHandle); s && sp) s->geoms.push_back(h);
    return h;
}

int32_t RuntimeOdeWorld::CreateTransformGeom(RuntimeOdePhysics* owner, const std::string& name, int32_t spaceHandle) {
    dSpaceID sp = nullptr;
    if (auto* s = FindSpace(spaceHandle)) sp = static_cast<dSpaceID>(s->odeSpace);
    auto geom = std::make_unique<RuntimeOdeGeom>();
    geom->name = name;
    geom->ownerPhysics = owner;
    geom->geomClass = OdeGeomClass::GeomTransform;
    geom->spaceHandle = sp ? spaceHandle : 0;
    dGeomID odeG = dCreateGeomTransform(sp);
    dGeomTransformSetCleanup(odeG, 0); // Lifecycle managed via RuntimeOdeWorld::geoms_
    geom->odeGeom = odeG;
    dGeomSetData(odeG, geom.get());
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::Geom, geom.get());
    geom->handle = h;
    geoms_[h] = std::move(geom);
    if (owner) owner->RegisterGeom(name, h);
    if (auto* s = FindSpace(spaceHandle); s && sp) s->geoms.push_back(h);
    return h;
}

void RuntimeOdeWorld::DestroyGeom(int32_t geomHandle) {
    const auto it = geoms_.find(geomHandle);
    if (it == geoms_.end()) return;

    if (it->second->spaceHandle != 0) {
        if (auto* s = FindSpace(it->second->spaceHandle)) {
            s->geoms.erase(std::remove(s->geoms.begin(), s->geoms.end(), geomHandle), s->geoms.end());
        }
    }
    if (it->second->ownerPhysics) {
        it->second->ownerPhysics->UnregisterGeom(geomHandle);
    }
    if (it->second->odeGeom) {
        dGeomDestroy(static_cast<dGeomID>(it->second->odeGeom));
        it->second->odeGeom = nullptr;
    }
    handles_.Release(geomHandle);
    geoms_.erase(it);
    if (impl_) {
        impl_->geomTriCache.erase(geomHandle);
    }
}

RuntimeOdeGeom* RuntimeOdeWorld::FindGeom(int32_t geomHandle) const {
    return handles_.Resolve<RuntimeOdeGeom>(geomHandle, RuntimeOdeHandleKind::Geom);
}

void RuntimeOdeWorld::SetGeomBody(int32_t geomHandle, int32_t bodyHandle) {
    RuntimeOdeGeom* g = FindGeom(geomHandle);
    if (!g || !g->odeGeom) return;
    if (bodyHandle == 0) {
        dGeomSetBody(static_cast<dGeomID>(g->odeGeom), nullptr);
        g->bodyHandle = 0;
        return;
    }
    if (RuntimeOdeBody* b = FindBody(bodyHandle); b && b->odeBody) {
        dGeomSetBody(static_cast<dGeomID>(g->odeGeom), static_cast<dBodyID>(b->odeBody));
        g->bodyHandle = bodyHandle;
        std::memcpy(g->pos, b->pos, sizeof(g->pos));
        std::memcpy(g->rot, b->rot, sizeof(g->rot));
    }
}

void RuntimeOdeWorld::SetGeomEnabled(int32_t geomHandle, bool enabled) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom) {
        if (enabled) dGeomEnable(static_cast<dGeomID>(g->odeGeom));
        else dGeomDisable(static_cast<dGeomID>(g->odeGeom));
        g->enabled = enabled;
    }
}

void RuntimeOdeWorld::SetGeomPositionOde(int32_t geomHandle, const float posOde[3]) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom) {
        if (g->geomClass != OdeGeomClass::Plane) {
            dGeomSetPosition(static_cast<dGeomID>(g->odeGeom), posOde[0], posOde[1], posOde[2]);
        }
        std::memcpy(g->pos, posOde, sizeof(g->pos));
    }
}

void RuntimeOdeWorld::GetGeomPositionOde(int32_t geomHandle, float outPosOde[3]) const {
    if (const auto* g = FindGeom(geomHandle); g && g->odeGeom && g->geomClass != OdeGeomClass::Plane) {
        const dReal* p = dGeomGetPosition(static_cast<dGeomID>(g->odeGeom));
        outPosOde[0] = static_cast<float>(p[0]);
        outPosOde[1] = static_cast<float>(p[1]);
        outPosOde[2] = static_cast<float>(p[2]);
    } else if (g) {
        std::memcpy(outPosOde, g->pos, sizeof(g->pos));
    } else {
        outPosOde[0] = outPosOde[1] = outPosOde[2] = 0.0f;
    }
}

void RuntimeOdeWorld::SetGeomRotationOde(int32_t geomHandle, const float R[9]) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom) {
        if (g->geomClass != OdeGeomClass::Plane) {
            dMatrix3 m;
            Mat3ToOdeMat3(R, m);
            dGeomSetRotation(static_cast<dGeomID>(g->odeGeom), m);
        }
        std::memcpy(g->rot, R, sizeof(g->rot));
    }
}

void RuntimeOdeWorld::GetGeomRotationOde(int32_t geomHandle, float outR[9]) const {
    if (const auto* g = FindGeom(geomHandle); g && g->odeGeom && g->geomClass != OdeGeomClass::Plane) {
        OdeMat3ToMat3(dGeomGetRotation(static_cast<dGeomID>(g->odeGeom)), outR);
    } else if (g) {
        std::memcpy(outR, g->rot, sizeof(g->rot));
    } else {
        outR[0] = 1; outR[1] = 0; outR[2] = 0;
        outR[3] = 0; outR[4] = 1; outR[5] = 0;
        outR[6] = 0; outR[7] = 0; outR[8] = 1;
    }
}

void RuntimeOdeWorld::SetGeomCategoryBits(int32_t geomHandle, uint32_t bits) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom) {
        dGeomSetCategoryBits(static_cast<dGeomID>(g->odeGeom), bits);
        g->categoryBits = bits;
    }
}

void RuntimeOdeWorld::SetGeomCollideBits(int32_t geomHandle, uint32_t bits) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom) {
        dGeomSetCollideBits(static_cast<dGeomID>(g->odeGeom), bits);
        g->collideBits = bits;
    }
}

void RuntimeOdeWorld::SetSphereGeomRadius(int32_t geomHandle, float radiusChrome) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom && g->geomClass == OdeGeomClass::Sphere) {
        const float rM = std::max(radiusChrome * kChromeToOdeScale, 1e-3f);
        dGeomSphereSetRadius(static_cast<dGeomID>(g->odeGeom), rM);
        g->radius = rM;
    }
}

void RuntimeOdeWorld::SetBoxGeomLengths(int32_t geomHandle, const float lengthsChrome[3]) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom && g->geomClass == OdeGeomClass::Box) {
        const float lx = std::max(lengthsChrome[0] * kChromeToOdeScale, 1e-3f);
        const float ly = std::max(lengthsChrome[1] * kChromeToOdeScale, 1e-3f);
        const float lz = std::max(lengthsChrome[2] * kChromeToOdeScale, 1e-3f);
        dGeomBoxSetLengths(static_cast<dGeomID>(g->odeGeom), lx, ly, lz);
        g->boxLengths[0] = lx; g->boxLengths[1] = ly; g->boxLengths[2] = lz;
    }
}

void RuntimeOdeWorld::SetCappedCylinderGeomParams(int32_t geomHandle, float radiusChrome, float lengthChrome) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom && g->geomClass == OdeGeomClass::CappedCylinder) {
        const float rM = std::max(radiusChrome * kChromeToOdeScale, 1e-3f);
        const float lM = std::max(lengthChrome * kChromeToOdeScale, 1e-4f);
        dGeomCapsuleSetParams(static_cast<dGeomID>(g->odeGeom), rM, lM);
        g->radius = rM;
        g->length = lM;
    }
}

void RuntimeOdeWorld::SetEllipsoidGeomParams(int32_t geomHandle, float radiusChrome, float heightChrome) {
    // SRC: ChromeEngine2.c:101935-101950 (FUN_100da240 ODE_GeomEllipsoidSetParams)
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom && g->geomClass == OdeGeomClass::Ellipsoid) {
        const float rM = std::max(radiusChrome * kChromeToOdeScale, 0.01f);
        const float hM = std::max(heightChrome * kChromeToOdeScale, 0.02f);
        if (auto* data = static_cast<ChromeEllipsoidData*>(dGeomGetClassData(static_cast<dGeomID>(g->odeGeom)))) {
            data->radiusM = rM;
            data->heightM = hM;
        }
        g->radius = rM;
        g->length = hM;
        // Refresh AABB in space
        const dReal* p = dGeomGetPosition(static_cast<dGeomID>(g->odeGeom));
        dGeomSetPosition(static_cast<dGeomID>(g->odeGeom), p[0], p[1], p[2]);
    }
}

void RuntimeOdeWorld::SetPlaneGeomParams(int32_t geomHandle, float a, float b, float c, float dChrome) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom && g->geomClass == OdeGeomClass::Plane) {
        dGeomPlaneSetParams(static_cast<dGeomID>(g->odeGeom), a, b, c, dChrome * kChromeToOdeScale);
        g->planeParams[0] = a; g->planeParams[1] = b; g->planeParams[2] = c;
        g->planeParams[3] = dChrome * kChromeToOdeScale;
    }
}

void RuntimeOdeWorld::SetRayGeomLength(int32_t geomHandle, float lengthChrome) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom && g->geomClass == OdeGeomClass::Ray) {
        const float lM = std::max(lengthChrome * kChromeToOdeScale, 1e-4f);
        dGeomRaySetLength(static_cast<dGeomID>(g->odeGeom), lM);
        g->length = lM;
    }
}

void RuntimeOdeWorld::SetRayGeom(int32_t geomHandle, const float originChrome[3], const float dir[3]) {
    if (auto* g = FindGeom(geomHandle); g && g->odeGeom && g->geomClass == OdeGeomClass::Ray) {
        dGeomRaySet(static_cast<dGeomID>(g->odeGeom),
                    originChrome[0] * kChromeToOdeScale,
                    originChrome[1] * kChromeToOdeScale,
                    originChrome[2] * kChromeToOdeScale,
                    dir[0], dir[1], dir[2]);
        g->rayOrigin[0] = originChrome[0] * kChromeToOdeScale;
        g->rayOrigin[1] = originChrome[1] * kChromeToOdeScale;
        g->rayOrigin[2] = originChrome[2] * kChromeToOdeScale;
        std::memcpy(g->rayDir, dir, sizeof(g->rayDir));
    }
}

void RuntimeOdeWorld::SetGeomTransformChild(int32_t transformGeomHandle, int32_t childGeomHandle) {
    auto* tg = FindGeom(transformGeomHandle);
    auto* cg = FindGeom(childGeomHandle);
    if (!tg || !tg->odeGeom || tg->geomClass != OdeGeomClass::GeomTransform) return;
    dGeomTransformSetGeom(static_cast<dGeomID>(tg->odeGeom),
                          (cg && cg->odeGeom) ? static_cast<dGeomID>(cg->odeGeom) : nullptr);
    tg->transformChildGeom = cg ? childGeomHandle : 0;
}

void RuntimeOdeWorld::SetGeomTransformCleanup(int32_t transformGeomHandle, int32_t mode) {
    if (auto* tg = FindGeom(transformGeomHandle); tg && tg->geomClass == OdeGeomClass::GeomTransform) {
        tg->transformCleanup = mode;
        // Keep ODE internal cleanup = 0 so RuntimeOdeWorld::DestroyGeom never double-frees
    }
}

void RuntimeOdeWorld::SetGeomTransformInfo(int32_t transformGeomHandle, int32_t mode) {
    if (auto* tg = FindGeom(transformGeomHandle); tg && tg->odeGeom && tg->geomClass == OdeGeomClass::GeomTransform) {
        dGeomTransformSetInfo(static_cast<dGeomID>(tg->odeGeom), mode);
        tg->transformInfo = mode;
    }
}

void RuntimeOdeWorld::ComputeGeomWorldPose(const RuntimeOdeGeom& geom, float outPosOde[3], float outRot[9]) const {
    if (geom.odeGeom && geom.geomClass != OdeGeomClass::Plane) {
        const dReal* p = dGeomGetPosition(static_cast<dGeomID>(geom.odeGeom));
        outPosOde[0] = static_cast<float>(p[0]);
        outPosOde[1] = static_cast<float>(p[1]);
        outPosOde[2] = static_cast<float>(p[2]);
        OdeMat3ToMat3(dGeomGetRotation(static_cast<dGeomID>(geom.odeGeom)), outRot);
        return;
    }
    if (geom.bodyHandle != 0) {
        if (const RuntimeOdeBody* b = FindBody(geom.bodyHandle)) {
            std::memcpy(outPosOde, b->pos, sizeof(b->pos));
            std::memcpy(outRot, b->rot, sizeof(b->rot));
            return;
        }
    }
    std::memcpy(outPosOde, geom.pos, sizeof(geom.pos));
    std::memcpy(outRot, geom.rot, sizeof(geom.rot));
}

void RuntimeOdeWorld::ComputeGeomAabbChrome(const RuntimeOdeGeom& geom, float outMinChrome[3], float outMaxChrome[3]) const {
    if (geom.odeGeom) {
        dReal aabb[6];
        dGeomGetAABB(static_cast<dGeomID>(geom.odeGeom), aabb);
        outMinChrome[0] = static_cast<float>(aabb[0]) * kOdeToChromeScale;
        outMaxChrome[0] = static_cast<float>(aabb[1]) * kOdeToChromeScale;
        outMinChrome[1] = static_cast<float>(aabb[2]) * kOdeToChromeScale;
        outMaxChrome[1] = static_cast<float>(aabb[3]) * kOdeToChromeScale;
        outMinChrome[2] = static_cast<float>(aabb[4]) * kOdeToChromeScale;
        outMaxChrome[2] = static_cast<float>(aabb[5]) * kOdeToChromeScale;
        return;
    }
    outMinChrome[0] = outMinChrome[1] = outMinChrome[2] = 0.0f;
    outMaxChrome[0] = outMaxChrome[1] = outMaxChrome[2] = 0.0f;
}

// ============================================================================
// Space API
// ============================================================================

int32_t RuntimeOdeWorld::CreateSpace(RuntimeOdePhysics* owner, const std::string& name, int32_t parentSpaceHandle, OdeGeomClass spaceClass) {
    dSpaceID parentSp = nullptr;
    if (auto* ps = FindSpace(parentSpaceHandle)) parentSp = static_cast<dSpaceID>(ps->odeSpace);

    auto space = std::make_unique<RuntimeOdeSpace>();
    space->name = name;
    space->ownerPhysics = owner;
    space->parentSpaceHandle = parentSp ? parentSpaceHandle : 0;
    space->spaceClass = (spaceClass == OdeGeomClass::HashSpace) ? OdeGeomClass::HashSpace : OdeGeomClass::SimpleSpace;
    dSpaceID odeSp = (space->spaceClass == OdeGeomClass::HashSpace)
                         ? dHashSpaceCreate(parentSp)
                         : dSimpleSpaceCreate(parentSp);
    dSpaceSetCleanup(odeSp, 0);
    space->odeSpace = odeSp;
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::Space, space.get());
    space->handle = h;
    spaces_[h] = std::move(space);
    if (owner) owner->RegisterSpace(name, h);
    return h;
}

void RuntimeOdeWorld::DestroySpace(int32_t spaceHandle) {
    const auto it = spaces_.find(spaceHandle);
    if (it == spaces_.end()) return;
    if (it->second->ownerPhysics) {
        it->second->ownerPhysics->UnregisterSpace(spaceHandle);
    }
    if (it->second->odeSpace) {
        dSpaceSetCleanup(static_cast<dSpaceID>(it->second->odeSpace), 0);
        dSpaceDestroy(static_cast<dSpaceID>(it->second->odeSpace));
        it->second->odeSpace = nullptr;
    }
    handles_.Release(spaceHandle);
    spaces_.erase(it);
}

RuntimeOdeSpace* RuntimeOdeWorld::FindSpace(int32_t spaceHandle) const {
    return handles_.Resolve<RuntimeOdeSpace>(spaceHandle, RuntimeOdeHandleKind::Space);
}

void RuntimeOdeWorld::SpaceAdd(int32_t spaceHandle, int32_t geomHandle) {
    RuntimeOdeSpace* s = FindSpace(spaceHandle);
    RuntimeOdeGeom* g = FindGeom(geomHandle);
    if (!s || !g || !s->odeSpace || !g->odeGeom) return;
    if (g->spaceHandle == spaceHandle) return;
    if (g->spaceHandle != 0) SpaceRemove(g->spaceHandle, geomHandle);
    dSpaceAdd(static_cast<dSpaceID>(s->odeSpace), static_cast<dGeomID>(g->odeGeom));
    s->geoms.push_back(geomHandle);
    g->spaceHandle = spaceHandle;
}

void RuntimeOdeWorld::SpaceRemove(int32_t spaceHandle, int32_t geomHandle) {
    RuntimeOdeSpace* s = FindSpace(spaceHandle);
    RuntimeOdeGeom* g = FindGeom(geomHandle);
    if (!s || !s->odeSpace) return;
    if (g && g->odeGeom && dSpaceQuery(static_cast<dSpaceID>(s->odeSpace), static_cast<dGeomID>(g->odeGeom))) {
        dSpaceRemove(static_cast<dSpaceID>(s->odeSpace), static_cast<dGeomID>(g->odeGeom));
    }
    s->geoms.erase(std::remove(s->geoms.begin(), s->geoms.end(), geomHandle), s->geoms.end());
    if (g && g->spaceHandle == spaceHandle) g->spaceHandle = 0;
}

bool RuntimeOdeWorld::SpaceQuery(int32_t spaceHandle, int32_t geomHandle) const {
    const RuntimeOdeSpace* s = FindSpace(spaceHandle);
    const RuntimeOdeGeom* g = FindGeom(geomHandle);
    if (!s || !g || !s->odeSpace || !g->odeGeom) return false;
    return dSpaceQuery(static_cast<dSpaceID>(s->odeSpace), static_cast<dGeomID>(g->odeGeom)) != 0;
}

// ============================================================================
// JointGroup & Joint API (real ODE dJointID-backed)
// ============================================================================

int32_t RuntimeOdeWorld::CreateJointGroup(RuntimeOdePhysics* owner, const std::string& name) {
    auto jg = std::make_unique<RuntimeOdeJointGroup>();
    jg->name = name;
    jg->ownerPhysics = owner;
    jg->odeGroup = dJointGroupCreate(0);
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::JointGroup, jg.get());
    jg->handle = h;
    jointGroups_[h] = std::move(jg);
    if (owner) owner->RegisterJointGroup(name, h);
    return h;
}

void RuntimeOdeWorld::DestroyJointGroup(int32_t groupHandle) {
    const auto it = jointGroups_.find(groupHandle);
    if (it == jointGroups_.end()) return;
    EmptyJointGroup(groupHandle);
    if (it->second->ownerPhysics) {
        it->second->ownerPhysics->UnregisterJointGroup(groupHandle);
    }
    if (it->second->odeGroup) {
        dJointGroupDestroy(static_cast<dJointGroupID>(it->second->odeGroup));
        it->second->odeGroup = nullptr;
    }
    handles_.Release(groupHandle);
    jointGroups_.erase(it);
}

void RuntimeOdeWorld::EmptyJointGroup(int32_t groupHandle) {
    RuntimeOdeJointGroup* jg = FindJointGroup(groupHandle);
    if (!jg) return;
    if (jg->odeGroup) {
        dJointGroupEmpty(static_cast<dJointGroupID>(jg->odeGroup));
    }
    const auto list = jg->joints;
    jg->joints.clear();
    for (int32_t jh : list) {
        if (auto it = joints_.find(jh); it != joints_.end()) {
            it->second->odeJoint = nullptr; // Already destroyed by dJointGroupEmpty
            if (it->second->ownerPhysics) {
                it->second->ownerPhysics->UnregisterJoint(jh);
            }
            handles_.Release(jh);
            joints_.erase(it);
        }
    }
}

RuntimeOdeJointGroup* RuntimeOdeWorld::FindJointGroup(int32_t groupHandle) const {
    return handles_.Resolve<RuntimeOdeJointGroup>(groupHandle, RuntimeOdeHandleKind::JointGroup);
}

int32_t RuntimeOdeWorld::CreateJoint(RuntimeOdePhysics* owner, const std::string& name, int32_t groupHandle, OdeJointType type) {
    if (!impl_->odeWorld) return 0;
    dJointGroupID grp = nullptr;
    if (auto* jg = FindJointGroup(groupHandle)) grp = static_cast<dJointGroupID>(jg->odeGroup);

    dJointID odeJ = nullptr;
    switch (type) {
    case OdeJointType::Ball:      odeJ = dJointCreateBall(impl_->odeWorld, grp); break;
    case OdeJointType::Hinge:     odeJ = dJointCreateHinge(impl_->odeWorld, grp); break;
    case OdeJointType::Slider:    odeJ = dJointCreateSlider(impl_->odeWorld, grp); break;
    case OdeJointType::Universal: odeJ = dJointCreateUniversal(impl_->odeWorld, grp); break;
    case OdeJointType::Hinge2:    odeJ = dJointCreateHinge2(impl_->odeWorld, grp); break;
    case OdeJointType::Fixed:     odeJ = dJointCreateFixed(impl_->odeWorld, grp); break;
    case OdeJointType::AMotor:    odeJ = dJointCreateAMotor(impl_->odeWorld, grp); break;
    case OdeJointType::Null:      odeJ = dJointCreateNull(impl_->odeWorld, grp); break;
    default: return 0;
    }

    auto j = std::make_unique<RuntimeOdeJoint>();
    j->name = name;
    j->ownerPhysics = owner;
    j->type = type;
    j->groupHandle = grp ? groupHandle : 0;
    j->odeJoint = odeJ;
    const int32_t h = handles_.Allocate(RuntimeOdeHandleKind::Joint, j.get());
    j->handle = h;
    joints_[h] = std::move(j);
    if (owner) owner->RegisterJoint(name, h);
    if (auto* jg = FindJointGroup(groupHandle); jg && grp) jg->joints.push_back(h);
    return h;
}

void RuntimeOdeWorld::DestroyJoint(int32_t jointHandle) {
    const auto it = joints_.find(jointHandle);
    if (it == joints_.end()) return;
    const int32_t grpH = it->second->groupHandle;
    if (grpH != 0) {
        if (auto* jg = FindJointGroup(grpH)) {
            jg->joints.erase(std::remove(jg->joints.begin(), jg->joints.end(), jointHandle), jg->joints.end());
        }
    }
    if (it->second->ownerPhysics) {
        it->second->ownerPhysics->UnregisterJoint(jointHandle);
    }
    if (it->second->odeJoint && grpH == 0) {
        dJointDestroy(static_cast<dJointID>(it->second->odeJoint));
    }
    handles_.Release(jointHandle);
    joints_.erase(it);
}

RuntimeOdeJoint* RuntimeOdeWorld::FindJoint(int32_t jointHandle) const {
    return handles_.Resolve<RuntimeOdeJoint>(jointHandle, RuntimeOdeHandleKind::Joint);
}

void RuntimeOdeWorld::AttachJoint(int32_t jointHandle, int32_t body1Handle, int32_t body2Handle) {
    RuntimeOdeJoint* j = FindJoint(jointHandle);
    if (!j || !j->odeJoint) return;
    RuntimeOdeBody* b1 = FindBody(body1Handle);
    RuntimeOdeBody* b2 = FindBody(body2Handle);
    j->body1 = b1 ? body1Handle : 0;
    j->body2 = b2 ? body2Handle : 0;
    dJointAttach(static_cast<dJointID>(j->odeJoint),
                 (b1 && b1->odeBody) ? static_cast<dBodyID>(b1->odeBody) : nullptr,
                 (b2 && b2->odeBody) ? static_cast<dBodyID>(b2->odeBody) : nullptr);
}

void RuntimeOdeWorld::SetJointBallAnchorOde(int32_t jointHandle, const float anchorOde[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Ball) {
        dJointSetBallAnchor(static_cast<dJointID>(j->odeJoint), anchorOde[0], anchorOde[1], anchorOde[2]);
        std::memcpy(j->anchor, anchorOde, sizeof(j->anchor));
    }
}

void RuntimeOdeWorld::GetJointBallAnchorOde(int32_t jointHandle, float outAnchorOde[3]) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Ball) {
        dVector3 a;
        dJointGetBallAnchor(static_cast<dJointID>(j->odeJoint), a);
        outAnchorOde[0] = static_cast<float>(a[0]);
        outAnchorOde[1] = static_cast<float>(a[1]);
        outAnchorOde[2] = static_cast<float>(a[2]);
    } else {
        outAnchorOde[0] = outAnchorOde[1] = outAnchorOde[2] = 0.0f;
    }
}

void RuntimeOdeWorld::SetJointHingeAnchorOde(int32_t jointHandle, const float anchorOde[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge) {
        dJointSetHingeAnchor(static_cast<dJointID>(j->odeJoint), anchorOde[0], anchorOde[1], anchorOde[2]);
        std::memcpy(j->anchor, anchorOde, sizeof(j->anchor));
    }
}

void RuntimeOdeWorld::GetJointHingeAnchorOde(int32_t jointHandle, float outAnchorOde[3]) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge) {
        dVector3 a;
        dJointGetHingeAnchor(static_cast<dJointID>(j->odeJoint), a);
        outAnchorOde[0] = static_cast<float>(a[0]);
        outAnchorOde[1] = static_cast<float>(a[1]);
        outAnchorOde[2] = static_cast<float>(a[2]);
    } else {
        outAnchorOde[0] = outAnchorOde[1] = outAnchorOde[2] = 0.0f;
    }
}

void RuntimeOdeWorld::SetJointHingeAxis(int32_t jointHandle, const float axis[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge) {
        dJointSetHingeAxis(static_cast<dJointID>(j->odeJoint), axis[0], axis[1], axis[2]);
        std::memcpy(j->axis1, axis, sizeof(j->axis1));
    }
}

void RuntimeOdeWorld::GetJointHingeAxis(int32_t jointHandle, float outAxis[3]) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge) {
        dVector3 a;
        dJointGetHingeAxis(static_cast<dJointID>(j->odeJoint), a);
        outAxis[0] = static_cast<float>(a[0]);
        outAxis[1] = static_cast<float>(a[1]);
        outAxis[2] = static_cast<float>(a[2]);
    } else {
        outAxis[0] = 1.0f; outAxis[1] = 0.0f; outAxis[2] = 0.0f;
    }
}

float RuntimeOdeWorld::GetJointHingeAngle(int32_t jointHandle) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge) {
        return static_cast<float>(dJointGetHingeAngle(static_cast<dJointID>(j->odeJoint)));
    }
    return 0.0f;
}

float RuntimeOdeWorld::GetJointHingeAngleRate(int32_t jointHandle) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge) {
        return static_cast<float>(dJointGetHingeAngleRate(static_cast<dJointID>(j->odeJoint)));
    }
    return 0.0f;
}

void RuntimeOdeWorld::SetJointSliderAxis(int32_t jointHandle, const float axis[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Slider) {
        dJointSetSliderAxis(static_cast<dJointID>(j->odeJoint), axis[0], axis[1], axis[2]);
        std::memcpy(j->axis1, axis, sizeof(j->axis1));
    }
}

void RuntimeOdeWorld::GetJointSliderAxis(int32_t jointHandle, float outAxis[3]) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Slider) {
        dVector3 a;
        dJointGetSliderAxis(static_cast<dJointID>(j->odeJoint), a);
        outAxis[0] = static_cast<float>(a[0]);
        outAxis[1] = static_cast<float>(a[1]);
        outAxis[2] = static_cast<float>(a[2]);
    } else {
        outAxis[0] = 1.0f; outAxis[1] = 0.0f; outAxis[2] = 0.0f;
    }
}

float RuntimeOdeWorld::GetJointSliderPosition(int32_t jointHandle) const {
    // SRC: ChromeEngine2.c:103804-103830 (FUN_100dbf60: raw dJointGetSliderPosition, no cm scaling)
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Slider) {
        return static_cast<float>(dJointGetSliderPosition(static_cast<dJointID>(j->odeJoint)));
    }
    return 0.0f;
}

float RuntimeOdeWorld::GetJointSliderPositionRate(int32_t jointHandle) const {
    // SRC: ChromeEngine2.c:103804-103830 (FUN_100dbf60: raw dJointGetSliderPositionRate, no cm scaling)
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Slider) {
        return static_cast<float>(dJointGetSliderPositionRate(static_cast<dJointID>(j->odeJoint)));
    }
    return 0.0f;
}

void RuntimeOdeWorld::SetJointUniversalAnchorOde(int32_t jointHandle, const float anchorOde[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Universal) {
        dJointSetUniversalAnchor(static_cast<dJointID>(j->odeJoint), anchorOde[0], anchorOde[1], anchorOde[2]);
        std::memcpy(j->anchor, anchorOde, sizeof(j->anchor));
    }
}

void RuntimeOdeWorld::SetJointUniversalAxis1(int32_t jointHandle, const float axis[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Universal) {
        dJointSetUniversalAxis1(static_cast<dJointID>(j->odeJoint), axis[0], axis[1], axis[2]);
        std::memcpy(j->axis1, axis, sizeof(j->axis1));
    }
}

void RuntimeOdeWorld::SetJointUniversalAxis2(int32_t jointHandle, const float axis[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Universal) {
        dJointSetUniversalAxis2(static_cast<dJointID>(j->odeJoint), axis[0], axis[1], axis[2]);
        std::memcpy(j->axis2, axis, sizeof(j->axis2));
    }
}

void RuntimeOdeWorld::SetJointHinge2AnchorOde(int32_t jointHandle, const float anchorOde[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge2) {
        dJointSetHinge2Anchor(static_cast<dJointID>(j->odeJoint), anchorOde[0], anchorOde[1], anchorOde[2]);
        std::memcpy(j->anchor, anchorOde, sizeof(j->anchor));
    }
}

void RuntimeOdeWorld::SetJointHinge2Axis1(int32_t jointHandle, const float axis[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge2) {
        dJointSetHinge2Axis1(static_cast<dJointID>(j->odeJoint), axis[0], axis[1], axis[2]);
        std::memcpy(j->axis1, axis, sizeof(j->axis1));
    }
}

void RuntimeOdeWorld::SetJointHinge2Axis2(int32_t jointHandle, const float axis[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge2) {
        dJointSetHinge2Axis2(static_cast<dJointID>(j->odeJoint), axis[0], axis[1], axis[2]);
        std::memcpy(j->axis2, axis, sizeof(j->axis2));
    }
}

float RuntimeOdeWorld::GetJointHinge2Angle1(int32_t jointHandle) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge2) {
        return static_cast<float>(dJointGetHinge2Angle1(static_cast<dJointID>(j->odeJoint)));
    }
    return 0.0f;
}

float RuntimeOdeWorld::GetJointHinge2Angle1Rate(int32_t jointHandle) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge2) {
        return static_cast<float>(dJointGetHinge2Angle1Rate(static_cast<dJointID>(j->odeJoint)));
    }
    return 0.0f;
}

float RuntimeOdeWorld::GetJointHinge2Angle2Rate(int32_t jointHandle) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Hinge2) {
        return static_cast<float>(dJointGetHinge2Angle2Rate(static_cast<dJointID>(j->odeJoint)));
    }
    return 0.0f;
}

void RuntimeOdeWorld::SetJointFixed(int32_t jointHandle) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::Fixed) {
        dJointSetFixed(static_cast<dJointID>(j->odeJoint));
    }
}

void RuntimeOdeWorld::SetJointAMotorMode(int32_t jointHandle, int32_t mode) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::AMotor) {
        dJointSetAMotorMode(static_cast<dJointID>(j->odeJoint), mode);
        j->amotorMode = mode;
    }
}

void RuntimeOdeWorld::SetJointAMotorNumAxes(int32_t jointHandle, int32_t num) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::AMotor) {
        dJointSetAMotorNumAxes(static_cast<dJointID>(j->odeJoint), num);
        j->amotorNumAxes = num;
    }
}

void RuntimeOdeWorld::SetJointAMotorAxis(int32_t jointHandle, int32_t anum, int32_t rel, const float axis[3]) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::AMotor) {
        dJointSetAMotorAxis(static_cast<dJointID>(j->odeJoint), anum, rel, axis[0], axis[1], axis[2]);
        if (anum == 0) { std::memcpy(j->axis1, axis, sizeof(j->axis1)); j->axisRel[0] = rel; }
        else if (anum == 1) { std::memcpy(j->axis2, axis, sizeof(j->axis2)); j->axisRel[1] = rel; }
        else if (anum == 2) { std::memcpy(j->axis3, axis, sizeof(j->axis3)); j->axisRel[2] = rel; }
    }
}

void RuntimeOdeWorld::SetJointAMotorAngle(int32_t jointHandle, int32_t anum, float angle) {
    if (auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::AMotor) {
        dJointSetAMotorAngle(static_cast<dJointID>(j->odeJoint), anum, angle);
        if (anum >= 0 && anum < 3) j->amotorAngles[anum] = angle;
    }
}

float RuntimeOdeWorld::GetJointAMotorAngle(int32_t jointHandle, int32_t anum) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::AMotor) {
        return static_cast<float>(dJointGetAMotorAngle(static_cast<dJointID>(j->odeJoint), anum));
    }
    return 0.0f;
}

float RuntimeOdeWorld::GetJointAMotorAngleRate(int32_t jointHandle, int32_t anum) const {
    if (const auto* j = FindJoint(jointHandle); j && j->odeJoint && j->type == OdeJointType::AMotor) {
        return static_cast<float>(dJointGetAMotorAngleRate(static_cast<dJointID>(j->odeJoint), anum));
    }
    return 0.0f;
}

// Translate Chrome 2003 / ODE 0.039 EODEJointParameters IDs (0..0x0a per 0x100 axis group)
// to ODE 0.16.6 dParam* IDs (which inserted dParamLoVel=3 and dParamHiVel=4 before dParamFMax=5).
// SRC: JavaChromeEngine/Enums/EODEJointParameters.java:7-43,
//      ChromeEngine2.c:332138-332200 (FUN_102556d0/FUN_102557c0 dxJointLimitMotor::set/get),
//      third_party/ode/include/ode/common.h:438-484
int TranslateChromeJointParamToOde016(int32_t chromeParamId) {
    const int group = chromeParamId & 0xFF00;
    const int local = chromeParamId & 0x00FF;
    switch (local) {
    case 0x00: return group | dParamLoStop;
    case 0x01: return group | dParamHiStop;
    case 0x02: return group | dParamVel;
    case 0x03: return group | dParamFMax;
    case 0x04: return group | dParamFudgeFactor;
    case 0x05: return group | dParamBounce;
    case 0x06: return group | dParamCFM;
    case 0x07: return group | dParamStopERP;
    case 0x08: return group | dParamStopCFM;
    case 0x09: return group | dParamSuspensionERP;
    case 0x0a: return group | dParamSuspensionCFM;
    default:   return -1;
    }
}

void RuntimeOdeWorld::SetJointParam(int32_t jointHandle, int32_t paramId, float value) {
    auto* j = FindJoint(jointHandle);
    if (!j || !j->odeJoint) return;
    j->params[paramId] = value;
    const int odeParam = TranslateChromeJointParamToOde016(paramId);
    if (odeParam < 0) return;
    dJointID id = static_cast<dJointID>(j->odeJoint);
    switch (j->type) {
    case OdeJointType::Hinge:     dJointSetHingeParam(id, odeParam, value); break;
    case OdeJointType::Slider:    dJointSetSliderParam(id, odeParam, value); break;
    case OdeJointType::Universal: dJointSetUniversalParam(id, odeParam, value); break;
    case OdeJointType::Hinge2:    dJointSetHinge2Param(id, odeParam, value); break;
    case OdeJointType::AMotor:    dJointSetAMotorParam(id, odeParam, value); break;
    default: break;
    }
}

float RuntimeOdeWorld::GetJointParam(int32_t jointHandle, int32_t paramId) const {
    const auto* j = FindJoint(jointHandle);
    if (!j || !j->odeJoint) return 0.0f;
    const int odeParam = TranslateChromeJointParamToOde016(paramId);
    if (odeParam < 0) {
        const auto it = j->params.find(paramId);
        return (it != j->params.end()) ? it->second : 0.0f;
    }
    dJointID id = static_cast<dJointID>(j->odeJoint);
    switch (j->type) {
    case OdeJointType::Hinge:     return static_cast<float>(dJointGetHingeParam(id, odeParam));
    case OdeJointType::Slider:    return static_cast<float>(dJointGetSliderParam(id, odeParam));
    case OdeJointType::Universal: return static_cast<float>(dJointGetUniversalParam(id, odeParam));
    case OdeJointType::Hinge2:    return static_cast<float>(dJointGetHinge2Param(id, odeParam));
    case OdeJointType::AMotor:    return static_cast<float>(dJointGetAMotorParam(id, odeParam));
    default: {
        const auto it = j->params.find(paramId);
        return (it != j->params.end()) ? it->second : 0.0f;
    }
    }
}

bool RuntimeOdeWorld::AreBodiesConnected(int32_t body1Handle, int32_t body2Handle) const {
    const auto* b1 = FindBody(body1Handle);
    const auto* b2 = FindBody(body2Handle);
    if (!b1 || !b2 || !b1->odeBody || !b2->odeBody) return false;
    return dAreConnected(static_cast<dBodyID>(b1->odeBody), static_cast<dBodyID>(b2->odeBody)) != 0;
}

bool RuntimeOdeWorld::AreBodiesConnectedExcluding(int32_t body1Handle, int32_t body2Handle, OdeJointType excludedType) const {
    const auto* b1 = FindBody(body1Handle);
    const auto* b2 = FindBody(body2Handle);
    if (!b1 || !b2 || !b1->odeBody || !b2->odeBody) return false;
    return dAreConnectedExcluding(static_cast<dBodyID>(b1->odeBody),
                                  static_cast<dBodyID>(b2->odeBody),
                                  static_cast<int>(excludedType)) != 0;
}

// ============================================================================
// Math helpers
// ============================================================================

void RuntimeOdeWorld::QuatToRotMatrix(const float q[4], float outR[9]) {
    dQuaternion dq = {q[0], q[1], q[2], q[3]};
    dMatrix3 m;
    dQtoR(dq, m);
    OdeMat3ToMat3(m, outR);
}

void RuntimeOdeWorld::RotMatrixToQuat(const float R[9], float outQ[4]) {
    dMatrix3 m;
    Mat3ToOdeMat3(R, m);
    dQuaternion dq;
    dRtoQ(m, dq);
    outQ[0] = static_cast<float>(dq[0]);
    outQ[1] = static_cast<float>(dq[1]);
    outQ[2] = static_cast<float>(dq[2]);
    outQ[3] = static_cast<float>(dq[3]);
}

void RuntimeOdeWorld::RecomputeBodyMassInverses(RuntimeOdeBody& body) {
    body.invMass = (body.mass > 1e-6f) ? (1.0f / body.mass) : 0.0f;
    std::memset(body.invInertia, 0, sizeof(body.invInertia));
    body.invInertia[0] = (body.inertia[0] > 1e-6f) ? (1.0f / body.inertia[0]) : 1.0f;
    body.invInertia[4] = (body.inertia[4] > 1e-6f) ? (1.0f / body.inertia[4]) : 1.0f;
    body.invInertia[8] = (body.inertia[8] > 1e-6f) ? (1.0f / body.inertia[8]) : 1.0f;
}

// ============================================================================
// Collision Surface Resolution & Notifications
// ============================================================================

bool RuntimeOdeWorld::ResolveContactSurface(const RuntimeOdePhysics* p1,
                                            const RuntimeOdePhysics* p2,
                                            OdeCollisionGeomClass targetClass,
                                            RuntimeOdeContactSurface& outSurface,
                                            float outFDir1[3],
                                            bool& outUseFDir1) const {
    // SRC: ChromeEngine2.c:108065-108110 (FUN_100e1e50), Data/Physics/ODEBiped.scr:58-92 (Slide ResponseParam),
    //      ChromeEngine2.c:105235-105366 (FUN_100dea40 User + fdir1 + JumpMu/JumpMu2)
    outUseFDir1 = false;
    outFDir1[0] = 0.0f; outFDir1[1] = 1.0f; outFDir1[2] = 0.0f;

    const int32_t cls = static_cast<int32_t>(targetClass);
    int32_t r1 = p1 ? p1->GetCollisionResponse(cls) : static_cast<int32_t>(OdeCollisionResponse::Auto);
    int32_t r2 = p2 ? p2->GetCollisionResponse(cls) : static_cast<int32_t>(OdeCollisionResponse::Auto);

    if (r1 == static_cast<int32_t>(OdeCollisionResponse::Ignore) ||
        r2 == static_cast<int32_t>(OdeCollisionResponse::Ignore)) {
        return false;
    }

    const RuntimeOdePhysics* chosenOwner = p1;
    int32_t chosen = r1;
    if (r1 == static_cast<int32_t>(OdeCollisionResponse::Auto)) {
        chosen = (r2 != static_cast<int32_t>(OdeCollisionResponse::Auto))
                     ? r2
                     : static_cast<int32_t>(OdeCollisionResponse::Slide);
        if (r2 != static_cast<int32_t>(OdeCollisionResponse::Auto)) chosenOwner = p2;
    }
    if (r1 == static_cast<int32_t>(OdeCollisionResponse::User)) {
        chosen = r1; chosenOwner = p1;
    } else if (r2 == static_cast<int32_t>(OdeCollisionResponse::User)) {
        chosen = r2; chosenOwner = p2;
    }

    if (chosen == static_cast<int32_t>(OdeCollisionResponse::User)) {
        if (chosenOwner) {
            outSurface = chosenOwner->UserContactSurface();
            if (chosenOwner->IsGravityWalk()) {
                const auto* gw = static_cast<const RuntimeOdeGravityWalk*>(chosenOwner);
                outSurface.modeFlags |= OdeContactMode::kFDir1;
                gw->GetFDir1(outFDir1);
                outUseFDir1 = true;
                if (!gw->IsOnGround()) {
                    outSurface.mu = gw->JumpMu();
                    outSurface.mu2 = gw->JumpMu2();
                }
            }
        } else {
            outSurface = config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Slide)];
        }
    } else if (chosen >= 0 && chosen < 6) {
        outSurface = config_.defaultContacts[chosen];
        // SRC: ODEBiped.scr:58-92 (SetResponseParam overrides mu & mu2 for Slide response: 800 torso, 600 limbs)
        if (chosen == static_cast<int32_t>(OdeCollisionResponse::Slide) && chosenOwner) {
            const float param = chosenOwner->GetCollisionResponseParam(cls);
            if (param > 0.0f) {
                outSurface.mu = param;
                outSurface.mu2 = param;
            }
        }
    } else {
        outSurface = config_.defaultContacts[static_cast<int>(OdeCollisionResponse::Slide)];
    }
    return true;
}

void RuntimeOdeWorld::NotifyCollision(const RuntimeOdePhysics* physics,
                                      int32_t ourGeom,
                                      uint32_t otherControlObject,
                                      int32_t otherGeom,
                                      OdeCollisionGeomClass targetClass,
                                      const float hitPointOde[3]) {
    if (!collisionCallback_ || !physics) return;
    const uint32_t bit = 1u << static_cast<uint32_t>(targetClass);
    if ((physics->CollisionNotifyFlags() & bit) == 0u) return;

    RuntimeOdeCollisionEvent ev{};
    ev.ourControlObjectHandle = physics->OwnerControlObjectHandle();
    ev.ourGeomHandle = ourGeom;
    ev.otherControlObjectHandle = otherControlObject;
    ev.otherGeomHandle = otherGeom;
    ev.collisionGeomClass = static_cast<int32_t>(targetClass);
    ev.hitPointChrome[0] = hitPointOde[0] * kOdeToChromeScale;
    ev.hitPointChrome[1] = hitPointOde[1] * kOdeToChromeScale;
    ev.hitPointChrome[2] = hitPointOde[2] * kOdeToChromeScale;
    collisionCallback_(ev);
}

// ============================================================================
// Fixed-timestep Update & Full CODEPhysicsManager::Step Pipeline
// SRC: ChromeEngine2.c:18192-18255 (FUN_1000e890/FUN_1000e900), 107356-107432 (FUN_100e1730)
// ============================================================================

void RuntimeOdeWorld::Update(float dtSec, float timeScale) {
    if (!config_.enableOde || !config_.enableAutoUpdate || dtSec <= 0.0f) {
        return;
    }
    const float clampedScale = std::clamp(timeScale, 0.01f, 4.0f);
    if (config_.enableFixedUpdateTime) {
        // SRC: ChromeEngine2.c:18210-18255 (FUN_1000e900: step = timeScale * fixedUpdateTime, no double scaling)
        const float step = std::max(config_.fixedUpdateTime * clampedScale, 1e-4f);
        stepAccumulatorSec_ += std::min(dtSec, step * 8.0f);
        int substeps = 0;
        while (stepAccumulatorSec_ >= step && substeps < 8) {
            Step(step);
            stepAccumulatorSec_ -= step;
            ++substeps;
        }
    } else {
        const float clampedDt = std::clamp(dtSec * clampedScale, config_.minUpdateTime, config_.maxUpdateTime);
        Step(clampedDt);
    }
}

void RuntimeOdeWorld::Step(float dtSec) {
    // SRC: ChromeEngine2.c:107356-107432 (FUN_100e1730 CODEPhysicsManager::Step):
    //      1. PreStep -> 2. Collide (ODE spaces + Terrain/Static/Trees/MovingNonODE)
    //      3. Ground check (FUN_100e0f80/FUN_100e0fd0) -> 4. PreSolve (FUN_100dea40 + FUN_100f9fd0)
    //      5. dWorldStep / dWorldQuickStep -> 6. PostSolve (FUN_100dee70 -> FUN_100fa150 squeeze)
    //      7. Empty contact group -> 8. PostUpdate (FUN_100d7f50 + freefall FUN_100f9ae0 + sync)
    if (!config_.enableOde || !impl_->odeWorld || dtSec <= 0.0f) {
        return;
    }
    ++stepCount_;

    // Sync any external direct mutations on RuntimeOdeBody mirrors into real ODE
    for (auto& [bh, b] : bodies_) {
        if (b) SyncBodyMirrorToOde(*b);
    }

    // 1. PreStep & reset per-step GravityWalk contact/feedback tracking
    for (auto& [objH, phys] : physicsObjects_) {
        if (!phys || phys->IsFrozen()) continue;
        if (phys->IsGravityWalk()) {
            static_cast<RuntimeOdeGravityWalk*>(phys.get())->ResetStepContacts();
        }
        phys->PreStep(dtSec);
    }

    // Fast exit from collision & LCP solver when zero ODE bodies are enabled (e.g. all ragdolls frozen)
    // SRC: ChromeEngine2.c:107356-107432 (FUN_100e1730), docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §5.2
    bool anyBodyEnabled = false;
    for (const auto& [bh, b] : bodies_) {
        if (b && b->odeBody && dBodyIsEnabled(static_cast<dBodyID>(b->odeBody))) {
            anyBodyEnabled = true;
            break;
        }
    }
    if (!anyBodyEnabled) {
        for (auto& [objH, phys] : physicsObjects_) {
            if (!phys || phys->IsFrozen()) continue;
            RuntimeOdeObjectSync sync{};
            sync.controlObjectHandle = objH;
            phys->PostUpdate(dtSec, sync);
            if (syncCallback_) {
                syncCallback_(sync);
            }
        }
        for (RuntimeOdePhysics* auxPhys : auxPhysics_) {
            if (!auxPhys || auxPhys->IsFrozen()) continue;
            RuntimeOdeObjectSync dummySync{};
            auxPhys->PostUpdate(dtSec, dummySync);
        }
        return;
    }

    // 2a. ODE-vs-ODE space collision (Sphere, Box, Capsule, Plane, Ray, GeomTransform, custom Ellipsoid)
    impl_->stepFeedbacks.clear();
    impl_->gwFeedbackLinks.clear();
    if (impl_->globalOdeSpace) {
        dSpaceCollide(impl_->globalOdeSpace, this, &Impl::NearCallback);
        // Self-collide each child space exactly once per step (avoids O(N) duplicate contacts in NearCallback)
        // SRC: ChromeEngine2.c:107379-107383 (FUN_100e1730)
        for (const auto& [sh, sp] : spaces_) {
            if (sp && sp->odeSpace && sp->odeSpace != impl_->globalOdeSpace) {
                dSpaceCollide(static_cast<dSpaceID>(sp->odeSpace), this, &Impl::NearCallback);
            }
        }
    }

    // 2b. World geometry collisions: Terrain (.height), StaticObjects (.3da), CTrees, Moving NonODEObjects
    // SRC: ChromeEngine2.c:108397 (Terrain), 108787 (Static), 111250 (Trees), 111374 (MovingNonODEObjects),
    //      98395-98462 (FUN_100d39e0 MovingNonODE max depth), 98620-98695 (FUN_100d4220 Static max depth),
    //      107015-107058 (FUN_100e0fd0), 109899-109908 (FUN_100ea8d0), 110190-110200 (FUN_100eae10)
    struct StepAutoAttachInfo {
        bool hadStaticNonOde = false;
        uint32_t bestStaticObjHandle = 0;
        float bestStaticDepth = -1.0f;
        float bestStaticNormalY = -1.0f;
        bool hadMovingNonOde = false;
        uint32_t bestMovingObjHandle = 0;
        float bestMovingDepth = -1.0f;
        float bestMovingNormalY = -1.0f;
        bool hadAnyContactJoint = false;
    };
    std::unordered_map<uint32_t, StepAutoAttachInfo> stepAutoAttach;

    for (const auto& [gh, g] : geoms_) {
        if (!g || !g->enabled || !g->odeGeom || g->bodyHandle == 0) continue;
        if (g->geomClass == OdeGeomClass::Plane || g->geomClass == OdeGeomClass::Ray) continue;
        RuntimeOdeBody* body = FindBody(g->bodyHandle);
        if (!body || !body->odeBody || !dBodyIsEnabled(static_cast<dBodyID>(body->odeBody))) continue;

        dBodyID odeB = static_cast<dBodyID>(body->odeBody);
        const RuntimeOdePhysics* owner = g->ownerPhysics;
        const uint32_t ownerObjHandle = owner ? owner->OwnerControlObjectHandle() : 0u;
        auto* gw = (owner && owner->IsGravityWalk()) ? static_cast<RuntimeOdeGravityWalk*>(const_cast<RuntimeOdePhysics*>(owner)) : nullptr;

        float gPos[3], gRot[9];
        ComputeGeomWorldPose(*g, gPos, gRot);

        // Resolve GeomTransform child pose & effective shape for accurate Terrain/StaticObjects collision
        // SRC: ChromeEngine2.c:108397 (Terrain), 108787 (Static), 198965-199250 (FUN_1018af00 GeomTransform limbs/hands/feet)
        OdeGeomClass effClass = g->geomClass;
        float effRadius = g->radius;
        float effLength = g->length;
        float effBox[3] = {g->boxLengths[0], g->boxLengths[1], g->boxLengths[2]};
        if (g->geomClass == OdeGeomClass::GeomTransform && g->transformChildGeom != 0) {
            if (const auto* child = FindGeom(g->transformChildGeom)) {
                effClass = child->geomClass;
                effRadius = child->radius;
                effLength = child->length;
                effBox[0] = child->boxLengths[0];
                effBox[1] = child->boxLengths[1];
                effBox[2] = child->boxLengths[2];
                // worldPos = bodyPos + bodyRot * childLocalPos; worldRot = bodyRot * childLocalRot
                const float lx = child->pos[0], ly = child->pos[1], lz = child->pos[2];
                gPos[0] += gRot[0] * lx + gRot[1] * ly + gRot[2] * lz;
                gPos[1] += gRot[3] * lx + gRot[4] * ly + gRot[5] * lz;
                gPos[2] += gRot[6] * lx + gRot[7] * ly + gRot[8] * lz;
                float combinedRot[9]{};
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) {
                        combinedRot[r * 3 + c] = gRot[r * 3 + 0] * child->rot[0 * 3 + c] +
                                                 gRot[r * 3 + 1] * child->rot[1 * 3 + c] +
                                                 gRot[r * 3 + 2] * child->rot[2 * 3 + c];
                    }
                }
                std::memcpy(gRot, combinedRot, sizeof(gRot));
            }
        }

        // Exact directional support radius in ODE meters along unit normal n (accounting for world rotation gRot)
        auto computeSupportOde = [&](const float n[3]) -> float {
            if (effClass == OdeGeomClass::Ellipsoid) {
                const float rx = effRadius;
                const float ry = effLength * 0.5f;
                return std::sqrt(n[0] * n[0] * rx * rx + n[1] * n[1] * ry * ry + n[2] * n[2] * rx * rx);
            }
            if (effClass == OdeGeomClass::Box) {
                const float hx = effBox[0] * 0.5f;
                const float hy = effBox[1] * 0.5f;
                const float hz = effBox[2] * 0.5f;
                const float d0 = std::fabs(n[0] * gRot[0] + n[1] * gRot[3] + n[2] * gRot[6]);
                const float d1 = std::fabs(n[0] * gRot[1] + n[1] * gRot[4] + n[2] * gRot[7]);
                const float d2 = std::fabs(n[0] * gRot[2] + n[1] * gRot[5] + n[2] * gRot[8]);
                return d0 * hx + d1 * hy + d2 * hz;
            }
            if (effClass == OdeGeomClass::CappedCylinder) {
                // ODE CappedCylinder axis is local Z (column 2 of gRot)
                const float dZ = std::fabs(n[0] * gRot[2] + n[1] * gRot[5] + n[2] * gRot[8]);
                return effRadius + dZ * (effLength * 0.5f);
            }
            return effRadius;
        };

        // Terrain (.height) collision — 3D AABB cell overlap + single-sided surface check so underground
        // rooms/bunkers below the heightmap never collide with surface terrain above them.
        // SRC: ChromeEngine2.c:35512-35655 (FUN_100324b0 CTerrain::CollectTrianglesInBox: root & patch 3D AABB Y-check),
        //      ChromeEngine2.c:108397-108435 (FUN_100e2bf0), 108472-108785 (FUN_100e2d10/FUN_100e7cd0),
        //      ChromeEngine2.c:110016-110075 (FUN_100eae10 single-sided signedDist >= 0 when param_8 == 0)
        if (terrainSampler_ && terrainSampler_->IsValid()) {
            RuntimeOdeContactSurface surf{};
            float fdir1[3]{};
            bool useFDir1 = false;
            if (ResolveContactSurface(owner, nullptr, OdeCollisionGeomClass::Terrain, surf, fdir1, useFDir1)) {
                float gMinCm[3], gMaxCm[3];
                ComputeGeomAabbChrome(*g, gMinCm, gMaxCm);
                const auto& ts = *terrainSampler_;
                const bool inTerrainXz =
                    (gMaxCm[0] >= 0.0f && gMinCm[0] <= ts.size_x &&
                     gMaxCm[2] >= 0.0f && gMinCm[2] <= ts.size_z);
                bool overlapsTerrainY = false;
                if (inTerrainXz && ts.size_x > 0.0f && ts.size_z > 0.0f) {
                    const float cellX = ts.size_x / static_cast<float>(ts.width - 1u);
                    const float cellZ = ts.size_z / static_cast<float>(ts.height - 1u);
                    if (cellX > 0.0f && cellZ > 0.0f) {
                        const int32_t maxVx = static_cast<int32_t>(ts.width) - 1;
                        const int32_t maxVz = static_cast<int32_t>(ts.height) - 1;
                        const int32_t vx0 = std::clamp(static_cast<int32_t>(std::floor(gMinCm[0] / cellX)), 0, maxVx);
                        const int32_t vx1 = std::clamp(static_cast<int32_t>(std::ceil(gMaxCm[0] / cellX)), 0, maxVx);
                        const int32_t vz0 = std::clamp(static_cast<int32_t>(std::floor(gMinCm[2] / cellZ)), 0, maxVz);
                        const int32_t vz1 = std::clamp(static_cast<int32_t>(std::ceil(gMaxCm[2] / cellZ)), 0, maxVz);
                        float cellMinY = 1e30f;
                        float cellMaxY = -1e30f;
                        for (int32_t vz = vz0; vz <= vz1; ++vz) {
                            const size_t row = static_cast<size_t>(vz) * ts.width;
                            for (int32_t vx = vx0; vx <= vx1; ++vx) {
                                const float hy = ts.heights[row + static_cast<size_t>(vx)] * ts.height_scale;
                                if (hy < cellMinY) cellMinY = hy;
                                if (hy > cellMaxY) cellMaxY = hy;
                            }
                        }
                        overlapsTerrainY = (gMaxCm[1] >= cellMinY && gMinCm[1] <= cellMaxY);
                    }
                }
                if (overlapsTerrainY) {
                    const float wx = gPos[0] * kOdeToChromeScale;
                    const float wz = gPos[2] * kOdeToChromeScale;
                    const float thChrome = ts.SampleHeight(wx, wz);
                    const float stepCm = 40.0f;
                    const float hL = ts.SampleHeight(wx - stepCm, wz);
                    const float hR = ts.SampleHeight(wx + stepCm, wz);
                    const float hD = ts.SampleHeight(wx, wz - stepCm);
                    const float hU = ts.SampleHeight(wx, wz + stepCm);
                    float n[3] = {hL - hR, 2.0f * stepCm, hD - hU};
                    if (!Vec3Normalize(n)) {
                        n[0] = 0.0f; n[1] = 1.0f; n[2] = 0.0f;
                    }

                    const float supportY = computeSupportOde(n);
                    const float terrainYOde = thChrome * kChromeToOdeScale;
                    const float pen = (terrainYOde + supportY) - gPos[1];
                    // Ellipsoid uses strict single-sided front-face test (signedDist >= 0 -> pen <= supportY, FUN_100eae10);
                    // Box/Sphere/CCylinder require 3D volume overlap with terrain surface (pen <= 2*supportY, FUN_100e2d10).
                    const float maxPen = (effClass == OdeGeomClass::Ellipsoid) ? supportY : (2.0f * supportY);
                    if (pen > 0.0f && pen <= maxPen) {
                        dContact c{};
                        // EnableMassPoint (+0x225): collapse contact position to geom center so player does not roll down slopes
                        // SRC: ChromeEngine2.dll:0x100DF38C-0x100DF3E8 (NearCallback / FUN_100e07a0),
                        //      ChromeEngine2.c:105557-105566 (FUN_100def50 EnableMassPoint +0x225),
                        //      Data/Physics/ODEGravityWalk.scr:43 (EnableMassPoint(1))
                        if (owner && owner->IsMassPoint()) {
                            const dReal* gp = dGeomGetPosition(static_cast<dGeomID>(g->odeGeom));
                            c.geom.pos[0] = gp[0];
                            c.geom.pos[1] = gp[1];
                            c.geom.pos[2] = gp[2];
                        } else {
                            c.geom.pos[0] = gPos[0];
                            c.geom.pos[1] = terrainYOde;
                            c.geom.pos[2] = gPos[2];
                        }
                        c.geom.normal[0] = n[0];
                        c.geom.normal[1] = n[1];
                        c.geom.normal[2] = n[2];
                        c.geom.depth = pen;
                        c.geom.g1 = static_cast<dGeomID>(g->odeGeom);
                        c.geom.g2 = nullptr;
                        FillOdeSurfaceParameters(surf, fdir1, useFDir1, c);
                        impl_->AddContactJointWithFeedback(*this, odeB, nullptr, gw, nullptr, c);
                        if (gw) gw->RecordContactNormal(n);
                        const float hitOde[3] = {gPos[0], terrainYOde, gPos[2]};
                        NotifyCollision(owner, g->handle, 0u, 0, OdeCollisionGeomClass::Terrain, hitOde);
                    }
                }
            }
        }

        // StaticObjects (.3da) + CTrees + Moving NonODEObjects (via RuntimeCollisionWorld + StaticObjectsDistance cache)
        if (collisionWorld_ && !collisionWorld_->meshes.empty()) {
            RuntimeOdeContactSurface surf{};
            float fdir1[3]{};
            bool useFDir1 = false;
            if (ResolveContactSurface(owner, nullptr, OdeCollisionGeomClass::NonOdeObjects, surf, fdir1, useFDir1)) {
                float minCm[3], maxCm[3];
                ComputeGeomAabbChrome(*g, minCm, maxCm);
                const float padCm = 5.0f;
                minCm[0] -= padCm; minCm[1] -= padCm; minCm[2] -= padCm;
                maxCm[0] += padCm; maxCm[1] += padCm; maxCm[2] += padCm;

                // SRC: Data/Physics/ODEWorld.scr:37-42 (StaticObjectsDistance(60)),
                //      ChromeEngine2.c:98257-98272 (FUN_100e2740 exclude self),
                //      98840-98905 (FUN_100d6250/d6290), 28178-28600 (FUN_10025d90 anim_meshes), 111374 (MovingNonODEObjects)
                auto& cacheEntry = impl_->geomTriCache[gh];
                const bool insideCache =
                    cacheEntry.valid &&
                    cacheEntry.worldPtr == collisionWorld_ &&
                    cacheEntry.ownerObjHandle == ownerObjHandle &&
                    minCm[0] >= cacheEntry.minCm[0] && maxCm[0] <= cacheEntry.maxCm[0] &&
                    minCm[1] >= cacheEntry.minCm[1] && maxCm[1] <= cacheEntry.maxCm[1] &&
                    minCm[2] >= cacheEntry.minCm[2] && maxCm[2] <= cacheEntry.maxCm[2] &&
                    (!cacheEntry.hasAnimObjects || (stepCount_ - cacheEntry.cachedStep) < 4u);

                if (!insideCache) {
                    const float cachePad = std::max(config_.staticObjectsCacheDist, 10.0f);
                    cacheEntry.minCm[0] = minCm[0] - cachePad;
                    cacheEntry.minCm[1] = minCm[1] - cachePad;
                    cacheEntry.minCm[2] = minCm[2] - cachePad;
                    cacheEntry.maxCm[0] = maxCm[0] + cachePad;
                    cacheEntry.maxCm[1] = maxCm[1] + cachePad;
                    cacheEntry.maxCm[2] = maxCm[2] + cachePad;
                    cacheEntry.ownerObjHandle = ownerObjHandle;
                    cacheEntry.worldPtr = collisionWorld_;
                    cacheEntry.cachedStep = stepCount_;
                    cacheEntry.valid = true;
                    cacheEntry.tris.clear();
                    ++geomTriCacheRebuildCount_;
                    const chrome::scene::Vec3 cMinV{cacheEntry.minCm[0], cacheEntry.minCm[1], cacheEntry.minCm[2]};
                    const chrome::scene::Vec3 cMaxV{cacheEntry.maxCm[0], cacheEntry.maxCm[1], cacheEntry.maxCm[2]};
                    collisionWorld_->CollectTrianglesInAabb(cMinV, cMaxV, cacheEntry.tris, ownerObjHandle, true, true, elemMatProvider_);
                    // Refresh periodically ONLY if cache contains moving/animated NonODEObjects (doors/lifts),
                    // never for static .map buildings/floors (StaticObjectsDistance(60) cache).
                    // SRC: ChromeEngine2.c:108787 (StaticObjects), 111374 (MovingNonODEObjects), Data/Physics/ODEWorld.scr:37-42
                    cacheEntry.hasAnimObjects = false;
                    if (elemMatProvider_) {
                        for (const auto& t : cacheEntry.tris) {
                            if (t.object_id != 0u &&
                                (!movingNonOdePredicate_ || movingNonOdePredicate_(t.object_id))) {
                                cacheEntry.hasAnimObjects = true;
                                break;
                            }
                        }
                    }
                }

                const auto& tris = cacheEntry.tris;
                const float centerCm[3] = {
                    gPos[0] * kOdeToChromeScale,
                    gPos[1] * kOdeToChromeScale,
                    gPos[2] * kOdeToChromeScale
                };
                const float rxCm = effRadius * kOdeToChromeScale;
                const float ryCm = (effClass == OdeGeomClass::Ellipsoid)
                                       ? (effLength * 0.5f * kOdeToChromeScale)
                                       : rxCm;
                const float capHalfLenCm = (effClass == OdeGeomClass::CappedCylinder)
                                               ? (effLength * 0.5f * kOdeToChromeScale)
                                               : 0.0f;
                const float capAxis[3] = {gRot[2], gRot[5], gRot[8]};

                // Collect & filter contacts per geom: prioritize interior face contacts over internal triangle-edge
                // contacts so flat room floors never impart lateral jitter impulses to resting ragdoll bones.
                // SRC: ChromeEngine2.c:108787 (Static), 111374 (MovingNonODEObjects), Data/Physics/ODEBiped.scr:50-51
                const int maxTotalContacts = gw ? 16 : 6;
                const int maxPerObjectContacts = gw ? 8 : 4;
                struct PendingStaticContact {
                    float posCm[3];
                    float normal[3];
                    float triNormal[3];
                    float depthOde;
                    uint32_t objectId;
                    int queryIdx;
                    bool isFaceContact;
                };
                PendingStaticContact pending[32]{};
                int pendingCount = 0;

                auto addPendingContact = [&](const float posCm[3],
                                             const float normal[3],
                                             const float triNormal[3],
                                             float depthOde,
                                             uint32_t objectId,
                                             int queryIdx,
                                             bool isFaceContact) {
                    if (depthOde <= 0.0f) return;
                    if (pendingCount < 32) {
                        PendingStaticContact& pc = pending[pendingCount++];
                        std::memcpy(pc.posCm, posCm, sizeof(pc.posCm));
                        std::memcpy(pc.normal, normal, sizeof(pc.normal));
                        std::memcpy(pc.triNormal, triNormal, sizeof(pc.triNormal));
                        pc.depthOde = depthOde;
                        pc.objectId = objectId;
                        pc.queryIdx = queryIdx;
                        pc.isFaceContact = isFaceContact;
                    }
                };

                for (const auto& tri : tris) {
                    // Fast per-triangle AABB rejection against current geom AABB (needed because cache is padded by 60 cm)
                    const float tMinX = std::min({tri.v0.x, tri.v1.x, tri.v2.x});
                    const float tMaxX = std::max({tri.v0.x, tri.v1.x, tri.v2.x});
                    if (tMaxX < minCm[0] || tMinX > maxCm[0]) continue;
                    const float tMinY = std::min({tri.v0.y, tri.v1.y, tri.v2.y});
                    const float tMaxY = std::max({tri.v0.y, tri.v1.y, tri.v2.y});
                    if (tMaxY < minCm[1] || tMinY > maxCm[1]) continue;
                    const float tMinZ = std::min({tri.v0.z, tri.v1.z, tri.v2.z});
                    const float tMaxZ = std::max({tri.v0.z, tri.v1.z, tri.v2.z});
                    if (tMaxZ < minCm[2] || tMinZ > maxCm[2]) continue;

                    if (tri.object_id != 0u) {
                        if (tri.object_id == ownerObjHandle) continue;
                        if (nonOdeObjectFilter_ && !nonOdeObjectFilter_(ownerObjHandle, tri.object_id)) continue;
                    }
                    const float tv0[3] = {tri.v0.x, tri.v0.y, tri.v0.z};
                    const float tv1[3] = {tri.v1.x, tri.v1.y, tri.v1.z};
                    const float tv2[3] = {tri.v2.x, tri.v2.y, tri.v2.z};
                    float triN[3] = {tri.normal.x, tri.normal.y, tri.normal.z};
                    if (!Vec3Normalize(triN)) {
                        triN[0] = 0.0f; triN[1] = 1.0f; triN[2] = 0.0f;
                    }

                    if (effClass == OdeGeomClass::Box) {
                        // Box corners vs triangle plane (matching ODE dCollideBoxPlane multi-corner support)
                        // SRC: ChromeEngine2.c:108787 (Static), Data/Physics/ODEBiped.scr:50-51
                        float tn[3] = {triN[0], triN[1], triN[2]};
                        const float cRel = (centerCm[0] - tv0[0]) * tn[0] +
                                           (centerCm[1] - tv0[1]) * tn[1] +
                                           (centerCm[2] - tv0[2]) * tn[2];
                        if (cRel < 0.0f) {
                            tn[0] = -tn[0]; tn[1] = -tn[1]; tn[2] = -tn[2];
                        }
                        const float hx = effBox[0] * 0.5f * kOdeToChromeScale;
                        const float hy = effBox[1] * 0.5f * kOdeToChromeScale;
                        const float hz = effBox[2] * 0.5f * kOdeToChromeScale;
                        const float maxDepthCm = 2.0f * std::max({hx, hy, hz}) + 5.0f;
                        int cornerIdx = 0;
                        for (int sx = -1; sx <= 1; sx += 2) {
                            for (int sy = -1; sy <= 1; sy += 2) {
                                for (int sz = -1; sz <= 1; sz += 2) {
                                    const int qi = cornerIdx++;
                                    const float ox = sx * hx, oy = sy * hy, oz = sz * hz;
                                    const float corner[3] = {
                                        centerCm[0] + gRot[0] * ox + gRot[1] * oy + gRot[2] * oz,
                                        centerCm[1] + gRot[3] * ox + gRot[4] * oy + gRot[5] * oz,
                                        centerCm[2] + gRot[6] * ox + gRot[7] * oy + gRot[8] * oz
                                    };
                                    const float sDist = (corner[0] - tv0[0]) * tn[0] +
                                                        (corner[1] - tv0[1]) * tn[1] +
                                                        (corner[2] - tv0[2]) * tn[2];
                                    if (sDist >= 0.0f || -sDist > maxDepthCm) continue;
                                    const float proj[3] = {
                                        corner[0] - tn[0] * sDist,
                                        corner[1] - tn[1] * sDist,
                                        corner[2] - tn[2] * sDist
                                    };
                                    float closest[3]{};
                                    ClosestPointOnTriangle(proj, tv0, tv1, tv2, closest);
                                    const float pdx = proj[0] - closest[0];
                                    const float pdy = proj[1] - closest[1];
                                    const float pdz = proj[2] - closest[2];
                                    if (pdx * pdx + pdy * pdy + pdz * pdz > 1.0f) continue;
                                    addPendingContact(closest, tn, tn, (-sDist) * kChromeToOdeScale, tri.object_id, qi, true);
                                }
                            }
                        }
                        continue;
                    }

                    // For CappedCylinder, test BOTH endpoints pA & pB so a flat limb gets stable 2-point support
                    // (matching ODE dCollideCCylinderPlane / ChromeEngine2.c:108787) instead of teetering on 1 contact.
                    float candidateQueryPts[2][3]{};
                    int numQueryPts = 1;
                    if (effClass == OdeGeomClass::CappedCylinder && capHalfLenCm > 1e-3f) {
                        candidateQueryPts[0][0] = centerCm[0] - capAxis[0] * capHalfLenCm;
                        candidateQueryPts[0][1] = centerCm[1] - capAxis[1] * capHalfLenCm;
                        candidateQueryPts[0][2] = centerCm[2] - capAxis[2] * capHalfLenCm;
                        candidateQueryPts[1][0] = centerCm[0] + capAxis[0] * capHalfLenCm;
                        candidateQueryPts[1][1] = centerCm[1] + capAxis[1] * capHalfLenCm;
                        candidateQueryPts[1][2] = centerCm[2] + capAxis[2] * capHalfLenCm;
                        numQueryPts = 2;
                    } else {
                        candidateQueryPts[0][0] = centerCm[0];
                        candidateQueryPts[0][1] = centerCm[1];
                        candidateQueryPts[0][2] = centerCm[2];
                    }

                    for (int qi = 0; qi < numQueryPts; ++qi) {
                        const float* queryPtCm = candidateQueryPts[qi];
                        float closest[3]{};
                        ClosestPointOnTriangle(queryPtCm, tv0, tv1, tv2, closest);

                        const float dx = queryPtCm[0] - closest[0];
                        const float dy = queryPtCm[1] - closest[1];
                        const float dz = queryPtCm[2] - closest[2];

                        float n[3] = {dx, dy, dz};
                        const float distCm = std::sqrt(dx * dx + dy * dy + dz * dz);
                        if (!Vec3Normalize(n)) {
                            n[0] = triN[0]; n[1] = triN[1]; n[2] = triN[2];
                        }
                        float orientedTriN[3] = {triN[0], triN[1], triN[2]};
                        const float nDotTri = n[0] * triN[0] + n[1] * triN[1] + n[2] * triN[2];
                        if (nDotTri < 0.0f) {
                            orientedTriN[0] = -triN[0];
                            orientedTriN[1] = -triN[1];
                            orientedTriN[2] = -triN[2];
                        }
                        const bool isFaceContact = (std::fabs(nDotTri) > 0.995f);

                        float depthOde = 0.0f;
                        if (effClass == OdeGeomClass::Ellipsoid) {
                            const float ex = dx / std::max(rxCm, 1.0f);
                            const float ey = dy / std::max(ryCm, 1.0f);
                            const float ez = dz / std::max(rxCm, 1.0f);
                            if (ex * ex + ey * ey + ez * ez >= 1.0f) continue;
                            const float supCm = std::sqrt(n[0] * n[0] * rxCm * rxCm +
                                                          n[1] * n[1] * ryCm * ryCm +
                                                          n[2] * n[2] * rxCm * rxCm);
                            depthOde = (supCm - distCm) * kChromeToOdeScale;
                        } else if (effClass == OdeGeomClass::CappedCylinder) {
                            if (distCm >= rxCm) continue;
                            depthOde = (rxCm - distCm) * kChromeToOdeScale;
                        } else {
                            const float supCm = computeSupportOde(n) * kOdeToChromeScale;
                            if (distCm >= supCm) continue;
                            depthOde = (supCm - distCm) * kChromeToOdeScale;
                        }
                        addPendingContact(closest, n, orientedTriN, depthOde, tri.object_id, qi, isFaceContact);
                    }
                }

                // Sort pending contacts: interior face contacts first, then deepest penetration first
                std::sort(pending, pending + pendingCount, [](const PendingStaticContact& a, const PendingStaticContact& b) {
                    if (a.isFaceContact != b.isFaceContact) return a.isFaceContact > b.isFaceContact;
                    return a.depthOde > b.depthOde;
                });

                std::unordered_map<uint32_t, int> emittedPerObject;
                PendingStaticContact emittedList[16]{};
                int emitted = 0;
                for (int pi = 0; pi < pendingCount && emitted < maxTotalContacts; ++pi) {
                    const PendingStaticContact& pc = pending[pi];
                    if (emittedPerObject[pc.objectId] >= maxPerObjectContacts) continue;

                    bool skip = false;
                    for (int ei = 0; ei < emitted; ++ei) {
                        const PendingStaticContact& ex = emittedList[ei];
                        // Suppress internal triangle-edge contact if same query point already has a coplanar face contact
                        if (!pc.isFaceContact && ex.isFaceContact && pc.queryIdx == ex.queryIdx) {
                            const float planeAlign = pc.triNormal[0] * ex.normal[0] +
                                                     pc.triNormal[1] * ex.normal[1] +
                                                     pc.triNormal[2] * ex.normal[2];
                            if (planeAlign > 0.95f) {
                                skip = true;
                                break;
                            }
                        }
                        // Deduplicate coincident contacts (< 2.0 cm apart)
                        const float cdx = pc.posCm[0] - ex.posCm[0];
                        const float cdy = pc.posCm[1] - ex.posCm[1];
                        const float cdz = pc.posCm[2] - ex.posCm[2];
                        if (cdx * cdx + cdy * cdy + cdz * cdz < 4.0f) {
                            skip = true;
                            break;
                        }
                    }
                    if (skip) continue;

                    const float hitOde[3] = {
                        pc.posCm[0] * kChromeToOdeScale,
                        pc.posCm[1] * kChromeToOdeScale,
                        pc.posCm[2] * kChromeToOdeScale
                    };
                    dContact c{};
                    // EnableMassPoint (+0x225): collapse contact position to geom center so contact forces produce zero torque
                    // SRC: ChromeEngine2.dll:0x100DF38C-0x100DF3E8 (NearCallback / FUN_100e07a0),
                    //      ChromeEngine2.c:105557-105566 (FUN_100def50 EnableMassPoint +0x225),
                    //      Data/Physics/ODEGravityWalk.scr:43 (EnableMassPoint(1))
                    if (owner && owner->IsMassPoint()) {
                        const dReal* gp = dGeomGetPosition(static_cast<dGeomID>(g->odeGeom));
                        c.geom.pos[0] = gp[0];
                        c.geom.pos[1] = gp[1];
                        c.geom.pos[2] = gp[2];
                    } else {
                        c.geom.pos[0] = hitOde[0];
                        c.geom.pos[1] = hitOde[1];
                        c.geom.pos[2] = hitOde[2];
                    }
                    c.geom.normal[0] = pc.normal[0];
                    c.geom.normal[1] = pc.normal[1];
                    c.geom.normal[2] = pc.normal[2];
                    c.geom.depth = pc.depthOde;
                    c.geom.g1 = static_cast<dGeomID>(g->odeGeom);
                    c.geom.g2 = nullptr;
                    FillOdeSurfaceParameters(surf, fdir1, useFDir1, c);
                    impl_->AddContactJointWithFeedback(*this, odeB, nullptr, gw, nullptr, c);
                    if (gw) gw->RecordContactNormal(pc.normal);
                    if (ownerObjHandle != 0u) {
                        // Track deepest Static & Moving NonODE contacts separately for OBJCOL_FLAG_AUTOATTACH
                        // SRC: ChromeEngine2.c:98395-98462 (FUN_100d39e0 MovingNonODE max depth at +0x20),
                        //      98620-98695 (FUN_100d4220 StaticObjects max depth at +0x20),
                        //      109899-109908 (FUN_100ea8d0), 110190-110200 (FUN_100eae10)
                        auto& aa = stepAutoAttach[ownerObjHandle];
                        const bool isMovingNonOde =
                            (pc.objectId != 0u && movingNonOdePredicate_ && movingNonOdePredicate_(pc.objectId));
                        if (isMovingNonOde) {
                            aa.hadMovingNonOde = true;
                            if (pc.depthOde > aa.bestMovingDepth) {
                                aa.bestMovingDepth = pc.depthOde;
                                aa.bestMovingObjHandle = pc.objectId;
                                aa.bestMovingNormalY = pc.normal[1];
                            }
                        } else {
                            aa.hadStaticNonOde = true;
                            if (pc.objectId != 0u && pc.depthOde > aa.bestStaticDepth) {
                                aa.bestStaticDepth = pc.depthOde;
                                aa.bestStaticObjHandle = pc.objectId;
                                aa.bestStaticNormalY = pc.normal[1];
                            }
                        }
                    }
                    emittedList[emitted++] = pc;
                    ++emittedPerObject[pc.objectId];

                    if (emitted == 1) {
                        NotifyCollision(owner, g->handle, 0u, 0, OdeCollisionGeomClass::NonOdeObjects, hitOde);
                    }
                }
            }
        }
    }

    // 3. Ground detection for CODEGravityWalk from real ODE contact joints (dJointTypeContact == 4)
    // SRC: ChromeEngine2.c:106980-107058 (FUN_100e0f80, FUN_100e0fd0)
    for (auto& [objH, phys] : physicsObjects_) {
        if (!phys || phys->IsFrozen() || !phys->IsGravityWalk()) continue;
        auto* gw = static_cast<RuntimeOdeGravityWalk*>(phys.get());
        const int32_t numContacts = GetBodyNumContactJoints(gw->PlayerBodyHandle());
        if (numContacts > 0) {
            stepAutoAttach[objH].hadAnyContactJoint = true;
        }
        gw->UpdateGroundDetection(dtSec, numContacts);
    }

    // 4. PreSolve: force-driven movement F = m*v/dt + fdir1 + scaled gravity co->mass / 115.0f
    // SRC: ChromeEngine2.c:105235-105366 (FUN_100dea40), 114596-114626 (FUN_100f9fd0)
    for (auto& [objH, phys] : physicsObjects_) {
        if (!phys || phys->IsFrozen()) continue;
        phys->PreSolve(dtSec);
    }

    // 5. Real ODE LCP solver step: EnableStepFast==0 uses exact dWorldStep (FUN_10254580),
    //    EnableStepFast!=0 uses iterative QuickStep (FUN_1025cd20)
    // SRC: ChromeEngine2.c:107404-107410 (FUN_100e1730), Data/Physics/ODEWorld.scr:18,24
    if (!config_.enableStepFast) {
        dWorldStep(impl_->odeWorld, dtSec);
    } else {
        const int iters = std::clamp(config_.maxStepFastIterations, std::max(1, config_.minStepFastIterations), 64);
        dWorldSetQuickStepNumIterations(impl_->odeWorld, iters);
        dWorldQuickStep(impl_->odeWorld, dtSec);
    }

    // 6. PostSolve: collect dJointFeedback squeeze forces -> FUN_100fa150
    // SRC: ChromeEngine2.c:105368-105390 (FUN_100dee70), 114656-114782 (FUN_100fa150)
    for (const auto& link : impl_->gwFeedbackLinks) {
        if (!link.gw || !link.fb) continue;
        const dReal* f = link.bodyIsFirst ? link.fb->f1 : link.fb->f2;
        const float fVec[3] = {static_cast<float>(f[0]), static_cast<float>(f[1]), static_cast<float>(f[2])};
        link.gw->RecordContactFeedbackForce(fVec);
    }
    for (auto& [objH, phys] : physicsObjects_) {
        if (!phys || phys->IsFrozen()) continue;
        phys->PostSolve(dtSec);
    }

    // 7. Empty per-step contact joint group & feedback pool
    if (impl_->collisionOdeGroup) {
        dJointGroupEmpty(impl_->collisionOdeGroup);
    }
    impl_->gwFeedbackLinks.clear();
    impl_->stepFeedbacks.clear();

    // Sync real ODE results back to mirror structs
    for (auto& [bh, b] : bodies_) {
        if (b) SyncBodyOdeToMirror(*b);
    }
    for (auto& [gh, g] : geoms_) {
        if (g && g->odeGeom && g->geomClass != OdeGeomClass::Plane) {
            const dReal* p = dGeomGetPosition(static_cast<dGeomID>(g->odeGeom));
            g->pos[0] = static_cast<float>(p[0]);
            g->pos[1] = static_cast<float>(p[1]);
            g->pos[2] = static_cast<float>(p[2]);
            OdeMat3ToMat3(dGeomGetRotation(static_cast<dGeomID>(g->odeGeom)), g->rot);
        }
    }

    // 8. PostUpdate & SyncControlObject callbacks
    // SRC: ChromeEngine2.c:100224-100368 (FUN_100d7f50), 107420-107432 (FUN_100e1730), 114366-114399 (FUN_100f9ae0)
    for (auto& [objH, phys] : physicsObjects_) {
        if (!phys || phys->IsFrozen()) continue;
        RuntimeOdeObjectSync sync{};
        sync.controlObjectHandle = objH;
        if (auto it = stepAutoAttach.find(objH); it != stepAutoAttach.end()) {
            sync.hadStaticNonOdeContact = it->second.hadStaticNonOde;
            sync.bestStaticNonOdeObjectHandle = it->second.bestStaticObjHandle;
            sync.bestStaticNonOdeNormalY = it->second.bestStaticNormalY;
            sync.hadMovingNonOdeContact = it->second.hadMovingNonOde;
            sync.bestMovingNonOdeObjectHandle = it->second.bestMovingObjHandle;
            sync.bestMovingNonOdeNormalY = it->second.bestMovingNormalY;
            sync.hadAnyContactJoint = it->second.hadAnyContactJoint;
        }
        phys->PostUpdate(dtSec, sync);
        if (syncCallback_) {
            syncCallback_(sync);
        }
    }
    for (RuntimeOdePhysics* auxPhys : auxPhysics_) {
        if (!auxPhys || auxPhys->IsFrozen()) continue;
        RuntimeOdeObjectSync dummySync{};
        auxPhys->PostUpdate(dtSec, dummySync);
    }
}

} // namespace chrome::physics
