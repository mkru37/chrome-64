#include "level/zip_reader.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>

namespace chrome::level {

namespace {

constexpr uint32_t kZipEocdSig = 0x06054B50u;
constexpr uint32_t kZipCentralDirSig = 0x02014B50u;
constexpr uint32_t kZipLocalHeaderSig = 0x04034B50u;
constexpr int kMaxBits = 15;

std::string NormalizeZipPath(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c == '\\') {
            out.push_back('/');
        } else {
            out.push_back(static_cast<char>(std::tolower(c)));
        }
    }
    return out;
}

std::string ExtractFilename(const std::string& normalizedPath) {
    const size_t pos = normalizedPath.find_last_of('/');
    if (pos == std::string::npos) return normalizedPath;
    return normalizedPath.substr(pos + 1);
}

struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t bytePos = 0;
    uint32_t bitBuf = 0;
    int bitCount = 0;

    bool ReadBits(int count, uint32_t& outVal) {
        while (bitCount < count) {
            if (bytePos >= size) return false;
            bitBuf |= static_cast<uint32_t>(data[bytePos++]) << bitCount;
            bitCount += 8;
        }
        outVal = bitBuf & ((1u << count) - 1u);
        bitBuf >>= count;
        bitCount -= count;
        return true;
    }

    void AlignToByte() {
        bitBuf = 0;
        bitCount = 0;
    }

    bool ReadRawBytes(uint8_t* dst, size_t len) {
        AlignToByte();
        if (bytePos + len > size) return false;
        std::memcpy(dst, data + bytePos, len);
        bytePos += len;
        return true;
    }
};

struct HuffmanTable {
    std::array<int16_t, kMaxBits + 1> count{};
    std::vector<int16_t> symbol;

    bool Build(const int* lengths, int numSymbols) {
        count.fill(0);
        for (int i = 0; i < numSymbols; ++i) {
            if (lengths[i] < 0 || lengths[i] > kMaxBits) return false;
            count[lengths[i]]++;
        }
        if (count[0] == numSymbols) {
            symbol.clear();
            return true;
        }

        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false; // Over-subscribed
        }

        std::array<int16_t, kMaxBits + 1> offs{};
        offs[1] = 0;
        for (int len = 1; len < kMaxBits; ++len) {
            offs[len + 1] = static_cast<int16_t>(offs[len] + count[len]);
        }

        symbol.assign(static_cast<size_t>(numSymbols), 0);
        for (int sym = 0; sym < numSymbols; ++sym) {
            if (lengths[sym] != 0) {
                symbol[static_cast<size_t>(offs[lengths[sym]]++)] = static_cast<int16_t>(sym);
            }
        }
        return true;
    }

    bool Decode(BitReader& br, int& outSym) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t bit = 0;
            if (!br.ReadBits(1, bit)) return false;
            code |= static_cast<int>(bit);
            const int cnt = count[len];
            if (code - cnt < first) {
                const size_t symIdx = static_cast<size_t>(index + (code - first));
                if (symIdx >= symbol.size()) return false;
                outSym = symbol[symIdx];
                return true;
            }
            index += cnt;
            first += cnt;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

bool DecodeHuffmanBlock(BitReader& br,
                        const HuffmanTable& litLenTable,
                        const HuffmanTable& distTable,
                        std::vector<uint8_t>& outBytes,
                        std::string& outError) {
    static constexpr uint16_t kLenBase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static constexpr uint8_t kLenExtra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static constexpr uint16_t kDistBase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static constexpr uint8_t kDistExtra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    for (;;) {
        int sym = 0;
        if (!litLenTable.Decode(br, sym)) {
            outError = "DEFLATE: failed to decode literal/length symbol";
            return false;
        }
        if (sym < 256) {
            outBytes.push_back(static_cast<uint8_t>(sym));
        } else if (sym == 256) {
            return true;
        } else {
            const int lenIdx = sym - 257;
            if (lenIdx < 0 || lenIdx >= 29) {
                outError = "DEFLATE: invalid length symbol";
                return false;
            }
            uint32_t extra = 0;
            if (kLenExtra[lenIdx] > 0 && !br.ReadBits(kLenExtra[lenIdx], extra)) {
                outError = "DEFLATE: truncated length extra bits";
                return false;
            }
            const size_t length = static_cast<size_t>(kLenBase[lenIdx]) + extra;

            int distSym = 0;
            if (!distTable.Decode(br, distSym) || distSym < 0 || distSym >= 30) {
                outError = "DEFLATE: invalid distance symbol";
                return false;
            }
            uint32_t distExtra = 0;
            if (kDistExtra[distSym] > 0 && !br.ReadBits(kDistExtra[distSym], distExtra)) {
                outError = "DEFLATE: truncated distance extra bits";
                return false;
            }
            const size_t distance = static_cast<size_t>(kDistBase[distSym]) + distExtra;
            if (distance == 0 || distance > outBytes.size()) {
                outError = "DEFLATE: back-reference distance out of bounds";
                return false;
            }
            const size_t startPos = outBytes.size() - distance;
            for (size_t i = 0; i < length; ++i) {
                outBytes.push_back(outBytes[startPos + i]);
            }
        }
    }
}

} // namespace

bool InflateRawDeflate(const uint8_t* src,
                       size_t srcSize,
                       size_t expectedOutputSize,
                       std::vector<uint8_t>& outBytes,
                       std::string& outError) {
    outBytes.clear();
    if (expectedOutputSize > 0) {
        outBytes.reserve(expectedOutputSize);
    }

    BitReader br{src, srcSize, 0, 0, 0};

    // Prebuild fixed Huffman tables once
    HuffmanTable fixedLitLen;
    HuffmanTable fixedDist;
    {
        int litLens[288];
        for (int i = 0; i <= 143; ++i) litLens[i] = 8;
        for (int i = 144; i <= 255; ++i) litLens[i] = 9;
        for (int i = 256; i <= 279; ++i) litLens[i] = 7;
        for (int i = 280; i <= 287; ++i) litLens[i] = 8;
        fixedLitLen.Build(litLens, 288);

        int distLens[30];
        for (int i = 0; i < 30; ++i) distLens[i] = 5;
        fixedDist.Build(distLens, 30);
    }

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.ReadBits(1, bfinal) || !br.ReadBits(2, btype)) {
            outError = "DEFLATE: unexpected EOF reading block header";
            return false;
        }

        if (btype == 0) {
            uint8_t hdr[4];
            if (!br.ReadRawBytes(hdr, 4)) {
                outError = "DEFLATE: truncated uncompressed block header";
                return false;
            }
            const uint16_t len = static_cast<uint16_t>(hdr[0] | (hdr[1] << 8));
            const uint16_t nlen = static_cast<uint16_t>(hdr[2] | (hdr[3] << 8));
            if (static_cast<uint16_t>(~len) != nlen) {
                outError = "DEFLATE: uncompressed block LEN/NLEN mismatch";
                return false;
            }
            const size_t oldSize = outBytes.size();
            outBytes.resize(oldSize + len);
            if (len > 0 && !br.ReadRawBytes(outBytes.data() + oldSize, len)) {
                outError = "DEFLATE: truncated uncompressed block payload";
                return false;
            }
        } else if (btype == 1) {
            if (!DecodeHuffmanBlock(br, fixedLitLen, fixedDist, outBytes, outError)) {
                return false;
            }
        } else if (btype == 2) {
            uint32_t hlitBits = 0, hdistBits = 0, hclenBits = 0;
            if (!br.ReadBits(5, hlitBits) || !br.ReadBits(5, hdistBits) || !br.ReadBits(4, hclenBits)) {
                outError = "DEFLATE: truncated dynamic Huffman header";
                return false;
            }
            const int hlit = static_cast<int>(hlitBits) + 257;
            const int hdist = static_cast<int>(hdistBits) + 1;
            const int hclen = static_cast<int>(hclenBits) + 4;
            if (hlit > 286 || hdist > 30) {
                outError = "DEFLATE: invalid dynamic Huffman counts";
                return false;
            }

            static constexpr int kOrder[19] = {
                16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
            };
            int codeLenLengths[19] = {};
            for (int i = 0; i < hclen; ++i) {
                uint32_t v = 0;
                if (!br.ReadBits(3, v)) {
                    outError = "DEFLATE: truncated code-length alphabet";
                    return false;
                }
                codeLenLengths[kOrder[i]] = static_cast<int>(v);
            }

            HuffmanTable codeLenTable;
            if (!codeLenTable.Build(codeLenLengths, 19)) {
                outError = "DEFLATE: invalid code-length Huffman tree";
                return false;
            }

            std::vector<int> lengths(static_cast<size_t>(hlit + hdist), 0);
            int idx = 0;
            while (idx < hlit + hdist) {
                int sym = 0;
                if (!codeLenTable.Decode(br, sym)) {
                    outError = "DEFLATE: failed to decode dynamic code length";
                    return false;
                }
                if (sym < 16) {
                    lengths[static_cast<size_t>(idx++)] = sym;
                } else if (sym == 16) {
                    if (idx == 0) {
                        outError = "DEFLATE: repeat code 16 with no previous length";
                        return false;
                    }
                    uint32_t rep = 0;
                    if (!br.ReadBits(2, rep)) return false;
                    const int count = static_cast<int>(rep) + 3;
                    const int prev = lengths[static_cast<size_t>(idx - 1)];
                    if (idx + count > hlit + hdist) return false;
                    for (int k = 0; k < count; ++k) lengths[static_cast<size_t>(idx++)] = prev;
                } else if (sym == 17) {
                    uint32_t rep = 0;
                    if (!br.ReadBits(3, rep)) return false;
                    const int count = static_cast<int>(rep) + 3;
                    if (idx + count > hlit + hdist) return false;
                    for (int k = 0; k < count; ++k) lengths[static_cast<size_t>(idx++)] = 0;
                } else if (sym == 18) {
                    uint32_t rep = 0;
                    if (!br.ReadBits(7, rep)) return false;
                    const int count = static_cast<int>(rep) + 11;
                    if (idx + count > hlit + hdist) return false;
                    for (int k = 0; k < count; ++k) lengths[static_cast<size_t>(idx++)] = 0;
                } else {
                    outError = "DEFLATE: invalid code-length symbol";
                    return false;
                }
            }

            HuffmanTable dynLitLen;
            HuffmanTable dynDist;
            if (!dynLitLen.Build(lengths.data(), hlit) ||
                !dynDist.Build(lengths.data() + hlit, hdist)) {
                outError = "DEFLATE: failed to build dynamic Huffman tables";
                return false;
            }
            if (!DecodeHuffmanBlock(br, dynLitLen, dynDist, outBytes, outError)) {
                return false;
            }
        } else {
            outError = "DEFLATE: reserved block type 3";
            return false;
        }
    } while (bfinal == 0);

    return true;
}

bool RuntimeZipArchive::Open(const std::filesystem::path& path, std::string& outError) {
    Close();

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        outError = "Failed to open ZIP archive: " + path.string();
        return false;
    }
    const std::streamsize fileSize = file.tellg();
    if (fileSize < static_cast<std::streamsize>(sizeof(DiskZipEocd))) {
        outError = "ZIP archive too small: " + path.string();
        return false;
    }
    file.seekg(0, std::ios::beg);

    data_.resize(static_cast<size_t>(fileSize));
    if (!file.read(reinterpret_cast<char*>(data_.data()), fileSize)) {
        Close();
        outError = "Failed to read ZIP archive: " + path.string();
        return false;
    }

    // Search backwards for End of Central Directory (up to 65535 + 22 bytes from end)
    const size_t maxSearch = std::min<size_t>(data_.size(), 65535 + sizeof(DiskZipEocd));
    size_t eocdOffset = std::string::npos;
    for (size_t i = sizeof(DiskZipEocd); i <= maxSearch; ++i) {
        const size_t pos = data_.size() - i;
        uint32_t sig = 0;
        std::memcpy(&sig, data_.data() + pos, sizeof(sig));
        if (sig == kZipEocdSig) {
            eocdOffset = pos;
            break;
        }
    }

    if (eocdOffset == std::string::npos) {
        Close();
        outError = "ZIP End-Of-Central-Directory signature not found";
        return false;
    }

    DiskZipEocd eocd{};
    std::memcpy(&eocd, data_.data() + eocdOffset, sizeof(DiskZipEocd));

    if (static_cast<uint64_t>(eocd.central_dir_offset) + eocd.central_dir_size > data_.size()) {
        Close();
        outError = "ZIP Central Directory out of bounds";
        return false;
    }

    entries_.reserve(eocd.total_entries);
    size_t cursor = eocd.central_dir_offset;
    const size_t cdEnd = eocd.central_dir_offset + eocd.central_dir_size;

    for (uint16_t i = 0; i < eocd.total_entries; ++i) {
        if (cursor + sizeof(DiskZipCentralDirHeader) > cdEnd) {
            Close();
            outError = "ZIP Central Directory truncated";
            return false;
        }
        DiskZipCentralDirHeader cd{};
        std::memcpy(&cd, data_.data() + cursor, sizeof(DiskZipCentralDirHeader));
        if (cd.signature != kZipCentralDirSig) {
            Close();
            outError = "Invalid ZIP Central Directory header signature";
            return false;
        }
        cursor += sizeof(DiskZipCentralDirHeader);
        if (cursor + cd.filename_length + cd.extra_length + cd.comment_length > cdEnd) {
            Close();
            outError = "ZIP Central Directory entry extends past end";
            return false;
        }

        RuntimeZipEntry entry{};
        entry.name.assign(reinterpret_cast<const char*>(data_.data() + cursor), cd.filename_length);
        entry.compression_method = cd.compression_method;
        entry.crc32 = cd.crc32;
        entry.compressed_size = cd.compressed_size;
        entry.uncompressed_size = cd.uncompressed_size;
        entry.local_header_offset = cd.local_header_offset;
        entries_.push_back(std::move(entry));

        cursor += cd.filename_length + cd.extra_length + cd.comment_length;
    }

    return true;
}

void RuntimeZipArchive::Close() {
    data_.clear();
    entries_.clear();
}

const RuntimeZipEntry* RuntimeZipArchive::FindEntry(const std::string& name, bool matchByFilenameOnly) const {
    const std::string needle = NormalizeZipPath(name);
    for (const auto& entry : entries_) {
        const std::string norm = NormalizeZipPath(entry.name);
        if (matchByFilenameOnly) {
            if (ExtractFilename(norm) == needle) {
                return &entry;
            }
        } else {
            if (norm == needle) {
                return &entry;
            }
        }
    }
    return nullptr;
}

bool RuntimeZipArchive::ExtractEntry(const RuntimeZipEntry& entry,
                                     std::vector<uint8_t>& outBytes,
                                     std::string& outError) const {
    outBytes.clear();
    if (static_cast<uint64_t>(entry.local_header_offset) + sizeof(DiskZipLocalFileHeader) > data_.size()) {
        outError = "ZIP local header out of bounds for: " + entry.name;
        return false;
    }

    DiskZipLocalFileHeader lfh{};
    std::memcpy(&lfh, data_.data() + entry.local_header_offset, sizeof(DiskZipLocalFileHeader));
    if (lfh.signature != kZipLocalHeaderSig) {
        outError = "Invalid ZIP local header signature for: " + entry.name;
        return false;
    }

    const uint64_t dataOffset = static_cast<uint64_t>(entry.local_header_offset) +
                                sizeof(DiskZipLocalFileHeader) +
                                lfh.filename_length +
                                lfh.extra_length;
    if (dataOffset + entry.compressed_size > data_.size()) {
        outError = "ZIP compressed payload out of bounds for: " + entry.name;
        return false;
    }

    const uint8_t* payload = data_.data() + dataOffset;
    if (entry.compression_method == 0) {
        outBytes.assign(payload, payload + entry.compressed_size);
        return true;
    }
    if (entry.compression_method == 8) {
        if (!InflateRawDeflate(payload, entry.compressed_size, entry.uncompressed_size, outBytes, outError)) {
            return false;
        }
        if (outBytes.size() != entry.uncompressed_size) {
            outError = "ZIP inflated size mismatch for " + entry.name + ": got " +
                       std::to_string(outBytes.size()) + ", expected " + std::to_string(entry.uncompressed_size);
            return false;
        }
        return true;
    }

    outError = "Unsupported ZIP compression method " + std::to_string(entry.compression_method) + " for: " + entry.name;
    return false;
}

} // namespace chrome::level
