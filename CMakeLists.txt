cmake_minimum_required(VERSION 3.24)

# Enforce static MSVC runtime (/MT Release, /MTd Debug) across all targets and FetchContent dependencies.
cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(Lyrx VERSION 0.1.0 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "Lyrx targets Windows 10/11 x64 only.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(LYRX_BUILD_TESTS "Build Milestone 1 verification tests" ON)

# Shared compile hygiene interface (never leaks third-party includes)
add_library(lyrx_build_options INTERFACE)
target_compile_features(lyrx_build_options INTERFACE cxx_std_20)
target_compile_definitions(lyrx_build_options INTERFACE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    STRICT
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
    NTDDI_VERSION=0x0A00000B
)
if(MSVC)
    target_compile_options(lyrx_build_options INTERFACE
        /W4
        /permissive-
        /utf-8
        /EHsc
        /Zc:__cplusplus
    )
endif()

# --- FetchContent Dependencies ---
include(FetchContent)

# 1. nlohmann/json v3.12.0
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

# 2. rapidyaml v0.16.0 (c4core vendored in-repo; no git submodule required)
set(RYML_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(RYML_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(RYML_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
set(RYML_BUILD_API OFF CACHE BOOL "" FORCE)
set(RYML_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    ryml
    URL https://github.com/biojppm/rapidyaml/archive/refs/tags/v0.16.0.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

# 3. Dear ImGui v1.92.8 (no upstream CMakeLists.txt; wrapped below)
FetchContent_Declare(
    imgui
    URL https://github.com/ocornut/imgui/archive/refs/tags/v1.92.8.zip
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(nlohmann_json ryml imgui)

# Static Dear ImGui target (Win32 + D3D11 backends, isolated for lyrx_ui)
add_library(lyrx_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
)
target_include_directories(lyrx_imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)
target_link_libraries(lyrx_imgui
    PRIVATE lyrx_build_options
    PUBLIC  d3d11.lib dxgi.lib dwmapi.lib
)

# --- Core Header-Only Contracts + Platform Core ---
add_library(lyrx_core_api INTERFACE)
target_include_directories(lyrx_core_api INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(lyrx_core_api INTERFACE lyrx_build_options)
if(MSVC)
    target_compile_options(lyrx_core_api INTERFACE /WX)
endif()

add_library(lyrx_core STATIC
    src/core/Logger.cpp
    src/core/PathManager.cpp
    src/core/SingleInstance.cpp
)
target_link_libraries(lyrx_core
    PUBLIC  lyrx_core_api
    PRIVATE shell32.lib ole32.lib user32.lib
)

# --- Media Subsystem (SMTC + ClockInterpolator + MetadataSanitizer + SourceFilter + AccentExtractor) ---
add_library(lyrx_media STATIC
    src/media/AccentExtractor.cpp
    src/media/ClockInterpolator.cpp
    src/media/MetadataSanitizer.cpp
    src/media/SourceFilter.cpp
    src/media/SmtcMonitor.cpp
)
if(MSVC)
    target_compile_options(lyrx_media PRIVATE /bigobj)
endif()
target_link_libraries(lyrx_media
    PUBLIC  lyrx_core
    PRIVATE WindowsApp.lib windowscodecs.lib ole32.lib
)

# --- Render Subsystem (DirectComposition + Direct2D 1.1 + DirectWrite + D3D11) ---
add_library(lyrx_render STATIC
    src/render/AnimationEngine.cpp
    src/render/CardBackdrop.cpp
    src/render/D2DWindowRenderer.cpp
    src/render/KaraokeRenderer.cpp
    src/render/PerspectiveWarp.cpp
    src/render/TextLayoutEngine.cpp
)
target_link_libraries(lyrx_render
    PUBLIC  lyrx_core
    PRIVATE d2d1.lib dwrite.lib dcomp.lib d3d11.lib dxgi.lib dxguid.lib
)

# --- Lyrics Subsystem (Parser + ScriptScorer + LocalLoader + LocalCache + LRCLIB + LyricsManager) ---
add_library(lyrx_lyrics STATIC
    src/lyrics/LocalCache.cpp
    src/lyrics/LocalLyricsLoader.cpp
    src/lyrics/LrclibClient.cpp
    src/lyrics/LyricsManager.cpp
    src/lyrics/LyricsParser.cpp
    src/lyrics/ScriptScorer.cpp
)
target_link_libraries(lyrx_lyrics
    PUBLIC  lyrx_core
    PRIVATE nlohmann_json::nlohmann_json ryml::ryml winhttp.lib
)

# --- Config & Presets Subsystem (BuiltinPresets + SceneManager + PresetShare + ConfigManager) ---
add_library(lyrx_config STATIC
    src/config/BuiltinPresets.cpp
    src/config/ConfigManager.cpp
    src/config/PresetShare.cpp
    src/config/SceneManager.cpp
)
target_link_libraries(lyrx_config
    PUBLIC  lyrx_core
    PRIVATE nlohmann_json::nlohmann_json
)

# --- Fluent UI Subsystem (On-Demand Mica Settings, Acrylic Flyout, Hover Pill, Warp HUD, Updater) ---
add_library(lyrx_ui STATIC
    src/ui/FluentTheme.cpp
    src/ui/FlyoutMenu.cpp
    src/ui/HoverOverlay.cpp
    src/ui/SettingsWindow.cpp
    src/ui/TapToSyncHud.cpp
    src/ui/UpdateChecker.cpp
    src/ui/WarpAlignHud.cpp
)
target_link_libraries(lyrx_ui
    PUBLIC  lyrx_core lyrx_config lyrx_render
    PRIVATE lyrx_imgui nlohmann_json::nlohmann_json d3d11.lib dxgi.lib d2d1.lib dwrite.lib dcomp.lib dwmapi.lib winhttp.lib shell32.lib
)

# --- App Orchestration (AppController, WindowManager, DesktopPinning, FullscreenDetector, TrayIcon) ---
add_library(lyrx_app STATIC
    src/app/AppController.cpp
    src/app/AppWindow.cpp
    src/app/DesktopPinning.cpp
    src/app/FullscreenDetector.cpp
    src/app/StartupManager.cpp
    src/app/TrayIcon.cpp
    src/app/UiDispatcher.cpp
    src/app/WindowManager.cpp
)
target_link_libraries(lyrx_app
    PUBLIC  lyrx_core lyrx_media lyrx_lyrics lyrx_render lyrx_config lyrx_ui
    PRIVATE nlohmann_json::nlohmann_json user32.lib dwmapi.lib shell32.lib advapi32.lib
)

# --- Main Executable ---
add_executable(Lyrx WIN32
    src/main.cpp
    assets/lyrx.rc
)
target_link_libraries(Lyrx
    PRIVATE lyrx_app lyrx_core lyrx_media lyrx_render lyrx_lyrics lyrx_config lyrx_ui
)
if(MSVC)
    set_target_properties(Lyrx PROPERTIES
        WIN32_EXECUTABLE TRUE
        VS_DPI_AWARENESS "PerMonitor"
    )
endif()

# --- Verification Tests ---
if(LYRX_BUILD_TESTS)
    enable_testing()

    add_executable(lyrx_core_smoke
        tests/core_smoke_test.cpp
    )
    if(MSVC)
        target_compile_options(lyrx_core_smoke PRIVATE /bigobj)
    endif()
    target_link_libraries(lyrx_core_smoke
        PRIVATE
            lyrx_core
            lyrx_media
            lyrx_render
            lyrx_config
            lyrx_lyrics
            lyrx_ui
            lyrx_imgui
            nlohmann_json::nlohmann_json
            ryml::ryml
            WindowsApp.lib
            d2d1.lib
            d3d11.lib
            dcomp.lib
    )
    add_test(NAME core_smoke COMMAND lyrx_core_smoke)

    add_executable(lyrx_lyrics_media_test
        tests/lyrics_media_test.cpp
    )
    if(MSVC)
        target_compile_options(lyrx_lyrics_media_test PRIVATE /bigobj)
    endif()
    target_link_libraries(lyrx_lyrics_media_test
        PRIVATE
            lyrx_core
            lyrx_media
            lyrx_lyrics
    )
    add_test(NAME lyrics_media_test COMMAND lyrx_lyrics_media_test)

    add_executable(lyrx_config_presets_test
        tests/config_presets_test.cpp
    )
    target_link_libraries(lyrx_config_presets_test
        PRIVATE
            lyrx_core
            lyrx_config
    )
    add_test(NAME config_presets_test COMMAND lyrx_config_presets_test)

    add_executable(lyrx_ui_teardown_test
        tests/ui_teardown_test.cpp
    )
    target_link_libraries(lyrx_ui_teardown_test
        PRIVATE
            lyrx_core
            lyrx_config
            lyrx_ui
            user32.lib
    )
    add_test(NAME ui_teardown_test COMMAND lyrx_ui_teardown_test)

    add_executable(lyrx_milestone5_audit_test
        tests/milestone5_audit_test.cpp
    )
    target_link_libraries(lyrx_milestone5_audit_test
        PRIVATE
            lyrx_core
            lyrx_render
            lyrx_app
            user32.lib
    )
    add_test(NAME milestone5_audit_test COMMAND lyrx_milestone5_audit_test)
endif()
