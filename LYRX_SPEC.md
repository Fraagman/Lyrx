# Lyrx — Native Windows Desktop Lyrics Widget Specification

## 1. Product Vision & Hard Constraints
Build **Lyrx**, a lightweight, portable native C++20 Windows 10/11 desktop lyrics widget that displays real-time synchronized lyrics from any media player (Spotify, YouTube / YouTube Music in browsers, Apple Music, local players) with zero user setup or API keys.

**Engineering Targets:**
- **Single Portable x64 Executable:** Statically linked MSVC runtime (`/MT`), zero external runtime installs (no Electron, no WebView2, no Python/Node).
- **Ultra-Low Compute:** Near-zero CPU when idle or paused; minimal GPU-accelerated footprint during 60fps animations; low RAM footprint (target roughly 15–25 MB idle).
- **Event-Driven Execution:** No tight polling loops. Wake high-refresh rendering only during active word-sync sweeps, transition animations, hover fades, or 3D alignment dragging.
- **Native Windows 11 Polish:** Per-Monitor V2 DPI awareness, single-instance mutex (launching a second instance opens Settings on the running instance), and Portable Mode (default storage in `%APPDATA%\Lyrx`, automatically switching to `./data/` if a file named `portable` exists next to `Lyrx.exe`).

---

## 2. Tech Stack & Dependencies
- **Language & Build:** C++20, CMake 3.24+, MSVC (Visual Studio 2022+ x64 toolset).
- **Windows Native APIs:**
  - `C++/WinRT` (`Windows.Media.Control` SMTC) for media metadata, playback state, timeline, album thumbnail, and transport controls.
  - `Win32` + `Direct2D 1.1` + `DirectWrite 3` + `DirectComposition` + `D3D11` for GPU-accelerated lyrics rendering, complex script shaping, and 3D perspective projection.
  - `DWM` (`DwmSetWindowAttribute`: `DWMWA_SYSTEMBACKDROP_TYPE` for Mica/Acrylic, `DWMWA_WINDOW_CORNER_PREFERENCE`, `DWMWA_USE_IMMERSIVE_DARK_MODE`).
  - `WinHTTP` for asynchronous HTTPS calls (LRCLIB + manual GitHub release check).
- **Minimal CMake FetchContent Libraries:**
  - `nlohmann/json` (config, presets, scenes, local cache, API responses).
  - `rapidyaml` (parsing LRCLIB `lyricsfile` YAML word-sync documents).
  - `Dear ImGui` (Win32 + D3D11 backend) **strictly for the on-demand Settings window**, heavily customized with Windows 11 Fluent 2 design tokens over a native Mica backdrop, created on open and destroyed on close.

---

## 3. Core Subsystems

### A. Media Monitor & Source Filtering (`src/media/`)
- **SMTC Listener (`SmtcMonitor`):** Subscribe to `CurrentSessionChanged`, `MediaPropertiesChanged`, `PlaybackInfoChanged`, and `TimelinePropertiesChanged`. Prefer the active `Playing` session.
- **Flexible Source Filtering:** Inspect `SourceAppUserModelId` and support three modes:
  1. `All Players` (default)
  2. `Ignore List` (e.g., block Discord, OBS, specific browsers)
  3. `Allow-Only List` (e.g., restrict strictly to Spotify / YouTube Music)
- **Timestamp Interpolator (`ClockInterpolator`):** Anchor a `QueryPerformanceCounter` monotonic clock to SMTC `Position` + `LastUpdatedTime`. Interpolate millisecond progress while `Playing`; freeze immediately on `Paused`; smoothly re-sync when drift exceeds 150ms.
- **Metadata Sanitizer (`MetadataSanitizer`):** Strip browser/YouTube noise (`(Official Music Video)`, `(Official Audio)`, `[4K]`, `[Lyrics]`, `Full Song`, `- Topic`, `VEVO`, `| ...`). Split `Artist - Title` when browsers pack both into the title field.
- **Album Accent Extractor (`AccentExtractor`):** On track change, decode the SMTC thumbnail stream in memory to extract a balanced vibrant accent color (optional toggle) and a lightweight cached bitmap for card presets.

### B. Lyrics Engine, Native-Script Priority & Local Overrides (`src/lyrics/`)
- **Lookup Priority Order (Background Worker Thread with Cancellation):**
  1. **Local Lyrics Folder (`local_lyrics/`):** Check for matching `.lyricsfile.yaml`, `.lrc` (standard or enhanced), or `.txt` files matched by normalized `Artist - Title` or `Title`. Include a one-click **"Open Folder"** button in Settings.
  2. **Persistent Local Cache (`cache/`):** Lightweight JSON cache keyed by normalized `(artist, title, duration_bucket)` storing fetched lyrics, per-track timing offset (ms), and user-selected alternate candidate ID. Replayed tracks load from disk with zero network traffic.
  3. **LRCLIB Online Fetch (`https://lrclib.net`):**
     - Send standard `User-Agent: Lyrx/1.0 (https://github.com/<owner>/lyrx)` header.
     - Query `/api/get` with `track_name`, `artist_name`, `album_name`, and `duration`, plus `/api/search` when evaluating alternate script versions.
     - Parse formats in priority order:
       1. `lyricsfile` YAML (`hasWordSync == true`, `lines[].words[].{text, start_ms, end_ms}`, supporting overlapping vocals).
       2. Enhanced LRC (`<mm:ss.xx>word`).
       3. Standard line-synced LRC (`[mm:ss.xx] line`).
       4. `plainLyrics` (unsynced fallback).
- **Original-Language / Native-Script Preservation:**
  - Never force-translate or romanize songs into English.
  - Detect Unicode script blocks (Devanagari, CJK/Hiragana/Katakana, Hangul, Cyrillic, Arabic, Tamil, Bengali, Gurmukhi, etc.).
  - When multiple candidates match duration (±3s), rank native non-Latin script records ahead of romanized Latin versions (when "Prefer Original Script" is ON, default), and prefer word-synced > line-synced > plain.
  - Keep alternate candidate IDs in session memory so the user can cycle versions via the `Alt Lyrics` button and persist their choice to cache.
- **Unsynced (Plain-Text Only) Fallback:**
  - Render as a **static / auto-estimated scrollable block**: display the lyrics cleanly and smoothly auto-scroll proportionally to elapsed track progress (estimated pacing across total duration), with a subtle muted tag (`Estimated scroll`) and optional mouse-wheel scroll when unlocked.
- **Instrumental Gaps & Long Intros:**
  - During gaps > 4 seconds before or between lyrics, display **three subtle breathing dots (`• • •`)** pulsing smoothly.

### C. Direct2D Renderer, Animations & 3D Surface Projection (`src/render/`)
- **Composition Pipeline:** Transparent frameless Win32 window with `WS_EX_NOREDIRECTIONBITMAP`, `DirectComposition` visual tree, and `Direct2D 1.1` swapchain.
- **Multilingual Typography (`TextLayoutEngine`):**
  - `DirectWrite` `IDWriteTextLayout` with user-selected **Primary Font** + optional **Non-Latin Fallback Font** + automatic Windows system font fallback so Devanagari conjuncts, CJK, Hangul, Arabic RTL, and mixed-script lines shape cleanly without missing glyphs.
  - Configurable font size, weight, alignment (Left/Center/Right), line spacing, letter spacing, active/inactive colors, optional album-art tinting, and directional drop shadow (angle, offset, blur, opacity).
- **Sync Granularity Modes (Selectable):**
  - `Word-by-Word Karaoke` (automatic fallback to Line-by-Line if track has no word timestamps) with **customizable highlight styles**:
    1. `Color Sweep` (smooth progressive horizontal fill per word via GPU clip/gradient brush)
    2. `Soft Glow` (subtle Gaussian bloom on active word)
    3. `Subtle Word Pop` (gentle vertical lift / micro-scale pop on active word)
    - Adjustable highlight color and intensity.
  - `Line-by-Line Sync`.
- **Transition Animation Modes (Selectable):**
  - `Instant Swap`, `Smooth Crossfade`, `Vertical Slide` (spring-eased scroll).
- **Orientations & Layouts (Selectable):**
  - `Horizontal Bar` (1–2 lines), `Vertical Panel` (1 / 3 / 5 lines), `Side Spine 90° CW`, `Side Spine 90° CCW`.
- **3D Surface Projection ("Align to Surface"):**
  - Compute a 2D-to-2D projective homography embedded into a 4x4 perspective matrix (`D2D1_MATRIX_4X4_F` via `ID2D1Effect` `CLSID_D2D13DPerspectiveTransform` or `DirectComposition` `IDCompositionMatrixTransform3D`) so the live widget renders onto angled wallpaper walls/buildings on the GPU.
  - **Interactive 4-Corner Warp Mode:** Clicking **"Align to Surface"** displays live lyrics inside a glowing wireframe quad with 4 draggable corner handles, a subtle alignment grid, and a compact floating pill (`Reset Flat` | `Snap Edges` | `Cancel` | `Done`).
  - **Fine-Tune Sliders:** Yaw, Pitch, Roll (arbitrary angle), Perspective Depth, and Surface Shadow Angle.
  - **Safe-Bounds Clipping:** Keep text wrapped/clipped cleanly inside the warped quad so lines never bleed outside the surface edges.

### D. Built-In Presets, Wallpaper Scenes & Smart Sharing (`src/config/`)
- **7 Built-In Presets:**
  1. **Ghost:** Frameless floating text with soft drop shadow, no background.
  2. **Focus Stack:** 3-line or 5-line vertical block; active line crisp/scaled, past & upcoming lines dimmed.
  3. **Side Spine:** 90° rotated vertical typography hugging the monitor edge.
  4. **Taskbar Ticker:** Ultra-compact single-line strip sitting flush above the Windows taskbar (optional tiny album icon).
  5. **Glass Card:** Rounded frosted Acrylic/Mica card with hairline border and optional mini album art (default ON).
  6. **Studio Card:** Clean solid/high-opacity matte card (dark, light, or album-tinted) with optional mini album art (default ON) for busy wallpapers.
  7. **Editorial:** Minimal typography with a crisp thin active-line accent bar (optional mini album art, default OFF).
- **Wallpaper Scene Profiles:** Save named Scenes bundling `(visual preset + monitor ID/resolution + position + 3D warp quad)` for one-click switching from the tray or right-click flyout.
- **Smart Preset Sharing (JSON Export/Import):** Export visual style only by default (fonts, colors, card, animations, highlight style), with an explicit checkbox to **Include Position & 3D Surface Warp** when sharing a matched wallpaper setup.

### E. Window Behavior, Controls & Native Windows 11 Fluent UI (`src/ui/`)
- **Window Z-Order & Persistence:**
  - `Pin to Desktop Layer` (integrates cleanly with Windows desktop layer / survives `Win+D`), `Always on Top`, or `Normal`.
  - Edge/center magnetic snapping and resolution-keyed multi-monitor coordinate memory (never strands off-screen if a display disconnects).
  - Auto-hide after configurable pause/idle delay, and optional auto-hide + render pause when a fullscreen app/game is active.
- **First-Launch Preview State:** When launched with no active media, display a clean sample lyric prompt (*"Lyrx is ready — play a song on Spotify or YouTube, or right-click to customize"*) until live playback begins.
- **Toggleable Hover Controls (ON by default, completely disabled when Click-Through Lock is active):**
  - Translucent minimal floating pill fading in on hover without shifting lyrics layout: Track Title/Artist, Prev / Play-Pause / Next, Sync Offset (`-100ms` / `+100ms`, saved per song), and `Alt Lyrics` version cycle button.
- **Strict Click-Through Lock:** Sets `WS_EX_TRANSPARENT` and disables all mouse hit-testing and hover controls completely; unlock via the System Tray icon.
- **Native Windows 11 Fluent Settings Window (Option A — On-Demand):**
  - Frameless/custom-caption Win32 window with native Windows 11 Mica backdrop (`DWMSBT_MAINWINDOW`, graceful solid dark/light fallback on Windows 10) and automatic system Light/Dark theme detection.
  - Styled strictly with Windows 11 Fluent 2 tokens: `Segoe UI Variable` font, Fluent glyph icons (`Segoe Fluent Icons` / `Segoe MDL2 Assets`), left navigation rail (`Presets & Scenes`, `Layout & 3D Surface`, `Typography`, `Colors & Effects`, `Lyrics & Sources`, `General & About`), 2-column visual preset preview cards, grouped rounded setting rows with pill toggles and slim sliders, live instant preview (no Save button), and zero stock gray ImGui aesthetics.
- **Custom Fluent Context & Tray Flyout:** Rounded Acrylic/Mica flyout menu (replacing legacy Win32 menus) for quick access to Scenes, Presets, Align to Surface, Click-Through Lock, Toggle Hover Bar, Settings, and Exit, paired with an adaptive monochrome Light/Dark tray icon.
- **Manual Updates Only (About Tab):** Single **"Check for Updates"** button that queries `https://api.github.com/repos/<owner>/<repo>/releases/latest` strictly on click, compares semver, shows release notes if newer, and opens the release URL in the default browser. Zero background update checks.

---

## 4. Directory Layout & Milestones
```text
Lyrx/
├── CMakeLists.txt
├── LYRX_SPEC.md
├── src/
│   ├── main.cpp
│   ├── core/         (Types, Interfaces, Logger, PathManager, SingleInstance)
│   ├── app/          (AppController, WindowManager, DesktopPinning, FullscreenDetector, TrayIcon)
│   ├── media/        (SmtcMonitor, ClockInterpolator, MetadataSanitizer, SourceFilter, AccentExtractor)
│   ├── lyrics/       (LyricsManager, LocalLyricsLoader, LrclibClient, LyricsParser, ScriptScorer, LocalCache)
│   ├── render/       (D2DRenderer, TextLayoutEngine, KaraokeRenderer, AnimationEngine, PerspectiveWarp, CardBackdrop)
│   ├── config/       (ConfigManager, BuiltinPresets, SceneManager, PresetShare)
│   └── ui/           (FluentTheme, SettingsWindow, FlyoutMenu, HoverOverlay, WarpAlignHud, UpdateChecker)
└── assets/           (lyrx.ico, light/dark tray icons)