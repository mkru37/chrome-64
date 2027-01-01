#include "level/mesh_3da_loader.h"

#include "core/diagnostics.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace chrome::level {

namespace {

bool CheckRange(size_t fileSize, uint64_t offset, uint64_t byteSize) {
    if (offset > fileSize) return false;
    if (byteSize > fileSize - offset) return false;
    return true;
}

std::string ReadFixedString(const char* src, size_t maxLen) {
    size_t len = 0;
    while (len < maxLen && src[len] != '\0') {
        ++len;
    }
    return std::string(src, len);
}

template <typename T>
bool ReadStream(const uint8_t* data,
                size_t fileSize,
                uint32_t offset,
                size_t elementCount,
                std::vector<T>& outVec,
                const char* streamName,
                std::string& outError) {
    if (offset == 0 || elementCount == 0) {
        return true;
    }
    const uint64_t byteSize = static_cast<uint64_t>(elementCount) * sizeof(T);
    if (!CheckRange(fileSize, offset, byteSize)) {
        outError = std::string("3DA stream '") + streamName + "' out of bounds (offset=" +
                   std::to_string(offset) + ", bytes=" + std::to_string(byteSize) +
                   ", fileSize=" + std::to_string(fileSize) + ")";
        return false;
    }
    outVec.resize(elementCount);
    std::memcpy(outVec.data(), data + offset, static_cast<size_t>(byteSize));
    return true;
}

bool ReadVec3Track(const uint8_t* data,
                   size_t fileSize,
                   uint32_t trackOffset,
                   std::vector<Runtime3daKeyframeVec3>& outKeys) {
    outKeys.clear();
    if (trackOffset == 0 || !CheckRange(fileSize, trackOffset, sizeof(Disk3daTrackHeader))) {
        return false;
    }
    Disk3daTrackHeader th{};
    std::memcpy(&th, data + trackOffset, sizeof(Disk3daTrackHeader));
    if (th.key_count == 0 || th.data_offset == 0 || th.key_count > 65536u) {
        return false;
    }

    size_t stride = 0;
    if (th.track_type == 3u) {
        stride = sizeof(Disk3daKeyLinearVec3);
    } else if (th.track_type == 2u) {
        stride = sizeof(Disk3daKeyBezierVec3);
    } else if (th.track_type == 1u) {
        stride = sizeof(Disk3daKeyTcbVec3);
    } else {
        return false;
    }

    const uint64_t totalBytes = static_cast<uint64_t>(th.key_count) * stride;
    if (!CheckRange(fileSize, th.data_offset, totalBytes)) {
        return false;
    }

    outKeys.reserve(th.key_count);
    for (uint32_t i = 0; i < th.key_count; ++i) {
        const uint8_t* ptr = data + th.data_offset + static_cast<size_t>(i) * stride;
        Runtime3daKeyframeVec3 kf{};
        if (th.track_type == 3u) {
            Disk3daKeyLinearVec3 dk{};
            std::memcpy(&dk, ptr, sizeof(dk));
            kf.frame = static_cast<float>(dk.frame);
            std::memcpy(kf.value, dk.value, sizeof(kf.value));
        } else if (th.track_type == 2u) {
            Disk3daKeyBezierVec3 dk{};
            std::memcpy(&dk, ptr, sizeof(dk));
            kf.frame = static_cast<float>(dk.frame);
            std::memcpy(kf.value, dk.value, sizeof(kf.value));
        } else {
            Disk3daKeyTcbVec3 dk{};
            std::memcpy(&dk, ptr, sizeof(dk));
            kf.frame = static_cast<float>(dk.frame);
            std::memcpy(kf.value, dk.value, sizeof(kf.value));
        }
        if (!std::isfinite(kf.value[0]) || !std::isfinite(kf.value[1]) || !std::isfinite(kf.value[2])) {
            continue;
        }
        outKeys.push_back(kf);
    }
    return !outKeys.empty();
}

struct KeyFloat1 {
    float frame = 0.0f;
    float value = 0.0f;
};

bool ReadFloat1Track(const uint8_t* data,
                     size_t fileSize,
                     uint32_t trackOffset,
                     std::vector<KeyFloat1>& outKeys) {
    outKeys.clear();
    if (trackOffset == 0 || !CheckRange(fileSize, trackOffset, sizeof(Disk3daTrackHeader))) {
        return false;
    }
    Disk3daTrackHeader th{};
    std::memcpy(&th, data + trackOffset, sizeof(Disk3daTrackHeader));
    if (th.key_count == 0 || th.data_offset == 0 || th.key_count > 65536u) {
        return false;
    }
    size_t stride = 0;
    if (th.track_type == 3u) stride = sizeof(Disk3daKeyLinearFloat);
    else if (th.track_type == 2u) stride = sizeof(Disk3daKeyBezierFloat);
    else if (th.track_type == 1u) stride = sizeof(Disk3daKeyTcbFloat);
    else return false;

    if (!CheckRange(fileSize, th.data_offset, static_cast<uint64_t>(th.key_count) * stride)) {
        return false;
    }
    outKeys.reserve(th.key_count);
    for (uint32_t i = 0; i < th.key_count; ++i) {
        const uint8_t* ptr = data + th.data_offset + static_cast<size_t>(i) * stride;
        KeyFloat1 kf{};
        if (th.track_type == 3u) {
            Disk3daKeyLinearFloat dk{};
            std::memcpy(&dk, ptr, sizeof(dk));
            kf.frame = static_cast<float>(dk.frame);
            kf.value = dk.value;
        } else if (th.track_type == 2u) {
            Disk3daKeyBezierFloat dk{};
            std::memcpy(&dk, ptr, sizeof(dk));
            kf.frame = static_cast<float>(dk.frame);
            kf.value = dk.value;
        } else {
            Disk3daKeyTcbFloat dk{};
            std::memcpy(&dk, ptr, sizeof(dk));
            kf.frame = static_cast<float>(dk.frame);
            kf.value = dk.value;
        }
        if (std::isfinite(kf.value)) {
            outKeys.push_back(kf);
        }
    }
    return !outKeys.empty();
}

float SampleFloat1Track(const std::vector<KeyFloat1>& keys, float frame) {
    if (keys.empty()) return 0.0f;
    if (keys.size() == 1 || frame <= keys.front().frame) return keys.front().value;
    if (frame >= keys.back().frame) return keys.back().value;
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
        if (frame >= keys[i].frame && frame <= keys[i + 1].frame) {
            const float span = keys[i + 1].frame - keys[i].frame;
            const float t = (span > 1e-5f) ? std::clamp((frame - keys[i].frame) / span, 0.0f, 1.0f) : 0.0f;
            return keys[i].value + (keys[i + 1].value - keys[i].value) * t;
        }
    }
    return keys.back().value;
}

// SRC: ChromeEngine2.c:283050 (FUN_10212490 Quat::operator*)
void MulQuat(const float a[4], const float b[4], float out[4]) {
    const float ax = a[0], ay = a[1], az = a[2], aw = a[3];
    const float bx = b[0], by = b[1], bz = b[2], bw = b[3];
    out[0] = aw * bx + ax * bw + ay * bz - az * by;
    out[1] = aw * by - ax * bz + ay * bw + az * bx;
    out[2] = aw * bz + ax * by - ay * bx + az * bw;
    out[3] = aw * bw - ax * bx - ay * by - az * bz;
}

// SRC: ChromeEngine2.dll:0x1020FDF0 (Euler track Evaluate, vtable 0x102A5218 / PTR_LAB_102a9238 in ChromeEngine2.c:276492),
//      ChromeEngine2.c:273358-273405 (FUN_10204610 QuatFromAxisZ, FUN_10204640 QuatFromAxisY, FUN_10204670 QuatFromAxisX)
// 3ds Max Z-up Euler axis mapping into Chrome Y-up quaternion space:
//   axis 0 (Max X) -> QuatFromAxisX(-angle) (0x1020FE7E: fchs -> 0x10201550)
//   axis 1 (Max Y) -> QuatFromAxisZ(+angle) (0x1020FE68: +val -> 0x102014F0)
//   axis 2 (Max Z) -> QuatFromAxisY(-angle) (0x1020FE4D: fchs -> 0x10201520)
void EulerAxisAngleToQuat(uint32_t axis, float angleRad, float out[4]) {
    if (axis == 0u) {
        const float half = -angleRad * 0.5f;
        out[0] = std::sin(half);
        out[1] = 0.0f;
        out[2] = 0.0f;
        out[3] = std::cos(half);
    } else if (axis == 1u) {
        const float half = angleRad * 0.5f;
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = std::sin(half);
        out[3] = std::cos(half);
    } else if (axis == 2u) {
        const float half = -angleRad * 0.5f;
        out[0] = 0.0f;
        out[1] = std::sin(half);
        out[2] = 0.0f;
        out[3] = std::cos(half);
    } else {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 0.0f;
        out[3] = 1.0f;
    }
}

bool ReadQuatTrack(const uint8_t* data,
                   size_t fileSize,
                   uint32_t trackOffset,
                   std::vector<Runtime3daKeyframeQuat>& outKeys) {
    outKeys.clear();
    if (trackOffset == 0 || !CheckRange(fileSize, trackOffset, sizeof(Disk3daTrackHeader))) {
        return false;
    }
    Disk3daTrackHeader th{};
    std::memcpy(&th, data + trackOffset, sizeof(Disk3daTrackHeader));
    if (th.track_type == 4u) {
        if (!CheckRange(fileSize, trackOffset, sizeof(Disk3daEulerRotTrack))) {
            return false;
        }
        Disk3daEulerRotTrack et{};
        std::memcpy(&et, data + trackOffset, sizeof(Disk3daEulerRotTrack));
        std::vector<KeyFloat1> axisKeys[3];
        std::vector<float> sampleFrames;
        for (int a = 0; a < 3; ++a) {
            if (ReadFloat1Track(data, fileSize, et.sub_track_offset[a], axisKeys[a])) {
                for (const auto& k : axisKeys[a]) {
                    sampleFrames.push_back(k.frame);
                }
            }
        }
        if (sampleFrames.empty()) {
            return false;
        }
        std::sort(sampleFrames.begin(), sampleFrames.end());
        sampleFrames.erase(std::unique(sampleFrames.begin(), sampleFrames.end(),
                                       [](float a, float b) { return std::fabs(a - b) < 1e-3f; }),
                           sampleFrames.end());
        if (sampleFrames.size() >= 2) {
            const float fStart = sampleFrames.front();
            const float fEnd = sampleFrames.back();
            const int steps = std::clamp(static_cast<int>(std::ceil(fEnd - fStart)), 2, 120);
            sampleFrames.clear();
            for (int s = 0; s <= steps; ++s) {
                sampleFrames.push_back(fStart + (fEnd - fStart) * (static_cast<float>(s) / static_cast<float>(steps)));
            }
        }
        outKeys.reserve(sampleFrames.size());
        // SRC: ChromeEngine2.dll:0x1020FE1E-0x10210085 (sub[0..2] paired with axis_order[0..2], composed as (q0 * q1) * q2)
        for (float f : sampleFrames) {
            float qTotal[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            for (int step = 0; step < 3; ++step) {
                const uint32_t ax = et.axis_order[step];
                const float ang = SampleFloat1Track(axisKeys[step], f);
                float qAxis[4];
                EulerAxisAngleToQuat(ax, ang, qAxis);
                float qNext[4];
                MulQuat(qTotal, qAxis, qNext);
                std::memcpy(qTotal, qNext, sizeof(qTotal));
            }
            const float lenSq = qTotal[0] * qTotal[0] + qTotal[1] * qTotal[1] +
                                qTotal[2] * qTotal[2] + qTotal[3] * qTotal[3];
            if (lenSq > 1e-12f) {
                const float invLen = 1.0f / std::sqrt(lenSq);
                for (int c = 0; c < 4; ++c) qTotal[c] *= invLen;
            }
            Runtime3daKeyframeQuat kf{};
            kf.frame = f;
            std::memcpy(kf.quat, qTotal, sizeof(kf.quat));
            outKeys.push_back(kf);
        }
        return !outKeys.empty();
    }

    if (th.key_count == 0 || th.data_offset == 0 || th.key_count > 65536u) {
        return false;
    }

    size_t stride = 0;
    if (th.track_type == 3u || th.track_type == 2u) {
        stride = sizeof(Disk3daKeyQuat4);
    } else if (th.track_type == 1u) {
        stride = sizeof(Disk3daKeyTcbQuat4);
    } else {
        return false;
    }

    const uint64_t totalBytes = static_cast<uint64_t>(th.key_count) * stride;
    if (!CheckRange(fileSize, th.data_offset, totalBytes)) {
        return false;
    }

    outKeys.reserve(th.key_count);
    for (uint32_t i = 0; i < th.key_count; ++i) {
        const uint8_t* ptr = data + th.data_offset + static_cast<size_t>(i) * stride;
        Runtime3daKeyframeQuat kf{};
        if (th.track_type == 3u || th.track_type == 2u) {
            Disk3daKeyQuat4 dk{};
            std::memcpy(&dk, ptr, sizeof(dk));
            kf.frame = static_cast<float>(dk.frame);
            std::memcpy(kf.quat, dk.quat, sizeof(kf.quat));
        } else {
            Disk3daKeyTcbQuat4 dk{};
            std::memcpy(&dk, ptr, sizeof(dk));
            kf.frame = static_cast<float>(dk.frame);
            std::memcpy(kf.quat, dk.quat, sizeof(kf.quat));
        }
        if (!std::isfinite(kf.quat[0]) || !std::isfinite(kf.quat[1]) ||
            !std::isfinite(kf.quat[2]) || !std::isfinite(kf.quat[3])) {
            continue;
        }
        const float lenSq = kf.quat[0] * kf.quat[0] + kf.quat[1] * kf.quat[1] +
                            kf.quat[2] * kf.quat[2] + kf.quat[3] * kf.quat[3];
        if (lenSq > 1e-12f) {
            const float invLen = 1.0f / std::sqrt(lenSq);
            for (int c = 0; c < 4; ++c) {
                kf.quat[c] *= invLen;
            }
        } else {
            kf.quat[0] = 0.0f; kf.quat[1] = 0.0f; kf.quat[2] = 0.0f; kf.quat[3] = 1.0f;
        }
        outKeys.push_back(kf);
    }
    return !outKeys.empty();
}

void SampleVec3Track(const std::vector<Runtime3daKeyframeVec3>& keys,
                     float frame,
                     const float defaultVal[3],
                     float outVal[3]) {
    if (keys.empty()) {
        std::memcpy(outVal, defaultVal, sizeof(float) * 3);
        return;
    }
    if (keys.size() == 1 || frame <= keys.front().frame) {
        std::memcpy(outVal, keys.front().value, sizeof(float) * 3);
        return;
    }
    if (frame >= keys.back().frame) {
        std::memcpy(outVal, keys.back().value, sizeof(float) * 3);
        return;
    }
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
        const auto& k0 = keys[i];
        const auto& k1 = keys[i + 1];
        if (frame >= k0.frame && frame <= k1.frame) {
            const float span = k1.frame - k0.frame;
            const float t = (span > 1e-5f) ? std::clamp((frame - k0.frame) / span, 0.0f, 1.0f) : 0.0f;
            for (int c = 0; c < 3; ++c) {
                outVal[c] = k0.value[c] + (k1.value[c] - k0.value[c]) * t;
            }
            return;
        }
    }
    std::memcpy(outVal, keys.back().value, sizeof(float) * 3);
}

void SampleQuatTrack(const std::vector<Runtime3daKeyframeQuat>& keys,
                     float frame,
                     float outQuat[4]) {
    if (keys.empty()) {
        outQuat[0] = 0.0f; outQuat[1] = 0.0f; outQuat[2] = 0.0f; outQuat[3] = 1.0f;
        return;
    }
    if (keys.size() == 1 || frame <= keys.front().frame) {
        std::memcpy(outQuat, keys.front().quat, sizeof(float) * 4);
        return;
    }
    if (frame >= keys.back().frame) {
        std::memcpy(outQuat, keys.back().quat, sizeof(float) * 4);
        return;
    }
    for (size_t i = 0; i + 1 < keys.size(); ++i) {
        const auto& k0 = keys[i];
        const auto& k1 = keys[i + 1];
        if (frame >= k0.frame && frame <= k1.frame) {
            const float span = k1.frame - k0.frame;
            const float t = (span > 1e-5f) ? std::clamp((frame - k0.frame) / span, 0.0f, 1.0f) : 0.0f;
            float q0[4] = {k0.quat[0], k0.quat[1], k0.quat[2], k0.quat[3]};
            float q1[4] = {k1.quat[0], k1.quat[1], k1.quat[2], k1.quat[3]};
            float dot = q0[0] * q1[0] + q0[1] * q1[1] + q0[2] * q1[2] + q0[3] * q1[3];
            if (dot < 0.0f) {
                dot = -dot;
                for (int c = 0; c < 4; ++c) q1[c] = -q1[c];
            }
            float w0 = 1.0f - t;
            float w1 = t;
            if (dot < 0.9995f) {
                const float theta = std::acos(std::clamp(dot, -1.0f, 1.0f));
                const float sinTheta = std::sin(theta);
                if (sinTheta > 1e-5f) {
                    w0 = std::sin((1.0f - t) * theta) / sinTheta;
                    w1 = std::sin(t * theta) / sinTheta;
                }
            }
            float lenSq = 0.0f;
            for (int c = 0; c < 4; ++c) {
                outQuat[c] = w0 * q0[c] + w1 * q1[c];
                lenSq += outQuat[c] * outQuat[c];
            }
            if (lenSq > 1e-12f) {
                const float invLen = 1.0f / std::sqrt(lenSq);
                for (int c = 0; c < 4; ++c) outQuat[c] *= invLen;
            } else {
                outQuat[0] = 0.0f; outQuat[1] = 0.0f; outQuat[2] = 0.0f; outQuat[3] = 1.0f;
            }
            return;
        }
    }
    std::memcpy(outQuat, keys.back().quat, sizeof(float) * 4);
}

void QuatToMat4(const float q[4], float outM[16]) {
    // Matches FUN_10204780 (ChromeEngine2.c:273448)
    const float x = q[0];
    const float y = q[1];
    const float z = q[2];
    const float w = q[3];
    const float xw = x * w;
    const float yw = y * w;
    const float zw = z * w;
    const float xx = x * x;
    const float xy = x * y;
    const float xz = x * z;
    const float yy = y * y;
    const float yz = y * z;
    const float zz = z * z;

    outM[0]  = 1.0f - 2.0f * (yy + zz);
    outM[1]  = 2.0f * (xy - zw);
    outM[2]  = 2.0f * (xz + yw);
    outM[3]  = 0.0f;

    outM[4]  = 2.0f * (xy + zw);
    outM[5]  = 1.0f - 2.0f * (xx + zz);
    outM[6]  = 2.0f * (yz - xw);
    outM[7]  = 0.0f;

    outM[8]  = 2.0f * (xz - yw);
    outM[9]  = 2.0f * (yz + xw);
    outM[10] = 1.0f - 2.0f * (xx + yy);
    outM[11] = 0.0f;

    outM[12] = 0.0f;
    outM[13] = 0.0f;
    outM[14] = 0.0f;
    outM[15] = 1.0f;
}

void MulMat4(const float a[16], const float b[16], float out[16]) {
    // Column-major C = A * B (translation at [12..14], matches GLSL mat4 * vec4)
    float r[16];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            r[col * 4 + row] =
                a[0 * 4 + row] * b[col * 4 + 0] +
                a[1 * 4 + row] * b[col * 4 + 1] +
                a[2 * 4 + row] * b[col * 4 + 2] +
                a[3 * 4 + row] * b[col * 4 + 3];
        }
    }
    std::memcpy(out, r, sizeof(r));
}

bool IsNearIdentity(const float m[16]) {
    static constexpr float kIdent[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    for (int i = 0; i < 16; ++i) {
        if (std::fabs(m[i] - kIdent[i]) > 1e-4f) {
            return false;
        }
    }
    return true;
}

bool ParseCollisionOctreeNode(const uint8_t* blockData,
                              size_t blockSize,
                              uint32_t nodeOffset,
                              size_t materialCount,
                              int depth,
                              std::unordered_set<uint32_t>& visitedNodes,
                              Runtime3daCollisionOctree& outOctree,
                              int32_t& outNodeIndex,
                              std::string& outError) {
    if (depth > 64) {
        outError = "3DA collision octree exceeded max depth (64)";
        return false;
    }
    if (!visitedNodes.insert(nodeOffset).second) {
        outError = "3DA collision octree cycle detected at offset " + std::to_string(nodeOffset);
        return false;
    }
    if (!CheckRange(blockSize, nodeOffset, sizeof(Disk3daCollisionOctreeNode))) {
        outError = "3DA collision octree node out of bounds (offset=" + std::to_string(nodeOffset) +
                   ", blockSize=" + std::to_string(blockSize) + ")";
        return false;
    }

    Disk3daCollisionOctreeNode dnode{};
    std::memcpy(&dnode, blockData + nodeOffset, sizeof(Disk3daCollisionOctreeNode));

    const int32_t myIdx = static_cast<int32_t>(outOctree.nodes.size());
    Runtime3daCollisionOctreeNode rnode{};
    std::memcpy(rnode.center, dnode.center, sizeof(rnode.center));
    std::memcpy(rnode.half_extents, dnode.half_extents, sizeof(rnode.half_extents));
    rnode.tri_offset = static_cast<uint32_t>(outOctree.triangles.size());
    rnode.tri_count = dnode.tri_count;

    if (dnode.tri_count > 0) {
        const uint64_t triBytes = static_cast<uint64_t>(dnode.tri_count) * sizeof(Disk3daCollisionTriangle);
        if (dnode.triangles_offset == 0 || !CheckRange(blockSize, dnode.triangles_offset, triBytes)) {
            outError = "3DA collision triangles out of bounds (offset=" + std::to_string(dnode.triangles_offset) +
                       ", count=" + std::to_string(dnode.tri_count) + ", blockSize=" + std::to_string(blockSize) + ")";
            return false;
        }
        outOctree.triangles.reserve(outOctree.triangles.size() + dnode.tri_count);
        for (uint32_t i = 0; i < dnode.tri_count; ++i) {
            Disk3daCollisionTriangle dtri{};
            std::memcpy(&dtri,
                        blockData + dnode.triangles_offset + static_cast<size_t>(i) * sizeof(Disk3daCollisionTriangle),
                        sizeof(Disk3daCollisionTriangle));
            if (dtri.material_index != 0xFFFFu && dtri.material_index >= materialCount) {
                outError = "3DA collision triangle material_index out of bounds (" +
                           std::to_string(dtri.material_index) + " >= " + std::to_string(materialCount) + ")";
                return false;
            }
            Runtime3daCollisionTriangle rtri{};
            std::memcpy(rtri.v0, dtri.v0, sizeof(rtri.v0));
            std::memcpy(rtri.edge1, dtri.edge1, sizeof(rtri.edge1));
            std::memcpy(rtri.edge2, dtri.edge2, sizeof(rtri.edge2));
            rtri.material_flags = dtri.material_flags;
            rtri.material_index = dtri.material_index;
            outOctree.triangles.push_back(rtri);
        }
    }

    outOctree.nodes.push_back(rnode);

    for (int child = 0; child < 8; ++child) {
        if (dnode.children_offsets[child] != 0) {
            int32_t childIdx = -1;
            if (!ParseCollisionOctreeNode(blockData,
                                          blockSize,
                                          dnode.children_offsets[child],
                                          materialCount,
                                          depth + 1,
                                          visitedNodes,
                                          outOctree,
                                          childIdx,
                                          outError)) {
                return false;
            }
            outOctree.nodes[static_cast<size_t>(myIdx)].children[child] = childIdx;
        }
    }

    outNodeIndex = myIdx;
    return true;
}

bool ParseCollisionBlock(const uint8_t* blockData,
                         size_t blockSize,
                         size_t materialCount,
                         Runtime3daCollisionData& outCollision,
                         std::string& outError) {
    outCollision = {};
    if (!CheckRange(blockSize, 0, sizeof(Disk3daCollisionHeader))) {
        outError = "3DA collision block too small for Disk3daCollisionHeader";
        return false;
    }

    Disk3daCollisionHeader chdr{};
    std::memcpy(&chdr, blockData, sizeof(Disk3daCollisionHeader));

    if (chdr.octree_0_offset != 0) {
        std::unordered_set<uint32_t> visited;
        int32_t rootIdx = -1;
        if (!ParseCollisionOctreeNode(blockData,
                                      blockSize,
                                      chdr.octree_0_offset,
                                      materialCount,
                                      0,
                                      visited,
                                      outCollision.full_octree,
                                      rootIdx,
                                      outError)) {
            return false;
        }
    }

    if (chdr.octree_1_offset != 0) {
        std::unordered_set<uint32_t> visited;
        int32_t rootIdx = -1;
        if (!ParseCollisionOctreeNode(blockData,
                                      blockSize,
                                      chdr.octree_1_offset,
                                      materialCount,
                                      0,
                                      visited,
                                      outCollision.hull_octree,
                                      rootIdx,
                                      outError)) {
            return false;
        }
    }

    if (chdr.meshes_offset != 0 && chdr.mesh_count > 0) {
        outCollision.anim_meshes.reserve(chdr.mesh_count);
        std::unordered_set<uint32_t> visitedMeshes;
        uint32_t meshOffset = chdr.meshes_offset;
        for (uint32_t m = 0; m < chdr.mesh_count; ++m) {
            if (meshOffset == 0 || !visitedMeshes.insert(meshOffset).second ||
                !CheckRange(blockSize, meshOffset, sizeof(Disk3daCollisionMesh))) {
                outError = "3DA collision anim_mesh[" + std::to_string(m) + "] offset invalid/out of bounds";
                return false;
            }
            Disk3daCollisionMesh dmesh{};
            std::memcpy(&dmesh, blockData + meshOffset, sizeof(Disk3daCollisionMesh));

            Runtime3daCollisionAnimMesh rmesh{};
            rmesh.element_index = dmesh.element_index;

            if (!ReadStream(blockData, blockSize, dmesh.vertices_offset,
                            static_cast<size_t>(dmesh.vertex_count) * 3, rmesh.vertices, "col_vertices", outError)) {
                return false;
            }
            if (!ReadStream(blockData, blockSize, dmesh.indices_offset,
                            static_cast<size_t>(dmesh.face_count) * 3, rmesh.indices, "col_indices", outError)) {
                return false;
            }
            if (!ReadStream(blockData, blockSize, dmesh.mat_indices_offset,
                            static_cast<size_t>(dmesh.face_count), rmesh.mat_indices, "col_mat_indices", outError)) {
                return false;
            }
            if (!ReadStream(blockData, blockSize, dmesh.mat_flags_offset,
                            static_cast<size_t>(dmesh.face_count), rmesh.mat_flags, "col_mat_flags", outError)) {
                return false;
            }

            for (uint16_t matIdx : rmesh.mat_indices) {
                if (matIdx != 0xFFFFu && matIdx >= materialCount) {
                    outError = "3DA collision anim_mesh material_index out of bounds";
                    return false;
                }
            }

            outCollision.anim_meshes.push_back(std::move(rmesh));
            meshOffset = dmesh.next_mesh_offset;
        }
    }

    return true;
}

bool IsSecondaryLodElementName(const std::string& name) {
    if (name.size() < 2) return false;
    const size_t us = name.rfind('_');
    if (us == std::string::npos || us + 1 >= name.size()) return false;
    const char d = name[us + 1];
    return (us + 2 == name.size()) && (d >= '1' && d <= '9');
}

void TransformPointMat4(const float m[16], const float p[3], float out[3]) {
    out[0] = m[0] * p[0] + m[4] * p[1] + m[8]  * p[2] + m[12];
    out[1] = m[1] * p[0] + m[5] * p[1] + m[9]  * p[2] + m[13];
    out[2] = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14];
}

} // namespace

bool Load3daMemory(const uint8_t* data, size_t size, Runtime3daMesh& outMesh, std::string& outError) {
    outMesh = {};
    if (!data || size < sizeof(Disk3daHeader)) {
        outError = "3DA buffer too small for Disk3daHeader";
        return false;
    }

    Disk3daHeader hdr{};
    std::memcpy(&hdr, data, sizeof(Disk3daHeader));

    if (std::memcmp(hdr.magic, "3DA_", 4) != 0) {
        outError = "Invalid 3DA magic (expected '3DA_')";
        return false;
    }

    outMesh.version = hdr.version;
    outMesh.frame_count = hdr.frame_count > 0 ? hdr.frame_count : 1;
    outMesh.has_collision = (hdr.has_collision != 0);
    outMesh.collision_offset = hdr.collision_offset;

    if (outMesh.has_collision && outMesh.collision_offset != 0) {
        if (outMesh.collision_offset >= size) {
            outError = "3DA collision_offset out of bounds";
            return false;
        }
    }

    // Parse material table
    if (hdr.material_count > 0) {
        if (hdr.materials_offset == 0) {
            outError = "3DA material_count > 0 but materials_offset == 0";
            return false;
        }
        const uint64_t matBytes = static_cast<uint64_t>(hdr.material_count) * sizeof(Disk3daMaterial);
        if (!CheckRange(size, hdr.materials_offset, matBytes)) {
            outError = "3DA material table out of bounds";
            return false;
        }
        outMesh.materials.reserve(hdr.material_count);
        for (uint32_t i = 0; i < hdr.material_count; ++i) {
            Disk3daMaterial dmat{};
            std::memcpy(&dmat, data + hdr.materials_offset + i * sizeof(Disk3daMaterial), sizeof(Disk3daMaterial));
            outMesh.materials.push_back(ReadFixedString(dmat.name, sizeof(dmat.name)));
        }
    }

    // Walk element linked list without modifying input buffer
    outMesh.elements.reserve(hdr.element_count);
    uint32_t elemOffset = hdr.first_element_offset;
    for (uint32_t elemIdx = 0; elemIdx < hdr.element_count; ++elemIdx) {
        if (elemOffset == 0 || !CheckRange(size, elemOffset, sizeof(Disk3daElement))) {
            outError = "3DA element[" + std::to_string(elemIdx) + "] offset out of bounds (" + std::to_string(elemOffset) + ")";
            return false;
        }

        Disk3daElement del{};
        std::memcpy(&del, data + elemOffset, sizeof(Disk3daElement));

        Runtime3daElement rel{};
        rel.type = del.type;
        rel.name = ReadFixedString(del.name, sizeof(del.name));
        std::memcpy(rel.bbox_min, del.bbox_min, sizeof(rel.bbox_min));
        std::memcpy(rel.bbox_max, del.bbox_max, sizeof(rel.bbox_max));
        rel.parent_index = (del.parent_index == 0xFFFFu) ? -1 : static_cast<int32_t>(del.parent_index);
        std::memcpy(rel.local_matrix, del.local_or_inv_matrix, sizeof(rel.local_matrix));

        if (del.pos_track_offset != 0 || del.rot_track_offset != 0 || del.scale_track_offset != 0) {
            rel.has_animation_tracks = true;

            const bool hasPos = ReadVec3Track(data, size, del.pos_track_offset, rel.anim_tracks.pos_keys);
            const bool hasRot = ReadQuatTrack(data, size, del.rot_track_offset, rel.anim_tracks.rot_keys);
            const bool hasScl = ReadVec3Track(data, size, del.scale_track_offset, rel.anim_tracks.scale_keys);

            float pos[3] = {0.0f, 0.0f, 0.0f};
            float rot[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            float scl[3] = {1.0f, 1.0f, 1.0f};
            if (hasPos) std::memcpy(pos, rel.anim_tracks.pos_keys[0].value, sizeof(pos));
            if (hasRot) std::memcpy(rot, rel.anim_tracks.rot_keys[0].quat, sizeof(rot));
            if (hasScl) std::memcpy(scl, rel.anim_tracks.scale_keys[0].value, sizeof(scl));

            // Compute frame-0 rest pose M = parent * T * R * S (FUN_1020a5e0)
            float matT[16] = {
                1.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 1.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 1.0f, 0.0f,
                hasPos ? pos[0] : 0.0f, hasPos ? pos[1] : 0.0f, hasPos ? pos[2] : 0.0f, 1.0f
            };
            float matR[16] = {
                1.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 1.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 1.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 1.0f
            };
            if (hasRot) {
                QuatToMat4(rot, matR);
            }
            float matS[16] = {
                hasScl ? scl[0] : 1.0f, 0.0f, 0.0f, 0.0f,
                0.0f, hasScl ? scl[1] : 1.0f, 0.0f, 0.0f,
                0.0f, 0.0f, hasScl ? scl[2] : 1.0f, 0.0f,
                0.0f, 0.0f, 0.0f, 1.0f
            };

            float tr[16];
            float localTrs[16];
            MulMat4(matT, matR, tr);
            MulMat4(tr, matS, localTrs);

            if (rel.parent_index >= 0 && static_cast<size_t>(rel.parent_index) < outMesh.elements.size()) {
                MulMat4(outMesh.elements[static_cast<size_t>(rel.parent_index)].rest_matrix, localTrs, rel.rest_matrix);
            } else {
                std::memcpy(rel.rest_matrix, localTrs, sizeof(rel.rest_matrix));
            }
            rel.has_rest_transform = !IsNearIdentity(rel.rest_matrix);
        } else if (rel.parent_index >= 0 && static_cast<size_t>(rel.parent_index) < outMesh.elements.size()) {
            std::memcpy(rel.rest_matrix,
                        outMesh.elements[static_cast<size_t>(rel.parent_index)].rest_matrix,
                        sizeof(rel.rest_matrix));
            rel.has_rest_transform = !IsNearIdentity(rel.rest_matrix);
        }

        // Walk surface linked list for this element
        rel.surfaces.reserve(del.surface_count);
        uint32_t surfOffset = del.first_surface_offset;
        for (uint32_t surfIdx = 0; surfIdx < del.surface_count; ++surfIdx) {
            if (surfOffset == 0 || !CheckRange(size, surfOffset, sizeof(Disk3daSurface))) {
                outError = "3DA element '" + rel.name + "' surface[" + std::to_string(surfIdx) +
                           "] offset out of bounds (" + std::to_string(surfOffset) + ")";
                return false;
            }

            Disk3daSurface dsurf{};
            std::memcpy(&dsurf, data + surfOffset, sizeof(Disk3daSurface));

            Runtime3daSurface rsurf{};
            rsurf.material_index = dsurf.material_index;
            rsurf.vertex_count = dsurf.vertex_count;

            if (!ReadStream(data, size, dsurf.indices_offset, dsurf.index_count, rsurf.indices, "indices", outError)) {
                return false;
            }
            if (!ReadStream(data, size, dsurf.positions_offset, static_cast<size_t>(dsurf.vertex_count) * 3, rsurf.positions, "positions", outError)) {
                return false;
            }
            if (!ReadStream(data, size, dsurf.normals_offset, static_cast<size_t>(dsurf.vertex_count) * 3, rsurf.normals, "normals", outError)) {
                return false;
            }
            if (!ReadStream(data, size, dsurf.tangents_offset, static_cast<size_t>(dsurf.vertex_count) * 3, rsurf.tangents, "tangents", outError)) {
                return false;
            }
            if (!ReadStream(data, size, dsurf.colors_offset, dsurf.vertex_count, rsurf.colors, "colors", outError)) {
                return false;
            }
            for (size_t uvChan = 0; uvChan < 4; ++uvChan) {
                if (!ReadStream(data, size, dsurf.uv_offsets[uvChan], static_cast<size_t>(dsurf.vertex_count) * 2,
                                rsurf.uvs[uvChan], "uv", outError)) {
                    return false;
                }
            }
            if (del.type == 2u && dsurf.skin_bones_offset != 0 && dsurf.vertex_count > 0) {
                if (!ReadStream(data, size, dsurf.skin_bones_offset, static_cast<size_t>(dsurf.vertex_count),
                                rsurf.skin_vertices, "skin_vertices", outError)) {
                    return false;
                }
            }

            // Validate index bounds against vertex_count when positions exist
            for (uint16_t idx : rsurf.indices) {
                if (rsurf.vertex_count > 0 && idx >= rsurf.vertex_count) {
                    outError = "3DA index " + std::to_string(idx) + " >= vertex_count " +
                               std::to_string(rsurf.vertex_count) + " in element '" + rel.name + "'";
                    return false;
                }
            }

            rel.surfaces.push_back(std::move(rsurf));
            surfOffset = dsurf.next_surface_offset;
        }

        outMesh.elements.push_back(std::move(rel));
        elemOffset = del.next_element_offset;
    }

    // Parse collision block (RE-010: FUN_10205820 / FUN_102057e0) without modifying input buffer
    if (outMesh.has_collision && outMesh.collision_offset != 0 && outMesh.collision_offset < size) {
        const uint8_t* colBase = data + outMesh.collision_offset;
        const size_t colSize = size - outMesh.collision_offset;
        if (!ParseCollisionBlock(colBase, colSize, outMesh.materials.size(), outMesh.collision, outError)) {
            return false;
        }
        // Compute exact object-space broadphase bounds across keyframes for animated collision elements
        // (purely animated meshes like doors have an empty NaN root octree and rely on anim_meshes).
        // SRC: ChromeEngine2.c:28178-28600 (FUN_10025d90), 275325 (FUN_10207c60)
        if (!outMesh.collision.anim_meshes.empty()) {
            // Sample at most 3 representative keyframes (start, midpoint, end) to stay O(1) during level load
            // while capturing full open/closed excursion of animated doors/gates/lifts.
            std::vector<float> sampleFrames;
            sampleFrames.reserve(3u);
            sampleFrames.push_back(0.0f);
            if (outMesh.frame_count > 2u) {
                sampleFrames.push_back(static_cast<float>(outMesh.frame_count / 2u));
            }
            if (outMesh.frame_count > 1u) {
                sampleFrames.push_back(static_cast<float>(outMesh.frame_count - 1u));
            }

            float bMin[3] = {
                std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max()
            };
            float bMax[3] = {
                std::numeric_limits<float>::lowest(),
                std::numeric_limits<float>::lowest(),
                std::numeric_limits<float>::lowest()
            };
            bool anyPt = false;
            std::vector<std::array<float, 16>> elemMats;
            for (float f : sampleFrames) {
                EvaluateElementMatrices(outMesh, f, elemMats);
                for (const auto& am : outMesh.collision.anim_meshes) {
                    if (am.element_index >= elemMats.size()) continue;
                    const float* m = elemMats[am.element_index].data();
                    const size_t vc = am.vertices.size() / 3u;
                    for (size_t vi = 0; vi < vc; ++vi) {
                        const float p[3] = {am.vertices[vi * 3u], am.vertices[vi * 3u + 1u], am.vertices[vi * 3u + 2u]};
                        float tp[3]{};
                        TransformPointMat4(m, p, tp);
                        if (!std::isfinite(tp[0]) || !std::isfinite(tp[1]) || !std::isfinite(tp[2])) continue;
                        for (int c = 0; c < 3; ++c) {
                            bMin[c] = std::min(bMin[c], tp[c]);
                            bMax[c] = std::max(bMax[c], tp[c]);
                        }
                        anyPt = true;
                    }
                }
            }
            if (anyPt) {
                outMesh.collision.has_anim_bounds = true;
                std::memcpy(outMesh.collision.anim_bounds_min, bMin, sizeof(bMin));
                std::memcpy(outMesh.collision.anim_bounds_max, bMax, sizeof(bMax));
            }
        }
    }

    // Compute whole-mesh local-space AABB across renderable elements (type 1 rigid / type 2 skinned)
    // SRC: ChromeEngine2.c:55460-55515 (FUN_10058e50 CControlObject::GetWorldAABB)
    {
        float mMin[3] = {
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max()
        };
        float mMax[3] = {
            std::numeric_limits<float>::lowest(),
            std::numeric_limits<float>::lowest(),
            std::numeric_limits<float>::lowest()
        };
        bool anyEl = false;
        for (const auto& el : outMesh.elements) {
            if (el.type != 1u && el.type != 2u) continue;
            if (!std::isfinite(el.bbox_min[0]) || !std::isfinite(el.bbox_max[0]) ||
                el.bbox_min[0] > el.bbox_max[0]) {
                continue;
            }
            if (el.type == 1u && el.has_rest_transform) {
                const float* m = el.rest_matrix;
                const float lc[3] = {
                    0.5f * (el.bbox_min[0] + el.bbox_max[0]),
                    0.5f * (el.bbox_min[1] + el.bbox_max[1]),
                    0.5f * (el.bbox_min[2] + el.bbox_max[2])
                };
                const float lh[3] = {
                    0.5f * (el.bbox_max[0] - el.bbox_min[0]),
                    0.5f * (el.bbox_max[1] - el.bbox_min[1]),
                    0.5f * (el.bbox_max[2] - el.bbox_min[2])
                };
                const float wc[3] = {
                    m[0] * lc[0] + m[4] * lc[1] + m[8]  * lc[2] + m[12],
                    m[1] * lc[0] + m[5] * lc[1] + m[9]  * lc[2] + m[13],
                    m[2] * lc[0] + m[6] * lc[1] + m[10] * lc[2] + m[14]
                };
                const float wh[3] = {
                    std::fabs(m[0]) * lh[0] + std::fabs(m[4]) * lh[1] + std::fabs(m[8])  * lh[2],
                    std::fabs(m[1]) * lh[0] + std::fabs(m[5]) * lh[1] + std::fabs(m[9])  * lh[2],
                    std::fabs(m[2]) * lh[0] + std::fabs(m[6]) * lh[1] + std::fabs(m[10]) * lh[2]
                };
                for (int c = 0; c < 3; ++c) {
                    mMin[c] = std::min(mMin[c], wc[c] - wh[c]);
                    mMax[c] = std::max(mMax[c], wc[c] + wh[c]);
                }
            } else {
                for (int c = 0; c < 3; ++c) {
                    mMin[c] = std::min(mMin[c], el.bbox_min[c]);
                    mMax[c] = std::max(mMax[c], el.bbox_max[c]);
                }
            }
            anyEl = true;
        }
        if (anyEl) {
            outMesh.has_local_aabb = true;
            std::memcpy(outMesh.local_aabb_min, mMin, sizeof(mMin));
            std::memcpy(outMesh.local_aabb_max, mMax, sizeof(mMax));
        }
    }

    // Compute CModelObject+0x2AC (CMeshObject+0x5D0) coarse bounding box in element[0] local space
    // SRC: ChromeEngine2.c:26743-26855 (FUN_100237b0: skip type==2 and non-Portal type==3, require diagSq>=0.01,
    //      transform each element bbox by Inv(elem[0].restMat) * elem[i].restMat into coarseMin/Max)
    if (!outMesh.elements.empty()) {
        float invRoot[16] = {
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f
        };
        bool rootInvValid = true;
        if (outMesh.elements[0].has_rest_transform) {
            const float* m = outMesh.elements[0].rest_matrix;
            const float a00 = m[0], a01 = m[4], a02 = m[8];
            const float a10 = m[1], a11 = m[5], a12 = m[9];
            const float a20 = m[2], a21 = m[6], a22 = m[10];
            const float c00 = a11 * a22 - a12 * a21;
            const float c01 = a12 * a20 - a10 * a22;
            const float c02 = a10 * a21 - a11 * a20;
            const float det = a00 * c00 + a01 * c01 + a02 * c02;
            if (std::fabs(det) > 1e-10f) {
                const float invDet = 1.0f / det;
                invRoot[0] = c00 * invDet;
                invRoot[4] = (a02 * a21 - a01 * a22) * invDet;
                invRoot[8] = (a01 * a12 - a02 * a11) * invDet;
                invRoot[1] = c01 * invDet;
                invRoot[5] = (a00 * a22 - a02 * a20) * invDet;
                invRoot[9] = (a02 * a10 - a00 * a12) * invDet;
                invRoot[2] = c02 * invDet;
                invRoot[6] = (a01 * a20 - a00 * a21) * invDet;
                invRoot[10] = (a00 * a11 - a01 * a10) * invDet;
                invRoot[12] = -(invRoot[0] * m[12] + invRoot[4] * m[13] + invRoot[8]  * m[14]);
                invRoot[13] = -(invRoot[1] * m[12] + invRoot[5] * m[13] + invRoot[9]  * m[14]);
                invRoot[14] = -(invRoot[2] * m[12] + invRoot[6] * m[13] + invRoot[10] * m[14]);
            } else {
                rootInvValid = false;
            }
        }

        if (rootInvValid) {
            float cMin[3] = {
                std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max(),
                std::numeric_limits<float>::max()
            };
            float cMax[3] = {
                std::numeric_limits<float>::lowest(),
                std::numeric_limits<float>::lowest(),
                std::numeric_limits<float>::lowest()
            };
            bool anyCoarse = false;
            for (size_t ei = 0; ei < outMesh.elements.size(); ++ei) {
                const auto& el = outMesh.elements[ei];
                // SRC: ChromeEngine2.c:26402-26425, 26589-26618 (FUN_10023170 CMesh::CreateTree includes only LOD0 _0 elements)
                if (el.name.size() >= 2 && el.name[el.name.size() - 2] == '_' &&
                    el.name.back() >= '1' && el.name.back() <= '9') {
                    continue;
                }
                // SRC: ChromeEngine2.c:26743-26748 (skip type==2; skip type==3 unless name contains "Portal")
                if (el.type == 2u) continue;
                if (el.type == 3u && el.name.find("Portal") == std::string::npos) continue;
                if (!std::isfinite(el.bbox_min[0]) || !std::isfinite(el.bbox_max[0]) ||
                    el.bbox_min[0] > el.bbox_max[0] || el.bbox_min[1] > el.bbox_max[1] || el.bbox_min[2] > el.bbox_max[2]) {
                    continue;
                }
                const float dx = el.bbox_max[0] - el.bbox_min[0];
                const float dy = el.bbox_max[1] - el.bbox_min[1];
                const float dz = el.bbox_max[2] - el.bbox_min[2];
                // SRC: ChromeEngine2.c:26754 (0.01 <= dx*dx + dy*dy + dz*dz)
                if (dx * dx + dy * dy + dz * dz < 0.01f) continue;

                float relMat[16];
                if (ei == 0) {
                    relMat[0] = 1.0f; relMat[1] = 0.0f; relMat[2] = 0.0f; relMat[3] = 0.0f;
                    relMat[4] = 0.0f; relMat[5] = 1.0f; relMat[6] = 0.0f; relMat[7] = 0.0f;
                    relMat[8] = 0.0f; relMat[9] = 0.0f; relMat[10] = 1.0f; relMat[11] = 0.0f;
                    relMat[12] = 0.0f; relMat[13] = 0.0f; relMat[14] = 0.0f; relMat[15] = 1.0f;
                } else {
                    MulMat4(invRoot, el.rest_matrix, relMat);
                }

                const float lc[3] = {
                    0.5f * (el.bbox_min[0] + el.bbox_max[0]),
                    0.5f * (el.bbox_min[1] + el.bbox_max[1]),
                    0.5f * (el.bbox_min[2] + el.bbox_max[2])
                };
                const float lh[3] = {
                    0.5f * (el.bbox_max[0] - el.bbox_min[0]),
                    0.5f * (el.bbox_max[1] - el.bbox_min[1]),
                    0.5f * (el.bbox_max[2] - el.bbox_min[2])
                };
                const float wc[3] = {
                    relMat[0] * lc[0] + relMat[4] * lc[1] + relMat[8]  * lc[2] + relMat[12],
                    relMat[1] * lc[0] + relMat[5] * lc[1] + relMat[9]  * lc[2] + relMat[13],
                    relMat[2] * lc[0] + relMat[6] * lc[1] + relMat[10] * lc[2] + relMat[14]
                };
                const float wh[3] = {
                    std::fabs(relMat[0]) * lh[0] + std::fabs(relMat[4]) * lh[1] + std::fabs(relMat[8])  * lh[2],
                    std::fabs(relMat[1]) * lh[0] + std::fabs(relMat[5]) * lh[1] + std::fabs(relMat[9])  * lh[2],
                    std::fabs(relMat[2]) * lh[0] + std::fabs(relMat[6]) * lh[1] + std::fabs(relMat[10]) * lh[2]
                };
                for (int c = 0; c < 3; ++c) {
                    cMin[c] = std::min(cMin[c], wc[c] - wh[c]);
                    cMax[c] = std::max(cMax[c], wc[c] + wh[c]);
                }
                anyCoarse = true;
            }
            if (anyCoarse) {
                outMesh.has_coarse_box = true;
                std::memcpy(outMesh.coarse_box_min, cMin, sizeof(cMin));
                std::memcpy(outMesh.coarse_box_max, cMax, sizeof(cMax));
                // Compute CModelObject+0x270 (CMeshObject+0x594) = FUN_10024040(elem[0].rest_matrix, coarse_box)
                // SRC: ChromeEngine2.c:26869-26873 (FUN_100237b0), 27014-27050 (FUN_10024040)
                if (outMesh.elements[0].has_rest_transform) {
                    const float* rm = outMesh.elements[0].rest_matrix;
                    const float cc[3] = {
                        0.5f * (cMin[0] + cMax[0]),
                        0.5f * (cMin[1] + cMax[1]),
                        0.5f * (cMin[2] + cMax[2])
                    };
                    const float ch[3] = {
                        cMax[0] - cc[0],
                        cMax[1] - cc[1],
                        cMax[2] - cc[2]
                    };
                    const float ec[3] = {
                        rm[0] * cc[0] + rm[4] * cc[1] + rm[8]  * cc[2] + rm[12],
                        rm[1] * cc[0] + rm[5] * cc[1] + rm[9]  * cc[2] + rm[13],
                        rm[2] * cc[0] + rm[6] * cc[1] + rm[10] * cc[2] + rm[14]
                    };
                    const float eh[3] = {
                        std::fabs(rm[0]) * ch[0] + std::fabs(rm[4]) * ch[1] + std::fabs(rm[8])  * ch[2],
                        std::fabs(rm[1]) * ch[0] + std::fabs(rm[5]) * ch[1] + std::fabs(rm[9])  * ch[2],
                        std::fabs(rm[2]) * ch[0] + std::fabs(rm[6]) * ch[1] + std::fabs(rm[10]) * ch[2]
                    };
                    for (int c = 0; c < 3; ++c) {
                        outMesh.extents_box_min[c] = ec[c] - eh[c];
                        outMesh.extents_box_max[c] = ec[c] + eh[c];
                    }
                } else {
                    std::memcpy(outMesh.extents_box_min, cMin, sizeof(cMin));
                    std::memcpy(outMesh.extents_box_max, cMax, sizeof(cMax));
                }
                // SRC: ChromeEngine2.c:26883-26886 (FUN_100237b0: CMesh+0x264 = length(extents_box_max - extents_box_min))
                const float ex = outMesh.extents_box_max[0] - outMesh.extents_box_min[0];
                const float ey = outMesh.extents_box_max[1] - outMesh.extents_box_min[1];
                const float ez = outMesh.extents_box_max[2] - outMesh.extents_box_min[2];
                outMesh.mesh_size = std::sqrt(ex * ex + ey * ey + ez * ez);
            }
        }
    }

    return true;
}

void EvaluateElementLocalMatrix(const Runtime3daElement& el,
                                float frame,
                                float outLocalMat[16]) {
    // SRC: ChromeEngine2.c:31245-31268 (FUN_1002a6b0 -> FUN_1002a970)
    static constexpr float kIdent[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    static constexpr float kZero3[3] = {0.0f, 0.0f, 0.0f};
    static constexpr float kOne3[3] = {1.0f, 1.0f, 1.0f};

    const bool hasAnyTrack = !el.anim_tracks.pos_keys.empty() ||
                             !el.anim_tracks.rot_keys.empty() ||
                             !el.anim_tracks.scale_keys.empty();
    if (!hasAnyTrack) {
        std::memcpy(outLocalMat, kIdent, sizeof(kIdent));
        return;
    }

    float pos[3];
    float rot[4];
    float scl[3];
    SampleVec3Track(el.anim_tracks.pos_keys, frame, kZero3, pos);
    SampleQuatTrack(el.anim_tracks.rot_keys, frame, rot);
    SampleVec3Track(el.anim_tracks.scale_keys, frame, kOne3, scl);

    float matT[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        pos[0], pos[1], pos[2], 1.0f
    };
    float matR[16];
    QuatToMat4(rot, matR);
    float matS[16] = {
        scl[0], 0.0f, 0.0f, 0.0f,
        0.0f, scl[1], 0.0f, 0.0f,
        0.0f, 0.0f, scl[2], 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    float tr[16];
    MulMat4(matT, matR, tr);
    MulMat4(tr, matS, outLocalMat);
}

void EvaluateElementLocalMatrixBlended(const Runtime3daElement* elA,
                                       float frameA,
                                       const Runtime3daElement& elB,
                                       float frameB,
                                       float alpha,
                                       float outLocalMat[16]) {
    // SRC: ChromeEngine2.c:31245-31268 (FUN_1002a6b0 -> FUN_1002aa10)
    if (alpha >= 0.9999f || elA == nullptr) {
        EvaluateElementLocalMatrix(elB, frameB, outLocalMat);
        return;
    }
    const float t = (alpha < 0.0f) ? 0.0f : alpha;
    static constexpr float kIdent[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    static constexpr float kZero3[3] = {0.0f, 0.0f, 0.0f};
    static constexpr float kOne3[3] = {1.0f, 1.0f, 1.0f};

    const bool hasTrackB = !elB.anim_tracks.pos_keys.empty() ||
                           !elB.anim_tracks.rot_keys.empty() ||
                           !elB.anim_tracks.scale_keys.empty();
    const bool hasTrackA = !elA->anim_tracks.pos_keys.empty() ||
                           !elA->anim_tracks.rot_keys.empty() ||
                           !elA->anim_tracks.scale_keys.empty();
    if (!hasTrackB && !hasTrackA) {
        std::memcpy(outLocalMat, kIdent, sizeof(kIdent));
        return;
    }

    float posB[3] = {0.0f, 0.0f, 0.0f};
    float rotB[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    float sclB[3] = {1.0f, 1.0f, 1.0f};
    if (hasTrackB) {
        SampleVec3Track(elB.anim_tracks.pos_keys, frameB, kZero3, posB);
        SampleQuatTrack(elB.anim_tracks.rot_keys, frameB, rotB);
        SampleVec3Track(elB.anim_tracks.scale_keys, frameB, kOne3, sclB);
    }

    float pos[3] = {posB[0], posB[1], posB[2]};
    float rot[4] = {rotB[0], rotB[1], rotB[2], rotB[3]};
    float scl[3] = {sclB[0], sclB[1], sclB[2]};

    if (hasTrackA) {
        float posA[3] = {0.0f, 0.0f, 0.0f};
        float rotA[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        float sclA[3] = {1.0f, 1.0f, 1.0f};
        SampleVec3Track(elA->anim_tracks.pos_keys, frameA, kZero3, posA);
        SampleQuatTrack(elA->anim_tracks.rot_keys, frameA, rotA);
        SampleVec3Track(elA->anim_tracks.scale_keys, frameA, kOne3, sclA);

        for (int k = 0; k < 3; ++k) {
            pos[k] = posA[k] + (posB[k] - posA[k]) * t;
            scl[k] = sclA[k] + (sclB[k] - sclA[k]) * t;
        }

        float dot = rotA[0] * rotB[0] + rotA[1] * rotB[1] + rotA[2] * rotB[2] + rotA[3] * rotB[3];
        float qB[4] = {rotB[0], rotB[1], rotB[2], rotB[3]};
        if (dot < 0.0f) {
            dot = -dot;
            for (int k = 0; k < 4; ++k) qB[k] = -qB[k];
        }
        if (dot > 0.9995f) {
            for (int k = 0; k < 4; ++k) {
                rot[k] = rotA[k] + (qB[k] - rotA[k]) * t;
            }
        } else {
            const float theta = std::acos(std::clamp(dot, -1.0f, 1.0f));
            const float sinTheta = std::sin(theta);
            const float wA = std::sin((1.0f - t) * theta) / sinTheta;
            const float wB = std::sin(t * theta) / sinTheta;
            for (int k = 0; k < 4; ++k) {
                rot[k] = rotA[k] * wA + qB[k] * wB;
            }
        }
        const float qLen = std::sqrt(rot[0] * rot[0] + rot[1] * rot[1] + rot[2] * rot[2] + rot[3] * rot[3]);
        if (qLen > 1e-6f) {
            const float invLen = 1.0f / qLen;
            for (int k = 0; k < 4; ++k) rot[k] *= invLen;
        }
    }

    float matT[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        pos[0], pos[1], pos[2], 1.0f
    };
    float matR[16];
    QuatToMat4(rot, matR);
    float matS[16] = {
        scl[0], 0.0f, 0.0f, 0.0f,
        0.0f, scl[1], 0.0f, 0.0f,
        0.0f, 0.0f, scl[2], 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    float tr[16];
    MulMat4(matT, matR, tr);
    MulMat4(tr, matS, outLocalMat);
}

void EvaluateElementMatrices(const Runtime3daMesh& mesh,
                             float frame,
                             std::vector<std::array<float, 16>>& outWorldMatrices) {
    outWorldMatrices.resize(mesh.elements.size());
    for (size_t i = 0; i < mesh.elements.size(); ++i) {
        const auto& el = mesh.elements[i];
        float localTrs[16];
        EvaluateElementLocalMatrix(el, frame, localTrs);

        if (el.parent_index >= 0 && static_cast<size_t>(el.parent_index) < i) {
            MulMat4(outWorldMatrices[static_cast<size_t>(el.parent_index)].data(),
                    localTrs,
                    outWorldMatrices[i].data());
        } else {
            std::memcpy(outWorldMatrices[i].data(), localTrs, sizeof(localTrs));
        }
    }
}

void EvaluateElementMatricesBlended(const Runtime3daMesh& meshA,
                                    float frameA,
                                    const Runtime3daMesh& meshB,
                                    float frameB,
                                    float alpha,
                                    std::vector<std::array<float, 16>>& outWorldMatrices) {
    // SRC: ChromeEngine2.c:31245-31268 (FUN_1002a6b0 -> FUN_1002aa10: blend prev_seq/morph_from_frame -> curr_seq/current_frame by morph_alpha)
    if (alpha >= 0.9999f) {
        EvaluateElementMatrices(meshB, frameB, outWorldMatrices);
        return;
    }
    const float t = (alpha < 0.0f) ? 0.0f : alpha;
    outWorldMatrices.resize(meshB.elements.size());

    static constexpr float kIdent[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f
    };
    static constexpr float kZero3[3] = {0.0f, 0.0f, 0.0f};
    static constexpr float kOne3[3] = {1.0f, 1.0f, 1.0f};

    std::unordered_map<std::string, size_t> meshAByName;
    if (&meshA != &meshB) {
        meshAByName.reserve(meshA.elements.size());
        for (size_t i = 0; i < meshA.elements.size(); ++i) {
            std::string lower = meshA.elements[i].name;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            meshAByName[lower] = i;
        }
    }

    for (size_t i = 0; i < meshB.elements.size(); ++i) {
        const auto& elB = meshB.elements[i];
        const Runtime3daElement* elA = nullptr;
        if (&meshA == &meshB) {
            elA = &meshA.elements[i];
        } else {
            std::string lower = elB.name;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (auto it = meshAByName.find(lower); it != meshAByName.end()) {
                elA = &meshA.elements[it->second];
            }
        }

        const bool hasTrackB = !elB.anim_tracks.pos_keys.empty() ||
                               !elB.anim_tracks.rot_keys.empty() ||
                               !elB.anim_tracks.scale_keys.empty();
        const bool hasTrackA = elA != nullptr &&
                               (!elA->anim_tracks.pos_keys.empty() ||
                                !elA->anim_tracks.rot_keys.empty() ||
                                !elA->anim_tracks.scale_keys.empty());

        float localTrs[16];
        if (hasTrackB || hasTrackA) {
            float posB[3] = {0.0f, 0.0f, 0.0f};
            float rotB[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            float sclB[3] = {1.0f, 1.0f, 1.0f};
            if (hasTrackB) {
                SampleVec3Track(elB.anim_tracks.pos_keys, frameB, kZero3, posB);
                SampleQuatTrack(elB.anim_tracks.rot_keys, frameB, rotB);
                SampleVec3Track(elB.anim_tracks.scale_keys, frameB, kOne3, sclB);
            }

            float pos[3] = {posB[0], posB[1], posB[2]};
            float rot[4] = {rotB[0], rotB[1], rotB[2], rotB[3]};
            float scl[3] = {sclB[0], sclB[1], sclB[2]};

            if (hasTrackA) {
                float posA[3] = {0.0f, 0.0f, 0.0f};
                float rotA[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                float sclA[3] = {1.0f, 1.0f, 1.0f};
                SampleVec3Track(elA->anim_tracks.pos_keys, frameA, kZero3, posA);
                SampleQuatTrack(elA->anim_tracks.rot_keys, frameA, rotA);
                SampleVec3Track(elA->anim_tracks.scale_keys, frameA, kOne3, sclA);

                for (int k = 0; k < 3; ++k) {
                    pos[k] = posA[k] + (posB[k] - posA[k]) * t;
                    scl[k] = sclA[k] + (sclB[k] - sclA[k]) * t;
                }

                float dot = rotA[0] * rotB[0] + rotA[1] * rotB[1] + rotA[2] * rotB[2] + rotA[3] * rotB[3];
                float qB[4] = {rotB[0], rotB[1], rotB[2], rotB[3]};
                if (dot < 0.0f) {
                    dot = -dot;
                    for (int k = 0; k < 4; ++k) qB[k] = -qB[k];
                }
                if (dot > 0.9995f) {
                    for (int k = 0; k < 4; ++k) {
                        rot[k] = rotA[k] + (qB[k] - rotA[k]) * t;
                    }
                } else {
                    const float theta = std::acos(std::clamp(dot, -1.0f, 1.0f));
                    const float sinTheta = std::sin(theta);
                    const float wA = std::sin((1.0f - t) * theta) / sinTheta;
                    const float wB = std::sin(t * theta) / sinTheta;
                    for (int k = 0; k < 4; ++k) {
                        rot[k] = rotA[k] * wA + qB[k] * wB;
                    }
                }
                const float qLen = std::sqrt(rot[0] * rot[0] + rot[1] * rot[1] + rot[2] * rot[2] + rot[3] * rot[3]);
                if (qLen > 1e-6f) {
                    const float invLen = 1.0f / qLen;
                    for (int k = 0; k < 4; ++k) rot[k] *= invLen;
                }
            }

            float matT[16] = {
                1.0f, 0.0f, 0.0f, 0.0f,
                0.0f, 1.0f, 0.0f, 0.0f,
                0.0f, 0.0f, 1.0f, 0.0f,
                pos[0], pos[1], pos[2], 1.0f
            };
            float matR[16];
            QuatToMat4(rot, matR);
            float matS[16] = {
                scl[0], 0.0f, 0.0f, 0.0f,
                0.0f, scl[1], 0.0f, 0.0f,
                0.0f, 0.0f, scl[2], 0.0f,
                0.0f, 0.0f, 0.0f, 1.0f
            };
            float tr[16];
            MulMat4(matT, matR, tr);
            MulMat4(tr, matS, localTrs);
        } else {
            std::memcpy(localTrs, kIdent, sizeof(localTrs));
        }

        if (elB.parent_index >= 0 && static_cast<size_t>(elB.parent_index) < i) {
            MulMat4(outWorldMatrices[static_cast<size_t>(elB.parent_index)].data(),
                    localTrs,
                    outWorldMatrices[i].data());
        } else {
            std::memcpy(outWorldMatrices[i].data(), localTrs, sizeof(localTrs));
        }
    }
}

bool MeshHasKeyframedAnimation(const Runtime3daMesh& mesh) {
    if (mesh.frame_count <= 1) {
        return false;
    }
    for (const auto& el : mesh.elements) {
        if (el.anim_tracks.pos_keys.size() > 1 ||
            el.anim_tracks.rot_keys.size() > 1 ||
            el.anim_tracks.scale_keys.size() > 1) {
            return true;
        }
    }
    return false;
}

bool BuildFallbackCollisionOctree(const Runtime3daMesh& mesh, Runtime3daCollisionOctree& outOctree) {
    outOctree = {};

    float minP[3] = {
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max(),
        std::numeric_limits<float>::max()
    };
    float maxP[3] = {
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest(),
        std::numeric_limits<float>::lowest()
    };

    for (const auto& el : mesh.elements) {
        // Skip skinned meshes (2), helpers (3), bones (4), and secondary LODs (_1.._9).
        // Skinned character meshes (e.g. LSoldier.3da) never have static rest-pose collision octrees in the original engine
        // (hits use _ELEMENT_BOX / ragdoll; CFXTraceClipObject FUN_10027290 explicitly skips type 2, 3, 4).
        // SRC: ChromeEngine2.c:28840, 28884-28885 (FUN_10027290: skips element types 2, 3, 4)
        if (el.type == 2u || el.type == 3u || el.type == 4u || IsSecondaryLodElementName(el.name)) {
            continue;
        }
        for (const auto& surf : el.surfaces) {
            if (surf.indices.size() < 3 || surf.positions.size() < 9) {
                continue;
            }
            const size_t triCount = surf.indices.size() / 3;
            for (size_t t = 0; t < triCount; ++t) {
                const uint16_t i0 = surf.indices[t * 3 + 0];
                const uint16_t i1 = surf.indices[t * 3 + 1];
                const uint16_t i2 = surf.indices[t * 3 + 2];
                if (static_cast<size_t>(i0) * 3 + 2 >= surf.positions.size() ||
                    static_cast<size_t>(i1) * 3 + 2 >= surf.positions.size() ||
                    static_cast<size_t>(i2) * 3 + 2 >= surf.positions.size()) {
                    continue;
                }

                float p0[3] = {surf.positions[i0 * 3 + 0], surf.positions[i0 * 3 + 1], surf.positions[i0 * 3 + 2]};
                float p1[3] = {surf.positions[i1 * 3 + 0], surf.positions[i1 * 3 + 1], surf.positions[i1 * 3 + 2]};
                float p2[3] = {surf.positions[i2 * 3 + 0], surf.positions[i2 * 3 + 1], surf.positions[i2 * 3 + 2]};
                if (el.has_rest_transform) {
                    float tp0[3], tp1[3], tp2[3];
                    TransformPointMat4(el.rest_matrix, p0, tp0);
                    TransformPointMat4(el.rest_matrix, p1, tp1);
                    TransformPointMat4(el.rest_matrix, p2, tp2);
                    std::memcpy(p0, tp0, sizeof(p0));
                    std::memcpy(p1, tp1, sizeof(p1));
                    std::memcpy(p2, tp2, sizeof(p2));
                }

                if (!std::isfinite(p0[0]) || !std::isfinite(p0[1]) || !std::isfinite(p0[2]) ||
                    !std::isfinite(p1[0]) || !std::isfinite(p1[1]) || !std::isfinite(p1[2]) ||
                    !std::isfinite(p2[0]) || !std::isfinite(p2[1]) || !std::isfinite(p2[2])) {
                    continue;
                }

                for (int axis = 0; axis < 3; ++axis) {
                    minP[axis] = std::min({minP[axis], p0[axis], p1[axis], p2[axis]});
                    maxP[axis] = std::max({maxP[axis], p0[axis], p1[axis], p2[axis]});
                }

                Runtime3daCollisionTriangle tri{};
                tri.v0[0] = p0[0]; tri.v0[1] = p0[1]; tri.v0[2] = p0[2];
                tri.edge1[0] = p1[0] - p0[0]; tri.edge1[1] = p1[1] - p0[1]; tri.edge1[2] = p1[2] - p0[2];
                tri.edge2[0] = p2[0] - p0[0]; tri.edge2[1] = p2[1] - p0[1]; tri.edge2[2] = p2[2] - p0[2];
                tri.material_flags = 0;
                tri.material_index = (surf.material_index < 0xFFFFu)
                                         ? static_cast<uint16_t>(surf.material_index)
                                         : 0xFFFFu;
                // SRC: ChromeEngine2.c:275181 (FUN_10207a10: propagate material SurfaceFlag/SurfaceID)
                if (tri.material_index < mesh.material_surface_flags.size()) {
                    tri.material_flags = mesh.material_surface_flags[tri.material_index];
                }
                if (tri.material_index < mesh.material_surface_ids.size()) {
                    tri.surface_id = mesh.material_surface_ids[tri.material_index];
                }
                outOctree.triangles.push_back(tri);
            }
        }
    }

    if (outOctree.triangles.empty()) {
        return false;
    }

    Runtime3daCollisionOctreeNode root{};
    for (int axis = 0; axis < 3; ++axis) {
        root.center[axis] = 0.5f * (minP[axis] + maxP[axis]);
        root.half_extents[axis] = 0.5f * (maxP[axis] - minP[axis]) + 1.0f;
    }
    root.tri_offset = 0;
    root.tri_count = static_cast<uint32_t>(outOctree.triangles.size());
    outOctree.nodes.push_back(root);
    return true;
}

bool Load3daFile(const std::filesystem::path& path, Runtime3daMesh& outMesh, std::string& outError) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        outError = "Failed to open 3DA file: " + path.string();
        return false;
    }
    const std::streamsize fileSize = file.tellg();
    if (fileSize < 0) {
        outError = "Failed to query 3DA file size: " + path.string();
        return false;
    }
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> buffer(static_cast<size_t>(fileSize));
    if (fileSize > 0 && !file.read(reinterpret_cast<char*>(buffer.data()), fileSize)) {
        outError = "Failed to read 3DA file: " + path.string();
        return false;
    }

    return Load3daMemory(buffer.data(), buffer.size(), outMesh, outError);
}

void PropagateMaterialSurfaceProps(Runtime3daCollisionData& collision,
                                   const std::vector<uint16_t>& materialSurfaceFlags,
                                   const std::vector<int16_t>& materialSurfaceIds) {
    // SRC: ChromeEngine2.c:275113-275210 (FUN_10207960/FUN_10207a10), 288040-288062, 293114-293140
    auto propagateOctree = [&](Runtime3daCollisionOctree& oct) {
        for (auto& tri : oct.triangles) {
            if (tri.material_index < materialSurfaceFlags.size()) {
                tri.material_flags = materialSurfaceFlags[tri.material_index];
            }
            if (tri.material_index < materialSurfaceIds.size()) {
                tri.surface_id = materialSurfaceIds[tri.material_index];
            }
        }
    };
    propagateOctree(collision.full_octree);
    propagateOctree(collision.hull_octree);

    for (auto& am : collision.anim_meshes) {
        const size_t faceCount = am.mat_indices.size();
        am.mat_flags.resize(faceCount, 0u);
        am.mat_surface_ids.resize(faceCount, 0);
        for (size_t fi = 0; fi < faceCount; ++fi) {
            const uint16_t midx = am.mat_indices[fi];
            if (midx < materialSurfaceFlags.size()) {
                am.mat_flags[fi] = materialSurfaceFlags[midx];
            }
            if (midx < materialSurfaceIds.size()) {
                am.mat_surface_ids[fi] = materialSurfaceIds[midx];
            }
        }
    }
}

size_t Compute3daTriangleCount(const Runtime3daMesh& mesh) {
    size_t total = 0;
    for (const auto& el : mesh.elements) {
        for (const auto& surf : el.surfaces) {
            total += surf.indices.size() / 3;
        }
    }
    return total;
}

size_t Compute3daVertexCount(const Runtime3daMesh& mesh) {
    size_t total = 0;
    for (const auto& el : mesh.elements) {
        for (const auto& surf : el.surfaces) {
            total += surf.vertex_count;
        }
    }
    return total;
}

} // namespace chrome::level
