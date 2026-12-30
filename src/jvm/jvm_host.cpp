#include "jvm/jvm_host.h"

#include "core/diagnostics.h"
#include "jvm/code_inf_loader.h"
#include "level/zip_reader.h"

#include <jni.h>
#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace chrome::jvm {

namespace {

using CreateJavaVMFn = jint(JNICALL*)(JavaVM**, void**, void*);

JvmNativeCallbacks g_nativeCallbacks{};

void JNICALL NativeSetScreenParams(JNIEnv* /*env*/, jobject /*thiz*/,
                                   jint width, jint height, jint bpp, jint inWindow) {
    if (g_nativeCallbacks.onSetScreenParams) {
        g_nativeCallbacks.onSetScreenParams(static_cast<int32_t>(width),
                                            static_cast<int32_t>(height),
                                            static_cast<int32_t>(bpp),
                                            inWindow != 0);
    }
}

void JNICALL NativeSetGameName(JNIEnv* env, jobject /*thiz*/, jstring name) {
    if (!g_nativeCallbacks.onSetGameName || name == nullptr) {
        return;
    }
    const char* utf = env->GetStringUTFChars(name, nullptr);
    if (utf != nullptr) {
        std::string gameName(utf);
        env->ReleaseStringUTFChars(name, utf);
        g_nativeCallbacks.onSetGameName(gameName);
    }
}

void JNICALL NativeGoDedicatedServer(JNIEnv* /*env*/, jobject /*thiz*/) {
    if (g_nativeCallbacks.onGoDedicatedServer) {
        g_nativeCallbacks.onGoDedicatedServer();
    }
}

jboolean JNICALL NativeIsGameInEditor(JNIEnv* /*env*/, jclass /*clazz*/) {
    if (g_nativeCallbacks.onIsGameInEditor) {
        return g_nativeCallbacks.onIsGameInEditor() ? JNI_TRUE : JNI_FALSE;
    }
    return JNI_FALSE;
}

std::filesystem::path TryEnvJvmPath(const char* envName, bool appendServerJvm) {
    const char* value = std::getenv(envName);
    if (value == nullptr || value[0] == '\0') {
        return {};
    }
    std::filesystem::path p(value);
    if (appendServerJvm) {
        p /= "bin";
        p /= "server";
        p /= "jvm.dll";
    }
    if (std::filesystem::exists(p)) {
        return p;
    }
    return {};
}

std::filesystem::path ScanJdkParentDir(const std::filesystem::path& parentDir) {
    std::error_code ec;
    if (!std::filesystem::exists(parentDir, ec) || !std::filesystem::is_directory(parentDir, ec)) {
        return {};
    }
    std::vector<std::filesystem::path> candidates;
    for (const auto& entry : std::filesystem::directory_iterator(parentDir, ec)) {
        if (!entry.is_directory(ec)) {
            continue;
        }
        const std::filesystem::path jvmDll = entry.path() / "bin" / "server" / "jvm.dll";
        if (std::filesystem::exists(jvmDll, ec)) {
            candidates.push_back(jvmDll);
        }
    }
    if (candidates.empty()) {
        return {};
    }
    // Prefer deterministic order (e.g., JDK 21 before newer previews or sorted ascending)
    std::sort(candidates.begin(), candidates.end());
    return candidates.front();
}

} // namespace

RuntimeJvmHost::~RuntimeJvmHost() {
    Shutdown();
}

std::filesystem::path RuntimeJvmHost::DiscoverJvmDll(const std::filesystem::path& gameDir,
                                                     const std::filesystem::path& explicitPath) {
    std::error_code ec;
    if (!explicitPath.empty() && std::filesystem::exists(explicitPath, ec)) {
        return explicitPath;
    }

    if (auto p = TryEnvJvmPath("CHROME64_JVM_DLL", false); !p.empty()) {
        return p;
    }

    // Prefer bundled 64-bit runtime (jre64/) next to Chrome64.exe before system JAVA_HOME
    // so an older/32-bit system JAVA_HOME cannot break plug-and-play releases.
    if (!gameDir.empty()) {
        const std::filesystem::path localJre = gameDir / "jre64" / "bin" / "server" / "jvm.dll";
        if (std::filesystem::exists(localJre, ec)) {
            return localJre;
        }
    }

    if (auto p = TryEnvJvmPath("JAVA_HOME", true); !p.empty()) {
        return p;
    }

    const std::filesystem::path standardRoots[] = {
        "C:/Program Files/Eclipse Adoptium",
        "C:/Program Files/Java",
        "C:/Program Files/Microsoft",
        "C:/Program Files/BellSoft",
        "C:/Program Files/Zulu",
    };
    for (const auto& root : standardRoots) {
        if (auto p = ScanJdkParentDir(root); !p.empty()) {
            return p;
        }
    }

    return {};
}

bool RuntimeJvmHost::Initialize(const JvmHostConfig& config,
                                const JvmNativeCallbacks& callbacks,
                                std::string& outError) {
    Shutdown();

    javaClassesDir_ = config.javaClassesDir;
    javaClassesPacked_ = config.javaClassesPacked;
    packedMode_ = config.packedMode;
    g_nativeCallbacks = callbacks;

    // 1. Load <JavaClassesPacked>_inf.pak manifest when in packed mode
    if (packedMode_) {
        const std::filesystem::path infPath =
            config.gameDir / (javaClassesPacked_ + "_inf.pak");
        if (!LoadCodeInfManifest(infPath, registeredClasses_, outError)) {
            return false;
        }
    }

    // 2. Locate and dynamically load 64-bit jvm.dll
    const std::filesystem::path jvmDllPath = DiscoverJvmDll(config.gameDir, config.explicitJvmDllPath);
    if (jvmDllPath.empty()) {
        outError = "64-bit jvm.dll not found. Set CHROME64_JVM_DLL or JAVA_HOME, or install a 64-bit JDK/JRE.";
        return false;
    }

    // Add <jdk>/bin to DLL search directory so jvm.dll resolves sibling runtime DLLs cleanly
    const std::filesystem::path jdkBinDir = jvmDllPath.parent_path().parent_path();
    SetDllDirectoryA(jdkBinDir.string().c_str());
    HMODULE mod = LoadLibraryExA(jvmDllPath.string().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    SetDllDirectoryA(nullptr);

    if (mod == nullptr) {
        const DWORD errCode = GetLastError();
        outError = "LoadLibraryExA failed for '" + jvmDllPath.string() +
                   "' (Win32 error " + std::to_string(errCode) + "). Ensure this is a 64-bit jvm.dll.";
        return false;
    }
    jvmModule_ = static_cast<void*>(mod);
    loadedJvmDllPath_ = jvmDllPath;

    auto createJavaVM = reinterpret_cast<CreateJavaVMFn>(GetProcAddress(mod, "JNI_CreateJavaVM"));
    if (createJavaVM == nullptr) {
        outError = "GetProcAddress('JNI_CreateJavaVM') failed in " + jvmDllPath.string();
        Shutdown();
        return false;
    }

    // 3. Build JVM options (-Djava.class.path=<gameDir>\code.pak, -Xmx512m)
    const std::filesystem::path classPathTarget =
        packedMode_ ? (config.gameDir / (javaClassesPacked_ + ".pak"))
                    : (config.gameDir / javaClassesDir_);

    std::error_code ec;
    if (!std::filesystem::exists(classPathTarget, ec)) {
        outError = "Java classpath target does not exist: " + classPathTarget.string();
        Shutdown();
        return false;
    }

    std::string classPathOpt = "-Djava.class.path=" + classPathTarget.string();
    // TODO(RE): Verify FUN_100c2120 (exact JVM heap/memory flags from original ChromeEngine2.dll)
    std::string maxHeapOpt = "-Xmx512m";

    JavaVMOption options[2] = {};
    options[0].optionString = classPathOpt.data();
    options[1].optionString = maxHeapOpt.data();

    JavaVMInitArgs vmArgs{};
    vmArgs.version = JNI_VERSION_1_8;
    vmArgs.nOptions = 2;
    vmArgs.options = options;
    vmArgs.ignoreUnrecognized = JNI_TRUE;

    JavaVM* createdVm = nullptr;
    void* createdEnv = nullptr;
    const jint res = createJavaVM(&createdVm, &createdEnv, &vmArgs);
    if (res != JNI_OK || createdVm == nullptr || createdEnv == nullptr) {
        outError = "JNI_CreateJavaVM failed with code " + std::to_string(res);
        Shutdown();
        return false;
    }

    vm_ = createdVm;
    env_ = static_cast<JNIEnv*>(createdEnv);

    SetupClassLoader();

    // 4. Patch SGController.class in-memory before any game class loads it (JDK-6260652 fix)
    // SRC: JavaChromeEngine/SGController.java:829, docs/re/RE-029-save-load-and-quicksave.md §4.5
    if (!PatchSGControllerClass(classPathTarget, outError)) {
        Shutdown();
        return false;
    }

    // 5. Register minimal Game natives only when explicitly requested (e.g. standalone RE-002 bootstrap test).
    // Full Game + engine natives are registered by RuntimeJniBridge::Initialize without duplicate registration.
    const bool hasMinimalCallbacks =
        static_cast<bool>(callbacks.onSetScreenParams) ||
        static_cast<bool>(callbacks.onSetGameName) ||
        static_cast<bool>(callbacks.onGoDedicatedServer) ||
        static_cast<bool>(callbacks.onIsGameInEditor);
    if (config.registerMinimalGameNatives || hasMinimalCallbacks) {
        if (!RegisterGameNatives(outError)) {
            Shutdown();
            return false;
        }
    }

    return true;
}

bool RuntimeJvmHost::PatchSGControllerClass(const std::filesystem::path& classPathTarget,
                                            std::string& outError) {
    // SRC: JavaChromeEngine/SGController.java:829, docs/re/RE-029-save-load-and-quicksave.md §4.5
    // Original JDK 1.4 bytecode in SGController.SaveObjectsTable:
    //   List listObjs = Arrays.asList(aObjs);
    //   Collections.sort(listObjs);
    //   aObjs = (GameObject[])listObjs.toArray(); // throws ClassCastException on JDK 21 (JDK-6260652)
    // Because Arrays.asList(aObjs) wraps aObjs in-place, NOP-ing the redundant toArray()+checkcast+astore
    // preserves exact sorting semantics without modifying Original/code.pak on disk.
    sgControllerPatched_ = false;
    if (env_ == nullptr) {
        outError = "JNIEnv is null during PatchSGControllerClass.";
        return false;
    }

    std::vector<uint8_t> classBytes;
    if (packedMode_) {
        chrome::level::RuntimeZipArchive archive;
        if (!archive.Open(classPathTarget, outError)) {
            outError = "PatchSGControllerClass: failed to open " + classPathTarget.string() + ": " + outError;
            return false;
        }
        const auto* entry = archive.FindEntry("SGController.class", false);
        if (!entry) {
            // Minimal test classpaths without SGController.class are allowed to skip
            return true;
        }
        if (!archive.ExtractEntry(*entry, classBytes, outError)) {
            outError = "PatchSGControllerClass: failed to extract SGController.class: " + outError;
            return false;
        }
    } else {
        const std::filesystem::path clsPath = classPathTarget / "SGController.class";
        std::error_code ec;
        if (!std::filesystem::exists(clsPath, ec)) {
            return true;
        }
        std::ifstream in(clsPath, std::ios::binary | std::ios::ate);
        if (!in.is_open()) {
            outError = "PatchSGControllerClass: failed to open " + clsPath.string();
            return false;
        }
        const std::streamsize sz = in.tellg();
        in.seekg(0, std::ios::beg);
        classBytes.resize(static_cast<size_t>(sz));
        if (sz > 0 && !in.read(reinterpret_cast<char*>(classBytes.data()), sz)) {
            outError = "PatchSGControllerClass: failed to read " + clsPath.string();
            return false;
        }
    }

    auto readU16BE = [&](size_t& off, uint16_t& out) -> bool {
        if (off + 2 > classBytes.size()) return false;
        out = static_cast<uint16_t>((static_cast<uint16_t>(classBytes[off]) << 8) | classBytes[off + 1]);
        off += 2;
        return true;
    };
    auto readU32BE = [&](size_t& off, uint32_t& out) -> bool {
        if (off + 4 > classBytes.size()) return false;
        out = (static_cast<uint32_t>(classBytes[off]) << 24) |
              (static_cast<uint32_t>(classBytes[off + 1]) << 16) |
              (static_cast<uint32_t>(classBytes[off + 2]) << 8) |
              static_cast<uint32_t>(classBytes[off + 3]);
        off += 4;
        return true;
    };

    size_t off = 0;
    uint32_t magic = 0;
    uint16_t minorVer = 0, majorVer = 0, cpCount = 0;
    if (!readU32BE(off, magic) || magic != 0xCAFEBABEu ||
        !readU16BE(off, minorVer) || !readU16BE(off, majorVer) || !readU16BE(off, cpCount)) {
        outError = "PatchSGControllerClass: invalid Java class file header.";
        return false;
    }

    std::unordered_map<uint16_t, std::string> utf8Map;
    std::unordered_map<uint16_t, uint16_t> classNameIdxMap;
    std::unordered_map<uint16_t, std::pair<uint16_t, uint16_t>> ifaceMethodMap;
    std::unordered_map<uint16_t, std::pair<uint16_t, uint16_t>> nameAndTypeMap;

    for (uint16_t idx = 1; idx < cpCount; ++idx) {
        if (off >= classBytes.size()) {
            outError = "PatchSGControllerClass: truncated constant pool.";
            return false;
        }
        const uint8_t tag = classBytes[off++];
        switch (tag) {
            case 1: { // CONSTANT_Utf8
                uint16_t len = 0;
                if (!readU16BE(off, len) || off + len > classBytes.size()) return false;
                utf8Map[idx] = std::string(reinterpret_cast<const char*>(classBytes.data() + off), len);
                off += len;
                break;
            }
            case 3: // CONSTANT_Integer
            case 4: // CONSTANT_Float
                off += 4;
                break;
            case 5: // CONSTANT_Long
            case 6: // CONSTANT_Double
                off += 8;
                ++idx;
                break;
            case 7: { // CONSTANT_Class
                uint16_t nameIdx = 0;
                if (!readU16BE(off, nameIdx)) return false;
                classNameIdxMap[idx] = nameIdx;
                break;
            }
            case 8:  // CONSTANT_String
            case 16: // CONSTANT_MethodType
                off += 2;
                break;
            case 9:  // CONSTANT_Fieldref
            case 10: // CONSTANT_Methodref
                off += 4;
                break;
            case 11: { // CONSTANT_InterfaceMethodref
                uint16_t cIdx = 0, ntIdx = 0;
                if (!readU16BE(off, cIdx) || !readU16BE(off, ntIdx)) return false;
                ifaceMethodMap[idx] = {cIdx, ntIdx};
                break;
            }
            case 12: { // CONSTANT_NameAndType
                uint16_t nIdx = 0, dIdx = 0;
                if (!readU16BE(off, nIdx) || !readU16BE(off, dIdx)) return false;
                nameAndTypeMap[idx] = {nIdx, dIdx};
                break;
            }
            case 15: // CONSTANT_MethodHandle
                off += 3;
                break;
            case 18: // CONSTANT_InvokeDynamic
                off += 4;
                break;
            default:
                outError = "PatchSGControllerClass: unknown constant pool tag " + std::to_string(tag);
                return false;
        }
    }

    uint16_t toArrayIfaceIdx = 0;
    for (const auto& [idx, pair] : ifaceMethodMap) {
        auto cit = classNameIdxMap.find(pair.first);
        auto ntit = nameAndTypeMap.find(pair.second);
        if (cit == classNameIdxMap.end() || ntit == nameAndTypeMap.end()) continue;
        if (utf8Map[cit->second] == "java/util/List" &&
            utf8Map[ntit->second.first] == "toArray" &&
            utf8Map[ntit->second.second] == "()[Ljava/lang/Object;") {
            toArrayIfaceIdx = idx;
            break;
        }
    }

    uint16_t gameObjArrClassIdx = 0;
    for (const auto& [idx, nameIdx] : classNameIdxMap) {
        if (utf8Map[nameIdx] == "[LGameObject;") {
            gameObjArrClassIdx = idx;
            break;
        }
    }

    // Skip access_flags, this_class, super_class, interfaces, fields
    uint16_t accessFlags = 0, thisCls = 0, superCls = 0, ifaceCount = 0, fieldCount = 0;
    if (!readU16BE(off, accessFlags) || !readU16BE(off, thisCls) ||
        !readU16BE(off, superCls) || !readU16BE(off, ifaceCount)) {
        outError = "PatchSGControllerClass: truncated class body.";
        return false;
    }
    off += static_cast<size_t>(ifaceCount) * 2u;
    if (!readU16BE(off, fieldCount)) return false;
    for (uint16_t f = 0; f < fieldCount; ++f) {
        uint16_t fAcc = 0, fName = 0, fDesc = 0, attrCount = 0;
        if (!readU16BE(off, fAcc) || !readU16BE(off, fName) ||
            !readU16BE(off, fDesc) || !readU16BE(off, attrCount)) return false;
        for (uint16_t a = 0; a < attrCount; ++a) {
            uint16_t aName = 0;
            uint32_t aLen = 0;
            if (!readU16BE(off, aName) || !readU32BE(off, aLen)) return false;
            off += aLen;
        }
    }

    uint16_t methodCount = 0;
    if (!readU16BE(off, methodCount)) return false;

    int matchCount = 0;
    const uint8_t toArrHi = static_cast<uint8_t>((toArrayIfaceIdx >> 8) & 0xFFu);
    const uint8_t toArrLo = static_cast<uint8_t>(toArrayIfaceIdx & 0xFFu);
    const uint8_t arrClsHi = static_cast<uint8_t>((gameObjArrClassIdx >> 8) & 0xFFu);
    const uint8_t arrClsLo = static_cast<uint8_t>(gameObjArrClassIdx & 0xFFu);

    for (uint16_t m = 0; m < methodCount; ++m) {
        uint16_t mAcc = 0, mName = 0, mDesc = 0, attrCount = 0;
        if (!readU16BE(off, mAcc) || !readU16BE(off, mName) ||
            !readU16BE(off, mDesc) || !readU16BE(off, attrCount)) return false;
        const bool isTargetMethod = (utf8Map[mName] == "SaveObjectsTable");
        for (uint16_t a = 0; a < attrCount; ++a) {
            uint16_t aName = 0;
            uint32_t aLen = 0;
            if (!readU16BE(off, aName) || !readU32BE(off, aLen)) return false;
            const size_t attrStart = off;
            if (isTargetMethod && utf8Map[aName] == "Code" && toArrayIfaceIdx != 0 && gameObjArrClassIdx != 0) {
                size_t codeOff = attrStart;
                uint16_t maxStack = 0, maxLocals = 0;
                uint32_t codeLen = 0;
                if (readU16BE(codeOff, maxStack) && readU16BE(codeOff, maxLocals) && readU32BE(codeOff, codeLen)) {
                    const size_t codeStart = codeOff;
                    const size_t codeEnd = std::min(classBytes.size(), codeStart + static_cast<size_t>(codeLen));
                    for (size_t i = codeStart; i + 8 < codeEnd; ++i) {
                        // Look for: invokeinterface <List.toArray> 1 0  (0xB9 hi lo 0x01 0x00)
                        //           checkcast <[LGameObject;>           (0xC0 hi lo)
                        if (classBytes[i] == 0xB9u &&
                            classBytes[i + 1] == toArrHi &&
                            classBytes[i + 2] == toArrLo &&
                            classBytes[i + 3] == 0x01u &&
                            classBytes[i + 4] == 0x00u &&
                            classBytes[i + 5] == 0xC0u &&
                            classBytes[i + 6] == arrClsHi &&
                            classBytes[i + 7] == arrClsLo) {
                            // Preceding aload_N (1 B: 0x2A..0x2D) or aload idx (2 B: 0x19 idx)
                            size_t patchBegin = i;
                            if (i >= codeStart + 2 && classBytes[i - 2] == 0x19u) {
                                patchBegin = i - 2;
                            } else if (i >= codeStart + 1 && classBytes[i - 1] >= 0x2Au && classBytes[i - 1] <= 0x2Du) {
                                patchBegin = i - 1;
                            } else {
                                continue;
                            }
                            // Following astore_N (1 B: 0x4B..0x4E) or astore idx (2 B: 0x3A idx)
                            size_t patchEnd = i + 8;
                            if (patchEnd + 1 < codeEnd && classBytes[patchEnd] == 0x3Au) {
                                patchEnd += 2;
                            } else if (patchEnd < codeEnd && classBytes[patchEnd] >= 0x4Bu && classBytes[patchEnd] <= 0x4Eu) {
                                patchEnd += 1;
                            } else {
                                continue;
                            }
                            for (size_t p = patchBegin; p < patchEnd; ++p) {
                                classBytes[p] = 0x00u; // NOP
                            }
                            ++matchCount;
                        }
                    }
                }
            }
            off = attrStart + aLen;
        }
    }

    CHROME_VERIFY(matchCount == 1, "RE-029: expected exactly 1 JDK-6260652 bytecode site in SGController.SaveObjectsTable");

    jclass clClass = env_->FindClass("java/lang/ClassLoader");
    jmethodID getSysCl = clClass ? env_->GetStaticMethodID(clClass, "getSystemClassLoader", "()Ljava/lang/ClassLoader;") : nullptr;
    jobject sysCl = (clClass && getSysCl) ? env_->CallStaticObjectMethod(clClass, getSysCl) : nullptr;
    if (env_->ExceptionCheck() == JNI_TRUE || !sysCl) {
        if (env_->ExceptionCheck() == JNI_TRUE) env_->ExceptionClear();
        if (clClass) env_->DeleteLocalRef(clClass);
        outError = "PatchSGControllerClass: failed to obtain system ClassLoader.";
        return false;
    }

    jclass definedCls = env_->DefineClass(
        "SGController",
        sysCl,
        reinterpret_cast<const jbyte*>(classBytes.data()),
        static_cast<jsize>(classBytes.size()));
    const bool hasExc = (env_->ExceptionCheck() == JNI_TRUE);
    if (hasExc) {
        env_->ExceptionClear();
    }
    env_->DeleteLocalRef(sysCl);
    env_->DeleteLocalRef(clClass);
    if (definedCls) {
        env_->DeleteLocalRef(definedCls);
    }

    CHROME_VERIFY(definedCls != nullptr && !hasExc, "RE-029: JNI DefineClass('SGController') failed");
    sgControllerPatched_ = true;
    return true;
}

bool RuntimeJvmHost::RegisterGameNatives(std::string& outError) {
    if (env_ == nullptr) {
        outError = "JNIEnv is null during RegisterGameNatives.";
        return false;
    }

    jclass gameClass = env_->FindClass("Game");
    if (gameClass == nullptr || env_->ExceptionCheck() == JNI_TRUE) {
        if (env_->ExceptionCheck() == JNI_TRUE) {
            env_->ExceptionClear();
        }
        outError = "JNI FindClass('Game') failed. Check code.pak classpath.";
        return false;
    }

    static JNINativeMethod kGameMethods[] = {
        {const_cast<char*>("SetScreenParams"), const_cast<char*>("(IIII)V"),
         reinterpret_cast<void*>(&NativeSetScreenParams)},
        {const_cast<char*>("SetGameName"), const_cast<char*>("(Ljava/lang/String;)V"),
         reinterpret_cast<void*>(&NativeSetGameName)},
        {const_cast<char*>("GoDedicatedServer"), const_cast<char*>("()V"),
         reinterpret_cast<void*>(&NativeGoDedicatedServer)},
        {const_cast<char*>("IsGameInEditor"), const_cast<char*>("()Z"),
         reinterpret_cast<void*>(&NativeIsGameInEditor)},
    };

    const jint regRes = env_->RegisterNatives(
        gameClass, kGameMethods, static_cast<jint>(std::size(kGameMethods)));
    env_->DeleteLocalRef(gameClass);

    if (regRes != JNI_OK || env_->ExceptionCheck() == JNI_TRUE) {
        if (env_->ExceptionCheck() == JNI_TRUE) {
            env_->ExceptionClear();
        }
        outError = "JNI RegisterNatives on 'Game' failed with code " + std::to_string(regRes);
        return false;
    }

    nativesRegistered_ = true;
    return true;
}

void RuntimeJvmHost::SetupClassLoader() {
    CHROME_STUB("CScriptManager::SetupClassLoader");
}

bool RuntimeJvmHost::HasClass(const char* className) const {
    if (env_ == nullptr || className == nullptr) {
        return false;
    }
    jclass cls = env_->FindClass(className);
    if (env_->ExceptionCheck() == JNI_TRUE) {
        env_->ExceptionClear();
        return false;
    }
    if (cls == nullptr) {
        return false;
    }
    env_->DeleteLocalRef(cls);
    return true;
}

void RuntimeJvmHost::Shutdown() {
    if (vm_ != nullptr) {
        vm_->DestroyJavaVM();
        vm_ = nullptr;
        env_ = nullptr;
    }
    if (jvmModule_ != nullptr) {
        FreeLibrary(static_cast<HMODULE>(jvmModule_));
        jvmModule_ = nullptr;
    }
    nativesRegistered_ = false;
    loadedJvmDllPath_.clear();
    g_nativeCallbacks = JvmNativeCallbacks{};
}

} // namespace chrome::jvm
