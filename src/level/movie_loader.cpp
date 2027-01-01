#include "level/movie_loader.h"

#include "core/diagnostics.h"
#include "level/level_map_loader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace chrome::level {

namespace {

std::string ToLowerAscii(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

class MovieSliceReader {
public:
    MovieSliceReader(const uint8_t* data, size_t start, size_t end)
        : data_(data), pos_(start), end_(end) {}

    size_t Remaining() const { return end_ - pos_; }
    bool AtEnd() const { return pos_ >= end_; }

    template <typename T>
    bool Read(T& outVal) {
        if (Remaining() < sizeof(T)) return false;
        std::memcpy(&outVal, data_ + pos_, sizeof(T));
        pos_ += sizeof(T);
        return true;
    }

    // DiskString16 (freadstringstl2): uint16_t length + ASCII bytes (no '\0')
    bool ReadString16(std::string& outStr) {
        uint16_t len = 0;
        if (!Read(len)) return false;
        if (Remaining() < len) return false;
        outStr.assign(reinterpret_cast<const char*>(data_ + pos_), len);
        pos_ += len;
        return true;
    }

    bool ReadChunkHeader(DiskMapChunkHeader& outHdr, size_t& outPayloadStart, size_t& outPayloadEnd) {
        if (!Read(outHdr)) return false;
        if (Remaining() < outHdr.size) return false;
        outPayloadStart = pos_;
        outPayloadEnd = pos_ + outHdr.size;
        pos_ = outPayloadEnd;
        return true;
    }

private:
    const uint8_t* data_;
    size_t pos_;
    size_t end_;
};

void ParseVec3SplineChunk(const uint8_t* data,
                          size_t start,
                          size_t end,
                          std::vector<RuntimeMovieVec3Key>& outKeys,
                          int32_t& outLoopMode);

void ParseObjectVec3SplineChunk(const uint8_t* data,
                                size_t start,
                                size_t end,
                                std::vector<RuntimeMovieVec3Key>& outKeys,
                                int32_t& outLoopMode);

void ComputeVec3Tangents(std::vector<RuntimeMovieVec3Key>& keys, int32_t loopMode = 0);

void ParseMethodKeysChunk(const uint8_t* data,
                          size_t start,
                          size_t end,
                          std::vector<RuntimeMovieMethodKey>& outKeys) {
    MovieSliceReader sub(data, start, end);
    int32_t count = 0;
    if (!sub.Read(count) || count < 0 || count > 100000) {
        return;
    }
    outKeys.reserve(outKeys.size() + static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        DiskMovieKeyBase base{};
        std::string keyName;
        std::string methodName;
        if (!sub.Read(base) || !sub.ReadString16(keyName) || !sub.ReadString16(methodName)) {
            break;
        }
        RuntimeMovieMethodKey key{};
        key.start_time = std::max(0.0f, base.start_time);
        key.end_time = std::max(key.start_time, base.end_time);
        key.flags = base.flags;
        key.key_name = std::move(keyName);
        key.method_name = std::move(methodName);
        outKeys.push_back(std::move(key));
    }
}

void ParseMethodFlagsExtChunk(const uint8_t* data,
                              size_t start,
                              size_t end,
                              std::vector<RuntimeMovieMethodKey>& ioKeys) {
    MovieSliceReader sub(data, start, end);
    for (size_t i = 0; i < ioKeys.size(); ++i) {
        uint8_t flag = 0;
        if (!sub.Read(flag)) break;
        ioKeys[i].flag = flag;
    }
}

void ParseCameraSwitcherChunk(const uint8_t* data,
                              size_t start,
                              size_t end,
                              std::vector<RuntimeMovieCameraSwitch>& outSwitches,
                              std::vector<RuntimeMovieMethodKey>& outMethods,
                              size_t& skippedChunks) {
    MovieSliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t pStart = 0;
        size_t pEnd = 0;
        if (!reader.ReadChunkHeader(hdr, pStart, pEnd)) break;

        if (hdr.id == 0x0024) {
            MovieSliceReader sub(data, pStart, pEnd);
            int32_t count = 0;
            if (!sub.Read(count) || count < 0 || count > 100000) {
                continue;
            }
            outSwitches.reserve(outSwitches.size() + static_cast<size_t>(count));
            for (int32_t i = 0; i < count; ++i) {
                DiskMovieKeyBase base{};
                std::string keyName;
                std::string camName;
                if (!sub.Read(base) || !sub.ReadString16(keyName) || !sub.ReadString16(camName)) {
                    break;
                }
                RuntimeMovieCameraSwitch sw{};
                sw.start_time = std::max(0.0f, base.start_time);
                sw.end_time = std::max(sw.start_time, base.end_time);
                sw.flags = base.flags;
                sw.key_name = std::move(keyName);
                sw.camera_name = std::move(camName);
                outSwitches.push_back(std::move(sw));
            }
        } else if (hdr.id == 0x002E) {
            // SRC: ChromeEngine2.c:216607-216612 (FUN_101aa5e0: param_2 == 1 reads +0x38 priority and +0x3c delay_frames * 0.033333335f)
            MovieSliceReader sub(data, pStart, pEnd);
            for (size_t i = 0; i < outSwitches.size(); ++i) {
                DiskMovieCamSwitchExt ext{};
                if (!sub.Read(ext)) break;
                outSwitches[i].priority = ext.priority;
                outSwitches[i].delay_sec = ext.delay_frames * (1.0f / 30.0f);
            }
        } else if (hdr.id == 0x002C) {
            ParseMethodKeysChunk(data, pStart, pEnd, outMethods);
        } else if (hdr.id == 0x003B) {
            ParseMethodFlagsExtChunk(data, pStart, pEnd, outMethods);
        } else if (hdr.id == 0x0047 || hdr.id == 0x003D || hdr.id == 0x03ED) {
            // 0x0047: 0 B flag (*(switcher + 0x18) = 0); 0x003D/0x03ED: header/footer markers
        } else {
            ++skippedChunks;
        }
    }
}

void ParseObjectTrackChunk(const uint8_t* data,
                           size_t start,
                           size_t end,
                           RuntimeMovieObjectTrack& outTrack,
                           size_t& skippedChunks) {
    MovieSliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t pStart = 0;
        size_t pEnd = 0;
        if (!reader.ReadChunkHeader(hdr, pStart, pEnd)) break;

        switch (hdr.id) {
        case 0x0035: {
            MovieSliceReader sub(data, pStart, pEnd);
            uint8_t byName = 0;
            if (!sub.Read(byName)) break;
            outTrack.by_name = (byName != 0);
            if (!outTrack.by_name) {
                if (pEnd - pStart >= sizeof(DiskMovieObjectRefById)) {
                    DiskMovieObjectRefById ref{};
                    std::memcpy(&ref, data + pStart, sizeof(ref));
                    outTrack.object_id = ref.object_id;
                }
            } else {
                sub.ReadString16(outTrack.object_name);
            }
            break;
        }
        case 0x0056: {
            // SRC: ChromeEngine2.c:225681-225712 (FUN_101ba900: chunk 0x0056 parent attach)
            MovieSliceReader sub(data, pStart, pEnd);
            uint8_t byName = 0;
            if (!sub.Read(byName)) break;
            outTrack.has_parent = true;
            outTrack.parent_by_name = (byName != 0);
            if (outTrack.parent_by_name) {
                sub.ReadString16(outTrack.parent_object_name);
            } else {
                DiskMovieParentById pid{};
                if (sub.Read(pid)) {
                    outTrack.parent_object_id = pid.parent_object_id;
                }
            }
            sub.ReadString16(outTrack.parent_element_name);
            break;
        }
        case 0x0025:
            ParseObjectVec3SplineChunk(data, pStart, pEnd, outTrack.pos_spline.keys, outTrack.pos_spline.loop_mode);
            ComputeVec3Tangents(outTrack.pos_spline.keys, outTrack.pos_spline.loop_mode);
            break;
        case 0x0026:
            ParseObjectVec3SplineChunk(data, pStart, pEnd, outTrack.rot_spline.keys, outTrack.rot_spline.loop_mode);
            ComputeVec3Tangents(outTrack.rot_spline.keys, outTrack.rot_spline.loop_mode);
            break;
        case 0x0027:
            ParseObjectVec3SplineChunk(data, pStart, pEnd, outTrack.scale_spline.keys, outTrack.scale_spline.loop_mode);
            ComputeVec3Tangents(outTrack.scale_spline.keys, outTrack.scale_spline.loop_mode);
            break;
        case 0x0028: {
            MovieSliceReader sub(data, pStart, pEnd);
            int32_t count = 0;
            if (!sub.Read(count) || count < 0 || count > 100000) break;
            outTrack.anim_keys.reserve(outTrack.anim_keys.size() + static_cast<size_t>(count));
            for (int32_t i = 0; i < count; ++i) {
                DiskMovieKeyBase base{};
                std::string keyName;
                std::string elemName;
                std::string animName;
                DiskMovieAnimKeyTail tail{};
                if (!sub.Read(base) ||
                    !sub.ReadString16(keyName) ||
                    !sub.ReadString16(elemName) ||
                    !sub.ReadString16(animName) ||
                    !sub.Read(tail)) {
                    break;
                }
                RuntimeMovieAnimKey key{};
                key.start_time = std::max(0.0f, base.start_time);
                key.end_time = std::max(key.start_time, base.end_time);
                key.flags = base.flags;
                key.key_name = std::move(keyName);
                key.element_name = std::move(elemName);
                key.anim_name = std::move(animName);
                // SRC: ChromeEngine2.c:216162-216165 (FUN_101a98b0), 216226-216240 (FUN_101a9d70)
                key.fps = (tail.fps > 1e-3f) ? tail.fps : 30.0f;
                key.repeats = tail.repeats;
                key.start_frame = tail.start_frame;
                outTrack.anim_keys.push_back(std::move(key));
            }
            break;
        }
        case 0x002A: {
            MovieSliceReader sub(data, pStart, pEnd);
            int32_t count = 0;
            if (!sub.Read(count) || count < 0 || count > 100000) break;
            outTrack.sound_keys.reserve(outTrack.sound_keys.size() + static_cast<size_t>(count));
            for (int32_t i = 0; i < count; ++i) {
                DiskMovieKeyBase base{};
                std::string keyName;
                std::string soundPath;
                std::string subtitleId;
                if (!sub.Read(base) ||
                    !sub.ReadString16(keyName) ||
                    !sub.ReadString16(soundPath) ||
                    !sub.ReadString16(subtitleId)) {
                    break;
                }
                RuntimeMovieSoundKey key{};
                key.start_time = std::max(0.0f, base.start_time);
                key.end_time = std::max(key.start_time, base.end_time);
                key.flags = base.flags;
                key.key_name = std::move(keyName);
                key.sound_path = std::move(soundPath);
                key.subtitle_id = std::move(subtitleId);
                outTrack.sound_keys.push_back(std::move(key));
            }
            break;
        }
        case 0x002C:
            ParseMethodKeysChunk(data, pStart, pEnd, outTrack.method_keys);
            break;
        case 0x003B:
            ParseMethodFlagsExtChunk(data, pStart, pEnd, outTrack.method_keys);
            break;
        case 0x0031: {
            MovieSliceReader sub(data, pStart, pEnd);
            int32_t count = 0;
            if (!sub.Read(count) || count < 0 || count > 100000) break;
            outTrack.vis_keys.reserve(outTrack.vis_keys.size() + static_cast<size_t>(count));
            for (int32_t i = 0; i < count; ++i) {
                DiskMovieKeyBase base{};
                std::string keyName;
                DiskMovieFlagsKeyTail tail{};
                if (!sub.Read(base) || !sub.ReadString16(keyName) || !sub.Read(tail)) {
                    break;
                }
                RuntimeMovieVisKey key{};
                key.start_time = std::max(0.0f, base.start_time);
                key.end_time = std::max(key.start_time, base.end_time);
                key.flags = base.flags;
                key.key_name = std::move(keyName);
                key.flags_xor = tail.flags_xor;
                outTrack.vis_keys.push_back(std::move(key));
            }
            break;
        }
        case 0x0050: case 0x0051: case 0x0052: case 0x0053: case 0x0054: case 0x0055: {
            // Pass 0 for 6 FX track types: 0x50=FXSequence(2), 0x51=ParticleSystem(3), 0x52=FXTrace(4),
            // 0x54=FXRain(5), 0x55=FXBlind(6), 0x53=FXFlare(7).
            // Only 0x50..0x53 (kinds 2,3,4,7) inherit CKeyFXPos (FUN_101a8310: element_name + 0x28 tail);
            // 0x54/0x55 (kinds 5,6) inherit CKeyFX directly (FUN_101a7450: base + key_name + fx_name only).
            // SRC: ChromeEngine2.c:214265-214280 (FUN_101a7450), 214521-215005 (6 FX key ctors),
            //      214871-214884 (FUN_101a8310 CKeyFXPos::Load), 215256-215346 (FX key type names),
            //      218574-218675 (FUN_101ad830), 219507-219695 (FUN_101af610..affd0), 180775-180785 (StopRain)
            uint8_t fxKind = 2;
            switch (hdr.id) {
            case 0x0050: fxKind = 2; break;
            case 0x0051: fxKind = 3; break;
            case 0x0052: fxKind = 4; break;
            case 0x0054: fxKind = 5; break;
            case 0x0055: fxKind = 6; break;
            case 0x0053: fxKind = 7; break;
            default: break;
            }
            const bool isPosFxKey = (fxKind == 2 || fxKind == 3 || fxKind == 4 || fxKind == 7);
            MovieSliceReader sub(data, pStart, pEnd);
            int32_t count = 0;
            if (!sub.Read(count) || count < 0 || count > 100000) break;
            outTrack.fx_keys.reserve(outTrack.fx_keys.size() + static_cast<size_t>(count));
            for (int32_t i = 0; i < count; ++i) {
                DiskMovieKeyBase base{};
                std::string keyName;
                std::string fxName;
                if (!sub.Read(base) ||
                    !sub.ReadString16(keyName) ||
                    !sub.ReadString16(fxName)) {
                    break;
                }
                RuntimeMovieFxKey fk{};
                fk.fx_track_kind = fxKind;
                fk.version = 0;
                fk.start_time = std::max(0.0f, base.start_time);
                fk.end_time = std::max(fk.start_time, base.end_time);
                fk.flags = base.flags;
                fk.key_name = std::move(keyName);
                fk.fx_name = std::move(fxName);
                // SRC: ChromeEngine2.c:214631 (FUN_101a7920 kind=5), 214562 (FUN_101a7870 kind=7): default +0x38 = 1
                fk.stop_on_end = (fxKind == 5 || fxKind == 7);
                if (isPosFxKey) {
                    std::string elemName;
                    DiskMovieFxKeyTail tail{};
                    if (!sub.ReadString16(elemName) || !sub.Read(tail)) {
                        break;
                    }
                    fk.element_name = std::move(elemName);
                    fk.linked_obj_id = tail.linked_obj_id;
                    std::memcpy(fk.pos_offset, tail.pos_offset, sizeof(fk.pos_offset));
                    std::memcpy(fk.up_vec, tail.up_vec, sizeof(fk.up_vec));
                    std::memcpy(fk.fwd_vec, tail.fwd_vec, sizeof(fk.fwd_vec));
                }
                outTrack.fx_keys.push_back(std::move(fk));
            }
            break;
        }
        case 0x0057: case 0x0058: case 0x0059: case 0x005A: case 0x005B: case 0x005C: {
            // Pass 1 for 6 FX track types: 1 byte stop_on_end (+0x38) per key of matching fxKind (no count header)
            // SRC: ChromeEngine2.c:214275-214278 (FUN_101a7450 pass 1), 218530-218565 & 218636-218675 (FUN_101ad830)
            uint8_t fxKind = 2;
            switch (hdr.id) {
            case 0x0057: fxKind = 2; break;
            case 0x0058: fxKind = 3; break;
            case 0x0059: fxKind = 4; break;
            case 0x005B: fxKind = 5; break;
            case 0x005C: fxKind = 6; break;
            case 0x005A: fxKind = 7; break;
            default: break;
            }
            MovieSliceReader sub(data, pStart, pEnd);
            for (auto& fk : outTrack.fx_keys) {
                if (fk.fx_track_kind != fxKind) continue;
                uint8_t flagByte = 0;
                if (!sub.Read(flagByte)) break;
                fk.stop_on_end = (flagByte != 0u);
            }
            break;
        }
        case 0x003D:
        case 0x03ED:
            break;
        default:
            ++skippedChunks;
            break;
        }
    }
}

void ParseObjectVec3SplineChunk(const uint8_t* data,
                                size_t start,
                                size_t end,
                                std::vector<RuntimeMovieVec3Key>& outKeys,
                                int32_t& outLoopMode) {
    MovieSliceReader sub(data, start, end);
    int32_t count = 0;
    if (!sub.Read(count) || count < 0 || count > 100000) {
        return;
    }
    outKeys.reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        DiskMovieKeyBase base{};
        std::string keyName;
        DiskMovieObjVec3KeyPayload payload{};
        if (!sub.Read(base) ||
            !sub.ReadString16(keyName) ||
            !sub.Read(payload)) {
            break;
        }
        RuntimeMovieVec3Key key{};
        key.time = std::max(0.0f, base.start_time);
        key.duration = std::max(0.0f, base.end_time - base.start_time);
        key.flags = base.flags;
        key.key_name = std::move(keyName);
        std::memcpy(key.value, payload.value, sizeof(key.value));
        std::memcpy(key.tangent_in, payload.tangent_in, sizeof(key.tangent_in));
        std::memcpy(key.tangent_out, payload.tangent_out, sizeof(key.tangent_out));
        key.in_type = payload.in_type;
        key.out_type = payload.out_type;
        outKeys.push_back(std::move(key));
    }

    if (sub.Remaining() >= sizeof(DiskMovieSplineFooter)) {
        DiskMovieSplineFooter footer{};
        if (sub.Read(footer)) {
            outLoopMode = footer.loop_mode;
        }
    }
}

void ParseVec3SplineChunk(const uint8_t* data,
                          size_t start,
                          size_t end,
                          std::vector<RuntimeMovieVec3Key>& outKeys,
                          int32_t& outLoopMode) {
    MovieSliceReader sub(data, start, end);
    int32_t count = 0;
    if (!sub.Read(count) || count < 0 || count > 100000) {
        return;
    }
    outKeys.reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        DiskMovieKeyBase base{};
        std::string keyName;
        DiskMovieVec3KeyPayload payload{};
        std::string objRefName;
        uint8_t useObjRef = 0;
        if (!sub.Read(base) ||
            !sub.ReadString16(keyName) ||
            !sub.Read(payload) ||
            !sub.ReadString16(objRefName) ||
            !sub.Read(useObjRef)) {
            break;
        }
        RuntimeMovieVec3Key key{};
        key.time = std::max(0.0f, base.start_time);
        key.duration = std::max(0.0f, base.end_time - base.start_time);
        key.flags = base.flags;
        key.key_name = std::move(keyName);
        std::memcpy(key.value, payload.value, sizeof(key.value));
        std::memcpy(key.tangent_in, payload.tangent_in, sizeof(key.tangent_in));
        std::memcpy(key.tangent_out, payload.tangent_out, sizeof(key.tangent_out));
        key.in_type = payload.in_type;
        key.out_type = payload.out_type;
        key.obj_ref_id = payload.obj_ref_id;
        key.obj_ref_name = std::move(objRefName);
        key.use_obj_ref = (useObjRef != 0);
        outKeys.push_back(std::move(key));
    }

    if (sub.Remaining() >= sizeof(DiskMovieSplineFooter)) {
        DiskMovieSplineFooter footer{};
        if (sub.Read(footer)) {
            outLoopMode = footer.loop_mode;
        }
    }
}

void ParseFloatSplineChunk(const uint8_t* data,
                           size_t start,
                           size_t end,
                           std::vector<RuntimeMovieFloatKey>& outKeys,
                           int32_t& outLoopMode) {
    MovieSliceReader sub(data, start, end);
    int32_t count = 0;
    if (!sub.Read(count) || count < 0 || count > 100000) {
        return;
    }
    outKeys.reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        DiskMovieKeyBase base{};
        std::string keyName;
        DiskMovieFloatKeyPayload payload{};
        if (!sub.Read(base) ||
            !sub.ReadString16(keyName) ||
            !sub.Read(payload)) {
            break;
        }
        RuntimeMovieFloatKey key{};
        key.time = std::max(0.0f, base.start_time);
        key.duration = std::max(0.0f, base.end_time - base.start_time);
        key.flags = base.flags;
        key.key_name = std::move(keyName);
        key.value = payload.value;
        key.tangent_in = payload.tangent_in;
        key.tangent_out = payload.tangent_out;
        key.in_type = payload.in_type;
        key.out_type = payload.out_type;
        outKeys.push_back(std::move(key));
    }

    if (sub.Remaining() >= sizeof(DiskMovieSplineFooter)) {
        DiskMovieSplineFooter footer{};
        if (sub.Read(footer)) {
            outLoopMode = footer.loop_mode;
        }
    }
}

void ParseCameraTrackChunk(const uint8_t* data,
                           size_t start,
                           size_t end,
                           RuntimeMovieCameraTrack& outTrack,
                           size_t& skippedChunks) {
    MovieSliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t pStart = 0;
        size_t pEnd = 0;
        if (!reader.ReadChunkHeader(hdr, pStart, pEnd)) break;

        switch (hdr.id) {
        case 0x004D: {
            MovieSliceReader sub(data, pStart, pEnd);
            DiskMovieCameraHeader camHdr{};
            if (sub.Read(camHdr)) {
                outTrack.near_clip = camHdr.near_clip;
                outTrack.far_clip = camHdr.far_clip;
                sub.ReadString16(outTrack.name);
            }
            break;
        }
        case 0x0048:
            ParseVec3SplineChunk(data, pStart, pEnd, outTrack.pos_keys, outTrack.pos_loop_mode);
            break;
        case 0x0049:
            ParseVec3SplineChunk(data, pStart, pEnd, outTrack.target_keys, outTrack.target_loop_mode);
            break;
        case 0x004A:
            ParseFloatSplineChunk(data, pStart, pEnd, outTrack.roll_keys, outTrack.roll_loop_mode);
            break;
        case 0x004B:
            ParseFloatSplineChunk(data, pStart, pEnd, outTrack.fov_keys, outTrack.fov_loop_mode);
            break;
        case 0x003D:
        case 0x03ED:
            break;
        default:
            ++skippedChunks;
            break;
        }
    }

    ComputeCameraTrackTangents(outTrack);
}

void ParseMovieChunk(const uint8_t* data,
                     size_t start,
                     size_t end,
                     RuntimeMovie& outMovie,
                     size_t& skippedChunks) {
    MovieSliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t pStart = 0;
        size_t pEnd = 0;
        if (!reader.ReadChunkHeader(hdr, pStart, pEnd)) break;

        switch (hdr.id) {
        case 0x0022: {
            MovieSliceReader sub(data, pStart, pEnd);
            sub.ReadString16(outMovie.name);
            break;
        }
        case 0x003C: {
            MovieSliceReader sub(data, pStart, pEnd);
            float dur = 0.0f;
            if (sub.Read(dur)) {
                outMovie.duration = std::max(0.0f, dur);
            }
            break;
        }
        case 0x0032:
            ParseCameraSwitcherChunk(data, pStart, pEnd, outMovie.camera_switches, outMovie.switcher_method_keys, skippedChunks);
            break;
        case 0x004C: {
            RuntimeMovieCameraTrack track{};
            ParseCameraTrackChunk(data, pStart, pEnd, track, skippedChunks);
            outMovie.cameras.push_back(std::move(track));
            break;
        }
        case 0x0036:
        case 0x0038: {
            // SRC: ChromeEngine2.c:222549-222635 (FUN_101b5950/FUN_101b5ae0), 221492-221565 (FUN_101b3c30/3e10)
            RuntimeMovieLightTrack lt{};
            lt.is_spot_or_trs = (hdr.id == 0x0038);
            MovieSliceReader subReader(data, pStart, pEnd);
            while (!subReader.AtEnd()) {
                DiskMapChunkHeader lh{};
                size_t lpStart = 0, lpEnd = 0;
                if (!subReader.ReadChunkHeader(lh, lpStart, lpEnd)) break;
                switch (lh.id) {
                case 0x0037: {
                    if (lpEnd - lpStart >= sizeof(DiskMovieLightFlags0x37)) {
                        DiskMovieLightFlags0x37 lf{};
                        std::memcpy(&lf, data + lpStart, sizeof(lf));
                        lt.is_directional = (lf.is_directional != 0);
                        lt.is_sun = (lf.is_sun != 0);
                    }
                    break;
                }
                case 0x0025:
                    ParseObjectVec3SplineChunk(data, lpStart, lpEnd, lt.pos_spline.keys, lt.pos_spline.loop_mode);
                    ComputeVec3Tangents(lt.pos_spline.keys, lt.pos_spline.loop_mode);
                    break;
                case 0x0026:
                    ParseObjectVec3SplineChunk(data, lpStart, lpEnd, lt.rot_spline.keys, lt.rot_spline.loop_mode);
                    ComputeVec3Tangents(lt.rot_spline.keys, lt.rot_spline.loop_mode);
                    break;
                case 0x0027:
                    ParseObjectVec3SplineChunk(data, lpStart, lpEnd, lt.color_spline.keys, lt.color_spline.loop_mode);
                    ComputeVec3Tangents(lt.color_spline.keys, lt.color_spline.loop_mode);
                    break;
                case 0x0031: {
                    MovieSliceReader vsub(data, lpStart, lpEnd);
                    int32_t vcnt = 0;
                    if (vsub.Read(vcnt) && vcnt > 0 && vcnt <= 100000) {
                        for (int32_t i = 0; i < vcnt; ++i) {
                            DiskMovieKeyBase base{};
                            std::string kname;
                            DiskMovieFlagsKeyTail tail{};
                            if (!vsub.Read(base) || !vsub.ReadString16(kname) || !vsub.Read(tail)) break;
                            RuntimeMovieVisKey vk{};
                            vk.start_time = std::max(0.0f, base.start_time);
                            vk.end_time = std::max(vk.start_time, base.end_time);
                            vk.flags = base.flags;
                            vk.key_name = std::move(kname);
                            vk.flags_xor = tail.flags_xor;
                            lt.enable_keys.push_back(std::move(vk));
                        }
                    }
                    break;
                }
                case 0x0039:
                case 0x003D:
                case 0x03ED:
                    break;
                default:
                    ++skippedChunks;
                    break;
                }
            }
            outMovie.light_tracks.push_back(std::move(lt));
            break;
        }
        case 0x0034: {
            RuntimeMovieObjectTrack track{};
            ParseObjectTrackChunk(data, pStart, pEnd, track, skippedChunks);
            outMovie.object_tracks.push_back(std::move(track));
            break;
        }
        case 0x003D:
        case 0x03ED:
            break;
        default:
            ++skippedChunks;
            break;
        }
    }
}

void ComputeVec3Tangents(std::vector<RuntimeMovieVec3Key>& keys, int32_t loopMode) {
    // SRC: ChromeEngine2.c:220756-220960 (FUN_101b29b0: tangent types 0..5 including CopyOther=5, loop_mode == 2 wrap)
    const size_t n = keys.size();
    if (n == 0) return;
    if (n == 1) {
        for (int c = 0; c < 3; ++c) {
            keys[0].hermite_in[c] = 0.0f;
            keys[0].hermite_out[c] = 0.0f;
        }
        return;
    }

    const bool wrapLoop = (loopMode == 2);
    for (size_t i = 0; i < n; ++i) {
        const RuntimeMovieVec3Key* prev = (i > 0) ? &keys[i - 1] : (wrapLoop ? &keys[n - 1] : nullptr);
        const RuntimeMovieVec3Key* next = (i + 1 < n) ? &keys[i + 1] : (wrapLoop ? &keys[0] : nullptr);
        RuntimeMovieVec3Key& cur = keys[i];

        const float tCur = cur.time;
        float tPrev = prev ? prev->time : (2.0f * tCur - next->time);
        float tNext = next ? next->time : (2.0f * tCur - prev->time);
        if (wrapLoop && i == 0 && prev == &keys[n - 1] && tPrev >= tCur) {
            const float span = std::max(1e-4f, keys[n - 1].time - keys[0].time);
            tPrev = tCur - (span / static_cast<float>(n));
        }
        if (wrapLoop && i + 1 == n && next == &keys[0] && tNext <= tCur) {
            const float span = std::max(1e-4f, keys[n - 1].time - keys[0].time);
            tNext = tCur + (span / static_cast<float>(n));
        }
        const float denom = tNext - tPrev;
        const float wIn = (std::fabs(denom) > 1e-6f) ? ((tCur - tPrev) / denom) : 0.5f;
        const float wOut = (std::fabs(denom) > 1e-6f) ? ((tNext - tCur) / denom) : 0.5f;

        for (int c = 0; c < 3; ++c) {
            float dIn = 0.0f;
            if (prev != nullptr) {
                switch (cur.in_type) {
                case 0: // Smooth
                    if (next) dIn = next->value[c] - prev->value[c];
                    else dIn = cur.value[c] - prev->value[c];
                    break;
                case 1:
                case 3: // Linear / Step-Linear
                    dIn = cur.value[c] - prev->value[c];
                    break;
                case 2: // Flat
                    dIn = 0.0f;
                    break;
                case 4: // Custom
                    dIn = cur.value[c] - cur.tangent_in[c];
                    break;
                case 5: // CopyOther — resolved after dOut
                    dIn = 0.0f;
                    break;
                default:
                    dIn = next ? (next->value[c] - prev->value[c]) : (cur.value[c] - prev->value[c]);
                    break;
                }
            }

            float dOut = 0.0f;
            if (next != nullptr) {
                switch (cur.out_type) {
                case 0: // Smooth
                    if (prev) dOut = next->value[c] - prev->value[c];
                    else dOut = next->value[c] - cur.value[c];
                    break;
                case 1:
                case 3: // Linear / Step-Linear
                    dOut = next->value[c] - cur.value[c];
                    break;
                case 2: // Flat
                    dOut = 0.0f;
                    break;
                case 4: // Custom
                    dOut = cur.value[c] - cur.tangent_out[c];
                    break;
                case 5: // CopyOther — resolved below
                    dOut = 0.0f;
                    break;
                default:
                    dOut = prev ? (next->value[c] - prev->value[c]) : (next->value[c] - cur.value[c]);
                    break;
                }
            }

            // Type 5: symmetric CopyOther tangent (SRC: ChromeEngine2.c:220890-220945 FUN_101b29b0)
            if (cur.in_type == 5) {
                dIn = dOut;
            }
            if (cur.out_type == 5) {
                dOut = dIn;
            }

            cur.hermite_in[c] = dIn * wIn;
            cur.hermite_out[c] = dOut * wOut;
        }
    }
}

void ComputeFloatTangents(std::vector<RuntimeMovieFloatKey>& keys) {
    const size_t n = keys.size();
    if (n == 0) return;
    if (n == 1) {
        keys[0].hermite_in = 0.0f;
        keys[0].hermite_out = 0.0f;
        return;
    }

    for (size_t i = 0; i < n; ++i) {
        const RuntimeMovieFloatKey* prev = (i > 0) ? &keys[i - 1] : nullptr;
        const RuntimeMovieFloatKey* next = (i + 1 < n) ? &keys[i + 1] : nullptr;
        RuntimeMovieFloatKey& cur = keys[i];

        const float tCur = cur.time;
        const float tPrev = prev ? prev->time : (2.0f * tCur - next->time);
        const float tNext = next ? next->time : (2.0f * tCur - prev->time);
        const float denom = tNext - tPrev;
        const float wIn = (std::fabs(denom) > 1e-6f) ? ((tCur - tPrev) / denom) : 0.5f;
        const float wOut = (std::fabs(denom) > 1e-6f) ? ((tNext - tCur) / denom) : 0.5f;

        float dIn = 0.0f;
        switch (cur.in_type) {
        case 0:
            if (prev && next) dIn = next->value - prev->value;
            else if (prev) dIn = cur.value - prev->value;
            else if (next) dIn = next->value - cur.value;
            break;
        case 1:
        case 3:
            if (prev) dIn = cur.value - prev->value;
            break;
        case 2:
            dIn = 0.0f;
            break;
        case 4:
            dIn = cur.value - cur.tangent_in;
            break;
        default:
            if (prev && next) dIn = next->value - prev->value;
            else if (prev) dIn = cur.value - prev->value;
            break;
        }

        float dOut = 0.0f;
        switch (cur.out_type) {
        case 0:
            if (prev && next) dOut = next->value - prev->value;
            else if (next) dOut = next->value - cur.value;
            else if (prev) dOut = cur.value - prev->value;
            break;
        case 1:
        case 3:
            if (next) dOut = next->value - cur.value;
            break;
        case 2:
            dOut = 0.0f;
            break;
        case 4:
            dOut = cur.value - cur.tangent_out;
            break;
        default:
            if (prev && next) dOut = next->value - prev->value;
            else if (next) dOut = next->value - cur.value;
            break;
        }

        cur.hermite_in = dIn * wIn;
        cur.hermite_out = dOut * wOut;
    }
}

void EvaluateVec3Spline(const std::vector<RuntimeMovieVec3Key>& keys, float timeSec, float outVal[3]) {
    if (keys.empty()) {
        outVal[0] = outVal[1] = outVal[2] = 0.0f;
        return;
    }
    if (keys.size() == 1 || timeSec <= keys.front().time) {
        std::memcpy(outVal, keys.front().value, sizeof(float) * 3);
        return;
    }
    if (timeSec >= keys.back().time) {
        std::memcpy(outVal, keys.back().value, sizeof(float) * 3);
        return;
    }

    size_t idx = 0;
    while (idx + 1 < keys.size() && keys[idx + 1].time < timeSec) {
        ++idx;
    }
    const RuntimeMovieVec3Key& k0 = keys[idx];
    const RuntimeMovieVec3Key& k1 = keys[idx + 1];
    const float span = k1.time - k0.time;
    if (span <= 1e-6f) {
        std::memcpy(outVal, k0.value, sizeof(float) * 3);
        return;
    }

    const float u = std::clamp((timeSec - k0.time) / span, 0.0f, 1.0f);
    const float u2 = u * u;
    const float u3 = u2 * u;
    const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
    const float h10 = u3 - 2.0f * u2 + u;
    const float h01 = -2.0f * u3 + 3.0f * u2;
    const float h11 = u3 - u2;

    for (int c = 0; c < 3; ++c) {
        outVal[c] = h00 * k0.value[c] +
                    h10 * k0.hermite_out[c] +
                    h01 * k1.value[c] +
                    h11 * k1.hermite_in[c];
    }
}

float EvaluateFloatSpline(const std::vector<RuntimeMovieFloatKey>& keys, float timeSec, float defaultVal) {
    if (keys.empty()) {
        return defaultVal;
    }
    if (keys.size() == 1 || timeSec <= keys.front().time) {
        return keys.front().value;
    }
    if (timeSec >= keys.back().time) {
        return keys.back().value;
    }

    size_t idx = 0;
    while (idx + 1 < keys.size() && keys[idx + 1].time < timeSec) {
        ++idx;
    }
    const RuntimeMovieFloatKey& k0 = keys[idx];
    const RuntimeMovieFloatKey& k1 = keys[idx + 1];
    const float span = k1.time - k0.time;
    if (span <= 1e-6f) {
        return k0.value;
    }

    const float u = std::clamp((timeSec - k0.time) / span, 0.0f, 1.0f);
    const float u2 = u * u;
    const float u3 = u2 * u;
    const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
    const float h10 = u3 - 2.0f * u2 + u;
    const float h01 = -2.0f * u3 + 3.0f * u2;
    const float h11 = u3 - u2;

    return h00 * k0.value +
           h10 * k0.hermite_out +
           h01 * k1.value +
           h11 * k1.hermite_in;
}

} // namespace

bool ParseMovieManagerChunk(const uint8_t* data,
                            size_t start,
                            size_t end,
                            std::vector<RuntimeMovie>& outMovies,
                            size_t& skippedChunks,
                            const MovieVirtualObjectChunkCallback& onVirtualObjectChunk) {
    MovieSliceReader reader(data, start, end);
    while (!reader.AtEnd()) {
        DiskMapChunkHeader hdr{};
        size_t pStart = 0;
        size_t pEnd = 0;
        if (!reader.ReadChunkHeader(hdr, pStart, pEnd)) {
            return false;
        }
        switch (hdr.id) {
        case 0x0021: {
            RuntimeMovie movie{};
            ParseMovieChunk(data, pStart, pEnd, movie, skippedChunks);
            outMovies.push_back(std::move(movie));
            break;
        }
        case 0x167A: {
            // Movie-owned virtual objects (CMovieManager+0x370, e.g. FX emitter helpers)
            // SRC: ChromeEngine2.c:227189-227193 (FUN_101bd940), 225546-225595 (FUN_101ba390 FindObject)
            if (onVirtualObjectChunk) {
                onVirtualObjectChunk(pStart, pEnd);
            } else {
                ++skippedChunks;
            }
            break;
        }
        case 0x003D:
        case 0x03ED:
            break;
        default:
            ++skippedChunks;
            break;
        }
    }
    return true;
}

void ComputeCameraTrackTangents(RuntimeMovieCameraTrack& track) {
    ComputeVec3Tangents(track.pos_keys, 0);
    ComputeVec3Tangents(track.target_keys, 0);
    ComputeFloatTangents(track.roll_keys);
    ComputeFloatTangents(track.fov_keys);
}

void ComputeMovieVec3Tangents(std::vector<RuntimeMovieVec3Key>& keys, int32_t loopMode) {
    ComputeVec3Tangents(keys, loopMode);
}

const RuntimeMovie* FindMovieByName(const std::vector<RuntimeMovie>& movies, const std::string& name) {
    const std::string target = ToLowerAscii(name);
    for (const auto& m : movies) {
        if (ToLowerAscii(m.name) == target) {
            return &m;
        }
    }
    return nullptr;
}

bool EvaluateMovieVec3Spline(const RuntimeMovieVec3Spline& spline, float timeSec, float outVal[3]) {
    if (spline.keys.empty()) {
        return false;
    }
    EvaluateVec3Spline(spline.keys, std::max(0.0f, timeSec), outVal);
    return true;
}

void EvaluateVec3SplineResolved(const std::vector<RuntimeMovieVec3Key>& keys,
                                float timeSec,
                                const MovieKeyPointResolver& resolver,
                                float outVal[3]) {
    // SRC: ChromeEngine2.c:220756-220960 (FUN_101b29b0 CMovieSplineVectorLinked::CalcTangents)
    if (!resolver) {
        EvaluateVec3Spline(keys, timeSec, outVal);
        return;
    }
    if (keys.empty()) {
        outVal[0] = outVal[1] = outVal[2] = 0.0f;
        return;
    }
    const size_t n = keys.size();
    std::vector<std::array<float, 3>> worldPts(n);
    for (size_t i = 0; i < n; ++i) {
        resolver(keys[i].value, keys[i].obj_ref_id, keys[i].obj_ref_name, keys[i].use_obj_ref, worldPts[i].data());
    }
    if (n == 1 || timeSec <= keys.front().time) {
        std::memcpy(outVal, worldPts.front().data(), sizeof(float) * 3);
        return;
    }
    if (timeSec >= keys.back().time) {
        std::memcpy(outVal, worldPts.back().data(), sizeof(float) * 3);
        return;
    }

    size_t seg = 0;
    for (size_t i = 0; i + 1 < n; ++i) {
        if (timeSec >= keys[i].time && timeSec <= keys[i + 1].time) {
            seg = i;
            break;
        }
    }

    const float dt = keys[seg + 1].time - keys[seg].time;
    if (dt <= 1e-6f) {
        std::memcpy(outVal, worldPts[seg].data(), sizeof(float) * 3);
        return;
    }

    auto computeTangent = [&](size_t idx, float outTan[3]) {
        if (n < 2) {
            outTan[0] = outTan[1] = outTan[2] = 0.0f;
            return;
        }
        if (idx == 0) {
            for (int c = 0; c < 3; ++c) outTan[c] = worldPts[1][c] - worldPts[0][c];
        } else if (idx + 1 == n) {
            for (int c = 0; c < 3; ++c) outTan[c] = worldPts[n - 1][c] - worldPts[n - 2][c];
        } else {
            for (int c = 0; c < 3; ++c) outTan[c] = 0.5f * (worldPts[idx + 1][c] - worldPts[idx - 1][c]);
        }
    };

    float t0[3], t1[3];
    computeTangent(seg, t0);
    computeTangent(seg + 1, t1);

    const float u = std::clamp((timeSec - keys[seg].time) / dt, 0.0f, 1.0f);
    const float u2 = u * u;
    const float u3 = u2 * u;
    const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
    const float h10 = u3 - 2.0f * u2 + u;
    const float h01 = -2.0f * u3 + 3.0f * u2;
    const float h11 = u3 - u2;
    for (int c = 0; c < 3; ++c) {
        outVal[c] = h00 * worldPts[seg][c] + h10 * t0[c] + h01 * worldPts[seg + 1][c] + h11 * t1[c];
    }
}

RuntimeMovieCameraSample EvaluateMovieAtTime(const RuntimeMovie& movie,
                                             float timeSec,
                                             const MovieKeyPointResolver& resolver) {
    RuntimeMovieCameraSample sample{};
    if (movie.cameras.empty()) {
        return sample;
    }

    const float t = std::max(0.0f, timeSec);

    auto findTrack = [&](const std::string& camName) -> const RuntimeMovieCameraTrack* {
        if (camName.empty()) return nullptr;
        const std::string targetLower = ToLowerAscii(camName);
        for (const auto& cam : movie.cameras) {
            if (ToLowerAscii(cam.name) == targetLower) {
                return &cam;
            }
        }
        return nullptr;
    };

    auto sampleTrack = [&](const RuntimeMovieCameraTrack& trk, float evalTime) -> RuntimeMovieCameraSample {
        RuntimeMovieCameraSample s{};
        EvaluateVec3SplineResolved(trk.pos_keys, evalTime, resolver, s.pos);
        EvaluateVec3SplineResolved(trk.target_keys, evalTime, resolver, s.target);
        if (!resolver) {
            if (!trk.pos_keys.empty()) {
                s.pos_obj_ref_id = trk.pos_keys.front().obj_ref_id;
            }
            if (!trk.target_keys.empty()) {
                s.target_obj_ref_id = trk.target_keys.front().obj_ref_id;
            }
        }
        s.roll_deg = EvaluateFloatSpline(trk.roll_keys, evalTime, 0.0f);
        s.fov_deg = EvaluateFloatSpline(trk.fov_keys, evalTime, 75.0f);
        s.near_clip = (trk.near_clip > 0.01f) ? trk.near_clip : 1.0f;
        s.far_clip = (trk.far_clip > s.near_clip) ? trk.far_clip : 10000.0f;
        s.active_camera_name = trk.name;
        s.valid = true;
        return s;
    };

    // Resolve active camera switch from 0x0024/0x002E:
    // SRC: ChromeEngine2.dll:0x101AA040-0x101AA0A4 (CMKCameraSwitcherTrack::Evaluate:
    //      selects key with start_time <= t < end_time and lowest int32 priority (+0x38);
    //      hard cut only — no blending between cameras)
    //      ChromeEngine2.c:227617-227637 (FUN_101be410: null active key restores level view)
    int activeIdx = -1;
    int32_t bestPriority = std::numeric_limits<int32_t>::max();
    for (int i = 0; i < static_cast<int>(movie.camera_switches.size()); ++i) {
        const auto& sw = movie.camera_switches[static_cast<size_t>(i)];
        if (sw.start_time <= t && t < sw.end_time) {
            if (sw.priority < bestPriority) {
                bestPriority = sw.priority;
                activeIdx = i;
            }
        }
    }

    const RuntimeMovieCameraTrack* track = nullptr;
    float evalTime = t;
    if (activeIdx >= 0) {
        const auto& sw = movie.camera_switches[static_cast<size_t>(activeIdx)];
        track = findTrack(sw.camera_name);
        // SRC: ChromeEngine2.dll:0x101B7CE5-0x101B7D1A (CMovie::Update:
        //      calls activeCameraTrack->Update(curTime - activeKey->delay_sec, prevTime - activeKey->delay_sec, 0))
        evalTime = t - sw.delay_sec;
    } else if (movie.camera_switches.empty()) {
        track = &movie.cameras.front();
    } else {
        return sample;
    }
    if (track == nullptr) {
        return sample;
    }

    sample = sampleTrack(*track, evalTime);
    return sample;
}

void RuntimeMoviePlayer::SetMovies(const std::vector<RuntimeMovie>* movies) {
    movies_ = movies;
    activeMovie_ = nullptr;
    currentTime_ = 0.0f;
    playing_ = false;
    looping_ = false;
    finished_ = false;
}

bool RuntimeMoviePlayer::PlayMovie(const std::string& filmName, bool loop) {
    if (movies_ == nullptr) {
        return false;
    }
    const RuntimeMovie* found = FindMovieByName(*movies_, filmName);
    if (found == nullptr) {
        return false;
    }
    activeMovie_ = found;
    currentTime_ = 0.0f;
    playing_ = true;
    looping_ = loop;
    finished_ = false;
    return true;
}

void RuntimeMoviePlayer::StopMovie() {
    playing_ = false;
    looping_ = false;
    finished_ = false;
}

const std::string& RuntimeMoviePlayer::ActiveMovieName() const {
    return activeMovie_ ? activeMovie_->name : emptyName_;
}

float RuntimeMoviePlayer::GetMovieLength(const std::string& filmName) const {
    if (movies_ == nullptr) return 0.0f;
    const RuntimeMovie* found = FindMovieByName(*movies_, filmName);
    return found ? found->duration : 0.0f;
}

RuntimeMovieCameraSample RuntimeMoviePlayer::EvaluateCamera(float dtSeconds) {
    if (activeMovie_ == nullptr) {
        return {};
    }
    if (playing_ && dtSeconds > 0.0f) {
        currentTime_ += dtSeconds;
        const float dur = activeMovie_->duration;
        if (dur > 1e-4f && currentTime_ >= dur) {
            if (looping_) {
                currentTime_ = std::fmod(currentTime_, dur);
            } else {
                currentTime_ = dur;
                playing_ = false;
                finished_ = true;
            }
        }
    }
    return EvaluateMovieAtTime(*activeMovie_, currentTime_);
}

RuntimeMovieCameraSample RuntimeMoviePlayer::SampleCurrent(const MovieKeyPointResolver& resolver) const {
    if (activeMovie_ == nullptr) {
        return {};
    }
    return EvaluateMovieAtTime(*activeMovie_, currentTime_, resolver);
}

} // namespace chrome::level
