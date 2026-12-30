#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct JavaVM_;
struct JNIEnv_;

namespace chrome::jvm {

struct JvmNativeCallbacks {
    std::function<void(int32_t width, int32_t height, int32_t bpp, bool windowed)> onSetScreenParams;
    std::function<void(const std::string& gameName)> onSetGameName;
    std::function<void()> onGoDedicatedServer;
    std::function<bool()> onIsGameInEditor;
};

struct JvmHostConfig {
    std::filesystem::path gameDir;
    std::string javaClassesDir = "Java";
    std::string javaClassesPacked = "code";
    bool packedMode = true;
    bool registerMinimalGameNatives = false;
    std::filesystem::path explicitJvmDllPath;
};

// x86 counterpart: CScriptManager (DAT_10424d18)
class RuntimeJvmHost {
public:
    RuntimeJvmHost() = default;
    ~RuntimeJvmHost();

    RuntimeJvmHost(const RuntimeJvmHost&) = delete;
    RuntimeJvmHost& operator=(const RuntimeJvmHost&) = delete;

    // Resolves a 64-bit jvm.dll path from explicit path, CHROME64_JVM_DLL, JAVA_HOME,
    // <gameDir>/jre64/bin/server/jvm.dll, or standard Windows JDK install locations.
    static std::filesystem::path DiscoverJvmDll(const std::filesystem::path& gameDir,
                                                const std::filesystem::path& explicitPath = {});

    bool Initialize(const JvmHostConfig& config,
                    const JvmNativeCallbacks& callbacks,
                    std::string& outError);

    void Shutdown();

    bool HasClass(const char* className) const;
    bool IsInitialized() const { return vm_ != nullptr && env_ != nullptr; }
    bool NativesRegistered() const { return nativesRegistered_; }
    bool IsSGControllerPatched() const { return sgControllerPatched_; }
    const std::filesystem::path& LoadedJvmDllPath() const { return loadedJvmDllPath_; }
    const std::vector<std::string>& RegisteredClasses() const { return registeredClasses_; }

    JavaVM_* GetVM() const { return vm_; }
    JNIEnv_* GetEnv() const { return env_; }

private:
    bool RegisterGameNatives(std::string& outError);
    bool PatchSGControllerClass(const std::filesystem::path& classPathTarget, std::string& outError);
    void SetupClassLoader();

    void* jvmModule_ = nullptr; // HMODULE
    JavaVM_* vm_ = nullptr;
    JNIEnv_* env_ = nullptr;
    std::string javaClassesDir_;
    std::string javaClassesPacked_;
    bool packedMode_ = true;
    bool nativesRegistered_ = false;
    bool sgControllerPatched_ = false;
    std::filesystem::path loadedJvmDllPath_;
    std::vector<std::string> registeredClasses_;
};

} // namespace chrome::jvm
