#pragma once

#include "audio/audio_engine.h"
#include "env/broken_glass_manager.h"
#include "env/grass_system.h"
#include "env/light_manager.h"
#include "env/water_system.h"
#include "fx/fx_manager.h"
#include "fx/fx_registry.h"
#include "jvm/file_chunk.h"
#include "jvm/handle_table.h"
#include "level/heightmap_loader.h"
#include "level/level_map_loader.h"
#include "level/mesh_3da_loader.h"
#include "level/movie_loader.h"
#include "level/skin_loader.h"
#include "nav/path_map.h"
#include "nav/portal_system.h"
#include "nav/terrain_type_map.h"
#include "physics/ode_biped.h"
#include "physics/ode_physics.h"
#include "physics/ode_world.h"
#include "renderer/vulkan_types.h"
#include "scene/collision_world.h"
#include "scene/runtime_camera.h"
#include "script/mission_script.h"
#include "script/script_parser.h"
#include "ui/localized_strings.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct JNIEnv_;

namespace chrome::jvm {

// In-memory 3D view registered by Module.AddView (RE-009 / RE-024)
// SRC: JavaChromeEngine/Module.java:547-715, ChromeEngine2.c:24570-25050
struct RuntimeView {
    int32_t viewId = -1;
    uint32_t cameraId = 0; // GameObject.ThisID of RuntimeCamera
    float x = 0.0f;
    float y = 0.0f;
    float w = 1.0f;
    float h = 1.0f;
    bool active = false;
    bool forceClear = true;
    bool clearColor = true;
    bool clearDepth = true;
    bool renderTerrain = true;
    bool renderTrees = true;
    bool renderGrass = true;
    bool renderWater = true;
    bool renderSky = true;
    bool renderObjects = true;
    int32_t visionEffect = 0;
    bool portalSystemActive = false;
    bool listenerActive = false;
    bool cameraInside = false;      // CLevelView + 0x27 (ChromeEngine2.c:23815-23828)
    bool cameraUnderwater = false;  // CLevelView + 0x2a (ChromeEngine2.c:23833-23846)
    bool outdoorVisible = true;     // CLevelView + 0x58 (ChromeEngine2.c:22055)
};

// Global game timer (x86 counterpart: CGameTimer, DAT_10306d64)
// SRC: ChromeEngine2.c:12905-12990 (FUN_10007bc0), GameObject.java:1779-1807 (RE-025)
struct RuntimeGameTimer {
    uint64_t lastTickMs = 0;
    uint32_t maxUpdateMs = 1000;      // SetMaxTimerUpdate (default 1000 ms, GameObject.java:1788)
    float globalSpeedUp = 1.0f;       // SetGlobalTimerSpeedUp
    float currentTimeSec = 0.0f;      // +0x14
    float absoluteTimeSec = 0.0f;     // continuous wall-clock seconds independent of TimerStop
    float lastDtSec = 0.0f;           // last frame dt for CMovieManager independent of frozen level timer
    uint32_t frameCount = 0;          // +0x18 (DAT_104125a8)
    float timeToCompense = 0.0f;      // +0x1c (GetTimeToCompense)
};

// Per-module level timer (x86 counterpart: CLevelTimer, Module+0xfe8)
// SRC: ChromeEngine2.c:13040-13155 (FUN_10007e00/7e50/7ee0/7f00), Module.java:963-984 (RE-025)
struct RuntimeLevelTimer {
    float currentTimeSec = 0.0f;      // +0x00 (GetTime() for module objects)
    float prevTimeSec = 0.0f;         // +0x04
    float lastGameTimeSec = 0.0f;     // +0x08
    float speedUp = 1.0f;             // +0x0c (TimerSetSpeedUp)
    bool stopped = true;              // +0x10 (initialized from Game.TimersDefaultFrozen)
    bool forceFromGameTimer = false;  // +0x20 (TimerSetForceFromGameTimer)
    std::vector<float> smoothingRing = {0.0f}; // +0x14..+0x18 (TimerSetSmoothing >= 1)
    size_t smoothingIndex = 0;        // +0x1c
};

// Deferred CallOnFrameEnd entry on CGame (x86 counterpart: CGame+0x7d0)
// SRC: ChromeEngine2.c:239974-240120 (FUN_101d0c50/da0/e20, RE-025)
struct RuntimeFrameEndCall {
    uint32_t targetHandle = 0;        // 0 = invalidated by delete()
    std::string methodName;
};

// Registered call method handle from RegisterCallMethod(String) (x86: 12 B in FUN_101d5740)
// SRC: ChromeEngine2.c:243557 (FUN_101d5740), GameObject.java:593-600 (RE-025)
struct RuntimeRegisteredCallMethod {
    uint32_t handleId = 0;
    uint32_t ownerModuleHandle = 0;
    uint32_t targetObjectHandle = 0;
    std::string methodName;
};

// Scheduled timer callback in CTimeHandlerManager on Module (x86: STimeHandlerEntry 0x18 B, Module+0x3a0)
// SRC: ChromeEngine2.c:242850-243720 (FUN_101d4be0/d50, FUN_101d5230, RE-025)
struct RuntimeTimeHandlerEntry {
    float startTime = 0.0f;           // +0x00 (or remainingTime when frozen == true)
    float interval = 0.0f;            // +0x04 (seconds or fMinTime)
    float maxMinusMin = 0.0f;         // +0x08 (fMaxTime - fMinTime for MinMax)
    std::string methodName;           // +0x0c (0-arg void method name)
    uint32_t targetHandle = 0;        // +0x10 (0 = marked for removal after pass)
    bool periodic = false;            // +0x14 (false = CallMethodIn, true = CallMethodEvery)
    bool frozen = false;              // +0x15 (FreezeCallMethods / FreezeCallMethod)
    bool useMinMax = false;           // +0x16 (true = *MinMax)
};

// In-memory global CGame state (x86 counterpart: CGame, size 0xef0 B, DAT_104535b0)
// SRC: ChromeEngine2.c:234664-237565 (CreateGame / FUN_101cce50), JavaChromeEngine/Game.java:1-498
// Lightweight per-frame simulation breakdown (read-only diagnostic telemetry).
// SRC: ChromeEngine2.c:237853-237965 (CGame::Tick), 17635-18030 (CModule::Simulate)
struct RuntimeSimPerfStats {
    double world3dMs = 0.0;
    double onFrameMs = 0.0;
    double physicsMs = 0.0;
    double timeHandlerMs = 0.0;
    double odeMs = 0.0;
    double fxMs = 0.0;
    double postUpdateMs = 0.0;
    double renderCbMs = 0.0;
    double audioMs = 0.0;
    uint32_t controlObjectCount = 0;
    uint32_t activeModuleCount = 0;
    // E11-03: Non-ODE physics throttling & active list telemetry
    // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §4.3.3
    uint32_t physActiveCount = 0;
    uint32_t physStepCount = 0;
};

struct RuntimeGameState {
    uint32_t gameHandle = 0;
    int32_t screenWidth = 1024;
    int32_t screenHeight = 768;
    int32_t screenBpp = 32;
    bool windowed = true;
    bool dedicatedServer = false;
    bool safeMode = false;
    bool lowestDisplayFreq = false;
    bool timersDefaultFrozen = true;
    int32_t screenshotSlices = 1;
    int32_t maxTimerUpdate = 1000;
    float constantGrain = 0.0f;
    float defaultLightColor[3] = {1.0f, 1.0f, 1.0f};
    float lastSimTime = 0.0f;
    float lastRenderTime = 0.0f;
    float lastFrameTime = 0.0f;
    RuntimeSimPerfStats lastSimPerf{};
    // SRC: ChromeEngine2.c:238552-238615, 239974 (RE-025)
    RuntimeGameTimer gameTimer;
    bool resetTimerOnNextTick = false;          // CGame+0x680 (reset timer after LoadModule)
    std::vector<uint32_t> activeModuleHandles;  // CGame+0x5c4..0x5c8 (multiple active modules)
    std::vector<RuntimeFrameEndCall> frameEndCalls; // CGame+0x7d0 (deduplicated end-of-frame calls)
};

// In-memory loading progress tracker (x86 counterpart: CLoadingProgress, DAT_104535e8)
struct RuntimeLoadingProgress {
    uint32_t onCreateCount = 0;
    uint8_t phase = 0;              // 0 = reading .map, 1 = calling OnCreate
    float totalObjects = 0.0f;
    float onCreatePercentage = 0.5f; // set by Game.SetLoadingOnCreatePercentage(float)
    float lastProgress = 0.0f;
};

// Base C++ runtime representation of a Java GameObject
struct RuntimeGameObject {
    virtual ~RuntimeGameObject() = default;

    uint32_t handleId = 0;
    RuntimeHandleType handleType = RuntimeHandleType::GameObject;
    std::string className;
    std::string name;
    void* javaGlobalRef = nullptr;         // jobject global ref (CGameObject+0x10)
    // SRC: ChromeEngine2.c:78274 (FUN_1009ff70, CGameObject+0x14), 91295 (FUN_100c6760), GameObject.java:25-30, 84 (RE-025)
    void* currentStateGlobalRef = nullptr; // jobject global ref to State (CGameObject+0x14)
    std::string currentStateName;          // diagnostic class name of currentStateGlobalRef
    uint32_t ownerModuleHandle = 0;        // owning Module handle (CGameObject+0x5c)
    // SRC: JavaChromeEngine/GameObject.java:889-896, 4281-4284, docs/re/RE-029-save-load-and-quicksave.md §4.3
    int32_t uniqueId = -1;                 // per-object persistent ID (.map object_id or Module.nextObjectId)
    bool createdDuringLoading = false;     // true iff instantiated from .map during LoadModule
    bool callMethodsFrozen = false;        // CGameObject+0x41
    bool deletedInEngine = false;          // GameObject.bDeletedInEngine
    bool onDestroyCalled = false;          // Guard for 2-pass module destruction (FUN_100c6810:91316)
    std::unordered_set<std::string> ignoredHandlers; // GameObject.IgnoreHandler (cleared in StateChanged)

    // Cached JNI handler methodIDs matching CGameObject+0x18 (OnFrame), +0x1c (OnPostUpdate), +0x34 (handler list).
    // SRC: ChromeEngine2.c:78275-78325 (FUN_1009ff70 / FUN_1009ffc0), 78675-78695 (FUN_100a0530), 81255-81275 (FUN_100a4ad0 / FUN_100a4af0)
    struct CachedJniHandler {
        void* objMethodId = nullptr;
        void* stateMethodId = nullptr;
        bool objResolved = false;
        bool stateResolved = false;
    };
    CachedJniHandler cachedOnFrame{};
    CachedJniHandler cachedOnPostUpdate{};
    // SRC: ChromeEngine2.dll:0x1005FE4B (OnPhysicsUpdate (FF)V slot 0x0b),
    //      ChromeEngine2.c:78303-78328 (FUN_1009ffc0), 78675-78695 (FUN_100a0530), 17888/17960/55165 (OnPhysicsUpdate)
    CachedJniHandler cachedOnPhysicsUpdate{};
    std::unordered_map<std::string, CachedJniHandler> cachedHandlers;

    void InvalidateStateHandlerCache() {
        // SRC: ChromeEngine2.c:78275-78283 (FUN_1009ff70 resets per-handler state resolve flag on state change)
        cachedOnFrame.stateMethodId = nullptr;
        cachedOnFrame.stateResolved = false;
        cachedOnPostUpdate.stateMethodId = nullptr;
        cachedOnPostUpdate.stateResolved = false;
        cachedOnPhysicsUpdate.stateMethodId = nullptr;
        cachedOnPhysicsUpdate.stateResolved = false;
        for (auto& kv : cachedHandlers) {
            kv.second.stateMethodId = nullptr;
            kv.second.stateResolved = false;
        }
    }

    bool keyRequested = false;
    bool keyRequestedExclusive = false;    // SRC: GameObject.java:1386-1397, ChromeEngine2.c:10197 (RE-026)
    bool mouseAxisRequested = false;       // SRC: GameObject.java:1403-1430 (RE-026)
    bool mouseButtonRequested = false;
    bool renderSpritesOnly = false;
    // Active on module (x86: CGameObject+0x60; applies to both ControlObject and non-spatial GameObject/Sprite)
    // SRC: ChromeEngine2.c:81841-81859 (FUN_100a53d0), 56386-56400 (FUN_1005a1e0)
    bool activeOnModule = true;
};

// In-memory only (Runtime*), never serialized to disk.
// x86 counterpart: CControlObject from ChromeEngine2.dll, mapped 1:1 via RuntimeHandleTable (jint ThisID).
// SRC: JavaChromeEngine/ControlObject.java:14-1203 (RE-024)
struct RuntimeControlObject : RuntimeGameObject {
    RuntimeControlObject() { handleType = RuntimeHandleType::ControlObject; }

    // Object flags (EFlags: _COLLISION, _BLOCK_MOVE, _BLOCK_TRACE, _ALWAYS_ON_TOP, etc.)
    // SRC: JavaChromeEngine/Enums/EFlags.java:59 (_ALWAYS_ON_TOP = 0x0200),
    //      ChromeEngine2.c:20468 (FUN_1001abe0: bit 0x200 defers object to clean Z-buffer pass)
    static constexpr uint32_t kFlagAlwaysOnTop = 0x0200u;
    static constexpr bool HasAlwaysOnTopFlag(uint32_t objectFlags) noexcept {
        return (objectFlags & kFlagAlwaysOnTop) != 0u;
    }
    // SRC: ChromeEngine2.c:55197 (CControlObject ctor initializes +0x27c = 0x05343029)
    uint32_t flags = 0x05343029u;
    bool gridIndependent = false;

    // Local and world-space transform (RH Y-up, consistent with RE-007/RE-008)
    // SRC: JavaChromeEngine/ControlObject.java:97-336, ChromeEngine2.c:30885-30946 (FUN_10029ff0/FUN_1002a080)
    float localPos[3] = {0.0f, 0.0f, 0.0f};
    float worldPos[3] = {0.0f, 0.0f, 0.0f};
    float localScale[3] = {1.0f, 1.0f, 1.0f}; // SRC: ChromeEngine2.c:55624-55649 (FUN_10059240)
    float scale[3] = {1.0f, 1.0f, 1.0f};
    float basisRight[3] = {1.0f, 0.0f, 0.0f};
    float basisUp[3] = {0.0f, 1.0f, 0.0f};
    float basisForward[3] = {0.0f, 0.0f, 1.0f};
    float localBasisRight[3] = {1.0f, 0.0f, 0.0f};
    float localBasisUp[3] = {0.0f, 1.0f, 0.0f};
    float localBasisForward[3] = {0.0f, 0.0f, 1.0f};
    bool hasLocalBasis = false;

    // Scene hierarchy (RuntimeHandleTable handles, 0 = no parent)
    // SRC: JavaChromeEngine/ControlObject.java:700-748, ChromeEngine2.c:30918-30946 (FUN_1002a080)
    uint32_t parentHandle = 0;
    int32_t attachedToParentElement = -1;
    std::string attachedToElementName;
    std::vector<uint32_t> childHandles;

    // Basic physics and collision state
    // SRC: JavaChromeEngine/ControlObject.java:48-428, 891-921, ChromeEngine2.c:55237, 112850-113375
    int32_t physicsType = 0;
    bool physicsActive = false;
    // SRC: ChromeEngine2.c:55237 (CControlObject ctor initializes +0x228 = 1, _ENV_GROUND)
    int32_t physicsEnv = 1;
    // SRC: ChromeEngine2.c:55232 (FUN_10058910: CControlObject +0x1f0 = 0x42c80000 = 100.0f default mass)
    float mass = 100.0f;
    float speed[3] = {0.0f, 0.0f, 0.0f};
    float destSpeed[3] = {0.0f, 0.0f, 0.0f};
    // SRC: ChromeEngine2.c:55992 (+0x18c walkAccel), 56005 (+0x190..+0x198 walkDestSpeed), 113230 (FUN_100f6c10)
    float walkAccel = 0.0f;
    float walkDestSpeed[3] = {0.0f, 0.0f, 0.0f};
    // SRC: ChromeEngine2.c:112687 (FUN_100f5d00: 0xf149f2ca = -1e+30f maxFallSpeed for _GRAVITYWALK),
    //      112918-112944, 113143 (+0x18..+0x20 fallSpeed), 113375 (0xc47a0000 = -1000.0f for _FALL)
    float fallSpeed[3] = {0.0f, 0.0f, 0.0f};
    float maxFallSpeed[3] = {0.0f, -1e30f, 0.0f};
    // SRC: ChromeEngine2.c:115355-115382 (FUN_100fa760: CPhysicsWalk +0x18: 0=flat, 1=downhill, 2=uphill)
    int32_t walkSlopeState = 0;
    float jumpSpeed[3] = {0.0f, 0.0f, 0.0f};
    float angSpeed = 0.0f;
    float maxAngSpeed = 0.0f;
    float maxClimbAngle = 45.0f;
    float maxAcceleration = 0.0f;
    // Destination & facing state for CPhysicsWalk / AI movement
    // SRC: ChromeEngine2.c:55217-55231 (CControlObject ctor: +0x1c8 destDir, +0x1d4 facingFlag=1, +0x1d5 hasDestPos=0, +0x1d8 destPos, +0x1e4 destRadius=100.0f)
    float destDir[3] = {0.0f, 0.0f, 1.0f};
    bool hasDestDir = false;
    bool facingFlag = true;
    bool hasDestinationPos = false;
    float destinationPos[3] = {0.0f, 0.0f, 0.0f};
    float destinationRadius = 100.0f;
    float physicsLastUpdateTime = 0.0f;
    // Unified 32-bit collision flags (+0x200 in CControlObject):
    // bits 0..3 = CollType, bits 4..7 = CollAction (default 0x10 = SLIDE), bits 8..11 = CollHandler, bits 12..31 = OBJCOL_FLAG_*
    // SRC: ChromeEngine2.c:55198 (FUN_10058910: CControlObject +0x200 = 0x10)
    uint32_t collFlags = 0x10u;
    // Per-pair interaction map state (ControlObject.RegisterInInteractionMap / SetInteraction)
    // SRC: ChromeEngine2.c:56585-56606 (FUN_1005aa70/FUN_1005aa90), 98864-98905 (FUN_100d6290),
    //      214161-214195 (FUN_101a72a0 SetInteractionMap), JavaChromeGame/Levels/Triggers/Barrier.java:33-60
    bool inInteractionMap = false;
    std::unordered_set<uint32_t> noInteractHandles;

    // QA-only in-memory physics diagnostic telemetry for shot_*.txt (never serialized, no effect on simulation)
    // SRC: ChromeEngine2.c:115100-115220 (FUN_100fa760 CPhysicsWalk), 211315-212260 (FUN_101a19b0/FUN_101a1e90)
    uint32_t diagLastHitObjId = 0;
    std::string diagLastHitKind;
    float diagLastHitNormal[3] = {0.0f, 0.0f, 0.0f};
    float diagLastHitPoint[3] = {0.0f, 0.0f, 0.0f};
    float diagLastMoveReqLen = 0.0f;
    float diagLastMoveActualLen = 0.0f;
    int32_t diagLastTriCount = 0;
    int32_t diagLastEllCount = 0;

    // Visibility / LOD helper parameters
    // SRC: ChromeEngine2.c:55254-55256 (CControlObject ctor: +0x28c=0.0075f, +0x290=2000.0f, +0x294=100.0f),
    //      ChromeEngine2.c:57005-57068 (FUN_1005b0e0/FUN_1005b120), JavaChromeEngine/ControlObject.java:1139-1177
    float unImportance = 0.0f;             // CControlObject +0x29c ([0.0f..1.0f], updated per frame in SimulateModule)
    float unImportanceFactor = 0.0075f;    // CControlObject +0x28c (0x3bf5c28f)
    float unImportanceThreshold = 2000.0f; // CControlObject +0x290 (0x44fa0000, cm)
    float objectSize = 100.0f;             // CControlObject +0x294 (0x42c80000, cm)
    // Last main-camera render frame ID where this object passed frustum culling (CControlObject +0x280, FUN_10058c50)
    // SRC: ChromeEngine2.c:55199, 55313-55317 (FUN_10058c50: *(obj+0x280) == *(mod+0x344))
    uint32_t lastVisibleFrameId = 0xFFFFFFFFu;
    // Monotonic world-transform revision incremented whenever world position/basis/scale changes
    // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.2
    uint32_t worldTransformRevision = 0u;
    // Per-object animation & physics throttling timestamps for unImportance (+0x29c)
    // SRC: ChromeEngine2.c:17815 (obj+0x1f4 lastAnimTime), 17875 (obj+0x1f8 lastPhysTime), 52652-52666 (0.5f s)
    float lastAnimUpdateTimeSec = -1.0f;
    float lastPhysUpdateTimeSec = -1.0f;
    bool blobFixedOrientation = false;

    // Non-ODE CPhysicsBullet state (EPhysics._BULLET = 5)
    // SRC: ChromeEngine2.c:115400-115428 (FUN_100fb5c0/FUN_100fb600: int32 +0x18, float +0x1c, bool +0x20)
    int32_t bulletBounces = 0;
    float bulletLifeTime = 0.0f;
    bool bulletActive = false;

    // RE-033: C4WheelPhysics parameters (EPhysics._4WHEEL = 2) & SetUpDownhillAngles sine thresholds
    // SRC: ChromeEngine2.c:94507-94511, 94713, 95434-95594, 56531-56544 (FUN_1005a6d0),
    //      docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md §3.2
    struct RuntimeVehicle4WheelParams {
        float wheelsAngle     = 0.0f;  // +0x10c8 (degrees)
        float frictionWheels  = 8.0f;  // +0x10e8 (0x41000000)
        float frictionWheels2 = 8.0f;  // +0x10ec (0x41000000)
        float frictionCross   = 0.5f;  // +0x10f0 (0x3f000000)
        float springer        = 0.5f;  // +0x10f4 (0x3f000000)
        float absorber        = 0.32f; // +0x10f8 (0x3ea3d70a)
        float maxSwingHalf    = 25.0f; // SetMaxSwing(v) -> v * 0.5f (DLL 0x102a07ac)
    } vehicleParams;

    struct RuntimeSlopeAngleThresholds {
        float uphillStartSin   = -0.70710678f; // +0x218: -sin(deg * 0.017453292f)
        float uphillEndSin     = -0.5f;        // +0x21c
        float downhillStartSin =  0.70710678f; // +0x220: +sin(deg * 0.017453292f)
        float downhillEndSin   =  0.5f;        // +0x224
    } slopeAngles;

    // RE-033: Per-object dynamic PathMap stamp state (ControlObject.UpdatePathMap / PreservePathMap)
    // SRC: JavaChromeEngine/ControlObject.java:545-585, ChromeEngine2.c:57340-57405 (FUN_1005f7e0/FUN_1005f890)
    bool updatingPathMap = false;
    bool preservePathMap = false;
    int32_t stampSize = 1;
    bool pathStampPlaced = false;
    float lastPathStampX = 0.0f;
    float lastPathStampZ = 0.0f;
    int32_t savedPathBitmapW = 0;
    int32_t savedPathBitmapH = 0;
    std::vector<uint8_t> savedPathStampBits;
};

// x64 counterpart of CCamera (type 0x2000, ChromeEngine2.c:65180-65523, Camera.java:1-169, RE-027)
struct RuntimeCamera : RuntimeGameObject {
    RuntimeCamera() { handleType = RuntimeHandleType::Camera; }

    float pos[3]     = {0.0f, 0.0f, 0.0f};
    float right[3]   = {1.0f, 0.0f, 0.0f};
    float up[3]      = {0.0f, 1.0f, 0.0f};
    float forward[3] = {0.0f, 0.0f, 1.0f};
    float fovDeg     = 75.0f;      // SRC: ChromeEngine2.c:65196 (1.3089969 rad = 75.0 deg)
    float baseFovDeg = 75.0f;
    float farZoom    = 1.0f;       // SRC: Camera.java:53 (SetFarZoom)
    float clipNear   = 5.0f;
    float clipFar    = 40000.0f;
    int32_t attachedViewId = -1;
};

// Animated track camera (SRC: JavaChromeEngine/TrackCamera.java:1-45, RE-027)
struct RuntimeTrackCamera : RuntimeCamera {
    RuntimeTrackCamera() { handleType = RuntimeHandleType::TrackCamera; }

    bool playing = false;
    bool reverse = false;
    float fps = 30.0f;
    float currentFrame = 0.0f;
    float playFromFrame = 0.0f;
    float playToFrame = 0.0f;
    float totalFrames = 0.0f;
    int32_t splineTrackIndex = -1;
};

// Group / portal object (SRC: JavaChromeEngine/GroupObject.java:1-48, ChromeEngine2.c:58941, RE-027)
struct RuntimeGroupObject : RuntimeControlObject {
    RuntimeGroupObject() { handleType = RuntimeHandleType::GroupObject; }

    bool isPortal = false;
};

// Parsed animation sequence entry from !Seq / !Seq3da / !SeqEmpty (.scr)
// SRC: code.pak (MeshObject.class), RE-014/RE-015/RE-027
struct RuntimeMeshAnimSeqEntry {
    int32_t seqId = -1;
    std::string name;
    std::string groupName;
    std::string external3daPath;
    int32_t firstFrame = 0;
    int32_t lastFrame = 0;
    float fps = 30.0f;
    float morphTime = 0.1f;
    bool blocked = false;
};

// Per-element layered animation channel (e.g. Bip01 Spine upper-body shooting over Bip01 lower-body)
// SRC: ChromeEngine2.c:31098-31126 (FUN_1002a420), 61754-61925 (FUN_1007df00/FUN_1007e2d0)
struct RuntimeMeshAnimChannel {
    int32_t elementIndex = 0;
    int32_t activeSeqId = -1;
    int32_t prevSeqId = -1;
    float currentFrame = 0.0f;
    float morphFromFrame = 0.0f;
    float morphAlpha = 1.0f;
    float morphTime = 0.0f;
    float freqScale = 1.0f;
    bool playing = false;
    bool looping = true;
    bool hasManualFrame = false; // SetFrame(frame, elem) override without active sequence (MeshObject.java:411)
    bool movieBlocked = false;   // elem+0x106 == 0 (FUN_1007dd10/FUN_1007de20/FUN_1007ebd0; reset to false in FUN_101b9b40)
    int32_t loopsRemaining = 0; // <0 = infinite, >0 = remaining loops (FUN_1007df00 +0x120)
};

// Per-MeshObject animation playback state
// Per-element procedural rotation state (RotateElementWithAnim / BoneRotate / SetElementAnimType)
// SRC: ChromeEngine2.c:31008-31045 (FUN_1002a1d0 CElement+0x104), 62263-62407 (FUN_1007f300, FUN_1007f4e0), 62409-62442 (FUN_1007f6d0/710)
struct RuntimeElementProceduralAnim {
    uint8_t animType = 2;             // +0x104 (default 2 per FUN_1002a1d0:31024)
    float rotBlendT = 1.0f;           // +0x178 (+0x74 in CElementAnimState; 0..1)
    float rotBlendSpeed = 10.0f;      // TODO(RE): verify exact rotBlendT step rate in CModelObject::Update
    float qTarget[4] = {0.0f, 0.0f, 0.0f, 1.0f}; // +0x17c..+0x188 (x, y, z, w)
    float qPrev[4]   = {0.0f, 0.0f, 0.0f, 1.0f}; // +0x18c..+0x198 (x, y, z, w)
    bool hasProceduralRot = false;
};

// SRC: code.pak (MeshObject.class, EAnimType), ChromeEngine2.c:31098 (FUN_1002a420), 31245-31268 (FUN_1002a6b0), 61611-61925 (FUN_1007dbd0/FUN_1007df00/FUN_1007e2d0), RE-011/RE-014/RE-015/RE-027/RE-037
struct RuntimeMeshAnimState {
    std::string animScriptPath;
    int32_t activeSeqId = -1;
    int32_t primaryElementIndex = 0; // elemIdx encoded in primary animId (FUN_1007dbd0 / FUN_1007f210)
    std::string activeSeqName;
    float currentFrame = 0.0f;
    float freqScale = 1.0f;
    float morphTime = 0.0f;
    int32_t prevSeqId = -1;
    float morphFromFrame = 0.0f;
    float morphAlpha = 1.0f;
    bool playing = false;
    bool looping = true;
    bool hasManualFrame = false; // SetFrame(frame, 0/-1) override (MeshObject.java:411)
    int32_t loopsRemaining = 0;
    uint8_t animType = 2; // EAnimType::_SEQUENCE (SRC: code.pak EAnimType)
    std::vector<RuntimeMeshAnimSeqEntry> sequences;
    std::unordered_map<int32_t, std::string> userSeqIdToName;
    std::unordered_map<int32_t, RuntimeMeshAnimChannel> elementChannels;
    // Per-element parent-relative local matrix overrides (FromUpForwardPosElement, FromUpForwardPosElementWorld, RotateElement)
    // SRC: ChromeEngine2.c:30865-30916 (FUN_10029fb0, FUN_10029ff0)
    std::unordered_map<int32_t, std::array<float, 16>> elementLocalOverrides;
    // Per-element procedural rotation / animType state (RE-037)
    // SRC: ChromeEngine2.c:62263-62442 (FUN_1007f300, FUN_1007f4e0, FUN_1007f6d0, FUN_1007f710)
    std::unordered_map<int32_t, RuntimeElementProceduralAnim> proceduralAnims;
    uint32_t animRevision = 0;

    bool HasAnyProceduralRotation() const {
        for (const auto& [idx, pa] : proceduralAnims) {
            (void)idx;
            if (pa.hasProceduralRot) return true;
        }
        return false;
    }
};

// 3D mesh object with .3da geometry, .skn skin, skeleton animation & attached sounds
// SRC: code.pak (MeshObject.class), ChromeEngine2.c:63844-63940, RE-027
struct RuntimeMeshObject : RuntimeGroupObject {
    RuntimeMeshObject() { handleType = RuntimeHandleType::MeshObject; }

    std::string meshPath;
    std::string skinName;
    uint32_t meshAssetId = 0;
    uint32_t renderInstanceId = 0;
    uint32_t collisionInstanceId = 0;

    bool renderingEnabled = true;
    bool lightingEnabled = true;
    // Static .map MeshObject instantiated in JVM (ChromeEngine2.c:22706 param_2=0) but rendered via static lightmapped batch
    bool isStaticMapMesh = false;
    bool facingObserver = false;
    bool meshCullSizeEnable = true;
    float lodCoeff = 1.0f;
    float lodMeshSize = 0.0f;
    float visRangeNear = 0.0f;
    float visRangeFar = 0.0f;
    float meshColor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    // SRC: ChromeEngine2.c:63426-63427 (FUN_10080d80: CMeshObject+0x580 colorEnabled, +0x581 alphaEnabled)
    bool colorEnabled = false;
    bool alphaEnabled = false;
    float ambientColor[3] = {1.0f, 1.0f, 1.0f};
    // SRC: JavaChromeEngine/MeshObject.java:223-235 (ellipsoid[0]=fRadius, [1]=fHeight=2*halfHeight, [2]=fYPos)
    float ellipsoid[3] = {35.0f, 185.0f, 92.5f};
    float customExtentsMin[3] = {0.0f, 0.0f, 0.0f};
    float customExtentsMax[3] = {0.0f, 0.0f, 0.0f};
    bool hasCustomExtents = false;
    // SRC: ChromeEngine2.c:60417 (FUN_1007b1e0: param_1[0x19b] = 1 at +0x66C),
    //      Original/ChromeEngine2.dll:0x1007A8CF, JavaChromeEngine/Enums/ECollTraceFlags.java:5-6 (_COARSE_BOX = 1)
    int32_t traceCollType = 1;

    std::vector<bool> hiddenElements;
    std::vector<bool> elementCollisionEnabled;
    std::vector<std::string> elementSkins;
    std::vector<int32_t> materialCulling;
    std::unordered_map<std::string, std::string> materialOverrides;
    // RE-037: Per-element material overrides (ReplaceOriginalMaterialOnElement / ReplaceMaterialOnElement)
    // SRC: ChromeEngine2.c:31811-31886 (FUN_1002b4b0 param_3 element filter)
    std::unordered_map<int32_t, std::unordered_map<std::string, std::string>> elementMaterialOverrides;
    uint32_t materialOverrideRevision = 0;
    // RE-037: Per-instance mutable element local bounding boxes (MoveElementBoxSide)
    // SRC: ChromeEngine2.c:63008-63033 (FUN_100802d0: elem+0x1cc box[6])
    std::vector<std::array<float, 6>> elementLocalBoxes;
    std::vector<chrome::level::RuntimeSkinDefinition> loadedSkins;
    RuntimeMeshAnimState anim;
    // Direct pose matrices evaluated by CMovieTrackObject::SetFrame (FUN_101b9cf0:225442 -> FUN_1002a6b0)
    // while EFlags._NO_ANIMATION_REFRESH (0x0002) is held by CMovieTrackObject::Activate (FUN_101b99e0:225133)
    // SRC: ChromeEngine2.c:225133, 225442, Original/ChromeEngine2.dll:0x1007E4CC
    bool hasMovieElementWorldMats = false;
    uint32_t moviePoseRevision = 0;
    std::vector<std::array<float, 16>> movieElementWorldMats;
    std::vector<uint32_t> attachedSoundHandles;

    // RE-033: Per-element world matrix override from ODE_MeshElementSynchronizeWithBody (FUN_100d98a0)
    // SRC: ChromeEngine2.c:101398-101465 (meshElem+0x54, flag 0x35=9, frame stamp, dirty=0)
    struct RuntimeMeshElementOverride {
        float worldMat[16] = {
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f
        };
        uint8_t overrideFlag = 9u;
        uint32_t frameStamp = 0u;
        bool dirty = false;
    };
    std::unordered_map<int32_t, RuntimeMeshElementOverride> elementWorldOverrides;

    // Per-frame cache of evaluated object-space element matrices (invalidated on anim state change)
    // SRC: ChromeEngine2.c:30918-30946 (FUN_1002a080 evaluates hierarchy once per animation frame)
    mutable uint32_t cachedElemMatsAssetId = 0;
    mutable uint32_t cachedElemMatsAnimRev = 0xFFFFFFFFu;
    mutable int32_t cachedElemMatsSeqId = -2;
    mutable float cachedElemMatsFrame = -1.0f;
    mutable float cachedElemMatsMorphAlpha = -1.0f;
    mutable std::vector<std::array<float, 16>> cachedElemObjMats;
    mutable std::vector<uint8_t> cachedElemObjMatValid;

    // RE-033: 11-bone ragdoll controller (CODEBiped, MeshObject.ODEBipedPhysicsCreate)
    // SRC: JavaChromeEngine/MeshObject.java:556,669,1800, ChromeEngine2.c:199274-199540
    std::unique_ptr<chrome::physics::RuntimeOdeBiped> odeBiped;
    float odeBipedMass = 80.0f;
    bool odeBipedRequested = false;
};

// Dynamic light object (SRC: JavaChromeEngine/LightObject.java:1-168, ChromeEngine2.c:59412-59420, 284643-284656)
struct RuntimeLightObject : RuntimeControlObject {
    RuntimeLightObject() { handleType = RuntimeHandleType::LightObject; }

    float color[3] = {1.0f, 1.0f, 1.0f}; // SRC: ChromeEngine2.c:284647-284650 (+0x1F4..+0x200)
    float minDistance = 0.0f;            // SRC: ChromeEngine2.c:284651 (+0x20C)
    float maxDistance = 1.0f;            // SRC: ChromeEngine2.c:284654 (+0x210 = 1.0f, scaled by object scale)
    float attenuationAtMax = 0.1f;       // SRC: ChromeEngine2.c:284655 (+0x214 = 0.1f)
    int32_t lightType = 1;               // SRC: ChromeEngine2.c:284656 (+0x204 = 1 Omni), 59419 (FUN_10216280)
    bool dynLightEnabled = true;         // SRC: ChromeEngine2.c:59466 (FUN_100796e0 enables on module attach)
};

// Active audio voice handle (2D PlayWave or 3D AttachSound)
// SRC: ChromeEngine2.c:63844-63940, code.pak (GameObject/ControlObject/MeshObject, RE-027)
struct RuntimeSoundInstance {
    uint32_t handleId = 0;
    uint32_t ownerObjectHandle = 0;
    // SRC: Original/ChromeEngine2.dll:0x100bddbb-0x100bddd8 (CStreamingSound+0x1c = ownerModule)
    uint32_t ownerModuleHandle = 0;
    int32_t ownerElementId = -1;
    int32_t audioEngineVoiceId = 0;
    bool isWaveStream = false;
    std::string soundName;
    float minDist = 2000.0f;
    float maxDist = 10000.0f;
    float volume = 1.0f;
    float freqScale = 1.0f;
    bool paused = false;
    // SRC: ChromeEngine2.c:57666 (FUN_10060150 +0x11), 233604 (FUN_101c7b60 +0x20)
    bool mutedByModule = false;
    bool loop = false;
};

// Parsed .phn phoneme interval for cutscene lip-sync (CMKSoundTrack::Preprocess -> FUN_101acc20)
// SRC: ChromeEngine2.c:217871-218105 (FUN_101acc20/FUN_101acea0), 219189-219345 (FUN_101aed70),
//      Data/Meshes/Ai/Pointer.scr:24-31, Data/Meshes/Logan/logan.scr:24-31
struct RuntimeMoviePhonemeEntry {
    int32_t startSample = 0;
    int32_t endSample = 0;
    char diafon = 'a';
};

// Cutscene playback state on Module (x86: CMovieManager, ChromeEngine2.c:227450-228760, RE-027)
struct RuntimeMovieState {
    bool playing = false;
    bool paused = false;
    bool freezeGame = false;
    bool enableSkip = true;
    bool noStop = false;
    bool levelViewsDisabled = false;
    int32_t movieViewId = -1;
    std::string activeMovieName;
    float startTimeSec = 0.0f;
    float currentTimeSec = 0.0f;
    float lastEvaluatedTimeSec = -1.0f;
    float durationSec = 0.0f;
    int32_t activeSubtitleId = -1;
    float activeSubtitleEndSec = -1.0f;
    std::vector<int32_t> activeWaveIds;
    std::unordered_map<std::string, std::vector<RuntimeMoviePhonemeEntry>> phonemeCache;
    std::unordered_map<uint32_t, char> activeLipDiafonByObject;
    // Per-track saved CControlObject flags (+0x460, mask 0x401946) and physicsActive (+0x464)
    // SRC: ChromeEngine2.c:225115-225210 (FUN_101b99e0 CMovieTrackObject::Activate / FUN_101b9b40 Deactivate)
    struct RuntimeMovieActivatedTrack {
        uint32_t trackIndex = 0;         // index into RuntimeMovie::object_tracks
        uint32_t objectHandle = 0;
        uint32_t savedFlags = 0;         // +0x460: obj->flags & 0x401946u
        bool savedPhysicsActive = false; // +0x464: obj->physicsActive
        bool hadAnimOrSound = false;     // (0 < anim_keys.size()) || (0 < sound_keys.size())
    };
    std::vector<RuntimeMovieActivatedTrack> activatedTracks;
    // Per-object-track pre-movie flags (+0x460/+0x484) and physicsActive (+0x464/+0x488)
    // persisted across SaveMovieState/LoadMovieState/UpdateMovieState
    // SRC: ChromeEngine2.c:225915-225932 (FUN_101bb170 CMovieTrackObject::SaveState / FUN_101bb1d0 UpdateState)
    struct RuntimeMovieSavedObjectTrack {
        uint32_t trackIndex = 0;
        uint32_t savedFlags = 0;
        bool savedPhysicsActive = false;
    };
    std::vector<RuntimeMovieSavedObjectTrack> savedObjectTracks;
    // Per-track trigger state persisted across SaveMovieState/LoadMovieState (+0x464 bool, +0x460 int32)
    // SRC: ChromeEngine2.c:225915-225925 (FUN_101bb170), 227788-227980 (FUN_101be830/FUN_101bea40)
    struct RuntimeMovieTrackTriggerState {
        bool triggered = false;
        int32_t lastIndex = -1;
    };
    std::vector<RuntimeMovieTrackTriggerState> trackTriggerStates;
};

// 2D texture loaded by Sprite.AddTexture / AddMask (1-based handle >= 1; 0 = invalid)
// SRC: JavaChromeEngine/Menu/Sprite.java:120-139, MenuNew/UITexture.java:5,64 (RE-026)
struct RuntimeSpriteTextureEntry {
    int32_t texId = 0;           // 1-based (>= 1; 0 = invalid)
    std::string rawPath;
    std::string resolvedPath;
    uint32_t width = 0;
    uint32_t height = 0;
    bool clamp = true;
    bool filter = false;
    int32_t quality = 0;
    uint32_t gpuTexHandle = 0;        // RuntimeVulkanRenderer texture handle
    uint32_t gpuMaterialBinding = 0;  // RuntimeVulkanRenderer material binding
};

// Bitmap font registered by GameObject.LoadFont -> Data/panel/*.dat
// SRC: ChromeEngine2.c:121110-121350 (FUN_10109260), GameObject.java:2995-3029 (RE-026)
struct RuntimeLoadedFont {
    std::string fontId;
    std::string ttfName;
    std::string resolvedDatPath;
    int32_t height = 14;
    int32_t style = 0;
    uint32_t fontHeight = 14;
    uint32_t texWidth = 0;
    uint32_t texHeight = 0;
    struct Glyph {
        float u1 = 0.0f, v1 = 0.0f, u2 = 0.0f, v2 = 0.0f;
        float width = 0.0f;
        float origU1 = 0.0f, origU2 = 0.0f;
        int32_t mapL = 0;
        int32_t mapR = 0;
    };
    std::array<Glyph, 256> glyphs{};
    // Global CFontMgr refcount (+0x2578): duplicate LoadFont increments and preserves font/GPU texture;
    // ReleaseFont decrements and frees only when refCount < 1.
    // SRC: ChromeEngine2.c:119476-119480 (FUN_10107940), 119975-119991 (FUN_10107f10)
    int32_t refCount = 1;
    uint32_t gpuTexHandle = 0;
    uint32_t gpuMaterialBinding = 0;
    bool loaded = false;
};

// Runtime counterpart of CSprite (x86: 0x184 B, FUN_100fe3d0)
// SRC: ChromeEngine2.c:117655-118540, JavaChromeEngine/Menu/Sprite.java:1-550 (RE-026)
struct RuntimeSprite : RuntimeGameObject {
    RuntimeSprite() { handleType = RuntimeHandleType::Sprite; }

    // Hierarchy (RuntimeHandleTable::Sprite handles, 0 = no parent)
    uint32_t parentHandle = 0;           // CSprite+0x94
    std::vector<uint32_t> children;      // CSprite+0x90

    // Screen-space geometry (pixels in virtual GetScreenWidth x GetScreenHeight space)
    float pos[3] = {0.0f, 0.0f, 0.0f};   // CSprite+0x78 (absolute; SetPos propagates delta to children)
    float size[3] = {0.0f, 0.0f, 0.0f};  // CSprite+0x84
    float rotationDeg = 0.0f;            // CSprite+0x74 (Sprite.java:53 — degrees around Z)

    // Visibility and input routing flags
    // SRC: ChromeEngine2.c:117448 (FUN_100fe3d0: CSprite+0x98 = 0), 117780 (FUN_100fea00: if +0x98 == 0 return)
    bool visible = false;                // CSprite+0x98 (default hidden until Show())
    bool callOnFrameWhileHidden = false; // Sprite.java:37
    bool alwaysOnTop = false;            // CSprite+0x9a
    bool frameMode = false;              // CSprite+0x9b (9-slice)
    bool processMouse = false;           // CSprite+0xcc
    bool processCapturedMouseMove = false; // CSprite+0xcd
    bool processKb = false;              // CSprite+0xce
    bool processJoy = false;             // CSprite+0xcf

    // Main texture, 9-slice frame, background and mask
    std::vector<RuntimeSpriteTextureEntry> textures;
    int32_t nextTexId = 1;               // 1-based! (UITexture.java:5,64)
    int32_t activeTextureId = 0;         // CSprite+0x9c (0 = SetNoTexture)
    float texRect[4] = {0.0f, 0.0f, 1.0f, 1.0f}; // left, top, right, bottom
    int32_t frameCornerW = 0;            // CSprite+0xc4
    int32_t frameCornerH = 0;            // CSprite+0xc8
    int32_t activeMaskId = 0;            // CSprite+0xa0
    float maskRect[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    float maskPos[2] = {0.0f, 0.0f};
    float maskRotRad = 0.0f;
    float maskScale[2] = {1.0f, 1.0f};
    uint32_t maskedMaterialBinding = 0;  // TMU0=activeTexture + TMU1=activeMask (ChromeEngine2.c:118024)
    std::string backgroundPath;
    float backgroundAlpha = 1.0f;
    int32_t backgroundWidth = 0;
    int32_t backgroundHeight = 0;
    uint32_t backgroundMaterialBinding = 0;

    // Material and blending mode
    float alpha = 1.0f;                  // CSprite+0xf0
    int32_t blendingMode = 0x6300;       // EBlendingModes.S_BLEND_MIX (0x0300 | 0x6000, EBlendingModes.java:24)
    std::string spriteMaterial;          // e.g. "data/materials/sprites/sprite_blend_add.mat"
    std::string backgroundMaterial;
    std::string textMaterial;

    // Text and font state (CFontText, CSprite+0xd0)
    std::string fontId;
    float fontScale = 1.0f;
    float fontCharsShiftV = 0.0f;
    std::string text;
    float textPos[2] = {0.0f, 0.0f};
    int32_t textPosFlags = 0x11;         // ESpriteText.TOP_LEFT (0x01 | 0x10, ESpriteText.java:1-29)
    float textColor[4] = {1.0f, 1.0f, 1.0f, 1.0f}; // CSprite+0xe0
};

// Per-module sprite manager state (x86 counterpart: CSpriteManager, Module+0xe4)
// SRC: ChromeEngine2.c:120583-120960 (FUN_101088b0..10108e00) (RE-026)
struct RuntimeSpriteManagerState {
    std::vector<uint32_t> rootSprites;        // +0x24 (render order, last = on top)
    uint32_t capturedSpriteHandle = 0;        // +0x3c
    float mouseX = 512.0f;                    // +0x2c (clamped [1.0f, screenW])
    float mouseY = 384.0f;                    // +0x30 (clamped [1.0f, screenH])
    uint32_t mouseButtonsFlags = 0;           // +0x34 (bit 1 << btn)
    float mouseSensitivity = 1.0f;            // +0x38
    bool inInputLoop = false;                 // +0x40
    bool showSprites = true;                  // +0x98
    bool spriteClearScreen = false;           // +0x99
    float spriteClearColor[3] = {0.0f, 0.0f, 0.0f}; // +0x9c..+0xa4
    std::vector<uint32_t> pendingMoveTop;     // +0x18
    struct DeferredOp {
        uint32_t spriteHandle = 0;
        uint32_t newParentHandle = 0;         // 0 = root
        bool isRemove = false;
    };
    std::vector<DeferredOp> pendingOps;       // +0x0c
};

// 2D XZ spatial grid for ellipsoid-vs-ellipsoid collision candidates (CObjectContainer::QueryAabb)
// SRC: ChromeEngine2.c:14757-14870 (FUN_10009f20), 15050-15155 (FUN_1000a610), 211413 (query mask 0x21)
struct EllipsoidGridEntry {
    uint32_t objectId = 0;
    float cx = 0.0f;
    float cy = 0.0f;
    float cz = 0.0f;
    float radius = 35.0f;
    float halfH = 92.5f;
    int32_t cellX0 = 0;
    int32_t cellX1 = -1;
    int32_t cellZ0 = 0;
    int32_t cellZ1 = -1;
    bool inLarge = false;
};

struct RuntimeEllipsoidSpatialGrid {
    static constexpr float kCellSize = 1000.0f; // 10 m (consistent with RuntimeCollisionWorld::cell_size)
    float minX = 0.0f;
    float minZ = 0.0f;
    int32_t gridW = 0;
    int32_t gridH = 0;
    uint32_t queryStamp = 0;
    std::vector<EllipsoidGridEntry> entries;
    std::vector<uint32_t> entryQueryStamp; // O(1) dedup per query (CControlObject+0x258 in FUN_1000a610)
    std::vector<std::vector<uint32_t>> cells;
    std::vector<uint32_t> largeEntries;
    std::unordered_map<uint32_t, uint32_t> objectIdToEntryIndex;
    bool valid = false;

    void Clear();
    void Rebuild(const std::vector<EllipsoidGridEntry>& activeEllipsoids);
    void UpdatePosition(uint32_t objectId, float newCx, float newCy, float newCz);
    void QueryAabb(float minX_, float minY_, float minZ_,
                   float maxX_, float maxY_, float maxZ_,
                   std::vector<uint32_t>& outIndices);
};

struct RuntimeModule : RuntimeGameObject {
    RuntimeModule() { handleType = RuntimeHandleType::Module; }

    std::string mapPath;
    std::string comment;
    std::filesystem::path resolvedMapPath;
    std::filesystem::path lmapsZipPath;
    std::filesystem::path texturesDirPath;
    bool hasLmapsZip = false;
    bool hasTexturesDir = false;

    bool active = false;
    // SRC: ChromeEngine2.c:13040-13155 (CLevelTimer, Module+0xfe8), 242850-243720 (CTimeHandlerManager, Module+0x3a0) (RE-025)
    RuntimeLevelTimer timer;
    std::vector<RuntimeTimeHandlerEntry> timeHandlers;
    std::vector<RuntimeTimeHandlerEntry> disabledTimeHandlers;
    std::vector<std::unique_ptr<RuntimeRegisteredCallMethod>> registeredCallMethods;
    bool renderFlag = true;
    bool showSprites = true;
    bool renderAfterSprites = false;
    bool inputsEnabled = true;
    bool simulateAllObjects = false;
    bool indoorLighting = false;
    bool odeEnabled = false;
    bool odeRenderEnabled = false;
    float phUpdateGranularity = 0.05f;
    float physicsLastUpdateTime = 0.0f;
    float gridBounds[3] = {0.0f, 0.0f, 0.0f};
    float gridExtents[8] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    float extents[3] = {0.0f, 0.0f, 0.0f};
    float backgroundColor[3] = {0.0f, 0.0f, 0.0f};
    // SRC: ChromeEngine2.c:16438 (0x40a00000 = 5.0f default mesh cull size in 640px reference)
    float meshCullSize = 5.0f;
    std::string visionClass;
    float fogColor[3] = {0.5f, 0.5f, 0.5f};
    float fogNear = 100.0f;
    float fogFar = 2000.0f;
    int32_t fogType = 0;
    float fogDensity = 0.0f;
    float skyColor[3] = {0.5f, 0.7f, 1.0f};
    // Non-zero default sun direction required by Module.SkySetProperShadowDir()
    // SRC: JavaChromeEngine/Module.java:334-391 (RE-024)
    float skySunDir[3] = {0.0f, -1.0f, 0.0f};
    float skySunShadowDir[3] = {0.0f, -1.0f, 0.0f};
    float skySunOpaque = 1.0f;
    float skySunColor[3] = {1.0f, 1.0f, 1.0f};
    bool skySunEnabled = true;
    bool skyBlinding = false;
    std::string skySunFXName;
    std::string skyBlindFXName;
    float waterLevel = 0.0f;
    float levelUnImportanceFactor = 1.0f;
    float grassVisibilityRange = 0.0f;
    // SRC: ChromeEngine2.c:44789-44790, 45177-45178 (CTrees default visNear=15000.0f, visFar=22000.0f)
    float treesVisibilityRange = 22000.0f;
    float treesVisibilityBlendRange = 15000.0f;
    // RE-037: Objects visibility range (SetObjectsVisibilityRange / GetObjectsVisibilityRangeBlend/Fade)
    // SRC: ChromeEngine2.c:60416-60417 (0x461c4000 = 10000.0f), 63326-63335 (FUN_100807c0)
    float objectsVisRangeBlend = 10000.0f;
    float objectsVisRangeFade = 10000.0f;
    // RE-037: Set when Module::AddTree appends new tree instances at runtime (FUN_10042de0 / FUN_10042fa0)
    bool treesDirty = false;
    float blobsVisibilityRangeFactor = 1.0f;
    float terrainZoomFactor = 1.0f;
    // SRC: ChromeEngine2.c:35025 (FUN_10031490 CTerrain ctor: *(this + 0x4180) = 1)
    bool terrainHorizonEnabled = true;
    // E11-03: GeoMipMap terrain height error parameter & recalc flag (Module::Terrain_RecalcErrors)
    // SRC: ChromeEngine2.c:35026 (FUN_10031490 CTerrain ctor: *(this+0x1c) = 0x41000000 = 8.0f),
    //      32765-32870 (FUN_1002c910), 34957-34964 (FUN_10030e40 JNI registration), 36162
    float terrainHeightErrorParam = 8.0f;
    bool terrainErrorsDirty = false;
    // E11-03: 2D XZ spatial grid for ellipsoid-vs-ellipsoid collision (CObjectContainer FUN_1000a610)
    // SRC: ChromeEngine2.c:15050-15155, 211413
    RuntimeEllipsoidSpatialGrid ellipsoidGrid;
    int32_t nextObjectId = 1;
    int32_t nextViewId = 1;
    uint32_t activeCameraHandle = 0;
    std::vector<RuntimeView> views;
    RuntimeSpriteManagerState spriteMgr;
    std::vector<uint32_t> spriteIds;
    std::vector<uint32_t> childObjectIds;
    std::vector<uint32_t> controlObjectIds;
    // E11-03B: Compact list of non-static MeshObject handles (avoids scanning ~1350 non-mesh/static objects per frame)
    // SRC: docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.3
    std::vector<uint32_t> dynamicMeshObjectIds;
    // E11-03B: Live (non-frozen) CODEBiped ragdoll handles (0..3 active vs scanning all controlObjectIds)
    // SRC: ChromeEngine2.c:100334-100340 (FUN_100d7f50), 200776-200885 (FUN_1018f4f0/f720), docs/re/E11-03B-combat-cpu-fx-ode-skinning.md §3.2
    std::vector<uint32_t> activeOdeBipedHandles;
    // Main-camera render frame counter (CModule +0x344, compared against CControlObject +0x280 in FUN_10058c50)
    // SRC: ChromeEngine2.c:16434, 20917, 21144, 55313-55317 (FUN_10058c50)
    uint32_t currentRenderFrameId = 0u;
    // Virtual movie-owned objects from chunk 0x167A inside 0x0020 (CMovieManager+0x370, e.g. Emiterek01..10).
    // Kept separate from childObjectIds/controlObjectIds so SaveGame/GetObjectsFromClass match original 1:1.
    // SRC: ChromeEngine2.c:227189-227193 (FUN_101bd940), 225546-225595 (FUN_101ba390 CMovieTrackObject::FindObject)
    std::vector<uint32_t> movieVirtualObjectIds;
    // Deferred OnCreate/OnPostCreate queue during LoadModule (x86: Module+0xb34, CGame+0x790)
    // SRC: ChromeEngine2.c:18567-18640 (FUN_1000f420), 77965 (FUN_1009fa30)
    std::vector<uint32_t> pendingCreateIds;
    std::unordered_map<int32_t, uint32_t> mapObjectIdToHandle;
    std::unique_ptr<chrome::level::RuntimeLevelMap> levelMap;

    // RE-027: Terrain sampler, 3D collision world, terrain type map & CMovieManager state
    // SRC: docs/re/RE-027-jvm-world-3d-camera-collision-audio-movies.md
    chrome::level::RuntimeHeightMap heightMap;
    chrome::scene::RuntimeTerrainSampler terrainSampler;
    chrome::scene::RuntimeCollisionWorld collisionWorld;
    std::vector<int32_t> terrainTypeGrid;
    int32_t terrainTypeGridW = 0;
    int32_t terrainTypeGridH = 0;
    RuntimeMovieState movieState;
    chrome::level::RuntimeMoviePlayer moviePlayer;
    // RE-030: Native ODE Physics World (x86: CODEPhysicsManager)
    // SRC: docs/re/RE-030-ode-physics-engine.md, ChromeEngine2.c:107175-107430
    std::unique_ptr<chrome::physics::RuntimeOdeWorld> odeWorld;
    // RE-031: Native FX & Particle Manager (x86: CFXManager / CFXRainManager / CFXTerrainTraceManager)
    // SRC: docs/re/RE-031-fx-and-particles.md, ChromeEngine2.c:172750-173680
    std::unique_ptr<chrome::fx::RuntimeFxManager> fxManager;
    // RE-032: Environment Subsystems (CLightManager, CGrass, CWater, CFXBrokenGlassManager)
    // SRC: docs/re/RE-032-environment-lights-water-grass-glass-decals.md
    chrome::env::RuntimeLightManager lightManager;
    chrome::env::RuntimeGrassSystem grassSystem;
    chrome::env::RuntimeWaterSystem waterSystem;
    chrome::env::RuntimeBrokenGlassManager brokenGlassManager;
    // RE-033: Navigation PathMap (.pfm), TerrainTypeMap (*_tt.png) & Visibility Portals (0x003A/0x1644/0x1645)
    // SRC: docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md
    chrome::nav::RuntimePathMap pathMap;
    chrome::nav::RuntimeTerrainTypeMap terrainTypeMap;
    chrome::nav::RuntimePortalSystem portalSystem;
    // CLevel + 0x102c: last environment dispatched to Module.OnCameraEnvironmentChange (0=air, 1=indoor, 2=underwater)
    // SRC: ChromeEngine2.c:17708-17745
    int32_t lastCameraEnvironment = 0;
    size_t staticMapMeshCount = 0;
    size_t dynamicMapObjectCount = 0;
};

struct RuntimeParseTree;

struct RuntimeParseNode {
    uint32_t handleId = 0;
    const chrome::script::RuntimeScriptNode* scriptNode = nullptr;
    RuntimeParseNode* firstChild = nullptr;
    RuntimeParseNode* nextSibling = nullptr;
    std::shared_ptr<RuntimeParseTree> ownerTree;
};

struct RuntimeParseTree {
    std::vector<chrome::script::RuntimeScriptNode> roots;
    std::vector<std::unique_ptr<RuntimeParseNode>> nodes;
};

struct JniBridgeCallbacks {
    std::function<void(int32_t width, int32_t height, int32_t bpp, bool windowed)> onSetScreenParams;
    std::function<void(const std::string& gameName)> onSetGameName;
    std::function<void()> onGoDedicatedServer;
    std::function<bool()> onIsGameInEditor;
    std::function<void()> onForceRender;
    std::function<void()> onExitGame;
    std::function<bool(int32_t dikCode)> onGetKeyState;
    std::function<void(const std::string& level, const std::string& msg)> onJavaLog;
    std::function<void(const RuntimeModule& mod)> onModuleLoaded;
    std::function<void(uint32_t moduleHandle)> onModuleDestroyed;
    std::function<void(uint32_t moduleHandle, bool active)> onModuleActiveChanged;
    std::function<void(bool spritesOnly)> onRenderSpritesOnlyChanged;
    // SRC: ChromeEngine2.c:241597-241657, JavaChromeEngine/Game.java:132-135 (Game::TakeScreenshot)
    std::function<void(const std::string& customFileName)> onTakeScreenshot;
};

struct JniBridgeConfig {
    std::filesystem::path gameDir;
    bool invokeLevelLifecycleCallbacks = true; // OnCreate / OnPostCreate during LoadModule
    bool instantiateLevelObjects = false;      // Full 789+ object Java instantiation (iterated in M8)
};

class RuntimeJniBridge {
public:
    RuntimeJniBridge() = default;
    ~RuntimeJniBridge();

    RuntimeJniBridge(const RuntimeJniBridge&) = delete;
    RuntimeJniBridge& operator=(const RuntimeJniBridge&) = delete;

    bool Initialize(JNIEnv_* env,
                    const JniBridgeConfig& config,
                    const JniBridgeCallbacks& callbacks,
                    std::string& outError);
    void Shutdown();

    bool IsInitialized() const { return env_ != nullptr && registered_; }
    chrome::script::RuntimeMissionScript& MissionScript() { return missionScript_; }
    const chrome::script::RuntimeMissionScript& MissionScript() const { return missionScript_; }

    // Resolves a game-relative path (e.g. "Data/Levels/Level00/Level00.map") against gameDir.
    std::filesystem::path ResolveGamePath(const std::string& relativePath) const;

    // Loads localized strings used by ParseKeyword.GetSParamLocalized(int).
    bool LoadLocalizedStrings(const std::filesystem::path& scrPath, std::string& outError);

    // Creates a Java GameObject (or subclass), binds a 32-bit RuntimeHandleTable ID to ThisID.
    // SRC: JavaChromeEngine/GameObject.java:867-896, docs/re/RE-029-save-load-and-quicksave.md §4.3
    uint32_t CreateJavaObject(const std::string& className,
                              bool callOnCreate,
                              uint32_t callerHandle,
                              std::string& outError,
                              int32_t explicitUniqueId = -1,
                              bool createdDuringLoading = false);

    // Initializes an object created via CreateObjectNoInit() (calls OnCreate/OnPostCreate).
    // SRC: ChromeEngine2.c:77947-77974 (FUN_1009fa30), JavaChromeEngine/GameObject.java:861-901
    void InitJavaObject(uint32_t handle);

    // Destroys a C++ RuntimeGameObject, frees its RuntimeHandleTable slot and Java GlobalRef.
    // SRC: JavaChromeEngine/GameObject.java, Module.java:820, 1085 (RE-024)
    bool DestroyJavaObject(uint32_t handle);

    // Transfers targetHandle's owning module to sourceHandle's module (this.AcquireObjectModule(sAcquiredObject)).
    // SRC: JavaChromeEngine/GameObject.java:903-906, ChromeEngine2.c:77886-77898 (FUN_1009f990), 55284-55307 (FUN_10058bb0)
    void AcquireObjectModule(uint32_t sourceHandle, uint32_t targetHandle);

    // Invokes Game lifecycle callbacks (CGame::FUN_101cce50 / FUN_101d0f90).
    // SRC: ChromeEngine2.c:237458 (OnPreInitialize), 237559 (OnInitialize), 237987 (OnWindowActivate)
    bool InvokeGamePreInitialize(uint32_t gameHandle, const std::vector<std::string>& args);
    bool InvokeGameInitialize(uint32_t gameHandle);
    bool InvokeGameOnFrame(uint32_t gameHandle);
    bool InvokeGameOnWindowActivate(uint32_t gameHandle, bool active);

    // Core JVM main loop (CGame::Tick -> Simulate -> Render, CModule::Simulate, timers & queues)
    // SRC: ChromeEngine2.c:237853-237965 (FUN_101cd6b0), 238552-238615 (FUN_101cef60), 238664-239085 (FUN_101cf1c0) (RE-025)
    void TickGame(float dtSeconds);
    void SimulateGame(float dtSeconds);
    void RenderGame();
    void SimulateModule(RuntimeModule& mod);
    // SRC: ChromeEngine2.c:17883-17888 (CModule::Simulate physics sub-step), 112389-115410 (_FLY/_GRAVITYWALK/_WALK/_FALL)
    void UpdateControlObjectPhysics(RuntimeModule& mod, float dtSec, float simTime = -1.0f);
    void StepControlObjectPhysics(RuntimeModule& mod, RuntimeControlObject& co, float dtSec, float simTime);
    // Contact summary for OBJCOL_HANDLER_* dispatch (SRC: ChromeEngine2.c:211114-211310 FUN_101a1380)
    struct EllipsoidCollisionHit {
        bool hasHit = false;
        uint32_t objectId = 0;
        float point[3] = {0.0f, 0.0f, 0.0f};
        float normal[3] = {0.0f, 1.0f, 0.0f};
        float ellNormal[3] = {0.0f, 1.0f, 0.0f};
        float moveVec[3] = {0.0f, 0.0f, 0.0f};
    };

    // SRC: ChromeEngine2.c:211315-213030 (FUN_101a19b0/FUN_101a1e90/FUN_101a4130 swept ellipsoid-vs-triangle/terrain/ellipsoid)
    bool MoveControlObjectByEllipsoid(RuntimeControlObject& co,
                                      const float delta[3],
                                      bool applyPosition,
                                      bool* outHitGround = nullptr,
                                      float* outActualDelta = nullptr,
                                      EllipsoidCollisionHit* outHit = nullptr,
                                      bool isGravityStep = false,
                                      bool isPure = false,
                                      bool ignoreParents = false);
    // SRC: ChromeEngine2.c:211114-211310 (FUN_101a1380: 0x100 OnCollision, 0x200 OnCollisionObject, 0x300 OnCollisionFullInfo, 0x400 OnCollisionFullInfoMove)
    void DispatchControlObjectCollisionHandler(RuntimeControlObject& co, const EllipsoidCollisionHit& hit, bool notifyOther = false);
    void TickGameTimer(float dtSeconds);
    float TickLevelTimer(RuntimeLevelTimer& timer) const;
    void ResetLevelTimer(RuntimeLevelTimer& timer) const;

    // State system & state-aware handler dispatch
    // SRC: GameObject.java:78, 84, 183-294, ChromeEngine2.c:78274 (FUN_1009ff70), 78298 (FUN_1009ffc0), 78675 (FUN_100a0530) (RE-025)
    bool SetObjectStateNew(uint32_t objectHandle, const std::string& stateName);
    void OnObjectStateChanged(uint32_t objectHandle, void* stateJObj);
    void IgnoreObjectHandler(uint32_t objectHandle, const std::string& handlerName);
    bool InvokeHandler(uint32_t objectHandle, const char* methodName);

    // CallOnFrameEnd & CTimeHandlerManager API (RegisterCallMethod / CallMethod* / Freeze / Disable)
    // SRC: ChromeEngine2.c:239974-240120, 242850-243720, GameObject.java:593-761 (RE-025)
    uint32_t RegisterCallMethod(uint32_t objectHandle, const std::string& methodName);
    void QueueFrameEndCall(uint32_t objectHandle, const std::string& methodName);
    void QueueFrameEndCallById(uint32_t objectHandle, uint32_t funcHandle);
    size_t FlushFrameEndCalls();
    void ScheduleTimeHandler(uint32_t objectHandle,
                             const std::string& methodName,
                             float intervalOrMin,
                             float maxTime,
                             float delayTime,
                             bool periodic,
                             bool useMinMax);
    void ScheduleTimeHandlerById(uint32_t objectHandle,
                                 uint32_t funcHandle,
                                 float intervalOrMin,
                                 float maxTime,
                                 float delayTime,
                                 bool periodic,
                                 bool useMinMax);
    void DisableCallMethod(uint32_t objectHandle, const std::string& methodName);
    void DisableCallMethodById(uint32_t objectHandle, uint32_t funcHandle);
    void DisableCallMethods(uint32_t objectHandle);
    void EnableCallMethods(uint32_t objectHandle);
    void FreezeCallMethods(uint32_t objectHandle);
    void UnfreezeCallMethods(uint32_t objectHandle);
    void FreezeCallMethodById(uint32_t objectHandle, uint32_t funcHandle);
    void UnfreezeCallMethodById(uint32_t objectHandle, uint32_t funcHandle);
    size_t UpdateTimeHandlers(RuntimeModule& mod, float simTime);
    void RemoveObjectFromQueues(uint32_t objectHandle);
    void SetAllActiveTimersStopped(bool stopped);
    void SetGlobalTimerSpeedUp(float speedUp);
    float GetObjectTime(uint32_t objectHandle) const;
    float GetAbsoluteTime() const { return gameState_.gameTimer.absoluteTimeSec; }

    // Loads a .map level into a RuntimeModule + Java Module object (CGame::LoadModule / FUN_101d05d0).
    uint32_t LoadModuleFromMap(const std::string& mapRelativePath,
                               uint32_t callerHandle,
                               std::string& outError);

    // Executes the 4-stage Module/Objects OnCreate -> OnPostCreate sequence (x86: FUN_1000f420).
    // SRC: ChromeEngine2.c:18567-18640 (FUN_1000f420)
    void RunModuleCreateSequence(RuntimeModule& mod,
                                 uint32_t callerHandle,
                                 float readWeight);

    void ClearDeferredCallsForModule(uint32_t moduleHandle);

    float GetElapsedTime() const { return gameState_.gameTimer.currentTimeSec; }

    // Diagnostic helpers for Happy Path & CLI verification
    RuntimeHandleTable& HandleTable() { return handles_; }
    const RuntimeHandleTable& HandleTable() const { return handles_; }

    RuntimeGameObject* FindObject(uint32_t handle) const;
    RuntimeControlObject* FindControlObject(uint32_t handle) const;
    RuntimeCamera* FindCamera(uint32_t handle) const;
    RuntimeTrackCamera* FindTrackCamera(uint32_t handle) const;
    RuntimeGroupObject* FindGroupObject(uint32_t handle) const;
    RuntimeMeshObject* FindMeshObject(uint32_t handle) const;
    RuntimeLightObject* FindLightObject(uint32_t handle) const;
    RuntimeSoundInstance* FindSoundInstance(uint32_t handle) const;
    RuntimeModule* FindModule(uint32_t handle) const;
    RuntimeSprite* FindSprite(uint32_t handle) const;
    RuntimeParseNode* FindParseNode(uint32_t handle) const;
    RuntimeRegisteredCallMethod* FindRegisteredCallMethod(uint32_t handle) const;
    RuntimeModule* ResolveOwnerModule(const RuntimeGameObject* obj) const;
    // Synchronizes ControlObject activeOnModule & EFlags (_COLLISION=1, _BLOCK_TRACE=8, _BLOCK_MOVE=32) to RuntimeCollisionWorld
    // SRC: ChromeEngine2.c:14655, 19301, 56386-56400 (FUN_1005a1e0), 57411-57424 (FUN_1005fa10/FUN_1005fa50)
    void SyncControlObjectCollision(RuntimeControlObject& co);
    // Checks whether a ControlObject is reached by CLevel::Render via CControlObjectGrid or an active ancestor's RenderTree
    // SRC: ChromeEngine2.c:20452-20469 (FUN_1001abe0), 55321-55333 (FUN_10058c70), 81415-81436 (FUN_100a4db0)
    bool IsControlObjectActiveForRender(const RuntimeControlObject& co) const;
    // Computes world-space AABB matching CControlObject::GetWorldAABB (vtable+0xD8 local extents transformed by world matrix)
    // SRC: ChromeEngine2.dll:0x100585B0-0x100587CF (CControlObject::GetWorldAABB), 0x10081380-0x10081412 (CMeshObject::GetMeshExtents)
    bool ComputeControlObjectWorldAabb(const RuntimeControlObject& co, float outMin[3], float outMax[3]) const;
    bool ComputeMeshElementWorldMatrix(const RuntimeMeshObject& mo, int32_t elemId, float outWorldMat[16]);
    void RefreshControlObjectWorldTransform(RuntimeControlObject& co);
    bool ActivateMeshOdeBiped(RuntimeMeshObject& mo);
    void DeactivateMeshOdeBiped(RuntimeMeshObject& mo);
    void UpdateMeshOdeBipeds(RuntimeModule& mod);
    void UpdateControlObjectWorldTransform(RuntimeControlObject& co, bool syncToOde = true);
    void SetControlObjectWorldTransform(RuntimeControlObject& co,
                                        const float worldRight[3],
                                        const float worldUp[3],
                                        const float worldForward[3],
                                        const float worldScale[3],
                                        const float worldPos[3],
                                        bool syncToOde = true);
    // SRC: ChromeEngine2.c:98974-98987 (FUN_100d6450 vtable+0x80 AttachTo(1), vtable+0x84 DetachFromParent(1))
    void AttachControlObjectKeepWorldPos(RuntimeControlObject& parent, RuntimeControlObject& child, bool syncToOde = true);
    void DetachControlObjectKeepWorldPos(RuntimeControlObject& child, bool syncToOde = true);
    void SyncMeshElementAttachedChildren(RuntimeMeshObject& mo);
    // SRC: ChromeEngine2.c:88670-88975 (FUN_100bc160/FUN_100bc370/FUN_100bc590), JavaChromeEngine/GameObject.java:1512-1529
    std::vector<uint32_t> CollectObjectsByClass(const std::string& className,
                                                bool includeSubclasses,
                                                uint32_t filterModuleHandle) const;

    // RE-027: 3D mesh cache, Collision JNI helper, Movie/World3D tick & Audio settings
    // SRC: docs/re/RE-027-jvm-world-3d-camera-collision-audio-movies.md
    uint32_t LoadOrGetCached3da(const std::string& rawPath, std::string& outError);
    const chrome::level::Runtime3daMesh* GetCached3da(uint32_t meshAssetId) const;
    bool LoadMeshAnimSeqFile(RuntimeMeshObject& mo, const std::string& scrPath);
    bool ApplyMeshSkin(RuntimeMeshObject& mo, const std::string& skinName, bool leavePrevious = false);
    // Plays an animation sequence on a specific skeleton/mesh element by name (FUN_1007dbd0 + FUN_1007df00)
    // SRC: ChromeEngine2.c:61609-61627 (FUN_1007dbd0), 61754-61925 (FUN_1007df00), 219104-219155 (FUN_101ae860)
    int32_t PlayMeshAnimByNames(RuntimeMeshObject& mo,
                                const std::string& elemName,
                                const std::string& seqName,
                                int32_t loops,
                                float fpsOverride = 0.0f,
                                float morphTimeOverride = -1.0f);
    // Resolves element index for a movie animation key via FUN_1007f210 ("" -> Bip01 on biped / 0 otherwise)
    // SRC: ChromeEngine2.c:61609-61627 (FUN_1007dbd0), 62164-62185 (FUN_1007f210)
    int32_t ResolveMeshAnimElementIndexByName(const RuntimeMeshObject& mo, const std::string& elemName) const;
    // Evaluates a cutscene 0x0028 animation key deterministically at elapsedSec (FUN_1007dd10 -> FUN_1002a5a0)
    // SRC: ChromeEngine2.c:61686-61722 (FUN_1007dd10), 31173-31201 (FUN_1002a5a0)
    bool ApplyMeshMovieAnimAtTime(RuntimeMeshObject& mo,
                                  const std::string& elemName,
                                  const std::string& seqName,
                                  int32_t repeats,
                                  float fps,
                                  float startFrame,
                                  float elapsedSec);
    // Evaluates inter-key cutscene morphing between two 0x0028 keys on the same element (FUN_1007de20 -> FUN_1002a620)
    // SRC: ChromeEngine2.c:61726-61750 (FUN_1007de20), 31205-31235 (FUN_1002a620)
    bool ApplyMeshMovieAnimMorph(RuntimeMeshObject& mo,
                                 const std::string& elemName,
                                 const std::string& prevSeqName,
                                 int32_t prevRepeats,
                                 float prevFps,
                                 float prevStartFrame,
                                 float prevDurationSec,
                                 const std::string& nextSeqName,
                                 float morphAlpha,
                                 float nextStartFrame);
    void RefreshMeshMovieElementMatrices(RuntimeMeshObject& mo);
    void ClearMeshMovieAnimState(RuntimeMeshObject& mo, bool clearPrimaryManualFrame);
    void SetControlObjectPhysicsActiveInternal(RuntimeControlObject& co, bool active);
    // SRC: ChromeEngine2.c:60371-60395 (FUN_1007b170: CMeshObject::OnInit loads MeshName before OnCreate)
    bool SyncAndLoadMeshFromJavaField(RuntimeMeshObject& mo);
    // SRC: ChromeEngine2.c:60371-60395 (FUN_1007b170 -> FUN_1007b390 LoadMesh registers collision geometry on module)
    void RegisterMeshCollisionInstance(RuntimeMeshObject& mo);
    // SRC: ChromeEngine2.c:60428-60501 (FUN_1007b2a0 called from CMeshObject::LoadMesh FUN_1007b390)
    void RegisterMeshBrokenGlass(RuntimeMeshObject& mo);
    void InvokeMeshAnimEndCallback(uint32_t objHandle, int32_t seqId);
    void* CreateJavaCollision(const float normal[3],
                              float distance,
                              uint32_t obstacleHandle,
                              int32_t obstacleElement,
                              int32_t material,
                              int32_t materialFlags) const;
    bool WriteJavaCollision(void* collObj,
                            const float normal[3],
                            float distance,
                            uint32_t obstacleHandle,
                            int32_t obstacleElement,
                            int32_t material,
                            int32_t materialFlags) const;
    bool InvokeCameraViewCallback(uint32_t camHandle, const char* methodName, int32_t viewId);
    bool InvokeModuleMovieCallback(uint32_t modHandle, const char* methodName);
    bool InvokeModuleSubtitleCallback(uint32_t modHandle, const std::string& subId, int32_t id, bool show);
    bool InvokeModuleLevelViewsCallback(uint32_t modHandle, bool activated);
    // RE-032: C++ -> Java callbacks for underwater environment change and glass break
    // SRC: JavaChromeEngine/Module.java:438 (OnCameraEnvironmentChange), MeshObject.java:1695 (OnGlassBreak)
    bool InvokeModuleCameraEnvironmentChange(uint32_t modHandle, int32_t envType);
    bool InvokeMeshOnGlassBreak(uint32_t meshObjHandle, int32_t elemIdx, bool isBullet, const float hitPos[3]);
    void SetupModuleEnvCallbacks(RuntimeModule& mod);
    bool UpdateModulePreFrameWorld3D(RuntimeModule& mod, float dtSec);
    void UpdateModuleWorld3D(RuntimeModule& mod, float dtSec);

    // Sound instance registry (RuntimeHandleType::SoundInstance)
    uint32_t RegisterSoundInstance(std::unique_ptr<RuntimeSoundInstance> inst);
    bool DestroySoundInstance(uint32_t soundHandle);
    void DetachAllSoundsForObject(uint32_t ownerHandle);
    // SRC: ChromeEngine2.c:17237-17264, 17339-17341 (FUN_1000d3f0/d520), 17034 (FUN_101c7be0),
    //      57656-57699 (FUN_10060150/1a0), 233596-233660 (FUN_101c7b60/ba0/be0)
    void MuteAllSoundsForModule(uint32_t moduleHandle);
    void UnMuteAllSoundsForModule(uint32_t moduleHandle);
    void StopAllWavesForModule(uint32_t moduleHandle);
    void DeleteAllSounds();

    // RE-029: Binary FileChunk registry (RuntimeHandleType::FileChunk, FileChunk.nCPPID)
    // SRC: ChromeEngine2.c:75550-75856, docs/re/RE-029-save-load-and-quicksave.md §3.3, §4.1-4.2
    uint32_t RegisterFileChunk(std::unique_ptr<RuntimeFileChunk> chunk);
    RuntimeFileChunk* FindFileChunk(uint32_t handle) const;
    bool DestroyFileChunk(uint32_t handle);
    RuntimeFileChunk* FindFileChunkFromJava(void* fileChunkObj) const;
    void* CreateJavaFileChunk(uint32_t handleId) const;
    bool WriteFileChunkCppIdToJava(void* fileChunkObj, uint32_t handleId) const;

    // RE-030: Native ODE Physics Manager & ControlObject.ODE_* bridge
    // SRC: docs/re/RE-030-ode-physics-engine.md, ChromeEngine2.c:107175-107430
    chrome::physics::RuntimeOdeWorld* EnsureModuleOdeWorld(RuntimeModule& mod);
    void SetupControlObjectOdePhysics(RuntimeControlObject& co, int32_t newPhysicsType);
    void CleanupControlObjectOdePhysics(RuntimeControlObject& co);
    void SyncControlObjectToOde(RuntimeControlObject& co);
    void DispatchOdeCollisionCallback(const chrome::physics::RuntimeOdeCollisionEvent& ev);
    void ApplyOdeObjectSync(const chrome::physics::RuntimeOdeObjectSync& sync);
    bool RegisterControlObjectOdeNatives(void* controlObjectClass, std::string& outError);

    // Global audio & collision flags (RE-027)
    // SRC: ChromeEngine2.c:235300-235318 (FUN_101ca140: channels=8, mixFreq=0x5622=22050, API=3 DS3D, ExtraSounds01=0),
    //      229967-229968 (FUN_101c1950: +0x20=2000.0f, +0x24=10000.0f)
    int32_t audioApi_ = 3;
    int32_t audioMixFreq_ = 22050;
    int32_t audioChannels_ = 8;
    bool audioUseEax_ = false;
    bool audioExtraSounds01_ = false;
    int32_t appliedAudioApi_ = 3;
    int32_t appliedAudioMixFreq_ = 22050;
    int32_t appliedAudioChannels_ = 8;
    bool appliedAudioUseEax_ = false;
    // SRC: ChromeEngine2.c:235586-235613 (FUN_101ca670/6a0/6d0: slider scale 0..10)
    int32_t audioFxVolume_ = 10;
    int32_t audioWaveVolume_ = 10;
    int32_t audioCdVolume_ = 7;
    float defaultSoundMinDist_ = 2000.0f;
    float defaultSoundMaxDist_ = 10000.0f;
    bool terrainBlocksMove_ = true;
    bool objectsBlockMove_ = true;
    bool treesBlockMove_ = true;

    void* GetJavaObjectRef(uint32_t handle) const;

    const RuntimeGameState& GameState() const { return gameState_; }
    RuntimeGameState& MutableGameState() { return gameState_; }
    const std::vector<std::string>& LifecycleTrace() const { return lifecycleTrace_; }
    void ClearLifecycleTrace() { lifecycleTrace_.clear(); }
    bool IsLoadingModule() const { return isLoadingModule_; }
    uint32_t LoadingModuleHandle() const { return loadingModuleHandle_; }
    // SRC: ChromeEngine2.c:239604, 239779-239782 (CGame+0x790 isLoadingModule cleared before FUN_1000f420;
    //      CGame+0x688 loadingModuleHandle stays set during FUN_1000f420 for object/module resolution)
    void SetLoadingModuleContext(bool loading, uint32_t moduleHandle = 0) {
        isLoadingModule_ = loading;
        loadingModuleHandle_ = moduleHandle;
    }

    const RuntimeLoadingProgress& LoadingProgress() const { return loadingProgress_; }
    const std::vector<float>& LoadingProgressHistory() const { return loadingProgressHistory_; }
    const std::vector<std::string>& JavaLogs() const { return javaLogs_; }
    const std::vector<std::string>& UnhandledJavaExceptions() const { return unhandledExceptions_; }

    bool IsExitRequested() const { return exitRequested_; }
    bool IsRenderSpritesOnly() const { return renderSpritesOnly_; }
    float DefaultNearClip() const { return defaultNearClip_; }
    float DefaultFarClip() const { return defaultFarClip_; }
    uint32_t ActiveModuleHandle() const {
        return gameState_.activeModuleHandles.empty() ? 0u : gameState_.activeModuleHandles.back();
    }
    const std::vector<uint32_t>& ActiveModuleHandles() const { return gameState_.activeModuleHandles; }
    const std::unordered_map<uint32_t, std::unique_ptr<RuntimeGameObject>>& OwnedObjects() const {
        return ownedObjects_;
    }
    size_t ForceRenderCount() const { return forceRenderCount_; }
    size_t DeferredCallCount() const { return gameState_.frameEndCalls.size(); }

    // Checks default value of GameObject.bNewSetState on a newly created Java object (RE-009 TODO #1).
    bool QueryDefaultNewSetStateFlag(bool& outValue, std::string& outError);

    // Singleton access used by JNI static trampoline functions
    static RuntimeJniBridge* ActiveInstance();

    // Internal hooks invoked by JNI trampolines (public for anonymous-namespace glue)
    void HandleJavaLog(const char* level, const std::string& msg);
    void RecordException(const char* context);
    void InvokeOnLoadingProgress(uint32_t callerHandle, float progress);
    bool ActivateModule(uint32_t moduleHandle);
    bool DeactivateModule(uint32_t moduleHandle);
    uint32_t CreateParseTreeFromScript(const std::string& scriptPath,
                                       const std::string& defPath);
    bool DestroyParseTree(uint32_t rootNodeHandle);
    std::string LocalizeString(const std::string& input) const;
    std::string GetLocalizedText(const std::string& key) const;

    JniBridgeCallbacks& Callbacks() { return callbacks_; }
    RuntimeLoadingProgress& MutableLoadingProgress() { return loadingProgress_; }
    void SetExitRequested(bool v) { exitRequested_ = v; }
    void SetRenderSpritesOnly(bool v) { renderSpritesOnly_ = v; }
    void SetDefaultClipping(float nearClip, float farClip) {
        defaultNearClip_ = nearClip;
        defaultFarClip_ = farClip;
    }
    void IncrementForceRenderCount() { ++forceRenderCount_; }

    uint32_t ReadThisIdFromJava(void* jobj) const;
    bool WriteThisIdToJava(void* jobj, uint32_t handle) const;
    bool WriteDeletedInEngineToJava(void* jobj, bool deleted) const;
    uint32_t ReadParseNodeIdFromJava(void* jobj) const;
    void* CreateJavaParseKeyword(uint32_t nodeHandle) const;
    bool ReadJavaVector(void* vecObj, float outVec[3]) const;
    bool WriteJavaVector(void* vecObj, const float inVec[3]) const;
    void* CreateJavaVector(float x, float y, float z) const;
    void* ControlObjectClassRef() const { return controlObjectClassRef_; }
    void* GameObjectClassRef() const { return gameObjectClassRef_; }
    const std::vector<std::string>& RegisteredClasses() const { return registeredClasses_; }

    void SetAudioEngine(chrome::audio::RuntimeAudioEngine* audioEngine);
    chrome::audio::RuntimeAudioEngine* AudioEngine() const { return audioEngine_; }

    // ------------------------------------------------------------------------
    // RE-026: 2D UI (CSprite / CSpriteManager / UIWindow), Fonts & Input API
    // SRC: docs/re/RE-026-jvm-ui-sprites-input-menu.md
    // ------------------------------------------------------------------------
    bool LoadFont(const std::string& fontId,
                  const std::string& ttfName,
                  int32_t height,
                  int32_t style,
                  const std::string& charsSet,
                  bool isDynamic);
    void ReleaseFont(const std::string& fontId);
    void ReleaseFontTexture(const std::string& fontId);
    void ReleaseFontsTextures();
    void ForceFontCharacterWidth(const std::string& fontId, int32_t ch, int32_t width);
    void ChangeFontCharMapping(const std::string& fontId, uint16_t ch, bool isLeft, int32_t deltaPx);
    const RuntimeLoadedFont* FindLoadedFont(const std::string& fontId) const;
    RuntimeLoadedFont* FindLoadedFontMutable(const std::string& fontId);

    void AddTexturePath(const std::string& path);
    void RemoveTexturePath(const std::string& path);
    std::filesystem::path ResolveTexturePath(const std::string& rawPath) const;
    int32_t AddSpriteTexture(RuntimeSprite& spr,
                             const std::string& rawPath,
                             bool clamp,
                             bool filter,
                             int32_t quality);
    // SRC: ChromeEngine2.c:118798-118824 (FUN_10100540 global TextureManager &DAT_104bb0a0),
    //      JavaChromeEngine/MenuNew/UICursor.java:141,162 (UICursor.AddTexture -> m_cCursorPoint.SetTexture)
    const RuntimeSpriteTextureEntry* ResolveSpriteTexture(const RuntimeSprite& spr, int32_t texId) const;
    RuntimeSpriteTextureEntry* ResolveSpriteTextureMutable(RuntimeSprite& spr, int32_t texId);
    void ReleaseGlobalSpriteTexture(int32_t texId);

    void AttachSpriteToModule(uint32_t moduleHandle, uint32_t spriteHandle);
    void DetachSpriteFromModule(uint32_t moduleHandle, uint32_t spriteHandle);
    void AddSpriteChild(uint32_t parentHandle, uint32_t childHandle);
    void DetachSpriteFromParent(uint32_t spriteHandle);
    void SetSpritePos(uint32_t spriteHandle, float x, float y, float z);
    void SetSpriteRelativePos(uint32_t spriteHandle, float rx, float ry, float rz);
    void MoveSpriteTop(uint32_t spriteHandle);
    bool IsSpriteActuallyVisible(uint32_t spriteHandle) const;
    void FlushSpriteManagerPendingOps(RuntimeModule& mod);
    void RemoveSpriteFromTrees(uint32_t spriteHandle);

    void MeasureSpriteText(const RuntimeSprite& spr,
                           const std::string& text,
                           float& outWidth,
                           float& outHeight) const;
    std::vector<int32_t> ComputeSpriteTextBreakings(const RuntimeSprite& spr,
                                                    const std::string& text,
                                                    float maxLineWidth) const;
    std::vector<std::string> SplitSpriteTextLines(const RuntimeSprite& spr,
                                                  const std::string& text) const;

    // Two-track Input Routing (CInput -> GameObject + CSpriteManager -> Sprite)
    // SRC: ChromeEngine2.c:10837-10912, 120583-120820, 118306-118540 (RE-026)
    void DispatchInputKey(int32_t dikCode, bool pressed, uint16_t asciiChar = 0);
    void DispatchInputMouseMove(float absX,
                                float absY,
                                int32_t deltaX = 0,
                                int32_t deltaY = 0,
                                bool relativeMode = false);
    void DispatchInputMouseButton(int32_t buttonIndex, bool pressed);
    void DispatchInputMouseWheel(int32_t delta);
    // Horizontal virtual-coordinate shift from centered 4:3 rect to swapchain edge on widescreen
    // SRC: JavaChromeEngine/MenuNew/UIWindow.java:322-358, 634-650 (HitTest)
    void SetUiHorizontalEdgeShift(float shiftVirt) { uiHorizontalEdgeShift_ = (shiftVirt > 0.0f) ? shiftVirt : 0.0f; }
    float UiHorizontalEdgeShift() const { return uiHorizontalEdgeShift_; }
    // SRC: ChromeEngine2.c:9654-9662 (FUN_100029d0 mouse axis listeners)
    bool HasMouseAxisListeners() const;
    void BreakInputProcessing() { breakInputProcessing_ = true; }
    void ClearInputState();
    // SRC: ChromeEngine2.c:10014-10029 (FUN_10003c50 CInput+0xd4), 75866-75990 (FUN_1009cac0/FUN_1009cda0 CInput+0xc0)
    uint32_t ExclusiveKeyOwnerHandle() const { return exclusiveKeyOwnerHandle_; }
    void SetExclusiveKeyOwnerHandle(uint32_t handle) { exclusiveKeyOwnerHandle_ = handle; }
    const std::vector<uint32_t>& KeyRequestOrder() const { return keyRequestOrder_; }
    std::vector<uint32_t>& MutableKeyRequestOrder() { return keyRequestOrder_; }
    bool GetKeyStateInternal(int32_t code) const;
    void SetCursorPosInternal(float x, float y);
    void SetControllerMouseSensitivity(int32_t sensitivity);
    int32_t GetControllerMouseSensitivity() const { return controllerMouseSensitivity_; }
    float GetControllerMouseSensitivityModifier() const {
        // SRC: ChromeEngine2.c:242348-242370 (FUN_101d4040/FUN_101d4080/FUN_101d4090: [1..10] -> v * 0.1f + 0.5f)
        const int32_t clamped = (controllerMouseSensitivity_ < 1) ? 1 : (controllerMouseSensitivity_ > 10 ? 10 : controllerMouseSensitivity_);
        return static_cast<float>(clamped) * 0.1f + 0.5f;
    }

    // UIWindow state-aware callback dispatch
    // SRC: JavaChromeEngine/MenuNew/UIWindow.java:1450-1488 (RE-026)
    bool InvokeUIWindowCallback(uint32_t windowHandle,
                                const char* methodName,
                                const char* fallbackMethodName,
                                const char* signature,
                                const char* fallbackSignature,
                                void* argObj,
                                bool hasIntArg,
                                int32_t intArg);

    // Collects visible CSprite hierarchy of a module into VulkanHudQuad list
    // SRC: ChromeEngine2.c:120871-120892 (FUN_10108d90), 117771-118290 (FUN_100fea00) (RE-026),
    //      ChromeEngine2.c:238890-238975 (FUN_101cf1c0 CGame::Render: pass 0 vs pass 1 renderAfterSprites) (RE-039C)
    void CollectModuleSpritesToHudQuads(const RuntimeModule& mod,
                                        std::vector<chrome::renderer::VulkanHudQuad>& outQuads) const;
    void CollectActiveModulesSpritesToHudQuads(std::vector<chrome::renderer::VulkanHudQuad>& outQuads) const;
    void CollectActiveModulesSpritesToHudQuads(std::vector<chrome::renderer::VulkanHudQuad>& outQuads,
                                               bool renderAfterSprites) const;

    // RE-028: Video/Controller settings state & Sprite AVI playback (1616/1616 JNI coverage)
    // SRC: ChromeEngine2.c:244821 (FUN_101d6ba0), JavaChromeEngine/Menu/Sprite.java:427-432 (RE-028)
    struct SpriteAviState {
        std::shared_ptr<void> player; // chrome::video::RuntimeVideoPlayer
        std::vector<uint8_t> rgbaFrame;
        uint32_t width = 0;
        uint32_t height = 0;
        int32_t displayMode = 0;
        uint64_t frameGen = 0;
        bool playing = false;
    };
    bool PlaySpriteAvi(uint32_t spriteHandle, const std::string& aviPath, int32_t mode);
    void StopSpriteAvi(uint32_t spriteHandle);
    void UpdateSpriteAviPlayers(float dtSec);
    const SpriteAviState* FindSpriteAviState(uint32_t spriteHandle) const;
    size_t RegisteredNativeMethodCount() const { return registeredNativeMethodCount_; }
    void AddRegisteredNativeMethodCount(size_t count) { registeredNativeMethodCount_ += count; }

    // Video & rendering settings backed by GameObject native getters/setters (RE-028)
    // SRC: ChromeEngine2.c:244011 (FUN_101d5e00), 244821 (FUN_101d6ba0),
    //      JavaChromeEngine/Enums/EFilteringModes.java:8-13, ETextureQuality.java:8-12, EShadowModes.java:8-10
    int32_t videoGamma_ = 5;
    int32_t videoShadows_ = 1;
    int32_t videoTextureQuality_ = 4;      // ETextureQuality.NORMAL (0x04)
    int32_t videoTextureBpp_ = 32;
    int32_t videoTextureFiltering_ = 0x81; // EFilteringModes.TRILINEAR (0x81)
    int32_t videoMaterialQuality_ = 3;     // Normal (1..5)
    int32_t videoFxQuality_ = 1;           // Normal (0..1)
    bool videoLightmapEnable_ = true;
    bool gameRenderingEnabled_ = true;
    bool independentLevelRendering_ = false;
    bool preCreateMode_ = false;
    bool compensingTime_ = false;
    float lastTimeToCompense_ = 0.0f;
    int32_t nextUniqueObjectId_ = 1;

    // Reflection/Handler registries for GameObject.GetClassID / GetHandlerID (RE-028)
    std::unordered_map<std::string, int32_t> classNameToId_;
    std::unordered_map<int32_t, std::string> classIdToName_;
    std::unordered_map<std::string, int32_t> handlerNameToId_;
    std::unordered_map<int32_t, std::string> handlerIdToName_;
    int32_t nextClassId_ = 1;
    int32_t nextHandlerId_ = 1;
    std::unordered_map<uint32_t, SpriteAviState> spriteAviStates_;
    size_t registeredNativeMethodCount_ = 0;

    // RE-031: FX & Particle System Registry and Per-Module Manager
    // SRC: docs/re/RE-031-fx-and-particles.md, ChromeEngine2.c:165980-166262 (FUN_1014aa50)
    chrome::fx::RuntimeFxRegistry& FxRegistry() { return fxRegistry_; }
    const chrome::fx::RuntimeFxRegistry& FxRegistry() const { return fxRegistry_; }
    void InitFxDefinitions();
    chrome::fx::RuntimeFxManager* EnsureModuleFxManager(RuntimeModule& mod);
    chrome::fx::RuntimeFxManager* ResolveFxManagerForCaller(void* jobj);
    bool ResolveFxAttachmentTransform(uint32_t objHandle,
                                      int32_t elemIdx,
                                      const std::string& elemName,
                                      chrome::fx::FxObjectTransform& outTransform) const;

    // RE-037: Global Material Registry (CMaterialManager: m_nID +0x15c, uniqueId +0x160, refCount +0x16c)
    // SRC: ChromeEngine2.c:292472-292680 (FUN_10225780, FUN_102258a0, FUN_10225990)
    struct RuntimeMaterialEntry {
        int32_t materialId = -1;     // CMaterial::m_nID (+0x15c) — shared for same canonical name
        int32_t uniqueId = -1;       // +0x160
        int32_t refCount = 0;        // +0x16c
        std::string canonicalName;   // lowercase normalized material name
        std::string rawPath;         // original path/name passed to MaterialLoad
    };
    int32_t MaterialLoad(const std::string& rawPath);
    int32_t MaterialGetID(const std::string& name);
    void MaterialFree(int32_t materialId);
    void MaterialFreeAll();
    std::string MaterialNameById(int32_t materialId) const;

    bool ReadJavaRect(void* rectObj, float outRect[4]) const;

private:
    bool RegisterAllNatives(std::string& outError);
    bool RegisterCoreGameObjectNatives(std::string& outError);
    bool RegisterModuleNatives(std::string& outError);
    bool RegisterControlObjectNatives(std::string& outError);
    bool RegisterUiAndInputNatives(std::string& outError);
    bool RegisterWorld3DNatives(std::string& outError);
    bool RegisterCollisionAudioMovieNatives(std::string& outError);
    bool RegisterFxNatives(std::string& outError);
    bool RegisterTakeoverNatives(std::string& outError);
    bool CacheJniFields(std::string& outError);
    RuntimeParseNode* BuildParseNodesRecursive(
        const std::vector<chrome::script::RuntimeScriptNode>& nodes,
        const std::shared_ptr<RuntimeParseTree>& tree);
    bool InvokeZeroArgVoidMethod(void* jobj, const char* methodName);
    bool InvokeSingleGameObjectMethod(void* jobj, const char* methodName, void* argObj);

    JNIEnv_* env_ = nullptr;
    JniBridgeConfig config_{};
    JniBridgeCallbacks callbacks_{};
    chrome::audio::RuntimeAudioEngine* audioEngine_ = nullptr;
    bool registered_ = false;

    RuntimeHandleTable handles_;
    std::unordered_map<uint32_t, std::unique_ptr<RuntimeGameObject>> ownedObjects_;
    std::unordered_map<uint32_t, std::unique_ptr<RuntimeSoundInstance>> ownedSounds_;
    std::unordered_map<uint32_t, std::unique_ptr<RuntimeFileChunk>> ownedFileChunks_;
    std::unordered_map<std::string, uint32_t> mesh3daPathToId_;
    std::vector<std::unique_ptr<chrome::level::Runtime3daMesh>> mesh3daCache_;
    // Cache of (SurfaceFlag, SurfaceID) parsed from .mat files for 3DA collision propagation
    // SRC: ChromeEngine2.c:293114-293140 (material +0x150 SurfaceFlag, +0x152 SurfaceID)
    std::unordered_map<std::string, std::pair<uint16_t, int16_t>> matSurfacePropsCache_;
    // RE-037: Global CMaterialManager registry (SRC: ChromeEngine2.c:292472-292680)
    std::unordered_map<int32_t, RuntimeMaterialEntry> materialEntries_;
    std::unordered_map<std::string, int32_t> materialNameToId_;
    int32_t nextMaterialId_ = 1;
    int32_t nextMaterialUniqueId_ = 1;
    std::unordered_map<uint32_t, std::shared_ptr<RuntimeParseTree>> activeParseTrees_;
    chrome::ui::RuntimeLocalizedStrings localizedStrings_;
    chrome::script::RuntimeMissionScript missionScript_;

    RuntimeGameState gameState_{};
    RuntimeLoadingProgress loadingProgress_{};
    std::vector<float> loadingProgressHistory_;
    std::vector<std::string> lifecycleTrace_;
    std::vector<std::string> javaLogs_;
    std::vector<std::string> unhandledExceptions_;
    // Registered class list from code_inf.pak (x86: CScriptManager+0x224)
    // SRC: ChromeEngine2.c:93435-93535 (FUN_100c8810)
    std::vector<std::string> registeredClasses_;

    float defaultNearClip_ = 0.2f;
    float defaultFarClip_ = 2000.0f;
    bool exitRequested_ = false;
    bool renderSpritesOnly_ = false;
    bool isLoadingModule_ = false;
    uint32_t loadingModuleHandle_ = 0;
    size_t forceRenderCount_ = 0;

    // RE-026: Fonts, texture paths, input state & UIWindow cache
    std::unordered_map<std::string, RuntimeLoadedFont> loadedFonts_;
    std::vector<std::string> textureSearchPaths_;
    std::array<bool, 256> keyStates_{};
    std::array<bool, 8> mouseButtonStates_{};
    // SRC: ChromeEngine2.c:10014-10029 (CInput+0xd4 exclusive owner), 75866-75990 (CInput+0xc0 key focus stack)
    uint32_t exclusiveKeyOwnerHandle_ = 0;
    std::vector<uint32_t> keyRequestOrder_;
    bool breakInputProcessing_ = false;
    int32_t controllerMouseSensitivity_ = 5; // SRC: ChromeEngine2.c:242348 (FUN_101d4040: default 5 -> 1.0f)

    // Cached JNI IDs (stored as opaque void* to keep jni.h out of the header)
    void* gameObjectClassRef_ = nullptr;
    void* parseKeywordClassRef_ = nullptr;
    void* moduleClassRef_ = nullptr;
    void* spriteClassRef_ = nullptr;
    void* controlObjectClassRef_ = nullptr;
    void* vectorClassRef_ = nullptr;
    void* rectClassRef_ = nullptr;
    void* uiWindowClassRef_ = nullptr;
    void* gameObjectThisIdField_ = nullptr;
    void* gameObjectDeletedField_ = nullptr;
    void* gameObjectCurrentStateField_ = nullptr;
    void* gameObjectCreateStateObjMid_ = nullptr;
    void* gameObjectNewSetStateField_ = nullptr;
    // E11-03: Base empty JNI handler methodIDs to skip unoverridden per-frame callbacks (FUN_1009ffc0 / FUN_100a0530)
    // SRC: ChromeEngine2.c:78303-78328, 78675-78695, docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.1
    void* baseGameObjectOnFrameMid_ = nullptr;
    void* baseGameObjectOnPostUpdateMid_ = nullptr;
    void* baseControlObjectOnPhysicsUpdateMid_ = nullptr;
    void* baseStateOnFrameMid_ = nullptr;
    void* baseStateOnPostUpdateMid_ = nullptr;
    void* baseStateOnPhysicsUpdateMid_ = nullptr;
    // Reused scratch buffers for non-ODE physics & ellipsoid spatial queries (zero per-frame heap allocs)
    // SRC: docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.1
    std::vector<chrome::scene::WorldTriangle> physScratchTris_;
    std::vector<uint32_t> physScratchEllIndices_;
    std::vector<EllipsoidGridEntry> physScratchEllBuild_;
    std::vector<uint32_t> physActiveControlIds_;
    void* parseKeywordIdField_ = nullptr;
    void* parseKeywordCtor_ = nullptr;
    void* vectorCtor3F_ = nullptr;
    void* vectorXField_ = nullptr;
    void* vectorYField_ = nullptr;
    void* vectorZField_ = nullptr;
    void* rectLeftField_ = nullptr;
    void* rectTopField_ = nullptr;
    void* rectRightField_ = nullptr;
    void* rectBottomField_ = nullptr;
    // RE-027: Cached JNI refs for Collision, Camera, TrackCamera, GroupObject, MeshObject, LightObject
    // SRC: ChromeEngine2.c:83005-83029 (GSStandardClasses), Collision.java:1-94
    void* collisionClassRef_ = nullptr;
    void* collisionCtor_ = nullptr;
    void* collisionNormalField_ = nullptr;
    void* collisionDistanceField_ = nullptr;
    void* collisionObstacleField_ = nullptr;
    void* collisionObstacleElemField_ = nullptr;
    void* collisionMaterialField_ = nullptr;
    void* collisionMaterialFlagsField_ = nullptr;
    void* cameraClassRef_ = nullptr;
    void* trackCameraClassRef_ = nullptr;
    void* groupObjectClassRef_ = nullptr;
    void* meshObjectClassRef_ = nullptr;
    void* lightObjectClassRef_ = nullptr;
    void* meshObjectMeshNameField_ = nullptr;
    void* fileChunkClassRef_ = nullptr;
    void* fileChunkCtor_ = nullptr;
    void* fileChunkCppIdField_ = nullptr;
    float uiHorizontalEdgeShift_ = 0.0f;
    // Global 2D sprite texture registry (shared across CSprite instances like UICursor -> m_cCursorPoint)
    // SRC: ChromeEngine2.c:118798-118824 (FUN_10100540 -> FUN_1023ca60(&DAT_104bb0a0))
    std::unordered_map<int32_t, RuntimeSpriteTextureEntry> globalSpriteTextures_;
    int32_t nextGlobalSpriteTexId_ = 1; // 1-based (UITexture.java:5,64)
    chrome::fx::RuntimeFxRegistry fxRegistry_;
    bool fxDefinitionsInitialized_ = false;
};

// Evaluates object-space 4x4 matrices for all elements of baseMesh, honoring per-element
// layered secondary animation channels and external Seq3da animation files.
// Shared by both CPU skinning and rigid hierarchical submeshes so skinned hands/limbs
// and rigid attachments/weapons stay synchronized on one unified element tree.
// SRC: ChromeEngine2.c:31098-31126 (FUN_1002a420), 31245-31268 (FUN_1002a6b0 -> FUN_1002a970/FUN_1002aa10),
//      JavaChromeGame/Player/BaseAnimations.java:219-233 (TORSO_BONE / UPPERTORSO_BONE weapon anims)
void EvaluateMeshAnimElementWorldMatrices(
    const chrome::level::Runtime3daMesh& baseMesh,
    const RuntimeMeshAnimState& anim,
    const std::function<const chrome::level::Runtime3daMesh*(int32_t)>& resolveSeqMesh,
    std::vector<std::array<float, 16>>& outWorldMats);

} // namespace chrome::jvm
