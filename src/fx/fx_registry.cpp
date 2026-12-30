#include "fx/fx_registry.h"

#include <algorithm>
#include <cctype>

namespace chrome::fx {

std::string RuntimeFxRegistry::NormalizeKey(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

void RuntimeFxRegistry::Clear() {
    textures_.clear();
    sequences_.clear();
    particleSystems_.clear();
    traces_.clear();
    blinds_.clear();
    lensFlares_.clear();
    rains_.clear();
    activeTexKey_.clear();
    activeRoot_ = ActiveRoot::None;
    activeSub_ = ActiveSub::None;
    activeChannel_ = ActiveChannel::None;
    activeRootKey_.clear();
    currentDelayMs_ = 0.0f;
}

// ============================================================================
// FXTexture DSL
// SRC: JavaChromeEngine/FXTexture.java:1-38, ChromeEngine2.c:187822 (FUN_1017c240)
// ============================================================================

void RuntimeFxRegistry::BeginTexture(const std::string& textureName) {
    const std::string key = NormalizeKey(textureName);
    activeTexKey_ = key;
    auto& def = textures_[key];
    def = RuntimeFxTextureDef{};
    def.name = textureName;
}

void RuntimeFxRegistry::SetTextureFile(const std::string& filePath, bool highQuality) {
    if (activeTexKey_.empty()) return;
    auto it = textures_.find(activeTexKey_);
    if (it == textures_.end()) return;
    it->second.filePath = filePath;
    it->second.highQuality = highQuality;
}

void RuntimeFxRegistry::AddTextureRect(int32_t minX, int32_t minY, int32_t maxX, int32_t maxY) {
    if (activeTexKey_.empty()) return;
    auto it = textures_.find(activeTexKey_);
    if (it == textures_.end()) return;
    FxTexRect r{};
    r.minX = minX;
    r.minY = minY;
    r.maxX = maxX;
    r.maxY = maxY;
    r.isPixelCoords = true;
    it->second.frames.push_back(r);
}

void RuntimeFxRegistry::AddTextureMultiRect(int32_t minX, int32_t minY,
                                            int32_t max1X, int32_t max1Y,
                                            int32_t max2X, int32_t max2Y) {
    // Generates row-major grid of frames of size (max1X - minX, max1Y - minY) up to (max2X, max2Y)
    // SRC: JavaChromeEngine/FXTexture.java:28-37, docs/re/RE-031-fx-and-particles.md §3.1
    if (activeTexKey_.empty()) return;
    auto it = textures_.find(activeTexKey_);
    if (it == textures_.end()) return;
    const int32_t stepX = max1X - minX;
    const int32_t stepY = max1Y - minY;
    if (stepX <= 0 || stepY <= 0) return;

    for (int32_t y = minY; y + stepY <= max2Y; y += stepY) {
        for (int32_t x = minX; x + stepX <= max2X; x += stepX) {
            FxTexRect r{};
            r.minX = x;
            r.minY = y;
            r.maxX = x + stepX;
            r.maxY = y + stepY;
            r.isPixelCoords = true;
            it->second.frames.push_back(r);
        }
    }
}

// ============================================================================
// FX DSL Root & Sub-object Declarations
// SRC: JavaChromeEngine/FX.java:1-435, ChromeEngine2.c:165980-166100
// ============================================================================

void RuntimeFxRegistry::BeginSequence(const std::string& name) {
    const std::string key = NormalizeKey(name);
    activeRoot_ = ActiveRoot::Sequence;
    activeSub_ = ActiveSub::None;
    activeChannel_ = ActiveChannel::None;
    activeRootKey_ = key;
    currentDelayMs_ = 0.0f;
    auto& def = sequences_[key];
    def = RuntimeFxSequenceDef{};
    def.name = name;
}

void RuntimeFxRegistry::BeginTrace(const std::string& name, FxTraceKind kind) {
    const std::string key = NormalizeKey(name);
    activeRoot_ = ActiveRoot::Trace;
    activeSub_ = ActiveSub::Expl;
    activeChannel_ = ActiveChannel::None;
    activeRootKey_ = key;
    currentDelayMs_ = 0.0f;
    auto& def = traces_[key];
    def = RuntimeFxTraceDef{};
    def.name = name;
    def.kind = kind;
    def.explDef.drawPriority = static_cast<uint8_t>(FxDrawPriority::Decals);
    def.explDef.towardsToCamera.value = 0;
}

void RuntimeFxRegistry::BeginBlind(const std::string& name) {
    const std::string key = NormalizeKey(name);
    activeRoot_ = ActiveRoot::Blind;
    activeSub_ = ActiveSub::None;
    activeChannel_ = ActiveChannel::None;
    activeRootKey_ = key;
    currentDelayMs_ = 0.0f;
    auto& def = blinds_[key];
    def = RuntimeFxBlindDef{};
    def.name = name;
}

void RuntimeFxRegistry::BeginParticleSystem(const std::string& name) {
    const std::string key = NormalizeKey(name);
    activeRoot_ = ActiveRoot::ParticleSystem;
    activeSub_ = ActiveSub::None;
    activeChannel_ = ActiveChannel::None;
    activeRootKey_ = key;
    currentDelayMs_ = 0.0f;
    auto& def = particleSystems_[key];
    def = RuntimeFxParticleSystemDef{};
    def.name = name;
}

void RuntimeFxRegistry::BeginLensFlare(const std::string& name) {
    const std::string key = NormalizeKey(name);
    activeRoot_ = ActiveRoot::LensFlare;
    activeSub_ = ActiveSub::None;
    activeChannel_ = ActiveChannel::None;
    activeRootKey_ = key;
    currentDelayMs_ = 0.0f;
    auto& def = lensFlares_[key];
    def = RuntimeFxLensFlareDef{};
    def.name = name;
}

void RuntimeFxRegistry::BeginRain(const std::string& name) {
    const std::string key = NormalizeKey(name);
    activeRoot_ = ActiveRoot::Rain;
    activeSub_ = ActiveSub::None;
    activeChannel_ = ActiveChannel::None;
    activeRootKey_ = key;
    currentDelayMs_ = 0.0f;
    auto& def = rains_[key];
    def = RuntimeFxRainDef{};
    def.name = name;
}

void RuntimeFxRegistry::BeginExpl() {
    activeChannel_ = ActiveChannel::None;
    if (activeRoot_ == ActiveRoot::Sequence) {
        auto it = sequences_.find(activeRootKey_);
        if (it == sequences_.end()) return;
        RuntimeFxExplDef expl{};
        expl.delayMs = currentDelayMs_;
        it->second.expls.push_back(std::move(expl));
        activeSub_ = ActiveSub::Expl;
    } else if (activeRoot_ == ActiveRoot::LensFlare) {
        auto it = lensFlares_.find(activeRootKey_);
        if (it == lensFlares_.end()) return;
        RuntimeFxExplDef expl{};
        expl.drawPriority = static_cast<uint8_t>(FxDrawPriority::LensFlare);
        it->second.glowExpl = std::move(expl);
        activeSub_ = ActiveSub::LensFlareGlow;
    }
}

void RuntimeFxRegistry::BeginMesh() {
    activeChannel_ = ActiveChannel::None;
    if (activeRoot_ == ActiveRoot::Sequence) {
        auto it = sequences_.find(activeRootKey_);
        if (it == sequences_.end()) return;
        RuntimeFxMeshDef mesh{};
        mesh.delayMs = currentDelayMs_;
        it->second.meshes.push_back(std::move(mesh));
        activeSub_ = ActiveSub::Mesh;
    } else if (activeRoot_ == ActiveRoot::ParticleSystem) {
        activeSub_ = ActiveSub::ParticleMesh;
    }
}

void RuntimeFxRegistry::BeginLight() {
    activeChannel_ = ActiveChannel::None;
    if (activeRoot_ == ActiveRoot::Sequence) {
        auto it = sequences_.find(activeRootKey_);
        if (it == sequences_.end()) return;
        RuntimeFxLightDef light{};
        light.delayMs = currentDelayMs_;
        it->second.lights.push_back(std::move(light));
        activeSub_ = ActiveSub::Light;
    }
}

void RuntimeFxRegistry::BeginParticle(int32_t particleType) {
    activeChannel_ = ActiveChannel::None;
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it == particleSystems_.end()) return;
    if (particleType == static_cast<int32_t>(FxParticleType::Mesh)) {
        it->second.particleType = FxParticleType::Mesh;
        activeSub_ = ActiveSub::ParticleMesh;
    } else if (particleType == static_cast<int32_t>(FxParticleType::PieceMesh)) {
        it->second.particleType = FxParticleType::PieceMesh;
        activeSub_ = ActiveSub::ParticleMesh;
    } else {
        it->second.particleType = FxParticleType::Quad;
        activeSub_ = ActiveSub::ParticleQuad;
    }
}

void RuntimeFxRegistry::BeginParticleTail() {
    activeChannel_ = ActiveChannel::None;
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it == particleSystems_.end()) return;
    it->second.hasTail = true;
    activeSub_ = ActiveSub::ParticleTail;
}

RuntimeFxExplDef* RuntimeFxRegistry::CurrentExpl() {
    if (activeRoot_ == ActiveRoot::Sequence && activeSub_ == ActiveSub::Expl) {
        auto it = sequences_.find(activeRootKey_);
        if (it != sequences_.end() && !it->second.expls.empty()) {
            return &it->second.expls.back();
        }
    } else if (activeRoot_ == ActiveRoot::Trace) {
        auto it = traces_.find(activeRootKey_);
        if (it != traces_.end()) {
            return &it->second.explDef;
        }
    } else if (activeRoot_ == ActiveRoot::LensFlare && activeSub_ == ActiveSub::LensFlareGlow) {
        auto it = lensFlares_.find(activeRootKey_);
        if (it != lensFlares_.end() && it->second.glowExpl.has_value()) {
            return &(*it->second.glowExpl);
        }
    } else if (activeRoot_ == ActiveRoot::ParticleSystem) {
        auto it = particleSystems_.find(activeRootKey_);
        if (it != particleSystems_.end()) {
            if (activeSub_ == ActiveSub::ParticleTail) {
                return &it->second.tailExplDef;
            }
            if (activeSub_ == ActiveSub::ParticleQuad || activeSub_ == ActiveSub::None) {
                return &it->second.particleExplDef;
            }
        }
    }
    return nullptr;
}

RuntimeFxMeshDef* RuntimeFxRegistry::CurrentMesh() {
    if (activeRoot_ == ActiveRoot::Sequence && activeSub_ == ActiveSub::Mesh) {
        auto it = sequences_.find(activeRootKey_);
        if (it != sequences_.end() && !it->second.meshes.empty()) {
            return &it->second.meshes.back();
        }
    } else if (activeRoot_ == ActiveRoot::ParticleSystem && activeSub_ == ActiveSub::ParticleMesh) {
        auto it = particleSystems_.find(activeRootKey_);
        if (it != particleSystems_.end()) {
            return &it->second.particleMeshDef;
        }
    }
    return nullptr;
}

RuntimeFxLightDef* RuntimeFxRegistry::CurrentLight() {
    if (activeRoot_ == ActiveRoot::Sequence && activeSub_ == ActiveSub::Light) {
        auto it = sequences_.find(activeRootKey_);
        if (it != sequences_.end() && !it->second.lights.empty()) {
            return &it->second.lights.back();
        }
    }
    return nullptr;
}

// ============================================================================
// Channel Selectors & Value Pushing
// SRC: JavaChromeEngine/FX.java:54-131
// ============================================================================

void RuntimeFxRegistry::SelectPosition(FxChannelMode mode) {
    activeChannel_ = ActiveChannel::Position;
    if (auto* e = CurrentExpl()) {
        e->position.mode = mode;
        e->position.keys.clear();
    } else if (auto* m = CurrentMesh()) {
        m->position.mode = mode;
        m->position.keys.clear();
    } else if (auto* l = CurrentLight()) {
        l->position.mode = mode;
        l->position.keys.clear();
    } else if (activeRoot_ == ActiveRoot::LensFlare) {
        auto it = lensFlares_.find(activeRootKey_);
        if (it != lensFlares_.end()) {
            it->second.position.mode = mode;
            it->second.position.keys.clear();
        }
    }
}

void RuntimeFxRegistry::SelectOffset() {
    activeChannel_ = ActiveChannel::Offset;
    if (auto* e = CurrentExpl()) {
        e->offset.mode = FxChannelMode::StaticOrAnim;
        e->offset.keys.clear();
    }
}

void RuntimeFxRegistry::SelectRotation(FxChannelMode mode) {
    activeChannel_ = ActiveChannel::Rotation;
    if (auto* e = CurrentExpl()) {
        e->rotation.mode = mode;
        e->rotation.keys.clear();
    } else if (auto* m = CurrentMesh()) {
        m->rotation.mode = mode;
        m->rotation.keys.clear();
    }
}

void RuntimeFxRegistry::SelectSize(FxChannelMode mode) {
    activeChannel_ = ActiveChannel::Size;
    if (auto* e = CurrentExpl()) {
        e->size.mode = mode;
        e->size.keys.clear();
    }
}

void RuntimeFxRegistry::SelectScale() {
    activeChannel_ = ActiveChannel::Scale;
    if (auto* m = CurrentMesh()) {
        m->scale.mode = FxChannelMode::StaticOrAnim;
        m->scale.keys.clear();
    }
}

void RuntimeFxRegistry::SelectAlpha(FxChannelMode mode) {
    activeChannel_ = ActiveChannel::Alpha;
    if (auto* e = CurrentExpl()) {
        e->alpha.mode = mode;
        e->alpha.keys.clear();
    } else if (auto* m = CurrentMesh()) {
        m->alpha.mode = mode;
        m->alpha.keys.clear();
    }
}

void RuntimeFxRegistry::SelectBlindColor() {
    activeChannel_ = ActiveChannel::BlindColor;
    if (activeRoot_ == ActiveRoot::Blind) {
        auto it = blinds_.find(activeRootKey_);
        if (it != blinds_.end()) {
            it->second.blindColor.mode = FxChannelMode::StaticOrAnim;
            it->second.blindColor.keys.clear();
        }
    }
}

void RuntimeFxRegistry::SelectLightColor() {
    activeChannel_ = ActiveChannel::LightColor;
    if (auto* l = CurrentLight()) {
        l->color.mode = FxChannelMode::StaticOrAnim;
        l->color.keys.clear();
    }
}

void RuntimeFxRegistry::PushValue1(double x) {
    const float fx = static_cast<float>(x);
    if (activeChannel_ == ActiveChannel::Alpha) {
        if (auto* e = CurrentExpl()) e->alpha.AddValue({fx});
        else if (auto* m = CurrentMesh()) m->alpha.AddValue({fx});
    } else if (activeChannel_ == ActiveChannel::Size) {
        if (auto* e = CurrentExpl()) e->size.AddValue({fx, fx});
    }
}

void RuntimeFxRegistry::PushValue2(double x, double y) {
    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    if (activeChannel_ == ActiveChannel::Size) {
        if (auto* e = CurrentExpl()) e->size.AddValue({fx, fy});
    } else if (activeChannel_ == ActiveChannel::Alpha) {
        if (auto* e = CurrentExpl()) {
            e->alpha.AddValue({fx});
            e->alpha.AddValue({fy});
        } else if (auto* m = CurrentMesh()) {
            m->alpha.AddValue({fx});
            m->alpha.AddValue({fy});
        }
    }
}

void RuntimeFxRegistry::PushValue3(double x, double y, double z) {
    const std::array<float, 3> v = {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
    if (activeChannel_ == ActiveChannel::Position) {
        if (auto* e = CurrentExpl()) e->position.AddValue(v);
        else if (auto* m = CurrentMesh()) m->position.AddValue(v);
        else if (auto* l = CurrentLight()) l->position.AddValue(v);
        else if (activeRoot_ == ActiveRoot::LensFlare) {
            auto it = lensFlares_.find(activeRootKey_);
            if (it != lensFlares_.end()) it->second.position.AddValue(v);
        }
    } else if (activeChannel_ == ActiveChannel::Offset) {
        if (auto* e = CurrentExpl()) e->offset.AddValue(v);
    } else if (activeChannel_ == ActiveChannel::Rotation) {
        if (auto* e = CurrentExpl()) e->rotation.AddValue(v);
        else if (auto* m = CurrentMesh()) m->rotation.AddValue(v);
    } else if (activeChannel_ == ActiveChannel::Scale) {
        if (auto* m = CurrentMesh()) m->scale.AddValue(v);
    } else if (activeChannel_ == ActiveChannel::LightColor) {
        if (auto* l = CurrentLight()) l->color.AddValue(v);
    }
}

void RuntimeFxRegistry::PushValue4(double x, double y, double z, double w) {
    const std::array<float, 4> v = {
        static_cast<float>(x), static_cast<float>(y),
        static_cast<float>(z), static_cast<float>(w)
    };
    if (activeChannel_ == ActiveChannel::BlindColor && activeRoot_ == ActiveRoot::Blind) {
        auto it = blinds_.find(activeRootKey_);
        if (it != blinds_.end()) it->second.blindColor.AddValue(v);
    }
}

void RuntimeFxRegistry::PushValueDyn1(const std::string& x) {
    if (activeChannel_ == ActiveChannel::Alpha) {
        if (auto* e = CurrentExpl()) e->alpha.AddDyn({x});
        else if (auto* m = CurrentMesh()) m->alpha.AddDyn({x});
    } else if (activeChannel_ == ActiveChannel::Size) {
        if (auto* e = CurrentExpl()) e->size.AddDyn({x, x});
    }
}

void RuntimeFxRegistry::PushValueDyn2(const std::string& x, const std::string& y) {
    if (activeChannel_ == ActiveChannel::Size) {
        if (auto* e = CurrentExpl()) e->size.AddDyn({x, y});
    } else if (activeChannel_ == ActiveChannel::Alpha) {
        if (auto* e = CurrentExpl()) {
            e->alpha.AddDyn({x});
            e->alpha.AddDyn({y});
        }
    }
}

void RuntimeFxRegistry::PushValueDyn3(const std::string& x, const std::string& y, const std::string& z) {
    const std::array<std::string, 3> fields = {x, y, z};
    if (activeChannel_ == ActiveChannel::Position) {
        if (auto* e = CurrentExpl()) e->position.AddDyn(fields);
        else if (auto* m = CurrentMesh()) m->position.AddDyn(fields);
        else if (auto* l = CurrentLight()) l->position.AddDyn(fields);
        else if (activeRoot_ == ActiveRoot::LensFlare) {
            auto it = lensFlares_.find(activeRootKey_);
            if (it != lensFlares_.end()) it->second.position.AddDyn(fields);
        }
    } else if (activeChannel_ == ActiveChannel::Offset) {
        if (auto* e = CurrentExpl()) e->offset.AddDyn(fields);
    } else if (activeChannel_ == ActiveChannel::Rotation) {
        if (auto* e = CurrentExpl()) e->rotation.AddDyn(fields);
        else if (auto* m = CurrentMesh()) m->rotation.AddDyn(fields);
    } else if (activeChannel_ == ActiveChannel::Scale) {
        if (auto* m = CurrentMesh()) m->scale.AddDyn(fields);
    } else if (activeChannel_ == ActiveChannel::LightColor) {
        if (auto* l = CurrentLight()) l->color.AddDyn(fields);
    }
}

void RuntimeFxRegistry::PushValueDyn4(const std::string& x, const std::string& y,
                                      const std::string& z, const std::string& w) {
    if (activeChannel_ == ActiveChannel::BlindColor && activeRoot_ == ActiveRoot::Blind) {
        auto it = blinds_.find(activeRootKey_);
        if (it != blinds_.end()) it->second.blindColor.AddDyn({x, y, z, w});
    }
}

// ============================================================================
// Common, Expl, Light, Blind, Sequence, Rain, Particle, Mesh, LensFlare Props
// ============================================================================

void RuntimeFxRegistry::SetTexture(const std::string& texName) {
    if (auto* e = CurrentExpl()) {
        e->textureNames.push_back(texName);
    } else if (activeRoot_ == ActiveRoot::LensFlare) {
        auto it = lensFlares_.find(activeRootKey_);
        if (it != lensFlares_.end()) it->second.textureName = texName;
    } else if (activeRoot_ == ActiveRoot::Rain) {
        auto it = rains_.find(activeRootKey_);
        if (it != rains_.end()) it->second.textureName = texName;
    }
}

void RuntimeFxRegistry::SetDrawPriority(int32_t priority) {
    if (auto* e = CurrentExpl()) {
        e->drawPriority = static_cast<uint8_t>(std::clamp(priority, 0, 15));
    }
}

void RuntimeFxRegistry::SetSymCoords(int32_t val) {
    if (auto* e = CurrentExpl()) {
        e->symCoords = {val, {}, false};
    }
}

void RuntimeFxRegistry::SetSymCoordsDyn(const std::string& field) {
    if (auto* e = CurrentExpl()) {
        e->symCoords = {1, field, true};
    }
}

void RuntimeFxRegistry::SetTowardsToCamera(int32_t val) {
    if (auto* e = CurrentExpl()) {
        e->towardsToCamera = {val, {}, false};
    }
}

void RuntimeFxRegistry::SetTowardsToCameraDyn(const std::string& field) {
    if (auto* e = CurrentExpl()) {
        e->towardsToCamera = {1, field, true};
    }
}

void RuntimeFxRegistry::SetRandomRotationFactor(double minFactor, double maxFactor) {
    if (auto* e = CurrentExpl()) {
        e->randomRotationFactorMin = static_cast<float>(minFactor);
        e->randomRotationFactorMax = static_cast<float>(maxFactor);
    }
}

void RuntimeFxRegistry::AddDelay(double delayMs) {
    // Cumulative delay within current Sequence (FX.java:132-135)
    currentDelayMs_ += static_cast<float>(delayMs);
}

void RuntimeFxRegistry::SetDuration(double durationMs) {
    const float d = static_cast<float>(durationMs);
    if (auto* e = CurrentExpl()) {
        e->durationMs = {d, {}, false};
    } else if (auto* m = CurrentMesh()) {
        m->durationMs = {d, {}, false};
    } else if (auto* l = CurrentLight()) {
        l->durationMs = {d, {}, false};
    } else if (activeRoot_ == ActiveRoot::Blind) {
        auto it = blinds_.find(activeRootKey_);
        if (it != blinds_.end()) it->second.durationMs = {d, {}, false};
    }
}

void RuntimeFxRegistry::SetDurationDyn(const std::string& field) {
    if (auto* e = CurrentExpl()) {
        e->durationMs = {1000.0f, field, true};
    } else if (auto* m = CurrentMesh()) {
        m->durationMs = {1000.0f, field, true};
    } else if (auto* l = CurrentLight()) {
        l->durationMs = {1000.0f, field, true};
    } else if (activeRoot_ == ActiveRoot::Blind) {
        auto it = blinds_.find(activeRootKey_);
        if (it != blinds_.end()) it->second.durationMs = {1000.0f, field, true};
    }
}

void RuntimeFxRegistry::SetSeqDuration(double durationMs) {
    if (activeRoot_ == ActiveRoot::Sequence) {
        auto it = sequences_.find(activeRootKey_);
        if (it != sequences_.end()) {
            it->second.seqDurationMs = {static_cast<float>(durationMs), {}, false};
        }
    }
}

void RuntimeFxRegistry::SetSeqDurationDyn(const std::string& field) {
    if (activeRoot_ == ActiveRoot::Sequence) {
        auto it = sequences_.find(activeRootKey_);
        if (it != sequences_.end()) {
            it->second.seqDurationMs = {0.0f, field, true};
        }
    }
}

void RuntimeFxRegistry::SetRepeat(double repeatMs) {
    const float r = static_cast<float>(repeatMs);
    if (auto* e = CurrentExpl()) e->repeatMs = {r, {}, false};
    else if (auto* m = CurrentMesh()) m->repeatMs = {r, {}, false};
    else if (auto* l = CurrentLight()) l->repeatMs = {r, {}, false};
}

void RuntimeFxRegistry::SetRepeatDyn(const std::string& field) {
    if (auto* e = CurrentExpl()) e->repeatMs = {0.0f, field, true};
    else if (auto* m = CurrentMesh()) m->repeatMs = {0.0f, field, true};
    else if (auto* l = CurrentLight()) l->repeatMs = {0.0f, field, true};
}

void RuntimeFxRegistry::SetTextureRepeat(double repeatCount) {
    if (auto* e = CurrentExpl()) {
        e->textureRepeat = static_cast<float>(repeatCount);
    }
}

void RuntimeFxRegistry::SetNoFog() {
    if (auto* e = CurrentExpl()) {
        e->noFog = true;
    }
}

void RuntimeFxRegistry::SetDepthTestDisable() {
    if (auto* e = CurrentExpl()) {
        e->depthTestDisable = true;
    }
}

void RuntimeFxRegistry::SetBlendMode(int32_t mode) {
    if (auto* e = CurrentExpl()) {
        e->blendMode = {mode, {}, false};
    }
}

void RuntimeFxRegistry::SetBlendModeDyn(const std::string& field) {
    if (auto* e = CurrentExpl()) {
        e->blendMode = {0, field, true};
    }
}

void RuntimeFxRegistry::SetLightRange(double range) {
    if (auto* l = CurrentLight()) {
        l->range = {static_cast<float>(range), {}, false};
    }
}

void RuntimeFxRegistry::SetLightRangeDyn(const std::string& field) {
    if (auto* l = CurrentLight()) {
        l->range = {500.0f, field, true};
    }
}

void RuntimeFxRegistry::SetBlindRenderLast(int32_t last) {
    if (activeRoot_ == ActiveRoot::Blind) {
        auto it = blinds_.find(activeRootKey_);
        if (it != blinds_.end()) {
            it->second.renderLast = (last != 0);
            if (it->second.renderLast) {
                // SRC: JavaChromeEngine/FX.java:162-164 ("Blind plane jest wtedy mnozacy")
                it->second.blendType = FxBlindBlendType::Mul;
            }
        }
    }
}

void RuntimeFxRegistry::SetBlindBlendType(int32_t blendType) {
    if (activeRoot_ == ActiveRoot::Blind) {
        auto it = blinds_.find(activeRootKey_);
        if (it != blinds_.end()) {
            if (blendType == 1) it->second.blendType = FxBlindBlendType::Mix;
            else if (blendType == 2) it->second.blendType = FxBlindBlendType::Mul;
            else it->second.blendType = FxBlindBlendType::Add;
        }
    }
}

void RuntimeFxRegistry::AddExecuteFX(const std::string& seqName, bool isDyn) {
    if (activeRoot_ != ActiveRoot::Sequence) return;
    auto it = sequences_.find(activeRootKey_);
    if (it == sequences_.end()) return;
    RuntimeFxSubExecDef sub{};
    sub.delayMs = currentDelayMs_;
    sub.isTrace = false;
    sub.targetName.isDyn = isDyn;
    if (isDyn) sub.targetName.dynField = seqName;
    else sub.targetName.value = seqName;
    it->second.subExecs.push_back(std::move(sub));
}

void RuntimeFxRegistry::AddExecuteFXTrace(const std::string& traceName, bool isDyn) {
    if (activeRoot_ != ActiveRoot::Sequence) return;
    auto it = sequences_.find(activeRootKey_);
    if (it == sequences_.end()) return;
    RuntimeFxSubExecDef sub{};
    sub.delayMs = currentDelayMs_;
    sub.isTrace = true;
    sub.targetName.isDyn = isDyn;
    if (isDyn) sub.targetName.dynField = traceName;
    else sub.targetName.value = traceName;
    it->second.subExecs.push_back(std::move(sub));
}

// Rain properties
void RuntimeFxRegistry::SetRainType(int32_t mode) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) {
        it->second.rainType = (mode == 1) ? FxRainMode::DirectedQuads : FxRainMode::SquareSprites;
    }
}

void RuntimeFxRegistry::SetCapacity(int32_t cap) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.capacity = {std::max(0, cap), {}, false};
}

void RuntimeFxRegistry::SetCapacityDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.capacity = {1000, field, true};
}

void RuntimeFxRegistry::SetDensity(double density) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.density = {static_cast<float>(density), {}, false};
}

void RuntimeFxRegistry::SetDensityDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.density = {100.0f, field, true};
}

void RuntimeFxRegistry::SetDirection(float x, float y, float z) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.direction = {{x, y, z}, {}, false};
}

void RuntimeFxRegistry::SetDirectionDyn(const std::string& fx, const std::string& fy, const std::string& fz) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.direction = {{0.0f, -1.0f, 0.0f}, {fx, fy, fz}, true};
}

void RuntimeFxRegistry::SetRainMinVelocity(double speed) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.minVelocity = {static_cast<float>(speed), {}, false};
}

void RuntimeFxRegistry::SetRainMinVelocityDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.minVelocity = {200.0f, field, true};
}

void RuntimeFxRegistry::SetRainMaxVelocity(double speed) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.maxVelocity = {static_cast<float>(speed), {}, false};
}

void RuntimeFxRegistry::SetRainMaxVelocityDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.maxVelocity = {400.0f, field, true};
}

void RuntimeFxRegistry::SetDirVariationAngle(double angleDeg) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.dirVariationAngle = {static_cast<float>(angleDeg), {}, false};
}

void RuntimeFxRegistry::SetDirVariationAngleDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.dirVariationAngle = {0.0f, field, true};
}

void RuntimeFxRegistry::SetRainTurbulencySpeed(double speed) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.turbulencySpeed = {static_cast<float>(speed), {}, false};
}

void RuntimeFxRegistry::SetRainTurbulencySpeedDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.turbulencySpeed = {0.0f, field, true};
}

void RuntimeFxRegistry::SetRainTurbulencyAmplitude(double amp) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.turbulencyAmplitude = {static_cast<float>(amp), {}, false};
}

void RuntimeFxRegistry::SetRainTurbulencyAmplitudeDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.turbulencyAmplitude = {0.0f, field, true};
}

void RuntimeFxRegistry::SetRainCubeSize(double size) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.cubeSize = {static_cast<float>(size), {}, false};
}

void RuntimeFxRegistry::SetRainCubeSizeDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::Rain) return;
    auto it = rains_.find(activeRootKey_);
    if (it != rains_.end()) it->second.cubeSize = {1000.0f, field, true};
}

// ParticleSystem properties
void RuntimeFxRegistry::SetEmiterSize(double cx, double cy) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) {
        it->second.emiterSizeX = {static_cast<float>(cx), {}, false};
        it->second.emiterSizeY = {static_cast<float>(cy), {}, false};
    }
}

void RuntimeFxRegistry::SetEmiterSizeDyn(const std::string& cx, const std::string& cy) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) {
        it->second.emiterSizeX = {0.0f, cx, true};
        it->second.emiterSizeY = {0.0f, cy, true};
    }
}

void RuntimeFxRegistry::SetEmiterLifeTime(double ms) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.emiterLifeTimeMs = {static_cast<float>(ms), {}, false};
}

void RuntimeFxRegistry::SetEmiterLifeTimeDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.emiterLifeTimeMs = {1000.0f, field, true};
}

void RuntimeFxRegistry::SetEmiterParticleCount(int32_t count) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.emiterParticleCount = {std::max(0, count), {}, false};
}

void RuntimeFxRegistry::SetEmiterParticleCountDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.emiterParticleCount = {10, field, true};
}

void RuntimeFxRegistry::SetEmiterContinuous(int32_t cont) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.emiterContinuous = {cont, {}, false};
}

void RuntimeFxRegistry::SetEmiterContinuousDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.emiterContinuous = {0, field, true};
}

void RuntimeFxRegistry::SetParticleLifeTime(double ms) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.particleLifeTimeMs = {static_cast<float>(ms), {}, false};
}

void RuntimeFxRegistry::SetParticleLifeTimeDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.particleLifeTimeMs = {1000.0f, field, true};
}

void RuntimeFxRegistry::SetParticleDirVariation(double ax, double ay) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) {
        it->second.dirVariationX = {static_cast<float>(ax), {}, false};
        it->second.dirVariationY = {static_cast<float>(ay), {}, false};
    }
}

void RuntimeFxRegistry::SetParticleDirVariationDyn(const std::string& ax, const std::string& ay) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) {
        it->second.dirVariationX = {0.0f, ax, true};
        it->second.dirVariationY = {0.0f, ay, true};
    }
}

void RuntimeFxRegistry::SetParticleMass(double massKg) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.massKg = {static_cast<float>(massKg), {}, false};
}

void RuntimeFxRegistry::SetParticleMassDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.massKg = {1.0f, field, true};
}

void RuntimeFxRegistry::SetParticleVelocity(double vel) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) {
        const float v = static_cast<float>(vel);
        it->second.velocityMin = {v, {}, false};
        it->second.velocityMax = {v, {}, false};
        it->second.hasRandomVelocity = false;
    }
}

void RuntimeFxRegistry::SetParticleVelocityDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) {
        it->second.velocityMin = {0.0f, field, true};
        it->second.velocityMax = {0.0f, field, true};
        it->second.hasRandomVelocity = false;
    }
}

void RuntimeFxRegistry::SetParticleRandomVelocity(double vMin, double vMax) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) {
        it->second.velocityMin = {static_cast<float>(vMin), {}, false};
        it->second.velocityMax = {static_cast<float>(vMax), {}, false};
        it->second.hasRandomVelocity = true;
    }
}

void RuntimeFxRegistry::SetParticleForce(float fx, float fy, float fz) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.force = {{fx, fy, fz}, {}, false};
}

void RuntimeFxRegistry::SetParticleForceDyn(const std::string& fx, const std::string& fy, const std::string& fz) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.force = {{0.0f, 0.0f, 0.0f}, {fx, fy, fz}, true};
}

void RuntimeFxRegistry::SetParticleTrace(const std::string& name, bool isDyn) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) {
        it->second.traceName.isDyn = isDyn;
        if (isDyn) it->second.traceName.dynField = name;
        else it->second.traceName.value = name;
    }
}

void RuntimeFxRegistry::SetParticleTraceLinkToObject(int32_t link) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.traceLinkToObject = link;
}

void RuntimeFxRegistry::SetTailRepeat(double ms) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.tailRepeatMs = {static_cast<float>(ms), {}, false};
}

void RuntimeFxRegistry::SetTailRepeatDyn(const std::string& field) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.tailRepeatMs = {100.0f, field, true};
}

void RuntimeFxRegistry::SetParticleTrailLength(int32_t len) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.trailLength = std::max(0, len);
}

void RuntimeFxRegistry::SetParticleTrailWidth(float width) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.trailWidth = width;
}

void RuntimeFxRegistry::SetParticleTrailTexture(const std::string& texName) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.trailTexture = texName;
}

void RuntimeFxRegistry::SetParticleTrailBlendMode(int32_t mode) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.trailBlendMode = mode;
}

void RuntimeFxRegistry::SetParticleTrailLengthenSpeed(float speed) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.trailLengthenSpeed = std::clamp(speed, 0.0f, 1.0f);
}

void RuntimeFxRegistry::SetParticleTraceEvery(int32_t every) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.traceEvery = std::max(0, every);
}

void RuntimeFxRegistry::SetParticleReflectionTraceEvery(int32_t every) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.reflectionTraceEvery = std::max(0, every);
}

void RuntimeFxRegistry::SetParticleReflectionSpeedAttenuation(float atten) {
    if (activeRoot_ != ActiveRoot::ParticleSystem) return;
    auto it = particleSystems_.find(activeRootKey_);
    if (it != particleSystems_.end()) it->second.reflectionSpeedAttenuation = atten;
}

// Mesh properties
void RuntimeFxRegistry::SetMeshFile(const std::string& path, bool isDyn) {
    if (auto* m = CurrentMesh()) {
        m->meshFile.isDyn = isDyn;
        if (isDyn) m->meshFile.dynField = path;
        else m->meshFile.value = path;
    }
}

void RuntimeFxRegistry::SetMeshPieces(float x, float y, float z) {
    if (auto* m = CurrentMesh()) {
        m->meshPieces[0] = x;
        m->meshPieces[1] = y;
        m->meshPieces[2] = z;
    }
}

void RuntimeFxRegistry::SetMeshPart(const std::string& path) {
    // SRC: JavaChromeEngine/FX.java:355 (MeshPart)
    SetMeshFile(path, false);
}

// LensFlare properties
void RuntimeFxRegistry::SetFlareNoRaytrace() {
    if (activeRoot_ != ActiveRoot::LensFlare) return;
    auto it = lensFlares_.find(activeRootKey_);
    if (it != lensFlares_.end()) it->second.noRaytrace = true;
}

void RuntimeFxRegistry::SetFlareLensCount(int32_t count) {
    if (activeRoot_ != ActiveRoot::LensFlare) return;
    auto it = lensFlares_.find(activeRootKey_);
    if (it != lensFlares_.end()) it->second.lensCount = std::max(1, count);
}

void RuntimeFxRegistry::SetFlareFade(double fadeInMs, double fadeOutMs) {
    if (activeRoot_ != ActiveRoot::LensFlare) return;
    auto it = lensFlares_.find(activeRootKey_);
    if (it != lensFlares_.end()) {
        it->second.fadeInMs = static_cast<float>(fadeInMs);
        it->second.fadeOutMs = static_cast<float>(fadeOutMs);
    }
}

void RuntimeFxRegistry::SetFlareRange(double range, double attenRange) {
    if (activeRoot_ != ActiveRoot::LensFlare) return;
    auto it = lensFlares_.find(activeRootKey_);
    if (it != lensFlares_.end()) {
        it->second.range = static_cast<float>(range);
        it->second.attenuationRange = static_cast<float>(attenRange);
    }
}

void RuntimeFxRegistry::SetFlareLensSize(double size, double sizeAdd) {
    if (activeRoot_ != ActiveRoot::LensFlare) return;
    auto it = lensFlares_.find(activeRootKey_);
    if (it != lensFlares_.end()) {
        it->second.lensSize = static_cast<float>(size);
        it->second.lensSizeAdd = static_cast<float>(sizeAdd);
    }
}

void RuntimeFxRegistry::SetFlareFirstLen(const std::string& texName, float size) {
    if (activeRoot_ != ActiveRoot::LensFlare) return;
    auto it = lensFlares_.find(activeRootKey_);
    if (it != lensFlares_.end()) {
        it->second.firstLenTexture = texName;
        it->second.firstLenSize = size;
    }
}

// ============================================================================
// Lookups
// ============================================================================

const RuntimeFxTextureDef* RuntimeFxRegistry::FindTexture(const std::string& name) const {
    auto it = textures_.find(NormalizeKey(name));
    return (it != textures_.end()) ? &it->second : nullptr;
}

RuntimeFxTextureDef* RuntimeFxRegistry::FindTextureMutable(const std::string& name) {
    auto it = textures_.find(NormalizeKey(name));
    return (it != textures_.end()) ? &it->second : nullptr;
}

const RuntimeFxSequenceDef* RuntimeFxRegistry::FindSequence(const std::string& name) const {
    auto it = sequences_.find(NormalizeKey(name));
    return (it != sequences_.end()) ? &it->second : nullptr;
}

const RuntimeFxParticleSystemDef* RuntimeFxRegistry::FindParticleSystem(const std::string& name) const {
    auto it = particleSystems_.find(NormalizeKey(name));
    return (it != particleSystems_.end()) ? &it->second : nullptr;
}

const RuntimeFxTraceDef* RuntimeFxRegistry::FindTrace(const std::string& name) const {
    auto it = traces_.find(NormalizeKey(name));
    return (it != traces_.end()) ? &it->second : nullptr;
}

const RuntimeFxBlindDef* RuntimeFxRegistry::FindBlind(const std::string& name) const {
    auto it = blinds_.find(NormalizeKey(name));
    return (it != blinds_.end()) ? &it->second : nullptr;
}

const RuntimeFxLensFlareDef* RuntimeFxRegistry::FindLensFlare(const std::string& name) const {
    auto it = lensFlares_.find(NormalizeKey(name));
    return (it != lensFlares_.end()) ? &it->second : nullptr;
}

const RuntimeFxRainDef* RuntimeFxRegistry::FindRain(const std::string& name) const {
    auto it = rains_.find(NormalizeKey(name));
    return (it != rains_.end()) ? &it->second : nullptr;
}

RuntimeFxRainDef* RuntimeFxRegistry::FindRainMutable(const std::string& name) {
    auto it = rains_.find(NormalizeKey(name));
    return (it != rains_.end()) ? &it->second : nullptr;
}

} // namespace chrome::fx
