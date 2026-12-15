#include "render/TextLayoutEngine.hpp"

#include "core/Logger.hpp"

#include <windows.h>

#include <d2d1_1.h>
#include <d2d1effects.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace lyrx::render {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kPi = 3.14159265358979323846f;

D2D1_COLOR_F ToD2DColor(const core::ColorRgba& c, float opacityMult = 1.0f) {
    return D2D1::ColorF(
        std::clamp(c.r, 0.0f, 1.0f),
        std::clamp(c.g, 0.0f, 1.0f),
        std::clamp(c.b, 0.0f, 1.0f),
        std::clamp(c.a * opacityMult, 0.0f, 1.0f));
}

core::ColorRgba LerpColor(const core::ColorRgba& a, const core::ColorRgba& b, float t) {
    const float clamped = std::clamp(t, 0.0f, 1.0f);
    return core::ColorRgba{
        a.r + (b.r - a.r) * clamped,
        a.g + (b.g - a.g) * clamped,
        a.b + (b.b - a.b) * clamped,
        a.a + (b.a - a.a) * clamped
    };
}

DWRITE_TEXT_ALIGNMENT ToDWriteAlignment(core::TextAlign align) {
    switch (align) {
    case core::TextAlign::Left:   return DWRITE_TEXT_ALIGNMENT_LEADING;
    case core::TextAlign::Right:  return DWRITE_TEXT_ALIGNMENT_TRAILING;
    case core::TextAlign::Center:
    default:                      return DWRITE_TEXT_ALIGNMENT_CENTER;
    }
}

DWRITE_FONT_WEIGHT ToDWriteWeight(std::uint16_t weight) {
    const int clamped = std::clamp<int>(static_cast<int>(weight), 100, 950);
    return static_cast<DWRITE_FONT_WEIGHT>(clamped);
}

bool IsAsciiSpace(wchar_t ch) {
    return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
}

} // namespace

struct ShapedTextLayout::Impl {
    ComPtr<IDWriteTextLayout> layout;
    std::wstring wideText;
    DWRITE_TEXT_METRICS metrics{};
    ComPtr<ID2D1CommandList> shadowCommandList;
    bool shadowPrepared = false;
};

ShapedTextLayout::ShapedTextLayout() = default;
ShapedTextLayout::~ShapedTextLayout() = default;
ShapedTextLayout::ShapedTextLayout(const ShapedTextLayout&) = default;
ShapedTextLayout& ShapedTextLayout::operator=(const ShapedTextLayout&) = default;
ShapedTextLayout::ShapedTextLayout(ShapedTextLayout&&) noexcept = default;
ShapedTextLayout& ShapedTextLayout::operator=(ShapedTextLayout&&) noexcept = default;

bool ShapedTextLayout::IsValid() const noexcept {
    return impl_ && impl_->layout != nullptr;
}

core::Vec2 ShapedTextLayout::GetMeasuredSize() const noexcept {
    if (!impl_) {
        return {};
    }
    return core::Vec2{impl_->metrics.widthIncludingTrailingWhitespace, impl_->metrics.height};
}

core::RectF ShapedTextLayout::GetMeasuredBounds() const noexcept {
    if (!impl_) {
        return {};
    }
    return core::RectF{
        impl_->metrics.left,
        impl_->metrics.top,
        impl_->metrics.widthIncludingTrailingWhitespace,
        impl_->metrics.height};
}

std::uint32_t ShapedTextLayout::GetLineCount() const noexcept {
    if (!impl_) {
        return 0;
    }
    return impl_->metrics.lineCount;
}

std::uint32_t ShapedTextLayout::GetUtf16Length() const noexcept {
    if (!impl_) {
        return 0;
    }
    return static_cast<std::uint32_t>(impl_->wideText.size());
}

IDWriteTextLayout* ShapedTextLayout::GetNative() const noexcept {
    return impl_ ? impl_->layout.Get() : nullptr;
}

std::vector<WordHitBox> ShapedTextLayout::HitTestRange(
    std::uint32_t start,
    std::uint32_t length,
    core::Vec2 origin) const {
    std::vector<WordHitBox> result;
    if (!impl_ || !impl_->layout || length == 0) {
        return result;
    }

    UINT32 actualCount = 0;
    HRESULT hr = impl_->layout->HitTestTextRange(
        start, length, origin.x, origin.y, nullptr, 0, &actualCount);
    if (hr != E_NOT_SUFFICIENT_BUFFER && FAILED(hr)) {
        return result;
    }
    if (actualCount == 0) {
        return result;
    }

    std::vector<DWRITE_HIT_TEST_METRICS> raw(actualCount);
    hr = impl_->layout->HitTestTextRange(
        start, length, origin.x, origin.y, raw.data(), actualCount, &actualCount);
    if (FAILED(hr)) {
        return result;
    }

    result.reserve(actualCount);
    for (UINT32 i = 0; i < actualCount; ++i) {
        const auto& m = raw[i];
        result.push_back(WordHitBox{
            core::RectF{m.left, m.top, m.width, m.height},
            (m.bidiLevel & 1U) != 0U
        });
    }
    return result;
}

struct TextLayoutEngine::Impl {
    ComPtr<IDWriteFactory> dwriteFactory;
    ComPtr<IDWriteFactory2> dwriteFactory2;
    ComPtr<IDWriteFontFallback> systemFontFallback;
    ComPtr<IDWriteFontFallback> activeFontFallback;

    core::TypographySettings settings{};
    std::wstring primaryFontW = L"Segoe UI Variable";
    std::wstring fallbackFontW;
    bool configDirty = true;

    // Device-dependent resources (cleared on InvalidateDeviceResources)
    ComPtr<ID2D1SolidColorBrush> textBrush;
    ComPtr<ID2D1SolidColorBrush> shadowSolidBrush;
    ComPtr<ID2D1SolidColorBrush> maskWhiteBrush;
    ComPtr<ID2D1Effect> shadowEffect;

    void RebuildFontFallback() {
        activeFontFallback = systemFontFallback;
        if (!dwriteFactory2 || fallbackFontW.empty()) {
            return;
        }

        ComPtr<IDWriteFontFallbackBuilder> builder;
        HRESULT hr = dwriteFactory2->CreateFontFallbackBuilder(builder.GetAddressOf());
        if (FAILED(hr) || !builder) {
            core::Logger::LogHr(core::LogLevel::Warn, "Render", "CreateFontFallbackBuilder", hr);
            return;
        }

        static constexpr DWRITE_UNICODE_RANGE kNonLatinRanges[] = {
            {0x0370, 0x03FF}, // Greek
            {0x0400, 0x052F}, // Cyrillic
            {0x0590, 0x05FF}, // Hebrew
            {0x0600, 0x06FF}, // Arabic
            {0x0750, 0x077F}, // Arabic Supplement
            {0x08A0, 0x08FF}, // Arabic Extended-A
            {0x0900, 0x097F}, // Devanagari
            {0x0980, 0x09FF}, // Bengali
            {0x0A00, 0x0A7F}, // Gurmukhi
            {0x0A80, 0x0AFF}, // Gujarati
            {0x0B00, 0x0B7F}, // Oriya
            {0x0B80, 0x0BFF}, // Tamil
            {0x0C00, 0x0C7F}, // Telugu
            {0x0C80, 0x0CFF}, // Kannada
            {0x0D00, 0x0D7F}, // Malayalam
            {0x0E00, 0x0E7F}, // Thai
            {0x1100, 0x11FF}, // Hangul Jamo
            {0x3040, 0x30FF}, // Hiragana & Katakana
            {0x3130, 0x318F}, // Hangul Compatibility Jamo
            {0x3400, 0x4DBF}, // CJK Extension A
            {0x4E00, 0x9FFF}, // CJK Unified Ideographs
            {0xAC00, 0xD7AF}, // Hangul Syllables
            {0xF900, 0xFAFF}, // CJK Compatibility Ideographs
        };

        const wchar_t* familyNames[] = {fallbackFontW.c_str()};
        hr = builder->AddMapping(
            kNonLatinRanges,
            static_cast<UINT32>(std::size(kNonLatinRanges)),
            familyNames,
            1,
            nullptr,
            nullptr,
            nullptr,
            1.0f);
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Warn, "Render", "FontFallbackBuilder::AddMapping", hr);
        }

        if (systemFontFallback) {
            hr = builder->AddMappings(systemFontFallback.Get());
            if (FAILED(hr)) {
                core::Logger::LogHr(core::LogLevel::Warn, "Render", "FontFallbackBuilder::AddMappings", hr);
            }
        }

        ComPtr<IDWriteFontFallback> customFallback;
        hr = builder->CreateFontFallback(customFallback.GetAddressOf());
        if (SUCCEEDED(hr) && customFallback) {
            activeFontFallback = customFallback;
        }
    }

    ComPtr<IDWriteTextFormat> CreateTextFormat(
        float fontSizeScale,
        std::optional<core::TextAlign> alignOverride,
        bool singleLine) const {
        if (!dwriteFactory) {
            return nullptr;
        }

        const float fontSize = std::max(8.0f, settings.fontSize * std::max(0.25f, fontSizeScale));
        ComPtr<IDWriteTextFormat> format;
        HRESULT hr = dwriteFactory->CreateTextFormat(
            primaryFontW.c_str(),
            nullptr,
            ToDWriteWeight(settings.fontWeight),
            DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            fontSize,
            L"",
            format.GetAddressOf());
        if (FAILED(hr) || !format) {
            hr = dwriteFactory->CreateTextFormat(
                L"Segoe UI",
                nullptr,
                ToDWriteWeight(settings.fontWeight),
                DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL,
                fontSize,
                L"",
                format.GetAddressOf());
            if (FAILED(hr) || !format) {
                core::Logger::LogHr(core::LogLevel::Error, "Render", "CreateTextFormat", hr);
                return nullptr;
            }
        }

        const core::TextAlign align = alignOverride.value_or(settings.alignment);
        format->SetTextAlignment(ToDWriteAlignment(align));
        format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        format->SetWordWrapping(singleLine ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP);

        const float mult = std::clamp(settings.lineSpacingMultiplier, 0.8f, 3.0f);
        const float lineSpacing = fontSize * mult;
        const float baseline = lineSpacing * 0.80f;
        format->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lineSpacing, baseline);

        if (singleLine) {
            DWRITE_TRIMMING trimming{};
            trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
            ComPtr<IDWriteInlineObject> ellipsis;
            if (SUCCEEDED(dwriteFactory->CreateEllipsisTrimmingSign(format.Get(), ellipsis.GetAddressOf()))) {
                format->SetTrimming(&trimming, ellipsis.Get());
            }
        }

        if (activeFontFallback) {
            ComPtr<IDWriteTextFormat1> format1;
            if (SUCCEEDED(format.As(&format1)) && format1) {
                format1->SetFontFallback(activeFontFallback.Get());
            }
        }

        return format;
    }

    bool EnsureDeviceResources(ID2D1DeviceContext* ctx) {
        if (!ctx) {
            return false;
        }
        if (!textBrush) {
            HRESULT hr = ctx->CreateSolidColorBrush(
                D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f),
                textBrush.ReleaseAndGetAddressOf());
            if (FAILED(hr)) {
                return false;
            }
        }
        if (!shadowSolidBrush) {
            HRESULT hr = ctx->CreateSolidColorBrush(
                D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.65f),
                shadowSolidBrush.ReleaseAndGetAddressOf());
            if (FAILED(hr)) {
                return false;
            }
        }
        if (!maskWhiteBrush) {
            HRESULT hr = ctx->CreateSolidColorBrush(
                D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f),
                maskWhiteBrush.ReleaseAndGetAddressOf());
            if (FAILED(hr)) {
                return false;
            }
        }
        if (!shadowEffect) {
            // CLSID_D2D1Shadow requires DX11/D2D1.1; failure falls back gracefully to soft offset draw.
            HRESULT hr = ctx->CreateEffect(CLSID_D2D1Shadow, shadowEffect.ReleaseAndGetAddressOf());
            if (FAILED(hr)) {
                shadowEffect.Reset();
            }
        }
        return true;
    }

    ShapedTextLayout FinalizeLayout(
        const std::wstring& wideText,
        float maxWidth,
        float maxHeight,
        float fontSizeScale,
        std::optional<core::TextAlign> alignOverride,
        bool singleLine) const {
        ShapedTextLayout out;
        if (!dwriteFactory) {
            return out;
        }

        ComPtr<IDWriteTextFormat> format = CreateTextFormat(fontSizeScale, alignOverride, singleLine);
        if (!format) {
            return out;
        }

        const float safeW = std::max(1.0f, maxWidth);
        const float safeH = std::max(1.0f, maxHeight);
        ComPtr<IDWriteTextLayout> dwLayout;
        HRESULT hr = dwriteFactory->CreateTextLayout(
            wideText.c_str(),
            static_cast<UINT32>(wideText.size()),
            format.Get(),
            safeW,
            safeH,
            dwLayout.GetAddressOf());
        if (FAILED(hr) || !dwLayout) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "CreateTextLayout", hr);
            return out;
        }

        if (std::abs(settings.letterSpacing) > 0.01f && !wideText.empty()) {
            ComPtr<IDWriteTextLayout1> layout1;
            if (SUCCEEDED(dwLayout.As(&layout1)) && layout1) {
                const DWRITE_TEXT_RANGE fullRange{0, static_cast<UINT32>(wideText.size())};
                const float half = settings.letterSpacing * 0.5f;
                layout1->SetCharacterSpacing(half, half, 0.0f, fullRange);
            }
        }

        DWRITE_TEXT_METRICS metrics{};
        dwLayout->GetMetrics(&metrics);

        auto impl = std::make_shared<ShapedTextLayout::Impl>();
        impl->layout = std::move(dwLayout);
        impl->wideText = wideText;
        impl->metrics = metrics;
        out.impl_ = std::move(impl);
        return out;
    }
};

TextLayoutEngine::TextLayoutEngine()
    : impl_(std::make_unique<Impl>()) {}

TextLayoutEngine::~TextLayoutEngine() {
    Shutdown();
}

bool TextLayoutEngine::Initialize(IDWriteFactory* dwriteFactory) {
    if (!dwriteFactory) {
        return false;
    }
    impl_->dwriteFactory = dwriteFactory;
    impl_->dwriteFactory.As(&impl_->dwriteFactory2);
    if (impl_->dwriteFactory2) {
        HRESULT hr = impl_->dwriteFactory2->GetSystemFontFallback(
            impl_->systemFontFallback.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Warn, "Render", "GetSystemFontFallback", hr);
        }
    }
    impl_->RebuildFontFallback();
    return true;
}

void TextLayoutEngine::Shutdown() {
    InvalidateDeviceResources();
    if (impl_) {
        impl_->activeFontFallback.Reset();
        impl_->systemFontFallback.Reset();
        impl_->dwriteFactory2.Reset();
        impl_->dwriteFactory.Reset();
    }
}

void TextLayoutEngine::InvalidateDeviceResources() {
    if (!impl_) {
        return;
    }
    impl_->textBrush.Reset();
    impl_->shadowSolidBrush.Reset();
    impl_->maskWhiteBrush.Reset();
    impl_->shadowEffect.Reset();
}

void TextLayoutEngine::Configure(const core::TypographySettings& typography) {
    const bool fallbackChanged = impl_->settings.fallbackFontFamily != typography.fallbackFontFamily;
    impl_->settings = typography;
    impl_->primaryFontW = Utf8ToWide(typography.primaryFontFamily);
    if (impl_->primaryFontW.empty()) {
        impl_->primaryFontW = L"Segoe UI Variable";
    }
    impl_->fallbackFontW = Utf8ToWide(typography.fallbackFontFamily);
    if (fallbackChanged) {
        impl_->RebuildFontFallback();
    }
}

EffectiveTypographyColors TextLayoutEngine::ResolveColors(
    const core::TypographySettings& typography,
    const core::MediaTrackInfo& track) {
    EffectiveTypographyColors colors{
        typography.activeColor,
        typography.inactiveColor,
        typography.highlightColor
    };

    if (typography.useAlbumAccentTint && track.hasAccentColor) {
        // Lift dark album accents slightly so lyrics remain crisp against dark/transparent surfaces.
        const core::ColorRgba liftedAccent{
            std::clamp(track.accentColor.r * 0.75f + 0.25f, 0.0f, 1.0f),
            std::clamp(track.accentColor.g * 0.75f + 0.25f, 0.0f, 1.0f),
            std::clamp(track.accentColor.b * 0.75f + 0.25f, 0.0f, 1.0f),
            1.0f
        };
        colors.active = LerpColor(typography.activeColor, liftedAccent, 0.22f);
        colors.active.a = typography.activeColor.a;

        colors.inactive = LerpColor(typography.inactiveColor, liftedAccent, 0.28f);
        colors.inactive.a = typography.inactiveColor.a;

        colors.highlight = LerpColor(typography.highlightColor, liftedAccent, 0.85f);
        colors.highlight.a = typography.highlightColor.a;
    }
    return colors;
}

ShapedTextLayout TextLayoutEngine::CreateLayout(
    std::string_view utf8Text,
    float maxWidth,
    float maxHeight,
    float fontSizeScale,
    std::optional<core::TextAlign> alignOverride,
    bool singleLine) const {
    const std::wstring wide = Utf8ToWide(utf8Text);
    return impl_->FinalizeLayout(wide, maxWidth, maxHeight, fontSizeScale, alignOverride, singleLine);
}

ShapedTextLayout TextLayoutEngine::CreateKaraokeLayout(
    const core::LyricLine& line,
    float maxWidth,
    float maxHeight,
    float fontSizeScale,
    std::vector<WordUtf16Range>& outWordRanges) const {
    outWordRanges.clear();

    const std::wstring lineWide = Utf8ToWide(line.text);
    if (line.words.empty()) {
        return impl_->FinalizeLayout(lineWide, maxWidth, maxHeight, fontSizeScale, std::nullopt, false);
    }

    // First attempt to match each word sequentially within line.text to preserve exact punctuation/spacing.
    std::vector<WordUtf16Range> matchedRanges;
    matchedRanges.reserve(line.words.size());
    bool allMatched = !lineWide.empty();
    std::size_t cursor = 0;

    if (allMatched) {
        for (const auto& w : line.words) {
            const std::wstring wordW = Utf8ToWide(w.text);
            if (wordW.empty()) {
                matchedRanges.push_back(WordUtf16Range{static_cast<std::uint32_t>(cursor), 0});
                continue;
            }
            const std::size_t found = lineWide.find(wordW, cursor);
            if (found == std::wstring::npos) {
                allMatched = false;
                break;
            }
            matchedRanges.push_back(WordUtf16Range{
                static_cast<std::uint32_t>(found),
                static_cast<std::uint32_t>(wordW.size())
            });
            cursor = found + wordW.size();
        }
    }

    if (allMatched) {
        outWordRanges = std::move(matchedRanges);
        return impl_->FinalizeLayout(lineWide, maxWidth, maxHeight, fontSizeScale, std::nullopt, false);
    }

    // Fallback: assemble UTF-16 string directly from words so every word range is exact.
    std::wstring assembled;
    outWordRanges.reserve(line.words.size());
    for (std::size_t i = 0; i < line.words.size(); ++i) {
        const std::wstring wordW = Utf8ToWide(line.words[i].text);
        if (i > 0 && !assembled.empty() && !wordW.empty()) {
            if (!IsAsciiSpace(assembled.back()) && !IsAsciiSpace(wordW.front())) {
                assembled.push_back(L' ');
            }
        }
        const std::uint32_t start = static_cast<std::uint32_t>(assembled.size());
        assembled.append(wordW);
        outWordRanges.push_back(WordUtf16Range{start, static_cast<std::uint32_t>(wordW.size())});
    }

    return impl_->FinalizeLayout(assembled, maxWidth, maxHeight, fontSizeScale, std::nullopt, false);
}

void TextLayoutEngine::PrepareShadow(
    ID2D1DeviceContext* ctx,
    const ShapedTextLayout& layout,
    const core::ShadowSettings& shadow) {
    if (!ctx || !layout.IsValid() || !shadow.enabled || shadow.opacity <= 0.001f || shadow.blurRadius <= 0.5f) {
        return;
    }
    if (!impl_->EnsureDeviceResources(ctx) || !impl_->shadowEffect) {
        return;
    }

    ComPtr<ID2D1CommandList> cmdList;
    HRESULT hr = ctx->CreateCommandList(cmdList.GetAddressOf());
    if (FAILED(hr) || !cmdList) {
        return;
    }

    ComPtr<ID2D1Image> prevTarget;
    ctx->GetTarget(prevTarget.GetAddressOf());
    D2D1_MATRIX_3X2_F prevTransform{};
    ctx->GetTransform(&prevTransform);

    ctx->SetTarget(cmdList.Get());
    ctx->BeginDraw();
    ctx->SetTransform(D2D1::Matrix3x2F::Identity());
    ctx->DrawTextLayout(
        D2D1::Point2F(0.0f, 0.0f),
        layout.GetNative(),
        impl_->maskWhiteBrush.Get(),
        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    hr = ctx->EndDraw();

    ctx->SetTransform(prevTransform);
    ctx->SetTarget(prevTarget.Get());

    if (SUCCEEDED(hr) && SUCCEEDED(cmdList->Close())) {
        layout.impl_->shadowCommandList = std::move(cmdList);
        layout.impl_->shadowPrepared = true;
    }
}

void TextLayoutEngine::DrawShadowOnly(
    ID2D1DeviceContext* ctx,
    const ShapedTextLayout& layout,
    core::Vec2 origin,
    const core::ShadowSettings& shadow,
    float opacityMultiplier) {
    if (!ctx || !layout.IsValid() || !shadow.enabled) {
        return;
    }
    const float alpha = std::clamp(shadow.opacity * opacityMultiplier, 0.0f, 1.0f);
    if (alpha <= 0.001f) {
        return;
    }
    if (!impl_->EnsureDeviceResources(ctx)) {
        return;
    }

    const float rad = shadow.angleDeg * (kPi / 180.0f);
    const float dx = std::cos(rad) * shadow.offsetPx;
    const float dy = std::sin(rad) * shadow.offsetPx;

    if (layout.impl_->shadowPrepared && layout.impl_->shadowCommandList && impl_->shadowEffect && shadow.blurRadius > 0.5f) {
        const float stdDev = std::clamp(shadow.blurRadius * 0.45f, 0.5f, 24.0f);
        impl_->shadowEffect->SetInput(0, layout.impl_->shadowCommandList.Get());
        impl_->shadowEffect->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, stdDev);
        impl_->shadowEffect->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0.0f, 0.0f, 0.0f, alpha));
        ctx->DrawImage(impl_->shadowEffect.Get(), D2D1::Point2F(origin.x + dx, origin.y + dy));
        return;
    }

    // Crisp fallback when blurRadius <= 0.5f or command list wasn't pre-baked before BeginDraw.
    impl_->shadowSolidBrush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, alpha));
    ctx->DrawTextLayout(
        D2D1::Point2F(origin.x + dx, origin.y + dy),
        layout.GetNative(),
        impl_->shadowSolidBrush.Get(),
        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

void TextLayoutEngine::DrawTextLayout(
    ID2D1DeviceContext* ctx,
    const ShapedTextLayout& layout,
    core::Vec2 origin,
    const core::ColorRgba& textColor,
    const core::ShadowSettings& shadow,
    float opacityMultiplier) {
    if (!ctx || !layout.IsValid()) {
        return;
    }
    const float finalAlpha = std::clamp(textColor.a * opacityMultiplier, 0.0f, 1.0f);
    if (finalAlpha <= 0.001f) {
        return;
    }
    if (!impl_->EnsureDeviceResources(ctx)) {
        return;
    }

    DrawShadowOnly(ctx, layout, origin, shadow, opacityMultiplier);

    impl_->textBrush->SetColor(ToD2DColor(textColor, opacityMultiplier));
    ctx->DrawTextLayout(
        D2D1::Point2F(origin.x, origin.y),
        layout.GetNative(),
        impl_->textBrush.Get(),
        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
}

std::wstring TextLayoutEngine::Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

} // namespace lyrx::render
