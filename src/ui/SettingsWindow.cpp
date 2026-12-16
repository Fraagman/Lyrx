#include "ui/SettingsWindow.hpp"

#include "config/BuiltinPresets.hpp"
#include "core/Logger.hpp"
#include "core/PathManager.hpp"
#include "ui/FluentTheme.hpp"

#include <windows.h>
#include <windowsx.h>
#include <d3d11_1.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace lyrx::ui {

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kSettingsClassName[] = L"LyrxFluentSettingsWindow";
constexpr UINT_PTR kRenderTimerId = 201;
constexpr UINT kRenderTimerMs = 16;
constexpr float kBaseWidthDip = 920.0f;
constexpr float kBaseHeightDip = 640.0f;

enum class SettingsTab : int {
    PresetsScenes = 0,
    LayoutSurface = 1,
    Typography = 2,
    ColorsEffects = 3,
    LyricsSources = 4,
    GeneralAbout = 5
};

ImVec4 ToImVec4(const core::ColorRgba& c, float alphaOverride = -1.0f) {
    return ImVec4(c.r, c.g, c.b, alphaOverride >= 0.0f ? alphaOverride : c.a);
}

ImU32 ToImU32(const core::ColorRgba& c, float alphaMult = 1.0f) {
    return ImGui::ColorConvertFloat4ToU32(
        ImVec4(c.r, c.g, c.b, std::clamp(c.a * alphaMult, 0.0f, 1.0f)));
}

void CopyStringToBuf(const std::string& src, char* dst, std::size_t dstSize) {
    if (dstSize == 0) {
        return;
    }
    const std::size_t n = std::min(src.size(), dstSize - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

bool CopyTextToClipboard(HWND hwnd, std::string_view utf8) {
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed < 0) {
        return false;
    }
    if (!OpenClipboard(hwnd)) {
        return false;
    }
    EmptyClipboard();
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(needed + 1) * sizeof(wchar_t));
    if (hMem) {
        auto* ptr = static_cast<wchar_t*>(GlobalLock(hMem));
        if (ptr) {
            if (needed > 0) {
                MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), ptr, needed);
            }
            ptr[needed] = L'\0';
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
    return true;
}

std::string ReadClipboardText(HWND hwnd) {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(hwnd)) {
        return {};
    }
    std::string result;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const auto* wide = static_cast<const wchar_t*>(GlobalLock(hData));
        if (wide) {
            const int len = static_cast<int>(wcslen(wide));
            const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, len, nullptr, 0, nullptr, nullptr);
            if (needed > 0) {
                result.resize(static_cast<std::size_t>(needed));
                WideCharToMultiByte(CP_UTF8, 0, wide, len, result.data(), needed, nullptr, nullptr);
            }
            GlobalUnlock(hData);
        }
    }
    CloseClipboard();
    return result;
}

std::string FindSystemFontPath(std::initializer_list<const char*> candidates) {
    for (const char* path : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            return path;
        }
    }
    return {};
}

} // namespace

struct SettingsWindow::Impl {
    std::string appVersion;
    bool isPortableMode = false;
    SettingsCallbacks callbacks;

    core::AppConfig config{};
    bool warpAlignActive = false;

    HWND hwnd = nullptr;
    float dpiScale = 1.0f;
    bool darkMode = true;
    bool micaActive = false;
    FluentPalette palette{};
    SettingsTab activeTab = SettingsTab::PresetsScenes;

    // D3D11 + ImGui on-demand state (completely freed on Close)
    ComPtr<ID3D11Device> d3dDevice;
    ComPtr<ID3D11DeviceContext> d3dContext;
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<ID3D11RenderTargetView> renderTargetView;
    ImGuiContext* imguiCtx = nullptr;
    ImFont* bodyFont = nullptr;
    ImFont* titleFont = nullptr;
    ImFont* sectionFont = nullptr;
    ImFont* captionFont = nullptr;
    bool win32BackendInit = false;
    bool dx11BackendInit = false;

    // Transient UI buffers
    char newSceneNameBuf[128] = "My Wallpaper Scene";
    char renameSceneBuf[128] = "";
    std::string renamingSceneId;
    bool shareIncludePositionWarp = false;
    std::string shareStatusMsg;
    char primaryFontBuf[128] = "";
    char fallbackFontBuf[128] = "";
    char newFilterAppBuf[128] = "";

    bool updateChecking = false;
    bool hasUpdateResult = false;
    bool updateOk = false;
    core::UpdateReleaseInfo updateInfo{};
    std::string updateError;

    void RefreshThemeFromSystem() {
        darkMode = FluentTheme::IsSystemDarkMode();
        palette = FluentTheme::BuildPalette(darkMode);
        if (hwnd) {
            micaActive = FluentTheme::ApplyWindowBackdrop(
                reinterpret_cast<core::NativeWindowHandle>(hwnd), darkMode, false);
        }
        ApplyImGuiPalette();
    }

    void ApplyImGuiPalette() {
        if (!imguiCtx) {
            return;
        }
        ImGui::SetCurrentContext(imguiCtx);
        ImGuiStyle& style = ImGui::GetStyle();
        style = ImGuiStyle();
        style.WindowRounding = 8.0f;
        style.ChildRounding = 8.0f;
        style.FrameRounding = 6.0f;
        style.GrabRounding = 6.0f;
        style.PopupRounding = 8.0f;
        style.ScrollbarRounding = 6.0f;
        style.ScrollbarSize = 10.0f;
        style.WindowBorderSize = 0.0f;
        style.ChildBorderSize = 1.0f;
        style.FrameBorderSize = 1.0f;
        style.ItemSpacing = ImVec2(10.0f, 8.0f);
        style.FramePadding = ImVec2(10.0f, 6.0f);
        style.WindowPadding = ImVec2(0.0f, 0.0f);
        style.ScaleAllSizes(dpiScale);

        auto* colors = style.Colors;
        colors[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
        colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
        colors[ImGuiCol_Text] = ToImVec4(palette.textPrimary);
        colors[ImGuiCol_TextDisabled] = ToImVec4(palette.textSecondary);
        colors[ImGuiCol_Border] = ToImVec4(palette.cardBorder);
        colors[ImGuiCol_FrameBg] = ToImVec4(palette.controlFill);
        colors[ImGuiCol_FrameBgHovered] = ToImVec4(palette.cardHoverBg);
        colors[ImGuiCol_FrameBgActive] = ToImVec4(palette.accent, 0.25f);
        colors[ImGuiCol_Button] = ToImVec4(palette.controlFill);
        colors[ImGuiCol_ButtonHovered] = ToImVec4(palette.cardHoverBg);
        colors[ImGuiCol_ButtonActive] = ToImVec4(palette.accent, 0.30f);
        colors[ImGuiCol_CheckMark] = ToImVec4(palette.accent);
        colors[ImGuiCol_SliderGrab] = ToImVec4(palette.accent);
        colors[ImGuiCol_SliderGrabActive] = ToImVec4(palette.accent);
        colors[ImGuiCol_Header] = ToImVec4(palette.accent, 0.22f);
        colors[ImGuiCol_HeaderHovered] = ToImVec4(palette.cardHoverBg);
        colors[ImGuiCol_HeaderActive] = ToImVec4(palette.accent, 0.32f);
        colors[ImGuiCol_PopupBg] = darkMode ? ImVec4(0.16f, 0.16f, 0.18f, 0.98f)
                                            : ImVec4(0.98f, 0.98f, 0.99f, 0.98f);
        colors[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
        colors[ImGuiCol_ScrollbarGrab] = ToImVec4(palette.textSecondary, 0.35f);
        colors[ImGuiCol_ScrollbarGrabHovered] = ToImVec4(palette.textSecondary, 0.55f);
        colors[ImGuiCol_ScrollbarGrabActive] = ToImVec4(palette.textSecondary, 0.75f);
    }

    void LoadFontsForDpi() {
        if (!imguiCtx) {
            return;
        }
        ImGui::SetCurrentContext(imguiCtx);
        ImGuiIO& io = ImGui::GetIO();
        io.Fonts->Clear();

        const std::string textFontPath = FindSystemFontPath({
            "C:\\Windows\\Fonts\\SegUIVar.ttf",
            "C:\\Windows\\Fonts\\segoeui.ttf"
        });
        const std::string iconFontPath = FindSystemFontPath({
            "C:\\Windows\\Fonts\\SegoeIcons.ttf",
            "C:\\Windows\\Fonts\\SegFluent.ttf",
            "C:\\Windows\\Fonts\\segmdl2.ttf"
        });

        static const ImWchar iconRanges[] = {0xE700, 0xF8FF, 0};

        auto buildSizedFont = [&](float pxDip) -> ImFont* {
            const float px = std::round(pxDip * dpiScale);
            ImFont* f = nullptr;
            if (!textFontPath.empty()) {
                f = io.Fonts->AddFontFromFileTTF(textFontPath.c_str(), px);
            } else {
                ImFontConfig cfg;
                cfg.SizePixels = px;
                f = io.Fonts->AddFontDefault(&cfg);
            }
            if (!iconFontPath.empty()) {
                ImFontConfig iconCfg;
                iconCfg.MergeMode = true;
                iconCfg.PixelSnapH = true;
                iconCfg.GlyphOffset = ImVec2(0.0f, 1.0f * dpiScale);
                io.Fonts->AddFontFromFileTTF(iconFontPath.c_str(), px, &iconCfg, iconRanges);
            }
            return f;
        };

        bodyFont = buildSizedFont(13.0f);
        sectionFont = buildSizedFont(14.0f);
        titleFont = buildSizedFont(20.0f);
        captionFont = buildSizedFont(11.5f);
        io.FontDefault = bodyFont;
    }

    bool CreateRenderTarget() {
        if (!swapChain || !d3dDevice) {
            return false;
        }
        ComPtr<ID3D11Texture2D> backBuffer;
        if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.GetAddressOf())))) {
            return false;
        }
        return SUCCEEDED(d3dDevice->CreateRenderTargetView(
            backBuffer.Get(), nullptr, renderTargetView.ReleaseAndGetAddressOf()));
    }

    bool CreateDeviceD3D() {
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            d3dDevice.ReleaseAndGetAddressOf(), nullptr, d3dContext.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                d3dDevice.ReleaseAndGetAddressOf(), nullptr, d3dContext.ReleaseAndGetAddressOf());
        }
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Settings", "D3D11CreateDevice", hr);
            return false;
        }

        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        if (FAILED(d3dDevice.As(&dxgiDevice)) ||
            FAILED(dxgiDevice->GetAdapter(adapter.GetAddressOf())) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf())))) {
            return false;
        }

        RECT rc{};
        GetClientRect(hwnd, &rc);
        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width = std::max<UINT>(1, static_cast<UINT>(rc.right - rc.left));
        scDesc.Height = std::max<UINT>(1, static_cast<UINT>(rc.bottom - rc.top));
        scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scDesc.SampleDesc.Count = 1;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount = 2;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scDesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;

        hr = factory->CreateSwapChainForHwnd(
            d3dDevice.Get(), hwnd, &scDesc, nullptr, nullptr, swapChain.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Settings", "CreateSwapChainForHwnd", hr);
            return false;
        }

        return CreateRenderTarget();
    }

    void CleanupAllResources() {
        if (hwnd) {
            KillTimer(hwnd, kRenderTimerId);
        }
        if (imguiCtx) {
            ImGui::SetCurrentContext(imguiCtx);
            if (dx11BackendInit) {
                ImGui_ImplDX11_Shutdown();
                dx11BackendInit = false;
            }
            if (win32BackendInit) {
                ImGui_ImplWin32_Shutdown();
                win32BackendInit = false;
            }
            ImGui::DestroyContext(imguiCtx);
            imguiCtx = nullptr;
        }
        bodyFont = nullptr;
        titleFont = nullptr;
        sectionFont = nullptr;
        captionFont = nullptr;

        renderTargetView.Reset();
        swapChain.Reset();
        if (d3dContext) {
            d3dContext->ClearState();
            d3dContext->Flush();
        }
        d3dContext.Reset();
        d3dDevice.Reset();

        if (hwnd) {
            HWND toDestroy = hwnd;
            hwnd = nullptr;
            DestroyWindow(toDestroy);
        }
    }

    void NotifyConfigChanged() {
        if (callbacks.onConfigChanged) {
            callbacks.onConfigChanged(config);
        }
    }

    // --- Fluent 2 Custom Controls ---

    bool DrawPillToggle(const char* id, bool* value) {
        ImGui::PushID(id);
        const float w = 40.0f * dpiScale;
        const float h = 20.0f * dpiScale;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::InvisibleButton("##toggle", ImVec2(w, h));
        if (clicked) {
            *value = !(*value);
        }
        const bool hovered = ImGui::IsItemHovered();

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float r = h * 0.5f;
        if (*value) {
            ImU32 bg = ToImU32(palette.accent, hovered ? 0.90f : 1.0f);
            dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), bg, r);
            const ImU32 knob = darkMode ? IM_COL32(20, 20, 22, 255) : IM_COL32(255, 255, 255, 255);
            dl->AddCircleFilled(ImVec2(pos.x + w - r, pos.y + r), r - 3.5f * dpiScale, knob, 20);
        } else {
            ImU32 fill = ToImU32(palette.controlFill, hovered ? 1.4f : 1.0f);
            dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), fill, r);
            dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), ToImU32(palette.textSecondary, 0.55f), r, 0, 1.0f);
            dl->AddCircleFilled(
                ImVec2(pos.x + r, pos.y + r),
                r - 4.0f * dpiScale,
                ToImU32(palette.textSecondary, 0.90f),
                20);
        }
        ImGui::PopID();
        return clicked;
    }

    bool DrawSlimSliderFloat(const char* id, float* v, float minV, float maxV, const char* fmt = "%.1f") {
        ImGui::PushID(id);
        const float width = 176.0f * dpiScale;
        const float height = 22.0f * dpiScale;
        const ImVec2 pos = ImGui::GetCursorScreenPos();

        ImGui::SetNextItemWidth(width);
        const bool hoveredOrActive = ImGui::InvisibleButton("##slider", ImVec2(width, height));
        (void)hoveredOrActive;

        bool changed = false;
        if (ImGui::IsItemActive()) {
            const float mouseX = ImGui::GetIO().MousePos.x;
            const float pad = 8.0f * dpiScale;
            const float t = std::clamp((mouseX - (pos.x + pad)) / std::max(1.0f, width - pad * 2.0f), 0.0f, 1.0f);
            const float next = minV + t * (maxV - minV);
            if (std::abs(next - *v) > 1e-4f) {
                *v = next;
                changed = true;
            }
        }

        const float t = std::clamp((*v - minV) / std::max(1e-5f, maxV - minV), 0.0f, 1.0f);
        const float pad = 8.0f * dpiScale;
        const float trackY = pos.y + height * 0.5f;
        const float trackLeft = pos.x + pad;
        const float trackRight = pos.x + width - pad;
        const float thumbX = trackLeft + t * (trackRight - trackLeft);

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float trackH = 3.5f * dpiScale;
        dl->AddRectFilled(
            ImVec2(trackLeft, trackY - trackH * 0.5f),
            ImVec2(trackRight, trackY + trackH * 0.5f),
            ToImU32(palette.textSecondary, 0.30f),
            trackH * 0.5f);
        dl->AddRectFilled(
            ImVec2(trackLeft, trackY - trackH * 0.5f),
            ImVec2(thumbX, trackY + trackH * 0.5f),
            ToImU32(palette.accent),
            trackH * 0.5f);

        const bool hov = ImGui::IsItemHovered() || ImGui::IsItemActive();
        const float outerR = (hov ? 8.5f : 7.5f) * dpiScale;
        dl->AddCircleFilled(
            ImVec2(thumbX, trackY),
            outerR,
            darkMode ? IM_COL32(62, 62, 66, 255) : IM_COL32(255, 255, 255, 255),
            20);
        dl->AddCircle(ImVec2(thumbX, trackY), outerR, ToImU32(palette.cardBorder, 1.5f), 20, 1.0f);
        dl->AddCircleFilled(
            ImVec2(thumbX, trackY),
            (hov ? 4.8f : 4.0f) * dpiScale,
            ToImU32(palette.accent),
            20);

        ImGui::SameLine(0.0f, 8.0f * dpiScale);
        if (captionFont) ImGui::PushFont(captionFont);
        ImGui::TextColored(ToImVec4(palette.textSecondary), fmt, *v);
        if (captionFont) ImGui::PopFont();

        ImGui::PopID();
        return changed;
    }

    void DrawCardRowHeader(const char* label, const char* description, float leftColWidth) {
        ImGui::BeginGroup();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + leftColWidth);
        ImGui::TextUnformatted(label);
        if (description && description[0] != '\0') {
            if (captionFont) ImGui::PushFont(captionFont);
            ImGui::TextColored(ToImVec4(palette.textSecondary), "%s", description);
            if (captionFont) ImGui::PopFont();
        }
        ImGui::PopTextWrapPos();
        ImGui::EndGroup();
    }

    template <typename Fn>
    void DrawSettingCardRow(const char* id, const char* label, const char* desc, Fn&& drawRightControl) {
        const float pad = 14.0f * dpiScale;
        const float availW = ImGui::GetContentRegionAvail().x;
        const float rightAreaW = 240.0f * dpiScale;
        const float leftW = std::max(140.0f * dpiScale, availW - rightAreaW - pad * 2.0f);

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ToImVec4(palette.cardBg));
        ImGui::PushStyleColor(ImGuiCol_Border, ToImVec4(palette.cardBorder));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 8.0f * dpiScale);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, 11.0f * dpiScale));

        const float rowH = (desc && desc[0] != '\0') ? (60.0f * dpiScale) : (46.0f * dpiScale);
        if (ImGui::BeginChild(id, ImVec2(availW, rowH), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar)) {
            DrawCardRowHeader(label, desc, leftW);
            ImGui::SameLine(availW - rightAreaW - pad);
            ImGui::SetCursorPosY(std::max(8.0f * dpiScale, (rowH - 26.0f * dpiScale) * 0.5f));
            drawRightControl();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);
    }

    void DrawSectionTitle(const char* title) {
        ImGui::Spacing();
        if (sectionFont) ImGui::PushFont(sectionFont);
        ImGui::TextUnformatted(title);
        if (sectionFont) ImGui::PopFont();
        ImGui::Dummy(ImVec2(0.0f, 2.0f * dpiScale));
    }

    void DrawPresetPreviewCard(const config::PresetDescriptor& desc, bool active, float cardWidth) {
        const float cardH = 118.0f * dpiScale;
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImGui::PushID(static_cast<int>(desc.id));
        const bool clicked = ImGui::InvisibleButton("##preset_card", ImVec2(cardWidth, cardH));
        const bool hovered = ImGui::IsItemHovered();

        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float rad = 8.0f * dpiScale;
        dl->AddRectFilled(
            pos,
            ImVec2(pos.x + cardWidth, pos.y + cardH),
            ToImU32(hovered ? palette.cardHoverBg : palette.cardBg),
            rad);
        dl->AddRect(
            pos,
            ImVec2(pos.x + cardWidth, pos.y + cardH),
            active ? ToImU32(palette.accent) : ToImU32(palette.cardBorder),
            rad,
            0,
            active ? 1.8f * dpiScale : 1.0f);

        // Mini visual preview strip at top of card
        const ImVec2 p0(pos.x + 10.0f * dpiScale, pos.y + 10.0f * dpiScale);
        const ImVec2 p1(pos.x + cardWidth - 10.0f * dpiScale, pos.y + 62.0f * dpiScale);
        const ImU32 stageBg = darkMode ? IM_COL32(22, 24, 30, 220) : IM_COL32(226, 232, 240, 230);
        dl->AddRectFilled(p0, p1, stageBg, 6.0f * dpiScale);

        const float midX = (p0.x + p1.x) * 0.5f;
        const float midY = (p0.y + p1.y) * 0.5f;
        switch (desc.id) {
        case core::PresetId::Ghost:
            dl->AddRectFilled(ImVec2(midX - 52 * dpiScale, midY - 4 * dpiScale), ImVec2(midX + 52 * dpiScale, midY + 4 * dpiScale), IM_COL32(255, 255, 255, 220), 2.0f);
            break;
        case core::PresetId::FocusStack:
            dl->AddRectFilled(ImVec2(midX - 38 * dpiScale, midY - 14 * dpiScale), ImVec2(midX + 38 * dpiScale, midY - 10 * dpiScale), IM_COL32(255, 255, 255, 110), 2.0f);
            dl->AddRectFilled(ImVec2(midX - 54 * dpiScale, midY - 3 * dpiScale), ImVec2(midX + 54 * dpiScale, midY + 3 * dpiScale), ToImU32(palette.accent), 2.0f);
            dl->AddRectFilled(ImVec2(midX - 42 * dpiScale, midY + 10 * dpiScale), ImVec2(midX + 42 * dpiScale, midY + 14 * dpiScale), IM_COL32(255, 255, 255, 110), 2.0f);
            break;
        case core::PresetId::SideSpine:
            dl->AddRectFilled(ImVec2(p1.x - 14 * dpiScale, p0.y + 6 * dpiScale), ImVec2(p1.x - 7 * dpiScale, p1.y - 6 * dpiScale), ToImU32(palette.accent), 2.0f);
            break;
        case core::PresetId::TaskbarTicker:
            dl->AddRectFilled(ImVec2(p0.x + 8 * dpiScale, p1.y - 14 * dpiScale), ImVec2(p1.x - 8 * dpiScale, p1.y - 4 * dpiScale), IM_COL32(255, 255, 255, 40), 3.0f);
            dl->AddRectFilled(ImVec2(p0.x + 14 * dpiScale, p1.y - 11 * dpiScale), ImVec2(p0.x + 90 * dpiScale, p1.y - 7 * dpiScale), IM_COL32(255, 255, 255, 220), 2.0f);
            break;
        case core::PresetId::GlassCard:
            dl->AddRectFilled(ImVec2(p0.x + 14 * dpiScale, p0.y + 8 * dpiScale), ImVec2(p1.x - 14 * dpiScale, p1.y - 8 * dpiScale), IM_COL32(255, 255, 255, 45), 6.0f);
            dl->AddRect(ImVec2(p0.x + 14 * dpiScale, p0.y + 8 * dpiScale), ImVec2(p1.x - 14 * dpiScale, p1.y - 8 * dpiScale), IM_COL32(255, 255, 255, 110), 6.0f);
            dl->AddRectFilled(ImVec2(p0.x + 22 * dpiScale, p0.y + 15 * dpiScale), ImVec2(p0.x + 42 * dpiScale, p1.y - 15 * dpiScale), ToImU32(palette.accent, 0.8f), 3.0f);
            break;
        case core::PresetId::StudioCard:
            dl->AddRectFilled(ImVec2(p0.x + 14 * dpiScale, p0.y + 8 * dpiScale), ImVec2(p1.x - 14 * dpiScale, p1.y - 8 * dpiScale), IM_COL32(18, 20, 26, 240), 6.0f);
            dl->AddRectFilled(ImVec2(p0.x + 22 * dpiScale, p0.y + 15 * dpiScale), ImVec2(p0.x + 42 * dpiScale, p1.y - 15 * dpiScale), ToImU32(palette.accent), 3.0f);
            break;
        case core::PresetId::Editorial:
            dl->AddRectFilled(ImVec2(p0.x + 16 * dpiScale, midY - 12 * dpiScale), ImVec2(p0.x + 19 * dpiScale, midY + 12 * dpiScale), ToImU32(palette.accent), 1.5f);
            dl->AddRectFilled(ImVec2(p0.x + 26 * dpiScale, midY - 4 * dpiScale), ImVec2(p1.x - 24 * dpiScale, midY + 3 * dpiScale), IM_COL32(255, 255, 255, 220), 2.0f);
            break;
        }

        // Title & description below preview strip
        const std::string titleStr(desc.displayName);
        const std::string descStr(desc.description);
        dl->AddText(
            ImVec2(pos.x + 12.0f * dpiScale, pos.y + 70.0f * dpiScale),
            ToImU32(active ? palette.accent : palette.textPrimary),
            titleStr.c_str());

        if (captionFont) ImGui::PushFont(captionFont);
        dl->AddText(
            ImGui::GetFont(),
            ImGui::GetFontSize(),
            ImVec2(pos.x + 12.0f * dpiScale, pos.y + 90.0f * dpiScale),
            ToImU32(palette.textSecondary),
            descStr.c_str(),
            nullptr,
            cardWidth - 24.0f * dpiScale);
        if (captionFont) ImGui::PopFont();

        if (clicked && callbacks.onApplyPreset) {
            callbacks.onApplyPreset(desc.id);
        }
        ImGui::PopID();
    }

    // --- Tab Renderers ---

    void RenderPresetsAndScenesTab() {
        DrawSectionTitle("Visual Presets");
        const auto& allPresets = config::BuiltinPresets::AllDescriptors();
        const float spacing = 10.0f * dpiScale;
        const float availW = ImGui::GetContentRegionAvail().x;
        const float cardW = std::max(160.0f * dpiScale, (availW - spacing) * 0.5f);

        for (std::size_t i = 0; i < allPresets.size(); ++i) {
            if (i % 2 == 1) {
                ImGui::SameLine(0.0f, spacing);
            }
            const bool isActive = (config.visual.activePreset == allPresets[i].id);
            DrawPresetPreviewCard(allPresets[i], isActive, cardW);
        }

        DrawSectionTitle("Wallpaper Scene Profiles");
        ImGui::SetNextItemWidth(220.0f * dpiScale);
        ImGui::InputText("##new_scene", newSceneNameBuf, sizeof(newSceneNameBuf));
        ImGui::SameLine();
        if (ImGui::Button("Save Current as Scene")) {
            if (callbacks.onSaveCurrentScene && newSceneNameBuf[0] != '\0') {
                callbacks.onSaveCurrentScene(newSceneNameBuf);
            }
        }

        for (const auto& scene : config.scenes) {
            ImGui::PushID(scene.id.c_str());
            const bool isActive = (scene.id == config.activeSceneId);
            const std::string subtitle = std::format(
                "{} • {:.0f}x{:.0f} ({})",
                config::BuiltinPresets::DisplayName(scene.visual.activePreset),
                scene.windowBounds.width,
                scene.windowBounds.height,
                scene.monitorKey.empty() ? "Primary" : scene.monitorKey);

            DrawSettingCardRow("scene_row", scene.name.c_str(), subtitle.c_str(), [&]() {
                if (renamingSceneId == scene.id) {
                    ImGui::SetNextItemWidth(115.0f * dpiScale);
                    ImGui::InputText("##rename", renameSceneBuf, sizeof(renameSceneBuf));
                    ImGui::SameLine();
                    if (ImGui::Button("OK")) {
                        if (callbacks.onRenameScene && renameSceneBuf[0] != '\0') {
                            callbacks.onRenameScene(scene.id, renameSceneBuf);
                        }
                        renamingSceneId.clear();
                    }
                } else {
                    if (ImGui::Button(isActive ? "Active" : "Load")) {
                        if (callbacks.onActivateScene) callbacks.onActivateScene(scene.id);
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Rename")) {
                        renamingSceneId = scene.id;
                        CopyStringToBuf(scene.name, renameSceneBuf, sizeof(renameSceneBuf));
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Delete")) {
                        if (callbacks.onDeleteScene) callbacks.onDeleteScene(scene.id);
                    }
                }
            });
            ImGui::PopID();
        }

        DrawSectionTitle("Smart Preset Sharing (JSON)");
        DrawSettingCardRow(
            "share_opt",
            "Include Position & 3D Surface Warp",
            "Off by default so shared presets only transfer visual styling",
            [&]() {
                DrawPillToggle("##include_warp", &shareIncludePositionWarp);
            });

        if (ImGui::Button("Copy Preset JSON")) {
            if (callbacks.onExportPresetJson) {
                const std::string json = callbacks.onExportPresetJson(shareIncludePositionWarp);
                CopyTextToClipboard(hwnd, json);
                shareStatusMsg = shareIncludePositionWarp
                                     ? "Copied preset JSON (including position & 3D warp)."
                                     : "Copied visual preset JSON to clipboard.";
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Import Preset from Clipboard")) {
            if (callbacks.onImportPresetJson) {
                const std::string clip = ReadClipboardText(hwnd);
                auto res = callbacks.onImportPresetJson(clip);
                shareStatusMsg = res.ok() ? "Imported preset from clipboard." : res.error().message;
            }
        }
        if (!shareStatusMsg.empty()) {
            if (captionFont) ImGui::PushFont(captionFont);
            ImGui::TextColored(ToImVec4(palette.textSecondary), "%s", shareStatusMsg.c_str());
            if (captionFont) ImGui::PopFont();
        }
    }

    void RenderLayoutAndSurfaceTab() {
        DrawSectionTitle("Layout & Sync");
        DrawSettingCardRow("orient", "Orientation", "Horizontal bar, vertical panel, or rotated side spine", [&]() {
            static constexpr const char* kLabels[] = {"Horizontal Bar", "Vertical Panel", "Side Spine 90° CW", "Side Spine 90° CCW"};
            int idx = static_cast<int>(config.visual.orientation);
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::Combo("##orient", &idx, kLabels, IM_ARRAYSIZE(kLabels))) {
                config.visual.orientation = static_cast<core::LayoutOrientation>(idx);
                NotifyConfigChanged();
            }
        });

        DrawSettingCardRow("lines", "Visible Lines", "Number of lyric lines shown in panel layouts", [&]() {
            int lines = static_cast<int>(config.visual.visibleLineCount);
            static constexpr int kLineOpts[] = {1, 2, 3, 5};
            const std::string preview = std::to_string(lines) + (lines == 1 ? " line" : " lines");
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::BeginCombo("##lines", preview.c_str())) {
                for (int opt : kLineOpts) {
                    const std::string optStr = std::to_string(opt) + (opt == 1 ? " line" : " lines");
                    if (ImGui::Selectable(optStr.c_str(), lines == opt)) {
                        config.visual.visibleLineCount = static_cast<std::uint8_t>(opt);
                        NotifyConfigChanged();
                    }
                }
                ImGui::EndCombo();
            }
        });

        DrawSettingCardRow("granularity", "Sync Granularity", "Word-by-word karaoke falls back automatically to line sync", [&]() {
            static constexpr const char* kGran[] = {"Word-by-Word Karaoke", "Line-by-Line Sync"};
            int idx = static_cast<int>(config.visual.syncGranularity);
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::Combo("##gran", &idx, kGran, IM_ARRAYSIZE(kGran))) {
                config.visual.syncGranularity = static_cast<core::SyncGranularity>(idx);
                NotifyConfigChanged();
            }
        });

        DrawSettingCardRow("gap_ind", "Playing / Instrumental Indicator", "Shown during instrumental gaps or active playback waits", [&]() {
            static constexpr const char* kIndicators[] = {
                "Music Icon",
                "Breathing Dots",
                "Minimal Equalizer",
                "Track Title & Artist",
                "Hidden"};
            int idx = std::clamp(static_cast<int>(config.visual.gapIndicatorStyle), 0, 4);
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::Combo("##gapind", &idx, kIndicators, IM_ARRAYSIZE(kIndicators))) {
                config.visual.gapIndicatorStyle = static_cast<core::GapIndicatorStyle>(idx);
                NotifyConfigChanged();
            }
        });

        DrawSectionTitle("3D Surface Projection (Align to Surface)");
        DrawSettingCardRow("warp_toggle", "Interactive 4-Corner Warp", "Drag corners directly onto angled wallpaper geometry", [&]() {
            if (ImGui::Button(warpAlignActive ? "Finish Alignment" : "Align to Surface")) {
                if (callbacks.onToggleWarpAlign) callbacks.onToggleWarpAlign();
            }
            ImGui::SameLine();
            if (ImGui::Button("Reset Flat")) {
                if (callbacks.onResetWarpFlat) callbacks.onResetWarpFlat();
            }
        });

        auto& warp = config.visual.warp;
        DrawSettingCardRow("warp_yaw", "Yaw Angle", "Horizontal 3D rotation (-45° to +45°)", [&]() {
            if (DrawSlimSliderFloat("##yaw", &warp.yawDeg, -45.0f, 45.0f, "%.1f°")) {
                warp.enabled = true;
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("warp_pitch", "Pitch Angle", "Vertical 3D tilt (-45° to +45°)", [&]() {
            if (DrawSlimSliderFloat("##pitch", &warp.pitchDeg, -45.0f, 45.0f, "%.1f°")) {
                warp.enabled = true;
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("warp_roll", "Roll Angle", "In-plane rotation (-45° to +45°)", [&]() {
            if (DrawSlimSliderFloat("##roll", &warp.rollDeg, -45.0f, 45.0f, "%.1f°")) {
                warp.enabled = true;
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("warp_depth", "Perspective Depth", "Camera distance in DIPs for 3D foreshortening", [&]() {
            if (DrawSlimSliderFloat("##depth", &warp.perspectiveDepth, 300.0f, 2400.0f, "%.0f px")) {
                warp.enabled = true;
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("warp_shadow", "Surface Shadow Angle", "Align drop shadow direction to wallpaper light source", [&]() {
            if (DrawSlimSliderFloat("##sshadow", &warp.surfaceShadowAngleDeg, 0.0f, 360.0f, "%.0f°")) {
                NotifyConfigChanged();
            }
        });
    }

    void RenderTypographyTab() {
        DrawSectionTitle("Fonts & Shaping");
        auto& typo = config.visual.typography;
        CopyStringToBuf(typo.primaryFontFamily, primaryFontBuf, sizeof(primaryFontBuf));
        CopyStringToBuf(typo.fallbackFontFamily, fallbackFontBuf, sizeof(fallbackFontBuf));

        DrawSettingCardRow("font_pri", "Primary Font", "DirectWrite font family (e.g. Segoe UI Variable, Inter)", [&]() {
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::InputText("##primary_font", primaryFontBuf, sizeof(primaryFontBuf))) {
                typo.primaryFontFamily = primaryFontBuf;
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("font_fb", "Non-Latin Fallback Font", "Optional preferred font for Devanagari, CJK, Hangul, Arabic", [&]() {
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::InputText("##fallback_font", fallbackFontBuf, sizeof(fallbackFontBuf))) {
                typo.fallbackFontFamily = fallbackFontBuf;
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("font_sz", "Font Size", "Base active lyric size in DIPs", [&]() {
            if (DrawSlimSliderFloat("##fsize", &typo.fontSize, 12.0f, 64.0f, "%.0f px")) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("font_wt", "Font Weight", "Typographic thickness for active lines", [&]() {
            static constexpr const char* kWeights[] = {"Light (300)", "Regular (400)", "Medium (500)", "SemiBold (600)", "Bold (700)"};
            static constexpr std::uint16_t kWeightVals[] = {300, 400, 500, 600, 700};
            int cur = 3;
            for (int i = 0; i < 5; ++i) {
                if (typo.fontWeight == kWeightVals[i]) cur = i;
            }
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::Combo("##fweight", &cur, kWeights, IM_ARRAYSIZE(kWeights))) {
                typo.fontWeight = kWeightVals[cur];
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("align", "Text Alignment", "Horizontal justification inside the lyrics box", [&]() {
            static constexpr const char* kAligns[] = {"Left", "Center", "Right"};
            int idx = static_cast<int>(typo.alignment);
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::Combo("##talign", &idx, kAligns, IM_ARRAYSIZE(kAligns))) {
                typo.alignment = static_cast<core::TextAlign>(idx);
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("line_sp", "Line Spacing", "Vertical spacing multiplier between stacked lines", [&]() {
            if (DrawSlimSliderFloat("##linesp", &typo.lineSpacingMultiplier, 0.9f, 2.0f, "%.2fx")) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("letter_sp", "Letter Spacing", "Additional tracking between glyphs", [&]() {
            if (DrawSlimSliderFloat("##lettersp", &typo.letterSpacing, -1.5f, 8.0f, "%.1f px")) {
                NotifyConfigChanged();
            }
        });

        DrawSectionTitle("Line Transitions");
        DrawSettingCardRow("trans", "Transition Animation", "Animation used when advancing to the next lyric line", [&]() {
            static constexpr const char* kTrans[] = {
                "Instant Swap",
                "Smooth Crossfade",
                "Vertical Slide (Spring)",
                "Blur Fade",
                "Scale Pop",
                "Horizontal Wipe",
                "Spring Bounce"};
            int idx = std::clamp(static_cast<int>(config.visual.transitionMode), 0, 6);
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::Combo("##trans", &idx, kTrans, IM_ARRAYSIZE(kTrans))) {
                config.visual.transitionMode = static_cast<core::TransitionMode>(idx);
                NotifyConfigChanged();
            }
        });
    }

    void RenderColorsAndEffectsTab() {
        DrawSectionTitle("Palette & Karaoke Highlight");
        auto& typo = config.visual.typography;
        DrawSettingCardRow("col_act", "Active Lyric Color", "Color of the currently sung line", [&]() {
            if (ImGui::ColorEdit4("##active_col", &typo.activeColor.r, ImGuiColorEditFlags_NoInputs)) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("col_inact", "Inactive Lyric Color", "Color of past and upcoming lines", [&]() {
            if (ImGui::ColorEdit4("##inactive_col", &typo.inactiveColor.r, ImGuiColorEditFlags_NoInputs)) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("col_hi", "Highlight Color", "Word-by-word sweep / glow accent color", [&]() {
            if (ImGui::ColorEdit4("##hi_col", &typo.highlightColor.r, ImGuiColorEditFlags_NoInputs)) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("album_tint", "Album Art Accent Tinting", "Automatically tint highlights from track artwork", [&]() {
            if (DrawPillToggle("##album_tint", &typo.useAlbumAccentTint)) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("hi_style", "Word Highlight Style", "Color Sweep, Soft Glow, or Subtle Word Pop", [&]() {
            static constexpr const char* kStyles[] = {"Color Sweep", "Soft Glow", "Subtle Word Pop"};
            int idx = static_cast<int>(config.visual.highlightStyle);
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::Combo("##histyle", &idx, kStyles, IM_ARRAYSIZE(kStyles))) {
                config.visual.highlightStyle = static_cast<core::HighlightStyle>(idx);
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("hi_int", "Highlight Intensity", "Strength of word bloom, pop, or sweep emphasis", [&]() {
            if (DrawSlimSliderFloat("##hiint", &config.visual.highlightIntensity, 0.0f, 1.5f, "%.2f")) {
                NotifyConfigChanged();
            }
        });

        DrawSectionTitle("Card Backdrop & Shadow");
        auto& card = config.visual.card;
        DrawSettingCardRow("card_bg", "Card Style", "Translucent glass, matte studio card, or frameless", [&]() {
            static constexpr const char* kCards[] = {"None (Floating)", "Acrylic", "Mica", "Matte Dark", "Matte Light", "Matte Album-Tinted"};
            int idx = static_cast<int>(card.backdrop);
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::Combo("##cardbg", &idx, kCards, IM_ARRAYSIZE(kCards))) {
                card.backdrop = static_cast<core::CardBackdropStyle>(idx);
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("card_op", "Background Opacity", "Card backdrop opacity over desktop wallpaper", [&]() {
            if (DrawSlimSliderFloat("##cardop", &card.backgroundOpacity, 0.1f, 1.0f, "%.2f")) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("card_rad", "Corner Radius", "Card corner roundness in DIPs", [&]() {
            if (DrawSlimSliderFloat("##cardrad", &card.cornerRadius, 0.0f, 28.0f, "%.0f px")) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("card_art", "Show Mini Album Art", "Display track cover inside card presets", [&]() {
            if (DrawPillToggle("##cardart", &card.showAlbumArt)) {
                NotifyConfigChanged();
            }
        });
        if (card.showAlbumArt) {
            DrawSettingCardRow("card_art_align", "Mini Album Art Alignment", "Placement of cover thumbnail inside card layouts", [&]() {
                static constexpr const char* kAligns[] = {"Left", "Right", "Top", "Bottom"};
                int idx = std::clamp(static_cast<int>(card.albumArtAlignment), 0, 3);
                ImGui::SetNextItemWidth(210.0f * dpiScale);
                if (ImGui::Combo("##cardartalign", &idx, kAligns, IM_ARRAYSIZE(kAligns))) {
                    card.albumArtAlignment = static_cast<core::AlbumArtAlignment>(idx);
                    NotifyConfigChanged();
                }
            });
        }
        DrawSettingCardRow("card_border", "Hairline Border", "Crisp 1px border around card edges", [&]() {
            if (DrawPillToggle("##cardborder", &card.showHairlineBorder)) {
                NotifyConfigChanged();
            }
        });

        auto& shadow = config.visual.shadow;
        DrawSettingCardRow("sh_en", "Directional Drop Shadow", "Improves legibility on bright or busy wallpapers", [&]() {
            if (DrawPillToggle("##shen", &shadow.enabled)) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("sh_blur", "Shadow Blur & Opacity", "Gaussian shadow softness", [&]() {
            if (DrawSlimSliderFloat("##shblur", &shadow.blurRadius, 0.0f, 24.0f, "%.0f px")) {
                NotifyConfigChanged();
            }
        });
    }

    void RenderLyricsAndSourcesTab() {
        DrawSectionTitle("Lyrics Matching & Local Overrides");
        DrawSettingCardRow(
            "orig_script",
            "Prefer Original / Native Script",
            "Rank Devanagari, CJK, Hangul, Arabic ahead of romanized lyrics",
            [&]() {
                if (DrawPillToggle("##orig_script", &config.preferOriginalScript)) {
                    NotifyConfigChanged();
                }
            });
        DrawSettingCardRow(
            "orig_unsynced",
            "Prefer Native Script Even If Unsynced",
            "Allow unsynced native-script lyrics to outrank synced romanized results",
            [&]() {
                if (DrawPillToggle("##orig_unsynced", &config.preferNativeScriptEvenIfUnsynced)) {
                    NotifyConfigChanged();
                }
            });

        const std::string localDirUtf8 = core::PathManager::GetLocalLyricsDir().string();
        DrawSettingCardRow(
            "local_dir",
            "Local Lyrics Folder",
            localDirUtf8.c_str(),
            [&]() {
                if (ImGui::Button("Open Folder")) {
                    if (callbacks.onOpenLocalLyricsFolder) callbacks.onOpenLocalLyricsFolder();
                }
            });

        DrawSectionTitle("Media Source Filtering (SMTC)");
        DrawSettingCardRow("src_mode", "Player Filter Mode", "Choose which media players Lyrx listens to", [&]() {
            static constexpr const char* kModes[] = {"All Players", "Ignore List", "Allow-Only List"};
            int idx = static_cast<int>(config.sourceFilterMode);
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::Combo("##srcmode", &idx, kModes, IM_ARRAYSIZE(kModes))) {
                config.sourceFilterMode = static_cast<core::SourceFilterMode>(idx);
                NotifyConfigChanged();
            }
        });

        if (config.sourceFilterMode != core::SourceFilterMode::AllPlayers) {
            ImGui::SetNextItemWidth(240.0f * dpiScale);
            ImGui::InputTextWithHint("##add_app", "App ID (e.g. Discord.exe, Spotify.exe)", newFilterAppBuf, sizeof(newFilterAppBuf));
            ImGui::SameLine();
            if (ImGui::Button("Add App") && newFilterAppBuf[0] != '\0') {
                config.sourceFilterAppIds.emplace_back(newFilterAppBuf);
                newFilterAppBuf[0] = '\0';
                NotifyConfigChanged();
            }

            for (std::size_t i = 0; i < config.sourceFilterAppIds.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                DrawSettingCardRow("app_entry", config.sourceFilterAppIds[i].c_str(), "", [&]() {
                    if (ImGui::Button("Remove")) {
                        config.sourceFilterAppIds.erase(config.sourceFilterAppIds.begin() + static_cast<std::ptrdiff_t>(i));
                        NotifyConfigChanged();
                    }
                });
                ImGui::PopID();
            }
        }
    }

    void RenderGeneralAndAboutTab() {
        DrawSectionTitle("Window Behavior");
        DrawSettingCardRow("zorder", "Window Z-Order Layer", "Pin to Desktop Layer survives Win+D", [&]() {
            static constexpr const char* kLayers[] = {"Pin to Desktop Layer", "Always on Top", "Normal"};
            int idx = static_cast<int>(config.zOrderMode);
            ImGui::SetNextItemWidth(210.0f * dpiScale);
            if (ImGui::Combo("##zorder", &idx, kLayers, IM_ARRAYSIZE(kLayers))) {
                config.zOrderMode = static_cast<core::ZOrderMode>(idx);
                NotifyConfigChanged();
            }
        });

        DrawSettingCardRow("hover_bar", "Hover Playback Controls", "Show floating mini transport & sync pill on hover", [&]() {
            if (DrawPillToggle("##hoverbar", &config.hoverControlsEnabled)) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("click_lock", "Strict Click-Through Lock", "Pass all mouse input through overlay (unlock via Tray)", [&]() {
            if (DrawPillToggle("##clicklock", &config.clickThroughLocked)) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("hide_fs", "Auto-Hide in Fullscreen Apps", "Pause rendering when games or fullscreen video are active", [&]() {
            if (DrawPillToggle("##hidefs", &config.hideInFullscreen)) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("hide_pause", "Auto-Hide When Paused", "Hide widget after playback stays paused", [&]() {
            if (DrawPillToggle("##hidepause", &config.autoHideOnPause)) {
                NotifyConfigChanged();
            }
        });
        if (config.autoHideOnPause) {
            DrawSettingCardRow("hide_delay", "Pause Auto-Hide Delay", "Seconds before hiding after pause", [&]() {
                float delaySec = static_cast<float>(config.autoHideDelaySec);
                if (DrawSlimSliderFloat("##hidedelay", &delaySec, 2.0f, 120.0f, "%.0f s")) {
                    config.autoHideDelaySec = static_cast<std::uint32_t>(std::lround(delaySec));
                    NotifyConfigChanged();
                }
            });
        }
        DrawSettingCardRow("startup", "Start with Windows", "Launch Lyrx automatically at Windows sign-in (HKCU Run)", [&]() {
            if (DrawPillToggle("##startup", &config.launchAtStartup)) {
                NotifyConfigChanged();
            }
        });
        DrawSettingCardRow("intro_idle", "Show Intro / Welcome Text When Idle", "Display sample lyrics when no media player session is active", [&]() {
            if (DrawPillToggle("##introidle", &config.showIntroText)) {
                NotifyConfigChanged();
            }
        });

        DrawSectionTitle("About & Manual Updates");
        const std::string verSub = std::format(
            "Version {} • {} Mode",
            appVersion,
            isPortableMode ? "Portable (./data)" : "Installed (%APPDATA%\\Lyrx)");
        DrawSettingCardRow("about_ver", "Lyrx Desktop Lyrics", verSub.c_str(), [&]() {
            if (ImGui::Button(updateChecking ? "Checking..." : "Check for Updates") && !updateChecking) {
                if (callbacks.onCheckUpdates) {
                    updateChecking = true;
                    hasUpdateResult = false;
                    callbacks.onCheckUpdates([this](core::Result<core::UpdateReleaseInfo> res) {
                        updateChecking = false;
                        hasUpdateResult = true;
                        if (res.ok()) {
                            updateOk = true;
                            updateInfo = std::move(res.value());
                        } else {
                            updateOk = false;
                            updateError = res.error().message;
                        }
                    });
                }
            }
        });

        if (hasUpdateResult) {
            if (!updateOk) {
                ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.45f, 1.0f), "Update check failed: %s", updateError.c_str());
            } else if (updateInfo.updateAvailable) {
                ImGui::TextColored(ToImVec4(palette.accent), "New version available: %s", updateInfo.latestVersion.c_str());
                if (!updateInfo.releaseUrl.empty() && ImGui::Button("Open Download")) {
                    if (callbacks.onOpenUrl) callbacks.onOpenUrl(updateInfo.releaseUrl);
                }
                if (!updateInfo.releaseNotes.empty()) {
                    ImGui::TextWrapped("%s", updateInfo.releaseNotes.c_str());
                }
            } else {
                ImGui::TextColored(
                    ToImVec4(palette.textSecondary),
                    "You are up to date (%s).",
                    updateInfo.latestVersion.empty() ? appVersion.c_str() : updateInfo.latestVersion.c_str());
            }
        }
    }

    void RenderFrame() {
        if (!hwnd || !imguiCtx || !swapChain || !renderTargetView) {
            return;
        }

        ImGui::SetCurrentContext(imguiCtx);
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->Pos);
        ImGui::SetNextWindowSize(vp->Size);

        constexpr ImGuiWindowFlags kRootFlags =
            ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoResize |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoBringToFrontOnFocus;

        ImGui::Begin("##LyrxSettingsRoot", nullptr, kRootFlags);

        // If Mica is unavailable (Win10), fill solid Fluent surface fallback (#202020 / #F3F3F3)
        if (!micaActive) {
            ImGui::GetWindowDrawList()->AddRectFilled(
                vp->Pos,
                ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
                ToImU32(palette.windowBackdrop));
        }

        const float titleBarH = 40.0f * dpiScale;
        const float railW = 210.0f * dpiScale;

        // Custom Fluent Titlebar
        {
            ImGui::SetCursorPos(ImVec2(18.0f * dpiScale, 10.0f * dpiScale));
            if (sectionFont) ImGui::PushFont(sectionFont);
            ImGui::TextUnformatted("\uE8D6  Lyrx Settings");
            if (sectionFont) ImGui::PopFont();

            const float btnW = 42.0f * dpiScale;
            const float btnH = 30.0f * dpiScale;
            ImGui::SetCursorPos(ImVec2(vp->Size.x - btnW * 2.0f - 6.0f * dpiScale, 5.0f * dpiScale));
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
            if (ImGui::Button("\uE921##min", ImVec2(btnW, btnH))) {
                ShowWindow(hwnd, SW_MINIMIZE);
            }
            ImGui::SameLine(0.0f, 2.0f);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.77f, 0.17f, 0.17f, 0.90f));
            if (ImGui::Button("\uE8BB##close", ImVec2(btnW, btnH))) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            }
            ImGui::PopStyleColor(3);
        }

        // Left 210px Navigation Rail
        ImGui::SetCursorPos(ImVec2(0.0f, titleBarH));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ToImVec4(palette.navRailBg, micaActive ? 0.35f : 0.75f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * dpiScale, 10.0f * dpiScale));
        if (ImGui::BeginChild("##NavRail", ImVec2(railW, vp->Size.y - titleBarH), false)) {
            struct NavItem { SettingsTab tab; const char* icon; const char* title; };
            static constexpr NavItem kNavItems[] = {
                {SettingsTab::PresetsScenes, "\uE790", "Presets & Scenes"},
                {SettingsTab::LayoutSurface, "\uE809", "Layout & 3D Surface"},
                {SettingsTab::Typography,    "\uE8D2", "Typography"},
                {SettingsTab::ColorsEffects, "\uE771", "Colors & Effects"},
                {SettingsTab::LyricsSources, "\uE8D6", "Lyrics & Sources"},
                {SettingsTab::GeneralAbout,  "\uE713", "General & About"},
            };

            for (const auto& item : kNavItems) {
                const bool selected = (activeTab == item.tab);
                const float itemH = 38.0f * dpiScale;
                const float itemW = railW - 20.0f * dpiScale;
                const ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::PushID(static_cast<int>(item.tab));
                if (ImGui::InvisibleButton("##nav", ImVec2(itemW, itemH))) {
                    activeTab = item.tab;
                }
                const bool hovered = ImGui::IsItemHovered();
                ImDrawList* dl = ImGui::GetWindowDrawList();
                if (selected || hovered) {
                    dl->AddRectFilled(
                        p,
                        ImVec2(p.x + itemW, p.y + itemH),
                        ToImU32(selected ? palette.cardHoverBg : palette.cardBg),
                        6.0f * dpiScale);
                }
                if (selected) {
                    dl->AddRectFilled(
                        ImVec2(p.x + 2.0f * dpiScale, p.y + 9.0f * dpiScale),
                        ImVec2(p.x + 5.0f * dpiScale, p.y + itemH - 9.0f * dpiScale),
                        ToImU32(palette.accent),
                        2.0f);
                }
                const std::string line = std::string(item.icon) + "   " + item.title;
                dl->AddText(
                    ImVec2(p.x + 14.0f * dpiScale, p.y + (itemH - ImGui::GetFontSize()) * 0.5f),
                    ToImU32(selected ? palette.textPrimary : palette.textSecondary),
                    line.c_str());
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        // Right Content Pane
        ImGui::SetCursorPos(ImVec2(railW, titleBarH));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * dpiScale, 10.0f * dpiScale));
        if (ImGui::BeginChild("##ContentPane", ImVec2(vp->Size.x - railW, vp->Size.y - titleBarH), false)) {
            if (titleFont) ImGui::PushFont(titleFont);
            switch (activeTab) {
            case SettingsTab::PresetsScenes: ImGui::TextUnformatted("Presets & Scenes"); break;
            case SettingsTab::LayoutSurface: ImGui::TextUnformatted("Layout & 3D Surface"); break;
            case SettingsTab::Typography:    ImGui::TextUnformatted("Typography"); break;
            case SettingsTab::ColorsEffects: ImGui::TextUnformatted("Colors & Effects"); break;
            case SettingsTab::LyricsSources: ImGui::TextUnformatted("Lyrics & Sources"); break;
            case SettingsTab::GeneralAbout:  ImGui::TextUnformatted("General & About"); break;
            }
            if (titleFont) ImGui::PopFont();
            ImGui::Dummy(ImVec2(0.0f, 4.0f * dpiScale));

            switch (activeTab) {
            case SettingsTab::PresetsScenes: RenderPresetsAndScenesTab(); break;
            case SettingsTab::LayoutSurface: RenderLayoutAndSurfaceTab(); break;
            case SettingsTab::Typography:    RenderTypographyTab(); break;
            case SettingsTab::ColorsEffects: RenderColorsAndEffectsTab(); break;
            case SettingsTab::LyricsSources: RenderLyricsAndSourcesTab(); break;
            case SettingsTab::GeneralAbout:  RenderGeneralAndAboutTab(); break;
            }
            ImGui::Dummy(ImVec2(0.0f, 16.0f * dpiScale));
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();

        ImGui::End();
        ImGui::Render();

        const float clearColor[4] = {0.0f, 0.0f, 0.0f, micaActive ? 0.0f : 1.0f};
        ID3D11RenderTargetView* rtv = renderTargetView.Get();
        d3dContext->OMSetRenderTargets(1, &rtv, nullptr);
        d3dContext->ClearRenderTargetView(rtv, clearColor);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        const HRESULT hr = swapChain->Present(1, 0);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            core::Logger::LogHr(core::LogLevel::Warn, "Settings", "SwapChain device lost; closing settings", hr);
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        }
    }

    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
        if (imguiCtx) {
            ImGui::SetCurrentContext(imguiCtx);
            if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wParam, lParam)) {
                return 1;
            }
        }

        switch (msg) {
        case WM_NCCALCSIZE:
            if (wParam == TRUE) {
                return 0;
            }
            break;

        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd, &pt);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int border = static_cast<int>(std::lround(6.0f * dpiScale));
            if (pt.y < border && pt.x < border) return HTTOPLEFT;
            if (pt.y < border && pt.x >= rc.right - border) return HTTOPRIGHT;
            if (pt.y >= rc.bottom - border && pt.x < border) return HTBOTTOMLEFT;
            if (pt.y >= rc.bottom - border && pt.x >= rc.right - border) return HTBOTTOMRIGHT;
            if (pt.x < border) return HTLEFT;
            if (pt.x >= rc.right - border) return HTRIGHT;
            if (pt.y < border) return HTTOP;
            if (pt.y >= rc.bottom - border) return HTBOTTOM;

            const int titleH = static_cast<int>(std::lround(40.0f * dpiScale));
            const int btnAreaW = static_cast<int>(std::lround(96.0f * dpiScale));
            if (pt.y < titleH && pt.x < rc.right - btnAreaW) {
                return HTCAPTION;
            }
            return HTCLIENT;
        }

        case WM_SETTINGCHANGE:
            RefreshThemeFromSystem();
            return 0;

        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wParam);
            dpiScale = static_cast<float>(newDpi) / 96.0f;
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested) {
                SetWindowPos(
                    hwnd, nullptr,
                    suggested->left, suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
            }
            if (imguiCtx) {
                ImGui::SetCurrentContext(imguiCtx);
                ImGui_ImplDX11_InvalidateDeviceObjects();
                LoadFontsForDpi();
                ApplyImGuiPalette();
                ImGui_ImplDX11_CreateDeviceObjects();
            }
            return 0;
        }

        case WM_SIZE:
            if (wParam != SIZE_MINIMIZED && swapChain && d3dDevice) {
                const UINT w = LOWORD(lParam);
                const UINT h = HIWORD(lParam);
                if (w > 0 && h > 0) {
                    renderTargetView.Reset();
                    swapChain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
                    CreateRenderTarget();
                }
            }
            return 0;

        case WM_TIMER:
            if (wParam == kRenderTimerId) {
                RenderFrame();
                return 0;
            }
            break;

        case WM_CLOSE:
            CleanupAllResources();
            return 0;

        case WM_DESTROY:
            // If destroyed externally (e.g. parent teardown), ensure ImGui/D3D11 are freed.
            if (imguiCtx || d3dDevice) {
                hwnd = nullptr; // Already inside WM_DESTROY
                CleanupAllResources();
            } else {
                hwnd = nullptr;
            }
            return 0;
        }

        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        Impl* self = nullptr;
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            self = static_cast<Impl*>(cs->lpCreateParams);
            self->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self != nullptr) {
            return self->HandleMessage(msg, wParam, lParam);
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
};

SettingsWindow::SettingsWindow(std::string appVersion, bool isPortableMode)
    : impl_(std::make_unique<Impl>()) {
    impl_->appVersion = std::move(appVersion);
    impl_->isPortableMode = isPortableMode;
}

SettingsWindow::~SettingsWindow() {
    Close();
}

void SettingsWindow::SetCallbacks(SettingsCallbacks callbacks) {
    impl_->callbacks = std::move(callbacks);
}

void SettingsWindow::SyncConfig(const core::AppConfig& config) {
    impl_->config = config;
}

void SettingsWindow::SetWarpAlignActive(bool active) {
    impl_->warpAlignActive = active;
}

void SettingsWindow::OpenOrFocus(core::NativeWindowHandle parentHwnd, const core::AppConfig& currentConfig) {
    impl_->config = currentConfig;

    if (impl_->hwnd && IsWindow(impl_->hwnd)) {
        if (IsIconic(impl_->hwnd)) {
            ShowWindow(impl_->hwnd, SW_RESTORE);
        } else {
            ShowWindow(impl_->hwnd, SW_SHOW);
        }
        SetForegroundWindow(impl_->hwnd);
        return;
    }

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = Impl::WindowProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kSettingsClassName;
    RegisterClassExW(&wc);

    HWND parent = reinterpret_cast<HWND>(parentHwnd);
    const UINT dpi = parent ? GetDpiForWindow(parent) : GetDpiForSystem();
    impl_->dpiScale = static_cast<float>(dpi) / 96.0f;

    const int pxW = std::max(640, static_cast<int>(std::lround(kBaseWidthDip * impl_->dpiScale)));
    const int pxH = std::max(480, static_cast<int>(std::lround(kBaseHeightDip * impl_->dpiScale)));

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const int x = workArea.left + ((workArea.right - workArea.left) - pxW) / 2;
    const int y = workArea.top + ((workArea.bottom - workArea.top) - pxH) / 2;

    HWND hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        kSettingsClassName,
        L"Lyrx Settings",
        WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX,
        x, y, pxW, pxH,
        nullptr,
        nullptr,
        hInst,
        impl_.get());
    if (!hwnd) {
        core::Logger::LogHr(core::LogLevel::Error, "Settings", "CreateWindowExW", static_cast<std::int32_t>(GetLastError()));
        return;
    }

    impl_->RefreshThemeFromSystem();
    FluentTheme::ExtendFrameForTransparentSwapChain(reinterpret_cast<core::NativeWindowHandle>(hwnd));

    if (!impl_->CreateDeviceD3D()) {
        impl_->CleanupAllResources();
        return;
    }

    impl_->imguiCtx = ImGui::CreateContext();
    ImGui::SetCurrentContext(impl_->imguiCtx);
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Never leave imgui.ini clutter in working dir
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    impl_->win32BackendInit = ImGui_ImplWin32_Init(hwnd);
    impl_->dx11BackendInit = ImGui_ImplDX11_Init(impl_->d3dDevice.Get(), impl_->d3dContext.Get());
    if (!impl_->win32BackendInit || !impl_->dx11BackendInit) {
        impl_->CleanupAllResources();
        return;
    }

    impl_->LoadFontsForDpi();
    impl_->ApplyImGuiPalette();

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    SetForegroundWindow(hwnd);
    impl_->RenderFrame();
    SetTimer(hwnd, kRenderTimerId, kRenderTimerMs, nullptr);
    LYRX_LOG_INFO("Settings", "Opened on-demand Fluent Settings window (mica={}, dark={})",
                  impl_->micaActive ? "true" : "false",
                  impl_->darkMode ? "true" : "false");
}

void SettingsWindow::Close() {
    if (!impl_) {
        return;
    }
    const bool hadWindow = (impl_->hwnd != nullptr || impl_->imguiCtx != nullptr || impl_->d3dDevice != nullptr);
    impl_->CleanupAllResources();
    if (hadWindow) {
        LYRX_LOG_INFO("Settings", "Closed Settings window and freed D3D11/ImGui resources");
    }
}

bool SettingsWindow::IsOpen() const {
    return impl_ && impl_->hwnd != nullptr && IsWindow(impl_->hwnd) != FALSE;
}

bool SettingsWindow::HasActiveGpuResources() const noexcept {
    return impl_ &&
           (impl_->hwnd != nullptr ||
            impl_->imguiCtx != nullptr ||
            impl_->d3dDevice != nullptr ||
            impl_->d3dContext != nullptr ||
            impl_->swapChain != nullptr ||
            impl_->renderTargetView != nullptr);
}

} // namespace lyrx::ui
