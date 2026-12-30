#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace chrome::jvm {

enum class RuntimeHandleType : uint32_t {
    None = 0,
    GameObject = 1,
    Module = 2,
    Sprite = 3,
    Camera = 4,
    ParseKeyword = 5,
    // SRC: JavaChromeEngine/ControlObject.java:1-2070 (RE-024)
    ControlObject = 6,
    // SRC: ChromeEngine2.c:243557 (FUN_101d5740 - RegisterCallMethod, RE-025)
    RegisteredCallMethod = 7,
    // SRC: docs/re/RE-027-jvm-world-3d-camera-collision-audio-movies.md (RE-027)
    MeshObject = 8,
    LightObject = 9,
    GroupObject = 10,
    TrackCamera = 11,
    SoundInstance = 12,
    // SRC: ChromeEngine2.c:75550-75856 (CFileChunk), docs/re/RE-029-save-load-and-quicksave.md (RE-029)
    FileChunk = 13,
};

// In-memory only (Runtime*), never serialized to disk.
// Maps 32-bit Java handles (GameObject.ThisID / ParseKeyword.nID) to 64-bit C++ pointers.
struct RuntimeHandleEntry {
    void* ptr = nullptr;
    uint32_t typeTag = 0;
    uint32_t generation = 0;
};

class RuntimeHandleTable {
public:
    static constexpr uint32_t kIndexBits = 20;
    static constexpr uint32_t kIndexMask = (1u << kIndexBits) - 1u;
    // 11 generation bits (1..2047) so (generation << 20) | index stays strictly positive in 32-bit signed jint.
    static constexpr uint32_t kMaxGeneration = 0x7FFu;

    RuntimeHandleTable();

    uint32_t Allocate(void* ptr, RuntimeHandleType type);
    void* Resolve(uint32_t handle, RuntimeHandleType expectedType = RuntimeHandleType::None) const;
    RuntimeHandleType GetType(uint32_t handle) const;
    bool Free(uint32_t handle);
    void Clear();

    size_t ActiveCount() const { return activeCount_; }

    static uint32_t ExtractIndex(uint32_t handle) { return handle & kIndexMask; }
    static uint32_t ExtractGeneration(uint32_t handle) { return handle >> kIndexBits; }

private:
    static uint32_t MakeHandle(uint32_t index, uint32_t generation);

    std::vector<RuntimeHandleEntry> entries_;
    std::vector<uint32_t> freeSlots_;
    size_t activeCount_ = 0;
};

} // namespace chrome::jvm
