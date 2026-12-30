#include "nav/terrain_type_map.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#include <objbase.h>
#include <wincodec.h>
#endif

namespace chrome::nav {

namespace {

#ifdef _WIN32
class ScopedComNav {
public:
    ScopedComNav() {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr == RPC_E_CHANGED_MODE) {
            hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        }
        if (SUCCEEDED(hr)) {
            needUninit_ = true;
            ok_ = true;
        } else if (hr == S_FALSE) {
            ok_ = true;
        }
    }
    ~ScopedComNav() {
        if (needUninit_) {
            CoUninitialize();
        }
    }
    bool Ok() const { return ok_; }
private:
    bool ok_ = false;
    bool needUninit_ = false;
};

template <typename T>
class ComPtrNav {
public:
    ComPtrNav() = default;
    ~ComPtrNav() { Reset(); }
    ComPtrNav(const ComPtrNav&) = delete;
    ComPtrNav& operator=(const ComPtrNav&) = delete;
    T* Get() const { return ptr_; }
    T** Put() { Reset(); return &ptr_; }
    T* operator->() const { return ptr_; }
    void Reset() {
        if (ptr_) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }
private:
    T* ptr_ = nullptr;
};
#endif

} // namespace

void RuntimeTerrainTypeMap::Clear() {
    width_ = 0;
    height_ = 0;
    paddedWidth_ = 0;
    paddedHeight_ = 0;
    sizeX_ = 0.0f;
    sizeZ_ = 0.0f;
    originX_ = 0.0f;
    originZ_ = 0.0f;
    halfSizeX_ = 0.0f;
    halfSizeZ_ = 0.0f;
    centerX_ = 0.0f;
    centerZ_ = 0.0f;
    scaleX_ = 0.0f;
    scaleZ_ = 0.0f;
    cells_.clear();
}

void RuntimeTerrainTypeMap::ReplicateBorders() {
    // SRC: ChromeEngine2.c:23410-23462 (1-px clamp border on [0, w+1] and [0, h+1])
    if (width_ <= 0 || height_ <= 0) return;
    // Left and right border columns for interior rows
    for (int32_t z = 1; z <= height_; ++z) {
        const size_t row = static_cast<size_t>(z) * static_cast<size_t>(paddedWidth_);
        cells_[row + 0] = cells_[row + 1];
        cells_[row + static_cast<size_t>(width_ + 1)] = cells_[row + static_cast<size_t>(width_)];
    }
    // Top row (z = 0) mirrors z = 1; bottom row (z = height + 1) mirrors z = height
    const size_t rowBytes = static_cast<size_t>(paddedWidth_);
    std::memcpy(cells_.data(), cells_.data() + rowBytes, rowBytes);
    std::memcpy(cells_.data() + static_cast<size_t>(height_ + 1) * rowBytes,
                cells_.data() + static_cast<size_t>(height_) * rowBytes,
                rowBytes);
}

bool RuntimeTerrainTypeMap::InitFromRawIndices(int32_t width,
                                               int32_t height,
                                               const uint8_t* rawIndices,
                                               float originX,
                                               float originZ,
                                               float sizeX,
                                               float sizeZ) {
    // SRC: ChromeEngine2.c:23380-23462 (FUN_1001e920 CTerrainTypeMap::Init)
    Clear();
    if (width <= 0 || height <= 0 || !rawIndices ||
        !std::isfinite(sizeX) || !std::isfinite(sizeZ) || sizeX <= 0.0f || sizeZ <= 0.0f) {
        return false;
    }

    width_ = width;
    height_ = height;
    paddedWidth_ = width + 2;
    paddedHeight_ = height + 2;
    originX_ = originX;
    originZ_ = originZ;
    sizeX_ = sizeX;
    sizeZ_ = sizeZ;
    halfSizeX_ = sizeX * 0.5f;
    halfSizeZ_ = sizeZ * 0.5f;
    centerX_ = originX + halfSizeX_;
    centerZ_ = originZ + halfSizeZ_;
    scaleX_ = static_cast<float>(width) / sizeX;
    scaleZ_ = static_cast<float>(height) / sizeZ;

    cells_.assign(static_cast<size_t>(paddedWidth_) * static_cast<size_t>(paddedHeight_), 0u);
    for (int32_t z = 0; z < height_; ++z) {
        std::memcpy(cells_.data() + static_cast<size_t>(z + 1) * static_cast<size_t>(paddedWidth_) + 1u,
                    rawIndices + static_cast<size_t>(z) * static_cast<size_t>(width_),
                    static_cast<size_t>(width_));
    }
    ReplicateBorders();
    return true;
}

bool RuntimeTerrainTypeMap::InitFromPngFile(const std::filesystem::path& pngPath,
                                            float originX,
                                            float originZ,
                                            float sizeX,
                                            float sizeZ,
                                            std::string& outError) {
    // SRC: ChromeEngine2.c:23380-23462 (FUN_1001e920: raw 8-bit indexed palette indices, NOT RGBA),
    //      docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md §3.2
    Clear();
#ifdef _WIN32
    ScopedComNav com;
    if (!com.Ok()) {
        outError = "Failed to initialize COM for WIC TerrainTypeMap decoding";
        return false;
    }

    ComPtrNav<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory,
                                  nullptr,
                                  CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(factory.Put()));
    if (FAILED(hr)) {
        outError = "Failed to create IWICImagingFactory for TerrainTypeMap";
        return false;
    }

    ComPtrNav<IWICBitmapDecoder> decoder;
    const std::wstring wpath = pngPath.wstring();
    hr = factory->CreateDecoderFromFilename(wpath.c_str(),
                                            nullptr,
                                            GENERIC_READ,
                                            WICDecodeMetadataCacheOnLoad,
                                            decoder.Put());
    if (FAILED(hr)) {
        outError = "WIC failed to open TerrainTypeMap PNG: " + pngPath.string();
        return false;
    }

    ComPtrNav<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, frame.Put());
    if (FAILED(hr)) {
        outError = "WIC failed to read frame 0 of TerrainTypeMap PNG: " + pngPath.string();
        return false;
    }

    UINT w = 0, h = 0;
    hr = frame->GetSize(&w, &h);
    if (FAILED(hr) || w == 0 || h == 0) {
        outError = "Invalid TerrainTypeMap PNG dimensions: " + pngPath.string();
        return false;
    }

    WICPixelFormatGUID srcFormat{};
    hr = frame->GetPixelFormat(&srcFormat);
    if (FAILED(hr)) {
        outError = "WIC failed to query TerrainTypeMap pixel format: " + pngPath.string();
        return false;
    }

    std::vector<uint8_t> rawIndices(static_cast<size_t>(w) * static_cast<size_t>(h), 0u);
    if (IsEqualGUID(srcFormat, GUID_WICPixelFormat8bppIndexed) ||
        IsEqualGUID(srcFormat, GUID_WICPixelFormat8bppGray)) {
        // Read raw 8-bit palette indices directly without RGBA expansion
        hr = frame->CopyPixels(nullptr, w, static_cast<UINT>(rawIndices.size()), rawIndices.data());
        if (FAILED(hr)) {
            outError = "WIC failed to copy 8bpp indexed pixels from: " + pngPath.string();
            return false;
        }
    } else {
        // Fallback for non-8bpp PNGs: convert to 8bppGray
        ComPtrNav<IWICFormatConverter> converter;
        hr = factory->CreateFormatConverter(converter.Put());
        if (FAILED(hr)) {
            outError = "WIC failed to create format converter for TerrainTypeMap";
            return false;
        }
        hr = converter->Initialize(frame.Get(),
                                   GUID_WICPixelFormat8bppGray,
                                   WICBitmapDitherTypeNone,
                                   nullptr,
                                   0.0,
                                   WICBitmapPaletteTypeCustom);
        if (FAILED(hr)) {
            outError = "WIC failed to convert TerrainTypeMap to 8bpp: " + pngPath.string();
            return false;
        }
        hr = converter->CopyPixels(nullptr, w, static_cast<UINT>(rawIndices.size()), rawIndices.data());
        if (FAILED(hr)) {
            outError = "WIC failed to copy converted pixels from: " + pngPath.string();
            return false;
        }
    }

    if (!InitFromRawIndices(static_cast<int32_t>(w),
                            static_cast<int32_t>(h),
                            rawIndices.data(),
                            originX,
                            originZ,
                            sizeX,
                            sizeZ)) {
        outError = "Invalid TerrainTypeMap world bounds for: " + pngPath.string();
        return false;
    }
    return true;
#else
    (void)pngPath; (void)originX; (void)originZ; (void)sizeX; (void)sizeZ;
    outError = "TerrainTypeMap PNG decoding requires Windows WIC";
    return false;
#endif
}

int32_t RuntimeTerrainTypeMap::GetTerrainType(float x, float z) const {
    // SRC: ChromeEngine2.c:23490-23540 (FUN_1001ea40: returns 0..255 or -1 if out of bounds)
    if (!IsValid()) {
        return -1;
    }
    // SRC: ChromeEngine2.c:23500 (FUN_1001ea40: strict > halfSize)
    if (std::fabs(x - centerX_) > halfSizeX_ || std::fabs(z - centerZ_) > halfSizeZ_) {
        return -1;
    }
    const int32_t ix = std::clamp(static_cast<int32_t>(std::floor((x - originX_) * scaleX_)), 0, width_ - 1);
    const int32_t iz = std::clamp(static_cast<int32_t>(std::floor((z - originZ_) * scaleZ_)), 0, height_ - 1);
    return static_cast<int32_t>(PaddedCell(ix + 1, iz + 1));
}

int32_t RuntimeTerrainTypeMap::GetTerrainTypeSmooth(float x, float z, int32_t value) const {
    // SRC: ChromeEngine2.c:23555-23618 (FUN_1001eb10 PCF 2x2 filter),
    //      docs/re/RE-033-vehicles-ragdoll-portals-pathmap.md §3.2
    if (!IsValid()) {
        return -1;
    }
    // SRC: ChromeEngine2.c:23500 (FUN_1001ea40: strict > halfSize)
    if (std::fabs(x - centerX_) > halfSizeX_ || std::fabs(z - centerZ_) > halfSizeZ_) {
        return -1;
    }
    const float fx = (x - originX_) * scaleX_ - 0.5f;
    const float fz = (z - originZ_) * scaleZ_ - 0.5f;
    const int32_t ix = static_cast<int32_t>(std::floor(fx));
    const int32_t iz = static_cast<int32_t>(std::floor(fz));
    const float tx = fx - static_cast<float>(ix);
    const float tz = fz - static_cast<float>(iz);

    const int32_t px0 = std::clamp(ix + 1, 0, width_);
    const int32_t pz0 = std::clamp(iz + 1, 0, height_);

    const float c00 = (static_cast<int32_t>(PaddedCell(px0,     pz0    )) == value) ? 1.0f : 0.0f;
    const float c10 = (static_cast<int32_t>(PaddedCell(px0 + 1, pz0    )) == value) ? 1.0f : 0.0f;
    const float c01 = (static_cast<int32_t>(PaddedCell(px0,     pz0 + 1)) == value) ? 1.0f : 0.0f;
    const float c11 = (static_cast<int32_t>(PaddedCell(px0 + 1, pz0 + 1)) == value) ? 1.0f : 0.0f;

    const float blend = (c01 * tz + c00 * (1.0f - tz)) * (1.0f - tx) +
                        (c11 * tz + c10 * (1.0f - tz)) * tx;
    return (blend > 0.5f) ? 1 : 0;
}

void RuntimeTerrainTypeMap::SetTerrainType(float x, float z, int32_t value) {
    // SRC: ChromeEngine2.c:23465-23488 (FUN_1001e980)
    if (!IsValid()) {
        return;
    }
    // SRC: ChromeEngine2.c:23500 (FUN_1001ea40: strict > halfSize)
    if (std::fabs(x - centerX_) > halfSizeX_ || std::fabs(z - centerZ_) > halfSizeZ_) {
        return;
    }
    const int32_t ix = std::clamp(static_cast<int32_t>(std::floor((x - originX_) * scaleX_)), 0, width_ - 1);
    const int32_t iz = std::clamp(static_cast<int32_t>(std::floor((z - originZ_) * scaleZ_)), 0, height_ - 1);
    const uint8_t v = static_cast<uint8_t>(std::clamp(value, 0, 255));
    cells_[static_cast<size_t>(iz + 1) * static_cast<size_t>(paddedWidth_) + static_cast<size_t>(ix + 1)] = v;
    if (ix == 0 || ix == width_ - 1 || iz == 0 || iz == height_ - 1) {
        ReplicateBorders();
    }
}

} // namespace chrome::nav
