#include "jvm/jni_bridge.h"

#include "core/diagnostics.h"
#include "jvm/jni_internal.h"
#include "level/mesh_3da_loader.h"
#include "level/skin_loader.h"
#include "renderer/material_loader.h"
#include "scene/runtime_camera.h"
#include "script/script_parser.h"

#include <jni.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace chrome::jvm {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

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

std::string NormalizeRelPath(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    while (s.find("//") != std::string::npos) {
        s.replace(s.find("//"), 2, "/");
    }
    while (!s.empty() && s.front() == '/') {
        s.erase(s.begin());
    }
    if (s.size() >= 2 && s[0] == '.' && s[1] == '/') {
        s.erase(0, 2);
    }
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

inline chrome::scene::RuntimeCamera ToSceneCamera(const RuntimeCamera& cam, float aspect) {
    // SRC: ChromeEngine2.c:65180-65740 (FUN_10090320, FUN_10203290), Camera.java:1-169 (RE-027)
    chrome::scene::RuntimeCamera sc{};
    sc.world_matrix[0] = cam.right[0];
    sc.world_matrix[1] = cam.right[1];
    sc.world_matrix[2] = cam.right[2];
    sc.world_matrix[3] = 0.0f;
    sc.world_matrix[4] = cam.up[0];
    sc.world_matrix[5] = cam.up[1];
    sc.world_matrix[6] = cam.up[2];
    sc.world_matrix[7] = 0.0f;
    sc.world_matrix[8] = cam.forward[0];
    sc.world_matrix[9] = cam.forward[1];
    sc.world_matrix[10] = cam.forward[2];
    sc.world_matrix[11] = 0.0f;
    sc.world_matrix[12] = cam.pos[0];
    sc.world_matrix[13] = cam.pos[1];
    sc.world_matrix[14] = cam.pos[2];
    sc.world_matrix[15] = 1.0f;
    // SRC: ChromeEngine2.c:65317-65339 (FUN_1009056a -> FUN_1009068f perspective FUN_102174e0 ignores farZoom +0x414),
    //      JavaChromeGame/CameraPlayer.java:2585-2590 (SetZoomDo already sets zoomed fovDeg via SetFOV before SetFarZoom)
    sc.fov_deg = std::clamp(cam.fovDeg, 0.1f, 175.0f);
    sc.base_fov = cam.baseFovDeg;
    sc.far_zoom = cam.farZoom;
    sc.clip_near = cam.clipNear;
    sc.clip_far = cam.clipFar;
    sc.aspect = (aspect > 1e-4f) ? aspect : (4.0f / 3.0f);
    return sc;
}

inline void SyncFromSceneCamera(const chrome::scene::RuntimeCamera& sc, RuntimeCamera& cam) {
    const auto r = sc.GetRightVector();
    const auto u = sc.GetUpVector();
    const auto f = sc.GetForwardVector();
    const auto p = sc.GetPosition();
    cam.right[0] = r.x; cam.right[1] = r.y; cam.right[2] = r.z;
    cam.up[0] = u.x; cam.up[1] = u.y; cam.up[2] = u.z;
    cam.forward[0] = f.x; cam.forward[1] = f.y; cam.forward[2] = f.z;
    cam.pos[0] = p.x; cam.pos[1] = p.y; cam.pos[2] = p.z;
}

inline void BuildObjectWorldMatrix(const RuntimeControlObject& co, float outM[16]) {
    outM[0] = co.basisRight[0] * co.scale[0];
    outM[1] = co.basisRight[1] * co.scale[0];
    outM[2] = co.basisRight[2] * co.scale[0];
    outM[3] = 0.0f;
    outM[4] = co.basisUp[0] * co.scale[1];
    outM[5] = co.basisUp[1] * co.scale[1];
    outM[6] = co.basisUp[2] * co.scale[1];
    outM[7] = 0.0f;
    outM[8] = co.basisForward[0] * co.scale[2];
    outM[9] = co.basisForward[1] * co.scale[2];
    outM[10] = co.basisForward[2] * co.scale[2];
    outM[11] = 0.0f;
    outM[12] = co.worldPos[0];
    outM[13] = co.worldPos[1];
    outM[14] = co.worldPos[2];
    outM[15] = 1.0f;
}

inline void TransformPointMat4(const float m[16], const float inPt[3], float outPt[3]) {
    outPt[0] = m[0] * inPt[0] + m[4] * inPt[1] + m[8] * inPt[2] + m[12];
    outPt[1] = m[1] * inPt[0] + m[5] * inPt[1] + m[9] * inPt[2] + m[13];
    outPt[2] = m[2] * inPt[0] + m[6] * inPt[1] + m[10] * inPt[2] + m[14];
}

inline void TransformDirMat4(const float m[16], const float inV[3], float outV[3]) {
    outV[0] = m[0] * inV[0] + m[4] * inV[1] + m[8] * inV[2];
    outV[1] = m[1] * inV[0] + m[5] * inV[1] + m[9] * inV[2];
    outV[2] = m[2] * inV[0] + m[6] * inV[1] + m[10] * inV[2];
}

inline void MulMat4ColMajorLocal(const float a[16], const float b[16], float out[16]) {
    float r[16];
    for (int c = 0; c < 4; ++c) {
        for (int row = 0; row < 4; ++row) {
            r[c * 4 + row] = a[0 * 4 + row] * b[c * 4 + 0] +
                             a[1 * 4 + row] * b[c * 4 + 1] +
                             a[2 * 4 + row] * b[c * 4 + 2] +
                             a[3 * 4 + row] * b[c * 4 + 3];
        }
    }
    std::memcpy(out, r, sizeof(r));
}

inline bool NormalizeVec3Local(float v[3]) {
    const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len <= 1e-6f) {
        return false;
    }
    const float inv = 1.0f / len;
    v[0] *= inv;
    v[1] *= inv;
    v[2] *= inv;
    return true;
}

inline float DotVec3Local(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline void InvertRigidMat4ColMajor(const float m[16], float outInv[16]) {
    float r0[3] = {m[0], m[1], m[2]};
    float r1[3] = {m[4], m[5], m[6]};
    float r2[3] = {m[8], m[9], m[10]};
    if (!NormalizeVec3Local(r0)) { r0[0] = 1.0f; r0[1] = 0.0f; r0[2] = 0.0f; }
    if (!NormalizeVec3Local(r1)) { r1[0] = 0.0f; r1[1] = 1.0f; r1[2] = 0.0f; }
    if (!NormalizeVec3Local(r2)) { r2[0] = 0.0f; r2[1] = 0.0f; r2[2] = 1.0f; }
    const float t[3] = {m[12], m[13], m[14]};
    outInv[0] = r0[0]; outInv[1] = r1[0]; outInv[2] = r2[0]; outInv[3] = 0.0f;
    outInv[4] = r0[1]; outInv[5] = r1[1]; outInv[6] = r2[1]; outInv[7] = 0.0f;
    outInv[8] = r0[2]; outInv[9] = r1[2]; outInv[10] = r2[2]; outInv[11] = 0.0f;
    outInv[12] = -DotVec3Local(r0, t);
    outInv[13] = -DotVec3Local(r1, t);
    outInv[14] = -DotVec3Local(r2, t);
    outInv[15] = 1.0f;
}

inline bool InvertAffineMat4ColMajor(const float m[16], float outInv[16]) {
    // SRC: ChromeEngine2.c:30885-30916 (FUN_10029ff0: localMat = Inv(parentWorld) * worldMat)
    const float a00 = m[0], a01 = m[4], a02 = m[8];
    const float a10 = m[1], a11 = m[5], a12 = m[9];
    const float a20 = m[2], a21 = m[6], a22 = m[10];
    const float c00 = a11 * a22 - a12 * a21;
    const float c01 = -(a10 * a22 - a12 * a20);
    const float c02 = a10 * a21 - a11 * a20;
    const float det = a00 * c00 + a01 * c01 + a02 * c02;
    if (!std::isfinite(det) || std::fabs(det) <= 1e-8f) {
        return false;
    }
    const float invDet = 1.0f / det;
    outInv[0] = c00 * invDet;
    outInv[4] = -(a01 * a22 - a02 * a21) * invDet;
    outInv[8] =  (a01 * a12 - a02 * a11) * invDet;
    outInv[1] = c01 * invDet;
    outInv[5] =  (a00 * a22 - a02 * a20) * invDet;
    outInv[9] = -(a00 * a12 - a02 * a10) * invDet;
    outInv[2] = c02 * invDet;
    outInv[6] = -(a00 * a21 - a01 * a20) * invDet;
    outInv[10] = (a00 * a11 - a01 * a10) * invDet;
    outInv[3] = outInv[7] = outInv[11] = 0.0f;
    outInv[12] = -(outInv[0] * m[12] + outInv[4] * m[13] + outInv[8]  * m[14]);
    outInv[13] = -(outInv[1] * m[12] + outInv[5] * m[13] + outInv[9]  * m[14]);
    outInv[14] = -(outInv[2] * m[12] + outInv[6] * m[13] + outInv[10] * m[14]);
    outInv[15] = 1.0f;
    return true;
}

void BuildUpForwardPosMat4(const float upIn[3],
                           const float fwdIn[3],
                           const float posIn[3],
                           float outMat[16]) {
    // SRC: ChromeEngine2.c:272767-272815 (FUN_10203290: right = norm(up x fwd), up = norm(fwd x right), fwd = norm(fwd), pos)
    auto normalize3 = [](float v[3], float fx, float fy, float fz) {
        const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        if (l > 1e-6f) {
            v[0] /= l; v[1] /= l; v[2] /= l;
        } else {
            v[0] = fx; v[1] = fy; v[2] = fz;
        }
    };
    float f[3] = {fwdIn[0], fwdIn[1], fwdIn[2]};
    normalize3(f, 0.0f, 0.0f, 1.0f);
    float r[3] = {
        upIn[1] * f[2] - f[1] * upIn[2],
        f[0] * upIn[2] - upIn[0] * f[2],
        upIn[0] * f[1] - f[0] * upIn[1]
    };
    normalize3(r, 1.0f, 0.0f, 0.0f);
    float u[3] = {
        f[1] * r[2] - r[1] * f[2],
        r[0] * f[2] - f[0] * r[2],
        f[0] * r[1] - r[0] * f[1]
    };
    normalize3(u, 0.0f, 1.0f, 0.0f);
    outMat[0]  = r[0];   outMat[1]  = r[1];   outMat[2]  = r[2];   outMat[3]  = 0.0f;
    outMat[4]  = u[0];   outMat[5]  = u[1];   outMat[6]  = u[2];   outMat[7]  = 0.0f;
    outMat[8]  = f[0];   outMat[9]  = f[1];   outMat[10] = f[2];   outMat[11] = 0.0f;
    outMat[12] = posIn[0]; outMat[13] = posIn[1]; outMat[14] = posIn[2]; outMat[15] = 1.0f;
}

void BuildAxisAngleDegMat4(const float axisIn[3], float angleDeg, float outMat[16]) {
    // SRC: ChromeEngine2.c:57087-57116 (FUN_1005bbe0: column-major axis-angle rotation in degrees)
    outMat[0] = 1.0f; outMat[1] = 0.0f; outMat[2] = 0.0f; outMat[3] = 0.0f;
    outMat[4] = 0.0f; outMat[5] = 1.0f; outMat[6] = 0.0f; outMat[7] = 0.0f;
    outMat[8] = 0.0f; outMat[9] = 0.0f; outMat[10] = 1.0f; outMat[11] = 0.0f;
    outMat[12] = 0.0f; outMat[13] = 0.0f; outMat[14] = 0.0f; outMat[15] = 1.0f;
    const float len = std::sqrt(axisIn[0] * axisIn[0] + axisIn[1] * axisIn[1] + axisIn[2] * axisIn[2]);
    if (len < 1e-6f) {
        return;
    }
    const float x = axisIn[0] / len;
    const float y = axisIn[1] / len;
    const float z = axisIn[2] / len;
    const float rad = angleDeg * kDegToRad;
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float omc = 1.0f - c;
    outMat[0]  = x * x * omc + c;
    outMat[1]  = x * y * omc + z * s;
    outMat[2]  = x * z * omc - y * s;
    outMat[4]  = x * y * omc - z * s;
    outMat[5]  = y * y * omc + c;
    outMat[6]  = y * z * omc + x * s;
    outMat[8]  = x * z * omc + y * s;
    outMat[9]  = y * z * omc - x * s;
    outMat[10] = z * z * omc + c;
}

// Quaternion helpers for RotateElementWithAnim / BoneRotate
// SRC: ChromeEngine2.c:62263-62407 (FUN_1007f300, FUN_1007f4e0), FUN_10204690 (Mat->Quat), FUN_10204880 (Slerp)
void NormalizeQuat(float q[4]) {
    const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (len > 1e-6f) {
        const float inv = 1.0f / len;
        q[0] *= inv; q[1] *= inv; q[2] *= inv; q[3] *= inv;
    } else {
        q[0] = 0.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 1.0f;
    }
}

void Mat4ToQuat(const float m[16], float q[4]) {
    // Column-major 3x3 upper-left block: R(row, col) = m[col * 4 + row]
    const float m00 = m[0], m10 = m[1], m20 = m[2];
    const float m01 = m[4], m11 = m[5], m21 = m[6];
    const float m02 = m[8], m12 = m[9], m22 = m[10];
    const float trace = m00 + m11 + m22;
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (m21 - m12) / s;
        q[1] = (m02 - m20) / s;
        q[2] = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q[3] = (m21 - m12) / s;
        q[0] = 0.25f * s;
        q[1] = (m01 + m10) / s;
        q[2] = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q[3] = (m02 - m20) / s;
        q[0] = (m01 + m10) / s;
        q[1] = 0.25f * s;
        q[2] = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q[3] = (m10 - m01) / s;
        q[0] = (m02 + m20) / s;
        q[1] = (m12 + m21) / s;
        q[2] = 0.25f * s;
    }
    NormalizeQuat(q);
}

void QuatToMat4(const float qIn[4], float outMat[16]) {
    float q[4] = {qIn[0], qIn[1], qIn[2], qIn[3]};
    NormalizeQuat(q);
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;

    outMat[0]  = 1.0f - 2.0f * (yy + zz);
    outMat[1]  = 2.0f * (xy + wz);
    outMat[2]  = 2.0f * (xz - wy);
    outMat[3]  = 0.0f;

    outMat[4]  = 2.0f * (xy - wz);
    outMat[5]  = 1.0f - 2.0f * (xx + zz);
    outMat[6]  = 2.0f * (yz + wx);
    outMat[7]  = 0.0f;

    outMat[8]  = 2.0f * (xz + wy);
    outMat[9]  = 2.0f * (yz - wx);
    outMat[10] = 1.0f - 2.0f * (xx + yy);
    outMat[11] = 0.0f;

    outMat[12] = 0.0f;
    outMat[13] = 0.0f;
    outMat[14] = 0.0f;
    outMat[15] = 1.0f;
}

void QuatMul(const float a[4], const float b[4], float out[4]) {
    // SRC: ChromeEngine2.c:62316-62328 (FUN_1007f300 Hamilton product qNew * qTarget)
    const float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    const float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    const float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    const float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    out[0] = x; out[1] = y; out[2] = z; out[3] = w;
    NormalizeQuat(out);
}

void QuatSlerp(const float a[4], const float bIn[4], float t, float out[4]) {
    // SRC: ChromeEngine2.c:62263-62334 (FUN_10204880 SLERP)
    float b[4] = {bIn[0], bIn[1], bIn[2], bIn[3]};
    float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (dot < 0.0f) {
        dot = -dot;
        b[0] = -b[0]; b[1] = -b[1]; b[2] = -b[2]; b[3] = -b[3];
    }
    const float clampedT = std::clamp(t, 0.0f, 1.0f);
    if (dot > 0.9995f) {
        for (int i = 0; i < 4; ++i) {
            out[i] = a[i] + (b[i] - a[i]) * clampedT;
        }
        NormalizeQuat(out);
        return;
    }
    const float theta = std::acos(std::clamp(dot, -1.0f, 1.0f));
    const float sinTheta = std::sin(theta);
    const float wA = std::sin((1.0f - clampedT) * theta) / sinTheta;
    const float wB = std::sin(clampedT * theta) / sinTheta;
    for (int i = 0; i < 4; ++i) {
        out[i] = a[i] * wA + b[i] * wB;
    }
    NormalizeQuat(out);
}

void ApplyProceduralRotToLocalMat(const RuntimeMeshAnimState& anim, int32_t elemId, float localMat[16]) {
    // SRC: ChromeEngine2.c:62263-62407 (FUN_1007f300, FUN_1007f4e0), 31148-31161 (FUN_1002a530),
    //      JavaChromeEngine/Enums/EAnimType.java:5 (_OFF=0x00 disables procedural anim so RotateElement controls element)
    auto it = anim.proceduralAnims.find(elemId);
    if (it == anim.proceduralAnims.end() || !it->second.hasProceduralRot || it->second.animType == 0u) {
        return;
    }
    const auto& pa = it->second;
    float qCur[4];
    if (pa.rotBlendT >= 1.0f) {
        std::memcpy(qCur, pa.qTarget, sizeof(qCur));
    } else {
        QuatSlerp(pa.qPrev, pa.qTarget, pa.rotBlendT, qCur);
    }
    float rotMat[16]{};
    QuatToMat4(qCur, rotMat);
    float combined[16]{};
    MulMat4ColMajorLocal(localMat, rotMat, combined);
    std::memcpy(localMat, combined, sizeof(combined));
}

void ApplyElementProceduralRotation(RuntimeJniBridge& b,
                                    RuntimeMeshObject& mo,
                                    int32_t elemId,
                                    const float axis[3],
                                    float angleDeg,
                                    bool relative) {
    // SRC: ChromeEngine2.c:62263-62334 (FUN_1007f300), 62335-62407 (FUN_1007f4e0)
    const auto* mesh = b.GetCached3da(mo.meshAssetId);
    if (!mesh || elemId < 0 || static_cast<size_t>(elemId) >= mesh->elements.size()) {
        return;
    }
    auto& pa = mo.anim.proceduralAnims[elemId];
    if (pa.hasProceduralRot) {
        if (pa.rotBlendT >= 1.0f) {
            std::memcpy(pa.qPrev, pa.qTarget, sizeof(pa.qPrev));
        } else {
            float cur[4]{};
            QuatSlerp(pa.qPrev, pa.qTarget, pa.rotBlendT, cur);
            std::memcpy(pa.qPrev, cur, sizeof(pa.qPrev));
        }
    } else {
        pa.qPrev[0] = 0.0f; pa.qPrev[1] = 0.0f; pa.qPrev[2] = 0.0f; pa.qPrev[3] = 1.0f;
        pa.qTarget[0] = 0.0f; pa.qTarget[1] = 0.0f; pa.qTarget[2] = 0.0f; pa.qTarget[3] = 1.0f;
    }

    float rotMat[16]{};
    BuildAxisAngleDegMat4(axis, angleDeg, rotMat);
    float qNew[4]{};
    Mat4ToQuat(rotMat, qNew);

    if (!relative) {
        std::memcpy(pa.qTarget, qNew, sizeof(pa.qTarget));
    } else {
        float qRes[4]{};
        QuatMul(qNew, pa.qTarget, qRes);
        std::memcpy(pa.qTarget, qRes, sizeof(pa.qTarget));
    }

    // TODO(RE): verify exact rotBlendT step rate in CModelObject::Update; close immediately when morphTime <= 0.001f
    pa.rotBlendT = (mo.anim.morphTime > 0.001f) ? 0.0f : 1.0f;
    pa.hasProceduralRot = true;
    ++mo.anim.animRevision;
    if (!mo.childHandles.empty()) {
        b.SyncMeshElementAttachedChildren(mo);
    }
}

bool ComputeElementLocalMatrix(RuntimeJniBridge& b,
                               const RuntimeMeshObject& mo,
                               int32_t elemId,
                               float outLocalMat[16]);

void SetElementAnimTypeRecursive(RuntimeJniBridge& b,
                                 const chrome::level::Runtime3daMesh* mesh,
                                 RuntimeMeshObject& mo,
                                 int32_t elemId,
                                 uint8_t animType,
                                 bool recursive) {
    // SRC: ChromeEngine2.c:31148-31161 (FUN_1002a530), 62409-62442 (FUN_1007f6d0/FUN_1007f710),
    //      31245-31317 (FUN_1002a6b0 -> FUN_1002a970 writes animated/procedural local matrix into elem+0x14;
    //      switching to EAnimType._OFF=0 stops overwriting elem+0x14 so it retains its last animated pose,
    //      while re-enabling _SEQUENCE/_TRANSFORM resumes overwriting elem+0x14 from tracks+procedural)
    if (!mesh || elemId < 0 || static_cast<size_t>(elemId) >= mesh->elements.size()) {
        return;
    }
    std::vector<int32_t> stack;
    stack.push_back(elemId);
    while (!stack.empty()) {
        const int32_t cur = stack.back();
        stack.pop_back();
        auto& pa = mo.anim.proceduralAnims[cur];
        if (animType == 0u) {
            // Preserve last animated/procedural pose in elementLocalOverrides before disabling anim
            // so subsequent incremental RotateElement(fAngle - m_fLastAngle) continues from the exact pose.
            if (pa.hasProceduralRot && pa.animType != 0u) {
                std::array<float, 16> bakedLocal{};
                if (ComputeElementLocalMatrix(b, mo, cur, bakedLocal.data())) {
                    mo.anim.elementLocalOverrides[cur] = bakedLocal;
                }
                pa.hasProceduralRot = false;
                pa.rotBlendT = 1.0f;
                pa.qPrev[0] = 0.0f; pa.qPrev[1] = 0.0f; pa.qPrev[2] = 0.0f; pa.qPrev[3] = 1.0f;
                pa.qTarget[0] = 0.0f; pa.qTarget[1] = 0.0f; pa.qTarget[2] = 0.0f; pa.qTarget[3] = 1.0f;
            }
        } else {
            // Re-enabling sequence/transform animation resumes evaluating tracks + proceduralAnims
            mo.anim.elementLocalOverrides.erase(cur);
        }
        pa.animType = animType;
        if (recursive) {
            for (size_t i = 0; i < mesh->elements.size(); ++i) {
                if (mesh->elements[i].parent_index == cur && mesh->elements[i].type == 1u) {
                    stack.push_back(static_cast<int32_t>(i));
                }
            }
        }
    }
    ++mo.anim.animRevision;
}

void GetEffectiveElementBox(const RuntimeMeshObject& mo,
                            const chrome::level::Runtime3daMesh& mesh,
                            int32_t elemId,
                            float outMin[3],
                            float outMax[3]) {
    // SRC: ChromeEngine2.c:63008-63033 (FUN_100802d0: per-instance mutable elem+0x1cc box[6])
    const size_t idx = static_cast<size_t>(elemId);
    if (idx < mo.elementLocalBoxes.size()) {
        outMin[0] = mo.elementLocalBoxes[idx][0];
        outMin[1] = mo.elementLocalBoxes[idx][1];
        outMin[2] = mo.elementLocalBoxes[idx][2];
        outMax[0] = mo.elementLocalBoxes[idx][3];
        outMax[1] = mo.elementLocalBoxes[idx][4];
        outMax[2] = mo.elementLocalBoxes[idx][5];
    } else {
        const auto& el = mesh.elements[idx];
        outMin[0] = el.bbox_min[0]; outMin[1] = el.bbox_min[1]; outMin[2] = el.bbox_min[2];
        outMax[0] = el.bbox_max[0]; outMax[1] = el.bbox_max[1]; outMax[2] = el.bbox_max[2];
    }
}

bool HasActiveSecondaryAnimChannel(const RuntimeMeshAnimState& anim) {
    // SRC: ChromeEngine2.c:31098-31126 (FUN_1002a420), Original/ChromeEngine2.dll:0x1007E35D-0x1007E3D6 & 0x1007E498-0x1007E4C5
    if (!anim.elementLocalOverrides.empty() || anim.HasAnyProceduralRotation()) {
        return true;
    }
    for (const auto& [chElemIdx, ch] : anim.elementChannels) {
        (void)chElemIdx;
        if (ch.hasManualFrame || (ch.playing && ch.activeSeqId >= 0) ||
            (!ch.playing && ch.morphAlpha < 0.999f && ch.prevSeqId >= 0)) {
            return true;
        }
    }
    return false;
}

void ResolveEffectiveElementAnimState(const chrome::level::Runtime3daMesh& baseMesh,
                                      const RuntimeMeshAnimState& anim,
                                      int32_t elemIdx,
                                      int32_t& outSeqId,
                                      float& outFrame,
                                      int32_t& outPrevSeqId,
                                      float& outMorphFrom,
                                      float& outMorphAlpha) {
    // SRC: ChromeEngine2.c:31098-31126 (FUN_1002a420), 31245-31268 (FUN_1002a6b0),
    //      Original/ChromeEngine2.dll:0x1007E35D-0x1007E3D6 & 0x1007E498-0x1007E4C5
    outSeqId = anim.activeSeqId;
    outFrame = (anim.activeSeqId >= 0 || anim.hasManualFrame) ? anim.currentFrame : 0.0f;
    outPrevSeqId = anim.prevSeqId;
    outMorphFrom = anim.morphFromFrame;
    outMorphAlpha = anim.morphAlpha;

    bool hasMorphBack = false;
    int32_t morphBackPrevSeqId = -1;
    float morphBackFromFrame = 0.0f;
    float morphBackAlpha = 1.0f;

    int32_t cur = elemIdx;
    int guard = 0;
    while (cur >= 0 && static_cast<size_t>(cur) < baseMesh.elements.size() && guard++ < 64) {
        if (auto it = anim.elementChannels.find(cur); it != anim.elementChannels.end()) {
            const auto& ch = it->second;
            if (ch.hasManualFrame || (ch.playing && ch.activeSeqId >= 0)) {
                outSeqId = ch.activeSeqId;
                outFrame = ch.currentFrame;
                outPrevSeqId = ch.prevSeqId;
                outMorphFrom = ch.morphFromFrame;
                outMorphAlpha = ch.morphAlpha;
                break;
            }
            if (!hasMorphBack && !ch.playing && ch.morphAlpha < 0.999f && ch.prevSeqId >= 0) {
                hasMorphBack = true;
                morphBackPrevSeqId = ch.prevSeqId;
                morphBackFromFrame = ch.morphFromFrame;
                morphBackAlpha = ch.morphAlpha;
            }
        }
        cur = baseMesh.elements[static_cast<size_t>(cur)].parent_index;
    }

    if (hasMorphBack) {
        outPrevSeqId = morphBackPrevSeqId;
        outMorphFrom = morphBackFromFrame;
        outMorphAlpha = morphBackAlpha;
    }
}

bool ComputeElementLocalMatrix(RuntimeJniBridge& b,
                               const RuntimeMeshObject& mo,
                               int32_t elemId,
                               float outLocalMat[16]) {
    // SRC: ChromeEngine2.c:30865-30916 (FUN_10029fb0, FUN_10029ff0)
    const auto* baseMesh = b.GetCached3da(mo.meshAssetId);
    if (!baseMesh || elemId < 0 || static_cast<size_t>(elemId) >= baseMesh->elements.size()) {
        return false;
    }
    if (auto ovIt = mo.anim.elementLocalOverrides.find(elemId);
        ovIt != mo.anim.elementLocalOverrides.end()) {
        std::memcpy(outLocalMat, ovIt->second.data(), sizeof(float) * 16u);
        ApplyProceduralRotToLocalMat(mo.anim, elemId, outLocalMat);
        return true;
    }

    auto resolveSeqMesh = [&](int32_t seqId) -> const chrome::level::Runtime3daMesh* {
        if (seqId >= 0 && static_cast<size_t>(seqId) < mo.anim.sequences.size()) {
            const auto& seq = mo.anim.sequences[static_cast<size_t>(seqId)];
            if (!seq.external3daPath.empty()) {
                std::string animErr;
                const uint32_t animId = b.LoadOrGetCached3da(seq.external3daPath, animErr);
                if (animId != 0) {
                    if (const auto* ext = b.GetCached3da(animId)) {
                        return ext;
                    }
                }
            }
        }
        return baseMesh;
    };

    const auto& baseEl = baseMesh->elements[static_cast<size_t>(elemId)];
    int32_t effSeqId = -1;
    float effFrame = 0.0f;
    int32_t effPrevSeqId = -1;
    float effMorphFrom = 0.0f;
    float effMorphAlpha = 1.0f;
    ResolveEffectiveElementAnimState(
        *baseMesh, mo.anim, elemId, effSeqId, effFrame, effPrevSeqId, effMorphFrom, effMorphAlpha);

    const chrome::level::Runtime3daMesh* animMesh = resolveSeqMesh(effSeqId);
    const chrome::level::Runtime3daElement* elB = nullptr;
    if (animMesh == baseMesh) {
        elB = &baseEl;
    } else if (animMesh) {
        const std::string lowerName = ToLowerAscii(baseEl.name);
        for (const auto& candidate : animMesh->elements) {
            if (ToLowerAscii(candidate.name) == lowerName) {
                elB = &candidate;
                break;
            }
        }
    }
    if (elB != nullptr) {
        if (effMorphAlpha < 0.999f && effPrevSeqId >= 0) {
            const chrome::level::Runtime3daMesh* prevMesh = resolveSeqMesh(effPrevSeqId);
            const chrome::level::Runtime3daElement* elA = nullptr;
            if (prevMesh == baseMesh) {
                elA = &baseEl;
            } else if (prevMesh) {
                const std::string lowerName = ToLowerAscii(baseEl.name);
                for (const auto& candidate : prevMesh->elements) {
                    if (ToLowerAscii(candidate.name) == lowerName) {
                        elA = &candidate;
                        break;
                    }
                }
            }
            chrome::level::EvaluateElementLocalMatrixBlended(
                elA, effMorphFrom, *elB, effFrame, effMorphAlpha, outLocalMat);
        } else {
            chrome::level::EvaluateElementLocalMatrix(*elB, effFrame, outLocalMat);
        }
    } else {
        chrome::level::EvaluateElementLocalMatrix(baseEl, 0.0f, outLocalMat);
    }
    ApplyProceduralRotToLocalMat(mo.anim, elemId, outLocalMat);
    return true;
}

bool ComputeElementObjectSpaceMatrix(RuntimeJniBridge& b,
                                     const RuntimeMeshObject& mo,
                                     int32_t elemId,
                                     float outObjMat[16]) {
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080), 31098 (FUN_1002a420 layered channels), RE-015 (external .3da bone binding by name)
    const auto* baseMesh = b.GetCached3da(mo.meshAssetId);
    if (!baseMesh || elemId < 0 || static_cast<size_t>(elemId) >= baseMesh->elements.size()) {
        return false;
    }

    // SRC: ChromeEngine2.c:225133 (FUN_101b99e0 sets EFlags._NO_ANIMATION_REFRESH 0x0002),
    //      225442 (FUN_101b9cf0 -> FUN_1002a6b0 evaluates movie pose directly),
    //      Original/ChromeEngine2.dll:0x1007E4CC (CModelObject::UpdateAnim skips matrix refresh under 0x0002)
    if (mo.hasMovieElementWorldMats &&
        (mo.flags & 0x0002u) != 0u &&
        static_cast<size_t>(elemId) < mo.movieElementWorldMats.size()) {
        std::memcpy(outObjMat, mo.movieElementWorldMats[static_cast<size_t>(elemId)].data(), sizeof(float) * 16u);
        return true;
    }

    // Check per-frame object-space element matrix cache (invalidated when animation state changes)
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080)
    const size_t elemCount = baseMesh->elements.size();
    const float evalFrameKey = (mo.anim.activeSeqId >= 0 || mo.anim.hasManualFrame) ? mo.anim.currentFrame : 0.0f;
    const bool cacheHitKey =
        mo.cachedElemMatsAssetId == mo.meshAssetId &&
        mo.cachedElemMatsAnimRev == mo.anim.animRevision &&
        mo.cachedElemMatsSeqId == mo.anim.activeSeqId &&
        std::fabs(mo.cachedElemMatsFrame - evalFrameKey) <= 1e-4f &&
        std::fabs(mo.cachedElemMatsMorphAlpha - mo.anim.morphAlpha) <= 1e-4f &&
        mo.cachedElemObjMats.size() == elemCount &&
        mo.cachedElemObjMatValid.size() == elemCount;
    if (!cacheHitKey) {
        mo.cachedElemMatsAssetId = mo.meshAssetId;
        mo.cachedElemMatsAnimRev = mo.anim.animRevision;
        mo.cachedElemMatsSeqId = mo.anim.activeSeqId;
        mo.cachedElemMatsFrame = evalFrameKey;
        mo.cachedElemMatsMorphAlpha = mo.anim.morphAlpha;
        mo.cachedElemObjMats.resize(elemCount);
        mo.cachedElemObjMatValid.assign(elemCount, 0u);
    } else if (mo.cachedElemObjMatValid[static_cast<size_t>(elemId)] != 0u) {
        std::memcpy(outObjMat, mo.cachedElemObjMats[static_cast<size_t>(elemId)].data(), sizeof(float) * 16u);
        return true;
    }

    auto resolveSeqMesh = [&](int32_t seqId) -> const chrome::level::Runtime3daMesh* {
        if (seqId >= 0 && static_cast<size_t>(seqId) < mo.anim.sequences.size()) {
            const auto& seq = mo.anim.sequences[static_cast<size_t>(seqId)];
            if (!seq.external3daPath.empty()) {
                std::string animErr;
                const uint32_t animId = b.LoadOrGetCached3da(seq.external3daPath, animErr);
                if (animId != 0) {
                    if (const auto* ext = b.GetCached3da(animId)) {
                        return ext;
                    }
                }
            }
        }
        return baseMesh;
    };

    // Check whether any layered secondary channel, morph-back, manual element frame, local override, or procedural rot is active
    const bool hasActiveSecondaryChannel = HasActiveSecondaryAnimChannel(mo.anim);

    if (hasActiveSecondaryChannel) {
        // Layered per-element chain evaluation along [root .. elemId] (SRC: ChromeEngine2.c:31098 FUN_1002a420, 31245 FUN_1002a6b0)
        std::vector<int32_t> chain;
        int32_t walk = elemId;
        int guard = 0;
        while (walk >= 0 && static_cast<size_t>(walk) < baseMesh->elements.size() && guard++ < 64) {
            chain.push_back(walk);
            walk = baseMesh->elements[static_cast<size_t>(walk)].parent_index;
        }
        std::reverse(chain.begin(), chain.end());

        std::unordered_map<const chrome::level::Runtime3daMesh*, std::unordered_map<std::string, size_t>> meshNameMaps;
        auto findElemInMesh = [&](const chrome::level::Runtime3daMesh* m, size_t baseIdx, const std::string& lowerName)
            -> const chrome::level::Runtime3daElement* {
            if (!m) return nullptr;
            if (m == baseMesh && baseIdx < m->elements.size()) {
                return &m->elements[baseIdx];
            }
            auto& mapRef = meshNameMaps[m];
            if (mapRef.empty() && !m->elements.empty()) {
                mapRef.reserve(m->elements.size());
                for (size_t i = 0; i < m->elements.size(); ++i) {
                    mapRef[ToLowerAscii(m->elements[i].name)] = i;
                }
            }
            if (auto it = mapRef.find(lowerName); it != mapRef.end() && it->second < m->elements.size()) {
                return &m->elements[it->second];
            }
            return nullptr;
        };

        float accumMat[16] = {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1};
        for (int32_t bi : chain) {
            float localTrs[16] = {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1};
            if (auto ovIt = mo.anim.elementLocalOverrides.find(bi);
                ovIt != mo.anim.elementLocalOverrides.end()) {
                std::memcpy(localTrs, ovIt->second.data(), sizeof(localTrs));
            } else {
                const auto& baseEl = baseMesh->elements[static_cast<size_t>(bi)];
                int32_t effSeqId = -1;
                float effFrame = 0.0f;
                int32_t effPrevSeqId = -1;
                float effMorphFrom = 0.0f;
                float effMorphAlpha = 1.0f;
                ResolveEffectiveElementAnimState(
                    *baseMesh, mo.anim, bi, effSeqId, effFrame, effPrevSeqId, effMorphFrom, effMorphAlpha);

                const chrome::level::Runtime3daMesh* animMesh = resolveSeqMesh(effSeqId);
                const std::string lowerName = ToLowerAscii(baseEl.name);
                const chrome::level::Runtime3daElement* elB = findElemInMesh(animMesh, static_cast<size_t>(bi), lowerName);
                if (elB != nullptr) {
                    if (effMorphAlpha < 0.999f && effPrevSeqId >= 0) {
                        const chrome::level::Runtime3daMesh* prevMesh = resolveSeqMesh(effPrevSeqId);
                        const chrome::level::Runtime3daElement* elA = findElemInMesh(prevMesh, static_cast<size_t>(bi), lowerName);
                        chrome::level::EvaluateElementLocalMatrixBlended(
                            elA, effMorphFrom, *elB, effFrame, effMorphAlpha, localTrs);
                    } else {
                        chrome::level::EvaluateElementLocalMatrix(*elB, effFrame, localTrs);
                    }
                } else {
                    // Element not in external .3da (e.g. dummy Right_hand): preserve baseMesh rest local transform
                    chrome::level::EvaluateElementLocalMatrix(baseEl, 0.0f, localTrs);
                }
            }
            ApplyProceduralRotToLocalMat(mo.anim, bi, localTrs);
            float nextMat[16]{};
            MulMat4ColMajorLocal(accumMat, localTrs, nextMat);
            std::memcpy(accumMat, nextMat, sizeof(accumMat));
        }
        std::memcpy(mo.cachedElemObjMats[static_cast<size_t>(elemId)].data(), accumMat, sizeof(accumMat));
        mo.cachedElemObjMatValid[static_cast<size_t>(elemId)] = 1u;
        std::memcpy(outObjMat, accumMat, sizeof(accumMat));
        return true;
    }

    const int32_t activeSeqId = mo.anim.activeSeqId;
    const float evalFrame = (mo.anim.activeSeqId >= 0 || mo.anim.hasManualFrame) ? mo.anim.currentFrame : 0.0f;
    const chrome::level::Runtime3daMesh* animMesh = resolveSeqMesh(activeSeqId);

    if (animMesh == baseMesh) {
        chrome::level::EvaluateElementMatrices(*baseMesh, evalFrame, mo.cachedElemObjMats);
        if (mo.cachedElemObjMats.size() == elemCount) {
            mo.cachedElemObjMatValid.assign(elemCount, 1u);
            std::memcpy(outObjMat, mo.cachedElemObjMats[static_cast<size_t>(elemId)].data(), sizeof(float) * 16u);
            return true;
        }
        return false;
    }

    std::vector<std::array<float, 16>> extMats;
    chrome::level::EvaluateElementMatrices(*animMesh, evalFrame, extMats);
    std::unordered_map<std::string, size_t> extByName;
    extByName.reserve(animMesh->elements.size());
    for (size_t i = 0; i < animMesh->elements.size(); ++i) {
        extByName[ToLowerAscii(animMesh->elements[i].name)] = i;
    }

    std::vector<std::array<float, 16>> baseMats;
    bool baseMatsEvaluated = false;
    for (size_t i = 0; i < elemCount; ++i) {
        const std::string targetName = ToLowerAscii(baseMesh->elements[i].name);
        if (auto it = extByName.find(targetName); it != extByName.end() && it->second < extMats.size()) {
            mo.cachedElemObjMats[i] = extMats[it->second];
            mo.cachedElemObjMatValid[i] = 1u;
            continue;
        }
        // Element (e.g. dummy Right_hand) not in external .3da: walk up baseMesh parent chain to animated ancestor.
        if (!baseMatsEvaluated) {
            chrome::level::EvaluateElementMatrices(*baseMesh, 0.0f, baseMats);
            baseMatsEvaluated = true;
        }
        bool resolvedViaAnc = false;
        int32_t anc = baseMesh->elements[i].parent_index;
        int guard = 0;
        while (anc >= 0 && static_cast<size_t>(anc) < elemCount && guard++ < 64) {
            const std::string ancName = ToLowerAscii(baseMesh->elements[static_cast<size_t>(anc)].name);
            if (auto it = extByName.find(ancName); it != extByName.end() && it->second < extMats.size()) {
                float invBaseAnc[16]{};
                InvertRigidMat4ColMajor(baseMats[static_cast<size_t>(anc)].data(), invBaseAnc);
                float relMat[16]{};
                MulMat4ColMajorLocal(invBaseAnc, baseMats[i].data(), relMat);
                MulMat4ColMajorLocal(extMats[it->second].data(), relMat, mo.cachedElemObjMats[i].data());
                resolvedViaAnc = true;
                break;
            }
            anc = baseMesh->elements[static_cast<size_t>(anc)].parent_index;
        }
        if (!resolvedViaAnc && i < baseMats.size()) {
            mo.cachedElemObjMats[i] = baseMats[i];
        }
        mo.cachedElemObjMatValid[i] = 1u;
    }

    std::memcpy(outObjMat, mo.cachedElemObjMats[static_cast<size_t>(elemId)].data(), sizeof(float) * 16u);
    return true;
}

// Map EBones constant (0..21) to Bip01* element name substring (SRC: code.pak EBones.class, RE-015/RE-027)
// TODO(RE): verify bone name variants across non-soldier .3da models in Level00/Level01
const char* BoneIdToDefaultName(int8_t boneId) {
    switch (boneId) {
        case 0:  return "Bip01 Pelvis";
        case 1:  return "Bip01 Spine";
        case 2:  return "Bip01 Spine1";
        case 3:  return "Bip01 Spine2";
        case 4:  return "Bip01 Neck";
        case 5:  return "Bip01 Head";
        case 6:  return "Bip01 L Clavicle";
        case 7:  return "Bip01 L UpperArm";
        case 8:  return "Bip01 L Forearm";
        case 9:  return "Bip01 L Hand";
        case 10: return "Bip01 R Clavicle";
        case 11: return "Bip01 R UpperArm";
        case 12: return "Bip01 R Forearm";
        case 13: return "Bip01 R Hand";
        case 14: return "Bip01 L Thigh";
        case 15: return "Bip01 R Thigh";
        case 16: return "Bip01 L Finger2";
        case 17: return "Bip01 R Finger2";
        case 18: return "Bip01 L Calf";
        case 19: return "Bip01 R Calf";
        case 20: return "Bip01 L Foot";
        case 21: return "Bip01 R Foot";
        default: return nullptr;
    }
}

int32_t FindElementIndexByName(const chrome::level::Runtime3daMesh* mesh, const std::string& name) {
    // SRC: ChromeEngine2.c:26397-26456 (CMesh::CreateTree keeps only "_0" LOD0 elements and strips "_0" suffix),
    //      ChromeEngine2.c:31577-31597 (FUN_1002af20 _stricmp over LOD0 element table)
    if (!mesh || name.empty()) {
        return -1;
    }
    const std::string needle = ToLowerAscii(name);
    for (size_t i = 0; i < mesh->elements.size(); ++i) {
        if (ToLowerAscii(mesh->elements[i].name) == needle) {
            return static_cast<int32_t>(i);
        }
    }
    // Prefer LOD 0 ("_0") before any secondary LOD ("_1".."_9") because .3da files like ckmc.3da
    // store _2, _1, _0 in reverse order while CMesh::CreateTree and the renderer use LOD 0.
    const std::string needleLod0 = needle + "_0";
    for (size_t i = 0; i < mesh->elements.size(); ++i) {
        if (ToLowerAscii(mesh->elements[i].name) == needleLod0) {
            return static_cast<int32_t>(i);
        }
    }
    // Fallback to any stripped _<digit> LOD suffix if no _0 element exists
    for (size_t i = 0; i < mesh->elements.size(); ++i) {
        std::string en = ToLowerAscii(mesh->elements[i].name);
        if (en.size() > 2 && en[en.size() - 2] == '_' && std::isdigit(static_cast<unsigned char>(en.back()))) {
            en.resize(en.size() - 2);
            if (en == needle) {
                return static_cast<int32_t>(i);
            }
        }
    }
    return -1;
}

bool ParseAnimSeqText(const std::string& text,
                      const std::filesystem::path& baseDir,
                      std::vector<RuntimeMeshAnimSeqEntry>& outSeqs) {
    // SRC: code.pak (MeshObject.class), RE-014/RE-015 (!Seq / !Seq3da / !SeqEmpty)
    outSeqs.clear();
    chrome::script::RuntimeScriptParser parser;
    std::vector<chrome::script::RuntimeScriptNode> roots;
    std::string parseErr;
    if (!parser.ParseString(text, baseDir / "anim.scr", roots, parseErr)) {
        // Fallback line-by-line parser for standalone anim scripts without !include
        std::istringstream iss(text);
        std::string line;
        while (std::getline(iss, line)) {
            const auto posSeq = line.find("Seq");
            if (posSeq == std::string::npos || line.find('!') != std::string::npos) {
                continue;
            }
            const auto lp = line.find('(', posSeq);
            const auto rp = line.rfind(')');
            if (lp == std::string::npos || rp == std::string::npos || rp <= lp) {
                continue;
            }
            std::string args = line.substr(lp + 1, rp - lp - 1);
            std::vector<std::string> toks;
            std::string cur;
            bool inQuotes = false;
            for (char c : args) {
                if (c == '"') {
                    inQuotes = !inQuotes;
                } else if (c == ',' && !inQuotes) {
                    toks.push_back(cur);
                    cur.clear();
                } else {
                    cur.push_back(c);
                }
            }
            if (!cur.empty()) toks.push_back(cur);
            if (toks.empty()) continue;

            RuntimeMeshAnimSeqEntry e{};
            e.seqId = static_cast<int32_t>(outSeqs.size());
            e.name = toks[0];
            // Trim whitespace
            auto trim = [](std::string& s) {
                while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
                while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
            };
            for (auto& t : toks) trim(t);
            if (line.find("Seq3da") != std::string::npos && toks.size() >= 2) {
                // SRC: Data/Meshes/Logan/logan.scr:977, ChromeEngine2.c:61406 (Seq3da(path, name, first, last, fps))
                e.external3daPath = NormalizeRelPath(toks[0]);
                e.name = toks[1];
                if (toks.size() >= 3) e.firstFrame = std::atoi(toks[2].c_str());
                if (toks.size() >= 4) e.lastFrame = std::atoi(toks[3].c_str());
                if (toks.size() >= 5) e.fps = static_cast<float>(std::atof(toks[4].c_str()));
            } else {
                e.name = toks[0];
                if (toks.size() >= 2) e.firstFrame = std::atoi(toks[1].c_str());
                if (toks.size() >= 3) e.lastFrame = std::atoi(toks[2].c_str());
                if (toks.size() >= 4) e.fps = static_cast<float>(std::atof(toks[3].c_str()));
            }
            if (e.fps <= 0.0f) e.fps = 30.0f;
            outSeqs.push_back(std::move(e));
        }
        return !outSeqs.empty();
    }

    std::function<void(const std::vector<chrome::script::RuntimeScriptNode>&)> walk =
        [&](const std::vector<chrome::script::RuntimeScriptNode>& nodes) {
            for (const auto& n : nodes) {
                const std::string cmd = ToLowerAscii(n.name);
                if (cmd == "seq" || cmd == "seq3da" || cmd == "seqempty") {
                    RuntimeMeshAnimSeqEntry e{};
                    e.seqId = static_cast<int32_t>(outSeqs.size());
                    auto readFloatParam = [](const chrome::script::RuntimeScriptParam& p) -> float {
                        if (p.type == chrome::script::ScriptParamType::Float) return p.AsFloat();
                        if (p.type == chrome::script::ScriptParamType::Int) return static_cast<float>(p.AsInt());
                        return 30.0f;
                    };
                    auto readIntParam = [](const chrome::script::RuntimeScriptParam& p) -> int32_t {
                        if (p.type == chrome::script::ScriptParamType::Int) return p.AsInt();
                        if (p.type == chrome::script::ScriptParamType::Float) return static_cast<int32_t>(p.AsFloat());
                        return 0;
                    };
                    if (cmd == "seq3da") {
                        // SRC: Data/Meshes/Logan/logan.scr:977, ChromeEngine2.c:61406 (Seq3da(path, name, first, last, fps))
                        if (n.params.size() >= 1 && n.params[0].type == chrome::script::ScriptParamType::String) {
                            e.external3daPath = NormalizeRelPath(n.params[0].AsString());
                        }
                        if (n.params.size() >= 2 && n.params[1].type == chrome::script::ScriptParamType::String) {
                            e.name = n.params[1].AsString();
                        }
                        if (n.params.size() >= 3) e.firstFrame = readIntParam(n.params[2]);
                        if (n.params.size() >= 4) e.lastFrame = readIntParam(n.params[3]);
                        if (n.params.size() >= 5) e.fps = readFloatParam(n.params[4]);
                    } else if (cmd == "seq") {
                        if (!n.params.empty() && n.params[0].type == chrome::script::ScriptParamType::String) {
                            e.name = n.params[0].AsString();
                        }
                        if (n.params.size() >= 2) e.firstFrame = readIntParam(n.params[1]);
                        if (n.params.size() >= 3) e.lastFrame = readIntParam(n.params[2]);
                        if (n.params.size() >= 4) e.fps = readFloatParam(n.params[3]);
                    } else if (cmd == "seqempty") {
                        if (!n.params.empty() && n.params[0].type == chrome::script::ScriptParamType::String) {
                            e.name = n.params[0].AsString();
                        }
                    }
                    if (e.fps <= 0.0f) e.fps = 30.0f;
                    outSeqs.push_back(std::move(e));
                }
                if (!n.children.empty()) {
                    walk(n.children);
                }
            }
        };
    walk(roots);
    return !outSeqs.empty();
}

int32_t FindSeqIndexByName(const RuntimeMeshAnimState& anim, const std::string& name) {
    const std::string needle = ToLowerAscii(name);
    for (size_t i = 0; i < anim.sequences.size(); ++i) {
        if (ToLowerAscii(anim.sequences[i].name) == needle) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

// ============================================================================
// Pillar 1: Camera & TrackCamera JNI Trampolines
// SRC: JavaChromeEngine/Camera.java:1-169, TrackCamera.java:1-45,
//      ChromeEngine2.c:65180-65740 (FUN_10090320, FUN_100917e0) (RE-027)
// ============================================================================

RuntimeCamera* ResolveCameraFromJava(JNIEnv*, jobject thiz, RuntimeJniBridge*& outBridge) {
    outBridge = RuntimeJniBridge::ActiveInstance();
    if (!outBridge || !thiz) return nullptr;
    const uint32_t h = outBridge->ReadThisIdFromJava(thiz);
    return outBridge->FindCamera(h);
}

void JNICALL JniCamFromForwardUpPos(JNIEnv*, jobject thiz, jobject fwdObj, jobject upObj, jobject posObj) {
    // SRC: ChromeEngine2.c:65775 (LAB_100908a0), FUN_10203290
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (!cam) return;
    float f[3] = {0.0f, 0.0f, 1.0f};
    float u[3] = {0.0f, 1.0f, 0.0f};
    float p[3] = {0.0f, 0.0f, 0.0f};
    b->ReadJavaVector(fwdObj, f);
    b->ReadJavaVector(upObj, u);
    b->ReadJavaVector(posObj, p);

    chrome::scene::RuntimeCamera sc{};
    sc.FromForwardUpPos({f[0], f[1], f[2]}, {u[0], u[1], u[2]}, {p[0], p[1], p[2]});
    SyncFromSceneCamera(sc, *cam);
}

void JNICALL JniCamSetPosition(JNIEnv*, jobject thiz, jobject posObj) {
    // SRC: ChromeEngine2.c:65814 (LAB_10090920)
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (!cam) return;
    b->ReadJavaVector(posObj, cam->pos);
}

jobject JNICALL JniCamGetPositionRet(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:65853 (LAB_10090ae0)
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (!cam) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
    return static_cast<jobject>(b->CreateJavaVector(cam->pos[0], cam->pos[1], cam->pos[2]));
}

void JNICALL JniCamGetPositionOut(JNIEnv*, jobject thiz, jobject outVec) {
    // SRC: ChromeEngine2.c:65892 (LAB_10090b30)
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (!cam || !outVec) return;
    b->WriteJavaVector(outVec, cam->pos);
}

jobject JNICALL JniCamGetRightVector(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:65931 (LAB_10090990)
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (!cam) return b ? static_cast<jobject>(b->CreateJavaVector(1.0f, 0.0f, 0.0f)) : nullptr;
    return static_cast<jobject>(b->CreateJavaVector(cam->right[0], cam->right[1], cam->right[2]));
}

jobject JNICALL JniCamGetUpVector(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:65931 (LAB_10090990)
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (!cam) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 1.0f, 0.0f)) : nullptr;
    return static_cast<jobject>(b->CreateJavaVector(cam->up[0], cam->up[1], cam->up[2]));
}

jobject JNICALL JniCamGetForwardVector(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:65931 (LAB_10090990)
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (!cam) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 1.0f)) : nullptr;
    return static_cast<jobject>(b->CreateJavaVector(cam->forward[0], cam->forward[1], cam->forward[2]));
}

void JNICALL JniCamRotate(JNIEnv*, jobject thiz, jfloat angleDeg, jfloat ax, jfloat ay, jfloat az) {
    // SRC: ChromeEngine2.c:65524 (FUN_100917e0), Camera.java:105
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (!cam) return;
    const auto& gs = b->GameState();
    const float aspect = (gs.screenHeight > 0)
                             ? (static_cast<float>(gs.screenWidth) / static_cast<float>(gs.screenHeight))
                             : (4.0f / 3.0f);
    chrome::scene::RuntimeCamera sc = ToSceneCamera(*cam, aspect);
    sc.Rotate(angleDeg, ax, ay, az);
    SyncFromSceneCamera(sc, *cam);
}

void JNICALL JniCamSetFOV(JNIEnv*, jobject thiz, jfloat fovDeg) {
    // SRC: Camera.java:42-43 (SetFOV resets farZoom = 1.0f), ChromeEngine2.c:65196
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (!cam) return;
    cam->fovDeg = std::clamp(fovDeg, 0.1f, 175.0f);
    cam->farZoom = 1.0f;
}

jfloat JNICALL JniCamGetFOV(JNIEnv*, jobject thiz) {
    // SRC: Camera.java:47, ChromeEngine2.c:65524
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    return cam ? cam->fovDeg : 75.0f;
}

void JNICALL JniCamSetBaseFOV(JNIEnv*, jobject thiz, jfloat baseFovDeg) {
    // SRC: Camera.java:50, ChromeEngine2.c:65524
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (cam) cam->baseFovDeg = std::clamp(baseFovDeg, 0.1f, 175.0f);
}

void JNICALL JniCamSetFarZoom(JNIEnv*, jobject thiz, jfloat zoom) {
    // SRC: ChromeEngine2.c:66392 (LAB_10090830), Camera.java:53
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (cam && zoom > 0.0f) cam->farZoom = zoom;
}

void JNICALL JniCamSetClipNear(JNIEnv*, jobject thiz, jfloat clipNear) {
    // SRC: Camera.java:60
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (cam) {
        cam->clipNear = std::max(clipNear, 0.001f);
        if (cam->clipFar <= cam->clipNear) cam->clipFar = cam->clipNear + 1.0f;
    }
}

jfloat JNICALL JniCamGetClipNear(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    return cam ? cam->clipNear : 5.0f;
}

void JNICALL JniCamSetClipFar(JNIEnv*, jobject thiz, jfloat clipFar) {
    // SRC: Camera.java:68
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (cam) cam->clipFar = std::max(clipFar, cam->clipNear + 0.001f);
}

jfloat JNICALL JniCamGetClipFar(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    return cam ? cam->clipFar : 40000.0f;
}

jobject JNICALL JniCamPointToScreenClamp(JNIEnv*, jobject thiz, jobject worldPtObj) {
    // SRC: ChromeEngine2.c:66476 (LAB_100915a0), Camera.java:145
    RuntimeJniBridge* b = nullptr;
    auto* cam = ResolveCameraFromJava(nullptr, thiz, b);
    if (!cam) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
    float pt[3] = {0.0f, 0.0f, 0.0f};
    b->ReadJavaVector(worldPtObj, pt);
    const auto& gs = b->GameState();
    const float sw = static_cast<float>(std::max(1, gs.screenWidth));
    const float sh = static_cast<float>(std::max(1, gs.screenHeight));
    // Project into 4:3 virtual UI reference aspect so 2D HUD markers align pixel-for-pixel with Hor+ 3D rendering
    // SRC: ChromeEngine2.c:476956-476969 (FUN_102a3220), JavaChromeEngine/MenuNew/UIWindow.java:322-358
    const chrome::scene::RuntimeCamera sc = ToSceneCamera(*cam, 4.0f / 3.0f);
    const auto scr = sc.PointToScreenClampToFrustum({pt[0], pt[1], pt[2]}, sw, sh);
    return static_cast<jobject>(b->CreateJavaVector(scr.x, scr.y, scr.z));
}

// TrackCamera (SRC: JavaChromeEngine/TrackCamera.java:1-45)
RuntimeTrackCamera* ResolveTrackCam(jobject thiz) {
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return nullptr;
    return b->FindTrackCamera(b->ReadThisIdFromJava(thiz));
}

void JNICALL JniTrackCamPlay1(JNIEnv*, jobject thiz, jfloat fromFrame) {
    if (auto* tc = ResolveTrackCam(thiz)) {
        tc->playing = true;
        tc->reverse = false;
        tc->playFromFrame = fromFrame;
        tc->currentFrame = fromFrame;
        tc->playToFrame = tc->totalFrames;
    }
}

void JNICALL JniTrackCamPlay2(JNIEnv*, jobject thiz, jfloat fromFrame, jfloat toFrame) {
    if (auto* tc = ResolveTrackCam(thiz)) {
        tc->playing = true;
        tc->reverse = false;
        tc->playFromFrame = fromFrame;
        tc->currentFrame = fromFrame;
        tc->playToFrame = toFrame;
    }
}

void JNICALL JniTrackCamPlayRev1(JNIEnv*, jobject thiz, jfloat fromFrame) {
    if (auto* tc = ResolveTrackCam(thiz)) {
        tc->playing = true;
        tc->reverse = true;
        tc->playFromFrame = fromFrame;
        tc->currentFrame = fromFrame;
        tc->playToFrame = 0.0f;
    }
}

void JNICALL JniTrackCamPlayRev2(JNIEnv*, jobject thiz, jfloat fromFrame, jfloat toFrame) {
    if (auto* tc = ResolveTrackCam(thiz)) {
        tc->playing = true;
        tc->reverse = true;
        tc->playFromFrame = fromFrame;
        tc->currentFrame = fromFrame;
        tc->playToFrame = toFrame;
    }
}

void JNICALL JniTrackCamStop(JNIEnv*, jobject thiz) {
    if (auto* tc = ResolveTrackCam(thiz)) tc->playing = false;
}

jboolean JNICALL JniTrackCamIsPlaying(JNIEnv*, jobject thiz) {
    auto* tc = ResolveTrackCam(thiz);
    return (tc && tc->playing) ? JNI_TRUE : JNI_FALSE;
}

jfloat JNICALL JniTrackCamGetAnimLength(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/TrackCamera.java:32-34 ("Zwraca dlugosc animacji (w ramkach)")
    auto* tc = ResolveTrackCam(thiz);
    return tc ? tc->totalFrames : 0.0f;
}

jfloat JNICALL JniTrackCamGetFPS(JNIEnv*, jobject thiz) {
    auto* tc = ResolveTrackCam(thiz);
    return tc ? tc->fps : 30.0f;
}

void JNICALL JniTrackCamSetFPS(JNIEnv*, jobject thiz, jfloat fps) {
    if (auto* tc = ResolveTrackCam(thiz); tc && fps > 0.0f) tc->fps = fps;
}

// ============================================================================
// Pillar 2a: GroupObject (4 portal methods, RE-033) & LightObject (13 dynamic light methods)
// SRC: JavaChromeEngine/GroupObject.java:1-48, LightObject.java:1-168,
//      ChromeEngine2.c:58410-58800 (FUN_10078100/FUN_10078930), 58941 (FUN_10078e20), 59520 (FUN_10079ac0)
// ============================================================================

jint JNICALL JniGroupGetPortalID(JNIEnv* env, jobject thiz, jstring portalNameStr) {
    // SRC: JavaChromeEngine/GroupObject.java:4-15, ChromeEngine2.c:58765-58777
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz || !portalNameStr) return 0;
    auto* go = b->FindObject(b->ReadThisIdFromJava(thiz));
    auto* mod = go ? b->FindModule(go->ownerModuleHandle) : b->FindModule(b->ActiveModuleHandle());
    if (!mod) return 0;
    const char* raw = env->GetStringUTFChars(portalNameStr, nullptr);
    if (!raw) return 0;
    std::string name(raw);
    env->ReleaseStringUTFChars(portalNameStr, raw);
    return mod->portalSystem.GetPortalId(go ? go->uniqueId : -1, name);
}

void JNICALL JniGroupOpenPortal(JNIEnv*, jobject thiz, jint portalHandle) {
    // SRC: JavaChromeEngine/GroupObject.java:4-15, ChromeEngine2.c:58765-58777 (FUN_10078930)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    auto* go = thiz ? b->FindObject(b->ReadThisIdFromJava(thiz)) : nullptr;
    auto* mod = go ? b->FindModule(go->ownerModuleHandle) : b->FindModule(b->ActiveModuleHandle());
    if (mod) {
        mod->portalSystem.OpenPortal(portalHandle);
    }
}

void JNICALL JniGroupClosePortal(JNIEnv*, jobject thiz, jint portalHandle) {
    // SRC: JavaChromeEngine/GroupObject.java:4-15, ChromeEngine2.c:58765-58777 (FUN_10078930)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b) return;
    auto* go = thiz ? b->FindObject(b->ReadThisIdFromJava(thiz)) : nullptr;
    auto* mod = go ? b->FindModule(go->ownerModuleHandle) : b->FindModule(b->ActiveModuleHandle());
    if (mod) {
        mod->portalSystem.ClosePortal(portalHandle);
    }
}

jboolean JNICALL JniGroupIsPortal(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/GroupObject.java:15, ChromeEngine2.c:58410-58520 (flag 0x80 _PORTAL_OBJECT)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return JNI_FALSE;
    const uint32_t h = b->ReadThisIdFromJava(thiz);
    if (auto* grp = b->FindGroupObject(h)) {
        if (grp->isPortal || ((grp->flags & chrome::nav::RuntimePortalSystem::kFlagPortalObject) != 0u)) {
            return JNI_TRUE;
        }
        if (auto* mod = b->FindModule(grp->ownerModuleHandle)) {
            return mod->portalSystem.IsGroupPortal(grp->uniqueId) ? JNI_TRUE : JNI_FALSE;
        }
    }
    return JNI_FALSE;
}

void JNICALL JniMeshOdeBipedPhysicsCreate(JNIEnv*, jobject thiz, jfloat bodyMass) {
    // SRC: JavaChromeEngine/MeshObject.java:556,669,1800, Data/Physics/ODEBiped.scr:1-216,
    //      ChromeEngine2.c:63035-63075 (FUN_10080370 case 7), 200670-200730 (FUN_1018f250 lazy init)
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return;
    auto* mo = b->FindMeshObject(b->ReadThisIdFromJava(thiz));
    if (!mo) return;
    mo->odeBipedMass = (bodyMass > 1.0f) ? bodyMass : 80.0f;
    mo->odeBipedRequested = true;
    // Activate immediately only if EFlags._NO_BODY_PHYSICS (0x0040) is already cleared
    if ((mo->flags & 0x0040u) == 0u) {
        b->ActivateMeshOdeBiped(*mo);
    } else if (auto* mod = b->ResolveOwnerModule(mo)) {
        // Track deferred activation in activeOdeBipedHandles (avoids scanning all controlObjectIds)
        auto& active = mod->activeOdeBipedHandles;
        if (std::find(active.begin(), active.end(), mo->handleId) == active.end()) {
            active.push_back(mo->handleId);
        }
    }
}

void JNICALL JniMeshPhysicsOn(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:63037-63075 (FUN_10080370 PhysicsOn case 7: *(this+0x70c)=-1.0f, FUN_1018f250),
    //      JavaChromeEngine/MeshObject.java:683
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return;
    auto* mo = b->FindMeshObject(b->ReadThisIdFromJava(thiz));
    if (!mo || !mo->odeBipedRequested) return;
    b->ActivateMeshOdeBiped(*mo);
}

void JNICALL JniMeshPhysicsOff(JNIEnv*, jobject thiz) {
    // SRC: ChromeEngine2.c:63097-63133 (FUN_10080450 PhysicsOff case 7: *(this+0x70c)=0),
    //      200776-200845 (FUN_1018f4f0/f560 CODEBiped ODE resource teardown), JavaChromeEngine/MeshObject.java:687
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return;
    auto* mo = b->FindMeshObject(b->ReadThisIdFromJava(thiz));
    if (!mo) return;
    b->DeactivateMeshOdeBiped(*mo);
}

void JNICALL JniMeshPhysicsExplosion(JNIEnv*, jobject thiz, jobject posObj, jfloat strength, jfloat duration, jfloat radius) {
    // SRC: ChromeEngine2.c:62804-62825 (FUN_1007fe90: requires CODEBiped type 7), JavaChromeGame/Physics.java:100-110
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return;
    auto* mo = b->FindMeshObject(b->ReadThisIdFromJava(thiz));
    if (!mo || !mo->odeBipedRequested) return;
    float pos[3] = {mo->worldPos[0], mo->worldPos[1], mo->worldPos[2]};
    if (posObj) b->ReadJavaVector(posObj, pos);
    if (b->ActivateMeshOdeBiped(*mo) && mo->odeBiped) {
        char logBuf[256]{};
        std::snprintf(logBuf, sizeof(logBuf),
                      "PhysicsExplosion obj=%s hit=(%.1f,%.1f,%.1f) str=%.1f dur=%.3f rad=%.1f",
                      mo->name.c_str(), pos[0], pos[1], pos[2], strength, duration, radius);
        chrome::diag::LogLine("Ragdoll", logBuf);
        mo->odeBiped->ApplyRadialExplosion(pos, strength, duration, radius);
    }
}

void JNICALL JniMeshPhysicsDirExplosion(JNIEnv*, jobject thiz, jobject posObj, jobject dirObj, jfloat strength, jfloat duration, jfloat radius) {
    // SRC: ChromeEngine2.c:62780-62800 (FUN_1007fdd0: requires CODEBiped type 7), JavaChromeGame/Physics.java:79-135
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return;
    auto* mo = b->FindMeshObject(b->ReadThisIdFromJava(thiz));
    if (!mo || !mo->odeBipedRequested) return;
    float pos[3] = {mo->worldPos[0], mo->worldPos[1], mo->worldPos[2]};
    float dir[3] = {mo->basisForward[0], mo->basisForward[1], mo->basisForward[2]};
    if (posObj) b->ReadJavaVector(posObj, pos);
    if (dirObj) b->ReadJavaVector(dirObj, dir);
    if (b->ActivateMeshOdeBiped(*mo) && mo->odeBiped) {
        char logBuf[256]{};
        std::snprintf(logBuf, sizeof(logBuf),
                      "PhysicsDirExplosion obj=%s hit=(%.1f,%.1f,%.1f) dir=(%.2f,%.2f,%.2f) str=%.1f dur=%.3f rad=%.1f",
                      mo->name.c_str(), pos[0], pos[1], pos[2], dir[0], dir[1], dir[2], strength, duration, radius);
        chrome::diag::LogLine("Ragdoll", logBuf);
        mo->odeBiped->ApplyDirectionalExplosion(pos, dir, strength, duration, radius);
    }
}

jint JNICALL JniMeshFindPortalForDoor(JNIEnv*, jobject thiz, jint elementId) {
    // SRC: JavaChromeEngine/MeshObject.java:1211, JavaChromeGame/DoorsObject.java:467-476,
    //      ChromeEngine2.c:59006-59115
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !thiz) return 0;
    auto* mo = b->FindMeshObject(b->ReadThisIdFromJava(thiz));
    if (!mo) return 0;
    auto* mod = b->ResolveOwnerModule(mo);
    if (!mod) return 0;
    int32_t ownerGroupUid = mo->uniqueId;
    if (mo->parentHandle != 0u) {
        if (auto* parentObj = b->FindObject(mo->parentHandle)) {
            ownerGroupUid = parentObj->uniqueId;
        }
    }
    return mod->portalSystem.FindPortalForDoor(ownerGroupUid, elementId, mo->worldPos);
}

void JNICALL JniMeshDumpCSBipedParticlesStub(JNIEnv*, jobject) {
    // SRC: docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md §4.2 (legacy pre-ODE particle ragdoll debug)
    CHROME_STUB("MeshObject::DumpCSBipedParticles");
}

RuntimeLightObject* ResolveLight(jobject thiz, RuntimeJniBridge*& outBridge) {
    outBridge = RuntimeJniBridge::ActiveInstance();
    if (!outBridge || !thiz) return nullptr;
    return outBridge->FindLightObject(outBridge->ReadThisIdFromJava(thiz));
}

void JNICALL JniLightSetColor(JNIEnv*, jobject thiz, jfloat r, jfloat g, jfloat bCol) {
    RuntimeJniBridge* b = nullptr;
    if (auto* l = ResolveLight(thiz, b)) {
        l->color[0] = r; l->color[1] = g; l->color[2] = bCol;
    }
}

jobject JNICALL JniLightGetColor(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* l = ResolveLight(thiz, b);
    if (!l) return b ? static_cast<jobject>(b->CreateJavaVector(1.0f, 1.0f, 1.0f)) : nullptr;
    return static_cast<jobject>(b->CreateJavaVector(l->color[0], l->color[1], l->color[2]));
}

void JNICALL JniLightSetMinDist(JNIEnv*, jobject thiz, jfloat d) {
    RuntimeJniBridge* b = nullptr;
    if (auto* l = ResolveLight(thiz, b)) l->minDistance = d;
}

jfloat JNICALL JniLightGetMinDist(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* l = ResolveLight(thiz, b);
    return l ? l->minDistance : 0.0f;
}

void JNICALL JniLightSetMaxDist(JNIEnv*, jobject thiz, jfloat d) {
    RuntimeJniBridge* b = nullptr;
    if (auto* l = ResolveLight(thiz, b)) l->maxDistance = d;
}

jfloat JNICALL JniLightGetMaxDist(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* l = ResolveLight(thiz, b);
    return l ? l->maxDistance : 500.0f;
}

void JNICALL JniLightSetAttenAtMax(JNIEnv*, jobject thiz, jfloat a) {
    RuntimeJniBridge* b = nullptr;
    if (auto* l = ResolveLight(thiz, b)) l->attenuationAtMax = a;
}

jfloat JNICALL JniLightGetAttenAtMax(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* l = ResolveLight(thiz, b);
    return l ? l->attenuationAtMax : 0.0f;
}

void JNICALL JniLightSetType(JNIEnv*, jobject thiz, jint t) {
    RuntimeJniBridge* b = nullptr;
    if (auto* l = ResolveLight(thiz, b)) l->lightType = t;
}

jint JNICALL JniLightGetType(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* l = ResolveLight(thiz, b);
    return l ? l->lightType : 0;
}

jfloat JNICALL JniLightGetRange(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/LightObject.java:7 (range derived from object scale),
    //      ChromeEngine2.c:59928 (&LAB_1007abe0)
    // TODO(RE): verify exact scale->range formula in LAB_1007abe0 (ChromeEngine2.c:59928)
    RuntimeJniBridge* b = nullptr;
    auto* l = ResolveLight(thiz, b);
    if (!l) return 500.0f;
    const float maxScale = std::max({std::fabs(l->scale[0]), std::fabs(l->scale[1]), std::fabs(l->scale[2])});
    return (maxScale > 1e-4f) ? (l->maxDistance * maxScale) : l->maxDistance;
}

void JNICALL JniLightEnableDynLight(JNIEnv*, jobject thiz, jboolean en) {
    RuntimeJniBridge* b = nullptr;
    if (auto* l = ResolveLight(thiz, b)) l->dynLightEnabled = (en == JNI_TRUE);
}

jboolean JNICALL JniLightIsDynLightEnabled(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* l = ResolveLight(thiz, b);
    return (l && l->dynLightEnabled) ? JNI_TRUE : JNI_FALSE;
}

// ============================================================================
// Pillar 2b: MeshObject (all 202 native methods from code.pak)
// SRC: code.pak (MeshObject.class), ChromeEngine2.c:63844-63940 (FUN_10085350/5440) (RE-027)
// ============================================================================

RuntimeMeshObject* ResolveMesh(jobject thiz, RuntimeJniBridge*& outBridge) {
    outBridge = RuntimeJniBridge::ActiveInstance();
    if (!outBridge || !thiz) return nullptr;
    return outBridge->FindMeshObject(outBridge->ReadThisIdFromJava(thiz));
}

void JNICALL JniMeshLoadMesh(JNIEnv* env, jobject thiz) {
    // SRC: code.pak (MeshObject.LoadMesh()V), RE-006/RE-027
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || !env) return;

    // Read Java field MeshObject.MeshName
    jclass cls = env->GetObjectClass(thiz);
    if (cls != nullptr) {
        jfieldID fid = env->GetFieldID(cls, "MeshName", "Ljava/lang/String;");
        env->DeleteLocalRef(cls);
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
            fid = nullptr;
        }
        if (fid != nullptr) {
            auto jname = static_cast<jstring>(env->GetObjectField(thiz, fid));
            if (jname != nullptr) {
                mo->meshPath = JStringToStd(env, jname);
                env->DeleteLocalRef(jname);
            }
        }
    }

    if (mo->meshPath.empty()) {
        return;
    }

    std::string err;
    const uint32_t assetId = b->LoadOrGetCached3da(mo->meshPath, err);
    if (assetId == 0) {
        b->HandleJavaLog("WARN", "MeshObject.LoadMesh failed for '" + mo->meshPath + "': " + err);
        return;
    }

    mo->meshAssetId = assetId;
    if (const auto* mesh = b->GetCached3da(assetId)) {
        // SRC: Original/ChromeEngine2.dll:0x1007bf20-0x1007bf30 (CModelObject vtable+0xf0 unconditionally copies CMesh+0x264 -> +0x294 objectSize),
        //      ChromeEngine2.c:26883-26886 (FUN_100237b0 CMesh+0x264)
        mo->objectSize = mesh->mesh_size;
        mo->hiddenElements.assign(mesh->elements.size(), false);
        mo->elementCollisionEnabled.assign(mesh->elements.size(), true);
        mo->elementSkins.assign(mesh->elements.size(), std::string());
        mo->materialCulling.assign(mesh->materials.size(), 0);

        // Auto-load sibling .scr animation sequences next to .3da if not yet loaded
        // SRC: ChromeEngine2.c:61366-61456 (FUN_1007d000), RE-015 / RE-017
        if (mo->anim.sequences.empty()) {
            std::filesystem::path scrPath(mo->meshPath);
            scrPath.replace_extension(".scr");
            b->LoadMeshAnimSeqFile(*mo, scrPath.string());
        }

        // Register collision instance on owner module if .3da contains collision octree
        // SRC: ChromeEngine2.c:60371-60395 (FUN_1007b170 -> FUN_1007b390 LoadMesh)
        b->RegisterMeshCollisionInstance(*mo);
        // Auto-register breakable glass elements (surfaceType == 4 SRF_GLASS, age=5.0f, maxFrag=60.0f)
        // SRC: ChromeEngine2.c:60428-60501 (FUN_1007b2a0 called from CMeshObject::LoadMesh FUN_1007b390)
        b->RegisterMeshBrokenGlass(*mo);
    }
}

jboolean JNICALL JniMeshIsRenderable(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    return (mo && mo->renderingEnabled && mo->meshAssetId != 0) ? JNI_TRUE : JNI_FALSE;
}

void JNICALL JniMeshEnableRendering1(JNIEnv*, jobject thiz, jboolean en) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) mo->renderingEnabled = (en == JNI_TRUE);
}

void JNICALL JniMeshEnableRendering2(JNIEnv*, jobject thiz, jint /*viewId*/, jboolean en) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) mo->renderingEnabled = (en == JNI_TRUE);
}

void JNICALL JniMeshDisableRenderingAllViews(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) mo->renderingEnabled = false;
}

void JNICALL JniMeshSetLighting(JNIEnv*, jobject thiz, jboolean en) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) mo->lightingEnabled = (en == JNI_TRUE);
}

void JNICALL JniMeshSetFacingObserver(JNIEnv*, jobject thiz, jboolean en) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) mo->facingObserver = (en == JNI_TRUE);
}

void JNICALL JniMeshSetColor(JNIEnv*, jobject thiz, jobject vecObj) {
    // SRC: ChromeEngine2.c:63426 (FUN_10080d80: CMeshObject+0x570 meshColor, +0x580 colorEnabled)
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        float c[3] = {1.0f, 1.0f, 1.0f};
        if (b->ReadJavaVector(vecObj, c)) {
            mo->meshColor[0] = c[0]; mo->meshColor[1] = c[1]; mo->meshColor[2] = c[2];
            mo->colorEnabled = true;
        }
    }
}

void JNICALL JniMeshSetColorAlpha(JNIEnv*, jobject thiz, jfloat a) {
    // SRC: ChromeEngine2.c:63427 (FUN_10080d80: CMeshObject+0x57c alpha, +0x581 alphaEnabled)
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        mo->meshColor[3] = a;
        mo->alphaEnabled = true;
    }
}

void JNICALL JniMeshSetMaterialAmbient(JNIEnv*, jobject thiz, jfloat r, jfloat g, jfloat bl) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        mo->ambientColor[0] = r; mo->ambientColor[1] = g; mo->ambientColor[2] = bl;
    }
}

void JNICALL JniMeshSetVisRange(JNIEnv*, jobject thiz, jfloat n, jfloat f) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) { mo->visRangeNear = n; mo->visRangeFar = f; }
}

void JNICALL JniMeshSetCullSizeEnable(JNIEnv*, jobject thiz, jboolean en) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) mo->meshCullSizeEnable = (en == JNI_TRUE);
}

void JNICALL JniMeshSetLODCoeff(JNIEnv*, jobject thiz, jfloat c) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) mo->lodCoeff = c;
}

jfloat JNICALL JniMeshGetLODCoeff(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    return mo ? mo->lodCoeff : 1.0f;
}

void JNICALL JniMeshSetLODMeshSize(JNIEnv*, jobject thiz, jfloat s) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) mo->lodMeshSize = s;
}

jfloat JNICALL JniMeshGetMeshSize(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0.0f;
    if (const auto* mesh = b->GetCached3da(mo->meshAssetId); mesh && !mesh->elements.empty()) {
        float mn[3] = {1e30f, 1e30f, 1e30f};
        float mx[3] = {-1e30f, -1e30f, -1e30f};
        for (const auto& el : mesh->elements) {
            for (int k = 0; k < 3; ++k) {
                mn[k] = std::min(mn[k], el.bbox_min[k]);
                mx[k] = std::max(mx[k], el.bbox_max[k]);
            }
        }
        const float dx = mx[0] - mn[0], dy = mx[1] - mn[1], dz = mx[2] - mn[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz) * 0.5f;
    }
    return mo->objectSize;
}

jfloat JNICALL JniMeshGetLODMeshSize(JNIEnv* env, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (mo && mo->lodMeshSize > 0.0f) return mo->lodMeshSize;
    return JniMeshGetMeshSize(env, thiz);
}

// Elements & Transforms
jint JNICALL JniMeshGetElementsNumber(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    return mesh ? static_cast<jint>(mesh->elements.size()) : 0;
}

// Resolve element ID with Bip01 prefix for biped meshes
// SRC: ChromeEngine2.c:62164-62245 (FUN_1007f210: "" -> "Bip01" / 0; biped tries "Bip01 " + name then name)
int32_t ResolveAnimElementIndex(const chrome::level::Runtime3daMesh* mesh, const std::string& name) {
    if (!mesh || mesh->elements.empty()) {
        return name.empty() ? 0 : -1;
    }
    const int32_t bip01Idx = FindElementIndexByName(mesh, "Bip01");
    const bool isBiped = (bip01Idx >= 0);
    if (name.empty()) {
        if (isBiped) return bip01Idx;
        // SRC: ChromeEngine2.c:26397-26456 (CMesh::CreateTree: root of LOD 0 "_0" tree is element 0 in CMesh)
        for (size_t i = 0; i < mesh->elements.size(); ++i) {
            const auto& el = mesh->elements[i];
            if (el.parent_index < 0 && el.name.size() >= 2 &&
                el.name[el.name.size() - 2] == '_' && el.name.back() == '0') {
                return static_cast<int32_t>(i);
            }
        }
        return 0;
    }
    if (isBiped) {
        const int32_t prefIdx = FindElementIndexByName(mesh, "Bip01 " + name);
        if (prefIdx >= 0) {
            return prefIdx;
        }
    }
    return FindElementIndexByName(mesh, name);
}

jint JNICALL JniMeshGetElementID(JNIEnv* env, jobject thiz, jstring jname) {
    // SRC: ChromeEngine2.c:62164-62245 (FUN_1007f210), Collision.java:22 (-1 when not found), code.pak MeshObject.GetElementID
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return -1;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    return ResolveAnimElementIndex(mesh, JStringToStd(env, jname));
}

jstring JNICALL JniMeshGetElementName(JNIEnv* env, jobject thiz, jint elemId) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0) return env->NewStringUTF("");
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh || static_cast<size_t>(elemId) >= mesh->elements.size()) return env->NewStringUTF("");
    return env->NewStringUTF(mesh->elements[static_cast<size_t>(elemId)].name.c_str());
}

jobject JNICALL JniMeshGetElementLocalPos(JNIEnv*, jobject thiz, jint elemId) {
    // SRC: ChromeEngine2.c:30865-30916 (FUN_10029fb0/FUN_10029ff0: parent-relative localMatrix[12..14]),
    //      ChromeEngine2.c:30885-30916 (FUN_10029ff0), JavaChromeGame/Vehicles/PhysicsVehicleSwayBeam.java:214
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
    float localMat[16]{};
    if (ComputeElementLocalMatrix(*b, *mo, elemId, localMat)) {
        return static_cast<jobject>(b->CreateJavaVector(localMat[12], localMat[13], localMat[14]));
    }
    return static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f));
}

void JNICALL JniMeshFromUpForwardPosElement(JNIEnv*, jobject thiz, jint elemId, jobject upObj, jobject fwdObj, jobject posObj) {
    // SRC: ChromeEngine2.c:30865-30916 (FUN_10029fb0/FUN_10029ff0: parent-relative local matrix),
    //      ChromeEngine2.c:272767-272815 (FUN_10203290),
    //      JavaChromeEngine/MeshObject.java:1053, JavaChromeGame/Vehicles/PhysicsVehicleSwayBeam.java:214
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0) return;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh || static_cast<size_t>(elemId) >= mesh->elements.size()) return;
    float up[3] = {0.0f, 1.0f, 0.0f};
    float fwd[3] = {0.0f, 0.0f, 1.0f};
    float pos[3] = {0.0f, 0.0f, 0.0f};
    if (upObj) b->ReadJavaVector(upObj, up);
    if (fwdObj) b->ReadJavaVector(fwdObj, fwd);
    if (posObj) b->ReadJavaVector(posObj, pos);
    std::array<float, 16> localMat{};
    BuildUpForwardPosMat4(up, fwd, pos, localMat.data());
    mo->anim.elementLocalOverrides[elemId] = localMat;
    ++mo->anim.animRevision;
    if (!mo->childHandles.empty()) {
        b->SyncMeshElementAttachedChildren(*mo);
    }
}

void JNICALL JniMeshFromUpForwardPosElementWorld(JNIEnv*, jobject thiz, jint elemId, jobject upObj, jobject fwdObj, jobject posObj) {
    // SRC: ChromeEngine2.c:30865-30916 (FUN_10029fb0/FUN_10029ff0: localMat = Inv(parentWorldMat) * worldMat),
    //      ChromeEngine2.c:272767-272815 (FUN_10203290), JavaChromeEngine/MeshObject.java:1062
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0) return;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh || static_cast<size_t>(elemId) >= mesh->elements.size()) return;
    float up[3] = {0.0f, 1.0f, 0.0f};
    float fwd[3] = {0.0f, 0.0f, 1.0f};
    float pos[3] = {0.0f, 0.0f, 0.0f};
    if (upObj) b->ReadJavaVector(upObj, up);
    if (fwdObj) b->ReadJavaVector(fwdObj, fwd);
    if (posObj) b->ReadJavaVector(posObj, pos);
    float targetWorldMat[16]{};
    BuildUpForwardPosMat4(up, fwd, pos, targetWorldMat);

    // Clear any stale ragdoll override so element continues to follow parent transforms
    mo->elementWorldOverrides.erase(elemId);

    float parentWorldMat[16]{};
    const int32_t parentIdx = mesh->elements[static_cast<size_t>(elemId)].parent_index;
    if (parentIdx >= 0 && static_cast<size_t>(parentIdx) < mesh->elements.size()) {
        if (!b->ComputeMeshElementWorldMatrix(*mo, parentIdx, parentWorldMat)) {
            BuildObjectWorldMatrix(*mo, parentWorldMat);
        }
    } else {
        BuildObjectWorldMatrix(*mo, parentWorldMat);
    }

    float invParent[16]{};
    if (!InvertAffineMat4ColMajor(parentWorldMat, invParent)) {
        InvertRigidMat4ColMajor(parentWorldMat, invParent);
    }
    std::array<float, 16> localMat{};
    MulMat4ColMajorLocal(invParent, targetWorldMat, localMat.data());
    mo->anim.elementLocalOverrides[elemId] = localMat;
    ++mo->anim.animRevision;
    if (!mo->childHandles.empty()) {
        b->SyncMeshElementAttachedChildren(*mo);
    }
}

void JNICALL JniMeshRotateElement(JNIEnv*, jobject thiz, jint elemId, jobject axisObj, jfloat angleDeg) {
    // SRC: ChromeEngine2.c:30865-30916 (FUN_10029fb0/FUN_10029ff0: localMat = localMat * R),
    //      ChromeEngine2.c:57087-57116 (FUN_1005bbe0: rotation matrix in degrees),
    //      JavaChromeEngine/MeshObject.java:1034,1044, JavaChromeGame/Vehicles/PhysicsVehicle.java:1487
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0 || !axisObj) return;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh || static_cast<size_t>(elemId) >= mesh->elements.size()) return;
    float axis[3] = {0.0f, 1.0f, 0.0f};
    b->ReadJavaVector(axisObj, axis);
    float curLocal[16]{};
    if (!ComputeElementLocalMatrix(*b, *mo, elemId, curLocal)) return;
    float rotMat[16]{};
    BuildAxisAngleDegMat4(axis, angleDeg, rotMat);
    std::array<float, 16> newLocal{};
    MulMat4ColMajorLocal(curLocal, rotMat, newLocal.data());
    mo->anim.elementLocalOverrides[elemId] = newLocal;
    ++mo->anim.animRevision;
    if (!mo->childHandles.empty()) {
        b->SyncMeshElementAttachedChildren(*mo);
    }
}

void JNICALL JniMeshRotateElementWithAnim(JNIEnv*, jobject thiz, jint elemId, jobject axisObj, jfloat angleDeg, jboolean relative) {
    // SRC: ChromeEngine2.c:62263-62334 (FUN_1007f300: quaternion SLERP procedural rotation, param_6 abs/rel)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0 || !axisObj) return;
    float axis[3] = {0.0f, 1.0f, 0.0f};
    b->ReadJavaVector(axisObj, axis);
    ApplyElementProceduralRotation(*b, *mo, elemId, axis, angleDeg, relative == JNI_TRUE);
}

void JNICALL JniMeshMoveElementBoxSide(JNIEnv*, jobject thiz, jint elemId, jint side, jfloat delta) {
    // SRC: ChromeEngine2.c:63008-63033 (FUN_100802d0: 0 <= elem < count && 0 <= side < 6 -> box[side] += delta)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0 || side < 0 || side >= 6) return;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh || static_cast<size_t>(elemId) >= mesh->elements.size()) return;
    if (mo->elementLocalBoxes.size() != mesh->elements.size()) {
        mo->elementLocalBoxes.resize(mesh->elements.size());
        for (size_t i = 0; i < mesh->elements.size(); ++i) {
            const auto& el = mesh->elements[i];
            mo->elementLocalBoxes[i] = {
                el.bbox_min[0], el.bbox_min[1], el.bbox_min[2],
                el.bbox_max[0], el.bbox_max[1], el.bbox_max[2]
            };
        }
    }
    mo->elementLocalBoxes[static_cast<size_t>(elemId)][static_cast<size_t>(side)] += delta;
}

void JNICALL JniMeshSetPivotPointFromElement(JNIEnv*, jobject thiz, jint elemId) {
    // SRC: JavaChromeEngine/MeshObject.java (SetPivotPointFromElement — shift pivot to element local origin)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0) return;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh || static_cast<size_t>(elemId) >= mesh->elements.size()) return;
    float elemObjMat[16]{};
    float elemWorldMat[16]{};
    if (!ComputeElementObjectSpaceMatrix(*b, *mo, elemId, elemObjMat) ||
        !b->ComputeMeshElementWorldMatrix(*mo, elemId, elemWorldMat)) {
        return;
    }
    const float off[3] = {elemObjMat[12], elemObjMat[13], elemObjMat[14]};
    for (size_t i = 0; i < mesh->elements.size(); ++i) {
        if (mesh->elements[i].parent_index < 0) {
            float curLocal[16]{};
            if (ComputeElementLocalMatrix(*b, *mo, static_cast<int32_t>(i), curLocal)) {
                curLocal[12] -= off[0];
                curLocal[13] -= off[1];
                curLocal[14] -= off[2];
                std::array<float, 16> shifted{};
                std::memcpy(shifted.data(), curLocal, sizeof(curLocal));
                mo->anim.elementLocalOverrides[static_cast<int32_t>(i)] = shifted;
            }
        }
    }
    mo->worldPos[0] = elemWorldMat[12];
    mo->worldPos[1] = elemWorldMat[13];
    mo->worldPos[2] = elemWorldMat[14];
    if (mo->parentHandle == 0) {
        mo->localPos[0] = elemWorldMat[12];
        mo->localPos[1] = elemWorldMat[13];
        mo->localPos[2] = elemWorldMat[14];
    }
    ++mo->anim.animRevision;
    b->UpdateControlObjectWorldTransform(*mo);
    if (!mo->childHandles.empty()) {
        b->SyncMeshElementAttachedChildren(*mo);
    }
}

void JNICALL JniMeshCopyElementsPosition(JNIEnv*, jobject thiz, jobject srcObj) {
    // SRC: ChromeEngine2.c:62873-62906 (FUN_1007fff0: copy 16-float local matrices of each element & mark dirty)
    RuntimeJniBridge* b = nullptr;
    auto* dst = ResolveMesh(thiz, b);
    if (!dst || !srcObj) return;
    auto* src = b->FindMeshObject(b->ReadThisIdFromJava(srcObj));
    if (!src) return;
    const auto* dstMesh = b->GetCached3da(dst->meshAssetId);
    const auto* srcMesh = b->GetCached3da(src->meshAssetId);
    if (!dstMesh || !srcMesh || dstMesh->elements.size() != srcMesh->elements.size()) return;
    for (size_t i = 0; i < srcMesh->elements.size(); ++i) {
        float srcLocal[16]{};
        if (ComputeElementLocalMatrix(*b, *src, static_cast<int32_t>(i), srcLocal)) {
            std::array<float, 16> copied{};
            std::memcpy(copied.data(), srcLocal, sizeof(srcLocal));
            dst->anim.elementLocalOverrides[static_cast<int32_t>(i)] = copied;
        }
    }
    dst->anim.proceduralAnims.clear();
    ++dst->anim.animRevision;
    if (!dst->childHandles.empty()) {
        b->SyncMeshElementAttachedChildren(*dst);
    }
}

jobject JNICALL JniMeshGetElementPosRet(JNIEnv*, jobject thiz, jint elemId) {
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080), 62515-62535 (FUN_1007f930)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
    float worldMat[16]{};
    if (b->ComputeMeshElementWorldMatrix(*mo, elemId, worldMat)) {
        return static_cast<jobject>(b->CreateJavaVector(worldMat[12], worldMat[13], worldMat[14]));
    }
    return static_cast<jobject>(b->CreateJavaVector(mo->worldPos[0], mo->worldPos[1], mo->worldPos[2]));
}

jboolean JNICALL JniMeshGetElementPosOut(JNIEnv*, jobject thiz, jint elemId, jobject outVec) {
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080), 62515-62535 (FUN_1007f930)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || !outVec) return JNI_FALSE;
    float worldMat[16]{};
    if (!b->ComputeMeshElementWorldMatrix(*mo, elemId, worldMat)) return JNI_FALSE;
    const float worldPt[3] = {worldMat[12], worldMat[13], worldMat[14]};
    b->WriteJavaVector(outVec, worldPt);
    return JNI_TRUE;
}

jobject JNICALL JniMeshGetElementRight(JNIEnv*, jobject thiz, jint elemId) {
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080), 62445-62475 (FUN_1007f760)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(1.0f, 0.0f, 0.0f)) : nullptr;
    float worldMat[16]{};
    if (b->ComputeMeshElementWorldMatrix(*mo, elemId, worldMat)) {
        float r[3] = {worldMat[0], worldMat[1], worldMat[2]};
        if (NormalizeVec3Local(r)) {
            return static_cast<jobject>(b->CreateJavaVector(r[0], r[1], r[2]));
        }
    }
    return static_cast<jobject>(b->CreateJavaVector(mo->basisRight[0], mo->basisRight[1], mo->basisRight[2]));
}

jobject JNICALL JniMeshGetElementUp(JNIEnv*, jobject thiz, jint elemId) {
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080), JavaChromeGame/NewAI/AIHuman/NewAIHuman.java:344-348
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 1.0f, 0.0f)) : nullptr;
    float worldMat[16]{};
    if (b->ComputeMeshElementWorldMatrix(*mo, elemId, worldMat)) {
        float u[3] = {worldMat[4], worldMat[5], worldMat[6]};
        if (NormalizeVec3Local(u)) {
            return static_cast<jobject>(b->CreateJavaVector(u[0], u[1], u[2]));
        }
    }
    return static_cast<jobject>(b->CreateJavaVector(mo->basisUp[0], mo->basisUp[1], mo->basisUp[2]));
}

jobject JNICALL JniMeshGetElementForward(JNIEnv*, jobject thiz, jint elemId) {
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080), JavaChromeGame/NewAI/AIHuman/NewAIHuman.java:344-348
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 1.0f)) : nullptr;
    float worldMat[16]{};
    if (b->ComputeMeshElementWorldMatrix(*mo, elemId, worldMat)) {
        float f[3] = {worldMat[8], worldMat[9], worldMat[10]};
        if (NormalizeVec3Local(f)) {
            return static_cast<jobject>(b->CreateJavaVector(f[0], f[1], f[2]));
        }
    }
    return static_cast<jobject>(b->CreateJavaVector(mo->basisForward[0], mo->basisForward[1], mo->basisForward[2]));
}

jobject JNICALL JniMeshPointLocalToWorld(JNIEnv*, jobject thiz, jint elemId, jobject localPtObj) {
    // SRC: ChromeEngine2.c:30918-30965 (FUN_1002a080/FUN_1002a0f0: transform using element[elemId] world matrix)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
    float lp[3] = {0.0f, 0.0f, 0.0f};
    if (localPtObj) b->ReadJavaVector(localPtObj, lp);
    float mat[16]{};
    if (elemId < 0 || !b->ComputeMeshElementWorldMatrix(*mo, elemId, mat)) {
        BuildObjectWorldMatrix(*mo, mat);
    }
    float wp[3]{};
    TransformPointMat4(mat, lp, wp);
    return static_cast<jobject>(b->CreateJavaVector(wp[0], wp[1], wp[2]));
}

jobject JNICALL JniMeshPointWorldToLocal(JNIEnv*, jobject thiz, jint elemId, jobject worldPtObj) {
    // SRC: ChromeEngine2.c:30918-30965 (FUN_1002a080/FUN_1002a0f0: inverse transform using element[elemId] world matrix)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
    float wp[3] = {0.0f, 0.0f, 0.0f};
    if (worldPtObj) b->ReadJavaVector(worldPtObj, wp);
    float mat[16]{};
    if (elemId < 0 || !b->ComputeMeshElementWorldMatrix(*mo, elemId, mat)) {
        BuildObjectWorldMatrix(*mo, mat);
    }
    float invMat[16]{};
    if (!InvertAffineMat4ColMajor(mat, invMat)) {
        InvertRigidMat4ColMajor(mat, invMat);
    }
    float lp[3]{};
    TransformPointMat4(invMat, wp, lp);
    return static_cast<jobject>(b->CreateJavaVector(lp[0], lp[1], lp[2]));
}

jobject JNICALL JniMeshVectorLocalToWorld(JNIEnv*, jobject thiz, jint elemId, jobject localVecObj) {
    // SRC: ChromeEngine2.c:30918-30965 (FUN_1002a080/FUN_1002a0f0: direction transform using element[elemId] world matrix)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
    float lv[3] = {0.0f, 0.0f, 0.0f};
    if (localVecObj) b->ReadJavaVector(localVecObj, lv);
    float mat[16]{};
    if (elemId < 0 || !b->ComputeMeshElementWorldMatrix(*mo, elemId, mat)) {
        BuildObjectWorldMatrix(*mo, mat);
    }
    float wv[3]{};
    TransformDirMat4(mat, lv, wv);
    return static_cast<jobject>(b->CreateJavaVector(wv[0], wv[1], wv[2]));
}

jobject JNICALL JniMeshVectorWorldToLocal(JNIEnv*, jobject thiz, jint elemId, jobject worldVecObj) {
    // SRC: ChromeEngine2.c:30918-30965 (FUN_1002a080/FUN_1002a0f0: inverse direction transform using element[elemId] world matrix)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
    float wv[3] = {0.0f, 0.0f, 0.0f};
    if (worldVecObj) b->ReadJavaVector(worldVecObj, wv);
    float mat[16]{};
    if (elemId < 0 || !b->ComputeMeshElementWorldMatrix(*mo, elemId, mat)) {
        BuildObjectWorldMatrix(*mo, mat);
    }
    float invMat[16]{};
    if (!InvertAffineMat4ColMajor(mat, invMat)) {
        InvertRigidMat4ColMajor(mat, invMat);
    }
    float lv[3]{};
    TransformDirMat4(invMat, wv, lv);
    return static_cast<jobject>(b->CreateJavaVector(lv[0], lv[1], lv[2]));
}

jboolean JNICALL JniMeshHideElement(JNIEnv*, jobject thiz, jint elemId) {
    // SRC: ChromeEngine2.c:31633 (FUN_1002b090 CMeshHierarchy::HideElement sets +0x210 |= 0x40), 28286 (FUN_10025d90)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0 || static_cast<size_t>(elemId) >= mo->hiddenElements.size()) return JNI_FALSE;
    mo->hiddenElements[static_cast<size_t>(elemId)] = true;
    if (auto* mod = b->ResolveOwnerModule(mo); mod && mod->odeWorld) {
        mod->odeWorld->InvalidateGeomTriCache();
    }
    return JNI_TRUE;
}

jboolean JNICALL JniMeshUnhideElement(JNIEnv*, jobject thiz, jint elemId) {
    // SRC: ChromeEngine2.c:31649 (FUN_1002b0e0 CMeshHierarchy::UnhideElement clears +0x210 &= ~0x40), 28286 (FUN_10025d90)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0 || static_cast<size_t>(elemId) >= mo->hiddenElements.size()) return JNI_FALSE;
    mo->hiddenElements[static_cast<size_t>(elemId)] = false;
    if (auto* mod = b->ResolveOwnerModule(mo); mod && mod->odeWorld) {
        mod->odeWorld->InvalidateGeomTriCache();
    }
    return JNI_TRUE;
}

jboolean JNICALL JniMeshIsElementHidden(JNIEnv*, jobject thiz, jint elemId) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0 || static_cast<size_t>(elemId) >= mo->hiddenElements.size()) return JNI_FALSE;
    return mo->hiddenElements[static_cast<size_t>(elemId)] ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL JniMeshEnableCollisionsElement(JNIEnv*, jobject thiz, jint elemId, jboolean en) {
    // SRC: ChromeEngine2.c:28286 (FUN_10025d90 checks element +0x210 collision mask), 108787 (ODE StaticObjects cache)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0 || static_cast<size_t>(elemId) >= mo->elementCollisionEnabled.size()) return JNI_FALSE;
    mo->elementCollisionEnabled[static_cast<size_t>(elemId)] = (en == JNI_TRUE);
    if (auto* mod = b->ResolveOwnerModule(mo); mod && mod->odeWorld) {
        mod->odeWorld->InvalidateGeomTriCache();
    }
    return JNI_TRUE;
}

// Extents & Ellipsoid
void ComputeMeshLocalExtents(const RuntimeMeshObject& mo,
                             const RuntimeJniBridge& b,
                             float outMin[3],
                             float outMax[3]) {
    // SRC: JavaChromeEngine/MeshObject.java (GetMeshExtents vs SetExtents),
    //      code.pak (Container.OnCreate expands culling bounds via SetExtents(+-3*diag) while Container.OnPostCreate /
    //      TriggerObject.GetTriggerExtents require tight .3da mesh extents),
    //      ChromeEngine2.c:276611 (FUN_1020a5e0: element rest_matrix) & :287979-288010 (.3da element type == 1 vs 4)
    if (const auto* mesh = b.GetCached3da(mo.meshAssetId); mesh && !mesh->elements.empty()) {
        outMin[0] = outMin[1] = outMin[2] = 1e30f;
        outMax[0] = outMax[1] = outMax[2] = -1e30f;
        bool anyAdded = false;
        auto includeElemBbox = [&](const chrome::level::Runtime3daElement& el) {
            for (int c = 0; c < 8; ++c) {
                const float lp[3] = {
                    (c & 1) ? el.bbox_max[0] : el.bbox_min[0],
                    (c & 2) ? el.bbox_max[1] : el.bbox_min[1],
                    (c & 4) ? el.bbox_max[2] : el.bbox_min[2]
                };
                float mp[3] = {lp[0], lp[1], lp[2]};
                if (el.type == 1u && el.has_rest_transform) {
                    TransformPointMat4(el.rest_matrix, lp, mp);
                }
                for (int k = 0; k < 3; ++k) {
                    outMin[k] = std::min(outMin[k], mp[k]);
                    outMax[k] = std::max(outMax[k], mp[k]);
                }
            }
            anyAdded = true;
        };
        for (const auto& el : mesh->elements) {
            if ((el.type != 1u && el.type != 2u) || el.surfaces.empty()) {
                continue;
            }
            includeElemBbox(el);
        }
        if (!anyAdded) {
            for (const auto& el : mesh->elements) {
                includeElemBbox(el);
            }
        }
        if (anyAdded) {
            return;
        }
    }
    if (mo.hasCustomExtents) {
        std::memcpy(outMin, mo.customExtentsMin, 12);
        std::memcpy(outMax, mo.customExtentsMax, 12);
        return;
    }
    for (int k = 0; k < 3; ++k) {
        outMin[k] = -mo.ellipsoid[k];
        outMax[k] = mo.ellipsoid[k];
    }
}

void JNICALL JniMeshGetExtents(JNIEnv*, jobject thiz, jobject minObj, jobject maxObj) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return;
    float mn[3]{}, mx[3]{};
    ComputeMeshLocalExtents(*mo, *b, mn, mx);
    b->WriteJavaVector(minObj, mn);
    b->WriteJavaVector(maxObj, mx);
}

void JNICALL JniMeshGetExtentsWorld(JNIEnv*, jobject thiz, jobject minObj, jobject maxObj) {
    // SRC: JavaChromeEngine/MeshObject.java (GetMeshExtentsInWorld), RE-027 (transform 8 local bbox corners by world matrix)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return;
    float mn[3]{}, mx[3]{};
    ComputeMeshLocalExtents(*mo, *b, mn, mx);
    float objMat[16]{};
    BuildObjectWorldMatrix(*mo, objMat);
    float wmn[3] = {1e30f, 1e30f, 1e30f};
    float wmx[3] = {-1e30f, -1e30f, -1e30f};
    for (int i = 0; i < 8; ++i) {
        const float lp[3] = {(i & 1) ? mx[0] : mn[0], (i & 2) ? mx[1] : mn[1], (i & 4) ? mx[2] : mn[2]};
        float wp[3]{};
        TransformPointMat4(objMat, lp, wp);
        for (int k = 0; k < 3; ++k) {
            wmn[k] = std::min(wmn[k], wp[k]);
            wmx[k] = std::max(wmx[k], wp[k]);
        }
    }
    b->WriteJavaVector(minObj, wmn);
    b->WriteJavaVector(maxObj, wmx);
}

void JNICALL JniMeshGetElemExtentsLocal(JNIEnv*, jobject thiz, jobject minObj, jobject maxObj, jint elemId) {
    // SRC: ChromeEngine2.c:63008-63033 (FUN_100802d0: reflects MoveElementBoxSide adjustments)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return;
    if (const auto* mesh = b->GetCached3da(mo->meshAssetId);
        mesh && elemId >= 0 && static_cast<size_t>(elemId) < mesh->elements.size()) {
        float mn[3]{}, mx[3]{};
        GetEffectiveElementBox(*mo, *mesh, elemId, mn, mx);
        b->WriteJavaVector(minObj, mn);
        b->WriteJavaVector(maxObj, mx);
    }
}

void JNICALL JniMeshGetElemExtentsWorld(JNIEnv*, jobject thiz, jobject minObj, jobject maxObj, jint elemId) {
    // SRC: ChromeEngine2.c:63434-63512 (FUN_10081e40: GetElementExtentsInWorld -> FUN_1002a080 element world matrix + OBB->AABB),
    //      JavaChromeEngine/MeshObject.java:172
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return;
    if (elemId < 0) {
        // SRC: ChromeEngine2.c:63460-63467 (param_4 < 0 -> FUN_10058e50 whole-mesh world AABB)
        float mn[3]{}, mx[3]{};
        ComputeMeshLocalExtents(*mo, *b, mn, mx);
        float objMat[16]{};
        BuildObjectWorldMatrix(*mo, objMat);
        float wmn[3] = {1e30f, 1e30f, 1e30f};
        float wmx[3] = {-1e30f, -1e30f, -1e30f};
        for (int i = 0; i < 8; ++i) {
            const float lp[3] = {
                (i & 1) ? mx[0] : mn[0],
                (i & 2) ? mx[1] : mn[1],
                (i & 4) ? mx[2] : mn[2]
            };
            float wp[3]{};
            TransformPointMat4(objMat, lp, wp);
            for (int k = 0; k < 3; ++k) {
                wmn[k] = std::min(wmn[k], wp[k]);
                wmx[k] = std::max(wmx[k], wp[k]);
            }
        }
        b->WriteJavaVector(minObj, wmn);
        b->WriteJavaVector(maxObj, wmx);
        return;
    }
    if (const auto* mesh = b->GetCached3da(mo->meshAssetId);
        mesh && static_cast<size_t>(elemId) < mesh->elements.size()) {
        float bmin[3]{}, bmax[3]{};
        GetEffectiveElementBox(*mo, *mesh, elemId, bmin, bmax);
        float elemWorldMat[16]{};
        if (!b->ComputeMeshElementWorldMatrix(*mo, elemId, elemWorldMat)) {
            BuildObjectWorldMatrix(*mo, elemWorldMat);
        }
        // SRC: ChromeEngine2.c:63470-63497 (FUN_10081e40: worldCenter = M * center, worldHalfExt[k] = sum_j |M[j*4+k]| * halfExt[j])
        const float center[3] = {
            0.5f * (bmin[0] + bmax[0]),
            0.5f * (bmin[1] + bmax[1]),
            0.5f * (bmin[2] + bmax[2])
        };
        const float halfExt[3] = {
            bmax[0] - center[0],
            bmax[1] - center[1],
            bmax[2] - center[2]
        };
        float worldCenter[3]{};
        TransformPointMat4(elemWorldMat, center, worldCenter);
        float wmn[3]{}, wmx[3]{};
        for (int k = 0; k < 3; ++k) {
            const float wh = std::fabs(elemWorldMat[0 + k]) * halfExt[0] +
                             std::fabs(elemWorldMat[4 + k]) * halfExt[1] +
                             std::fabs(elemWorldMat[8 + k]) * halfExt[2];
            wmn[k] = worldCenter[k] - wh;
            wmx[k] = worldCenter[k] + wh;
        }
        b->WriteJavaVector(minObj, wmn);
        b->WriteJavaVector(maxObj, wmx);
    }
}

void JNICALL JniMeshGetScreenExtents(JNIEnv*, jobject thiz, jobject camObj, jobject minObj, jobject maxObj) {
    // SRC: JavaChromeEngine/MeshObject.java, Camera.java:122, code.pak (TriggerObject.GetTriggerExtents -> ActiveTriggerFrames)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || !camObj) return;
    auto* cam = b->FindCamera(b->ReadThisIdFromJava(camObj));
    if (!cam) return;
    float mn[3]{}, mx[3]{};
    ComputeMeshLocalExtents(*mo, *b, mn, mx);
    const auto& gs = b->GameState();
    const float sw = static_cast<float>(std::max(1, gs.screenWidth));
    const float sh = static_cast<float>(std::max(1, gs.screenHeight));
    // Project into 4:3 virtual UI reference aspect so 2D interaction frames align pixel-for-pixel with Hor+ 3D
    // SRC: ChromeEngine2.c:476956-476969 (FUN_102a3220), JavaChromeEngine/MenuNew/UIWindow.java:322-358
    const chrome::scene::RuntimeCamera sc = ToSceneCamera(*cam, 4.0f / 3.0f);
    float objMat[16]{};
    BuildObjectWorldMatrix(*mo, objMat);
    float smin[3] = {sw, sh, 0.0f};
    float smax[3] = {0.0f, 0.0f, 0.0f};
    for (int i = 0; i < 8; ++i) {
        const float lp[3] = {(i & 1) ? mx[0] : mn[0], (i & 2) ? mx[1] : mn[1], (i & 4) ? mx[2] : mn[2]};
        float wp[3]{};
        TransformPointMat4(objMat, lp, wp);
        const auto p = sc.PointToScreenClampToFrustum({wp[0], wp[1], wp[2]}, sw, sh);
        smin[0] = std::min(smin[0], p.x); smin[1] = std::min(smin[1], p.y);
        smax[0] = std::max(smax[0], p.x); smax[1] = std::max(smax[1], p.y);
    }
    b->WriteJavaVector(minObj, smin);
    b->WriteJavaVector(maxObj, smax);
}

void JNICALL JniMeshGetScreenExtentsElem(JNIEnv* env, jobject thiz, jobject camObj, jobject minObj, jobject maxObj, jint elemId) {
    // SRC: code.pak (TriggerObject.GetTriggerExtents calls GetScreenExtents(cam, min, max, nActiveElement))
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || !camObj) return;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh || elemId < 0 || static_cast<size_t>(elemId) >= mesh->elements.size()) {
        JniMeshGetScreenExtents(env, thiz, camObj, minObj, maxObj);
        return;
    }
    auto* cam = b->FindCamera(b->ReadThisIdFromJava(camObj));
    if (!cam) return;
    const auto& gs = b->GameState();
    const float sw = static_cast<float>(std::max(1, gs.screenWidth));
    const float sh = static_cast<float>(std::max(1, gs.screenHeight));
    // Project into 4:3 virtual UI reference aspect so 2D trigger frames align pixel-for-pixel with Hor+ 3D
    // SRC: ChromeEngine2.c:63617-63635 (FUN_10082200 -> FUN_1002a080 element world matrix),
    //      ChromeEngine2.c:476956-476969 (FUN_102a3220), JavaChromeEngine/MenuNew/UIWindow.java:322-358
    const chrome::scene::RuntimeCamera sc = ToSceneCamera(*cam, 4.0f / 3.0f);
    float bmin[3]{}, bmax[3]{};
    GetEffectiveElementBox(*mo, *mesh, elemId, bmin, bmax);
    float elemWorldMat[16]{};
    if (!b->ComputeMeshElementWorldMatrix(*mo, elemId, elemWorldMat)) {
        BuildObjectWorldMatrix(*mo, elemWorldMat);
    }
    float smin[3] = {sw, sh, 0.0f};
    float smax[3] = {0.0f, 0.0f, 0.0f};
    for (int i = 0; i < 8; ++i) {
        const float lp[3] = {
            (i & 1) ? bmax[0] : bmin[0],
            (i & 2) ? bmax[1] : bmin[1],
            (i & 4) ? bmax[2] : bmin[2]
        };
        float wp[3]{};
        TransformPointMat4(elemWorldMat, lp, wp);
        const auto p = sc.PointToScreenClampToFrustum({wp[0], wp[1], wp[2]}, sw, sh);
        smin[0] = std::min(smin[0], p.x); smin[1] = std::min(smin[1], p.y);
        smax[0] = std::max(smax[0], p.x); smax[1] = std::max(smax[1], p.y);
    }
    b->WriteJavaVector(minObj, smin);
    b->WriteJavaVector(maxObj, smax);
}

void JNICALL JniMeshSetEllipsoid(JNIEnv*, jobject thiz, jfloat x, jfloat y, jfloat z) {
    // SRC: ChromeEngine2.c:101935-101950 (FUN_100da240 ODE_GeomEllipsoidSetParams), 113580 (FUN_100f7700)
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        mo->ellipsoid[0] = x;
        mo->ellipsoid[1] = y;
        mo->ellipsoid[2] = z;
        if (mo->physicsType == 9) {
            if (auto* mod = b->ResolveOwnerModule(mo); mod && mod->odeWorld) {
                if (auto* gw = mod->odeWorld->FindGravityWalkForObject(mo->handleId)) {
                    gw->SetEllipsoidChrome(x, y, z);
                }
            }
        }
    }
}

jobject JNICALL JniMeshGetEllipsoid(JNIEnv*, jobject thiz) {
    // SRC: JavaChromeEngine/MeshObject.java:229-235 (fX=fRadius, fY=fHeight, fZ=fYPos)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(35.0f, 185.0f, 92.5f)) : nullptr;
    return static_cast<jobject>(b->CreateJavaVector(mo->ellipsoid[0], mo->ellipsoid[1], mo->ellipsoid[2]));
}

void JNICALL JniMeshSetExtents(JNIEnv*, jobject thiz, jobject minObj, jobject maxObj) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        b->ReadJavaVector(minObj, mo->customExtentsMin);
        b->ReadJavaVector(maxObj, mo->customExtentsMax);
        mo->hasCustomExtents = true;
    }
}

void JNICALL JniMeshSetTraceCollType(JNIEnv*, jobject thiz, jint t) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) mo->traceCollType = t;
}

// Hierarchy: AttachChild / AttachChildAndKeepWorldPos to mesh element
// SRC: ChromeEngine2.c:30885-30946 (FUN_10029ff0: localMat = Inv(parentWorld) * childWorld, FUN_1002a080: worldMat = parentWorld * localMat),
//      JavaChromeGame/NewAI/AIHuman/NewAIHuman.java:344-348 (PlaceWeapons -> AttachChildAndKeepWorldPos(ActiveWeapon, m_nRightHandID))
void AttachChildToMeshElem(RuntimeJniBridge& b,
                           RuntimeMeshObject& parent,
                           jobject childObj,
                           int32_t elemId,
                           const std::string& elemName,
                           bool keepWorldPos) {
    if (!childObj) return;
    const uint32_t childH = b.ReadThisIdFromJava(childObj);
    auto* child = b.FindControlObject(childH);
    if (!child || childH == parent.handleId) return;
    if (child->parentHandle != 0 && child->parentHandle != parent.handleId) {
        if (auto* oldP = b.FindControlObject(child->parentHandle)) {
            auto& ch = oldP->childHandles;
            ch.erase(std::remove(ch.begin(), ch.end(), childH), ch.end());
        }
    }
    child->parentHandle = parent.handleId;
    if (std::find(parent.childHandles.begin(), parent.childHandles.end(), childH) == parent.childHandles.end()) {
        parent.childHandles.push_back(childH);
    }
    child->attachedToParentElement = elemId;
    child->attachedToElementName = elemName;

    if (keepWorldPos) {
        float parentMat[16]{};
        if (elemId < 0 || !b.ComputeMeshElementWorldMatrix(parent, elemId, parentMat)) {
            BuildObjectWorldMatrix(parent, parentMat);
        }
        float pR[3] = {parentMat[0], parentMat[1], parentMat[2]};
        float pU[3] = {parentMat[4], parentMat[5], parentMat[6]};
        float pF[3] = {parentMat[8], parentMat[9], parentMat[10]};
        const float pSx = std::sqrt(pR[0] * pR[0] + pR[1] * pR[1] + pR[2] * pR[2]);
        const float pSy = std::sqrt(pU[0] * pU[0] + pU[1] * pU[1] + pU[2] * pU[2]);
        const float pSz = std::sqrt(pF[0] * pF[0] + pF[1] * pF[1] + pF[2] * pF[2]);
        if (!NormalizeVec3Local(pR)) { pR[0] = 1.0f; pR[1] = 0.0f; pR[2] = 0.0f; }
        if (!NormalizeVec3Local(pU)) { pU[0] = 0.0f; pU[1] = 1.0f; pU[2] = 0.0f; }
        if (!NormalizeVec3Local(pF)) { pF[0] = 0.0f; pF[1] = 0.0f; pF[2] = 1.0f; }
        const float sx = (pSx > 1e-6f) ? pSx : 1.0f;
        const float sy = (pSy > 1e-6f) ? pSy : 1.0f;
        const float sz = (pSz > 1e-6f) ? pSz : 1.0f;
        const float delta[3] = {
            child->worldPos[0] - parentMat[12],
            child->worldPos[1] - parentMat[13],
            child->worldPos[2] - parentMat[14],
        };
        child->localPos[0] = DotVec3Local(delta, pR) / sx;
        child->localPos[1] = DotVec3Local(delta, pU) / sy;
        child->localPos[2] = DotVec3Local(delta, pF) / sz;

        child->localBasisRight[0]   = DotVec3Local(child->basisRight, pR);
        child->localBasisRight[1]   = DotVec3Local(child->basisRight, pU);
        child->localBasisRight[2]   = DotVec3Local(child->basisRight, pF);
        child->localBasisUp[0]      = DotVec3Local(child->basisUp, pR);
        child->localBasisUp[1]      = DotVec3Local(child->basisUp, pU);
        child->localBasisUp[2]      = DotVec3Local(child->basisUp, pF);
        child->localBasisForward[0] = DotVec3Local(child->basisForward, pR);
        child->localBasisForward[1] = DotVec3Local(child->basisForward, pU);
        child->localBasisForward[2] = DotVec3Local(child->basisForward, pF);
        child->hasLocalBasis = true;
    } else {
        child->localBasisRight[0] = 1.0f; child->localBasisRight[1] = 0.0f; child->localBasisRight[2] = 0.0f;
        child->localBasisUp[0] = 0.0f; child->localBasisUp[1] = 1.0f; child->localBasisUp[2] = 0.0f;
        child->localBasisForward[0] = 0.0f; child->localBasisForward[1] = 0.0f; child->localBasisForward[2] = 1.0f;
        child->hasLocalBasis = true;
    }
    // SRC: ChromeEngine2.c:57455-57460 (FUN_1005fab0: propagate 0x20000 if parent&0x20080, 0x800000 if parent&0x800800)
    auto propagateFlag = [&](auto&& self, RuntimeControlObject& target, uint32_t flag, int depth) -> void {
        if (depth > 64) return;
        target.flags |= flag;
        b.SyncControlObjectCollision(target);
        for (uint32_t ch : target.childHandles) {
            if (auto* sub = b.FindControlObject(ch); sub && !sub->deletedInEngine) {
                self(self, *sub, flag, depth + 1);
            }
        }
    };
    if ((parent.flags & 0x20080u) != 0u) {
        propagateFlag(propagateFlag, *child, 0x20000u, 0);
    }
    if ((parent.flags & 0x800800u) != 0u) {
        propagateFlag(propagateFlag, *child, 0x800000u, 0);
    }
    b.UpdateControlObjectWorldTransform(*child);
}

void JNICALL JniMeshAttachChildStr(JNIEnv* env, jobject thiz, jobject childObj, jstring elemName) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return;
    const std::string en = JStringToStd(env, elemName);
    const int32_t id = FindElementIndexByName(b->GetCached3da(mo->meshAssetId), en);
    AttachChildToMeshElem(*b, *mo, childObj, id, en, false);
}

void JNICALL JniMeshAttachChildInt(JNIEnv*, jobject thiz, jobject childObj, jint elemId) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return;
    std::string en;
    if (const auto* mesh = b->GetCached3da(mo->meshAssetId);
        mesh && elemId >= 0 && static_cast<size_t>(elemId) < mesh->elements.size()) {
        en = mesh->elements[static_cast<size_t>(elemId)].name;
    }
    AttachChildToMeshElem(*b, *mo, childObj, elemId, en, false);
}

void JNICALL JniMeshAttachChildKeepWorldStr(JNIEnv* env, jobject thiz, jobject childObj, jstring elemName) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return;
    const std::string en = JStringToStd(env, elemName);
    const int32_t id = FindElementIndexByName(b->GetCached3da(mo->meshAssetId), en);
    AttachChildToMeshElem(*b, *mo, childObj, id, en, true);
}

void JNICALL JniMeshAttachChildKeepWorldInt(JNIEnv*, jobject thiz, jobject childObj, jint elemId) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return;
    std::string en;
    if (const auto* mesh = b->GetCached3da(mo->meshAssetId);
        mesh && elemId >= 0 && static_cast<size_t>(elemId) < mesh->elements.size()) {
        en = mesh->elements[static_cast<size_t>(elemId)].name;
    }
    AttachChildToMeshElem(*b, *mo, childObj, elemId, en, true);
}

jstring JNICALL JniMeshGetElemNameAttachedTo(JNIEnv* env, jobject thiz) {
    // SRC: JavaChromeEngine/MeshObject.java:1723-1759 (returns null when not attached to a parent mesh element;
    //      SGLoadChunk checks `if (sMeshElement != null) ((MeshObject)GetParent()).AttachChild(this, sMeshElement)`).
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || mo->parentHandle == 0 || mo->attachedToElementName.empty()) {
        return nullptr;
    }
    return env->NewStringUTF(mo->attachedToElementName.c_str());
}

// Animations (.scr / .3da)
jboolean JNICALL JniMeshInitAnimSeqFile(JNIEnv* env, jobject thiz, jstring jpath) {
    // SRC: code.pak (MeshObject.InitAnimSeqFile), ChromeEngine2.c:61380-61420, RE-014/RE-015/RE-027
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || !b || !jpath) return JNI_FALSE;
    return b->LoadMeshAnimSeqFile(*mo, JStringToStd(env, jpath)) ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL JniMeshInitAnimSeqStr(JNIEnv* env, jobject thiz, jstring jtext) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return JNI_FALSE;
    return ParseAnimSeqText(JStringToStd(env, jtext), {}, mo->anim.sequences) ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL JniMeshInitAnimSeq3(JNIEnv* env, jobject thiz, jstring jname, jint firstF, jint lastF) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return JNI_FALSE;
    RuntimeMeshAnimSeqEntry e{};
    e.seqId = static_cast<int32_t>(mo->anim.sequences.size());
    e.name = JStringToStd(env, jname);
    e.firstFrame = firstF;
    e.lastFrame = lastF;
    e.fps = 30.0f;
    mo->anim.sequences.push_back(std::move(e));
    return JNI_TRUE;
}

// Per-element animation ID encoding: seqIdx * elemCount + elemIdx
// SRC: ChromeEngine2.c:61611 (FUN_1007dbd0), 61636 (FUN_1007dc40), 61654 (FUN_1007dc90), 61754-61925 (FUN_1007df00/FUN_1007e2d0)
int32_t GetMeshAnimElemCount(const chrome::level::Runtime3daMesh* mesh) {
    return (mesh && !mesh->elements.empty()) ? static_cast<int32_t>(mesh->elements.size()) : 1;
}

int32_t EncodeAnimId(int32_t elemCount, int32_t seqIdx, int32_t elemIdx) {
    if (seqIdx < 0 || elemIdx < 0 || elemCount <= 0) {
        return -1;
    }
    return seqIdx * elemCount + elemIdx;
}

bool DecodeAnimId(int32_t elemCount, int32_t animId, int32_t& outSeqIdx, int32_t& outElemIdx) {
    if (animId < 0 || elemCount <= 0) {
        return false;
    }
    outSeqIdx = animId / elemCount;
    outElemIdx = animId % elemCount;
    return true;
}

bool IsPrimaryAnimElementByIndex(const chrome::level::Runtime3daMesh* mesh, int32_t elemIdx) {
    // SRC: ChromeEngine2.c:31098-31126 (FUN_1002a420: child+0x105 != 0 blocks parent PlayAnim overwrite),
    //      ChromeEngine2.c:61754-61803 (FUN_1007df00: each CMeshElement owns its own anim slot at +0x104),
    //      code.pak (Player.AddWeapon: FPPHands ROOT_BONE="Root" -> [2] "Bip01 Root_0" parent=-1,
    //                TORSO_BONE="" -> [3] "Bip01_0" parent=2; Logan/HSoldier "Bip01_0" has parent=-1).
    // Only root elements (parent_index < 0) share the primary animation channel; child elements such as
    // FPPHands "Bip01_0" (parent="Bip01 Root_0") must use their own elementChannels entry so locomotion
    // PlayLoop on "Root" cannot interrupt weapon action animations (Reload/Fire/Get/Putaway) on "Bip01".
    if (elemIdx <= 0 || !mesh) {
        return true;
    }
    if (static_cast<size_t>(elemIdx) < mesh->elements.size()) {
        return mesh->elements[static_cast<size_t>(elemIdx)].parent_index < 0;
    }
    return false;
}

jint JNICALL JniMeshGetAnimIdSS(JNIEnv* env, jobject thiz, jstring jelem, jstring jseq) {
    // SRC: ChromeEngine2.c:61611 (FUN_1007dbd0: param_1=elem, param_2=seq -> seqIdx*elemCount + elemIdx)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return -1;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    const int32_t seqIdx = FindSeqIndexByName(mo->anim, JStringToStd(env, jseq));
    const int32_t elemIdx = ResolveAnimElementIndex(mesh, JStringToStd(env, jelem));
    return EncodeAnimId(GetMeshAnimElemCount(mesh), seqIdx, elemIdx);
}

jint JNICALL JniMeshGetAnimIdIS(JNIEnv* env, jobject thiz, jint elem, jstring jseq) {
    // SRC: ChromeEngine2.c:61636 (FUN_1007dc40: seqIdx*elemCount + elem)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elem < 0) return -1;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    const int32_t seqIdx = FindSeqIndexByName(mo->anim, JStringToStd(env, jseq));
    return EncodeAnimId(GetMeshAnimElemCount(mesh), seqIdx, elem);
}

jint JNICALL JniMeshGetAnimIdII(JNIEnv*, jobject thiz, jint elem, jint userSeqId) {
    // SRC: ChromeEngine2.c:61654 (FUN_1007dc90: seqIdx*elemCount + elem)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elem < 0) return -1;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    int32_t seqIdx = -1;
    auto it = mo->anim.userSeqIdToName.find(userSeqId);
    if (it != mo->anim.userSeqIdToName.end()) {
        seqIdx = FindSeqIndexByName(mo->anim, it->second);
    } else if (userSeqId >= 0 && static_cast<size_t>(userSeqId) < mo->anim.sequences.size()) {
        seqIdx = userSeqId;
    }
    return EncodeAnimId(GetMeshAnimElemCount(mesh), seqIdx, elem);
}

jstring JNICALL JniMeshGetAnimName(JNIEnv* env, jobject thiz, jint animId) {
    // SRC: ChromeEngine2.c:61611 (FUN_1007dbd0: seqIdx = animId / elemCount)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return env->NewStringUTF("");
    int32_t seqIdx = -1, elemIdx = -1;
    const int32_t elemCount = GetMeshAnimElemCount(b->GetCached3da(mo->meshAssetId));
    if (!DecodeAnimId(elemCount, animId, seqIdx, elemIdx) ||
        static_cast<size_t>(seqIdx) >= mo->anim.sequences.size()) {
        return env->NewStringUTF("");
    }
    return env->NewStringUTF(mo->anim.sequences[static_cast<size_t>(seqIdx)].name.c_str());
}

jstring JNICALL JniMeshGetAnimNameForUserSeqID(JNIEnv* env, jobject thiz, jint userSeqId) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return env->NewStringUTF("");
    auto it = mo->anim.userSeqIdToName.find(userSeqId);
    return env->NewStringUTF(it != mo->anim.userSeqIdToName.end() ? it->second.c_str() : "");
}

void JNICALL JniMeshSetUserSeqID(JNIEnv* env, jobject thiz, jstring jname, jint userSeqId) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        mo->anim.userSeqIdToName[userSeqId] = JStringToStd(env, jname);
    }
}

bool IsMeshElementInSubtree(const chrome::level::Runtime3daMesh* mesh,
                            int32_t candidateIdx,
                            int32_t rootElemIdx) {
    if (candidateIdx == rootElemIdx) {
        return true;
    }
    if (!mesh || candidateIdx < 0 || static_cast<size_t>(candidateIdx) >= mesh->elements.size()) {
        return false;
    }
    int32_t cur = mesh->elements[static_cast<size_t>(candidateIdx)].parent_index;
    int guard = 0;
    while (cur >= 0 && static_cast<size_t>(cur) < mesh->elements.size() && guard++ < 64) {
        if (cur == rootElemIdx) {
            return true;
        }
        cur = mesh->elements[static_cast<size_t>(cur)].parent_index;
    }
    return false;
}

void ClearSubtreeLocalOverrides(const chrome::level::Runtime3daMesh* mesh,
                                RuntimeMeshAnimState& anim,
                                int32_t rootElemIdx) {
    // SRC: ChromeEngine2.c:61984-62055 (FUN_1007e5e0/FUN_1007e690: clear overrides only in element's subtree)
    for (auto it = anim.elementLocalOverrides.begin(); it != anim.elementLocalOverrides.end();) {
        if (IsMeshElementInSubtree(mesh, it->first, rootElemIdx)) {
            it = anim.elementLocalOverrides.erase(it);
        } else {
            ++it;
        }
    }
}

jint PlayAnimOnElement(RuntimeJniBridge& b,
                       RuntimeMeshObject& mo,
                       int32_t elemIdx,
                       int32_t seqIdx,
                       int32_t loops,
                       float startTimeSec,
                       bool isAtTime) {
    // SRC: ChromeEngine2.c:31098-31126 (FUN_1002a420), 61754-61925 (FUN_1007df00 / FUN_1007e070 / FUN_1007e2d0),
    //      Original/ChromeEngine2.dll:0x1007D6E0 / 0x1007D940 / 0x1007E352-0x1007E357, JavaChromeEngine/MeshObject.java:352-366
    const auto* mesh = b.GetCached3da(mo.meshAssetId);
    const int32_t elemCount = GetMeshAnimElemCount(mesh);
    if (seqIdx < 0 || static_cast<size_t>(seqIdx) >= mo.anim.sequences.size() || elemIdx < 0) {
        return -1;
    }
    const int32_t encodedId = EncodeAnimId(elemCount, seqIdx, elemIdx);
    const auto& seq = mo.anim.sequences[static_cast<size_t>(seqIdx)];

    auto computeInitFrame = [&]() -> float {
        if (!isAtTime) {
            return static_cast<float>(seq.firstFrame);
        }
        // SRC: ChromeEngine2.c:61838-61848 (FUN_1007e070), 61892-61907 (FUN_1007e2d0):
        // fVar1 = module->levelTime (module+0xfe8) - fTime; relFrame = fVar1 * seq.fps;
        // if (fVar1 > 0): wrap via fmod(relFrame, span), or clamp to span if floor(relFrame/span) >= loops.
        const float elapsedSec = b.GetObjectTime(mo.handleId) - startTimeSec;
        const float span = static_cast<float>(std::abs(seq.lastFrame - seq.firstFrame));
        float relFrame = elapsedSec * seq.fps;
        if (elapsedSec > 0.0f) {
            if (span > 0.0f) {
                const double completedLoops =
                    std::floor(static_cast<double>(relFrame) / static_cast<double>(span));
                if (loops > 0 && completedLoops >= static_cast<double>(loops)) {
                    relFrame = span;
                } else {
                    relFrame = std::fmod(relFrame, span);
                }
            } else {
                relFrame = 0.0f;
            }
        }
        // SRC: Original/ChromeEngine2.dll:0x1007E42A-0x1007E455 (reversed +0xc==1: first - rel; forward: first + rel)
        return (seq.lastFrame < seq.firstFrame)
                   ? (static_cast<float>(seq.firstFrame) - relFrame)
                   : (static_cast<float>(seq.firstFrame) + relFrame);
    };

    const bool isInfiniteLoop = (loops <= 0); // SRC: Original/ChromeEngine2.dll:0x1007E355-0x1007E357 (cmp loops,0; jle), MeshObject.java:352
    const int32_t initLoopsRemaining = (loops > 0) ? loops : 0;

    if (IsPrimaryAnimElementByIndex(mesh, elemIdx)) {
        if (isAtTime) {
            // SRC: ChromeEngine2.c:61830 (FUN_1007e070), 61885 (FUN_1007e2d0): early return if same seq already playing
            if (mo.anim.playing && mo.anim.activeSeqId == seqIdx) {
                return encodedId;
            }
        } else if (mo.anim.playing && mo.anim.activeSeqId == seqIdx && isInfiniteLoop && mo.anim.looping) {
            return encodedId;
        }
        if (mo.anim.activeSeqId >= 0 && mo.anim.activeSeqId != seqIdx && mo.anim.morphTime > 0.001f) {
            mo.anim.prevSeqId = mo.anim.activeSeqId;
            mo.anim.morphFromFrame = mo.anim.currentFrame;
            mo.anim.morphAlpha = 0.0f;
        } else {
            mo.anim.prevSeqId = -1;
            mo.anim.morphAlpha = 1.0f;
        }
        mo.anim.activeSeqId = seqIdx;
        mo.anim.primaryElementIndex = elemIdx;
        mo.anim.activeSeqName = seq.name;
        mo.anim.currentFrame = computeInitFrame();
        mo.anim.playing = true;
        mo.anim.hasManualFrame = false;
        mo.anim.looping = isInfiniteLoop;
        mo.anim.loopsRemaining = initLoopsRemaining;
        ClearSubtreeLocalOverrides(mesh, mo.anim, elemIdx);
        // SRC: ChromeEngine2.c:61754-61803 (FUN_1007df00 -> FUN_1002a420:31109):
        // Playing primary anim clears elementChannels on elemIdx and non-playing descendants (child+0x105 == 0)
        // so stale SetFrame slots cannot shadow it while active secondary subtree anims (e.g. Bip01 Spine) keep playing.
        for (auto it = mo.anim.elementChannels.begin(); it != mo.anim.elementChannels.end();) {
            if (it->first == elemIdx || (!it->second.playing && IsMeshElementInSubtree(mesh, it->first, elemIdx))) {
                it = mo.anim.elementChannels.erase(it);
            } else {
                ++it;
            }
        }
        ++mo.anim.animRevision;
    } else {
        auto& ch = mo.anim.elementChannels[elemIdx];
        ch.elementIndex = elemIdx;
        if (isAtTime) {
            // SRC: ChromeEngine2.c:61830 (FUN_1007e070), 61885 (FUN_1007e2d0): early return if same seq already playing
            if (ch.playing && ch.activeSeqId == seqIdx) {
                return encodedId;
            }
        } else if (ch.playing && ch.activeSeqId == seqIdx && isInfiniteLoop && ch.looping) {
            return encodedId;
        }
        const float effMorph = (ch.morphTime > 0.001f) ? ch.morphTime : mo.anim.morphTime;
        // SRC: ChromeEngine2.c:61777-61779 (FUN_1007df00: prevSeq = elem->activeSeq, morphFromFrame = elem->currentFrame)
        const bool chOwnsPose = ch.hasManualFrame || (ch.playing && ch.activeSeqId >= 0);
        const int32_t prevId = chOwnsPose ? ch.activeSeqId : mo.anim.activeSeqId;
        const float prevFrame = chOwnsPose ? ch.currentFrame : mo.anim.currentFrame;
        if (prevId >= 0 && prevId != seqIdx && effMorph > 0.001f) {
            ch.prevSeqId = prevId;
            ch.morphFromFrame = prevFrame;
            ch.morphAlpha = 0.0f;
        } else {
            ch.prevSeqId = -1;
            ch.morphAlpha = 1.0f;
        }
        ch.activeSeqId = seqIdx;
        ch.currentFrame = computeInitFrame();
        ch.playing = true;
        ch.hasManualFrame = false;
        ch.looping = isInfiniteLoop;
        ch.loopsRemaining = initLoopsRemaining;
        ClearSubtreeLocalOverrides(mesh, mo.anim, elemIdx);
        // SRC: ChromeEngine2.c:61754-61803 (FUN_1007df00 -> FUN_1002a420:31109): clear non-playing descendant channels (child+0x105 == 0)
        for (auto it = mo.anim.elementChannels.begin(); it != mo.anim.elementChannels.end();) {
            if (it->first != elemIdx && !it->second.playing && IsMeshElementInSubtree(mesh, it->first, elemIdx)) {
                it = mo.anim.elementChannels.erase(it);
            } else {
                ++it;
            }
        }
        ++mo.anim.animRevision;
    }

    if (!mo.childHandles.empty()) {
        b.SyncMeshElementAttachedChildren(mo);
    }
    return encodedId;
}

jint JNICALL JniMeshPlayAnimII(JNIEnv*, jobject thiz, jint animId, jint loops) {
    // SRC: ChromeEngine2.c:61754-61803 (FUN_1007df00: seqIdx=animId/elemCount, elemIdx=animId%elemCount)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || animId < 0) return -1;
    int32_t seqIdx = -1, elemIdx = -1;
    const int32_t elemCount = GetMeshAnimElemCount(b->GetCached3da(mo->meshAssetId));
    if (!DecodeAnimId(elemCount, animId, seqIdx, elemIdx)) return -1;
    return PlayAnimOnElement(*b, *mo, elemIdx, seqIdx, loops, 0.0f, false);
}

jint JNICALL JniMeshPlayAnimSSI(JNIEnv* env, jobject thiz, jstring jelem, jstring jseq, jint loops) {
    // SRC: ChromeEngine2.c:61868 (FUN_1007e2d0: param_2=elem, param_3=seq)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return -1;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    const int32_t elemIdx = ResolveAnimElementIndex(mesh, JStringToStd(env, jelem));
    const int32_t seqIdx = FindSeqIndexByName(mo->anim, JStringToStd(env, jseq));
    return PlayAnimOnElement(*b, *mo, elemIdx, seqIdx, loops, 0.0f, false);
}

jint JNICALL JniMeshPlayAnimAtTimeIF(JNIEnv*, jobject thiz, jint animId, jfloat timeSec) {
    // SRC: Original/ChromeEngine2.dll:0x10082F40 (0x10082F8E: push 1 -> 0x1007D6E0),
    //      ChromeEngine2.c:61808-61860 (FUN_1007e070: param_3 = 1 loop, fVar1 = module+0xfe8 - param_1)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || animId < 0) return -1;
    int32_t seqIdx = -1, elemIdx = -1;
    const int32_t elemCount = GetMeshAnimElemCount(b->GetCached3da(mo->meshAssetId));
    if (!DecodeAnimId(elemCount, animId, seqIdx, elemIdx)) return -1;
    return PlayAnimOnElement(*b, *mo, elemIdx, seqIdx, 1, timeSec, true);
}

jint JNICALL JniMeshPlayAnimAtTimeSSF(JNIEnv* env, jobject thiz, jstring jelem, jstring jseq, jfloat timeSec) {
    // SRC: Original/ChromeEngine2.dll:0x10082DB0 (0x10082EB6: push 1 -> 0x1007D940),
    //      ChromeEngine2.c:61863-61918 (FUN_1007e2d0: param_4 = 1 loop, fVar1 = module+0xfe8 - param_1)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return -1;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    const int32_t elemIdx = ResolveAnimElementIndex(mesh, JStringToStd(env, jelem));
    const int32_t seqIdx = FindSeqIndexByName(mo->anim, JStringToStd(env, jseq));
    return PlayAnimOnElement(*b, *mo, elemIdx, seqIdx, 1, timeSec, true);
}

void JNICALL JniMeshStartAnimI(JNIEnv*, jobject thiz, jint elem) {
    // SRC: ChromeEngine2.c:61968 (FUN_1007e5b0)
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        const auto* mesh = b->GetCached3da(mo->meshAssetId);
        if (IsPrimaryAnimElementByIndex(mesh, elem)) {
            if (mo->anim.activeSeqId >= 0) {
                mo->anim.playing = true;
                ++mo->anim.animRevision;
            }
        } else if (auto it = mo->anim.elementChannels.find(elem);
                   it != mo->anim.elementChannels.end() && it->second.activeSeqId >= 0) {
            it->second.playing = true;
            ++mo->anim.animRevision;
        }
    }
}

void JNICALL JniMeshStartAnimS(JNIEnv* env, jobject thiz, jstring jelem) {
    // SRC: ChromeEngine2.c:61955 (FUN_1007e570)
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        const auto* mesh = b->GetCached3da(mo->meshAssetId);
        const int32_t elemIdx = ResolveAnimElementIndex(mesh, JStringToStd(env, jelem));
        if (elemIdx >= 0) {
            JniMeshStartAnimI(env, thiz, elemIdx);
        }
    }
}

void JNICALL JniMeshStopAnimI(JNIEnv*, jobject thiz, jint elem) {
    // SRC: ChromeEngine2.c:61944 (FUN_1007e540)
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        const auto* mesh = b->GetCached3da(mo->meshAssetId);
        if (IsPrimaryAnimElementByIndex(mesh, elem)) {
            mo->anim.playing = false;
            ++mo->anim.animRevision;
        } else if (auto it = mo->anim.elementChannels.find(elem); it != mo->anim.elementChannels.end()) {
            // SRC: ChromeEngine2.c:61944 (FUN_1007e540 only clears +0x105=0; +0x128 stays at stopped frame
            //      unless a playing ancestor overwrites it via FUN_1002a4e0 at 0x1007E48D)
            if (it->second.playing && it->second.activeSeqId >= 0) {
                bool ancestorPlaying = false;
                if (mesh && elem >= 0 && static_cast<size_t>(elem) < mesh->elements.size()) {
                    int32_t cur = mesh->elements[static_cast<size_t>(elem)].parent_index;
                    int guard = 0;
                    while (cur >= 0 && static_cast<size_t>(cur) < mesh->elements.size() && guard++ < 64) {
                        if (auto ancIt = mo->anim.elementChannels.find(cur);
                            ancIt != mo->anim.elementChannels.end() && ancIt->second.playing) {
                            ancestorPlaying = true;
                            break;
                        }
                        if (mesh->elements[static_cast<size_t>(cur)].parent_index < 0) {
                            ancestorPlaying = mo->anim.playing;
                            break;
                        }
                        cur = mesh->elements[static_cast<size_t>(cur)].parent_index;
                    }
                }
                if (!ancestorPlaying) {
                    it->second.hasManualFrame = true;
                }
            }
            it->second.playing = false;
            ++mo->anim.animRevision;
        }
    }
}

void JNICALL JniMeshStopAnimS(JNIEnv* env, jobject thiz, jstring jelem) {
    // SRC: ChromeEngine2.c:61944 (FUN_1007e540)
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        const auto* mesh = b->GetCached3da(mo->meshAssetId);
        const int32_t elemIdx = ResolveAnimElementIndex(mesh, JStringToStd(env, jelem));
        if (elemIdx >= 0) {
            JniMeshStopAnimI(env, thiz, elemIdx);
        }
    }
}

jboolean JNICALL JniMeshIsPlayingI(JNIEnv*, jobject thiz, jint animId) {
    // SRC: ChromeEngine2.c:61925-61942 (FUN_1007e490: checks elem[animId%N].activeSeq == animId/N && playing)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || animId < 0) return JNI_FALSE;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    int32_t seqIdx = -1, elemIdx = -1;
    if (!DecodeAnimId(GetMeshAnimElemCount(mesh), animId, seqIdx, elemIdx)) return JNI_FALSE;
    if (IsPrimaryAnimElementByIndex(mesh, elemIdx)) {
        return (mo->anim.playing && mo->anim.activeSeqId == seqIdx) ? JNI_TRUE : JNI_FALSE;
    }
    if (auto it = mo->anim.elementChannels.find(elemIdx); it != mo->anim.elementChannels.end()) {
        return (it->second.playing && it->second.activeSeqId == seqIdx) ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

jboolean JNICALL JniMeshIsPlayingS(JNIEnv* env, jobject thiz, jstring jelem) {
    // SRC: ChromeEngine2.c:61925-61975 (FUN_1007e490 / FUN_1007e570)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return JNI_FALSE;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    const int32_t elemIdx = ResolveAnimElementIndex(mesh, JStringToStd(env, jelem));
    if (elemIdx < 0) return JNI_FALSE;
    if (IsPrimaryAnimElementByIndex(mesh, elemIdx)) {
        return mo->anim.playing ? JNI_TRUE : JNI_FALSE;
    }
    if (auto it = mo->anim.elementChannels.find(elemIdx); it != mo->anim.elementChannels.end()) {
        return it->second.playing ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

void ApplySetFrameToElementOrAll(const chrome::level::Runtime3daMesh* mesh,
                                 RuntimeMeshAnimState& anim,
                                 int32_t seqIdx,
                                 float frame,
                                 int32_t elem) {
    // SRC: ChromeEngine2.c:61984-62055 (FUN_1007e5e0/FUN_1007e690), 31130-31144 (FUN_1002a4e0), 31246-31280 (FUN_1002a6b0/a970)
    // elem < 0: update all elements globally; primary elem (e.g. 0 in DoorsObject.OnCreate SetFrame(60, 0)): update primary slot
    // so subsequent PlayAnim on elem 0 overwrites the same slot instead of being shadowed by a stale elementChannels[0].
    if (elem < 0 || IsPrimaryAnimElementByIndex(mesh, elem)) {
        if (seqIdx >= 0 && static_cast<size_t>(seqIdx) < anim.sequences.size()) {
            anim.activeSeqId = seqIdx;
            anim.activeSeqName = anim.sequences[static_cast<size_t>(seqIdx)].name;
        }
        anim.currentFrame = frame;
        anim.hasManualFrame = true;
        anim.morphAlpha = 1.0f;
        anim.prevSeqId = -1;
        if (elem < 0) {
            anim.elementChannels.clear();
            anim.elementLocalOverrides.clear();
        } else {
            ClearSubtreeLocalOverrides(mesh, anim, elem);
            // SRC: ChromeEngine2.c:31135 (FUN_1002a4e0: propagate only to non-playing descendants, child+0x105 == 0)
            for (auto it = anim.elementChannels.begin(); it != anim.elementChannels.end();) {
                if (it->first == elem || (!it->second.playing && IsMeshElementInSubtree(mesh, it->first, elem))) {
                    it = anim.elementChannels.erase(it);
                } else {
                    ++it;
                }
            }
        }
    } else {
        auto& ch = anim.elementChannels[elem];
        ch.elementIndex = elem;
        if (seqIdx >= 0 && static_cast<size_t>(seqIdx) < anim.sequences.size()) {
            ch.activeSeqId = seqIdx;
        }
        ch.currentFrame = frame;
        ch.hasManualFrame = true;
        ch.morphAlpha = 1.0f;
        ch.prevSeqId = -1;
        // Clear stale overrides and child channel overrides strictly within elem's subtree
        ClearSubtreeLocalOverrides(mesh, anim, elem);
        for (auto it = anim.elementChannels.begin(); it != anim.elementChannels.end();) {
            if (it->first != elem && IsMeshElementInSubtree(mesh, it->first, elem)) {
                it = anim.elementChannels.erase(it);
            } else {
                ++it;
            }
        }
    }
    ++anim.animRevision;
}

void JNICALL JniMeshSetFrameFI(JNIEnv*, jobject thiz, jfloat frame, jint elem) {
    // SRC: ChromeEngine2.c:61984-62014 (FUN_1007e5e0 -> FUN_1002a4e0/a560/a970),
    //      JavaChromeEngine/MeshObject.java:411 (SetFrame(float fFrame, int iElem))
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        const auto* mesh = b->GetCached3da(mo->meshAssetId);
        ApplySetFrameToElementOrAll(mesh, mo->anim, -1, frame, elem);
        if (!mo->childHandles.empty()) {
            b->SyncMeshElementAttachedChildren(*mo);
        }
    }
}

void JNICALL JniMeshSetFrameIFI(JNIEnv*, jobject thiz, jint animId, jfloat frame, jint elem) {
    // SRC: ChromeEngine2.c:62018-62055 (FUN_1007e690 -> FUN_1002a5a0/a6b0/a970),
    //      JavaChromeEngine/MeshObject.java:413 (SetFrame(int animId, float frame, int elem))
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        const auto* mesh = b->GetCached3da(mo->meshAssetId);
        int32_t seqIdx = -1;
        int32_t decodedElem = -1;
        if (animId >= 0) {
            const int32_t elemCount = GetMeshAnimElemCount(mesh);
            if (!DecodeAnimId(elemCount, animId, seqIdx, decodedElem)) {
                seqIdx = animId;
            }
        }
        const int32_t targetElem = (elem >= 0) ? elem : decodedElem;
        ApplySetFrameToElementOrAll(mesh, mo->anim, seqIdx, frame, targetElem);
        if (!mo->childHandles.empty()) {
            b->SyncMeshElementAttachedChildren(*mo);
        }
    }
}

void JNICALL JniMeshSetFrameSFI(JNIEnv* env, jobject thiz, jstring jseq, jfloat frame, jint elem) {
    // SRC: ChromeEngine2.c:62018-62055 (FUN_1007e690 -> FUN_1002a5a0/a6b0/a970),
    //      JavaChromeEngine/MeshObject.java:412 (SetFrame(String seqName, float frame, int elem))
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        const std::string seqName = JStringToStd(env, jseq);
        const int32_t seqIdx = FindSeqIndexByName(mo->anim, seqName);
        const auto* mesh = b->GetCached3da(mo->meshAssetId);
        ApplySetFrameToElementOrAll(mesh, mo->anim, seqIdx, frame, elem);
        if (!mo->childHandles.empty()) {
            b->SyncMeshElementAttachedChildren(*mo);
        }
    }
}

jint JNICALL JniMeshGetFirstFrame(JNIEnv*, jobject thiz, jint animId) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0;
    int32_t seqIdx = -1, elemIdx = -1;
    if (!DecodeAnimId(GetMeshAnimElemCount(b->GetCached3da(mo->meshAssetId)), animId, seqIdx, elemIdx) ||
        static_cast<size_t>(seqIdx) >= mo->anim.sequences.size()) {
        return 0;
    }
    return mo->anim.sequences[static_cast<size_t>(seqIdx)].firstFrame;
}

jint JNICALL JniMeshGetLastFrame(JNIEnv*, jobject thiz, jint animId) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0;
    int32_t seqIdx = -1, elemIdx = -1;
    if (!DecodeAnimId(GetMeshAnimElemCount(b->GetCached3da(mo->meshAssetId)), animId, seqIdx, elemIdx) ||
        static_cast<size_t>(seqIdx) >= mo->anim.sequences.size()) {
        return 0;
    }
    return mo->anim.sequences[static_cast<size_t>(seqIdx)].lastFrame;
}

jfloat JNICALL JniMeshGetNumFrames(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0.0f;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    return mesh ? static_cast<jfloat>(mesh->frame_count) : 0.0f;
}

jfloat JNICALL JniMeshGetAnimLengthI(JNIEnv*, jobject thiz, jint animId) {
    // SRC: ChromeEngine2.c:61611 (FUN_1007dbd0: seqIdx = animId / elemCount)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0.0f;
    int32_t seqIdx = -1, elemIdx = -1;
    if (!DecodeAnimId(GetMeshAnimElemCount(b->GetCached3da(mo->meshAssetId)), animId, seqIdx, elemIdx) ||
        static_cast<size_t>(seqIdx) >= mo->anim.sequences.size()) {
        return 0.0f;
    }
    const auto& s = mo->anim.sequences[static_cast<size_t>(seqIdx)];
    const float frames = static_cast<float>(std::abs(s.lastFrame - s.firstFrame));
    return (s.fps > 0.0f) ? (frames / s.fps) : 0.0f;
}

jfloat JNICALL JniMeshGetAnimLengthS(JNIEnv* env, jobject thiz, jstring jname) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0.0f;
    const int32_t seqIdx = FindSeqIndexByName(mo->anim, JStringToStd(env, jname));
    if (seqIdx < 0 || static_cast<size_t>(seqIdx) >= mo->anim.sequences.size()) return 0.0f;
    const auto& s = mo->anim.sequences[static_cast<size_t>(seqIdx)];
    const float frames = static_cast<float>(std::abs(s.lastFrame - s.firstFrame));
    return (s.fps > 0.0f) ? (frames / s.fps) : 0.0f;
}

void JNICALL JniMeshSetAnimLengthS(JNIEnv* env, jobject thiz, jstring jname, jfloat lenSec) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || lenSec <= 0.0f) return;
    const int32_t id = FindSeqIndexByName(mo->anim, JStringToStd(env, jname));
    if (id >= 0 && static_cast<size_t>(id) < mo->anim.sequences.size()) {
        auto& s = mo->anim.sequences[static_cast<size_t>(id)];
        const float frames = static_cast<float>(std::max(1, std::abs(s.lastFrame - s.firstFrame)));
        s.fps = frames / lenSec;
    }
}

void JNICALL JniMeshSetAnimFreqI(JNIEnv*, jobject thiz, jint animId, jfloat f) {
    // SRC: Original/ChromeEngine2.dll:0x1007df90 (CModelObject::SetAnimFreq(int, float): seqIdx = animId / elemCount -> seq[seqIdx].fps = f),
    //      JavaChromeEngine/MeshObject.java:483-487
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || !std::isfinite(f) || f < 0.0f) return;
    int32_t seqIdx = -1, elemIdx = -1;
    if (DecodeAnimId(GetMeshAnimElemCount(b->GetCached3da(mo->meshAssetId)), animId, seqIdx, elemIdx) &&
        static_cast<size_t>(seqIdx) < mo->anim.sequences.size()) {
        mo->anim.sequences[static_cast<size_t>(seqIdx)].fps = f;
    }
}

void JNICALL JniMeshSetAnimFreqS(JNIEnv* env, jobject thiz, jstring jseqName, jfloat f) {
    // SRC: Original/ChromeEngine2.dll:0x1007df30 (CModelObject::SetAnimFreq(const char*, float): "" updates all sequences, else FUN_10080630 -> seq->fps = f),
    //      ChromeEngine2.c:63198 (FUN_10080630), JavaChromeEngine/MeshObject.java:478-481
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || mo->anim.sequences.empty() || !std::isfinite(f) || f < 0.0f) return;
    const std::string seqName = JStringToStd(env, jseqName);
    if (seqName.empty()) {
        for (auto& s : mo->anim.sequences) {
            s.fps = f;
        }
        return;
    }
    const int32_t seqIdx = FindSeqIndexByName(mo->anim, seqName);
    if (seqIdx >= 0 && static_cast<size_t>(seqIdx) < mo->anim.sequences.size()) {
        mo->anim.sequences[static_cast<size_t>(seqIdx)].fps = f;
    }
}

jfloat JNICALL JniMeshGetAnimFreqI(JNIEnv*, jobject thiz, jint animId) {
    // SRC: Original/ChromeEngine2.dll:0x1007e000 (CModelObject::GetAnimFreq(int): seqIdx = animId / elemCount -> seq[seqIdx].fps, else 0.0f),
    //      JavaChromeEngine/MeshObject.java:495-499
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0.0f;
    int32_t seqIdx = -1, elemIdx = -1;
    if (DecodeAnimId(GetMeshAnimElemCount(b->GetCached3da(mo->meshAssetId)), animId, seqIdx, elemIdx) &&
        static_cast<size_t>(seqIdx) < mo->anim.sequences.size()) {
        return mo->anim.sequences[static_cast<size_t>(seqIdx)].fps;
    }
    return 0.0f;
}

jfloat JNICALL JniMeshGetAnimFreqS(JNIEnv* env, jobject thiz, jstring jseqName) {
    // SRC: Original/ChromeEngine2.dll:0x1007dfe0 (CModelObject::GetAnimFreq(const char*): FUN_10080630 -> seq->fps, else 0.0f),
    //      ChromeEngine2.c:63198 (FUN_10080630), JavaChromeEngine/MeshObject.java:489-493
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0.0f;
    const int32_t seqIdx = FindSeqIndexByName(mo->anim, JStringToStd(env, jseqName));
    if (seqIdx >= 0 && static_cast<size_t>(seqIdx) < mo->anim.sequences.size()) {
        return mo->anim.sequences[static_cast<size_t>(seqIdx)].fps;
    }
    return 0.0f;
}

void JNICALL JniMeshSetAnimMorphI(JNIEnv*, jobject thiz, jint elem, jfloat t, jboolean rec) {
    // SRC: ChromeEngine2.c:62115-62148 (FUN_1007ea50: clamp negative elem to 0, <=0.001 disables morph,
    //      rec!=0 loops uVar2..elemCount-1 setting +0x130 on all elements from startElem onward)
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        const auto* mesh = b->GetCached3da(mo->meshAssetId);
        const int32_t startElem = (elem < 0) ? 0 : elem;
        const float effectiveMorph = (t > 0.001f) ? t : 0.0f;
        const bool isPrimary = IsPrimaryAnimElementByIndex(mesh, startElem);
        if (rec == JNI_TRUE) {
            if (isPrimary || startElem == 0 || mo->anim.primaryElementIndex >= startElem) {
                mo->anim.morphTime = effectiveMorph;
            }
            for (auto& [chElemIdx, ch] : mo->anim.elementChannels) {
                if (chElemIdx >= startElem) {
                    ch.morphTime = effectiveMorph;
                }
            }
            if (!isPrimary) {
                auto& ch = mo->anim.elementChannels[startElem];
                ch.elementIndex = startElem;
                ch.morphTime = effectiveMorph;
            }
        } else if (isPrimary) {
            mo->anim.morphTime = effectiveMorph;
        } else {
            auto& ch = mo->anim.elementChannels[startElem];
            ch.elementIndex = startElem;
            ch.morphTime = effectiveMorph;
        }
    }
}

void JNICALL JniMeshSetAnimMorphS(JNIEnv* env, jobject thiz, jstring jelem, jfloat t, jboolean rec) {
    // SRC: Original/ChromeEngine2.dll:0x1007E090-0x1007E0B6 (calls CMeshHierarchy::GetElementIndex 0x1002AB00
    //      == FUN_1002af20 raw lookup, NOT FUN_1007f210; "" -> -1, clamped to 0 by FUN_1007ea50 so rec=true
    //      updates all elements 0..N-1 including both "Bip01 Root_0" and "Bip01_0"),
    //      ChromeEngine2.c:62115-62148 (FUN_1007ea50), code.pak MeshObject.SetAnimMorphTime(float) -> ("", f, true)
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        const int32_t elemIdx = FindElementIndexByName(b->GetCached3da(mo->meshAssetId), JStringToStd(env, jelem));
        JniMeshSetAnimMorphI(env, thiz, elemIdx, t, rec);
    }
}

jfloat JNICALL JniMeshGetAnimMorphI(JNIEnv*, jobject thiz, jint elem) {
    // SRC: ChromeEngine2.c:62115-62148 (FUN_1007ea50), Original/ChromeEngine2.dll:0x1007E1F0-0x1007E238
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0.0f;
    if (!IsPrimaryAnimElementByIndex(b->GetCached3da(mo->meshAssetId), elem)) {
        if (auto it = mo->anim.elementChannels.find(elem); it != mo->anim.elementChannels.end()) {
            return it->second.morphTime;
        }
    }
    return mo->anim.morphTime;
}

jfloat JNICALL JniMeshGetAnimMorphS(JNIEnv* env, jobject thiz, jstring jelem) {
    // SRC: Original/ChromeEngine2.dll:0x1007E1C0-0x1007E1DF (calls CMeshHierarchy::GetElementIndex 0x1002AB00
    //      == FUN_1002af20 raw lookup, then forwards -1 clamped to 0 into GetAnimMorphTime(int) 0x1007E1F0)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0.0f;
    const int32_t elemIdx = FindElementIndexByName(b->GetCached3da(mo->meshAssetId), JStringToStd(env, jelem));
    return JniMeshGetAnimMorphI(env, thiz, elemIdx);
}

void JNICALL JniMeshSetAnimBlock(JNIEnv* env, jobject thiz, jstring jname, jboolean blk) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b)) {
        const int32_t id = FindSeqIndexByName(mo->anim, JStringToStd(env, jname));
        if (id >= 0 && static_cast<size_t>(id) < mo->anim.sequences.size()) {
            mo->anim.sequences[static_cast<size_t>(id)].blocked = (blk == JNI_TRUE);
        }
    }
}

void JNICALL JniMeshSetAnimType(JNIEnv*, jobject thiz, jbyte animType, jbyte boneId, jboolean rec) {
    // SRC: ChromeEngine2.c:62409-62442 (FUN_1007f710), 31148-31161 (FUN_1002a530)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return;
    mo->anim.animType = static_cast<uint8_t>(animType);
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    const char* boneName = BoneIdToDefaultName(static_cast<int8_t>(boneId));
    int32_t elemId = -1;
    if (boneName && mesh) {
        elemId = FindElementIndexByName(mesh, boneName);
        if (elemId < 0 && std::strncmp(boneName, "Bip01 ", 6) == 0) {
            elemId = FindElementIndexByName(mesh, boneName + 6);
        }
    }
    if (elemId >= 0) {
        SetElementAnimTypeRecursive(*b, mesh, *mo, elemId, static_cast<uint8_t>(animType), rec == JNI_TRUE);
    }
}

void JNICALL JniMeshSetElemAnimType(JNIEnv*, jobject thiz, jint elemId, jbyte animType, jboolean rec) {
    // SRC: ChromeEngine2.c:62409-62442 (FUN_1007f6d0: per-element +0x104 only), 31148-31161 (FUN_1002a530)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    SetElementAnimTypeRecursive(*b, mesh, *mo, elemId, static_cast<uint8_t>(animType), rec == JNI_TRUE);
}

void JNICALL JniMeshBoneRotate(JNIEnv*, jobject thiz, jbyte boneId, jobject axisObj, jfloat angleDeg, jboolean relative) {
    // SRC: ChromeEngine2.c:62335-62407 (FUN_1007f4e0: map boneId -> elemIdx, then quaternion SLERP rotation)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || !axisObj) return;
    const char* name = BoneIdToDefaultName(static_cast<int8_t>(boneId));
    if (!name) return;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    int32_t elemId = FindElementIndexByName(mesh, name);
    if (elemId < 0 && std::strncmp(name, "Bip01 ", 6) == 0) {
        elemId = FindElementIndexByName(mesh, name + 6);
    }
    if (elemId < 0) return;
    float axis[3] = {0.0f, 1.0f, 0.0f};
    b->ReadJavaVector(axisObj, axis);
    ApplyElementProceduralRotation(*b, *mo, elemId, axis, angleDeg, relative == JNI_TRUE);
}

// Biped Bones (EBones 0..21)
jboolean JNICALL JniMeshIsBiped(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return JNI_FALSE;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    return (FindElementIndexByName(mesh, "Bip01") >= 0 || FindElementIndexByName(mesh, "Bip01 Pelvis") >= 0)
               ? JNI_TRUE
               : JNI_FALSE;
}

int32_t ResolveBoneElemIndex(const chrome::level::Runtime3daMesh* mesh, int8_t boneId) {
    // SRC: ChromeEngine2.c:60514-60522 (FUN_1007b390 populates +0x698[0..21] via FUN_1007f210),
    //      ChromeEngine2.c:62164-62245 (FUN_1007f210 tries "Bip01 " + name then bare name via FUN_1002af20)
    const char* name = BoneIdToDefaultName(boneId);
    if (!name || !mesh) return -1;
    const int32_t idx = FindElementIndexByName(mesh, name);
    if (idx >= 0) return idx;
    if (std::strncmp(name, "Bip01 ", 6) == 0) {
        return FindElementIndexByName(mesh, name + 6);
    }
    return -1;
}

jint JNICALL JniMeshGetElemFromBoneID(JNIEnv*, jobject thiz, jbyte boneId) {
    // SRC: ChromeEngine2.c:60514-60522 (FUN_1007b390), ChromeEngine2.c:62164-62245 (FUN_1007f210)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return -1;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    return ResolveBoneElemIndex(mesh, static_cast<int8_t>(boneId));
}

jbyte JNICALL JniMeshGetBoneIDFromElem(JNIEnv*, jobject thiz, jint elemId) {
    // SRC: Original/ChromeEngine2.dll:0x100839e0 (GetBoneIDFromMeshElem scans this+0x698[0..21] for == elemId, returns -1 if not found),
    //      ChromeEngine2.c:26422-26423 (FUN_10023170 sets CMesh+0x14 / CMeshObject+0x338 = 1 if any LOD0 elem has type == 4),
    //      ChromeEngine2.c:60514-60529 (FUN_1007b390 populates +0x698[0..21] via FUN_1007f210 only when +0x338 != 0, else -1)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0) return -1;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh || static_cast<size_t>(elemId) >= mesh->elements.size()) return -1;
    bool hasLod0Bone = false;
    for (const auto& el : mesh->elements) {
        if (el.name.size() >= 2u && el.name[el.name.size() - 2u] == '_') {
            const char d = el.name.back();
            if (d >= '1' && d <= '9') continue;
        }
        if (el.type == 4u) {
            hasLod0Bone = true;
            break;
        }
    }
    if (!hasLod0Bone) return -1;
    for (int8_t id = 0; id < 22; ++id) {
        if (ResolveBoneElemIndex(mesh, id) == elemId) {
            return id;
        }
    }
    return -1;
}

jobject JNICALL JniMeshGetBoneJointPos(JNIEnv* env, jobject thiz, jbyte boneId) {
    const jint elemId = JniMeshGetElemFromBoneID(env, thiz, boneId);
    return JniMeshGetElementPosRet(env, thiz, elemId);
}

jobject JNICALL JniMeshGetBoneDirVec(JNIEnv* env, jobject thiz, jbyte boneId) {
    // SRC: ChromeEngine2.c:62445-62478 (FUN_1007f760: normalized +X axis worldMat[0..2], fallback (1,0,0))
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(1.0f, 0.0f, 0.0f)) : nullptr;
    const jint elemId = JniMeshGetElemFromBoneID(env, thiz, boneId);
    float worldMat[16]{};
    if (elemId >= 0 && b->ComputeMeshElementWorldMatrix(*mo, elemId, worldMat)) {
        float dir[3] = {worldMat[0], worldMat[1], worldMat[2]};
        if (NormalizeVec3Local(dir)) {
            return static_cast<jobject>(b->CreateJavaVector(dir[0], dir[1], dir[2]));
        }
    }
    return static_cast<jobject>(b->CreateJavaVector(1.0f, 0.0f, 0.0f));
}

jobject JNICALL JniMeshGetBonePerpVec(JNIEnv* env, jobject thiz, jbyte boneId) {
    // SRC: ChromeEngine2.c:62480-62512 (FUN_1007f840: normalized -Z axis -worldMat[8..10], fallback (1,0,0)),
    //      JavaChromeGame/NewAI/AIHuman/NewAIHuman.java:361 (GetLookDir -> GetBonePerpVector(EBones._HEAD))
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return b ? static_cast<jobject>(b->CreateJavaVector(1.0f, 0.0f, 0.0f)) : nullptr;
    const jint elemId = JniMeshGetElemFromBoneID(env, thiz, boneId);
    float worldMat[16]{};
    if (elemId >= 0 && b->ComputeMeshElementWorldMatrix(*mo, elemId, worldMat)) {
        float perp[3] = {-worldMat[8], -worldMat[9], -worldMat[10]};
        if (NormalizeVec3Local(perp)) {
            return static_cast<jobject>(b->CreateJavaVector(perp[0], perp[1], perp[2]));
        }
    }
    return static_cast<jobject>(b->CreateJavaVector(1.0f, 0.0f, 0.0f));
}

// Skins (.skn) & Materials
bool ApplySkinToMesh(RuntimeJniBridge& b, RuntimeMeshObject& mo, const std::string& skinName, bool leavePrevious) {
    // SRC: RE-015 (skin_loader: Replace + Hide), code.pak MeshObject.SetSkin (RE-027)
    if (!leavePrevious) {
        mo.materialOverrides.clear();
        std::fill(mo.hiddenElements.begin(), mo.hiddenElements.end(), false);
    }
    mo.skinName = skinName;
    if (skinName.empty()) return true;

    if (mo.loadedSkins.empty() && !mo.meshPath.empty()) {
        std::filesystem::path sknPath = b.ResolveGamePath(mo.meshPath);
        sknPath.replace_extension(".skn");
        std::string err;
        chrome::level::ParseSknFile(sknPath, mo.loadedSkins, err);
    }

    const auto* def = chrome::level::FindSkinDefinition(mo.loadedSkins, skinName);
    if (!def) {
        return false;
    }

    for (const auto& [oldM, newM] : def->material_replacements) {
        mo.materialOverrides[ToLowerAscii(oldM)] = newM;
    }
    if (const auto* mesh = b.GetCached3da(mo.meshAssetId)) {
        for (size_t i = 0; i < mesh->elements.size() && i < mo.hiddenElements.size(); ++i) {
            if (def->IsElementHidden(mesh->elements[i].name)) {
                mo.hiddenElements[i] = true;
            }
        }
    }
    return true;
}

jboolean JNICALL JniMeshSetSkin(JNIEnv* env, jobject thiz, jstring jskin) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return JNI_FALSE;
    return b->ApplyMeshSkin(*mo, JStringToStd(env, jskin), false) ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL JniMeshSetSkinLeavePrev(JNIEnv* env, jobject thiz, jstring jskin) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return JNI_FALSE;
    return b->ApplyMeshSkin(*mo, JStringToStd(env, jskin), true) ? JNI_TRUE : JNI_FALSE;
}

jstring JNICALL JniMeshGetSkin(JNIEnv* env, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    return env->NewStringUTF(mo ? mo->skinName.c_str() : "");
}

void JNICALL JniMeshSetSkinElement(JNIEnv* env, jobject thiz, jstring jskin, jint elemId) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (mo && elemId >= 0 && static_cast<size_t>(elemId) < mo->elementSkins.size()) {
        mo->elementSkins[static_cast<size_t>(elemId)] = JStringToStd(env, jskin);
    }
}

jstring JNICALL JniMeshGetSkinElement(JNIEnv* env, jobject thiz, jint elemId) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || elemId < 0 || static_cast<size_t>(elemId) >= mo->elementSkins.size()) return env->NewStringUTF("");
    return env->NewStringUTF(mo->elementSkins[static_cast<size_t>(elemId)].c_str());
}

jint JNICALL JniMeshGetNumMaterials(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    return mesh ? static_cast<jint>(mesh->materials.size()) : 0;
}

jobjectArray JNICALL JniMeshGetMaterials(JNIEnv* env, jobject thiz, jint /*elemId*/) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    jclass strCls = env->FindClass("java/lang/String");
    if (!mo || !strCls) return nullptr;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    const size_t count = mesh ? mesh->materials.size() : 0;
    jobjectArray arr = env->NewObjectArray(static_cast<jsize>(count), strCls, nullptr);
    env->DeleteLocalRef(strCls);
    if (!arr || !mesh) return arr;
    for (size_t i = 0; i < count; ++i) {
        jstring s = env->NewStringUTF(mesh->materials[i].c_str());
        env->SetObjectArrayElement(arr, static_cast<jsize>(i), s);
        env->DeleteLocalRef(s);
    }
    return arr;
}

jboolean JNICALL JniMeshReplaceMaterial(JNIEnv* env, jobject thiz, jstring jold, jstring jnew) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return JNI_FALSE;
    mo->materialOverrides[ToLowerAscii(JStringToStd(env, jold))] = JStringToStd(env, jnew);
    ++mo->materialOverrideRevision;
    return JNI_TRUE;
}

jboolean JNICALL JniMeshReplaceOrigMatS(JNIEnv* env, jobject thiz, jint matId, jstring jnew) {
    // SRC: ChromeEngine2.c:31811-31886 (FUN_1002b4b0: match CMaterial::m_nID +0x15c across mesh materials)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || matId < 0) return JNI_FALSE;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh) return JNI_FALSE;
    const std::string newMat = JStringToStd(env, jnew);
    bool matched = false;
    const std::string regName = b->MaterialNameById(matId);
    if (!regName.empty()) {
        for (const auto& meshMat : mesh->materials) {
            if (b->MaterialGetID(meshMat) == matId || ToLowerAscii(meshMat) == regName) {
                mo->materialOverrides[ToLowerAscii(meshMat)] = newMat;
                matched = true;
            }
        }
    }
    if (!matched && static_cast<size_t>(matId) < mesh->materials.size()) {
        mo->materialOverrides[ToLowerAscii(mesh->materials[static_cast<size_t>(matId)])] = newMat;
        matched = true;
    }
    if (matched) {
        ++mo->materialOverrideRevision;
    }
    return matched ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL JniMeshReplaceOrigMatI(JNIEnv*, jobject thiz, jint matId, jint newMatId) {
    // SRC: ChromeEngine2.c:31811-31886 (FUN_1002b4b0: global m_nID -> global m_nID)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || matId < 0 || newMatId < 0) return JNI_FALSE;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh) return JNI_FALSE;
    std::string newMat = b->MaterialNameById(newMatId);
    if (newMat.empty() && static_cast<size_t>(newMatId) < mesh->materials.size()) {
        newMat = mesh->materials[static_cast<size_t>(newMatId)];
    }
    if (newMat.empty()) return JNI_FALSE;
    bool matched = false;
    const std::string regName = b->MaterialNameById(matId);
    if (!regName.empty()) {
        for (const auto& meshMat : mesh->materials) {
            if (b->MaterialGetID(meshMat) == matId || ToLowerAscii(meshMat) == regName) {
                mo->materialOverrides[ToLowerAscii(meshMat)] = newMat;
                matched = true;
            }
        }
    }
    if (!matched && static_cast<size_t>(matId) < mesh->materials.size()) {
        mo->materialOverrides[ToLowerAscii(mesh->materials[static_cast<size_t>(matId)])] = newMat;
        matched = true;
    }
    if (matched) {
        ++mo->materialOverrideRevision;
    }
    return matched ? JNI_TRUE : JNI_FALSE;
}

jboolean JNICALL JniMeshReplaceMatOnElem(JNIEnv* env, jobject thiz, jstring jelem, jstring jold, jstring jnew) {
    // SRC: ChromeEngine2.c:31811-31886 (FUN_1002b4b0 param_3 element filter)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return JNI_FALSE;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    const std::string elemName = JStringToStd(env, jelem);
    const int32_t elemId = elemName.empty() ? -1 : FindElementIndexByName(mesh, elemName);
    if (elemId >= 0) {
        mo->elementMaterialOverrides[elemId][ToLowerAscii(JStringToStd(env, jold))] = JStringToStd(env, jnew);
        ++mo->materialOverrideRevision;
        return JNI_TRUE;
    }
    return JniMeshReplaceMaterial(env, thiz, jold, jnew);
}

jboolean JNICALL JniMeshReplaceOrigMatOnElem(JNIEnv* env, jobject thiz, jint matId, jstring jelem, jstring jnew) {
    // SRC: ChromeEngine2.c:31811-31886 (FUN_1002b4b0: global m_nID + per-element override)
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || matId < 0) return JNI_FALSE;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    if (!mesh) return JNI_FALSE;
    const std::string elemName = JStringToStd(env, jelem);
    if (elemName.empty()) {
        return JniMeshReplaceOrigMatS(env, thiz, matId, jnew);
    }
    const int32_t elemId = FindElementIndexByName(mesh, elemName);
    if (elemId < 0) return JNI_FALSE;
    const std::string newMat = JStringToStd(env, jnew);
    const std::string regName = b->MaterialNameById(matId);
    bool matched = false;
    const auto& el = mesh->elements[static_cast<size_t>(elemId)];
    for (const auto& surf : el.surfaces) {
        if (surf.material_index >= mesh->materials.size()) continue;
        const std::string& meshMat = mesh->materials[surf.material_index];
        if ((!regName.empty() && (b->MaterialGetID(meshMat) == matId || ToLowerAscii(meshMat) == regName)) ||
            (regName.empty() && static_cast<size_t>(matId) == surf.material_index)) {
            mo->elementMaterialOverrides[elemId][ToLowerAscii(meshMat)] = newMat;
            matched = true;
        }
    }
    if (!matched && !regName.empty()) {
        for (const auto& meshMat : mesh->materials) {
            if (b->MaterialGetID(meshMat) == matId || ToLowerAscii(meshMat) == regName) {
                mo->elementMaterialOverrides[elemId][ToLowerAscii(meshMat)] = newMat;
                matched = true;
            }
        }
    }
    if (matched) {
        ++mo->materialOverrideRevision;
    }
    return matched ? JNI_TRUE : JNI_FALSE;
}

void JNICALL JniMeshSetMatCulling(JNIEnv*, jobject thiz, jint matIdx, jint mode) {
    RuntimeJniBridge* b = nullptr;
    if (auto* mo = ResolveMesh(thiz, b); mo && matIdx >= 0 && static_cast<size_t>(matIdx) < mo->materialCulling.size()) {
        mo->materialCulling[static_cast<size_t>(matIdx)] = mode;
    }
}

jint JNICALL JniMeshGetMatCulling(JNIEnv*, jobject thiz, jint matIdx) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo || matIdx < 0 || static_cast<size_t>(matIdx) >= mo->materialCulling.size()) return 0;
    return mo->materialCulling[static_cast<size_t>(matIdx)];
}

// Element-attached 3D sound (SRC: ChromeEngine2.c:63844-63940 FUN_10085350/5440, sets _NOT_STATIC = 0x100000)
jint JNICALL JniMeshAttachSound(JNIEnv* env, jobject thiz, jint elemId, jstring jname, jfloat minDist, jfloat maxDist) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (!mo) return 0;
    mo->flags |= 0x100000u; // EFlags._NOT_STATIC (SRC: ChromeEngine2.c:63890)
    float attachPos[3] = {mo->worldPos[0], mo->worldPos[1], mo->worldPos[2]};
    if (elemId >= 0) {
        float elemMat[16]{};
        if (b->ComputeMeshElementWorldMatrix(*mo, elemId, elemMat)) {
            attachPos[0] = elemMat[12];
            attachPos[1] = elemMat[13];
            attachPos[2] = elemMat[14];
        }
    }
    auto inst = std::make_unique<RuntimeSoundInstance>();
    inst->ownerObjectHandle = mo->handleId;
    inst->ownerModuleHandle = mo->ownerModuleHandle;
    inst->ownerElementId = elemId;
    inst->soundName = JStringToStd(env, jname);
    // Pass negative ranges through so RuntimeAudioEngine consults sounds.ini templates first
    // SRC: Original/ChromeEngine2.dll:0x101c0600-0x101c06e6 (CSoundMixerDS3D::CreateSoundInstance)
    inst->minDist = minDist;
    inst->maxDist = maxDist;
    inst->loop = true;
    if (auto* ae = b->AudioEngine()) {
        inst->audioEngineVoiceId = ae->AttachSound3D(inst->soundName, attachPos, true, 1.0f, minDist, maxDist);
        if (inst->audioEngineVoiceId <= 0) {
            return 0;
        }
    }
    const uint32_t h = b->RegisterSoundInstance(std::move(inst));
    mo->attachedSoundHandles.push_back(h);
    return static_cast<jint>(h);
}

jint JNICALL JniMeshAttachSound2(JNIEnv* env, jobject thiz, jint elemId, jstring jname) {
    return JniMeshAttachSound(env, thiz, elemId, jname, -1.0f, -1.0f);
}

void JNICALL JniMeshSaveMeshElements(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:30965-30996 (FUN_1002a1a0: per-element flags), docs/re/RE-029-save-load-and-quicksave.md §4.4
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !chunkObj) return;
    auto* mo = b->FindMeshObject(b->ReadThisIdFromJava(thiz));
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!mo || !fc) return;
    const size_t elemCount = std::max(mo->hiddenElements.size(), mo->elementCollisionEnabled.size());
    fc->SaveInt(static_cast<int32_t>(elemCount));
    for (size_t i = 0; i < elemCount; ++i) {
        const int32_t hiddenFlag = (i < mo->hiddenElements.size() && mo->hiddenElements[i]) ? 1 : 0;
        const int32_t collFlag = (i < mo->elementCollisionEnabled.size() && !mo->elementCollisionEnabled[i]) ? 0 : 1;
        fc->SaveInt(hiddenFlag);
        fc->SaveInt(collFlag);
    }
}

void JNICALL JniMeshLoadMeshElements(JNIEnv*, jobject thiz, jobject chunkObj) {
    // SRC: ChromeEngine2.c:30965-30996 (FUN_1002a150: symmetric per-element flags), docs/re/RE-029-save-load-and-quicksave.md §4.4
    auto* b = RuntimeJniBridge::ActiveInstance();
    if (!b || !chunkObj) return;
    auto* mo = b->FindMeshObject(b->ReadThisIdFromJava(thiz));
    auto* fc = b->FindFileChunkFromJava(chunkObj);
    if (!mo || !fc) return;
    const int32_t elemCount = fc->LoadInt();
    if (elemCount < 0) return;
    if (mo->hiddenElements.size() < static_cast<size_t>(elemCount)) {
        mo->hiddenElements.resize(static_cast<size_t>(elemCount), false);
    }
    if (mo->elementCollisionEnabled.size() < static_cast<size_t>(elemCount)) {
        mo->elementCollisionEnabled.resize(static_cast<size_t>(elemCount), true);
    }
    for (int32_t i = 0; i < elemCount && fc->GetDataToRead() >= 8; ++i) {
        const int32_t hiddenFlag = fc->LoadInt();
        const int32_t collFlag = fc->LoadInt();
        mo->hiddenElements[static_cast<size_t>(i)] = (hiddenFlag != 0);
        mo->elementCollisionEnabled[static_cast<size_t>(i)] = (collFlag != 0);
    }
}

// ============================================================================
// RE-032: MeshObject FXBrokenGlass_* (12 methods) & GrassPusher_* (4 methods)
// SRC: JavaChromeEngine/MeshObject.java:1595-1695, 1775-1790,
//      ChromeEngine2.c:154850-156150 (CFXBrokenGlassManager), 40800-41850 (CGrass)
// ============================================================================

jint JNICALL JniMeshBrokenGlassCreate(JNIEnv*, jobject thiz, jint elemIdx, jfloat ageSec, jfloat maxFragSize) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr;
    if (!mo || !mod) return -1;
    const auto* mesh = b->GetCached3da(mo->meshAssetId);
    float worldMat[16]{};
    BuildObjectWorldMatrix(*mo, worldMat);
    return mod->brokenGlassManager.CreateGlass(mo->handleId, elemIdx, ageSec, maxFragSize, mesh, worldMat);
}

jint JNICALL JniMeshBrokenGlassGetFromElement(JNIEnv*, jobject thiz, jint elemIdx) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr;
    if (!mo || !mod) return -1;
    return mod->brokenGlassManager.GetGlassFromElement(mo->handleId, elemIdx);
}

void JNICALL JniMeshBrokenGlassSetDefaultGravity(JNIEnv*, jobject thiz, jobject vecObj) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr;
    if (!b || !mod || !vecObj) return;
    float g[3] = {0.0f, -981.0f, 0.0f};
    b->ReadJavaVector(vecObj, g);
    mod->brokenGlassManager.SetDefaultGravity(g);
}

void JNICALL JniMeshBrokenGlassSetGlassGravity(JNIEnv*, jobject thiz, jint glassId, jobject vecObj) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr;
    if (!b || !mod || !vecObj) return;
    float g[3] = {0.0f, -981.0f, 0.0f};
    b->ReadJavaVector(vecObj, g);
    mod->brokenGlassManager.SetGlassGravity(glassId, g);
}

void JNICALL JniMeshBrokenGlassShotABullet(JNIEnv*, jobject thiz, jint glassId, jobject posObj, jobject dirObj, jfloat vel, jfloat rad) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr;
    if (!b || !mod) return;
    float p[3] = {0.0f, 0.0f, 0.0f}, d[3] = {0.0f, 0.0f, 1.0f};
    if (posObj) b->ReadJavaVector(posObj, p);
    if (dirObj) b->ReadJavaVector(dirObj, d);
    mod->brokenGlassManager.ShotABullet(glassId, p, d, vel, rad);
}

jboolean JNICALL JniMeshBrokenGlassShotABulletToElement(JNIEnv*, jobject thiz, jint elemIdx, jobject posObj, jobject dirObj, jfloat vel, jfloat rad) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr;
    if (!b || !mod) return JNI_FALSE;
    float p[3] = {0.0f, 0.0f, 0.0f}, d[3] = {0.0f, 0.0f, 1.0f};
    if (posObj) b->ReadJavaVector(posObj, p);
    if (dirObj) b->ReadJavaVector(dirObj, d);
    return mod->brokenGlassManager.ShotABulletToElement(mo->handleId, elemIdx, p, d, vel, rad) ? JNI_TRUE : JNI_FALSE;
}

jint JNICALL JniMeshBrokenGlassCauseAnExplosion(JNIEnv*, jobject thiz, jobject posObj, jfloat vel, jfloat rad) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr;
    if (!b || !mod) return 0;
    float p[3] = {0.0f, 0.0f, 0.0f};
    if (posObj) b->ReadJavaVector(posObj, p);
    return mod->brokenGlassManager.CauseAnExplosion(mo->handleId, p, vel, rad);
}

jboolean JNICALL JniMeshBrokenGlassCauseAnExplosionToElement(JNIEnv*, jobject thiz, jint elemIdx, jobject posObj, jfloat vel, jfloat rad) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr;
    if (!b || !mod) return JNI_FALSE;
    float p[3] = {0.0f, 0.0f, 0.0f};
    if (posObj) b->ReadJavaVector(posObj, p);
    return mod->brokenGlassManager.CauseAnExplosionToElement(mo->handleId, elemIdx, p, vel, rad) ? JNI_TRUE : JNI_FALSE;
}

void JNICALL JniMeshBrokenGlassRespawnElement(JNIEnv*, jobject thiz, jint elemIdx) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr) {
        mod->brokenGlassManager.RespawnGlassAtElement(mo->handleId, elemIdx);
    }
}

void JNICALL JniMeshBrokenGlassRespawnAll(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr) {
        mod->brokenGlassManager.RespawnAll(mo->handleId);
    }
}

void JNICALL JniMeshBrokenGlassBreakAllQuietly(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr) {
        mod->brokenGlassManager.BreakAllQuietly(mo->handleId);
    }
}

void JNICALL JniMeshBrokenGlassBreakElementQuietly(JNIEnv*, jobject thiz, jint elemIdx) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr) {
        mod->brokenGlassManager.BreakGlassAtElementQuietly(mo->handleId, elemIdx);
    }
}

void JNICALL JniMeshGrassPusherRegister(JNIEnv*, jobject thiz, jint elemIdx, jfloat radius) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr) {
        mod->grassSystem.RegisterPusher(mo->handleId, elemIdx, radius);
        mod->grassSystem.UpdatePusherPosition(mo->handleId, elemIdx, mo->worldPos);
    }
}

void JNICALL JniMeshGrassPusherUnregister(JNIEnv*, jobject thiz, jint elemIdx) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr) {
        mod->grassSystem.UnregisterPusher(mo->handleId, elemIdx);
    }
}

void JNICALL JniMeshGrassPusherUnregisterForMesh(JNIEnv*, jobject thiz) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    if (auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr) {
        mod->grassSystem.UnregisterPushersForMesh(mo->handleId);
    }
}

void JNICALL JniMeshGrassPusherDropSphere(JNIEnv*, jobject thiz, jobject posObj, jfloat radius) {
    RuntimeJniBridge* b = nullptr;
    auto* mo = ResolveMesh(thiz, b);
    auto* mod = (mo && b) ? b->ResolveOwnerModule(mo) : nullptr;
    if (!b || !mod || !posObj) return;
    float p[3] = {0.0f, 0.0f, 0.0f};
    b->ReadJavaVector(posObj, p);
    mod->grassSystem.DropSphere(p, radius);
}

// Named stub trampoline returning a zero Vector for MeshObject [STUB] methods (RE-034 §4.3)
template <detail::JniStubName Name>
jobject JNICALL JniMeshNamedStubZeroVec(JNIEnv*, jobject) {
    CHROME_STUB(Name.value);
    auto* b = RuntimeJniBridge::ActiveInstance();
    return b ? static_cast<jobject>(b->CreateJavaVector(0.0f, 0.0f, 0.0f)) : nullptr;
}

} // namespace

// ============================================================================
// RuntimeJniBridge 3D Helpers & Registration
// ============================================================================

RuntimeCamera* RuntimeJniBridge::FindCamera(uint32_t handle) const {
    // SRC: RE-027 §3 — ResolveCamera accepts Camera and TrackCamera
    const auto t = handles_.GetType(handle);
    if (t == RuntimeHandleType::Camera || t == RuntimeHandleType::TrackCamera) {
        return static_cast<RuntimeCamera*>(handles_.Resolve(handle));
    }
    return nullptr;
}

RuntimeTrackCamera* RuntimeJniBridge::FindTrackCamera(uint32_t handle) const {
    return static_cast<RuntimeTrackCamera*>(handles_.Resolve(handle, RuntimeHandleType::TrackCamera));
}

RuntimeGroupObject* RuntimeJniBridge::FindGroupObject(uint32_t handle) const {
    const auto t = handles_.GetType(handle);
    if (t == RuntimeHandleType::GroupObject || t == RuntimeHandleType::MeshObject) {
        return static_cast<RuntimeGroupObject*>(handles_.Resolve(handle));
    }
    return nullptr;
}

RuntimeMeshObject* RuntimeJniBridge::FindMeshObject(uint32_t handle) const {
    return static_cast<RuntimeMeshObject*>(handles_.Resolve(handle, RuntimeHandleType::MeshObject));
}

RuntimeLightObject* RuntimeJniBridge::FindLightObject(uint32_t handle) const {
    return static_cast<RuntimeLightObject*>(handles_.Resolve(handle, RuntimeHandleType::LightObject));
}

RuntimeSoundInstance* RuntimeJniBridge::FindSoundInstance(uint32_t handle) const {
    return static_cast<RuntimeSoundInstance*>(handles_.Resolve(handle, RuntimeHandleType::SoundInstance));
}

uint32_t RuntimeJniBridge::LoadOrGetCached3da(const std::string& rawPath, std::string& outError) {
    if (rawPath.empty()) {
        outError = "Empty .3da mesh path";
        return 0;
    }
    const std::string key = ToLowerAscii(NormalizeRelPath(rawPath));
    auto it = mesh3daPathToId_.find(key);
    if (it != mesh3daPathToId_.end()) {
        return it->second;
    }

    const std::filesystem::path resolved = ResolveGamePath(rawPath);
    auto mesh = std::make_unique<chrome::level::Runtime3daMesh>();
    if (!chrome::level::Load3daFile(resolved, *mesh, outError)) {
        return 0;
    }

    // Propagate material SurfaceFlag (+0x150) & SurfaceID (+0x152) into octree and anim_meshes
    // SRC: ChromeEngine2.c:275113-275210 (FUN_10207960/FUN_10207a10), 288040-288062, 293114-293140
    if (!mesh->materials.empty()) {
        const std::filesystem::path matsDir = ResolveGamePath("Data/Materials");
        const std::filesystem::path meshDir = resolved.parent_path();
        mesh->material_surface_flags.assign(mesh->materials.size(), 0u);
        mesh->material_surface_ids.assign(mesh->materials.size(), 0);
        for (size_t mi = 0; mi < mesh->materials.size(); ++mi) {
            const std::string& matName = mesh->materials[mi];
            if (matName.empty()) continue;
            const std::string matKey = ToLowerAscii(matName);
            auto cachedIt = matSurfacePropsCache_.find(matKey);
            if (cachedIt == matSurfacePropsCache_.end()) {
                uint16_t sFlags = 0u;
                int16_t sId = 0;
                std::filesystem::path matPath = chrome::renderer::ResolveChromeMaterialPath(matName, ResolveGamePath("Data"));
                if (matPath.empty() && std::filesystem::exists(meshDir / matName)) {
                    matPath = meshDir / matName;
                }
                if (!matPath.empty()) {
                    chrome::renderer::RuntimeMaterialDesc desc{};
                    std::string matErr;
                    if (chrome::renderer::LoadMaterialFile(matPath, matsDir, desc, matErr)) {
                        sFlags = desc.surface_flags;
                        sId = static_cast<int16_t>(desc.surface_id);
                    }
                }
                cachedIt = matSurfacePropsCache_.emplace(matKey, std::make_pair(sFlags, sId)).first;
            }
            mesh->material_surface_flags[mi] = cachedIt->second.first;
            mesh->material_surface_ids[mi] = cachedIt->second.second;
        }
        chrome::level::PropagateMaterialSurfaceProps(
            mesh->collision, mesh->material_surface_flags, mesh->material_surface_ids);
    }

    const uint32_t id = static_cast<uint32_t>(mesh3daCache_.size() + 1);
    mesh3daCache_.push_back(std::move(mesh));
    mesh3daPathToId_[key] = id;
    return id;
}

const chrome::level::Runtime3daMesh* RuntimeJniBridge::GetCached3da(uint32_t meshAssetId) const {
    if (meshAssetId == 0 || meshAssetId > mesh3daCache_.size()) {
        return nullptr;
    }
    return mesh3daCache_[meshAssetId - 1].get();
}

void RuntimeJniBridge::RegisterMeshBrokenGlass(RuntimeMeshObject& mo) {
    // SRC: ChromeEngine2.c:60428-60501 (FUN_1007b2a0 called from CMeshObject::LoadMesh FUN_1007b390:
    //      any element whose material has SurfaceID == 4 SRF_GLASS registers breakable glass age=5.0f, maxFrag=60.0f
    //      and marks CMeshObject+0x728 = 1),
    //      ChromeEngine2.c:156106/156501 (FUN_1013d940/FUN_1013e2f0 set element+0x210 |= 0x40 on break),
    //      ChromeEngine2.c:27075 (FUN_10024220 skips rendering elements with flag 0x40)
    if (mo.meshAssetId == 0) return;
    const auto* mesh = GetCached3da(mo.meshAssetId);
    if (!mesh) return;
    auto* mod = ResolveOwnerModule(&mo);
    if (!mod) return;
    float worldMat[16]{};
    BuildObjectWorldMatrix(mo, worldMat);
    const std::filesystem::path dataDir = ResolveGamePath("Data");
    const size_t glassCount = mod->brokenGlassManager.AutoRegisterGlassElements(mo.handleId, *mesh, dataDir, worldMat);
    // Objects containing breakable SRF_GLASS elements hide those elements at runtime/save-load (flag 0x40),
    // so they must render via SyncDynamicMeshes (per-element hiddenElements check) rather than immutable staticDrawItems.
    // SRC: ChromeEngine2.c:60475 (FUN_1007b2a0 +0x728 = 1), 27075 (FUN_10024220 & 0x40), 156106 (FUN_1013d940 |= 0x40)
    if (glassCount > 0 && mo.isStaticMapMesh) {
        mo.isStaticMapMesh = false;
        if (std::find(mod->dynamicMeshObjectIds.begin(), mod->dynamicMeshObjectIds.end(), mo.handleId) ==
            mod->dynamicMeshObjectIds.end()) {
            mod->dynamicMeshObjectIds.push_back(mo.handleId);
        }
    }
}

bool RuntimeJniBridge::InvokeCameraViewCallback(uint32_t camHandle, const char* methodName, int32_t viewId) {
    // SRC: ChromeEngine2.c:65524 (0x1d OnAttachedToView(I)V, 0x1e OnDetachedFromView(I)V, RE-027)
    if (!env_ || camHandle == 0 || !methodName) return false;
    auto* cam = FindCamera(camHandle);
    if (!cam || cam->deletedInEngine || !cam->javaGlobalRef) return false;
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(cam->javaGlobalRef);
    jclass cls = env->GetObjectClass(obj);
    if (!cls) return false;
    jmethodID mid = env->GetMethodID(cls, methodName, "(I)V");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        return false;
    }
    if (!mid) return false;
    env->CallVoidMethod(obj, mid, static_cast<jint>(viewId));
    if (env->ExceptionCheck() == JNI_TRUE) {
        RecordException(methodName);
        return false;
    }
    return true;
}

bool RuntimeJniBridge::RegisterWorld3DNatives(std::string& outError) {
    JNIEnv* env = static_cast<JNIEnv*>(env_);

    // 1. Camera (17 native methods — 100% [CORE])
    // SRC: JavaChromeEngine/Camera.java:1-169, ChromeEngine2.c:65524 (FUN_100917e0)
    static const JNINativeMethod kCameraMethods[] = {
        {const_cast<char*>("FromForwardUpPos"), const_cast<char*>("(LVector;LVector;LVector;)V"), reinterpret_cast<void*>(&JniCamFromForwardUpPos)},
        {const_cast<char*>("SetPosition"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCamSetPosition)},
        {const_cast<char*>("GetPosition"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCamGetPositionRet)},
        {const_cast<char*>("GetPosition"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniCamGetPositionOut)},
        {const_cast<char*>("GetRightVector"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCamGetRightVector)},
        {const_cast<char*>("GetUpVector"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCamGetUpVector)},
        {const_cast<char*>("GetForwardVector"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniCamGetForwardVector)},
        {const_cast<char*>("Rotate"), const_cast<char*>("(FFFF)V"), reinterpret_cast<void*>(&JniCamRotate)},
        {const_cast<char*>("SetFOV"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCamSetFOV)},
        {const_cast<char*>("GetFOV"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCamGetFOV)},
        {const_cast<char*>("SetBaseFOV"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCamSetBaseFOV)},
        {const_cast<char*>("SetFarZoom"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCamSetFarZoom)},
        {const_cast<char*>("SetClipNear"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCamSetClipNear)},
        {const_cast<char*>("GetClipNear"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCamGetClipNear)},
        {const_cast<char*>("SetClipFar"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniCamSetClipFar)},
        {const_cast<char*>("GetClipFar"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniCamGetClipFar)},
        {const_cast<char*>("PointToScreenClampToFrustum"), const_cast<char*>("(LVector;)LVector;"), reinterpret_cast<void*>(&JniCamPointToScreenClamp)},
    };
    if (!RegisterClassNativesLocal(env, "Camera", kCameraMethods, std::size(kCameraMethods), outError)) {
        return false;
    }

    // 2. TrackCamera (9 native methods — 100% [CORE])
    // SRC: JavaChromeEngine/TrackCamera.java:1-45, code.pak (TrackCamera.class)
    static const JNINativeMethod kTrackCameraMethods[] = {
        {const_cast<char*>("Play"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniTrackCamPlay1)},
        {const_cast<char*>("Play"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&JniTrackCamPlay2)},
        {const_cast<char*>("PlayReverse"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniTrackCamPlayRev1)},
        {const_cast<char*>("PlayReverse"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&JniTrackCamPlayRev2)},
        {const_cast<char*>("Stop"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniTrackCamStop)},
        {const_cast<char*>("IsPlaying"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniTrackCamIsPlaying)},
        {const_cast<char*>("GetAnimationLength"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniTrackCamGetAnimLength)},
        {const_cast<char*>("GetFPS"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniTrackCamGetFPS)},
        {const_cast<char*>("SetFPS"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniTrackCamSetFPS)},
    };
    if (!RegisterClassNativesLocal(env, "TrackCamera", kTrackCameraMethods, std::size(kTrackCameraMethods), outError)) {
        return false;
    }

    // 3. GroupObject (4 native methods — [STUB])
    // SRC: JavaChromeEngine/GroupObject.java:1-48, ChromeEngine2.c:58941 (FUN_10078e20)
    static const JNINativeMethod kGroupMethods[] = {
        {const_cast<char*>("GetPortalID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniGroupGetPortalID)},
        {const_cast<char*>("OpenPortal"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGroupOpenPortal)},
        {const_cast<char*>("ClosePortal"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniGroupClosePortal)},
        {const_cast<char*>("IsPortal"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniGroupIsPortal)},
    };
    if (!RegisterClassNativesLocal(env, "GroupObject", kGroupMethods, std::size(kGroupMethods), outError)) {
        return false;
    }

    // 4. LightObject (13 native methods — [CORE])
    // SRC: JavaChromeEngine/LightObject.java:1-168, ChromeEngine2.c:59520 (FUN_10079ac0)
    static const JNINativeMethod kLightMethods[] = {
        {const_cast<char*>("SetColor"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniLightSetColor)},
        {const_cast<char*>("GetColor"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniLightGetColor)},
        {const_cast<char*>("SetMinDistance"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniLightSetMinDist)},
        {const_cast<char*>("GetMinDistance"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniLightGetMinDist)},
        {const_cast<char*>("SetMaxDistance"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniLightSetMaxDist)},
        {const_cast<char*>("GetMaxDistance"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniLightGetMaxDist)},
        {const_cast<char*>("SetAttenuationAtMax"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniLightSetAttenAtMax)},
        {const_cast<char*>("GetAttenuationAtMax"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniLightGetAttenAtMax)},
        {const_cast<char*>("SetType"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniLightSetType)},
        {const_cast<char*>("GetType"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniLightGetType)},
        {const_cast<char*>("GetRange"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniLightGetRange)},
        {const_cast<char*>("EnableDynLight"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniLightEnableDynLight)},
        {const_cast<char*>("IsDynLightEnabled"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniLightIsDynLightEnabled)},
    };
    if (!RegisterClassNativesLocal(env, "LightObject", kLightMethods, std::size(kLightMethods), outError)) {
        return false;
    }

    // 5. MeshObject (all 202 native methods from code.pak — 127 [CORE] + 75 [STUB])
    // SRC: code.pak (MeshObject.class), ChromeEngine2.c:63844-63940 (RE-027)
    static const JNINativeMethod kMeshMethods[] = {
        // Loading & visibility
        {const_cast<char*>("LoadMesh"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniMeshLoadMesh)},
        {const_cast<char*>("IsRenderable"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniMeshIsRenderable)},
        {const_cast<char*>("EnableRendering"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniMeshEnableRendering1)},
        {const_cast<char*>("EnableRendering"), const_cast<char*>("(IZ)V"), reinterpret_cast<void*>(&JniMeshEnableRendering2)},
        {const_cast<char*>("DisableRenderingAllViews"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniMeshDisableRenderingAllViews)},
        {const_cast<char*>("SetLighting"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniMeshSetLighting)},
        {const_cast<char*>("SetFacingTowardsObserver"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniMeshSetFacingObserver)},
        {const_cast<char*>("SetMeshColor"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniMeshSetColor)},
        {const_cast<char*>("SetMeshColorAlpha"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniMeshSetColorAlpha)},
        {const_cast<char*>("SetMeshMaterialAmbient"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniMeshSetMaterialAmbient)},
        {const_cast<char*>("SetMeshVisibilityRange"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&JniMeshSetVisRange)},
        {const_cast<char*>("SetMeshCullSizeEnable"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&JniMeshSetCullSizeEnable)},
        {const_cast<char*>("SetLODCoeff"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniMeshSetLODCoeff)},
        {const_cast<char*>("GetLODCoeff"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniMeshGetLODCoeff)},
        {const_cast<char*>("SetLODMeshSize"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniMeshSetLODMeshSize)},
        {const_cast<char*>("GetMeshSize"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniMeshGetMeshSize)},
        {const_cast<char*>("GetLODMeshSize"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniMeshGetLODMeshSize)},
        // Elements & transforms
        {const_cast<char*>("GetElementsNumber"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniMeshGetElementsNumber)},
        {const_cast<char*>("GetElementID"), const_cast<char*>("(Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniMeshGetElementID)},
        {const_cast<char*>("GetElementName"), const_cast<char*>("(I)Ljava/lang/String;"), reinterpret_cast<void*>(&JniMeshGetElementName)},
        {const_cast<char*>("GetElementPos"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniMeshGetElementPosRet)},
        {const_cast<char*>("GetElementPos"), const_cast<char*>("(ILVector;)Z"), reinterpret_cast<void*>(&JniMeshGetElementPosOut)},
        {const_cast<char*>("GetElementLocalPos"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniMeshGetElementLocalPos)},
        {const_cast<char*>("SetElementLocalPos"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::SetElementLocalPos">)},
        {const_cast<char*>("GetElementRightVector"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniMeshGetElementRight)},
        {const_cast<char*>("GetElementUpVector"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniMeshGetElementUp)},
        {const_cast<char*>("GetElementForwardVector"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniMeshGetElementForward)},
        {const_cast<char*>("FromUpForwardPosElement"), const_cast<char*>("(ILVector;LVector;LVector;)V"), reinterpret_cast<void*>(&JniMeshFromUpForwardPosElement)},
        {const_cast<char*>("FromUpForwardPosElementWorld"), const_cast<char*>("(ILVector;LVector;LVector;)V"), reinterpret_cast<void*>(&JniMeshFromUpForwardPosElementWorld)},
        {const_cast<char*>("RotateElement"), const_cast<char*>("(ILVector;F)V"), reinterpret_cast<void*>(&JniMeshRotateElement)},
        {const_cast<char*>("RotateElementWithChildren"), const_cast<char*>("(ILVector;F)V"), reinterpret_cast<void*>(&JniMeshRotateElement)},
        {const_cast<char*>("RotateElementWithAnim"), const_cast<char*>("(ILVector;FZ)V"), reinterpret_cast<void*>(&JniMeshRotateElementWithAnim)},
        {const_cast<char*>("ElementSetWorldMatrixFromQuatPos"), const_cast<char*>("(ILVector;FLVector;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::ElementSetWorldMatrixFromQuatPos">)},
        {const_cast<char*>("PointLocalToWorld"), const_cast<char*>("(ILVector;)LVector;"), reinterpret_cast<void*>(&JniMeshPointLocalToWorld)},
        {const_cast<char*>("PointWorldToLocal"), const_cast<char*>("(ILVector;)LVector;"), reinterpret_cast<void*>(&JniMeshPointWorldToLocal)},
        {const_cast<char*>("VectorLocalToWorld"), const_cast<char*>("(ILVector;)LVector;"), reinterpret_cast<void*>(&JniMeshVectorLocalToWorld)},
        {const_cast<char*>("VectorWorldToLocal"), const_cast<char*>("(ILVector;)LVector;"), reinterpret_cast<void*>(&JniMeshVectorWorldToLocal)},
        {const_cast<char*>("HideElement"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniMeshHideElement)},
        {const_cast<char*>("UnhideElement"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniMeshUnhideElement)},
        {const_cast<char*>("IsElementHidden"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniMeshIsElementHidden)},
        {const_cast<char*>("EnableCollisionsElement"), const_cast<char*>("(IZ)Z"), reinterpret_cast<void*>(&JniMeshEnableCollisionsElement)},
        {const_cast<char*>("SetPivotPointFromElement"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniMeshSetPivotPointFromElement)},
        {const_cast<char*>("MoveElementBoxSide"), const_cast<char*>("(IIF)V"), reinterpret_cast<void*>(&JniMeshMoveElementBoxSide)},
        {const_cast<char*>("CopyElementsPosition"), const_cast<char*>("(LMeshObject;)V"), reinterpret_cast<void*>(&JniMeshCopyElementsPosition)},
        // Extents & Ellipsoid
        {const_cast<char*>("GetMeshExtents"), const_cast<char*>("(LVector;LVector;)V"), reinterpret_cast<void*>(&JniMeshGetExtents)},
        {const_cast<char*>("GetMeshExtentsInWorld"), const_cast<char*>("(LVector;LVector;)V"), reinterpret_cast<void*>(&JniMeshGetExtentsWorld)},
        {const_cast<char*>("GetElementExtentsLocal"), const_cast<char*>("(LVector;LVector;I)V"), reinterpret_cast<void*>(&JniMeshGetElemExtentsLocal)},
        {const_cast<char*>("GetElementExtentsInWorld"), const_cast<char*>("(LVector;LVector;I)V"), reinterpret_cast<void*>(&JniMeshGetElemExtentsWorld)},
        {const_cast<char*>("GetScreenExtents"), const_cast<char*>("(LCamera;LVector;LVector;)V"), reinterpret_cast<void*>(&JniMeshGetScreenExtents)},
        {const_cast<char*>("GetScreenExtents"), const_cast<char*>("(LCamera;LVector;LVector;I)V"), reinterpret_cast<void*>(&JniMeshGetScreenExtentsElem)},
        {const_cast<char*>("SetEllipsoid"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniMeshSetEllipsoid)},
        {const_cast<char*>("SetEllipsoidNoExtents"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&JniMeshSetEllipsoid)},
        {const_cast<char*>("GetEllipsoid"), const_cast<char*>("()LVector;"), reinterpret_cast<void*>(&JniMeshGetEllipsoid)},
        {const_cast<char*>("SetExtents"), const_cast<char*>("(LVector;LVector;)V"), reinterpret_cast<void*>(&JniMeshSetExtents)},
        {const_cast<char*>("SetTraceCollType"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniMeshSetTraceCollType)},
        // Hierarchy
        {const_cast<char*>("AttachChild"), const_cast<char*>("(LControlObject;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniMeshAttachChildStr)},
        {const_cast<char*>("AttachChild"), const_cast<char*>("(LControlObject;I)V"), reinterpret_cast<void*>(&JniMeshAttachChildInt)},
        {const_cast<char*>("AttachChildAndKeepWorldPos"), const_cast<char*>("(LControlObject;Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniMeshAttachChildKeepWorldStr)},
        {const_cast<char*>("AttachChildAndKeepWorldPos"), const_cast<char*>("(LControlObject;I)V"), reinterpret_cast<void*>(&JniMeshAttachChildKeepWorldInt)},
        {const_cast<char*>("GetMeshElementNameAttachedTo"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniMeshGetElemNameAttachedTo)},
        // Animations
        {const_cast<char*>("InitAnimSeqFile"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniMeshInitAnimSeqFile)},
        {const_cast<char*>("InitAnimSeqStr"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniMeshInitAnimSeqStr)},
        {const_cast<char*>("InitAnimSeq"), const_cast<char*>("(Ljava/lang/String;II)Z"), reinterpret_cast<void*>(&JniMeshInitAnimSeq3)},
        {const_cast<char*>("GetAnimID"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)I"), reinterpret_cast<void*>(&JniMeshGetAnimIdSS)},
        {const_cast<char*>("GetAnimID"), const_cast<char*>("(ILjava/lang/String;)I"), reinterpret_cast<void*>(&JniMeshGetAnimIdIS)},
        {const_cast<char*>("GetAnimID"), const_cast<char*>("(II)I"), reinterpret_cast<void*>(&JniMeshGetAnimIdII)},
        {const_cast<char*>("GetAnimName"), const_cast<char*>("(I)Ljava/lang/String;"), reinterpret_cast<void*>(&JniMeshGetAnimName)},
        {const_cast<char*>("GetAnimNameForUserSeqID"), const_cast<char*>("(I)Ljava/lang/String;"), reinterpret_cast<void*>(&JniMeshGetAnimNameForUserSeqID)},
        {const_cast<char*>("SetUserSeqID"), const_cast<char*>("(Ljava/lang/String;I)V"), reinterpret_cast<void*>(&JniMeshSetUserSeqID)},
        {const_cast<char*>("PlayAnim"), const_cast<char*>("(II)I"), reinterpret_cast<void*>(&JniMeshPlayAnimII)},
        {const_cast<char*>("PlayAnim"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;I)I"), reinterpret_cast<void*>(&JniMeshPlayAnimSSI)},
        {const_cast<char*>("PlayAnimAtTime"), const_cast<char*>("(IF)I"), reinterpret_cast<void*>(&JniMeshPlayAnimAtTimeIF)},
        {const_cast<char*>("PlayAnimAtTime"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;F)I"), reinterpret_cast<void*>(&JniMeshPlayAnimAtTimeSSF)},
        {const_cast<char*>("StartAnim"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniMeshStartAnimI)},
        {const_cast<char*>("StartAnim"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniMeshStartAnimS)},
        {const_cast<char*>("StopAnim"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniMeshStopAnimI)},
        {const_cast<char*>("StopAnim"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&JniMeshStopAnimS)},
        {const_cast<char*>("IsPlaying"), const_cast<char*>("(I)Z"), reinterpret_cast<void*>(&JniMeshIsPlayingI)},
        {const_cast<char*>("IsPlaying"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniMeshIsPlayingS)},
        {const_cast<char*>("SetFrame"), const_cast<char*>("(FI)V"), reinterpret_cast<void*>(&JniMeshSetFrameFI)},
        {const_cast<char*>("SetFrame"), const_cast<char*>("(IFI)V"), reinterpret_cast<void*>(&JniMeshSetFrameIFI)},
        {const_cast<char*>("SetFrame"), const_cast<char*>("(Ljava/lang/String;FI)V"), reinterpret_cast<void*>(&JniMeshSetFrameSFI)},
        {const_cast<char*>("GetFirstFrame"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniMeshGetFirstFrame)},
        {const_cast<char*>("GetLastFrame"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniMeshGetLastFrame)},
        {const_cast<char*>("GetNumFrames"), const_cast<char*>("()F"), reinterpret_cast<void*>(&JniMeshGetNumFrames)},
        {const_cast<char*>("GetAnimLength"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniMeshGetAnimLengthI)},
        {const_cast<char*>("GetAnimLength"), const_cast<char*>("(Ljava/lang/String;)F"), reinterpret_cast<void*>(&JniMeshGetAnimLengthS)},
        {const_cast<char*>("SetAnimLength"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniMeshSetAnimLengthS)},
        {const_cast<char*>("SetAnimFreq"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniMeshSetAnimFreqI)},
        {const_cast<char*>("SetAnimFreq"), const_cast<char*>("(Ljava/lang/String;F)V"), reinterpret_cast<void*>(&JniMeshSetAnimFreqS)},
        {const_cast<char*>("GetAnimFreq"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniMeshGetAnimFreqI)},
        {const_cast<char*>("GetAnimFreq"), const_cast<char*>("(Ljava/lang/String;)F"), reinterpret_cast<void*>(&JniMeshGetAnimFreqS)},
        {const_cast<char*>("SetAnimMorphTime"), const_cast<char*>("(IFZ)V"), reinterpret_cast<void*>(&JniMeshSetAnimMorphI)},
        {const_cast<char*>("SetAnimMorphTime"), const_cast<char*>("(Ljava/lang/String;FZ)V"), reinterpret_cast<void*>(&JniMeshSetAnimMorphS)},
        {const_cast<char*>("GetAnimMorphTime"), const_cast<char*>("(I)F"), reinterpret_cast<void*>(&JniMeshGetAnimMorphI)},
        {const_cast<char*>("GetAnimMorphTime"), const_cast<char*>("(Ljava/lang/String;)F"), reinterpret_cast<void*>(&JniMeshGetAnimMorphS)},
        {const_cast<char*>("SetAnimBlock"), const_cast<char*>("(Ljava/lang/String;Z)V"), reinterpret_cast<void*>(&JniMeshSetAnimBlock)},
        {const_cast<char*>("SetAnimType"), const_cast<char*>("(BBZ)V"), reinterpret_cast<void*>(&JniMeshSetAnimType)},
        {const_cast<char*>("SetElementAnimType"), const_cast<char*>("(IBZ)V"), reinterpret_cast<void*>(&JniMeshSetElemAnimType)},
        {const_cast<char*>("UpdateAnimations"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::UpdateAnimations">)},
        // Biped bones
        {const_cast<char*>("IsBiped"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&JniMeshIsBiped)},
        {const_cast<char*>("GetMeshElemFromBoneID"), const_cast<char*>("(B)I"), reinterpret_cast<void*>(&JniMeshGetElemFromBoneID)},
        {const_cast<char*>("GetBoneIDFromMeshElem"), const_cast<char*>("(I)B"), reinterpret_cast<void*>(&JniMeshGetBoneIDFromElem)},
        {const_cast<char*>("GetBoneJointPos"), const_cast<char*>("(B)LVector;"), reinterpret_cast<void*>(&JniMeshGetBoneJointPos)},
        {const_cast<char*>("GetBoneDirVector"), const_cast<char*>("(B)LVector;"), reinterpret_cast<void*>(&JniMeshGetBoneDirVec)},
        {const_cast<char*>("GetBonePerpVector"), const_cast<char*>("(B)LVector;"), reinterpret_cast<void*>(&JniMeshGetBonePerpVec)},
        {const_cast<char*>("BoneRotate"), const_cast<char*>("(BLVector;FZ)V"), reinterpret_cast<void*>(&JniMeshBoneRotate)},
        {const_cast<char*>("SetBoneOrientation"), const_cast<char*>("(BLVector;LVector;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::SetBoneOrientation">)},
        // Skins & Materials
        {const_cast<char*>("SetSkin"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniMeshSetSkin)},
        {const_cast<char*>("SetSkinLeavePrevious"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniMeshSetSkinLeavePrev)},
        {const_cast<char*>("GetSkin"), const_cast<char*>("()Ljava/lang/String;"), reinterpret_cast<void*>(&JniMeshGetSkin)},
        {const_cast<char*>("PreloadSkin"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PreloadSkin">)},
        {const_cast<char*>("UnloadSkin"), const_cast<char*>("(Ljava/lang/String;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::UnloadSkin">)},
        {const_cast<char*>("SetSkinElement"), const_cast<char*>("(Ljava/lang/String;I)V"), reinterpret_cast<void*>(&JniMeshSetSkinElement)},
        {const_cast<char*>("GetSkinElement"), const_cast<char*>("(I)Ljava/lang/String;"), reinterpret_cast<void*>(&JniMeshGetSkinElement)},
        {const_cast<char*>("GetNumMaterials"), const_cast<char*>("()I"), reinterpret_cast<void*>(&JniMeshGetNumMaterials)},
        {const_cast<char*>("GetMaterials"), const_cast<char*>("(I)[Ljava/lang/String;"), reinterpret_cast<void*>(&JniMeshGetMaterials)},
        {const_cast<char*>("ReplaceMaterial"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniMeshReplaceMaterial)},
        {const_cast<char*>("ReplaceOriginalMaterial"), const_cast<char*>("(ILjava/lang/String;)Z"), reinterpret_cast<void*>(&JniMeshReplaceOrigMatS)},
        {const_cast<char*>("ReplaceOriginalMaterial"), const_cast<char*>("(II)Z"), reinterpret_cast<void*>(&JniMeshReplaceOrigMatI)},
        {const_cast<char*>("ReplaceMaterialOnElement"), const_cast<char*>("(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniMeshReplaceMatOnElem)},
        {const_cast<char*>("ReplaceOriginalMaterialOnElement"), const_cast<char*>("(ILjava/lang/String;Ljava/lang/String;)Z"), reinterpret_cast<void*>(&JniMeshReplaceOrigMatOnElem)},
        {const_cast<char*>("SetMaterialCulling"), const_cast<char*>("(II)V"), reinterpret_cast<void*>(&JniMeshSetMatCulling)},
        {const_cast<char*>("GetMaterialCulling"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniMeshGetMatCulling)},
        // Element-attached sounds
        {const_cast<char*>("AttachSound"), const_cast<char*>("(ILjava/lang/String;)I"), reinterpret_cast<void*>(&JniMeshAttachSound2)},
        {const_cast<char*>("AttachSound"), const_cast<char*>("(ILjava/lang/String;FF)I"), reinterpret_cast<void*>(&JniMeshAttachSound)},
        // RE-033: ODE Biped Ragdoll & legacy particle stubs
        // SRC: JavaChromeGame/Pawn.java:234 (PhysicsCreate(fBodyMass)), ChromeEngine2.c:62550-62615 (FUN_1007fa80)
        {const_cast<char*>("ODEBipedPhysicsCreate"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniMeshOdeBipedPhysicsCreate)},
        {const_cast<char*>("PhysicsCreate"), const_cast<char*>("(F)V"), reinterpret_cast<void*>(&JniMeshOdeBipedPhysicsCreate)},
        {const_cast<char*>("PhysicsCreate"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsCreate(IF)">)},
        {const_cast<char*>("PhysicsCreate"), const_cast<char*>("(ILjava/lang/String;F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsCreate(ILString;F)">)},
        {const_cast<char*>("PhysicsOn"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniMeshPhysicsOn)},
        {const_cast<char*>("PhysicsOff"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniMeshPhysicsOff)},
        {const_cast<char*>("PhysicsSimulate"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsSimulate">)},
        {const_cast<char*>("ForceParticleSimulate"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::ForceParticleSimulate">)},
        {const_cast<char*>("PhysicsHit"), const_cast<char*>("(BLVector;LVector;FF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsHit">)},
        {const_cast<char*>("ParticlePhysicsHit"), const_cast<char*>("(LVector;LVector;FF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::ParticlePhysicsHit">)},
        {const_cast<char*>("PhysicsExplosion"), const_cast<char*>("(LVector;FFF)V"), reinterpret_cast<void*>(&JniMeshPhysicsExplosion)},
        {const_cast<char*>("PhysicsDirExplosion"), const_cast<char*>("(LVector;LVector;FFF)V"), reinterpret_cast<void*>(&JniMeshPhysicsDirExplosion)},
        {const_cast<char*>("PhysicsGetParticlePos"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniMeshNamedStubZeroVec<"MeshObject::PhysicsGetParticlePos">)},
        {const_cast<char*>("PhysicsSetParticlePos"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsSetParticlePos">)},
        {const_cast<char*>("PhysicsGetParticleSpeed"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniMeshNamedStubZeroVec<"MeshObject::PhysicsGetParticleSpeed">)},
        {const_cast<char*>("PhysicsGetAvgParticleSpeed"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniMeshNamedStubZeroVec<"MeshObject::PhysicsGetAvgParticleSpeed">)},
        {const_cast<char*>("PhysicsGetAvgParticleAccel"), const_cast<char*>("(I)LVector;"), reinterpret_cast<void*>(&JniMeshNamedStubZeroVec<"MeshObject::PhysicsGetAvgParticleAccel">)},
        {const_cast<char*>("PhysicsSetParticleForce"), const_cast<char*>("(ILVector;F)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsSetParticleForce">)},
        {const_cast<char*>("PhysicsSetParticleInstantVelocity"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsSetParticleInstantVelocity">)},
        {const_cast<char*>("PhysicsSetParticleOrientation"), const_cast<char*>("(ILVector;FF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsSetParticleOrientation">)},
        {const_cast<char*>("PhysicsClearParticleOrientation"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsClearParticleOrientation">)},
        {const_cast<char*>("PhysicsSetParameterFloat"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsSetParameterFloat">)},
        {const_cast<char*>("PhysicsSetParticleParameterFloat"), const_cast<char*>("(IIF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsSetParticleParameterFloat">)},
        {const_cast<char*>("PhysicsParticlesResetForces"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsParticlesResetForces">)},
        {const_cast<char*>("PhysicsParticlePosInited"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"MeshObject::PhysicsParticlePosInited">)},
        {const_cast<char*>("PhysicsShiftParticles"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsShiftParticles">)},
        {const_cast<char*>("PhysicsRecord"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsRecord()">)},
        {const_cast<char*>("PhysicsRecord"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsRecord(I)">)},
        {const_cast<char*>("PhysicsGetRecordData"), const_cast<char*>("()I"), reinterpret_cast<void*>(&detail::JniNamedStubZeroInt<"MeshObject::PhysicsGetRecordData">)},
        {const_cast<char*>("PhysicsPlay"), const_cast<char*>("(FZ)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::PhysicsPlay">)},
        {const_cast<char*>("CopyParticleState"), const_cast<char*>("(LMeshObject;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::CopyParticleState">)},
        {const_cast<char*>("DumpCSBipedParticles"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniMeshDumpCSBipedParticlesStub)},
        {const_cast<char*>("SetRigidBodyCollisionNotifyFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::SetRigidBodyCollisionNotifyFlags">)},
        {const_cast<char*>("ClearRigidBodyCollisionNotifyFlags"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::ClearRigidBodyCollisionNotifyFlags">)},
        {const_cast<char*>("GetRigidBodyCollisionNotifyFlags"), const_cast<char*>("()I"), reinterpret_cast<void*>(&detail::JniNamedStubZeroInt<"MeshObject::GetRigidBodyCollisionNotifyFlags">)},
        {const_cast<char*>("SetRigidBodyCollisionResponse"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::SetRigidBodyCollisionResponse">)},
        // RE-032: Broken Glass (12 methods)
        {const_cast<char*>("FXBrokenGlass_CreateGlass"), const_cast<char*>("(IFF)I"), reinterpret_cast<void*>(&JniMeshBrokenGlassCreate)},
        {const_cast<char*>("FXBrokenGlass_GetGlassFromElement"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniMeshBrokenGlassGetFromElement)},
        {const_cast<char*>("FXBrokenGlass_SetDefaultGravity"), const_cast<char*>("(LVector;)V"), reinterpret_cast<void*>(&JniMeshBrokenGlassSetDefaultGravity)},
        {const_cast<char*>("FXBrokenGlass_SetGlassGravity"), const_cast<char*>("(ILVector;)V"), reinterpret_cast<void*>(&JniMeshBrokenGlassSetGlassGravity)},
        {const_cast<char*>("FXBrokenGlass_ShotABullet"), const_cast<char*>("(ILVector;LVector;FF)V"), reinterpret_cast<void*>(&JniMeshBrokenGlassShotABullet)},
        {const_cast<char*>("FXBrokenGlass_ShotABulletToElement"), const_cast<char*>("(ILVector;LVector;FF)Z"), reinterpret_cast<void*>(&JniMeshBrokenGlassShotABulletToElement)},
        {const_cast<char*>("FXBrokenGlass_CauseAnExplosion"), const_cast<char*>("(LVector;FF)I"), reinterpret_cast<void*>(&JniMeshBrokenGlassCauseAnExplosion)},
        {const_cast<char*>("FXBrokenGlass_CauseAnExplosionToElement"), const_cast<char*>("(ILVector;FF)Z"), reinterpret_cast<void*>(&JniMeshBrokenGlassCauseAnExplosionToElement)},
        {const_cast<char*>("FXBrokenGlass_RespawnGlassAtElement"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniMeshBrokenGlassRespawnElement)},
        {const_cast<char*>("FXBrokenGlass_RespawnAll"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniMeshBrokenGlassRespawnAll)},
        {const_cast<char*>("FXBrokenGlass_BreakAllQuietly"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniMeshBrokenGlassBreakAllQuietly)},
        {const_cast<char*>("FXBrokenGlass_BreakGlassAtElementQuietly"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniMeshBrokenGlassBreakElementQuietly)},
        // RE-032: GrassPusher (4 methods)
        {const_cast<char*>("GrassPusher_RegisterPusher"), const_cast<char*>("(IF)V"), reinterpret_cast<void*>(&JniMeshGrassPusherRegister)},
        {const_cast<char*>("GrassPusher_UnRegisterPusher"), const_cast<char*>("(I)V"), reinterpret_cast<void*>(&JniMeshGrassPusherUnregister)},
        {const_cast<char*>("GrassPusher_UnRegisterPushersForMesh"), const_cast<char*>("()V"), reinterpret_cast<void*>(&JniMeshGrassPusherUnregisterForMesh)},
        {const_cast<char*>("GrassPusher_DropSphere"), const_cast<char*>("(LVector;F)V"), reinterpret_cast<void*>(&JniMeshGrassPusherDropSphere)},
        // [STUB] MP replication, Morph, CubeMap, Stamps, Gore, Debug, Save/Load
        {const_cast<char*>("MessagePackElementsPosition"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::MessagePackElementsPosition">)},
        {const_cast<char*>("MessageUnPackElementsPosition"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"MeshObject::MessageUnPackElementsPosition">)},
        {const_cast<char*>("ApplyReceivedElementsPosition"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"MeshObject::ApplyReceivedElementsPosition">)},
        {const_cast<char*>("MessagePackParticleState"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::MessagePackParticleState">)},
        {const_cast<char*>("MessageUnPackParticleState"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"MeshObject::MessageUnPackParticleState">)},
        {const_cast<char*>("ReplicateParticleState"), const_cast<char*>("()V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::ReplicateParticleState">)},
        {const_cast<char*>("ApplyReceivedParticleState"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"MeshObject::ApplyReceivedParticleState">)},
        {const_cast<char*>("ApplyMorphInSphere"), const_cast<char*>("(LVector;FFZ)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::ApplyMorphInSphere">)},
        {const_cast<char*>("ApplyMorphToAllVertices"), const_cast<char*>("(FZ)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::ApplyMorphToAllVertices">)},
        {const_cast<char*>("LoadTargetMorphMesh"), const_cast<char*>("(Ljava/lang/String;)Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"MeshObject::LoadTargetMorphMesh">)},
        {const_cast<char*>("SetCubeMapRanges"), const_cast<char*>("(FF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::SetCubeMapRanges">)},
        {const_cast<char*>("SetCubeMapOneFace"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::SetCubeMapOneFace">)},
        {const_cast<char*>("SetReflectionObject"), const_cast<char*>("(LMeshObject;)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::SetReflectionObject">)},
        {const_cast<char*>("SetShadowMapParams"), const_cast<char*>("(FFF)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::SetShadowMapParams">)},
        {const_cast<char*>("LoadStamp"), const_cast<char*>("()I"), reinterpret_cast<void*>(&detail::JniNamedStubZeroInt<"MeshObject::LoadStamp">)},
        {const_cast<char*>("FindPortalForDoor"), const_cast<char*>("(I)I"), reinterpret_cast<void*>(&JniMeshFindPortalForDoor)},
        {const_cast<char*>("ShowCoarseBox"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::ShowCoarseBox">)},
        {const_cast<char*>("ShowElementBoxes"), const_cast<char*>("(Z)V"), reinterpret_cast<void*>(&detail::JniNamedStubVoid<"MeshObject::ShowElementBoxes">)},
        {const_cast<char*>("CutBodyPart"), const_cast<char*>("(BZ)Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"MeshObject::CutBodyPart">)},
        {const_cast<char*>("UnCutBodyPart"), const_cast<char*>("(BZ)Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"MeshObject::UnCutBodyPart">)},
        {const_cast<char*>("IsBodyPartCutted"), const_cast<char*>("(B)Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"MeshObject::IsBodyPartCutted">)},
        {const_cast<char*>("HasBodyCuttedParts"), const_cast<char*>("()Z"), reinterpret_cast<void*>(&detail::JniNamedStubFalse<"MeshObject::HasBodyCuttedParts">)},
        {const_cast<char*>("SaveMeshElements"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniMeshSaveMeshElements)},
        {const_cast<char*>("LoadMeshElements"), const_cast<char*>("(LFileChunk;)V"), reinterpret_cast<void*>(&JniMeshLoadMeshElements)},
    };
    if (!RegisterClassNativesLocal(env, "MeshObject", kMeshMethods, std::size(kMeshMethods), outError)) {
        return false;
    }

    return true;
}

bool RuntimeJniBridge::ApplyMeshSkin(RuntimeMeshObject& mo,
                                     const std::string& skinName,
                                     bool leavePrevious) {
    // SRC: ChromeEngine2.c:63339-63368 (FUN_10080a70: 0x005F skin name -> ApplySkin)
    return ApplySkinToMesh(*this, mo, skinName, leavePrevious);
}

bool RuntimeJniBridge::ComputeMeshElementWorldMatrix(const RuntimeMeshObject& mo,
                                                     int32_t elemId,
                                                     float outWorldMat[16]) {
    // SRC: ChromeEngine2.c:101398-101465 (FUN_100d98a0: overrideFlag == 9 returns ODE-synced world matrix)
    if (auto ovIt = mo.elementWorldOverrides.find(elemId);
        ovIt != mo.elementWorldOverrides.end() && ovIt->second.overrideFlag == 9u) {
        std::memcpy(outWorldMat, ovIt->second.worldMat, sizeof(ovIt->second.worldMat));
        return true;
    }
    // Propagate ODE/ragdoll world override from nearest overridden ancestor bone (e.g. Right_hand <- Bip01 R Forearm)
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080), 101398-101465 (FUN_100d98a0)
    if (!mo.elementWorldOverrides.empty() && elemId >= 0) {
        if (const auto* mesh = GetCached3da(mo.meshAssetId);
            mesh && static_cast<size_t>(elemId) < mesh->elements.size()) {
            int32_t anc = mesh->elements[static_cast<size_t>(elemId)].parent_index;
            int guard = 0;
            while (anc >= 0 && static_cast<size_t>(anc) < mesh->elements.size() && guard++ < 64) {
                auto ancOvIt = mo.elementWorldOverrides.find(anc);
                if (ancOvIt != mo.elementWorldOverrides.end() && ancOvIt->second.overrideFlag == 9u) {
                    float ancObjMat[16]{}, elemObjMat[16]{};
                    if (ComputeElementObjectSpaceMatrix(*this, mo, anc, ancObjMat) &&
                        ComputeElementObjectSpaceMatrix(*this, mo, elemId, elemObjMat)) {
                        // Invert affine ancObjMat (col-major) -> relLocal = inv(ancObjMat) * elemObjMat
                        const float a00 = ancObjMat[0], a01 = ancObjMat[4], a02 = ancObjMat[8];
                        const float a10 = ancObjMat[1], a11 = ancObjMat[5], a12 = ancObjMat[9];
                        const float a20 = ancObjMat[2], a21 = ancObjMat[6], a22 = ancObjMat[10];
                        const float c00 = a11 * a22 - a12 * a21;
                        const float c01 = -(a10 * a22 - a12 * a20);
                        const float c02 = a10 * a21 - a11 * a20;
                        const float det = a00 * c00 + a01 * c01 + a02 * c02;
                        if (std::isfinite(det) && std::fabs(det) > 1e-8f) {
                            const float invDet = 1.0f / det;
                            float invAnc[16]{};
                            invAnc[0] = c00 * invDet;
                            invAnc[4] = -(a01 * a22 - a02 * a21) * invDet;
                            invAnc[8] =  (a01 * a12 - a02 * a11) * invDet;
                            invAnc[1] = c01 * invDet;
                            invAnc[5] =  (a00 * a22 - a02 * a20) * invDet;
                            invAnc[9] = -(a00 * a12 - a02 * a10) * invDet;
                            invAnc[2] = c02 * invDet;
                            invAnc[6] = -(a00 * a21 - a01 * a20) * invDet;
                            invAnc[10] = (a00 * a11 - a01 * a10) * invDet;
                            invAnc[3] = invAnc[7] = invAnc[11] = 0.0f;
                            invAnc[12] = -(invAnc[0] * ancObjMat[12] + invAnc[4] * ancObjMat[13] + invAnc[8]  * ancObjMat[14]);
                            invAnc[13] = -(invAnc[1] * ancObjMat[12] + invAnc[5] * ancObjMat[13] + invAnc[9]  * ancObjMat[14]);
                            invAnc[14] = -(invAnc[2] * ancObjMat[12] + invAnc[6] * ancObjMat[13] + invAnc[10] * ancObjMat[14]);
                            invAnc[15] = 1.0f;
                            float relLocal[16]{};
                            MulMat4ColMajorLocal(invAnc, elemObjMat, relLocal);
                            MulMat4ColMajorLocal(ancOvIt->second.worldMat, relLocal, outWorldMat);
                            return true;
                        }
                    }
                    break;
                }
                anc = mesh->elements[static_cast<size_t>(anc)].parent_index;
            }
        }
    }
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080: worldMat = parentWorldMat * elemLocalObjMat)
    float elemObjMat[16]{};
    if (!ComputeElementObjectSpaceMatrix(*this, mo, elemId, elemObjMat)) {
        return false;
    }
    float objWorldMat[16]{};
    BuildObjectWorldMatrix(mo, objWorldMat);
    MulMat4ColMajorLocal(objWorldMat, elemObjMat, outWorldMat);
    return true;
}

bool RuntimeJniBridge::ActivateMeshOdeBiped(RuntimeMeshObject& mo) {
    // SRC: ChromeEngine2.c:63035-63075 (FUN_10080370 case 7), 200670-200730 (FUN_1018f250),
    //      Data/Physics/ODEBiped.scr:200-214 (11 ragdoll bones)
    if (mo.odeBiped && mo.odeBiped->IsCreated()) {
        return true;
    }
    auto* mod = ResolveOwnerModule(&mo);
    if (!mod) return false;
    if (!mod->odeWorld) {
        mod->odeWorld = std::make_unique<chrome::physics::RuntimeOdeWorld>();
        std::string initErr;
        mod->odeWorld->Init(ResolveGamePath("Data"), &initErr);
    }
    const auto* mesh = GetCached3da(mo.meshAssetId);
    if (!mesh || mesh->elements.empty()) return false;

    static constexpr const char* kRagdollBones[15] = {
        "Pelvis", "Spine1", "Head",
        "L Upperarm", "L Forearm",
        "R Upperarm", "R Forearm",
        "L Thigh", "R Thigh",
        "L Calf", "R Calf",
        "L Hand", "R Hand", "L Foot", "R Foot"
    };
    std::unordered_map<std::string, std::array<float, 16>> initialBoneMats;
    std::unordered_map<std::string, std::array<float, 6>> initialBoneAabbs;
    std::unordered_map<std::string, int32_t> initialBoneElemIds;
    for (const char* bName : kRagdollBones) {
        int32_t elemId = FindElementIndexByName(mesh, std::string("Bip01 ") + bName);
        if (elemId < 0) elemId = FindElementIndexByName(mesh, bName);
        if (elemId >= 0) {
            initialBoneElemIds[bName] = elemId;
            std::array<float, 16> mat{};
            if (ComputeMeshElementWorldMatrix(mo, elemId, mat.data())) {
                initialBoneMats[bName] = mat;
            }
            const auto& el = mesh->elements[static_cast<size_t>(elemId)];
            initialBoneAabbs[bName] = {
                el.bbox_min[0], el.bbox_min[1], el.bbox_min[2],
                el.bbox_max[0], el.bbox_max[1], el.bbox_max[2]
            };
        }
    }
    if (initialBoneMats.empty()) {
        return false;
    }

    mo.odeBiped = std::make_unique<chrome::physics::RuntimeOdeBiped>();
    std::string err;
    if (!mo.odeBiped->Create(*mod->odeWorld,
                             mo.handleId,
                             mo.odeBipedMass,
                             ResolveGamePath("Data/Physics/ODEBiped.scr"),
                             &initialBoneMats,
                             &err,
                             &initialBoneAabbs)) {
        mo.odeBiped.reset();
        return false;
    }
    // Resolve and store meshElementId once per bone (FUN_1018af00 +0x150: zero per-frame string lookups)
    // SRC: ChromeEngine2.c:198810-198960 (FUN_1018af00)
    for (const auto& [bName, elemId] : initialBoneElemIds) {
        mo.odeBiped->SetBoneMeshElementId(bName, elemId);
    }
    if (std::find(mod->activeOdeBipedHandles.begin(), mod->activeOdeBipedHandles.end(), mo.handleId) ==
        mod->activeOdeBipedHandles.end()) {
        mod->activeOdeBipedHandles.push_back(mo.handleId);
    }
    // Stop standing CPhysics walk/gravity so the ragdoll drives the fallen body
    mo.physicsActive = false;
    mo.speed[0] = mo.speed[1] = mo.speed[2] = 0.0f;
    chrome::diag::LogLine("Ragdoll", "Activated obj=" + mo.name + " mass=" + std::to_string(mo.odeBipedMass) +
                          " | " + mo.odeBiped->FormatDebugSnapshot());
    return true;
}

void RuntimeJniBridge::DeactivateMeshOdeBiped(RuntimeMeshObject& mo) {
    // SRC: ChromeEngine2.c:63097-63133 (FUN_10080450 PhysicsOff case 7: *(this+0x70c)=0),
    //      200776-200845 (FUN_1018f4f0/f560 CODEBiped ODE resource teardown),
    //      30965-30996 (FUN_1002a150 CMeshElement+0xd4 overrideFlag reset)
    const bool hadRagdoll = (mo.odeBiped != nullptr) || !mo.elementWorldOverrides.empty();
    if (auto* mod = ResolveOwnerModule(&mo)) {
        auto& active = mod->activeOdeBipedHandles;
        active.erase(std::remove(active.begin(), active.end(), mo.handleId), active.end());
    }
    if (mo.odeBiped) {
        mo.odeBiped.reset();
    }
    if (!mo.elementWorldOverrides.empty()) {
        mo.elementWorldOverrides.clear();
    }
    if (hadRagdoll) {
        ++mo.anim.animRevision;
        RefreshControlObjectWorldTransform(mo);
    }
}

void RuntimeJniBridge::UpdateMeshOdeBipeds(RuntimeModule& mod) {
    // Iterates only live/non-frozen CODEBiped ragdolls using pre-resolved meshElementId (zero allocs/frame).
    // Frozen ragdolls are removed from activeOdeBipedHandles permanently (FUN_100d7f50 -> FUN_100d87d0 == 0).
    // SRC: ChromeEngine2.c:100334-100340 (FUN_100d7f50), 100635-100650 (FUN_100d87d0),
    //      101398-101465 (FUN_100d98a0 overrideFlag=9), 200776-201020 (FUN_1018f4f0/f6d0/f730)
    if (mod.activeOdeBipedHandles.empty()) return;

    std::vector<chrome::physics::OdeBipedBonePoseOut> poses;
    poses.reserve(16u);

    size_t i = 0u;
    while (i < mod.activeOdeBipedHandles.size()) {
        const uint32_t coH = mod.activeOdeBipedHandles[i];
        auto* mo = FindMeshObject(coH);
        if (!mo || mo->deletedInEngine) {
            mod.activeOdeBipedHandles.erase(mod.activeOdeBipedHandles.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        // EFlags._NO_BODY_PHYSICS = 0x0040 (JavaChromeEngine/Enums/EFlags.java:46)
        if ((mo->flags & 0x0040u) != 0u) {
            ++i;
            continue;
        }
        if (mo->odeBipedRequested && !mo->odeBiped) {
            if (!ActivateMeshOdeBiped(*mo)) {
                ++i;
                continue;
            }
        }
        if (!mo->odeBiped || !mo->odeBiped->IsCreated() || mo->odeBiped->IsFrozen()) {
            mod.activeOdeBipedHandles.erase(mod.activeOdeBipedHandles.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }

        if (!mo->odeBiped->UpdatePoseSyncDirect(poses) || poses.empty()) {
            if (mo->odeBiped->IsFrozen()) {
                mod.activeOdeBipedHandles.erase(mod.activeOdeBipedHandles.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
            continue;
        }

        for (const auto& pose : poses) {
            if (pose.meshElementId < 0) continue;
            auto& ov = mo->elementWorldOverrides[pose.meshElementId];
            std::memcpy(ov.worldMat, pose.worldMat.data(), sizeof(ov.worldMat));
            ov.overrideFlag = 9u;
            ov.dirty = false;
        }
        ++mo->anim.animRevision;
        RefreshControlObjectWorldTransform(*mo);

        if (mo->odeBiped->IsFrozen()) {
            chrome::diag::LogLine("Ragdoll", "obj=" + mo->name + " " + mo->odeBiped->FormatDebugSnapshot());
            mod.activeOdeBipedHandles.erase(mod.activeOdeBipedHandles.begin() + static_cast<ptrdiff_t>(i));
        } else {
            ++i;
        }
    }
}

bool RuntimeJniBridge::LoadMeshAnimSeqFile(RuntimeMeshObject& mo, const std::string& scrPath) {
    // SRC: ChromeEngine2.c:61366-61456 (FUN_1007d000), RE-015 / RE-017
    if (scrPath.empty()) return false;
    const std::filesystem::path resolved = ResolveGamePath(scrPath);
    std::ifstream ifs(resolved, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    std::string text((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    mo.anim.animScriptPath = scrPath;
    return ParseAnimSeqText(text, resolved.parent_path(), mo.anim.sequences);
}

int32_t RuntimeJniBridge::PlayMeshAnimByNames(RuntimeMeshObject& mo,
                                              const std::string& elemName,
                                              const std::string& seqName,
                                              int32_t loops,
                                              float fpsOverride,
                                              float morphTimeOverride) {
    // SRC: ChromeEngine2.c:61609-61627 (FUN_1007dbd0), 61754-61925 (FUN_1007df00), 219104-219155 (FUN_101ae860)
    if (seqName.empty()) return -1;
    const auto* mesh = GetCached3da(mo.meshAssetId);
    const int32_t seqIdx = FindSeqIndexByName(mo.anim, seqName);
    if (seqIdx < 0) return -1;

    int32_t elemIdx = 0;
    if (!elemName.empty()) {
        elemIdx = ResolveAnimElementIndex(mesh, elemName);
        if (elemIdx < 0) {
            return -1;
        }
    }

    const auto& seq = mo.anim.sequences[static_cast<size_t>(seqIdx)];
    const float freqScale = (fpsOverride > 0.0f && seq.fps > 0.0f) ? (fpsOverride / seq.fps) : 1.0f;
    const bool isPrimary = IsPrimaryAnimElementByIndex(mesh, elemIdx);
    if (morphTimeOverride >= 0.0f) {
        if (isPrimary) {
            mo.anim.morphTime = morphTimeOverride;
        } else {
            mo.anim.elementChannels[elemIdx].morphTime = morphTimeOverride;
        }
    }

    const int32_t animId = PlayAnimOnElement(*this, mo, elemIdx, seqIdx, loops, 0.0f, false);
    if (animId >= 0) {
        if (isPrimary) {
            mo.anim.freqScale = freqScale;
        } else {
            mo.anim.elementChannels[elemIdx].freqScale = freqScale;
        }
    }
    return animId;
}

int32_t RuntimeJniBridge::ResolveMeshAnimElementIndexByName(const RuntimeMeshObject& mo,
                                                            const std::string& elemName) const {
    // SRC: ChromeEngine2.c:61609-61627 (FUN_1007dbd0), 62164-62185 (FUN_1007f210: "" -> Bip01 on biped, 0 otherwise)
    const auto* mesh = GetCached3da(mo.meshAssetId);
    return ResolveAnimElementIndex(mesh, elemName);
}

namespace {

float ComputeMovieAnimKeyFrame(const RuntimeMeshAnimSeqEntry& seq,
                               int32_t repeats,
                               float fps,
                               float startFrame,
                               float elapsedSec) {
    // SRC: ChromeEngine2.c:61686-61722 (FUN_1007dd10: fmod(fps*elapsed+startFrame, span), clamp to span if repeats>=0 && floor>=repeats)
    const float effFps = (fps > 1e-3f) ? fps : ((seq.fps > 1e-3f) ? seq.fps : 30.0f);
    const float span = std::fabs(static_cast<float>(seq.lastFrame - seq.firstFrame));
    if (span <= 1e-4f) {
        return static_cast<float>(seq.firstFrame);
    }
    const float totalFrames = effFps * std::max(0.0f, elapsedSec) + startFrame;
    float localFrame = std::fmod(totalFrames, span);
    if (localFrame < 0.0f) {
        localFrame += span;
    }
    if (repeats >= 0) {
        if (static_cast<double>(repeats) <= std::floor(static_cast<double>(totalFrames / span))) {
            localFrame = span;
        }
    }
    return (seq.lastFrame >= seq.firstFrame)
               ? (static_cast<float>(seq.firstFrame) + localFrame)
               : (static_cast<float>(seq.firstFrame) - localFrame);
}

} // namespace

bool RuntimeJniBridge::ApplyMeshMovieAnimAtTime(RuntimeMeshObject& mo,
                                                const std::string& elemName,
                                                const std::string& seqName,
                                                int32_t repeats,
                                                float fps,
                                                float startFrame,
                                                float elapsedSec) {
    // SRC: ChromeEngine2.c:61686-61722 (FUN_1007dd10 -> FUN_1002a5a0: deterministic movie anim frame, +0x106=0)
    if (seqName.empty()) return false;
    const auto* mesh = GetCached3da(mo.meshAssetId);
    const int32_t seqIdx = FindSeqIndexByName(mo.anim, seqName);
    if (seqIdx < 0) return false;
    // SRC: ChromeEngine2.c:61626 (FUN_1007dbd0 -> FUN_1007f210)
    const int32_t elemIdx = ResolveAnimElementIndex(mesh, elemName);
    if (elemIdx < 0) return false;

    const auto& seq = mo.anim.sequences[static_cast<size_t>(seqIdx)];
    const float finalFrame = ComputeMovieAnimKeyFrame(seq, repeats, fps, startFrame, elapsedSec);

    if (IsPrimaryAnimElementByIndex(mesh, elemIdx)) {
        // SRC: ChromeEngine2.c:61686-61722 (FUN_1007dd10 -> FUN_1002a5a0:31185-31195):
        //      NEVER clears playing (+0x105) so AI IsPlaying("") (NewAIHuman.java:835) stays unchanged;
        //      propagates to descendants with +0x106 != 0 (!movieBlocked), preserving movie-driven child channels (Face/Eyes/Eyelids/LIPS).
        const bool same = (mo.anim.hasManualFrame &&
                           mo.anim.activeSeqId == seqIdx && mo.anim.prevSeqId == -1 &&
                           std::fabs(mo.anim.currentFrame - finalFrame) <= 1e-4f &&
                           std::fabs(mo.anim.morphAlpha - 1.0f) <= 1e-4f);
        mo.anim.hasManualFrame = true;
        mo.anim.activeSeqId = seqIdx;
        mo.anim.primaryElementIndex = elemIdx;
        mo.anim.activeSeqName = seq.name;
        mo.anim.currentFrame = finalFrame;
        mo.anim.prevSeqId = -1;
        mo.anim.morphAlpha = 1.0f;
        bool erasedChildChannel = false;
        for (auto it = mo.anim.elementChannels.begin(); it != mo.anim.elementChannels.end();) {
            if (!it->second.movieBlocked &&
                (it->first == elemIdx || IsMeshElementInSubtree(mesh, it->first, elemIdx))) {
                it = mo.anim.elementChannels.erase(it);
                erasedChildChannel = true;
            } else {
                ++it;
            }
        }
        if (!same || erasedChildChannel) {
            ClearSubtreeLocalOverrides(mesh, mo.anim, elemIdx);
            ++mo.anim.animRevision;
        }
    } else {
        auto& ch = mo.anim.elementChannels[elemIdx];
        const bool same = (ch.hasManualFrame && ch.movieBlocked &&
                           ch.activeSeqId == seqIdx && ch.prevSeqId == -1 &&
                           std::fabs(ch.currentFrame - finalFrame) <= 1e-4f &&
                           std::fabs(ch.morphAlpha - 1.0f) <= 1e-4f);
        ch.elementIndex = elemIdx;
        ch.hasManualFrame = true;
        ch.movieBlocked = true; // SRC: ChromeEngine2.c:61716 (FUN_1007dd10 sets elem+0x106 = 0)
        ch.activeSeqId = seqIdx;
        ch.currentFrame = finalFrame;
        ch.prevSeqId = -1;
        ch.morphAlpha = 1.0f;
        // SRC: ChromeEngine2.c:31195 (FUN_1002a5a0: propagate to strict descendants with +0x106 != 0)
        bool erasedChildChannel = false;
        for (auto it = mo.anim.elementChannels.begin(); it != mo.anim.elementChannels.end();) {
            if (it->first != elemIdx && !it->second.movieBlocked &&
                IsMeshElementInSubtree(mesh, it->first, elemIdx)) {
                it = mo.anim.elementChannels.erase(it);
                erasedChildChannel = true;
            } else {
                ++it;
            }
        }
        if (!same || erasedChildChannel) {
            ClearSubtreeLocalOverrides(mesh, mo.anim, elemIdx);
            ++mo.anim.animRevision;
        }
    }
    return true;
}

bool RuntimeJniBridge::ApplyMeshMovieAnimMorph(RuntimeMeshObject& mo,
                                               const std::string& elemName,
                                               const std::string& prevSeqName,
                                               int32_t prevRepeats,
                                               float prevFps,
                                               float prevStartFrame,
                                               float prevDurationSec,
                                               const std::string& nextSeqName,
                                               float morphAlpha,
                                               float nextStartFrame) {
    // SRC: ChromeEngine2.c:61726-61750 (FUN_1007de20 -> FUN_1002a620: inter-key morph blend; never clears +0x105 playing)
    if (prevSeqName.empty() || nextSeqName.empty()) return false;
    const auto* mesh = GetCached3da(mo.meshAssetId);
    const int32_t prevSeqIdx = FindSeqIndexByName(mo.anim, prevSeqName);
    const int32_t nextSeqIdx = FindSeqIndexByName(mo.anim, nextSeqName);
    if (prevSeqIdx < 0 || nextSeqIdx < 0) return false;
    // SRC: ChromeEngine2.c:61626 (FUN_1007dbd0 -> FUN_1007f210)
    const int32_t elemIdx = ResolveAnimElementIndex(mesh, elemName);
    if (elemIdx < 0) return false;

    const auto& prevSeq = mo.anim.sequences[static_cast<size_t>(prevSeqIdx)];
    const auto& nextSeq = mo.anim.sequences[static_cast<size_t>(nextSeqIdx)];
    const float prevFrame = ComputeMovieAnimKeyFrame(prevSeq, prevRepeats, prevFps, prevStartFrame, prevDurationSec);
    const float nextFrame = (nextSeq.lastFrame >= nextSeq.firstFrame)
                                ? (static_cast<float>(nextSeq.firstFrame) + nextStartFrame)
                                : (static_cast<float>(nextSeq.firstFrame) - nextStartFrame);
    const float clampedAlpha = std::clamp(morphAlpha, 0.0f, 1.0f);

    if (IsPrimaryAnimElementByIndex(mesh, elemIdx)) {
        mo.anim.hasManualFrame = true;
        mo.anim.prevSeqId = prevSeqIdx;
        mo.anim.morphFromFrame = prevFrame;
        mo.anim.activeSeqId = nextSeqIdx;
        mo.anim.primaryElementIndex = elemIdx;
        mo.anim.activeSeqName = nextSeq.name;
        mo.anim.currentFrame = nextFrame;
        mo.anim.morphAlpha = clampedAlpha;
        // SRC: ChromeEngine2.c:31227 (FUN_1002a620: propagate to descendants with +0x106 != 0)
        for (auto it = mo.anim.elementChannels.begin(); it != mo.anim.elementChannels.end();) {
            if (!it->second.movieBlocked &&
                (it->first == elemIdx || IsMeshElementInSubtree(mesh, it->first, elemIdx))) {
                it = mo.anim.elementChannels.erase(it);
            } else {
                ++it;
            }
        }
        ClearSubtreeLocalOverrides(mesh, mo.anim, elemIdx);
        ++mo.anim.animRevision;
    } else {
        auto& ch = mo.anim.elementChannels[elemIdx];
        ch.elementIndex = elemIdx;
        ch.hasManualFrame = true;
        ch.movieBlocked = true; // SRC: ChromeEngine2.c:61744 (FUN_1007de20 sets elem+0x106 = 0)
        ch.prevSeqId = prevSeqIdx;
        ch.morphFromFrame = prevFrame;
        ch.activeSeqId = nextSeqIdx;
        ch.currentFrame = nextFrame;
        ch.morphAlpha = clampedAlpha;
        // SRC: ChromeEngine2.c:31227 (FUN_1002a620: propagate to strict descendants with +0x106 != 0)
        for (auto it = mo.anim.elementChannels.begin(); it != mo.anim.elementChannels.end();) {
            if (it->first != elemIdx && !it->second.movieBlocked &&
                IsMeshElementInSubtree(mesh, it->first, elemIdx)) {
                it = mo.anim.elementChannels.erase(it);
            } else {
                ++it;
            }
        }
        ClearSubtreeLocalOverrides(mesh, mo.anim, elemIdx);
        ++mo.anim.animRevision;
    }
    return true;
}

void RuntimeJniBridge::RefreshMeshMovieElementMatrices(RuntimeMeshObject& mo) {
    // SRC: ChromeEngine2.c:225429-225445 (FUN_101b9cf0: CMovieTrackObject::SetFrame calls FUN_1002a6b0 directly
    //      after CMKAnimTrack::SetFrame & CMKSoundTrack::SetFrame, bypassing EFlags._NO_ANIMATION_REFRESH 0x0002)
    const auto* baseMesh = GetCached3da(mo.meshAssetId);
    if (!baseMesh || baseMesh->elements.empty()) {
        return;
    }
    const auto resolveSeqMesh = [&](int32_t seqIdx) -> const chrome::level::Runtime3daMesh* {
        if (seqIdx >= 0 && static_cast<size_t>(seqIdx) < mo.anim.sequences.size()) {
            const auto& seq = mo.anim.sequences[static_cast<size_t>(seqIdx)];
            if (!seq.external3daPath.empty()) {
                std::string animErr;
                const uint32_t animId = LoadOrGetCached3da(seq.external3daPath, animErr);
                if (animId != 0) {
                    if (const auto* ext = GetCached3da(animId)) {
                        return ext;
                    }
                }
            }
        }
        return baseMesh;
    };
    EvaluateMeshAnimElementWorldMatrices(*baseMesh, mo.anim, resolveSeqMesh, mo.movieElementWorldMats);
    mo.hasMovieElementWorldMats = (mo.movieElementWorldMats.size() == baseMesh->elements.size());
    ++mo.moviePoseRevision;
    if (!mo.childHandles.empty()) {
        SyncMeshElementAttachedChildren(mo);
    }
}

void RuntimeJniBridge::ClearMeshMovieAnimState(RuntimeMeshObject& mo, bool clearPrimaryManualFrame) {
    // SRC: ChromeEngine2.c:225181-225189 (FUN_101b9b40: CMovieTrackObject::Deactivate resets elem+0x106 = 1 on all elements)
    mo.hasMovieElementWorldMats = false;
    mo.movieElementWorldMats.clear();
    if (clearPrimaryManualFrame) {
        mo.anim.hasManualFrame = false;
    }
    for (auto it = mo.anim.elementChannels.begin(); it != mo.anim.elementChannels.end();) {
        it->second.movieBlocked = false;
        if (!it->second.playing && it->second.hasManualFrame) {
            it->second.hasManualFrame = false;
            if (it->second.morphTime <= 0.001f) {
                it = mo.anim.elementChannels.erase(it);
                continue;
            }
        }
        ++it;
    }
    ++mo.anim.animRevision;
}

void EvaluateMeshAnimElementWorldMatrices(
    const chrome::level::Runtime3daMesh& baseMesh,
    const RuntimeMeshAnimState& anim,
    const std::function<const chrome::level::Runtime3daMesh*(int32_t)>& resolveSeqMesh,
    std::vector<std::array<float, 16>>& outWorldMats) {
    // SRC: ChromeEngine2.c:31098-31126 (FUN_1002a420), 31245-31268 (FUN_1002a6b0 -> FUN_1002a970/FUN_1002aa10),
    //      JavaChromeGame/Player/BaseAnimations.java:219-233 (TORSO_BONE / UPPERTORSO_BONE weapon anims)
    outWorldMats.clear();
    if (baseMesh.elements.empty()) {
        return;
    }

    auto resolveSafe = [&](int32_t seqIdx) -> const chrome::level::Runtime3daMesh* {
        if (resolveSeqMesh) {
            if (const auto* m = resolveSeqMesh(seqIdx)) {
                return m;
            }
        }
        return &baseMesh;
    };

    const bool hasActiveSecondaryChannel = HasActiveSecondaryAnimChannel(anim);

    if (!hasActiveSecondaryChannel) {
        const chrome::level::Runtime3daMesh* animMesh = resolveSafe(anim.activeSeqId);
        const float evalFrame = (anim.activeSeqId >= 0 || anim.hasManualFrame) ? anim.currentFrame : 0.0f;
        const bool doMorph = (anim.morphAlpha < 0.999f && anim.prevSeqId >= 0);
        const chrome::level::Runtime3daMesh* prevMesh = doMorph ? resolveSafe(anim.prevSeqId) : nullptr;

        if (animMesh == &baseMesh) {
            if (doMorph && prevMesh != nullptr) {
                chrome::level::EvaluateElementMatricesBlended(
                    *prevMesh, anim.morphFromFrame, baseMesh, evalFrame, anim.morphAlpha, outWorldMats);
            } else {
                chrome::level::EvaluateElementMatrices(baseMesh, evalFrame, outWorldMats);
            }
            return;
        }

        std::vector<std::array<float, 16>> extMats;
        if (doMorph && prevMesh != nullptr) {
            chrome::level::EvaluateElementMatricesBlended(
                *prevMesh, anim.morphFromFrame, *animMesh, evalFrame, anim.morphAlpha, extMats);
        } else {
            chrome::level::EvaluateElementMatrices(*animMesh, evalFrame, extMats);
        }

        std::unordered_map<std::string, size_t> extByName;
        extByName.reserve(animMesh->elements.size());
        for (size_t ei = 0; ei < animMesh->elements.size(); ++ei) {
            extByName[ToLowerAscii(animMesh->elements[ei].name)] = ei;
        }

        outWorldMats.resize(baseMesh.elements.size());
        for (size_t bi = 0; bi < baseMesh.elements.size(); ++bi) {
            const auto& baseEl = baseMesh.elements[bi];
            auto it = extByName.find(ToLowerAscii(baseEl.name));
            if (it != extByName.end() && it->second < extMats.size()) {
                outWorldMats[bi] = extMats[it->second];
            } else if (baseEl.parent_index >= 0 && static_cast<size_t>(baseEl.parent_index) < bi) {
                float localRest[16];
                chrome::level::EvaluateElementLocalMatrix(baseEl, 0.0f, localRest);
                MulMat4ColMajorLocal(outWorldMats[static_cast<size_t>(baseEl.parent_index)].data(),
                                     localRest,
                                     outWorldMats[bi].data());
            } else {
                std::memcpy(outWorldMats[bi].data(), baseEl.rest_matrix, sizeof(float) * 16u);
            }
        }
        return;
    }

    // Per-element layered skeletal/rigid evaluation (SRC: ChromeEngine2.c:31098 FUN_1002a420, 31245 FUN_1002a6b0)
    std::unordered_map<const chrome::level::Runtime3daMesh*, std::unordered_map<std::string, size_t>> meshNameMaps;
    auto findElemInMesh = [&](const chrome::level::Runtime3daMesh* m, size_t baseIdx, const std::string& lowerName)
        -> const chrome::level::Runtime3daElement* {
        if (!m) return nullptr;
        if (m == &baseMesh && baseIdx < m->elements.size()) {
            return &m->elements[baseIdx];
        }
        auto& mapRef = meshNameMaps[m];
        if (mapRef.empty() && !m->elements.empty()) {
            mapRef.reserve(m->elements.size());
            for (size_t i = 0; i < m->elements.size(); ++i) {
                mapRef[ToLowerAscii(m->elements[i].name)] = i;
            }
        }
        if (auto it = mapRef.find(lowerName); it != mapRef.end() && it->second < m->elements.size()) {
            return &m->elements[it->second];
        }
        return nullptr;
    };

    outWorldMats.resize(baseMesh.elements.size());
    for (size_t bi = 0; bi < baseMesh.elements.size(); ++bi) {
        const auto& baseEl = baseMesh.elements[bi];
        float localTrs[16] = {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1};
        if (auto ovIt = anim.elementLocalOverrides.find(static_cast<int32_t>(bi));
            ovIt != anim.elementLocalOverrides.end()) {
            std::memcpy(localTrs, ovIt->second.data(), sizeof(localTrs));
        } else {
            int32_t effSeqId = -1;
            float effFrame = 0.0f;
            int32_t effPrevSeqId = -1;
            float effMorphFrom = 0.0f;
            float effMorphAlpha = 1.0f;
            ResolveEffectiveElementAnimState(
                baseMesh, anim, static_cast<int32_t>(bi), effSeqId, effFrame, effPrevSeqId, effMorphFrom, effMorphAlpha);

            const chrome::level::Runtime3daMesh* animMesh = resolveSafe(effSeqId);
            const std::string lowerName = ToLowerAscii(baseEl.name);
            const chrome::level::Runtime3daElement* elB = findElemInMesh(animMesh, bi, lowerName);
            if (elB != nullptr) {
                if (effMorphAlpha < 0.999f && effPrevSeqId >= 0) {
                    const chrome::level::Runtime3daMesh* prevMesh = resolveSafe(effPrevSeqId);
                    const chrome::level::Runtime3daElement* elA = findElemInMesh(prevMesh, bi, lowerName);
                    chrome::level::EvaluateElementLocalMatrixBlended(
                        elA, effMorphFrom, *elB, effFrame, effMorphAlpha, localTrs);
                } else {
                    chrome::level::EvaluateElementLocalMatrix(*elB, effFrame, localTrs);
                }
            } else {
                // Element not in external .3da: preserve baseMesh rest local transform (FUN_1002a970)
                chrome::level::EvaluateElementLocalMatrix(baseEl, 0.0f, localTrs);
            }
        }
        ApplyProceduralRotToLocalMat(anim, static_cast<int32_t>(bi), localTrs);

        if (baseEl.parent_index >= 0 && static_cast<size_t>(baseEl.parent_index) < bi) {
            MulMat4ColMajorLocal(outWorldMats[static_cast<size_t>(baseEl.parent_index)].data(),
                                 localTrs,
                                 outWorldMats[bi].data());
        } else {
            std::memcpy(outWorldMats[bi].data(), localTrs, sizeof(localTrs));
        }
    }
}

bool RuntimeJniBridge::ComputeControlObjectWorldAabb(const RuntimeControlObject& co,
                                                     float outMin[3],
                                                     float outMax[3]) const {
    // SRC: ChromeEngine2.dll:0x100585B0-0x100587CF (CControlObject::GetWorldAABB calls vtable+0xD8 local extents & transforms by co+0x80),
    //      ChromeEngine2.dll:0x10081380-0x10081412 (CMeshObject::GetMeshExtents calls same vtable+0xD8)
    auto transformLocalBox = [&](const float lmin[3], const float lmax[3]) {
        float objMat[16]{};
        BuildObjectWorldMatrix(co, objMat);
        outMin[0] = outMin[1] = outMin[2] = 1e30f;
        outMax[0] = outMax[1] = outMax[2] = -1e30f;
        for (int i = 0; i < 8; ++i) {
            const float lp[3] = {
                (i & 1) ? lmax[0] : lmin[0],
                (i & 2) ? lmax[1] : lmin[1],
                (i & 4) ? lmax[2] : lmin[2]
            };
            float wp[3]{};
            TransformPointMat4(objMat, lp, wp);
            for (int k = 0; k < 3; ++k) {
                outMin[k] = std::min(outMin[k], wp[k]);
                outMax[k] = std::max(outMax[k], wp[k]);
            }
        }
    };

    if (co.handleType == RuntimeHandleType::MeshObject) {
        const auto& mo = static_cast<const RuntimeMeshObject&>(co);
        if (mo.meshAssetId != 0u || mo.hasCustomExtents) {
            float lmin[3]{}, lmax[3]{};
            ComputeMeshLocalExtents(mo, *this, lmin, lmax);
            transformLocalBox(lmin, lmax);
            return true;
        }
        if (mo.ellipsoid[0] > 0.0f && mo.ellipsoid[1] > 0.0f) {
            const float r = mo.ellipsoid[0];
            const float hh = mo.ellipsoid[1] * 0.5f;
            const float cy = co.worldPos[1] + mo.ellipsoid[2];
            outMin[0] = co.worldPos[0] - r; outMax[0] = co.worldPos[0] + r;
            outMin[1] = cy - hh;            outMax[1] = cy + hh;
            outMin[2] = co.worldPos[2] - r; outMax[2] = co.worldPos[2] + r;
            return true;
        }
    }
    outMin[0] = outMax[0] = co.worldPos[0];
    outMin[1] = outMax[1] = co.worldPos[1];
    outMin[2] = outMax[2] = co.worldPos[2];
    return false;
}

} // namespace chrome::jvm
