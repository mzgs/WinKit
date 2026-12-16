# WinKit

A Windows C99 desktop app built with [Better-C-UI](https://github.com/mzgs/Better-C-UI).
Add your state, registered actions, and UI calls inside `main.c` (`app_state`, `app_chrome_register_actions()`, and `frame()`). App chrome and scaffolding live under `src/`.

## Quick start (Windows)

```powershell
.\run.ps1
```

`run.ps1` works from any directory, auto-locates CMake (from `PATH` or Visual Studio Build Tools), configures the first build, rebuilds changed files incrementally, and launches `winkit.exe`. A failed build stops before launch.

Useful options:

```powershell
.\run.ps1 -Config Debug        # Build and run Debug configuration
.\run.ps1 -BuildOnly           # Build without launching
.\run.ps1 -Test                # Build all targets and run CTest
.\run.ps1 --software           # Forward CLI flags to winkit.exe
```

## Project layout

```text
main.c                 App entry point (state, action handler, frame UI)
run.ps1                Configure, build, test, and run helper for Windows
release.ps1            Version bump, tag, and push helper for Windows Release CI
resources/             Windows icon (app.png, app.ico, generate_icon.ps1) & version metadata (app.rc.in)
src/
  chrome/              Lifecycle, CLI parsing, Settings dialog, Command Palette, update checker
  log/                 Thread-safe, size-capped file logger & Windows crash handlers (`app_log_*`)
  settings/            JSON persistence, atomic writes, keybinding dispatch & conflicts
  platform/            Windows dark mode (DWM), window positioning, WinHTTP update checks
```

## Built-in features

- **Clean app entry point**: `main.c` stays minimal—wrap your UI between `app_chrome_begin_frame()` and `app_chrome_end_frame()` and register app actions with `app_chrome_register_actions()`.
- **App icon & Windows metadata**: Ships with `resources/app.ico` and `VS_VERSION_INFO` executable metadata wired in `CMakeLists.txt`. Replace `resources/app.png` (1024×1024 PNG) and run `.\resources\generate_icon.ps1` to regenerate `resources/app.ico`.
- **Menu bar & shortcuts**: Top menu bar with **File**, **Edit**, **View**, and **Help** (plus **Ctrl+,** for Settings, **Ctrl+Q** to quit, and **F11** for Fullscreen) that stays dynamically synced with registered actions, keybindings, enabled state, and checkmarks.
- **Appearance preferences**: Persisted theme mode (**System**, **Light**, **Dark** — syncing with Windows dark title bar via DWM), accent color, text scale (`85%`–`135%`), and **Reduce motion**.
- **Window state persistence**: Restores the last non-fullscreen window position (validated against active monitors so windows never open off-screen), size, and fullscreen state across launches.
- **Extensible actions & keybindings**: Register actions once via `app_chrome_register_action()` / `app_chrome_register_actions()` to wire them into global shortcuts, **Settings → Keybindings** (filterable, rebindable, persisted to `settings.json`, with duplicate/reserved conflict warnings), menus, and the Command Palette without editing `src/`. Toggle runtime availability or menu checkmarks with `app_chrome_set_action_enabled()` and `app_chrome_set_action_checked()`.
- **Extensible Command Palette**: Press **Ctrl+K** (rebindable in Keybindings) to search registered app actions, dynamic commands injected via `app_chrome_set_palette_provider()` / `app_palette_add()`, navigation, theme switching, fullscreen, and diagnostics.
- **Toast notifications & Settings file tools**: Import, export, reset (with confirmation), or reveal the settings folder directly from Settings. Unknown fields in imported `settings.json` files are safely ignored across versions.
- **File logging, Crash reporting & Diagnostics**: Thread-safe, size-capped logging (`app_log_info`/`warn`/`error`/`debug`) writes to `app.log` beside `settings.json` (1 MiB cap, rotating to `app.log.1`). Fatal crash handlers (unhandled Windows exceptions + `SIGABRT`) append a crash summary and stack trace to `app.log` and `stderr` before letting Windows terminate the process normally. **Settings → About** includes a one-click **Copy** button for debug info and an **Open Log** shortcut (also in the Command Palette).
- **In-app update check**: Optionally checks GitHub Releases via WinHTTP silently at most once a day on startup (configurable via **Check for updates on startup** in **Settings → About**, or disabled when `APP_GITHUB_REPO` is empty). When a newer release is found, a toast with an **Update** action and a **New** badge on **About** open the GitHub release page.
- **CLI flags**: `--help` (`-h`), `--version` (`-v`), `--settings <path>`, and `--software` (force software renderer).

Settings, appearance, window state, and keybinding changes autosave to:

- `%LOCALAPPDATA%\WinKit\settings.json`

## Build and test

Requires Git, CMake 3.14+, and Visual Studio 2022 (or Build Tools) or MinGW on Windows.

```powershell
.\run.ps1 -Test
```

Or run CMake directly:

```powershell
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The first configure downloads pinned versions of Better-C-UI and yyjson and needs internet access. Its examples, tests, and optional add-ons are excluded by default.

With Visual Studio, the built binary is `build\Release\winkit.exe` (MinGW/Ninja: `build\winkit.exe`).
The smoke tests (`window_smoke` and `run_script_smoke`) require a graphical Windows desktop session and save `build\window-smoke.png` and `build\run-smoke.png`.

## Release

Windows Release CI (`.github/workflows/ci.yml`) runs when a `v*` tag is pushed via `release.ps1`:

```powershell
.\release.ps1
```

This auto-increments `VERSION` in `CMakeLists.txt` (`0.1.0` → `0.1.1`), commits, tags `v<version>`, and pushes to trigger GitHub Actions to build, test, package `WinKit-v<version>-windows-<arch>.zip`, and publish a GitHub Release. Pass an explicit version (e.g. `.\release.ps1 1.0.0`) or `-DryRun` to preview.
