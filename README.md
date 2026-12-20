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
- **Apps** (`src/apps/`): Installed app inventory with local app icons, available updates, WinGet/Store discovery search, and batch install/upgrade/uninstall queue.
- **Tweak** (`src/tweak/`): 70+ categorized Privacy, AI, UI & Explorer, Performance, Gaming, and Network/Update tweaks (informed by `hellzerg/optimizer` and `Raphire/Win11Debloat`) plus an integrated **Remove Apps** card (powered by `src/bloat/`) for scanning and uninstalling preinstalled Microsoft promos, 3rd-party games, OEM utilities, and optional Store/WinGet apps with all-user deprovisioning and protected core runtimes — featuring live Windows Registry, SCM service, NTFS, scheduled-task, and power-plan detection, staged apply/discard review, one-click **Reinforce** policy re-application, automatic pre-change backup snapshot (`tweak-backup.json`), optional System Restore Point, Explorer restart helper, and JSON profile export/import (`Ctrl+S`).
- **Cleaner** (`src/cleaner/`): Async disk space analysis and safe cleanup across User/Windows Temp, Recycle Bin, Windows Update & Delivery Optimization caches, DirectX/GPU shader caches, crash dumps, logs, browser caches, app caches, DISM component cleanup, and DNS cache — plus an integrated **Disk Space Analyzer** folder-size drilldown with breadcrumb path bar, breakdown bar & treemap visualizations, largest-files finder, Explorer reveal, and safe Recycle Bin deletion.
- **Disk Tools** (`src/disk/`): Physical storage inventory across Internal HDD/SSD/NVMe, External Hard Disks/SSDs, External USB Flash Drives, SD/MMC cards, and Virtual disks with slide-over Drive Inspector, Safe USB Eject, **USB Virus Cleaner** (detects and removes `autorun.inf` worms, malicious `.lnk` shortcut viruses, folder-clone `.exe`s, double-extension disguises, and root script droppers, unhides hidden user files/folders, and runs on-demand Microsoft Defender scans), **Fix & Restore Full Capacity** (clears split/bootable ISO/hidden partitions and reformats flash/external drives back to 100% capacity), Disk Management launcher, and an irreversible **Drive Wiper** (Entire Drive raw-sector overwrite and Free Space shredded-data erasure using Zero Fill, Cryptographic Random, DoD 5220.22-M 3-pass, and DoD ECE 7-pass with sector verification, optional post-wipe formatting, and strict System Disk protection).
- **Drivers** (`src/drivers/`): PnP hardware & Driver Store inventory, Windows Update Agent (WUA) WHQL driver update scan and install, driver backup/restore/cleanup via `pnputil`, device inspector sheet with Hardware IDs & vendor download links, and restore-point integration.
- **Startup & Services** (`src/startup/`): Unified Windows control center for **Startup** apps (HKCU/HKLM/WOW6432Node Run & RunOnce, Startup Folders with `.lnk` resolution, Store/UWP StartupTasks, Task Manager `StartupApproved` sync, missing-target detection, and Add/Remove entries), **Scheduled Tasks** (native Task Scheduler 2.0 COM enumeration, Enable/Disable, Run/Stop, Delete, Third-Party filtering), **Windows Services** (SCM Start/Stop/Restart, Startup Type switching including Automatic Delayed, and core service protection), and **Running Processes** (memory, threads, CPU time, hosted service cross-references, Explorer reveal, and safe End Process), plus slide-over detail inspector and JSON snapshot export (`Ctrl+S`).
- **Context Menu** (`src/ctxmenu/`): Manage Windows right-click menus across **Shell Verbs** (Files, Folders, Folder Background, Desktop Background, Drives — reversible `LegacyDisable` toggle, Shift+Right-Click `Extended` toggle, and custom entry builder), **Shell Extensions** (classic COM `shellex\ContextMenuHandlers` and Windows 11 MSIX `FileExplorerContextMenus` with non-admin `HKCU\...\Shell Extensions\Blocked` toggling), **Send To** (`shell:sendto` reversible enable/disable and shortcut creation), and **New Menu** (`ShellNew` reversible toggle and custom file types), plus a Windows 11 Classic/Modern menu switcher, Explorer restart helper, Regedit jump, slide-over inspector, and JSON snapshot export (`Ctrl+S`).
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
  disk/                Internal/External/USB disk inventory, safe eject, irreversible Drive Wiper, Disk Tools page
  drivers/             PnP/WUA/Driver Store model, service, and Drivers page
  startup/             Startup apps, Scheduled Tasks, Windows Services, and Processes manager
  ctxmenu/             Windows right-click shell verbs, COM & Win11 extensions, Send To, and New menu manager
  bloat/               Appx/WinGet preinstalled app model, curated bloat catalog, and async removal service
  repair/              SFC/DISM/WU/Network repair queue, System Restore Point manager, Repair page
  sysinfo/             Hardware/OS snapshot, PawnIO & thermal sensors, live telemetry, System Info page
  chrome/              Lifecycle, CLI parsing, Settings dialog, Command Palette, update checker
  common/              Shared string helpers, byte formatters, and System Restore Point runner
  log/                 Thread-safe, size-capped file logger & Windows crash handlers (`app_log_*`)
  settings/            JSON persistence, atomic writes, keybinding dispatch & conflicts
  platform/            Windows dark mode (DWM), window positioning, UAC elevation, WinHTTP update checks
tests/                 Unit tests (`common`, `log`, `updater`, `actions`, `fresh`, `apps`, `tweak`, `cleaner`, `disk`, `drivers`, `startup`, `ctxmenu`, `bloat`, `repair`, `activation`, `sysinfo`)
```

## App chrome & settings

- **Menu bar & shortcuts**: **File**, **Edit**, **View**, and **Help** menus, **Ctrl+K** Command Palette (searchable across navigation and every tool's commands), **Ctrl+F** search focus on every page, **Ctrl+S** export on **Fresh Install**, **System Info**, **Tweak**, **Startup & Services**, and **Context Menu**, **Ctrl+B** sidebar toggle, **Ctrl+,** Settings, **Ctrl+Q** quit, and **F11** fullscreen.
- **General & Appearance settings**: Default startup page, automatic System Restore Point preference, silent WinGet default, auto-open output log, theme (**System** / **Light** / **Dark** with DWM dark titlebar), accent color, text scale (`85%`–`135%`), reduce motion, and rebindable keybindings.
- **Persistence & Diagnostics**: Settings autosave atomically to `%LOCALAPPDATA%\WinKit\settings.json`; logs write to `app.log` (1 MiB rotating) alongside `settings.json` with Windows crash handlers; pre-change tweak backups save to `tweak-backup.json`.
- **CLI flags**: `--help` (`-h`), `--version` (`-v`), `--page <fresh-install|apps|tweak|cleaner|disk-tools|drive-wiper|drivers|startup|tasks|services|processes|context-menu|repair|activation|system-info>`, `--settings <path>`, and `--software` (force software renderer).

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
