#include "assets/texture_decoder.h"

#include "core/diagnostics.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>

#ifdef _WIN32
#include <objbase.h>
#include <wincodec.h>
#endif

namespace chrome::assets {
namespace {

uint32_t ReadU32LE(const uint8_t* ptr) {
    return static_cast<uint32_t>(ptr[0]) |
           (static_cast<uint32_t>(ptr[1]) << 8) |
           (static_cast<uint32_t>(ptr[2]) << 16) |
           (static_cast<uint32_t>(ptr[3]) << 24);
}

uint16_t ReadU16LE(const uint8_t* ptr) {
    return static_cast<uint16_t>(ptr[0]) |
           static_cast<uint16_t>(static_cast<uint16_t>(ptr[1]) << 8);
}

bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& outBytes, std::string& outError) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        outError = "Failed to open file: " + path.string();
        return false;
    }
    const std::streamsize size = in.tellg();
    if (size < 0) {
        outError = "Failed to query size of file: " + path.string();
        return false;
    }
    outBytes.resize(static_cast<size_t>(size));
    in.seekg(0, std::ios::beg);
    if (size > 0 && !in.read(reinterpret_cast<char*>(outBytes.data()), size)) {
        outError = "Failed to read file bytes: " + path.string();
        return false;
    }
    return true;
}

uint32_t ExpectedDxtMipByteSize(uint32_t width, uint32_t height, TextureFormat format) {
    const uint32_t blocksX = std::max(1u, (width + 3u) / 4u);
    const uint32_t blocksY = std::max(1u, (height + 3u) / 4u);
    const uint32_t bytesPerBlock = (format == TextureFormat::DXT1) ? 8u : 16u;
    return blocksX * blocksY * bytesPerBlock;
}

void UnpackRgb565(uint16_t c, uint8_t& outR, uint8_t& outG, uint8_t& outB) {
    const uint8_t r5 = static_cast<uint8_t>((c >> 11) & 0x1Fu);
    const uint8_t g6 = static_cast<uint8_t>((c >> 5) & 0x3Fu);
    const uint8_t b5 = static_cast<uint8_t>(c & 0x1Fu);
    outR = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
    outG = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
    outB = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
}

void DecodeColorBlock(const uint8_t* block, bool allowPunchThroughAlpha, uint8_t outColors[16][4]) {
    const uint16_t c0 = ReadU16LE(block);
    const uint16_t c1 = ReadU16LE(block + 2);
    const uint32_t indices = ReadU32LE(block + 4);

    uint8_t palette[4][4]{};
    UnpackRgb565(c0, palette[0][0], palette[0][1], palette[0][2]);
    palette[0][3] = 255;
    UnpackRgb565(c1, palette[1][0], palette[1][1], palette[1][2]);
    palette[1][3] = 255;

    if (!allowPunchThroughAlpha || c0 > c1) {
        for (int ch = 0; ch < 3; ++ch) {
            palette[2][ch] = static_cast<uint8_t>((2 * palette[0][ch] + palette[1][ch] + 1) / 3);
            palette[3][ch] = static_cast<uint8_t>((palette[0][ch] + 2 * palette[1][ch] + 1) / 3);
        }
        palette[2][3] = 255;
        palette[3][3] = 255;
    } else {
        for (int ch = 0; ch < 3; ++ch) {
            palette[2][ch] = static_cast<uint8_t>((palette[0][ch] + palette[1][ch]) / 2);
            palette[3][ch] = 0;
        }
        palette[2][3] = 255;
        palette[3][3] = 0;
    }

    for (int i = 0; i < 16; ++i) {
        const uint32_t idx = (indices >> (2 * i)) & 0x3u;
        outColors[i][0] = palette[idx][0];
        outColors[i][1] = palette[idx][1];
        outColors[i][2] = palette[idx][2];
        outColors[i][3] = palette[idx][3];
    }
}

void DecodeDxt3AlphaBlock(const uint8_t* block, uint8_t outAlpha[16]) {
    for (int i = 0; i < 8; ++i) {
        const uint8_t byteVal = block[i];
        const uint8_t lo = static_cast<uint8_t>(byteVal & 0x0Fu);
        const uint8_t hi = static_cast<uint8_t>((byteVal >> 4) & 0x0Fu);
        outAlpha[2 * i] = static_cast<uint8_t>((lo << 4) | lo);
        outAlpha[2 * i + 1] = static_cast<uint8_t>((hi << 4) | hi);
    }
}

void DecodeDxt5AlphaBlock(const uint8_t* block, uint8_t outAlpha[16]) {
    uint8_t palette[8]{};
    palette[0] = block[0];
    palette[1] = block[1];

    if (palette[0] > palette[1]) {
        palette[2] = static_cast<uint8_t>((6 * palette[0] + 1 * palette[1] + 3) / 7);
        palette[3] = static_cast<uint8_t>((5 * palette[0] + 2 * palette[1] + 3) / 7);
        palette[4] = static_cast<uint8_t>((4 * palette[0] + 3 * palette[1] + 3) / 7);
        palette[5] = static_cast<uint8_t>((3 * palette[0] + 4 * palette[1] + 3) / 7);
        palette[6] = static_cast<uint8_t>((2 * palette[0] + 5 * palette[1] + 3) / 7);
        palette[7] = static_cast<uint8_t>((1 * palette[0] + 6 * palette[1] + 3) / 7);
    } else {
        palette[2] = static_cast<uint8_t>((4 * palette[0] + 1 * palette[1] + 2) / 5);
        palette[3] = static_cast<uint8_t>((3 * palette[0] + 2 * palette[1] + 2) / 5);
        palette[4] = static_cast<uint8_t>((2 * palette[0] + 3 * palette[1] + 2) / 5);
        palette[5] = static_cast<uint8_t>((1 * palette[0] + 4 * palette[1] + 2) / 5);
        palette[6] = 0;
        palette[7] = 255;
    }

    uint64_t bits = 0;
    for (int i = 0; i < 6; ++i) {
        bits |= (static_cast<uint64_t>(block[2 + i]) << (8 * i));
    }

    for (int i = 0; i < 16; ++i) {
        const uint32_t idx = static_cast<uint32_t>((bits >> (3 * i)) & 0x7u);
        outAlpha[i] = palette[idx];
    }
}

#ifdef _WIN32
template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    T** Put() {
        Reset();
        return &ptr_;
    }
    T* Get() const { return ptr_; }
    T* operator->() const { return ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }

    void Reset() {
        if (ptr_) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

private:
    T* ptr_ = nullptr;
};

class ScopedComInit {
public:
    ScopedComInit() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (SUCCEEDED(hr)) {
            shouldUninit_ = true;
            ok_ = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            // COM is already initialized on this thread in STA mode; safe to use WIC.
            ok_ = true;
        }
    }
    ~ScopedComInit() {
        if (shouldUninit_) {
            CoUninitialize();
        }
    }
    bool Ok() const { return ok_; }

private:
    bool shouldUninit_ = false;
    bool ok_ = false;
};
#endif

} // namespace

const char* DetectedImageFormatName(DetectedImageFormat format) {
    switch (format) {
        case DetectedImageFormat::Jpeg: return "JPEG";
        case DetectedImageFormat::Png: return "PNG";
        case DetectedImageFormat::Tga: return "TGA";
        case DetectedImageFormat::Tmap: return "TMAP";
        case DetectedImageFormat::Tex: return "TEX";
        case DetectedImageFormat::Unknown:
        default: return "Unknown";
    }
}

const char* TextureFormatName(TextureFormat format) {
    switch (format) {
        case TextureFormat::Gray8: return "Gray8";
        case TextureFormat::RGB8: return "RGB8";
        case TextureFormat::RGBA8: return "RGBA8";
        case TextureFormat::DXT1: return "DXT1";
        case TextureFormat::DXT3: return "DXT3";
        case TextureFormat::DXT5: return "DXT5";
        case TextureFormat::Unknown:
        default: return "Unknown";
    }
}

DetectedImageFormat DetectImageFormat(const uint8_t* data, size_t size) {
    if (!data || size < 16) {
        return DetectedImageFormat::Unknown;
    }

    const uint32_t u0 = ReadU32LE(data);
    const uint32_t u1 = ReadU32LE(data + 4);

    if ((u0 == 0xE0FFD8FFu && std::memcmp(data + 6, "JFIF", 4) == 0) ||
        (data[0] == 0xFFu && data[1] == 0xD8u && data[2] == 0xFFu)) {
        return DetectedImageFormat::Jpeg;
    }
    if (u0 == 0x474E5089u) {
        return DetectedImageFormat::Png;
    }
    if (u0 == 0x00020000u && u1 == 0u) {
        return DetectedImageFormat::Tga;
    }
    if (u0 == 0x50414D54u) {
        return DetectedImageFormat::Tmap;
    }
    if (u0 == kTexMagic) {
        return DetectedImageFormat::Tex;
    }
    return DetectedImageFormat::Unknown;
}

DetectedImageFormat DetectImageFormatFile(const std::filesystem::path& path, std::string& outError) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        outError = "Failed to open image file: " + path.string();
        return DetectedImageFormat::Unknown;
    }
    std::array<uint8_t, 16> header{};
    in.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
    const auto bytesRead = static_cast<size_t>(in.gcount());
    if (bytesRead < 16) {
        outError = "Image file shorter than 16 bytes: " + path.string();
        return DetectedImageFormat::Unknown;
    }
    return DetectImageFormat(header.data(), bytesRead);
}

bool LoadTexFile(const std::filesystem::path& path, RuntimeTexture& outTexture, std::string& outError) {
    outTexture = RuntimeTexture{};
    std::vector<uint8_t> bytes;
    if (!ReadWholeFile(path, bytes, outError)) {
        return false;
    }
    if (bytes.size() < sizeof(DiskTexHeader)) {
        outError = "TEX file truncated (smaller than DiskTexHeader): " + path.string();
        return false;
    }

    DiskTexHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(DiskTexHeader));

    if (header.magic != kTexMagic) {
        outError = "Invalid TEX magic in " + path.string();
        return false;
    }
    if (header.width <= 0 || header.height <= 0) {
        outError = "Invalid TEX dimensions in " + path.string();
        return false;
    }

    TextureFormat format = TextureFormat::Unknown;
    bool hasAlpha = false;
    switch (header.format) {
        case 1:
        case 2:
            format = TextureFormat::DXT1;
            hasAlpha = false;
            break;
        case 3:
            format = TextureFormat::DXT3;
            hasAlpha = true;
            break;
        case 4:
            format = TextureFormat::DXT5;
            hasAlpha = true;
            break;
        default:
            outError = "Unsupported TEX compression format code " + std::to_string(header.format) + " in " + path.string();
            return false;
    }

    outTexture.format = format;
    outTexture.width = static_cast<uint32_t>(header.width);
    outTexture.height = static_cast<uint32_t>(header.height);
    outTexture.hasAlpha = hasAlpha;

    size_t offset = sizeof(DiskTexHeader);
    uint32_t w = outTexture.width;
    uint32_t h = outTexture.height;

    while (w > 0 || h > 0) {
        if (offset + sizeof(DiskTexMipHeader) > bytes.size()) {
            outError = "TEX file truncated while reading DiskTexMipHeader: " + path.string();
            return false;
        }
        DiskTexMipHeader mipHeader{};
        std::memcpy(&mipHeader, bytes.data() + offset, sizeof(DiskTexMipHeader));
        offset += sizeof(DiskTexMipHeader);

        const uint32_t expectedBytes = ExpectedDxtMipByteSize(w, h, format);
        if (mipHeader.dataSize != expectedBytes) {
            outError = "TEX mip size mismatch in " + path.string() +
                       " (expected " + std::to_string(expectedBytes) +
                       ", got " + std::to_string(mipHeader.dataSize) + ")";
            return false;
        }
        if (offset + mipHeader.dataSize > bytes.size()) {
            outError = "TEX file truncated while reading mip pixel blocks: " + path.string();
            return false;
        }

        RuntimeMipLevel mip;
        mip.width = w;
        mip.height = h;
        mip.flagsOrLevel = mipHeader.flagsOrLevel;
        mip.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                        bytes.begin() + static_cast<std::ptrdiff_t>(offset + mipHeader.dataSize));
        outTexture.mips.push_back(std::move(mip));
        offset += mipHeader.dataSize;

        w /= 2;
        h /= 2;
        if (w == 0 && h == 0) {
            break;
        }
        if (w == 0) {
            w = 1;
        }
        if (h == 0) {
            h = 1;
        }
    }

    if (offset != bytes.size()) {
        outError = "TEX file has trailing unexpected bytes (" +
                   std::to_string(bytes.size() - offset) + " B) in " + path.string();
        return false;
    }

    return true;
}

namespace {

bool LoadWicImageFile(const std::filesystem::path& path,
                      const char* formatLabel,
                      RuntimeTexture& outTexture,
                      std::string& outError) {
#ifdef _WIN32
    ScopedComInit com;
    if (!com.Ok()) {
        outError = std::string("Failed to initialize COM for WIC ") + formatLabel + " decoding";
        return false;
    }

    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory,
                                  nullptr,
                                  CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(factory.Put()));
    if (FAILED(hr)) {
        outError = "Failed to create IWICImagingFactory";
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    const std::wstring wpath = path.wstring();
    hr = factory->CreateDecoderFromFilename(wpath.c_str(),
                                            nullptr,
                                            GENERIC_READ,
                                            WICDecodeMetadataCacheOnLoad,
                                            decoder.Put());
    if (FAILED(hr)) {
        outError = std::string("WIC failed to open ") + formatLabel + " decoder for: " + path.string();
        return false;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, frame.Put());
    if (FAILED(hr)) {
        outError = std::string("WIC failed to read ") + formatLabel + " frame 0: " + path.string();
        return false;
    }

    UINT w = 0;
    UINT h = 0;
    hr = frame->GetSize(&w, &h);
    if (FAILED(hr) || w == 0 || h == 0) {
        outError = std::string("Invalid ") + formatLabel + " dimensions in: " + path.string();
        return false;
    }

    WICPixelFormatGUID srcFormat{};
    hr = frame->GetPixelFormat(&srcFormat);
    if (FAILED(hr)) {
        outError = std::string("Failed to query ") + formatLabel + " pixel format: " + path.string();
        return false;
    }

    WICPixelFormatGUID dstFormat = GUID_WICPixelFormat32bppRGBA;
    TextureFormat texFormat = TextureFormat::RGBA8;
    uint32_t bytesPerPixel = 4;
    bool hasAlpha = true;

    if (IsEqualGUID(srcFormat, GUID_WICPixelFormat8bppGray) ||
        IsEqualGUID(srcFormat, GUID_WICPixelFormat16bppGray)) {
        dstFormat = GUID_WICPixelFormat8bppGray;
        texFormat = TextureFormat::Gray8;
        bytesPerPixel = 1;
        hasAlpha = false;
    } else if (IsEqualGUID(srcFormat, GUID_WICPixelFormat24bppRGB) ||
               IsEqualGUID(srcFormat, GUID_WICPixelFormat24bppBGR) ||
               IsEqualGUID(srcFormat, GUID_WICPixelFormat48bppRGB) ||
               IsEqualGUID(srcFormat, GUID_WICPixelFormat48bppBGR)) {
        dstFormat = GUID_WICPixelFormat24bppRGB;
        texFormat = TextureFormat::RGB8;
        bytesPerPixel = 3;
        hasAlpha = false;
    }

    IWICBitmapSource* source = frame.Get();
    ComPtr<IWICFormatConverter> converter;
    if (!IsEqualGUID(srcFormat, dstFormat)) {
        hr = factory->CreateFormatConverter(converter.Put());
        if (FAILED(hr)) {
            outError = "Failed to create WIC format converter";
            return false;
        }
        hr = converter->Initialize(frame.Get(),
                                   dstFormat,
                                   WICBitmapDitherTypeNone,
                                   nullptr,
                                   0.0,
                                   WICBitmapPaletteTypeCustom);
        if (FAILED(hr)) {
            outError = std::string("WIC failed to convert ") + formatLabel + " pixel format: " + path.string();
            return false;
        }
        source = converter.Get();
    }

    const uint32_t stride = w * bytesPerPixel;
    const uint32_t bufferSize = stride * h;

    RuntimeMipLevel mip;
    mip.width = w;
    mip.height = h;
    mip.flagsOrLevel = 0;
    mip.data.resize(bufferSize);

    hr = source->CopyPixels(nullptr, stride, bufferSize, mip.data.data());
    if (FAILED(hr)) {
        outError = std::string("WIC failed to copy ") + formatLabel + " pixels: " + path.string();
        return false;
    }

    outTexture.format = texFormat;
    outTexture.width = w;
    outTexture.height = h;
    outTexture.hasAlpha = hasAlpha;
    outTexture.mips.push_back(std::move(mip));
    return true;
#else
    (void)path;
    (void)outTexture;
    outError = std::string(formatLabel) + " decoding requires Windows Imaging Component (WIC) in this build";
    return false;
#endif
}

} // namespace

bool LoadPngFile(const std::filesystem::path& path, RuntimeTexture& outTexture, std::string& outError) {
    outTexture = RuntimeTexture{};
    if (DetectImageFormatFile(path, outError) != DetectedImageFormat::Png) {
        if (outError.empty()) {
            outError = "File does not have PNG signature: " + path.string();
        }
        return false;
    }
    return LoadWicImageFile(path, "PNG", outTexture, outError);
}

bool LoadJpegFile(const std::filesystem::path& path, RuntimeTexture& outTexture, std::string& outError) {
    outTexture = RuntimeTexture{};
    if (DetectImageFormatFile(path, outError) != DetectedImageFormat::Jpeg) {
        if (outError.empty()) {
            outError = "File does not have JPEG signature: " + path.string();
        }
        return false;
    }
    return LoadWicImageFile(path, "JPEG", outTexture, outError);
}

bool LoadTgaFile(const std::filesystem::path& path, RuntimeTexture& outTexture, std::string& outError) {
    // SRC: ChromeEngine2.c:209648-209695 (SaveImage 18-byte uncompressed TGA), docs/re/RE-029-save-load-and-quicksave.md §3.4
    outTexture = RuntimeTexture{};
    std::vector<uint8_t> bytes;
    if (!ReadWholeFile(path, bytes, outError)) {
        return false;
    }
    if (bytes.size() < sizeof(DiskTgaHeader)) {
        outError = "TGA file truncated (smaller than DiskTgaHeader): " + path.string();
        return false;
    }

    DiskTgaHeader hdr{};
    std::memcpy(&hdr, bytes.data(), sizeof(DiskTgaHeader));

    if (hdr.image_type != 2u || hdr.color_map_type != 0u) {
        outError = "Unsupported TGA image_type/color_map_type in " + path.string();
        return false;
    }
    if (hdr.width == 0 || hdr.height == 0) {
        outError = "Invalid TGA dimensions in " + path.string();
        return false;
    }
    if (hdr.bpp != 24u && hdr.bpp != 32u) {
        outError = "Unsupported TGA bpp (expected 24 or 32) in " + path.string();
        return false;
    }

    const size_t bytesPerPixel = hdr.bpp / 8u;
    const size_t pixelOffset = sizeof(DiskTgaHeader) + static_cast<size_t>(hdr.id_length);
    const size_t pixelCount = static_cast<size_t>(hdr.width) * static_cast<size_t>(hdr.height);
    const size_t requiredBytes = pixelOffset + pixelCount * bytesPerPixel;
    if (bytes.size() < requiredBytes) {
        outError = "TGA pixel payload truncated in " + path.string();
        return false;
    }

    const bool topDown = (hdr.descriptor & 0x20u) != 0u;
    outTexture.width = hdr.width;
    outTexture.height = hdr.height;
    outTexture.format = (hdr.bpp == 32u) ? TextureFormat::RGBA8 : TextureFormat::RGB8;
    outTexture.hasAlpha = (hdr.bpp == 32u);

    RuntimeMipLevel mip{};
    mip.width = hdr.width;
    mip.height = hdr.height;
    mip.data.resize(pixelCount * bytesPerPixel);

    const uint8_t* srcBase = bytes.data() + pixelOffset;
    const size_t rowBytes = static_cast<size_t>(hdr.width) * bytesPerPixel;

    for (uint32_t y = 0; y < hdr.height; ++y) {
        const uint32_t srcY = topDown ? y : (hdr.height - 1u - y);
        const uint8_t* srcRow = srcBase + static_cast<size_t>(srcY) * rowBytes;
        uint8_t* dstRow = mip.data.data() + static_cast<size_t>(y) * rowBytes;
        for (uint32_t x = 0; x < hdr.width; ++x) {
            const uint8_t* sp = srcRow + static_cast<size_t>(x) * bytesPerPixel;
            uint8_t* dp = dstRow + static_cast<size_t>(x) * bytesPerPixel;
            // BGR(A) -> RGB(A)
            dp[0] = sp[2];
            dp[1] = sp[1];
            dp[2] = sp[0];
            if (bytesPerPixel == 4u) {
                dp[3] = sp[3];
            }
        }
    }

    outTexture.mips.push_back(std::move(mip));
    return true;
}

bool LoadImageFile(const std::filesystem::path& path, RuntimeTexture& outTexture, std::string& outError) {
    const DetectedImageFormat detected = DetectImageFormatFile(path, outError);
    switch (detected) {
        case DetectedImageFormat::Tex:
            return LoadTexFile(path, outTexture, outError);
        case DetectedImageFormat::Png:
            return LoadPngFile(path, outTexture, outError);
        case DetectedImageFormat::Jpeg:
            return LoadJpegFile(path, outTexture, outError);
        case DetectedImageFormat::Tga:
            return LoadTgaFile(path, outTexture, outError);
        case DetectedImageFormat::Tmap:
            CHROME_STUB("ImageDecoder::LoadTmap");
            outError = "TMAP decoding is stubbed (outside RE-003 core scope): " + path.string();
            return false;
        case DetectedImageFormat::Unknown:
        default:
            if (outError.empty()) {
                outError = "Unknown image format: " + path.string();
            }
            return false;
    }
}

bool DecodeDxtMipToRgba8(const RuntimeMipLevel& mip,
                         TextureFormat format,
                         std::vector<uint8_t>& outRgba8,
                         std::string& outError) {
    if (mip.width == 0 || mip.height == 0) {
        outError = "Cannot decode empty mip level";
        return false;
    }
    if (format != TextureFormat::DXT1 &&
        format != TextureFormat::DXT3 &&
        format != TextureFormat::DXT5) {
        outError = "DecodeDxtMipToRgba8 called with non-DXT format";
        return false;
    }

    const uint32_t expectedBytes = ExpectedDxtMipByteSize(mip.width, mip.height, format);
    if (mip.data.size() < expectedBytes) {
        outError = "DXT mip buffer smaller than expected";
        return false;
    }

    outRgba8.assign(static_cast<size_t>(mip.width) * mip.height * 4u, 0);

    const uint32_t blocksX = std::max(1u, (mip.width + 3u) / 4u);
    const uint32_t blocksY = std::max(1u, (mip.height + 3u) / 4u);
    const size_t bytesPerBlock = (format == TextureFormat::DXT1) ? 8u : 16u;

    for (uint32_t by = 0; by < blocksY; ++by) {
        for (uint32_t bx = 0; bx < blocksX; ++bx) {
            const uint8_t* blockPtr = mip.data.data() + (static_cast<size_t>(by) * blocksX + bx) * bytesPerBlock;

            uint8_t colors[16][4]{};
            uint8_t alphas[16]{};

            if (format == TextureFormat::DXT1) {
                DecodeColorBlock(blockPtr, true, colors);
            } else if (format == TextureFormat::DXT3) {
                DecodeDxt3AlphaBlock(blockPtr, alphas);
                DecodeColorBlock(blockPtr + 8, false, colors);
                for (int i = 0; i < 16; ++i) {
                    colors[i][3] = alphas[i];
                }
            } else { // DXT5
                DecodeDxt5AlphaBlock(blockPtr, alphas);
                DecodeColorBlock(blockPtr + 8, false, colors);
                for (int i = 0; i < 16; ++i) {
                    colors[i][3] = alphas[i];
                }
            }

            for (uint32_t py = 0; py < 4; ++py) {
                const uint32_t y = by * 4u + py;
                if (y >= mip.height) {
                    continue;
                }
                for (uint32_t px = 0; px < 4; ++px) {
                    const uint32_t x = bx * 4u + px;
                    if (x >= mip.width) {
                        continue;
                    }
                    const int srcIdx = static_cast<int>(py * 4u + px);
                    const size_t dstOffset = (static_cast<size_t>(y) * mip.width + x) * 4u;
                    outRgba8[dstOffset + 0] = colors[srcIdx][0];
                    outRgba8[dstOffset + 1] = colors[srcIdx][1];
                    outRgba8[dstOffset + 2] = colors[srcIdx][2];
                    outRgba8[dstOffset + 3] = colors[srcIdx][3];
                }
            }
        }
    }

    return true;
}

bool SaveRgba8Png(const std::filesystem::path& path,
                  uint32_t width,
                  uint32_t height,
                  const uint8_t* rgbaPixels,
                  std::string& outError) {
#ifdef _WIN32
    if (width == 0 || height == 0 || rgbaPixels == nullptr) {
        outError = "SaveRgba8Png: invalid dimensions or null pixel buffer";
        return false;
    }

    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool needUninit = SUCCEEDED(hrInit);

    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory,
                                  nullptr,
                                  CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(factory.Put()));
    if (FAILED(hr)) {
        if (needUninit) CoUninitialize();
        outError = "SaveRgba8Png: failed to create IWICImagingFactory";
        return false;
    }

    ComPtr<IWICStream> stream;
    hr = factory->CreateStream(stream.Put());
    if (SUCCEEDED(hr)) {
        hr = stream->InitializeFromFilename(path.wstring().c_str(), GENERIC_WRITE);
    }
    ComPtr<IWICBitmapEncoder> encoder;
    if (SUCCEEDED(hr)) {
        hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.Put());
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    }
    ComPtr<IWICBitmapFrameEncode> frame;
    if (SUCCEEDED(hr)) {
        hr = encoder->CreateNewFrame(frame.Put(), nullptr);
    }
    if (SUCCEEDED(hr)) {
        hr = frame->Initialize(nullptr);
    }
    if (SUCCEEDED(hr)) {
        hr = frame->SetSize(width, height);
    }
    WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(hr)) {
        hr = frame->SetPixelFormat(&pixelFormat);
    }

    // Convert RGBA8 -> BGRA8 for WIC PNG encoder
    std::vector<uint8_t> bgra(static_cast<size_t>(width) * height * 4u);
    for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) {
        bgra[i * 4 + 0] = rgbaPixels[i * 4 + 2];
        bgra[i * 4 + 1] = rgbaPixels[i * 4 + 1];
        bgra[i * 4 + 2] = rgbaPixels[i * 4 + 0];
        bgra[i * 4 + 3] = rgbaPixels[i * 4 + 3];
    }

    const UINT stride = width * 4u;
    if (SUCCEEDED(hr)) {
        hr = frame->WritePixels(height, stride, static_cast<UINT>(bgra.size()), bgra.data());
    }
    if (SUCCEEDED(hr)) {
        hr = frame->Commit();
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->Commit();
    }

    if (needUninit) {
        CoUninitialize();
    }
    if (FAILED(hr)) {
        outError = "SaveRgba8Png: WIC encoding failed for " + path.string();
        return false;
    }
    return true;
#else
    (void)path; (void)width; (void)height; (void)rgbaPixels;
    outError = "SaveRgba8Png: only implemented on Windows";
    return false;
#endif
}

} // namespace chrome::assets
