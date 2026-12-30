#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace chrome::level {

#pragma pack(push, 1)
struct DiskZipEocd {
    uint32_t signature;            // 0x06054B50
    uint16_t disk_number;
    uint16_t central_dir_disk;
    uint16_t entries_on_disk;
    uint16_t total_entries;
    uint32_t central_dir_size;
    uint32_t central_dir_offset;
    uint16_t comment_length;
};
static_assert(sizeof(DiskZipEocd) == 22);

struct DiskZipCentralDirHeader {
    uint32_t signature;            // 0x02014B50
    uint16_t version_made_by;
    uint16_t version_needed;
    uint16_t general_flags;
    uint16_t compression_method;
    uint16_t mod_time;
    uint16_t mod_date;
    uint32_t crc32;
    uint32_t compressed_size;
    uint32_t uncompressed_size;
    uint16_t filename_length;
    uint16_t extra_length;
    uint16_t comment_length;
    uint16_t disk_number_start;
    uint16_t internal_attrs;
    uint32_t external_attrs;
    uint32_t local_header_offset;
};
static_assert(sizeof(DiskZipCentralDirHeader) == 46);

struct DiskZipLocalFileHeader {
    uint32_t signature;            // 0x04034B50
    uint16_t version_needed;
    uint16_t general_flags;
    uint16_t compression_method;
    uint16_t mod_time;
    uint16_t mod_date;
    uint32_t crc32;
    uint32_t compressed_size;
    uint32_t uncompressed_size;
    uint16_t filename_length;
    uint16_t extra_length;
};
static_assert(sizeof(DiskZipLocalFileHeader) == 30);
#pragma pack(pop)

struct RuntimeZipEntry {
    std::string name;
    uint16_t compression_method = 0;
    uint32_t crc32 = 0;
    uint32_t compressed_size = 0;
    uint32_t uncompressed_size = 0;
    uint32_t local_header_offset = 0;
};

class RuntimeZipArchive {
public:
    bool Open(const std::filesystem::path& path, std::string& outError);
    void Close();

    bool IsOpen() const { return !data_.empty(); }
    const std::vector<RuntimeZipEntry>& Entries() const { return entries_; }

    // Finds entry by exact normalized path (case-insensitive, '/' vs '\\')
    // or by filename suffix if matchByFilenameOnly is true.
    const RuntimeZipEntry* FindEntry(const std::string& name, bool matchByFilenameOnly = false) const;

    bool ExtractEntry(const RuntimeZipEntry& entry, std::vector<uint8_t>& outBytes, std::string& outError) const;

private:
    std::vector<uint8_t> data_;
    std::vector<RuntimeZipEntry> entries_;
};

// RFC 1951 raw DEFLATE decompressor (used by ZIP method 8).
bool InflateRawDeflate(const uint8_t* src,
                       size_t srcSize,
                       size_t expectedOutputSize,
                       std::vector<uint8_t>& outBytes,
                       std::string& outError);

} // namespace chrome::level
