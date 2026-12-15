#include "media/AccentExtractor.hpp"

#include "core/Logger.hpp"

#include <windows.h>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>

namespace lyrx::media {

using Microsoft::WRL::ComPtr;

namespace {

std::atomic<std::uint64_t> g_nextGenerationId{1};

struct ComScopeGuard {
    bool shouldUninitialize = false;
    ~ComScopeGuard() {
        if (shouldUninitialize) {
            CoUninitialize();
        }
    }
};

struct HslColor {
    float h = 0.0f; // [0, 360)
    float s = 0.0f; // [0, 1]
    float l = 0.0f; // [0, 1]
};

HslColor RgbToHsl(float r, float g, float b) noexcept {
    const float maxC = std::max({r, g, b});
    const float minC = std::min({r, g, b});
    const float delta = maxC - minC;

    HslColor hsl;
    hsl.l = 0.5f * (maxC + minC);

    if (delta <= 1e-5f) {
        hsl.h = 0.0f;
        hsl.s = 0.0f;
        return hsl;
    }

    hsl.s = (hsl.l > 0.5f)
        ? (delta / std::max(1e-5f, 2.0f - maxC - minC))
        : (delta / std::max(1e-5f, maxC + minC));

    float hue = 0.0f;
    if (maxC == r) {
        hue = (g - b) / delta + (g < b ? 6.0f : 0.0f);
    } else if (maxC == g) {
        hue = (b - r) / delta + 2.0f;
    } else {
        hue = (r - g) / delta + 4.0f;
    }
    hsl.h = std::fmod(hue * 60.0f + 360.0f, 360.0f);
    return hsl;
}

float HueToRgb(float p, float q, float t) noexcept {
    if (t < 0.0f) {
        t += 1.0f;
    }
    if (t > 1.0f) {
        t -= 1.0f;
    }
    if (t < 1.0f / 6.0f) {
        return p + (q - p) * 6.0f * t;
    }
    if (t < 0.5f) {
        return q;
    }
    if (t < 2.0f / 3.0f) {
        return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
    }
    return p;
}

core::ColorRgba HslToRgb(float hDeg, float s, float l) noexcept {
    const float h = std::fmod(std::fmod(hDeg, 360.0f) + 360.0f, 360.0f) / 360.0f;
    if (s <= 1e-5f) {
        return core::ColorRgba{l, l, l, 1.0f};
    }

    const float q = (l < 0.5f) ? (l * (1.0f + s)) : (l + s - l * s);
    const float p = 2.0f * l - q;
    return core::ColorRgba{
        std::clamp(HueToRgb(p, q, h + 1.0f / 3.0f), 0.0f, 1.0f),
        std::clamp(HueToRgb(p, q, h), 0.0f, 1.0f),
        std::clamp(HueToRgb(p, q, h - 1.0f / 3.0f), 0.0f, 1.0f),
        1.0f
    };
}

} // namespace

core::Result<AccentExtractionResult> AccentExtractor::ExtractFromEncodedBytes(
    const std::uint8_t* data,
    std::size_t size,
    std::uint32_t maxDimension) {
    if (data == nullptr || size == 0) {
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::InvalidArgument, "Empty image payload");
    }
    if (size > 32ULL * 1024ULL * 1024ULL) {
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::InvalidArgument, "Image payload exceeds 32 MB limit");
    }
    if (maxDimension == 0) {
        maxDimension = 128;
    }

    ComScopeGuard comGuard;
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factory));
    if (hr == CO_E_NOTINITIALIZED) {
        const HRESULT initHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);
        if (SUCCEEDED(initHr)) {
            comGuard.shouldUninitialize = true;
            hr = CoCreateInstance(
                CLSID_WICImagingFactory,
                nullptr,
                CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&factory));
        }
    }
    if (FAILED(hr) || !factory) {
        core::Logger::LogHr(core::LogLevel::Warn, "Media", "CoCreateInstance(WICImagingFactory)", hr);
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::Win32Failure, "Failed to create WICImagingFactory", hr);
    }

    ComPtr<IWICStream> stream;
    hr = factory->CreateStream(&stream);
    if (FAILED(hr) || !stream) {
        core::Logger::LogHr(core::LogLevel::Warn, "Media", "WIC::CreateStream", hr);
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::Win32Failure, "WIC CreateStream failed", hr);
    }

    // IWICStream::InitializeFromMemory requires a mutable pointer signature, though it does not mutate read-only inputs.
    hr = stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size));
    if (FAILED(hr)) {
        core::Logger::LogHr(core::LogLevel::Warn, "Media", "WIC::InitializeFromMemory", hr);
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::ParseFailure, "WIC InitializeFromMemory failed", hr);
    }

    ComPtr<IWICBitmapDecoder> decoder;
    hr = factory->CreateDecoderFromStream(
        stream.Get(),
        nullptr,
        WICDecodeMetadataCacheOnDemand,
        &decoder);
    if (FAILED(hr) || !decoder) {
        core::Logger::LogHr(core::LogLevel::Warn, "Media", "WIC::CreateDecoderFromStream", hr);
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::ParseFailure, "WIC CreateDecoderFromStream failed", hr);
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    hr = decoder->GetFrame(0, &frame);
    if (FAILED(hr) || !frame) {
        core::Logger::LogHr(core::LogLevel::Warn, "Media", "WIC::GetFrame(0)", hr);
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::ParseFailure, "WIC GetFrame failed", hr);
    }

    UINT srcWidth = 0;
    UINT srcHeight = 0;
    hr = frame->GetSize(&srcWidth, &srcHeight);
    if (FAILED(hr) || srcWidth == 0 || srcHeight == 0) {
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::ParseFailure, "Invalid decoded thumbnail dimensions", hr);
    }

    UINT dstWidth = srcWidth;
    UINT dstHeight = srcHeight;
    if (srcWidth > maxDimension || srcHeight > maxDimension) {
        const double scale = std::min(
            static_cast<double>(maxDimension) / static_cast<double>(srcWidth),
            static_cast<double>(maxDimension) / static_cast<double>(srcHeight));
        dstWidth = std::max<UINT>(1, static_cast<UINT>(std::lround(static_cast<double>(srcWidth) * scale)));
        dstHeight = std::max<UINT>(1, static_cast<UINT>(std::lround(static_cast<double>(srcHeight) * scale)));
    }

    ComPtr<IWICBitmapSource> source = frame;
    if (dstWidth != srcWidth || dstHeight != srcHeight) {
        ComPtr<IWICBitmapScaler> scaler;
        hr = factory->CreateBitmapScaler(&scaler);
        if (SUCCEEDED(hr) && scaler) {
            hr = scaler->Initialize(frame.Get(), dstWidth, dstHeight, WICBitmapInterpolationModeFant);
            if (SUCCEEDED(hr)) {
                source = scaler;
            }
        }
    }

    ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::Win32Failure, "WIC CreateFormatConverter failed", hr);
    }

    hr = converter->Initialize(
        source.Get(),
        GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0f,
        WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        core::Logger::LogHr(core::LogLevel::Warn, "Media", "WIC::FormatConverter::Initialize", hr);
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::ParseFailure, "WIC format conversion to PBGRA failed", hr);
    }

    const UINT stride = dstWidth * 4U;
    const UINT bufferSize = stride * dstHeight;

    AccentExtractionResult result;
    result.thumbnail.width = dstWidth;
    result.thumbnail.height = dstHeight;
    result.thumbnail.bgraPixels.resize(bufferSize);
    result.thumbnail.generationId = g_nextGenerationId.fetch_add(1, std::memory_order_relaxed);

    hr = converter->CopyPixels(
        nullptr,
        stride,
        bufferSize,
        result.thumbnail.bgraPixels.data());
    if (FAILED(hr)) {
        core::Logger::LogHr(core::LogLevel::Warn, "Media", "WIC::CopyPixels", hr);
        return core::Result<AccentExtractionResult>::Err(
            core::ErrorCode::ParseFailure, "WIC CopyPixels failed", hr);
    }

    if (const auto accent = ExtractAccentColor(result.thumbnail)) {
        result.hasAccentColor = true;
        result.accentColor = *accent;
    }

    return core::Result<AccentExtractionResult>::Ok(std::move(result));
}

std::optional<core::ColorRgba> AccentExtractor::ExtractAccentColor(const core::ImageBuffer& image) {
    if (image.width == 0 || image.height == 0) {
        return std::nullopt;
    }
    const std::size_t expectedBytes = static_cast<std::size_t>(image.width) *
                                      static_cast<std::size_t>(image.height) * 4ULL;
    if (image.bgraPixels.size() < expectedBytes) {
        return std::nullopt;
    }

    constexpr std::size_t kHueBuckets = 24;
    struct Bucket {
        double weight = 0.0;
        double sumR = 0.0;
        double sumG = 0.0;
        double sumB = 0.0;
    };
    std::array<Bucket, kHueBuckets> buckets{};

    double monoWeight = 0.0;
    double monoSumR = 0.0;
    double monoSumG = 0.0;
    double monoSumB = 0.0;

    const std::uint32_t totalPixels = image.width * image.height;
    const std::uint32_t step = std::max<std::uint32_t>(1, totalPixels / 4096U);

    for (std::uint32_t idx = 0; idx < totalPixels; idx += step) {
        const std::size_t offset = static_cast<std::size_t>(idx) * 4ULL;
        const std::uint8_t bByte = image.bgraPixels[offset + 0];
        const std::uint8_t gByte = image.bgraPixels[offset + 1];
        const std::uint8_t rByte = image.bgraPixels[offset + 2];
        const std::uint8_t aByte = image.bgraPixels[offset + 3];

        if (aByte < 128) {
            continue;
        }

        const float alpha = static_cast<float>(aByte) / 255.0f;
        // Un-premultiply if premultiplied; clamp to [0, 1] so straight BGRA buffers also work safely.
        const float r = std::clamp((static_cast<float>(rByte) / 255.0f) / alpha, 0.0f, 1.0f);
        const float g = std::clamp((static_cast<float>(gByte) / 255.0f) / alpha, 0.0f, 1.0f);
        const float b = std::clamp((static_cast<float>(bByte) / 255.0f) / alpha, 0.0f, 1.0f);

        const HslColor hsl = RgbToHsl(r, g, b);

        monoWeight += 1.0;
        monoSumR += r;
        monoSumG += g;
        monoSumB += b;

        if (hsl.s < 0.16f || hsl.l < 0.10f || hsl.l > 0.90f) {
            continue;
        }

        const float lightnessScore = std::max(0.05f, 1.0f - std::abs(hsl.l - 0.52f) * 1.45f);
        const float vibrancyScore = 0.30f + 0.70f * hsl.s;
        const double weight = static_cast<double>(vibrancyScore * lightnessScore);

        const std::size_t bucketIdx =
            static_cast<std::size_t>(hsl.h / (360.0f / static_cast<float>(kHueBuckets))) % kHueBuckets;
        buckets[bucketIdx].weight += weight;
        buckets[bucketIdx].sumR += static_cast<double>(r) * weight;
        buckets[bucketIdx].sumG += static_cast<double>(g) * weight;
        buckets[bucketIdx].sumB += static_cast<double>(b) * weight;
    }

    const Bucket* bestBucket = nullptr;
    for (const auto& bucket : buckets) {
        if (bucket.weight > 0.0 && (bestBucket == nullptr || bucket.weight > bestBucket->weight)) {
            bestBucket = &bucket;
        }
    }

    if (bestBucket != nullptr) {
        const float avgR = static_cast<float>(bestBucket->sumR / bestBucket->weight);
        const float avgG = static_cast<float>(bestBucket->sumG / bestBucket->weight);
        const float avgB = static_cast<float>(bestBucket->sumB / bestBucket->weight);
        const HslColor hsl = RgbToHsl(avgR, avgG, avgB);
        const float balancedS = std::clamp(hsl.s, 0.45f, 0.88f);
        const float balancedL = std::clamp(hsl.l, 0.42f, 0.72f);
        return HslToRgb(hsl.h, balancedS, balancedL);
    }

    if (monoWeight > 0.0) {
        const float avgR = static_cast<float>(monoSumR / monoWeight);
        const float avgG = static_cast<float>(monoSumG / monoWeight);
        const float avgB = static_cast<float>(monoSumB / monoWeight);
        const HslColor hsl = RgbToHsl(avgR, avgG, avgB);
        const float balancedL = std::clamp(hsl.l, 0.48f, 0.74f);
        return HslToRgb(hsl.h, std::min(hsl.s, 0.25f), balancedL);
    }

    return std::nullopt;
}

} // namespace lyrx::media
