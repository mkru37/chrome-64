#include "jvm/file_chunk.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>
#include <vector>

namespace chrome::jvm {

namespace {
// Global CFileChunk::m_bActive flag (x86: DAT_102d8e60, default true).
// SRC: ChromeEngine2.c:75550-75856, JavaChromeEngine/SGObjectsRepository.java:105-133
std::atomic<bool> g_fileChunkSaveActive{true};

// Max string read buffer in freadstring2 (0x800 = 2048 B -> max 2047 chars + '\0').
// SRC: ChromeEngine2.c:22864-22930 (0x1ddd0, 0x1dea0)
constexpr uint16_t kMaxChunkStringReadLen = 0x7FFu;
} // namespace

void SetFileChunkSaveActive(bool active) {
    // SRC: ChromeEngine2.c:76245 (FileChunk._SetActive -> DAT_102d8e60)
    g_fileChunkSaveActive.store(active, std::memory_order_relaxed);
}

bool IsFileChunkSaveActive() {
    return g_fileChunkSaveActive.load(std::memory_order_relaxed);
}

RuntimeFileChunk::~RuntimeFileChunk() {
    Close();
}

int64_t RuntimeFileChunk::Tell64(FILE* f) {
    if (!f) {
        return 0;
    }
#if defined(_WIN32)
    return static_cast<int64_t>(_ftelli64(f));
#else
    return static_cast<int64_t>(std::ftell(f));
#endif
}

bool RuntimeFileChunk::Seek64(FILE* f, int64_t offset) {
    if (!f || offset < 0) {
        return false;
    }
#if defined(_WIN32)
    return _fseeki64(f, offset, SEEK_SET) == 0;
#else
    return std::fseek(f, static_cast<long>(offset), SEEK_SET) == 0;
#endif
}

bool RuntimeFileChunk::OpenRootForWrite(const std::filesystem::path& path, std::string& outError) {
    // SRC: ChromeEngine2.c:76060-76115 (NewFile -> FUN_1009c970)
    Close();
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    file_ = std::fopen(path.string().c_str(), "wb");
    if (!file_) {
        outError = "Failed to open save file for writing: " + path.string();
        return false;
    }
    chunkId_ = 0;
    locked_ = false;
    isReadMode_ = false;
    parentHandle_ = 0;
    dataSize_ = 0;
    sizeFieldOffset_ = 0;
    headerWritten_ = false;
    closed_ = false;

    if (IsFileChunkSaveActive()) {
        // SRC: ChromeEngine2.c:75795-75817 (FUN_1009c970: write chunk_id, remember sizeFieldOffset, write 0)
        const int32_t id = chunkId_;
        const int32_t zeroSize = 0;
        if (std::fwrite(&id, sizeof(id), 1, file_) != 1) {
            outError = "Failed to write root chunk ID";
            Close();
            return false;
        }
        sizeFieldOffset_ = Tell64(file_);
        if (std::fwrite(&zeroSize, sizeof(zeroSize), 1, file_) != 1) {
            outError = "Failed to write root chunk size placeholder";
            Close();
            return false;
        }
        headerWritten_ = true;
    }
    return true;
}

bool RuntimeFileChunk::OpenChildForWrite(RuntimeFileChunk& parent, int32_t chunkId) {
    // SRC: ChromeEngine2.c:76120-76170 (NewChunk -> FUN_1009c970)
    Close();
    if (!parent.file_ || parent.isReadMode_) {
        return false;
    }
    file_ = parent.file_;
    chunkId_ = chunkId;
    locked_ = false;
    isReadMode_ = false;
    parentHandle_ = (parent.handleId_ != 0) ? parent.handleId_ : 1u;
    dataSize_ = 0;
    sizeFieldOffset_ = 0;
    headerWritten_ = false;
    closed_ = false;

    if (IsFileChunkSaveActive()) {
        const int32_t id = chunkId_;
        const int32_t zeroSize = 0;
        if (std::fwrite(&id, sizeof(id), 1, file_) != 1) {
            file_ = nullptr;
            return false;
        }
        sizeFieldOffset_ = Tell64(file_);
        if (std::fwrite(&zeroSize, sizeof(zeroSize), 1, file_) != 1) {
            file_ = nullptr;
            return false;
        }
        headerWritten_ = true;
    }
    return true;
}

bool RuntimeFileChunk::OpenRootForRead(const std::filesystem::path& path, std::string& outError) {
    // SRC: ChromeEngine2.c:76175-76210 (OpenFile -> FUN_1009c8b0)
    Close();
    file_ = std::fopen(path.string().c_str(), "rb");
    if (!file_) {
        outError = "Failed to open save file for reading: " + path.string();
        return false;
    }
    isReadMode_ = true;
    locked_ = true;
    parentHandle_ = 0;
    headerWritten_ = false;
    closed_ = false;

    int32_t id = 0;
    int32_t sz = 0;
    if (std::fread(&id, sizeof(id), 1, file_) != 1) {
        outError = "Failed to read root chunk ID from: " + path.string();
        std::fclose(file_);
        file_ = nullptr;
        return false;
    }
    sizeFieldOffset_ = Tell64(file_);
    if (std::fread(&sz, sizeof(sz), 1, file_) != 1 || sz < 0) {
        outError = "Failed to read root chunk size from: " + path.string();
        std::fclose(file_);
        file_ = nullptr;
        return false;
    }
    chunkId_ = id;
    dataSize_ = sz;
    return true;
}

bool RuntimeFileChunk::OpenChildForRead(RuntimeFileChunk& parent) {
    // SRC: ChromeEngine2.c:76215-76240 (LoadChunk -> FUN_1009c8b0)
    Close();
    if (!parent.file_ || !parent.isReadMode_) {
        return false;
    }
    if (parent.GetDataToRead() < static_cast<int32_t>(sizeof(DiskSaveChunkHeader))) {
        return false;
    }
    file_ = parent.file_;
    isReadMode_ = true;
    locked_ = true;
    parentHandle_ = (parent.handleId_ != 0) ? parent.handleId_ : 1u;
    headerWritten_ = false;
    closed_ = false;

    int32_t id = 0;
    int32_t sz = 0;
    if (std::fread(&id, sizeof(id), 1, file_) != 1) {
        file_ = nullptr;
        return false;
    }
    sizeFieldOffset_ = Tell64(file_);
    if (std::fread(&sz, sizeof(sz), 1, file_) != 1 || sz < 0) {
        file_ = nullptr;
        return false;
    }
    chunkId_ = id;
    dataSize_ = sz;
    return true;
}

void RuntimeFileChunk::Close() {
    if (closed_ || !file_) {
        closed_ = true;
        file_ = nullptr;
        return;
    }
    closed_ = true;

    if (!isReadMode_) {
        // SRC: ChromeEngine2.c:75818-75840 (FUN_1009c9c0: patch data_size and seek back to end)
        if (headerWritten_ && IsFileChunkSaveActive()) {
            const int64_t endPos = Tell64(file_);
            const int64_t payloadBytes = (endPos - sizeFieldOffset_) - 4;
            const int32_t size32 = static_cast<int32_t>(std::max<int64_t>(0, payloadBytes));
            if (Seek64(file_, sizeFieldOffset_)) {
                std::fwrite(&size32, sizeof(size32), 1, file_);
                Seek64(file_, endPos);
            }
        }
    } else {
        // SRC: ChromeEngine2.c:75765-75784 (FUN_1009c8f0: always seek to end of chunk payload)
        const int64_t expectedEnd = sizeFieldOffset_ + 4 + static_cast<int64_t>(dataSize_);
        const int64_t curPos = Tell64(file_);
        if (curPos != expectedEnd) {
            Seek64(file_, expectedEnd);
        }
    }

    // SRC: ChromeEngine2.c:75842-75856 (FUN_1009ca20: fclose ONLY for root chunk where parent == nullptr)
    if (parentHandle_ == 0) {
        std::fclose(file_);
    }
    file_ = nullptr;
}

int32_t RuntimeFileChunk::GetDataToRead() const {
    // SRC: ChromeEngine2.c:75785-75794 (FUN_1009c940)
    if (!file_ || !isReadMode_) {
        return 0;
    }
    const int64_t endPos = sizeFieldOffset_ + 4 + static_cast<int64_t>(dataSize_);
    const int64_t rem = endPos - Tell64(file_);
    if (rem <= 0) {
        return 0;
    }
    if (rem > static_cast<int64_t>(std::numeric_limits<int32_t>::max())) {
        return std::numeric_limits<int32_t>::max();
    }
    return static_cast<int32_t>(rem);
}

bool RuntimeFileChunk::SaveBytes(const void* data, size_t size) {
    if (!IsFileChunkSaveActive()) {
        return true;
    }
    if (!file_ || isReadMode_ || locked_) {
        return false;
    }
    if (size == 0) {
        return true;
    }
    return std::fwrite(data, 1, size, file_) == size;
}

bool RuntimeFileChunk::LoadBytes(void* outData, size_t size) {
    if (!file_ || !isReadMode_) {
        return false;
    }
    if (size == 0) {
        return true;
    }
    return std::fread(outData, 1, size, file_) == size;
}

bool RuntimeFileChunk::SaveByte(uint8_t value) {
    // SRC: ChromeEngine2.c:75617 (FUN_1009c6f0)
    return SaveBytes(&value, sizeof(value));
}

bool RuntimeFileChunk::SaveBool(bool value) {
    // SRC: ChromeEngine2.c:75617 (FUN_1009c6f0: 1 byte, 0 or 1)
    const uint8_t b = value ? 1u : 0u;
    return SaveBytes(&b, sizeof(b));
}

bool RuntimeFileChunk::SaveInt(int32_t value) {
    // SRC: ChromeEngine2.c:75601 (FUN_1009c6b0)
    return SaveBytes(&value, sizeof(value));
}

bool RuntimeFileChunk::SaveLong(int64_t value) {
    // SRC: ChromeEngine2.c:76500 (LAB_1009d3e0 -> FUN_1009c7f0, 8 bytes)
    return SaveBytes(&value, sizeof(value));
}

bool RuntimeFileChunk::SaveFloat(float value) {
    // SRC: ChromeEngine2.c:75601 (LAB_1009d2a0 -> FUN_1009c6b0, 4 bytes)
    return SaveBytes(&value, sizeof(value));
}

bool RuntimeFileChunk::SaveString(std::string_view value) {
    // SRC: ChromeEngine2.c:22915 (fwritestring2: uint16_t len LE + raw bytes without '\0')
    if (!IsFileChunkSaveActive()) {
        return true;
    }
    if (!file_ || isReadMode_ || locked_) {
        return false;
    }
    const size_t clampedLen = std::min<size_t>(value.size(), static_cast<size_t>(std::numeric_limits<uint16_t>::max()));
    const uint16_t len16 = static_cast<uint16_t>(clampedLen);
    if (!SaveBytes(&len16, sizeof(len16))) {
        return false;
    }
    if (len16 > 0) {
        return SaveBytes(value.data(), len16);
    }
    return true;
}

bool RuntimeFileChunk::SaveVector(const float vec[3]) {
    // SRC: ChromeEngine2.c:75718 (FUN_1009c850: 3 * float = 12 bytes)
    return SaveBytes(vec, sizeof(float) * 3u);
}

uint8_t RuntimeFileChunk::LoadByte() {
    // SRC: ChromeEngine2.c:75645 (FUN_1009c750)
    uint8_t v = 0;
    LoadBytes(&v, sizeof(v));
    return v;
}

bool RuntimeFileChunk::LoadBool() {
    // SRC: ChromeEngine2.c:75645 (FUN_1009c750)
    return LoadByte() != 0u;
}

int32_t RuntimeFileChunk::LoadInt() {
    // SRC: ChromeEngine2.c:75634 (FUN_1009c730)
    int32_t v = 0;
    LoadBytes(&v, sizeof(v));
    return v;
}

bool RuntimeFileChunk::PeekInt(int32_t& outValue) {
    // Non-destructive 4-byte lookahead inside the current chunk boundary (GetDataToRead() >= 4).
    // SRC: ChromeEngine2.c:75634 (FUN_1009c730), 75785 (FUN_1009c940)
    if (!file_ || !isReadMode_ || GetDataToRead() < static_cast<int32_t>(sizeof(int32_t))) {
        return false;
    }
    const int64_t savedPos = Tell64(file_);
    if (savedPos < 0) {
        return false;
    }
    int32_t v = 0;
    const bool ok = (std::fread(&v, 1, sizeof(v), file_) == sizeof(v));
    Seek64(file_, savedPos);
    if (ok) {
        outValue = v;
    }
    return ok;
}

int64_t RuntimeFileChunk::LoadLong() {
    // SRC: ChromeEngine2.c:76545 (LAB_1009d440 -> FUN_1009c830, 8 bytes)
    int64_t v = 0;
    LoadBytes(&v, sizeof(v));
    return v;
}

float RuntimeFileChunk::LoadFloat() {
    // SRC: ChromeEngine2.c:75682 (FUN_1009c7d0)
    float v = 0.0f;
    LoadBytes(&v, sizeof(v));
    return v;
}

std::string RuntimeFileChunk::LoadChunkString() {
    // SRC: ChromeEngine2.c:22864 (freadstring2: uint16_t len LE + raw bytes, read limit 0x800 = 2048 B)
    uint16_t len16 = 0;
    if (!LoadBytes(&len16, sizeof(len16)) || len16 == 0) {
        return {};
    }
    const uint16_t readLen = std::min<uint16_t>(len16, kMaxChunkStringReadLen);
    std::string out(readLen, '\0');
    if (!LoadBytes(out.data(), readLen)) {
        return {};
    }
    if (len16 > readLen && file_) {
        // Skip excess bytes beyond 2047-byte buffer limit to keep stream aligned
        Seek64(file_, Tell64(file_) + static_cast<int64_t>(len16 - readLen));
    }
    return out;
}

bool RuntimeFileChunk::LoadVector(float outVec[3]) {
    // SRC: ChromeEngine2.c:75736 (FUN_1009c890: 3 * float = 12 bytes)
    outVec[0] = 0.0f;
    outVec[1] = 0.0f;
    outVec[2] = 0.0f;
    return LoadBytes(outVec, sizeof(float) * 3u);
}

} // namespace chrome::jvm
