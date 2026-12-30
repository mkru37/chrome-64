#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>

namespace chrome::jvm {

// Binary chunk header on disk inside .sav.temp (before ZIP compression).
// SRC: ChromeEngine2.c:75761-75817 (FUN_1009c8b0, FUN_1009c970), docs/re/RE-029-save-load-and-quicksave.md §3.1
#pragma pack(push, 1)
struct DiskSaveChunkHeader {
    int32_t chunk_id;   // +0x00: ESGChunks::_CHK_* (0 for root NewFile)
    int32_t data_size;  // +0x04: byte size of chunk payload excluding this 8-byte header
};
#pragma pack(pop)
static_assert(sizeof(DiskSaveChunkHeader) == 0x08);

// Global CFileChunk save-active flag (x86: DAT_102d8e60).
// When false (SGObjectsRepository bTrialSave=true), all chunk writes and size patches are no-op.
// SRC: ChromeEngine2.c:75550-75856, JavaChromeEngine/SGObjectsRepository.java:105-133
void SetFileChunkSaveActive(bool active);
bool IsFileChunkSaveActive();

// 64-bit runtime counterpart of CFileChunk (x86 sizeof == 0x20).
// Stored in RuntimeHandleTable (RuntimeHandleType::FileChunk); handleId is stored in Java FileChunk.nCPPID.
// SRC: ChromeEngine2.c:75550-75856 (FUN_1009c5b0..FUN_1009caa0), docs/re/RE-029-save-load-and-quicksave.md §3.3
class RuntimeFileChunk {
public:
    RuntimeFileChunk() = default;
    ~RuntimeFileChunk();

    RuntimeFileChunk(const RuntimeFileChunk&) = delete;
    RuntimeFileChunk& operator=(const RuntimeFileChunk&) = delete;

    // Root file open for writing (GameObject.NewFile)
    // SRC: ChromeEngine2.c:76060-76115 (FUN_1009d580 -> FUN_1009c970)
    bool OpenRootForWrite(const std::filesystem::path& path, std::string& outError);

    // Child chunk open for writing (GameObject.NewChunk)
    // SRC: ChromeEngine2.c:76120-76170 (FUN_1009c970)
    bool OpenChildForWrite(RuntimeFileChunk& parent, int32_t chunkId);

    // Root file open for reading (GameObject.OpenFile)
    // SRC: ChromeEngine2.c:76175-76210 (FUN_1009c8b0)
    bool OpenRootForRead(const std::filesystem::path& path, std::string& outError);

    // Child chunk open for reading (GameObject.LoadChunk)
    // SRC: ChromeEngine2.c:76215-76240 (FUN_1009c8b0)
    bool OpenChildForRead(RuntimeFileChunk& parent);

    // Finalizes chunk (patches data_size on write, skips remaining bytes on read, closes FILE* for root).
    // SRC: ChromeEngine2.c:75790-75856 (FUN_1009c8f0, FUN_1009c9c0, FUN_1009ca20)
    void Close();

    bool IsOpen() const { return file_ != nullptr; }
    bool IsReadMode() const { return isReadMode_; }
    bool IsLocked() const { return locked_; }
    void LockSave() { locked_ = true; }
    int32_t GetID() const { return chunkId_; }
    uint32_t HandleId() const { return handleId_; }
    void SetHandleId(uint32_t id) { handleId_ = id; }

    // SRC: ChromeEngine2.c:75785 (FUN_1009c940)
    int32_t GetDataToRead() const;

    // Primitive save methods (no-op when !IsFileChunkSaveActive() or locked_)
    // SRC: ChromeEngine2.c:75601-75736 (FUN_1009c6b0..FUN_1009c890), 22915 (fwritestring2)
    bool SaveByte(uint8_t value);
    bool SaveBool(bool value);
    bool SaveInt(int32_t value);
    bool SaveLong(int64_t value);
    bool SaveFloat(float value);
    bool SaveString(std::string_view value);
    bool SaveVector(const float vec[3]);
    bool SaveBytes(const void* data, size_t size);

    // Primitive load methods
    // SRC: ChromeEngine2.c:75601-75736 (FUN_1009c6b0..FUN_1009c890), 22864 (freadstring2)
    uint8_t LoadByte();
    bool LoadBool();
    int32_t LoadInt();
    bool PeekInt(int32_t& outValue);
    int64_t LoadLong();
    float LoadFloat();
    std::string LoadChunkString();
    bool LoadVector(float outVec[3]);
    bool LoadBytes(void* outData, size_t size);

private:
    static int64_t Tell64(FILE* f);
    static bool Seek64(FILE* f, int64_t offset);

    uint32_t handleId_ = 0;
    int32_t chunkId_ = 0;
    bool locked_ = false;
    bool isReadMode_ = false;
    FILE* file_ = nullptr;
    int64_t sizeFieldOffset_ = 0;
    int32_t dataSize_ = 0;
    uint32_t parentHandle_ = 0;
    bool headerWritten_ = false;
    bool closed_ = false;
};

} // namespace chrome::jvm
