# WinKit

A fast, native Windows C99 desktop toolkit built with [Better-C-UI](https://github.com/mzgs/Better-C-UI) for managing apps, Windows tweaks, disk cleanup, hardware drivers, preinstalled bloatware, and live system info.

## Quick start (Windows)

```powershell
.\run.ps1
```

`run.ps1` works from any directory, auto-locates CMake (from `PATH` or Visual Studio Build Tools), configures the first build, rebuilds changed files incrementally, and launches `winkit.exe`. A failed build stops before launch.

Useful options:

```powershell
.\run.ps1 -Config Debug           # Build and run Debug configuration
.\run.ps1 -BuildOnly              # Build without launching
.\run.ps1 -Test                   # Build all targets and run CTest
.\run.ps1 --page cleaner          # Open directly on a specific tool page
.\run.ps1 --software              # Forward CLI flags to winkit.exe
```

## Tools

- **Fresh Install** (`src/fresh/`): Guided post-install setup workflow for a fresh Windows PC with one-click *Everyday*, *Developer*, *Gaming*, and *Privacy & Minimal* profiles, live readiness scanning, System Restore Point creation, preset-based bloatware removal, Windows tweak application (with preview sheet & automatic `tweak-backup.json`), curated essential runtimes (VC++ 2015–2022, .NET Desktop Runtime, DirectX, PowerShell 7, WebView2), searchable essential apps picker, optional app upgrades, live terminal log drawer, and JSON plan export/import (`Ctrl+S`).
- **Apps** (`src/apps/`): Installed app inventory with local app icons, available updates, WinGet/Store discovery search, batch install/upgrade/uninstall queue, and live terminal output drawer.
- **Tweak** (`src/tweak/`): 70+ categorized Privacy, AI, UI & Explorer, Performance, Gaming, and Network/Update tweaks (informed by `hellzerg/optimizer` and `Raphire/Win11Debloat`) with live Windows Registry, SCM service, NTFS, scheduled-task, and power-plan detection — including Copilot, Recall, Edge/Paint/Notepad AI, and telemetry scheduled tasks, presets (*Recommended*, *Privacy*, *Gaming*, *Minimal*, *Windows Defaults*), staged apply/discard review, one-click **Reinforce** policy re-application, automatic pre-change backup snapshot (`tweak-backup.json`), optional System Restore Point, Explorer restart helper, and JSON profile export/import (`Ctrl+S`).
- **Cleaner** (`src/cleaner/`): Async disk space analysis and safe cleanup across User/Windows Temp, Recycle Bin, Windows Update & Delivery Optimization caches, DirectX/GPU shader caches, crash dumps, logs, browser caches, app caches, DISM component cleanup, and DNS cache — plus an integrated **Disk Space Analyzer** folder-size drilldown with breadcrumb path bar, breakdown bar & treemap visualizations, largest-files finder, Explorer reveal, and safe Recycle Bin deletion.
- **Drivers** (`src/drivers/`): PnP hardware & Driver Store inventory, Windows Update Agent (WUA) WHQL driver update scan and install, driver backup/restore/cleanup via `pnputil`, device inspector sheet with Hardware IDs & vendor download links, and restore-point integration.
- **Remove Bloat** (`src/bloat/`): Preinstalled Appx & WinGet bloat scanner with 120+ Win11Debloat-informed rules across Microsoft promos, 3rd-party games, and OEM utilities (Acer, ASUS, Dell, HP, Lenovo, LG, MSI, Samsung), protected core runtimes & Windows Terminal, one-click *Default Bloat*, *OEM Bloat*, and *Xbox Apps* presets, hybrid Appx + WinGet removal (OneDrive, Copilot, Edge) with all-user deprovisioning, Windows Optional Capabilities removal, and reversible native Startup App toggles (`StartupApproved`).
- **Repair** (`src/repair/`): Windows Repair & Maintenance hub for `sfc /scannow`, `DISM` (`CheckHealth`, `ScanHealth`, `RestoreHealth`, and combined DISM+SFC), Windows Update service/cache reset (`SoftwareDistribution` & `catroot2`), network stack reset (`ipconfig /flushdns`, DHCP release/renew, Winsock & TCP/IP reset), live UTF-16/UTF-8 terminal streaming, and a **System Restore Point Manager** (list, create, delete via `SRRemoveRestorePoint`, shadow storage quota, and native `rstrui.exe` launcher).
- **System Info** (`src/sysinfo/`): Detailed OS, CPU, RAM DIMM, motherboard/BIOS, GPU, display, storage, network, and battery specs with live utilization telemetry, PawnIO hardware temperature sensors, global search (`Ctrl+F`), clipboard summary copy, and `.txt`/`.md`/`.json` report export (`Ctrl+S`).

## Project layout

```text
main.c                 App entry point, responsive sidebar, action routing, frame loop
run.ps1                Configure, build, test, and run helper for Windows
release.ps1            Version bump, tag, and push helper for Windows Release CI
resources/             Windows icon (app.png, app.ico, generate_icon.ps1) & version metadata (app.rc.in)
src/
  fresh/               Fresh Install profiles, runtime catalog, setup orchestrator service, Fresh Install page
  apps/                WinGet parser, local icon cache, async queue, Apps page
  tweak/               Registry/power tweak catalog, live evaluator, backup/profile service, Tweak page
  cleaner/             Cleanup targets & path guards, Disk Space Analyzer drilldown, async service, Cleaner page
  drivers/             PnP/WUA/Driver Store model, service, and Drivers page
  bloat/               Appx/Capabilities/Startup model, curated bloat catalog, service, Remove Bloat page
  repair/              SFC/DISM/WU/Network repair queue, System Restore Point manager, Repair page
  sysinfo/             Hardware/OS snapshot, PawnIO & thermal sensors, live telemetry, System Info page
  chrome/              Lifecycle, CLI parsing, Settings dialog, Command Palette, update checker
  common/              Shared string helpers, byte formatters, and System Restore Point runner
  log/                 Thread-safe, size-capped file logger & Windows crash handlers (`app_log_*`)
  settings/            JSON persistence, atomic writes, keybinding dispatch & conflicts
  platform/            Windows dark mode (DWM), window positioning, UAC elevation, WinHTTP update checks
tests/                 Unit tests (`common`, `log`, `updater`, `actions`, `fresh`, `apps`, `tweak`, `cleaner`, `drivers`, `bloat`, `repair`, `activation`, `sysinfo`)
```

## App chrome & settings

- **Menu bar & shortcuts**: **File**, **Edit**, **View**, and **Help** menus, **Ctrl+K** Command Palette (searchable across navigation and every tool's commands), **Ctrl+F** search focus on every page, **Ctrl+S** export on **Fresh Install**, **System Info**, and **Tweak**, **Ctrl+B** sidebar toggle, **Ctrl+,** Settings, **Ctrl+Q** quit, and **F11** fullscreen.
- **General & Appearance settings**: Default startup page, automatic System Restore Point preference, silent WinGet default, auto-open output log, theme (**System** / **Light** / **Dark** with DWM dark titlebar), accent color, text scale (`85%`–`135%`), reduce motion, and rebindable keybindings.
- **Persistence & Diagnostics**: Settings autosave atomically to `%LOCALAPPDATA%\WinKit\settings.json`; logs write to `app.log` (1 MiB rotating) alongside `settings.json` with Windows crash handlers; pre-change tweak backups save to `tweak-backup.json`.
- **CLI flags**: `--help` (`-h`), `--version` (`-v`), `--page <fresh-install|apps|tweak|cleaner|drivers|bloat|repair|activation|system-info>`, `--settings <path>`, and `--software` (force software renderer).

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

The first configure downloads pinned versions of Better-C-UI, yyjson, and signed PawnIO modules and needs internet access.

With Visual Studio, the built binary is `build\Release\winkit.exe` (MinGW/Ninja: `build\winkit.exe`).
The smoke tests (`window_smoke` and `run_script_smoke`) require a graphical Windows desktop session and save `build\window-smoke.png` and `build\run-smoke.png`.

## Release

Windows Release CI (`.github/workflows/ci.yml`) runs when a `v*` tag is pushed via `release.ps1`:

```powershell
.\release.ps1
```

This auto-increments `VERSION` in `CMakeLists.txt` (`0.1.0` → `0.1.1`), commits, tags `v<version>`, and pushes to trigger GitHub Actions to build, test, package `WinKit-v<version>-windows-<arch>.zip`, and publish a GitHub Release. Pass an explicit version (e.g. `.\release.ps1 1.0.0`) or `-DryRun` to preview.
