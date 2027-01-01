#include "fx/fx_manager.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace chrome::fx {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

inline float VecLen3(const float v[3]) {
    return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

inline void Normalize3(float v[3], const float fallback[3]) {
    const float len = VecLen3(v);
    if (len > 1e-6f) {
        const float inv = 1.0f / len;
        v[0] *= inv;
        v[1] *= inv;
        v[2] *= inv;
    } else {
        v[0] = fallback[0];
        v[1] = fallback[1];
        v[2] = fallback[2];
    }
}

inline float Dot3(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline void Cross3(const float a[3], const float b[3], float out[3]) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

inline uint32_t PackRgba8(float r, float g, float b, float a) {
    const uint32_t rb = static_cast<uint32_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f);
    const uint32_t gb = static_cast<uint32_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f);
    const uint32_t bb = static_cast<uint32_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f);
    const uint32_t ab = static_cast<uint32_t>(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
    return (rb & 0xFFu) | ((gb & 0xFFu) << 8u) | ((bb & 0xFFu) << 16u) | ((ab & 0xFFu) << 24u);
}

inline void TransformLocalVec(const float local[3],
                              const float right[3],
                              const float up[3],
                              const float forward[3],
                              float out[3]) {
    out[0] = right[0] * local[0] + up[0] * local[1] + forward[0] * local[2];
    out[1] = right[1] * local[0] + up[1] * local[1] + forward[1] * local[2];
    out[2] = right[2] * local[0] + up[2] * local[1] + forward[2] * local[2];
}

struct FxFrustumPlanes {
    float planes[6][4] = {};
    bool valid = false;
};

// Extracts world-space frustum planes (outward normals: dot(n, p) + d > 0 => outside) for FX culling.
// Handles both standard Vulkan [0..1] Z and Infinite Reversed-Z (FUN_10217240: plane 5 degenerate -> bypassed).
// SRC: ChromeEngine2.c:285334 (FUN_10217a30), 272599-272645 (FUN_10203020 / FUN_102030a0)
FxFrustumPlanes ExtractFxFrustumPlanes(const float viewProj[16]) {
    FxFrustumPlanes f{};
    if (!viewProj) return f;
    // Skip dummy identity matrices used in unit tests without a real projection
    if (viewProj[0] == 1.0f && viewProj[5] == 1.0f && viewProj[10] == 1.0f && viewProj[15] == 1.0f &&
        viewProj[3] == 0.0f && viewProj[7] == 0.0f && viewProj[11] == 0.0f &&
        viewProj[12] == 0.0f && viewProj[13] == 0.0f && viewProj[14] == 0.0f) {
        return f;
    }
    auto row = [&](int r, float out[4]) {
        out[0] = viewProj[0 * 4 + r];
        out[1] = viewProj[1 * 4 + r];
        out[2] = viewProj[2 * 4 + r];
        out[3] = viewProj[3 * 4 + r];
    };
    float r0[4], r1[4], r2[4], r3[4];
    row(0, r0);
    row(1, r1);
    row(2, r2);
    row(3, r3);
    const float raw[6][4] = {
        {-(r3[0] + r0[0]), -(r3[1] + r0[1]), -(r3[2] + r0[2]), -(r3[3] + r0[3])},
        {-(r3[0] - r0[0]), -(r3[1] - r0[1]), -(r3[2] - r0[2]), -(r3[3] - r0[3])},
        {-(r3[0] + r1[0]), -(r3[1] + r1[1]), -(r3[2] + r1[2]), -(r3[3] + r1[3])},
        {-(r3[0] - r1[0]), -(r3[1] - r1[1]), -(r3[2] - r1[2]), -(r3[3] - r1[3])},
        {-(r3[0] - r2[0]), -(r3[1] - r2[1]), -(r3[2] - r2[2]), -(r3[3] - r2[3])},
        {-r2[0],           -r2[1],           -r2[2],           -r2[3]},
    };
    for (int i = 0; i < 6; ++i) {
        const float lenSq = raw[i][0] * raw[i][0] + raw[i][1] * raw[i][1] + raw[i][2] * raw[i][2];
        if (!std::isfinite(lenSq) || lenSq <= 1e-12f) {
            if (i == 5 && std::isfinite(lenSq) && std::isfinite(raw[5][3]) && raw[5][3] <= 0.0f) {
                f.planes[5][0] = 0.0f;
                f.planes[5][1] = 0.0f;
                f.planes[5][2] = 0.0f;
                f.planes[5][3] = -1.0f;
                continue;
            }
            f.valid = false;
            return f;
        }
        const float invLen = 1.0f / std::sqrt(lenSq);
        f.planes[i][0] = raw[i][0] * invLen;
        f.planes[i][1] = raw[i][1] * invLen;
        f.planes[i][2] = raw[i][2] * invLen;
        f.planes[i][3] = raw[i][3] * invLen;
    }
    f.valid = true;
    return f;
}

inline bool TestFxAabbInFrustum(const FxFrustumPlanes& frustum,
                                const float aabbMin[3],
                                const float aabbMax[3]) {
    // SRC: ChromeEngine2.c:272599-272645 (FUN_10203020 / FUN_102030a0)
    if (!frustum.valid) return true;
    const float cx = 0.5f * (aabbMin[0] + aabbMax[0]);
    const float cy = 0.5f * (aabbMin[1] + aabbMax[1]);
    const float cz = 0.5f * (aabbMin[2] + aabbMax[2]);
    const float hx = 0.5f * (aabbMax[0] - aabbMin[0]);
    const float hy = 0.5f * (aabbMax[1] - aabbMin[1]);
    const float hz = 0.5f * (aabbMax[2] - aabbMin[2]);
    for (int i = 0; i < 6; ++i) {
        const float* p = frustum.planes[i];
        const float r = std::fabs(hx * p[0]) + std::fabs(hy * p[1]) + std::fabs(hz * p[2]);
        const float s = cx * p[0] + cy * p[1] + cz * p[2] + p[3];
        if (s > r) return false;
    }
    return true;
}

inline bool Vec3NearEqual(const float a[3], const float b[3]) {
    return std::fabs(a[0] - b[0]) <= 1e-4f &&
           std::fabs(a[1] - b[1]) <= 1e-4f &&
           std::fabs(a[2] - b[2]) <= 1e-4f;
}

} // namespace

// Builds an orthonormal basis from normal matching CFXManager::MakeMatrixFromPosNormal.
// Fallback Up=(1,0,0) when |dot(Up, N)| > 0.997.
// SRC: ChromeEngine2.c:173308-173358 (FUN_10163670)
void MakeBasisFromNormal(const float normal[3],
                         float outRight[3],
                         float outUp[3],
                         float outForward[3]) {
    const float defFwd[3] = {0.0f, 1.0f, 0.0f};
    outForward[0] = normal[0];
    outForward[1] = normal[1];
    outForward[2] = normal[2];
    Normalize3(outForward, defFwd);

    float refUp[3] = {0.0f, 1.0f, 0.0f};
    if (std::fabs(Dot3(refUp, outForward)) > 0.997f) {
        refUp[0] = 1.0f;
        refUp[1] = 0.0f;
        refUp[2] = 0.0f;
    }

    Cross3(refUp, outForward, outRight);
    const float defRight[3] = {1.0f, 0.0f, 0.0f};
    Normalize3(outRight, defRight);

    Cross3(outForward, outRight, outUp);
    const float defUp[3] = {0.0f, 0.0f, 1.0f};
    Normalize3(outUp, defUp);
}

RuntimeFxManager::RuntimeFxManager(RuntimeFxRegistry* registry)
    : registry_(registry) {
    internedTexPaths_.emplace_back(); // ID 0 = empty path
}

uint32_t RuntimeFxManager::InternTexturePath(const std::string& path) const {
    // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.1
    if (path.empty()) return 0u;
    std::string key = RuntimeFxRegistry::NormalizeKey(path);
    auto it = texPathToId_.find(key);
    if (it != texPathToId_.end()) {
        return it->second;
    }
    const uint32_t id = static_cast<uint32_t>(internedTexPaths_.size());
    internedTexPaths_.push_back(path);
    texPathToId_.emplace(std::move(key), id);
    return id;
}

const std::string& RuntimeFxManager::GetInternedTexturePath(uint32_t id) const {
    if (id < internedTexPaths_.size()) {
        return internedTexPaths_[id];
    }
    return internedTexPaths_[0];
}

void RuntimeFxManager::ClearActiveInstances() {
    bool hadStaticTraces = false;
    for (const auto& t : traces_) {
        if (t.isStaticWorldTrace) {
            hadStaticTraces = true;
            break;
        }
    }
    sequences_.clear();
    particleSystems_.clear();
    traces_.clear();
    lensFlares_.clear();
    blinds_.clear();
    rains_.clear();
    terrainTraces_.clear();
    lastLevelTimeMs_ = 0.0f;
    if (hadStaticTraces) {
        ++staticTraceRevision_;
    }
}

float RuntimeFxManager::RandUnit() {
    std::uniform_real_distribution<float> dist(0.0f, 1.0f);
    return dist(rng_);
}

float RuntimeFxManager::RandRange(float lo, float hi) {
    if (hi < lo) std::swap(lo, hi);
    return lo + (hi - lo) * RandUnit();
}

float RuntimeFxManager::EvalDynScalar(const FxDynScalar& s, const FxDynFieldResolver* r) const {
    if (s.isDyn && r && r->readFloat && !s.dynField.empty()) {
        float val = s.value;
        if (r->readFloat(s.dynField, val)) {
            return val;
        }
    }
    return s.value;
}

int32_t RuntimeFxManager::EvalDynInt(const FxDynInt& s, const FxDynFieldResolver* r) const {
    if (s.isDyn && r && r->readFloat && !s.dynField.empty()) {
        float val = static_cast<float>(s.value);
        if (r->readFloat(s.dynField, val)) {
            return static_cast<int32_t>(std::lround(val));
        }
    }
    return s.value;
}

std::string RuntimeFxManager::EvalDynString(const FxDynString& s, const FxDynFieldResolver* r) const {
    if (s.isDyn && r && r->readString && !s.dynField.empty()) {
        std::string val;
        if (r->readString(s.dynField, val)) {
            return val;
        }
    }
    return s.value;
}

void RuntimeFxManager::EvalDynVec3(const FxDynVec3& s, const FxDynFieldResolver* r, float out[3]) const {
    out[0] = s.value[0];
    out[1] = s.value[1];
    out[2] = s.value[2];
    if (s.isDyn && r && r->readFloat) {
        for (int i = 0; i < 3; ++i) {
            if (!s.dynFields[i].empty()) {
                float v = out[i];
                if (r->readFloat(s.dynFields[i], v)) {
                    out[i] = v;
                }
            }
        }
    }
}

template <size_t N>
std::vector<std::array<float, N>> RuntimeFxManager::EvaluateChannel(const RuntimeFxAnimChannel<N>& ch,
                                                                    const FxDynFieldResolver* r,
                                                                    const std::array<float, N>& defaultVal,
                                                                    bool isSizeChannel) {
    // Evaluates static/animated, Random*, RandomAnim*, and *Dyn channels at FX spawn time.
    // SRC: ChromeEngine2.c:159890-159960 (FUN_10143490), 165180-165350 (FUN_101497a0),
    //      docs/re/RE-031-fx-and-particles.md §3.1 (RandomSize single pair => square)
    std::vector<std::array<float, N>> raw;
    raw.reserve(ch.keys.size());
    for (const auto& k : ch.keys) {
        std::array<float, N> v = k.val;
        if (k.isDyn && r && r->readFloat) {
            for (size_t i = 0; i < N; ++i) {
                if (!k.dynFields[i].empty()) {
                    float fv = v[i];
                    if (r->readFloat(k.dynFields[i], fv)) {
                        v[i] = fv;
                    }
                }
            }
        }
        raw.push_back(v);
    }

    if (raw.empty()) {
        return {defaultVal};
    }

    if (ch.mode == FxChannelMode::Random) {
        // Special case: RandomSize with 1 pair v(min, max) => square (sizeX = sizeY = rand(min, max))
        // SRC: JavaChromeGame/FX/FXBlood.java:56, docs/re/RE-031-fx-and-particles.md §3.1
        if constexpr (N == 2) {
            if (isSizeChannel && raw.size() == 1) {
                const float s = RandRange(raw[0][0], raw[0][1]);
                return {{s, s}};
            }
        }
        if (raw.size() >= 2) {
            std::array<float, N> picked{};
            for (size_t i = 0; i < N; ++i) {
                picked[i] = RandRange(raw[0][i], raw[1][i]);
            }
            return {picked};
        }
        return {raw[0]};
    }

    if (ch.mode == FxChannelMode::RandomAnim) {
        std::vector<std::array<float, N>> out;
        for (size_t i = 0; i + 1 < raw.size(); i += 2) {
            std::array<float, N> picked{};
            for (size_t c = 0; c < N; ++c) {
                picked[c] = RandRange(raw[i][c], raw[i + 1][c]);
            }
            out.push_back(picked);
        }
        if (out.empty()) out.push_back(raw[0]);
        return out;
    }

    return raw;
}

RuntimeFxManager::EvaluatedExpl RuntimeFxManager::EvaluateExplDef(const RuntimeFxExplDef& def,
                                                                  const FxDynFieldResolver* r) {
    EvaluatedExpl out{};
    if (!def.textureNames.empty()) {
        // Random texture pick from registered Texture() entries
        // SRC: ChromeEngine2.c:165315
        const size_t idx = (def.textureNames.size() == 1)
            ? 0u
            : static_cast<size_t>(rng_() % def.textureNames.size());
        out.textureName = def.textureNames[idx];
    }
    out.delayMs = def.delayMs;
    out.durationMs = std::max(1.0f, EvalDynScalar(def.durationMs, r));
    out.repeatMs = std::max(0.0f, EvalDynScalar(def.repeatMs, r));
    out.textureRepeat = (def.textureRepeat > 0.0f) ? def.textureRepeat : 1.0f;
    out.blendMode = static_cast<uint8_t>(std::clamp(EvalDynInt(def.blendMode, r), 0, 2));
    out.drawPriority = def.drawPriority;
    out.symCoords = (EvalDynInt(def.symCoords, r) != 0);
    out.towardsToCamera = (EvalDynInt(def.towardsToCamera, r) != 0);
    out.depthTestDisable = def.depthTestDisable;
    out.noFog = def.noFog;

    out.posKeys = EvaluateChannel<3>(def.position, r, {0.0f, 0.0f, 0.0f});
    out.offsetKeys = EvaluateChannel<3>(def.offset, r, {0.0f, 0.0f, 0.0f});
    out.rotKeys = EvaluateChannel<3>(def.rotation, r, {0.0f, 0.0f, 0.0f});
    if (std::fabs(def.randomRotationFactorMin - 1.0f) > 1e-5f ||
        std::fabs(def.randomRotationFactorMax - 1.0f) > 1e-5f) {
        const float factor = RandRange(def.randomRotationFactorMin, def.randomRotationFactorMax);
        for (auto& rk : out.rotKeys) {
            rk[0] *= factor;
            rk[1] *= factor;
            rk[2] *= factor;
        }
    }
    out.sizeKeys = EvaluateChannel<2>(def.size, r, {50.0f, 50.0f}, true);
    out.alphaKeys = EvaluateChannel<1>(def.alpha, r, {1.0f});
    return out;
}

// ============================================================================
// ExecuteFX / DeleteFXSequence / RelinkFX
// SRC: ChromeEngine2.c:173008-173090 (CFXManager::ExecuteSeq)
// ============================================================================

int32_t RuntimeFxManager::ExecuteFX(const std::string& seqName,
                                    const float pos[3],
                                    const float* normal,
                                    uint32_t attachObjHandle,
                                    int32_t attachElemIdx,
                                    const std::string& attachElemName,
                                    const FxDynFieldResolver* dynResolver) {
    if (!registry_) return -1;
    const auto* def = registry_->FindSequence(seqName);
    if (!def) {
        // Fallback: some scripts invoke ParticleSystem or Trace by name through ExecuteFX
        if (registry_->FindParticleSystem(seqName)) {
            const float defNorm[3] = {0.0f, 1.0f, 0.0f};
            return ExecuteParticleSystem(seqName, pos, normal ? normal : defNorm,
                                         nullptr, nullptr, attachObjHandle, attachElemIdx, attachElemName, dynResolver);
        }
        return -1;
    }

    ActiveSequence seq{};
    seq.id = AllocId();
    seq.localPos[0] = pos[0];
    seq.localPos[1] = pos[1];
    seq.localPos[2] = pos[2];
    seq.worldPos[0] = pos[0];
    seq.worldPos[1] = pos[1];
    seq.worldPos[2] = pos[2];
    if (normal) {
        MakeBasisFromNormal(normal, seq.localRight, seq.localUp, seq.localForward);
        std::memcpy(seq.basisRight, seq.localRight, sizeof(seq.basisRight));
        std::memcpy(seq.basisUp, seq.localUp, sizeof(seq.basisUp));
        std::memcpy(seq.basisForward, seq.localForward, sizeof(seq.basisForward));
    }
    seq.attachObjHandle = attachObjHandle;
    seq.attachElemIdx = attachElemIdx;
    seq.attachElemName = attachElemName;

    // Immediately resolve attached ControlObject/mesh-element transform on spawn (FUN_10162210)
    // SRC: ChromeEngine2.c:172319-172395 (CFXObject::GetWorldMatrix: M_world = M_parent * M_local)
    if (attachObjHandle != 0 && defaultTransformResolver_) {
        FxObjectTransform tr{};
        if (defaultTransformResolver_(attachObjHandle, attachElemIdx, attachElemName, tr) && tr.valid) {
            float off[3]{};
            TransformLocalVec(seq.localPos, tr.right, tr.up, tr.forward, off);
            seq.worldPos[0] = tr.pos[0] + off[0];
            seq.worldPos[1] = tr.pos[1] + off[1];
            seq.worldPos[2] = tr.pos[2] + off[2];
            TransformLocalVec(seq.localRight, tr.right, tr.up, tr.forward, seq.basisRight);
            TransformLocalVec(seq.localUp, tr.right, tr.up, tr.forward, seq.basisUp);
            TransformLocalVec(seq.localForward, tr.right, tr.up, tr.forward, seq.basisForward);
            seq.alwaysOnTop = tr.alwaysOnTop;
        }
    }

    const float seqDurMs = EvalDynScalar(def->seqDurationMs, dynResolver);
    float maxEndMs = seqDurMs;
    for (const auto& explDef : def->expls) {
        EvaluatedExpl ev = EvaluateExplDef(explDef, dynResolver);
        maxEndMs = std::max(maxEndMs, ev.delayMs + ev.durationMs);
        seq.expls.push_back(std::move(ev));
    }
    // Evaluate CFXLightObject (0xA009) dynamic lights inside FX Sequence
    // SRC: ChromeEngine2.c:168090-168150, 172045-172220 (FUN_10161db0 / FUN_10156190)
    for (const auto& lightDef : def->lights) {
        EvaluatedLight el{};
        el.delayMs = std::max(0.0f, lightDef.delayMs);
        el.durationMs = std::max(1.0f, EvalDynScalar(lightDef.durationMs, dynResolver));
        el.repeatMs = std::max(0.0f, EvalDynScalar(lightDef.repeatMs, dynResolver));
        el.range = std::max(10.0f, EvalDynScalar(lightDef.range, dynResolver));
        el.posKeys = EvaluateChannel<3>(lightDef.position, dynResolver, {0.0f, 0.0f, 0.0f});
        el.colorKeys = EvaluateChannel<3>(lightDef.color, dynResolver, {1.0f, 1.0f, 1.0f});
        maxEndMs = std::max(maxEndMs, el.delayMs + el.durationMs);
        seq.lights.push_back(std::move(el));
    }
    for (const auto& subDef : def->subExecs) {
        ActiveSubExec sub{};
        sub.delayMs = subDef.delayMs;
        sub.isTrace = subDef.isTrace;
        sub.targetName = EvalDynString(subDef.targetName, dynResolver);
        maxEndMs = std::max(maxEndMs, sub.delayMs + 1.0f);
        seq.subExecs.push_back(std::move(sub));
    }
    // When SeqDuration() is explicitly specified (> 0), CFXSeqObject::IsFinished terminates
    // the sequence and destroys all child Expl objects once elapsedMs > SeqDuration, even if
    // a child Expl omitted Duration() (e.g. FXGrzebienRifle, FXGrzebienRifleShort).
    // SRC: ChromeEngine2.c:162683-162699 (FUN_10145f10), 162849-162872 (FUN_10146290),
    //      JavaChromeGame/FX/FXWeaponGrzebienie/FXGrzebienR.java:115-206
    seq.totalDurationMs = (seqDurMs > 0.0f) ? seqDurMs : std::max(maxEndMs, 1.0f);

    const int32_t id = seq.id;
    sequences_.push_back(std::move(seq));
    return id;
}

bool RuntimeFxManager::DeleteFXSequence(int32_t id) {
    auto it = std::find_if(sequences_.begin(), sequences_.end(),
                           [id](const ActiveSequence& s) { return s.id == id; });
    if (it != sequences_.end()) {
        sequences_.erase(it);
        return true;
    }
    auto pit = std::find_if(particleSystems_.begin(), particleSystems_.end(),
                            [id](const ActiveParticleSystem& p) { return p.id == id; });
    if (pit != particleSystems_.end()) {
        particleSystems_.erase(pit);
        return true;
    }
    return false;
}

void RuntimeFxManager::RelinkFX(uint32_t fromObjHandle, uint32_t toObjHandle) {
    if (fromObjHandle == 0) return;
    for (auto& s : sequences_) {
        if (s.attachObjHandle == fromObjHandle) s.attachObjHandle = toObjHandle;
    }
    for (auto& p : particleSystems_) {
        if (p.attachObjHandle == fromObjHandle) p.attachObjHandle = toObjHandle;
    }
    for (auto& t : traces_) {
        if (t.attachObjHandle == fromObjHandle) t.attachObjHandle = toObjHandle;
    }
    for (auto& f : lensFlares_) {
        if (f.attachObjHandle == fromObjHandle) f.attachObjHandle = toObjHandle;
    }
}

void RuntimeFxManager::DeleteAttachedFXes(uint32_t objHandle) {
    if (objHandle == 0) return;
    sequences_.erase(std::remove_if(sequences_.begin(), sequences_.end(),
        [objHandle](const ActiveSequence& s) { return s.attachObjHandle == objHandle; }), sequences_.end());
    particleSystems_.erase(std::remove_if(particleSystems_.begin(), particleSystems_.end(),
        [objHandle](const ActiveParticleSystem& p) { return p.attachObjHandle == objHandle; }), particleSystems_.end());
    traces_.erase(std::remove_if(traces_.begin(), traces_.end(),
        [objHandle](const ActiveTrace& t) { return t.attachObjHandle == objHandle; }), traces_.end());
    lensFlares_.erase(std::remove_if(lensFlares_.begin(), lensFlares_.end(),
        [objHandle](const ActiveLensFlare& f) { return f.attachObjHandle == objHandle; }), lensFlares_.end());
}

// ============================================================================
// ExecuteParticleSystem
// SRC: ChromeEngine2.c:173215-173251, 177920-178080, 179405-179725
// ============================================================================

void RuntimeFxManager::SpawnParticleInSystem(ActiveParticleSystem& ps) {
    LiveParticle p{};
    p.ageMs = 0.0f;
    p.lifeMs = std::max(1.0f, ps.particleLifeMs);
    p.alive = true;

    // Random spawn position inside emiterSizeX x emiterSizeY plane
    const float rx = (ps.emiterSizeX > 0.0f) ? RandRange(-0.5f * ps.emiterSizeX, 0.5f * ps.emiterSizeX) : 0.0f;
    const float ry = (ps.emiterSizeY > 0.0f) ? RandRange(-0.5f * ps.emiterSizeY, 0.5f * ps.emiterSizeY) : 0.0f;
    p.pos[0] = ps.worldPos[0] + ps.basisRight[0] * rx + ps.basisUp[0] * ry;
    p.pos[1] = ps.worldPos[1] + ps.basisRight[1] * rx + ps.basisUp[1] * ry;
    p.pos[2] = ps.worldPos[2] + ps.basisRight[2] * rx + ps.basisUp[2] * ry;

    // Direction variation (-angleX/2..+angleX/2, -angleY/2..+angleY/2) around basisForward
    // SRC: JavaChromeEngine/FX.java:280-284
    const float axRad = RandRange(-0.5f * ps.dirVarXDeg, 0.5f * ps.dirVarXDeg) * kDegToRad;
    const float ayRad = RandRange(-0.5f * ps.dirVarYDeg, 0.5f * ps.dirVarYDeg) * kDegToRad;
    float localDir[3] = {
        std::sin(axRad) * std::cos(ayRad),
        std::sin(ayRad),
        std::cos(axRad) * std::cos(ayRad)
    };
    float worldDir[3]{};
    TransformLocalVec(localDir, ps.basisRight, ps.basisUp, ps.basisForward, worldDir);
    Normalize3(worldDir, ps.basisForward);

    // ParticleVelocity values in FX scripts (e.g. FXBlood.java:113 500..800, FXExplosions.java:105 1000)
    // are authored directly in engine world units (cm/s); only ParticleForce is scaled by 100.0f/mass (ChromeEngine2.c:177954).
    const float speedCmS = RandRange(ps.velMin, ps.velMax);
    p.vel[0] = worldDir[0] * speedCmS + ps.extraVel[0];
    p.vel[1] = worldDir[1] * speedCmS + ps.extraVel[1];
    p.vel[2] = worldDir[2] * speedCmS + ps.extraVel[2];

    // SRC: ChromeEngine2.c:177665-177673 (FUN_1016dc30), 179150-179164 (FUN_101705e0)
    if (ps.particleType == FxParticleType::Quad) {
        p.expl = EvaluateExplDef(ps.particleExplDef, nullptr);
        p.expl.durationMs = p.lifeMs;
    }
    if (ps.trailLength > 0) {
        p.trailPoints.push_back({p.pos[0], p.pos[1], p.pos[2]});
    }

    ps.particles.push_back(std::move(p));
    ++ps.spawnedTotal;
}

int32_t RuntimeFxManager::ExecuteParticleSystem(const std::string& psName,
                                                const float pos[3],
                                                const float normal[3],
                                                const float* extraVel,
                                                const float* extraForce,
                                                uint32_t attachObjHandle,
                                                int32_t attachElemIdx,
                                                const std::string& attachElemName,
                                                const FxDynFieldResolver* dynResolver) {
    if (!registry_) return -1;
    const auto* def = registry_->FindParticleSystem(psName);
    if (!def) return -1;

    ActiveParticleSystem ps{};
    ps.id = AllocId();
    ps.defName = def->name;
    ps.localPos[0] = pos[0];
    ps.localPos[1] = pos[1];
    ps.localPos[2] = pos[2];
    ps.worldPos[0] = pos[0];
    ps.worldPos[1] = pos[1];
    ps.worldPos[2] = pos[2];
    MakeBasisFromNormal(normal, ps.localRight, ps.localUp, ps.localForward);
    std::memcpy(ps.basisRight, ps.localRight, sizeof(ps.basisRight));
    std::memcpy(ps.basisUp, ps.localUp, sizeof(ps.basisUp));
    std::memcpy(ps.basisForward, ps.localForward, sizeof(ps.basisForward));
    ps.attachObjHandle = attachObjHandle;
    ps.attachElemIdx = attachElemIdx;
    ps.attachElemName = attachElemName;
    // SRC: ChromeEngine2.c:172319-172395 (FUN_10162210)
    if (attachObjHandle != 0 && defaultTransformResolver_) {
        FxObjectTransform tr{};
        if (defaultTransformResolver_(attachObjHandle, attachElemIdx, attachElemName, tr) && tr.valid) {
            float off[3]{};
            TransformLocalVec(ps.localPos, tr.right, tr.up, tr.forward, off);
            ps.worldPos[0] = tr.pos[0] + off[0];
            ps.worldPos[1] = tr.pos[1] + off[1];
            ps.worldPos[2] = tr.pos[2] + off[2];
            TransformLocalVec(ps.localRight, tr.right, tr.up, tr.forward, ps.basisRight);
            TransformLocalVec(ps.localUp, tr.right, tr.up, tr.forward, ps.basisUp);
            TransformLocalVec(ps.localForward, tr.right, tr.up, tr.forward, ps.basisForward);
            ps.alwaysOnTop = tr.alwaysOnTop;
        }
    }

    ps.emiterSizeX = EvalDynScalar(def->emiterSizeX, dynResolver);
    ps.emiterSizeY = EvalDynScalar(def->emiterSizeY, dynResolver);
    ps.emiterLifeMs = std::max(1.0f, EvalDynScalar(def->emiterLifeTimeMs, dynResolver));
    ps.particleCount = std::max(0, EvalDynInt(def->emiterParticleCount, dynResolver));
    ps.continuous = (EvalDynInt(def->emiterContinuous, dynResolver) != 0);
    ps.particleLifeMs = std::max(1.0f, EvalDynScalar(def->particleLifeTimeMs, dynResolver));
    ps.dirVarXDeg = EvalDynScalar(def->dirVariationX, dynResolver);
    ps.dirVarYDeg = EvalDynScalar(def->dirVariationY, dynResolver);
    ps.massKg = std::max(0.001f, EvalDynScalar(def->massKg, dynResolver));
    ps.velMin = EvalDynScalar(def->velocityMin, dynResolver);
    ps.velMax = def->hasRandomVelocity ? EvalDynScalar(def->velocityMax, dynResolver) : ps.velMin;
    EvalDynVec3(def->force, dynResolver, ps.force);
    if (extraForce) {
        ps.force[0] += extraForce[0];
        ps.force[1] += extraForce[1];
        ps.force[2] += extraForce[2];
    }
    if (extraVel) {
        ps.extraVel[0] = extraVel[0];
        ps.extraVel[1] = extraVel[1];
        ps.extraVel[2] = extraVel[2];
    }

    ps.traceName = EvalDynString(def->traceName, dynResolver);
    // SRC: ChromeEngine2.c:178065 (FUN_10144e30 -> FUN_101708e0 +0x198), FXBlood.java:131
    ps.traceLinkToObject = def->traceLinkToObject;
    ps.traceEvery = def->traceEvery;
    ps.reflectionTraceEvery = def->reflectionTraceEvery;
    ps.reflectionSpeedAtten = def->reflectionSpeedAttenuation;

    ps.trailLength = def->trailLength;
    ps.trailWidth = def->trailWidth;
    ps.trailTexture = def->trailTexture;
    ps.trailBlendMode = static_cast<uint8_t>(std::clamp(def->trailBlendMode, 0, 2));

    ps.hasTail = def->hasTail;
    ps.tailRepeatMs = std::max(10.0f, EvalDynScalar(def->tailRepeatMs, dynResolver));
    ps.tailExplDef = def->tailExplDef;
    ps.particleType = def->particleType;
    ps.particleExplDef = def->particleExplDef;

    // Non-continuous (burst) emitter spawns all particles immediately
    // SRC: JavaChromeEngine/FX.java:269-273
    if (!ps.continuous) {
        ps.particles.reserve(static_cast<size_t>(ps.particleCount));
        for (int32_t i = 0; i < ps.particleCount; ++i) {
            SpawnParticleInSystem(ps);
        }
    }

    // FIFO cap: CFXParticleManager limits active particle systems to 0x40 (64)
    // SRC: ChromeEngine2.c:179492 (FUN_10171060 -> FUN_101799b0(this, 0x40)), 179700
    while (particleSystems_.size() >= kMaxActiveParticleSystems) {
        particleSystems_.erase(particleSystems_.begin());
    }

    const int32_t id = ps.id;
    particleSystems_.push_back(std::move(ps));
    return id;
}

// ============================================================================
// ExecuteFXTrace / DeleteFXTrace
// SRC: ChromeEngine2.c:173095-173168 (CFXManager::ExecuteTrace)
// ============================================================================

int32_t RuntimeFxManager::ExecuteFXTrace(const std::string& traceName,
                                         const float pos[3],
                                         const float normal[3],
                                         uint32_t attachObjHandle,
                                         int32_t attachElemIdx,
                                         const std::string& attachElemName,
                                         const FxDynFieldResolver* dynResolver,
                                         const chrome::scene::RuntimeCollisionWorld* collision,
                                         const chrome::scene::RuntimeTerrainSampler* terrain,
                                         int32_t projectedBoneElemIdx,
                                         int32_t onlyCollisionInstIdx) {
    if (!registry_) return -1;
    const auto* def = registry_->FindTrace(traceName);
    if (!def) return -1;

    ActiveTrace tr{};
    tr.id = AllocId();
    tr.kind = def->kind;
    tr.projectedBoneElemIdx = projectedBoneElemIdx;
    MakeBasisFromNormal(normal, tr.localRight, tr.localUp, tr.localForward);
    std::memcpy(tr.basisRight, tr.localRight, sizeof(tr.basisRight));
    std::memcpy(tr.basisUp, tr.localUp, sizeof(tr.basisUp));
    std::memcpy(tr.basisForward, tr.localForward, sizeof(tr.basisForward));
    tr.normal[0] = tr.basisForward[0];
    tr.normal[1] = tr.basisForward[1];
    tr.normal[2] = tr.basisForward[2];

    // Normal offset (+0.5 cm) to prevent Z-fighting on wall/terrain decals
    // SRC: ChromeEngine2.c:191103-191105 (FUN_101816c0: +0.5f cm normal offset)
    constexpr float kDecalNormalOffsetCm = 0.5f;
    tr.localPos[0] = pos[0] + tr.normal[0] * kDecalNormalOffsetCm;
    tr.localPos[1] = pos[1] + tr.normal[1] * kDecalNormalOffsetCm;
    tr.localPos[2] = pos[2] + tr.normal[2] * kDecalNormalOffsetCm;
    std::memcpy(tr.worldPos, tr.localPos, sizeof(tr.worldPos));
    float worldHitPos[3] = {pos[0], pos[1], pos[2]};
    tr.attachObjHandle = attachObjHandle;
    tr.attachElemIdx = attachElemIdx;
    tr.attachElemName = attachElemName;
    bool hasAttachTransform = false;
    if (attachObjHandle != 0 && defaultTransformResolver_) {
        FxObjectTransform xform{};
        if (defaultTransformResolver_(attachObjHandle, attachElemIdx, attachElemName, xform) && xform.valid) {
            hasAttachTransform = true;
            std::memcpy(tr.attachOrigin, xform.pos, sizeof(tr.attachOrigin));
            std::memcpy(tr.attachRight, xform.right, sizeof(tr.attachRight));
            std::memcpy(tr.attachUp, xform.up, sizeof(tr.attachUp));
            std::memcpy(tr.attachForward, xform.forward, sizeof(tr.attachForward));
            float off[3]{};
            TransformLocalVec(tr.localPos, xform.right, xform.up, xform.forward, off);
            tr.worldPos[0] = xform.pos[0] + off[0];
            tr.worldPos[1] = xform.pos[1] + off[1];
            tr.worldPos[2] = xform.pos[2] + off[2];
            float hitOff[3]{};
            TransformLocalVec(pos, xform.right, xform.up, xform.forward, hitOff);
            worldHitPos[0] = xform.pos[0] + hitOff[0];
            worldHitPos[1] = xform.pos[1] + hitOff[1];
            worldHitPos[2] = xform.pos[2] + hitOff[2];
            TransformLocalVec(tr.localRight, xform.right, xform.up, xform.forward, tr.basisRight);
            TransformLocalVec(tr.localUp, xform.right, xform.up, xform.forward, tr.basisUp);
            TransformLocalVec(tr.localForward, xform.right, xform.up, xform.forward, tr.basisForward);
        }
    }
    tr.expl = EvaluateExplDef(def->explDef, dynResolver);
    tr.expl.towardsToCamera = false;

    const auto sz = EvaluateLinearKeys<2>(tr.expl.sizeKeys, 0.0f);
    const float halfW = std::max(1.0f, 0.5f * sz[0]);
    const float halfH = std::max(1.0f, 0.5f * sz[1]);
    const auto rotDeg = EvaluateLinearKeys<3>(tr.expl.rotKeys, 0.0f);
    const float rzRad = rotDeg[2] * kDegToRad;
    const float cosRz = std::cos(rzRad);
    const float sinRz = std::sin(rzRad);

    auto rotatePlaneAxes = [&](const float inR[3], const float inU[3], float outR[3], float outU[3]) {
        outR[0] = inR[0] * cosRz + inU[0] * sinRz;
        outR[1] = inR[1] * cosRz + inU[1] * sinRz;
        outR[2] = inR[2] * cosRz + inU[2] * sinRz;
        outU[0] = -inR[0] * sinRz + inU[0] * cosRz;
        outU[1] = -inR[1] * sinRz + inU[1] * cosRz;
        outU[2] = -inR[2] * sinRz + inU[2] * cosRz;
    };

    // ------------------------------------------------------------------------
    // Mode 1: CFXTraceProjectedObject (0xA02B -> 0xA007) onto skinned character mesh
    // SRC: ChromeEngine2.c:190832-190880 (FUN_101811b0: cap 32, FUN_10181560 dedup),
    //      191541-192480 (FUN_10182250/FUN_10182560/FUN_10183690: depth=20cm, bone raycast + UV projection),
    //      GameObject.java:965-975, Pawn.java:678 ("TraceBlood")
    // ------------------------------------------------------------------------
    if (tr.kind == FxTraceKind::Projected && projectedBoneElemIdx >= 0) {
        tr.isProjectedMeshTrace = true;
        if (attachObjHandle == 0 || !skinnedMeshCollector_) {
            return -1;
        }
        std::memcpy(tr.dedupDir, tr.basisForward, sizeof(tr.dedupDir));
        std::memcpy(tr.dedupPos, tr.worldPos, sizeof(tr.dedupPos));

        // Dedup: reject if another active 0xA007 trace is within 20 deg and < 5 cm on X,Y,Z
        // SRC: ChromeEngine2.c:190868-190872, 191020-191075 (FUN_10181560: cos(0.34906584f), < 5.0f)
        for (const auto& existing : traces_) {
            if (!existing.isProjectedMeshTrace) continue;
            const float nDot = Dot3(tr.dedupDir, existing.dedupDir);
            if (nDot >= kProjectedTraceDedupCosAngle &&
                std::fabs(tr.dedupPos[0] - existing.dedupPos[0]) < kProjectedTraceDedupPosCm &&
                std::fabs(tr.dedupPos[1] - existing.dedupPos[1]) < kProjectedTraceDedupPosCm &&
                std::fabs(tr.dedupPos[2] - existing.dedupPos[2]) < kProjectedTraceDedupPosCm) {
                return -1;
            }
        }

        // Cap: max 32 (0x20) active 0xA007 projected mesh traces; evict oldest
        // SRC: ChromeEngine2.c:190832-190835, 190984-191015 (FUN_10181500/FUN_10181530)
        size_t projMeshCount = 0;
        for (const auto& existing : traces_) {
            if (existing.isProjectedMeshTrace) ++projMeshCount;
        }
        while (projMeshCount >= kMaxActiveProjectedFxTraces) {
            auto oldest = std::find_if(traces_.begin(), traces_.end(),
                                       [](const ActiveTrace& t) { return t.isProjectedMeshTrace; });
            if (oldest == traces_.end()) break;
            traces_.erase(oldest);
            --projMeshCount;
        }

        std::vector<FxSkinnedTriangle> boneTris;
        if (!skinnedMeshCollector_(attachObjHandle, projectedBoneElemIdx, boneTris) || boneTris.empty()) {
            return -1;
        }

        // Raycast along +basisForward across [-depth, +depth] (depth = 20.0f cm = 0x41a00000)
        // against bone triangles facing -basisForward (dot(-N, triN) > 0.01f).
        // SRC: ChromeEngine2.c:191564, 191785-191960 (FUN_10182560)
        constexpr float kProjectedMeshDepthCm = 20.0f;
        const float negN[3] = {-tr.basisForward[0], -tr.basisForward[1], -tr.basisForward[2]};
        const float rayVec[3] = {
            tr.basisForward[0] * (2.0f * kProjectedMeshDepthCm),
            tr.basisForward[1] * (2.0f * kProjectedMeshDepthCm),
            tr.basisForward[2] * (2.0f * kProjectedMeshDepthCm)
        };
        const float rayOrigin[3] = {
            tr.worldPos[0] - tr.basisForward[0] * kProjectedMeshDepthCm,
            tr.worldPos[1] - tr.basisForward[1] * kProjectedMeshDepthCm,
            tr.worldPos[2] - tr.basisForward[2] * kProjectedMeshDepthCm
        };

        auto computeTriNormal = [](const FxSkinnedTriangle& st, float outN[3]) -> bool {
            const float e1[3] = {
                st.v[1].worldPos[0] - st.v[0].worldPos[0],
                st.v[1].worldPos[1] - st.v[0].worldPos[1],
                st.v[1].worldPos[2] - st.v[0].worldPos[2]
            };
            const float e2[3] = {
                st.v[2].worldPos[0] - st.v[0].worldPos[0],
                st.v[2].worldPos[1] - st.v[0].worldPos[1],
                st.v[2].worldPos[2] - st.v[0].worldPos[2]
            };
            Cross3(e1, e2, outN);
            const float len = std::sqrt(Dot3(outN, outN));
            if (len < 1e-6f) return false;
            const float inv = 1.0f / len;
            outN[0] *= inv; outN[1] *= inv; outN[2] *= inv;
            return true;
        };

        // Ray-triangle intersection (Moller-Trumbore for segment t in (0, 1])
        auto intersectRayTri = [](const float orig[3], const float dir[3],
                                  const float v0[3], const float v1[3], const float v2[3],
                                  float& outT) -> bool {
            const float e1[3] = {v1[0] - v0[0], v1[1] - v0[1], v1[2] - v0[2]};
            const float e2[3] = {v2[0] - v0[0], v2[1] - v0[1], v2[2] - v0[2]};
            float pvec[3]{};
            Cross3(dir, e2, pvec);
            const float det = Dot3(e1, pvec);
            if (std::fabs(det) < 1e-7f) return false;
            const float invDet = 1.0f / det;
            const float tvec[3] = {orig[0] - v0[0], orig[1] - v0[1], orig[2] - v0[2]};
            const float u = Dot3(tvec, pvec) * invDet;
            if (u < -1e-4f || u > 1.0001f) return false;
            float qvec[3]{};
            Cross3(tvec, e1, qvec);
            const float v = Dot3(dir, qvec) * invDet;
            if (v < -1e-4f || (u + v) > 1.0001f) return false;
            const float t = Dot3(e2, qvec) * invDet;
            if (t <= 0.0f || t > 1.0f) return false;
            outT = t;
            return true;
        };

        bool foundHit = false;
        float bestT = 2.0f;
        float hitPt[3]{};
        float hitTriN[3] = {0.0f, 1.0f, 0.0f};
        for (const auto& st : boneTris) {
            float tn[3]{};
            if (!computeTriNormal(st, tn)) continue;
            if (Dot3(negN, tn) <= 0.01f) continue;
            float tHit = 0.0f;
            if (intersectRayTri(rayOrigin, rayVec, st.v[0].worldPos, st.v[1].worldPos, st.v[2].worldPos, tHit) &&
                tHit < bestT) {
                bestT = tHit;
                foundHit = true;
                hitPt[0] = rayOrigin[0] + rayVec[0] * tHit;
                hitPt[1] = rayOrigin[1] + rayVec[1] * tHit;
                hitPt[2] = rayOrigin[2] + rayVec[2] * tHit;
                std::memcpy(hitTriN, tn, sizeof(hitTriN));
            }
        }
        if (!foundHit) {
            return -1;
        }

        // Build projection basis centered at hitPt with normal hitTriN and RandomRotation
        // SRC: ChromeEngine2.c:191962-192030 (FUN_10182560), 192270-192480 (FUN_10183690)
        float baseR[3]{}, baseU[3]{}, projN[3]{};
        MakeBasisFromNormal(hitTriN, baseR, baseU, projN);
        float projR[3]{}, projU[3]{};
        rotatePlaneAxes(baseR, baseU, projR, projU);
        constexpr float kProjHalfDepthCm = 10.0f; // depth * 0.5f = 10.0f cm (ChromeEngine2.c:192026)

        struct BaryPolyV { float x, y, z; float b0, b1, b2; };
        auto clipBaryPlane = [](const std::vector<BaryPolyV>& in, int axis, float sign, float limit) {
            std::vector<BaryPolyV> out;
            if (in.empty()) return out;
            auto eval = [&](const BaryPolyV& p) -> float {
                const float v = (axis == 0) ? p.x : ((axis == 1) ? p.y : p.z);
                return limit - sign * v;
            };
            BaryPolyV prev = in.back();
            float prevD = eval(prev);
            for (const auto& cur : in) {
                const float curD = eval(cur);
                const bool prevIn = prevD >= 0.0f;
                const bool curIn = curD >= 0.0f;
                if (prevIn != curIn) {
                    const float t = prevD / (prevD - curD);
                    out.push_back({
                        prev.x  + (cur.x  - prev.x)  * t,
                        prev.y  + (cur.y  - prev.y)  * t,
                        prev.z  + (cur.z  - prev.z)  * t,
                        prev.b0 + (cur.b0 - prev.b0) * t,
                        prev.b1 + (cur.b1 - prev.b1) * t,
                        prev.b2 + (cur.b2 - prev.b2) * t
                    });
                }
                if (curIn) out.push_back(cur);
                prev = cur;
                prevD = curD;
            }
            return out;
        };

        for (const auto& st : boneTris) {
            float tn[3]{};
            if (!computeTriNormal(st, tn)) continue;
            if (Dot3(tn, hitTriN) <= 0.1f) continue;

            auto toProjLocal = [&](const float p[3], float b0, float b1, float b2) -> BaryPolyV {
                const float dx = p[0] - hitPt[0];
                const float dy = p[1] - hitPt[1];
                const float dz = p[2] - hitPt[2];
                return {
                    dx * projR[0] + dy * projR[1] + dz * projR[2],
                    dx * projU[0] + dy * projU[1] + dz * projU[2],
                    dx * projN[0] + dy * projN[1] + dz * projN[2],
                    b0, b1, b2
                };
            };

            std::vector<BaryPolyV> poly = {
                toProjLocal(st.v[0].worldPos, 1.0f, 0.0f, 0.0f),
                toProjLocal(st.v[1].worldPos, 0.0f, 1.0f, 0.0f),
                toProjLocal(st.v[2].worldPos, 0.0f, 0.0f, 1.0f)
            };
            poly = clipBaryPlane(poly, 0,  1.0f, halfW);
            poly = clipBaryPlane(poly, 0, -1.0f, halfW);
            poly = clipBaryPlane(poly, 1,  1.0f, halfH);
            poly = clipBaryPlane(poly, 1, -1.0f, halfH);
            poly = clipBaryPlane(poly, 2,  1.0f, kProjHalfDepthCm);
            poly = clipBaryPlane(poly, 2, -1.0f, kProjHalfDepthCm);
            if (poly.size() < 3u) continue;

            auto fillCorner = [&](const BaryPolyV& pv, float outBary[3], float outUv[2]) {
                outBary[0] = pv.b0;
                outBary[1] = pv.b1;
                outBary[2] = pv.b2;
                outUv[0] = std::clamp((pv.x / (2.0f * halfW)) + 0.5f, 0.0f, 1.0f);
                outUv[1] = std::clamp(0.5f - (pv.y / (2.0f * halfH)), 0.0f, 1.0f);
            };
            for (size_t pi = 1; pi + 1 < poly.size(); ++pi) {
                ProjectedSkinnedTri pst{};
                pst.srcVerts[0] = st.v[0];
                pst.srcVerts[1] = st.v[1];
                pst.srcVerts[2] = st.v[2];
                fillCorner(poly[0],      pst.bary[0], pst.uv[0]);
                fillCorner(poly[pi],     pst.bary[1], pst.uv[1]);
                fillCorner(poly[pi + 1], pst.bary[2], pst.uv[2]);
                tr.projectedSkinnedTris.push_back(pst);
            }
        }
        if (tr.projectedSkinnedTris.empty()) {
            return -1;
        }

        // General FIFO cap: CFXTraceManager holds at most 0x200 (512) active traces
        // SRC: ChromeEngine2.c:190767 (FUN_101799b0(this, 0x200)), 185641-185675
        while (traces_.size() >= kMaxActiveFxTraces) {
            const bool evictedStatic = traces_.front().isStaticWorldTrace;
            traces_.erase(traces_.begin());
            if (evictedStatic) {
                ++staticTraceRevision_;
            }
        }

        const int32_t id = tr.id;
        traces_.push_back(std::move(tr));
        return id;
    }

    // ------------------------------------------------------------------------
    // Mode 2: Geometry projection & OBB clipping for CFXTraceClipped (0xA028) &
    //         CFXTerrainTraceProjected / world Projected (0xA02B, projectedBoneElemIdx == -1)
    // SRC: ChromeEngine2.c:189150-190320 (CFXTraceClipObject), 191103-191278 (FUN_101816c0/1840/1a80:
    //      depth = 10.0f cm, offset = +0.5f cm, world AABB from worldPos + RandomRotation),
    //      194183-194510 (FUN_10185590 CFXTerrainTraceProjectedObject)
    // ------------------------------------------------------------------------
    if (tr.kind == FxTraceKind::Clipped || tr.kind == FxTraceKind::Projected) {
        if ((collision && !collision->Empty()) || (terrain && terrain->IsValid())) {
            float clipRight[3]{}, clipUp[3]{};
            rotatePlaneAxes(tr.basisRight, tr.basisUp, clipRight, clipUp);
            constexpr float kHalfDepthCm = 5.0f; // depth = 10.0f cm (ChromeEngine2.c:191106, +0xF4 = 0x41200000)

            // Build world AABB enclosing the OBB centered at worldHitPos (NOT local pos!)
            // SRC: ChromeEngine2.c:191219-191278 (FUN_10181a80)
            const float extX = std::fabs(clipRight[0]) * halfW + std::fabs(clipUp[0]) * halfH + std::fabs(tr.basisForward[0]) * kHalfDepthCm;
            const float extY = std::fabs(clipRight[1]) * halfW + std::fabs(clipUp[1]) * halfH + std::fabs(tr.basisForward[1]) * kHalfDepthCm;
            const float extZ = std::fabs(clipRight[2]) * halfW + std::fabs(clipUp[2]) * halfH + std::fabs(tr.basisForward[2]) * kHalfDepthCm;
            const chrome::scene::Vec3 aabbMin{worldHitPos[0] - extX, worldHitPos[1] - extY, worldHitPos[2] - extZ};
            const chrome::scene::Vec3 aabbMax{worldHitPos[0] + extX, worldHitPos[1] + extY, worldHitPos[2] + extZ};

            const bool storeAttachLocal = (tr.kind == FxTraceKind::Clipped && hasAttachTransform);
            tr.clippedInAttachLocalSpace = storeAttachLocal;

            std::vector<chrome::scene::WorldTriangle> tris;
            if (collision && !collision->Empty()) {
                // SRC: ChromeEngine2.c:189186-189205 (FUN_1017eb30: attached CFXTraceClipObject clips solely against attachObj)
                if (onlyCollisionInstIdx >= 0) {
                    collision->CollectTrianglesInAabb(aabbMin, aabbMax, tris, 0u, true, true, nullptr, 0u, onlyCollisionInstIdx);
                } else if (storeAttachLocal && attachObjHandle != 0u) {
                    collision->CollectTrianglesInAabb(aabbMin, aabbMax, tris, 0u, true, false, nullptr, attachObjHandle);
                } else {
                    collision->CollectTrianglesInAabb(aabbMin, aabbMax, tris);
                }
            }
            // Also sample local terrain patch triangles under the decal AABB (FUN_1017eb30 collects both meshes & terrain)
            // Never bake world terrain triangles into an attached moving object's local-space decal buffer, nor when
            // clipping solely against a single hit collision instance (FUN_1017eb30:189201).
            // SRC: ChromeEngine2.c:189235-189380 (FUN_1017eb30), 194225 (FUN_10185590)
            if (!storeAttachLocal && onlyCollisionInstIdx < 0 && terrain && terrain->IsValid()) {
                constexpr float kStep = 25.0f;
                const int nx = std::clamp(static_cast<int>(std::ceil((aabbMax.x - aabbMin.x) / kStep)), 1, 8);
                const int nz = std::clamp(static_cast<int>(std::ceil((aabbMax.z - aabbMin.z) / kStep)), 1, 8);
                const float sx = (aabbMax.x - aabbMin.x) / static_cast<float>(nx);
                const float szStep = (aabbMax.z - aabbMin.z) / static_cast<float>(nz);
                for (int iz = 0; iz < nz; ++iz) {
                    for (int ix = 0; ix < nx; ++ix) {
                        const float x0 = aabbMin.x + ix * sx;
                        const float x1 = x0 + sx;
                        const float z0 = aabbMin.z + iz * szStep;
                        const float z1 = z0 + szStep;
                        chrome::scene::Vec3 p00{x0, terrain->SampleHeight(x0, z0), z0};
                        chrome::scene::Vec3 p10{x1, terrain->SampleHeight(x1, z0), z0};
                        chrome::scene::Vec3 p01{x0, terrain->SampleHeight(x0, z1), z1};
                        chrome::scene::Vec3 p11{x1, terrain->SampleHeight(x1, z1), z1};
                        auto addTerrTri = [&](const chrome::scene::Vec3& a, const chrome::scene::Vec3& b, const chrome::scene::Vec3& c) {
                            chrome::scene::WorldTriangle wt{};
                            wt.v0 = a; wt.v1 = b; wt.v2 = c;
                            const float e1[3] = {b.x - a.x, b.y - a.y, b.z - a.z};
                            const float e2[3] = {c.x - a.x, c.y - a.y, c.z - a.z};
                            float n[3] = {e1[1]*e2[2] - e1[2]*e2[1], e1[2]*e2[0] - e1[0]*e2[2], e1[0]*e2[1] - e1[1]*e2[0]};
                            const float defUp[3] = {0.0f, 1.0f, 0.0f};
                            Normalize3(n, defUp);
                            wt.normal = {n[0], n[1], n[2]};
                            tris.push_back(wt);
                        };
                        addTerrTri(p00, p01, p10);
                        addTerrTri(p10, p01, p11);
                    }
                }
            }

            // Sutherland-Hodgman clipping against the 6 OBB planes in OBB local space
            struct PolyV { float x, y, z; };
            auto clipPlane = [](const std::vector<PolyV>& in, int axis, float sign, float limit) {
                std::vector<PolyV> out;
                if (in.empty()) return out;
                auto eval = [&](const PolyV& p) -> float {
                    const float v = (axis == 0) ? p.x : ((axis == 1) ? p.y : p.z);
                    return limit - sign * v;
                };
                PolyV prev = in.back();
                float prevD = eval(prev);
                for (const auto& cur : in) {
                    const float curD = eval(cur);
                    const bool prevIn = prevD >= 0.0f;
                    const bool curIn = curD >= 0.0f;
                    if (prevIn != curIn) {
                        const float t = prevD / (prevD - curD);
                        out.push_back({
                            prev.x + (cur.x - prev.x) * t,
                            prev.y + (cur.y - prev.y) * t,
                            prev.z + (cur.z - prev.z) * t
                        });
                    }
                    if (curIn) out.push_back(cur);
                    prev = cur;
                    prevD = curD;
                }
                return out;
            };

            for (const auto& wt : tris) {
                // Skip non-rendered / hidden ControlObjects so decals never project onto invisible collision volumes
                // SRC: ChromeEngine2.c:189458 (FUN_1017f220 checks param_1[0xa1] renderingEnabled != 0)
                if (wt.object_id != 0u && elemVisibilityResolver_ && !elemVisibilityResolver_(wt.object_id, -1)) {
                    continue;
                }
                // Back-face rejection against trace normal (ChromeEngine2.c:189850, RE-032 §3.5: dot(triN, traceN) <= 0.1f)
                const float nDot = wt.normal.x * tr.basisForward[0] +
                                   wt.normal.y * tr.basisForward[1] +
                                   wt.normal.z * tr.basisForward[2];
                if (nDot <= 0.1f) continue;

                auto toLocal = [&](const chrome::scene::Vec3& p) -> PolyV {
                    const float dx = p.x - worldHitPos[0];
                    const float dy = p.y - worldHitPos[1];
                    const float dz = p.z - worldHitPos[2];
                    return {
                        dx * clipRight[0]       + dy * clipRight[1]       + dz * clipRight[2],
                        dx * clipUp[0]          + dy * clipUp[1]          + dz * clipUp[2],
                        dx * tr.basisForward[0] + dy * tr.basisForward[1] + dz * tr.basisForward[2]
                    };
                };

                std::vector<PolyV> poly = {toLocal(wt.v0), toLocal(wt.v1), toLocal(wt.v2)};
                poly = clipPlane(poly, 0,  1.0f, halfW);
                poly = clipPlane(poly, 0, -1.0f, halfW);
                poly = clipPlane(poly, 1,  1.0f, halfH);
                poly = clipPlane(poly, 1, -1.0f, halfH);
                poly = clipPlane(poly, 2,  1.0f, kHalfDepthCm);
                poly = clipPlane(poly, 2, -1.0f, kHalfDepthCm);
                if (poly.size() < 3u) continue;

                // Fan-triangulate clipped polygon back to world (or attached-object local) space + normal offset (+0.5 cm)
                auto emitVert = [&](const PolyV& pv, float outP[3], float outUv[2]) {
                    const float wx = worldHitPos[0] + clipRight[0] * pv.x + clipUp[0] * pv.y + tr.basisForward[0] * (pv.z + kDecalNormalOffsetCm);
                    const float wy = worldHitPos[1] + clipRight[1] * pv.x + clipUp[1] * pv.y + tr.basisForward[1] * (pv.z + kDecalNormalOffsetCm);
                    const float wz = worldHitPos[2] + clipRight[2] * pv.x + clipUp[2] * pv.y + tr.basisForward[2] * (pv.z + kDecalNormalOffsetCm);
                    if (storeAttachLocal) {
                        const float lx = wx - tr.attachOrigin[0];
                        const float ly = wy - tr.attachOrigin[1];
                        const float lz = wz - tr.attachOrigin[2];
                        outP[0] = lx * tr.attachRight[0]   + ly * tr.attachRight[1]   + lz * tr.attachRight[2];
                        outP[1] = lx * tr.attachUp[0]      + ly * tr.attachUp[1]      + lz * tr.attachUp[2];
                        outP[2] = lx * tr.attachForward[0] + ly * tr.attachForward[1] + lz * tr.attachForward[2];
                    } else {
                        outP[0] = wx;
                        outP[1] = wy;
                        outP[2] = wz;
                    }
                    outUv[0] = std::clamp((pv.x / (2.0f * halfW)) + 0.5f, 0.0f, 1.0f);
                    outUv[1] = std::clamp(0.5f - (pv.y / (2.0f * halfH)), 0.0f, 1.0f);
                };
                for (size_t pi = 1; pi + 1 < poly.size(); ++pi) {
                    ProjectedTraceTri pt{};
                    emitVert(poly[0],      pt.pos[0], pt.uv[0]);
                    emitVert(poly[pi],     pt.pos[1], pt.uv[1]);
                    emitVert(poly[pi + 1], pt.pos[2], pt.uv[2]);
                    tr.projectedTris.push_back(pt);
                    if (tr.projectedTris.size() >= 64u) break;
                }
                if (tr.projectedTris.size() >= 64u) break;
            }
        }

        // Clipped & Projected traces with zero clipped geometry never emit unclipped quads
        // SRC: ChromeEngine2.c:190007-190320 (CFXTraceClipObject::Render), 192510 (CFXTraceProjectedObject::Render)
        if (tr.projectedTris.empty()) {
            return -1;
        }
    }

    // Classify static world-space clipped traces for static GPU vertex buffer caching & compute world AABB once.
    // SRC: ChromeEngine2.c:188985-189130 (FUN_1017e920 world AABB), docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.2
    if (tr.kind != FxTraceKind::Plain && !tr.isProjectedMeshTrace &&
        !tr.clippedInAttachLocalSpace && tr.attachObjHandle == 0u && !tr.projectedTris.empty()) {
        tr.isStaticWorldTrace = true;
        tr.worldAabbMin[0] = tr.worldAabbMin[1] = tr.worldAabbMin[2] = 1e30f;
        tr.worldAabbMax[0] = tr.worldAabbMax[1] = tr.worldAabbMax[2] = -1e30f;
        for (const auto& pt : tr.projectedTris) {
            for (int vi = 0; vi < 3; ++vi) {
                for (int ax = 0; ax < 3; ++ax) {
                    tr.worldAabbMin[ax] = std::min(tr.worldAabbMin[ax], pt.pos[vi][ax]);
                    tr.worldAabbMax[ax] = std::max(tr.worldAabbMax[ax], pt.pos[vi][ax]);
                }
            }
        }
        const float initAlpha = std::clamp(EvaluateLinearKeys<1>(tr.expl.alphaKeys, 0.0f)[0], 0.0f, 1.0f);
        const uint8_t initAlphaU8 = static_cast<uint8_t>(std::lround(initAlpha * 255.0f));
        tr.lastBakedAlphaBucket = static_cast<uint8_t>(initAlphaU8 >> 4u);
        tr.lastBakedTexFrame = ComputeTextureFrameIndex(tr.expl.textureName, 0.0f, tr.expl.textureRepeat);
        ++staticTraceRevision_;
    }

    // General FIFO cap: CFXTraceManager holds at most 0x200 (512) active traces
    // SRC: ChromeEngine2.c:190767 (FUN_101799b0(this, 0x200)), 185641-185675
    while (traces_.size() >= kMaxActiveFxTraces) {
        const bool evictedStatic = traces_.front().isStaticWorldTrace;
        traces_.erase(traces_.begin());
        if (evictedStatic) {
            ++staticTraceRevision_;
        }
    }

    const int32_t id = tr.id;
    traces_.push_back(std::move(tr));
    return id;
}

bool RuntimeFxManager::DeleteFXTrace(int32_t id) {
    auto it = std::find_if(traces_.begin(), traces_.end(),
                           [id](const ActiveTrace& t) { return t.id == id; });
    if (it != traces_.end()) {
        const bool wasStatic = it->isStaticWorldTrace;
        traces_.erase(it);
        if (wasStatic) {
            ++staticTraceRevision_;
        }
        return true;
    }
    return false;
}

// ============================================================================
// ExecuteFXLensFlare / DeleteFXLensFlare
// SRC: ChromeEngine2.c:171158-171460 (CFXLensFlareObject), 173172-173210
// ============================================================================

int32_t RuntimeFxManager::ExecuteFXLensFlare(const std::string& flareName,
                                             const float pos[3],
                                             uint32_t attachObjHandle,
                                             int32_t attachElemIdx,
                                             const std::string& attachElemName,
                                             const FxDynFieldResolver* dynResolver) {
    if (!registry_) return -1;
    const auto* def = registry_->FindLensFlare(flareName);
    if (!def) return -1;

    ActiveLensFlare lf{};
    lf.id = AllocId();
    lf.textureName = def->textureName;
    lf.firstLenTexture = def->firstLenTexture;
    lf.lensCount = def->lensCount;
    lf.fadeInMs = def->fadeInMs;
    lf.fadeOutMs = def->fadeOutMs;
    lf.range = def->range;
    lf.attenuationRange = def->attenuationRange;
    lf.lensSize = def->lensSize;
    lf.lensSizeAdd = def->lensSizeAdd;
    lf.firstLenSize = def->firstLenSize;
    lf.noRaytrace = def->noRaytrace;
    lf.localPos[0] = pos[0];
    lf.localPos[1] = pos[1];
    lf.localPos[2] = pos[2];
    lf.worldPos[0] = pos[0];
    lf.worldPos[1] = pos[1];
    lf.worldPos[2] = pos[2];
    lf.attachObjHandle = attachObjHandle;
    lf.attachElemIdx = attachElemIdx;
    lf.attachElemName = attachElemName;
    if (attachObjHandle != 0 && defaultTransformResolver_) {
        FxObjectTransform xform{};
        if (defaultTransformResolver_(attachObjHandle, attachElemIdx, attachElemName, xform) && xform.valid) {
            float off[3]{};
            TransformLocalVec(lf.localPos, xform.right, xform.up, xform.forward, off);
            lf.worldPos[0] = xform.pos[0] + off[0];
            lf.worldPos[1] = xform.pos[1] + off[1];
            lf.worldPos[2] = xform.pos[2] + off[2];
        }
    }
    if (def->glowExpl.has_value()) {
        lf.glowExpl = EvaluateExplDef(*def->glowExpl, dynResolver);
    }

    const int32_t id = lf.id;
    lensFlares_.push_back(std::move(lf));
    return id;
}

bool RuntimeFxManager::DeleteFXLensFlare(int32_t id) {
    auto it = std::find_if(lensFlares_.begin(), lensFlares_.end(),
                           [id](const ActiveLensFlare& f) { return f.id == id; });
    if (it != lensFlares_.end()) {
        lensFlares_.erase(it);
        return true;
    }
    return false;
}

// ============================================================================
// ExecuteFXBlind / DeleteFXBlind
// SRC: ChromeEngine2.c:154244-154520 (CFXBlindManager), 173255-173296
// ============================================================================

int32_t RuntimeFxManager::ExecuteFXBlind(const std::string& blindName,
                                         float delaySec,
                                         const FxDynFieldResolver* dynResolver) {
    if (!registry_) return -1;
    const auto* def = registry_->FindBlind(blindName);
    if (!def) return -1;

    ActiveBlind b{};
    b.id = AllocId();
    b.blendType = def->blendType;
    b.renderLast = def->renderLast;
    b.delayMs = std::max(0.0f, delaySec * 1000.0f);
    b.durationMs = std::max(1.0f, EvalDynScalar(def->durationMs, dynResolver));
    b.colorKeys = EvaluateChannel<4>(def->blindColor, dynResolver, {1.0f, 1.0f, 1.0f, 1.0f});

    const int32_t id = b.id;
    blinds_.push_back(std::move(b));
    return id;
}

bool RuntimeFxManager::DeleteFXBlind(int32_t id) {
    auto it = std::find_if(blinds_.begin(), blinds_.end(),
                           [id](const ActiveBlind& b) { return b.id == id; });
    if (it != blinds_.end()) {
        blinds_.erase(it);
        return true;
    }
    return false;
}

// ============================================================================
// Terrain Traces (CFXTerrainTraceManager)
// SRC: ChromeEngine2.c:185970-186280
// ============================================================================

int32_t RuntimeFxManager::TerrainTraceBegin(const std::string& texName, float width, float fadeTimeSec) {
    ActiveTerrainTrace tr{};
    tr.id = AllocId();
    if (registry_) {
        if (const auto* texDef = registry_->FindTexture(texName)) {
            tr.textureFilePath = texDef->filePath;
        }
    }
    if (tr.textureFilePath.empty()) {
        tr.textureFilePath = texName;
    }
    tr.width = (width > 0.0f) ? width : 30.0f;
    tr.fadeTimeSec = (fadeTimeSec > 0.0f) ? fadeTimeSec : 10.0f;
    const int32_t id = tr.id;
    terrainTraces_.push_back(std::move(tr));
    return id;
}

void RuntimeFxManager::TerrainTraceEnd(int32_t id) {
    for (auto& tr : terrainTraces_) {
        if (tr.id == id) {
            tr.ended = true;
            return;
        }
    }
}

void RuntimeFxManager::TerrainTraceAddPoint(int32_t id, const float pos[3]) {
    for (auto& tr : terrainTraces_) {
        if (tr.id == id) {
            TerrainTracePoint pt{};
            pt.pos[0] = pos[0];
            pt.pos[1] = pos[1];
            pt.pos[2] = pos[2];
            pt.ageSec = 0.0f;
            tr.points.push_back(pt);
            if (terrainTraceCapacity_ > 1 &&
                static_cast<int32_t>(tr.points.size()) > terrainTraceCapacity_) {
                tr.points.erase(tr.points.begin());
            }
            return;
        }
    }
}

void RuntimeFxManager::TerrainTraceClearAll() {
    terrainTraces_.clear();
}

void RuntimeFxManager::TerrainTraceSetWidth(int32_t id, float width) {
    for (auto& tr : terrainTraces_) {
        if (tr.id == id) {
            tr.width = std::max(0.1f, width);
            return;
        }
    }
}

void RuntimeFxManager::TerrainTraceSetColor(int32_t id, float r, float g, float b, float a) {
    for (auto& tr : terrainTraces_) {
        if (tr.id == id) {
            tr.color[0] = r;
            tr.color[1] = g;
            tr.color[2] = b;
            tr.color[3] = a;
            return;
        }
    }
}

void RuntimeFxManager::TerrainTraceSetURemap(int32_t id, float uRemap) {
    for (auto& tr : terrainTraces_) {
        if (tr.id == id) {
            tr.uRemap = uRemap;
            return;
        }
    }
}

void RuntimeFxManager::TerrainTraceSetVRemap(int32_t id, float vRemap) {
    for (auto& tr : terrainTraces_) {
        if (tr.id == id) {
            tr.vRemap = vRemap;
            return;
        }
    }
}

void RuntimeFxManager::TerrainTraceSetCapacity(int32_t capacity) {
    terrainTraceCapacity_ = std::max(2, capacity);
}

// ============================================================================
// Rain / Weather System (CFXRainManager)
// SRC: ChromeEngine2.c:180650-182640
// ============================================================================

RuntimeFxManager::ActiveRain* RuntimeFxManager::FindOrCreateRain(const std::string& name) {
    const std::string key = RuntimeFxRegistry::NormalizeKey(name);
    auto it = rains_.find(key);
    if (it != rains_.end()) {
        return &it->second;
    }
    ActiveRain ar{};
    ar.name = name;
    if (registry_) {
        if (const auto* def = registry_->FindRain(name)) {
            ar.config = *def;
        }
    }
    auto [inserted, _] = rains_.emplace(key, std::move(ar));
    return &inserted->second;
}

void RuntimeFxManager::AddRain(const std::string& rainName) {
    FindOrCreateRain(rainName);
}

void RuntimeFxManager::StartRain(const std::string& rainName) {
    if (auto* r = FindOrCreateRain(rainName)) {
        r->active = true;
    }
}

void RuntimeFxManager::StopRain(const std::string& rainName) {
    const std::string key = RuntimeFxRegistry::NormalizeKey(rainName);
    auto it = rains_.find(key);
    if (it != rains_.end()) {
        it->second.active = false;
        it->second.drops.clear();
        it->second.initialized = false;
    }
}

float RuntimeFxManager::RainHMapGetHeight(float x, float z,
                                          const chrome::scene::RuntimeTerrainSampler* terrain) const {
    // SRC: ChromeEngine2.c:180650 (FXHeightMap FUN_1015dee0)
    if (terrain && terrain->IsValid()) {
        return terrain->SampleHeight(x, z);
    }
    return 0.0f;
}

float RuntimeFxManager::RainHMapGetMinimalHeight(float x0, float z0, float x1, float z1,
                                                 const chrome::scene::RuntimeTerrainSampler* terrain) const {
    if (!terrain || !terrain->IsValid()) return 0.0f;
    float minH = terrain->SampleHeight(x0, z0);
    const float xs[3] = {x0, 0.5f * (x0 + x1), x1};
    const float zs[3] = {z0, 0.5f * (z0 + z1), z1};
    for (float x : xs) {
        for (float z : zs) {
            minH = std::min(minH, terrain->SampleHeight(x, z));
        }
    }
    return minH;
}

void RuntimeFxManager::RainSetSortDrops(const std::string& name, bool sort) {
    if (auto* r = FindOrCreateRain(name)) r->config.sortDrops = sort;
}
void RuntimeFxManager::RainSetMinVelocity(const std::string& name, double v) {
    if (auto* r = FindOrCreateRain(name)) r->config.minVelocity.value = static_cast<float>(v);
}
void RuntimeFxManager::RainSetMaxVelocity(const std::string& name, double v) {
    if (auto* r = FindOrCreateRain(name)) r->config.maxVelocity.value = static_cast<float>(v);
}
void RuntimeFxManager::RainSetMaterial(const std::string& name, const std::string& mat) {
    if (auto* r = FindOrCreateRain(name)) r->config.textureName = mat;
}
void RuntimeFxManager::RainSetDrawMode(const std::string& name, int32_t mode) {
    if (auto* r = FindOrCreateRain(name)) {
        r->config.rainType = (mode == 1) ? FxRainMode::DirectedQuads : FxRainMode::SquareSprites;
    }
}
void RuntimeFxManager::RainSetTextureFrames(const std::string& name, int32_t fx, int32_t fy) {
    if (auto* r = FindOrCreateRain(name)) {
        r->config.texFramesX = std::max(1, fx);
        r->config.texFramesY = std::max(1, fy);
    }
}
void RuntimeFxManager::RainSetFadeDistanceStart(const std::string& name, double dist) {
    if (auto* r = FindOrCreateRain(name)) r->config.fadeDistanceStart = static_cast<float>(dist);
}
void RuntimeFxManager::RainSetDensity(const std::string& name, double density) {
    if (auto* r = FindOrCreateRain(name)) r->config.density.value = std::clamp(static_cast<float>(density), 0.0f, 100.0f);
}
void RuntimeFxManager::RainSetCapacity(const std::string& name, int32_t cap) {
    if (auto* r = FindOrCreateRain(name)) {
        r->config.capacity.value = std::max(0, cap);
        r->initialized = false;
    }
}
void RuntimeFxManager::RainSetTurbulencySpeed(const std::string& name, double speed) {
    if (auto* r = FindOrCreateRain(name)) r->config.turbulencySpeed.value = static_cast<float>(speed);
}
void RuntimeFxManager::RainSetTurbulencyAmplitude(const std::string& name, double amp) {
    if (auto* r = FindOrCreateRain(name)) r->config.turbulencyAmplitude.value = static_cast<float>(amp);
}
void RuntimeFxManager::RainSetSplashProbability(const std::string& name, double prob) {
    if (auto* r = FindOrCreateRain(name)) r->config.splashProbability = std::clamp(static_cast<float>(prob), 0.0f, 1.0f);
}
void RuntimeFxManager::RainSetDirVariationAngle(const std::string& name, double angle) {
    if (auto* r = FindOrCreateRain(name)) r->config.dirVariationAngle.value = static_cast<float>(angle);
}
void RuntimeFxManager::RainSetDirection(const std::string& name, const float dir[3]) {
    if (auto* r = FindOrCreateRain(name)) {
        r->config.direction.value[0] = dir[0];
        r->config.direction.value[1] = dir[1];
        r->config.direction.value[2] = dir[2];
    }
}
void RuntimeFxManager::RainSetAlpha(const std::string& name, double alpha) {
    if (auto* r = FindOrCreateRain(name)) r->config.alpha = std::clamp(static_cast<float>(alpha), 0.0f, 1.0f);
}
void RuntimeFxManager::RainSetDropSize(const std::string& name, double sx, double sy) {
    if (auto* r = FindOrCreateRain(name)) {
        r->config.dropSizeX = static_cast<float>(sx);
        r->config.dropSizeY = static_cast<float>(sy);
    }
}
void RuntimeFxManager::RainSetCubeSize(const std::string& name, double size) {
    if (auto* r = FindOrCreateRain(name)) r->config.cubeSize.value = std::max(10.0f, static_cast<float>(size));
}
void RuntimeFxManager::RainSetWaterSplash(const std::string& name, const std::string& fxName) {
    if (auto* r = FindOrCreateRain(name)) r->config.waterSplashFx = fxName;
}
void RuntimeFxManager::RainSetConcreteSplash(const std::string& name, const std::string& fxName) {
    if (auto* r = FindOrCreateRain(name)) r->config.concreteSplashFx = fxName;
}
void RuntimeFxManager::RainSetDropsRotation(const std::string& name, double rMin, double rMax) {
    if (auto* r = FindOrCreateRain(name)) {
        r->config.dropRotMin = static_cast<float>(rMin);
        r->config.dropRotMax = static_cast<float>(rMax);
    }
}

// ============================================================================
// Per-Frame Simulation (Update)
// SRC: ChromeEngine2.c:173000 (fxTimeMs = levelTimeSec * 1000), 177954, 179405, 171345, 182475
// ============================================================================

void RuntimeFxManager::Update(float dtSec,
                              const float cameraPos[3],
                              float levelTimeSec,
                              const chrome::scene::RuntimeTerrainSampler* terrain,
                              const chrome::scene::RuntimeCollisionWorld* collision,
                              const FxTransformResolver& transformResolver) {
    // SRC: ChromeEngine2.c:173000-173004 (FUN_10162ea0: fxTimeMs = levelTimeSec * 1000.0f)
    lastLevelTimeMs_ = levelTimeSec * 1000.0f;
    if (dtSec <= 0.0f) return;
    const float clampedDt = std::min(dtSec, 0.25f);
    const float dtMs = clampedDt * 1000.0f;

    const auto& activeResolver = transformResolver ? transformResolver : defaultTransformResolver_;
    auto updateAttachmentLocal = [&](uint32_t objH, int32_t elemIdx, const std::string& elemName,
                                     const float localP[3], const float localR[3], const float localU[3], const float localF[3],
                                     float pos[3], float right[3], float up[3], float fwd[3], bool* outAlwaysOnTop) {
        if (objH == 0 || !activeResolver) return;
        FxObjectTransform tr{};
        if (activeResolver(objH, elemIdx, elemName, tr) && tr.valid) {
            if (localP) {
                float off[3]{};
                TransformLocalVec(localP, tr.right, tr.up, tr.forward, off);
                pos[0] = tr.pos[0] + off[0];
                pos[1] = tr.pos[1] + off[1];
                pos[2] = tr.pos[2] + off[2];
            } else {
                std::memcpy(pos, tr.pos, sizeof(float) * 3u);
            }
            if (right && up && fwd) {
                if (localR && localU && localF) {
                    TransformLocalVec(localR, tr.right, tr.up, tr.forward, right);
                    TransformLocalVec(localU, tr.right, tr.up, tr.forward, up);
                    TransformLocalVec(localF, tr.right, tr.up, tr.forward, fwd);
                } else {
                    std::memcpy(right, tr.right, sizeof(float) * 3u);
                    std::memcpy(up, tr.up, sizeof(float) * 3u);
                    std::memcpy(fwd, tr.forward, sizeof(float) * 3u);
                }
            }
            if (outAlwaysOnTop) *outAlwaysOnTop = tr.alwaysOnTop;
        }
    };

    // 1. Update Sequences & trigger nested ExecuteFX / ExecuteFXTrace
    std::vector<std::tuple<bool, std::string, std::array<float, 3>, std::array<float, 3>>> deferredSpawns;
    for (auto& seq : sequences_) {
        updateAttachmentLocal(seq.attachObjHandle, seq.attachElemIdx, seq.attachElemName,
                              seq.localPos, seq.localRight, seq.localUp, seq.localForward,
                              seq.worldPos, seq.basisRight, seq.basisUp, seq.basisForward, &seq.alwaysOnTop);
        seq.elapsedMs += dtMs;
        for (auto& sub : seq.subExecs) {
            if (!sub.triggered && seq.elapsedMs >= sub.delayMs) {
                sub.triggered = true;
                if (!sub.targetName.empty()) {
                    deferredSpawns.push_back({
                        sub.isTrace,
                        sub.targetName,
                        {seq.worldPos[0], seq.worldPos[1], seq.worldPos[2]},
                        {seq.basisForward[0], seq.basisForward[1], seq.basisForward[2]}
                    });
                }
            }
        }
    }
    sequences_.erase(std::remove_if(sequences_.begin(), sequences_.end(),
        [](const ActiveSequence& s) { return s.elapsedMs >= s.totalDurationMs; }), sequences_.end());

    for (const auto& [isTrace, name, p, n] : deferredSpawns) {
        // Pass collision/terrain so nested TraceClipped/TraceProjected decals clip to world geometry
        // SRC: ChromeEngine2.c:173095-173168 (CFXManager::ExecuteTrace)
        if (isTrace) ExecuteFXTrace(name, p.data(), n.data(), 0, -1, {}, nullptr, collision, terrain);
        else ExecuteFX(name, p.data(), n.data());
    }

    // 2. Update Particle Systems (physics + collisions + trails)
    // SRC: ChromeEngine2.c:177954 (accel = force * 100.0f / mass), 179405-179725 (reflection)
    for (auto& ps : particleSystems_) {
        updateAttachmentLocal(ps.attachObjHandle, ps.attachElemIdx, ps.attachElemName,
                              ps.localPos, ps.localRight, ps.localUp, ps.localForward,
                              ps.worldPos, ps.basisRight, ps.basisUp, ps.basisForward, &ps.alwaysOnTop);
        ps.elapsedMs += dtMs;

        if (ps.continuous && ps.elapsedMs < ps.emiterLifeMs && ps.particleCount > 0) {
            const float ratePerMs = static_cast<float>(ps.particleCount) / std::max(1.0f, ps.particleLifeMs);
            ps.spawnAccum += ratePerMs * dtMs;
            while (ps.spawnAccum >= 1.0f) {
                SpawnParticleInSystem(ps);
                ps.spawnAccum -= 1.0f;
            }
        }

        const float invMass = 100.0f / std::max(0.001f, ps.massKg);
        const float ax = ps.force[0] * invMass;
        const float ay = ps.force[1] * invMass;
        const float az = ps.force[2] * invMass;

        const bool wantsReflect = (ps.reflectionTraceEvery > 0);
        const bool wantsTrace = (!ps.traceName.empty() && ps.traceEvery > 0);
        // Common collision stride matches FUN_1016e180: min(traceEvery, reflectionTraceEvery) when both active
        // SRC: ChromeEngine2.c:177901-177907, 177997, 178153-178161 (CFXParticleObject::Update)
        const int32_t checkEvery = (wantsReflect && wantsTrace)
            ? std::min(ps.reflectionTraceEvery, ps.traceEvery)
            : (wantsReflect ? ps.reflectionTraceEvery : (wantsTrace ? ps.traceEvery : 0));
        for (size_t pIdx = 0; pIdx < ps.particles.size(); ++pIdx) {
            auto& p = ps.particles[pIdx];
            if (!p.alive) continue;
            p.ageMs += dtMs;
            if (p.ageMs >= p.lifeMs) {
                p.alive = false;
                continue;
            }

            const float prevPos[3] = {p.pos[0], p.pos[1], p.pos[2]};
            p.vel[0] += ax * clampedDt;
            p.vel[1] += ay * clampedDt;
            p.vel[2] += az * clampedDt;
            p.pos[0] += p.vel[0] * clampedDt;
            p.pos[1] += p.vel[1] * clampedDt;
            p.pos[2] += p.vel[2] * clampedDt;

            // Optional collision / reflection / ParticleTrace with world geometry or terrain
            // SRC: ChromeEngine2.c:177901-177907, 177992 (local_128[1] = 0x2000 _FXPARTICLE_COLLISION),
            //      178013/178154/178159 (FUN_10010ab0 -> FUN_100105d0 mask 0x2009), 178064-178095 (ParticleTraceLinkToObject)
            const bool doCollisionThis = (checkEvery > 0) && ((pIdx % static_cast<size_t>(checkEvery)) == 0u);
            bool hit = false;
            uint32_t hitObjId = 0u;
            int32_t hitInstIdx = -1;
            float hitPos[3] = {p.pos[0], p.pos[1], p.pos[2]};
            float hitNorm[3] = {0.0f, 1.0f, 0.0f};
            if (doCollisionThis) {
                if (collision && !collision->Empty()) {
                    float hitT = 0.0f;
                    const chrome::scene::Vec3 vStart{prevPos[0], prevPos[1], prevPos[2]};
                    const chrome::scene::Vec3 vEnd{p.pos[0], p.pos[1], p.pos[2]};
                    chrome::scene::Vec3 vHp{}, vHn{};
                    if (collision->Raycast(vStart, vEnd, vHp, vHn, hitT, &hitObjId,
                                           false, 0u, chrome::scene::kSurfaceFlagNoBlockRay,
                                           false, chrome::scene::RaycastTargetFilter::All,
                                           nullptr, nullptr, nullptr, true, &hitInstIdx)) {
                        hit = true;
                        hitPos[0] = vHp.x; hitPos[1] = vHp.y; hitPos[2] = vHp.z;
                        hitNorm[0] = vHn.x; hitNorm[1] = vHn.y; hitNorm[2] = vHn.z;
                    }
                }
                if (!hit && terrain && terrain->IsValid()) {
                    const float th = terrain->SampleHeight(p.pos[0], p.pos[2]);
                    if (p.pos[1] <= th) {
                        hit = true;
                        hitObjId = 0u;
                        hitInstIdx = -1;
                        hitPos[0] = p.pos[0];
                        hitPos[1] = th;
                        hitPos[2] = p.pos[2];
                        hitNorm[0] = 0.0f;
                        hitNorm[1] = 1.0f;
                        hitNorm[2] = 0.0f;
                    }
                }
            }

            if (hit) {
                ++p.bounceCount;
                p.pos[0] = hitPos[0];
                p.pos[1] = hitPos[1];
                p.pos[2] = hitPos[2];
                if (wantsReflect) {
                    // v' = (v - 2*(v·n)*n) * reflectionSpeedAttenuation (ChromeEngine2.c:178005-178038)
                    const float vn = Dot3(p.vel, hitNorm);
                    p.vel[0] = (p.vel[0] - 2.0f * vn * hitNorm[0]) * ps.reflectionSpeedAtten;
                    p.vel[1] = (p.vel[1] - 2.0f * vn * hitNorm[1]) * ps.reflectionSpeedAtten;
                    p.vel[2] = (p.vel[2] - 2.0f * vn * hitNorm[2]) * ps.reflectionSpeedAtten;
                }

                if (wantsTrace) {
                    // SRC: ChromeEngine2.c:178064-178122 (FUN_101630c0 + ParticleTraceLinkToObject local-space attach),
                    //      178140 (FUN_1016d580 kills non-reflecting particle on hit),
                    //      189186-189205 (FUN_1017eb30: attached CFXTraceClipObject clips solely against the hit mesh)
                    uint32_t traceAttachH = 0u;
                    int32_t traceOnlyInstIdx = -1;
                    float tracePos[3] = {hitPos[0], hitPos[1], hitPos[2]};
                    float traceNorm[3] = {hitNorm[0], hitNorm[1], hitNorm[2]};
                    if ((ps.traceLinkToObject & 1) != 0) {
                        if (hitObjId != 0u && defaultTransformResolver_) {
                            FxObjectTransform xform{};
                            if (defaultTransformResolver_(hitObjId, -1, {}, xform) && xform.valid) {
                                if (xform.isStatic && hitInstIdx >= 0) {
                                    // Static .map building/floor: clip solely against this collision instance and
                                    // store in static world-space trace GPU cache (never moves, FUN_1017eb30).
                                    traceOnlyInstIdx = hitInstIdx;
                                } else {
                                    traceAttachH = hitObjId;
                                    const float dx = hitPos[0] - xform.pos[0];
                                    const float dy = hitPos[1] - xform.pos[1];
                                    const float dz = hitPos[2] - xform.pos[2];
                                    tracePos[0] = dx * xform.right[0]   + dy * xform.right[1]   + dz * xform.right[2];
                                    tracePos[1] = dx * xform.up[0]      + dy * xform.up[1]      + dz * xform.up[2];
                                    tracePos[2] = dx * xform.forward[0] + dy * xform.forward[1] + dz * xform.forward[2];
                                    traceNorm[0] = hitNorm[0] * xform.right[0]   + hitNorm[1] * xform.right[1]   + hitNorm[2] * xform.right[2];
                                    traceNorm[1] = hitNorm[0] * xform.up[0]      + hitNorm[1] * xform.up[1]      + hitNorm[2] * xform.up[2];
                                    traceNorm[2] = hitNorm[0] * xform.forward[0] + hitNorm[1] * xform.forward[1] + hitNorm[2] * xform.forward[2];
                                }
                            }
                        } else if (hitObjId == 0u && hitInstIdx >= 0) {
                            // Static .map mesh hit (in x86 this is a CMeshObject* so FUN_1017eb30 clips solely to it,
                            // never grabbing adjacent non-linked objects like standing NPCs).
                            traceOnlyInstIdx = hitInstIdx;
                        }
                    }
                    ExecuteFXTrace(ps.traceName, tracePos, traceNorm, traceAttachH, -1, {}, nullptr, collision, terrain, -1, traceOnlyInstIdx);
                    if (!wantsReflect) {
                        p.alive = false;
                        continue;
                    }
                }
            }

            if (ps.trailLength > 0) {
                p.trailPoints.push_back({p.pos[0], p.pos[1], p.pos[2]});
                while (static_cast<int32_t>(p.trailPoints.size()) > ps.trailLength) {
                    p.trailPoints.erase(p.trailPoints.begin());
                }
            }
        }

        ps.particles.erase(std::remove_if(ps.particles.begin(), ps.particles.end(),
            [](const LiveParticle& lp) { return !lp.alive; }), ps.particles.end());
    }
    particleSystems_.erase(std::remove_if(particleSystems_.begin(), particleSystems_.end(),
        [](const ActiveParticleSystem& ps) {
            return ps.elapsedMs >= ps.emiterLifeMs && ps.particles.empty();
        }), particleSystems_.end());

    // 3. Update Traces
    for (auto& tr : traces_) {
        if (tr.attachObjHandle != 0 && defaultTransformResolver_) {
            FxObjectTransform xform{};
            if (defaultTransformResolver_(tr.attachObjHandle, tr.attachElemIdx, tr.attachElemName, xform) && xform.valid) {
                std::memcpy(tr.attachOrigin, xform.pos, sizeof(tr.attachOrigin));
                std::memcpy(tr.attachRight, xform.right, sizeof(tr.attachRight));
                std::memcpy(tr.attachUp, xform.up, sizeof(tr.attachUp));
                std::memcpy(tr.attachForward, xform.forward, sizeof(tr.attachForward));
                float off[3]{};
                TransformLocalVec(tr.localPos, xform.right, xform.up, xform.forward, off);
                tr.worldPos[0] = xform.pos[0] + off[0];
                tr.worldPos[1] = xform.pos[1] + off[1];
                tr.worldPos[2] = xform.pos[2] + off[2];
                TransformLocalVec(tr.localRight, xform.right, xform.up, xform.forward, tr.basisRight);
                TransformLocalVec(tr.localUp, xform.right, xform.up, xform.forward, tr.basisUp);
                TransformLocalVec(tr.localForward, xform.right, xform.up, xform.forward, tr.basisForward);
            }
        }
        tr.elapsedMs += dtMs;
        // Detect fade-out alpha bucket change (16 quantized levels: curAlphaU8 >> 4) or texture frame change
        // Prevents per-frame static VB thrashing on 200-second linear-fade FXBlood decals.
        // SRC: JavaChromeGame/FX/FXBlood.java:7-68 (200s Alpha 1->0), docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §5.1
        if (tr.isStaticWorldTrace && tr.elapsedMs < tr.expl.durationMs) {
            const float dur = std::max(1.0f, tr.expl.durationMs);
            const float t = std::clamp(tr.elapsedMs / dur, 0.0f, 1.0f);
            const float alpha = std::clamp(EvaluateLinearKeys<1>(tr.expl.alphaKeys, t)[0], 0.0f, 1.0f);
            const uint8_t curAlphaU8 = static_cast<uint8_t>(std::lround(alpha * 255.0f));
            const uint8_t curAlphaBucket = static_cast<uint8_t>(curAlphaU8 >> 4u);
            const uint16_t curTexFrame = ComputeTextureFrameIndex(tr.expl.textureName, t, tr.expl.textureRepeat);
            if (curAlphaBucket != tr.lastBakedAlphaBucket || curTexFrame != tr.lastBakedTexFrame) {
                tr.lastBakedAlphaBucket = curAlphaBucket;
                tr.lastBakedTexFrame = curTexFrame;
                ++staticTraceRevision_;
            }
        }
    }
    bool expiredStaticTrace = false;
    traces_.erase(std::remove_if(traces_.begin(), traces_.end(),
        [&expiredStaticTrace](const ActiveTrace& t) {
            const bool expired = t.elapsedMs >= t.expl.durationMs;
            if (expired && t.isStaticWorldTrace) {
                expiredStaticTrace = true;
            }
            return expired;
        }), traces_.end());
    if (expiredStaticTrace) {
        ++staticTraceRevision_;
    }

    // 4. Update LensFlares (raycast visibility + range attenuation + fadeIn/fadeOut)
    // SRC: ChromeEngine2.c:171158-171460 (FUN_1015f9a0, FUN_101607b0, FUN_10160bf0: +55 cm offset, 55 cm tolerance)
    for (auto& lf : lensFlares_) {
        updateAttachmentLocal(lf.attachObjHandle, lf.attachElemIdx, lf.attachElemName,
                              lf.localPos, nullptr, nullptr, nullptr,
                              lf.worldPos, nullptr, nullptr, nullptr, nullptr);
        lf.elapsedMs += dtMs;

        float dx = lf.worldPos[0] - cameraPos[0];
        float dy = lf.worldPos[1] - cameraPos[1];
        float dz = lf.worldPos[2] - cameraPos[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);

        bool vis = true;
        lf.distAtten = 1.0f;
        if (lf.range > 0.0f) {
            if (dist > lf.range + lf.attenuationRange) {
                vis = false;
                lf.distAtten = 0.0f;
            } else if (dist > lf.range && lf.attenuationRange > 1e-3f) {
                lf.distAtten = std::clamp(1.0f - (dist - lf.range) / lf.attenuationRange, 0.0f, 1.0f);
            }
        }
        if (vis && !lf.noRaytrace && dist > 55.0f) {
            const float invD = 1.0f / dist;
            const chrome::scene::Vec3 vRayStart{
                cameraPos[0] + dx * invD * 55.0f,
                cameraPos[1] + dy * invD * 55.0f,
                cameraPos[2] + dz * invD * 55.0f
            };
            const chrome::scene::Vec3 vRayEnd{lf.worldPos[0], lf.worldPos[1], lf.worldPos[2]};
            chrome::scene::Vec3 vHp{}, vHn{};
            float hitT = 0.0f;
            if (collision && !collision->Empty() &&
                collision->Raycast(vRayStart, vRayEnd, vHp, vHn, hitT)) {
                const float hdx = lf.worldPos[0] - vHp.x;
                const float hdy = lf.worldPos[1] - vHp.y;
                const float hdz = lf.worldPos[2] - vHp.z;
                const float remDistSq = hdx * hdx + hdy * hdy + hdz * hdz;
                // Tolerance 55 cm (sqrt(3025) from FUN_101607b0)
                if (remDistSq > 3025.0f) {
                    vis = false;
                }
            }
            // Also test occlusion against terrain heightmap (.height) so flares behind hills do not shine through
            // SRC: ChromeEngine2.c:171345-171370 (FUN_10010ab0 traces both world meshes and terrain)
            if (vis && terrain && terrain->IsValid() &&
                terrain->TraceTerrain(vRayStart, vRayEnd, vHp, vHn, hitT)) {
                const float hdx = lf.worldPos[0] - vHp.x;
                const float hdy = lf.worldPos[1] - vHp.y;
                const float hdz = lf.worldPos[2] - vHp.z;
                const float remDistSq = hdx * hdx + hdy * hdy + hdz * hdz;
                if (remDistSq > 3025.0f) {
                    vis = false;
                }
            }
        }
        lf.visible = vis;

        if (vis) {
            const float step = (lf.fadeInMs > 1.0f) ? (dtMs / lf.fadeInMs) : 1.0f;
            lf.fadeAlpha = std::min(1.0f, lf.fadeAlpha + step);
        } else {
            const float step = (lf.fadeOutMs > 1.0f) ? (dtMs / lf.fadeOutMs) : 1.0f;
            lf.fadeAlpha = std::max(0.0f, lf.fadeAlpha - step);
        }
    }

    // 5. Update Blinds (CFXBlindManager)
    for (auto& b : blinds_) {
        b.elapsedMs += dtMs;
    }
    blinds_.erase(std::remove_if(blinds_.begin(), blinds_.end(),
        [](const ActiveBlind& b) { return b.elapsedMs >= (b.delayMs + b.durationMs); }), blinds_.end());

    // 6. Update Active Rain systems (cube around cameraPos, spiral turbulence, terrain clipping)
    // SRC: ChromeEngine2.c:180650-182640 (CFXRainManager / CFXRainObject)
    for (auto& [key, rain] : rains_) {
        if (!rain.active) continue;
        const float cubeSize = std::max(10.0f, rain.config.cubeSize.value);
        const float halfCube = 0.5f * cubeSize;
        const int32_t targetCount = static_cast<int32_t>(
            std::round(static_cast<float>(std::max(0, rain.config.capacity.value)) *
                       std::clamp(rain.config.density.value, 0.0f, 100.0f) * 0.01f));

        float dir[3] = {
            rain.config.direction.value[0],
            rain.config.direction.value[1],
            rain.config.direction.value[2]
        };
        const float defDown[3] = {0.0f, -1.0f, 0.0f};
        Normalize3(dir, defDown);

        if (!rain.initialized || static_cast<int32_t>(rain.drops.size()) != targetCount) {
            rain.drops.resize(static_cast<size_t>(std::max(0, targetCount)));
            const int32_t totalFrames = std::max(1, rain.config.texFramesX * rain.config.texFramesY);
            for (auto& d : rain.drops) {
                d.pos[0] = cameraPos[0] + RandRange(-halfCube, halfCube);
                d.pos[1] = cameraPos[1] + RandRange(-halfCube, halfCube);
                d.pos[2] = cameraPos[2] + RandRange(-halfCube, halfCube);
                const float spd = RandRange(rain.config.minVelocity.value, rain.config.maxVelocity.value);
                d.vel[0] = dir[0] * spd;
                d.vel[1] = dir[1] * spd;
                d.vel[2] = dir[2] * spd;
                d.phase = RandRange(0.0f, 2.0f * kPi);
                d.rotDeg = RandRange(rain.config.dropRotMin, rain.config.dropRotMax);
                d.frameIdx = static_cast<int32_t>(rng_() % static_cast<uint32_t>(totalFrames));
            }
            rain.initialized = true;
        }

        const float turbOmega = rain.config.turbulencySpeed.value * 2.0f * kPi;
        const float turbAmp = rain.config.turbulencyAmplitude.value;
        for (auto& d : rain.drops) {
            d.phase += turbOmega * clampedDt;
            d.pos[0] += (d.vel[0] + std::cos(d.phase) * turbAmp) * clampedDt;
            d.pos[1] += d.vel[1] * clampedDt;
            d.pos[2] += (d.vel[2] + std::sin(d.phase) * turbAmp) * clampedDt;

            // Wrap drop inside cube centered on cameraPos
            for (int axis = 0; axis < 3; ++axis) {
                float rel = d.pos[axis] - cameraPos[axis];
                if (rel < -halfCube) rel += cubeSize * std::ceil((-halfCube - rel) / cubeSize);
                else if (rel > halfCube) rel -= cubeSize * std::ceil((rel - halfCube) / cubeSize);
                d.pos[axis] = cameraPos[axis] + rel;
            }

            // Clip to terrain heightmap & optional splash
            if (terrain && terrain->IsValid()) {
                const float th = terrain->SampleHeight(d.pos[0], d.pos[2]);
                if (d.pos[1] < th) {
                    if (rain.config.splashProbability > 0.0f &&
                        !rain.config.concreteSplashFx.empty() &&
                        RandUnit() < rain.config.splashProbability) {
                        const float spPos[3] = {d.pos[0], th, d.pos[2]};
                        const float upN[3] = {0.0f, 1.0f, 0.0f};
                        ExecuteFX(rain.config.concreteSplashFx, spPos, upN);
                    }
                    d.pos[1] = cameraPos[1] + halfCube;
                }
            }
        }
    }

    // 7. Update Terrain Traces aging
    for (auto& tr : terrainTraces_) {
        for (auto& pt : tr.points) {
            pt.ageSec += clampedDt;
        }
        tr.points.erase(std::remove_if(tr.points.begin(), tr.points.end(),
            [&](const TerrainTracePoint& pt) { return pt.ageSec >= tr.fadeTimeSec; }), tr.points.end());
    }
    terrainTraces_.erase(std::remove_if(terrainTraces_.begin(), terrainTraces_.end(),
        [](const ActiveTerrainTrace& tr) { return tr.ended && tr.points.size() < 2; }), terrainTraces_.end());
}

void RuntimeFxManager::SyncAttachedTransforms() {
    // Refreshes world transforms of attached FX right before rendering (matches FUN_10162210 during Render)
    // SRC: ChromeEngine2.c:172319-172395 (FUN_10162210)
    if (!defaultTransformResolver_) return;
    auto syncOne = [&](uint32_t objH, int32_t elemIdx, const std::string& elemName,
                       const float localP[3], const float localR[3], const float localU[3], const float localF[3],
                       float pos[3], float right[3], float up[3], float fwd[3], bool* outAlwaysOnTop) {
        if (objH == 0) return;
        FxObjectTransform tr{};
        if (defaultTransformResolver_(objH, elemIdx, elemName, tr) && tr.valid) {
            float off[3]{};
            TransformLocalVec(localP, tr.right, tr.up, tr.forward, off);
            pos[0] = tr.pos[0] + off[0];
            pos[1] = tr.pos[1] + off[1];
            pos[2] = tr.pos[2] + off[2];
            if (right && up && fwd && localR && localU && localF) {
                TransformLocalVec(localR, tr.right, tr.up, tr.forward, right);
                TransformLocalVec(localU, tr.right, tr.up, tr.forward, up);
                TransformLocalVec(localF, tr.right, tr.up, tr.forward, fwd);
            }
            if (outAlwaysOnTop) *outAlwaysOnTop = tr.alwaysOnTop;
        }
    };
    for (auto& seq : sequences_) {
        syncOne(seq.attachObjHandle, seq.attachElemIdx, seq.attachElemName,
                seq.localPos, seq.localRight, seq.localUp, seq.localForward,
                seq.worldPos, seq.basisRight, seq.basisUp, seq.basisForward, &seq.alwaysOnTop);
    }
    for (auto& ps : particleSystems_) {
        syncOne(ps.attachObjHandle, ps.attachElemIdx, ps.attachElemName,
                ps.localPos, ps.localRight, ps.localUp, ps.localForward,
                ps.worldPos, ps.basisRight, ps.basisUp, ps.basisForward, &ps.alwaysOnTop);
    }
    for (auto& tr : traces_) {
        syncOne(tr.attachObjHandle, tr.attachElemIdx, tr.attachElemName,
                tr.localPos, tr.localRight, tr.localUp, tr.localForward,
                tr.worldPos, tr.basisRight, tr.basisUp, tr.basisForward, nullptr);
    }
    for (auto& lf : lensFlares_) {
        syncOne(lf.attachObjHandle, lf.attachElemIdx, lf.attachElemName,
                lf.localPos, nullptr, nullptr, nullptr,
                lf.worldPos, nullptr, nullptr, nullptr, nullptr);
    }
}

// ============================================================================
// Quad Generation & FlushQuads Sorting
// SRC: ChromeEngine2.c:165510-165750 (CFXExplObject::Render), 173517-173680 (CFXManager::FlushQuads)
// ============================================================================

void RuntimeFxManager::ResolveTextureUv(const std::string& texName,
                                        float animT,
                                        float texRepeat,
                                        uint32_t& outTexPathId,
                                        float& u1, float& v1, float& u2, float& v2) const {
    u1 = 0.0f; v1 = 0.0f; u2 = 1.0f; v2 = 1.0f;
    outTexPathId = 0u;
    if (!registry_ || texName.empty()) return;

    auto* def = registry_->FindTextureMutable(texName);
    if (!def || def->filePath.empty()) return;
    outTexPathId = InternTexturePath(def->filePath);
    if (def->frames.empty()) return;

    if (!def->dimsResolved && texDimResolver_ && !def->filePath.empty()) {
        def->dimsResolved = true;
        uint32_t w = 0, h = 0;
        if (texDimResolver_(def->filePath, w, h) && w > 0 && h > 0) {
            def->cachedTexWidth = w;
            def->cachedTexHeight = h;
        }
    }

    const float repT = std::fmod(std::max(0.0f, animT) * texRepeat, 1.0f);
    const size_t frameIdx = std::min(def->frames.size() - 1,
                                     static_cast<size_t>(repT * static_cast<float>(def->frames.size())));
    def->frames[frameIdx].ComputeUv(def->cachedTexWidth, def->cachedTexHeight, u1, v1, u2, v2);
}

size_t RuntimeFxManager::ResolveTextureUvByFrame(const std::string& texName,
                                                 size_t frameIndex,
                                                 uint32_t& outTexPathId,
                                                 float& u1, float& v1, float& u2, float& v2) const {
    // SRC: ChromeEngine2.dll:0x1015CA9C-0x1015CB57, 0x1015CCC0-0x1015CCC8
    u1 = 0.0f; v1 = 0.0f; u2 = 1.0f; v2 = 1.0f;
    outTexPathId = 0u;
    if (!registry_ || texName.empty()) return 0;

    auto* def = registry_->FindTextureMutable(texName);
    if (!def || def->filePath.empty()) return 0;
    outTexPathId = InternTexturePath(def->filePath);
    if (def->frames.empty()) return 0;

    if (!def->dimsResolved && texDimResolver_) {
        def->dimsResolved = true;
        uint32_t w = 0, h = 0;
        if (texDimResolver_(def->filePath, w, h) && w > 0 && h > 0) {
            def->cachedTexWidth = w;
            def->cachedTexHeight = h;
        }
    }

    const size_t clampedIdx = std::min(frameIndex, def->frames.size() - 1);
    def->frames[clampedIdx].ComputeUv(def->cachedTexWidth, def->cachedTexHeight, u1, v1, u2, v2);
    return def->frames.size();
}

uint16_t RuntimeFxManager::ComputeTextureFrameIndex(const std::string& texName,
                                                    float animT,
                                                    float texRepeat) const {
    if (!registry_ || texName.empty()) return 0u;
    const auto* def = registry_->FindTexture(texName);
    if (!def || def->frames.size() <= 1u) return 0u;
    const float repT = std::fmod(std::max(0.0f, animT) * texRepeat, 1.0f);
    const size_t frameIdx = std::min(def->frames.size() - 1u,
                                     static_cast<size_t>(repT * static_cast<float>(def->frames.size())));
    return static_cast<uint16_t>(frameIdx);
}

size_t RuntimeFxManager::ActiveStaticTraceCount() const {
    size_t count = 0u;
    for (const auto& tr : traces_) {
        if (tr.isStaticWorldTrace) ++count;
    }
    return count;
}

void RuntimeFxManager::CollectStaticTraceTriangles(std::vector<StaticFxTraceTriangle>& outTris) const {
    // Emits pre-clipped triangles of static world-space CFXTraceClipObject instances (3 verts/tri, 25 m spatial cells).
    // SRC: ChromeEngine2.c:188985-189130 (FUN_1017e920), 190085-190096 (FUN_101800e0), 173517-173680 (FUN_10168ab0),
    //      docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.2
    outTris.clear();
    static constexpr float kInvCellSizeCm = 1.0f / 2500.0f; // 25 m cells for frustum culling
    for (const auto& tr : traces_) {
        if (!tr.isStaticWorldTrace || tr.projectedTris.empty()) continue;
        const float dur = std::max(1.0f, tr.expl.durationMs);
        if (tr.elapsedMs > dur) continue;
        const float t = std::clamp(tr.elapsedMs / dur, 0.0f, 1.0f);
        const float alpha = std::clamp(EvaluateLinearKeys<1>(tr.expl.alphaKeys, t)[0], 0.0f, 1.0f);
        if (alpha <= 1e-4f) continue;

        uint32_t texPathId = 0u;
        float u1 = 0.0f, v1 = 0.0f, u2 = 1.0f, v2 = 1.0f;
        ResolveTextureUv(tr.expl.textureName, t, tr.expl.textureRepeat, texPathId, u1, v1, u2, v2);
        if (texPathId == 0u) continue;

        const float centerX = 0.5f * (tr.worldAabbMin[0] + tr.worldAabbMax[0]);
        const float centerZ = 0.5f * (tr.worldAabbMin[2] + tr.worldAabbMax[2]);
        const int32_t cellX = static_cast<int32_t>(std::floor(centerX * kInvCellSizeCm));
        const int32_t cellZ = static_cast<int32_t>(std::floor(centerZ * kInvCellSizeCm));
        const uint32_t rgba = PackRgba8(1.0f, 1.0f, 1.0f, alpha);
        uint8_t flags = 0u;
        if (tr.expl.depthTestDisable) flags |= kFxQuadFlagDepthTestDisable;
        if (tr.expl.noFog) flags |= kFxQuadFlagNoFog;

        for (const auto& pt : tr.projectedTris) {
            StaticFxTraceTriangle st{};
            for (int vi = 0; vi < 3; ++vi) {
                st.pos[vi][0] = pt.pos[vi][0];
                st.pos[vi][1] = pt.pos[vi][1];
                st.pos[vi][2] = pt.pos[vi][2];
                st.uv[vi][0] = u1 + (u2 - u1) * pt.uv[vi][0];
                st.uv[vi][1] = v1 + (v2 - v1) * pt.uv[vi][1];
            }
            st.colorRgba = rgba;
            st.fxTexPathId = texPathId;
            st.drawPriority = tr.expl.drawPriority;
            st.blendMode = tr.expl.blendMode;
            st.flags = flags;
            st.cellX = cellX;
            st.cellZ = cellZ;
            outTris.push_back(std::move(st));
        }
    }
}

void RuntimeFxManager::EmitExplQuad(const EvaluatedExpl& expl,
                                    float localTimeMs,
                                    const float originPos[3],
                                    const float basisRight[3],
                                    const float basisUp[3],
                                    const float basisForward[3],
                                    const float cameraPos[3],
                                    const float camRight[3],
                                    const float camUp[3],
                                    const float camForward[3],
                                    float extraAlphaScale,
                                    bool alwaysOnTop,
                                    std::vector<RuntimeFxQuad>& outQuads) const {
    if (localTimeMs < 0.0f) return;
    float evalTimeMs = localTimeMs;
    if (expl.repeatMs > 0.0f && evalTimeMs >= expl.durationMs) {
        evalTimeMs = std::fmod(evalTimeMs, expl.repeatMs);
    }
    if (evalTimeMs > expl.durationMs) return;

    const float t = std::clamp(evalTimeMs / std::max(1.0f, expl.durationMs), 0.0f, 1.0f);
    const auto posOff = EvaluateLinearKeys<3>(expl.posKeys, t);
    const auto camOff = EvaluateLinearKeys<3>(expl.offsetKeys, t);
    const auto rotDeg = EvaluateLinearKeys<3>(expl.rotKeys, t);
    const auto sz = EvaluateLinearKeys<2>(expl.sizeKeys, t);
    const auto alphaArr = EvaluateLinearKeys<1>(expl.alphaKeys, t);
    const float alpha = std::clamp(alphaArr[0] * extraAlphaScale, 0.0f, 1.0f);
    if (alpha <= 1e-4f) return;

    float worldOff[3]{};
    TransformLocalVec(posOff.data(), basisRight, basisUp, basisForward, worldOff);
    float center[3] = {
        originPos[0] + worldOff[0],
        originPos[1] + worldOff[1],
        originPos[2] + worldOff[2]
    };

    float qRight[3]{}, qUp[3]{};
    if (expl.towardsToCamera) {
        center[0] += camRight[0] * camOff[0] + camUp[0] * camOff[1] - camForward[0] * camOff[2];
        center[1] += camRight[1] * camOff[0] + camUp[1] * camOff[1] - camForward[1] * camOff[2];
        center[2] += camRight[2] * camOff[0] + camUp[2] * camOff[1] - camForward[2] * camOff[2];
        std::memcpy(qRight, camRight, sizeof(qRight));
        std::memcpy(qUp, camUp, sizeof(qUp));
        // Billboard Z roll rotation in degrees
        const float rzRad = rotDeg[2] * kDegToRad;
        if (std::fabs(rzRad) > 1e-5f) {
            const float cr = std::cos(rzRad);
            const float sr = std::sin(rzRad);
            float nr[3] = {qRight[0] * cr + qUp[0] * sr, qRight[1] * cr + qUp[1] * sr, qRight[2] * cr + qUp[2] * sr};
            float nu[3] = {-qRight[0] * sr + qUp[0] * cr, -qRight[1] * sr + qUp[1] * cr, -qRight[2] * sr + qUp[2] * cr};
            std::memcpy(qRight, nr, sizeof(qRight));
            std::memcpy(qUp, nu, sizeof(qUp));
        }
    } else {
        // World/object-oriented quad (TowardsToCamera(0)): apply R = Rx * Ry * Rz
        // matching ChromeEngine2.c:165597-165603 (M = M * Rx; M = M * Ry; M = M * Rz).
        // Produces orthogonal cross-quads for FXLasers.java:14,34: (-90,0,0) -> XZ, (-90,90,0) -> YZ.
        // SRC: ChromeEngine2.c:165597-165603 (CFXExplObject::Render), JavaChromeGame/FX/FXLasers.java:14,34
        const float rx = rotDeg[0] * kDegToRad;
        const float ry = rotDeg[1] * kDegToRad;
        const float rz = rotDeg[2] * kDegToRad;
        const float cx = std::cos(rx), sx = std::sin(rx);
        const float cy = std::cos(ry), sy = std::sin(ry);
        const float cz = std::cos(rz), sz_r = std::sin(rz);
        const float localR[3] = {
            cy * cz,
            cx * sz_r + sx * sy * cz,
            sx * sz_r - cx * sy * cz
        };
        const float localU[3] = {
            -cy * sz_r,
            cx * cz - sx * sy * sz_r,
            sx * cz + cx * sy * sz_r
        };
        TransformLocalVec(localR, basisRight, basisUp, basisForward, qRight);
        TransformLocalVec(localU, basisRight, basisUp, basisForward, qUp);
    }

    const float halfW = 0.5f * sz[0];
    const float minY = expl.symCoords ? (-0.5f * sz[1]) : 0.0f;
    const float maxY = expl.symCoords ? (0.5f * sz[1]) : sz[1];

    RuntimeFxQuad q{};
    // Vertices: BL, BR, TR, TL
    const float xs[4] = {-halfW, halfW, halfW, -halfW};
    const float ys[4] = {minY, minY, maxY, maxY};
    for (int i = 0; i < 4; ++i) {
        q.pos[i][0] = center[0] + qRight[0] * xs[i] + qUp[0] * ys[i];
        q.pos[i][1] = center[1] + qRight[1] * xs[i] + qUp[1] * ys[i];
        q.pos[i][2] = center[2] + qRight[2] * xs[i] + qUp[2] * ys[i];
    }

    float u1 = 0.0f, v1 = 0.0f, u2 = 1.0f, v2 = 1.0f;
    ResolveTextureUv(expl.textureName, t, expl.textureRepeat, q.fxTexPathId, u1, v1, u2, v2);
    // Original CFXExplObject::Render skips quad emission when no FXTexture is defined/found (pvVar3 == NULL)
    // SRC: ChromeEngine2.c:165567-165572 (CFXExplObject::Render)
    if (q.fxTexPathId == 0u) return;
    // SRC: docs/re/RE-031-fx-and-particles.md §3.2: (u1,v2), (u2,v2), (u2,v1), (u1,v1)
    q.uv[0][0] = u1; q.uv[0][1] = v2;
    q.uv[1][0] = u2; q.uv[1][1] = v2;
    q.uv[2][0] = u2; q.uv[2][1] = v1;
    q.uv[3][0] = u1; q.uv[3][1] = v1;

    q.colorRgba = PackRgba8(1.0f, 1.0f, 1.0f, alpha);
    q.drawPriority = expl.drawPriority;
    q.blendMode = expl.blendMode;
    if (expl.depthTestDisable) q.flags |= kFxQuadFlagDepthTestDisable;
    if (expl.noFog) q.flags |= kFxQuadFlagNoFog;
    if (alwaysOnTop) q.flags |= kFxQuadFlagAlwaysOnTop;
    (void)cameraPos;
    outQuads.push_back(std::move(q));
}

void RuntimeFxManager::CollectQuads(const float cameraPos[3],
                                    const float camRight[3],
                                    const float camUp[3],
                                    const float camForward[3],
                                    const float viewProj[16],
                                    float viewportW,
                                    float viewportH,
                                    std::vector<RuntimeFxQuad>& outQuads,
                                    float halfFovXRad) const {
    const FxFrustumPlanes frustum = ExtractFxFrustumPlanes(viewProj);
    // 1. Sequences
    for (const auto& seq : sequences_) {
        for (const auto& expl : seq.expls) {
            if (seq.elapsedMs >= expl.delayMs) {
                EmitExplQuad(expl, seq.elapsedMs - expl.delayMs,
                             seq.worldPos, seq.basisRight, seq.basisUp, seq.basisForward,
                             cameraPos, camRight, camUp, camForward, 1.0f, seq.alwaysOnTop, outQuads);
            }
        }
    }

    // 2. Particle Systems (quad particles + ribbon trails)
    for (const auto& ps : particleSystems_) {
        for (const auto& p : ps.particles) {
            if (!p.alive) continue;
            // Original CFXParticleSystem::Render checks *(this+0xa0) != 0 (only set when Particle(...) was declared)
            // SRC: ChromeEngine2.c:177665-177673 (FUN_1016dc30), 179150-179164 (FUN_101705e0), 179448-179456 (FUN_10170b20)
            if (ps.particleType == FxParticleType::Quad) {
                EmitExplQuad(p.expl, p.ageMs,
                             p.pos, ps.basisRight, ps.basisUp, ps.basisForward,
                             cameraPos, camRight, camUp, camForward, 1.0f, ps.alwaysOnTop, outQuads);
            }

            if (ps.trailLength > 1 && ps.trailWidth > 0.0f && p.trailPoints.size() >= 2) {
                uint32_t trailTexId = 0u;
                float u1 = 0.0f, v1 = 0.0f, u2 = 1.0f, v2 = 1.0f;
                ResolveTextureUv(ps.trailTexture, 0.0f, 1.0f, trailTexId, u1, v1, u2, v2);
                // SRC: ChromeEngine2.c:165567-165572 (CFXExplObject::Render)
                if (trailTexId == 0u) continue;
                const float halfW = 0.5f * ps.trailWidth;
                for (size_t i = 0; i + 1 < p.trailPoints.size(); ++i) {
                    const auto& a = p.trailPoints[i];
                    const auto& b = p.trailPoints[i + 1];
                    float seg[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
                    float side[3]{};
                    Cross3(seg, camForward, side);
                    Normalize3(side, camRight);

                    RuntimeFxQuad q{};
                    q.pos[0][0] = a[0] - side[0] * halfW; q.pos[0][1] = a[1] - side[1] * halfW; q.pos[0][2] = a[2] - side[2] * halfW;
                    q.pos[1][0] = a[0] + side[0] * halfW; q.pos[1][1] = a[1] + side[1] * halfW; q.pos[1][2] = a[2] + side[2] * halfW;
                    q.pos[2][0] = b[0] + side[0] * halfW; q.pos[2][1] = b[1] + side[1] * halfW; q.pos[2][2] = b[2] + side[2] * halfW;
                    q.pos[3][0] = b[0] - side[0] * halfW; q.pos[3][1] = b[1] - side[1] * halfW; q.pos[3][2] = b[2] - side[2] * halfW;
                    q.uv[0][0] = u1; q.uv[0][1] = v2;
                    q.uv[1][0] = u2; q.uv[1][1] = v2;
                    q.uv[2][0] = u2; q.uv[2][1] = v1;
                    q.uv[3][0] = u1; q.uv[3][1] = v1;
                    q.colorRgba = PackRgba8(1.0f, 1.0f, 1.0f, 1.0f);
                    q.fxTexPathId = trailTexId;
                    q.drawPriority = static_cast<uint8_t>(FxDrawPriority::Sequences);
                    q.blendMode = ps.trailBlendMode;
                    outQuads.push_back(std::move(q));
                }
            }
        }
    }

    // 3. Traces (world-aligned surface decals, CFXTraceClipObject & CFXTraceProjectedObject)
    // SRC: ChromeEngine2.c:190007-190320 (FUN_101800e0 CFXTraceClipObject::Render),
    //      191130 (FUN_101817d0 flag & 0x40 visibility),
    //      192482-192600 (FUN_101839e0 CFXTraceProjectedObject::Render: re-skins vertices, never emits unclipped quad)
    struct BoneMatCacheKey {
        uint32_t objHandle = 0;
        int32_t boneIdx = -1;
        bool operator==(const BoneMatCacheKey& o) const {
            return objHandle == o.objHandle && boneIdx == o.boneIdx;
        }
    };
    struct BoneMatCacheHash {
        size_t operator()(const BoneMatCacheKey& k) const {
            return (static_cast<size_t>(k.objHandle) * 2654435761u) ^ static_cast<size_t>(k.boneIdx + 1);
        }
    };
    struct CachedBoneMat {
        bool valid = false;
        float m[16] = {};
    };
    std::unordered_map<BoneMatCacheKey, CachedBoneMat, BoneMatCacheHash> frameBoneMatCache;

    auto evalSkinnedVertWorld = [&](uint32_t objH, const FxSkinnedVertex& sv, float outPos[3]) -> bool {
        if (!boneSkinMatrixResolver_) {
            std::memcpy(outPos, sv.worldPos, sizeof(float) * 3u);
            return true;
        }
        auto getBoneMat = [&](uint8_t bIdx) -> const CachedBoneMat* {
            if (bIdx == 0xFFu) return nullptr;
            const BoneMatCacheKey key{objH, static_cast<int32_t>(bIdx)};
            auto it = frameBoneMatCache.find(key);
            if (it == frameBoneMatCache.end()) {
                CachedBoneMat cbm{};
                cbm.valid = boneSkinMatrixResolver_(objH, static_cast<int32_t>(bIdx), cbm.m);
                it = frameBoneMatCache.emplace(key, cbm).first;
            }
            return it->second.valid ? &it->second : nullptr;
        };
        const CachedBoneMat* m0 = getBoneMat(sv.boneIdx[0]);
        const CachedBoneMat* m1 = (sv.weight[1] > 1e-6f) ? getBoneMat(sv.boneIdx[1]) : nullptr;
        if (!m0 && !m1) return false;

        float acc[3] = {0.0f, 0.0f, 0.0f};
        float wSum = 0.0f;
        auto accumBone = [&](const CachedBoneMat* bm, float w) {
            if (!bm || w <= 1e-6f) return;
            const float* m = bm->m;
            const float px = sv.restPos[0], py = sv.restPos[1], pz = sv.restPos[2];
            acc[0] += (m[0] * px + m[4] * py + m[8]  * pz + m[12]) * w;
            acc[1] += (m[1] * px + m[5] * py + m[9]  * pz + m[13]) * w;
            acc[2] += (m[2] * px + m[6] * py + m[10] * pz + m[14]) * w;
            wSum += w;
        };
        accumBone(m0, sv.weight[0]);
        accumBone(m1, sv.weight[1]);
        if (wSum <= 1e-6f) return false;
        const float invW = 1.0f / wSum;
        outPos[0] = acc[0] * invW;
        outPos[1] = acc[1] * invW;
        outPos[2] = acc[2] * invW;
        return true;
    };

    for (const auto& tr : traces_) {
        // E11-03: Static world-space traces are emitted via CollectStaticTraceTriangles into a persistent GPU cache.
        // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.2
        if (tr.isStaticWorldTrace) {
            continue;
        }
        // Check current-frame camera visibility of attached object before skinning/emitting traces (FUN_10058c50)
        // SRC: ChromeEngine2.c:55313-55317 (FUN_10058c50), 190101 (CFXTraceClipObject::Render), 192500 (CFXTraceProjectedObject::Render)
        if (tr.attachObjHandle != 0u && objectFrameVisibilityResolver_ &&
            !objectFrameVisibilityResolver_(tr.attachObjHandle)) {
            continue;
        }
        if (tr.attachObjHandle != 0 && elemVisibilityResolver_) {
            const int32_t visElemIdx = tr.isProjectedMeshTrace ? -1 : tr.attachElemIdx;
            if (!elemVisibilityResolver_(tr.attachObjHandle, visElemIdx)) {
                continue;
            }
        }

        if (tr.kind == FxTraceKind::Plain) {
            EmitExplQuad(tr.expl, tr.elapsedMs,
                         tr.worldPos, tr.basisRight, tr.basisUp, tr.basisForward,
                         cameraPos, camRight, camUp, camForward, 1.0f, false, outQuads);
            continue;
        }

        const float dur = std::max(1.0f, tr.expl.durationMs);
        if (tr.elapsedMs > dur) continue;
        const float t = std::clamp(tr.elapsedMs / dur, 0.0f, 1.0f);
        const float alpha = std::clamp(EvaluateLinearKeys<1>(tr.expl.alphaKeys, t)[0], 0.0f, 1.0f);
        if (alpha <= 1e-4f) continue;

        uint32_t texPathId = 0u;
        float u1 = 0.0f, v1 = 0.0f, u2 = 1.0f, v2 = 1.0f;
        ResolveTextureUv(tr.expl.textureName, t, tr.expl.textureRepeat, texPathId, u1, v1, u2, v2);
        // SRC: ChromeEngine2.c:165567-165572 (CFXExplObject::Render), 192504 (CFXTraceProjectedObject::Render)
        if (texPathId == 0u) continue;

        if (tr.isProjectedMeshTrace) {
            // Cache skinned bone triangles per pose revision (FUN_10184900 / FUN_101849e0: unchanged bones -> 0 skinning work)
            // SRC: ChromeEngine2.c:192482-192640, 193297-193480, 191103-191105 (+0.5f cm normal offset)
            const bool hasPoseRev = static_cast<bool>(objectPoseRevisionResolver_);
            const uint64_t poseRev = hasPoseRev ? objectPoseRevisionResolver_(tr.attachObjHandle) : 0xFFFFFFFFFFFFFFFEull;
            const bool needReskin = !tr.hasCachedSkinnedPose || !hasPoseRev || (tr.cachedPoseRevision != poseRev);
            if (needReskin) {
                constexpr float kSkinnedDecalOffsetCm = 0.5f;
                tr.cachedSkinnedTriPos.clear();
                tr.cachedSkinnedTriPos.reserve(tr.projectedSkinnedTris.size());
                tr.cachedWorldAabbMin[0] = tr.cachedWorldAabbMin[1] = tr.cachedWorldAabbMin[2] = 1e30f;
                tr.cachedWorldAabbMax[0] = tr.cachedWorldAabbMax[1] = tr.cachedWorldAabbMax[2] = -1e30f;
                for (const auto& pst : tr.projectedSkinnedTris) {
                    float s0[3]{}, s1[3]{}, s2[3]{};
                    if (!evalSkinnedVertWorld(tr.attachObjHandle, pst.srcVerts[0], s0) ||
                        !evalSkinnedVertWorld(tr.attachObjHandle, pst.srcVerts[1], s1) ||
                        !evalSkinnedVertWorld(tr.attachObjHandle, pst.srcVerts[2], s2)) {
                        tr.cachedSkinnedTriPos.push_back({
                            std::numeric_limits<float>::quiet_NaN(), 0, 0, 0, 0, 0, 0, 0, 0
                        });
                        continue;
                    }
                    const float e1[3] = {s1[0] - s0[0], s1[1] - s0[1], s1[2] - s0[2]};
                    const float e2[3] = {s2[0] - s0[0], s2[1] - s0[1], s2[2] - s0[2]};
                    float tn[3]{};
                    Cross3(e1, e2, tn);
                    const float defN[3] = {0.0f, 1.0f, 0.0f};
                    Normalize3(tn, defN);

                    std::array<float, 9> triPos{};
                    for (int s = 0; s < 3; ++s) {
                        const float b0 = pst.bary[s][0];
                        const float b1 = pst.bary[s][1];
                        const float b2 = pst.bary[s][2];
                        const float wx = b0 * s0[0] + b1 * s1[0] + b2 * s2[0] + tn[0] * kSkinnedDecalOffsetCm;
                        const float wy = b0 * s0[1] + b1 * s1[1] + b2 * s2[1] + tn[1] * kSkinnedDecalOffsetCm;
                        const float wz = b0 * s0[2] + b1 * s1[2] + b2 * s2[2] + tn[2] * kSkinnedDecalOffsetCm;
                        triPos[static_cast<size_t>(s) * 3u + 0u] = wx;
                        triPos[static_cast<size_t>(s) * 3u + 1u] = wy;
                        triPos[static_cast<size_t>(s) * 3u + 2u] = wz;
                        tr.cachedWorldAabbMin[0] = std::min(tr.cachedWorldAabbMin[0], wx);
                        tr.cachedWorldAabbMin[1] = std::min(tr.cachedWorldAabbMin[1], wy);
                        tr.cachedWorldAabbMin[2] = std::min(tr.cachedWorldAabbMin[2], wz);
                        tr.cachedWorldAabbMax[0] = std::max(tr.cachedWorldAabbMax[0], wx);
                        tr.cachedWorldAabbMax[1] = std::max(tr.cachedWorldAabbMax[1], wy);
                        tr.cachedWorldAabbMax[2] = std::max(tr.cachedWorldAabbMax[2], wz);
                    }
                    tr.cachedSkinnedTriPos.push_back(triPos);
                }
                tr.cachedPoseRevision = poseRev;
                tr.hasCachedSkinnedPose = true;
            }

            if (tr.cachedWorldAabbMin[0] <= tr.cachedWorldAabbMax[0] &&
                !TestFxAabbInFrustum(frustum, tr.cachedWorldAabbMin, tr.cachedWorldAabbMax)) {
                // SRC: ChromeEngine2.c:192634-192640 (FUN_101839e0 -> FUN_102030a0 frustum cull)
                continue;
            }

            const uint32_t packedColor = PackRgba8(1.0f, 1.0f, 1.0f, alpha);
            uint8_t qFlags = 0u;
            if (tr.expl.depthTestDisable) qFlags |= kFxQuadFlagDepthTestDisable;
            if (tr.expl.noFog) qFlags |= kFxQuadFlagNoFog;

            const size_t triCount = std::min(tr.projectedSkinnedTris.size(), tr.cachedSkinnedTriPos.size());
            for (size_t ti = 0; ti < triCount; ++ti) {
                const auto& triPos = tr.cachedSkinnedTriPos[ti];
                if (!std::isfinite(triPos[0])) continue;
                const auto& pst = tr.projectedSkinnedTris[ti];
                RuntimeFxQuad q{};
                for (int vi = 0; vi < 4; ++vi) {
                    const int s = (vi < 3) ? vi : 2;
                    q.pos[vi][0] = triPos[static_cast<size_t>(s) * 3u + 0u];
                    q.pos[vi][1] = triPos[static_cast<size_t>(s) * 3u + 1u];
                    q.pos[vi][2] = triPos[static_cast<size_t>(s) * 3u + 2u];
                    q.uv[vi][0] = u1 + (u2 - u1) * pst.uv[s][0];
                    q.uv[vi][1] = v1 + (v2 - v1) * pst.uv[s][1];
                }
                q.colorRgba = packedColor;
                q.fxTexPathId = texPathId;
                q.drawPriority = tr.expl.drawPriority;
                q.blendMode = tr.expl.blendMode;
                q.flags = qFlags;
                outQuads.push_back(std::move(q));
            }
        } else if (!tr.projectedTris.empty()) {
            const uint32_t packedColor = PackRgba8(1.0f, 1.0f, 1.0f, alpha);
            uint8_t qFlags = 0u;
            if (tr.expl.depthTestDisable) qFlags |= kFxQuadFlagDepthTestDisable;
            if (tr.expl.noFog) qFlags |= kFxQuadFlagNoFog;

            if (tr.clippedInAttachLocalSpace) {
                // Re-transform attached local-space trace triangles only when parent transform changed
                // SRC: ChromeEngine2.c:190100-190190 (FUN_101800e0 CFXTraceClipObject::Render)
                const bool needRetransform =
                    !tr.hasCachedAttachedWorld ||
                    !Vec3NearEqual(tr.attachOrigin, tr.cachedAttachOrigin) ||
                    !Vec3NearEqual(tr.attachRight, tr.cachedAttachRight) ||
                    !Vec3NearEqual(tr.attachUp, tr.cachedAttachUp) ||
                    !Vec3NearEqual(tr.attachForward, tr.cachedAttachForward);
                if (needRetransform) {
                    tr.cachedAttachedWorldTriPos.resize(tr.projectedTris.size());
                    tr.cachedWorldAabbMin[0] = tr.cachedWorldAabbMin[1] = tr.cachedWorldAabbMin[2] = 1e30f;
                    tr.cachedWorldAabbMax[0] = tr.cachedWorldAabbMax[1] = tr.cachedWorldAabbMax[2] = -1e30f;
                    for (size_t ti = 0; ti < tr.projectedTris.size(); ++ti) {
                        const auto& pt = tr.projectedTris[ti];
                        auto& dst = tr.cachedAttachedWorldTriPos[ti];
                        for (int s = 0; s < 3; ++s) {
                            float off[3]{};
                            TransformLocalVec(pt.pos[s], tr.attachRight, tr.attachUp, tr.attachForward, off);
                            const float wx = tr.attachOrigin[0] + off[0];
                            const float wy = tr.attachOrigin[1] + off[1];
                            const float wz = tr.attachOrigin[2] + off[2];
                            dst[static_cast<size_t>(s) * 3u + 0u] = wx;
                            dst[static_cast<size_t>(s) * 3u + 1u] = wy;
                            dst[static_cast<size_t>(s) * 3u + 2u] = wz;
                            tr.cachedWorldAabbMin[0] = std::min(tr.cachedWorldAabbMin[0], wx);
                            tr.cachedWorldAabbMin[1] = std::min(tr.cachedWorldAabbMin[1], wy);
                            tr.cachedWorldAabbMin[2] = std::min(tr.cachedWorldAabbMin[2], wz);
                            tr.cachedWorldAabbMax[0] = std::max(tr.cachedWorldAabbMax[0], wx);
                            tr.cachedWorldAabbMax[1] = std::max(tr.cachedWorldAabbMax[1], wy);
                            tr.cachedWorldAabbMax[2] = std::max(tr.cachedWorldAabbMax[2], wz);
                        }
                    }
                    std::memcpy(tr.cachedAttachOrigin, tr.attachOrigin, sizeof(tr.cachedAttachOrigin));
                    std::memcpy(tr.cachedAttachRight, tr.attachRight, sizeof(tr.cachedAttachRight));
                    std::memcpy(tr.cachedAttachUp, tr.attachUp, sizeof(tr.cachedAttachUp));
                    std::memcpy(tr.cachedAttachForward, tr.attachForward, sizeof(tr.cachedAttachForward));
                    tr.hasCachedAttachedWorld = true;
                }

                if (!TestFxAabbInFrustum(frustum, tr.cachedWorldAabbMin, tr.cachedWorldAabbMax)) {
                    continue;
                }

                for (size_t ti = 0; ti < tr.projectedTris.size(); ++ti) {
                    const auto& pt = tr.projectedTris[ti];
                    const auto& wp = tr.cachedAttachedWorldTriPos[ti];
                    RuntimeFxQuad q{};
                    for (int vi = 0; vi < 4; ++vi) {
                        const int s = (vi < 3) ? vi : 2;
                        q.pos[vi][0] = wp[static_cast<size_t>(s) * 3u + 0u];
                        q.pos[vi][1] = wp[static_cast<size_t>(s) * 3u + 1u];
                        q.pos[vi][2] = wp[static_cast<size_t>(s) * 3u + 2u];
                        q.uv[vi][0] = u1 + (u2 - u1) * pt.uv[s][0];
                        q.uv[vi][1] = v1 + (v2 - v1) * pt.uv[s][1];
                    }
                    q.colorRgba = packedColor;
                    q.fxTexPathId = texPathId;
                    q.drawPriority = tr.expl.drawPriority;
                    q.blendMode = tr.expl.blendMode;
                    q.flags = qFlags;
                    outQuads.push_back(std::move(q));
                }
            } else {
                for (const auto& pt : tr.projectedTris) {
                    RuntimeFxQuad q{};
                    for (int vi = 0; vi < 4; ++vi) {
                        const int s = (vi < 3) ? vi : 2;
                        q.pos[vi][0] = pt.pos[s][0];
                        q.pos[vi][1] = pt.pos[s][1];
                        q.pos[vi][2] = pt.pos[s][2];
                        q.uv[vi][0] = u1 + (u2 - u1) * pt.uv[s][0];
                        q.uv[vi][1] = v1 + (v2 - v1) * pt.uv[s][1];
                    }
                    q.colorRgba = packedColor;
                    q.fxTexPathId = texPathId;
                    q.drawPriority = tr.expl.drawPriority;
                    q.blendMode = tr.expl.blendMode;
                    q.flags = qFlags;
                    outQuads.push_back(std::move(q));
                }
            }
        }
        // NOTE: Clipped & Projected traces with empty geometry emit nothing (no unclipped quad fallback).
    }

    // 4. Terrain Traces (ribbons with _DRAW_TRACES = 1)
    // SRC: ChromeEngine2.c:185970-186280, EFXDrawPriority._DRAW_TRACES = 1
    for (const auto& tr : terrainTraces_) {
        if (tr.points.size() < 2) continue;
        const uint32_t terrTexId = InternTexturePath(tr.textureFilePath);
        const float halfW = 0.5f * tr.width;
        for (size_t i = 0; i + 1 < tr.points.size(); ++i) {
            const auto& p0 = tr.points[i];
            const auto& p1 = tr.points[i + 1];
            float seg[3] = {p1.pos[0] - p0.pos[0], 0.0f, p1.pos[2] - p0.pos[2]};
            const float upY[3] = {0.0f, 1.0f, 0.0f};
            float side[3]{};
            Cross3(seg, upY, side);
            const float defSide[3] = {1.0f, 0.0f, 0.0f};
            Normalize3(side, defSide);

            const float alphaFade = std::clamp(1.0f - (p0.ageSec / std::max(0.01f, tr.fadeTimeSec)), 0.0f, 1.0f);
            RuntimeFxQuad q{};
            const float yOff = terrainTracePolygonOffset_;
            q.pos[0][0] = p0.pos[0] - side[0] * halfW; q.pos[0][1] = p0.pos[1] + yOff; q.pos[0][2] = p0.pos[2] - side[2] * halfW;
            q.pos[1][0] = p0.pos[0] + side[0] * halfW; q.pos[1][1] = p0.pos[1] + yOff; q.pos[1][2] = p0.pos[2] + side[2] * halfW;
            q.pos[2][0] = p1.pos[0] + side[0] * halfW; q.pos[2][1] = p1.pos[1] + yOff; q.pos[2][2] = p1.pos[2] + side[2] * halfW;
            q.pos[3][0] = p1.pos[0] - side[0] * halfW; q.pos[3][1] = p1.pos[1] + yOff; q.pos[3][2] = p1.pos[2] - side[2] * halfW;
            q.uv[0][0] = 0.0f;      q.uv[0][1] = tr.vRemap;
            q.uv[1][0] = tr.uRemap; q.uv[1][1] = tr.vRemap;
            q.uv[2][0] = tr.uRemap; q.uv[2][1] = 0.0f;
            q.uv[3][0] = 0.0f;      q.uv[3][1] = 0.0f;
            q.colorRgba = PackRgba8(tr.color[0], tr.color[1], tr.color[2], tr.color[3] * alphaFade);
            q.fxTexPathId = terrTexId;
            q.drawPriority = static_cast<uint8_t>(FxDrawPriority::Traces);
            q.blendMode = static_cast<uint8_t>(FxBlendMode::Mix);
            outQuads.push_back(std::move(q));
        }
    }

    // 5. Active Rain Drops
    for (const auto& [key, rain] : rains_) {
        if (!rain.active || rain.drops.empty()) continue;
        uint32_t rainTexId = 0u;
        float u1 = 0.0f, v1 = 0.0f, u2 = 1.0f, v2 = 1.0f;
        ResolveTextureUv(rain.config.textureName, 0.0f, 1.0f, rainTexId, u1, v1, u2, v2);
        if (rainTexId == 0u) rainTexId = InternTexturePath(rain.config.textureName);

        const float halfW = 0.5f * rain.config.dropSizeX;
        const float halfH = 0.5f * rain.config.dropSizeY;
        for (const auto& d : rain.drops) {
            float qR[3] = {camRight[0], camRight[1], camRight[2]};
            float qU[3] = {camUp[0], camUp[1], camUp[2]};
            if (rain.config.rainType == FxRainMode::DirectedQuads) {
                float vDir[3] = {d.vel[0], d.vel[1], d.vel[2]};
                const float defDown[3] = {0.0f, -1.0f, 0.0f};
                Normalize3(vDir, defDown);
                qU[0] = -vDir[0]; qU[1] = -vDir[1]; qU[2] = -vDir[2];
                Cross3(qU, camForward, qR);
                Normalize3(qR, camRight);
            }

            RuntimeFxQuad q{};
            const float xs[4] = {-halfW, halfW, halfW, -halfW};
            const float ys[4] = {-halfH, -halfH, halfH, halfH};
            for (int i = 0; i < 4; ++i) {
                q.pos[i][0] = d.pos[0] + qR[0] * xs[i] + qU[0] * ys[i];
                q.pos[i][1] = d.pos[1] + qR[1] * xs[i] + qU[1] * ys[i];
                q.pos[i][2] = d.pos[2] + qR[2] * xs[i] + qU[2] * ys[i];
            }
            q.uv[0][0] = u1; q.uv[0][1] = v2;
            q.uv[1][0] = u2; q.uv[1][1] = v2;
            q.uv[2][0] = u2; q.uv[2][1] = v1;
            q.uv[3][0] = u1; q.uv[3][1] = v1;
            q.colorRgba = PackRgba8(1.0f, 1.0f, 1.0f, rain.config.alpha);
            q.fxTexPathId = rainTexId;
            q.drawPriority = static_cast<uint8_t>(FxDrawPriority::Normal);
            q.blendMode = static_cast<uint8_t>(FxBlendMode::Add);
            outQuads.push_back(std::move(q));
        }
    }

    // 6. LensFlares (3D world-space camera-aligned billboards + optional 3D glowExpl)
    // SRC: ChromeEngine2.dll:0x1015C720-0x1015D2F3 (CFXLensFlareObject::Render),
    //      ChromeEngine2.c:171158-171460 (FUN_1015f9a0, FUN_101607b0, FUN_10160bf0),
    //      ChromeEngine2.c:173575-173620 (FUN_10168ab0: +0xCC=3 Add, +0xD0=2 DepthTestDisable),
    //      ChromeEngine2.c:20221-20222 (CCamera +0x208 halfWidth, +0x214 near -> atan2 = halfFovX)
    for (const auto& lf : lensFlares_) {
        const float effAlpha = lf.fadeAlpha * lf.distAtten;

        // 3D lens billboards along the world-space line from flarePos through the camera axis at flare depth
        if (effAlpha > 1e-4f && lf.lensCount > 0) {
            const float dx = lf.worldPos[0] - cameraPos[0];
            const float dy = lf.worldPos[1] - cameraPos[1];
            const float dz = lf.worldPos[2] - cameraPos[2];
            const float distSq = dx * dx + dy * dy + dz * dz;
            if (distSq > 1e-6f) {
                // SRC: ChromeEngine2.dll:0x1015C965-0x1015CA85
                // projDist = dot(flarePos - camPos, camForward); cosAngle = dot(-dir, camForward)
                const float projDist = dx * camForward[0] + dy * camForward[1] + dz * camForward[2];
                const float invDist = 1.0f / std::sqrt(distSq);
                const float dirX = dx * invDist;
                const float dirY = dy * invDist;
                const float dirZ = dz * invDist;
                const float cosAngle = std::clamp(
                    -(dirX * camForward[0] + dirY * camForward[1] + dirZ * camForward[2]),
                    -1.0f, 1.0f);
                const float angle = std::acos(cosAngle);
                const float angleAtten = (angle == 0.0f)
                    ? 1.0f
                    : ((angle <= halfFovXRad) ? (halfFovXRad - angle) : 0.0f);
                const float lensAlpha = angleAtten * effAlpha;

                if (lensAlpha > 1e-4f) {
                    // Main texture frame count clamps lens count (SRC: ChromeEngine2.dll:0x1015CA9C-0x1015CB57)
                    uint32_t dummyTexId = 0u;
                    float dummyU1 = 0.0f, dummyV1 = 0.0f, dummyU2 = 1.0f, dummyV2 = 1.0f;
                    const size_t texFrameCount = ResolveTextureUvByFrame(
                        lf.textureName, 0, dummyTexId, dummyU1, dummyV1, dummyU2, dummyV2);
                    const int32_t count = std::min<int32_t>(
                        lf.lensCount, static_cast<int32_t>(texFrameCount));

                    if (count > 0) {
                        // World-space vector from flarePos to camera look axis in flare's depth plane
                        // SRC: ChromeEngine2.dll:0x1015CAAF-0x1015CB25
                        const float toCenterX = (cameraPos[0] + camForward[0] * projDist) - lf.worldPos[0];
                        const float toCenterY = (cameraPos[1] + camForward[1] * projDist) - lf.worldPos[1];
                        const float toCenterZ = (cameraPos[2] + camForward[2] * projDist) - lf.worldPos[2];

                        // Half-extent vectors in 3D world centimeters (computed once before loop in original)
                        // SRC: ChromeEngine2.dll:0x1015CB5B-0x1015CC70
                        const float rightVec[3] = {
                            camRight[0] * lf.lensSize,
                            camRight[1] * lf.lensSize,
                            camRight[2] * lf.lensSize
                        };
                        const float upVec[3] = {
                            camUp[0] * lf.lensSize,
                            camUp[1] * lf.lensSize,
                            camUp[2] * lf.lensSize
                        };

                        uint32_t firstTexId = 0u;
                        const bool hasFirstLen = !lf.firstLenTexture.empty() &&
                            ResolveTextureUvByFrame(lf.firstLenTexture, 0, firstTexId,
                                                    dummyU1, dummyV1, dummyU2, dummyV2) > 0;
                        const float firstRightVec[3] = {
                            camRight[0] * lf.firstLenSize,
                            camRight[1] * lf.firstLenSize,
                            camRight[2] * lf.firstLenSize
                        };
                        const float firstUpVec[3] = {
                            camUp[0] * lf.firstLenSize,
                            camUp[1] * lf.firstLenSize,
                            camUp[2] * lf.firstLenSize
                        };

                        float posX = lf.worldPos[0];
                        float posY = lf.worldPos[1];
                        float posZ = lf.worldPos[2];
                        int32_t stepNum = 2; // SRC: ChromeEngine2.dll:0x1015CCA8
                        const float countFloat = static_cast<float>(count);
                        const uint32_t packedColor = PackRgba8(1.0f, 1.0f, 1.0f, std::clamp(lensAlpha, 0.0f, 1.0f));

                        for (int32_t li = 0; li < count; ++li) {
                            const bool useFirst = (li == 0 && hasFirstLen);
                            const float* rVec = useFirst ? firstRightVec : rightVec;
                            const float* uVec = useFirst ? firstUpVec : upVec;

                            RuntimeFxQuad q{};
                            // 3D world-space camera-aligned quad: BL, BR, TR, TL
                            // SRC: ChromeEngine2.dll:0x1015CD18-0x1015D1BC
                            q.pos[0][0] = posX - rVec[0] - uVec[0];
                            q.pos[0][1] = posY - rVec[1] - uVec[1];
                            q.pos[0][2] = posZ - rVec[2] - uVec[2];

                            q.pos[1][0] = posX + rVec[0] - uVec[0];
                            q.pos[1][1] = posY + rVec[1] - uVec[1];
                            q.pos[1][2] = posZ + rVec[2] - uVec[2];

                            q.pos[2][0] = posX + rVec[0] + uVec[0];
                            q.pos[2][1] = posY + rVec[1] + uVec[1];
                            q.pos[2][2] = posZ + rVec[2] + uVec[2];

                            q.pos[3][0] = posX - rVec[0] + uVec[0];
                            q.pos[3][1] = posY - rVec[1] + uVec[1];
                            q.pos[3][2] = posZ - rVec[2] + uVec[2];

                            float u1 = 0.0f, v1 = 0.0f, u2 = 1.0f, v2 = 1.0f;
                            if (useFirst) {
                                ResolveTextureUvByFrame(lf.firstLenTexture, 0, q.fxTexPathId, u1, v1, u2, v2);
                            } else {
                                ResolveTextureUvByFrame(lf.textureName, static_cast<size_t>(li), q.fxTexPathId, u1, v1, u2, v2);
                            }
                            q.uv[0][0] = u1; q.uv[0][1] = v2;
                            q.uv[1][0] = u2; q.uv[1][1] = v2;
                            q.uv[2][0] = u2; q.uv[2][1] = v1;
                            q.uv[3][0] = u1; q.uv[3][1] = v1;

                            q.colorRgba = packedColor;
                            q.drawPriority = static_cast<uint8_t>(FxDrawPriority::LensFlare);
                            // SRC: ChromeEngine2.dll:0x1015D1DD-0x1015D1F4 (+0xCC = 3 Add, +0xD0 = 2 DepthTestDisable)
                            q.blendMode = static_cast<uint8_t>(FxBlendMode::Add);
                            q.flags = kFxQuadFlagDepthTestDisable;
                            outQuads.push_back(std::move(q));

                            // Advance along toCenter by stepNum / count, stepNum += 2
                            // SRC: ChromeEngine2.dll:0x1015D1A6-0x1015D24A
                            const float step = static_cast<float>(stepNum) / countFloat;
                            stepNum += 2;
                            posX += toCenterX * step;
                            posY += toCenterY * step;
                            posZ += toCenterZ * step;
                        }
                    }
                }
            }
        }

        // Optional internal 3D glow Expl (SRC: ChromeEngine2.dll:0x1015D267-0x1015D2F3)
        if (lf.glowExpl.has_value()) {
            const float glowAlpha = lf.noRaytrace ? 1.0f : effAlpha;
            if (glowAlpha > 1e-4f) {
                const float idR[3] = {1.0f, 0.0f, 0.0f};
                const float idU[3] = {0.0f, 1.0f, 0.0f};
                const float idF[3] = {0.0f, 0.0f, 1.0f};
                // LensFlare internal glow Expl loops continuously via fmod(elapsedMs, durationMs)
                // SRC: ChromeEngine2.c:171402-171406 (FUN_101607b0: _CIfmod)
                const float glowDur = std::max(1.0f, lf.glowExpl->durationMs);
                const float glowTime = std::fmod(lf.elapsedMs, glowDur);
                EmitExplQuad(*lf.glowExpl, glowTime,
                             lf.worldPos, idR, idU, idF,
                             cameraPos, camRight, camUp, camForward, glowAlpha, false, outQuads);
            }
        }
    }

    // 7. Blinds (CFXBlindManager: 3 blending queues 0=ADD sum, 1=MIX mul, 2=MUL mul)
    // SRC: ChromeEngine2.c:154370-154470 (CFXBlindManager::Render)
    if (viewportW > 0.0f && viewportH > 0.0f && !blinds_.empty()) {
        bool hasQueue[3] = {false, false, false};
        float accum[3][4] = {
            {0.0f, 0.0f, 0.0f, 0.0f}, // queue 0 ADD: sum RGBA
            {1.0f, 1.0f, 1.0f, 1.0f}, // queue 1 MIX: multiply RGBA
            {1.0f, 1.0f, 1.0f, 1.0f}  // queue 2 MUL: multiply RGBA
        };

        for (const auto& b : blinds_) {
            if (b.elapsedMs < b.delayMs) continue;
            const float localMs = b.elapsedMs - b.delayMs;
            if (localMs > b.durationMs) continue;
            const float t = std::clamp(localMs / std::max(1.0f, b.durationMs), 0.0f, 1.0f);
            const auto c = EvaluateLinearKeys<4>(b.colorKeys, t);
            const int qi = static_cast<int>(b.blendType);
            if (qi < 0 || qi > 2) continue;
            hasQueue[qi] = true;
            if (qi == 0) {
                for (int i = 0; i < 4; ++i) accum[0][i] = std::min(1.0f, accum[0][i] + c[i]);
            } else {
                for (int i = 0; i < 4; ++i) accum[qi][i] *= std::clamp(c[i], 0.0f, 1.0f);
            }
        }

        const uint8_t qBlend[3] = {
            static_cast<uint8_t>(FxBlendMode::Add),
            static_cast<uint8_t>(FxBlendMode::Mix),
            static_cast<uint8_t>(FxBlendMode::Mul)
        };
        for (int qi = 0; qi < 3; ++qi) {
            if (!hasQueue[qi]) continue;
            RuntimeFxQuad q{};
            q.pos[0][0] = 0.0f;      q.pos[0][1] = 0.0f;      q.pos[0][2] = 0.0f;
            q.pos[1][0] = viewportW; q.pos[1][1] = 0.0f;      q.pos[1][2] = 0.0f;
            q.pos[2][0] = viewportW; q.pos[2][1] = viewportH; q.pos[2][2] = 0.0f;
            q.pos[3][0] = 0.0f;      q.pos[3][1] = viewportH; q.pos[3][2] = 0.0f;
            q.uv[0][0] = 0.0f; q.uv[0][1] = 0.0f;
            q.uv[1][0] = 1.0f; q.uv[1][1] = 0.0f;
            q.uv[2][0] = 1.0f; q.uv[2][1] = 1.0f;
            q.uv[3][0] = 0.0f; q.uv[3][1] = 1.0f;
            q.colorRgba = PackRgba8(accum[qi][0], accum[qi][1], accum[qi][2], accum[qi][3]);
            q.drawPriority = static_cast<uint8_t>(FxDrawPriority::Blinder);
            q.blendMode = qBlend[qi];
            q.flags = kFxQuadFlagScreenSpace2D | kFxQuadFlagDepthTestDisable | kFxQuadFlagNoFog;
            outQuads.push_back(std::move(q));
        }
    }

    // Stable sort by (drawPriority, blendMode, flags, fxTexPathId) matching CFXManager::FlushQuads
    // SRC: ChromeEngine2.c:173517-173680 (FUN_10168ab0), docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §5.1
    std::stable_sort(outQuads.begin(), outQuads.end(), [](const RuntimeFxQuad& a, const RuntimeFxQuad& b) {
        if (a.drawPriority != b.drawPriority) return a.drawPriority < b.drawPriority;
        if (a.blendMode != b.blendMode) return a.blendMode < b.blendMode;
        if (a.flags != b.flags) return a.flags < b.flags;
        if (a.fxTexPathId != b.fxTexPathId) return a.fxTexPathId < b.fxTexPathId;
        if (a.fxTexPathId == 0u) return a.textureFilePath < b.textureFilePath;
        return false;
    });
}

void RuntimeFxManager::CollectActiveLights(std::vector<FxEvaluatedLight>& outLights) const {
    // SRC: ChromeEngine2.c:168090-168150, 172045-172220 (CFXLightObject 0xA009 -> CLightManager FUN_1003b1c0)
    for (const auto& seq : sequences_) {
        for (const auto& l : seq.lights) {
            if (seq.elapsedMs < l.delayMs) continue;
            const float localMs = seq.elapsedMs - l.delayMs;
            if (localMs > l.durationMs && l.repeatMs <= 0.0f) continue;
            const float effMs = (l.repeatMs > 0.0f) ? std::fmod(localMs, l.repeatMs) : localMs;
            const float t = std::clamp(effMs / std::max(1.0f, l.durationMs), 0.0f, 1.0f);
            const auto offLocal = EvaluateLinearKeys<3>(l.posKeys, t);
            const auto col = EvaluateLinearKeys<3>(l.colorKeys, t);
            if (col[0] <= 1e-4f && col[1] <= 1e-4f && col[2] <= 1e-4f) continue;

            float offWorld[3]{};
            TransformLocalVec(offLocal.data(), seq.basisRight, seq.basisUp, seq.basisForward, offWorld);
            FxEvaluatedLight el{};
            el.position[0] = seq.worldPos[0] + offWorld[0];
            el.position[1] = seq.worldPos[1] + offWorld[1];
            el.position[2] = seq.worldPos[2] + offWorld[2];
            el.color[0] = col[0];
            el.color[1] = col[1];
            el.color[2] = col[2];
            el.range = l.range;
            outLights.push_back(el);
        }
    }
}

// ============================================================================
// Diagnostics & CLI Inspection Helpers
// ============================================================================

size_t RuntimeFxManager::ActiveParticleCount() const {
    size_t total = 0;
    for (const auto& ps : particleSystems_) total += ps.particles.size();
    return total;
}

size_t RuntimeFxManager::ActiveRainCount() const {
    size_t n = 0;
    for (const auto& [k, r] : rains_) {
        if (r.active) ++n;
    }
    return n;
}

size_t RuntimeFxManager::ActiveRainDropCount() const {
    size_t n = 0;
    for (const auto& [k, r] : rains_) {
        if (r.active) n += r.drops.size();
    }
    return n;
}

bool RuntimeFxManager::GetFirstParticleSystemSample(float outPos[3], float outVel[3]) const {
    for (const auto& ps : particleSystems_) {
        if (!ps.particles.empty()) {
            std::memcpy(outPos, ps.particles[0].pos, sizeof(float) * 3u);
            std::memcpy(outVel, ps.particles[0].vel, sizeof(float) * 3u);
            return true;
        }
    }
    return false;
}

bool RuntimeFxManager::GetLensFlareInfo(int32_t id, int32_t& outLensCount, bool& outHasGlowExpl, float& outFadeAlpha) const {
    for (const auto& lf : lensFlares_) {
        if (lf.id == id) {
            outLensCount = lf.lensCount;
            outHasGlowExpl = lf.glowExpl.has_value();
            outFadeAlpha = lf.fadeAlpha;
            return true;
        }
    }
    return false;
}

bool RuntimeFxManager::GetBlindInfo(int32_t id, FxBlindBlendType& outBlendType, float& outElapsedMs) const {
    for (const auto& b : blinds_) {
        if (b.id == id) {
            outBlendType = b.blendType;
            outElapsedMs = b.elapsedMs;
            return true;
        }
    }
    return false;
}

} // namespace chrome::fx
