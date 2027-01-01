#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace chrome::level {

#pragma pack(push, 1)

// Common key header (FUN_101a9110); always followed by DiskString16 (uint16_t len + ASCII)
struct DiskMovieKeyBase {
    float    start_time; // +0x00: start time in seconds (clamp >= 0.0f)
    float    end_time;   // +0x04: ABSOLUTE end time in seconds!
    uint32_t flags;      // +0x08: key flags mask
};
static_assert(sizeof(DiskMovieKeyBase) == 0x0C);

// Chunk 0x002E: Pass 1 for CameraSwitcher 0x0024 keys (8 B per key)
// SRC: ChromeEngine2.c:216595-216613 (FUN_101aa5e0: +0x38 int32 priority, +0x3c float delay_frames * 0.033333335f),
//      ChromeEngine2.c:216542 (FUN_101aa410: "Delay time : %5.3f"),
//      ChromeEngine2.dll:0x101AA040-0x101AA0A4 (CMKCameraSwitcherTrack::Evaluate: lowest priority wins on overlap),
//      ChromeEngine2.dll:0x101B7CE5-0x101B7D1A (CMovie::Update: evaluates active camera track at curTime - delay_sec)
struct DiskMovieCamSwitchExt {
    int32_t priority;     // +0x00 (C++ +0x38): overlap priority (lowest int32 wins)
    float   delay_frames; // +0x04 (C++ +0x3C): camera time offset in frames; runtime * 0.033333335f
};
static_assert(sizeof(DiskMovieCamSwitchExt) == 0x08);

// Chunk 0x0028: tail of animation key after DiskMovieKeyBase + key_name + element_name + anim_name
// SRC: ChromeEngine2.c:216162-216165 (FUN_101a98b0), 216226-216240 (FUN_101a9d70), 216304 (FUN_101a9e40)
struct DiskMovieAnimKeyTail {
    float   fps;         // +0x00 (C++ +0x48): animation playback frequency in fps (default 30.0f)
    int32_t repeats;     // +0x04 (C++ +0x4C): repeat count (default 1; <0 = infinite loop)
    float   start_frame; // +0x08 (C++ +0x50): initial frame offset within sequence (default 0.0f)
};
static_assert(sizeof(DiskMovieAnimKeyTail) == 0x0C);

// Chunk 0x0031: tail of visibility flags key after DiskMovieKeyBase + key_name (FUN_101ab930)
struct DiskMovieFlagsKeyTail {
    uint32_t flags_xor;  // +0x00: bit 0 = "Object invisible" (XOR with default track mask)
};
static_assert(sizeof(DiskMovieFlagsKeyTail) == 0x04);

// Chunks 0x0050..0x0053 (CKeyFXPos subclasses): tail after DiskMovieKeyBase + key_name + fx_name + element_name
// SRC: ChromeEngine2.c:214521-215005 (6 FX key ctors), 214713 (FUN_101a79e0), 214871-214884 (FUN_101a8310 CKeyFXPos::Load pass 0)
struct DiskMovieFxKeyTail {
    int32_t linked_obj_id; // +0x48: target ControlObject/MeshObject map ID (-1 = none, FUN_101a7d30)
    float   pos_offset[3]; // +0x5C: local position offset in target/element space
    float   up_vec[3];     // +0x68: local up/normal vector
    float   fwd_vec[3];    // +0x74: local forward vector
};
static_assert(sizeof(DiskMovieFxKeyTail) == 0x28);

// Chunk 0x0035: object reference bound to track 0x0034 (FUN_101ba900) when by_name == 0
struct DiskMovieObjectRefById {
    uint8_t  by_name;    // +0x00: == 0
    uint32_t object_id;  // +0x01: matches chunk 0x0014 object_id in .map
};
static_assert(sizeof(DiskMovieObjectRefById) == 0x05);

// Chunk 0x0056: parent object ID after 1-byte by_name == 0 (FUN_101ba900)
// SRC: ChromeEngine2.c:225681-225712 (FUN_101ba900)
struct DiskMovieParentById {
    uint32_t parent_object_id;
};
static_assert(sizeof(DiskMovieParentById) == 0x04);

// Chunk 0x0037: directional/sun flags inside CMovieTrackLight 0x0036 (FUN_101b5ae0)
// SRC: ChromeEngine2.c:222618-222630 (FUN_101b5ae0)
struct DiskMovieLightFlags0x37 {
    uint8_t is_directional; // +0x55c
    uint8_t is_sun;         // +0x55d
};
static_assert(sizeof(DiskMovieLightFlags0x37) == 0x02);

// Fixed prefix of chunk 0x004D (FUN_101b0fb0); followed by DiskString16 camera_name
struct DiskMovieCameraHeader {
    float near_clip;    // +0x00 (e.g. 10.0f for CamMenuStart, 1.0f for CamMainMenuST)
    float far_clip;     // +0x04 (e.g. 10000.0f)
};
static_assert(sizeof(DiskMovieCameraHeader) == 0x08);

// Fixed payload of Camera Vec3 key (0x0048 / 0x0049, FUN_101ab370) after DiskMovieKeyBase + DiskString16(key_name)
struct DiskMovieVec3KeyPayload {
    float   value[3];       // +0x00
    float   tangent_in[3];  // +0x0C
    float   tangent_out[3]; // +0x18
    int8_t  in_type;        // +0x24 (0=Smooth/Auto, 1/3=Linear, 2=Flat/0, 4=Custom)
    int8_t  out_type;       // +0x25
    int32_t obj_ref_id;     // +0x26
    // Followed by: DiskString16 obj_ref_name + uint8_t use_obj_ref (1 B)
};
static_assert(sizeof(DiskMovieVec3KeyPayload) == 0x2A);

// Fixed payload of Object TRS Vec3 key (0x0025 / 0x0026 / 0x0027) after DiskMovieKeyBase + DiskString16(key_name)
// Total key size with empty key_name: 12 + 2 + 38 = 52 bytes (verified on F00-01.map & F01-00.map)
struct DiskMovieObjVec3KeyPayload {
    float   value[3];       // +0x00
    float   tangent_in[3];  // +0x0C
    float   tangent_out[3]; // +0x18
    int8_t  in_type;        // +0x24
    int8_t  out_type;       // +0x25
};
static_assert(sizeof(DiskMovieObjVec3KeyPayload) == 0x26);

// Fixed payload of Float key (0x004A / 0x004B, FUN_101b1d40) after DiskMovieKeyBase + DiskString16(key_name)
struct DiskMovieFloatKeyPayload {
    float  value;       // +0x00
    float  tangent_in;  // +0x04
    float  tangent_out; // +0x08
    int8_t in_type;     // +0x0C
    int8_t out_type;    // +0x0D
};
static_assert(sizeof(DiskMovieFloatKeyPayload) == 0x0E);

// Spline chunk footer (pass param_2 == 100 in FUN_101b1ce0 / FUN_101b2700)
struct DiskMovieSplineFooter {
    int32_t param_a;    // +0x00
    int32_t loop_mode;  // +0x04 (2 == closed loop)
};
static_assert(sizeof(DiskMovieSplineFooter) == 0x08);

#pragma pack(pop)

struct RuntimeMovieVec3Key {
    float   time = 0.0f;
    float   duration = 0.0f;
    uint32_t flags = 0;
    std::string key_name;
    float   value[3] = {0.0f, 0.0f, 0.0f};
    float   tangent_in[3] = {0.0f, 0.0f, 0.0f};
    float   tangent_out[3] = {0.0f, 0.0f, 0.0f};
    int8_t  in_type = 0;
    int8_t  out_type = 0;
    int32_t obj_ref_id = 0;
    std::string obj_ref_name;
    bool    use_obj_ref = false;
    // Computed Hermite tangents (FUN_101b29b0):
    float   hermite_in[3] = {0.0f, 0.0f, 0.0f};
    float   hermite_out[3] = {0.0f, 0.0f, 0.0f};
};

struct RuntimeMovieFloatKey {
    float   time = 0.0f;
    float   duration = 0.0f;
    uint32_t flags = 0;
    std::string key_name;
    float   value = 0.0f;
    float   tangent_in = 0.0f;
    float   tangent_out = 0.0f;
    int8_t  in_type = 0;
    int8_t  out_type = 0;
    // Computed Hermite tangents (FUN_101b29b0):
    float   hermite_in = 0.0f;
    float   hermite_out = 0.0f;
};

struct RuntimeMovieCameraTrack {
    std::string name;
    float near_clip = 1.0f;
    float far_clip = 10000.0f;
    std::vector<RuntimeMovieVec3Key>  pos_keys;
    std::vector<RuntimeMovieVec3Key>  target_keys;
    std::vector<RuntimeMovieFloatKey> roll_keys;
    std::vector<RuntimeMovieFloatKey> fov_keys;
    int32_t pos_loop_mode = 0;
    int32_t target_loop_mode = 0;
    int32_t roll_loop_mode = 0;
    int32_t fov_loop_mode = 0;
};

struct RuntimeMovieCameraSwitch {
    float       start_time = 0.0f;
    float       end_time = 0.0f;
    uint32_t    flags = 0;
    std::string key_name;
    std::string camera_name;
    int32_t     priority = 0;      // C++ +0x38: lowest int32 wins on overlap (ChromeEngine2.dll:0x101AA085)
    float       delay_sec = 0.0f;  // C++ +0x3C: delay_frames * (1.0f / 30.0f); camera eval time = t - delay_sec
};

struct RuntimeMovieVec3Spline {
    std::vector<RuntimeMovieVec3Key> keys;
    int32_t loop_mode = 0;
};

struct RuntimeMovieAnimKey {
    float       start_time = 0.0f;
    float       end_time = 0.0f;
    uint32_t    flags = 0;
    std::string key_name;
    std::string element_name; // e.g. "Bip01", "DPodwozie"
    std::string anim_name;    // e.g. "Huey_Breath", "Bez_podwozia"
    float       fps = 30.0f;
    int32_t     repeats = 1;
    float       start_frame = 0.0f;
};

struct RuntimeMovieSoundKey {
    float       start_time = 0.0f;
    float       end_time = 0.0f;
    uint32_t    flags = 0;
    std::string key_name;
    std::string sound_path;   // e.g. ".\data\Sounds\Others\F00-010-010.ogg"
    std::string subtitle_id;  // e.g. "&F00-010-010&"
};

struct RuntimeMovieMethodKey {
    float       start_time = 0.0f;
    float       end_time = 0.0f;
    uint32_t    flags = 0;
    std::string key_name;
    std::string method_name;  // e.g. "Start", "ShowTextLevel01"
    uint8_t     flag = 0;     // from chunk 0x003B
};

struct RuntimeMovieVisKey {
    float       start_time = 0.0f;
    float       end_time = 0.0f;
    uint32_t    flags = 0;
    std::string key_name;
    uint32_t    flags_xor = 0; // bit 0 = "Object invisible", bit 2 = shadow flag 0x1000
};

// SRC: ChromeEngine2.c:214265-214280 (FUN_101a7450 CKeyFX::Load), 214521-215005 (6 FX key ctors),
//      214871-214884 (FUN_101a8310 CKeyFXPos::Load), 215256-215346 (FX key type names),
//      218574-218675 (FUN_101ad830), 219507-219695 (FUN_101af610..affd0), 180775-180785 (CFXRainManager::StopRain)
// fx_track_kind: 2=FXSequence(0x50/57,+0x1c), 3=ParticleSystem(0x51/58,+0x34), 4=FXTrace(0x52/59,+0x28),
//                5=FXRain(0x54/5B,+0x30), 6=FXBlind(0x55/5C,+0x2c), 7=FXFlare(0x53/5A,+0x38)
struct RuntimeMovieFxKey {
    uint8_t     fx_track_kind = 2;
    uint8_t     version = 0;
    float       start_time = 0.0f;
    float       end_time = 0.0f;
    uint32_t    flags = 0;
    std::string key_name;
    std::string fx_name;
    std::string element_name;
    int32_t     linked_obj_id = -1;
    float       pos_offset[3] = {0.0f, 0.0f, 0.0f};
    float       up_vec[3]     = {0.0f, 1.0f, 0.0f};
    float       fwd_vec[3]    = {0.0f, 0.0f, 1.0f};
    bool        stop_on_end   = false;
};

// SRC: ChromeEngine2.c:222549-222635 (FUN_101b5950/FUN_101b5ae0), 221492-221565 (FUN_101b3c30/3e10)
struct RuntimeMovieLightTrack {
    bool                           is_spot_or_trs = false; // 0x0038 vs 0x0036
    bool                           is_directional = false; // chunk 0x0037 +0x55c
    bool                           is_sun = false;         // chunk 0x0037 +0x55d
    RuntimeMovieVec3Spline         pos_spline;
    RuntimeMovieVec3Spline         rot_spline;
    RuntimeMovieVec3Spline         color_spline;
    std::vector<RuntimeMovieVisKey> enable_keys;
};

struct RuntimeMovieObjectTrack {
    bool                               by_name = false;
    uint32_t                           object_id = 0; // from chunk 0x0014
    std::string                        object_name;
    // Chunk 0x0056 parent attachment (SRC: ChromeEngine2.c:225681-225712 FUN_101ba900)
    bool                               has_parent = false;
    bool                               parent_by_name = false;
    uint32_t                           parent_object_id = 0;
    std::string                        parent_object_name;
    std::string                        parent_element_name;
    RuntimeMovieVec3Spline             pos_spline;    // 0x0025
    RuntimeMovieVec3Spline             rot_spline;    // 0x0026
    RuntimeMovieVec3Spline             scale_spline;  // 0x0027
    std::vector<RuntimeMovieAnimKey>   anim_keys;     // 0x0028
    std::vector<RuntimeMovieSoundKey>  sound_keys;    // 0x002A
    std::vector<RuntimeMovieMethodKey> method_keys;   // 0x002C + 0x003B
    std::vector<RuntimeMovieVisKey>    vis_keys;      // 0x0031
    std::vector<RuntimeMovieFxKey>     fx_keys;       // 0x0050..0x005C
};

struct RuntimeMovie {
    std::string name;       // e.g. "Film01", "Film02"
    float       duration = 0.0f;
    std::vector<RuntimeMovieCameraSwitch> camera_switches;
    std::vector<RuntimeMovieMethodKey>    switcher_method_keys;
    std::vector<RuntimeMovieCameraTrack>  cameras;
    std::vector<RuntimeMovieObjectTrack>  object_tracks;
    std::vector<RuntimeMovieLightTrack>   light_tracks; // 0x0036 / 0x0038
};

struct RuntimeMovieCameraSample {
    float pos[3]    = {0.0f, 0.0f, 0.0f};
    float target[3] = {0.0f, 0.0f, 1.0f};
    float roll_deg  = 0.0f;
    float fov_deg   = 75.0f;
    float near_clip = 1.0f;
    float far_clip  = 10000.0f;
    int32_t pos_obj_ref_id = -1;     // > 0 => pos is in local space of actor with this object_id
    int32_t target_obj_ref_id = -1;  // > 0 => target is in local space of actor with this object_id
    std::string active_camera_name;
    bool  valid     = false;
};

// Callback invoked for each 0x167A movie-owned virtual object chunk inside 0x0020 (CMovieManager+0x370)
// SRC: ChromeEngine2.c:227189-227193 (FUN_101bd940), 225546-225595 (FUN_101ba390 CMovieTrackObject::FindObject)
using MovieVirtualObjectChunkCallback = std::function<void(size_t payloadStart, size_t payloadEnd)>;

// Parses root chunk 0x0020 (CMovieManager) from a .map buffer.
bool ParseMovieManagerChunk(const uint8_t* data,
                            size_t start,
                            size_t end,
                            std::vector<RuntimeMovie>& outMovies,
                            size_t& skippedChunks,
                            const MovieVirtualObjectChunkCallback& onVirtualObjectChunk = {});

// Precomputes Hermite tangents on all splines of a camera track.
void ComputeCameraTrackTangents(RuntimeMovieCameraTrack& track);

// Precomputes Hermite tangents on a Vec3 spline (loopMode == 2 wraps prev/next; tangent types 0..5).
// SRC: ChromeEngine2.c:220756-220960 (FUN_101b29b0)
void ComputeMovieVec3Tangents(std::vector<RuntimeMovieVec3Key>& keys, int32_t loopMode = 0);

// Evaluates a Vec3 Hermite spline at timeSec. Returns true if spline has >= 1 key.
bool EvaluateMovieVec3Spline(const RuntimeMovieVec3Spline& spline, float timeSec, float outVal[3]);

// Per-key world-space resolver for CMovieKeyVectorLinked (+0x74 obj_ref_id, +0x78 obj_ref_name, +0x88 use_obj_ref)
// SRC: ChromeEngine2.c:216728-216766 (FUN_101aabe0), 220828-220928 (FUN_101b29b0), 225799-225850 (FUN_101bab50)
using MovieKeyPointResolver = std::function<void(const float inPt[3],
                                                 int32_t objRefId,
                                                 const std::string& objRefName,
                                                 bool useObjRef,
                                                 float outPt[3])>;

// Evaluates a movie's active camera at time `timeSec` (optional per-key world resolver).
RuntimeMovieCameraSample EvaluateMovieAtTime(const RuntimeMovie& movie,
                                             float timeSec,
                                             const MovieKeyPointResolver& resolver = {});

// Finds a movie by name (case-insensitive).
const RuntimeMovie* FindMovieByName(const std::vector<RuntimeMovie>& movies, const std::string& name);

// Runtime controller for CMovieManager playback (Film01 -> Film02 loop, etc.).
class RuntimeMoviePlayer {
public:
    void SetMovies(const std::vector<RuntimeMovie>* movies);

    bool PlayMovie(const std::string& filmName, bool loop);
    void StopMovie();
    bool IsMoviePlaying() const { return playing_; }
    bool IsLooping() const { return looping_; }
    bool HasFinishedNonLoop() const { return finished_; }
    float CurrentTime() const { return currentTime_; }
    const std::string& ActiveMovieName() const;
    float GetMovieLength(const std::string& filmName) const;

    // Advances playback by dtSeconds and returns the evaluated camera sample.
    RuntimeMovieCameraSample EvaluateCamera(float dtSeconds);

    // Evaluates current time without advancing (optional per-key world resolver).
    RuntimeMovieCameraSample SampleCurrent(const MovieKeyPointResolver& resolver = {}) const;

private:
    const std::vector<RuntimeMovie>* movies_ = nullptr;
    const RuntimeMovie* activeMovie_ = nullptr;
    float currentTime_ = 0.0f;
    bool playing_ = false;
    bool looping_ = false;
    bool finished_ = false;
    std::string emptyName_;
};

} // namespace chrome::level
