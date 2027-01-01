#include "core/diagnostics.h"
#include "jvm/jni_bridge.h"

#include <jni.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

namespace chrome::jvm {

namespace {

using namespace chrome::physics;

std::string JStringToStd(JNIEnv* env, jstring jstr) {
    if (!env || !jstr) {
        return {};
    }
    const char* utf = env->GetStringUTFChars(jstr, nullptr);
    if (!utf) {
        return {};
    }
    std::string out(utf);
    env->ReleaseStringUTFChars(jstr, utf);
    return out;
}

RuntimeControlObject* ResolveThisCO(jobject thiz, RuntimeJniBridge*& outBridge) {
    outBridge = RuntimeJniBridge::ActiveInstance();
    if (!outBridge || !thiz) {
        return nullptr;
    }
    return outBridge->FindControlObject(outBridge->ReadThisIdFromJava(thiz));
}

RuntimeOdeWorld* ResolveWorld(RuntimeControlObject* co, RuntimeJniBridge* b) {
    if (!co || !b) {
        return nullptr;
    }
    RuntimeModule* mod = b->ResolveOwnerModule(co);
    if (!mod) {
        return nullptr;
    }
    return b->EnsureModuleOdeWorld(*mod);
}

RuntimeOdePhysics* ResolveOrCreatePhysics(RuntimeControlObject* co, RuntimeJniBridge* b, RuntimeOdeWorld*& outWorld) {
    outWorld = ResolveWorld(co, b);
    if (!outWorld || !co) {
        return nullptr;
    }
    RuntimeOdePhysics* phys = outWorld->FindPhysicsForObject(co->handleId);
    if (!phys) {
        phys = outWorld->CreatePhysicsForObject(co->handleId);
    }
    return phys;
}

bool ReadFloatMatrix3(JNIEnv* env, jfloatArray arr, float outR[9]) {
    // SRC: ChromeEngine2.c:100894-100956 (FUN_100d8da0: Chrome 4x4 column-major Matrix <-> ODE 3x4 row-major dMatrix3 transpose)
    if (!env || !arr) {
        return false;
    }
    const jsize len = env->GetArrayLength(arr);
    if (len < 9) {
        return false;
    }
    std::vector<jfloat> tmp(static_cast<size_t>(len));
    env->GetFloatArrayRegion(arr, 0, len, tmp.data());
    if (len >= 16) {
        // Chrome 4x4 column-major Matrix -> ODE 3x3 row-major rotation (transposed)
        outR[0] = tmp[0]; outR[1] = tmp[4]; outR[2] = tmp[8];
        outR[3] = tmp[1]; outR[4] = tmp[5]; outR[5] = tmp[9];
        outR[6] = tmp[2]; outR[7] = tmp[6]; outR[8] = tmp[10];
    } else if (len >= 12) {
        // ODE dMatrix3 3x4 row-major layout
        outR[0] = tmp[0]; outR[1] = tmp[1]; outR[2] = tmp[2];
        outR[3] = tmp[4]; outR[4] = tmp[5]; outR[5] = tmp[6];
        outR[6] = tmp[8]; outR[7] = tmp[9]; outR[8] = tmp[10];
    } else {
        for (int i = 0; i < 9; ++i) {
            outR[i] = tmp[static_cast<size_t>(i)];
        }
    }
    return true;
}

void WriteFloatMatrix3(JNIEnv* env, jfloatArray arr, const float R[9]) {
    // SRC: ChromeEngine2.c:100894-100956 (FUN_100d8e20: ODE 3x4 row-major dMatrix3 -> Chrome 4x4 column-major Matrix transpose)
    if (!env || !arr) {
        return;
    }
    const jsize len = env->GetArrayLength(arr);
    if (len < 9) {
        return;
    }
    if (len >= 16) {
        jfloat tmp[16] = {
            R[0], R[3], R[6], 0.0f,
            R[1], R[4], R[7], 0.0f,
            R[2], R[5], R[8], 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f
        };
        env->SetFloatArrayRegion(arr, 0, 16, tmp);
    } else if (len >= 12) {
        jfloat tmp[12] = {
            R[0], R[1], R[2], 0.0f,
            R[3], R[4], R[5], 0.0f,
            R[6], R[7], R[8], 0.0f
        };
        env->SetFloatArrayRegion(arr, 0, 12, tmp);
    } else {
        env->SetFloatArrayRegion(arr, 0, 9, R);
    }
}

inline void MulMat3Vec3(const float R[9], const float v[3], float out[3]) {
    out[0] = R[0] * v[0] + R[1] * v[1] + R[2] * v[2];
    out[1] = R[3] * v[0] + R[4] * v[1] + R[5] * v[2];
    out[2] = R[6] * v[0] + R[7] * v[1] + R[8] * v[2];
}

inline void MulMat3TVec3(const float R[9], const float v[3], float out[3]) {
    out[0] = R[0] * v[0] + R[3] * v[1] + R[6] * v[2];
    out[1] = R[1] * v[0] + R[4] * v[1] + R[7] * v[2];
    out[2] = R[2] * v[0] + R[5] * v[1] + R[8] * v[2];
}

inline void Cross3(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

// ============================================================================
// Group 1: World ODE (10 methods)
// SRC: JavaChromeEngine/ControlObject.java:1242-1315, ChromeEngine2.c:107175-107430
// ============================================================================

void JNICALL JniOdeSetWorldGravity(JNIEnv*, jobject thiz, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float g[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, g)) {
        if (auto* w = ResolveWorld(co, b)) w->SetGravityChrome(g);
    }
}

jobject JNICALL JniOdeGetWorldGravity(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    float g[3] = {0.0f, -2999.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) w->GetGravityChrome(g);
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(g[0], g[1], g[2])) : nullptr;
}

void JNICALL JniOdeWorldSetERP(JNIEnv*, jobject thiz, jfloat erp) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) w->SetErp(erp);
    }
}

jfloat JNICALL JniOdeWorldGetERP(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) return w->GetErp();
    }
    return 0.45f;
}

void JNICALL JniOdeWorldSetCFM(JNIEnv*, jobject thiz, jfloat cfm) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) w->SetCfm(cfm);
    }
}

jfloat JNICALL JniOdeWorldGetCFM(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) return w->GetCfm();
    }
    return 1e-9f;
}

void JNICALL JniOdeWorldUpdate(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) w->Step(w->GetStepSize());
    }
}

void JNICALL JniOdeSetAutoUpdate(JNIEnv*, jobject thiz, jint enable) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) w->SetAutoUpdate(enable != 0);
    }
}

jint JNICALL JniOdeGetAutoUpdate(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) return w->GetAutoUpdate() ? 1 : 0;
    }
    return 1;
}

void JNICALL JniOdeSetStepSize(JNIEnv*, jobject thiz, jfloat stepSize) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) w->SetStepSize(stepSize);
    }
}

jfloat JNICALL JniOdeGetStepSize(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeGame/Player/PlayerNetBaseMover.java:1026,1120 (ODE_GetStepSize)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) return w->GetStepSize();
    }
    return 0.015625f;
}

// ============================================================================
// Group 2: ControlMode & Collision flags/responses (12 methods)
// SRC: ChromeEngine2.c:100105-100222 (FUN_100d7bd0), JavaChromeEngine/Enums/EODECollisionResponse.java
// ============================================================================

void JNICALL JniOdeSetControlMode(JNIEnv*, jobject thiz, jint mode, jint centerBody) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        phys->SetControlMode(mode, centerBody);
    }
}

jint JNICALL JniOdeGetCollisionFlags(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return static_cast<jint>(phys->CollisionFlags());
    }
    return 0;
}

void JNICALL JniOdeSetCollisionFlags(JNIEnv*, jobject thiz, jint flags) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        phys->SetCollisionFlags(static_cast<uint32_t>(flags));
    }
}

void JNICALL JniOdeClearCollisionFlags(JNIEnv*, jobject thiz, jint flags) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        phys->ClearCollisionFlags(static_cast<uint32_t>(flags));
    }
}

jint JNICALL JniOdeGetCollisionNotifyFlags(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return static_cast<jint>(phys->CollisionNotifyFlags());
    }
    return 0;
}

void JNICALL JniOdeSetCollisionNotifyFlags(JNIEnv*, jobject thiz, jint flags) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        phys->SetCollisionNotifyFlags(static_cast<uint32_t>(flags));
    }
}

void JNICALL JniOdeClearCollisionNotifyFlags(JNIEnv*, jobject thiz, jint flags) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        phys->ClearCollisionNotifyFlags(static_cast<uint32_t>(flags));
    }
}

void JNICALL JniOdeSetCollisionResponse(JNIEnv*, jobject thiz, jint geomClass, jint response) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        phys->SetCollisionResponse(geomClass, response);
    }
}

jint JNICALL JniOdeGetCollisionResponse(JNIEnv*, jobject thiz, jint geomClass) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return phys->GetCollisionResponse(geomClass);
    }
    return 0;
}

void JNICALL JniOdeSetCollisionResponseParam(JNIEnv*, jobject thiz, jint geomClass, jfloat param) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        phys->SetCollisionResponseParam(geomClass, param);
    }
}

jfloat JNICALL JniOdeGetCollisionResponseParam(JNIEnv*, jobject thiz, jint geomClass) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return phys->GetCollisionResponseParam(geomClass);
    }
    return 0.0f;
}

void JNICALL JniOdeSetDefaultCollisionResponse(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        phys->SetDefaultCollisionResponse();
    }
}

// ============================================================================
// Group 3: Bodies & Mass (53 methods)
// SRC: ChromeEngine2.c:100476-100545 (FUN_100d8520), 107298-107307 (FUN_100e1670)
// ============================================================================

jint JNICALL JniOdeBodyCreate(JNIEnv* env, jobject thiz, jstring name) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return w->CreateBody(phys, JStringToStd(env, name));
    }
    return 0;
}

void JNICALL JniOdeBodyDestroy(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) w->DestroyBody(bodyId);
}

jint JNICALL JniOdeBodyGetID(JNIEnv* env, jobject thiz, jstring name) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return phys->FindBodyIdByName(JStringToStd(env, name));
    }
    return 0;
}

void JNICALL JniOdeBodyEnable(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) body->enabled = true;
    }
}

void JNICALL JniOdeBodyDisable(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) body->enabled = false;
    }
}

jint JNICALL JniOdeBodyIsEnabled(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) return body->enabled ? 1 : 0;
    }
    return 0;
}

void JNICALL JniOdeBodySetMass(JNIEnv*, jobject thiz, jint bodyId, jfloat mass) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) {
            body->mass = std::max(mass, 1e-4f);
            RuntimeOdeWorld::RecomputeBodyMassInverses(*body);
        }
    }
}

jfloat JNICALL JniOdeBodyGetMass(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) return body->mass;
    }
    return 0.0f;
}

void JNICALL JniOdeBodySetMassCOG(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                body->centerOfGravity[0] = v[0] * kChromeToOdeScale;
                body->centerOfGravity[1] = v[1] * kChromeToOdeScale;
                body->centerOfGravity[2] = v[2] * kChromeToOdeScale;
            }
        }
    }
}

jobject JNICALL JniOdeBodyGetMassCOG(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                v[0] = body->centerOfGravity[0] * kOdeToChromeScale;
                v[1] = body->centerOfGravity[1] * kOdeToChromeScale;
                v[2] = body->centerOfGravity[2] * kOdeToChromeScale;
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeBodySetMassInertia(JNIEnv* env, jobject thiz, jint bodyId, jfloatArray arr) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId); body && ReadFloatMatrix3(env, arr, body->inertia)) {
            RuntimeOdeWorld::RecomputeBodyMassInverses(*body);
        }
    }
}

void JNICALL JniOdeBodyGetMassInertia(JNIEnv* env, jobject thiz, jint bodyId, jfloatArray arr) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) WriteFloatMatrix3(env, arr, body->inertia);
    }
}

void JNICALL JniOdeMassSetSphere(JNIEnv*, jobject thiz, jint bodyId, jfloat density, jfloat radiusChrome) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) {
            const float r = std::max(radiusChrome * kChromeToOdeScale, 1e-4f);
            const float m = std::max(density * (4.0f / 3.0f) * 3.14159265f * r * r * r, 1e-4f);
            const float I = 0.4f * m * r * r;
            body->mass = m;
            std::memset(body->inertia, 0, sizeof(body->inertia));
            body->inertia[0] = body->inertia[4] = body->inertia[8] = I;
            RuntimeOdeWorld::RecomputeBodyMassInverses(*body);
        }
    }
}

void JNICALL JniOdeMassSetCappedCylinder(JNIEnv*, jobject thiz, jint bodyId, jfloat density, jint direction, jfloat radiusChrome, jfloat lengthChrome) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) {
            const float r = std::max(radiusChrome * kChromeToOdeScale, 1e-4f);
            const float l = std::max(lengthChrome * kChromeToOdeScale, 0.0f);
            const float volCyl = 3.14159265f * r * r * l;
            const float volSph = (4.0f / 3.0f) * 3.14159265f * r * r * r;
            const float m = std::max(density * (volCyl + volSph), 1e-4f);
            const float iAxis = 0.5f * m * r * r;
            const float iPerp = m * (0.25f * r * r + (l * l) / 12.0f);
            body->mass = m;
            std::memset(body->inertia, 0, sizeof(body->inertia));
            body->inertia[0] = (direction == 1) ? iAxis : iPerp;
            body->inertia[4] = (direction == 2) ? iAxis : iPerp;
            body->inertia[8] = (direction == 3) ? iAxis : iPerp;
            RuntimeOdeWorld::RecomputeBodyMassInverses(*body);
        }
    }
}

void JNICALL JniOdeMassSetBox(JNIEnv*, jobject thiz, jint bodyId, jfloat density, jobject dimsObj) {
    RuntimeJniBridge* b = nullptr;
    float dChrome[3];
    if (auto* co = ResolveThisCO(thiz, b); co && dimsObj && b->ReadJavaVector(dimsObj, dChrome)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                const float lx = std::max(dChrome[0] * kChromeToOdeScale, 1e-4f);
                const float ly = std::max(dChrome[1] * kChromeToOdeScale, 1e-4f);
                const float lz = std::max(dChrome[2] * kChromeToOdeScale, 1e-4f);
                const float m = std::max(density * lx * ly * lz, 1e-4f);
                body->mass = m;
                std::memset(body->inertia, 0, sizeof(body->inertia));
                body->inertia[0] = (m / 12.0f) * (ly * ly + lz * lz);
                body->inertia[4] = (m / 12.0f) * (lx * lx + lz * lz);
                body->inertia[8] = (m / 12.0f) * (lx * lx + ly * ly);
                RuntimeOdeWorld::RecomputeBodyMassInverses(*body);
            }
        }
    }
}

void JNICALL JniOdeMassTranslate(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                body->centerOfGravity[0] += v[0] * kChromeToOdeScale;
                body->centerOfGravity[1] += v[1] * kChromeToOdeScale;
                body->centerOfGravity[2] += v[2] * kChromeToOdeScale;
            }
        }
    }
}

void JNICALL JniOdeBodySetPosition(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                body->pos[0] = v[0] * kChromeToOdeScale;
                body->pos[1] = v[1] * kChromeToOdeScale;
                body->pos[2] = v[2] * kChromeToOdeScale;
            }
        }
    }
}

jobject JNICALL JniOdeBodyGetPosition(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                v[0] = body->pos[0] * kOdeToChromeScale;
                v[1] = body->pos[1] * kOdeToChromeScale;
                v[2] = body->pos[2] * kOdeToChromeScale;
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeBodySetRotation(JNIEnv* env, jobject thiz, jint bodyId, jfloatArray arr) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        float R[9]{};
        if (ReadFloatMatrix3(env, arr, R)) {
            w->SetBodyRotationOde(bodyId, R);
        }
    }
}

void JNICALL JniOdeBodyGetRotation(JNIEnv* env, jobject thiz, jint bodyId, jfloatArray arr) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (w->FindBody(bodyId)) {
            float R[9]{};
            w->GetBodyRotationOde(bodyId, R);
            WriteFloatMatrix3(env, arr, R);
        }
    }
}

void JNICALL JniOdeBodySetQuaternion(JNIEnv* env, jobject thiz, jint bodyId, jfloatArray arr) {
    RuntimeJniBridge* b = nullptr;
    if (!env || !arr || env->GetArrayLength(arr) < 4) return;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) {
            env->GetFloatArrayRegion(arr, 0, 4, body->quat);
            RuntimeOdeWorld::QuatToRotMatrix(body->quat, body->rot);
        }
    }
}

void JNICALL JniOdeBodyGetQuaternion(JNIEnv* env, jobject thiz, jint bodyId, jfloatArray arr) {
    RuntimeJniBridge* b = nullptr;
    if (!env || !arr || env->GetArrayLength(arr) < 4) return;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) env->SetFloatArrayRegion(arr, 0, 4, body->quat);
    }
}

void JNICALL JniOdeBodySetLinearVel(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                body->linVel[0] = v[0] * kChromeToOdeScale;
                body->linVel[1] = v[1] * kChromeToOdeScale;
                body->linVel[2] = v[2] * kChromeToOdeScale;
            }
        }
    }
}

jobject JNICALL JniOdeBodyGetLinearVel(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                v[0] = body->linVel[0] * kOdeToChromeScale;
                v[1] = body->linVel[1] * kOdeToChromeScale;
                v[2] = body->linVel[2] * kOdeToChromeScale;
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeBodySetAngularVel(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) std::memcpy(body->angVel, v, sizeof(v));
        }
    }
}

jobject JNICALL JniOdeBodyGetAngularVel(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) std::memcpy(v, body->angVel, sizeof(v));
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeBodyAddForce(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    // SRC: ChromeEngine2.c:101149-101260 (FUN_100d92b0: auto-wake disabled body + cm->m force scale)
    RuntimeJniBridge* b = nullptr;
    float f[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, f)) {
        if (auto* w = ResolveWorld(co, b)) {
            const float fOde[3] = {f[0] * kChromeToOdeScale, f[1] * kChromeToOdeScale, f[2] * kChromeToOdeScale};
            w->AddBodyForceOde(bodyId, fOde, true);
        }
    }
}

void JNICALL JniOdeBodyAddTorque(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    // SRC: ChromeEngine2.c:101134-101260 (FUN_100d9260/92b0: auto-wake, raw ODE torque without cm scaling)
    RuntimeJniBridge* b = nullptr;
    float t[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, t)) {
        if (auto* w = ResolveWorld(co, b)) {
            w->AddBodyTorqueOde(bodyId, t, true);
        }
    }
}

void JNICALL JniOdeBodyAddRelForce(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    // SRC: ChromeEngine2.c:101149-101260 (FUN_100d92b0: auto-wake)
    RuntimeJniBridge* b = nullptr;
    float fLoc[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, fLoc)) {
        if (auto* w = ResolveWorld(co, b)) {
            const float fOde[3] = {fLoc[0] * kChromeToOdeScale, fLoc[1] * kChromeToOdeScale, fLoc[2] * kChromeToOdeScale};
            w->AddBodyRelForceOde(bodyId, fOde, true);
        }
    }
}

void JNICALL JniOdeBodyAddRelTorque(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    // SRC: ChromeEngine2.c:101134-101260 (FUN_100d9260/92b0: auto-wake, raw ODE torque)
    RuntimeJniBridge* b = nullptr;
    float tLoc[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, tLoc)) {
        if (auto* w = ResolveWorld(co, b)) {
            w->AddBodyRelTorqueOde(bodyId, tLoc, true);
        }
    }
}

void JNICALL JniOdeBodyAddForceAtPos(JNIEnv*, jobject thiz, jint bodyId, jobject fObj, jobject pObj) {
    // SRC: ChromeEngine2.c:101149-101260 (FUN_100d92b0: auto-wake)
    RuntimeJniBridge* b = nullptr;
    float f[3], p[3];
    if (auto* co = ResolveThisCO(thiz, b); co && fObj && pObj &&
        b->ReadJavaVector(fObj, f) && b->ReadJavaVector(pObj, p)) {
        if (auto* w = ResolveWorld(co, b)) {
            const float fOde[3] = {f[0] * kChromeToOdeScale, f[1] * kChromeToOdeScale, f[2] * kChromeToOdeScale};
            const float pOde[3] = {p[0] * kChromeToOdeScale, p[1] * kChromeToOdeScale, p[2] * kChromeToOdeScale};
            w->AddBodyForceAtPosOde(bodyId, fOde, pOde, true);
        }
    }
}

void JNICALL JniOdeBodyAddForceAtRelPos(JNIEnv*, jobject thiz, jint bodyId, jobject fObj, jobject pObj) {
    // SRC: ChromeEngine2.c:101149-101260 (FUN_100d92b0: auto-wake)
    RuntimeJniBridge* b = nullptr;
    float f[3], pRel[3];
    if (auto* co = ResolveThisCO(thiz, b); co && fObj && pObj &&
        b->ReadJavaVector(fObj, f) && b->ReadJavaVector(pObj, pRel)) {
        if (auto* w = ResolveWorld(co, b)) {
            const float fOde[3] = {f[0] * kChromeToOdeScale, f[1] * kChromeToOdeScale, f[2] * kChromeToOdeScale};
            const float pOde[3] = {pRel[0] * kChromeToOdeScale, pRel[1] * kChromeToOdeScale, pRel[2] * kChromeToOdeScale};
            w->AddBodyForceAtRelPosOde(bodyId, fOde, pOde, true);
        }
    }
}

void JNICALL JniOdeBodyAddRelForceAtPos(JNIEnv*, jobject thiz, jint bodyId, jobject fObj, jobject pObj) {
    // SRC: ChromeEngine2.c:101149-101260 (FUN_100d92b0: auto-wake)
    RuntimeJniBridge* b = nullptr;
    float fLoc[3], p[3];
    if (auto* co = ResolveThisCO(thiz, b); co && fObj && pObj &&
        b->ReadJavaVector(fObj, fLoc) && b->ReadJavaVector(pObj, p)) {
        if (auto* w = ResolveWorld(co, b)) {
            const float fOde[3] = {fLoc[0] * kChromeToOdeScale, fLoc[1] * kChromeToOdeScale, fLoc[2] * kChromeToOdeScale};
            const float pOde[3] = {p[0] * kChromeToOdeScale, p[1] * kChromeToOdeScale, p[2] * kChromeToOdeScale};
            w->AddBodyRelForceAtPosOde(bodyId, fOde, pOde, true);
        }
    }
}

void JNICALL JniOdeBodyAddRelForceAtRelPos(JNIEnv*, jobject thiz, jint bodyId, jobject fObj, jobject pObj) {
    // SRC: ChromeEngine2.c:101149-101260 (FUN_100d92b0: auto-wake)
    RuntimeJniBridge* b = nullptr;
    float fLoc[3], pRel[3];
    if (auto* co = ResolveThisCO(thiz, b); co && fObj && pObj &&
        b->ReadJavaVector(fObj, fLoc) && b->ReadJavaVector(pObj, pRel)) {
        if (auto* w = ResolveWorld(co, b)) {
            const float fOde[3] = {fLoc[0] * kChromeToOdeScale, fLoc[1] * kChromeToOdeScale, fLoc[2] * kChromeToOdeScale};
            const float pOde[3] = {pRel[0] * kChromeToOdeScale, pRel[1] * kChromeToOdeScale, pRel[2] * kChromeToOdeScale};
            w->AddBodyRelForceAtRelPosOde(bodyId, fOde, pOde, true);
        }
    }
}

void JNICALL JniOdeBodySetForce(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float f[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, f)) {
        if (auto* w = ResolveWorld(co, b)) {
            const float fOde[3] = {f[0] * kChromeToOdeScale, f[1] * kChromeToOdeScale, f[2] * kChromeToOdeScale};
            w->SetBodyForceOde(bodyId, fOde);
        }
    }
}

jobject JNICALL JniOdeBodyGetForce(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    float f[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            float fOde[3]{};
            w->GetBodyForceOde(bodyId, fOde);
            f[0] = fOde[0] * kOdeToChromeScale;
            f[1] = fOde[1] * kOdeToChromeScale;
            f[2] = fOde[2] * kOdeToChromeScale;
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(f[0], f[1], f[2])) : nullptr;
}

void JNICALL JniOdeBodySetTorque(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    // SRC: ChromeEngine2.c:101134-101146 (FUN_100d9260: raw ODE torque without cm scaling)
    RuntimeJniBridge* b = nullptr;
    float t[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, t)) {
        if (auto* w = ResolveWorld(co, b)) {
            w->SetBodyTorqueOde(bodyId, t);
        }
    }
}

jobject JNICALL JniOdeBodyGetTorque(JNIEnv*, jobject thiz, jint bodyId) {
    // SRC: ChromeEngine2.c:101134-101146 (FUN_100d9260: raw ODE torque without cm scaling)
    RuntimeJniBridge* b = nullptr;
    float t[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            w->GetBodyTorqueOde(bodyId, t);
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(t[0], t[1], t[2])) : nullptr;
}

jobject JNICALL JniOdeBodyGetRelPointPos(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float pLoc[3], out[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, pLoc)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                const float rLoc[3] = {pLoc[0] * kChromeToOdeScale, pLoc[1] * kChromeToOdeScale, pLoc[2] * kChromeToOdeScale};
                float rWorld[3]{};
                MulMat3Vec3(body->rot, rLoc, rWorld);
                for (int i = 0; i < 3; ++i) out[i] = (body->pos[i] + rWorld[i]) * kOdeToChromeScale;
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2])) : nullptr;
}

jobject JNICALL JniOdeBodyGetPosRelPoint(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float pWorld[3], out[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, pWorld)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                const float diff[3] = {
                    pWorld[0] * kChromeToOdeScale - body->pos[0],
                    pWorld[1] * kChromeToOdeScale - body->pos[1],
                    pWorld[2] * kChromeToOdeScale - body->pos[2]
                };
                float rLoc[3]{};
                MulMat3TVec3(body->rot, diff, rLoc);
                for (int i = 0; i < 3; ++i) out[i] = rLoc[i] * kOdeToChromeScale;
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2])) : nullptr;
}

jobject JNICALL JniOdeBodyGetRelPointVel(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float pLoc[3], out[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, pLoc)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                const float rLoc[3] = {pLoc[0] * kChromeToOdeScale, pLoc[1] * kChromeToOdeScale, pLoc[2] * kChromeToOdeScale};
                float rWorld[3]{}, wXr[3]{};
                MulMat3Vec3(body->rot, rLoc, rWorld);
                Cross3(body->angVel, rWorld, wXr);
                for (int i = 0; i < 3; ++i) out[i] = (body->linVel[i] + wXr[i]) * kOdeToChromeScale;
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2])) : nullptr;
}

jobject JNICALL JniOdeBodyGetPointVel(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float pWorld[3], out[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, pWorld)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) {
                const float r[3] = {
                    pWorld[0] * kChromeToOdeScale - body->pos[0],
                    pWorld[1] * kChromeToOdeScale - body->pos[1],
                    pWorld[2] * kChromeToOdeScale - body->pos[2]
                };
                float wXr[3]{};
                Cross3(body->angVel, r, wXr);
                for (int i = 0; i < 3; ++i) out[i] = (body->linVel[i] + wXr[i]) * kOdeToChromeScale;
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2])) : nullptr;
}

jobject JNICALL JniOdeBodyVectorToWorld(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3], out[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) MulMat3Vec3(body->rot, v, out);
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2])) : nullptr;
}

jobject JNICALL JniOdeBodyVectorFromWorld(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3], out[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) MulMat3TVec3(body->rot, v, out);
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2])) : nullptr;
}

void JNICALL JniOdeBodySetFiniteRotMode(JNIEnv*, jobject thiz, jint bodyId, jint mode) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) body->finiteRotationMode = mode;
    }
}

jint JNICALL JniOdeBodyGetFiniteRotMode(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) return body->finiteRotationMode;
    }
    return 0;
}

void JNICALL JniOdeBodySetFiniteRotAxis(JNIEnv*, jobject thiz, jint bodyId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) std::memcpy(body->finiteRotationAxis, v, sizeof(v));
        }
    }
}

jobject JNICALL JniOdeBodyGetFiniteRotAxis(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* body = w->FindBody(bodyId)) std::memcpy(v, body->finiteRotationAxis, sizeof(v));
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeBodySetGravityMode(JNIEnv*, jobject thiz, jint bodyId, jint mode) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) body->gravityMode = (mode != 0);
    }
}

jint JNICALL JniOdeBodyGetGravityMode(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) return body->gravityMode ? 1 : 0;
    }
    return 0;
}

jint JNICALL JniOdeBodyGetNumJoints(JNIEnv*, jobject thiz, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId)) return static_cast<jint>(body->attachedJoints.size());
    }
    return 0;
}

jint JNICALL JniOdeBodyGetJoint(JNIEnv*, jobject thiz, jint bodyId, jint idx) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* body = w->FindBody(bodyId); body && idx >= 0 && static_cast<size_t>(idx) < body->attachedJoints.size()) {
            return body->attachedJoints[static_cast<size_t>(idx)];
        }
    }
    return 0;
}

void JNICALL JniOdeBodySyncWithMeshElement(JNIEnv*, jobject thiz, jint bodyId, jint elemId) {
    // SRC: ChromeEngine2.c:101363-101395 (FUN_100d97f0 ODE_BodySynchronizeWithMeshElement)
    RuntimeJniBridge* b = nullptr;
    auto* co = ResolveThisCO(thiz, b);
    auto* mo = co ? b->FindMeshObject(co->handleId) : nullptr;
    auto* w = ResolveWorld(co, b);
    if (!mo || !w) return;
    auto* body = w->FindBody(bodyId);
    if (!body) return;
    float mat[16]{};
    if (b->ComputeMeshElementWorldMatrix(*mo, elemId, mat)) {
        chrome::physics::SyncOdeBodyFromMeshElementMatrix(mat, *body);
    }
}

void JNICALL JniOdeMeshElementSyncWithBody(JNIEnv*, jobject thiz, jint bodyId, jint elemId) {
    // SRC: JavaChromeEngine/ControlObject.java:1412 (int iBody, int iElement),
    //      ChromeEngine2.c:101398-101465 (FUN_100d98a0 ODE_MeshElementSynchronizeWithBody:
    //      pos + transposed 3x3 ODE rot -> meshElem+0x54, flag 0x35=9, frame stamp, dirty=0)
    RuntimeJniBridge* b = nullptr;
    auto* co = ResolveThisCO(thiz, b);
    auto* mo = co ? b->FindMeshObject(co->handleId) : nullptr;
    auto* w = ResolveWorld(co, b);
    if (!mo || !w) return;
    const auto* body = w->FindBody(bodyId);
    if (!body) return;
    auto& ov = mo->elementWorldOverrides[elemId];
    chrome::physics::SyncMeshElementMatrixFromOdeBody(*body, ov.worldMat);
    ov.overrideFlag = 9u;
    ov.frameStamp = b->GameState().gameTimer.frameCount;
    ov.dirty = false;
}

// ============================================================================
// Group 4: Geoms (45 methods)
// SRC: JavaChromeEngine/Enums/EODEGeomClass.java:9-23, ControlObject.java:1320-1430
// ============================================================================

jint JNICALL JniOdeGeomCreateSphere(JNIEnv* env, jobject thiz, jstring name, jint spaceId, jfloat radius) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return w->CreateSphereGeom(phys, JStringToStd(env, name), spaceId, radius);
    }
    return 0;
}

jint JNICALL JniOdeGeomCreateBox(JNIEnv* env, jobject thiz, jstring name, jint spaceId, jobject dimsObj) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    float dims[3] = {100.0f, 100.0f, 100.0f};
    auto* co = ResolveThisCO(thiz, b);
    if (co && dimsObj) b->ReadJavaVector(dimsObj, dims);
    if (auto* phys = ResolveOrCreatePhysics(co, b, w)) {
        return w->CreateBoxGeom(phys, JStringToStd(env, name), spaceId, dims);
    }
    return 0;
}

jint JNICALL JniOdeGeomCreateCappedCylinder(JNIEnv* env, jobject thiz, jstring name, jint spaceId, jfloat radius, jfloat length) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return w->CreateCappedCylinderGeom(phys, JStringToStd(env, name), spaceId, radius, length);
    }
    return 0;
}

jint JNICALL JniOdeGeomCreatePlane(JNIEnv* env, jobject thiz, jstring name, jint spaceId, jfloat a, jfloat bb, jfloat c, jfloat d) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return w->CreatePlaneGeom(phys, JStringToStd(env, name), spaceId, a, bb, c, d);
    }
    return 0;
}

jint JNICALL JniOdeGeomCreateRay(JNIEnv* env, jobject thiz, jstring name, jint spaceId, jfloat length) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return w->CreateRayGeom(phys, JStringToStd(env, name), spaceId, length);
    }
    return 0;
}

jint JNICALL JniOdeGeomCreateTransform(JNIEnv* env, jobject thiz, jstring name, jint spaceId) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return w->CreateTransformGeom(phys, JStringToStd(env, name), spaceId);
    }
    return 0;
}

void JNICALL JniOdeGeomDestroy(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) w->DestroyGeom(geomId);
}

jint JNICALL JniOdeGeomGetID(JNIEnv* env, jobject thiz, jstring name) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return phys->FindGeomIdByName(JStringToStd(env, name));
    }
    return 0;
}

void JNICALL JniOdeGeomEnable(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) g->enabled = true;
    }
}

void JNICALL JniOdeGeomDisable(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) g->enabled = false;
    }
}

jint JNICALL JniOdeGeomIsEnabled(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) return g->enabled ? 1 : 0;
    }
    return 0;
}

jint JNICALL JniOdeGeomIsSpace(JNIEnv*, jobject thiz, jint id) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        return (w->FindSpace(id) != nullptr) ? 1 : 0;
    }
    return 0;
}

jint JNICALL JniOdeGeomGetClass(JNIEnv*, jobject thiz, jint id) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(id)) return static_cast<jint>(g->geomClass);
        if (auto* s = w->FindSpace(id)) return static_cast<jint>(s->spaceClass);
    }
    return -1;
}

void JNICALL JniOdeGeomSetBody(JNIEnv*, jobject thiz, jint geomId, jint bodyId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) w->SetGeomBody(geomId, bodyId);
}

jint JNICALL JniOdeGeomGetBody(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) return g->bodyHandle;
    }
    return 0;
}

void JNICALL JniOdeGeomSetPosition(JNIEnv*, jobject thiz, jint geomId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* g = w->FindGeom(geomId)) {
                g->pos[0] = v[0] * kChromeToOdeScale;
                g->pos[1] = v[1] * kChromeToOdeScale;
                g->pos[2] = v[2] * kChromeToOdeScale;
            }
        }
    }
}

jobject JNICALL JniOdeGeomGetPosition(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    float out[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* g = w->FindGeom(geomId)) {
                float posOde[3]{}, rot[9]{};
                w->ComputeGeomWorldPose(*g, posOde, rot);
                out[0] = posOde[0] * kOdeToChromeScale;
                out[1] = posOde[1] * kOdeToChromeScale;
                out[2] = posOde[2] * kOdeToChromeScale;
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(out[0], out[1], out[2])) : nullptr;
}

void JNICALL JniOdeGeomSetRotation(JNIEnv* env, jobject thiz, jint geomId, jfloatArray arr) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        float R[9]{};
        if (ReadFloatMatrix3(env, arr, R)) {
            w->SetGeomRotationOde(geomId, R);
        }
    }
}

void JNICALL JniOdeGeomGetRotation(JNIEnv* env, jobject thiz, jint geomId, jfloatArray arr) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) {
            float posOde[3]{}, rot[9]{};
            w->ComputeGeomWorldPose(*g, posOde, rot);
            WriteFloatMatrix3(env, arr, rot);
        }
    }
}

void JNICALL JniOdeGeomGetAABB(JNIEnv*, jobject thiz, jint geomId, jobject minObj, jobject maxObj) {
    RuntimeJniBridge* b = nullptr;
    auto* co = ResolveThisCO(thiz, b);
    if (!co || !minObj || !maxObj) return;
    if (auto* w = ResolveWorld(co, b)) {
        if (auto* g = w->FindGeom(geomId)) {
            float mn[3]{}, mx[3]{};
            w->ComputeGeomAabbChrome(*g, mn, mx);
            b->WriteJavaVector(minObj, mn);
            b->WriteJavaVector(maxObj, mx);
        }
    }
}

void JNICALL JniOdeGeomSetCategoryBits(JNIEnv*, jobject thiz, jint geomId, jint bits) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) g->categoryBits = static_cast<uint32_t>(bits);
    }
}

jint JNICALL JniOdeGeomGetCategoryBits(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) return static_cast<jint>(g->categoryBits);
    }
    return 0;
}

void JNICALL JniOdeGeomSetCollideBits(JNIEnv*, jobject thiz, jint geomId, jint bits) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) g->collideBits = static_cast<uint32_t>(bits);
    }
}

jint JNICALL JniOdeGeomGetCollideBits(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) return static_cast<jint>(g->collideBits);
    }
    return 0;
}

void JNICALL JniOdeGeomSphereSetRadius(JNIEnv*, jobject thiz, jint geomId, jfloat radius) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) g->radius = std::max(radius * kChromeToOdeScale, 1e-4f);
    }
}

jfloat JNICALL JniOdeGeomSphereGetRadius(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) return g->radius * kOdeToChromeScale;
    }
    return 0.0f;
}

jfloat JNICALL JniOdeGeomSpherePointDepth(JNIEnv*, jobject thiz, jint geomId, jobject pObj) {
    RuntimeJniBridge* b = nullptr;
    float p[3];
    if (auto* co = ResolveThisCO(thiz, b); co && pObj && b->ReadJavaVector(pObj, p)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* g = w->FindGeom(geomId)) {
                float posOde[3]{}, rot[9]{};
                w->ComputeGeomWorldPose(*g, posOde, rot);
                const float dx = p[0] * kChromeToOdeScale - posOde[0];
                const float dy = p[1] * kChromeToOdeScale - posOde[1];
                const float dz = p[2] * kChromeToOdeScale - posOde[2];
                return (g->radius - std::sqrt(dx * dx + dy * dy + dz * dz)) * kOdeToChromeScale;
            }
        }
    }
    return 0.0f;
}

void JNICALL JniOdeGeomBoxSetLengths(JNIEnv*, jobject thiz, jint geomId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* g = w->FindGeom(geomId)) {
                g->boxLengths[0] = std::max(v[0] * kChromeToOdeScale, 1e-4f);
                g->boxLengths[1] = std::max(v[1] * kChromeToOdeScale, 1e-4f);
                g->boxLengths[2] = std::max(v[2] * kChromeToOdeScale, 1e-4f);
            }
        }
    }
}

jobject JNICALL JniOdeGeomBoxGetLengths(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* g = w->FindGeom(geomId)) {
                v[0] = g->boxLengths[0] * kOdeToChromeScale;
                v[1] = g->boxLengths[1] * kOdeToChromeScale;
                v[2] = g->boxLengths[2] * kOdeToChromeScale;
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

jfloat JNICALL JniOdeGeomBoxPointDepth(JNIEnv*, jobject thiz, jint geomId, jobject pObj) {
    RuntimeJniBridge* b = nullptr;
    float p[3];
    if (auto* co = ResolveThisCO(thiz, b); co && pObj && b->ReadJavaVector(pObj, p)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* g = w->FindGeom(geomId)) {
                float posOde[3]{}, rot[9]{};
                w->ComputeGeomWorldPose(*g, posOde, rot);
                const float diff[3] = {
                    p[0] * kChromeToOdeScale - posOde[0],
                    p[1] * kChromeToOdeScale - posOde[1],
                    p[2] * kChromeToOdeScale - posOde[2]
                };
                float loc[3]{};
                MulMat3TVec3(rot, diff, loc);
                const float dx = 0.5f * g->boxLengths[0] - std::fabs(loc[0]);
                const float dy = 0.5f * g->boxLengths[1] - std::fabs(loc[1]);
                const float dz = 0.5f * g->boxLengths[2] - std::fabs(loc[2]);
                return std::min({dx, dy, dz}) * kOdeToChromeScale;
            }
        }
    }
    return 0.0f;
}

void JNICALL JniOdeGeomCCylSetParams(JNIEnv*, jobject thiz, jint geomId, jfloat radius, jfloat length) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) {
            g->radius = std::max(radius * kChromeToOdeScale, 1e-4f);
            g->length = std::max(length * kChromeToOdeScale, 0.0f);
        }
    }
}

void JNICALL JniOdeGeomCCylGetParams(JNIEnv*, jobject, jint, jfloat, jfloat) {
    // Primitive float arguments in Java are pass-by-value; no-op matching original JNI signature (IFF)V
}

jfloat JNICALL JniOdeGeomCCylPointDepth(JNIEnv*, jobject thiz, jint geomId, jobject pObj) {
    RuntimeJniBridge* b = nullptr;
    float p[3];
    if (auto* co = ResolveThisCO(thiz, b); co && pObj && b->ReadJavaVector(pObj, p)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* g = w->FindGeom(geomId)) {
                float posOde[3]{}, rot[9]{};
                w->ComputeGeomWorldPose(*g, posOde, rot);
                const float diff[3] = {
                    p[0] * kChromeToOdeScale - posOde[0],
                    p[1] * kChromeToOdeScale - posOde[1],
                    p[2] * kChromeToOdeScale - posOde[2]
                };
                float loc[3]{};
                MulMat3TVec3(rot, diff, loc);
                const float halfL = 0.5f * g->length;
                const float clampedY = std::clamp(loc[1], -halfL, halfL);
                const float dy = loc[1] - clampedY;
                const float dist = std::sqrt(loc[0] * loc[0] + dy * dy + loc[2] * loc[2]);
                return (g->radius - dist) * kOdeToChromeScale;
            }
        }
    }
    return 0.0f;
}

void JNICALL JniOdeGeomPlaneSetParams(JNIEnv*, jobject thiz, jint geomId, jfloat a, jfloat bb, jfloat c, jfloat d) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) {
            const float len = std::sqrt(a * a + bb * bb + c * c);
            if (len > 1e-6f) {
                g->planeParams[0] = a / len;
                g->planeParams[1] = bb / len;
                g->planeParams[2] = c / len;
                g->planeParams[3] = (d * kChromeToOdeScale) / len;
            }
        }
    }
}

void JNICALL JniOdeGeomPlaneGetParams(JNIEnv*, jobject, jint, jfloat, jfloat, jfloat, jfloat) {
    // Primitive float arguments in Java are pass-by-value; no-op matching original JNI signature (IFFFF)V
}

jfloat JNICALL JniOdeGeomPlanePointDepth(JNIEnv*, jobject thiz, jint geomId, jobject pObj) {
    RuntimeJniBridge* b = nullptr;
    float p[3];
    if (auto* co = ResolveThisCO(thiz, b); co && pObj && b->ReadJavaVector(pObj, p)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* g = w->FindGeom(geomId)) {
                const float dot = g->planeParams[0] * (p[0] * kChromeToOdeScale) +
                                  g->planeParams[1] * (p[1] * kChromeToOdeScale) +
                                  g->planeParams[2] * (p[2] * kChromeToOdeScale);
                return (g->planeParams[3] - dot) * kOdeToChromeScale;
            }
        }
    }
    return 0.0f;
}

void JNICALL JniOdeGeomRaySetLength(JNIEnv*, jobject thiz, jint geomId, jfloat len) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) g->length = std::max(len * kChromeToOdeScale, 0.0f);
    }
}

jfloat JNICALL JniOdeGeomRayGetLength(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) return g->length * kOdeToChromeScale;
    }
    return 0.0f;
}

void JNICALL JniOdeGeomRaySetParams(JNIEnv*, jobject thiz, jint geomId, jobject originObj, jobject dirObj) {
    RuntimeJniBridge* b = nullptr;
    float o[3], d[3];
    if (auto* co = ResolveThisCO(thiz, b); co && originObj && dirObj &&
        b->ReadJavaVector(originObj, o) && b->ReadJavaVector(dirObj, d)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* g = w->FindGeom(geomId)) {
                g->rayOrigin[0] = o[0] * kChromeToOdeScale;
                g->rayOrigin[1] = o[1] * kChromeToOdeScale;
                g->rayOrigin[2] = o[2] * kChromeToOdeScale;
                std::memcpy(g->rayDir, d, sizeof(d));
            }
        }
    }
}

void JNICALL JniOdeGeomRayGetParams(JNIEnv*, jobject thiz, jint geomId, jobject originObj, jobject dirObj) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b); co && originObj && dirObj) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* g = w->FindGeom(geomId)) {
                const float o[3] = {
                    g->rayOrigin[0] * kOdeToChromeScale,
                    g->rayOrigin[1] * kOdeToChromeScale,
                    g->rayOrigin[2] * kOdeToChromeScale
                };
                b->WriteJavaVector(originObj, o);
                b->WriteJavaVector(dirObj, g->rayDir);
            }
        }
    }
}

void JNICALL JniOdeGeomTransformSetGeom(JNIEnv*, jobject thiz, jint geomId, jint childGeomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) g->transformChildGeom = childGeomId;
    }
}

jint JNICALL JniOdeGeomTransformGetGeom(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) return g->transformChildGeom;
    }
    return 0;
}

void JNICALL JniOdeGeomTransformSetCleanup(JNIEnv*, jobject thiz, jint geomId, jint mode) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) g->transformCleanup = mode;
    }
}

jint JNICALL JniOdeGeomTransformGetCleanup(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) return g->transformCleanup;
    }
    return 0;
}

void JNICALL JniOdeGeomTransformSetInfo(JNIEnv*, jobject thiz, jint geomId, jint mode) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) g->transformInfo = mode;
    }
}

jint JNICALL JniOdeGeomTransformGetInfo(JNIEnv*, jobject thiz, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* g = w->FindGeom(geomId)) return g->transformInfo;
    }
    return 0;
}

void JNICALL JniOdeGeomSizesAdjustWithMesh(JNIEnv*, jobject thiz, jint geomId, jint adjustMass) {
    // SRC: ChromeEngine2.c:102697-102712 (FUN_100dae30 ODE_GeomSizesAdjustWithMesh)
    RuntimeJniBridge* b = nullptr;
    auto* co = ResolveThisCO(thiz, b);
    auto* mo = co ? b->FindMeshObject(co->handleId) : nullptr;
    auto* w = ResolveWorld(co, b);
    if (!mo || !w) return;
    auto* g = w->FindGeom(geomId);
    if (!g) return;

    float dims[3] = {mo->ellipsoid[0] * 2.0f, mo->ellipsoid[1], mo->ellipsoid[0] * 2.0f};
    if (const auto* mesh = b->GetCached3da(mo->meshAssetId); mesh && !mesh->elements.empty()) {
        float mn[3] = {1e30f, 1e30f, 1e30f};
        float mx[3] = {-1e30f, -1e30f, -1e30f};
        for (const auto& el : mesh->elements) {
            for (int i = 0; i < 3; ++i) {
                mn[i] = std::min(mn[i], el.bbox_min[i]);
                mx[i] = std::max(mx[i], el.bbox_max[i]);
            }
        }
        if (mx[0] > mn[0] && mx[1] > mn[1] && mx[2] > mn[2]) {
            dims[0] = mx[0] - mn[0];
            dims[1] = mx[1] - mn[1];
            dims[2] = mx[2] - mn[2];
        }
    }

    if (g->geomClass == OdeGeomClass::Box) {
        w->SetBoxGeomLengths(geomId, dims);
        if (adjustMass != 0 && g->bodyHandle != 0) {
            if (const auto* body = w->FindBody(g->bodyHandle)) {
                w->SetBodyMassBoxTotal(g->bodyHandle, body->mass,
                                       dims[0] * kChromeToOdeScale,
                                       dims[1] * kChromeToOdeScale,
                                       dims[2] * kChromeToOdeScale);
            }
        }
    } else if (g->geomClass == OdeGeomClass::Sphere) {
        const float r = std::max({dims[0], dims[1], dims[2]}) * 0.5f;
        w->SetSphereGeomRadius(geomId, r);
        if (adjustMass != 0 && g->bodyHandle != 0) {
            if (const auto* body = w->FindBody(g->bodyHandle)) {
                w->SetBodyMassSphereTotal(g->bodyHandle, body->mass, r * kChromeToOdeScale);
            }
        }
    } else if (g->geomClass == OdeGeomClass::CappedCylinder) {
        const float r = std::max(dims[0], dims[2]) * 0.5f;
        const float len = std::max(0.0f, dims[1] - 2.0f * r);
        w->SetCappedCylinderGeomParams(geomId, r, len);
        if (adjustMass != 0 && g->bodyHandle != 0) {
            if (const auto* body = w->FindBody(g->bodyHandle)) {
                w->SetBodyMassCappedCylinderTotal(g->bodyHandle, body->mass, 2,
                                                  r * kChromeToOdeScale, len * kChromeToOdeScale);
            }
        }
    }
}

// ============================================================================
// Group 5: Spaces (14 methods)
// SRC: ChromeEngine2.c:107175-107288 (FUN_100e13c0 dHashSpaceCreate)
// ============================================================================

jint JNICALL JniOdeSimpleSpaceCreate(JNIEnv* env, jobject thiz, jstring name, jint parentSpaceId) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return w->CreateSpace(phys, JStringToStd(env, name), parentSpaceId, OdeGeomClass::SimpleSpace);
    }
    return 0;
}

jint JNICALL JniOdeHashSpaceCreate(JNIEnv* env, jobject thiz, jstring name, jint parentSpaceId) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return w->CreateSpace(phys, JStringToStd(env, name), parentSpaceId, OdeGeomClass::HashSpace);
    }
    return 0;
}

void JNICALL JniOdeSpaceDestroy(JNIEnv*, jobject thiz, jint spaceId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) w->DestroySpace(spaceId);
}

jint JNICALL JniOdeSpaceGetID(JNIEnv* env, jobject thiz, jstring name) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return phys->FindSpaceIdByName(JStringToStd(env, name));
    }
    return 0;
}

jint JNICALL JniOdeSpaceGetGlobal(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) return w->GlobalSpaceHandle();
    return 0;
}

void JNICALL JniOdeSpaceAdd(JNIEnv*, jobject thiz, jint spaceId, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) w->SpaceAdd(spaceId, geomId);
}

void JNICALL JniOdeSpaceRemove(JNIEnv*, jobject thiz, jint spaceId, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) w->SpaceRemove(spaceId, geomId);
}

jint JNICALL JniOdeSpaceQuery(JNIEnv*, jobject thiz, jint spaceId, jint geomId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) return w->SpaceQuery(spaceId, geomId) ? 1 : 0;
    return 0;
}

jint JNICALL JniOdeSpaceGetNumGeoms(JNIEnv*, jobject thiz, jint spaceId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* s = w->FindSpace(spaceId)) return static_cast<jint>(s->geoms.size());
    }
    return 0;
}

jint JNICALL JniOdeSpaceGetGeom(JNIEnv*, jobject thiz, jint spaceId, jint idx) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* s = w->FindSpace(spaceId); s && idx >= 0 && static_cast<size_t>(idx) < s->geoms.size()) {
            return s->geoms[static_cast<size_t>(idx)];
        }
    }
    return 0;
}

void JNICALL JniOdeSpaceSetCleanup(JNIEnv*, jobject thiz, jint spaceId, jint mode) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* s = w->FindSpace(spaceId)) s->cleanupMode = mode;
    }
}

jint JNICALL JniOdeSpaceGetCleanup(JNIEnv*, jobject thiz, jint spaceId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* s = w->FindSpace(spaceId)) return s->cleanupMode;
    }
    return 0;
}

void JNICALL JniOdeHashSpaceSetLevels(JNIEnv*, jobject thiz, jint spaceId, jint minLevel, jint maxLevel) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* s = w->FindSpace(spaceId)) {
            s->hashMinLevel = minLevel;
            s->hashMaxLevel = maxLevel;
        }
    }
}

// ============================================================================
// Group 6: Joints & JointGroups (70 methods)
// SRC: JavaChromeEngine/Enums/EODEJointTypes.java, EODEJointParameters.java, EODEAMotorMode.java
// ============================================================================

jint JNICALL JniOdeJointGroupCreate(JNIEnv* env, jobject thiz, jstring name) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return w->CreateJointGroup(phys, JStringToStd(env, name));
    }
    return 0;
}

void JNICALL JniOdeJointGroupDestroy(JNIEnv*, jobject thiz, jint groupId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) w->DestroyJointGroup(groupId);
}

void JNICALL JniOdeJointGroupEmpty(JNIEnv*, jobject thiz, jint groupId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) w->EmptyJointGroup(groupId);
}

jint JNICALL JniOdeJointGroupGetID(JNIEnv* env, jobject thiz, jstring name) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return phys->FindJointGroupIdByName(JStringToStd(env, name));
    }
    return 0;
}

jint JNICALL JniOdeJointGroupGetCollision(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) return w->CollisionJointGroupHandle();
    return 0;
}

jint CreateJointHelper(JNIEnv* env, jobject thiz, jstring name, jint groupId, OdeJointType type) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return w->CreateJoint(phys, JStringToStd(env, name), groupId, type);
    }
    return 0;
}

jint JNICALL JniOdeJointCreateBall(JNIEnv* env, jobject thiz, jstring name, jint groupId) { return CreateJointHelper(env, thiz, name, groupId, OdeJointType::Ball); }
jint JNICALL JniOdeJointCreateHinge(JNIEnv* env, jobject thiz, jstring name, jint groupId) { return CreateJointHelper(env, thiz, name, groupId, OdeJointType::Hinge); }
jint JNICALL JniOdeJointCreateSlider(JNIEnv* env, jobject thiz, jstring name, jint groupId) { return CreateJointHelper(env, thiz, name, groupId, OdeJointType::Slider); }
jint JNICALL JniOdeJointCreateUniversal(JNIEnv* env, jobject thiz, jstring name, jint groupId) { return CreateJointHelper(env, thiz, name, groupId, OdeJointType::Universal); }
jint JNICALL JniOdeJointCreateHinge2(JNIEnv* env, jobject thiz, jstring name, jint groupId) { return CreateJointHelper(env, thiz, name, groupId, OdeJointType::Hinge2); }
jint JNICALL JniOdeJointCreateFixed(JNIEnv* env, jobject thiz, jstring name, jint groupId) { return CreateJointHelper(env, thiz, name, groupId, OdeJointType::Fixed); }
jint JNICALL JniOdeJointCreateAMotor(JNIEnv* env, jobject thiz, jstring name, jint groupId) { return CreateJointHelper(env, thiz, name, groupId, OdeJointType::AMotor); }

void JNICALL JniOdeJointDestroy(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) w->DestroyJoint(jointId);
}

jint JNICALL JniOdeJointGetID(JNIEnv* env, jobject thiz, jstring name) {
    RuntimeJniBridge* b = nullptr;
    RuntimeOdeWorld* w = nullptr;
    if (auto* phys = ResolveOrCreatePhysics(ResolveThisCO(thiz, b), b, w)) {
        return phys->FindJointIdByName(JStringToStd(env, name));
    }
    return 0;
}

void JNICALL JniOdeJointAttach(JNIEnv*, jobject thiz, jint jointId, jint body1, jint body2) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) w->AttachJoint(jointId, body1, body2);
}

jint JNICALL JniOdeJointGetType(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) return static_cast<jint>(j->type);
    }
    return static_cast<jint>(OdeJointType::None);
}

jint JNICALL JniOdeJointGetBody(JNIEnv*, jobject thiz, jint jointId, jint idx) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) return (idx == 0) ? j->body1 : ((idx == 1) ? j->body2 : 0);
    }
    return 0;
}

jint JNICALL JniOdeAreConnected(JNIEnv*, jobject thiz, jint body1, jint body2) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) return w->AreBodiesConnected(body1, body2) ? 1 : 0;
    return 0;
}

jint JNICALL JniOdeAreConnectedExcluding(JNIEnv*, jobject thiz, jint body1, jint body2, jint jointType) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        return w->AreBodiesConnectedExcluding(body1, body2, static_cast<OdeJointType>(jointType)) ? 1 : 0;
    }
    return 0;
}

void JNICALL JniOdeJointSetAnchor(JNIEnv*, jobject thiz, jint jointId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* j = w->FindJoint(jointId)) {
                j->anchor[0] = v[0] * kChromeToOdeScale;
                j->anchor[1] = v[1] * kChromeToOdeScale;
                j->anchor[2] = v[2] * kChromeToOdeScale;
            }
        }
    }
}

jobject JNICALL JniOdeJointGetAnchor(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* j = w->FindJoint(jointId)) {
                v[0] = j->anchor[0] * kOdeToChromeScale;
                v[1] = j->anchor[1] * kOdeToChromeScale;
                v[2] = j->anchor[2] * kOdeToChromeScale;
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeJointSetAxis1(JNIEnv*, jobject thiz, jint jointId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* j = w->FindJoint(jointId)) std::memcpy(j->axis1, v, sizeof(v));
        }
    }
}

jobject JNICALL JniOdeJointGetAxis1(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {1.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* j = w->FindJoint(jointId)) std::memcpy(v, j->axis1, sizeof(v));
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeJointSetAxis2(JNIEnv*, jobject thiz, jint jointId, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* j = w->FindJoint(jointId)) std::memcpy(j->axis2, v, sizeof(v));
        }
    }
}

jobject JNICALL JniOdeJointGetAxis2(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 1.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* j = w->FindJoint(jointId)) std::memcpy(v, j->axis2, sizeof(v));
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeJointSetParam(JNIEnv*, jobject thiz, jint jointId, jint param, jfloat value) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) j->params[param] = value;
    }
}

jfloat JNICALL JniOdeJointGetParam(JNIEnv*, jobject thiz, jint jointId, jint param) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) {
            const auto it = j->params.find(param);
            return (it != j->params.end()) ? it->second : 0.0f;
        }
    }
    return 0.0f;
}

void JNICALL JniOdeJointSetFixed(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) {
            if (auto* b1 = w->FindBody(j->body1)) std::memcpy(j->anchor, b1->pos, sizeof(j->anchor));
        }
    }
}

// Kinematic joint angle / position / rate getters computed from attached bodies
// SRC: JavaChromeEngine/ControlObject.java:1450-1560 (dJointGetHinge/Hinge2/Slider/AMotor*)
float ComputeAxisAngleRad(const RuntimeOdeBody* b1, const RuntimeOdeBody* b2, const float axis[3]) {
    // Relative rotation angle around unit axis from b2 (or world) to b1
    // R_rel = R1 * R2^T; angle = atan2(dot(vee(R_rel - R_rel^T)/2, axis), (trace(R_rel) - 1)/2)
    float Rrel[9] = {
        1.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 1.0f
    };
    if (b1 && b2) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                Rrel[r * 3 + c] = b1->rot[r * 3 + 0] * b2->rot[c * 3 + 0] +
                                  b1->rot[r * 3 + 1] * b2->rot[c * 3 + 1] +
                                  b1->rot[r * 3 + 2] * b2->rot[c * 3 + 2];
            }
        }
    } else if (b1) {
        std::memcpy(Rrel, b1->rot, sizeof(Rrel));
    } else if (b2) {
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) {
                Rrel[r * 3 + c] = b2->rot[c * 3 + r];
            }
        }
    } else {
        return 0.0f;
    }
    const float sx = 0.5f * (Rrel[7] - Rrel[5]);
    const float sy = 0.5f * (Rrel[2] - Rrel[6]);
    const float sz = 0.5f * (Rrel[3] - Rrel[1]);
    const float sinA = sx * axis[0] + sy * axis[1] + sz * axis[2];
    const float cosA = 0.5f * ((Rrel[0] + Rrel[4] + Rrel[8]) - 1.0f);
    return std::atan2(sinA, cosA);
}

float ComputeAxisAngularRate(const RuntimeOdeBody* b1, const RuntimeOdeBody* b2, const float axis[3]) {
    const float wx = (b1 ? b1->angVel[0] : 0.0f) - (b2 ? b2->angVel[0] : 0.0f);
    const float wy = (b1 ? b1->angVel[1] : 0.0f) - (b2 ? b2->angVel[1] : 0.0f);
    const float wz = (b1 ? b1->angVel[2] : 0.0f) - (b2 ? b2->angVel[2] : 0.0f);
    return wx * axis[0] + wy * axis[1] + wz * axis[2];
}

jfloat JNICALL JniOdeJointGetHingeAngle(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) {
            return ComputeAxisAngleRad(w->FindBody(j->body1), w->FindBody(j->body2), j->axis1);
        }
    }
    return 0.0f;
}

jfloat JNICALL JniOdeJointGetHingeAngleRate(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) {
            return ComputeAxisAngularRate(w->FindBody(j->body1), w->FindBody(j->body2), j->axis1);
        }
    }
    return 0.0f;
}

jfloat JNICALL JniOdeJointGetHinge2Angle2Rate(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) {
            return ComputeAxisAngularRate(w->FindBody(j->body1), w->FindBody(j->body2), j->axis2);
        }
    }
    return 0.0f;
}

jfloat JNICALL JniOdeJointGetSliderPosition(JNIEnv*, jobject thiz, jint jointId) {
    // SRC: ChromeEngine2.c:103804-103830 (FUN_100dbf60: raw ODE dJointGetSliderPosition without cm scaling)
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        return w->GetJointSliderPosition(jointId);
    }
    return 0.0f;
}

jfloat JNICALL JniOdeJointGetSliderPositionRate(JNIEnv*, jobject thiz, jint jointId) {
    // SRC: ChromeEngine2.c:103804-103830 (FUN_100dbf60: raw ODE dJointGetSliderPositionRate without cm scaling)
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        return w->GetJointSliderPositionRate(jointId);
    }
    return 0.0f;
}

void JNICALL JniOdeJointSetAMotorMode(JNIEnv*, jobject thiz, jint jointId, jint mode) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) j->amotorMode = mode;
    }
}

jint JNICALL JniOdeJointGetAMotorMode(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) return j->amotorMode;
    }
    return 0;
}

void JNICALL JniOdeJointSetAMotorNumAxes(JNIEnv*, jobject thiz, jint jointId, jint num) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) j->amotorNumAxes = std::clamp(num, 0, 3);
    }
}

jint JNICALL JniOdeJointGetAMotorNumAxes(JNIEnv*, jobject thiz, jint jointId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
        if (auto* j = w->FindJoint(jointId)) return j->amotorNumAxes;
    }
    return 0;
}

void JNICALL JniOdeJointSetAMotorAxis(JNIEnv*, jobject thiz, jint jointId, jint axisNum, jint rel, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && axisNum >= 0 && axisNum < 3 && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* j = w->FindJoint(jointId)) {
                j->axisRel[axisNum] = rel;
                float* dst = (axisNum == 0) ? j->axis1 : ((axisNum == 1) ? j->axis2 : j->axis3);
                std::memcpy(dst, v, sizeof(v));
            }
        }
    }
}

jobject JNICALL JniOdeJointGetAMotorAxis(JNIEnv*, jobject thiz, jint jointId, jint axisNum) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {1.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b); co && axisNum >= 0 && axisNum < 3) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* j = w->FindJoint(jointId)) {
                const float* src = (axisNum == 0) ? j->axis1 : ((axisNum == 1) ? j->axis2 : j->axis3);
                std::memcpy(v, src, sizeof(v));
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

jint JNICALL JniOdeJointGetAMotorAxisRel(JNIEnv*, jobject thiz, jint jointId, jint axisNum) {
    RuntimeJniBridge* b = nullptr;
    if (axisNum >= 0 && axisNum < 3) {
        if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
            if (auto* j = w->FindJoint(jointId)) return j->axisRel[axisNum];
        }
    }
    return 0;
}

void JNICALL JniOdeJointSetAMotorAngle(JNIEnv*, jobject thiz, jint jointId, jint axisNum, jfloat angle) {
    RuntimeJniBridge* b = nullptr;
    if (axisNum >= 0 && axisNum < 3) {
        if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
            if (auto* j = w->FindJoint(jointId)) j->amotorAngles[axisNum] = angle;
        }
    }
}

jfloat JNICALL JniOdeJointGetAMotorAngle(JNIEnv*, jobject thiz, jint jointId, jint axisNum) {
    RuntimeJniBridge* b = nullptr;
    if (axisNum >= 0 && axisNum < 3) {
        if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
            if (auto* j = w->FindJoint(jointId)) return j->amotorAngles[axisNum];
        }
    }
    return 0.0f;
}

jfloat JNICALL JniOdeJointGetAMotorAngleRate(JNIEnv*, jobject thiz, jint jointId, jint axisNum) {
    RuntimeJniBridge* b = nullptr;
    if (axisNum >= 0 && axisNum < 3) {
        if (auto* w = ResolveWorld(ResolveThisCO(thiz, b), b)) {
            if (auto* j = w->FindJoint(jointId)) {
                const float* axis = (axisNum == 0) ? j->axis1 : ((axisNum == 1) ? j->axis2 : j->axis3);
                return ComputeAxisAngularRate(w->FindBody(j->body1), w->FindBody(j->body2), axis);
            }
        }
    }
    return 0.0f;
}

// ============================================================================
// Group 7: ODEGravityWalk (2 + 19 ODEGW state methods)
// SRC: ChromeEngine2.c:114402-114445 (FUN_100f9be0/FUN_100f9c30)
// ============================================================================

void JNICALL JniOdeDisableGWUntilInput(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:114402-114424 (FUN_100f9be0)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->DisableUntilInputImpulse();
        }
    }
}

void JNICALL JniOdeEnableGWAfterInput(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:114426-114445 (FUN_100f9c30)
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->EnableAfterInputImpulse();
        }
    }
}

void JNICALL JniOdeGwIgnorePosChange(JNIEnv*, jobject thiz, jboolean ignore) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->SetIgnorePositionChange(ignore == JNI_TRUE);
        }
    }
}

jint JNICALL JniOdeGwGetDoneUpdates(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) return gw->DoneUpdates();
        }
    }
    return 0;
}

void JNICALL JniOdeGwSetDoneUpdates(JNIEnv*, jobject thiz, jint n) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->SetDoneUpdates(n);
        }
    }
}

jobject JNICALL JniOdeGwGetFDir1(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->GetFDir1(v);
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeGwSetFDir1(JNIEnv*, jobject thiz, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->SetFDir1(v);
        }
    }
}

jobject JNICALL JniOdeGwGetForce(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    float f[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) {
                if (auto* body = w->FindBody(gw->PlayerBodyHandle())) {
                    f[0] = body->force[0] * kOdeToChromeScale;
                    f[1] = body->force[1] * kOdeToChromeScale;
                    f[2] = body->force[2] * kOdeToChromeScale;
                }
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(f[0], f[1], f[2])) : nullptr;
}

void JNICALL JniOdeGwSetForce(JNIEnv*, jobject thiz, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float f[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, f)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) {
                if (auto* body = w->FindBody(gw->PlayerBodyHandle())) {
                    body->force[0] = f[0] * kChromeToOdeScale;
                    body->force[1] = f[1] * kChromeToOdeScale;
                    body->force[2] = f[2] * kChromeToOdeScale;
                }
            }
        }
    }
}

jobject JNICALL JniOdeGwGetLinVel(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) {
                if (auto* body = w->FindBody(gw->PlayerBodyHandle())) {
                    v[0] = body->linVel[0] * kOdeToChromeScale;
                    v[1] = body->linVel[1] * kOdeToChromeScale;
                    v[2] = body->linVel[2] * kOdeToChromeScale;
                }
            }
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeGwSetLinVel(JNIEnv*, jobject thiz, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) {
                if (auto* body = w->FindBody(gw->PlayerBodyHandle())) {
                    body->linVel[0] = v[0] * kChromeToOdeScale;
                    body->linVel[1] = v[1] * kChromeToOdeScale;
                    body->linVel[2] = v[2] * kChromeToOdeScale;
                }
            }
        }
    }
}

jobject JNICALL JniOdeGwGetPos(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->GetWorldPosChrome(v);
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeGwSetPos(JNIEnv*, jobject thiz, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->SetWorldPosChrome(v);
        }
    }
}

jobject JNICALL JniOdeGwGetVelAccum(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    float v[3] = {0.0f, 0.0f, 0.0f};
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->GetVelocityAccumulator(v);
        }
    }
    return b ? static_cast<jobject>(b->CreateJavaVector(v[0], v[1], v[2])) : nullptr;
}

void JNICALL JniOdeGwSetVelAccum(JNIEnv*, jobject thiz, jobject vObj) {
    RuntimeJniBridge* b = nullptr;
    float v[3];
    if (auto* co = ResolveThisCO(thiz, b); co && vObj && b->ReadJavaVector(vObj, v)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->SetVelocityAccumulator(v);
        }
    }
}

template <int Idx>
jboolean JNICALL JniOdeGwGetBParam(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) return gw->GetStateBParam(Idx) ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

template <int Idx>
void JNICALL JniOdeGwSetBParam(JNIEnv*, jobject thiz, jboolean v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->SetStateBParam(Idx, v == JNI_TRUE);
        }
    }
}

template <int Idx>
jfloat JNICALL JniOdeGwGetFParam(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) return gw->GetStateFParam(Idx);
        }
    }
    return 0.0f;
}

template <int Idx>
void JNICALL JniOdeGwSetFParam(JNIEnv*, jobject thiz, jfloat v) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* gw = w->FindGravityWalkForObject(co->handleId)) gw->SetStateFParam(Idx, v);
        }
    }
}

// ============================================================================
// Group 8: Debug Render (3 stubbed methods, EnableRender(0) in ODEWorld.scr)
// SRC: docs/re/RE-030-ode-physics-engine.md §4.4
// ============================================================================

void JNICALL JniOdeRenderGeom(JNIEnv*, jobject, jint) {
    CHROME_STUB("ControlObject::ODE_RenderGeom");
}

void JNICALL JniOdeRenderLine(JNIEnv*, jobject, jobject, jobject, jobject, jfloat) {
    CHROME_STUB("ControlObject::ODE_RenderLine");
}

void JNICALL JniOdeRenderPoint(JNIEnv*, jobject, jobject, jobject, jfloat) {
    CHROME_STUB("ControlObject::ODE_RenderPoint");
}

void JNICALL JniOdeEnablePhysics(JNIEnv*, jobject thiz, jint enable) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b)) {
            if (auto* phys = w->FindPhysicsForObject(co->handleId)) {
                for (int32_t bh : phys->BodyHandles()) {
                    if (auto* body = w->FindBody(bh)) body->enabled = (enable != 0);
                }
            }
        }
    }
}

void JNICALL JniOdeUpdatePhysicsOnlyODE(JNIEnv*, jobject thiz, jfloat dtSec) {
    RuntimeJniBridge* b = nullptr;
    if (auto* co = ResolveThisCO(thiz, b)) {
        if (auto* w = ResolveWorld(co, b); w && dtSec > 0.0f) {
            w->Step(dtSec);
        }
    }
}

} // namespace

// ============================================================================
// RuntimeJniBridge ODE integration methods
// ============================================================================

chrome::physics::RuntimeOdeWorld* RuntimeJniBridge::EnsureModuleOdeWorld(RuntimeModule& mod) {
    // SRC: ChromeEngine2.c:107175-107288 (FUN_100e13c0 CODEPhysicsManager::Init)
    if (!mod.odeWorld) {
        mod.odeWorld = std::make_unique<chrome::physics::RuntimeOdeWorld>();
        std::string err;
        mod.odeWorld->Init(config_.gameDir / "Data", &err);
        mod.odeEnabled = mod.odeWorld->IsOdeEnabled();
        mod.odeRenderEnabled = mod.odeWorld->IsRenderEnabled();
        mod.odeWorld->SetCollisionCallback([this](const chrome::physics::RuntimeOdeCollisionEvent& ev) {
            DispatchOdeCollisionCallback(ev);
        });
        mod.odeWorld->SetSyncCallback([this](const chrome::physics::RuntimeOdeObjectSync& sync) {
            ApplyOdeObjectSync(sync);
        });
        mod.odeWorld->SetNonOdeObjectFilter([this](uint32_t ownerH, uint32_t targetH) -> bool {
            // SRC: ChromeEngine2.c:98264-98272 (exclude self), 98840-98862 (FUN_100d6250: exclude physicsType 8/9 & ragdoll),
            //      98864-98905 (FUN_100d6290: OBJCOL_FLAG_INTERACTIONONLY 0x200000 & noInteractHandles)
            if (targetH == 0u) return true;
            if (ownerH != 0u && targetH == ownerH) return false;
            const auto* targetCo = FindControlObject(targetH);
            // SRC: ChromeEngine2.c:98246 (FUN_1000a610:15050 ODE queries CControlObjectGrid which only holds activeOnModule objects per FUN_100093d0:14292 / FUN_1000aee0:15478 / FUN_10009630:14427-14428)
            if (!targetCo || targetCo->deletedInEngine || !targetCo->activeOnModule) return false;
            if (targetCo->physicsType == static_cast<int32_t>(OdePhysicsType::Ode) ||
                targetCo->physicsType == static_cast<int32_t>(OdePhysicsType::OdeGravityWalk)) {
                return false;
            }
            if (const auto* targetMo = FindMeshObject(targetH); targetMo && targetMo->odeBiped && targetMo->odeBiped->IsCreated()) {
                return false;
            }
            if (ownerH != 0u) {
                if (const auto* ownerCo = FindControlObject(ownerH)) {
                    constexpr uint32_t kInteractionOnlyFlag = 0x200000u; // ECollFlags.OBJCOL_FLAG_INTERACTIONONLY
                    const bool aOnly = (ownerCo->collFlags & kInteractionOnlyFlag) != 0u;
                    const bool bOnly = (targetCo->collFlags & kInteractionOnlyFlag) != 0u;
                    if (bOnly) {
                        if (!ownerCo->inInteractionMap || !targetCo->inInteractionMap) return false;
                        if (ownerCo->noInteractHandles.find(targetH) != ownerCo->noInteractHandles.end()) return false;
                    } else if (aOnly) {
                        if (!targetCo->inInteractionMap || !ownerCo->inInteractionMap) return false;
                        if (targetCo->noInteractHandles.find(ownerH) != targetCo->noInteractHandles.end()) return false;
                    } else {
                        if (ownerCo->noInteractHandles.find(targetH) != ownerCo->noInteractHandles.end()) return false;
                        if (targetCo->noInteractHandles.find(ownerH) != targetCo->noInteractHandles.end()) return false;
                    }
                }
            }
            return true;
        });
        // Animated element world-matrix provider for ODE vs NonODEObjects (doors, lifts, gates)
        // SRC: ChromeEngine2.c:28178-28600 (FUN_10025d90: include anim_meshes, skip hidden/disabled/types 2,3,4), 111374
        mod.odeWorld->SetElementMatrixProvider(
            [this](uint32_t objId, uint32_t elemIdx, float outElemWorldMat[16]) -> bool {
                auto* mo = FindMeshObject(objId);
                if (!mo || mo->deletedInEngine || !mo->activeOnModule) return false;
                const auto* mesh = GetCached3da(mo->meshAssetId);
                if (!mesh || elemIdx >= mesh->elements.size()) return false;
                if (elemIdx < mo->hiddenElements.size() && mo->hiddenElements[elemIdx]) return false;
                if (elemIdx < mo->elementCollisionEnabled.size() && !mo->elementCollisionEnabled[elemIdx]) return false;
                const uint32_t etype = mesh->elements[elemIdx].type;
                if (etype == 2u || etype == 3u || etype == 4u) return false;
                return ComputeMeshElementWorldMatrix(*mo, static_cast<int32_t>(elemIdx), outElemWorldMat);
            });
        // Distinguish static .map buildings/floors from moving/animated NonODEObjects in ODE geomTriCache
        // SRC: ChromeEngine2.c:98246 (FUN_100d39e0 MovingNonODEObjects mask 0x100021),
        //      99031 (FUN_100d6580 StaticObjects exclude 0x100000 EFlags._NOT_STATIC),
        //      108787 (StaticObjects), 111374 (MovingNonODEObjects),
        //      JavaChromeEngine/Enums/EFlags.java:107-112 (_NOT_STATIC = 0x100000), Data/Physics/ODEWorld.scr:37-42
        mod.odeWorld->SetMovingNonOdePredicate([this](uint32_t objH) -> bool {
            if (objH == 0u) return false;
            const auto* mo = FindMeshObject(objH);
            if (!mo || mo->deletedInEngine || mo->isStaticMapMesh) return false;
            return ((mo->flags & 0x00100000u) != 0u) ||
                   mo->parentHandle != 0u ||
                   mo->anim.playing ||
                   !mo->anim.elementChannels.empty() ||
                   !mo->anim.proceduralAnims.empty() ||
                   !mo->elementWorldOverrides.empty() ||
                   mo->physicsActive ||
                   mo->moviePoseRevision != 0u;
        });
    }
    mod.odeWorld->SetTerrainSampler(&mod.terrainSampler);
    mod.odeWorld->SetCollisionWorld(&mod.collisionWorld);
    return mod.odeWorld.get();
}

void RuntimeJniBridge::SetupControlObjectOdePhysics(RuntimeControlObject& co, int32_t newPhysicsType) {
    // SRC: ChromeEngine2.c:56465 (SetPhysicsType), docs/re/RE-030-ode-physics-engine.md §4.3
    RuntimeModule* mod = ResolveOwnerModule(&co);
    if (!mod) {
        return;
    }
    const bool wantsOde = (newPhysicsType == static_cast<int32_t>(OdePhysicsType::Ode) ||
                           newPhysicsType == static_cast<int32_t>(OdePhysicsType::OdeGravityWalk));
    if (!wantsOde) {
        if (mod->odeWorld) {
            mod->odeWorld->DestroyPhysicsForObject(co.handleId);
        }
        return;
    }

    RuntimeOdeWorld* world = EnsureModuleOdeWorld(*mod);
    if (!world) {
        return;
    }
    world->DestroyPhysicsForObject(co.handleId);
    if (newPhysicsType == static_cast<int32_t>(OdePhysicsType::Ode)) {
        world->CreatePhysicsForObject(co.handleId);
    } else if (newPhysicsType == static_cast<int32_t>(OdePhysicsType::OdeGravityWalk)) {
        // SRC: JavaChromeEngine/MeshObject.java:223-235 (SetEllipsoid(fRadius, fHeight, fYPos):
        //      ellipsoid[0]=fRadius, ellipsoid[1]=fHeight=2*halfHeight, ellipsoid[2]=fYPos),
        //      ChromeEngine2.c:113580-113596 (FUN_100f7700: PlayerGeom uses fRadius & fHalfHeight),
        //      ChromeEngine2.c:101802-101874 (FUN_100da030: stores fRadius*0.01f, fHalfHeight*0.01f)
        float radius = 35.0f;
        float height = 185.0f;
        float yPos = 0.0f;
        if (const auto* mo = FindMeshObject(co.handleId)) {
            if (mo->ellipsoid[0] > 1.0f) radius = mo->ellipsoid[0];
            if (mo->ellipsoid[1] > 1.0f) height = mo->ellipsoid[1];
            if (mo->ellipsoid[2] > 0.0f) yPos = mo->ellipsoid[2];
        }
        if (auto* gw = world->CreateGravityWalkForObject(co.handleId, co.worldPos, radius, height)) {
            if (yPos > 0.0f) {
                gw->SetEllipsoidChrome(radius, height, yPos);
            }
            gw->SetControlObjectMass(co.mass);
            gw->SetMaxFallSpeedChrome(co.maxFallSpeed);
            gw->SetControlObjectForward(co.basisForward);
            gw->SetControlObjectPhysicsActive(co.physicsActive);
        }
    }
}

void RuntimeJniBridge::CleanupControlObjectOdePhysics(RuntimeControlObject& co) {
    if (RuntimeModule* mod = ResolveOwnerModule(&co); mod && mod->odeWorld) {
        mod->odeWorld->DestroyPhysicsForObject(co.handleId);
    }
}

void RuntimeJniBridge::SyncControlObjectToOde(RuntimeControlObject& co) {
    // SRC: ChromeEngine2.c:55423-55425 (FUN_10058dc0), 113731-113807 (FUN_100f8ab0 CODEGravityWalk::OnObjectMatrixChanged)
    if (co.physicsType != static_cast<int32_t>(OdePhysicsType::OdeGravityWalk)) {
        return;
    }
    if (RuntimeModule* mod = ResolveOwnerModule(&co); mod && mod->odeWorld) {
        if (auto* gw = mod->odeWorld->FindGravityWalkForObject(co.handleId)) {
            gw->SetWorldPosChrome(co.worldPos);
        }
    }
}

void RuntimeJniBridge::DispatchOdeCollisionCallback(const chrome::physics::RuntimeOdeCollisionEvent& ev) {
    // SRC: JavaChromeEngine/ControlObject.java:1310 (OnCollisionODE),
    //      ChromeEngine2.c:78647-78670 (FUN_100a04b0: dispatch checks currentStateGlobalRef before javaGlobalRef)
    if (!env_ || ev.ourControlObjectHandle == 0u) {
        return;
    }
    auto* ourObj = FindControlObject(ev.ourControlObjectHandle);
    if (!ourObj || ourObj->deletedInEngine || !ourObj->javaGlobalRef) {
        return;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject otherRef = nullptr;
    if (ev.otherControlObjectHandle != 0u) {
        if (auto* otherObj = FindControlObject(ev.otherControlObjectHandle)) {
            otherRef = static_cast<jobject>(otherObj->javaGlobalRef);
        }
    }
    jobject hitVec = static_cast<jobject>(CreateJavaVector(
        ev.hitPointChrome[0], ev.hitPointChrome[1], ev.hitPointChrome[2]));

    auto tryInvoke = [&](void* targetRef) -> bool {
        if (!targetRef) return false;
        jobject thiz = static_cast<jobject>(targetRef);
        jclass cls = env->GetObjectClass(thiz);
        if (!cls) return false;
        jmethodID mid = env->GetMethodID(cls, "OnCollisionODE", "(ILControlObject;IILVector;)V");
        env->DeleteLocalRef(cls);
        if (!mid) {
            if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
            return false;
        }
        env->CallVoidMethod(thiz, mid,
                            static_cast<jint>(ev.ourGeomHandle),
                            otherRef,
                            static_cast<jint>(ev.otherGeomHandle),
                            static_cast<jint>(ev.collisionGeomClass),
                            hitVec);
        if (env->ExceptionCheck() == JNI_TRUE) {
            RecordException("ControlObject.OnCollisionODE");
        }
        return true;
    };

    if (!tryInvoke(ourObj->currentStateGlobalRef)) {
        tryInvoke(ourObj->javaGlobalRef);
    }
    if (hitVec) env->DeleteLocalRef(hitVec);
}

void RuntimeJniBridge::ApplyOdeObjectSync(const chrome::physics::RuntimeOdeObjectSync& sync) {
    // SRC: ChromeEngine2.c:100105-100222 (FUN_100d7bd0 SyncControlObject -> FUN_10059120 SetWorldMatrix),
    //      113695-113829 (FUN_100f8900/FUN_100f8cc0 -> FUN_10059360 -> FUN_10059120: no parent==nullptr guard;
    //      recomputes localMat = Inv(parentWorld) * worldMat via FUN_10029ff0 so player can walk on moving lifts)
    auto* co = FindControlObject(sync.controlObjectHandle);
    if (!co || co->deletedInEngine) {
        return;
    }
    bool changed = false;
    float newWorldPos[3] = {co->worldPos[0], co->worldPos[1], co->worldPos[2]};
    float newRight[3] = {co->basisRight[0], co->basisRight[1], co->basisRight[2]};
    float newUp[3] = {co->basisUp[0], co->basisUp[1], co->basisUp[2]};
    float newFwd[3] = {co->basisForward[0], co->basisForward[1], co->basisForward[2]};
    if (sync.updatePosition) {
        const float dx = sync.worldPosChrome[0] - co->worldPos[0];
        const float dy = sync.worldPosChrome[1] - co->worldPos[1];
        const float dz = sync.worldPosChrome[2] - co->worldPos[2];
        if (dx * dx + dy * dy + dz * dz > 1e-6f) {
            std::memcpy(newWorldPos, sync.worldPosChrome, sizeof(newWorldPos));
            changed = true;
        }
    }
    if (sync.updateRotation) {
        const float r[3] = {sync.rotMatrix[0], sync.rotMatrix[3], sync.rotMatrix[6]};
        const float u[3] = {sync.rotMatrix[1], sync.rotMatrix[4], sync.rotMatrix[7]};
        const float f[3] = {sync.rotMatrix[2], sync.rotMatrix[5], sync.rotMatrix[8]};
        const float dr = std::fabs(r[0] - co->basisRight[0]) + std::fabs(r[1] - co->basisRight[1]) + std::fabs(r[2] - co->basisRight[2]) +
                         std::fabs(u[0] - co->basisUp[0]) + std::fabs(u[1] - co->basisUp[1]) + std::fabs(u[2] - co->basisUp[2]) +
                         std::fabs(f[0] - co->basisForward[0]) + std::fabs(f[1] - co->basisForward[1]) + std::fabs(f[2] - co->basisForward[2]);
        if (dr > 1e-5f) {
            std::memcpy(newRight, r, sizeof(newRight));
            std::memcpy(newUp, u, sizeof(newUp));
            std::memcpy(newFwd, f, sizeof(newFwd));
            changed = true;
        }
    }
    auto applyWorldSync = [&]() {
        if (!changed) return;
        // SRC: ChromeEngine2.c:55542-55564 (FUN_10059120), 113808-113829 (FUN_100f8cc0 +0x9c=1 suppresses FUN_100f8ab0)
        const float curScale[3] = {co->scale[0], co->scale[1], co->scale[2]};
        SetControlObjectWorldTransform(*co, newRight, newUp, newFwd, curScale, newWorldPos, false);
        changed = false;
    };
    if (sync.hasGravityWalkState) {
        const int32_t newEnv = sync.onGround ? 1 : 0; // _ENV_GROUND / _ENV_AIR (FUN_100e0fd0)
        const bool envChanged = (co->physicsEnv != newEnv);
        co->physicsEnv = newEnv;
        auto dispatchTakeDamage = [&](float dmg, const float dir[3]) {
            // SRC: ChromeEngine2.c:114366-114399 (FUN_100f9ae0), 114656-114782 (FUN_100fa150),
            //      78647-78670 (FUN_100a04b0: OnTakeDamage(FFLGameObject;LVector;LVector;II)V)
            if (!env_ || !co->javaGlobalRef || dmg <= 0.0f) return;
            JNIEnv* env = static_cast<JNIEnv*>(env_);
            jobject posVec = static_cast<jobject>(CreateJavaVector(co->worldPos[0], co->worldPos[1], co->worldPos[2]));
            jobject dirVec = static_cast<jobject>(CreateJavaVector(dir[0], dir[1], dir[2]));
            auto tryDmg = [&](void* targetRef) -> bool {
                if (!targetRef) return false;
                jobject target = static_cast<jobject>(targetRef);
                jclass cls = env->GetObjectClass(target);
                if (!cls) return false;
                jmethodID mid = env->GetMethodID(cls, "OnTakeDamage", "(FFLGameObject;LVector;LVector;II)V");
                env->DeleteLocalRef(cls);
                if (!mid) {
                    if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
                    return false;
                }
                env->CallVoidMethod(target, mid, static_cast<jfloat>(dmg), 0.0f, nullptr,
                                    posVec, dirVec, static_cast<jint>(0), static_cast<jint>(0));
                if (env->ExceptionCheck() == JNI_TRUE) {
                    RecordException("ControlObject.OnTakeDamage");
                }
                return true;
            };
            if (!tryDmg(co->currentStateGlobalRef)) {
                tryDmg(co->javaGlobalRef);
            }
            if (posVec) env->DeleteLocalRef(posVec);
            if (dirVec) env->DeleteLocalRef(dirVec);
        };

        if (sync.freeFallDamageToApply > 0.0f) {
            const float upDir[3] = {0.0f, 1.0f, 0.0f};
            dispatchTakeDamage(sync.freeFallDamageToApply, upDir);
        }
        if (sync.squeezeDamageToApply > 0.0f) {
            dispatchTakeDamage(sync.squeezeDamageToApply, sync.squeezeDamageDir);
        }
        applyWorldSync();
        if (envChanged && env_ && co->javaGlobalRef) {
            // Dispatch OnChangeMovement(int) matching FUN_100e0fd0 -> FUN_100a0530
            // SRC: ChromeEngine2.c:107031, 107050 (FUN_100e0fd0), JavaChromeGame/Player/Player.java:1588
            JNIEnv* env = static_cast<JNIEnv*>(env_);
            auto tryInvokeInt = [&](void* targetRef) -> bool {
                if (!targetRef) return false;
                jobject target = static_cast<jobject>(targetRef);
                jclass cls = env->GetObjectClass(target);
                if (!cls) return false;
                jmethodID mid = env->GetMethodID(cls, "OnChangeMovement", "(I)V");
                env->DeleteLocalRef(cls);
                if (!mid) {
                    if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
                    return false;
                }
                env->CallVoidMethod(target, mid, static_cast<jint>(newEnv));
                if (env->ExceptionCheck() == JNI_TRUE) {
                    RecordException("ControlObject.OnChangeMovement");
                }
                return true;
            };
            if (!tryInvokeInt(co->currentStateGlobalRef)) {
                tryInvokeInt(co->javaGlobalRef);
            }
        }
    }
    applyWorldSync();

    // OBJCOL_FLAG_AUTOATTACH (0x80000) / OBJCOL_FLAG_DONTDETACHINAIR (0x800000) / OBJCOL_FLAG_NONAUTOATTACHABLE (0x4000000)
    // SRC: ChromeEngine2.c:98395-98462 (FUN_100d39e0 MovingNonODE), 98620-98695 (FUN_100d4220 StaticObjects),
    //      98906-98988 (FUN_100d6360/FUN_100d6450), 107015-107058 (FUN_100e0fd0),
    //      JavaChromeEngine/Enums/ECollFlags.java:48,63,73, JavaChromeGame/Player/PlayerSingle.java:96-98
    constexpr uint32_t kAutoAttachFlag = 0x00080000u;
    constexpr uint32_t kDontDetachInAirFlag = 0x00800000u;
    constexpr uint32_t kNonAutoAttachableFlag = 0x04000000u;
    if ((co->collFlags & kAutoAttachFlag) != 0u) {
        auto processNonOdeAutoAttach = [&](uint32_t bestObjHandle, float bestNormalY) {
            auto* otherCo = (bestObjHandle != 0u) ? FindControlObject(bestObjHandle) : nullptr;
            if (otherCo && !otherCo->deletedInEngine &&
                (otherCo->collFlags & kNonAutoAttachableFlag) == 0u) {
                // SRC: ChromeEngine2.c:98974-98979 (FUN_100d6450: _DAT_10427de0(0.0f) < normal.y && parent != other)
                if (bestNormalY > 0.0f && co->parentHandle != otherCo->handleId) {
                    AttachControlObjectKeepWorldPos(*otherCo, *co, false);
                }
            } else if ((co->collFlags & (kAutoAttachFlag | kDontDetachInAirFlag)) == kAutoAttachFlag &&
                       co->parentHandle != 0u) {
                // SRC: ChromeEngine2.c:98984-98986 (FUN_100d6450 LAB_100d6553: detach unless DONTDETACHINAIR)
                DetachControlObjectKeepWorldPos(*co, false);
            }
        };
        if (sync.hadStaticNonOdeContact) {
            processNonOdeAutoAttach(sync.bestStaticNonOdeObjectHandle, sync.bestStaticNonOdeNormalY);
        }
        if (sync.hadMovingNonOdeContact) {
            processNonOdeAutoAttach(sync.bestMovingNonOdeObjectHandle, sync.bestMovingNonOdeNormalY);
        }

        // SRC: ChromeEngine2.c:107016-107058 (FUN_100e0fd0: physicsType == 9 / CODEGravityWalk only)
        if (sync.hasGravityWalkState) {
            const bool hadAnyNonOde = sync.hadStaticNonOdeContact || sync.hadMovingNonOdeContact;
            if (sync.hadAnyContactJoint) {
                // FUN_100e0fd0:107033-107039: any contact joint (dJointTypeContact == 4) without NonODE contact detaches unconditionally
                if (!hadAnyNonOde && co->parentHandle != 0u) {
                    DetachControlObjectKeepWorldPos(*co, false);
                }
            } else if (!sync.onGround) {
                // FUN_100e0fd0:107054-107056: airborne > 0.2s detaches unless OBJCOL_FLAG_DONTDETACHINAIR is set
                if ((co->collFlags & (kAutoAttachFlag | kDontDetachInAirFlag)) == kAutoAttachFlag &&
                    co->parentHandle != 0u) {
                    DetachControlObjectKeepWorldPos(*co, false);
                }
            }
        }
    }

    if (sync.notifyOdePostUpdate && (co->physicsActive || (co->flags & 0x80000u) != 0u) && env_ && co->javaGlobalRef) {
        // SRC: ChromeEngine2.c:100224-100368 (FUN_100d7f50: OnODEPostUpdate callback)
        InvokeHandler(co->handleId, "OnODEPostUpdate");
    }
}

bool RuntimeJniBridge::RegisterControlObjectOdeNatives(void* controlObjectClass, std::string& outError) {
    // SRC: JavaChromeEngine/ControlObject.java:1242-1600+, docs/re/RE-030-ode-physics-engine.md §4.1
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jclass cls = static_cast<jclass>(controlObjectClass);
    if (!env || !cls) {
        outError = "RegisterControlObjectOdeNatives: invalid JNIEnv or ControlObject class";
        return false;
    }

    static JNINativeMethod kOdeMethods[] = {
        // ControlObject ODE helper methods (2)
        {const_cast<char*>("EnableODEPhysics"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeEnablePhysics)},
        {const_cast<char*>("UpdatePhysicsOnlyODE"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniOdeUpdatePhysicsOnlyODE)},
        // ODEGW state methods (27)
        {const_cast<char*>("GetODEGWDoneUpdates"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniOdeGwGetDoneUpdates)},
        {const_cast<char*>("GetODEGWFDir1"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniOdeGwGetFDir1)},
        {const_cast<char*>("GetODEGWForce"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniOdeGwGetForce)},
        {const_cast<char*>("GetODEGWLinVel"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniOdeGwGetLinVel)},
        {const_cast<char*>("GetODEGWPos"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniOdeGwGetPos)},
        {const_cast<char*>("GetODEGWStateBParam1"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniOdeGwGetBParam<0>)},
        {const_cast<char*>("GetODEGWStateBParam2"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniOdeGwGetBParam<1>)},
        {const_cast<char*>("GetODEGWStateFParam1"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniOdeGwGetFParam<0>)},
        {const_cast<char*>("GetODEGWStateFParam2"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniOdeGwGetFParam<1>)},
        {const_cast<char*>("GetODEGWStateFParam3"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniOdeGwGetFParam<2>)},
        {const_cast<char*>("GetODEGWStateFParam4"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniOdeGwGetFParam<3>)},
        {const_cast<char*>("GetODEGWStateFParam5"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniOdeGwGetFParam<4>)},
        {const_cast<char*>("GetODEGWVelocityAccumulator"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniOdeGwGetVelAccum)},
        {const_cast<char*>("ODEGWIgnorePositionChange"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniOdeGwIgnorePosChange)},
        {const_cast<char*>("SetODEGWDoneUpdates"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeGwSetDoneUpdates)},
        {const_cast<char*>("SetODEGWFDir1"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniOdeGwSetFDir1)},
        {const_cast<char*>("SetODEGWForce"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniOdeGwSetForce)},
        {const_cast<char*>("SetODEGWLinVel"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniOdeGwSetLinVel)},
        {const_cast<char*>("SetODEGWPos"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniOdeGwSetPos)},
        {const_cast<char*>("SetODEGWStateBParam1"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniOdeGwSetBParam<0>)},
        {const_cast<char*>("SetODEGWStateBParam2"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniOdeGwSetBParam<1>)},
        {const_cast<char*>("SetODEGWStateFParam1"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniOdeGwSetFParam<0>)},
        {const_cast<char*>("SetODEGWStateFParam2"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniOdeGwSetFParam<1>)},
        {const_cast<char*>("SetODEGWStateFParam3"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniOdeGwSetFParam<2>)},
        {const_cast<char*>("SetODEGWStateFParam4"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniOdeGwSetFParam<3>)},
        {const_cast<char*>("SetODEGWStateFParam5"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniOdeGwSetFParam<4>)},
        {const_cast<char*>("SetODEGWVelocityAccumulator"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniOdeGwSetVelAccum)},

        // All 209 ControlObject.ODE_* methods
        {const_cast<char*>("ODE_AreConnected"), const_cast<char*>("(II)I"), reinterpret_cast<void*>(&JniOdeAreConnected)},
        {const_cast<char*>("ODE_AreConnectedExcluding"), const_cast<char*>("(III)I"), reinterpret_cast<void*>(&JniOdeAreConnectedExcluding)},
        {const_cast<char*>("ODE_BodyAddForce"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodyAddForce)},
        {const_cast<char*>("ODE_BodyAddForceAtPos"), const_cast<char*>("(ILVector;LVector;)V"), reinterpret_cast<void*>(&JniOdeBodyAddForceAtPos)},
        {const_cast<char*>("ODE_BodyAddForceAtRelPos"), const_cast<char*>("(ILVector;LVector;)V"), reinterpret_cast<void*>(&JniOdeBodyAddForceAtRelPos)},
        {const_cast<char*>("ODE_BodyAddRelForce"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodyAddRelForce)},
        {const_cast<char*>("ODE_BodyAddRelForceAtPos"), const_cast<char*>("(ILVector;LVector;)V"), reinterpret_cast<void*>(&JniOdeBodyAddRelForceAtPos)},
        {const_cast<char*>("ODE_BodyAddRelForceAtRelPos"), const_cast<char*>("(ILVector;LVector;)V"), reinterpret_cast<void*>(&JniOdeBodyAddRelForceAtRelPos)},
        {const_cast<char*>("ODE_BodyAddRelTorque"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodyAddRelTorque)},
        {const_cast<char*>("ODE_BodyAddTorque"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodyAddTorque)},
        {const_cast<char*>("ODE_BodyCreate"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniOdeBodyCreate)},
        {const_cast<char*>("ODE_BodyDestroy"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeBodyDestroy)},
        {const_cast<char*>("ODE_BodyDisable"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeBodyDisable)},
        {const_cast<char*>("ODE_BodyEnable"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeBodyEnable)},
        {const_cast<char*>("ODE_BodyGetAngularVel"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetAngularVel)},
        {const_cast<char*>("ODE_BodyGetFiniteRotationAxis"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetFiniteRotAxis)},
        {const_cast<char*>("ODE_BodyGetFiniteRotationMode"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeBodyGetFiniteRotMode)},
        {const_cast<char*>("ODE_BodyGetForce"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetForce)},
        {const_cast<char*>("ODE_BodyGetGravityMode"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeBodyGetGravityMode)},
        {const_cast<char*>("ODE_BodyGetID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniOdeBodyGetID)},
        {const_cast<char*>("ODE_BodyGetJoint"), const_cast<char*>("(II)I"), reinterpret_cast<void*>(&JniOdeBodyGetJoint)},
        {const_cast<char*>("ODE_BodyGetLinearVel"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetLinearVel)},
        {const_cast<char*>("ODE_BodyGetMass"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeBodyGetMass)},
        {const_cast<char*>("ODE_BodyGetMassCenterOfGravity"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetMassCOG)},
        {const_cast<char*>("ODE_BodyGetMassInertiaTensor"), const_cast<char*>("(I[F)V"), reinterpret_cast<void*>(&JniOdeBodyGetMassInertia)},
        {const_cast<char*>("ODE_BodyGetNumJoints"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeBodyGetNumJoints)},
        {const_cast<char*>("ODE_BodyGetPointVel"), const_cast<char*>("(ILVector;)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetPointVel)},
        {const_cast<char*>("ODE_BodyGetPosition"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetPosition)},
        {const_cast<char*>("ODE_BodyGetPosRelPoint"), const_cast<char*>("(ILVector;)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetPosRelPoint)},
        {const_cast<char*>("ODE_BodyGetQuaternion"), const_cast<char*>("(I[F)V"), reinterpret_cast<void*>(&JniOdeBodyGetQuaternion)},
        {const_cast<char*>("ODE_BodyGetRelPointPos"), const_cast<char*>("(ILVector;)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetRelPointPos)},
        {const_cast<char*>("ODE_BodyGetRelPointVel"), const_cast<char*>("(ILVector;)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetRelPointVel)},
        {const_cast<char*>("ODE_BodyGetRotation"), const_cast<char*>("(I[F)V"), reinterpret_cast<void*>(&JniOdeBodyGetRotation)},
        {const_cast<char*>("ODE_BodyGetTorque"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeBodyGetTorque)},
        {const_cast<char*>("ODE_BodyIsEnabled"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeBodyIsEnabled)},
        {const_cast<char*>("ODE_BodySetAngularVel"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodySetAngularVel)},
        {const_cast<char*>("ODE_BodySetFiniteRotationAxis"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodySetFiniteRotAxis)},
        {const_cast<char*>("ODE_BodySetFiniteRotationMode"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeBodySetFiniteRotMode)},
        {const_cast<char*>("ODE_BodySetForce"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodySetForce)},
        {const_cast<char*>("ODE_BodySetGravityMode"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeBodySetGravityMode)},
        {const_cast<char*>("ODE_BodySetLinearVel"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodySetLinearVel)},
        {const_cast<char*>("ODE_BodySetMass"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniOdeBodySetMass)},
        {const_cast<char*>("ODE_BodySetMassCenterOfGravity"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodySetMassCOG)},
        {const_cast<char*>("ODE_BodySetMassInertiaTensor"), const_cast<char*>("(I[F)V"), reinterpret_cast<void*>(&JniOdeBodySetMassInertia)},
        {const_cast<char*>("ODE_BodySetPosition"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodySetPosition)},
        {const_cast<char*>("ODE_BodySetQuaternion"), const_cast<char*>("(I[F)V"), reinterpret_cast<void*>(&JniOdeBodySetQuaternion)},
        {const_cast<char*>("ODE_BodySetRotation"), const_cast<char*>("(I[F)V"), reinterpret_cast<void*>(&JniOdeBodySetRotation)},
        {const_cast<char*>("ODE_BodySetTorque"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeBodySetTorque)},
        {const_cast<char*>("ODE_BodySynchronizeWithMeshElement"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeBodySyncWithMeshElement)},
        {const_cast<char*>("ODE_BodyVectorFromWorld"), const_cast<char*>("(ILVector;)LVector;"), reinterpret_cast<void*>(&JniOdeBodyVectorFromWorld)},
        {const_cast<char*>("ODE_BodyVectorToWorld"), const_cast<char*>("(ILVector;)LVector;"), reinterpret_cast<void*>(&JniOdeBodyVectorToWorld)},
        {const_cast<char*>("ODE_ClearCollisionFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeClearCollisionFlags)},
        {const_cast<char*>("ODE_ClearCollisionNotifyFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeClearCollisionNotifyFlags)},
        {const_cast<char*>("ODE_DisableODEGWUntilInputImpulse"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniOdeDisableGWUntilInput)},
        {const_cast<char*>("ODE_EnableODEGWAfterInputImpulse"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniOdeEnableGWAfterInput)},
        {const_cast<char*>("ODE_GeomBoxGetLengths"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeGeomBoxGetLengths)},
        {const_cast<char*>("ODE_GeomBoxPointDepth"), const_cast<char*>("(ILVector;)F"), reinterpret_cast<void*>(&JniOdeGeomBoxPointDepth)},
        {const_cast<char*>("ODE_GeomBoxSetLengths"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeGeomBoxSetLengths)},
        {const_cast<char*>("ODE_GeomCappedCylinderGetParams"), const_cast<char*>("(IFF)V"), reinterpret_cast<void*>(&JniOdeGeomCCylGetParams)},
        {const_cast<char*>("ODE_GeomCappedCylinderPointDepth"), const_cast<char*>("(ILVector;)F"), reinterpret_cast<void*>(&JniOdeGeomCCylPointDepth)},
        {const_cast<char*>("ODE_GeomCappedCylinderSetParams"), const_cast<char*>("(IFF)V"), reinterpret_cast<void*>(&JniOdeGeomCCylSetParams)},
        {const_cast<char*>("ODE_GeomCreateBox"), const_cast<char*>("(Ljava/lang/String;ILVector;)I"), reinterpret_cast<void*>(&JniOdeGeomCreateBox)},
        {const_cast<char*>("ODE_GeomCreateCappedCylinder"), const_cast<char*>("(Ljava/lang/String;IFF)I"), reinterpret_cast<void*>(&JniOdeGeomCreateCappedCylinder)},
        {const_cast<char*>("ODE_GeomCreatePlane"), const_cast<char*>("(Ljava/lang/String;IFFFF)I"), reinterpret_cast<void*>(&JniOdeGeomCreatePlane)},
        {const_cast<char*>("ODE_GeomCreateRay"), const_cast<char*>("(Ljava/lang/String;IF)I"), reinterpret_cast<void*>(&JniOdeGeomCreateRay)},
        {const_cast<char*>("ODE_GeomCreateSphere"), const_cast<char*>("(Ljava/lang/String;IF)I"), reinterpret_cast<void*>(&JniOdeGeomCreateSphere)},
        {const_cast<char*>("ODE_GeomCreateTransform"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniOdeGeomCreateTransform)},
        {const_cast<char*>("ODE_GeomDestroy"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeGeomDestroy)},
        {const_cast<char*>("ODE_GeomDisable"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeGeomDisable)},
        {const_cast<char*>("ODE_GeomEnable"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeGeomEnable)},
        {const_cast<char*>("ODE_GeomGetAABB"), const_cast<char*>("(ILVector;LVector;)V"), reinterpret_cast<void*>(&JniOdeGeomGetAABB)},
        {const_cast<char*>("ODE_GeomGetBody"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeGeomGetBody)},
        {const_cast<char*>("ODE_GeomGetCategoryBits"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeGeomGetCategoryBits)},
        {const_cast<char*>("ODE_GeomGetClass"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeGeomGetClass)},
        {const_cast<char*>("ODE_GeomGetCollideBits"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeGeomGetCollideBits)},
        {const_cast<char*>("ODE_GeomGetID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniOdeGeomGetID)},
        {const_cast<char*>("ODE_GeomGetPosition"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeGeomGetPosition)},
        {const_cast<char*>("ODE_GeomGetRotation"), const_cast<char*>("(I[F)V"), reinterpret_cast<void*>(&JniOdeGeomGetRotation)},
        {const_cast<char*>("ODE_GeomIsEnabled"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeGeomIsEnabled)},
        {const_cast<char*>("ODE_GeomIsSpace"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeGeomIsSpace)},
        {const_cast<char*>("ODE_GeomPlaneGetParams"), const_cast<char*>("(IFFFF)V"), reinterpret_cast<void*>(&JniOdeGeomPlaneGetParams)},
        {const_cast<char*>("ODE_GeomPlanePointDepth"), const_cast<char*>("(ILVector;)F"), reinterpret_cast<void*>(&JniOdeGeomPlanePointDepth)},
        {const_cast<char*>("ODE_GeomPlaneSetParams"), const_cast<char*>("(IFFFF)V"), reinterpret_cast<void*>(&JniOdeGeomPlaneSetParams)},
        {const_cast<char*>("ODE_GeomRayGetLength"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeGeomRayGetLength)},
        {const_cast<char*>("ODE_GeomRayGetParams"), const_cast<char*>("(ILVector;LVector;)V"), reinterpret_cast<void*>(&JniOdeGeomRayGetParams)},
        {const_cast<char*>("ODE_GeomRaySetLength"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniOdeGeomRaySetLength)},
        {const_cast<char*>("ODE_GeomRaySetParams"), const_cast<char*>("(ILVector;LVector;)V"), reinterpret_cast<void*>(&JniOdeGeomRaySetParams)},
        {const_cast<char*>("ODE_GeomSetBody"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeGeomSetBody)},
        {const_cast<char*>("ODE_GeomSetCategoryBits"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeGeomSetCategoryBits)},
        {const_cast<char*>("ODE_GeomSetCollideBits"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeGeomSetCollideBits)},
        {const_cast<char*>("ODE_GeomSetPosition"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeGeomSetPosition)},
        {const_cast<char*>("ODE_GeomSetRotation"), const_cast<char*>("(I[F)V"), reinterpret_cast<void*>(&JniOdeGeomSetRotation)},
        {const_cast<char*>("ODE_GeomSizesAdjustWithMesh"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeGeomSizesAdjustWithMesh)},
        {const_cast<char*>("ODE_GeomSphereGetRadius"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeGeomSphereGetRadius)},
        {const_cast<char*>("ODE_GeomSpherePointDepth"), const_cast<char*>("(ILVector;)F"), reinterpret_cast<void*>(&JniOdeGeomSpherePointDepth)},
        {const_cast<char*>("ODE_GeomSphereSetRadius"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniOdeGeomSphereSetRadius)},
        {const_cast<char*>("ODE_GeomTransformGetCleanup"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeGeomTransformGetCleanup)},
        {const_cast<char*>("ODE_GeomTransformGetGeom"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeGeomTransformGetGeom)},
        {const_cast<char*>("ODE_GeomTransformGetInfo"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeGeomTransformGetInfo)},
        {const_cast<char*>("ODE_GeomTransformSetCleanup"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeGeomTransformSetCleanup)},
        {const_cast<char*>("ODE_GeomTransformSetGeom"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeGeomTransformSetGeom)},
        {const_cast<char*>("ODE_GeomTransformSetInfo"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeGeomTransformSetInfo)},
        {const_cast<char*>("ODE_GetAutoUpdate"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniOdeGetAutoUpdate)},
        {const_cast<char*>("ODE_GetCollisionFlags"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniOdeGetCollisionFlags)},
        {const_cast<char*>("ODE_GetCollisionNotifyFlags"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniOdeGetCollisionNotifyFlags)},
        {const_cast<char*>("ODE_GetCollisionResponse"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeGetCollisionResponse)},
        {const_cast<char*>("ODE_GetCollisionResponseParam"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeGetCollisionResponseParam)},
        {const_cast<char*>("ODE_GetStepSize"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniOdeGetStepSize)},
        {const_cast<char*>("ODE_GetWorldGravity"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniOdeGetWorldGravity)},
        {const_cast<char*>("ODE_HashSpaceCreate"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniOdeHashSpaceCreate)},
        {const_cast<char*>("ODE_HashSpaceSetLevels"), const_cast<char*>("(III)V"), reinterpret_cast<void*>(&JniOdeHashSpaceSetLevels)},
        {const_cast<char*>("ODE_JointAttach"), const_cast<char*>("(III)V"), reinterpret_cast<void*>(&JniOdeJointAttach)},
        {const_cast<char*>("ODE_JointCreateAMotor"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniOdeJointCreateAMotor)},
        {const_cast<char*>("ODE_JointCreateBall"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniOdeJointCreateBall)},
        {const_cast<char*>("ODE_JointCreateFixed"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniOdeJointCreateFixed)},
        {const_cast<char*>("ODE_JointCreateHinge"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniOdeJointCreateHinge)},
        {const_cast<char*>("ODE_JointCreateHinge2"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniOdeJointCreateHinge2)},
        {const_cast<char*>("ODE_JointCreateSlider"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniOdeJointCreateSlider)},
        {const_cast<char*>("ODE_JointCreateUniversal"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniOdeJointCreateUniversal)},
        {const_cast<char*>("ODE_JointDestroy"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeJointDestroy)},
        {const_cast<char*>("ODE_JointGetAMotorAngle"), const_cast<char*>("(II)F"), reinterpret_cast<void*>(&JniOdeJointGetAMotorAngle)},
        {const_cast<char*>("ODE_JointGetAMotorAngleRate"), const_cast<char*>("(II)F"), reinterpret_cast<void*>(&JniOdeJointGetAMotorAngleRate)},
        {const_cast<char*>("ODE_JointGetAMotorAxis"), const_cast<char*>("(II)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAMotorAxis)},
        {const_cast<char*>("ODE_JointGetAMotorAxisRel"), const_cast<char*>("(II)I"), reinterpret_cast<void*>(&JniOdeJointGetAMotorAxisRel)},
        {const_cast<char*>("ODE_JointGetAMotorMode"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeJointGetAMotorMode)},
        {const_cast<char*>("ODE_JointGetAMotorNumAxes"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeJointGetAMotorNumAxes)},
        {const_cast<char*>("ODE_JointGetAMotorParam"), const_cast<char*>("(II)F"), reinterpret_cast<void*>(&JniOdeJointGetParam)},
        {const_cast<char*>("ODE_JointGetBallAnchor"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAnchor)},
        {const_cast<char*>("ODE_JointGetBody"), const_cast<char*>("(II)I"), reinterpret_cast<void*>(&JniOdeJointGetBody)},
        {const_cast<char*>("ODE_JointGetHinge2Anchor"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAnchor)},
        {const_cast<char*>("ODE_JointGetHinge2Angle1"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeJointGetHingeAngle)},
        {const_cast<char*>("ODE_JointGetHinge2Angle1Rate"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeJointGetHingeAngleRate)},
        {const_cast<char*>("ODE_JointGetHinge2Angle2Rate"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeJointGetHinge2Angle2Rate)},
        {const_cast<char*>("ODE_JointGetHinge2Axis1"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAxis1)},
        {const_cast<char*>("ODE_JointGetHinge2Axis2"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAxis2)},
        {const_cast<char*>("ODE_JointGetHinge2Param"), const_cast<char*>("(II)F"), reinterpret_cast<void*>(&JniOdeJointGetParam)},
        {const_cast<char*>("ODE_JointGetHingeAnchor"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAnchor)},
        {const_cast<char*>("ODE_JointGetHingeAngle"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeJointGetHingeAngle)},
        {const_cast<char*>("ODE_JointGetHingeAngleRate"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeJointGetHingeAngleRate)},
        {const_cast<char*>("ODE_JointGetHingeAxis"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAxis1)},
        {const_cast<char*>("ODE_JointGetHingeParam"), const_cast<char*>("(II)F"), reinterpret_cast<void*>(&JniOdeJointGetParam)},
        {const_cast<char*>("ODE_JointGetID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniOdeJointGetID)},
        {const_cast<char*>("ODE_JointGetSliderAxis"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAxis1)},
        {const_cast<char*>("ODE_JointGetSliderParam"), const_cast<char*>("(II)F"), reinterpret_cast<void*>(&JniOdeJointGetParam)},
        {const_cast<char*>("ODE_JointGetSliderPosition"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeJointGetSliderPosition)},
        {const_cast<char*>("ODE_JointGetSliderPositionRate"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniOdeJointGetSliderPositionRate)},
        {const_cast<char*>("ODE_JointGetType"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeJointGetType)},
        {const_cast<char*>("ODE_JointGetUniversalAnchor"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAnchor)},
        {const_cast<char*>("ODE_JointGetUniversalAxis1"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAxis1)},
        {const_cast<char*>("ODE_JointGetUniversalAxis2"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniOdeJointGetAxis2)},
        {const_cast<char*>("ODE_JointGroupCreate"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniOdeJointGroupCreate)},
        {const_cast<char*>("ODE_JointGroupDestroy"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeJointGroupDestroy)},
        {const_cast<char*>("ODE_JointGroupEmpty"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeJointGroupEmpty)},
        {const_cast<char*>("ODE_JointGroupGetCollision"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniOdeJointGroupGetCollision)},
        {const_cast<char*>("ODE_JointGroupGetID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniOdeJointGroupGetID)},
        {const_cast<char*>("ODE_JointGroupGetId"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniOdeJointGroupGetID)},
        {const_cast<char*>("ODE_JointSetAMotorAngle"), const_cast<char*>("(IIF)V"), reinterpret_cast<void*>(&JniOdeJointSetAMotorAngle)},
        {const_cast<char*>("ODE_JointSetAMotorAxis"), const_cast<char*>("(IIILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAMotorAxis)},
        {const_cast<char*>("ODE_JointSetAMotorMode"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeJointSetAMotorMode)},
        {const_cast<char*>("ODE_JointSetAMotorNumAxes"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeJointSetAMotorNumAxes)},
        {const_cast<char*>("ODE_JointSetAMotorParam"), const_cast<char*>("(IIF)V"), reinterpret_cast<void*>(&JniOdeJointSetParam)},
        {const_cast<char*>("ODE_JointSetBallAnchor"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAnchor)},
        {const_cast<char*>("ODE_JointSetFixed"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeJointSetFixed)},
        {const_cast<char*>("ODE_JointSetHinge2Anchor"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAnchor)},
        {const_cast<char*>("ODE_JointSetHinge2Axis1"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAxis1)},
        {const_cast<char*>("ODE_JointSetHinge2Axis2"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAxis2)},
        {const_cast<char*>("ODE_JointSetHinge2Param"), const_cast<char*>("(IIF)V"), reinterpret_cast<void*>(&JniOdeJointSetParam)},
        {const_cast<char*>("ODE_JointSetHingeAnchor"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAnchor)},
        {const_cast<char*>("ODE_JointSetHingeAxis"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAxis1)},
        {const_cast<char*>("ODE_JointSetHingeParam"), const_cast<char*>("(IIF)V"), reinterpret_cast<void*>(&JniOdeJointSetParam)},
        {const_cast<char*>("ODE_JointSetSliderAxis"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAxis1)},
        {const_cast<char*>("ODE_JointSetSliderParam"), const_cast<char*>("(IIF)V"), reinterpret_cast<void*>(&JniOdeJointSetParam)},
        {const_cast<char*>("ODE_JointSetUniversalAnchor"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAnchor)},
        {const_cast<char*>("ODE_JointSetUniversalAxis1"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAxis1)},
        {const_cast<char*>("ODE_JointSetUniversalAxis2"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeJointSetAxis2)},
        {const_cast<char*>("ODE_MassSetBox"), const_cast<char*>("(IFLVector;)V"), reinterpret_cast<void*>(&JniOdeMassSetBox)},
        {const_cast<char*>("ODE_MassSetCappedCylinder"), const_cast<char*>("(IFIFF)V"), reinterpret_cast<void*>(&JniOdeMassSetCappedCylinder)},
        {const_cast<char*>("ODE_MassSetSphere"), const_cast<char*>("(IFF)V"), reinterpret_cast<void*>(&JniOdeMassSetSphere)},
        {const_cast<char*>("ODE_MassTranslate"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniOdeMassTranslate)},
        {const_cast<char*>("ODE_MeshElementSynchronizeWithBody"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeMeshElementSyncWithBody)},
        {const_cast<char*>("ODE_RenderGeom"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeRenderGeom)},
        {const_cast<char*>("ODE_RenderLine"), const_cast<char*>("(LVector;LVector;LVector;F)V"), reinterpret_cast<void*>(&JniOdeRenderLine)},
        {const_cast<char*>("ODE_RenderPoint"), const_cast<char*>("(LVector;LVector;F)V"), reinterpret_cast<void*>(&JniOdeRenderPoint)},
        {const_cast<char*>("ODE_SetAutoUpdate"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeSetAutoUpdate)},
        {const_cast<char*>("ODE_SetCollisionFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeSetCollisionFlags)},
        {const_cast<char*>("ODE_SetCollisionNotifyFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeSetCollisionNotifyFlags)},
        {const_cast<char*>("ODE_SetCollisionResponse"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeSetCollisionResponse)},
        {const_cast<char*>("ODE_SetCollisionResponseParam"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniOdeSetCollisionResponseParam)},
        {const_cast<char*>("ODE_SetControlMode"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeSetControlMode)},
        {const_cast<char*>("ODE_SetDefaultCollisionResponse"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniOdeSetDefaultCollisionResponse)},
        {const_cast<char*>("ODE_SetStepSize"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniOdeSetStepSize)},
        {const_cast<char*>("ODE_SetWorldGravity"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniOdeSetWorldGravity)},
        {const_cast<char*>("ODE_SimpleSpaceCreate"), const_cast<char*>("(Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniOdeSimpleSpaceCreate)},
        {const_cast<char*>("ODE_SpaceAdd"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeSpaceAdd)},
        {const_cast<char*>("ODE_SpaceDestroy"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniOdeSpaceDestroy)},
        {const_cast<char*>("ODE_SpaceGetCleanup"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeSpaceGetCleanup)},
        {const_cast<char*>("ODE_SpaceGetGeom"), const_cast<char*>("(II)I"), reinterpret_cast<void*>(&JniOdeSpaceGetGeom)},
        {const_cast<char*>("ODE_SpaceGetGlobal"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniOdeSpaceGetGlobal)},
        {const_cast<char*>("ODE_SpaceGetID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniOdeSpaceGetID)},
        {const_cast<char*>("ODE_SpaceGetNumGeoms"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniOdeSpaceGetNumGeoms)},
        {const_cast<char*>("ODE_SpaceQuery"), const_cast<char*>("(II)I"), reinterpret_cast<void*>(&JniOdeSpaceQuery)},
        {const_cast<char*>("ODE_SpaceRemove"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeSpaceRemove)},
        {const_cast<char*>("ODE_SpaceSetCleanup"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniOdeSpaceSetCleanup)},
        {const_cast<char*>("ODE_WorldGetCFM"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniOdeWorldGetCFM)},
        {const_cast<char*>("ODE_WorldGetERP"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniOdeWorldGetERP)},
        {const_cast<char*>("ODE_WorldSetCFM"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniOdeWorldSetCFM)},
        {const_cast<char*>("ODE_WorldSetERP"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniOdeWorldSetERP)},
        {const_cast<char*>("ODE_WorldUpdate"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniOdeWorldUpdate)},
    };

    const jint res = env->RegisterNatives(cls, kOdeMethods, static_cast<jint>(std::size(kOdeMethods)));
    if (res != JNI_OK || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
        outError = "JNI RegisterNatives('ControlObject' ODE) failed with code " + std::to_string(res);
        return false;
    }
    return true;
}

} // namespace chrome::jvm
