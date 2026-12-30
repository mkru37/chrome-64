#include "scene/runtime_camera.h"


#include <algorithm>
#include <cmath>

namespace chrome::scene {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

} // namespace

Vec3 Vec3Add(const Vec3& a, const Vec3& b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

Vec3 Vec3Sub(const Vec3& a, const Vec3& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

Vec3 Vec3Scale(const Vec3& v, float s) {
    return {v.x * s, v.y * s, v.z * s};
}

float Vec3Dot(const Vec3& a, const Vec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 Vec3Cross(const Vec3& a, const Vec3& b) {
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

float Vec3Length(const Vec3& v) {
    return std::sqrt(Vec3Dot(v, v));
}

Vec3 Vec3Normalize(const Vec3& v, const Vec3& fallback) {
    const float lenSq = Vec3Dot(v, v);
    if (lenSq <= 1e-12f) {
        return fallback;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    return {v.x * invLen, v.y * invLen, v.z * invLen};
}

void Mat4Multiply(const float a[16], const float b[16], float out[16]) {
    float res[16]{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[k * 4 + row] * b[col * 4 + k];
            }
            res[col * 4 + row] = sum;
        }
    }
    for (int i = 0; i < 16; ++i) {
        out[i] = res[i];
    }
}

void RuntimeCamera::FromForwardUpPos(const Vec3& forward, const Vec3& up, const Vec3& pos) {
    // Matches ChromeEngine2.dll FUN_10203290:
    // Right = normalize(cross(Up, Forward))
    // TrueUp = normalize(cross(Forward, Right))
    // TrueFwd = normalize(Forward)
    const Vec3 fwd = Vec3Normalize(forward, {0.0f, 0.0f, 1.0f});
    Vec3 right = Vec3Cross(up, fwd);
    if (Vec3Dot(right, right) <= 1e-10f) {
        // Fallback if Up is collinear with Forward
        const Vec3 altUp = (std::fabs(fwd.y) < 0.9f) ? Vec3{0.0f, 1.0f, 0.0f} : Vec3{1.0f, 0.0f, 0.0f};
        right = Vec3Cross(altUp, fwd);
    }
    right = Vec3Normalize(right, {1.0f, 0.0f, 0.0f});
    const Vec3 trueUp = Vec3Normalize(Vec3Cross(fwd, right), {0.0f, 1.0f, 0.0f});

    world_matrix[0] = right.x;
    world_matrix[1] = right.y;
    world_matrix[2] = right.z;
    world_matrix[3] = 0.0f;

    world_matrix[4] = trueUp.x;
    world_matrix[5] = trueUp.y;
    world_matrix[6] = trueUp.z;
    world_matrix[7] = 0.0f;

    world_matrix[8] = fwd.x;
    world_matrix[9] = fwd.y;
    world_matrix[10] = fwd.z;
    world_matrix[11] = 0.0f;

    world_matrix[12] = pos.x;
    world_matrix[13] = pos.y;
    world_matrix[14] = pos.z;
    world_matrix[15] = 1.0f;
}

void RuntimeCamera::LookAt(const Vec3& eye, const Vec3& target, const Vec3& up) {
    // Camera looks along -Forward, so Forward points from target to eye (eye - target)
    FromForwardUpPos(Vec3Sub(eye, target), up, eye);
}

void RuntimeCamera::SetPosition(const Vec3& pos) {
    world_matrix[12] = pos.x;
    world_matrix[13] = pos.y;
    world_matrix[14] = pos.z;
}

Vec3 RuntimeCamera::GetPosition() const {
    return {world_matrix[12], world_matrix[13], world_matrix[14]};
}

Vec3 RuntimeCamera::GetRightVector() const {
    return {world_matrix[0], world_matrix[1], world_matrix[2]};
}

Vec3 RuntimeCamera::GetUpVector() const {
    return {world_matrix[4], world_matrix[5], world_matrix[6]};
}

Vec3 RuntimeCamera::GetForwardVector() const {
    return {world_matrix[8], world_matrix[9], world_matrix[10]};
}

void RuntimeCamera::SetClipNear(float nearPlane) {
    clip_near = std::max(nearPlane, 0.001f);
    if (clip_far <= clip_near) {
        clip_far = clip_near + 1.0f;
    }
}

void RuntimeCamera::SetClipFar(float farPlane) {
    clip_far = std::max(farPlane, clip_near + 0.001f);
}

void RuntimeCamera::SetFOV(float fovDegrees) {
    fov_deg = std::clamp(fovDegrees, 0.1f, 175.0f);
    lod_zoom = 1.0f;
}

void RuntimeCamera::Rotate(float angleDeg, float axisX, float axisY, float axisZ) {
    if (std::fabs(angleDeg) <= 1e-7f) {
        return;
    }
    const Vec3 axis = Vec3Normalize({axisX, axisY, axisZ}, {0.0f, 1.0f, 0.0f});
    const float rad = angleDeg * kDegToRad;
    const float c = std::cos(rad);
    const float s = std::sin(rad);
    const float t = 1.0f - c;

    // Column-major 4x4 local rotation matrix R(axis, rad)
    const float x = axis.x;
    const float y = axis.y;
    const float z = axis.z;
    const float rot[16] = {
        t * x * x + c,     t * x * y + s * z, t * x * z - s * y, 0.0f,
        t * x * y - s * z, t * y * y + c,     t * y * z + s * x, 0.0f,
        t * x * z + s * y, t * y * z - s * x, t * z * z + c,     0.0f,
        0.0f,              0.0f,              0.0f,              1.0f
    };

    float nextMat[16]{};
    Mat4Multiply(world_matrix, rot, nextMat);

    // Re-orthonormalize via FromForwardUpPos to prevent drift
    const Vec3 newUp{nextMat[4], nextMat[5], nextMat[6]};
    const Vec3 newFwd{nextMat[8], nextMat[9], nextMat[10]};
    const Vec3 pos = GetPosition();
    FromForwardUpPos(newFwd, newUp, pos);
}

void RuntimeCamera::ComputeViewMatrix(float outView[16]) const {
    const Vec3 r = GetRightVector();
    const Vec3 u = GetUpVector();
    const Vec3 f = GetForwardVector();
    const Vec3 p = GetPosition();

    // Column-major inverse of orthonormal world_matrix
    outView[0] = r.x;
    outView[1] = u.x;
    outView[2] = f.x;
    outView[3] = 0.0f;

    outView[4] = r.y;
    outView[5] = u.y;
    outView[6] = f.y;
    outView[7] = 0.0f;

    outView[8] = r.z;
    outView[9] = u.z;
    outView[10] = f.z;
    outView[11] = 0.0f;

    outView[12] = -Vec3Dot(r, p);
    outView[13] = -Vec3Dot(u, p);
    outView[14] = -Vec3Dot(f, p);
    outView[15] = 1.0f;
}

void RuntimeCamera::ComputeProjectionMatrix(float outProj[16]) const {
    // SRC: ChromeEngine2.c:476956-476969 (FUN_102a3220), 65317-65339 (FUN_1009056a -> FUN_102a3280 -> FUN_1009068f),
    //      285050-285085 (FUN_10217240)
    // Camera.SetFOV(deg) specifies 4:3 horizontal FOV; Hor+ scaling keeps tan(vFov/2) = 0.75 * tan(hFov4x3/2).
    const float fovRad = std::clamp(fov_deg, 0.1f, 175.0f) * kDegToRad;
    const float f = 1.0f / (0.75f * std::tan(fovRad * 0.5f));
    const float asp = std::max(aspect, 1e-4f);
    const float n = std::max(clip_near, 0.001f);
    const float farP = std::max(clip_far * std::max(far_zoom, 0.01f), n + 0.01f);
    const float invRange = 1.0f / (farP - n);

    for (int i = 0; i < 16; ++i) {
        outProj[i] = 0.0f;
    }
    // Vulkan RH_ZO Reversed-Z (near -> 1.0, far -> 0.0) with Y-flip (P[1][1] = -f) for D32_SFLOAT precision
    outProj[0] = f / asp;
    outProj[5] = -f;
    outProj[10] = n * invRange;
    outProj[11] = -1.0f;
    outProj[14] = (n * farP) * invRange;
}

void RuntimeCamera::ComputeViewProjectionMatrix(float outViewProj[16]) const {
    float view[16]{};
    float proj[16]{};
    ComputeViewMatrix(view);
    ComputeProjectionMatrix(proj);
    Mat4Multiply(proj, view, outViewProj);
}

Vec3 RuntimeCamera::PointToScreenClampToFrustum(const Vec3& worldPt, float screenWidth, float screenHeight) const {
    float vp[16]{};
    ComputeViewProjectionMatrix(vp);

    const float cx = vp[0] * worldPt.x + vp[4] * worldPt.y + vp[8] * worldPt.z + vp[12];
    const float cy = vp[1] * worldPt.x + vp[5] * worldPt.y + vp[9] * worldPt.z + vp[13];
    const float cw = vp[3] * worldPt.x + vp[7] * worldPt.y + vp[11] * worldPt.z + vp[15];

    float ndcX = 0.0f;
    float ndcY = 0.0f;
    if (cw > 1e-5f) {
        ndcX = std::clamp(cx / cw, -1.0f, 1.0f);
        ndcY = std::clamp(cy / cw, -1.0f, 1.0f);
    } else {
        // Point is behind camera plane: absW is positive so cx/cy already carry the screen-side sign
        // (negating them would flip a point below the camera to the top of the screen).
        // SRC: JavaChromeEngine/Camera.java:122 (PointToScreenClampToFrustum), ChromeEngine2.c:66476 (LAB_100915a0)
        const float absW = std::max(std::fabs(cw), 1e-5f);
        ndcX = std::clamp(cx / absW, -1.0f, 1.0f);
        ndcY = std::clamp(cy / absW, -1.0f, 1.0f);
        if (std::fabs(ndcX) >= std::fabs(ndcY)) {
            ndcX = (ndcX >= 0.0f) ? 1.0f : -1.0f;
        } else {
            ndcY = (ndcY >= 0.0f) ? 1.0f : -1.0f;
        }
    }

    const float sx = (ndcX * 0.5f + 0.5f) * screenWidth;
    const float sy = (ndcY * 0.5f + 0.5f) * screenHeight;
    return {sx, sy, 0.0f};
}



bool RuntimeTerrainSampler::Initialize(const level::RuntimeHeightMap& hm,
                                       const level::RuntimeTerrainDescriptor& desc) {
    if (hm.width < 2 || hm.height < 2 ||
        hm.heights.size() != static_cast<size_t>(hm.width) * hm.height) {
        width = 0;
        height = 0;
        heights.clear();
        return false;
    }

    width = hm.width;
    height = hm.height;
    size_x = (desc.size[0] > 0.0f) ? desc.size[0] : 70000.0f;
    size_y = (desc.size[1] > 0.0f) ? desc.size[1] : 10000.0f;
    size_z = (desc.size[2] > 0.0f) ? desc.size[2] : 70000.0f;
    // Matches ChromeEngine2.dll FUN_100318f0 (* 1/255) + CTerrain FUN_10033a70 (* size_y)
    height_scale = size_y / 255.0f;
    heights = hm.heights;
    return true;
}

float RuntimeTerrainSampler::SampleHeight(float worldX, float worldZ) const {
    if (!IsValid()) {
        return 0.0f;
    }

    const float u = std::clamp(worldX / size_x, 0.0f, 1.0f);
    const float v = std::clamp(worldZ / size_z, 0.0f, 1.0f);
    const float fx = u * static_cast<float>(width - 1u);
    const float fz = v * static_cast<float>(height - 1u);

    const uint32_t ix0 = std::min(static_cast<uint32_t>(fx), width - 1u);
    const uint32_t iz0 = std::min(static_cast<uint32_t>(fz), height - 1u);
    const uint32_t ix1 = std::min(ix0 + 1u, width - 1u);
    const uint32_t iz1 = std::min(iz0 + 1u, height - 1u);

    const float tx = fx - static_cast<float>(ix0);
    const float tz = fz - static_cast<float>(iz0);

    const float h00 = heights[static_cast<size_t>(iz0) * width + ix0] * height_scale;
    const float h10 = heights[static_cast<size_t>(iz0) * width + ix1] * height_scale;
    const float h01 = heights[static_cast<size_t>(iz1) * width + ix0] * height_scale;
    const float h11 = heights[static_cast<size_t>(iz1) * width + ix1] * height_scale;

    const float h0 = h00 + (h10 - h00) * tx;
    const float h1 = h01 + (h11 - h01) * tx;
    return h0 + (h1 - h0) * tz;
}

Vec3 RuntimeTerrainSampler::SampleNormal(float worldX, float worldZ, float sampleStep) const {
    if (!IsValid()) {
        return {0.0f, 1.0f, 0.0f};
    }
    const float eps = std::max(sampleStep, 1.0f);
    const float hL = SampleHeight(worldX - eps, worldZ);
    const float hR = SampleHeight(worldX + eps, worldZ);
    const float hD = SampleHeight(worldX, worldZ - eps);
    const float hU = SampleHeight(worldX, worldZ + eps);
    const Vec3 n{hL - hR, 2.0f * eps, hD - hU};
    return Vec3Normalize(n, {0.0f, 1.0f, 0.0f});
}

bool RuntimeTerrainSampler::TraceTerrain(const Vec3& start,
                                         const Vec3& end,
                                         Vec3& outHitPoint,
                                         Vec3& outNormal,
                                         float& outT) const {
    // SRC: ChromeEngine2.c:19127-19142 (FUN_10010590 TraceTerrain), 35514-35690 (FUN_100324b0 CTerrain grid traversal)
    if (!IsValid()) {
        return false;
    }
    const float cellX = size_x / static_cast<float>(width - 1u);
    const float cellZ = size_z / static_cast<float>(height - 1u);
    if (cellX <= 0.0f || cellZ <= 0.0f) {
        return false;
    }

    const Vec3 delta = Vec3Sub(end, start);
    const float dist = Vec3Length(delta);
    if (dist < 1e-4f) {
        if (start.x < 0.0f || start.x > size_x || start.z < 0.0f || start.z > size_z) {
            return false;
        }
        const float h = SampleHeight(start.x, start.z);
        if (start.y <= h) {
            outHitPoint = {start.x, h, start.z};
            outNormal = SampleNormal(start.x, start.z);
            outT = 0.0f;
            return true;
        }
        return false;
    }

    // Clip ray segment to terrain XZ bounds [0, size_x] x [0, size_z]
    float tMin = 0.0f;
    float tMax = 1.0f;
    auto clipAxis = [&](float s, float d, float maxVal) -> bool {
        if (std::fabs(d) < 1e-8f) {
            return (s >= 0.0f && s <= maxVal);
        }
        float t0 = (0.0f - s) / d;
        float t1 = (maxVal - s) / d;
        if (t0 > t1) std::swap(t0, t1);
        tMin = std::max(tMin, t0);
        tMax = std::min(tMax, t1);
        return tMin <= tMax;
    };
    if (!clipAxis(start.x, delta.x, size_x) || !clipAxis(start.z, delta.z, size_z)) {
        return false;
    }

    // Helper: Moller-Trumbore ray-triangle test against one terrain triangle
    bool hitAny = false;
    float bestT = 1.0f + 1e-5f;
    Vec3 bestNormal{0.0f, 1.0f, 0.0f};

    auto testTri = [&](const Vec3& v0, const Vec3& v1, const Vec3& v2) {
        const Vec3 e1 = Vec3Sub(v1, v0);
        const Vec3 e2 = Vec3Sub(v2, v0);
        const Vec3 pvec = Vec3Cross(delta, e2);
        const float det = Vec3Dot(e1, pvec);
        if (std::fabs(det) < 1e-8f) return;
        const float invDet = 1.0f / det;
        const Vec3 tvec = Vec3Sub(start, v0);
        const float u = Vec3Dot(tvec, pvec) * invDet;
        if (u < -1e-4f || u > 1.0f + 1e-4f) return;
        const Vec3 qvec = Vec3Cross(tvec, e1);
        const float v = Vec3Dot(delta, qvec) * invDet;
        if (v < -1e-4f || u + v > 1.0f + 1e-4f) return;
        const float t = Vec3Dot(e2, qvec) * invDet;
        if (t >= 0.0f && t <= 1.0f && t < bestT) {
            Vec3 n = Vec3Normalize(Vec3Cross(e1, e2), {0.0f, 1.0f, 0.0f});
            if (n.y < 0.0f) {
                n = Vec3Scale(n, -1.0f);
            }
            bestT = t;
            bestNormal = n;
            hitAny = true;
        }
    };

    const int32_t maxCx = static_cast<int32_t>(width) - 2;
    const int32_t maxCz = static_cast<int32_t>(height) - 2;

    auto testCell = [&](int32_t cx, int32_t cz) {
        if (cx < 0 || cx > maxCx || cz < 0 || cz > maxCz) return;
        const size_t row0 = static_cast<size_t>(cz) * width;
        const size_t row1 = static_cast<size_t>(cz + 1) * width;
        const float h00 = heights[row0 + static_cast<size_t>(cx)] * height_scale;
        const float h10 = heights[row0 + static_cast<size_t>(cx + 1)] * height_scale;
        const float h01 = heights[row1 + static_cast<size_t>(cx)] * height_scale;
        const float h11 = heights[row1 + static_cast<size_t>(cx + 1)] * height_scale;
        const float x0 = static_cast<float>(cx) * cellX;
        const float x1 = static_cast<float>(cx + 1) * cellX;
        const float z0 = static_cast<float>(cz) * cellZ;
        const float z1 = static_cast<float>(cz + 1) * cellZ;
        const Vec3 p00{x0, h00, z0};
        const Vec3 p10{x1, h10, z0};
        const Vec3 p01{x0, h01, z1};
        const Vec3 p11{x1, h11, z1};
        // Alternating diagonal matching CTerrain::CollectTriangles (FUN_100324b0:35589-35635)
        if (((cx ^ cz) & 1) == 0) {
            testTri(p00, p01, p11);
            testTri(p00, p11, p10);
        } else {
            testTri(p00, p01, p10);
            testTri(p10, p01, p11);
        }
    };

    // 2D grid DDA traversal (Amanatides & Woo) in XZ over clipped segment [tMin, tMax]
    const float sx = start.x + delta.x * tMin;
    const float sz = start.z + delta.z * tMin;
    const float ex = start.x + delta.x * tMax;
    const float ez = start.z + delta.z * tMax;

    int32_t cx = std::clamp(static_cast<int32_t>(std::floor(sx / cellX)), 0, maxCx);
    int32_t cz = std::clamp(static_cast<int32_t>(std::floor(sz / cellZ)), 0, maxCz);
    const int32_t endCx = std::clamp(static_cast<int32_t>(std::floor(ex / cellX)), 0, maxCx);
    const int32_t endCz = std::clamp(static_cast<int32_t>(std::floor(ez / cellZ)), 0, maxCz);

    const int32_t stepX = (delta.x > 1e-8f) ? 1 : ((delta.x < -1e-8f) ? -1 : 0);
    const int32_t stepZ = (delta.z > 1e-8f) ? 1 : ((delta.z < -1e-8f) ? -1 : 0);

    const float tDeltaX = (stepX != 0) ? std::fabs(cellX / delta.x) : 1e30f;
    const float tDeltaZ = (stepZ != 0) ? std::fabs(cellZ / delta.z) : 1e30f;

    float tNextX = 1e30f;
    if (stepX > 0) {
        tNextX = (static_cast<float>(cx + 1) * cellX - start.x) / delta.x;
    } else if (stepX < 0) {
        tNextX = (static_cast<float>(cx) * cellX - start.x) / delta.x;
    }
    float tNextZ = 1e30f;
    if (stepZ > 0) {
        tNextZ = (static_cast<float>(cz + 1) * cellZ - start.z) / delta.z;
    } else if (stepZ < 0) {
        tNextZ = (static_cast<float>(cz) * cellZ - start.z) / delta.z;
    }

    const int32_t maxSteps = static_cast<int32_t>(width + height) + 4;
    for (int32_t step = 0; step < maxSteps; ++step) {
        testCell(cx, cz);
        if (hitAny && bestT <= std::min(tNextX, tNextZ) + 1e-5f) {
            break;
        }
        if (cx == endCx && cz == endCz) {
            break;
        }
        if (tNextX < tNextZ) {
            if (tNextX > tMax + 1e-5f) break;
            cx += stepX;
            tNextX += tDeltaX;
        } else {
            if (tNextZ > tMax + 1e-5f) break;
            cz += stepZ;
            tNextZ += tDeltaZ;
        }
        if (cx < 0 || cx > maxCx || cz < 0 || cz > maxCz) {
            break;
        }
    }

    if (hitAny) {
        outT = std::clamp(bestT, 0.0f, 1.0f);
        outHitPoint = Vec3Add(start, Vec3Scale(delta, outT));
        outNormal = bestNormal;
        return true;
    }
    return false;
}

void RuntimeTerrainSampler::ClampToBounds(float& worldX, float& worldZ, float margin) const {
    const float maxMarginX = std::min(margin, size_x * 0.25f);
    const float maxMarginZ = std::min(margin, size_z * 0.25f);
    worldX = std::clamp(worldX, maxMarginX, size_x - maxMarginX);
    worldZ = std::clamp(worldZ, maxMarginZ, size_z - maxMarginZ);
}

} // namespace chrome::scene
