#pragma once

#include "env/env_types.h"
#include "fx/fx_types.h"
#include "level/mesh_3da_loader.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <random>
#include <vector>

namespace chrome::env {

// Callback invoked when a glass instance transitions Intact -> Shattering
// SRC: JavaChromeEngine/MeshObject.java:1695 (OnGlassBreak(int iMeshElement, boolean bBullet, Vector vPosition))
using GlassBreakCallback = std::function<void(uint32_t meshObjHandle,
                                              int32_t meshElementIdx,
                                              bool isBullet,
                                              const float hitPos[3])>;

// Callback invoked when glass visibility/collision state changes on a MeshObject element
// SRC: ChromeEngine2.c:155750-156150 (sets/clears element hidden flag 0x40 & collision)
using GlassElementStateCallback = std::function<void(uint32_t meshObjHandle,
                                                     int32_t meshElementIdx,
                                                     bool hidden)>;

// Callback querying current world matrix of a MeshObject element (x86: FUN_1002a080)
// SRC: ChromeEngine2.c:156042 (FUN_1013d940), 156471 (FUN_1013e2f0), 157079 (FUN_1013f2b0)
using GlassElementMatrixCallback = std::function<bool(uint32_t meshObjHandle,
                                                      int32_t meshElementIdx,
                                                      float outWorldMat[16])>;

// Per-module breakable glass manager (x86 counterpart: CFXBrokenGlassManager)
// SRC: ChromeEngine2.c:60430-60500 (FUN_1007b2a0), 154850-155520 (FUN_1013c1a0/c440/ca30),
//      155750-156150 (FUN_1013d7c0..d940), JavaChromeEngine/MeshObject.java:1595-1695
class RuntimeBrokenGlassManager {
public:
    RuntimeBrokenGlassManager() = default;

    void Clear();

    void SetElementStateCallback(GlassElementStateCallback cb) { elemStateCb_ = std::move(cb); }
    void SetElementMatrixCallback(GlassElementMatrixCallback cb) { elemMatrixCb_ = std::move(cb); }
    void SetBreakCallback(GlassBreakCallback cb) { breakCb_ = std::move(cb); }

    void SetDefaultGravity(const float g[3]);
    void SetGlassGravity(int32_t glassId, const float g[3]);

    // Creates a breakable glass instance for (meshObjHandle, elemIdx), subdividing its triangles into shards.
    // Returns unique 32-bit glass ID (> 0), or existing ID if already registered, or -1 on error.
    // SRC: ChromeEngine2.c:154850-155520 (FUN_1013c1a0/c440/ca30)
    int32_t CreateGlass(uint32_t meshObjHandle,
                        int32_t elemIdx,
                        float ageSec,
                        float maxFragmentSize,
                        const chrome::level::Runtime3daMesh* mesh,
                        const float worldMatrix[16]);

    // Auto-registers elements whose material name contains "glass" or .mat surface_id == 4 (GLASS)
    // SRC: ChromeEngine2.c:60430-60495 (FUN_1007b2a0: age=5.0f, maxFrag=60.0f)
    size_t AutoRegisterGlassElements(uint32_t meshObjHandle,
                                     const chrome::level::Runtime3daMesh& mesh,
                                     const std::filesystem::path& dataDir,
                                     const float worldMatrix[16]);

    int32_t GetGlassFromElement(uint32_t meshObjHandle, int32_t elemIdx) const;

    void ShotABullet(int32_t glassId,
                     const float hitPos[3],
                     const float hitDir[3],
                     float velocity,
                     float radius);
    bool ShotABulletToElement(uint32_t meshObjHandle,
                              int32_t elemIdx,
                              const float hitPos[3],
                              const float hitDir[3],
                              float velocity,
                              float radius);

    int32_t CauseAnExplosion(uint32_t meshObjHandle,
                             const float center[3],
                             float velocity,
                             float radius);
    bool CauseAnExplosionToElement(uint32_t meshObjHandle,
                                   int32_t elemIdx,
                                   const float center[3],
                                   float velocity,
                                   float radius);

    void RespawnAll(uint32_t meshObjHandle);
    void RespawnGlassAtElement(uint32_t meshObjHandle, int32_t elemIdx);
    void BreakAllQuietly(uint32_t meshObjHandle);
    void BreakGlassAtElementQuietly(uint32_t meshObjHandle, int32_t elemIdx);

    void RemoveForMeshObject(uint32_t meshObjHandle);

    // Simulates flying shards under gravity and transitions Shattering -> BrokenDone after ageSec
    void Update(float dtSec);

    // Emits shattering glass shards into FX quad list with glass.mat texture and fade-out alpha
    void CollectShardQuads(std::vector<chrome::fx::RuntimeFxQuad>& outQuads) const;

    const RuntimeGlassInstance* FindGlass(int32_t glassId) const;
    size_t GlassCount() const { return instances_.size(); }

    // Serializable per-glass state snapshot (uses 32-bit meshObjHandle; caller maps to/from uniqueId)
    // SRC: ChromeEngine2.c:157464-157750 (FUN_1013fe60, FUN_10140060, FUN_10140470)
    struct RuntimeGlassSaveRecord {
        int32_t glassId = -1;
        int32_t state = 0; // GlassState
        uint32_t meshObjHandle = 0;
        int32_t meshElementIdx = -1;
        float elapsedBrokenSec = 0.0f;
        float ageSec = 5.0f;
        float maxFragmentSize = 60.0f;
        float gravity[3] = {0.0f, -981.0f, 0.0f};
    };

    int32_t NextGlassId() const { return nextGlassId_; }
    void CaptureSaveState(int32_t& outNextGlassId,
                          std::vector<RuntimeGlassSaveRecord>& outRecords) const;
    void RestoreSaveState(int32_t savedNextGlassId,
                          const std::vector<RuntimeGlassSaveRecord>& records);

private:
    struct TriWork {
        float v[3][3];
        float uv[3][2];
    };

    void SubdivideTriangle(const TriWork& tri,
                           float maxFragSize,
                           int depth,
                           std::vector<TriWork>& outTris);
    void BuildShardsFromMesh(RuntimeGlassInstance& inst,
                             const chrome::level::Runtime3daMesh* mesh,
                             const float worldMatrix[16]);
    void ApplyWorldMatrixToShards(RuntimeGlassInstance& inst, const float worldMatrix[16]);
    void RefreshShardsWorldTransform(RuntimeGlassInstance& inst);
    void TriggerBreak(RuntimeGlassInstance& inst,
                      const float impactPos[3],
                      const float impactDir[3],
                      float velocity,
                      float radius,
                      bool isBullet);
    RuntimeGlassInstance* FindGlassMutable(int32_t glassId);
    RuntimeGlassInstance* FindGlassByElementMutable(uint32_t meshObjHandle, int32_t elemIdx);
    float RandRange(float lo, float hi);

    int32_t nextGlassId_ = 1;
    float defaultGravity_[3] = {0.0f, -981.0f, 0.0f};
    std::mt19937 rng_{0x61A55C40u};
    std::vector<RuntimeGlassInstance> instances_;
    GlassElementStateCallback elemStateCb_;
    GlassElementMatrixCallback elemMatrixCb_;
    GlassBreakCallback breakCb_;
};

} // namespace chrome::env
