#pragma once

#include "level/heightmap_loader.h"
#include "level/level_map_loader.h"

#include <cstdint>
#include <string>
#include <vector>

namespace chrome::scene {

struct RuntimeCollisionWorld;

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// x64 counterpart of CCamera (Camera.java, FUN_10090df0 / FUN_10203290)
struct RuntimeCamera {
    // Column-major 4x4 world matrix matching Chrome's memory layout:
    // [0..3] = Right, [4..7] = Up, [8..11] = Forward (+Z behind camera; camera looks along -Forward), [12..15] = Pos
    float world_matrix[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    float clip_near = 8.0f;      // CameraPlayer.java:128 (0.08 m)
    float clip_far = 100000.0f;  // Chrome units (1000 m)
    float fov_deg = 60.0f;       // [0.1, 175.0]
    float base_fov = 60.0f;
    float far_zoom = 1.0f;
    float lod_zoom = 1.0f;
    float aspect = 16.0f / 9.0f;
    Vec3 vol_position{};

    // Camera.java native methods
    void FromForwardUpPos(const Vec3& forward, const Vec3& up, const Vec3& pos);
    void LookAt(const Vec3& eye, const Vec3& target, const Vec3& up = {0.0f, 1.0f, 0.0f});

    void SetPosition(const Vec3& pos);
    Vec3 GetPosition() const;
    Vec3 GetRightVector() const;
    Vec3 GetUpVector() const;
    Vec3 GetForwardVector() const;

    void SetClipNear(float nearPlane);
    float GetClipNear() const { return clip_near; }
    void SetClipFar(float farPlane);
    float GetClipFar() const { return clip_far; }

    void SetFOV(float fovDegrees);
    float GetFOV() const { return fov_deg; }
    void SetFarZoom(float zoom) { far_zoom = zoom; }
    void SetBaseFOV(float baseFovDegrees) { base_fov = baseFovDegrees; }

    // Rotates camera basis around camera-local axis (x, y, z) by angleDeg degrees
    void Rotate(float angleDeg, float axisX, float axisY, float axisZ);

    // Projects a 3D world point to 2D screen coordinates, clamped to the view frustum
    Vec3 PointToScreenClampToFrustum(const Vec3& worldPt, float screenWidth, float screenHeight) const;

    // Matrix builders for Vulkan (column-major, RH_ZO with Y-flip)
    void ComputeViewMatrix(float outView[16]) const;
    void ComputeProjectionMatrix(float outProj[16]) const;
    void ComputeViewProjectionMatrix(float outViewProj[16]) const;
};

// Bilinear height sampler matching BuildTerrainGeometry world coordinates
struct RuntimeTerrainSampler {
    uint32_t width = 0;
    uint32_t height = 0;
    float size_x = 70000.0f;
    float size_y = 10000.0f;
    float size_z = 70000.0f;
    float height_scale = 1.0f;
    std::vector<float> heights;

    bool Initialize(const level::RuntimeHeightMap& hm, const level::RuntimeTerrainDescriptor& desc);
    bool IsValid() const { return width >= 2 && height >= 2 && heights.size() == static_cast<size_t>(width) * height; }
    float SampleHeight(float worldX, float worldZ) const;
    Vec3 SampleNormal(float worldX, float worldZ, float sampleStep = 25.0f) const;
    bool TraceTerrain(const Vec3& start,
                      const Vec3& end,
                      Vec3& outHitPoint,
                      Vec3& outNormal,
                      float& outT) const;
    void ClampToBounds(float& worldX, float& worldZ, float margin = 200.0f) const;
};

// Math helpers
Vec3 Vec3Add(const Vec3& a, const Vec3& b);
Vec3 Vec3Sub(const Vec3& a, const Vec3& b);
Vec3 Vec3Scale(const Vec3& v, float s);
float Vec3Dot(const Vec3& a, const Vec3& b);
Vec3 Vec3Cross(const Vec3& a, const Vec3& b);
float Vec3Length(const Vec3& v);
Vec3 Vec3Normalize(const Vec3& v, const Vec3& fallback = {0.0f, 1.0f, 0.0f});
void Mat4Multiply(const float a[16], const float b[16], float out[16]);

} // namespace chrome::scene
