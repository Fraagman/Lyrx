#include "config/BuiltinPresets.hpp"

#include <algorithm>
#include <cctype>

namespace lyrx::config {

namespace {

constexpr std::array<PresetDescriptor, BuiltinPresets::kPresetCount> kDescriptors{{
    {
        core::PresetId::Ghost,
        "Ghost",
        "Ghost",
        "Frameless floating text with soft drop shadow and no background."
    },
    {
        core::PresetId::FocusStack,
        "FocusStack",
        "Focus Stack",
        "Multi-line vertical block with crisp active line and dimmed context lines."
    },
    {
        core::PresetId::SideSpine,
        "SideSpine",
        "Side Spine",
        "90-degree rotated vertical typography hugging the monitor edge."
    },
    {
        core::PresetId::TaskbarTicker,
        "TaskbarTicker",
        "Taskbar Ticker",
        "Compact single-line strip designed to sit flush above the taskbar."
    },
    {
        core::PresetId::GlassCard,
        "GlassCard",
        "Glass Card",
        "Rounded frosted Acrylic card with hairline border and mini album art."
    },
    {
        core::PresetId::StudioCard,
        "StudioCard",
        "Studio Card",
        "High-opacity matte card with mini album art for busy wallpapers."
    },
    {
        core::PresetId::Editorial,
        "Editorial",
        "Editorial",
        "Minimal typography with a crisp thin active-line accent bar."
    }
}};

bool EqualsIgnoreCaseAscii(std::string_view lhs, std::string_view rhs) noexcept {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    return std::equal(lhs.begin(), lhs.end(), rhs.begin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) ==
               std::tolower(static_cast<unsigned char>(b));
    });
}

core::VisualSettings MakeBaseSettings(core::PresetId preset) {
    core::VisualSettings s;
    s.activePreset = preset;
    s.typography.primaryFontFamily = "Segoe UI Variable";
    s.typography.fallbackFontFamily.clear();
    s.warp = core::WarpSettings{};
    return s;
}

} // namespace

core::VisualSettings BuiltinPresets::Get(core::PresetId preset) {
    core::VisualSettings s = MakeBaseSettings(preset);

    switch (preset) {
    case core::PresetId::Ghost:
        s.orientation = core::LayoutOrientation::HorizontalBar;
        s.visibleLineCount = 2;
        s.syncGranularity = core::SyncGranularity::WordByWord;
        s.highlightStyle = core::HighlightStyle::ColorSweep;
        s.highlightIntensity = 1.0f;
        s.transitionMode = core::TransitionMode::VerticalSlide;

        s.typography.fontSize = 30.0f;
        s.typography.fontWeight = 600;
        s.typography.alignment = core::TextAlign::Center;
        s.typography.lineSpacingMultiplier = 1.25f;
        s.typography.letterSpacing = 0.0f;
        s.typography.activeColor = {1.0f, 1.0f, 1.0f, 1.0f};
        s.typography.inactiveColor = {1.0f, 1.0f, 1.0f, 0.52f};
        s.typography.highlightColor = {0.45f, 0.80f, 1.0f, 1.0f};
        s.typography.useAlbumAccentTint = false;

        s.shadow.enabled = true;
        s.shadow.angleDeg = 90.0f;
        s.shadow.offsetPx = 2.0f;
        s.shadow.blurRadius = 10.0f;
        s.shadow.opacity = 0.72f;

        s.card.backdrop = core::CardBackdropStyle::None;
        s.card.cornerRadius = 0.0f;
        s.card.backgroundOpacity = 0.0f;
        s.card.showHairlineBorder = false;
        s.card.showAlbumArt = false;
        s.card.paddingPx = 12.0f;
        break;

    case core::PresetId::FocusStack:
        s.orientation = core::LayoutOrientation::VerticalPanel;
        s.visibleLineCount = 5;
        s.syncGranularity = core::SyncGranularity::WordByWord;
        s.highlightStyle = core::HighlightStyle::SubtleWordPop;
        s.highlightIntensity = 1.0f;
        s.transitionMode = core::TransitionMode::VerticalSlide;

        s.typography.fontSize = 26.0f;
        s.typography.fontWeight = 700;
        s.typography.alignment = core::TextAlign::Center;
        s.typography.lineSpacingMultiplier = 1.35f;
        s.typography.letterSpacing = 0.0f;
        s.typography.activeColor = {1.0f, 1.0f, 1.0f, 1.0f};
        s.typography.inactiveColor = {1.0f, 1.0f, 1.0f, 0.36f};
        s.typography.highlightColor = {0.55f, 0.85f, 1.0f, 1.0f};
        s.typography.useAlbumAccentTint = false;

        s.shadow.enabled = true;
        s.shadow.angleDeg = 90.0f;
        s.shadow.offsetPx = 2.0f;
        s.shadow.blurRadius = 8.0f;
        s.shadow.opacity = 0.62f;

        s.card.backdrop = core::CardBackdropStyle::None;
        s.card.cornerRadius = 12.0f;
        s.card.backgroundOpacity = 0.0f;
        s.card.showHairlineBorder = false;
        s.card.showAlbumArt = false;
        s.card.paddingPx = 16.0f;
        break;

    case core::PresetId::SideSpine:
        s.orientation = core::LayoutOrientation::SideSpineCW;
        s.visibleLineCount = 2;
        s.syncGranularity = core::SyncGranularity::WordByWord;
        s.highlightStyle = core::HighlightStyle::ColorSweep;
        s.highlightIntensity = 0.95f;
        s.transitionMode = core::TransitionMode::Crossfade;

        s.typography.fontSize = 22.0f;
        s.typography.fontWeight = 600;
        s.typography.alignment = core::TextAlign::Left;
        s.typography.lineSpacingMultiplier = 1.22f;
        s.typography.letterSpacing = 0.5f;
        s.typography.activeColor = {1.0f, 1.0f, 1.0f, 0.96f};
        s.typography.inactiveColor = {1.0f, 1.0f, 1.0f, 0.45f};
        s.typography.highlightColor = {0.55f, 0.85f, 1.0f, 1.0f};
        s.typography.useAlbumAccentTint = false;

        s.shadow.enabled = true;
        s.shadow.angleDeg = 90.0f;
        s.shadow.offsetPx = 2.0f;
        s.shadow.blurRadius = 7.0f;
        s.shadow.opacity = 0.65f;

        s.card.backdrop = core::CardBackdropStyle::None;
        s.card.cornerRadius = 8.0f;
        s.card.backgroundOpacity = 0.0f;
        s.card.showHairlineBorder = false;
        s.card.showAlbumArt = false;
        s.card.paddingPx = 12.0f;
        break;

    case core::PresetId::TaskbarTicker:
        s.orientation = core::LayoutOrientation::HorizontalBar;
        s.visibleLineCount = 1;
        s.syncGranularity = core::SyncGranularity::WordByWord;
        s.highlightStyle = core::HighlightStyle::ColorSweep;
        s.highlightIntensity = 1.0f;
        s.transitionMode = core::TransitionMode::Crossfade;

        s.typography.fontSize = 15.5f;
        s.typography.fontWeight = 600;
        s.typography.alignment = core::TextAlign::Left;
        s.typography.lineSpacingMultiplier = 1.15f;
        s.typography.letterSpacing = 0.0f;
        s.typography.activeColor = {1.0f, 1.0f, 1.0f, 0.98f};
        s.typography.inactiveColor = {1.0f, 1.0f, 1.0f, 0.55f};
        s.typography.highlightColor = {0.45f, 0.80f, 1.0f, 1.0f};
        s.typography.useAlbumAccentTint = false;

        s.shadow.enabled = false;
        s.shadow.angleDeg = 90.0f;
        s.shadow.offsetPx = 1.0f;
        s.shadow.blurRadius = 4.0f;
        s.shadow.opacity = 0.40f;

        s.card.backdrop = core::CardBackdropStyle::Acrylic;
        s.card.cornerRadius = 10.0f;
        s.card.backgroundOpacity = 0.72f;
        s.card.showHairlineBorder = true;
        s.card.showAlbumArt = false;
        s.card.paddingPx = 10.0f;
        break;

    case core::PresetId::GlassCard:
        s.orientation = core::LayoutOrientation::HorizontalBar;
        s.visibleLineCount = 2;
        s.syncGranularity = core::SyncGranularity::WordByWord;
        s.highlightStyle = core::HighlightStyle::SoftGlow;
        s.highlightIntensity = 1.0f;
        s.transitionMode = core::TransitionMode::VerticalSlide;

        s.typography.fontSize = 24.0f;
        s.typography.fontWeight = 600;
        s.typography.alignment = core::TextAlign::Left;
        s.typography.lineSpacingMultiplier = 1.25f;
        s.typography.letterSpacing = 0.0f;
        s.typography.activeColor = {1.0f, 1.0f, 1.0f, 1.0f};
        s.typography.inactiveColor = {1.0f, 1.0f, 1.0f, 0.56f};
        s.typography.highlightColor = {0.48f, 0.82f, 1.0f, 1.0f};
        s.typography.useAlbumAccentTint = true;

        s.shadow.enabled = true;
        s.shadow.angleDeg = 90.0f;
        s.shadow.offsetPx = 1.5f;
        s.shadow.blurRadius = 6.0f;
        s.shadow.opacity = 0.45f;

        s.card.backdrop = core::CardBackdropStyle::Acrylic;
        s.card.cornerRadius = 16.0f;
        s.card.backgroundOpacity = 0.68f;
        s.card.showHairlineBorder = true;
        s.card.showAlbumArt = true;
        s.card.paddingPx = 18.0f;
        break;

    case core::PresetId::StudioCard:
        s.orientation = core::LayoutOrientation::VerticalPanel;
        s.visibleLineCount = 3;
        s.syncGranularity = core::SyncGranularity::WordByWord;
        s.highlightStyle = core::HighlightStyle::ColorSweep;
        s.highlightIntensity = 1.0f;
        s.transitionMode = core::TransitionMode::VerticalSlide;

        s.typography.fontSize = 23.0f;
        s.typography.fontWeight = 600;
        s.typography.alignment = core::TextAlign::Left;
        s.typography.lineSpacingMultiplier = 1.28f;
        s.typography.letterSpacing = 0.0f;
        s.typography.activeColor = {0.98f, 0.98f, 0.99f, 1.0f};
        s.typography.inactiveColor = {0.98f, 0.98f, 0.99f, 0.50f};
        s.typography.highlightColor = {0.55f, 0.85f, 1.0f, 1.0f};
        s.typography.useAlbumAccentTint = true;

        s.shadow.enabled = false;
        s.shadow.angleDeg = 90.0f;
        s.shadow.offsetPx = 1.0f;
        s.shadow.blurRadius = 4.0f;
        s.shadow.opacity = 0.30f;

        s.card.backdrop = core::CardBackdropStyle::MatteAlbumTinted;
        s.card.cornerRadius = 14.0f;
        s.card.backgroundOpacity = 0.90f;
        s.card.showHairlineBorder = true;
        s.card.showAlbumArt = true;
        s.card.paddingPx = 18.0f;
        break;

    case core::PresetId::Editorial:
        s.orientation = core::LayoutOrientation::VerticalPanel;
        s.visibleLineCount = 3;
        s.syncGranularity = core::SyncGranularity::WordByWord;
        s.highlightStyle = core::HighlightStyle::ColorSweep;
        s.highlightIntensity = 0.95f;
        s.transitionMode = core::TransitionMode::VerticalSlide;

        s.typography.fontSize = 25.0f;
        s.typography.fontWeight = 500;
        s.typography.alignment = core::TextAlign::Left;
        s.typography.lineSpacingMultiplier = 1.35f;
        s.typography.letterSpacing = 0.2f;
        s.typography.activeColor = {1.0f, 1.0f, 1.0f, 0.98f};
        s.typography.inactiveColor = {1.0f, 1.0f, 1.0f, 0.44f};
        s.typography.highlightColor = {0.95f, 0.78f, 0.45f, 1.0f};
        s.typography.useAlbumAccentTint = false;

        s.shadow.enabled = true;
        s.shadow.angleDeg = 90.0f;
        s.shadow.offsetPx = 1.5f;
        s.shadow.blurRadius = 6.0f;
        s.shadow.opacity = 0.48f;

        s.card.backdrop = core::CardBackdropStyle::None;
        s.card.cornerRadius = 10.0f;
        s.card.backgroundOpacity = 0.0f;
        s.card.showHairlineBorder = false;
        s.card.showAlbumArt = false;
        s.card.paddingPx = 16.0f;
        break;
    }

    return s;
}

const std::array<PresetDescriptor, BuiltinPresets::kPresetCount>&
BuiltinPresets::AllDescriptors() noexcept {
    return kDescriptors;
}

const PresetDescriptor& BuiltinPresets::GetDescriptor(core::PresetId preset) noexcept {
    const auto idx = static_cast<std::size_t>(preset);
    if (idx < kDescriptors.size()) {
        return kDescriptors[idx];
    }
    return kDescriptors[0];
}

std::string_view BuiltinPresets::ToKey(core::PresetId preset) noexcept {
    return GetDescriptor(preset).key;
}

std::optional<core::PresetId> BuiltinPresets::FromKey(std::string_view key) noexcept {
    for (const auto& desc : kDescriptors) {
        if (EqualsIgnoreCaseAscii(desc.key, key) || EqualsIgnoreCaseAscii(desc.displayName, key)) {
            return desc.id;
        }
    }
    return std::nullopt;
}

std::string_view BuiltinPresets::DisplayName(core::PresetId preset) noexcept {
    return GetDescriptor(preset).displayName;
}

} // namespace lyrx::config
