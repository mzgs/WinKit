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

- **Fresh Install** (`src/fresh/`): Guided post-install setup workflow for a fresh Windows PC with one-click *Everyday*, *Developer*, *Gaming*, and *Privacy & Minimal* profiles, **"Capture This PC"** profile generator (snapshots installed WinGet apps, custom extra package IDs, and applied tweaks into a portable JSON plan), live readiness scanning, System Restore Point creation, preset-based bloatware removal, Windows tweak application, curated essential runtimes, searchable essential apps picker, optional app upgrades, live terminal log drawer, and JSON plan export/import (`Ctrl+S`).
- **Apps** (`src/apps/`): Installed app inventory with local app icons, available updates, WinGet/Store discovery search, batch install/upgrade/uninstall queue, **Pin / Ignore Updates** (`winget pin`), **Export / Import Installed Apps** JSON (`Ctrl+S`), and a **Deep Uninstall Leftover Scanner** (finds remnant AppData, ProgramData, Program Files, and Registry keys with safe Recycle Bin cleanup).
- **Quick Settings** (`src/quicksettings/`): Instant live Windows control panel for **Audio & Display** (Core Audio speaker/microphone sliders & mute toggles, WMI/DDC-CI display brightness), **Appearance & Theme** (live Dark/Light mode for Apps & Taskbar, Acrylic/Mica transparency, accent colors, window animations), **Power & Sleep** (live power plans, **Keep Awake** execution lock, AC/Battery screen & sleep timeouts, Fast Startup, Hibernation), **Taskbar & File Explorer** (alignment, search bar style, auto-hide, clock seconds, right-click End Task, file extensions, hidden/system files, desktop icons, compact view), **Input & Productivity** (pointer speed, instant mouse acceleration toggle, scroll lines, left-handed swap, window snapping, Clipboard History, PrtSc Snipping, Num Lock), **System & Privacy** (notifications, lock screen banners, Game Mode, Storage Sense, Developer Mode, RDP, Long Paths), one-click **Quick Actions** (Lock PC, Display Off, Sleep, Restart Explorer, Empty Recycle Bin, Flush DNS, Clear Clipboard, Snip Screen), and **Windows Settings / Classic Panel** launchers.
- **Tweak** (`src/tweak/`): 70+ categorized Privacy, AI, UI & Explorer, Performance, Gaming, and Network/Update tweaks plus an integrated **Remove Apps** card (`src/bloat/`) with live detection, staged apply/discard review, one-click **Reinforce**, automatic `tweak-backup.json`, System Restore Point integration, Explorer restart helper, and JSON profile export/import (`Ctrl+S`).
- **Startup & Services** (`src/startup/`): Unified Windows control center for **Startup** apps (Run/RunOnce, Startup Folders, UWP StartupTasks, Task Manager `StartupApproved`, plus deeper **Winlogon**, **IFEO Debugger**, and **BHO** entries), **Scheduled Tasks** (COM), **Windows Services** (SCM), and **Running Processes** (with **Kill Process Tree**, **Priority**, and **CPU Affinity** controls), plus **Authenticode Digital Signature** badges (`WinVerifyTrust`) and an **Unsigned Only** audit filter across all tabs, slide-over detail inspector, and JSON snapshot export (`Ctrl+S`).
- **Context Menu** (`src/ctxmenu/`): Manage Windows right-click menus across **Shell Verbs** (including cascading submenus), **Shell Extensions** (COM & Win11 MSIX), **Send To**, and **New Menu** (`ShellNew`), plus a Windows 11 Classic/Modern switcher and JSON export (`Ctrl+S`).
- **Environment & PATH** (`src/env/`): Dedicated **PATH Manager** (User & System PATH split into reorderable rows, dead/missing folder detection, case-insensitive deduplication, length meter, staged atomic save) plus structured **User Variables** and **System Variables** editors preserving `REG_SZ`/`REG_EXPAND_SZ`, automatic `env-backup.json`, immediate `WM_SETTINGCHANGE` broadcast, and JSON export/import (`Ctrl+S`).
- **Cleaner** (`src/cleaner/`): Async cleanup across Temp, Recycle Bin, Windows Update, GPU shader caches, browser caches, and app caches; **Disk Space Analyzer** folder-size drilldown & treemap; 3-stage **Duplicate File Finder** (size → head/tail hash → full CNG SHA-256 with smart Keep Oldest/Newest/Shortest auto-select); and **Leftover AppData & Empty Folders** scanner with safe Recycle Bin deletion.
- **Disk Tools** (`src/disk/`): Physical storage inventory, Safe USB Eject, **USB Virus Cleaner** & Defender scan, **Fix & Restore Full Capacity**, irreversible **Drive Wiper** (Entire Drive & Free Space, 1/3/7-pass), plus **Health & Tests**: native NVMe/ATA **S.M.A.R.T. Health Inspector**, unbuffered **Quick Speed Benchmark** (Seq/4K R/W), and **Fake USB Capacity Tester** (spot-check & full free-space wrap-around detection).
- **Network & Firewall** (`src/network/`): **DNS & Adapters** (curated DNS presets + live concurrent UDP latency benchmark), lossless **Hosts File Editor** (toggle/add/backup/restore + telemetry/ad block presets), live **Active Connections** (TCP/UDP sockets mapped to PIDs with Kill & Block in Firewall), **Saved Wi-Fi** (dynamic `wlanapi.dll` profile viewer, password reveal, XML export, forget), and **App Firewall** (native `INetFwPolicy2` COM per-app inbound/outbound rules) with JSON export (`Ctrl+S`).
- **Drivers** (`src/drivers/`): PnP hardware & Driver Store inventory, WUA WHQL driver updates, driver backup/restore/cleanup via `pnputil`, and Hardware IDs & vendor links.
- **System Info** (`src/sysinfo/`): Detailed OS, CPU, RAM DIMM, motherboard/BIOS, GPU, display, storage, network, **Battery Health**, and masked **OEM Motherboard Key (ACPI MSDM)** specs with live telemetry, PawnIO thermal sensors, global search (`Ctrl+F`), **Copy Markdown Specs**, and `.txt`/`.md`/`.json`/`.html` report export (`Ctrl+S`).
- **Repair** (`src/repair/`): `sfc /scannow`, `DISM`, Windows Update & Network stack resets, **Rebuild Icon & Thumbnail Cache**, **Clear Print Spooler Queue**, **Reset Microsoft Store & WinGet Cache**, **Force NTP Time Sync**, **Check System Drive Dirty Bit / CHKDSK**, and **System Restore Point Manager**.
- **Diagnostics** (`src/diag/`): **BSOD & Minidump Analyzer** (parses `PAGEDU64`/`PAGEDUMP`/`MDMP` headers + Event 1001 with 73 Stop codes & troubleshooting advice) and fast native `wevtapi` **Critical Event Log** (Kernel-Power 41, App Crashes, Disk/NTFS, WHEA, Driver/Service failures) with Markdown/JSON export (`Ctrl+S`).
- **Activation** (`src/activation/`): Windows license status & `/dlv` details, **OEM Motherboard Key (ACPI MSDM)** reader (masked by default with Reveal/Copy/Install), and script runner.

## Project layout

```text
main.c                 App entry point, grouped 5-section sidebar, headless CLI runners, frame loop
run.ps1                Configure, build, test, and run helper for Windows
release.ps1            Version bump, tag, and push helper for Windows Release CI
resources/             Windows icon (app.png, app.ico, generate_icon.ps1) & version metadata (app.rc.in)
src/
  fresh/               Fresh Install profiles, runtime catalog, Capture This PC, headless plan runner
  apps/                WinGet parser/pins/export, local icon cache, Deep Uninstall leftover scanner, Apps page
  quicksettings/       Instant Windows controls (audio, brightness, theme, power, taskbar, input, actions & shortcuts)
  tweak/               Registry/power tweak catalog, live evaluator, backup/profile service, Tweak page
  cleaner/             Cleanup targets, Disk Space Analyzer, 3-stage Duplicate Finder, Leftover AppData scanner
  disk/                Disk inventory, safe eject, USB Virus Cleaner, SMART health, Speed/USB testers, Drive Wiper
  network/             DNS switcher & UDP benchmark, Hosts editor, TCP/UDP connections, Wi-Fi, COM App Firewall
  env/                 User/System PATH Manager & Environment Variables editor with WM_SETTINGCHANGE
  drivers/             PnP/WUA/Driver Store model, service, and Drivers page
  startup/             Startup apps (+Winlogon/IFEO/BHO), Tasks, Services, Processes (+Tree/Priority/Affinity, Sig)
  ctxmenu/             Windows right-click shell verbs, COM & Win11 extensions, Send To, and New menu manager
  bloat/               Appx/WinGet preinstalled app model, curated bloat catalog, and async removal service
  repair/              SFC/DISM/WU/Network/Shell repair queue, System Restore Point manager, Repair page
  diag/                BSOD Minidump binary parser (73 Stop codes) & native wevtapi Critical Event Log
  activation/          Windows activation status, ACPI MSDM OEM key reader, script runner
  sysinfo/             Hardware/OS/Battery/OEM-key snapshot, PawnIO thermals, live telemetry, TXT/MD/JSON/HTML export
  chrome/              Lifecycle, CLI parsing, Settings dialog, Command Palette, update checker
  common/              Shared helpers, CNG hashing, Authenticode verification, ACPI MSDM, reboot check, Activity History
  log/                 Thread-safe, size-capped file logger & Windows crash handlers (`app_log_*`)
  settings/            JSON persistence, atomic writes, keybinding dispatch & conflicts
  platform/            Windows dark mode (DWM), window positioning, UAC elevation, WinHTTP update checks
tests/                 20 unit test suites + 2 graphical desktop smoke tests (22 CTest targets total)
```

## App chrome & settings

- **Menu bar & shortcuts**: **File**, **Edit**, **View**, and **Help** menus, **Ctrl+K** Command Palette (searchable across navigation and every tool's commands), **Ctrl+F** search focus on every page, **Ctrl+S** export on 9 exportable pages, **Ctrl+B** sidebar toggle, **Ctrl+,** Settings, **Ctrl+Q** quit, and **F11** fullscreen.
- **General & Appearance settings**: Default startup page, automatic System Restore Point preference, silent WinGet default, auto-open output log, theme (**System** / **Light** / **Dark** with DWM dark titlebar), accent color, text scale (`85%`–`135%`), reduce motion, and rebindable keybindings.
- **Persistence & Diagnostics**: Settings autosave atomically to `%LOCALAPPDATA%\WinKit\settings.json`; activity history persists to `history.json`; logs write to `app.log` (1 MiB rotating) alongside `settings.json` with Windows crash handlers; pre-change backups save to `tweak-backup.json`, `env-backup.json`, and `hosts.winkit.bak`.
- **CLI flags**: `--help` (`-h`), `--version` (`-v`), `--page <slug>` (e.g. `fresh-install`, `apps`, `quick-settings`, `tweak`, `startup`, `context-menu`, `env`, `cleaner`, `dupes`, `disk-tools`, `smart`, `drive-wiper`, `network`, `drivers`, `system-info`, `repair`, `diagnostics`, `activation`), `--settings <path>`, `--software`, and headless automation flags `--apply-plan <path.json>`, `--clean-safe`, `--clean-dry-run`, and `--export-sysinfo <path.txt|md|json|html>`.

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
