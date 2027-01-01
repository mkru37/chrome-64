#include "jvm/jni_bridge.h"

#include "core/diagnostics.h"
#include "jvm/code_inf_loader.h"
#include "jvm/jni_internal.h"

#include <jni.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace chrome::jvm {

using detail::JStringToStdString;
using detail::StdStringToJString;

namespace {

RuntimeJniBridge* g_activeBridge = nullptr;

std::string NormalizeSlashes(std::string path) {
    for (char& c : path) {
        if (c == '\\') {
            c = '/';
        }
    }
    return path;
}

} // namespace

// ============================================================================
// RuntimeJniBridge implementation
// ============================================================================

RuntimeJniBridge::~RuntimeJniBridge() {
    Shutdown();
}

RuntimeJniBridge* RuntimeJniBridge::ActiveInstance() {
    return g_activeBridge;
}

bool RuntimeJniBridge::Initialize(JNIEnv_* env,
                                  const JniBridgeConfig& config,
                                  const JniBridgeCallbacks& callbacks,
                                  std::string& outError) {
    Shutdown();
    if (env == nullptr) {
        outError = "JNIEnv is null.";
        return false;
    }

    env_ = env;
    config_ = config;
    callbacks_ = callbacks;
    g_activeBridge = this;

    if (!CacheJniFields(outError)) {
        Shutdown();
        return false;
    }
    if (!RegisterAllNatives(outError)) {
        Shutdown();
        return false;
    }

    // Load code_inf.pak class manifest for GameObject.GetClassesFromClass (x86: CScriptManager+0x224)
    // and pre-initialize Scenario subclasses so static _ID / Scenario._EDITOR_SCENARIOS bitmasks are populated
    // before .map 0x03E9 deserialization instantiates behaviors (e.g. bhv_Guard) referencing Scenario._EDITOR_SCENARIOS.
    // SRC: ChromeEngine2.c:93435-93535 (FUN_100c8810 CScriptManager+0x224),
    //      JavaChromeGame/Missions/Behaviors/bhv_Guard.java:15-16,
    //      JavaChromeGame/NewAI/Scenarios/EditorAppear.java:3-5
    if (!config_.gameDir.empty()) {
        const std::filesystem::path infPath = config_.gameDir / "code_inf.pak";
        std::error_code ec;
        if (std::filesystem::exists(infPath, ec)) {
            std::string infErr;
            LoadCodeInfManifest(infPath, registeredClasses_, infErr);
            JNIEnv* jniEnv = static_cast<JNIEnv*>(env_);
            if (jniEnv && !registeredClasses_.empty()) {
                jclass clsClass = jniEnv->FindClass("java/lang/Class");
                jclass scenarioCls = jniEnv->FindClass("Scenario");
                jmethodID forNameMid = clsClass
                    ? jniEnv->GetStaticMethodID(clsClass, "forName", "(Ljava/lang/String;)Ljava/lang/Class;")
                    : nullptr;
                if (jniEnv->ExceptionCheck() == JNI_TRUE) jniEnv->ExceptionClear();
                if (clsClass && scenarioCls && forNameMid) {
                    for (const std::string& rawName : registeredClasses_) {
                        std::string jniName = rawName;
                        std::replace(jniName.begin(), jniName.end(), '.', '/');
                        jclass candCls = jniEnv->FindClass(jniName.c_str());
                        if (!candCls || jniEnv->ExceptionCheck() == JNI_TRUE) {
                            if (jniEnv->ExceptionCheck() == JNI_TRUE) jniEnv->ExceptionClear();
                            continue;
                        }
                        if (!jniEnv->IsSameObject(candCls, scenarioCls) &&
                            jniEnv->IsAssignableFrom(candCls, scenarioCls) == JNI_TRUE) {
                            std::string javaName = rawName;
                            std::replace(javaName.begin(), javaName.end(), '/', '.');
                            if (jstring jName = jniEnv->NewStringUTF(javaName.c_str())) {
                                jobject initCls = jniEnv->CallStaticObjectMethod(clsClass, forNameMid, jName);
                                jniEnv->DeleteLocalRef(jName);
                                if (jniEnv->ExceptionCheck() == JNI_TRUE) jniEnv->ExceptionClear();
                                if (initCls) jniEnv->DeleteLocalRef(initCls);
                            }
                        }
                        jniEnv->DeleteLocalRef(candCls);
                    }
                }
                if (scenarioCls) jniEnv->DeleteLocalRef(scenarioCls);
                if (clsClass) jniEnv->DeleteLocalRef(clsClass);
            }
        }
    }

    // Auto-register all FXTexture and FX subclasses from code_inf.pak (RE-031)
    // SRC: ChromeEngine2.c:166191-166262 (FUN_1014aa50)
    InitFxDefinitions();

    registered_ = true;
    return true;
}

void RuntimeJniBridge::Shutdown() {
    if (env_ != nullptr) {
        JNIEnv* env = static_cast<JNIEnv*>(env_);
        for (auto& [handle, obj] : ownedObjects_) {
            if (obj && obj->currentStateGlobalRef != nullptr) {
                env->DeleteGlobalRef(static_cast<jobject>(obj->currentStateGlobalRef));
                obj->currentStateGlobalRef = nullptr;
            }
            if (obj && obj->javaGlobalRef != nullptr) {
                env->DeleteGlobalRef(static_cast<jobject>(obj->javaGlobalRef));
                obj->javaGlobalRef = nullptr;
            }
        }
        auto deleteGlobalClass = [env](void*& ref) {
            if (ref != nullptr) {
                env->DeleteGlobalRef(static_cast<jobject>(ref));
                ref = nullptr;
            }
        };
        deleteGlobalClass(gameObjectClassRef_);
        deleteGlobalClass(parseKeywordClassRef_);
        deleteGlobalClass(moduleClassRef_);
        deleteGlobalClass(spriteClassRef_);
        deleteGlobalClass(controlObjectClassRef_);
        deleteGlobalClass(vectorClassRef_);
        deleteGlobalClass(rectClassRef_);
        deleteGlobalClass(uiWindowClassRef_);
        deleteGlobalClass(collisionClassRef_);
        deleteGlobalClass(cameraClassRef_);
        deleteGlobalClass(trackCameraClassRef_);
        deleteGlobalClass(groupObjectClassRef_);
        deleteGlobalClass(meshObjectClassRef_);
        deleteGlobalClass(lightObjectClassRef_);
        deleteGlobalClass(fileChunkClassRef_);
    }

    ownedFileChunks_.clear();
    ownedObjects_.clear();
    ownedSounds_.clear();
    mesh3daPathToId_.clear();
    mesh3daCache_.clear();
    activeParseTrees_.clear();
    handles_.Clear();
    loadingProgressHistory_.clear();
    lifecycleTrace_.clear();
    registeredClasses_.clear();
    loadedFonts_.clear();
    textureSearchPaths_.clear();
    globalSpriteTextures_.clear();
    nextGlobalSpriteTexId_ = 1;
    keyStates_.fill(false);
    mouseButtonStates_.fill(false);
    breakInputProcessing_ = false;
    fxRegistry_.Clear();
    fxDefinitionsInitialized_ = false;

    if (g_activeBridge == this) {
        g_activeBridge = nullptr;
    }
    env_ = nullptr;
    registered_ = false;
    isLoadingModule_ = false;
    loadingModuleHandle_ = 0;
    gameState_ = RuntimeGameState{};
}

bool RuntimeJniBridge::CacheJniFields(std::string& outError) {
    JNIEnv* env = static_cast<JNIEnv*>(env_);

    auto cacheClass = [&](const char* name, void*& outGlobalRef) -> bool {
        jclass local = env->FindClass(name);
        if (local == nullptr || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) {
                env->ExceptionClear();
            }
            outError = std::string("JNI FindClass('") + name + "') failed.";
            return false;
        }
        outGlobalRef = env->NewGlobalRef(local);
        env->DeleteLocalRef(local);
        return outGlobalRef != nullptr;
    };

    if (!cacheClass("GameObject", gameObjectClassRef_) ||
        !cacheClass("ParseKeyword", parseKeywordClassRef_) ||
        !cacheClass("Module", moduleClassRef_) ||
        !cacheClass("Sprite", spriteClassRef_) ||
        !cacheClass("ControlObject", controlObjectClassRef_) ||
        !cacheClass("Vector", vectorClassRef_) ||
        !cacheClass("Rect", rectClassRef_)) {
        return false;
    }
    cacheClass("UIWindow", uiWindowClassRef_); // Optional if running minimal test classpath
    if (cacheClass("FileChunk", fileChunkClassRef_)) {
        // SRC: JavaChromeEngine/FileChunk.java:1-350, ChromeEngine2.c:75840-75848 (RE-029)
        jclass fcCls = static_cast<jclass>(fileChunkClassRef_);
        fileChunkCtor_ = env->GetMethodID(fcCls, "<init>", "()V");
        fileChunkCppIdField_ = env->GetFieldID(fcCls, "nCPPID", "I");
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
    }

    jclass goCls = static_cast<jclass>(gameObjectClassRef_);
    gameObjectThisIdField_ = env->GetFieldID(goCls, "ThisID", "I");
    gameObjectDeletedField_ = env->GetFieldID(goCls, "bDeletedInEngine", "Z");
    gameObjectCurrentStateField_ = env->GetFieldID(goCls, "CurrentState", "LState;");
    gameObjectCreateStateObjMid_ = env->GetMethodID(goCls, "CreateStateObject", "(Ljava/lang/Class;Ljava/lang/Class;)Z");
    gameObjectNewSetStateField_ = env->GetFieldID(goCls, "bNewSetState", "Z");
    if (gameObjectThisIdField_ == nullptr || gameObjectDeletedField_ == nullptr ||
        gameObjectCurrentStateField_ == nullptr || gameObjectCreateStateObjMid_ == nullptr) {
        outError = "Required GameObject lifecycle fields/methods (ThisID/bDeletedInEngine/CurrentState/CreateStateObject) not found.";
        return false;
    }

    // E11-03: Cache base empty handler methodIDs so InvokeHandler / StepControlObjectPhysics skip unoverridden stubs.
    // SRC: ChromeEngine2.c:78303-78328 (FUN_1009ffc0), 78675-78695 (FUN_100a0530), docs/re/E11-03-geometry-fx-physics-cpu-optimization.md §3.1
    auto tryGetMid = [&](jclass cls, const char* name, const char* sig) -> void* {
        if (!cls) return nullptr;
        jmethodID m = env->GetMethodID(cls, name, sig);
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
            return nullptr;
        }
        return static_cast<void*>(m);
    };
    // SRC: ChromeEngine2.dll:0x1005FE4B (OnPhysicsUpdate (FF)V slot 0x0b), JavaChromeEngine/ControlObject.java:1230
    baseGameObjectOnFrameMid_ = tryGetMid(goCls, "OnFrame", "()V");
    baseGameObjectOnPostUpdateMid_ = tryGetMid(goCls, "OnPostUpdate", "()V");
    baseControlObjectOnPhysicsUpdateMid_ =
        tryGetMid(static_cast<jclass>(controlObjectClassRef_), "OnPhysicsUpdate", "(FF)V");
    if (jclass stateCls = env->FindClass("State")) {
        baseStateOnFrameMid_ = tryGetMid(stateCls, "OnFrame", "()V");
        baseStateOnPostUpdateMid_ = tryGetMid(stateCls, "OnPostUpdate", "()V");
        baseStateOnPhysicsUpdateMid_ = tryGetMid(stateCls, "OnPhysicsUpdate", "(FF)V");
        env->DeleteLocalRef(stateCls);
    } else if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
    }

    jclass pkCls = static_cast<jclass>(parseKeywordClassRef_);
    parseKeywordIdField_ = env->GetFieldID(pkCls, "nID", "I");
    parseKeywordCtor_ = env->GetMethodID(pkCls, "<init>", "()V");
    if (parseKeywordIdField_ == nullptr || parseKeywordCtor_ == nullptr) {
        outError = "ParseKeyword.nID or default constructor not found.";
        return false;
    }

    // SRC: JavaChromeEngine/Vector (RE-024)
    jclass vecCls = static_cast<jclass>(vectorClassRef_);
    vectorCtor3F_ = env->GetMethodID(vecCls, "<init>", "(FFF)V");
    vectorXField_ = env->GetFieldID(vecCls, "fX", "F");
    vectorYField_ = env->GetFieldID(vecCls, "fY", "F");
    vectorZField_ = env->GetFieldID(vecCls, "fZ", "F");
    if (vectorCtor3F_ == nullptr || vectorXField_ == nullptr || vectorYField_ == nullptr || vectorZField_ == nullptr) {
        outError = "Vector fields (fX/fY/fZ) or constructor (FFF)V not found.";
        return false;
    }

    // SRC: JavaChromeEngine/Rect (RE-026)
    jclass rectCls = static_cast<jclass>(rectClassRef_);
    rectLeftField_ = env->GetFieldID(rectCls, "fLeft", "F");
    rectTopField_ = env->GetFieldID(rectCls, "fTop", "F");
    rectRightField_ = env->GetFieldID(rectCls, "fRight", "F");
    rectBottomField_ = env->GetFieldID(rectCls, "fBottom", "F");
    if (rectLeftField_ == nullptr || rectTopField_ == nullptr || rectRightField_ == nullptr || rectBottomField_ == nullptr) {
        outError = "Rect fields (fLeft/fTop/fRight/fBottom) not found.";
        return false;
    }

    // SRC: ChromeEngine2.c:83005-83029 (GSStandardClasses), Collision.java:1-94 (RE-027)
    if (cacheClass("Collision", collisionClassRef_)) {
        jclass colCls = static_cast<jclass>(collisionClassRef_);
        collisionCtor_ = env->GetMethodID(colCls, "<init>", "()V");
        collisionNormalField_ = env->GetFieldID(colCls, "vNormal", "LVector;");
        collisionDistanceField_ = env->GetFieldID(colCls, "fDistance", "F");
        collisionObstacleField_ = env->GetFieldID(colCls, "Obstacle", "LControlObject;");
        collisionObstacleElemField_ = env->GetFieldID(colCls, "ObstacleElement", "I");
        collisionMaterialField_ = env->GetFieldID(colCls, "nMaterial", "I");
        collisionMaterialFlagsField_ = env->GetFieldID(colCls, "nMaterialFlags", "I");
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
    }
    cacheClass("Camera", cameraClassRef_);
    cacheClass("TrackCamera", trackCameraClassRef_);
    cacheClass("GroupObject", groupObjectClassRef_);
    if (cacheClass("MeshObject", meshObjectClassRef_)) {
        meshObjectMeshNameField_ = env->GetFieldID(
            static_cast<jclass>(meshObjectClassRef_), "MeshName", "Ljava/lang/String;");
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
    }
    cacheClass("LightObject", lightObjectClassRef_);

    return true;
}

bool RuntimeJniBridge::RegisterAllNatives(std::string& outError) {
    if (!RegisterCoreGameObjectNatives(outError)) {
        return false;
    }

    if (!RegisterModuleNatives(outError)) {
        return false;
    }

    if (!RegisterControlObjectNatives(outError)) {
        return false;
    }

    if (!RegisterUiAndInputNatives(outError)) {
        return false;
    }

    if (!RegisterWorld3DNatives(outError)) {
        return false;
    }

    if (!RegisterCollisionAudioMovieNatives(outError)) {
        return false;
    }

    if (!RegisterFxNatives(outError)) {
        return false;
    }

    if (!RegisterTakeoverNatives(outError)) {
        return false;
    }

    return true;
}

std::filesystem::path RuntimeJniBridge::ResolveGamePath(const std::string& relativePath) const {
    std::string norm = NormalizeSlashes(relativePath);
    while (!norm.empty() && (norm.front() == '/' || norm.front() == '\\')) {
        norm.erase(norm.begin());
    }
    if (norm.size() >= 2 && norm[0] == '.' && norm[1] == '/') {
        norm.erase(0, 2);
    }

    std::filesystem::path direct(norm);
    std::error_code ec;
    if (direct.is_absolute() && std::filesystem::exists(direct, ec)) {
        return direct;
    }

    std::filesystem::path candidate = config_.gameDir / direct;
    if (std::filesystem::exists(candidate, ec)) {
        return candidate;
    }

    // Fallback: try under Data/ if caller passed a path without leading Data/
    std::filesystem::path dataCandidate = config_.gameDir / "Data" / direct;
    if (std::filesystem::exists(dataCandidate, ec)) {
        return dataCandidate;
    }

    return candidate;
}

bool RuntimeJniBridge::LoadLocalizedStrings(const std::filesystem::path& scrPath, std::string& outError) {
    return localizedStrings_.LoadFromFile(scrPath, outError);
}

uint32_t RuntimeJniBridge::ReadThisIdFromJava(void* jobj) const {
    if (env_ == nullptr || jobj == nullptr || gameObjectThisIdField_ == nullptr) {
        return 0;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    const jint id = env->GetIntField(static_cast<jobject>(jobj), static_cast<jfieldID>(gameObjectThisIdField_));
    return id > 0 ? static_cast<uint32_t>(id) : 0u;
}

bool RuntimeJniBridge::WriteThisIdToJava(void* jobj, uint32_t handle) const {
    if (env_ == nullptr || jobj == nullptr || gameObjectThisIdField_ == nullptr) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    env->SetIntField(static_cast<jobject>(jobj),
                     static_cast<jfieldID>(gameObjectThisIdField_),
                     static_cast<jint>(handle));
    return true;
}

bool RuntimeJniBridge::WriteDeletedInEngineToJava(void* jobj, bool deleted) const {
    // SRC: ChromeEngine2.c:91295 (FUN_100c6760), GameObject.java:25-30 (RE-025)
    if (env_ == nullptr || jobj == nullptr || gameObjectDeletedField_ == nullptr) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    env->SetBooleanField(static_cast<jobject>(jobj),
                         static_cast<jfieldID>(gameObjectDeletedField_),
                         deleted ? JNI_TRUE : JNI_FALSE);
    return true;
}

uint32_t RuntimeJniBridge::ReadParseNodeIdFromJava(void* jobj) const {
    if (env_ == nullptr || jobj == nullptr || parseKeywordIdField_ == nullptr) {
        return 0;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    const jint id = env->GetIntField(static_cast<jobject>(jobj), static_cast<jfieldID>(parseKeywordIdField_));
    return id > 0 ? static_cast<uint32_t>(id) : 0u;
}

void* RuntimeJniBridge::CreateJavaParseKeyword(uint32_t nodeHandle) const {
    if (env_ == nullptr || nodeHandle == 0) {
        return nullptr;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jclass pkCls = static_cast<jclass>(parseKeywordClassRef_);
    jobject obj = env->NewObject(pkCls, static_cast<jmethodID>(parseKeywordCtor_));
    if (obj == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
        return nullptr;
    }
    env->SetIntField(obj, static_cast<jfieldID>(parseKeywordIdField_), static_cast<jint>(nodeHandle));
    return obj;
}

bool RuntimeJniBridge::ReadJavaVector(void* vecObj, float outVec[3]) const {
    if (env_ == nullptr || vecObj == nullptr || vectorXField_ == nullptr ||
        vectorYField_ == nullptr || vectorZField_ == nullptr) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(vecObj);
    outVec[0] = env->GetFloatField(obj, static_cast<jfieldID>(vectorXField_));
    outVec[1] = env->GetFloatField(obj, static_cast<jfieldID>(vectorYField_));
    outVec[2] = env->GetFloatField(obj, static_cast<jfieldID>(vectorZField_));
    return true;
}

bool RuntimeJniBridge::WriteJavaVector(void* vecObj, const float inVec[3]) const {
    if (env_ == nullptr || vecObj == nullptr || vectorXField_ == nullptr ||
        vectorYField_ == nullptr || vectorZField_ == nullptr) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(vecObj);
    env->SetFloatField(obj, static_cast<jfieldID>(vectorXField_), static_cast<jfloat>(inVec[0]));
    env->SetFloatField(obj, static_cast<jfieldID>(vectorYField_), static_cast<jfloat>(inVec[1]));
    env->SetFloatField(obj, static_cast<jfieldID>(vectorZField_), static_cast<jfloat>(inVec[2]));
    return true;
}

void* RuntimeJniBridge::CreateJavaVector(float x, float y, float z) const {
    if (env_ == nullptr || vectorClassRef_ == nullptr || vectorCtor3F_ == nullptr) {
        return nullptr;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = env->NewObject(static_cast<jclass>(vectorClassRef_),
                                 static_cast<jmethodID>(vectorCtor3F_),
                                 static_cast<jfloat>(x),
                                 static_cast<jfloat>(y),
                                 static_cast<jfloat>(z));
    if (obj == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
        return nullptr;
    }
    return obj;
}

RuntimeParseNode* RuntimeJniBridge::BuildParseNodesRecursive(
    const std::vector<chrome::script::RuntimeScriptNode>& nodes,
    const std::shared_ptr<RuntimeParseTree>& tree) {
    RuntimeParseNode* first = nullptr;
    RuntimeParseNode* prev = nullptr;

    for (const auto& sn : nodes) {
        auto node = std::make_unique<RuntimeParseNode>();
        node->scriptNode = &sn;
        node->ownerTree = tree;
        node->handleId = handles_.Allocate(node.get(), RuntimeHandleType::ParseKeyword);
        RuntimeParseNode* raw = node.get();
        tree->nodes.push_back(std::move(node));

        if (!sn.children.empty()) {
            raw->firstChild = BuildParseNodesRecursive(sn.children, tree);
        }
        if (prev != nullptr) {
            prev->nextSibling = raw;
        } else {
            first = raw;
        }
        prev = raw;
    }

    return first;
}

uint32_t RuntimeJniBridge::CreateParseTreeFromScript(const std::string& scriptPath,
                                                     const std::string& defPath) {
    const std::filesystem::path resolvedScript = ResolveGamePath(scriptPath);
    std::error_code ec;
    if (!std::filesystem::exists(resolvedScript, ec)) {
        HandleJavaLog("WARN", "ParseFile: file not found: " + resolvedScript.string());
        return 0;
    }

    auto tree = std::make_shared<RuntimeParseTree>();
    chrome::script::RuntimeScriptParser parser;
    std::string err;
    bool ok = false;

    if (!defPath.empty()) {
        const std::filesystem::path resolvedDef = ResolveGamePath(defPath);
        std::ifstream ifs(resolvedScript, std::ios::binary);
        if (!ifs) {
            HandleJavaLog("WARN", "ParseFileDef: cannot open: " + resolvedScript.string());
            return 0;
        }
        std::ostringstream oss;
        if (std::filesystem::exists(resolvedDef, ec)) {
            oss << "!include(\"" << NormalizeSlashes(resolvedDef.string()) << "\")\n";
        }
        oss << ifs.rdbuf();
        ok = parser.ParseString(oss.str(), resolvedScript, tree->roots, err);
    } else {
        ok = parser.ParseFile(resolvedScript, tree->roots, err);
    }

    if (!ok) {
        HandleJavaLog("ERROR", "ParseFile('" + scriptPath + "') failed: " + err);
        return 0;
    }
    if (tree->roots.empty()) {
        return 0;
    }

    RuntimeParseNode* first = BuildParseNodesRecursive(tree->roots, tree);
    if (first == nullptr) {
        return 0;
    }

    activeParseTrees_[first->handleId] = tree;
    return first->handleId;
}

bool RuntimeJniBridge::DestroyParseTree(uint32_t rootNodeHandle) {
    auto* node = FindParseNode(rootNodeHandle);
    if (node == nullptr) {
        return false;
    }
    auto tree = node->ownerTree;
    if (!tree) {
        return false;
    }

    uint32_t firstHandle = tree->nodes.empty() ? rootNodeHandle : tree->nodes.front()->handleId;
    for (auto& n : tree->nodes) {
        if (n && n->handleId != 0) {
            handles_.Free(n->handleId);
            n->handleId = 0;
            n->ownerTree.reset();
        }
    }
    activeParseTrees_.erase(firstHandle);
    activeParseTrees_.erase(rootNodeHandle);
    return true;
}

std::string RuntimeJniBridge::LocalizeString(const std::string& input) const {
    return localizedStrings_.ExpandTokens(input);
}

std::string RuntimeJniBridge::GetLocalizedText(const std::string& key) const {
    // SRC: JavaChromeEngine/Text.java:10-25 (Text.Get looks up raw key first, then expands &KEY&)
    if (localizedStrings_.Contains(key)) {
        return localizedStrings_.Get(key);
    }
    return localizedStrings_.ExpandTokens(key);
}

uint32_t RuntimeJniBridge::CreateJavaObject(const std::string& className,
                                            bool callOnCreate,
                                            uint32_t callerHandle,
                                            std::string& outError,
                                            int32_t explicitUniqueId,
                                            bool createdDuringLoading) {
    if (env_ == nullptr) {
        outError = "JNI bridge not initialized.";
        return 0;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);

    std::string jniName = className;
    std::replace(jniName.begin(), jniName.end(), '.', '/');

    jclass cls = env->FindClass(jniName.c_str());
    if (cls == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
        outError = "Java class not found: " + className;
        return 0;
    }

    // SRC: ChromeEngine2.c:90988-91005 (FUN_100c6260) — try <init>()V, fallback to <init>(I)V with arg 0
    bool useIntCtor = false;
    jmethodID ctor = env->GetMethodID(cls, "<init>", "()V");
    if (ctor == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) {
            env->ExceptionClear();
        }
        ctor = env->GetMethodID(cls, "<init>", "(I)V");
        if (ctor == nullptr || env->ExceptionCheck() == JNI_TRUE) {
            if (env->ExceptionCheck() == JNI_TRUE) {
                env->ExceptionClear();
            }
            env->DeleteLocalRef(cls);
            outError = "Neither <init>()V nor <init>(I)V constructor found on class: " + className;
            return 0;
        }
        useIntCtor = true;
    }

    jobject localObj = useIntCtor ? env->NewObject(cls, ctor, static_cast<jint>(0))
                                  : env->NewObject(cls, ctor);
    if (localObj == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        RecordException(("NewObject " + className).c_str());
        env->DeleteLocalRef(cls);
        outError = "Failed to instantiate Java class: " + className;
        return 0;
    }

    // Determine runtime C++ object specialization based on Java inheritance
    // SRC: RE-027 §3 — check most-derived classes first (TrackCamera -> Camera, MeshObject -> GroupObject -> ControlObject)
    std::unique_ptr<RuntimeGameObject> runtimeObj;
    RuntimeHandleType handleType = RuntimeHandleType::GameObject;
    if (env->IsAssignableFrom(cls, static_cast<jclass>(moduleClassRef_)) == JNI_TRUE) {
        runtimeObj = std::make_unique<RuntimeModule>();
        handleType = RuntimeHandleType::Module;
    } else if (env->IsAssignableFrom(cls, static_cast<jclass>(spriteClassRef_)) == JNI_TRUE) {
        runtimeObj = std::make_unique<RuntimeSprite>();
        handleType = RuntimeHandleType::Sprite;
    } else if (trackCameraClassRef_ != nullptr &&
               env->IsAssignableFrom(cls, static_cast<jclass>(trackCameraClassRef_)) == JNI_TRUE) {
        runtimeObj = std::make_unique<RuntimeTrackCamera>();
        handleType = RuntimeHandleType::TrackCamera;
    } else if (cameraClassRef_ != nullptr &&
               env->IsAssignableFrom(cls, static_cast<jclass>(cameraClassRef_)) == JNI_TRUE) {
        runtimeObj = std::make_unique<RuntimeCamera>();
        handleType = RuntimeHandleType::Camera;
    } else if (meshObjectClassRef_ != nullptr &&
               env->IsAssignableFrom(cls, static_cast<jclass>(meshObjectClassRef_)) == JNI_TRUE) {
        runtimeObj = std::make_unique<RuntimeMeshObject>();
        handleType = RuntimeHandleType::MeshObject;
    } else if (groupObjectClassRef_ != nullptr &&
               env->IsAssignableFrom(cls, static_cast<jclass>(groupObjectClassRef_)) == JNI_TRUE) {
        runtimeObj = std::make_unique<RuntimeGroupObject>();
        handleType = RuntimeHandleType::GroupObject;
    } else if (lightObjectClassRef_ != nullptr &&
               env->IsAssignableFrom(cls, static_cast<jclass>(lightObjectClassRef_)) == JNI_TRUE) {
        runtimeObj = std::make_unique<RuntimeLightObject>();
        handleType = RuntimeHandleType::LightObject;
    } else if (controlObjectClassRef_ != nullptr &&
               env->IsAssignableFrom(cls, static_cast<jclass>(controlObjectClassRef_)) == JNI_TRUE) {
        // SRC: JavaChromeEngine/ControlObject.java (RE-024)
        runtimeObj = std::make_unique<RuntimeControlObject>();
        handleType = RuntimeHandleType::ControlObject;
    } else {
        runtimeObj = std::make_unique<RuntimeGameObject>();
        handleType = RuntimeHandleType::GameObject;
    }
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
    }

    env->DeleteLocalRef(cls);

    runtimeObj->className = className;
    runtimeObj->javaGlobalRef = env->NewGlobalRef(localObj);
    const uint32_t handle = handles_.Allocate(runtimeObj.get(), handleType);
    runtimeObj->handleId = handle;

    // Initialize per-module timer from Game.TimersDefaultFrozen (RE-025)
    // SRC: Game.java:122, ChromeEngine2.c:13040 (CLevelTimer), docs/re/RE-029-save-load-and-quicksave.md §4.3
    if (handleType == RuntimeHandleType::Module) {
        auto* modPtr = static_cast<RuntimeModule*>(runtimeObj.get());
        modPtr->uniqueId = 0;
        modPtr->createdDuringLoading = false;
        modPtr->timer.stopped = gameState_.timersDefaultFrozen;
        ResetLevelTimer(modPtr->timer);
    } else {
        // Assign owner module handle: prefer caller's own module (e.g. TalkingHeadModule creating its
        // own CameraExtended & TalkingHead during Level00.OnCreate), falling back to loadingModuleHandle_.
        // SRC: ChromeEngine2.c:87659-87703 (FUN_100c6520 -> FUN_101cdee0 CGame::CreateObjectPair uses caller's CModule),
        //      239779-239782 (CGame+0x688 loadingModuleHandle fallback during FUN_1000f420)
        uint32_t ownerModHandle = 0;
        if (callerHandle != 0) {
            if (auto* callerObj = FindObject(callerHandle)) {
                if (auto* callerMod = ResolveOwnerModule(callerObj)) {
                    ownerModHandle = callerMod->handleId;
                }
            }
        }
        if (ownerModHandle == 0 && loadingModuleHandle_ != 0) {
            ownerModHandle = loadingModuleHandle_;
        }
        runtimeObj->ownerModuleHandle = ownerModHandle;
        if (ownerModHandle != 0) {
            if (auto* ownerMod = FindModule(ownerModHandle)) {
                // SRC: JavaChromeEngine/GameObject.java:889-896, 4281-4284, docs/re/RE-029-save-load-and-quicksave.md §4.3
                if (explicitUniqueId >= 0) {
                    runtimeObj->uniqueId = explicitUniqueId;
                    runtimeObj->createdDuringLoading = createdDuringLoading;
                    ownerMod->mapObjectIdToHandle[explicitUniqueId] = handle;
                    if (ownerMod->nextObjectId <= explicitUniqueId) {
                        ownerMod->nextObjectId = explicitUniqueId + 1;
                    }
                } else {
                    const int32_t assignedId = ownerMod->nextObjectId++;
                    runtimeObj->uniqueId = assignedId;
                    runtimeObj->createdDuringLoading = false;
                    ownerMod->mapObjectIdToHandle[assignedId] = handle;
                }
                // SRC: ChromeEngine2.c:17777-17805, 18017-18030 (CModule+0xdc holds non-spatial CGameObjects
                //      including CCamera/CTrackCamera; CModule+0xcc holds CControlObjects), JavaChromeEngine/Camera.java:1
                if (handleType == RuntimeHandleType::GameObject ||
                    handleType == RuntimeHandleType::Camera ||
                    handleType == RuntimeHandleType::TrackCamera) {
                    ownerMod->childObjectIds.push_back(handle);
                } else if (handleType == RuntimeHandleType::ControlObject ||
                           handleType == RuntimeHandleType::GroupObject ||
                           handleType == RuntimeHandleType::MeshObject ||
                           handleType == RuntimeHandleType::LightObject) {
                    ownerMod->controlObjectIds.push_back(handle);
                    if (handleType == RuntimeHandleType::MeshObject) {
                        ownerMod->dynamicMeshObjectIds.push_back(handle);
                    }
                }
            }
        }
    }

    WriteThisIdToJava(localObj, handle);
    env->DeleteLocalRef(localObj);

    void* globalRef = runtimeObj->javaGlobalRef;
    ownedObjects_[handle] = std::move(runtimeObj);

    if (callOnCreate) {
        // SRC: ChromeEngine2.c:60371-60395 (FUN_1007b170: CMeshObject::OnInit calls vtable+0xf4 LoadMesh before FUN_100588b0 -> OnCreate)
        if (auto* mo = FindMeshObject(handle)) {
            SyncAndLoadMeshFromJavaField(*mo);
        }
        // SRC: ChromeEngine2.c:77965 (FUN_1009fa30, CGame+0x790) — defer OnCreate/OnPostCreate during LoadModule
        if (isLoadingModule_ && loadingModuleHandle_ != 0) {
            if (auto* loadingMod = FindModule(loadingModuleHandle_)) {
                loadingMod->pendingCreateIds.push_back(handle);
            }
        } else {
            // SRC: ChromeEngine2.c:77916-77930 (FUN_1009f9e0: OnCreate(GameObject) is invoked before OnCreate())
            if (callerHandle != 0) {
                void* callerRef = GetJavaObjectRef(callerHandle);
                InvokeSingleGameObjectMethod(globalRef, "OnCreate", callerRef);
            }
            InvokeZeroArgVoidMethod(globalRef, "OnCreate");
            InvokeZeroArgVoidMethod(globalRef, "OnPostCreate");
        }
    }

    return handle;
}

bool RuntimeJniBridge::SyncAndLoadMeshFromJavaField(RuntimeMeshObject& mo) {
    // SRC: ChromeEngine2.c:60371-60395 (FUN_1007b170: CMeshObject::OnInit calls vtable+0xf4 LoadMesh before OnCreate),
    //      60484-60530 (FUN_1007b390 -> FUN_10022c50), 61366-61456 (FUN_1007d000 sibling .scr anim sequences)
    if (!env_ || !meshObjectMeshNameField_ || !mo.javaGlobalRef) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject jmeshObj = env->GetObjectField(static_cast<jobject>(mo.javaGlobalRef),
                                           static_cast<jfieldID>(meshObjectMeshNameField_));
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        return false;
    }
    if (jmeshObj == nullptr) {
        return false;
    }
    const std::string meshName = JStringToStdString(env, static_cast<jstring>(jmeshObj));
    env->DeleteLocalRef(jmeshObj);
    if (meshName.empty()) {
        return false;
    }
    if (mo.meshAssetId != 0 && meshName == mo.meshPath) {
        return true;
    }

    mo.meshPath = meshName;
    std::string meshErr;
    const uint32_t assetId = LoadOrGetCached3da(meshName, meshErr);
    if (assetId == 0) {
        HandleJavaLog("WARN", "CMeshObject::OnInit LoadMesh failed for '" + meshName + "': " + meshErr);
        return false;
    }

    mo.meshAssetId = assetId;
    if (const auto* mesh = GetCached3da(assetId)) {
        // SRC: Original/ChromeEngine2.dll:0x1007bf20-0x1007bf30 (CModelObject vtable+0xf0 unconditionally copies CMesh+0x264 -> CControlObject+0x294 objectSize),
        //      ChromeEngine2.c:26883-26886 (FUN_100237b0 CMesh+0x264)
        mo.objectSize = mesh->mesh_size;
        mo.hiddenElements.assign(mesh->elements.size(), false);
        mo.elementCollisionEnabled.assign(mesh->elements.size(), true);
        mo.elementSkins.assign(mesh->elements.size(), std::string());
        mo.materialCulling.assign(mesh->materials.size(), 0);

        if (mo.anim.sequences.empty()) {
            std::filesystem::path siblingScr(meshName);
            siblingScr.replace_extension(".scr");
            LoadMeshAnimSeqFile(mo, siblingScr.string());
        }
        // SRC: ChromeEngine2.c:60371-60395 (FUN_1007b170 -> FUN_1007b390 LoadMesh registers collision on module)
        RegisterMeshCollisionInstance(mo);
        // SRC: ChromeEngine2.c:60428-60501 (FUN_1007b2a0 called from CMeshObject::LoadMesh FUN_1007b390)
        RegisterMeshBrokenGlass(mo);
    }
    return true;
}

void RuntimeJniBridge::RegisterMeshCollisionInstance(RuntimeMeshObject& mo) {
    // SRC: ChromeEngine2.c:60371-60395 (FUN_1007b170 CMeshObject::OnInit -> vtable+0xf4 LoadMesh FUN_1007b390),
    //      ChromeEngine2.c:19106/19301 (0x09), 99031/211413 (0x21), 177992 (0x2000), JavaChromeEngine/Enums/EFlags.java:11,29,41,63
    auto* mod = ResolveOwnerModule(&mo);
    if (!mod) {
        return;
    }
    if (mo.collisionInstanceId != 0u) {
        const size_t oldIdx = static_cast<size_t>(mo.collisionInstanceId - 1u);
        CHROME_VERIFY(oldIdx < mod->collisionWorld.instances.size(),
                      "RegisterMeshCollisionInstance: out-of-bounds collisionInstanceId");
        CHROME_VERIFY(mod->collisionWorld.instances[oldIdx].object_id == mo.handleId,
                      "RegisterMeshCollisionInstance: stale collisionInstanceId owner mismatch");
        mod->collisionWorld.instances[oldIdx].enabled = false;
        mo.collisionInstanceId = 0u;
    }
    const auto* mesh = GetCached3da(mo.meshAssetId);
    if (!mesh || !mesh->has_collision || mesh->collision.Empty()) {
        return;
    }
    const float sx = (mo.scale[0] != 0.0f) ? mo.scale[0] : 1.0f;
    const float sy = (mo.scale[1] != 0.0f) ? mo.scale[1] : 1.0f;
    const float sz = (mo.scale[2] != 0.0f) ? mo.scale[2] : 1.0f;
    const float worldMat[16] = {
        mo.basisRight[0] * sx,   mo.basisRight[1] * sx,   mo.basisRight[2] * sx,   0.0f,
        mo.basisUp[0] * sy,      mo.basisUp[1] * sy,      mo.basisUp[2] * sy,      0.0f,
        mo.basisForward[0] * sz, mo.basisForward[1] * sz, mo.basisForward[2] * sz, 0.0f,
        mo.worldPos[0],          mo.worldPos[1],          mo.worldPos[2],          1.0f
    };
    chrome::level::Runtime3daCollisionData copyColl = mesh->collision;
    const uint32_t collMeshIdx = mod->collisionWorld.AddCollisionMesh(std::move(copyColl));
    const bool blocksMove = (mo.flags & 0x0020u) != 0u;
    const bool blocksTrace = (mo.flags & 0x0008u) != 0u;
    const bool blocksFxParticle = (mo.flags & 0x2000u) != 0u;
    if (mod->collisionWorld.AddInstance(mo.handleId, false, collMeshIdx, worldMat, blocksMove, blocksTrace, blocksFxParticle)) {
        mo.collisionInstanceId = static_cast<uint32_t>(mod->collisionWorld.instances.size());
        SyncControlObjectCollision(mo);
    }
}

void RuntimeJniBridge::InitJavaObject(uint32_t handle) {
    // SRC: ChromeEngine2.c:60371-60395 (FUN_1007b170), 77947-77974 (FUN_1009fa30), JavaChromeEngine/GameObject.java:861-901
    auto* obj = FindObject(handle);
    if (!obj || obj->deletedInEngine || !obj->javaGlobalRef) {
        return;
    }

    // Sync MeshObject.MeshName and sibling .scr if modified in Java between CreateObjectNoInit() and InitObject()
    if (auto* mo = FindMeshObject(handle)) {
        SyncAndLoadMeshFromJavaField(*mo);
    }

    if (isLoadingModule_ && loadingModuleHandle_ != 0) {
        if (auto* loadingMod = FindModule(loadingModuleHandle_)) {
            loadingMod->pendingCreateIds.push_back(handle);
        }
        return;
    }

    void* globalRef = obj->javaGlobalRef;
    InvokeZeroArgVoidMethod(globalRef, "OnCreate");
    if (auto* refreshed = FindObject(handle); refreshed && !refreshed->deletedInEngine) {
        InvokeZeroArgVoidMethod(globalRef, "OnPostCreate");
    }
}

bool RuntimeJniBridge::DestroyJavaObject(uint32_t handle) {
    // SRC: ChromeEngine2.c:91295-91385 (FUN_100c6760, FUN_100c6810), GameObject.java:25-30, 169, 564 (RE-025)
    auto it = ownedObjects_.find(handle);
    if (it == ownedObjects_.end() || !it->second || it->second->deletedInEngine) {
        return false;
    }

    RuntimeGameObject* obj = it->second.get();
    const RuntimeHandleType objType = obj->handleType;

    // Module destruction order:
    // 1) Module.OnDestroy() FIRST (ChromeEngine2.c:239864-239879 FUN_101d0ac0 -> FUN_100a4e00 before CModule::~CModule),
    //    so e.g. ChromeModuleSingle.OnDestroy() can transfer Inventory objects to MenuModule via AcquireObjectModule.
    // 2) CModule::~CModule -> FUN_100c6810 (ChromeEngine2.c:91336-91383):
    //    Pass 1: OnDestroy() once on every child still owned by this module (ownerModuleHandle == handle).
    //    Pass 2: destroy every child still owned by this module (ownerModuleHandle == handle) and release subsystems.
    if (objType == RuntimeHandleType::Module) {
        if (auto* modRef = FindModule(handle); modRef && !modRef->deletedInEngine && !modRef->onDestroyCalled) {
            modRef->onDestroyCalled = true;
            InvokeHandler(handle, "OnDestroy");
        }

        auto* mod = FindModule(handle);
        std::vector<uint32_t> children;
        if (mod != nullptr) {
            children.reserve(mod->controlObjectIds.size() + mod->childObjectIds.size() + mod->spriteIds.size());
            for (uint32_t h : mod->controlObjectIds) children.push_back(h);
            for (uint32_t h : mod->childObjectIds) children.push_back(h);
            for (uint32_t h : mod->spriteIds) children.push_back(h);
        }

        // Pass 1: invoke OnDestroy once on every child still owned by this module (FUN_100c6810:91345-91353)
        for (uint32_t childH : children) {
            if (auto* ch = FindObject(childH);
                ch && !ch->deletedInEngine && !ch->onDestroyCalled && ch->ownerModuleHandle == handle) {
                ch->onDestroyCalled = true;
                InvokeHandler(childH, "OnDestroy");
            }
        }

        // Pass 2: destroy children still owned by this module (FUN_100c6810:91355-91378)
        for (uint32_t childH : children) {
            if (auto* ch = FindObject(childH);
                ch && !ch->deletedInEngine && ch->ownerModuleHandle == handle) {
                DestroyJavaObject(childH);
            }
        }

        mod = FindModule(handle);
        if (mod != nullptr) {
            // Free all RegisteredCallMethod handles owned by this module
            for (auto& rec : mod->registeredCallMethods) {
                if (rec && rec->handleId != 0) {
                    handles_.Free(rec->handleId);
                    rec->handleId = 0;
                }
            }
            mod->registeredCallMethods.clear();
            mod->timeHandlers.clear();
            mod->disabledTimeHandlers.clear();
            mod->spriteIds.clear();
            mod->spriteMgr.rootSprites.clear();
            // Destroy movie-owned virtual objects (0x167A, CMovieManager+0x370)
            // SRC: ChromeEngine2.c:227189-227193 (FUN_101bd940 CMovieManager::~CMovieManager)
            for (uint32_t vh : mod->movieVirtualObjectIds) {
                handles_.Free(vh);
                ownedObjects_.erase(vh);
            }
            mod->movieVirtualObjectIds.clear();
            mod->odeWorld.reset();
            mod->fxManager.reset();
            mod->pathMap = chrome::nav::RuntimePathMap{};
            mod->collisionWorld.Clear();
            mod->active = false;
        }
        // SRC: ChromeEngine2.c:17034 (CModule::~CModule -> FUN_101c7be0 stops waves owned by destroyed module)
        StopAllWavesForModule(handle);
        auto& activeList = gameState_.activeModuleHandles;
        activeList.erase(std::remove(activeList.begin(), activeList.end(), handle), activeList.end());
        if (callbacks_.onModuleDestroyed) {
            callbacks_.onModuleDestroyed(handle);
        }
    } else {
        // Invoke OnDestroy() once before clearing handles (GameObject.java:564, FUN_100c6810:91316)
        if (!obj->onDestroyCalled) {
            obj->onDestroyCalled = true;
            InvokeHandler(handle, "OnDestroy");
        }
    }

    // Re-lookup after Java callbacks in case of re-entrancy
    it = ownedObjects_.find(handle);
    if (it == ownedObjects_.end() || !it->second) {
        return false;
    }
    obj = it->second.get();
    obj->deletedInEngine = true;

    // Remove pending entries from CallOnFrameEnd (FUN_101d0e20) and CTimeHandlerManager (FUN_101d5340)
    RemoveObjectFromQueues(handle);
    DetachAllSoundsForObject(handle);

    if (objType == RuntimeHandleType::Sprite) {
        StopSpriteAvi(handle);
        RemoveSpriteFromTrees(handle);
    }

    if (auto* mo = FindMeshObject(handle)) {
        DeactivateMeshOdeBiped(*mo);
    }

    if (auto* co = FindControlObject(handle)) {
        CleanupControlObjectOdePhysics(*co);
        if (co->parentHandle != 0) {
            if (auto* parent = FindControlObject(co->parentHandle)) {
                auto& ch = parent->childHandles;
                ch.erase(std::remove(ch.begin(), ch.end(), handle), ch.end());
            }
            co->parentHandle = 0;
        }
        for (uint32_t childH : co->childHandles) {
            if (auto* child = FindControlObject(childH)) {
                if (child->parentHandle == handle) {
                    child->parentHandle = 0;
                }
            }
        }
        co->childHandles.clear();
    }

    if (obj->ownerModuleHandle != 0) {
        if (auto* mod = FindModule(obj->ownerModuleHandle)) {
            auto& coIds = mod->controlObjectIds;
            coIds.erase(std::remove(coIds.begin(), coIds.end(), handle), coIds.end());
            auto& dmIds = mod->dynamicMeshObjectIds;
            dmIds.erase(std::remove(dmIds.begin(), dmIds.end(), handle), dmIds.end());
            auto& bipIds = mod->activeOdeBipedHandles;
            bipIds.erase(std::remove(bipIds.begin(), bipIds.end(), handle), bipIds.end());
            auto& chIds = mod->childObjectIds;
            chIds.erase(std::remove(chIds.begin(), chIds.end(), handle), chIds.end());
            if (obj->uniqueId >= 0) {
                if (auto mapIt = mod->mapObjectIdToHandle.find(obj->uniqueId);
                    mapIt != mod->mapObjectIdToHandle.end() && mapIt->second == handle) {
                    mod->mapObjectIdToHandle.erase(mapIt);
                }
            }
            // SRC: ChromeEngine2.c:55113-55116 (CControlObject::~CControlObject -> FUN_10009630),
            //      55285-55291 (FUN_10058bb0 CControlObject::SetLevel -> FUN_10009630)
            if (auto* mo = FindMeshObject(handle); mo && mo->collisionInstanceId != 0u) {
                const size_t idx = static_cast<size_t>(mo->collisionInstanceId - 1u);
                CHROME_VERIFY(idx < mod->collisionWorld.instances.size(),
                              "DestroyJavaObject: out-of-bounds collisionInstanceId");
                CHROME_VERIFY(mod->collisionWorld.instances[idx].object_id == handle,
                              "DestroyJavaObject: collisionInstanceId owner mismatch");
                mod->collisionWorld.instances[idx].enabled = false;
                mo->collisionInstanceId = 0u;
            }
        }
        obj->ownerModuleHandle = 0;
    }

    if (gameState_.gameHandle == handle) {
        gameState_.gameHandle = 0;
    }

    if (env_ != nullptr) {
        JNIEnv* env = static_cast<JNIEnv*>(env_);
        if (obj->currentStateGlobalRef != nullptr) {
            env->DeleteGlobalRef(static_cast<jobject>(obj->currentStateGlobalRef));
            obj->currentStateGlobalRef = nullptr;
        }
        if (obj->javaGlobalRef != nullptr) {
            WriteThisIdToJava(obj->javaGlobalRef, 0);
            WriteDeletedInEngineToJava(obj->javaGlobalRef, true);
            env->DeleteGlobalRef(static_cast<jobject>(obj->javaGlobalRef));
            obj->javaGlobalRef = nullptr;
        }
    }

    handles_.Free(handle);
    ownedObjects_.erase(it);
    return true;
}

void RuntimeJniBridge::AcquireObjectModule(uint32_t sourceHandle, uint32_t targetHandle) {
    // SRC: JavaChromeEngine/GameObject.java:903-906 (this.AcquireObjectModule(sAcquiredObject)),
    //      ChromeEngine2.c:77886-77898 (FUN_1009f990 CGameObject::SetModule assigns m_pModule +0x5c and uniqueId +0x2c),
    //      ChromeEngine2.c:55284-55307 (FUN_10058bb0 CControlObject::SetLevel -> FUN_10009630:14426 clears +0x60)
    auto* self = FindObject(sourceHandle);
    auto* target = FindObject(targetHandle);
    if (!self || !target || target->deletedInEngine) {
        return;
    }
    if (target->handleType == RuntimeHandleType::Module) {
        return;
    }

    RuntimeModule* newMod = ResolveOwnerModule(self);
    RuntimeModule* oldMod = (target->ownerModuleHandle != 0) ? FindModule(target->ownerModuleHandle) : nullptr;
    if (newMod == oldMod) {
        return;
    }

    if (oldMod != nullptr) {
        auto& coIds = oldMod->controlObjectIds;
        coIds.erase(std::remove(coIds.begin(), coIds.end(), targetHandle), coIds.end());
        auto& dmIds = oldMod->dynamicMeshObjectIds;
        dmIds.erase(std::remove(dmIds.begin(), dmIds.end(), targetHandle), dmIds.end());
        auto& bipIds = oldMod->activeOdeBipedHandles;
        bipIds.erase(std::remove(bipIds.begin(), bipIds.end(), targetHandle), bipIds.end());
        auto& chIds = oldMod->childObjectIds;
        chIds.erase(std::remove(chIds.begin(), chIds.end(), targetHandle), chIds.end());
        if (target->handleType == RuntimeHandleType::Sprite) {
            auto& spIds = oldMod->spriteIds;
            spIds.erase(std::remove(spIds.begin(), spIds.end(), targetHandle), spIds.end());
            auto& roots = oldMod->spriteMgr.rootSprites;
            roots.erase(std::remove(roots.begin(), roots.end(), targetHandle), roots.end());
            if (oldMod->spriteMgr.capturedSpriteHandle == targetHandle) {
                oldMod->spriteMgr.capturedSpriteHandle = 0;
            }
        }
        if (target->uniqueId >= 0) {
            if (auto mapIt = oldMod->mapObjectIdToHandle.find(target->uniqueId);
                mapIt != oldMod->mapObjectIdToHandle.end() && mapIt->second == targetHandle) {
                oldMod->mapObjectIdToHandle.erase(mapIt);
            }
        }
        if (auto* mo = FindMeshObject(targetHandle); mo && mo->collisionInstanceId != 0u) {
            const size_t idx = static_cast<size_t>(mo->collisionInstanceId - 1u);
            CHROME_VERIFY(idx < oldMod->collisionWorld.instances.size(),
                          "AcquireObjectModule: out-of-bounds collisionInstanceId");
            CHROME_VERIFY(oldMod->collisionWorld.instances[idx].object_id == targetHandle,
                          "AcquireObjectModule: collisionInstanceId owner mismatch");
            oldMod->collisionWorld.instances[idx].enabled = false;
            mo->collisionInstanceId = 0u;
        }
    }

    if (auto* co = FindControlObject(targetHandle)) {
        // SRC: ChromeEngine2.c:55288-55290 (FUN_10058bb0 -> FUN_10009630:14426 clears +0x60 activeOnModule)
        co->activeOnModule = false;
    }

    target->ownerModuleHandle = (newMod != nullptr) ? newMod->handleId : 0u;
    if (newMod != nullptr) {
        // SRC: ChromeEngine2.c:77891-77896 (FUN_1009f990 allocates fresh uniqueId in target module)
        const int32_t newUniqueId = newMod->nextObjectId++;
        target->uniqueId = newUniqueId;
        newMod->mapObjectIdToHandle[newUniqueId] = targetHandle;

        if (target->handleType == RuntimeHandleType::GameObject ||
            target->handleType == RuntimeHandleType::Camera ||
            target->handleType == RuntimeHandleType::TrackCamera) {
            if (std::find(newMod->childObjectIds.begin(), newMod->childObjectIds.end(), targetHandle) ==
                newMod->childObjectIds.end()) {
                newMod->childObjectIds.push_back(targetHandle);
            }
        } else if (target->handleType == RuntimeHandleType::ControlObject ||
                   target->handleType == RuntimeHandleType::GroupObject ||
                   target->handleType == RuntimeHandleType::MeshObject ||
                   target->handleType == RuntimeHandleType::LightObject) {
            if (std::find(newMod->controlObjectIds.begin(), newMod->controlObjectIds.end(), targetHandle) ==
                newMod->controlObjectIds.end()) {
                newMod->controlObjectIds.push_back(targetHandle);
            }
            if (auto* mo = FindMeshObject(targetHandle); mo && !mo->isStaticMapMesh) {
                if (std::find(newMod->dynamicMeshObjectIds.begin(), newMod->dynamicMeshObjectIds.end(), targetHandle) ==
                    newMod->dynamicMeshObjectIds.end()) {
                    newMod->dynamicMeshObjectIds.push_back(targetHandle);
                }
                const bool hasActiveOrPendingRagdoll =
                    (mo->odeBipedRequested && !mo->odeBiped) ||
                    (mo->odeBiped && !mo->odeBiped->IsFrozen());
                if (hasActiveOrPendingRagdoll &&
                    std::find(newMod->activeOdeBipedHandles.begin(), newMod->activeOdeBipedHandles.end(), targetHandle) ==
                        newMod->activeOdeBipedHandles.end()) {
                    newMod->activeOdeBipedHandles.push_back(targetHandle);
                }
            }
        }
    }
}

bool RuntimeJniBridge::IsControlObjectActiveForRender(const RuntimeControlObject& co) const {
    // SRC: ChromeEngine2.c:20452-20469 (FUN_1001abe0 CLevel::Render queries CControlObjectGrid FUN_1000a940/FUN_1000abf0
    //      which only contains activeOnModule objects per FUN_100093d0:14292 / FUN_1000aee0:15478),
    //      ChromeEngine2.c:81415-81436 (FUN_100a4db0 DeactivateOnModule/DeactivateOnModuleAlways -> FUN_10009630:14427-14428),
    //      ChromeEngine2.c:55321-55333 (FUN_10058c70 renders attached non-grid children piVar1[0x92]==0 under an active ancestor),
    //      JavaChromeGame/Destroyable.java:328-330 (DeleteAttachedFXes + DetachFromParentAndKeepWorldPos + DeactivateOnModuleAlways hides exploded barrels)
    if (co.deletedInEngine) {
        return false;
    }
    if (co.activeOnModule) {
        return true;
    }
    uint32_t parentH = co.parentHandle;
    for (int depth = 0; parentH != 0u && depth < 64; ++depth) {
        const auto* parent = FindControlObject(parentH);
        if (!parent || parent->deletedInEngine) {
            return false;
        }
        if (parent->activeOnModule) {
            return true;
        }
        parentH = parent->parentHandle;
    }
    return false;
}

bool RuntimeJniBridge::InvokeGamePreInitialize(uint32_t gameHandle, const std::vector<std::string>& args) {
    // SRC: ChromeEngine2.c:237458 (FUN_101cce50), 240295 (callback ID 0x03 OnPreInitialize)
    if (env_ == nullptr || gameHandle == 0) {
        return false;
    }
    void* gameRef = GetJavaObjectRef(gameHandle);
    if (gameRef == nullptr) {
        return false;
    }
    gameState_.gameHandle = gameHandle;

    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(gameRef);
    jclass cls = env->GetObjectClass(obj);
    if (cls == nullptr) {
        return false;
    }
    jmethodID mid = env->GetMethodID(cls, "OnPreInitialize", "([Ljava/lang/String;)V");
    env->DeleteLocalRef(cls);
    if (mid == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        return false;
    }

    jclass strCls = env->FindClass("java/lang/String");
    jobjectArray jargs = env->NewObjectArray(static_cast<jsize>(args.size()), strCls, nullptr);
    for (size_t i = 0; i < args.size(); ++i) {
        jstring s = env->NewStringUTF(args[i].c_str());
        env->SetObjectArrayElement(jargs, static_cast<jsize>(i), s);
        env->DeleteLocalRef(s);
    }
    env->DeleteLocalRef(strCls);

    env->CallVoidMethod(obj, mid, jargs);
    env->DeleteLocalRef(jargs);
    if (env->ExceptionCheck() == JNI_TRUE) {
        RecordException("Game.OnPreInitialize([Ljava/lang/String;)V");
        return false;
    }
    return true;
}

bool RuntimeJniBridge::InvokeGameInitialize(uint32_t gameHandle) {
    // SRC: ChromeEngine2.c:237559 (FUN_101cce50), 240417 (callback ID 0x04 OnInitialize)
    void* gameRef = GetJavaObjectRef(gameHandle);
    return InvokeZeroArgVoidMethod(gameRef, "OnInitialize");
}

bool RuntimeJniBridge::InvokeGameOnFrame(uint32_t gameHandle) {
    // SRC: JavaChromeEngine/Game.java:162 (callback ID 0x01 OnFrame)
    void* gameRef = GetJavaObjectRef(gameHandle);
    return InvokeZeroArgVoidMethod(gameRef, "OnFrame");
}

bool RuntimeJniBridge::InvokeGameOnWindowActivate(uint32_t gameHandle, bool active) {
    // SRC: ChromeEngine2.c:237987-237995, 240376 (callback ID 0x58 OnWindowActivate)
    if (env_ == nullptr || gameHandle == 0) {
        return false;
    }
    void* gameRef = GetJavaObjectRef(gameHandle);
    if (gameRef == nullptr) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(gameRef);
    jclass cls = env->GetObjectClass(obj);
    if (cls == nullptr) {
        return false;
    }
    jmethodID mid = env->GetMethodID(cls, "OnWindowActivate", "(Z)V");
    env->DeleteLocalRef(cls);
    if (mid == nullptr || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        return false;
    }
    env->CallVoidMethod(obj, mid, active ? JNI_TRUE : JNI_FALSE);
    if (env->ExceptionCheck() == JNI_TRUE) {
        RecordException("Game.OnWindowActivate(Z)V");
        return false;
    }
    return true;
}

bool RuntimeJniBridge::InvokeZeroArgVoidMethod(void* jobj, const char* methodName) {
    if (env_ == nullptr || jobj == nullptr || methodName == nullptr) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(jobj);
    jclass cls = env->GetObjectClass(obj);
    if (cls == nullptr) {
        return false;
    }
    jmethodID mid = env->GetMethodID(cls, methodName, "()V");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        return false;
    }
    if (mid == nullptr) {
        return false;
    }
    env->CallVoidMethod(obj, mid);
    if (env->ExceptionCheck() == JNI_TRUE) {
        RecordException(methodName);
        return false;
    }
    return true;
}

bool RuntimeJniBridge::InvokeSingleGameObjectMethod(void* jobj, const char* methodName, void* argObj) {
    if (env_ == nullptr || jobj == nullptr || methodName == nullptr) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(jobj);
    jclass cls = env->GetObjectClass(obj);
    if (cls == nullptr) {
        return false;
    }
    jmethodID mid = env->GetMethodID(cls, methodName, "(LGameObject;)V");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        return false;
    }
    if (mid == nullptr) {
        return false;
    }
    env->CallVoidMethod(obj, mid, static_cast<jobject>(argObj));
    if (env->ExceptionCheck() == JNI_TRUE) {
        RecordException(methodName);
        return false;
    }
    return true;
}

void RuntimeJniBridge::HandleJavaLog(const char* level, const std::string& msg) {
    std::string entry = std::string("[") + (level ? level : "LOG") + "] " + msg;
    javaLogs_.push_back(entry);
    if (callbacks_.onJavaLog) {
        callbacks_.onJavaLog(level ? level : "LOG", msg);
    }
}

void RuntimeJniBridge::RecordException(const char* context) {
    if (env_ == nullptr) {
        return;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jthrowable exc = env->ExceptionOccurred();
    if (exc == nullptr) {
        return;
    }
    env->ExceptionClear();

    std::string desc = context ? std::string(context) + ": " : std::string();
    jclass throwableCls = env->GetObjectClass(exc);
    if (throwableCls != nullptr) {
        jmethodID toStr = env->GetMethodID(throwableCls, "toString", "()Ljava/lang/String;");
        if (toStr != nullptr) {
            jstring s = static_cast<jstring>(env->CallObjectMethod(exc, toStr));
            if (env->ExceptionCheck() == JNI_TRUE) {
                env->ExceptionClear();
            } else if (s != nullptr) {
                desc += JStringToStdString(env, s);
                env->DeleteLocalRef(s);
            }
        }
        env->DeleteLocalRef(throwableCls);
    }
    env->DeleteLocalRef(exc);
    unhandledExceptions_.push_back(desc);
    chrome::diag::RecordEvent("JavaExc", desc);
    HandleJavaLog("JAVA_EXCEPTION", desc);
}

RuntimeGameObject* RuntimeJniBridge::FindObject(uint32_t handle) const {
    auto type = handles_.GetType(handle);
    if (type == RuntimeHandleType::GameObject ||
        type == RuntimeHandleType::Module ||
        type == RuntimeHandleType::Sprite ||
        type == RuntimeHandleType::Camera ||
        type == RuntimeHandleType::TrackCamera ||
        type == RuntimeHandleType::ControlObject ||
        type == RuntimeHandleType::GroupObject ||
        type == RuntimeHandleType::MeshObject ||
        type == RuntimeHandleType::LightObject) {
        return static_cast<RuntimeGameObject*>(handles_.Resolve(handle));
    }
    return nullptr;
}

RuntimeControlObject* RuntimeJniBridge::FindControlObject(uint32_t handle) const {
    // SRC: JavaChromeEngine/Camera.java:2 (Camera extends GameObject), RE-027 §3
    auto type = handles_.GetType(handle);
    if (type == RuntimeHandleType::ControlObject ||
        type == RuntimeHandleType::GroupObject ||
        type == RuntimeHandleType::MeshObject ||
        type == RuntimeHandleType::LightObject) {
        return static_cast<RuntimeControlObject*>(handles_.Resolve(handle));
    }
    return nullptr;
}

RuntimeModule* RuntimeJniBridge::FindModule(uint32_t handle) const {
    return static_cast<RuntimeModule*>(handles_.Resolve(handle, RuntimeHandleType::Module));
}

RuntimeSprite* RuntimeJniBridge::FindSprite(uint32_t handle) const {
    return static_cast<RuntimeSprite*>(handles_.Resolve(handle, RuntimeHandleType::Sprite));
}

RuntimeParseNode* RuntimeJniBridge::FindParseNode(uint32_t handle) const {
    return static_cast<RuntimeParseNode*>(handles_.Resolve(handle, RuntimeHandleType::ParseKeyword));
}

uint32_t RuntimeJniBridge::RegisterFileChunk(std::unique_ptr<RuntimeFileChunk> chunk) {
    // SRC: ChromeEngine2.c:75550-75856, docs/re/RE-029-save-load-and-quicksave.md §3.3
    if (!chunk) return 0;
    const uint32_t handle = handles_.Allocate(chunk.get(), RuntimeHandleType::FileChunk);
    chunk->SetHandleId(handle);
    ownedFileChunks_[handle] = std::move(chunk);
    return handle;
}

RuntimeFileChunk* RuntimeJniBridge::FindFileChunk(uint32_t handle) const {
    return static_cast<RuntimeFileChunk*>(handles_.Resolve(handle, RuntimeHandleType::FileChunk));
}

bool RuntimeJniBridge::DestroyFileChunk(uint32_t handle) {
    auto it = ownedFileChunks_.find(handle);
    if (it == ownedFileChunks_.end()) {
        return false;
    }
    if (it->second) {
        it->second->Close();
    }
    handles_.Free(handle);
    ownedFileChunks_.erase(it);
    return true;
}

RuntimeFileChunk* RuntimeJniBridge::FindFileChunkFromJava(void* fileChunkObj) const {
    if (!env_ || !fileChunkObj || !fileChunkCppIdField_) {
        return nullptr;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    const jint handle = env->GetIntField(static_cast<jobject>(fileChunkObj),
                                         static_cast<jfieldID>(fileChunkCppIdField_));
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        return nullptr;
    }
    if (handle <= 0) {
        return nullptr;
    }
    return FindFileChunk(static_cast<uint32_t>(handle));
}

void* RuntimeJniBridge::CreateJavaFileChunk(uint32_t handleId) const {
    // SRC: ChromeEngine2.c:75840-75848 (FUN_1009ca60: allocate Java FileChunk and set nCPPID)
    if (!env_ || !fileChunkClassRef_ || !fileChunkCtor_ || !fileChunkCppIdField_) {
        return nullptr;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = env->NewObject(static_cast<jclass>(fileChunkClassRef_),
                                 static_cast<jmethodID>(fileChunkCtor_));
    if (!obj || env->ExceptionCheck() == JNI_TRUE) {
        if (env->ExceptionCheck() == JNI_TRUE) env->ExceptionClear();
        return nullptr;
    }
    env->SetIntField(obj, static_cast<jfieldID>(fileChunkCppIdField_), static_cast<jint>(handleId));
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
    }
    return obj;
}

bool RuntimeJniBridge::WriteFileChunkCppIdToJava(void* fileChunkObj, uint32_t handleId) const {
    if (!env_ || !fileChunkObj || !fileChunkCppIdField_) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    env->SetIntField(static_cast<jobject>(fileChunkObj),
                     static_cast<jfieldID>(fileChunkCppIdField_),
                     static_cast<jint>(handleId));
    if (env->ExceptionCheck() == JNI_TRUE) {
        env->ExceptionClear();
        return false;
    }
    return true;
}

void* RuntimeJniBridge::GetJavaObjectRef(uint32_t handle) const {
    auto* obj = FindObject(handle);
    return obj ? obj->javaGlobalRef : nullptr;
}

bool RuntimeJniBridge::QueryDefaultNewSetStateFlag(bool& outValue, std::string& outError) {
    if (env_ == nullptr || gameObjectNewSetStateField_ == nullptr) {
        outError = "GameObject.bNewSetState field not cached.";
        return false;
    }
    const uint32_t h = CreateJavaObject("GameObject", false, 0, outError);
    if (h == 0) {
        return false;
    }
    JNIEnv* env = static_cast<JNIEnv*>(env_);
    jobject obj = static_cast<jobject>(GetJavaObjectRef(h));
    const jboolean val = env->GetBooleanField(obj, static_cast<jfieldID>(gameObjectNewSetStateField_));
    outValue = (val == JNI_TRUE);
    return true;
}

namespace {

std::string NormalizeMaterialRegistryKey(const std::string& rawName) {
    std::string out = rawName;
    for (char& c : out) {
        if (c == '/') c = '\\';
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

} // namespace

int32_t RuntimeJniBridge::MaterialLoad(const std::string& rawPath) {
    // SRC: ChromeEngine2.c:292472-292540 (FUN_10225780: CMaterialManager::Load — shared m_nID +0x15c, refCount +0x16c)
    if (rawPath.empty()) return -1;
    const std::string key = NormalizeMaterialRegistryKey(rawPath);
    if (auto it = materialNameToId_.find(key); it != materialNameToId_.end()) {
        if (auto eit = materialEntries_.find(it->second); eit != materialEntries_.end()) {
            ++eit->second.refCount;
            return eit->second.materialId;
        }
    }
    RuntimeMaterialEntry entry{};
    entry.materialId = nextMaterialId_++;
    entry.uniqueId = nextMaterialUniqueId_++;
    entry.refCount = 1;
    entry.canonicalName = key;
    entry.rawPath = rawPath;
    materialNameToId_[key] = entry.materialId;
    materialEntries_[entry.materialId] = std::move(entry);
    return materialNameToId_[key];
}

int32_t RuntimeJniBridge::MaterialGetID(const std::string& name) {
    // SRC: ChromeEngine2.c:292630-292680 (FUN_10225990: CMaterialManager::GetID — deterministic m_nID +0x15c)
    if (name.empty()) return -1;
    const std::string key = NormalizeMaterialRegistryKey(name);
    if (auto it = materialNameToId_.find(key); it != materialNameToId_.end()) {
        return it->second;
    }
    RuntimeMaterialEntry entry{};
    entry.materialId = nextMaterialId_++;
    entry.uniqueId = nextMaterialUniqueId_++;
    entry.refCount = 0;
    entry.canonicalName = key;
    entry.rawPath = name;
    materialNameToId_[key] = entry.materialId;
    materialEntries_[entry.materialId] = std::move(entry);
    return materialNameToId_[key];
}

void RuntimeJniBridge::MaterialFree(int32_t materialId) {
    // SRC: ChromeEngine2.c:292550-292615 (FUN_102258a0: decrement refCount +0x16c while preserving stable m_nID)
    if (auto it = materialEntries_.find(materialId); it != materialEntries_.end()) {
        if (it->second.refCount > 0) {
            --it->second.refCount;
        }
    }
}

void RuntimeJniBridge::MaterialFreeAll() {
    // SRC: ChromeEngine2.c:292550-292615 (reset refcounts without invalidating deterministic IDs)
    for (auto& [id, entry] : materialEntries_) {
        (void)id;
        entry.refCount = 0;
    }
}

std::string RuntimeJniBridge::MaterialNameById(int32_t materialId) const {
    if (auto it = materialEntries_.find(materialId); it != materialEntries_.end()) {
        return it->second.canonicalName;
    }
    return {};
}

} // namespace chrome::jvm
