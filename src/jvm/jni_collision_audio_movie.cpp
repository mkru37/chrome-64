#include "jvm/jni_bridge.h"

#include "audio/audio_engine.h"
#include "core/diagnostics.h"
#include "level/movie_loader.h"
#include "scene/collision_world.h"
#include "scene/runtime_camera.h"
#include "script/game_settings.h"

#include <jni.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace chrome::jvm {

namespace {

std::string JStringToStd(JNIEnv* env, jstring jstr) {
    if (env == nullptr || jstr == nullptr) {
        return {};
    }
    const char* chars = env->GetStringUTFChars(jstr, nullptr);
    if (chars == nullptr) {
        return {};
    }
    std::string out(chars);
    env->ReleaseStringUTFChars(jstr, chars);
    return out;
}

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool RegisterClassNativesLocal(JNIEnv* env,
                               const char* className,
                               const JNINativeMethod* methods,
                               size_t count,
                               std::string& outError) {
    jclass cls = env->FindClass(className);
    if (cls == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
        outError = std::string("FindClass failed for ") + className;
        return false;
    }
    const jint rc = env->RegisterNatives(cls, methods, static_cast<jint>(count));
    env->DeleteLocalRef(cls);
    if (rc != JNI_OK || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionDescribe();
            env->ExceptionClear();
        }
        outError = std::string("RegisterNatives failed for ") + className;
        return false;
    }
    return true;
}

RuntimeModule* ResolveModuleForCall(RuntimeJniBridge* b, jobject thiz) {
    if (!b) return nullptr;
    if (thiz) {
        const uint32_t h = b->ReadThisIdFromJava(thiz);
        if (auto* obj = b->FindObject(h)) {
            if (auto* m = b->ResolveOwnerModule(obj)) {
                return m;
            }
        }
    }
    return b->FindModule(b->ActiveModuleHandle());
}

bool CheckJavaObjectMatchesClass(JNIEnv* env, jobject obj, const std::string& className, bool exactOnly) {
    if (!env || !obj || className.empty()) return false;
    std::string jniName = className;
    std::replace(jniName.begin(), jniName.end(), '.', '/');
    jclass targetCls = env->FindClass(jniName.c_str());
    if (!targetCls || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        return false;
    }
    bool match = false;
    if (exactOnly) {
        jclass objCls = env->GetObjectClass(obj);
        match = (objCls != nullptr && env->IsSameObject(objCls, targetCls) == JNI_TRUE);
        if (objCls) env->DeleteLocalRef(objCls);
    } else {
        match = (env->IsInstanceOf(obj, targetCls) == JNI_TRUE);
    }
    env->DeleteLocalRef(targetCls);
    return match;
}

jobjectArray BuildControlObjectArray(JNIEnv* env, RuntimeJniBridge* b, const std::vector<uint32_t>& handles) {
    jclass coCls = static_cast<jclass>(b->ControlObjectClassRef());
    if (!coCls) return nullptr;
    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(handles.size()), coCls, nullptr);
    if (!arr) return nullptr;
    for (size_t i = 0; i < handles.size(); ++i) {
        if (void* ref = b->GetJavaObjectRef(handles[i])) {
            env->SetObjectArrayElement(arr, static_cast<jsize>(i), static_cast<jobject>(ref));
        }
    }
    return arr;
}

// ============================================================================
// Pillar 3: Terrain, Raycasting (Collision) & Spatial Queries on GameObject
// SRC: JavaChromeEngine/Collision.java:1-94, ChromeEngine2.c:83005-83029 (RE-027)
// ============================================================================

jfloat JNICALL JniTerrainHeight(JNIEnv*, jobject thiz, jfloat x, jfloat z) {
    // SRC: RE-006/RE-007/RE-027 — bilinear sample on RuntimeTerrainSampler
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!mod || !mod->terrainSampler.IsValid()) return 0.0f;
    return mod->terrainSampler.SampleHeight(x, z);
}

jfloat JNICALL JniTerrainHeightNormal(JNIEnv*, jobject thiz, jfloat x, jfloat z, jobject outNormal) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!mod || !mod->terrainSampler.IsValid()) {
        if (b && outNormal) {
            const float up[3] = {0.0f, 1.0f, 0.0f};
            b->WriteJavaVector(outNormal, up);
        }
        return 0.0f;
    }
    const float h = mod->terrainSampler.SampleHeight(x, z);
    const auto n = mod->terrainSampler.SampleNormal(x, z);
    if (outNormal) {
        const float nv[3] = {n.x, n.y, n.z};
        b->WriteJavaVector(outNormal, nv);
    }
    return h;
}

jobject JNICALL JniGetTerrainSize(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!b) return nullptr;
    if (mod && mod->terrainSampler.IsValid()) {
        return static_cast<jobject>(b->CreateJavaVector(
            mod->terrainSampler.size_x, mod->terrainSampler.size_y, mod->terrainSampler.size_z));
    }
    return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
}

jboolean JNICALL JniAreTerrainFacesInExtents(JNIEnv*, jobject thiz, jobject minObj, jobject maxObj) {
    // SRC: ChromeEngine2.c:35693-35860 (FUN_10032c60 CTerrain::AreTerrainFacesInExtents: 3D Y height overlap test)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!b || !mod || !mod->terrainSampler.IsValid()) return JNI_FALSE;
    float mn[3]{}, mx[3]{};
    b->ReadJavaVector(minObj, mn);
    b->ReadJavaVector(maxObj, mx);
    const auto& ts = mod->terrainSampler;
    if (mx[0] < 0.0f || mn[0] > ts.size_x ||
        mx[2] < 0.0f || mn[2] > ts.size_z) {
        return JNI_FALSE;
    }
    const float cellX = ts.size_x / static_cast<float>(ts.width - 1u);
    const float cellZ = ts.size_z / static_cast<float>(ts.height - 1u);
    if (cellX <= 0.0f || cellZ <= 0.0f) return JNI_FALSE;

    const int32_t maxCx = static_cast<int32_t>(ts.width) - 2;
    const int32_t maxCz = static_cast<int32_t>(ts.height) - 2;
    const int32_t cx0 = std::clamp(static_cast<int32_t>(std::floor(mn[0] / cellX)), 0, maxCx);
    const int32_t cx1 = std::clamp(static_cast<int32_t>(std::floor(mx[0] / cellX)), 0, maxCx);
    const int32_t cz0 = std::clamp(static_cast<int32_t>(std::floor(mn[2] / cellZ)), 0, maxCz);
    const int32_t cz1 = std::clamp(static_cast<int32_t>(std::floor(mx[2] / cellZ)), 0, maxCz);

    for (int32_t cz = cz0; cz <= cz1; ++cz) {
        const size_t row0 = static_cast<size_t>(cz) * ts.width;
        const size_t row1 = static_cast<size_t>(cz + 1) * ts.width;
        for (int32_t cx = cx0; cx <= cx1; ++cx) {
            const float h00 = ts.heights[row0 + static_cast<size_t>(cx)] * ts.height_scale;
            const float h10 = ts.heights[row0 + static_cast<size_t>(cx + 1)] * ts.height_scale;
            const float h01 = ts.heights[row1 + static_cast<size_t>(cx)] * ts.height_scale;
            const float h11 = ts.heights[row1 + static_cast<size_t>(cx + 1)] * ts.height_scale;
            const float cellMinY = std::min({h00, h10, h01, h11});
            const float cellMaxY = std::max({h00, h10, h01, h11});
            if (cellMaxY >= mn[1] && cellMinY <= mx[1]) {
                return JNI_TRUE;
            }
        }
    }
    return JNI_FALSE;
}

jint JNICALL JniGetTerrainType(JNIEnv*, jobject thiz, jfloat x, jfloat z) {
    // SRC: ChromeEngine2.c:23523-23548 (FUN_1001ea40 CTerrainTypeMap::GetTerrainType: returns -1 when m_pData == nullptr),
    //      JavaChromeEngine/GameObject.java:4218-4235,
    //      JavaChromeGame/Vehicles/PhysicsVehicle.java:917-925 (0 == impassable, -1 == no map -> moveable)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!mod) return -1;
    if (mod->terrainTypeMap.IsValid()) {
        return mod->terrainTypeMap.GetTerrainType(x, z);
    }
    if (!mod->terrainSampler.IsValid() || mod->terrainTypeGrid.empty() ||
        mod->terrainTypeGridW <= 0 || mod->terrainTypeGridH <= 0 ||
        mod->terrainSampler.size_x <= 0.0f || mod->terrainSampler.size_z <= 0.0f) {
        return -1;
    }
    const int gx = std::clamp(static_cast<int>((x / mod->terrainSampler.size_x) * mod->terrainTypeGridW), 0, mod->terrainTypeGridW - 1);
    const int gz = std::clamp(static_cast<int>((z / mod->terrainSampler.size_z) * mod->terrainTypeGridH), 0, mod->terrainTypeGridH - 1);
    return mod->terrainTypeGrid[static_cast<size_t>(gz) * static_cast<size_t>(mod->terrainTypeGridW) + static_cast<size_t>(gx)];
}

jint JNICALL JniGetTerrainTypeSmooth(JNIEnv* env, jobject thiz, jfloat x, jfloat z, jint value) {
    // SRC: ChromeEngine2.c:23555-23618 (FUN_1001eb10 PCF 2x2 filter: returns -1 when m_pData == nullptr),
    //      JavaChromeEngine/GameObject.java:4218-4235
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!mod) return -1;
    if (mod->terrainTypeMap.IsValid()) {
        return mod->terrainTypeMap.GetTerrainTypeSmooth(x, z, value);
    }
    const jint t = JniGetTerrainType(env, thiz, x, z);
    if (t < 0) return -1;
    return (t == value) ? 1 : 0;
}

void JNICALL JniSetTerrainType(JNIEnv*, jobject thiz, jfloat x, jfloat z, jint typeVal) {
    // SRC: ChromeEngine2.c:23465-23488 (FUN_1001e980 CTerrainTypeMap::SetTerrainType),
    //      JavaChromeEngine/GameObject.java:4218-4235
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!mod) return;
    if (mod->terrainTypeMap.IsValid()) {
        mod->terrainTypeMap.SetTerrainType(x, z, typeVal);
        return;
    }
    if (!mod->terrainSampler.IsValid() || mod->terrainTypeGrid.empty() ||
        mod->terrainTypeGridW <= 0 || mod->terrainTypeGridH <= 0 ||
        mod->terrainSampler.size_x <= 0.0f || mod->terrainSampler.size_z <= 0.0f) {
        return;
    }
    const int gx = std::clamp(static_cast<int>((x / mod->terrainSampler.size_x) * mod->terrainTypeGridW), 0, mod->terrainTypeGridW - 1);
    const int gz = std::clamp(static_cast<int>((z / mod->terrainSampler.size_z) * mod->terrainTypeGridH), 0, mod->terrainTypeGridH - 1);
    mod->terrainTypeGrid[static_cast<size_t>(gz) * static_cast<size_t>(mod->terrainTypeGridW) + static_cast<size_t>(gx)] = typeVal;
}

jint JNICALL JniGetFacesTerrain(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!mod || !mod->terrainSampler.IsValid()) return 0;
    return static_cast<jint>((mod->terrainSampler.width - 1) * (mod->terrainSampler.height - 1) * 2);
}

void JNICALL JniTerrainSetQuality(JNIEnv*, jobject, jint) {}

jobject JNICALL JniTraceTerrain(JNIEnv*, jobject thiz, jobject startObj, jobject endObj) {
    // SRC: Collision.java:1-94 (Obstacle == null, ObstacleElement == -1 for terrain, RE-027),
    //      ChromeEngine2.c:89122 (FUN_100a9dc0 writes hit point back into vEnd),
    //      JavaChromeGame/Inventory/Objects/Weapons/WeaponBullet.java:53-60, 171
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!b || !mod || !mod->terrainSampler.IsValid()) return nullptr;

    float s[3]{}, e[3]{};
    b->ReadJavaVector(startObj, s);
    b->ReadJavaVector(endObj, e);
    chrome::scene::Vec3 hitPt{}, hitNorm{};
    float hitT = 0.0f;
    if (!mod->terrainSampler.TraceTerrain({s[0], s[1], s[2]}, {e[0], e[1], e[2]}, hitPt, hitNorm, hitT)) {
        return nullptr;
    }
    const float hitArr[3] = {hitPt.x, hitPt.y, hitPt.z};
    if (endObj) b->WriteJavaVector(endObj, hitArr);
    const float dx = e[0] - s[0], dy = e[1] - s[1], dz = e[2] - s[2];
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz) * hitT;
    const float normArr[3] = {hitNorm.x, hitNorm.y, hitNorm.z};
    return static_cast<jobject>(b->CreateJavaCollision(normArr, dist, 0u, -1, 0, 0));
}

bool IsElementTraceableByMeshTree(const chrome::level::Runtime3daElement& el) {
    // SRC: ChromeEngine2.c:26743-26761 (FUN_100237b0: elemFlags |= 0x0f only when type != 2 (Skinned)
    //      and (type != 3 (Dummy) || Portal) and name != "CollisionHull"),
    //      ChromeEngine2.c:31286-31289 (FUN_1002a760 returns Disk3daElement::type),
    //      ChromeEngine2.c:26310-26400 (FUN_10023170 CMesh::CreateTree builds tree from LOD 0 only)
    if (el.type == 2u) {
        return false; // Skinned elements (e.g. Skin_0..3) never get element collision flags
    }
    if (el.type == 3u && el.name.find("Portal") == std::string::npos) {
        return false; // Dummy/Helper elements are non-collidable unless Portal (bit 0x20)
    }
    if (el.name.size() >= 2u && el.name[el.name.size() - 2u] == '_') {
        const char d = el.name.back();
        if (d >= '1' && d <= '9') {
            return false; // Secondary LOD variants (_1.._9) are not separate CMesh tree elements
        }
    }
    std::string baseName = el.name;
    if (baseName.size() >= 2u && baseName[baseName.size() - 2u] == '_' && baseName.back() == '0') {
        baseName.resize(baseName.size() - 2u);
    }
    if (baseName.size() == 13u) {
        static constexpr char kHull[] = "collisionhull";
        bool isCollHull = true;
        for (size_t i = 0; i < 13u; ++i) {
            if (std::tolower(static_cast<unsigned char>(baseName[i])) != kHull[i]) {
                isCollHull = false;
                break;
            }
        }
        if (isCollHull) return false;
    }
    return true;
}

bool IsBipedMeshForTrace(const chrome::level::Runtime3daMesh& mesh) {
    // SRC: ChromeEngine2.c:26422-26423 (FUN_10023170 CMesh::CreateTree sets CMesh+0x14 / CMeshObject+0x338 = 1
    //      when any LOD0 element has Disk3daElement::type == 4 (Bone))
    for (const auto& el : mesh.elements) {
        if (el.name.size() >= 2u && el.name[el.name.size() - 2u] == '_') {
            const char d = el.name.back();
            if (d >= '1' && d <= '9') {
                continue; // Secondary LOD (_1.._9) skipped by CMesh::CreateTree
            }
        }
        if (el.type == 4u) {
            return true;
        }
    }
    return false;
}

int32_t ResolveBipedTraceHitElement(const chrome::level::Runtime3daMesh& mesh, int32_t hitElemIdx) {
    // SRC: Original/ChromeEngine2.dll:0x1007ab10 (CMeshObject::Trace vtable+0x98, not emitted in ChromeEngine2.c;
    //      case 3 _ELEMENT_BOX at 0x1007abc7-0x1007ac80: when this+0x338 isBiped != 0 and FUN_1002a760(elem) != 4,
    //      walks parent chain while node+0xdc == 1 (CElement, ChromeEngine2.c:26536) until type == 4 (Bone,
    //      ChromeEngine2.c:31286), else falls back to hitElemIdx)
    if (hitElemIdx < 0 || static_cast<size_t>(hitElemIdx) >= mesh.elements.size()) {
        return hitElemIdx;
    }
    if (mesh.elements[static_cast<size_t>(hitElemIdx)].type == 4u) {
        return hitElemIdx;
    }
    int32_t cur = mesh.elements[static_cast<size_t>(hitElemIdx)].parent_index;
    size_t steps = 0;
    while (cur >= 0 && static_cast<size_t>(cur) < mesh.elements.size() && steps < mesh.elements.size()) {
        if (mesh.elements[static_cast<size_t>(cur)].type == 4u) {
            return cur;
        }
        cur = mesh.elements[static_cast<size_t>(cur)].parent_index;
        ++steps;
    }
    return hitElemIdx;
}

bool RaycastElementBoxes(RuntimeJniBridge& b,
                         const RuntimeModule& mod,
                         const float s[3],
                         const float e[3],
                         uint32_t excludeId,
                         uint32_t reqMask,
                         float& inOutBestT,
                         uint32_t& outObjId,
                         int32_t& outElemId,
                         chrome::scene::Vec3& outHitPt,
                         chrome::scene::Vec3& outHitNorm) {
    // SRC: JavaChromeEngine/Enums/ECollTraceFlags.java:10-12 (_ELEMENT_BOX = 3: per-element bbox ray test returning elem ID),
    //      JavaChromeGame/NewAI/NewAI.java:407 (SetTraceCollType(ECollTraceFlags._ELEMENT_BOX)),
    //      ChromeEngine2.c:19301 (FUN_100105d0 iterates active grid objects with (flags & (req|9)) == (req|9))
    const float dir[3] = {e[0] - s[0], e[1] - s[1], e[2] - s[2]};
    const float rayLenSq = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];
    if (rayLenSq < 1e-8f) return false;
    const float invRayLenSq = 1.0f / rayLenSq;
    bool hitAny = false;

    for (uint32_t h : mod.controlObjectIds) {
        if (h == excludeId) continue;
        auto* mo = b.FindMeshObject(h);
        if (!mo || mo->deletedInEngine || !mo->activeOnModule) continue;
        if ((mo->flags & reqMask) != reqMask) continue;
        if (mo->traceCollType != 3) continue; // ECollTraceFlags._ELEMENT_BOX
        const auto* mesh = b.GetCached3da(mo->meshAssetId);
        if (!mesh || mesh->elements.empty()) continue;
        const bool isBiped = IsBipedMeshForTrace(*mesh);

        // Broad-phase sphere derived strictly from mesh element bounds and object scale (zero magic constants)
        float maxElemRadius = 0.0f;
        for (const auto& el : mesh->elements) {
            const float tx = el.has_rest_transform ? el.rest_matrix[12] : 0.0f;
            const float ty = el.has_rest_transform ? el.rest_matrix[13] : 0.0f;
            const float tz = el.has_rest_transform ? el.rest_matrix[14] : 0.0f;
            const float mx = std::max(std::fabs(el.bbox_min[0]), std::fabs(el.bbox_max[0])) + std::fabs(tx);
            const float my = std::max(std::fabs(el.bbox_min[1]), std::fabs(el.bbox_max[1])) + std::fabs(ty);
            const float mz = std::max(std::fabs(el.bbox_min[2]), std::fabs(el.bbox_max[2])) + std::fabs(tz);
            const float r = std::sqrt(mx * mx + my * my + mz * mz);
            if (r > maxElemRadius) maxElemRadius = r;
        }
        const float maxScale = std::max({std::fabs(mo->scale[0]), std::fabs(mo->scale[1]), std::fabs(mo->scale[2]), 1.0f});
        const float broadRadius = std::max(maxElemRadius * maxScale,
                                           std::max(mo->ellipsoid[0], mo->ellipsoid[1]));
        if (broadRadius > 0.0f) {
            const float cx = mo->worldPos[0] - s[0];
            const float cy = mo->worldPos[1] - s[1];
            const float cz = mo->worldPos[2] - s[2];
            const float projT = std::clamp((cx * dir[0] + cy * dir[1] + cz * dir[2]) * invRayLenSq, 0.0f, inOutBestT);
            const float dx = (s[0] + dir[0] * projT) - mo->worldPos[0];
            const float dy = (s[1] + dir[1] * projT) - mo->worldPos[1];
            const float dz = (s[2] + dir[2] * projT) - mo->worldPos[2];
            if (dx * dx + dy * dy + dz * dz > broadRadius * broadRadius) continue;
        }

        for (size_t ei = 0; ei < mesh->elements.size(); ++ei) {
            if (ei < mo->hiddenElements.size() && mo->hiddenElements[ei]) continue;
            if (ei < mo->elementCollisionEnabled.size() && !mo->elementCollisionEnabled[ei]) continue;
            const auto& el = mesh->elements[ei];
            if (!IsElementTraceableByMeshTree(el)) continue;
            const float sx = el.bbox_max[0] - el.bbox_min[0];
            const float sy = el.bbox_max[1] - el.bbox_min[1];
            const float sz = el.bbox_max[2] - el.bbox_min[2];
            if (sx < 1e-3f || sy < 1e-3f || sz < 1e-3f) continue;

            float m[16]{};
            if (!b.ComputeMeshElementWorldMatrix(*mo, static_cast<int32_t>(ei), m)) continue;

            // Invert orthogonal/scaled 3x3 + translation
            const float rLenSq = m[0] * m[0] + m[1] * m[1] + m[2] * m[2];
            const float uLenSq = m[4] * m[4] + m[5] * m[5] + m[6] * m[6];
            const float fLenSq = m[8] * m[8] + m[9] * m[9] + m[10] * m[10];
            if (rLenSq < 1e-8f || uLenSq < 1e-8f || fLenSq < 1e-8f) continue;
            const float invR = 1.0f / rLenSq, invU = 1.0f / uLenSq, invF = 1.0f / fLenSq;

            const float os[3] = {s[0] - m[12], s[1] - m[13], s[2] - m[14]};
            const float ls[3] = {
                (os[0] * m[0] + os[1] * m[1] + os[2] * m[2]) * invR,
                (os[0] * m[4] + os[1] * m[5] + os[2] * m[6]) * invU,
                (os[0] * m[8] + os[1] * m[9] + os[2] * m[10]) * invF
            };
            const float ld[3] = {
                (dir[0] * m[0] + dir[1] * m[1] + dir[2] * m[2]) * invR,
                (dir[0] * m[4] + dir[1] * m[5] + dir[2] * m[6]) * invU,
                (dir[0] * m[8] + dir[1] * m[9] + dir[2] * m[10]) * invF
            };

            // Slab Ray-AABB intersection against [el.bbox_min, el.bbox_max]
            float tMin = 0.0f;
            float tMax = inOutBestT;
            int hitAxis = -1;
            float hitSign = 1.0f;
            bool miss = false;
            for (int axis = 0; axis < 3; ++axis) {
                if (std::fabs(ld[axis]) < 1e-8f) {
                    if (ls[axis] < el.bbox_min[axis] || ls[axis] > el.bbox_max[axis]) {
                        miss = true;
                        break;
                    }
                } else {
                    const float invD = 1.0f / ld[axis];
                    float t0 = (el.bbox_min[axis] - ls[axis]) * invD;
                    float t1 = (el.bbox_max[axis] - ls[axis]) * invD;
                    float sign = -1.0f;
                    if (t0 > t1) {
                        std::swap(t0, t1);
                        sign = 1.0f;
                    }
                    if (t0 > tMin) {
                        tMin = t0;
                        hitAxis = axis;
                        hitSign = sign;
                    }
                    if (t1 < tMax) tMax = t1;
                    if (tMin > tMax) {
                        miss = true;
                        break;
                    }
                }
            }
            if (!miss && tMin >= 0.0f && tMin < inOutBestT) {
                inOutBestT = tMin;
                outObjId = h;
                outElemId = isBiped
                    ? ResolveBipedTraceHitElement(*mesh, static_cast<int32_t>(ei))
                    : static_cast<int32_t>(ei);
                outHitPt = {s[0] + dir[0] * tMin, s[1] + dir[1] * tMin, s[2] + dir[2] * tMin};
                float ln[3] = {0.0f, 0.0f, 0.0f};
                if (hitAxis >= 0) ln[hitAxis] = hitSign;
                else ln[1] = 1.0f;
                float wn[3] = {
                    m[0] * ln[0] + m[4] * ln[1] + m[8] * ln[2],
                    m[1] * ln[0] + m[5] * ln[1] + m[9] * ln[2],
                    m[2] * ln[0] + m[6] * ln[1] + m[10] * ln[2]
                };
                const float wnLen = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
                if (wnLen > 1e-6f) {
                    outHitNorm = {wn[0] / wnLen, wn[1] / wnLen, wn[2] / wnLen};
                } else {
                    outHitNorm = {0.0f, 1.0f, 0.0f};
                }
                hitAny = true;
            }
        }
    }
    return hitAny;
}

bool InvertAffineMat4(const float m[16], float outInv[16]) {
    // SRC: ChromeEngine2.c:30949-30958 (FUN_1002a0f0 -> FUN_102038d0 4x4 affine matrix inverse)
    const float a00 = m[0], a01 = m[4], a02 = m[8];
    const float a10 = m[1], a11 = m[5], a12 = m[9];
    const float a20 = m[2], a21 = m[6], a22 = m[10];

    const float c00 = a11 * a22 - a12 * a21;
    const float c01 = a12 * a20 - a10 * a22;
    const float c02 = a10 * a21 - a11 * a20;
    const float det = a00 * c00 + a01 * c01 + a02 * c02;
    if (std::fabs(det) < 1e-10f) {
        return false;
    }
    const float invDet = 1.0f / det;

    // Adjugate(A) / det stored column-major
    outInv[0]  = c00 * invDet;
    outInv[4]  = (a02 * a21 - a01 * a22) * invDet;
    outInv[8]  = (a01 * a12 - a02 * a11) * invDet;
    outInv[1]  = c01 * invDet;
    outInv[5]  = (a00 * a22 - a02 * a20) * invDet;
    outInv[9]  = (a02 * a10 - a00 * a12) * invDet;
    outInv[2]  = c02 * invDet;
    outInv[6]  = (a01 * a20 - a00 * a21) * invDet;
    outInv[10] = (a00 * a11 - a01 * a10) * invDet;

    const float tx = m[12], ty = m[13], tz = m[14];
    outInv[12] = -(outInv[0] * tx + outInv[4] * ty + outInv[8]  * tz);
    outInv[13] = -(outInv[1] * tx + outInv[5] * ty + outInv[9]  * tz);
    outInv[14] = -(outInv[2] * tx + outInv[6] * ty + outInv[10] * tz);
    outInv[3] = 0.0f;
    outInv[7] = 0.0f;
    outInv[11] = 0.0f;
    outInv[15] = 1.0f;
    return true;
}

bool RaycastAnimCollisionMeshes(RuntimeJniBridge& b,
                                const RuntimeModule& mod,
                                const float s[3],
                                const float e[3],
                                uint32_t excludeId,
                                uint32_t reqMask,
                                uint16_t ignoreFaceFlags,
                                float& inOutBestT,
                                uint32_t& outObjId,
                                int32_t& outElemId,
                                chrome::scene::Vec3& outHitPt,
                                chrome::scene::Vec3& outHitNorm,
                                int16_t* outSurfaceId = nullptr,
                                uint16_t* outSurfaceFlags = nullptr,
                                uint32_t excludeId2 = 0u) {
    // SRC: ChromeEngine2.c:27438-27750 (FUN_100252d0: animated element Disk3daCollisionMesh triangle raycast),
    //      ChromeEngine2.c:30918-30958 (FUN_1002a080 / FUN_1002a0f0: element world matrix & inverse),
    //      ChromeEngine2.c:19301 (FUN_100105d0: active grid objects with (flags & (req|9)) == (req|9))
    const float dir[3] = {e[0] - s[0], e[1] - s[1], e[2] - s[2]};
    const float rayLenSq = dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2];
    if (rayLenSq < 1e-8f) return false;
    const float invRayLenSq = 1.0f / rayLenSq;
    bool hitAny = false;

    for (uint32_t h : mod.controlObjectIds) {
        if (h == excludeId || (excludeId2 != 0u && h == excludeId2)) continue;
        auto* mo = b.FindMeshObject(h);
        if (!mo || mo->deletedInEngine || !mo->activeOnModule) continue;
        if ((mo->flags & reqMask) != reqMask) continue;
        // SRC: Original/ChromeEngine2.dll:0x1007AB49-0x1007AD7B (CMeshObject::Trace switch: only _HULL 5 calls FUN_100252d0)
        if (mo->traceCollType != 5) continue;
        const auto* mesh = b.GetCached3da(mo->meshAssetId);
        if (!mesh || mesh->collision.anim_meshes.empty()) continue;

        // Broad-phase sphere derived strictly from element bounds & animated collision vertices (zero magic constants)
        float maxRadius = 0.0f;
        for (const auto& el : mesh->elements) {
            const float tx = el.has_rest_transform ? el.rest_matrix[12] : 0.0f;
            const float ty = el.has_rest_transform ? el.rest_matrix[13] : 0.0f;
            const float tz = el.has_rest_transform ? el.rest_matrix[14] : 0.0f;
            const float mx = std::max(std::fabs(el.bbox_min[0]), std::fabs(el.bbox_max[0])) + std::fabs(tx);
            const float my = std::max(std::fabs(el.bbox_min[1]), std::fabs(el.bbox_max[1])) + std::fabs(ty);
            const float mz = std::max(std::fabs(el.bbox_min[2]), std::fabs(el.bbox_max[2])) + std::fabs(tz);
            const float r = std::sqrt(mx * mx + my * my + mz * mz);
            if (r > maxRadius) maxRadius = r;
        }
        for (const auto& am : mesh->collision.anim_meshes) {
            const size_t vCount = am.vertices.size() / 3u;
            float pivotDist = 0.0f;
            if (am.element_index < mesh->elements.size() && mesh->elements[am.element_index].has_rest_transform) {
                const auto& rm = mesh->elements[am.element_index].rest_matrix;
                pivotDist = std::sqrt(rm[12] * rm[12] + rm[13] * rm[13] + rm[14] * rm[14]);
            }
            for (size_t vi = 0; vi < vCount; ++vi) {
                const float vx = am.vertices[vi * 3u + 0u];
                const float vy = am.vertices[vi * 3u + 1u];
                const float vz = am.vertices[vi * 3u + 2u];
                const float r = std::sqrt(vx * vx + vy * vy + vz * vz) + pivotDist;
                if (r > maxRadius) maxRadius = r;
            }
        }
        const float maxScale = std::max({std::fabs(mo->scale[0]), std::fabs(mo->scale[1]), std::fabs(mo->scale[2]), 1.0f});
        const float broadRadius = maxRadius * maxScale;
        if (broadRadius > 0.0f) {
            const float cx = mo->worldPos[0] - s[0];
            const float cy = mo->worldPos[1] - s[1];
            const float cz = mo->worldPos[2] - s[2];
            const float projT = std::clamp((cx * dir[0] + cy * dir[1] + cz * dir[2]) * invRayLenSq, 0.0f, inOutBestT);
            const float dx = (s[0] + dir[0] * projT) - mo->worldPos[0];
            const float dy = (s[1] + dir[1] * projT) - mo->worldPos[1];
            const float dz = (s[2] + dir[2] * projT) - mo->worldPos[2];
            if (dx * dx + dy * dy + dz * dz > broadRadius * broadRadius) continue;
        }

        for (const auto& am : mesh->collision.anim_meshes) {
            const uint32_t ei = am.element_index;
            if (ei >= mesh->elements.size()) continue;
            // SRC: ChromeEngine2.c:27620 (((*(uint*)(elem + 0x210) & 3) == 3) -> visible & collision enabled)
            if (ei < mo->hiddenElements.size() && mo->hiddenElements[ei]) continue;
            if (ei < mo->elementCollisionEnabled.size() && !mo->elementCollisionEnabled[ei]) continue;

            const size_t vertCount = am.vertices.size() / 3u;
            const size_t faceCount = am.indices.size() / 3u;
            if (vertCount == 0u || faceCount == 0u) continue;

            float elemWorldMat[16]{};
            if (!b.ComputeMeshElementWorldMatrix(*mo, static_cast<int32_t>(ei), elemWorldMat)) continue;
            float invElemWorld[16]{};
            if (!InvertAffineMat4(elemWorldMat, invElemWorld)) continue;

            // Transform ray start & direction into animated element local space (SRC: ChromeEngine2.c:27625-27636)
            const float ls[3] = {
                invElemWorld[0] * s[0] + invElemWorld[4] * s[1] + invElemWorld[8]  * s[2] + invElemWorld[12],
                invElemWorld[1] * s[0] + invElemWorld[5] * s[1] + invElemWorld[9]  * s[2] + invElemWorld[13],
                invElemWorld[2] * s[0] + invElemWorld[6] * s[1] + invElemWorld[10] * s[2] + invElemWorld[14]
            };
            const float ld[3] = {
                invElemWorld[0] * dir[0] + invElemWorld[4] * dir[1] + invElemWorld[8]  * dir[2],
                invElemWorld[1] * dir[0] + invElemWorld[5] * dir[1] + invElemWorld[9]  * dir[2],
                invElemWorld[2] * dir[0] + invElemWorld[6] * dir[1] + invElemWorld[10] * dir[2]
            };

            for (size_t fi = 0; fi < faceCount; ++fi) {
                // SRC: ChromeEngine2.c:27662 ((*puStack_d0 & ignoreFaceFlags) == 0)
                if (ignoreFaceFlags != 0u && fi < am.mat_flags.size() &&
                    (am.mat_flags[fi] & ignoreFaceFlags) != 0u) {
                    continue;
                }
                const uint16_t i0 = am.indices[fi * 3u + 0u];
                const uint16_t i1 = am.indices[fi * 3u + 1u];
                const uint16_t i2 = am.indices[fi * 3u + 2u];
                if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) continue;

                const float* v0 = &am.vertices[static_cast<size_t>(i0) * 3u];
                const float* v1 = &am.vertices[static_cast<size_t>(i1) * 3u];
                const float* v2 = &am.vertices[static_cast<size_t>(i2) * 3u];

                // SRC: ChromeEngine2.c:27641-27706 (FUN_100252d0 Moller-Trumbore with det >= 0.0001)
                const float e1[3] = {v1[0] - v0[0], v1[1] - v0[1], v1[2] - v0[2]};
                const float e2[3] = {v2[0] - v0[0], v2[1] - v0[1], v2[2] - v0[2]};
                const float pvec[3] = {
                    ld[1] * e2[2] - ld[2] * e2[1],
                    ld[2] * e2[0] - ld[0] * e2[2],
                    ld[0] * e2[1] - ld[1] * e2[0]
                };
                const float det = e1[0] * pvec[0] + e1[1] * pvec[1] + e1[2] * pvec[2];
                if (det < 0.0001f) continue;

                const float tvec[3] = {ls[0] - v0[0], ls[1] - v0[1], ls[2] - v0[2]};
                const float u = tvec[0] * pvec[0] + tvec[1] * pvec[1] + tvec[2] * pvec[2];
                if (u < 0.0f || u > det) continue;

                const float qvec[3] = {
                    tvec[1] * e1[2] - tvec[2] * e1[1],
                    tvec[2] * e1[0] - tvec[0] * e1[2],
                    tvec[0] * e1[1] - tvec[1] * e1[0]
                };
                const float v = ld[0] * qvec[0] + ld[1] * qvec[1] + ld[2] * qvec[2];
                if (v < 0.0f || u + v > det) continue;

                const float t = (e2[0] * qvec[0] + e2[1] * qvec[1] + e2[2] * qvec[2]) / det;
                if (t >= 0.0f && t <= 1.0f && t < inOutBestT) {
                    inOutBestT = t;
                    outObjId = h;
                    outElemId = static_cast<int32_t>(ei);
                    outHitPt = {s[0] + dir[0] * t, s[1] + dir[1] * t, s[2] + dir[2] * t};
                    // Local normal = e1 x e2 transformed to world space by FUN_1002a080 (ChromeEngine2.c:27700-27742)
                    const float ln[3] = {
                        e1[1] * e2[2] - e1[2] * e2[1],
                        e1[2] * e2[0] - e1[0] * e2[2],
                        e1[0] * e2[1] - e1[1] * e2[0]
                    };
                    const float wn[3] = {
                        elemWorldMat[0] * ln[0] + elemWorldMat[4] * ln[1] + elemWorldMat[8]  * ln[2],
                        elemWorldMat[1] * ln[0] + elemWorldMat[5] * ln[1] + elemWorldMat[9]  * ln[2],
                        elemWorldMat[2] * ln[0] + elemWorldMat[6] * ln[1] + elemWorldMat[10] * ln[2]
                    };
                    const float wnLen = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
                    if (wnLen > 1e-6f) {
                        outHitNorm = {wn[0] / wnLen, wn[1] / wnLen, wn[2] / wnLen};
                    } else {
                        outHitNorm = {0.0f, 1.0f, 0.0f};
                    }
                    if (outSurfaceId) {
                        *outSurfaceId = (fi < am.mat_surface_ids.size()) ? am.mat_surface_ids[fi] : 0;
                    }
                    if (outSurfaceFlags) {
                        *outSurfaceFlags = (fi < am.mat_flags.size()) ? am.mat_flags[fi] : 0u;
                    }
                    hitAny = true;
                }
            }
        }
    }
    return hitAny;
}

// Raycast helper for ECollTraceFlags 1 (_COARSE_BOX), 2 (_COARSE_ELIPSOID), 4 (_ELEMENT_ELIPSOID), 6 (_EXTENTS)
// SRC: ChromeEngine2.c:210036-210645 (FUN_1019f280, FUN_1019fa50, FUN_101a0170, FUN_101a0440), ECollTraceFlags.java:1-50
bool RaycastTraceCollShapes(RuntimeJniBridge& b,
                            const RuntimeModule& mod,
                            const float s[3],
                            const float e[3],
                            uint32_t excludeId,
                            uint32_t reqMask,
                            float& inOutBestT,
                            uint32_t& outObjId,
                            int32_t& outElemId,
                            chrome::scene::Vec3& outHitPt,
                            chrome::scene::Vec3& outHitNorm) {
    const float dir[3] = {e[0] - s[0], e[1] - s[1], e[2] - s[2]};
    if (dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2] < 1e-8f) return false;
    bool hitAny = false;

    auto rayBoxTest = [](const float ls[3], const float ld[3], const float bmin[3], const float bmax[3],
                         float maxT, float& outT, float outN[3]) -> bool {
        float tmin = 0.0f;
        float tmax = maxT;
        int hitAxis = 1;
        float hitSign = 1.0f;
        for (int a = 0; a < 3; ++a) {
            if (std::fabs(ld[a]) < 1e-8f) {
                if (ls[a] < bmin[a] || ls[a] > bmax[a]) return false;
            } else {
                const float invD = 1.0f / ld[a];
                float t0 = (bmin[a] - ls[a]) * invD;
                float t1 = (bmax[a] - ls[a]) * invD;
                float sign = -1.0f;
                if (t0 > t1) { std::swap(t0, t1); sign = 1.0f; }
                if (t0 > tmin) { tmin = t0; hitAxis = a; hitSign = sign; }
                tmax = std::min(tmax, t1);
                if (tmax < tmin) return false;
            }
        }
        if (tmin < 0.0f || tmin >= maxT) return false;
        outT = tmin;
        outN[0] = (hitAxis == 0) ? hitSign : 0.0f;
        outN[1] = (hitAxis == 1) ? hitSign : 0.0f;
        outN[2] = (hitAxis == 2) ? hitSign : 0.0f;
        return true;
    };

    auto rayEllipsoidTest = [](const float ls[3], const float ld[3], const float center[3], const float rad[3],
                               float maxT, float& outT, float outN[3]) -> bool {
        if (rad[0] <= 1e-4f || rad[1] <= 1e-4f || rad[2] <= 1e-4f) return false;
        const float o[3] = {(ls[0] - center[0]) / rad[0], (ls[1] - center[1]) / rad[1], (ls[2] - center[2]) / rad[2]};
        const float d[3] = {ld[0] / rad[0], ld[1] / rad[1], ld[2] / rad[2]};
        const float A = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
        if (A < 1e-10f) return false;
        const float B = 2.0f * (o[0] * d[0] + o[1] * d[1] + o[2] * d[2]);
        const float C = o[0] * o[0] + o[1] * o[1] + o[2] * o[2] - 1.0f;
        const float disc = B * B - 4.0f * A * C;
        if (disc < 0.0f) return false;
        const float sq = std::sqrt(disc);
        float t = (-B - sq) / (2.0f * A);
        if (t < 0.0f) t = (-B + sq) / (2.0f * A);
        if (t < 0.0f || t >= maxT) return false;
        outT = t;
        const float hp[3] = {ls[0] + ld[0] * t - center[0], ls[1] + ld[1] * t - center[1], ls[2] + ld[2] * t - center[2]};
        outN[0] = hp[0] / (rad[0] * rad[0]);
        outN[1] = hp[1] / (rad[1] * rad[1]);
        outN[2] = hp[2] / (rad[2] * rad[2]);
        const float nl = std::sqrt(outN[0] * outN[0] + outN[1] * outN[1] + outN[2] * outN[2]);
        if (nl > 1e-6f) { outN[0] /= nl; outN[1] /= nl; outN[2] /= nl; }
        else { outN[0] = 0.0f; outN[1] = 1.0f; outN[2] = 0.0f; }
        return true;
    };

    for (uint32_t h : mod.controlObjectIds) {
        if (h == excludeId) continue;
        auto* mo = b.FindMeshObject(h);
        if (!mo || mo->deletedInEngine || !mo->activeOnModule) continue;
        if ((mo->flags & reqMask) != reqMask) continue;
        const int32_t tc = mo->traceCollType;
        if (tc != 1 && tc != 2 && tc != 4 && tc != 6) continue;

        if (tc == 1) {
            // _COARSE_BOX (1): CModelObject+0x2AC (CMeshObject+0x5D0) coarse local box in element[0] world space
            // SRC: Original/ChromeEngine2.dll:0x1007AB60-0x1007AB9B (mov eax,[ebp+0x328]; lea ecx,[ebp+0x5D0]; call 1019BBE0),
            //      ChromeEngine2.c:26743-26855 (FUN_100237b0), 210205-210275 (FUN_1019fa50)
            const auto* mesh = b.GetCached3da(mo->meshAssetId);
            if (!mesh || !mesh->has_coarse_box || mesh->elements.empty()) continue;
            float elem0WorldMat[16]{};
            if (!b.ComputeMeshElementWorldMatrix(*mo, 0, elem0WorldMat)) continue;
            float invElem0[16]{};
            if (!InvertAffineMat4(elem0WorldMat, invElem0)) continue;
            const float ls[3] = {
                invElem0[0] * s[0] + invElem0[4] * s[1] + invElem0[8]  * s[2] + invElem0[12],
                invElem0[1] * s[0] + invElem0[5] * s[1] + invElem0[9]  * s[2] + invElem0[13],
                invElem0[2] * s[0] + invElem0[6] * s[1] + invElem0[10] * s[2] + invElem0[14]
            };
            const float ld[3] = {
                invElem0[0] * dir[0] + invElem0[4] * dir[1] + invElem0[8]  * dir[2],
                invElem0[1] * dir[0] + invElem0[5] * dir[1] + invElem0[9]  * dir[2],
                invElem0[2] * dir[0] + invElem0[6] * dir[1] + invElem0[10] * dir[2]
            };
            float t = 0.0f, ln[3]{};
            if (rayBoxTest(ls, ld, mesh->coarse_box_min, mesh->coarse_box_max, inOutBestT, t, ln)) {
                inOutBestT = t;
                outObjId = h;
                outElemId = 0;
                outHitPt = {s[0] + dir[0] * t, s[1] + dir[1] * t, s[2] + dir[2] * t};
                float wn[3] = {
                    elem0WorldMat[0] * ln[0] + elem0WorldMat[4] * ln[1] + elem0WorldMat[8]  * ln[2],
                    elem0WorldMat[1] * ln[0] + elem0WorldMat[5] * ln[1] + elem0WorldMat[9]  * ln[2],
                    elem0WorldMat[2] * ln[0] + elem0WorldMat[6] * ln[1] + elem0WorldMat[10] * ln[2]
                };
                const float nl = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
                outHitNorm = (nl > 1e-6f) ? chrome::scene::Vec3{wn[0] / nl, wn[1] / nl, wn[2] / nl}
                                          : chrome::scene::Vec3{0.0f, 1.0f, 0.0f};
                hitAny = true;
            }
        } else if (tc == 2) {
            // _COARSE_ELIPSOID (2): CModelObject+0x2C4 (CMeshObject+0x5E8) ellipsoid inscribed in coarse box in element[0] world space
            // SRC: Original/ChromeEngine2.dll:0x1007ABA7-0x1007ABC5 (mov eax,[ebp+0x328]; lea ecx,[ebp+0x5E8]; call 1019C5D0),
            //      ChromeEngine2.c:26859 (FUN_101a0060), 210422-210439, 210557-210645 (FUN_101a0440)
            const auto* mesh = b.GetCached3da(mo->meshAssetId);
            if (!mesh || !mesh->has_coarse_box || mesh->elements.empty()) continue;
            const float rad[3] = {
                0.5f * (mesh->coarse_box_max[0] - mesh->coarse_box_min[0]),
                0.5f * (mesh->coarse_box_max[1] - mesh->coarse_box_min[1]),
                0.5f * (mesh->coarse_box_max[2] - mesh->coarse_box_min[2])
            };
            if (rad[0] <= 1e-4f || rad[1] <= 1e-4f || rad[2] <= 1e-4f) continue;
            const float center[3] = {
                0.5f * (mesh->coarse_box_min[0] + mesh->coarse_box_max[0]),
                0.5f * (mesh->coarse_box_min[1] + mesh->coarse_box_max[1]),
                0.5f * (mesh->coarse_box_min[2] + mesh->coarse_box_max[2])
            };
            float elem0WorldMat[16]{};
            if (!b.ComputeMeshElementWorldMatrix(*mo, 0, elem0WorldMat)) continue;
            float invElem0[16]{};
            if (!InvertAffineMat4(elem0WorldMat, invElem0)) continue;
            const float ls[3] = {
                invElem0[0] * s[0] + invElem0[4] * s[1] + invElem0[8]  * s[2] + invElem0[12],
                invElem0[1] * s[0] + invElem0[5] * s[1] + invElem0[9]  * s[2] + invElem0[13],
                invElem0[2] * s[0] + invElem0[6] * s[1] + invElem0[10] * s[2] + invElem0[14]
            };
            const float ld[3] = {
                invElem0[0] * dir[0] + invElem0[4] * dir[1] + invElem0[8]  * dir[2],
                invElem0[1] * dir[0] + invElem0[5] * dir[1] + invElem0[9]  * dir[2],
                invElem0[2] * dir[0] + invElem0[6] * dir[1] + invElem0[10] * dir[2]
            };
            float t = 0.0f, ln[3]{};
            if (rayEllipsoidTest(ls, ld, center, rad, inOutBestT, t, ln)) {
                inOutBestT = t;
                outObjId = h;
                outElemId = 0;
                outHitPt = {s[0] + dir[0] * t, s[1] + dir[1] * t, s[2] + dir[2] * t};
                float wn[3] = {
                    elem0WorldMat[0] * ln[0] + elem0WorldMat[4] * ln[1] + elem0WorldMat[8]  * ln[2],
                    elem0WorldMat[1] * ln[0] + elem0WorldMat[5] * ln[1] + elem0WorldMat[9]  * ln[2],
                    elem0WorldMat[2] * ln[0] + elem0WorldMat[6] * ln[1] + elem0WorldMat[10] * ln[2]
                };
                const float nl = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
                outHitNorm = (nl > 1e-6f) ? chrome::scene::Vec3{wn[0] / nl, wn[1] / nl, wn[2] / nl}
                                          : chrome::scene::Vec3{0.0f, 1.0f, 0.0f};
                hitAny = true;
            }
        } else if (tc == 6) {
            // _EXTENTS (6): CModelObject+0x270 (CMeshObject+0x594) extents box in object world space ([ebp+0x80])
            // SRC: Original/ChromeEngine2.dll:0x1007AD7E-0x1007AD9B (lea eax,[ebp+0x80]; lea ecx,[ebp+0x594]; jmp 1007AB79),
            //      ChromeEngine2.c:26869-26873, 27014-27050 (FUN_10024040), 210205-210275 (FUN_1019fa50)
            float bmin[3]{}, bmax[3]{};
            if (mo->hasCustomExtents) {
                std::memcpy(bmin, mo->customExtentsMin, sizeof(bmin));
                std::memcpy(bmax, mo->customExtentsMax, sizeof(bmax));
            } else if (const auto* mesh = b.GetCached3da(mo->meshAssetId); mesh && mesh->has_coarse_box) {
                std::memcpy(bmin, mesh->extents_box_min, sizeof(bmin));
                std::memcpy(bmax, mesh->extents_box_max, sizeof(bmax));
            } else {
                continue;
            }
            const float sx = (mo->scale[0] != 0.0f) ? mo->scale[0] : 1.0f;
            const float sy = (mo->scale[1] != 0.0f) ? mo->scale[1] : 1.0f;
            const float sz = (mo->scale[2] != 0.0f) ? mo->scale[2] : 1.0f;
            const float worldMat[16] = {
                mo->basisRight[0] * sx,   mo->basisRight[1] * sx,   mo->basisRight[2] * sx,   0.0f,
                mo->basisUp[0] * sy,      mo->basisUp[1] * sy,      mo->basisUp[2] * sy,      0.0f,
                mo->basisForward[0] * sz, mo->basisForward[1] * sz, mo->basisForward[2] * sz, 0.0f,
                mo->worldPos[0],          mo->worldPos[1],          mo->worldPos[2],          1.0f
            };
            float invWorld[16]{};
            if (!InvertAffineMat4(worldMat, invWorld)) continue;
            const float ls[3] = {
                invWorld[0] * s[0] + invWorld[4] * s[1] + invWorld[8]  * s[2] + invWorld[12],
                invWorld[1] * s[0] + invWorld[5] * s[1] + invWorld[9]  * s[2] + invWorld[13],
                invWorld[2] * s[0] + invWorld[6] * s[1] + invWorld[10] * s[2] + invWorld[14]
            };
            const float ld[3] = {
                invWorld[0] * dir[0] + invWorld[4] * dir[1] + invWorld[8]  * dir[2],
                invWorld[1] * dir[0] + invWorld[5] * dir[1] + invWorld[9]  * dir[2],
                invWorld[2] * dir[0] + invWorld[6] * dir[1] + invWorld[10] * dir[2]
            };
            float t = 0.0f, ln[3]{};
            if (rayBoxTest(ls, ld, bmin, bmax, inOutBestT, t, ln)) {
                inOutBestT = t;
                outObjId = h;
                outElemId = 0;
                outHitPt = {s[0] + dir[0] * t, s[1] + dir[1] * t, s[2] + dir[2] * t};
                float wn[3] = {
                    worldMat[0] * ln[0] + worldMat[4] * ln[1] + worldMat[8]  * ln[2],
                    worldMat[1] * ln[0] + worldMat[5] * ln[1] + worldMat[9]  * ln[2],
                    worldMat[2] * ln[0] + worldMat[6] * ln[1] + worldMat[10] * ln[2]
                };
                const float nl = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
                outHitNorm = (nl > 1e-6f) ? chrome::scene::Vec3{wn[0] / nl, wn[1] / nl, wn[2] / nl}
                                          : chrome::scene::Vec3{0.0f, 1.0f, 0.0f};
                hitAny = true;
            }
        } else if (tc == 4) {
            // _ELEMENT_ELIPSOID (4): per-element ellipsoid inscribed in element bbox (FUN_101a0440)
            const auto* mesh = b.GetCached3da(mo->meshAssetId);
            if (!mesh || mesh->elements.empty()) continue;
            for (size_t ei = 0; ei < mesh->elements.size(); ++ei) {
                if (ei < mo->hiddenElements.size() && mo->hiddenElements[ei]) continue;
                if (ei < mo->elementCollisionEnabled.size() && !mo->elementCollisionEnabled[ei]) continue;
                const auto& el = mesh->elements[ei];
                if (!IsElementTraceableByMeshTree(el)) continue;
                const float rad[3] = {
                    0.5f * (el.bbox_max[0] - el.bbox_min[0]),
                    0.5f * (el.bbox_max[1] - el.bbox_min[1]),
                    0.5f * (el.bbox_max[2] - el.bbox_min[2])
                };
                if (rad[0] <= 1e-4f || rad[1] <= 1e-4f || rad[2] <= 1e-4f) continue;
                const float center[3] = {
                    0.5f * (el.bbox_min[0] + el.bbox_max[0]),
                    0.5f * (el.bbox_min[1] + el.bbox_max[1]),
                    0.5f * (el.bbox_min[2] + el.bbox_max[2])
                };
                float elemWorldMat[16]{};
                if (!b.ComputeMeshElementWorldMatrix(*mo, static_cast<int32_t>(ei), elemWorldMat)) continue;
                float invElemWorld[16]{};
                if (!InvertAffineMat4(elemWorldMat, invElemWorld)) continue;
                const float ls[3] = {
                    invElemWorld[0] * s[0] + invElemWorld[4] * s[1] + invElemWorld[8]  * s[2] + invElemWorld[12],
                    invElemWorld[1] * s[0] + invElemWorld[5] * s[1] + invElemWorld[9]  * s[2] + invElemWorld[13],
                    invElemWorld[2] * s[0] + invElemWorld[6] * s[1] + invElemWorld[10] * s[2] + invElemWorld[14]
                };
                const float ld[3] = {
                    invElemWorld[0] * dir[0] + invElemWorld[4] * dir[1] + invElemWorld[8]  * dir[2],
                    invElemWorld[1] * dir[0] + invElemWorld[5] * dir[1] + invElemWorld[9]  * dir[2],
                    invElemWorld[2] * dir[0] + invElemWorld[6] * dir[1] + invElemWorld[10] * dir[2]
                };
                float t = 0.0f, ln[3]{};
                if (rayEllipsoidTest(ls, ld, center, rad, inOutBestT, t, ln)) {
                    inOutBestT = t;
                    outObjId = h;
                    outElemId = static_cast<int32_t>(ei);
                    outHitPt = {s[0] + dir[0] * t, s[1] + dir[1] * t, s[2] + dir[2] * t};
                    float wn[3] = {
                        elemWorldMat[0] * ln[0] + elemWorldMat[4] * ln[1] + elemWorldMat[8]  * ln[2],
                        elemWorldMat[1] * ln[0] + elemWorldMat[5] * ln[1] + elemWorldMat[9]  * ln[2],
                        elemWorldMat[2] * ln[0] + elemWorldMat[6] * ln[1] + elemWorldMat[10] * ln[2]
                    };
                    const float nl = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
                    outHitNorm = (nl > 1e-6f) ? chrome::scene::Vec3{wn[0] / nl, wn[1] / nl, wn[2] / nl}
                                              : chrome::scene::Vec3{0.0f, 1.0f, 0.0f};
                    hitAny = true;
                }
            }
        }
    }
    return hitAny;
}

jobject TraceObjectsInternal(RuntimeJniBridge* b,
                             RuntimeModule* mod,
                             jobject startObj,
                             jobject endObj,
                             jobject excludeObj,
                             uint32_t requiredFlags,
                             bool treesOnly,
                             jobject outExistingCollision,
                             uint16_t ignoreFaceFlags = chrome::scene::kSurfaceFlagNoBlockRay) {
    // SRC: ChromeEngine2.c:14655, 19301 (FUN_10009b30 checks active in grid & (flags & (requiredFlags | 9)) == (requiredFlags | 9)),
    //      ChromeEngine2.c:27438-28150 (FUN_100252d0: static octree + animated element collision meshes + SurfaceID/SurfaceFlag),
    //      ChromeEngine2.c:83211-83238 (FUN_100a9f00 fills Collision.nMaterial / nMaterialFlags),
    //      ChromeEngine2.c:89122 (FUN_100bd630), 89173 (FUN_100bd840 writes hit point back into vEnd via FUN_100a9dc0),
    //      JavaChromeEngine/Enums/EFaceFlags.java:1-21 (NO_BLOCK_RAY=1, SEE_THROUGH=4, SHOOT_THROUGH=8)
    if (!b || !mod) return nullptr;
    float s[3]{}, e[3]{};
    b->ReadJavaVector(startObj, s);
    b->ReadJavaVector(endObj, e);
    const uint32_t excludeId = excludeObj ? b->ReadThisIdFromJava(excludeObj) : 0u;
    const uint32_t reqMask = requiredFlags | 0x0009u; // EFlags._COLLISION (1) | EFlags._BLOCK_TRACE (8)

    chrome::scene::Vec3 hitPt{}, hitNorm{};
    float hitT = 1.0f;
    uint32_t hitObjId = 0;
    int32_t obstacleElem = treesOnly ? -1 : 0;
    int16_t hitSurfaceId = 0;
    uint16_t hitSurfaceFlags = 0;
    bool hasHit = false;

    // SRC: ChromeEngine2.c:19300-19335 (FUN_100105d0 TraceObjects pre-filters object flags inside candidate loop)
    const auto rayFilter = treesOnly
        ? chrome::scene::RaycastTargetFilter::TreesOnly
        : chrome::scene::RaycastTargetFilter::ObjectsOnly;
    std::function<bool(uint32_t)> objFilter = nullptr;
    if (!treesOnly) {
        objFilter = [&](uint32_t objId) -> bool {
            if (objId == 0u) return true; // static world map geometry without ControlObject
            const auto* co = b->FindControlObject(objId);
            if (!co || co->deletedInEngine || !co->activeOnModule) return false;
            if ((co->flags & reqMask) != reqMask) return false;
            // SRC: Original/ChromeEngine2.dll:0x1007AB49-0x1007AD7B (CMeshObject::Trace switch: only _HULL 5 traces octree)
            if (const auto* mo = b->FindMeshObject(objId); mo && mo->traceCollType != 5) {
                return false;
            }
            return true;
        };
    }

    if (!mod->collisionWorld.Empty() &&
        mod->collisionWorld.Raycast(
            {s[0], s[1], s[2]}, {e[0], e[1], e[2]},
            hitPt, hitNorm, hitT, &hitObjId, false, excludeId,
            ignoreFaceFlags, false, rayFilter, &hitSurfaceId, &hitSurfaceFlags, objFilter)) {
        hasHit = true;
    }

    // Animated element collision meshes (e.g. container lids, doors, gates) (SRC: ChromeEngine2.c:27606-27750 FUN_100252d0)
    if (!treesOnly) {
        uint32_t animObjId = 0;
        int32_t animElemIdx = 0;
        int16_t animSurfId = 0;
        uint16_t animSurfFlags = 0;
        chrome::scene::Vec3 animHitPt{}, animHitNorm{};
        if (RaycastAnimCollisionMeshes(*b, *mod, s, e, excludeId, reqMask, ignoreFaceFlags,
                                       hitT, animObjId, animElemIdx, animHitPt, animHitNorm,
                                       &animSurfId, &animSurfFlags)) {
            hasHit = true;
            hitObjId = animObjId;
            obstacleElem = animElemIdx;
            hitPt = animHitPt;
            hitNorm = animHitNorm;
            hitSurfaceId = animSurfId;
            hitSurfaceFlags = animSurfFlags;
        }
    }

    // Per-element animated bounding box trace for ECollTraceFlags._ELEMENT_BOX (3)
    if (!treesOnly) {
        uint32_t elemObjId = 0;
        int32_t elemIdx = 0;
        chrome::scene::Vec3 elemHitPt{}, elemHitNorm{};
        if (RaycastElementBoxes(*b, *mod, s, e, excludeId, reqMask,
                                hitT, elemObjId, elemIdx, elemHitPt, elemHitNorm)) {
            hasHit = true;
            hitObjId = elemObjId;
            obstacleElem = elemIdx;
            hitPt = elemHitPt;
            hitNorm = elemHitNorm;
            hitSurfaceId = 0;
            hitSurfaceFlags = 0;
        }
    }

    // Other ECollTraceFlags shapes (1=_COARSE_BOX, 2=_COARSE_ELIPSOID, 4=_ELEMENT_ELIPSOID, 6=_EXTENTS)
    if (!treesOnly) {
        uint32_t shapeObjId = 0;
        int32_t shapeElemIdx = 0;
        chrome::scene::Vec3 shapeHitPt{}, shapeHitNorm{};
        if (RaycastTraceCollShapes(*b, *mod, s, e, excludeId, reqMask,
                                   hitT, shapeObjId, shapeElemIdx, shapeHitPt, shapeHitNorm)) {
            hasHit = true;
            hitObjId = shapeObjId;
            obstacleElem = shapeElemIdx;
            hitPt = shapeHitPt;
            hitNorm = shapeHitNorm;
            hitSurfaceId = 0;
            hitSurfaceFlags = 0;
        }
    }

    if (!hasHit) {
        return nullptr;
    }

    // SRC: ChromeEngine2.c:89122, 89173 (FUN_100a9dc0 writes hit point back into vEnd)
    const float hitArr[3] = {hitPt.x, hitPt.y, hitPt.z};
    if (endObj) b->WriteJavaVector(endObj, hitArr);

    const float dx = e[0] - s[0], dy = e[1] - s[1], dz = e[2] - s[2];
    const float dist = std::sqrt(dx * dx + dy * dy + dz * dz) * hitT;
    const float normArr[3] = {hitNorm.x, hitNorm.y, hitNorm.z};
    const uint32_t obstacleHandle = (b->FindControlObject(hitObjId) != nullptr) ? hitObjId : 0u;

    if (outExistingCollision != nullptr) {
        b->WriteJavaCollision(outExistingCollision, normArr, dist, obstacleHandle, obstacleElem,
                              static_cast<int32_t>(hitSurfaceId), static_cast<int32_t>(hitSurfaceFlags));
        return outExistingCollision;
    }
    return static_cast<jobject>(b->CreateJavaCollision(normArr, dist, obstacleHandle, obstacleElem,
                                                       static_cast<int32_t>(hitSurfaceId),
                                                       static_cast<int32_t>(hitSurfaceFlags)));
}

jobject JNICALL JniTraceTrees(JNIEnv*, jobject thiz, jobject startObj, jobject endObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return TraceObjectsInternal(b, ResolveModuleForCall(b, thiz), startObj, endObj, nullptr, 0u, true, nullptr);
}

jboolean JNICALL JniRaytraceTree(JNIEnv*, jobject thiz, jint /*treeId*/, jobject startObj, jobject endObj, jobject collObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return TraceObjectsInternal(b, ResolveModuleForCall(b, thiz), startObj, endObj, nullptr, 0u, true, collObj) != nullptr
               ? JNI_TRUE
               : JNI_FALSE;
}

jobject JNICALL JniTraceObjects(JNIEnv*, jobject thiz, jobject startObj, jobject endObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return TraceObjectsInternal(b, ResolveModuleForCall(b, thiz), startObj, endObj, nullptr, 0u, false, nullptr);
}

jobject JNICALL JniTraceObjectsExclude(JNIEnv*, jobject thiz, jobject startObj, jobject endObj, jobject excludeObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return TraceObjectsInternal(b, ResolveModuleForCall(b, thiz), startObj, endObj, excludeObj, 0u, false, nullptr);
}

jobject JNICALL JniTraceObjectsWithFlags(JNIEnv*, jobject thiz, jobject startObj, jobject endObj, jint flags) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return TraceObjectsInternal(b, ResolveModuleForCall(b, thiz), startObj, endObj, nullptr, static_cast<uint32_t>(flags), false, nullptr);
}

jobject JNICALL JniTraceObjectsWithFlagsExclude(JNIEnv*, jobject thiz, jobject startObj, jobject endObj, jobject excludeObj, jint flags) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    return TraceObjectsInternal(b, ResolveModuleForCall(b, thiz), startObj, endObj, excludeObj, static_cast<uint32_t>(flags), false, nullptr);
}

jboolean JNICALL JniTraceObjectsWithFaceFlags1(JNIEnv*, jobject thiz, jobject collObj, jobject startObj, jobject endObj, jint flags, jint faceFlags) {
    // SRC: ChromeEngine2.c:89140-89178 (FUN_100bd840: passes exact faceFlags without forcing | 1)
    auto* b = RuntimeJniBridge::ActiveInstance();
    const uint16_t ignoreMask = static_cast<uint16_t>(faceFlags);
    return TraceObjectsInternal(b, ResolveModuleForCall(b, thiz), startObj, endObj, nullptr, static_cast<uint32_t>(flags), false, collObj, ignoreMask) != nullptr
               ? JNI_TRUE
               : JNI_FALSE;
}

jboolean JNICALL JniTraceObjectsWithFaceFlags2(JNIEnv*, jobject thiz, jobject collObj, jobject startObj, jobject endObj, jobject excludeObj, jint flags, jint faceFlags) {
    // SRC: ChromeEngine2.c:89140-89178 (FUN_100bd840: passes exact faceFlags without forcing | 1)
    auto* b = RuntimeJniBridge::ActiveInstance();
    const uint16_t ignoreMask = static_cast<uint16_t>(faceFlags);
    return TraceObjectsInternal(b, ResolveModuleForCall(b, thiz), startObj, endObj, excludeObj, static_cast<uint32_t>(flags), false, collObj, ignoreMask) != nullptr
               ? JNI_TRUE
               : JNI_FALSE;
}

// Spatial & Name Queries
jobjectArray JNICALL JniGetObjectsByName(JNIEnv* env, jobject thiz, jstring jname) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!b || !b->GameObjectClassRef()) return nullptr;
    const std::string needle = ToLowerAscii(JStringToStd(env, jname));
    std::vector<uint32_t> found;
    if (mod) {
        auto checkList = [&](const std::vector<uint32_t>& ids) {
            for (uint32_t h : ids) {
                if (auto* obj = b->FindObject(h); obj && !obj->deletedInEngine && ToLowerAscii(obj->name) == needle) {
                    found.push_back(h);
                }
            }
        };
        checkList(mod->controlObjectIds);
        checkList(mod->childObjectIds);
    }
    jclass goCls = static_cast<jclass>(b->GameObjectClassRef());
    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(found.size()), goCls, nullptr);
    for (size_t i = 0; i < found.size(); ++i) {
        if (void* ref = b->GetJavaObjectRef(found[i])) {
            env->SetObjectArrayElement(arr, static_cast<jsize>(i), static_cast<jobject>(ref));
        }
    }
    return arr;
}

jobject JNICALL JniGetObjectByNameStatic(JNIEnv* env, jclass, jstring jname) {
    // SRC: ChromeEngine2.c:77965 (CGame+0x790 loading module), JavaChromeGame/Chrome3DSceneModule.java:24-28
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return nullptr;
    const std::string needle = ToLowerAscii(JStringToStd(env, jname));

    auto searchModule = [&](RuntimeModule* mod) -> jobject {
        if (!mod || mod->deletedInEngine) return nullptr;
        for (uint32_t h : mod->controlObjectIds) {
            if (auto* obj = b->FindObject(h); obj && !obj->deletedInEngine && ToLowerAscii(obj->name) == needle) {
                return static_cast<jobject>(obj->javaGlobalRef);
            }
        }
        for (uint32_t h : mod->childObjectIds) {
            if (auto* obj = b->FindObject(h); obj && !obj->deletedInEngine && ToLowerAscii(obj->name) == needle) {
                return static_cast<jobject>(obj->javaGlobalRef);
            }
        }
        return nullptr;
    };

    // 1. Prefer module currently inside LoadModule/OnCreate (CGame+0x790)
    // SRC: ChromeEngine2.c:239779-239782 (CGame+0x688 loadingModuleHandle stays valid during FUN_1000f420)
    if (b->LoadingModuleHandle() != 0) {
        if (jobject hit = searchModule(b->FindModule(b->LoadingModuleHandle()))) {
            return hit;
        }
    }
    // 2. Active modules (newest first)
    const auto activeMods = b->ActiveModuleHandles();
    for (auto it = activeMods.rbegin(); it != activeMods.rend(); ++it) {
        if (jobject hit = searchModule(b->FindModule(*it))) {
            return hit;
        }
    }
    return nullptr;
}

jobjectArray QueryRadiusInternal(JNIEnv* env,
                                 RuntimeJniBridge* b,
                                 RuntimeModule* mod,
                                 const float center[3],
                                 float radius,
                                 uint32_t requiredFlags,
                                 const std::string& className,
                                 bool exactClass) {
    // SRC: ChromeEngine2.c:14609 (FUN_10009b30 spatial grid only holds activeOnModule objects), 88398, 88600 (FUN_100bb4a0)
    std::vector<uint32_t> found;
    if (b && mod) {
        const float r2 = radius * radius;
        for (uint32_t h : mod->controlObjectIds) {
            auto* co = b->FindControlObject(h);
            if (!co || co->deletedInEngine || !co->activeOnModule || !co->javaGlobalRef) continue;
            if (requiredFlags != 0 && (co->flags & requiredFlags) != requiredFlags) continue;
            const float dx = co->worldPos[0] - center[0];
            const float dy = co->worldPos[1] - center[1];
            const float dz = co->worldPos[2] - center[2];
            if (dx * dx + dy * dy + dz * dz > r2) continue;
            if (!className.empty() &&
                !CheckJavaObjectMatchesClass(env, static_cast<jobject>(co->javaGlobalRef), className, exactClass)) {
                continue;
            }
            found.push_back(h);
        }
    }
    return BuildControlObjectArray(env, b, found);
}

jobjectArray JNICALL JniGetObjectsInRadiusOfClass(JNIEnv* env, jobject thiz, jobject posObj, jfloat radius, jstring jcls) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    float c[3]{};
    if (b) b->ReadJavaVector(posObj, c);
    return QueryRadiusInternal(env, b, ResolveModuleForCall(b, thiz), c, radius, 0u, JStringToStd(env, jcls), true);
}

jobjectArray JNICALL JniGetObjectsInRadiusFromClassS(JNIEnv* env, jobject thiz, jobject posObj, jfloat radius, jstring jcls) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    float c[3]{};
    if (b) b->ReadJavaVector(posObj, c);
    return QueryRadiusInternal(env, b, ResolveModuleForCall(b, thiz), c, radius, 0u, JStringToStd(env, jcls), false);
}

jobjectArray JNICALL JniGetObjectsInRadiusFromClassI(JNIEnv* env, jobject thiz, jobject posObj, jfloat radius, jint typeId) {
    // SRC: ChromeEngine2.c:88398, 88600 (FUN_100bb4a0)
    auto* b = RuntimeJniBridge::ActiveInstance();
    float c[3]{};
    std::string clsName;
    if (b) {
        b->ReadJavaVector(posObj, c);
        if (const auto it = b->classIdToName_.find(typeId); it != b->classIdToName_.end()) {
            clsName = it->second;
        }
    }
    return QueryRadiusInternal(env, b, ResolveModuleForCall(b, thiz), c, radius, 0u, clsName, false);
}

jobjectArray JNICALL JniGetObjectsInRadiusOfFlagsFromClass(JNIEnv* env, jobject thiz, jobject posObj, jfloat radius, jint flags, jstring jcls) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    float c[3]{};
    if (b) b->ReadJavaVector(posObj, c);
    return QueryRadiusInternal(env, b, ResolveModuleForCall(b, thiz), c, radius, static_cast<uint32_t>(flags), JStringToStd(env, jcls), false);
}

jobjectArray JNICALL JniGetObjectsInExtents(JNIEnv* env, jobject thiz, jobject minObj, jobject maxObj) {
    // SRC: ChromeEngine2.dll:0x100B9566-0x100B95E1 (normalize min/max corners),
    //      0x100096F0-0x1000981A (FUN_100096f0 AABB overlap query), 0x100585B0-0x100587CF (CControlObject::GetWorldAABB)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    float mn[3]{}, mx[3]{};
    if (b) { b->ReadJavaVector(minObj, mn); b->ReadJavaVector(maxObj, mx); }
    for (int k = 0; k < 3; ++k) {
        if (mn[k] > mx[k]) std::swap(mn[k], mx[k]);
    }
    std::vector<uint32_t> found;
    if (b && mod) {
        for (uint32_t h : mod->controlObjectIds) {
            auto* co = b->FindControlObject(h);
            if (!co || co->deletedInEngine || !co->activeOnModule || !co->javaGlobalRef) continue;
            float oMin[3]{}, oMax[3]{};
            b->ComputeControlObjectWorldAabb(*co, oMin, oMax);
            if (oMin[0] <= mx[0] && oMax[0] >= mn[0] &&
                oMin[1] <= mx[1] && oMax[1] >= mn[1] &&
                oMin[2] <= mx[2] && oMax[2] >= mn[2]) {
                found.push_back(h);
            }
        }
    }
    return BuildControlObjectArray(env, b, found);
}

jobjectArray JNICALL JniGetObjectsInFrustum(JNIEnv* env, jobject thiz, jobject camObj, jfloat maxDist) {
    // SRC: ChromeEngine2.c:65317-65339 (camera 4:3 Hor+ FOV), 476956 (FUN_102a3220), JavaChromeEngine/GameObject.java
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    std::vector<uint32_t> found;
    if (b && mod) {
        RuntimeCamera* camObjPtr = camObj ? b->FindCamera(b->ReadThisIdFromJava(camObj)) : nullptr;
        if (!camObjPtr && mod->activeCameraHandle != 0u) {
            camObjPtr = b->FindCamera(mod->activeCameraHandle);
        }
        if (camObjPtr) {
            const chrome::scene::Vec3 cPos{camObjPtr->pos[0], camObjPtr->pos[1], camObjPtr->pos[2]};
            const chrome::scene::Vec3 cRight{camObjPtr->right[0], camObjPtr->right[1], camObjPtr->right[2]};
            const chrome::scene::Vec3 cUp{camObjPtr->up[0], camObjPtr->up[1], camObjPtr->up[2]};
            const chrome::scene::Vec3 cFwd{camObjPtr->forward[0], camObjPtr->forward[1], camObjPtr->forward[2]}; // RH Y-up looks along -cFwd
            const float nearP = std::max(camObjPtr->clipNear, 0.01f);
            const float farP = (maxDist > 0.0f) ? maxDist : std::max(camObjPtr->clipFar * std::max(camObjPtr->farZoom, 0.01f), nearP + 1.0f);
            constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
            const float tanHalfV = 0.75f * std::tan(std::clamp(camObjPtr->fovDeg, 1.0f, 175.0f) * 0.5f * kDegToRad);
            const auto& gs = b->GameState();
            const float aspect = (gs.screenWidth > 0 && gs.screenHeight > 0)
                                     ? (static_cast<float>(gs.screenWidth) / static_cast<float>(gs.screenHeight))
                                     : (4.0f / 3.0f);
            const float tanHalfH = tanHalfV * std::max(aspect, 0.1f);
            const float secH = std::sqrt(1.0f + tanHalfH * tanHalfH);
            const float secV = std::sqrt(1.0f + tanHalfV * tanHalfV);

            for (uint32_t h : mod->controlObjectIds) {
                auto* co = b->FindControlObject(h);
                if (!co || co->deletedInEngine || !co->activeOnModule || !co->javaGlobalRef) continue;
                float cx = co->worldPos[0];
                float cy = co->worldPos[1];
                float cz = co->worldPos[2];
                float radius = std::max(co->objectSize * 0.5f, 50.0f);
                const auto* mo = b->FindMeshObject(h);
                if (mo && mo->collisionInstanceId != 0u &&
                    mo->collisionInstanceId <= mod->collisionWorld.instances.size()) {
                    const auto& inst = mod->collisionWorld.instances[mo->collisionInstanceId - 1u];
                    cx = 0.5f * (inst.world_aabb_min.x + inst.world_aabb_max.x);
                    cy = 0.5f * (inst.world_aabb_min.y + inst.world_aabb_max.y);
                    cz = 0.5f * (inst.world_aabb_min.z + inst.world_aabb_max.z);
                    const float hx = 0.5f * (inst.world_aabb_max.x - inst.world_aabb_min.x);
                    const float hy = 0.5f * (inst.world_aabb_max.y - inst.world_aabb_min.y);
                    const float hz = 0.5f * (inst.world_aabb_max.z - inst.world_aabb_min.z);
                    radius = std::sqrt(hx * hx + hy * hy + hz * hz);
                } else if (mo && mo->ellipsoid[0] > 0.0f && mo->ellipsoid[1] > 0.0f) {
                    cy += mo->ellipsoid[2];
                    radius = std::max(mo->ellipsoid[0], mo->ellipsoid[1] * 0.5f);
                }
                const chrome::scene::Vec3 rel{cx - cPos.x, cy - cPos.y, cz - cPos.z};
                const float d = -chrome::scene::Vec3Dot(rel, cFwd);
                if (d + radius < nearP || d - radius > farP) continue;
                const float xv = chrome::scene::Vec3Dot(rel, cRight);
                if (std::fabs(xv) > d * tanHalfH + radius * secH) continue;
                const float yv = chrome::scene::Vec3Dot(rel, cUp);
                if (std::fabs(yv) > d * tanHalfV + radius * secV) continue;
                found.push_back(h);
            }
        }
    }
    return BuildControlObjectArray(env, b, found);
}

jint JNICALL JniGetNearestObjectsInRadius(JNIEnv* env, jobject thiz, jobject posObj, jfloat radius, jobjectArray outArr, jint maxCount, jobject excludeObj) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!b || !mod || !outArr || maxCount <= 0) return 0;
    float c[3]{};
    b->ReadJavaVector(posObj, c);
    const uint32_t excludeH = excludeObj ? b->ReadThisIdFromJava(excludeObj) : 0u;
    const float r2 = radius * radius;

    std::vector<std::pair<float, uint32_t>> hits;
    for (uint32_t h : mod->controlObjectIds) {
        if (h == excludeH) continue;
        auto* co = b->FindControlObject(h);
        if (!co || co->deletedInEngine || !co->javaGlobalRef) continue;
        const float dx = co->worldPos[0] - c[0];
        const float dy = co->worldPos[1] - c[1];
        const float dz = co->worldPos[2] - c[2];
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= r2) hits.emplace_back(d2, h);
    }
    std::sort(hits.begin(), hits.end());
    const jsize arrLen = env->GetArrayLength(outArr);
    const int count = std::min({static_cast<int>(hits.size()), static_cast<int>(maxCount), static_cast<int>(arrLen)});
    for (int i = 0; i < count; ++i) {
        env->SetObjectArrayElement(outArr, i, static_cast<jobject>(b->GetJavaObjectRef(hits[static_cast<size_t>(i)].second)));
    }
    return count;
}

jint JNICALL JniGetNearestTreesInRadius(JNIEnv*, jobject, jobject, jfloat, jintArray, jint) {
    return 0;
}

jobject JNICALL JniGetOnScreenVector(JNIEnv*, jobject, jobject camObj, jint sx, jint sy) {
    // SRC: RE-027 §4.3 — unproject screen pixel (sx, sy) through RuntimeCamera into world ray direction
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return nullptr;
    auto* cam = camObj ? b->FindCamera(b->ReadThisIdFromJava(camObj)) : nullptr;
    if (!cam) return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, -1.0f));
    const auto& gs = b->GameState();
    const float sw = static_cast<float>(std::max(1, gs.screenWidth));
    const float sh = static_cast<float>(std::max(1, gs.screenHeight));
    const float ndcX = (2.0f * (static_cast<float>(sx) + 0.5f) / sw) - 1.0f;
    const float ndcY = 1.0f - (2.0f * (static_cast<float>(sy) + 0.5f) / sh);
    // SRC: ChromeEngine2.c:476956-476969 (FUN_102a3220), 65317-65339 (FUN_1009056a -> FUN_1009068f perspective FUN_102174e0),
    //      JavaChromeGame/CameraPlayer.java:2585-2590 (SetZoomDo already scales fovDeg via SetFOV; perspective ignores farZoom)
    // Unproject from 4:3 virtual UI space matching the centered 4:3 HUD rect on Hor+ 3D viewports
    const float tanHalf = 0.75f * std::tan(std::clamp(cam->fovDeg, 0.1f, 175.0f) * 0.5f * (3.14159265358979323846f / 180.0f));
    constexpr float kUiReferenceAspect = 4.0f / 3.0f;
    const float vx = ndcX * kUiReferenceAspect * tanHalf;
    const float vy = ndcY * tanHalf;
    const float vz = -1.0f; // camera looks along -forward
    float dir[3] = {
        cam->right[0] * vx + cam->up[0] * vy + cam->forward[0] * vz,
        cam->right[1] * vx + cam->up[1] * vy + cam->forward[1] * vz,
        cam->right[2] * vx + cam->up[2] * vy + cam->forward[2] * vz,
    };
    const float len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
    if (len > 1e-6f) { dir[0] /= len; dir[1] /= len; dir[2] /= len; }
    return static_cast<jobject>(b->CreateJavaVector(dir[0], dir[1], dir[2]));
}

void JNICALL JniTerrainBlocksMove(JNIEnv*, jobject, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->terrainBlocksMove_ = (v == JNI_TRUE);
}

void JNICALL JniObjectsBlockMove(JNIEnv*, jobject, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->objectsBlockMove_ = (v == JNI_TRUE);
}

void JNICALL JniTreesBlockMove(JNIEnv*, jobject, jboolean v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) b->treesBlockMove_ = (v == JNI_TRUE);
}

jfloat JNICALL JniGetObjectsVisRangeBlend(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:63326-63335 (FUN_100807c0), 60416-60417 (default 10000.0f)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return 10000.0f;
    RuntimeModule* mod = b->FindModule(b->ActiveModuleHandle());
    if (!mod && thiz) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            mod = b->ResolveOwnerModule(obj);
        }
    }
    return mod ? mod->objectsVisRangeBlend : 10000.0f;
}

jfloat JNICALL JniGetObjectsVisRangeFade(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:63326-63335 (FUN_100807c0), 60416-60417 (default 10000.0f)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return 10000.0f;
    RuntimeModule* mod = b->FindModule(b->ActiveModuleHandle());
    if (!mod && thiz) {
        if (auto* obj = b->FindObject(b->ReadThisIdFromJava(thiz))) {
            mod = b->ResolveOwnerModule(obj);
        }
    }
    return mod ? mod->objectsVisRangeFade : 10000.0f;
}

// ============================================================================
// Pillar 3b: ControlObject Core Collision/Physics/Damage/Audio Upgrades
// SRC: code.pak (ControlObject.class), RE-027 §4.3 & §4.4
// ============================================================================

jboolean CheckTraceInternal(jobject thiz, jobject targetObj, jobject vecSelf, jobject vecTarget, bool absoluteWorld) {
    // SRC: ChromeEngine2.c:19046-19125 (FUN_10010270 CheckTrace: clamp to target, then terrain, objects flags&9 + anim_meshes, trees),
    //      JavaChromeEngine/ControlObject.java:600-604 (CheckTrace uses offsets; CheckTraceAbsolute uses world positions)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz || !targetObj) return JNI_FALSE;
    auto* self = b->FindControlObject(b->ReadThisIdFromJava(thiz));
    auto* tgt = b->FindControlObject(b->ReadThisIdFromJava(targetObj));
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!self || !tgt || !mod) return JNI_FALSE;
    chrome::scene::Vec3 s{self->worldPos[0], self->worldPos[1], self->worldPos[2]};
    chrome::scene::Vec3 e{tgt->worldPos[0], tgt->worldPos[1], tgt->worldPos[2]};
    if (vecSelf) {
        float v1[3] = {0, 0, 0};
        b->ReadJavaVector(vecSelf, v1);
        if (absoluteWorld) {
            s = chrome::scene::Vec3{v1[0], v1[1], v1[2]};
        } else {
            s.x += v1[0]; s.y += v1[1]; s.z += v1[2];
        }
    }
    if (vecTarget) {
        float v2[3] = {0, 0, 0};
        b->ReadJavaVector(vecTarget, v2);
        if (absoluteWorld) {
            e = chrome::scene::Vec3{v2[0], v2[1], v2[2]};
        } else {
            e.x += v2[0]; e.y += v2[1]; e.z += v2[2];
        }
    }
    chrome::scene::Vec3 hp{}, hn{};
    float ht = 1.0f;
    uint32_t hitObj = 0;

    // 1. Clamp ray end to target surface if ray hits target itself
    if (!mod->collisionWorld.Empty()) {
        const uint32_t tgtH = tgt->handleId;
        if (mod->collisionWorld.Raycast(s, e, hp, hn, ht, &hitObj, false, self->handleId,
                                        chrome::scene::kSurfaceFlagNoBlockRay, false,
                                        chrome::scene::RaycastTargetFilter::ObjectsOnly,
                                        nullptr, nullptr,
                                        [tgtH](uint32_t oid) { return oid == tgtH; })) {
            e = hp;
        }
    }

    // 2. Terrain obstruction check
    if (mod->terrainSampler.IsValid() && mod->terrainSampler.TraceTerrain(s, e, hp, hn, ht)) {
        return JNI_FALSE;
    }

    // 3. Objects with flags & 9 (_COLLISION | _BLOCK_TRACE), excluding self and target (octree + anim_meshes)
    const uint32_t selfH = self->handleId;
    const uint32_t tgtH = tgt->handleId;
    if (!mod->collisionWorld.Empty()) {
        if (mod->collisionWorld.Raycast(s, e, hp, hn, ht, &hitObj, false, selfH,
                                        chrome::scene::kSurfaceFlagNoBlockRay, false,
                                        chrome::scene::RaycastTargetFilter::ObjectsOnly,
                                        nullptr, nullptr,
                                        [b, tgtH](uint32_t oid) {
                                            if (oid == tgtH) return false;
                                            if (oid == 0u) return true;
                                            const auto* co = b->FindControlObject(oid);
                                            return co && !co->deletedInEngine && co->activeOnModule && ((co->flags & 0x0009u) == 0x0009u);
                                        })) {
            return JNI_FALSE;
        }
    }
    {
        const float sa[3] = {s.x, s.y, s.z};
        const float ea[3] = {e.x, e.y, e.z};
        float bestT = 1.0f;
        uint32_t animObj = 0;
        int32_t animElem = 0;
        if (RaycastAnimCollisionMeshes(*b, *mod, sa, ea, selfH, 0x0009u, chrome::scene::kSurfaceFlagNoBlockRay,
                                       bestT, animObj, animElem, hp, hn, nullptr, nullptr, tgtH)) {
            return JNI_FALSE;
        }
    }

    // 4. Trees (CTrees) obstruction check
    if (!mod->collisionWorld.Empty() &&
        mod->collisionWorld.Raycast(s, e, hp, hn, ht, &hitObj, false, 0u,
                                    chrome::scene::kSurfaceFlagNoBlockRay, false,
                                    chrome::scene::RaycastTargetFilter::TreesOnly)) {
        return JNI_FALSE;
    }
    return JNI_TRUE;
}

jboolean JNICALL JniCoCheckTrace(JNIEnv*, jobject thiz, jobject targetObj, jobject offsetSelf, jobject offsetTarget) {
    // SRC: ChromeEngine2.c:19046-19125 (FUN_10010270), JavaChromeEngine/ControlObject.java:600
    return CheckTraceInternal(thiz, targetObj, offsetSelf, offsetTarget, false);
}

jboolean JNICALL JniCoCheckTraceAbsolute(JNIEnv*, jobject thiz, jobject targetObj, jobject posSelf, jobject posTarget) {
    // SRC: ChromeEngine2.c:19046-19125 (FUN_10010270), JavaChromeEngine/ControlObject.java:602-604
    return CheckTraceInternal(thiz, targetObj, posSelf, posTarget, true);
}

void JNICALL JniCoUpdatePhysics(JNIEnv* env, jobject thiz, jfloat dt) {
    // SRC: ChromeEngine2.dll:0x1000E1A6-0x1000E1CA, ChromeEngine2.c:17883-17888, 112389-115410
    // StepControlObjectPhysics already invokes OnPhysicsUpdate(now, dt) via post_physics_cb.
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz || !env) return;
    auto* co = b->FindControlObject(b->ReadThisIdFromJava(thiz));
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!co || co->deletedInEngine || !mod) return;
    const float now = b->GetObjectTime(co->handleId);
    co->physicsLastUpdateTime = now;

    if (co->physicsActive || (co->flags & 524288u) != 0) {
        b->StepControlObjectPhysics(*mod, *co, dt, now);
    }
}

void JNICALL JniCoTakeDamage7(JNIEnv* env, jobject thiz, jfloat dmg, jfloat armorDmg, jobject attacker, jobject pos, jobject dir, jint dmgType, jint elemId) {
    // SRC: code.pak (OnTakeDamage(FFLGameObject;LVector;LVector;II)V, RE-027)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz || !env) return;
    auto* co = b->FindControlObject(b->ReadThisIdFromJava(thiz));
    if (!co || co->deletedInEngine) return;
    auto callOnObj = [&](jobject target) -> bool {
        if (!target) return false;
        jclass cls = env->GetObjectClass(target);
        jmethodID mid = cls ? env->GetMethodID(cls, "OnTakeDamage", "(FFLGameObject;LVector;LVector;II)V") : nullptr;
        if (cls) env->DeleteLocalRef(cls);
        if (env->ExceptionCheck() == JNI_TRUE) { env->ExceptionClear(); mid = nullptr; }
        if (!mid) return false;
        env->CallVoidMethod(target, mid, dmg, armorDmg, attacker, pos, dir, dmgType, elemId);
        if (env->ExceptionCheck() == JNI_TRUE) b->RecordException("OnTakeDamage");
        return true;
    };
    if (co->currentStateGlobalRef && callOnObj(static_cast<jobject>(co->currentStateGlobalRef))) return;
    callOnObj(static_cast<jobject>(co->javaGlobalRef));
}

void JNICALL JniCoTakeDamage6(JNIEnv* env, jobject thiz, jfloat dmg, jfloat armorDmg, jobject attacker, jobject pos, jobject dir, jint dmgType) {
    JniCoTakeDamage7(env, thiz, dmg, armorDmg, attacker, pos, dir, dmgType, -1);
}

// ControlObject 3D attached sound (SRC: ChromeEngine2.c:57475-57575 FUN_1005fe50/ff30,
// Original/ChromeEngine2.dll:0x1005d410-0x1005d6a0, 0x101c0600-0x101c06e6)
jint JNICALL JniCoAttachSound3(JNIEnv* env, jobject thiz, jstring jname, jfloat minDist, jfloat maxDist) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return 0;
    auto* co = b->FindControlObject(b->ReadThisIdFromJava(thiz));
    if (!co) return 0;
    auto inst = std::make_unique<RuntimeSoundInstance>();
    inst->ownerObjectHandle = co->handleId;
    inst->ownerModuleHandle = co->ownerModuleHandle;
    inst->soundName = JStringToStd(env, jname);
    // Pass negative ranges through so RuntimeAudioEngine resolves sounds.ini templates before defaults
    // SRC: Original/ChromeEngine2.dll:0x101c0600-0x101c06e6 (CSoundMixerDS3D::CreateSoundInstance)
    inst->minDist = minDist;
    inst->maxDist = maxDist;
    inst->loop = true;
    if (auto* ae = b->AudioEngine()) {
        inst->audioEngineVoiceId = ae->AttachSound3D(inst->soundName, co->worldPos, true, 1.0f, minDist, maxDist);
        if (inst->audioEngineVoiceId <= 0) {
            return 0;
        }
    }
    return static_cast<jint>(b->RegisterSoundInstance(std::move(inst)));
}

jint JNICALL JniCoAttachSound1(JNIEnv* env, jobject thiz, jstring jname) {
    return JniCoAttachSound3(env, thiz, jname, -1.0f, -1.0f);
}

void JNICALL JniCoAttachOneShot3(JNIEnv* env, jobject thiz, jstring jname, jfloat minDist, jfloat maxDist) {
    // SRC: ChromeEngine2.c:57523-57575 (FUN_1005ff30: managed non-looping attached sound without 0x80000000),
    //      JavaChromeEngine/ControlObject.java:806-812
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return;
    auto* co = b->FindControlObject(b->ReadThisIdFromJava(thiz));
    if (!co) return;
    if (auto* ae = b->AudioEngine()) {
        const std::string name = JStringToStd(env, jname);
        const int32_t voiceId = ae->AttachSound3D(name, co->worldPos, false, 1.0f, minDist, maxDist, false);
        if (voiceId > 0) {
            auto inst = std::make_unique<RuntimeSoundInstance>();
            inst->ownerObjectHandle = co->handleId;
            inst->ownerModuleHandle = co->ownerModuleHandle;
            inst->audioEngineVoiceId = voiceId;
            inst->soundName = name;
            inst->minDist = minDist;
            inst->maxDist = maxDist;
            inst->loop = false;
            (void)b->RegisterSoundInstance(std::move(inst));
        }
    }
}

void JNICALL JniCoAttachOneShot2(JNIEnv* env, jobject thiz, jstring jname, jfloat vol) {
    // SRC: ChromeEngine2.c:57475-57521 (FUN_1005fe50: managed non-looping attached sound without 0x80000000),
    //      Original/ChromeEngine2.dll:0x1005d5a0-0x1005d62b
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return;
    auto* co = b->FindControlObject(b->ReadThisIdFromJava(thiz));
    if (!co) return;
    if (auto* ae = b->AudioEngine()) {
        const std::string name = JStringToStd(env, jname);
        const int32_t voiceId = ae->AttachSound3D(name, co->worldPos, false, vol, -1.0f, -1.0f, false);
        if (voiceId > 0) {
            auto inst = std::make_unique<RuntimeSoundInstance>();
            inst->ownerObjectHandle = co->handleId;
            inst->ownerModuleHandle = co->ownerModuleHandle;
            inst->audioEngineVoiceId = voiceId;
            inst->soundName = name;
            inst->volume = vol;
            inst->loop = false;
            (void)b->RegisterSoundInstance(std::move(inst));
        }
    }
}

void JNICALL JniCoAttachOneShot1(JNIEnv* env, jobject thiz, jstring jname) {
    JniCoAttachOneShot2(env, thiz, jname, 1.0f);
}

void JNICALL JniCoPlaySound(JNIEnv*, jobject, jint soundHandle) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(soundHandle))) {
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) {
            ae->PlaySound3DById(inst->audioEngineVoiceId);
        }
    }
}

void JNICALL JniCoStopSound(JNIEnv*, jobject, jint soundHandle) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(soundHandle))) {
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) {
            ae->StopSound3D(inst->audioEngineVoiceId);
        }
    }
}

jboolean JNICALL JniCoIsSoundPlaying(JNIEnv*, jobject, jint soundHandle) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return JNI_FALSE;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(soundHandle))) {
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) {
            return ae->IsSound3DPlaying(inst->audioEngineVoiceId) ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniCoSetSoundFreq(JNIEnv*, jobject, jint soundHandle, jfloat freq) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(soundHandle))) {
        inst->freqScale = freq;
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) {
            ae->SetSoundFreq3D(inst->audioEngineVoiceId, freq);
        }
    }
}

void JNICALL JniCoSetSoundVolume(JNIEnv*, jobject, jint soundHandle, jfloat vol) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(soundHandle))) {
        inst->volume = vol;
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) {
            ae->SetSoundVolume3D(inst->audioEngineVoiceId, vol);
        }
    }
}

void JNICALL JniCoDetachSound(JNIEnv*, jobject, jint soundHandle) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->DestroySoundInstance(static_cast<uint32_t>(soundHandle));
    }
}

void JNICALL JniCoDetachAllSounds(JNIEnv*, jobject thiz) {
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && thiz) {
        b->DetachAllSoundsForObject(b->ReadThisIdFromJava(thiz));
    }
}

// ============================================================================
// Pillar 4: Audio, Wave, Music & Audio Settings on GameObject
// SRC: ChromeEngine2.c:235620-236100 (FUN_101ca6f0), RE-019/RE-020/RE-027
// ============================================================================

// SRC: ChromeEngine2.c:235449-235461 (FUN_101ca360: _stricmp "NoSound"->0, "DS3D"->3, "A3D"->4),
//      235542-235548 (FUN_101ca560: 3->"DS3D", 4->"A3D", else "NoSound"),
//      JavaChromeEngine/Enums/ESoundAPI.java (0=NO_SOUND, 3=DSOUND3D, 4=AUREAL3D)
std::string AudioApiIntToString(int32_t api) {
    if (api == 3) return "DS3D";
    if (api == 4) return "A3D";
    return "NoSound";
}

bool EqualsAsciiIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

int32_t AudioApiStringToInt(std::string_view api) {
    if (EqualsAsciiIgnoreCase(api, "NoSound")) return 0;
    if (EqualsAsciiIgnoreCase(api, "DS3D")) return 3;
    if (EqualsAsciiIgnoreCase(api, "A3D")) return 4;
    // Fallback to FUN_101ca140 default (3 = DS3D) when AudioSettings.scr omits or uses an alias
    return 3;
}

void SyncAudioSettingsToEngine(RuntimeJniBridge& b) {
    if (auto* ae = b.AudioEngine()) {
        chrome::script::RuntimeAudioSettings s = ae->Settings();
        // SRC: ChromeEngine2.c:235349-235613 (FUN_101ca1c0, FUN_101ca670/6a0/6d0: integer slider 0..10 * 0.1f)
        s.api = AudioApiIntToString(b.appliedAudioApi_);
        s.fx_volume = std::clamp(b.audioFxVolume_, 0, 10);
        s.wave_volume = std::clamp(b.audioWaveVolume_, 0, 10);
        s.cd_volume = std::clamp(b.audioCdVolume_, 0, 10);
        s.mix_frequency = b.appliedAudioMixFreq_;
        s.channels = b.appliedAudioChannels_;
        s.use_eax = b.appliedAudioUseEax_;
        s.extra_sounds_01 = b.audioExtraSounds01_;
        ae->ApplySettings(s);
    }
}

void JNICALL JniAudioLoadSoundTemplates(JNIEnv* env, jobject, jstring jpath) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    const std::string p = JStringToStd(env, jpath);
    if (auto* ae = b->AudioEngine()) {
        std::string err;
        ae->LoadSoundTemplates(b->ResolveGamePath(p), err);
    }
}

jboolean JNICALL JniAudioSetDefaultRanges(JNIEnv*, jobject, jfloat minD, jfloat maxD) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return JNI_FALSE;
    b->defaultSoundMinDist_ = minD;
    b->defaultSoundMaxDist_ = maxD;
    if (auto* ae = b->AudioEngine()) {
        ae->SetDefaultSoundRanges(minD, maxD);
    }
    return JNI_TRUE;
}

void JNICALL JniAudioPlayMusic(JNIEnv* env, jobject, jstring jname) {
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->AudioEngine()) {
        b->AudioEngine()->PlayMusic(JStringToStd(env, jname));
    }
}

void JNICALL JniAudioStopMusic(JNIEnv*, jobject) {
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->AudioEngine()) {
        b->AudioEngine()->StopMusic();
    }
}

void JNICALL JniAudioPlaySoundS(JNIEnv* env, jobject thiz, jstring jname) {
    // SRC: Original/ChromeEngine2.dll:0x100bd660-0x100bd7bc (GameObject::PlaySound(String):
    //      if ControlObject (0x4000) -> 3D at worldPos with sounds.ini ranges; else 2D at listener)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->AudioEngine()) {
        const std::string name = JStringToStd(env, jname);
        if (thiz) {
            if (auto* co = b->FindControlObject(b->ReadThisIdFromJava(thiz))) {
                b->AudioEngine()->PlaySound3D(name, co->worldPos, 1.0f, -1.0f, -1.0f);
                return;
            }
        }
        b->AudioEngine()->PlaySound2D(name, 1.0f);
    }
}

void JNICALL JniAudioPlaySoundSF(JNIEnv* env, jobject thiz, jstring jname, jfloat vol) {
    // SRC: Original/ChromeEngine2.dll:0x100bd960-0x100bda62 (GameObject::PlaySound(String, float):
    //      if ControlObject (0x4000) -> 3D at worldPos with vol; else 2D at listener with vol)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->AudioEngine()) {
        const std::string name = JStringToStd(env, jname);
        if (thiz) {
            if (auto* co = b->FindControlObject(b->ReadThisIdFromJava(thiz))) {
                b->AudioEngine()->PlaySound3D(name, co->worldPos, vol, -1.0f, -1.0f);
                return;
            }
        }
        b->AudioEngine()->PlaySound2D(name, vol);
    }
}

void JNICALL JniAudioPlaySoundSFF(JNIEnv* env, jobject thiz, jstring jname, jfloat fMin, jfloat fMax) {
    // SRC: JavaChromeEngine/GameObject.java:2704 (PlaySound(String sSoundName, float fMin, float fMax)),
    //      Original/ChromeEngine2.dll:0x100bd850-0x100bd950 (if ControlObject -> 3D at worldPos; else at listener)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->AudioEngine()) {
        const std::string name = JStringToStd(env, jname);
        if (thiz) {
            if (auto* co = b->FindControlObject(b->ReadThisIdFromJava(thiz))) {
                b->AudioEngine()->PlaySound3D(name, co->worldPos, 1.0f, fMin, fMax);
                return;
            }
        }
        b->AudioEngine()->PlaySound2D(name, 1.0f);
    }
}

void JNICALL JniAudioPlaySoundSV(JNIEnv* env, jobject, jstring jname, jobject posObj) {
    // SRC: Original/ChromeEngine2.dll:0x100bda70-0x100bdb1f (PlaySound(String, Vector) uses sounds.ini template ranges)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->AudioEngine()) {
        float p[3]{};
        b->ReadJavaVector(posObj, p);
        b->AudioEngine()->PlaySound3D(JStringToStd(env, jname), p, 1.0f, -1.0f, -1.0f);
    }
}

void JNICALL JniAudioPlaySoundSFV(JNIEnv* env, jobject, jstring jname, jfloat vol, jobject posObj) {
    // SRC: Original/ChromeEngine2.dll:0x100bdbf0-0x100bdcab (PlaySound(String, float, Vector) uses sounds.ini ranges)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->AudioEngine()) {
        float p[3]{};
        b->ReadJavaVector(posObj, p);
        b->AudioEngine()->PlaySound3D(JStringToStd(env, jname), p, vol, -1.0f, -1.0f);
    }
}

void JNICALL JniAudioPlaySoundSVFF(JNIEnv* env, jobject, jstring jname, jobject posObj, jfloat minD, jfloat maxD) {
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->AudioEngine()) {
        float p[3]{};
        b->ReadJavaVector(posObj, p);
        b->AudioEngine()->PlaySound3D(JStringToStd(env, jname), p, 1.0f, minD, maxD);
    }
}

jint JNICALL JniAudioPlayWave(JNIEnv* env, jobject thiz, jstring jpath) {
    // SRC: Original/ChromeEngine2.dll:0x100bdd40-0x100bdde2 (PlayWave -> CSoundMixer+0x08 WaveVolume, ownerModule +0x1c)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return 0;
    auto inst = std::make_unique<RuntimeSoundInstance>();
    inst->isWaveStream = true;
    inst->soundName = JStringToStd(env, jpath);
    if (thiz) {
        if (const auto* ownerMod = b->ResolveOwnerModule(b->FindObject(b->ReadThisIdFromJava(thiz)))) {
            inst->ownerModuleHandle = ownerMod->handleId;
        }
    }
    if (auto* ae = b->AudioEngine()) {
        inst->audioEngineVoiceId = ae->PlayWave(inst->soundName, chrome::audio::RuntimeWaveChannel::Wave, 1, 0.0f);
        if (inst->audioEngineVoiceId <= 0) {
            return 0;
        }
    }
    return static_cast<jint>(b->RegisterSoundInstance(std::move(inst)));
}

jint JNICALL JniAudioPlayWaveFromPos(JNIEnv* env, jobject thiz, jstring jpath, jlong pos) {
    // SRC: Original/ChromeEngine2.dll:0x100bdef0-0x100bdfa1 (PlayWaveFromPos -> Wave channel, ownerModule +0x1c)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return 0;
    auto inst = std::make_unique<RuntimeSoundInstance>();
    inst->isWaveStream = true;
    inst->soundName = JStringToStd(env, jpath);
    if (thiz) {
        if (const auto* ownerMod = b->ResolveOwnerModule(b->FindObject(b->ReadThisIdFromJava(thiz)))) {
            inst->ownerModuleHandle = ownerMod->handleId;
        }
    }
    if (auto* ae = b->AudioEngine()) {
        inst->audioEngineVoiceId = ae->PlayWaveFromPos(
            inst->soundName,
            static_cast<uint64_t>(std::max<jlong>(0, pos)),
            chrome::audio::RuntimeWaveChannel::Wave,
            1,
            0.0f);
        if (inst->audioEngineVoiceId <= 0) {
            return 0;
        }
    }
    return static_cast<jint>(b->RegisterSoundInstance(std::move(inst)));
}

void JNICALL JniAudioStopWave(JNIEnv*, jobject, jint waveHandle) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->DestroySoundInstance(static_cast<uint32_t>(waveHandle));
    }
}

void JNICALL JniAudioPauseWave(JNIEnv*, jobject, jint waveHandle) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(waveHandle))) {
        inst->paused = true;
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) ae->PauseWave(inst->audioEngineVoiceId);
    }
}

void JNICALL JniAudioUnPauseWave(JNIEnv*, jobject, jint waveHandle) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(waveHandle))) {
        inst->paused = false;
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) ae->UnPauseWave(inst->audioEngineVoiceId);
    }
}

jboolean JNICALL JniAudioIsPlayingWave(JNIEnv*, jobject, jint waveHandle) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return JNI_FALSE;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(waveHandle))) {
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) {
            return ae->IsPlayingWave(inst->audioEngineVoiceId) ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniAudioSetWaveVolumeStatic(JNIEnv*, jclass, jint waveHandle, jfloat vol) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(waveHandle))) {
        inst->volume = vol;
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) ae->SetWaveVolume(inst->audioEngineVoiceId, vol);
    }
}

jfloat JNICALL JniAudioGetWaveVolumeStatic(JNIEnv*, jclass, jint waveHandle) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return 0.0f;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(waveHandle))) return inst->volume;
    return 0.0f;
}

jfloat JNICALL JniAudioGetWaveDurationIStatic(JNIEnv*, jclass, jint waveHandle) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return 0.0f;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(waveHandle))) {
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) {
            return ae->GetWaveDuration(inst->audioEngineVoiceId);
        }
    }
    return 0.0f;
}

jfloat JNICALL JniAudioGetWaveDurationS(JNIEnv* env, jobject, jstring jpath) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !b->AudioEngine()) return 0.0f;
    return b->AudioEngine()->GetWaveDuration(JStringToStd(env, jpath));
}

jlong JNICALL JniAudioGetPlayingWavePos(JNIEnv*, jobject, jint waveHandle) {
    // SRC: Original/ChromeEngine2.dll:0x100bde30-0x100bde69 (returns -1 when invalid/finished)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return -1;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(waveHandle))) {
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0 && ae->IsPlayingWave(inst->audioEngineVoiceId)) {
            return static_cast<jlong>(ae->GetPlayingWavePos(inst->audioEngineVoiceId));
        }
    }
    return -1;
}

void JNICALL JniAudioSetPlayingWavePos(JNIEnv*, jobject, jint waveHandle, jlong pos) {
    // SRC: Original/ChromeEngine2.dll:0x100bdeb0-0x100bdee3 (SetPlayingWavePos -> stream->SetPos)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(waveHandle))) {
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0) {
            ae->SetPlayingWavePos(inst->audioEngineVoiceId, static_cast<uint64_t>(std::max<jlong>(0, pos)));
        }
    }
}

jlong JNICALL JniAudioGetPlayingWaveLen(JNIEnv*, jobject, jint waveHandle) {
    // SRC: JavaChromeEngine/GameObject.java:2789, Original/ChromeEngine2.dll:0x100bddf0-0x100bde29 (returns -1 when invalid)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return -1;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(waveHandle))) {
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0 && ae->IsPlayingWave(inst->audioEngineVoiceId)) {
            return static_cast<jlong>(ae->GetPlayingWaveLen(inst->audioEngineVoiceId));
        }
    }
    return -1;
}

jdouble JNICALL JniAudioGetPlayingWaveTimePos(JNIEnv*, jobject, jint waveHandle) {
    // SRC: Original/ChromeEngine2.dll:0x100bde70-0x100bdea8 (returns -1.0 when invalid/finished)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return -1.0;
    if (auto* inst = b->FindSoundInstance(static_cast<uint32_t>(waveHandle))) {
        if (auto* ae = b->AudioEngine(); ae && inst->audioEngineVoiceId > 0 && ae->IsPlayingWave(inst->audioEngineVoiceId)) {
            return ae->GetPlayingWaveTimePos(inst->audioEngineVoiceId);
        }
    }
    return -1.0;
}

void JNICALL JniAudioDeleteAllSounds(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:230154-230180 (FUN_101c1d20), Original/ChromeEngine2.dll:0x100126e0-0x10012729
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        b->DeleteAllSounds();
    }
}

void JNICALL JniAudioPurgeSound(JNIEnv* env, jobject, jstring jpath) {
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && b->AudioEngine()) {
        b->AudioEngine()->PurgeSound(JStringToStd(env, jpath));
    }
}

// SRC: ChromeEngine2.c:235586-235613 (FUN_101ca670/6a0/6d0: 0..10 slider range)
void JNICALL JniSetAudioFXVolume(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) { b->audioFxVolume_ = std::clamp(v, 0, 10); SyncAudioSettingsToEngine(*b); }
}
jint JNICALL JniGetAudioFXVolume(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance(); return b ? b->audioFxVolume_ : 10;
}
void JNICALL JniSetAudioWaveVolume(JNIEnv*, jobject, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) { b->audioWaveVolume_ = std::clamp(v, 0, 10); SyncAudioSettingsToEngine(*b); }
}
jint JNICALL JniGetAudioWaveVolume(JNIEnv*, jobject) {
    auto* b = RuntimeJniBridge::ActiveInstance(); return b ? b->audioWaveVolume_ : 10;
}
void JNICALL JniSetAudioCDVolumeStatic(JNIEnv*, jclass, jint v) {
    if (auto* b = RuntimeJniBridge::ActiveInstance()) { b->audioCdVolume_ = std::clamp(v, 0, 10); SyncAudioSettingsToEngine(*b); }
}
jint JNICALL JniGetAudioCDVolumeStatic(JNIEnv*, jclass) {
    auto* b = RuntimeJniBridge::ActiveInstance(); return b ? b->audioCdVolume_ : 7;
}
// SRC: ChromeEngine2.c:235300-235318 (FUN_101ca140 defaults: API=3, mixFreq=22050, channels=8)
void JNICALL JniSetAudioAPI(JNIEnv*, jobject, jint v) { if (auto* b = RuntimeJniBridge::ActiveInstance()) b->audioApi_ = v; }
jint JNICALL JniGetAudioAPI(JNIEnv*, jobject) { auto* b = RuntimeJniBridge::ActiveInstance(); return b ? b->audioApi_ : 3; }
void JNICALL JniSetAudioMixFreq(JNIEnv*, jobject, jint v) { if (auto* b = RuntimeJniBridge::ActiveInstance()) b->audioMixFreq_ = v; }
jint JNICALL JniGetAudioMixFreq(JNIEnv*, jobject) { auto* b = RuntimeJniBridge::ActiveInstance(); return b ? b->audioMixFreq_ : 22050; }
void JNICALL JniSetAudioChannels(JNIEnv*, jobject, jint v) { if (auto* b = RuntimeJniBridge::ActiveInstance()) b->audioChannels_ = v; }
jint JNICALL JniGetAudioChannels(JNIEnv*, jobject) { auto* b = RuntimeJniBridge::ActiveInstance(); return b ? b->audioChannels_ : 8; }
void JNICALL JniAudioUseEAX(JNIEnv*, jobject, jboolean v) { if (auto* b = RuntimeJniBridge::ActiveInstance()) b->audioUseEax_ = (v == JNI_TRUE); }
jboolean JNICALL JniIsAudioUsingEAX(JNIEnv*, jobject) { auto* b = RuntimeJniBridge::ActiveInstance(); return (b && b->audioUseEax_) ? JNI_TRUE : JNI_FALSE; }
void JNICALL JniAudioSetExtra01(JNIEnv*, jobject, jboolean v) { if (auto* b = RuntimeJniBridge::ActiveInstance()) b->audioExtraSounds01_ = (v == JNI_TRUE); }
jboolean JNICALL JniIsAudioExtra01(JNIEnv*, jobject) { auto* b = RuntimeJniBridge::ActiveInstance(); return (b && b->audioExtraSounds01_) ? JNI_TRUE : JNI_FALSE; }
jboolean JNICALL JniApplyAudioSettings(JNIEnv*, jobject) {
    // SRC: ChromeEngine2.c:235336-235409 (FUN_101ca1c0: returns true only when API/freq/channels/EAX changed)
    if (auto* b = RuntimeJniBridge::ActiveInstance()) {
        const bool reinitNeeded = (b->audioApi_ != b->appliedAudioApi_) ||
                                  (b->audioMixFreq_ != b->appliedAudioMixFreq_) ||
                                  (b->audioChannels_ != b->appliedAudioChannels_) ||
                                  (b->audioUseEax_ != b->appliedAudioUseEax_);
        b->appliedAudioApi_ = b->audioApi_;
        b->appliedAudioMixFreq_ = b->audioMixFreq_;
        b->appliedAudioChannels_ = b->audioChannels_;
        b->appliedAudioUseEax_ = b->audioUseEax_;
        SyncAudioSettingsToEngine(*b);
        return reinitNeeded ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}
void JNICALL JniSaveAudioSettings(JNIEnv* env, jobject, jstring jpath) {
    // SRC: ChromeEngine2.c:235520-235578 (FUN_101ca560),
    //      Original/ChromeEngine2.dll:0x101c7de4-0x101c7e29 (empty path -> "data/AudioSettings.scr")
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    chrome::script::RuntimeAudioSettings s{};
    s.api = AudioApiIntToString(b->appliedAudioApi_);
    s.fx_volume = b->audioFxVolume_;
    s.wave_volume = b->audioWaveVolume_;
    s.cd_volume = b->audioCdVolume_;
    s.mix_frequency = b->appliedAudioMixFreq_;
    s.channels = b->appliedAudioChannels_;
    s.use_eax = b->appliedAudioUseEax_;
    s.extra_sounds_01 = b->audioExtraSounds01_;
    std::string relPath = JStringToStd(env, jpath);
    if (relPath.empty()) {
        relPath = "Data/AudioSettings.scr";
    }
    std::string err;
    chrome::script::SaveAudioSettings(b->ResolveGamePath(relPath), s, err);
}
jint JNICALL JniAudioSetSoundEnvStub(JNIEnv*, jobject, jint, jfloat) { CHROME_STUB("GameObject::SetSoundEnvironment"); return 0; }

void JNICALL JniAudioSaveState(JNIEnv*, jobject, jobject chunkObj) {
    // SRC: ChromeEngine2.c:230913-230965 (FUN_101c29a0, FUN_101c2a70: framed 5x 4 B CSoundMixer state +0x21c..+0x22c)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && chunkObj) {
        if (auto* fc = b->FindFileChunkFromJava(chunkObj)) {
            chrome::audio::RuntimeAudioEngine::RuntimeMixerSaveState st{};
            if (auto* ae = b->AudioEngine()) {
                st = ae->GetMixerSaveState();
            }
            constexpr int32_t kMixerPayloadBytes = 20;
            fc->SaveInt(kMixerPayloadBytes);
            fc->SaveFloat(st.sfxVolume);
            fc->SaveFloat(st.musicVolume);
            fc->SaveFloat(st.dopplerFactor);
            fc->SaveFloat(st.rolloffFactor);
            fc->SaveFloat(st.distanceFactor);
        }
    }
}

void JNICALL JniAudioLoadState(JNIEnv*, jobject, jobject chunkObj) {
    // SRC: ChromeEngine2.c:230913-230985 (FUN_101c2a00, FUN_101c2b00: framed 5x 4 B read + doppler <= 0 -> 0.1f guard)
    if (auto* b = RuntimeJniBridge::ActiveInstance(); b && chunkObj) {
        if (auto* fc = b->FindFileChunkFromJava(chunkObj)) {
            if (fc->GetDataToRead() >= 4) {
                const int32_t payloadBytes = fc->LoadInt();
                if (payloadBytes >= 20 && fc->GetDataToRead() >= 20) {
                    chrome::audio::RuntimeAudioEngine::RuntimeMixerSaveState st{};
                    st.sfxVolume = fc->LoadFloat();
                    st.musicVolume = fc->LoadFloat();
                    st.dopplerFactor = fc->LoadFloat();
                    st.rolloffFactor = fc->LoadFloat();
                    st.distanceFactor = fc->LoadFloat();
                    if (st.dopplerFactor <= 0.0f) {
                        st.dopplerFactor = 0.1f;
                    }
                    if (auto* ae = b->AudioEngine()) {
                        ae->ApplyMixerSaveState(st);
                        ae->StopAllOneShot3DVoices();
                    }
                    const int32_t extraBytes = payloadBytes - 20;
                    for (int32_t i = 0; i < extraBytes && fc->GetDataToRead() > 0; ++i) {
                        (void)fc->LoadByte();
                    }
                } else if (payloadBytes > 0) {
                    for (int32_t i = 0; i < payloadBytes && fc->GetDataToRead() > 0; ++i) {
                        (void)fc->LoadByte();
                    }
                }
            } else if (fc->GetDataToRead() >= 1) {
                // Backward compatibility with legacy 1-byte marker
                (void)fc->LoadByte();
            }
        }
    }
}

// ============================================================================
// Pillar 5: CMovieManager on GameObject (12 methods + 5 Module callbacks)
// SRC: ChromeEngine2.c:227450-228760 (FUN_101be240..101bef60, RE-027)
// ============================================================================

void BuildEulerXyzBasisDeg(float rxDeg, float ryDeg, float rzDeg,
                           float outRight[3], float outUp[3], float outForward[3]) {
    // SRC: ChromeEngine2.c:225305-225317 (FUN_101b9cf0: M = Rx(rx) * Ry(ry) * Rz(rz)),
    //      ChromeEngine2.c:57107,65437-65464 (PTR_FUN_103006c8 takes angle in degrees)
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float cx = std::cos(rxDeg * kDegToRad), sx = std::sin(rxDeg * kDegToRad);
    const float cy = std::cos(ryDeg * kDegToRad), sy = std::sin(ryDeg * kDegToRad);
    const float cz = std::cos(rzDeg * kDegToRad), sz = std::sin(rzDeg * kDegToRad);

    // Column-major R = Rx * Ry * Rz
    outRight[0]   =  cy * cz;
    outRight[1]   =  sx * sy * cz + cx * sz;
    outRight[2]   = -cx * sy * cz + sx * sz;

    outUp[0]      = -cy * sz;
    outUp[1]      = -sx * sy * sz + cx * cz;
    outUp[2]      =  cx * sy * sz + sx * cz;

    outForward[0] =  sy;
    outForward[1] = -sx * cy;
    outForward[2] =  cx * cy;
}

uint32_t ResolveMovieTrackObjectHandle(RuntimeJniBridge& b,
                                       const RuntimeModule& mod,
                                       const chrome::level::RuntimeMovieObjectTrack& track) {
    // SRC: ChromeEngine2.c:225482-225595 (FUN_101ba390: CMovieTrackObject::FindObject by object_id or name,
    //      falling back to CMovieManager+0x370 virtual movie objects from chunk 0x167A)
    if (!track.by_name) {
        auto it = mod.mapObjectIdToHandle.find(static_cast<int32_t>(track.object_id));
        if (it != mod.mapObjectIdToHandle.end()) {
            return it->second;
        }
        for (uint32_t vh : mod.movieVirtualObjectIds) {
            if (auto* co = b.FindControlObject(vh);
                co && !co->deletedInEngine && co->uniqueId == static_cast<int32_t>(track.object_id)) {
                return vh;
            }
        }
        return 0;
    }
    const std::string needle = ToLowerAscii(track.object_name);
    for (uint32_t h : mod.controlObjectIds) {
        if (auto* co = b.FindControlObject(h); co && !co->deletedInEngine && ToLowerAscii(co->name) == needle) {
            return h;
        }
    }
    // Fallback: movie-owned virtual objects (CMovieManager+0x370, ChromeEngine2.c:225546-225595)
    for (uint32_t vh : mod.movieVirtualObjectIds) {
        if (auto* co = b.FindControlObject(vh); co && !co->deletedInEngine && ToLowerAscii(co->name) == needle) {
            return vh;
        }
    }
    return 0;
}

// Exact 61-entry TIMIT phoneme -> Chrome diafon ('a'..'h') lookup table extracted 1:1 from ChromeEngine2.dll.
// Returns '\0' for unknown tokens (no silent fallback), matching FUN_101acea0 returning nullptr.
// SRC: ChromeEngine2.c:218064-218105 (FUN_101acea0, table PTR_DAT_102a68c0..0x102a6aa7),
//      ChromeEngine2.dll VA 0x102a28a0..0x102a2a87 (61 entries)
char MapTimitPhonemeToDiafon(const std::string& rawToken) {
    struct DiafonEntry {
        const char* phoneme;
        char diafon;
    };
    static constexpr DiafonEntry kDiafonTable[61] = {
        {"h#",   'a'}, {"b",    'a'}, {"bcl",  'a'}, {"m",    'a'}, {"p",    'a'}, {"pau",  'a'}, {"pcl",  'a'},
        {"ch",   'b'}, {"s",    'b'}, {"sh",   'b'}, {"z",    'b'}, {"zh",   'b'},
        {"aa",   'c'}, {"ae",   'c'}, {"ah",   'c'}, {"ao",   'c'}, {"aw",   'c'}, {"ax",   'c'}, {"ax-h", 'c'},
        {"axr",  'c'}, {"ay",   'c'}, {"ow",   'c'}, {"oy",   'c'}, {"y",    'c'},
        {"g",    'd'}, {"gcl",  'd'}, {"hh",   'd'}, {"hv",   'd'}, {"ih",   'd'}, {"ix",   'd'}, {"iy",   'd'},
        {"jh",   'd'}, {"k",    'd'}, {"kcl",  'd'}, {"q",    'd'},
        {"eh",   'e'}, {"el",   'e'}, {"em",   'e'}, {"en",   'e'}, {"eng",  'e'}, {"epi",  'e'}, {"er",   'e'},
        {"ey",   'e'},
        {"uh",   'f'}, {"uw",   'f'}, {"ux",   'f'},
        {"d",    'g'}, {"dcl",  'g'}, {"dh",   'g'}, {"dx",   'g'}, {"l",    'g'}, {"n",    'g'}, {"ng",   'g'},
        {"nx",   'g'}, {"r",    'g'}, {"t",    'g'}, {"tcl",  'g'}, {"th",   'g'},
        {"f",    'h'}, {"v",    'h'}, {"w",    'h'},
    };
    for (const auto& entry : kDiafonTable) {
        if (rawToken == entry.phoneme) {
            return entry.diafon;
        }
    }
    return '\0';
}

// Loads and caches .phn phoneme timeline for a cutscene 0x002A sound key.
// SRC: ChromeEngine2.c:219189-219345 (FUN_101aed70: replaces extension with .phn),
//      217871-218058 (FUN_101acc20: direct path fallback to Data/Sounds/Others/<stem>.phn)
const std::vector<RuntimeMoviePhonemeEntry>& LoadMoviePhonemesCached(RuntimeJniBridge& b,
                                                                     RuntimeMovieState& movieState,
                                                                     const std::string& soundPath) {
    const std::string key = ToLowerAscii(soundPath);
    if (auto it = movieState.phonemeCache.find(key); it != movieState.phonemeCache.end()) {
        return it->second;
    }

    auto& entries = movieState.phonemeCache[key];
    if (soundPath.empty()) {
        return entries;
    }

    std::filesystem::path sp(soundPath);
    sp.replace_extension(".phn");
    std::filesystem::path phnPath = b.ResolveGamePath(sp.string());
    std::error_code ec;
    if (!std::filesystem::exists(phnPath, ec)) {
        const std::string fallbackRel = "Data/Sounds/Others/" + sp.filename().string();
        phnPath = b.ResolveGamePath(fallbackRel);
    }

    std::ifstream ifs(phnPath);
    if (!ifs.is_open()) {
        return entries;
    }

    int32_t sStart = 0;
    int32_t sEnd = 0;
    std::string phoneme;
    while (ifs >> sStart >> sEnd >> phoneme) {
        const char diafon = MapTimitPhonemeToDiafon(phoneme);
        if (diafon == '\0') {
            continue;
        }
        RuntimeMoviePhonemeEntry e{};
        e.startSample = sStart;
        e.endSample = sEnd;
        e.diafon = diafon;
        entries.push_back(e);
    }
    return entries;
}

void EvaluateMovieTracksAtTime(RuntimeJniBridge& b,
                               RuntimeModule& mod,
                               float prevTimeSec,
                               float curTimeSec) {
    // SRC: ChromeEngine2.c:225222-225445 (FUN_101b9cf0: CMovieTrackObject::SetFrame — visibility 0x0031,
    //      TRS splines 0x0025/0x0026/0x0027, animations 0x0028, sounds/subtitles 0x002A, methods 0x002C)
    if (!mod.levelMap || mod.movieState.activeMovieName.empty()) {
        return;
    }
    const auto* movie = chrome::level::FindMovieByName(mod.levelMap->movies, mod.movieState.activeMovieName);
    if (!movie) {
        return;
    }

    auto keyTriggered = [&](float startTime) -> bool {
        if (prevTimeSec < 0.0f) {
            return startTime <= curTimeSec;
        }
        return startTime > prevTimeSec && startTime <= curTimeSec;
    };

    // Hide active subtitle once its end_time has passed
    if (mod.movieState.activeSubtitleId >= 0 &&
        mod.movieState.activeSubtitleEndSec >= 0.0f &&
        curTimeSec >= mod.movieState.activeSubtitleEndSec) {
        b.InvokeModuleSubtitleCallback(mod.handleId, {}, mod.movieState.activeSubtitleId, false);
        mod.movieState.activeSubtitleId = -1;
        mod.movieState.activeSubtitleEndSec = -1.0f;
    }

    // Switcher method keys (0x002C on CameraSwitcher)
    for (const auto& mk : movie->switcher_method_keys) {
        if (!mk.method_name.empty() && keyTriggered(mk.start_time)) {
            b.InvokeHandler(mod.handleId, mk.method_name.c_str());
        }
    }

    // Object tracks (0x0034)
    int32_t subtitleSeqCounter = 1;
    for (const auto& track : movie->object_tracks) {
        const uint32_t objH = ResolveMovieTrackObjectHandle(b, mod, track);
        auto* co = (objH != 0) ? b.FindControlObject(objH) : nullptr;
        auto* mo = (objH != 0) ? b.FindMeshObject(objH) : nullptr;

        if (co && !co->deletedInEngine) {
            // 1. Visibility flags (0x0031: bit 0 = Object invisible / activeOnModule, bit 2 = shadow flag 0x1000)
            // SRC: ChromeEngine2.c:225256-225282, 225369-225390 (FUN_101b9cf0 -> FUN_10009630 / FUN_100093d0)
            if (!track.vis_keys.empty()) {
                uint32_t activeFlagsXor = 0u;
                bool hasVisKey = false;
                for (const auto& vk : track.vis_keys) {
                    if (vk.start_time <= curTimeSec) {
                        activeFlagsXor = vk.flags_xor;
                        hasVisKey = true;
                    }
                }
                if (hasVisKey) {
                    const bool invisible = ((activeFlagsXor & 1u) != 0u);
                    const bool prevActive = co->activeOnModule;
                    co->activeOnModule = !invisible;
                    if (mo) {
                        mo->renderingEnabled = !invisible;
                    }
                    if ((activeFlagsXor & 4u) != 0u) {
                        co->flags |= 0x1000u;
                    } else {
                        co->flags &= ~0x1000u;
                    }
                    if (prevActive != co->activeOnModule) {
                        b.SyncControlObjectCollision(*co);
                    }
                }
            }

            // 2. TRS splines (0x0025 pos, 0x0026 rot, 0x0027 scale) + Parent attach (0x0056)
            // SRC: ChromeEngine2.c:225287-225368 (FUN_101b9cf0: worldMat = parentWorld * trackLocal)
            float localRight[3] = {co->basisRight[0], co->basisRight[1], co->basisRight[2]};
            float localUp[3] = {co->basisUp[0], co->basisUp[1], co->basisUp[2]};
            float localFwd[3] = {co->basisForward[0], co->basisForward[1], co->basisForward[2]};
            float localScale[3] = {co->scale[0], co->scale[1], co->scale[2]};
            float localPos[3] = {co->worldPos[0], co->worldPos[1], co->worldPos[2]};
            float vals[3] = {0.0f, 0.0f, 0.0f};
            const bool hasRot = chrome::level::EvaluateMovieVec3Spline(track.rot_spline, curTimeSec, vals);
            if (hasRot) {
                BuildEulerXyzBasisDeg(vals[0], vals[1], vals[2], localRight, localUp, localFwd);
            }
            const bool hasScale = chrome::level::EvaluateMovieVec3Spline(track.scale_spline, curTimeSec, vals);
            if (hasScale) {
                localScale[0] = (std::fabs(vals[0]) < 0.01f) ? 0.01f : vals[0];
                localScale[1] = (std::fabs(vals[1]) < 0.01f) ? 0.01f : vals[1];
                localScale[2] = (std::fabs(vals[2]) < 0.01f) ? 0.01f : vals[2];
            }
            const bool hasPos = chrome::level::EvaluateMovieVec3Spline(track.pos_spline, curTimeSec, vals);
            if (hasPos) {
                localPos[0] = vals[0];
                localPos[1] = vals[1];
                localPos[2] = vals[2];
            }

            if (hasPos || hasRot || hasScale) {
                float finalRight[3] = {localRight[0], localRight[1], localRight[2]};
                float finalUp[3] = {localUp[0], localUp[1], localUp[2]};
                float finalFwd[3] = {localFwd[0], localFwd[1], localFwd[2]};
                float finalScale[3] = {localScale[0], localScale[1], localScale[2]};
                float finalPos[3] = {localPos[0], localPos[1], localPos[2]};

                if (track.has_parent) {
                    uint32_t parentH = 0;
                    if (track.parent_by_name && !track.parent_object_name.empty()) {
                        const std::string targetLower = ToLowerAscii(track.parent_object_name);
                        for (uint32_t cid : mod.controlObjectIds) {
                            if (auto* cand = b.FindControlObject(cid);
                                cand && !cand->deletedInEngine && ToLowerAscii(cand->name) == targetLower) {
                                parentH = cid;
                                break;
                            }
                        }
                    } else if (track.parent_object_id != 0) {
                        if (auto it = mod.mapObjectIdToHandle.find(static_cast<int32_t>(track.parent_object_id));
                            it != mod.mapObjectIdToHandle.end()) {
                            parentH = it->second;
                        }
                    }
                    if (auto* parentCo = (parentH != 0) ? b.FindControlObject(parentH) : nullptr;
                        parentCo && !parentCo->deletedInEngine) {
                        float parentMat[16] = {
                            parentCo->basisRight[0] * parentCo->scale[0],   parentCo->basisRight[1] * parentCo->scale[0],   parentCo->basisRight[2] * parentCo->scale[0],   0.0f,
                            parentCo->basisUp[0] * parentCo->scale[1],      parentCo->basisUp[1] * parentCo->scale[1],      parentCo->basisUp[2] * parentCo->scale[1],      0.0f,
                            parentCo->basisForward[0] * parentCo->scale[2], parentCo->basisForward[1] * parentCo->scale[2], parentCo->basisForward[2] * parentCo->scale[2], 0.0f,
                            parentCo->worldPos[0],                          parentCo->worldPos[1],                          parentCo->worldPos[2],                          1.0f
                        };
                        if (!track.parent_element_name.empty()) {
                            if (auto* parentMo = b.FindMeshObject(parentH)) {
                                if (const auto* pm = b.GetCached3da(parentMo->meshAssetId)) {
                                    const std::string elLower = ToLowerAscii(track.parent_element_name);
                                    for (size_t ei = 0; ei < pm->elements.size(); ++ei) {
                                        if (ToLowerAscii(pm->elements[ei].name) == elLower) {
                                            float em[16]{};
                                            if (b.ComputeMeshElementWorldMatrix(*parentMo, static_cast<int32_t>(ei), em)) {
                                                std::memcpy(parentMat, em, sizeof(parentMat));
                                            }
                                            break;
                                        }
                                    }
                                }
                            }
                        }
                        const float trackLocal[16] = {
                            localRight[0] * localScale[0], localRight[1] * localScale[0], localRight[2] * localScale[0], 0.0f,
                            localUp[0] * localScale[1],    localUp[1] * localScale[1],    localUp[2] * localScale[1],    0.0f,
                            localFwd[0] * localScale[2],   localFwd[1] * localScale[2],   localFwd[2] * localScale[2],   0.0f,
                            localPos[0],                   localPos[1],                   localPos[2],                   1.0f
                        };
                        float worldMat[16]{};
                        for (int col = 0; col < 4; ++col) {
                            for (int row = 0; row < 4; ++row) {
                                worldMat[col * 4 + row] =
                                    parentMat[0 * 4 + row] * trackLocal[col * 4 + 0] +
                                    parentMat[1 * 4 + row] * trackLocal[col * 4 + 1] +
                                    parentMat[2 * 4 + row] * trackLocal[col * 4 + 2] +
                                    parentMat[3 * 4 + row] * trackLocal[col * 4 + 3];
                            }
                        }
                        auto normCol = [](const float* c, float out[3], float& outScale) {
                            const float l = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
                            outScale = (l > 1e-5f) ? l : 1.0f;
                            if (l > 1e-5f) {
                                out[0] = c[0] / l; out[1] = c[1] / l; out[2] = c[2] / l;
                            }
                        };
                        normCol(&worldMat[0], finalRight, finalScale[0]);
                        normCol(&worldMat[4], finalUp, finalScale[1]);
                        normCol(&worldMat[8], finalFwd, finalScale[2]);
                        finalPos[0] = worldMat[12];
                        finalPos[1] = worldMat[13];
                        finalPos[2] = worldMat[14];
                    }
                }

                // SRC: ChromeEngine2.c:225376 (FUN_101b9cf0 -> FUN_10059120: CControlObject::SetMatrix propagates
                //      parent world transform recursively to 0x0015/attached children via FUN_10029fb0 + FUN_10058dc0)
                b.SetControlObjectWorldTransform(*co, finalRight, finalUp, finalFwd, finalScale, finalPos);
            }

            // 3. Animations (0x0028; SRC: ChromeEngine2.c:225285 FUN_101b9cf0 -> CMKAnimTrack::SetFrame,
            //    ChromeEngine2.c:219104-219155 FUN_101ae860, 61686-61722 FUN_1007dd10, 61726-61750 FUN_1007de20)
            // Evaluates each active/completed key deterministically at curTimeSec with repeats (+0x4C) & start_frame (+0x50).
            if (mo && !track.anim_keys.empty()) {
                for (size_t ki = 0; ki < track.anim_keys.size(); ++ki) {
                    const auto& ak = track.anim_keys[ki];
                    if (ak.anim_name.empty() || ak.start_time > curTimeSec) {
                        continue;
                    }
                    if (curTimeSec < ak.end_time) {
                        b.ApplyMeshMovieAnimAtTime(
                            *mo, ak.element_name, ak.anim_name, ak.repeats, ak.fps, ak.start_frame,
                            curTimeSec - ak.start_time);
                        continue;
                    }
                    // curTimeSec >= ak.end_time: check next key on the same element for inter-key morph (FUN_1007de20)
                    const int32_t curElem = b.ResolveMeshAnimElementIndexByName(*mo, ak.element_name);
                    size_t nextIdx = track.anim_keys.size();
                    for (size_t kj = ki + 1; kj < track.anim_keys.size(); ++kj) {
                        if (track.anim_keys[kj].anim_name.empty()) continue;
                        if (b.ResolveMeshAnimElementIndexByName(*mo, track.anim_keys[kj].element_name) == curElem) {
                            nextIdx = kj;
                            break;
                        }
                    }
                    if (nextIdx < track.anim_keys.size() && curTimeSec < track.anim_keys[nextIdx].start_time) {
                        const auto& nk = track.anim_keys[nextIdx];
                        const float gap = nk.start_time - ak.end_time;
                        const float alpha = (gap > 1e-5f) ? ((curTimeSec - ak.end_time) / gap) : 1.0f;
                        b.ApplyMeshMovieAnimMorph(
                            *mo, ak.element_name, ak.anim_name, ak.repeats, ak.fps, ak.start_frame,
                            std::max(0.0f, ak.end_time - ak.start_time), nk.anim_name, alpha, nk.start_frame);
                    } else if (nextIdx == track.anim_keys.size()) {
                        b.ApplyMeshMovieAnimAtTime(
                            *mo, ak.element_name, ak.anim_name, ak.repeats, ak.fps, ak.start_frame,
                            std::max(0.0f, ak.end_time - ak.start_time));
                    }
                }
            }

            // 4. Method keys (0x002C; FUN_101b9cf0 ChromeEngine2.c:225403)
            for (const auto& mk : track.method_keys) {
                if (!mk.method_name.empty() && keyTriggered(mk.start_time)) {
                    b.InvokeHandler(objH, mk.method_name.c_str());
                }
            }

            // 4b. FX keys (0x0050..0x005C; SRC: ChromeEngine2.c:214265-214280 FUN_101a7450,
            //     214521-215005 6 FX key ctors, 214713 & 214822-214884 FUN_101a7d30/101a8310,
            //     215256-215346 FX key names, 218574-218675 FUN_101ad830,
            //     219479-219695 FUN_101af5b0..affd0, 180775-180785 CFXRainManager::StopRain)
            // Note: ExecuteFX/ExecuteParticleSystem treat pos/normal as LOCAL space when attachObjHandle != 0
            //       (M_world = M_parent * M_local, FUN_10162210 / FUN_101af5b0).
            if (!track.fx_keys.empty()) {
                if (auto* fxMgr = b.EnsureModuleFxManager(mod)) {
                    for (const auto& fk : track.fx_keys) {
                        if (fk.fx_name.empty() || !keyTriggered(fk.start_time)) continue;
                        uint32_t targetObjH = objH;
                        // SRC: ChromeEngine2.c:214713, 214822-214865 (FUN_101a7d30: -1 < linked_obj_id)
                        if (fk.linked_obj_id > 0) {
                            if (auto it = mod.mapObjectIdToHandle.find(fk.linked_obj_id);
                                it != mod.mapObjectIdToHandle.end() && it->second != 0u) {
                                targetObjH = it->second;
                            }
                        }
                        float fxLocalUp[3] = {fk.up_vec[0], fk.up_vec[1], fk.up_vec[2]};
                        const float upLen = std::sqrt(fxLocalUp[0] * fxLocalUp[0] + fxLocalUp[1] * fxLocalUp[1] + fxLocalUp[2] * fxLocalUp[2]);
                        if (upLen > 1e-4f) {
                            fxLocalUp[0] /= upLen; fxLocalUp[1] /= upLen; fxLocalUp[2] /= upLen;
                        } else {
                            fxLocalUp[0] = 0.0f; fxLocalUp[1] = 1.0f; fxLocalUp[2] = 0.0f;
                        }
                        const float* spawnPos = (targetObjH != 0u) ? fk.pos_offset : co->worldPos;
                        const float* spawnNorm = (targetObjH != 0u) ? fxLocalUp : co->basisUp;
                        switch (fk.fx_track_kind) {
                        case 2: // 0x0050/0x0057: FX Sequence (CFXGlobalManager+0x1c, FUN_101af610)
                            fxMgr->ExecuteFX(fk.fx_name, spawnPos, spawnNorm, targetObjH, -1, fk.element_name);
                            break;
                        case 3: // 0x0051/0x0058: FX Particle (CFXGlobalManager+0x34, FUN_101af820)
                            fxMgr->ExecuteParticleSystem(fk.fx_name, spawnPos, spawnNorm,
                                                         nullptr, nullptr, targetObjH, -1, fk.element_name);
                            break;
                        case 4: // 0x0052/0x0059: FX Trace (CFXGlobalManager+0x28, FUN_101afa30)
                            fxMgr->ExecuteFXTrace(fk.fx_name, spawnPos, spawnNorm, targetObjH, -1, fk.element_name,
                                                  nullptr, &mod.collisionWorld, &mod.terrainSampler);
                            break;
                        case 5: // 0x0054/0x005B: FX Rain (CFXGlobalManager+0x30, FUN_101affd0 / ChromeEngine2.c:180775-180785)
                            fxMgr->StartRain(fk.fx_name);
                            break;
                        case 6: // 0x0055/0x005C: FX Blind (CFXGlobalManager+0x2c, FUN_101afe00)
                            fxMgr->ExecuteFXBlind(fk.fx_name, 1.0f);
                            break;
                        case 7: // 0x0053/0x005A: FX Flare (CFXGlobalManager+0x38, FUN_101afc40)
                            fxMgr->ExecuteFXLensFlare(fk.fx_name, spawnPos, targetObjH, -1, fk.element_name);
                            break;
                        default:
                            break;
                        }
                    }
                }
            }
        }

        // 5. Sound, Subtitle & .phn Lip-Sync keys (0x002A; FUN_101b9cf0 ChromeEngine2.c:225390-225418,
        //    FUN_101aed70 ChromeEngine2.c:219189-219345, FUN_101acc20 ChromeEngine2.c:217871-218105,
        //    Original/ChromeEngine2.dll:0x101AA858-0x101AA8D8 CMKSoundTrack::SetFrame)
        bool hasActivePhonemeSound = false;
        char desiredLipDiafon = 'a';
        char nextLipDiafon = '\0';
        float lipElapsedSec = 0.0f;
        float lipMorphAlpha = 1.0f;
        for (const auto& sk : track.sound_keys) {
            const int32_t subId = subtitleSeqCounter++;
            if (keyTriggered(sk.start_time)) {
                if (auto* ae = b.AudioEngine(); ae && !sk.sound_path.empty()) {
                    // SRC: ChromeEngine2.c:230349, Original/ChromeEngine2.dll:0x101c340a/44fa (PlayWave -> WaveVolume)
                    const int32_t waveId = ae->PlayWave(sk.sound_path, chrome::audio::RuntimeWaveChannel::Wave, 1, 0.0f);
                    if (waveId > 0) {
                        mod.movieState.activeWaveIds.push_back(waveId);
                    }
                }
                if (!sk.subtitle_id.empty()) {
                    if (mod.movieState.activeSubtitleId >= 0) {
                        b.InvokeModuleSubtitleCallback(mod.handleId, {}, mod.movieState.activeSubtitleId, false);
                    }
                    mod.movieState.activeSubtitleId = subId;
                    mod.movieState.activeSubtitleEndSec = (sk.end_time > sk.start_time) ? sk.end_time : (sk.start_time + 3.0f);
                    // Expand &KEY& localization token before passing to Module.OnShowSubtitle(String,I)V
                    // SRC: ChromeEngine2.c:228651 (0x49 OnShowSubtitle), JavaChromeEngine/Text.java:10-25, RE-022 §1.4
                    const std::string localizedSub = b.GetLocalizedText(sk.subtitle_id);
                    b.InvokeModuleSubtitleCallback(mod.handleId, localizedSub, subId, true);
                }
            }

            if (mo && !mo->deletedInEngine && !sk.sound_path.empty() &&
                curTimeSec >= sk.start_time &&
                (sk.end_time <= sk.start_time || curTimeSec < sk.end_time)) {
                const auto& phonemes = LoadMoviePhonemesCached(b, mod.movieState, sk.sound_path);
                if (!phonemes.empty()) {
                    hasActivePhonemeSound = true;
                    // SRC: Original/ChromeEngine2.dll:0x101AA833 / 0x101AA858-0x101AA8D8 (CMKSoundTrack::SetFrame:
                    //      16000 Hz samplePos; FUN_1007dd10 on last phoneme, FUN_1007de20 morph to next phoneme)
                    const int32_t samplePos = static_cast<int32_t>((curTimeSec - sk.start_time) * 16000.0f);
                    desiredLipDiafon = 'a';
                    nextLipDiafon = '\0';
                    lipElapsedSec = 0.0f;
                    lipMorphAlpha = 1.0f;
                    for (size_t pi = 0; pi < phonemes.size(); ++pi) {
                        const auto& pe = phonemes[pi];
                        if (samplePos >= pe.startSample && samplePos < pe.endSample) {
                            desiredLipDiafon = pe.diafon;
                            lipElapsedSec = static_cast<float>(samplePos - pe.startSample) / 16000.0f;
                            if (pi + 1 < phonemes.size() && pe.endSample > pe.startSample) {
                                nextLipDiafon = phonemes[pi + 1].diafon;
                                lipMorphAlpha = static_cast<float>(samplePos - pe.startSample) /
                                                static_cast<float>(pe.endSample - pe.startSample);
                            }
                            break;
                        }
                    }
                }
            }
        }

        if (mo && !mo->deletedInEngine && objH != 0) {
            auto lipIt = mod.movieState.activeLipDiafonByObject.find(objH);
            const char curDiafon = (lipIt != mod.movieState.activeLipDiafonByObject.end()) ? lipIt->second : '\0';
            if (hasActivePhonemeSound) {
                // SRC: Original/ChromeEngine2.dll:0x101AA858-0x101AA8D8 (CMKSoundTrack::SetFrame ->
                //      0x1007D380 FUN_1007dd10 / 0x1007D490 FUN_1007de20 on "LIPS", fps=30.0f, repeats=1)
                if (nextLipDiafon != '\0') {
                    b.ApplyMeshMovieAnimMorph(*mo, "LIPS", std::string(1, desiredLipDiafon), 1, 30.0f, 0.0f,
                                              lipElapsedSec, std::string(1, nextLipDiafon), lipMorphAlpha, 0.0f);
                } else {
                    b.ApplyMeshMovieAnimAtTime(*mo, "LIPS", std::string(1, desiredLipDiafon), 1, 30.0f, 0.0f,
                                               lipElapsedSec);
                }
                mod.movieState.activeLipDiafonByObject[objH] = desiredLipDiafon;
            } else if (curDiafon != '\0' && curDiafon != 'a') {
                // Return LIPS to closed neutral diafon 'a' when dialogue line ends
                // SRC: Original/ChromeEngine2.dll:0x101AA891 (FUN_1007dd10), Data/Meshes/Ai/Pointer.scr:24
                b.ApplyMeshMovieAnimAtTime(*mo, "LIPS", "a", 1, 30.0f, 0.0f, 0.0f);
                mod.movieState.activeLipDiafonByObject[objH] = 'a';
            }

            // 6. Direct hierarchy matrix evaluation (SRC: ChromeEngine2.c:225429-225445 FUN_101b9cf0 -> FUN_1002a6b0)
            // Runs after CMKAnimTrack::SetFrame and CMKSoundTrack::SetFrame while _NO_ANIMATION_REFRESH (0x0002) is set.
            if (!track.anim_keys.empty() || !track.sound_keys.empty()) {
                b.RefreshMeshMovieElementMatrices(*mo);
            }
        }
    }
}

void ActivateMovieObjectTracks(RuntimeJniBridge& b,
                               RuntimeModule& mod,
                               const chrome::level::RuntimeMovie& movie) {
    // SRC: ChromeEngine2.c:227506 (FUN_101be240 -> FUN_101be340 deactivates prior tracks before re-activation),
    //      225115-225160 (FUN_101b99e0: CMovieTrackObject::Activate saves flags & 0x401946
    //      and physicsActive, sets 0x0006 (_NO_ANIMATION_REFRESH|_NO_ANIMATION) if track has anim/sound keys,
    //      sets 0x400840 (_NO_CULL_BY_SIZE|_PORTAL_INDEPENDENT|_NO_BODY_PHYSICS), and calls FUN_1005a9f0(obj, 0))
    if (!mod.movieState.activatedTracks.empty()) {
        for (const auto& saved : mod.movieState.activatedTracks) {
            if (auto* co = b.FindControlObject(saved.objectHandle); co && !co->deletedInEngine) {
                co->flags = (co->flags & 0xFFBFE6B9u) | saved.savedFlags; // FUN_101b9b40:225175-225178
                b.SetControlObjectPhysicsActiveInternal(*co, saved.savedPhysicsActive); // FUN_101b9b40:225179
                if (auto* mo = b.FindMeshObject(saved.objectHandle)) {
                    b.ClearMeshMovieAnimState(*mo, saved.hadAnimOrSound); // FUN_101b9b40:225180-225188
                }
            }
        }
        mod.movieState.activatedTracks.clear();
    }
    for (size_t trackIdx = 0; trackIdx < movie.object_tracks.size(); ++trackIdx) {
        const auto& track = movie.object_tracks[trackIdx];
        const uint32_t objH = ResolveMovieTrackObjectHandle(b, mod, track);
        if (objH == 0) continue;
        auto* co = b.FindControlObject(objH);
        if (!co || co->deletedInEngine) continue;

        bool alreadyActivated = false;
        for (const auto& existing : mod.movieState.activatedTracks) {
            if (existing.objectHandle == objH) {
                alreadyActivated = true;
                break;
            }
        }
        if (alreadyActivated) continue;

        const bool hasAnimOrSound = !track.anim_keys.empty() || !track.sound_keys.empty();
        RuntimeMovieState::RuntimeMovieActivatedTrack saved{};
        saved.trackIndex = static_cast<uint32_t>(trackIdx);
        saved.objectHandle = objH;
        saved.savedFlags = co->flags & 0x401946u; // FUN_101b99e0:225130
        saved.savedPhysicsActive = co->physicsActive; // FUN_101b99e0:225131
        saved.hadAnimOrSound = hasAnimOrSound;
        mod.movieState.activatedTracks.push_back(saved);

        if (hasAnimOrSound) {
            co->flags |= 0x0006u; // FUN_101b99e0:225132-225133 (EFlags._NO_ANIMATION_REFRESH | EFlags._NO_ANIMATION)
        }
        co->flags |= 0x400840u; // FUN_101b99e0:225135 (_NO_CULL_BY_SIZE | _PORTAL_INDEPENDENT | _NO_BODY_PHYSICS)
        b.SetControlObjectPhysicsActiveInternal(*co, false); // FUN_101b99e0:225136 -> FUN_1005a9f0(obj, 0)
    }
}

void DeactivateMovieObjectTracks(RuntimeJniBridge& b, RuntimeModule& mod) {
    // SRC: ChromeEngine2.c:225164-225210 (FUN_101b9b40: CMovieTrackObject::Deactivate restores flags via
    //      (flags & 0xFFBFE6B9) | savedFlags, restores physicsActive via FUN_1005a9f0, resets elem+0x106 = 1)
    for (const auto& saved : mod.movieState.activatedTracks) {
        if (auto* co = b.FindControlObject(saved.objectHandle); co && !co->deletedInEngine) {
            co->flags = (co->flags & 0xFFBFE6B9u) | saved.savedFlags; // FUN_101b9b40:225175-225178
            b.SetControlObjectPhysicsActiveInternal(*co, saved.savedPhysicsActive); // FUN_101b9b40:225179
            if (auto* mo = b.FindMeshObject(saved.objectHandle)) {
                b.ClearMeshMovieAnimState(*mo, saved.hadAnimOrSound); // FUN_101b9b40:225180-225188
            }
        }
    }
    mod.movieState.activatedTracks.clear();
}

void StopMovieInternal(RuntimeJniBridge& b, RuntimeModule& mod, bool updateToEnd) {
    // SRC: ChromeEngine2.c:227500-227535 (FUN_101be340)
    if (!mod.movieState.playing) {
        if (!mod.movieState.activatedTracks.empty()) {
            DeactivateMovieObjectTracks(b, mod);
        }
        return;
    }
    if (updateToEnd && mod.movieState.durationSec > 0.0f) {
        const float prevT = mod.movieState.lastEvaluatedTimeSec;
        mod.movieState.currentTimeSec = mod.movieState.durationSec;
        mod.moviePlayer.EvaluateCamera(mod.movieState.durationSec);
        EvaluateMovieTracksAtTime(b, mod, prevT, mod.movieState.durationSec);
        mod.movieState.lastEvaluatedTimeSec = mod.movieState.durationSec;
    }
    DeactivateMovieObjectTracks(b, mod);
    if (mod.movieState.activeSubtitleId >= 0) {
        b.InvokeModuleSubtitleCallback(mod.handleId, {}, mod.movieState.activeSubtitleId, false);
        mod.movieState.activeSubtitleId = -1;
        mod.movieState.activeSubtitleEndSec = -1.0f;
    }
    // Stop active cutscene dialogue waves when movie stops/is skipped
    // SRC: ChromeEngine2.c:227537-227564 (FUN_101be340: CMovie::Stop / Deactivate)
    if (auto* ae = b.AudioEngine()) {
        for (int32_t waveId : mod.movieState.activeWaveIds) {
            ae->StopWave(waveId, 0.0f);
        }
    }
    mod.movieState.activeWaveIds.clear();
    mod.movieState.activeLipDiafonByObject.clear();
    mod.movieState.phonemeCache.clear();
    mod.moviePlayer.StopMovie();
    mod.movieState.playing = false;
    mod.movieState.paused = false;
    mod.movieState.lastEvaluatedTimeSec = -1.0f;
    mod.movieState.activeMovieName.clear();
    mod.movieState.savedObjectTracks.clear();
    if (mod.movieState.levelViewsDisabled) {
        mod.movieState.levelViewsDisabled = false;
        b.InvokeModuleLevelViewsCallback(mod.handleId, true);
    }
    // SRC: ChromeEngine2.c:227556-227562 (FUN_101be340: OnEndMovie 0x48, clear movieView +0x348, restore bLevelLogicEnabled +0x346 = 1)
    b.InvokeModuleMovieCallback(mod.handleId, "OnEndMovie");
    mod.movieState.movieViewId = 0;
    mod.movieState.freezeGame = false;
}

jboolean PlayMovieInternal(JNIEnv* env, jobject thiz, jstring jname, jboolean bLevelLogicEnabled, jboolean bRestoreViews, bool noStop) {
    // SRC: JavaChromeEngine/GameObject.java:3414, 3431 (PlayMovie(String, boolean bLevelLogicEnabled, boolean bRestoreViews)),
    //      JavaChromeGame/ChromeModule.java:1055 (PlayMovie(sMovieName, !cMoviePlaying.bFreezeGame, true)),
    //      ChromeEngine2.c:227486-227524 (FUN_101be240: +0x344=noStop, +0x346=bLevelLogicEnabled, +0x34d=bRestoreViews),
    //      ChromeEngine2.c:17771-17772, 17853-17854, 18007-18008 (FUN_1000d930: simulates iff activeMovie==0 || +0x346!=0)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!b || !mod || !mod->levelMap) return JNI_FALSE;
    const std::string filmName = JStringToStd(env, jname);
    const auto* movie = chrome::level::FindMovieByName(mod->levelMap->movies, filmName);
    if (!movie) return JNI_FALSE;

    if (mod->movieState.playing || !mod->movieState.activatedTracks.empty()) {
        StopMovieInternal(*b, *mod, false);
    }

    mod->moviePlayer.SetMovies(&mod->levelMap->movies);
    mod->moviePlayer.PlayMovie(filmName, false);
    mod->movieState.playing = true;
    mod->movieState.paused = false;
    mod->movieState.freezeGame = (bLevelLogicEnabled != JNI_TRUE);
    mod->movieState.enableSkip = (bRestoreViews == JNI_TRUE);
    mod->movieState.noStop = noStop;
    mod->movieState.levelViewsDisabled = false; // SRC: ChromeEngine2.c:227517 (+0x34c = 0)
    mod->movieState.activeMovieName = movie->name;
    mod->movieState.startTimeSec = mod->timer.currentTimeSec;
    mod->movieState.currentTimeSec = 0.0f;
    mod->movieState.lastEvaluatedTimeSec = -1.0f;
    mod->movieState.durationSec = movie->duration;
    mod->movieState.activeSubtitleId = -1;
    mod->movieState.activeSubtitleEndSec = -1.0f;
    mod->movieState.activeWaveIds.clear();
    mod->movieState.activeLipDiafonByObject.clear();
    mod->movieState.phonemeCache.clear();
    mod->movieState.savedObjectTracks.clear();

    // Activate object tracks before OnStartMovie and t=0 evaluation
    // SRC: ChromeEngine2.c:227509 (FUN_101be240 -> vtable+0x50 CMovie::Activate -> FUN_101b99e0)
    ActivateMovieObjectTracks(*b, *mod, *movie);

    // Notify Module.OnStartMovie() BEFORE first frame evaluation so MovieCreateView()/MovieCreateSubtitles()
    // and Movie.aPreActions run before t=0.0f tracks (subtitles/camera/methods) are sampled.
    // SRC: ChromeEngine2.c:227510 (FUN_101be240 -> FUN_100a04b0(module, 0x47 OnStartMovie) before FUN_101be410 at 227524)
    b->InvokeModuleMovieCallback(mod->handleId, "OnStartMovie");

    // Immediately evaluate t=0.0f object tracks so actors start at their movie pose on frame 0
    // SRC: ChromeEngine2.c:227524, 227616 (FUN_101be410 -> CMovie::SetFrame(0.0f))
    EvaluateMovieTracksAtTime(*b, *mod, -1.0f, 0.0f);
    mod->movieState.lastEvaluatedTimeSec = 0.0f;

    // SRC: ChromeEngine2.c:227524, 227585-227646 (FUN_101be410: when movie camera is active,
    //      disable level views and invoke Module.OnLevelViewsActivated(false) -> ShowMovieView / HideAllForMovie)
    if (mod->moviePlayer.SampleCurrent().valid && !mod->movieState.levelViewsDisabled) {
        mod->movieState.levelViewsDisabled = true;
        b->InvokeModuleLevelViewsCallback(mod->handleId, false);
    }
    return JNI_TRUE;
}

jboolean JNICALL JniPlayMovie(JNIEnv* env, jobject thiz, jstring jname, jboolean bLevelLogicEnabled, jboolean bRestoreViews) {
    return PlayMovieInternal(env, thiz, jname, bLevelLogicEnabled, bRestoreViews, false);
}

jboolean JNICALL JniPlayMovieNoStop(JNIEnv* env, jobject thiz, jstring jname, jboolean bLevelLogicEnabled, jboolean bRestoreViews) {
    return PlayMovieInternal(env, thiz, jname, bLevelLogicEnabled, bRestoreViews, true);
}

void JNICALL JniStopMovie(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mod = ResolveModuleForCall(b, thiz)) StopMovieInternal(*b, *mod, false);
}

void JNICALL JniStopMovieUpdateToEnd(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mod = ResolveModuleForCall(b, thiz)) StopMovieInternal(*b, *mod, true);
}

void JNICALL JniPauseMovie(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mod = ResolveModuleForCall(b, thiz); mod && mod->movieState.playing) {
        mod->movieState.paused = !mod->movieState.paused;
    }
}

jboolean JNICALL JniIsMoviePlaying(JNIEnv*, jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    return (mod && mod->movieState.playing) ? JNI_TRUE : JNI_FALSE;
}

jfloat JNICALL JniGetMovieLength(JNIEnv* env, jobject thiz, jstring jname) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!mod || !mod->levelMap) return 0.0f;
    const auto* movie = chrome::level::FindMovieByName(mod->levelMap->movies, JStringToStd(env, jname));
    return movie ? movie->duration : 0.0f;
}

void JNICALL JniSetMovieView(JNIEnv*, jobject thiz, jint viewId) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (auto* mod = ResolveModuleForCall(b, thiz)) {
        mod->movieState.movieViewId = viewId;
    }
}

jobject JNICALL JniGetMovieObject(JNIEnv* env, jobject thiz, jstring jname) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!b || !mod) return nullptr;
    const std::string needle = ToLowerAscii(JStringToStd(env, jname));
    for (uint32_t h : mod->controlObjectIds) {
        if (auto* co = b->FindControlObject(h); co && !co->deletedInEngine && ToLowerAscii(co->name) == needle) {
            return static_cast<jobject>(co->javaGlobalRef);
        }
    }
    return nullptr;
}

void JNICALL JniMovieSaveState(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:227964-227980 (FUN_101beae0: CMovieManager::SaveState saves 5 flags + hasMovie + name + times),
    //      225915-225920 (FUN_101bb170: CMovieTrackObject::SaveState saves +0x464 savedPhysicsActive, +0x460 savedFlags)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!b || !mod || !chunkObj) return;
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!fc) return;
    const auto& ms = mod->movieState;
    fc->SaveByte(ms.playing ? 1u : 0u);
    fc->SaveByte(ms.paused ? 1u : 0u);
    fc->SaveByte(ms.freezeGame ? 1u : 0u);
    fc->SaveByte(ms.enableSkip ? 1u : 0u);
    fc->SaveByte(ms.noStop ? 1u : 0u);
    const bool hasMovie = ms.playing && !ms.activeMovieName.empty();
    fc->SaveBool(hasMovie);
    if (hasMovie) {
        fc->SaveString(ms.activeMovieName);
        fc->SaveFloat(ms.currentTimeSec);
        fc->SaveFloat(ms.durationSec);
        fc->SaveFloat(ms.lastEvaluatedTimeSec);
        fc->SaveInt(static_cast<int32_t>(ms.trackTriggerStates.size()));
        for (const auto& ts : ms.trackTriggerStates) {
            fc->SaveBool(ts.triggered);
            fc->SaveInt(ts.lastIndex);
        }
        // SRC: ChromeEngine2.c:226943-226956 (FUN_101bce60 -> FUN_101bb170: per-object-track pre-movie flags/physics)
        fc->SaveInt(static_cast<int32_t>(ms.activatedTracks.size()));
        for (const auto& at : ms.activatedTracks) {
            fc->SaveInt(static_cast<int32_t>(at.trackIndex));
            fc->SaveBool(at.savedPhysicsActive);
            fc->SaveInt(static_cast<int32_t>(at.savedFlags));
        }
    }
}

void JNICALL JniMovieLoadState(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:227788-227928 (FUN_101be830: CMovieManager::LoadState stops active movie, reads flags/name/times),
    //      226960-226973 (FUN_101bce90: per-track LoadState symmetric with FUN_101bb170)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!b || !mod || !chunkObj) return;
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!fc) return;
    auto& ms = mod->movieState;
    if (ms.playing || !ms.activatedTracks.empty()) {
        // SRC: ChromeEngine2.c:227806-227808 (FUN_101be830 stops currently playing movie before loading)
        StopMovieInternal(*b, *mod, false);
    }
    ms.playing = fc->LoadByte() != 0u;
    ms.paused = fc->LoadByte() != 0u;
    ms.freezeGame = fc->LoadByte() != 0u;
    ms.enableSkip = fc->LoadByte() != 0u;
    ms.noStop = fc->LoadByte() != 0u;
    const bool hasMovie = fc->LoadBool();
    ms.trackTriggerStates.clear();
    ms.savedObjectTracks.clear();
    if (hasMovie) {
        ms.activeMovieName = fc->LoadChunkString();
        ms.currentTimeSec = fc->LoadFloat();
        ms.durationSec = fc->LoadFloat();
        if (fc->GetDataToRead() >= 8) {
            ms.lastEvaluatedTimeSec = fc->LoadFloat();
            const int32_t trackStateCount = fc->LoadInt();
            for (int32_t i = 0; i < trackStateCount && fc->GetDataToRead() >= 5; ++i) {
                RuntimeMovieState::RuntimeMovieTrackTriggerState ts{};
                ts.triggered = fc->LoadBool();
                ts.lastIndex = fc->LoadInt();
                ms.trackTriggerStates.push_back(ts);
            }
        } else {
            ms.lastEvaluatedTimeSec = ms.currentTimeSec;
        }
        // Backward-compatible tail: older saves (without savedObjectTracks) have GetDataToRead() == 0 here
        // SRC: ChromeEngine2.c:225915-225932 (FUN_101bb170/FUN_101bb1d0)
        if (fc->GetDataToRead() >= 4) {
            const int32_t objTrackCount = fc->LoadInt();
            for (int32_t i = 0; i < objTrackCount && fc->GetDataToRead() >= 9; ++i) {
                RuntimeMovieState::RuntimeMovieSavedObjectTrack st{};
                st.trackIndex = static_cast<uint32_t>(fc->LoadInt());
                st.savedPhysicsActive = fc->LoadBool();
                st.savedFlags = static_cast<uint32_t>(fc->LoadInt());
                ms.savedObjectTracks.push_back(st);
            }
        }
    } else {
        ms.playing = false;
        ms.activeMovieName.clear();
        ms.currentTimeSec = 0.0f;
        ms.durationSec = 0.0f;
        ms.lastEvaluatedTimeSec = -1.0f;
    }
}

void JNICALL JniMovieUpdateState(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:227930-227958 (FUN_101bea40: CMovieManager::UpdateState),
    //      226977-226990 (FUN_101bcec0 -> FUN_101bb1d0 at 225925-225932: restore pre-movie track flags & physicsActive),
    //      227486-227525 (FUN_101be240: CMovie::Activate -> Module.OnStartMovie 0x47 -> FUN_101be410)
    auto* b = RuntimeJniBridge::ActiveInstance();
    auto* mod = ResolveModuleForCall(b, thiz);
    if (!b || !mod || !mod->levelMap) return;
    auto& ms = mod->movieState;
    if (!ms.playing || ms.activeMovieName.empty()) {
        return;
    }
    const auto* movie = chrome::level::FindMovieByName(mod->levelMap->movies, ms.activeMovieName);
    if (!movie) {
        ms.playing = false;
        ms.savedObjectTracks.clear();
        return;
    }

    // 1. Restore pre-movie object flags & physicsActive before re-activation so ActivateMovieObjectTracks
    //    captures the true pre-movie state instead of the already-modified flags saved mid-cutscene.
    // SRC: ChromeEngine2.c:227957 (FUN_101bea40 -> vtable+0x74 FUN_101bcec0 -> FUN_101bb1d0 at 225925-225932)
    for (const auto& st : ms.savedObjectTracks) {
        if (st.trackIndex >= movie->object_tracks.size()) continue;
        const uint32_t objH = ResolveMovieTrackObjectHandle(*b, *mod, movie->object_tracks[st.trackIndex]);
        if (objH == 0) continue;
        if (auto* co = b->FindControlObject(objH); co && !co->deletedInEngine) {
            b->SetControlObjectPhysicsActiveInternal(*co, st.savedPhysicsActive); // FUN_101bb1d0:225928
            co->flags = (co->flags & 0xFFBFE6B9u) | st.savedFlags; // FUN_101bb1d0:225929-225931
        }
    }
    ms.savedObjectTracks.clear();

    // 2. Resume movie via PlayMovie sequence (Activate + OnStartMovie) while preserving saved timestamps
    // SRC: ChromeEngine2.c:227951-227954 (FUN_101bea40 -> FUN_101be240 -> FUN_101b99e0 + FUN_100a04b0(0x47 OnStartMovie))
    ms.levelViewsDisabled = false;
    ms.activeSubtitleId = -1;
    ms.activeSubtitleEndSec = -1.0f;
    ms.activeWaveIds.clear();
    ms.activeLipDiafonByObject.clear();
    ms.phonemeCache.clear();
    mod->moviePlayer.SetMovies(&mod->levelMap->movies);
    mod->moviePlayer.PlayMovie(ms.activeMovieName, false);

    // Re-activate tracked actors after SGLoad (SRC: ChromeEngine2.c:227509 FUN_101be240 -> FUN_101b99e0)
    ActivateMovieObjectTracks(*b, *mod, *movie);

    // Invoke Module.OnStartMovie() so Module.MovieCreateView() and MovieCreateSubtitles() initialize
    // iMovieViewID and cSubtitle; without this, Module.OnEndMovie() throws NullPointerException on
    // cSubtitle.Hide() and aborts ChromeModule.OnEndMovie() before Movie.OnMovieEnd() / act_MovieWait.
    // SRC: ChromeEngine2.c:227951 -> 227510 (FUN_101be240 -> FUN_100a04b0(module, 0x47 OnStartMovie)),
    //      JavaChromeEngine/Module.java:862-872, JavaChromeGame/ChromeModule.java (OnStartMovie/OnEndMovie)
    b->InvokeModuleMovieCallback(mod->handleId, "OnStartMovie");

    // 3. Seek camera & tracks to saved timestamp without re-firing events before lastEvaluatedTimeSec
    // SRC: ChromeEngine2.c:227953-227954 (restore saved +0x350/+0x354), 227585-227646 (FUN_101be410)
    if (ms.currentTimeSec > 0.0f) {
        mod->moviePlayer.EvaluateCamera(ms.currentTimeSec);
    }
    if (mod->moviePlayer.SampleCurrent().valid && !ms.levelViewsDisabled) {
        ms.levelViewsDisabled = true;
        b->InvokeModuleLevelViewsCallback(mod->handleId, false);
    }
    const float prevEval = (ms.lastEvaluatedTimeSec >= 0.0f) ? ms.lastEvaluatedTimeSec : ms.currentTimeSec;
    EvaluateMovieTracksAtTime(*b, *mod, prevEval, ms.currentTimeSec);
    ms.lastEvaluatedTimeSec = ms.currentTimeSec;
}

// FX / Particle / Rain [STUB] trampolines (RE-027 §7 — prevents UnsatisfiedLinkError during combat/weather)
// FX / Particle / Rain / TerrainTrace methods moved to jni_fx.cpp (RE-031)

} // namespace

// ============================================================================
// RuntimeJniBridge Collision, Sound, Movie & World3D Tick Helpers
// ============================================================================

void* RuntimeJniBridge::CreateJavaCollision(const float normal[3],
                                            float distance,
                                            uint32_t obstacleHandle,
                                            int32_t obstacleElement,
                                            int32_t material,
                                            int32_t materialFlags) const {
    // SRC: ChromeEngine2.c:83005-83029 (GSStandardClasses), Collision.java:1-94
    if (!env_ || !collisionClassRef_ || !collisionCtor_) return nullptr;
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject collObj = env->NewObject(static_cast<jclass>(collisionClassRef_), static_cast<jmethodID>(collisionCtor_));
    if (!collObj || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        return nullptr;
    }
    WriteJavaCollision(collObj, normal, distance, obstacleHandle, obstacleElement, material, materialFlags);
    return collObj;
}

bool RuntimeJniBridge::WriteJavaCollision(void* collObj,
                                          const float normal[3],
                                          float distance,
                                          uint32_t obstacleHandle,
                                          int32_t obstacleElement,
                                          int32_t material,
                                          int32_t materialFlags) const {
    if (!env_ || !collObj) return false;
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject c = static_cast<jobject>(collObj);
    if (collisionNormalField_) {
        jobject vec = static_cast<jobject>(CreateJavaVector(normal[0], normal[1], normal[2]));
        env->SetObjectField(c, static_cast<jfieldID>(collisionNormalField_), vec);
        if (vec) env->DeleteLocalRef(vec);
    }
    if (collisionDistanceField_) {
        env->SetFloatField(c, static_cast<jfieldID>(collisionDistanceField_), distance);
    }
    if (collisionObstacleField_) {
        jobject obsRef = (obstacleHandle != 0) ? static_cast<jobject>(GetJavaObjectRef(obstacleHandle)) : nullptr;
        env->SetObjectField(c, static_cast<jfieldID>(collisionObstacleField_), obsRef);
    }
    if (collisionObstacleElemField_) {
        env->SetIntField(c, static_cast<jfieldID>(collisionObstacleElemField_), obstacleElement);
    }
    if (collisionMaterialField_) {
        env->SetIntField(c, static_cast<jfieldID>(collisionMaterialField_), material);
    }
    if (collisionMaterialFlagsField_) {
        env->SetIntField(c, static_cast<jfieldID>(collisionMaterialFlagsField_), materialFlags);
    }
    return true;
}

uint32_t RuntimeJniBridge::RegisterSoundInstance(std::unique_ptr<RuntimeSoundInstance> inst) {
    if (!inst) return 0;
    const uint32_t h = handles_.Allocate(inst.get(), RuntimeHandleType::SoundInstance);
    inst->handleId = h;
    ownedSounds_[h] = std::move(inst);
    return h;
}

void RuntimeJniBridge::SetAudioEngine(chrome::audio::RuntimeAudioEngine* audioEngine) {
    audioEngine_ = audioEngine;
    if (audioEngine_ != nullptr) {
        // Sync cached JNI audio sliders & API with loaded AudioSettings.scr (0..10 scale)
        // SRC: ChromeEngine2.c:235300-235613 (FUN_101ca140: defaults API=3, mixFreq=22050, channels=8;
        //      FUN_101ca360, FUN_101ca670/6a0/6d0)
        const auto& s = audioEngine_->Settings();
        audioApi_ = AudioApiStringToInt(s.api);
        appliedAudioApi_ = audioApi_;
        audioFxVolume_ = std::clamp(s.fx_volume, 0, 10);
        audioWaveVolume_ = std::clamp(s.wave_volume, 0, 10);
        audioCdVolume_ = std::clamp(s.cd_volume, 0, 10);
        audioMixFreq_ = (s.mix_frequency > 0) ? s.mix_frequency : 22050;
        appliedAudioMixFreq_ = audioMixFreq_;
        audioChannels_ = (s.channels > 0) ? s.channels : 8;
        appliedAudioChannels_ = audioChannels_;
        audioUseEax_ = s.use_eax;
        appliedAudioUseEax_ = audioUseEax_;
        audioExtraSounds01_ = s.extra_sounds_01;
    }
}

void RuntimeJniBridge::MuteAllSoundsForModule(uint32_t moduleHandle) {
    // SRC: ChromeEngine2.c:17237-17264 (FUN_1000d3f0), 57656-57681 (FUN_10060150), 233596-233610 (FUN_101c7b60)
    if (moduleHandle == 0 || !audioEngine_) return;
    for (auto& [h, inst] : ownedSounds_) {
        (void)h;
        if (!inst || inst->audioEngineVoiceId <= 0 || inst->ownerModuleHandle != moduleHandle) continue;
        if (inst->isWaveStream) {
            if (!audioEngine_->IsWavePaused(inst->audioEngineVoiceId)) {
                audioEngine_->PauseWave(inst->audioEngineVoiceId);
                inst->paused = true;
                inst->mutedByModule = true;
            }
        } else {
            if (audioEngine_->IsSound3DPlaying(inst->audioEngineVoiceId) || inst->mutedByModule) {
                inst->mutedByModule = true;
            }
            audioEngine_->StopSound3D(inst->audioEngineVoiceId);
        }
    }
    if (auto* mod = FindModule(moduleHandle)) {
        for (int32_t waveId : mod->movieState.activeWaveIds) {
            if (waveId > 0 && !audioEngine_->IsWavePaused(waveId)) {
                audioEngine_->PauseWave(waveId);
            }
        }
    }
}

void RuntimeJniBridge::UnMuteAllSoundsForModule(uint32_t moduleHandle) {
    // SRC: ChromeEngine2.c:17339-17341 (FUN_1000d520), 57683-57699 (FUN_100601a0), 233612-233626 (FUN_101c7ba0)
    if (moduleHandle == 0 || !audioEngine_) return;
    for (auto& [h, inst] : ownedSounds_) {
        (void)h;
        if (!inst || inst->audioEngineVoiceId <= 0 || inst->ownerModuleHandle != moduleHandle) continue;
        if (!inst->mutedByModule) continue;
        inst->mutedByModule = false;
        if (inst->isWaveStream) {
            audioEngine_->UnPauseWave(inst->audioEngineVoiceId);
            inst->paused = false;
        } else {
            audioEngine_->PlaySound3DById(inst->audioEngineVoiceId);
        }
    }
    if (auto* mod = FindModule(moduleHandle)) {
        for (int32_t waveId : mod->movieState.activeWaveIds) {
            if (waveId > 0 && audioEngine_->IsWavePaused(waveId)) {
                audioEngine_->UnPauseWave(waveId);
            }
        }
    }
}

void RuntimeJniBridge::StopAllWavesForModule(uint32_t moduleHandle) {
    // SRC: ChromeEngine2.c:17034 (CModule::~CModule -> FUN_101c7be0: destroys all streaming waves owned by module)
    if (moduleHandle == 0) return;
    std::vector<uint32_t> toFree;
    for (const auto& [h, inst] : ownedSounds_) {
        if (inst && inst->isWaveStream && inst->ownerModuleHandle == moduleHandle) {
            toFree.push_back(h);
        }
    }
    for (uint32_t h : toFree) {
        DestroySoundInstance(h);
    }
}

void RuntimeJniBridge::DeleteAllSounds() {
    // SRC: ChromeEngine2.c:230154-230180 (FUN_101c1d20), Original/ChromeEngine2.dll:0x100126e0-0x10012729
    std::vector<uint32_t> allHandles;
    allHandles.reserve(ownedSounds_.size());
    for (const auto& [h, inst] : ownedSounds_) {
        (void)inst;
        allHandles.push_back(h);
    }
    for (uint32_t h : allHandles) {
        DestroySoundInstance(h);
    }
    if (audioEngine_) {
        audioEngine_->DetachAllSounds3D();
        audioEngine_->StopMusic();
    }
}

bool RuntimeJniBridge::DestroySoundInstance(uint32_t soundHandle) {
    auto it = ownedSounds_.find(soundHandle);
    if (it == ownedSounds_.end() || !it->second) return false;
    auto& inst = *it->second;
    if (audioEngine_ && inst.audioEngineVoiceId > 0) {
        if (inst.isWaveStream) {
            audioEngine_->StopWave(inst.audioEngineVoiceId);
        } else {
            audioEngine_->DetachSound3D(inst.audioEngineVoiceId);
        }
    }
    handles_.Free(soundHandle);
    ownedSounds_.erase(it);
    return true;
}

void RuntimeJniBridge::DetachAllSoundsForObject(uint32_t ownerHandle) {
    std::vector<uint32_t> toFree;
    for (const auto& [h, inst] : ownedSounds_) {
        if (inst && inst->ownerObjectHandle == ownerHandle) {
            toFree.push_back(h);
        }
    }
    for (uint32_t h : toFree) {
        DestroySoundInstance(h);
    }
}

bool RuntimeJniBridge::InvokeModuleMovieCallback(uint32_t modHandle, const char* methodName) {
    // SRC: ChromeEngine2.c:227471 (0x47 OnStartMovie), 227521 (0x48 OnEndMovie)
    return InvokeHandler(modHandle, methodName);
}

bool RuntimeJniBridge::InvokeModuleSubtitleCallback(uint32_t modHandle, const std::string& subId, int32_t id, bool show) {
    // SRC: ChromeEngine2.c:227450-228760 (0x49 OnShowSubtitle(String,I)V, 0x4a OnHideSubtitle(I)V)
    if (!env_ || modHandle == 0) return false;
    auto* mod = FindModule(modHandle);
    if (!mod || mod->deletedInEngine || !mod->javaGlobalRef) return false;
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(mod->javaGlobalRef);
    jclass cls = env->GetObjectClass(obj);
    if (!cls) return false;
    const char* name = show ? "OnShowSubtitle" : "OnHideSubtitle";
    const char* sig = show ? "(Ljava/lang/String;I)V" : "(I)V";
    jmethodID mid = env->GetMethodID(cls, name, sig);
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck() == JNI_TRUE) { env->ExceptionClear(); return false; }
    if (!mid) return false;
    if (show) {
        jstring jsub = env->NewStringUTF(subId.c_str());
        env->CallVoidMethod(obj, mid, jsub, static_cast<jint>(id));
        if (jsub) env->DeleteLocalRef(jsub);
    } else {
        env->CallVoidMethod(obj, mid, static_cast<jint>(id));
    }
    if (env->ExceptionCheck() == JNI_TRUE) { RecordException(name); return false; }
    return true;
}

bool RuntimeJniBridge::InvokeModuleLevelViewsCallback(uint32_t modHandle, bool activated) {
    // SRC: ChromeEngine2.c:227517 (0x4b OnLevelViewsActivated(Z)V)
    if (!env_ || modHandle == 0) return false;
    auto* mod = FindModule(modHandle);
    if (!mod || mod->deletedInEngine || !mod->javaGlobalRef) return false;
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(mod->javaGlobalRef);
    jclass cls = env->GetObjectClass(obj);
    if (!cls) return false;
    jmethodID mid = env->GetMethodID(cls, "OnLevelViewsActivated", "(Z)V");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck() == JNI_TRUE) { env->ExceptionClear(); return false; }
    if (!mid) return false;
    env->CallVoidMethod(obj, mid, activated ? JNI_TRUE : JNI_FALSE);
    if (env->ExceptionCheck() == JNI_TRUE) { RecordException("OnLevelViewsActivated"); return false; }
    return true;
}

void RuntimeJniBridge::InvokeMeshAnimEndCallback(uint32_t objHandle, int32_t seqId) {
    // SRC: code.pak (MeshAnimatedObject.OnAnimEnd(I)V)
    if (!env_ || objHandle == 0) return;
    auto* obj = FindObject(objHandle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef) return;
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject jobj = static_cast<jobject>(obj->javaGlobalRef);
    jclass cls = env->GetObjectClass(jobj);
    if (!cls) return;
    jmethodID mid = env->GetMethodID(cls, "OnAnimEnd", "(I)V");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck() == JNI_TRUE) { env->ExceptionClear(); return; }
    if (!mid) return;
    env->CallVoidMethod(jobj, mid, static_cast<jint>(seqId));
    if (env->ExceptionCheck() == JNI_TRUE) { RecordException("OnAnimEnd"); }
}

bool RuntimeJniBridge::UpdateModulePreFrameWorld3D(RuntimeModule& mod, float dtSec) {
    // SRC: ChromeEngine2.c:17700-17765 (CModule::Simulate: pre-OnFrame movie, camera & 3D audio update; returns freezeGame)
    if (dtSec < 0.0f) dtSec = 0.0f;

    // 1. Update active cutscene (CMovieManager)
    // SRC: ChromeEngine2.c:228519 (OnEndMovie), JavaChromeGame/Chrome3DSceneModule.java:152 (bLeaveLastFrame -> PlayMovieNoStop)
    if (mod.movieState.playing && !mod.movieState.paused) {
        const float movieDt = (dtSec > 0.0f) ? dtSec : gameState_.gameTimer.lastDtSec;
        const float prevTime = mod.movieState.lastEvaluatedTimeSec;
        mod.movieState.currentTimeSec += movieDt;
        const float clampedTime = (mod.movieState.durationSec > 0.0f &&
                                   mod.movieState.currentTimeSec > mod.movieState.durationSec)
                                      ? mod.movieState.durationSec
                                      : mod.movieState.currentTimeSec;
        const auto camSample = mod.moviePlayer.EvaluateCamera(movieDt);
        if (camSample.valid && !mod.movieState.levelViewsDisabled) {
            // SRC: ChromeEngine2.c:227585-227646 (FUN_101be410)
            mod.movieState.levelViewsDisabled = true;
            InvokeModuleLevelViewsCallback(mod.handleId, false);
        }
        EvaluateMovieTracksAtTime(*this, mod, prevTime, clampedTime);
        mod.movieState.lastEvaluatedTimeSec = clampedTime;
        if (mod.movieState.durationSec > 0.0f &&
            mod.movieState.currentTimeSec >= mod.movieState.durationSec) {
            if (!mod.movieState.noStop) {
                StopMovieInternal(*this, mod, false);
            } else {
                // PlayMovieNoStop keeps the movie camera parked on the final frame,
                // while still notifying Module.OnEndMovie() so ChromeMenuModule.ShowCurMenu() runs.
                mod.movieState.currentTimeSec = mod.movieState.durationSec;
                mod.movieState.playing = false;
                InvokeModuleMovieCallback(mod.handleId, "OnEndMovie");
            }
        }
    }

    // 2. Pre-frame 3D sound positions & listener from active camera / view
    // SRC: ChromeEngine2.c:24468-24482 (negate camera col2 before SetListenerOrientation),
    //      63856-63930 (FUN_10085350/5440: element-attached sound uses element world matrix)
    if (audioEngine_) {
        std::vector<uint32_t> finishedOneShots;
        for (const auto& [sh, inst] : ownedSounds_) {
            if (!inst || inst->isWaveStream || inst->audioEngineVoiceId <= 0) continue;
            // SRC: ChromeEngine2.c:57701-57720 (FUN_100601e0: reap attached one-shot only when finished and not muted by module)
            if (!inst->loop && !inst->mutedByModule && !audioEngine_->IsSound3DPlaying(inst->audioEngineVoiceId)) {
                finishedOneShots.push_back(sh);
                continue;
            }
            if (inst->ownerObjectHandle == 0) continue;
            if (inst->ownerElementId >= 0) {
                if (auto* mo = FindMeshObject(inst->ownerObjectHandle); mo && !mo->deletedInEngine) {
                    float elemMat[16]{};
                    if (ComputeMeshElementWorldMatrix(*mo, inst->ownerElementId, elemMat)) {
                        const float elemPos[3] = {elemMat[12], elemMat[13], elemMat[14]};
                        audioEngine_->SetSoundPos3D(inst->audioEngineVoiceId, elemPos);
                        continue;
                    }
                }
            }
            if (auto* owner = FindControlObject(inst->ownerObjectHandle); owner && !owner->deletedInEngine) {
                audioEngine_->SetSoundPos3D(inst->audioEngineVoiceId, owner->worldPos);
            }
        }
        for (uint32_t sh : finishedOneShots) {
            DestroySoundInstance(sh);
        }
        uint32_t listenerCamH = mod.activeCameraHandle;
        for (const auto& v : mod.views) {
            if (v.listenerActive && v.cameraId != 0) {
                listenerCamH = v.cameraId;
                break;
            }
        }
        if (auto* cam = FindCamera(listenerCamH)) {
            // RuntimeCamera::forward stores camera col2 (+Z back); camera looks along -forward
            // SRC: ChromeEngine2.c:24476-24482 (local_34 = -col2 before CSoundMixer::SetListenerOrientation)
            const float lookForward[3] = {-cam->forward[0], -cam->forward[1], -cam->forward[2]};
            audioEngine_->SetListener(cam->pos, lookForward, cam->up);
        }
    }

    // SRC: ChromeEngine2.c:17760 (CModule::Simulate: freezeGame skips OnFrame, physics, and timers)
    return mod.movieState.playing && !mod.movieState.paused && mod.movieState.freezeGame;
}

void RuntimeJniBridge::UpdateModuleWorld3D(RuntimeModule& mod, float dtSec) {
    // SRC: ChromeEngine2.c:17822 (CModule::Simulate: MeshObject animations run after OnFrame and before physics)
    if (dtSec < 0.0f) dtSec = 0.0f;

    // 1. Update MeshObject animations (primary + per-element layered channels) & TrackCamera playback
    // SRC: ChromeEngine2.c:17815-17828 (unImportance anim throttling), 52652-52660 (s_l_max_update_interval = 0.5f s),
    //      31098 (FUN_1002a420), 61530-61585 (FUN_1007d8d0/da10), 61686-61722 (FUN_1007dd10), 61808-61860 (FUN_1007e070)
    static constexpr float kMaxAnimUpdateIntervalSec = 0.5f; // ChromeEngine2.c:52652, 52660
    const float simNow = mod.timer.currentTimeSec;

    auto advanceChannel = [&](float stepDt,
                              const std::vector<RuntimeMeshAnimSeqEntry>& seqs,
                              int32_t activeSeqId,
                              float& currentFrame,
                              float& morphAlpha,
                              float morphTime,
                              float freqScale,
                              bool& playing,
                              bool looping,
                              int32_t& loopsRemaining,
                              bool& changed) -> bool {
        bool finished = false;
        if (morphAlpha < 1.0f) {
            if (morphTime > 0.001f) {
                morphAlpha = std::min(1.0f, morphAlpha + stepDt / morphTime);
            } else {
                morphAlpha = 1.0f;
            }
            changed = true;
        }
        if (playing && activeSeqId >= 0 && static_cast<size_t>(activeSeqId) < seqs.size()) {
            const auto& seq = seqs[static_cast<size_t>(activeSeqId)];
            const float deltaFrames = stepDt * seq.fps * freqScale;
            if (seq.lastFrame == seq.firstFrame) {
                currentFrame = static_cast<float>(seq.firstFrame);
                if (!looping) {
                    playing = false;
                    finished = true;
                }
                changed = true;
            } else if (seq.lastFrame > seq.firstFrame) {
                currentFrame += deltaFrames;
                if (currentFrame > static_cast<float>(seq.lastFrame)) {
                    const float span = static_cast<float>(seq.lastFrame - seq.firstFrame);
                    if (looping) {
                        currentFrame = static_cast<float>(seq.firstFrame) +
                                       std::fmod(currentFrame - static_cast<float>(seq.firstFrame), span);
                    } else if (loopsRemaining > 1) {
                        --loopsRemaining;
                        currentFrame = static_cast<float>(seq.firstFrame) +
                                       std::fmod(currentFrame - static_cast<float>(seq.firstFrame), span);
                    } else {
                        currentFrame = static_cast<float>(seq.lastFrame);
                        playing = false;
                        finished = true;
                    }
                }
                changed = true;
            } else {
                // Reversed sequence (firstFrame > lastFrame, +0xc == 1 in FUN_1007d8d0/FUN_1007da10)
                currentFrame -= deltaFrames;
                if (currentFrame < static_cast<float>(seq.lastFrame)) {
                    const float span = static_cast<float>(seq.firstFrame - seq.lastFrame);
                    if (looping) {
                        currentFrame = static_cast<float>(seq.firstFrame) -
                                       std::fmod(static_cast<float>(seq.firstFrame) - currentFrame, span);
                    } else if (loopsRemaining > 1) {
                        --loopsRemaining;
                        currentFrame = static_cast<float>(seq.firstFrame) -
                                       std::fmod(static_cast<float>(seq.firstFrame) - currentFrame, span);
                    } else {
                        currentFrame = static_cast<float>(seq.lastFrame);
                        playing = false;
                        finished = true;
                    }
                }
                changed = true;
            }
        }
        return finished;
    };

    std::vector<std::pair<uint32_t, int32_t>> finishedAnims;
    std::vector<RuntimeMeshObject*> meshesWithChildren;
    for (uint32_t h : mod.controlObjectIds) {
        auto* mo = FindMeshObject(h);
        if (!mo || mo->deletedInEngine) {
            continue;
        }
        // Static .map meshes have neither keyframe animation nor attached children (fast skip)
        // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.1
        if (mo->isStaticMapMesh && mo->childHandles.empty()) {
            continue;
        }
        if (!mo->childHandles.empty()) {
            meshesWithChildren.push_back(mo);
        }
        // SRC: Original/ChromeEngine2.dll:0x1007E293-0x1007E2A2 (CModelObject::UpdateAnim:
        //      test byte ptr [ecx+0x27C], 4 (EFlags._NO_ANIMATION); jne return)
        if ((mo->flags & 0x0004u) != 0u) {
            continue;
        }
        // Throttling distant animations by unImportance * 0.5f s (FPP _ALWAYS_ON_TOP 0x200 & near objects stay 100% full rate)
        // SRC: ChromeEngine2.c:17815-17828 (FUN_1000d930), 52652-52660 (s_l_max_update_interval = 0.5f s)
        float effDt = dtSec;
        if (mo->unImportance > 0.0f && (mo->flags & 0x0200u) == 0u && dtSec > 0.0f) {
            if (mo->lastAnimUpdateTimeSec < 0.0f || simNow < mo->lastAnimUpdateTimeSec) {
                mo->lastAnimUpdateTimeSec = simNow - dtSec;
            }
            const float elapsed = simNow - mo->lastAnimUpdateTimeSec;
            if (elapsed > 2.0f * kMaxAnimUpdateIntervalSec) {
                mo->lastAnimUpdateTimeSec = simNow;
                continue;
            }
            if (elapsed < mo->unImportance * kMaxAnimUpdateIntervalSec) {
                continue;
            }
            mo->lastAnimUpdateTimeSec = simNow;
            effDt = elapsed;
        } else {
            mo->lastAnimUpdateTimeSec = simNow;
        }

        const auto* mesh = GetCached3da(mo->meshAssetId);
        const int32_t elemCount = (mesh && !mesh->elements.empty()) ? static_cast<int32_t>(mesh->elements.size()) : 1;
        bool changed = false;
        const bool primaryWasPlaying = mo->anim.playing;
        if (advanceChannel(effDt,
                           mo->anim.sequences,
                           mo->anim.activeSeqId,
                           mo->anim.currentFrame,
                           mo->anim.morphAlpha,
                           mo->anim.morphTime,
                           mo->anim.freqScale,
                           mo->anim.playing,
                           mo->anim.looping,
                           mo->anim.loopsRemaining,
                           changed)) {
            finishedAnims.emplace_back(h, mo->anim.activeSeqId * elemCount + mo->anim.primaryElementIndex);
        }

        // Snapshot secondary channels that are playing on this tick before advancing them,
        // so FUN_1002a4e0 (0x1007E48D) can propagate playing ancestor frames to non-playing, non-blocked descendants.
        // SRC: Original/ChromeEngine2.dll:0x1007E48D, ChromeEngine2.c:31130-31144 (FUN_1002a4e0)
        std::vector<int32_t> playingSecondaryElems;
        for (const auto& [chIdx, chState] : mo->anim.elementChannels) {
            if (chState.playing) {
                playingSecondaryElems.push_back(chIdx);
            }
        }
        auto hasPlayingAncestor = [&](int32_t elemIdx, bool useSnapshot) -> bool {
            if (!mesh || elemIdx < 0 || static_cast<size_t>(elemIdx) >= mesh->elements.size()) {
                return false;
            }
            int32_t cur = mesh->elements[static_cast<size_t>(elemIdx)].parent_index;
            int guard = 0;
            while (cur >= 0 && static_cast<size_t>(cur) < mesh->elements.size() && guard++ < 64) {
                if (useSnapshot) {
                    if (std::find(playingSecondaryElems.begin(), playingSecondaryElems.end(), cur) !=
                        playingSecondaryElems.end()) {
                        return true;
                    }
                } else if (auto ancIt = mo->anim.elementChannels.find(cur);
                           ancIt != mo->anim.elementChannels.end() && ancIt->second.playing) {
                    return true;
                }
                if (mesh->elements[static_cast<size_t>(cur)].parent_index < 0) {
                    return useSnapshot ? primaryWasPlaying : mo->anim.playing;
                }
                cur = mesh->elements[static_cast<size_t>(cur)].parent_index;
            }
            return false;
        };

        // SRC: Original/ChromeEngine2.dll:0x1007E48D -> FUN_1002a4e0 (ChromeEngine2.c:31130-31144):
        // A playing ancestor overwrites child+0x128 when child+0x105 == 0 && child+0x106 != 0 (!movieBlocked).
        if (primaryWasPlaying || !playingSecondaryElems.empty()) {
            for (auto& [elemIdx, ch] : mo->anim.elementChannels) {
                if (!ch.playing && ch.hasManualFrame && !ch.movieBlocked &&
                    hasPlayingAncestor(elemIdx, true)) {
                    ch.hasManualFrame = false;
                    changed = true;
                }
            }
        }

        for (auto& [elemIdx, ch] : mo->anim.elementChannels) {
            const float effMorph = (ch.morphTime > 0.001f) ? ch.morphTime : mo->anim.morphTime;
            if (advanceChannel(effDt,
                               mo->anim.sequences,
                               ch.activeSeqId,
                               ch.currentFrame,
                               ch.morphAlpha,
                               effMorph,
                               ch.freqScale,
                               ch.playing,
                               ch.looping,
                               ch.loopsRemaining,
                               changed)) {
                const int32_t finishedSeqId = ch.activeSeqId;
                finishedAnims.emplace_back(h, finishedSeqId * elemCount + elemIdx);
                // SRC: Original/ChromeEngine2.dll:0x1007E35D-0x1007E48D (CModelObject::UpdateAnim),
                //      0x1002A350-0x1002A3E5 (CElement::UpdateLocalMatrix evaluates +0x128 even when +0x105 == 0),
                //      ChromeEngine2.c:31130-31144 (FUN_1002a4e0):
                // On finite-loop finish, +0x105=0, +0x114=prevSeq, +0x12C=lastFrame, +0x128=lastFrame, and if parent!=NULL
                // +0x118=parent->activeSeq. If an ancestor is playing, FUN_1002a4e0 overwrites +0x128 so child morphs back
                // to parent; if no ancestor is playing, +0x128 stays at lastFrame until overwritten by a later PlayAnim/SetFrame.
                if (mesh && elemIdx >= 0 && static_cast<size_t>(elemIdx) < mesh->elements.size()) {
                    const int32_t parentIdx = mesh->elements[static_cast<size_t>(elemIdx)].parent_index;
                    if (parentIdx >= 0) {
                        int32_t parentActiveSeqId = mo->anim.activeSeqId;
                        int32_t cur = parentIdx;
                        int guard = 0;
                        while (cur >= 0 && static_cast<size_t>(cur) < mesh->elements.size() && guard++ < 64) {
                            if (auto ancIt = mo->anim.elementChannels.find(cur);
                                ancIt != mo->anim.elementChannels.end() &&
                                (ancIt->second.playing || ancIt->second.hasManualFrame)) {
                                parentActiveSeqId = ancIt->second.activeSeqId;
                                break;
                            }
                            cur = mesh->elements[static_cast<size_t>(cur)].parent_index;
                        }
                        const bool ancestorPlaying = hasPlayingAncestor(elemIdx, false);
                        ch.activeSeqId = parentActiveSeqId;
                        if (effMorph > 0.001f) {
                            ch.prevSeqId = finishedSeqId;
                            ch.morphFromFrame = ch.currentFrame;
                            ch.morphAlpha = 0.0f;
                        } else {
                            ch.prevSeqId = -1;
                            ch.morphAlpha = 1.0f;
                        }
                        ch.hasManualFrame = !ancestorPlaying;
                    } else {
                        ch.hasManualFrame = true;
                        ch.prevSeqId = -1;
                        ch.morphAlpha = 1.0f;
                    }
                }
            }
        }
        for (auto& [elemIdx, pa] : mo->anim.proceduralAnims) {
            (void)elemIdx;
            if (pa.hasProceduralRot && pa.rotBlendT < 1.0f) {
                // SRC: ChromeEngine2.c:62263-62334 (FUN_1007f300 SLERP blend progression)
                // TODO(RE): verify exact rotBlendT step rate in CModelObject::Update
                if (mo->anim.morphTime > 0.001f) {
                    pa.rotBlendT = std::min(1.0f, pa.rotBlendT + effDt / mo->anim.morphTime);
                } else {
                    pa.rotBlendT = std::min(1.0f, pa.rotBlendT + effDt * pa.rotBlendSpeed);
                }
                changed = true;
            }
        }
        if (changed) {
            ++mo->anim.animRevision;
        }
    }
    for (RuntimeMeshObject* mo : meshesWithChildren) {
        if (!mo->deletedInEngine && !mo->childHandles.empty()) {
            // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080: propagate animated element transforms to attached children)
            SyncMeshElementAttachedChildren(*mo);
        }
    }
    for (const auto& [objH, seqId] : finishedAnims) {
        InvokeMeshAnimEndCallback(objH, seqId);
    }

    // 3. Update 3D sound positions & listener from active camera / view
    // SRC: ChromeEngine2.c:24468-24482 (negate camera col2 before SetListenerOrientation),
    //      63856-63930 (FUN_10085350/5440: element-attached sound uses element world matrix)
    if (audioEngine_) {
        std::vector<uint32_t> finishedOneShots;
        for (const auto& [sh, inst] : ownedSounds_) {
            if (!inst || inst->isWaveStream || inst->audioEngineVoiceId <= 0) continue;
            // SRC: ChromeEngine2.c:57701-57720 (FUN_100601e0: reap attached one-shot only when finished and not muted by module)
            if (!inst->loop && !inst->mutedByModule && !audioEngine_->IsSound3DPlaying(inst->audioEngineVoiceId)) {
                finishedOneShots.push_back(sh);
                continue;
            }
            if (inst->ownerObjectHandle == 0) continue;
            if (inst->ownerElementId >= 0) {
                if (auto* mo = FindMeshObject(inst->ownerObjectHandle); mo && !mo->deletedInEngine) {
                    float elemMat[16]{};
                    if (ComputeMeshElementWorldMatrix(*mo, inst->ownerElementId, elemMat)) {
                        const float elemPos[3] = {elemMat[12], elemMat[13], elemMat[14]};
                        audioEngine_->SetSoundPos3D(inst->audioEngineVoiceId, elemPos);
                        continue;
                    }
                }
            }
            if (auto* owner = FindControlObject(inst->ownerObjectHandle); owner && !owner->deletedInEngine) {
                audioEngine_->SetSoundPos3D(inst->audioEngineVoiceId, owner->worldPos);
            }
        }
        for (uint32_t sh : finishedOneShots) {
            DestroySoundInstance(sh);
        }
        uint32_t listenerCamH = mod.activeCameraHandle;
        for (const auto& v : mod.views) {
            if (v.listenerActive && v.cameraId != 0) {
                listenerCamH = v.cameraId;
                break;
            }
        }
        if (auto* cam = FindCamera(listenerCamH)) {
            // RuntimeCamera::forward stores camera col2 (+Z back); camera looks along -forward
            // SRC: ChromeEngine2.c:24476-24482 (local_34 = -col2 before CSoundMixer::SetListenerOrientation)
            const float lookForward[3] = {-cam->forward[0], -cam->forward[1], -cam->forward[2]};
            audioEngine_->SetListener(cam->pos, lookForward, cam->up);
        }
    }

    // 4. RE-032: Update broken glass shards & registered grass pushers
    // SRC: ChromeEngine2.c:155750-156150 (CFXBrokenGlassManager), 40800-41500 (CGrass pushers)
    mod.brokenGlassManager.Update(dtSec);
    if (!mod.grassSystem.Pushers().empty()) {
        for (const auto& p : mod.grassSystem.Pushers()) {
            if (p.isTransientDrop || p.meshObjHandle == 0) continue;
            if (const auto* mo = FindMeshObject(p.meshObjHandle); mo && !mo->deletedInEngine) {
                float pos[3] = {mo->worldPos[0], mo->worldPos[1], mo->worldPos[2]};
                if (p.meshElementIdx >= 0) {
                    float elemMat[16]{};
                    if (ComputeMeshElementWorldMatrix(*mo, p.meshElementIdx, elemMat)) {
                        pos[0] = elemMat[12];
                        pos[1] = elemMat[13];
                        pos[2] = elemMat[14];
                    }
                }
                mod.grassSystem.UpdatePusherPosition(p.meshObjHandle, p.meshElementIdx, pos);
            }
        }
    }
}

bool RuntimeJniBridge::InvokeModuleCameraEnvironmentChange(uint32_t modHandle, int32_t envType) {
    // SRC: JavaChromeEngine/Module.java:438 (OnCameraEnvironmentChange(int)), ChromeEngine2.c:38810-38960
    if (!env_ || modHandle == 0) return false;
    auto* mod = FindModule(modHandle);
    if (!mod || !mod->javaGlobalRef || mod->deletedInEngine) return false;
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(mod->javaGlobalRef);
    jclass cls = env->GetObjectClass(obj);
    if (!cls) return false;
    jmethodID mid = env->GetMethodID(cls, "OnCameraEnvironmentChange", "(I)V");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        return false;
    }
    if (!mid) return false;
    env->CallVoidMethod(obj, mid, static_cast<jint>(envType));
    if (env->ExceptionCheck() == JNI_TRUE) {
        RecordException("Module.OnCameraEnvironmentChange");
        return false;
    }
    return true;
}

bool RuntimeJniBridge::InvokeMeshOnGlassBreak(uint32_t meshObjHandle, int32_t elemIdx, bool isBullet, const float hitPos[3]) {
    // SRC: JavaChromeEngine/MeshObject.java:1695 (OnGlassBreak(int iMeshElement, boolean bBullet, Vector vPosition))
    if (!env_ || meshObjHandle == 0) return false;
    auto* mo = FindMeshObject(meshObjHandle);
    if (!mo || !mo->javaGlobalRef || mo->deletedInEngine) return false;
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(mo->javaGlobalRef);
    jclass cls = env->GetObjectClass(obj);
    if (!cls) return false;
    jmethodID mid = env->GetMethodID(cls, "OnGlassBreak", "(IZLVector;)V");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        return false;
    }
    if (!mid) return false;
    jobject jPos = static_cast<jobject>(CreateJavaVector(hitPos[0], hitPos[1], hitPos[2]));
    env->CallVoidMethod(obj, mid, static_cast<jint>(elemIdx), isBullet ? JNI_TRUE : JNI_FALSE, jPos);
    if (jPos) env->DeleteLocalRef(jPos);
    if (env->ExceptionCheck() == JNI_TRUE) {
        RecordException("MeshObject.OnGlassBreak");
        return false;
    }
    return true;
}

void RuntimeJniBridge::SetupModuleEnvCallbacks(RuntimeModule& mod) {
    // SRC: ChromeEngine2.c:155750-156150 (hide element flag 0x40 + disable collision + OnGlassBreak),
    //      156042/156471 (FUN_1002a080 element world matrix for shard transform & explosion bounds),
    //      28286 (FUN_10025d90), 108787 (ODE StaticObjects cache invalidation when element collision toggles)
    mod.brokenGlassManager.SetElementStateCallback([this](uint32_t meshObjH, int32_t elemIdx, bool hidden) {
        if (auto* mo = FindMeshObject(meshObjH)) {
            if (elemIdx >= 0 && static_cast<size_t>(elemIdx) < mo->hiddenElements.size()) {
                mo->hiddenElements[static_cast<size_t>(elemIdx)] = hidden;
            }
            if (elemIdx >= 0 && static_cast<size_t>(elemIdx) < mo->elementCollisionEnabled.size()) {
                mo->elementCollisionEnabled[static_cast<size_t>(elemIdx)] = !hidden;
            }
            if (auto* ownerMod = ResolveOwnerModule(mo); ownerMod && ownerMod->odeWorld) {
                ownerMod->odeWorld->InvalidateGeomTriCache();
            }
        }
    });
    mod.brokenGlassManager.SetElementMatrixCallback([this](uint32_t meshObjH, int32_t elemIdx, float outMat[16]) -> bool {
        if (auto* mo = FindMeshObject(meshObjH)) {
            return ComputeMeshElementWorldMatrix(*mo, elemIdx, outMat);
        }
        return false;
    });
    mod.brokenGlassManager.SetBreakCallback([this](uint32_t meshObjH, int32_t elemIdx, bool isBullet, const float hitPos[3]) {
        InvokeMeshOnGlassBreak(meshObjH, elemIdx, isBullet, hitPos);
    });
}

bool RuntimeJniBridge::RegisterCollisionAudioMovieNatives(std::string& outError) {
    JNIEnv* env = static_cast<JNIEnv*>(env_);

    // GameObject: Terrain, Trace, Spatial Queries, Audio, CMovieManager & FX stubs
    // SRC: code.pak (GameObject.class), ChromeEngine2.c:235620, 227450, 83005 (RE-027)
    static const JNINativeMethod kGameObjectWorldMethods[] = {
        // Terrain & Raycasting
        {const_cast<char*>("TerrainHeight"), const_cast<char*>("(FF)F"), reinterpret_cast<void*>(&JniTerrainHeight)},
        {const_cast<char*>("TerrainHeightNormal"), const_cast<char*>("(FFLVector;)F"), reinterpret_cast<void*>(&JniTerrainHeightNormal)},
        {const_cast<char*>("GetTerrainSize"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniGetTerrainSize)},
        {const_cast<char*>("AreTerrainFacesInExtents"), const_cast<char*>("(LVector;LVector;)Z"), reinterpret_cast<void*>(&JniAreTerrainFacesInExtents)},
        {const_cast<char*>("GetTerrainType"), const_cast<char*>("(FF)I"), reinterpret_cast<void*>(&JniGetTerrainType)},
        {const_cast<char*>("GetTerrainTypeSmooth"), const_cast<char*>("(FFI)I"), reinterpret_cast<void*>(&JniGetTerrainTypeSmooth)},
        {const_cast<char*>("SetTerrainType"), const_cast<char*>("(FFI)V"), reinterpret_cast<void*>(&JniSetTerrainType)},
        {const_cast<char*>("GetFacesTerrain"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGetFacesTerrain)},
        {const_cast<char*>("TerrainSetQuality"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniTerrainSetQuality)},
        {const_cast<char*>("TraceTerrain"), const_cast<char*>("(LVector;LVector;)LCollision;"), reinterpret_cast<void*>(&JniTraceTerrain)},
        {const_cast<char*>("TraceTrees"), const_cast<char*>("(LVector;LVector;)LCollision;"), reinterpret_cast<void*>(&JniTraceTrees)},
        {const_cast<char*>("RaytraceTree"), const_cast<char*>("(ILVector;LVector;LCollision;)Z"), reinterpret_cast<void*>(&JniRaytraceTree)},
        {const_cast<char*>("TraceObjects"), const_cast<char*>("(LVector;LVector;)LCollision;"), reinterpret_cast<void*>(&JniTraceObjects)},
        {const_cast<char*>("TraceObjectsExclude"), const_cast<char*>("(LVector;LVector;LControlObject;)LCollision;"), reinterpret_cast<void*>(&JniTraceObjectsExclude)},
        {const_cast<char*>("TraceObjectsWithFlags"), const_cast<char*>("(LVector;LVector;I)LCollision;"), reinterpret_cast<void*>(&JniTraceObjectsWithFlags)},
        {const_cast<char*>("TraceObjectsWithFlagsExclude"), const_cast<char*>("(LVector;LVector;LControlObject;I)LCollision;"), reinterpret_cast<void*>(&JniTraceObjectsWithFlagsExclude)},
        {const_cast<char*>("TraceObjectsWithFaceFlags"), const_cast<char*>("(LCollision;LVector;LVector;II)Z"), reinterpret_cast<void*>(&JniTraceObjectsWithFaceFlags1)},
        {const_cast<char*>("TraceObjectsWithFaceFlags"), const_cast<char*>("(LCollision;LVector;LVector;LControlObject;II)Z"), reinterpret_cast<void*>(&JniTraceObjectsWithFaceFlags2)},
        // Spatial & Name Queries
        {const_cast<char*>("GetObjectsByName"), const_cast<char*>("(Ljava/lang/String;)[LGameObject;"), reinterpret_cast<void*>(&JniGetObjectsByName)},
        {const_cast<char*>("GetObjectByName"), const_cast<char*>("(Ljava/lang/String;)LGameObject;"), reinterpret_cast<void*>(&JniGetObjectByNameStatic)},
        {const_cast<char*>("GetObjectsInRadiusOfClass"), const_cast<char*>("(LVector;FLjava/lang/String;)[LControlObject;"), reinterpret_cast<void*>(&JniGetObjectsInRadiusOfClass)},
        {const_cast<char*>("GetObjectsInRadiusFromClass"), const_cast<char*>("(LVector;FLjava/lang/String;)[LControlObject;"), reinterpret_cast<void*>(&JniGetObjectsInRadiusFromClassS)},
        {const_cast<char*>("GetObjectsInRadiusFromClass"), const_cast<char*>("(LVector;FI)[LControlObject;"), reinterpret_cast<void*>(&JniGetObjectsInRadiusFromClassI)},
        {const_cast<char*>("GetObjectsInRadiusOfFlagsFromClass"), const_cast<char*>("(LVector;FILjava/lang/String;)[LControlObject;"), reinterpret_cast<void*>(&JniGetObjectsInRadiusOfFlagsFromClass)},
        {const_cast<char*>("GetObjectsInExtents"), const_cast<char*>("(LVector;LVector;)[LControlObject;"), reinterpret_cast<void*>(&JniGetObjectsInExtents)},
        {const_cast<char*>("GetObjectsInFrustum"), const_cast<char*>("(LCamera;F)[LControlObject;"), reinterpret_cast<void*>(&JniGetObjectsInFrustum)},
        {const_cast<char*>("GetNearestObjectsInRadius"), const_cast<char*>("(LVector;F[LControlObject;ILControlObject;)I"), reinterpret_cast<void*>(&JniGetNearestObjectsInRadius)},
        {const_cast<char*>("GetNearestTreesInRadius"), const_cast<char*>("(LVector;F[II)I"), reinterpret_cast<void*>(&JniGetNearestTreesInRadius)},
        {const_cast<char*>("GetOnScreenVector"), const_cast<char*>("(LCamera;II)LVector;"), reinterpret_cast<void*>(&JniGetOnScreenVector)},
        {const_cast<char*>("TerrainBlocksMove"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniTerrainBlocksMove)},
        {const_cast<char*>("ObjectsBlockMove"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniObjectsBlockMove)},
        {const_cast<char*>("TreesBlockMove"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniTreesBlockMove)},
        {const_cast<char*>("GetObjectsVisibilityRangeBlend"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGetObjectsVisRangeBlend)},
        {const_cast<char*>("GetObjectsVisibilityRangeFade"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniGetObjectsVisRangeFade)},
        // Audio, Wave, Music & Settings
        {const_cast<char*>("LoadSoundTemplates"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniAudioLoadSoundTemplates)},
        {const_cast<char*>("SetDefaultSoundRanges"), const_cast<char*>("(FF)Z"), reinterpret_cast<void*>(&JniAudioSetDefaultRanges)},
        {const_cast<char*>("PlayMusic"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniAudioPlayMusic)},
        {const_cast<char*>("StopMusic"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniAudioStopMusic)},
        {const_cast<char*>("PlaySound"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniAudioPlaySoundS)},
        {const_cast<char*>("PlaySound"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniAudioPlaySoundSF)},
        {const_cast<char*>("PlaySound"), const_cast<char*>("(Ljava/lang/String;FF)V"), reinterpret_cast<void*>(&JniAudioPlaySoundSFF)},
        {const_cast<char*>("PlaySound"), const_cast<char*>("(Ljava/lang/String;LVector;)V"), reinterpret_cast<void*>(&JniAudioPlaySoundSV)},
        {const_cast<char*>("PlaySound"), const_cast<char*>("(Ljava/lang/String;FLVector;)V"), reinterpret_cast<void*>(&JniAudioPlaySoundSFV)},
        {const_cast<char*>("PlaySound"), const_cast<char*>("(Ljava/lang/String;LVector;FF)V"), reinterpret_cast<void*>(&JniAudioPlaySoundSVFF)},
        {const_cast<char*>("PlayWave"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniAudioPlayWave)},
        {const_cast<char*>("PlayWaveFromPos"), const_cast<char*>("(Ljava/lang/String;J)I"), reinterpret_cast<void*>(&JniAudioPlayWaveFromPos)},
        {const_cast<char*>("StopWave"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniAudioStopWave)},
        {const_cast<char*>("PauseWave"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniAudioPauseWave)},
        {const_cast<char*>("UnPauseWave"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniAudioUnPauseWave)},
        {const_cast<char*>("IsPlayingWave"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniAudioIsPlayingWave)},
        {const_cast<char*>("SetWaveVolume"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniAudioSetWaveVolumeStatic)},
        {const_cast<char*>("GetWaveVolume"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniAudioGetWaveVolumeStatic)},
        {const_cast<char*>("GetWaveDuration"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniAudioGetWaveDurationIStatic)},
        {const_cast<char*>("GetWaveDuration"), const_cast<char*>("(Ljava/lang/String;)F"), reinterpret_cast<void*>(&JniAudioGetWaveDurationS)},
        {const_cast<char*>("GetPlayingWavePos"), const_cast<char*>("(I)J"), reinterpret_cast<void*>(&JniAudioGetPlayingWavePos)},
        {const_cast<char*>("SetPlayingWavePos"), const_cast<char*>("(IJ)V"), reinterpret_cast<void*>(&JniAudioSetPlayingWavePos)},
        {const_cast<char*>("GetPlayingWaveLen"), const_cast<char*>("(I)J"), reinterpret_cast<void*>(&JniAudioGetPlayingWaveLen)},
        {const_cast<char*>("GetPlayingWaveTimePos"), const_cast<char*>("(I)D"), reinterpret_cast<void*>(&JniAudioGetPlayingWaveTimePos)},
        {const_cast<char*>("DeleteAllSounds"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniAudioDeleteAllSounds)},
        {const_cast<char*>("PurgeSound"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniAudioPurgeSound)},
        {const_cast<char*>("SetAudioFXVolume"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniSetAudioFXVolume)},
        {const_cast<char*>("GetAudioFXVolume"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGetAudioFXVolume)},
        {const_cast<char*>("SetAudioWaveVolume"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniSetAudioWaveVolume)},
        {const_cast<char*>("GetAudioWaveVolume"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGetAudioWaveVolume)},
        {const_cast<char*>("SetAudioCDVolume"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniSetAudioCDVolumeStatic)},
        {const_cast<char*>("GetAudioCDVolume"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGetAudioCDVolumeStatic)},
        {const_cast<char*>("SetAudioAPI"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniSetAudioAPI)},
        {const_cast<char*>("GetAudioAPI"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGetAudioAPI)},
        {const_cast<char*>("SetAudioMixFrequency"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniSetAudioMixFreq)},
        {const_cast<char*>("GetAudioMixFrequency"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGetAudioMixFreq)},
        {const_cast<char*>("SetAudioChannels"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniSetAudioChannels)},
        {const_cast<char*>("GetAudioChannels"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniGetAudioChannels)},
        {const_cast<char*>("AudioUseEAX"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniAudioUseEAX)},
        {const_cast<char*>("IsAudioUsingEAX"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniIsAudioUsingEAX)},
        {const_cast<char*>("AudioSetExtraSounds01"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniAudioSetExtra01)},
        {const_cast<char*>("IsAudioPlayingExtraSounds01"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniIsAudioExtra01)},
        {const_cast<char*>("ApplyAudioSettings"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniApplyAudioSettings)},
        {const_cast<char*>("SaveAudioSettings"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniSaveAudioSettings)},
        {const_cast<char*>("SetSoundEnvironment"), const_cast<char*>("(IF)I"), reinterpret_cast<void*>(&JniAudioSetSoundEnvStub)},
        {const_cast<char*>("SoundSaveState"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniAudioSaveState)},
        {const_cast<char*>("SoundLoadState"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniAudioLoadState)},
        // CMovieManager (12 methods)
        {const_cast<char*>("PlayMovie"), const_cast<char*>("(Ljava/lang/String;ZZ)Z"), reinterpret_cast<void*>(&JniPlayMovie)},
        {const_cast<char*>("PlayMovieNoStop"), const_cast<char*>("(Ljava/lang/String;ZZ)Z"), reinterpret_cast<void*>(&JniPlayMovieNoStop)},
        {const_cast<char*>("StopMovie"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniStopMovie)},
        {const_cast<char*>("StopMovieUpdateToEnd"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniStopMovieUpdateToEnd)},
        {const_cast<char*>("PauseMovie"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniPauseMovie)},
        {const_cast<char*>("IsMoviePlaying"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniIsMoviePlaying)},
        {const_cast<char*>("GetMovieLength"), const_cast<char*>("(Ljava/lang/String;)F"), reinterpret_cast<void*>(&JniGetMovieLength)},
        {const_cast<char*>("SetMovieView"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniSetMovieView)},
        {const_cast<char*>("GetMovieObject"), const_cast<char*>("(Ljava/lang/String;)LControlObject;"), reinterpret_cast<void*>(&JniGetMovieObject)},
        {const_cast<char*>("SaveMovieState"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniMovieSaveState)},
        {const_cast<char*>("LoadMovieState"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniMovieLoadState)},
        {const_cast<char*>("UpdateMovieState"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniMovieUpdateState)},
        // FX / Particle / Rain / TerrainTrace methods are registered in jni_fx.cpp (RE-031)
    };
    if (!RegisterClassNativesLocal(env, "GameObject", kGameObjectWorldMethods, std::size(kGameObjectWorldMethods), outError)) {
        return false;
    }

    // ControlObject: upgrade Trace, UpdatePhysics, TakeDamage & 3D Sound (AlignToGround lives in jni_control_object.cpp)
    static const JNINativeMethod kControlObjectWorldMethods[] = {
        {const_cast<char*>("CheckTrace"), const_cast<char*>("(LControlObject;LVector;LVector;)Z"), reinterpret_cast<void*>(&JniCoCheckTrace)},
        {const_cast<char*>("CheckTraceAbsolute"), const_cast<char*>("(LControlObject;LVector;LVector;)Z"), reinterpret_cast<void*>(&JniCoCheckTraceAbsolute)},
        {const_cast<char*>("UpdatePhysics"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoUpdatePhysics)},
        {const_cast<char*>("UpdatePhysicsOnlyGW"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCoUpdatePhysics)},
        {const_cast<char*>("TakeDamage"), const_cast<char*>("(FFLGameObject;LVector;LVector;I)V"), reinterpret_cast<void*>(&JniCoTakeDamage6)},
        {const_cast<char*>("TakeDamage"), const_cast<char*>("(FFLGameObject;LVector;LVector;II)V"), reinterpret_cast<void*>(&JniCoTakeDamage7)},
        {const_cast<char*>("AttachSound"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniCoAttachSound1)},
        {const_cast<char*>("AttachSound"), const_cast<char*>("(Ljava/lang/String;FF)I"), reinterpret_cast<void*>(&JniCoAttachSound3)},
        {const_cast<char*>("AttachOneShotSound"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniCoAttachOneShot1)},
        {const_cast<char*>("AttachOneShotSound"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniCoAttachOneShot2)},
        {const_cast<char*>("AttachOneShotSound"), const_cast<char*>("(Ljava/lang/String;FF)V"), reinterpret_cast<void*>(&JniCoAttachOneShot3)},
        {const_cast<char*>("PlaySound"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoPlaySound)},
        {const_cast<char*>("StopSound"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoStopSound)},
        {const_cast<char*>("IsSoundPlaying"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniCoIsSoundPlaying)},
        {const_cast<char*>("SetSoundFreq"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniCoSetSoundFreq)},
        {const_cast<char*>("SetSoundVolume"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniCoSetSoundVolume)},
        {const_cast<char*>("DetachSound"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniCoDetachSound)},
        {const_cast<char*>("DetachAllSounds"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniCoDetachAllSounds)},
    };
    if (!RegisterClassNativesLocal(env, "ControlObject", kControlObjectWorldMethods, std::size(kControlObjectWorldMethods), outError)) {
        return false;
    }

    return true;
}

} // namespace chrome::jvm
