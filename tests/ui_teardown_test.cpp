#include "app/UiDispatcher.hpp"
#include "config/ConfigManager.hpp"
#include "ui/SettingsWindow.hpp"
#include "ui/UpdateChecker.hpp"

#include <windows.h>

#include <cstdlib>
#include <iostream>

#define LYRX_CHECK(cond)                                                              \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::cerr << "CHECK FAILED: " #cond " at " << __FILE__ << ":" << __LINE__ \
                      << "\n";                                                        \
            std::abort();                                                             \
        }                                                                             \
    } while (false)

int main() {
    // 1. Semver comparison tests for manual UpdateChecker (v-prefixed and bare tags)
    LYRX_CHECK(lyrx::ui::UpdateChecker::IsNewerSemver("v1.0.1", "1.0.0"));
    LYRX_CHECK(lyrx::ui::UpdateChecker::IsNewerSemver("v0.2.0", "0.1.0"));
    LYRX_CHECK(lyrx::ui::UpdateChecker::IsNewerSemver("1.0.0", "v0.9.9"));
    LYRX_CHECK(!lyrx::ui::UpdateChecker::IsNewerSemver("v0.1.0", "0.1.0"));
    LYRX_CHECK(!lyrx::ui::UpdateChecker::IsNewerSemver("1.0.0", "v1.0.1"));
    LYRX_CHECK(!lyrx::ui::UpdateChecker::IsNewerSemver("v0.0.9", "0.1.0"));

    // 2. Verify SettingsWindow allocates D3D11 + ImGui strictly on demand and frees completely on Close().
    lyrx::ui::SettingsWindow settings("0.1.0", false);
    LYRX_CHECK(!settings.IsOpen());
    LYRX_CHECK(!settings.HasActiveGpuResources());

    const auto cfg = lyrx::config::ConfigManager::CreateDefaultConfig();
    settings.OpenOrFocus(0, cfg);
    LYRX_CHECK(settings.IsOpen());
    LYRX_CHECK(settings.HasActiveGpuResources());

    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    settings.Close();
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    LYRX_CHECK(!settings.IsOpen());
    LYRX_CHECK(!settings.HasActiveGpuResources());

    // Verify clean re-open and second close cycle.
    settings.OpenOrFocus(0, cfg);
    LYRX_CHECK(settings.IsOpen());
    LYRX_CHECK(settings.HasActiveGpuResources());
    settings.Close();
    LYRX_CHECK(!settings.IsOpen());
    LYRX_CHECK(!settings.HasActiveGpuResources());

    std::cout << "ui_teardown_test passed.\n";
    return 0;
}
