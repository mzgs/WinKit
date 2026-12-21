cmake_minimum_required(VERSION 3.14)
project(winkit VERSION 0.1.0 LANGUAGES C)

if(NOT WIN32)
    message(FATAL_ERROR "WinKit is a Windows-only application.")
endif()

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(APP_NAME "WinKit" CACHE STRING "App name used for the window and settings folder")
set(APP_DESCRIPTION "A C99 Windows desktop app built with Better-C-UI." CACHE STRING "Short app description for Windows metadata and About")
set(APP_AUTHOR "mzgs" CACHE STRING "Publisher / author name for Windows executable metadata")
set(APP_COPYRIGHT "" CACHE STRING "Optional copyright notice for Windows version info")
set(APP_GITHUB_REPO "mzgs/WinKit" CACHE STRING "GitHub owner/repo for update checks (empty to disable)")

function(app_escape_c out_var value)
    string(REPLACE "\\" "\\\\" value "${value}")
    string(REPLACE "\"" "\\\"" value "${value}")
    set(${out_var} "${value}" PARENT_SCOPE)
endfunction()

function(app_escape_rc out_var value)
    string(REPLACE "\\" "\\\\" value "${value}")
    string(REPLACE "\"" "\"\"" value "${value}")
    set(${out_var} "${value}" PARENT_SCOPE)
endfunction()

include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(cui
    GIT_REPOSITORY https://github.com/mzgs/Better-C-UI.git
    GIT_TAG afff67e5a15b775f87f7a47b8d4eacf754b7ffd9)
FetchContent_Declare(yyjson
    GIT_REPOSITORY https://github.com/ibireme/yyjson.git
    GIT_TAG 6447536015f3d600f3d65323b10976103b337ca7)
FetchContent_Declare(pawnio_modules
    URL https://github.com/namazso/PawnIO.Modules/releases/download/0.2.12/release_0_2_12.zip
    URL_HASH SHA256=09698897CE19B92F1043A2E322CFCF0B1FE823E0B576971B178A65244FB0AF9D)
FetchContent_MakeAvailable(yyjson pawnio_modules)

function(winkit_embed_bin bin_path var_name out_var)
    file(READ "${bin_path}" _hex HEX)
    string(LENGTH "${_hex}" _hex_len)
    math(EXPR _byte_len "${_hex_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _bytes "${_hex}")
    string(REGEX REPLACE "((0x[0-9a-f][0-9a-f],){16})" "    \\1\n" _bytes "${_bytes}")
    set(${out_var}
        "static const unsigned char ${var_name}[${_byte_len}] = {\n${_bytes}\n};\n"
        PARENT_SCOPE)
endfunction()

set(_pawnio_hdr "${CMAKE_CURRENT_BINARY_DIR}/generated/pawnio_modules.h")
if(NOT EXISTS "${_pawnio_hdr}" OR "${pawnio_modules_SOURCE_DIR}/IntelMSR.bin" IS_NEWER_THAN "${_pawnio_hdr}")
    winkit_embed_bin("${pawnio_modules_SOURCE_DIR}/IntelMSR.bin" k_pawnio_intel_msr _pawnio_intel_c)
    winkit_embed_bin("${pawnio_modules_SOURCE_DIR}/AMDFamily17.bin" k_pawnio_amd_fam17 _pawnio_amd_c)
    winkit_embed_bin("${pawnio_modules_SOURCE_DIR}/AppleT2Smc.bin" k_pawnio_apple_t2_smc _pawnio_smc_c)
    file(WRITE "${_pawnio_hdr}"
        "#ifndef WINKIT_PAWNIO_MODULES_H\n"
        "#define WINKIT_PAWNIO_MODULES_H\n\n"
        "/* Signed official modules from namazso/PawnIO.Modules v0.2.12 (LGPL-2.1) */\n"
        "${_pawnio_intel_c}\n"
        "${_pawnio_amd_c}\n"
        "${_pawnio_smc_c}\n"
        "#endif\n")
endif()
if(NOT IS_ABSOLUTE "${CMAKE_INSTALL_LIBDIR}")
    # Work around Better-C-UI passing "/" to file(RELATIVE_PATH) on Windows.
    if(CMAKE_INSTALL_LIBDIR)
        get_filename_component(_cui_libdir "${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_LIBDIR}" ABSOLUTE)
    else()
        get_filename_component(_cui_libdir "${CMAKE_INSTALL_PREFIX}/lib" ABSOLUTE)
    endif()
    set(CMAKE_INSTALL_LIBDIR "${_cui_libdir}")
    FetchContent_MakeAvailable(cui)
    unset(CMAKE_INSTALL_LIBDIR)
else()
    FetchContent_MakeAvailable(cui)
endif()

app_escape_c(APP_C_NAME "${APP_NAME}")
app_escape_c(APP_C_DESCRIPTION "${APP_DESCRIPTION}")
app_escape_c(APP_C_GITHUB_REPO "${APP_GITHUB_REPO}")

configure_file(resources/app_config.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/app_config.h" @ONLY)

add_library(app_common INTERFACE)
target_include_directories(app_common INTERFACE "${CMAKE_CURRENT_BINARY_DIR}/generated")
if(MSVC)
    target_compile_options(app_common INTERFACE /utf-8 /W4)
    target_compile_definitions(app_common INTERFACE _CRT_SECURE_NO_WARNINGS)
else()
    target_compile_options(app_common INTERFACE -Wall -Wextra)
endif()

add_library(app_platform STATIC src/platform/platform_win32.c)
target_include_directories(app_platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/platform")
target_link_libraries(app_platform PRIVATE app_common advapi32 user32 shell32 winhttp)

add_library(winkit_common STATIC
    src/common/winkit_common.c
    src/common/winkit_history.c)
target_include_directories(winkit_common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/common")
target_link_libraries(winkit_common PUBLIC app_platform PRIVATE app_common yyjson bcrypt wintrust crypt32 advapi32)

add_library(app_log STATIC src/log/app_log.c)
target_include_directories(app_log PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/log")
target_link_libraries(app_log PRIVATE app_common)

add_library(app_settings STATIC src/settings/settings.c)
target_include_directories(app_settings PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/settings")
target_link_libraries(app_settings PUBLIC app_log winkit_common cui::cui PRIVATE app_common yyjson uuid shell32 ole32)

add_library(app_chrome STATIC
    src/chrome/app_chrome.c
    src/chrome/settings_dialog.c
    src/chrome/command_palette.c
    src/chrome/updater.c)
target_include_directories(app_chrome PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/chrome")
target_link_libraries(app_chrome PUBLIC app_settings PRIVATE app_common)

add_library(app_apps STATIC
    src/apps/winget_parser.c
    src/apps/apps_popular.c
    src/apps/app_icons.c
    src/apps/apps_leftovers.c
    src/apps/winget_service.c
    src/apps/apps_page.c)
target_include_directories(app_apps PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/apps")
target_link_libraries(app_apps PUBLIC app_chrome PRIVATE app_common yyjson windowscodecs shell32 advapi32 ole32 uuid winhttp)

add_library(app_drivers STATIC
    src/drivers/drivers_model.c
    src/drivers/drivers_service.c
    src/drivers/drivers_page.c)
target_include_directories(app_drivers PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/drivers")
target_link_libraries(app_drivers PUBLIC app_chrome PRIVATE app_common setupapi cfgmgr32 advapi32 ole32 oleaut32 shell32 uuid)

add_library(app_startup STATIC
    src/startup/startup_model.c
    src/startup/startup_service.c
    src/startup/startup_page.c)
target_include_directories(app_startup PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/startup")
target_link_libraries(app_startup PUBLIC app_chrome PRIVATE app_common yyjson advapi32 shell32 ole32 oleaut32 uuid taskschd version psapi)

add_library(app_ctxmenu STATIC
    src/ctxmenu/ctxmenu_model.c
    src/ctxmenu/ctxmenu_service.c
    src/ctxmenu/ctxmenu_page.c)
target_include_directories(app_ctxmenu PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/ctxmenu")
target_link_libraries(app_ctxmenu PUBLIC app_chrome PRIVATE app_common yyjson advapi32 shell32 shlwapi ole32 uuid version)

add_library(app_sysinfo STATIC
    src/sysinfo/sysinfo_model.c
    src/sysinfo/sysinfo_pawnio.c
    src/sysinfo/sysinfo_thermal.c
    src/sysinfo/sysinfo_service.c
    src/sysinfo/sysinfo_page.c)
target_include_directories(app_sysinfo PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/sysinfo")
target_link_libraries(app_sysinfo PUBLIC app_chrome PRIVATE app_common yyjson setupapi advapi32 powrprof iphlpapi ws2_32 netapi32 user32 ole32 oleaut32 wbemuuid shell32)

add_library(app_cleaner STATIC
    src/cleaner/cleaner_model.c
    src/cleaner/cleaner_analyzer.c
    src/cleaner/cleaner_dupes.c
    src/cleaner/cleaner_leftovers.c
    src/cleaner/cleaner_service.c
    src/cleaner/cleaner_page.c)
target_include_directories(app_cleaner PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/cleaner")
target_link_libraries(app_cleaner PUBLIC app_chrome PRIVATE app_common shell32 advapi32)

add_library(app_disk STATIC
    src/disk/disk_model.c
    src/disk/disk_virus.c
    src/disk/disk_smart.c
    src/disk/disk_bench.c
    src/disk/disk_service.c
    src/disk/disk_page.c)
target_include_directories(app_disk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/disk")
target_link_libraries(app_disk PUBLIC app_chrome PRIVATE app_common setupapi cfgmgr32 bcrypt advapi32 ole32 uuid shell32)

add_library(app_bloat STATIC
    src/bloat/bloat_model.c
    src/bloat/bloat_service.c)
target_include_directories(app_bloat PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/bloat")
target_link_libraries(app_bloat PUBLIC winkit_common app_log PRIVATE app_common yyjson advapi32 ole32 runtimeobject)

add_library(app_tweak STATIC
    src/tweak/tweak_model.c
    src/tweak/tweak_service.c
    src/tweak/tweak_page.c)
target_include_directories(app_tweak PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/tweak")
target_link_libraries(app_tweak PUBLIC app_bloat app_chrome PRIVATE app_common yyjson advapi32 shell32 user32 ole32 oleaut32 uuid powrprof taskschd)

add_library(app_repair STATIC
    src/repair/repair_model.c
    src/repair/repair_service.c
    src/repair/repair_page.c)
target_include_directories(app_repair PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/repair")
target_link_libraries(app_repair PUBLIC app_chrome PRIVATE app_common yyjson advapi32 shell32)

add_library(app_activation STATIC
    src/activation/activation_model.c
    src/activation/activation_service.c
    src/activation/activation_page.c)
target_include_directories(app_activation PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/activation")
target_link_libraries(app_activation PUBLIC app_chrome PRIVATE app_common shell32)

add_library(app_fresh STATIC
    src/fresh/fresh_model.c
    src/fresh/fresh_service.c
    src/fresh/fresh_page.c)
target_include_directories(app_fresh PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/fresh")
target_link_libraries(app_fresh PUBLIC app_apps app_tweak app_bloat app_chrome PRIVATE app_common yyjson shell32)

add_library(app_network STATIC
    src/network/network_model.c
    src/network/network_service.c
    src/network/network_page.c)
target_include_directories(app_network PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/network")
target_link_libraries(app_network PUBLIC app_chrome PRIVATE app_common yyjson iphlpapi ws2_32 ole32 oleaut32 uuid shell32 advapi32)

add_library(app_env STATIC
    src/env/env_model.c
    src/env/env_service.c
    src/env/env_page.c)
target_include_directories(app_env PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/env")
target_link_libraries(app_env PUBLIC app_chrome PRIVATE app_common yyjson advapi32 user32 shell32)

add_library(app_filetools STATIC
    src/filetools/filetools_model.c
    src/filetools/filetools_service.c
    src/filetools/filetools_page.c)
target_include_directories(app_filetools PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/filetools")
target_link_libraries(app_filetools PUBLIC app_chrome PRIVATE app_common rstrtmgr shell32 advapi32)

add_library(app_power STATIC
    src/power/power_model.c
    src/power/power_service.c
    src/power/power_page.c)
target_include_directories(app_power PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/power")
target_link_libraries(app_power PUBLIC app_chrome PRIVATE app_common yyjson powrprof setupapi advapi32)

add_library(app_diag STATIC
    src/diag/diag_model.c
    src/diag/diag_service.c
    src/diag/diag_page.c)
target_include_directories(app_diag PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src/diag")
target_link_libraries(app_diag PUBLIC app_chrome PRIVATE app_common yyjson wevtapi shell32 advapi32)

add_executable(winkit main.c)
target_link_libraries(winkit PRIVATE app_fresh app_apps app_tweak app_cleaner app_disk app_drivers app_startup app_ctxmenu app_repair app_activation app_sysinfo app_network app_env app_filetools app_power app_diag app_chrome app_common)
cui_app_target(winkit)
install(TARGETS winkit
    RUNTIME DESTINATION . COMPONENT app)

set(APP_VER_MAJOR "${PROJECT_VERSION_MAJOR}")
set(APP_VER_MINOR "${PROJECT_VERSION_MINOR}")
set(APP_VER_PATCH "${PROJECT_VERSION_PATCH}")
set(APP_VER_TWEAK "${PROJECT_VERSION_TWEAK}")
if("${APP_VER_MAJOR}" STREQUAL "")
    set(APP_VER_MAJOR 0)
endif()
if("${APP_VER_MINOR}" STREQUAL "")
    set(APP_VER_MINOR 0)
endif()
if("${APP_VER_PATCH}" STREQUAL "")
    set(APP_VER_PATCH 0)
endif()
if("${APP_VER_TWEAK}" STREQUAL "")
    set(APP_VER_TWEAK 0)
endif()
get_target_property(APP_WIN32_OUTPUT_NAME winkit OUTPUT_NAME)
if(NOT APP_WIN32_OUTPUT_NAME)
    set(APP_WIN32_OUTPUT_NAME "winkit")
endif()
app_escape_rc(APP_RC_NAME "${APP_NAME}")
app_escape_rc(APP_RC_DESCRIPTION "${APP_DESCRIPTION}")
app_escape_rc(APP_RC_AUTHOR "${APP_AUTHOR}")
app_escape_rc(APP_RC_COPYRIGHT "${APP_COPYRIGHT}")
app_escape_rc(APP_RC_TARGET "${APP_WIN32_OUTPUT_NAME}")
set(APP_WIN32_ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.ico")
app_escape_rc(APP_RC_ICON_PATH "${APP_WIN32_ICON}")
configure_file(resources/app.rc.in "${CMAKE_CURRENT_BINARY_DIR}/app.rc" @ONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/app.rc" PROPERTIES
    OBJECT_DEPENDS "${APP_WIN32_ICON}")
target_sources(winkit PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/app.rc")

add_custom_target(run COMMAND $<TARGET_FILE:winkit> DEPENDS winkit
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" USES_TERMINAL VERBATIM)

include(CTest)
if(BUILD_TESTING)
    add_executable(common_tests tests/common_tests.c)
    target_link_libraries(common_tests PRIVATE winkit_common app_common)
    add_test(NAME common_tests COMMAND common_tests)

    add_executable(log_tests tests/log_tests.c)
    target_link_libraries(log_tests PRIVATE app_log app_common)
    add_test(NAME log_tests COMMAND log_tests)

    add_executable(updater_tests tests/updater_tests.c)
    target_link_libraries(updater_tests PRIVATE app_chrome app_common)
    add_test(NAME updater_tests COMMAND updater_tests)

    add_executable(actions_tests tests/actions_tests.c)
    target_link_libraries(actions_tests PRIVATE app_chrome app_common)
    add_test(NAME actions_tests COMMAND actions_tests)

    add_executable(apps_tests tests/apps_tests.c)
    target_link_libraries(apps_tests PRIVATE app_apps app_common)
    add_test(NAME apps_tests COMMAND apps_tests)

    add_executable(drivers_tests tests/drivers_tests.c)
    target_link_libraries(drivers_tests PRIVATE app_drivers app_common)
    add_test(NAME drivers_tests COMMAND drivers_tests)

    add_executable(startup_tests tests/startup_tests.c)
    target_link_libraries(startup_tests PRIVATE app_startup app_common yyjson)
    add_test(NAME startup_tests COMMAND startup_tests)

    add_executable(ctxmenu_tests tests/ctxmenu_tests.c)
    target_link_libraries(ctxmenu_tests PRIVATE app_ctxmenu app_common yyjson)
    add_test(NAME ctxmenu_tests COMMAND ctxmenu_tests)

    add_executable(sysinfo_tests tests/sysinfo_tests.c)
    target_link_libraries(sysinfo_tests PRIVATE app_sysinfo app_common)
    add_test(NAME sysinfo_tests COMMAND sysinfo_tests)

    add_executable(cleaner_tests tests/cleaner_tests.c)
    target_link_libraries(cleaner_tests PRIVATE app_cleaner app_common)
    add_test(NAME cleaner_tests COMMAND cleaner_tests)

    add_executable(disk_tests tests/disk_tests.c)
    target_link_libraries(disk_tests PRIVATE app_disk app_common)
    add_test(NAME disk_tests COMMAND disk_tests)

    add_executable(bloat_tests tests/bloat_tests.c)
    target_link_libraries(bloat_tests PRIVATE app_bloat app_common)
    add_test(NAME bloat_tests COMMAND bloat_tests)

    add_executable(tweak_tests tests/tweak_tests.c)
    target_link_libraries(tweak_tests PRIVATE app_tweak app_common)
    add_test(NAME tweak_tests COMMAND tweak_tests)

    add_executable(repair_tests tests/repair_tests.c)
    target_link_libraries(repair_tests PRIVATE app_repair app_common)
    add_test(NAME repair_tests COMMAND repair_tests)

    add_executable(activation_tests tests/activation_tests.c)
    target_link_libraries(activation_tests PRIVATE app_activation app_common)
    add_test(NAME activation_tests COMMAND activation_tests)

    add_executable(fresh_tests tests/fresh_tests.c)
    target_link_libraries(fresh_tests PRIVATE app_fresh app_common)
    add_test(NAME fresh_tests COMMAND fresh_tests)

    add_executable(network_tests tests/network_tests.c)
    target_link_libraries(network_tests PRIVATE app_network app_common yyjson)
    add_test(NAME network_tests COMMAND network_tests)

    add_executable(env_tests tests/env_tests.c)
    target_link_libraries(env_tests PRIVATE app_env app_common)
    add_test(NAME env_tests COMMAND env_tests)

    add_executable(filetools_tests tests/filetools_tests.c)
    target_link_libraries(filetools_tests PRIVATE app_filetools app_common)
    add_test(NAME filetools_tests COMMAND filetools_tests)

    add_executable(power_tests tests/power_tests.c)
    target_link_libraries(power_tests PRIVATE app_power app_common yyjson)
    add_test(NAME power_tests COMMAND power_tests)

    add_executable(diag_tests tests/diag_tests.c)
    target_link_libraries(diag_tests PRIVATE app_diag app_common yyjson)
    add_test(NAME diag_tests COMMAND diag_tests)

    add_test(NAME window_smoke COMMAND ${CMAKE_COMMAND} -E env
        "CUI_SCREENSHOT=${CMAKE_CURRENT_BINARY_DIR}/window-smoke.png"
        CUI_SCREENSHOT_FRAMES=1
        $<TARGET_FILE:winkit>
        --settings "${CMAKE_CURRENT_BINARY_DIR}/smoke-test/window-settings.json")
    set_tests_properties(window_smoke PROPERTIES
        TIMEOUT 15 PASS_REGULAR_EXPRESSION "cui: saved")

    find_program(POWERSHELL_EXE NAMES pwsh powershell)
    if(POWERSHELL_EXE)
        add_test(NAME run_script_smoke COMMAND ${CMAKE_COMMAND} -E env
            "BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            "BUILD_CONFIG=$<CONFIG>"
            "APP_SETTINGS_PATH=${CMAKE_CURRENT_BINARY_DIR}/smoke-test/run-settings.json"
            "CUI_SCREENSHOT=${CMAKE_CURRENT_BINARY_DIR}/run-smoke.png"
            CUI_SCREENSHOT_FRAMES=1
            "${POWERSHELL_EXE}" -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_CURRENT_SOURCE_DIR}/run.ps1")
        set_tests_properties(run_script_smoke PROPERTIES
            TIMEOUT 120 PASS_REGULAR_EXPRESSION "cui: saved" RUN_SERIAL TRUE)
    endif()
endif()
