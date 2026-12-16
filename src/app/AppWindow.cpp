#include "app/AppWindow.hpp"

#include "app/AppController.hpp"
#include "app/DesktopPinning.hpp"
#include "app/WindowManager.hpp"
#include "core/Logger.hpp"

#include <windows.h>
#include <windowsx.h>

#include <algorithm>

namespace lyrx::app {

namespace {

constexpr wchar_t kWindowClassName[] = L"LyrxMainOverlayWindow";
constexpr UINT_PTR kTickTimerId = 1;
constexpr UINT_PTR kLineWakeTimerId = 2;
constexpr UINT_PTR kPauseAutoHideTimerId = 3;
constexpr UINT kRenderTickMs = 16;

} // namespace

struct AppWindow::Impl {
    Impl(UiDispatcher& disp, render::D2DWindowRenderer& rend)
        : dispatcher(disp), renderer(rend) {}

    UiDispatcher& dispatcher;
    render::D2DWindowRenderer& renderer;
    AppController* controller = nullptr;

    HWND hwnd = nullptr;
    UINT activateMsgId = 0;
    float dpiScale = 1.0f;
    bool timerRunning = false;
    bool lineWakeRunning = false;
    bool pauseHideRunning = false;
    bool trackingHover = false;
    bool overlayVisible = true;
    bool pointerDownPendingDrag = false;
    POINT pointerDownScreen{};
    core::Vec2 pointerDownDip{};
    HWINEVENTHOOK winEventHookFg = nullptr;
    HWINEVENTHOOK winEventHookMove = nullptr;

    static inline Impl* s_hookTarget = nullptr;

    static void CALLBACK WinEventProc(
        HWINEVENTHOOK,
        DWORD,
        HWND,
        LONG idObject,
        LONG,
        DWORD,
        DWORD) {
        if (idObject != OBJID_WINDOW && idObject != 0) {
            return;
        }
        if (s_hookTarget && s_hookTarget->controller) {
            s_hookTarget->controller->OnForegroundOrDesktopChanged();
        }
    }

    void InstallEventHooks() {
        s_hookTarget = this;
        winEventHookFg = SetWinEventHook(
            EVENT_SYSTEM_FOREGROUND,
            EVENT_SYSTEM_MINIMIZEEND,
            nullptr,
            WinEventProc,
            0,
            0,
            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        winEventHookMove = SetWinEventHook(
            EVENT_SYSTEM_MOVESIZEEND,
            EVENT_SYSTEM_MOVESIZEEND,
            nullptr,
            WinEventProc,
            0,
            0,
            WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    }

    void UninstallEventHooks() {
        if (winEventHookFg) {
            UnhookWinEvent(winEventHookFg);
            winEventHookFg = nullptr;
        }
        if (winEventHookMove) {
            UnhookWinEvent(winEventHookMove);
            winEventHookMove = nullptr;
        }
        if (s_hookTarget == this) {
            s_hookTarget = nullptr;
        }
    }

    void UpdateTimerState() {
        if (!hwnd) {
            return;
        }
        const bool shouldRun = overlayVisible &&
                               (controller ? controller->NeedsContinuousRender() : renderer.NeedsContinuousAnimation());
        if (shouldRun) {
            if (lineWakeRunning) {
                KillTimer(hwnd, kLineWakeTimerId);
                lineWakeRunning = false;
            }
            if (!timerRunning) {
                SetTimer(hwnd, kTickTimerId, kRenderTickMs, nullptr);
                timerRunning = true;
            }
            return;
        }

        if (timerRunning) {
            KillTimer(hwnd, kTickTimerId);
            timerRunning = false;
        }

        const std::int64_t nextWakeMs =
            overlayVisible ? (controller ? controller->GetNextWakeDelayMs() : renderer.GetNextWakeDelayMs()) : -1;
        if (nextWakeMs > 0) {
            const UINT clampedDelay = static_cast<UINT>(std::clamp<std::int64_t>(nextWakeMs, 16, 600000));
            SetTimer(hwnd, kLineWakeTimerId, clampedDelay, nullptr);
            lineWakeRunning = true;
        } else if (lineWakeRunning) {
            KillTimer(hwnd, kLineWakeTimerId);
            lineWakeRunning = false;
        }
    }

    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
        if (activateMsgId != 0 && msg == activateMsgId) {
            if (controller) {
                controller->OnActivateFromSecondInstance();
            }
            return 0;
        }

        if (controller && controller->HandleTrayMessage(msg, wParam, lParam)) {
            return 0;
        }

        switch (msg) {
        case UiDispatcher::kDispatchMessageId:
            dispatcher.DrainTasks();
            return 0;

        case WM_TIMER:
            if (wParam == kTickTimerId) {
                if (controller) {
                    controller->OnRenderTick();
                } else {
                    renderer.RenderFrame();
                    UpdateTimerState();
                }
                return 0;
            }
            if (wParam == kLineWakeTimerId) {
                KillTimer(hwnd, kLineWakeTimerId);
                lineWakeRunning = false;
                if (controller) {
                    controller->OnRenderTick();
                } else {
                    renderer.RenderFrame();
                    UpdateTimerState();
                }
                return 0;
            }
            if (wParam == kPauseAutoHideTimerId) {
                KillTimer(hwnd, kPauseAutoHideTimerId);
                pauseHideRunning = false;
                if (controller) {
                    controller->OnPauseAutoHideTimerFired();
                }
                return 0;
            }
            break;

        case WM_WINDOWPOSCHANGING:
            if (controller) {
                DesktopPinning::HandleWindowPosChanging(
                    reinterpret_cast<core::NativeWindowHandle>(hwnd),
                    controller->GetZOrderMode(),
                    reinterpret_cast<void*>(lParam));
            }
            return 0;

        case WM_MOVING:
            if (controller && !controller->IsClickThroughLocked()) {
                WindowManager::ApplyMagneticSnap(
                    reinterpret_cast<core::NativeWindowHandle>(hwnd),
                    reinterpret_cast<void*>(lParam));
            }
            return TRUE;

        case WM_EXITSIZEMOVE:
            if (controller) {
                controller->OnWindowMovedOrResized();
            }
            return 0;

        case WM_MOVE:
            if (controller) {
                controller->OnWindowMovedOrResized();
            }
            return 0;

        case WM_SIZE: {
            const std::uint32_t w = LOWORD(lParam);
            const std::uint32_t h = HIWORD(lParam);
            if (w > 0 && h > 0) {
                renderer.Resize(w, h, dpiScale);
                renderer.RenderFrame();
                if (controller) {
                    controller->OnWindowMovedOrResized();
                }
            }
            return 0;
        }

        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wParam);
            dpiScale = static_cast<float>(newDpi) / 96.0f;
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested != nullptr) {
                SetWindowPos(
                    hwnd,
                    nullptr,
                    suggested->left,
                    suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
                renderer.Resize(
                    static_cast<std::uint32_t>(suggested->right - suggested->left),
                    static_cast<std::uint32_t>(suggested->bottom - suggested->top),
                    dpiScale);
                renderer.RenderFrame();
                if (controller) {
                    controller->OnWindowMovedOrResized();
                }
            }
            LYRX_LOG_INFO("DPI", "Monitor DPI changed to {} ({:.0f}%)", newDpi, dpiScale * 100.0f);
            return 0;
        }

        case WM_DISPLAYCHANGE:
            if (controller) {
                controller->OnDisplayChanged();
            }
            return 0;

        case WM_SETTINGCHANGE:
            if (controller) {
                controller->OnSystemThemeChanged();
            }
            return 0;

        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0u) == SC_MINIMIZE &&
                controller &&
                controller->GetZOrderMode() == core::ZOrderMode::DesktopLayer) {
                return 0;
            }
            break;

        case WM_NCHITTEST:
            if (controller && controller->IsClickThroughLocked()) {
                return HTTRANSPARENT;
            }
            return HTCLIENT;

        case WM_MOUSEMOVE: {
            if (pointerDownPendingDrag) {
                POINT pt{};
                GetCursorPos(&pt);
                const int dragX = std::max(4, GetSystemMetrics(SM_CXDRAG));
                const int dragY = std::max(4, GetSystemMetrics(SM_CYDRAG));
                if (std::abs(pt.x - pointerDownScreen.x) >= dragX ||
                    std::abs(pt.y - pointerDownScreen.y) >= dragY) {
                    pointerDownPendingDrag = false;
                    if (GetCapture() == hwnd) {
                        ReleaseCapture();
                    }
                    SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                    return 0;
                }
            }
            if (controller && !controller->IsClickThroughLocked()) {
                if (!trackingHover) {
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                    TrackMouseEvent(&tme);
                    trackingHover = true;
                    controller->OnWindowHoverChanged(true);
                }
                if (controller->IsWarpAlignActive()) {
                    const core::Vec2 dip{
                        static_cast<float>(GET_X_LPARAM(lParam)) / dpiScale,
                        static_cast<float>(GET_Y_LPARAM(lParam)) / dpiScale
                    };
                    controller->HandleWarpMouseMove(dip);
                }
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            trackingHover = false;
            if (controller) {
                controller->OnWindowHoverChanged(false);
            }
            return 0;

        case WM_LBUTTONDOWN: {
            if (controller && controller->IsClickThroughLocked()) {
                return 0;
            }
            const core::Vec2 dip{
                static_cast<float>(GET_X_LPARAM(lParam)) / dpiScale,
                static_cast<float>(GET_Y_LPARAM(lParam)) / dpiScale
            };
            if (controller && controller->IsWarpAlignActive()) {
                if (controller->HandleWarpMouseDown(dip)) {
                    SetCapture(hwnd);
                    return 0;
                }
                ReleaseCapture();
                SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
                return 0;
            }
            pointerDownPendingDrag = true;
            pointerDownDip = dip;
            GetCursorPos(&pointerDownScreen);
            SetCapture(hwnd);
            return 0;
        }

        case WM_LBUTTONUP: {
            const bool wasPendingClick = pointerDownPendingDrag;
            pointerDownPendingDrag = false;
            if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            const core::Vec2 dip{
                static_cast<float>(GET_X_LPARAM(lParam)) / dpiScale,
                static_cast<float>(GET_Y_LPARAM(lParam)) / dpiScale
            };
            if (controller && controller->IsWarpAlignActive()) {
                controller->HandleWarpMouseUp(dip);
            } else if (wasPendingClick && controller) {
                controller->HandlePlainLineClick(pointerDownDip);
            }
            return 0;
        }

        case WM_CANCELMODE:
        case WM_KILLFOCUS:
            pointerDownPendingDrag = false;
            break;

        case WM_MOUSEWHEEL: {
            if (controller && !controller->IsClickThroughLocked() && !controller->IsWarpAlignActive()) {
                const short delta = GET_WHEEL_DELTA_WPARAM(wParam);
                const int steps = (delta > 0) ? -1 : ((delta < 0) ? 1 : 0);
                if (steps != 0 && controller->OnMouseWheel(steps)) {
                    return 0;
                }
            }
            break;
        }

        case WM_RBUTTONUP: {
            if (controller && !controller->IsClickThroughLocked()) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ClientToScreen(hwnd, &pt);
                controller->OnOpenContextFlyout(pt.x, pt.y);
            }
            return 0;
        }

        case WM_KEYDOWN:
            if (controller && controller->HandleWarpKeyDown(static_cast<std::uint32_t>(wParam))) {
                return 0;
            }
            break;

        case WM_DESTROY:
            if (timerRunning) {
                KillTimer(hwnd, kTickTimerId);
                timerRunning = false;
            }
            if (lineWakeRunning) {
                KillTimer(hwnd, kLineWakeTimerId);
                lineWakeRunning = false;
            }
            if (pauseHideRunning) {
                KillTimer(hwnd, kPauseAutoHideTimerId);
                pauseHideRunning = false;
            }
            UninstallEventHooks();
            if (controller) {
                controller->Shutdown();
            }
            dispatcher.BindWindow(0);
            renderer.Shutdown();
            PostQuitMessage(0);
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

AppWindow::AppWindow(UiDispatcher& dispatcher, render::D2DWindowRenderer& renderer)
    : impl_(std::make_unique<Impl>(dispatcher, renderer)) {}

AppWindow::~AppWindow() = default;

void AppWindow::AttachController(AppController* controller) {
    impl_->controller = controller;
}

core::Result<void> AppWindow::CreateAndShow(std::uint32_t activateMsgId) {
    impl_->activateMsgId = activateMsgId;

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::WindowProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClassName;

    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        const DWORD err = GetLastError();
        core::Logger::LogHr(core::LogLevel::Error, "App", "RegisterClassExW", static_cast<std::int32_t>(err));
        return core::Result<void>::Err(core::ErrorCode::Win32Failure, "RegisterClassExW failed", static_cast<std::int32_t>(err));
    }

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);

    const UINT systemDpi = GetDpiForSystem();
    impl_->dpiScale = static_cast<float>(systemDpi) / 96.0f;

    const int widthPx = static_cast<int>(680.0f * impl_->dpiScale);
    const int heightPx = static_cast<int>(148.0f * impl_->dpiScale);
    const int x = workArea.left + ((workArea.right - workArea.left) - widthPx) / 2;
    const int y = workArea.bottom - heightPx - static_cast<int>(48.0f * impl_->dpiScale);

    HWND hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kWindowClassName,
        L"Lyrx",
        WS_POPUP,
        x,
        y,
        widthPx,
        heightPx,
        nullptr,
        nullptr,
        hInst,
        impl_.get());
    if (hwnd == nullptr) {
        const DWORD err = GetLastError();
        core::Logger::LogHr(core::LogLevel::Error, "App", "CreateWindowExW", static_cast<std::int32_t>(err));
        return core::Result<void>::Err(core::ErrorCode::Win32Failure, "CreateWindowExW failed", static_cast<std::int32_t>(err));
    }

    const UINT windowDpi = GetDpiForWindow(hwnd);
    impl_->dpiScale = static_cast<float>(windowDpi) / 96.0f;
    impl_->dispatcher.BindWindow(reinterpret_cast<core::NativeWindowHandle>(hwnd));

    auto initRes = impl_->renderer.Initialize(
        reinterpret_cast<core::NativeWindowHandle>(hwnd),
        static_cast<std::uint32_t>(widthPx),
        static_cast<std::uint32_t>(heightPx),
        impl_->dpiScale);
    if (!initRes.ok()) {
        DestroyWindow(hwnd);
        return initRes;
    }

    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    impl_->overlayVisible = true;
    impl_->InstallEventHooks();
    impl_->renderer.RenderFrame();
    LYRX_LOG_INFO("App", "DirectComposition window launched ({}x{}, DPI={})", widthPx, heightPx, windowDpi);
    return core::Result<void>::Ok();
}

int AppWindow::RunMessageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void AppWindow::UpdateTimerState() {
    impl_->UpdateTimerState();
}

void AppWindow::SchedulePauseAutoHideTimer(std::uint32_t delayMs) {
    if (!impl_->hwnd) {
        return;
    }
    const UINT safeDelay = std::clamp<UINT>(delayMs, 500u, 3600000u);
    SetTimer(impl_->hwnd, kPauseAutoHideTimerId, safeDelay, nullptr);
    impl_->pauseHideRunning = true;
}

void AppWindow::CancelPauseAutoHideTimer() {
    if (impl_->hwnd && impl_->pauseHideRunning) {
        KillTimer(impl_->hwnd, kPauseAutoHideTimerId);
        impl_->pauseHideRunning = false;
    }
}

void AppWindow::SetOverlayVisible(bool visible) {
    if (!impl_->hwnd || impl_->overlayVisible == visible) {
        return;
    }
    impl_->overlayVisible = visible;
    ShowWindow(impl_->hwnd, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
    if (visible) {
        impl_->renderer.RenderFrame();
    }
    impl_->UpdateTimerState();
}

core::NativeWindowHandle AppWindow::GetHwnd() const noexcept {
    return reinterpret_cast<core::NativeWindowHandle>(impl_->hwnd);
}

float AppWindow::GetDpiScale() const noexcept {
    return impl_->dpiScale;
}

render::D2DWindowRenderer& AppWindow::GetRenderer() noexcept {
    return impl_->renderer;
}

} // namespace lyrx::app
