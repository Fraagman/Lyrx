#include "app/AppController.hpp"
#include "app/AppWindow.hpp"
#include "app/UiDispatcher.hpp"
#include "core/Logger.hpp"
#include "core/PathManager.hpp"
#include "core/SingleInstance.hpp"
#include "render/D2DWindowRenderer.hpp"

#include <windows.h>
#include <objbase.h>

#include <cstdio>

namespace {

void AttachConsoleIfPresent() {
    const HANDLE stdOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (stdOut == nullptr || stdOut == INVALID_HANDLE_VALUE) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            FILE* stream = nullptr;
            freopen_s(&stream, "CONOUT$", "w", stdout);
            freopen_s(&stream, "CONOUT$", "w", stderr);
        }
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // Must be called before creating any Win32 window.
    const BOOL dpiOk = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    AttachConsoleIfPresent();

    lyrx::core::SingleInstance singleInstance;
    if (!singleInstance.TryAcquire()) {
        singleInstance.SignalExistingInstance();
        return 0;
    }

    lyrx::core::PathManager::Initialize();
    lyrx::core::PathManager::EnsureDirectoriesExist();
    lyrx::core::Logger::Initialize(lyrx::core::PathManager::GetLogFilePath(), lyrx::core::LogLevel::Info);

    const auto awareness = GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext());
    LYRX_LOG_INFO("Main", "Lyrx starting (portable={}, dpiPerMonitorV2={}, awareness={})",
                  lyrx::core::PathManager::IsPortableMode() ? "true" : "false",
                  dpiOk ? "true" : "false",
                  static_cast<int>(awareness));

    const HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(hrCo)) {
        lyrx::core::Logger::LogHr(lyrx::core::LogLevel::Error, "Main", "CoInitializeEx", hrCo);
        lyrx::core::Logger::Shutdown();
        return -1;
    }

    int exitCode = 0;
    {
        lyrx::app::UiDispatcher dispatcher;
        lyrx::render::D2DWindowRenderer renderer;
        lyrx::app::AppWindow window(dispatcher, renderer);
        lyrx::app::AppController controller(dispatcher, window);
        window.AttachController(&controller);

        auto winRes = window.CreateAndShow(lyrx::core::SingleInstance::GetActivateMessageId());
        if (!winRes.ok()) {
            LYRX_LOG_ERROR("Main", "Failed to create overlay window: {}", winRes.error().message);
            exitCode = -1;
        } else {
            controller.Initialize();
            exitCode = window.RunMessageLoop();
            controller.Shutdown();
        }
    }

    CoUninitialize();
    LYRX_LOG_INFO("Main", "Lyrx exited with code {}", exitCode);
    lyrx::core::Logger::Shutdown();
    return exitCode;
}
