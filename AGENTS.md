# Working on this app

This is a Windows-only C99 desktop app using [Better-C-UI](https://github.com/mzgs/Better-C-UI).
Keep changes small and use existing CUI components before adding custom drawing
or dependencies.

## Layout

- `main.c`: user-facing entry point (`app_state`, `app_chrome_register_actions()`, responsive sidebar, `frame()`, `main()`).
- `run.ps1` / `release.ps1`: Windows PowerShell helpers to build/run/test and cut releases.
- `resources/`: Windows app icon (`app.png`, `app.ico`, `generate_icon.ps1`), resource template (`app.rc.in`), and generated config header template (`app_config.h.in`).
- `src/fresh/`: guided post-install setup profiles, essential runtimes catalog, async pipeline orchestrator, JSON plan export/import, and Fresh Install page (`fresh_model.*`, `fresh_service.*`, `fresh_page.*`).
- `src/apps/`: local app icon cache, WinGet parser & async queue (`app_icons.*`, `winget_parser.*`, `winget_service.*`, `apps_page.*`).
- `src/tweak/`: Windows Registry/power tweak catalog, live state scanner, automatic backup snapshot, JSON profile export/import, and Tweak page with integrated Remove Apps card (`tweak_model.*`, `tweak_service.*`, `tweak_page.*`).
- `src/cleaner/`: Windows cleanup targets & path guards, Disk Space Analyzer folder-size drilldown, safe async scan/dry-run/clean service, and Cleaner page (`cleaner_model.*`, `cleaner_analyzer.*`, `cleaner_service.*`, `cleaner_page.*`).
- `src/disk/`: Physical disk & volume inventory (Internal, External HDD/SSD, External USB, SD/MMC, Virtual), Safe Eject, USB Virus Cleaner & Microsoft Defender scan, Fix & Restore Full Capacity, irreversible Drive Wiper engine (Entire Drive & Free Space), and Disk Tools page (`disk_model.*`, `disk_virus.*`, `disk_service.*`, `disk_page.*`).
- `src/drivers/`: PnP device & Driver Store inventory, WUA updates, backup/restore service, and Drivers page (`drivers_model.*`, `drivers_service.*`, `drivers_page.*`).
- `src/startup/`: Windows Startup apps (Registry Run/RunOnce, StartupApproved, Startup folders, UWP StartupTasks), Scheduled Tasks (Task Scheduler 2.0 COM), Windows Services (SCM), and Running Processes manager (`startup_model.*`, `startup_service.*`, `startup_page.*`).
- `src/ctxmenu/`: Windows right-click Context Menu manager for Shell Verbs (`shell\`), COM & Win11 packaged Shell Extensions (`shellex` / `Shell Extensions\Blocked`), Send To (`shell:sendto`), New submenu (`ShellNew`), and Win11 Classic/Modern menu switcher (`ctxmenu_model.*`, `ctxmenu_service.*`, `ctxmenu_page.*`).
- `src/bloat/`: Appx/Provisioned/WinGet preinstalled app model, curated safety-tier bloat catalog, and async removal service used by Tweak and Fresh Install (`bloat_model.*`, `bloat_service.*`).
- `src/repair/`: Windows Repair & Maintenance catalog (SFC, DISM, Windows Update reset, network stack reset), System Restore Point manager (`SRRemoveRestorePoint`), async job service, and Repair page (`repair_model.*`, `repair_service.*`, `repair_page.*`).
- `src/sysinfo/`: hardware/OS snapshot, PawnIO & thermal sensor readers, live telemetry, report export, and System Info page (`sysinfo_model.*`, `sysinfo_pawnio.*`, `sysinfo_thermal.*`, `sysinfo_service.*`, `sysinfo_page.*`).
- `src/chrome/`: app chrome (`app_chrome.{h,c}`, `settings_dialog.c`, `command_palette.c`, `updater.{h,c}`).
- `src/common/`: shared case-insensitive string helpers, byte formatters, and Windows System Restore Point runner (`winkit_common.{h,c}`).
- `src/log/`: thread-safe, size-capped file logging and Windows crash handlers (`app_log.{h,c}`).
- `src/settings/`: JSON persistence, atomic writes, and keybinding helpers (`settings.{h,c}`).
- `src/platform/`: Windows dark mode (DWM), window positioning, UAC elevation (`app_is_process_elevated`, `app_relaunch_as_admin`), and WinHTTP update checks (`platform.h`, `platform_win32.c`).

## Library reference

- `CMakeLists.txt` pins `Better-C-UI`, `yyjson`, and `PawnIO.Modules` through FetchContent. Preserve the
  pins unless updating a dependency is part of the task.
- Configure the project first to populate `build/_deps/cui-src/`.
- Before using an unfamiliar API, read the pinned checkout's
  `docs/getting-started.md`, relevant `docs/components.md` or
  `docs/components-more.md` entries, and public headers in `include/cui/`.
  Use `examples/` for complete usage patterns. Check actual signatures rather
  than guessing APIs from other UI libraries or newer online documentation.
- Keep app changes in this repository's source files. Files under `build/`,
  including the fetched library, are generated or disposable.

## CUI conventions

- Keep `int main(int argc, char **argv)` and the `cui_app_run` callback setup in `main.c`.
  CUI owns window creation, the event loop, rendering, and cleanup.
- Describe the UI inside `frame()` every frame. Store persistent application
  state outside its automatic local variables, using static state or the
  callback's `user` pointer as needed.
- Include `<cui/cui_app.h>` for the app layer and `<cui/cui.h>` for widgets.
  Use C99 designated options, for example
  `cui_button(ui, "Save", .variant = CUI_BUTTON_PRIMARY)`.
- Handle widget return values for interactions. Give repeated widgets stable,
  unique IDs with `##suffix` labels or balanced `cui_push_id_*`/`cui_pop_id` calls.
- Do not `return`, `break`, or `goto` out of CUI container macro blocks; their
  end calls must run. Use explicit begin/end APIs when early exits are needed.
- Keep the frame callback responsive. The app sleeps when idle; leave
  continuous rendering off unless the feature needs it.
- Retain `cui::cui` linking and `cui_app_target(winkit)` in CMake so Windows
  libraries and GUI executable flags remain correct.

## Build and verify

```powershell
.\run.ps1 -Test
```

Or with CMake directly:

```powershell
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

CTest runs `common_tests`, `log_tests`, `updater_tests`, `actions_tests`, `fresh_tests`, `apps_tests`, `drivers_tests`, `startup_tests`, `ctxmenu_tests`, `sysinfo_tests`, `cleaner_tests`, `disk_tests`, `bloat_tests`, `tweak_tests`, `repair_tests`, `activation_tests`, `window_smoke`, and `run_script_smoke`. The smoke tests need a graphical Windows desktop, save `build\window-smoke.png` and `build\run-smoke.png`, and check startup, rendering, and exit.
For UI changes, also run `.\run.ps1` and exercise the changed interactions, keyboard navigation, resizing, and light/dark themes. Report checks performed and any interaction left untested.
