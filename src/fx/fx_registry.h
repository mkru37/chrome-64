#pragma once

#include "fx/fx_types.h"

#include <cstdint>
#include <string>
#include <unordered_map>

namespace chrome::fx {

// Global registry of FXTexture and FX templates populated from Java subclasses in code.pak.
// x86 counterpart: CFXGlobalManager (DAT_1043e590).
// SRC: ChromeEngine2.c:165980-166262 (FUN_1014a800, FUN_1014aa50, FUN_1014abe0)
class RuntimeFxRegistry {
public:
    RuntimeFxRegistry() = default;

    void Clear();

    // ------------------------------------------------------------------------
    // FXTexture DSL (5 native methods)
    // SRC: JavaChromeEngine/FXTexture.java:1-38, ChromeEngine2.c:187822 (FUN_1017c240)
    // ------------------------------------------------------------------------
    void BeginTexture(const std::string& textureName);
    void SetTextureFile(const std::string& filePath, bool highQuality);
    void AddTextureRect(int32_t minX, int32_t minY, int32_t maxX, int32_t maxY);
    void AddTextureMultiRect(int32_t minX, int32_t minY,
                             int32_t max1X, int32_t max1Y,
                             int32_t max2X, int32_t max2Y);

    // ------------------------------------------------------------------------
    // FX DSL Root Declarations
    // SRC: JavaChromeEngine/FX.java:1-435
    // ------------------------------------------------------------------------
    void BeginSequence(const std::string& name);
    void BeginTrace(const std::string& name, FxTraceKind kind);
    void BeginBlind(const std::string& name);
    void BeginParticleSystem(const std::string& name);
    void BeginLensFlare(const std::string& name);
    void BeginRain(const std::string& name);

    // Sub-object declarations
    void BeginExpl();
    void BeginMesh();
    void BeginLight();
    void BeginParticle(int32_t particleType);
    void BeginParticleTail();

    // Channel selectors & values
    void SelectPosition(FxChannelMode mode);
    void SelectOffset();
    void SelectRotation(FxChannelMode mode);
    void SelectSize(FxChannelMode mode);
    void SelectScale();
    void SelectAlpha(FxChannelMode mode);
    void SelectBlindColor();
    void SelectLightColor();

    void PushValue1(double x);
    void PushValue2(double x, double y);
    void PushValue3(double x, double y, double z);
    void PushValue4(double x, double y, double z, double w);
    void PushValueDyn1(const std::string& x);
    void PushValueDyn2(const std::string& x, const std::string& y);
    void PushValueDyn3(const std::string& x, const std::string& y, const std::string& z);
    void PushValueDyn4(const std::string& x, const std::string& y, const std::string& z, const std::string& w);

    // Common & Expl properties
    void SetTexture(const std::string& texName);
    void SetDrawPriority(int32_t priority);
    void SetSymCoords(int32_t val);
    void SetSymCoordsDyn(const std::string& field);
    void SetTowardsToCamera(int32_t val);
    void SetTowardsToCameraDyn(const std::string& field);
    void SetRandomRotationFactor(double minFactor, double maxFactor);
    void AddDelay(double delayMs);
    void SetDuration(double durationMs);
    void SetDurationDyn(const std::string& field);
    void SetSeqDuration(double durationMs);
    void SetSeqDurationDyn(const std::string& field);
    void SetRepeat(double repeatMs);
    void SetRepeatDyn(const std::string& field);
    void SetTextureRepeat(double repeatCount);
    void SetNoFog();
    void SetDepthTestDisable();
    void SetBlendMode(int32_t mode);
    void SetBlendModeDyn(const std::string& field);

    // Light properties
    void SetLightRange(double range);
    void SetLightRangeDyn(const std::string& field);

    // Blind properties
    void SetBlindRenderLast(int32_t last);
    void SetBlindBlendType(int32_t blendType);

    // Nested Sequence triggers
    void AddExecuteFX(const std::string& seqName, bool isDyn);
    void AddExecuteFXTrace(const std::string& traceName, bool isDyn);

    // Rain properties
    void SetRainType(int32_t mode);
    void SetCapacity(int32_t cap);
    void SetCapacityDyn(const std::string& field);
    void SetDensity(double density);
    void SetDensityDyn(const std::string& field);
    void SetDirection(float x, float y, float z);
    void SetDirectionDyn(const std::string& fx, const std::string& fy, const std::string& fz);
    void SetRainMinVelocity(double speed);
    void SetRainMinVelocityDyn(const std::string& field);
    void SetRainMaxVelocity(double speed);
    void SetRainMaxVelocityDyn(const std::string& field);
    void SetDirVariationAngle(double angleDeg);
    void SetDirVariationAngleDyn(const std::string& field);
    void SetRainTurbulencySpeed(double speed);
    void SetRainTurbulencySpeedDyn(const std::string& field);
    void SetRainTurbulencyAmplitude(double amp);
    void SetRainTurbulencyAmplitudeDyn(const std::string& field);
    void SetRainCubeSize(double size);
    void SetRainCubeSizeDyn(const std::string& field);

    // ParticleSystem properties
    void SetEmiterSize(double cx, double cy);
    void SetEmiterSizeDyn(const std::string& cx, const std::string& cy);
    void SetEmiterLifeTime(double ms);
    void SetEmiterLifeTimeDyn(const std::string& field);
    void SetEmiterParticleCount(int32_t count);
    void SetEmiterParticleCountDyn(const std::string& field);
    void SetEmiterContinuous(int32_t cont);
    void SetEmiterContinuousDyn(const std::string& field);
    void SetParticleLifeTime(double ms);
    void SetParticleLifeTimeDyn(const std::string& field);
    void SetParticleDirVariation(double ax, double ay);
    void SetParticleDirVariationDyn(const std::string& ax, const std::string& ay);
    void SetParticleMass(double massKg);
    void SetParticleMassDyn(const std::string& field);
    void SetParticleVelocity(double vel);
    void SetParticleVelocityDyn(const std::string& field);
    void SetParticleRandomVelocity(double vMin, double vMax);
    void SetParticleForce(float fx, float fy, float fz);
    void SetParticleForceDyn(const std::string& fx, const std::string& fy, const std::string& fz);
    void SetParticleTrace(const std::string& name, bool isDyn);
    void SetParticleTraceLinkToObject(int32_t link);
    void SetTailRepeat(double ms);
    void SetTailRepeatDyn(const std::string& field);
    void SetParticleTrailLength(int32_t len);
    void SetParticleTrailWidth(float width);
    void SetParticleTrailTexture(const std::string& texName);
    void SetParticleTrailBlendMode(int32_t mode);
    void SetParticleTrailLengthenSpeed(float speed);
    void SetParticleTraceEvery(int32_t every);
    void SetParticleReflectionTraceEvery(int32_t every);
    void SetParticleReflectionSpeedAttenuation(float atten);

    // Mesh properties
    void SetMeshFile(const std::string& path, bool isDyn);
    void SetMeshPieces(float x, float y, float z);
    void SetMeshPart(const std::string& path);

    // LensFlare properties
    void SetFlareNoRaytrace();
    void SetFlareLensCount(int32_t count);
    void SetFlareFade(double fadeInMs, double fadeOutMs);
    void SetFlareRange(double range, double attenRange);
    void SetFlareLensSize(double size, double sizeAdd);
    void SetFlareFirstLen(const std::string& texName, float size);

    // ------------------------------------------------------------------------
    // Case-insensitive Lookups
    // ------------------------------------------------------------------------
    const RuntimeFxTextureDef* FindTexture(const std::string& name) const;
    RuntimeFxTextureDef* FindTextureMutable(const std::string& name);
    const RuntimeFxSequenceDef* FindSequence(const std::string& name) const;
    const RuntimeFxParticleSystemDef* FindParticleSystem(const std::string& name) const;
    const RuntimeFxTraceDef* FindTrace(const std::string& name) const;
    const RuntimeFxBlindDef* FindBlind(const std::string& name) const;
    const RuntimeFxLensFlareDef* FindLensFlare(const std::string& name) const;
    const RuntimeFxRainDef* FindRain(const std::string& name) const;
    RuntimeFxRainDef* FindRainMutable(const std::string& name);

    size_t TextureCount() const { return textures_.size(); }
    size_t SequenceCount() const { return sequences_.size(); }
    size_t ParticleSystemCount() const { return particleSystems_.size(); }
    size_t TraceCount() const { return traces_.size(); }
    size_t BlindCount() const { return blinds_.size(); }
    size_t LensFlareCount() const { return lensFlares_.size(); }
    size_t RainCount() const { return rains_.size(); }
    size_t TotalFxDefCount() const {
        return sequences_.size() + particleSystems_.size() + traces_.size() +
               blinds_.size() + lensFlares_.size() + rains_.size();
    }

    static std::string NormalizeKey(const std::string& name);

private:
    enum class ActiveRoot : uint8_t {
        None = 0,
        Sequence,
        Trace,
        Blind,
        ParticleSystem,
        LensFlare,
        Rain,
    };

    enum class ActiveSub : uint8_t {
        None = 0,
        Expl,
        Mesh,
        Light,
        ParticleQuad,
        ParticleMesh,
        ParticleTail,
        LensFlareGlow,
    };

    enum class ActiveChannel : uint8_t {
        None = 0,
        Position,
        Offset,
        Rotation,
        Size,
        Scale,
        Alpha,
        BlindColor,
        LightColor,
    };

    RuntimeFxExplDef* CurrentExpl();
    RuntimeFxMeshDef* CurrentMesh();
    RuntimeFxLightDef* CurrentLight();

    std::unordered_map<std::string, RuntimeFxTextureDef> textures_;
    std::unordered_map<std::string, RuntimeFxSequenceDef> sequences_;
    std::unordered_map<std::string, RuntimeFxParticleSystemDef> particleSystems_;
    std::unordered_map<std::string, RuntimeFxTraceDef> traces_;
    std::unordered_map<std::string, RuntimeFxBlindDef> blinds_;
    std::unordered_map<std::string, RuntimeFxLensFlareDef> lensFlares_;
    std::unordered_map<std::string, RuntimeFxRainDef> rains_;

    // Builder cursor state
    std::string activeTexKey_;
    ActiveRoot activeRoot_ = ActiveRoot::None;
    ActiveSub activeSub_ = ActiveSub::None;
    ActiveChannel activeChannel_ = ActiveChannel::None;
    std::string activeRootKey_;
    float currentDelayMs_ = 0.0f;
};

} // namespace chrome::fx
