#include "app_icons.h"
#include "apps_leftovers.h"
#include "apps_page.h"
#include "apps_popular.h"
#include "winget_parser.h"
#include "winget_service.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static void test_parse_winget_list(void) {
    const char *sample =
        "   - \r   \\ \r\x1b[0mName                                            Id                                              Version        Available  Source\r\n"
        "----------------------------------------------------------------------------------------------------------------------------\r\n"
        "7-Zip 26.04 (x64 edition)                       7zip.7zip                                       26.04.00.0     26.06      winget\r\n"
        "Intel\xc2\xae Graphics Command Center                  MSIX\\AppUp.IntelGraphicsExperience_1.100_x64    1.100.5688.0                    \r\n"
        "Windows Uninstaller 1.7                         ARP\\Machine\\X64\\Windows Uninstaller_is1         1.7                             \r\n"
        "Brave                                           XP8C9QZMS2PC1T                                  159.1.101.66              msstore\r\n";

    winget_package_list list;
    winget_package_list_init(&list);
    CHECK(winget_parse_table_output(sample, WINGET_PARSE_LIST, &list));
    CHECK(list.count == 4);
    if (list.count == 4) {
        CHECK(strcmp(list.items[0].name, "7-Zip 26.04 (x64 edition)") == 0);
        CHECK(strcmp(list.items[0].id, "7zip.7zip") == 0);
        CHECK(strcmp(list.items[0].version, "26.04.00.0") == 0);
        CHECK(strcmp(list.items[0].available, "26.06") == 0);
        CHECK(strcmp(list.items[0].source, "winget") == 0);

        CHECK(strcmp(list.items[1].name, "Intel\xc2\xae Graphics Command Center") == 0);
        CHECK(strcmp(list.items[1].id, "MSIX\\AppUp.IntelGraphicsExperience_1.100_x64") == 0);
        CHECK(strcmp(list.items[1].version, "1.100.5688.0") == 0);
        CHECK(list.items[1].available[0] == '\0');
        CHECK(list.items[1].source[0] == '\0');

        CHECK(strcmp(list.items[2].name, "Windows Uninstaller 1.7") == 0);
        CHECK(strcmp(list.items[2].id, "ARP\\Machine\\X64\\Windows Uninstaller_is1") == 0);
        CHECK(strcmp(list.items[2].version, "1.7") == 0);
        CHECK(list.items[2].source[0] == '\0');

        CHECK(strcmp(list.items[3].name, "Brave") == 0);
        CHECK(strcmp(list.items[3].id, "XP8C9QZMS2PC1T") == 0);
        CHECK(strcmp(list.items[3].version, "159.1.101.66") == 0);
        CHECK(strcmp(list.items[3].source, "msstore") == 0);
    }
    winget_package_list_free(&list);
}

static void test_parse_winget_upgrade(void) {
    const char *sample =
        "Name                         Id                         Version   Available  Source\r\n"
        "-----------------------------------------------------------------------------------\r\n"
        "Git                          Git.Git                    2.55.0.5  2.56.1.2   winget\r\n"
        "Notepad++ (x64)              Notepad++.Notepad++        8.9.8.1   8.9.9.1    winget\r\n"
        "2 upgrades available.\r\n"
        "\r\n"
        "The following packages have an upgrade available, but require explicit targeting for upgrade:\r\n"
        "Name           Id                   Version Available  Source\r\n"
        "-------------------------------------------------------------\r\n"
        "Android Studio Google.AndroidStudio 2026.2  2026.2.3.6 winget\r\n";

    winget_package_list list;
    winget_package_list_init(&list);
    CHECK(winget_parse_table_output(sample, WINGET_PARSE_UPGRADE, &list));
    CHECK(list.count == 3);
    if (list.count == 3) {
        CHECK(strcmp(list.items[0].id, "Git.Git") == 0);
        CHECK(strcmp(list.items[0].available, "2.56.1.2") == 0);
        CHECK(!list.items[0].explicit_target);

        CHECK(strcmp(list.items[1].id, "Notepad++.Notepad++") == 0);
        CHECK(!list.items[1].explicit_target);

        CHECK(strcmp(list.items[2].name, "Android Studio") == 0);
        CHECK(strcmp(list.items[2].id, "Google.AndroidStudio") == 0);
        CHECK(strcmp(list.items[2].version, "2026.2") == 0);
        CHECK(strcmp(list.items[2].available, "2026.2.3.6") == 0);
        CHECK(strcmp(list.items[2].source, "winget") == 0);
        CHECK(list.items[2].explicit_target);
    }
    winget_package_list_free(&list);

    /* Non-English localized headers should still parse cleanly via positional fallback. */
    const char *localized =
        "Ad              Kimlik         S\xc3\xbcr\xc3\xbcm     Kullan\xc4\xb1labilir  Kaynak\r\n"
        "-------------------------------------------------------------------\r\n"
        "7-Zip           7zip.7zip      26.04     26.06           winget\r\n";
    winget_package_list_init(&list);
    CHECK(winget_parse_table_output(localized, WINGET_PARSE_UPGRADE, &list));
    CHECK(list.count == 1);
    if (list.count == 1) {
        CHECK(strcmp(list.items[0].name, "7-Zip") == 0);
        CHECK(strcmp(list.items[0].id, "7zip.7zip") == 0);
        CHECK(strcmp(list.items[0].version, "26.04") == 0);
        CHECK(strcmp(list.items[0].available, "26.06") == 0);
        CHECK(strcmp(list.items[0].source, "winget") == 0);
    }
    winget_package_list_free(&list);
}

static void test_parse_winget_search(void) {
    const char *sample =
        "Name                    Id                   Version Match            Source\r\n"
        "----------------------------------------------------------------------------\r\n"
        "Mozilla Firefox (en-US) Mozilla.Firefox      162.0   Moniker: firefox winget\r\n"
        "7zip. Zip11 App         9MTNM25FSDRS         Unknown                  msstore\r\n"
        "<additional entries truncated due to result limit>\r\n";

    winget_package_list list;
    winget_package_list_init(&list);
    CHECK(winget_parse_table_output(sample, WINGET_PARSE_SEARCH, &list));
    CHECK(list.count == 2);
    CHECK(list.truncated);
    if (list.count == 2) {
        CHECK(strcmp(list.items[0].name, "Mozilla Firefox (en-US)") == 0);
        CHECK(strcmp(list.items[0].id, "Mozilla.Firefox") == 0);
        CHECK(strcmp(list.items[0].version, "162.0") == 0);
        CHECK(strcmp(list.items[0].match, "Moniker: firefox") == 0);
        CHECK(strcmp(list.items[0].source, "winget") == 0);

        CHECK(strcmp(list.items[1].id, "9MTNM25FSDRS") == 0);
        CHECK(strcmp(list.items[1].version, "Unknown") == 0);
        CHECK(strcmp(list.items[1].source, "msstore") == 0);
    }
    winget_package_list_free(&list);

    /* 4-column search without Match column */
    const char *no_match =
        "Name          Id             Version Source\r\n"
        "-------------------------------------------\r\n"
        "NanaZip       M2Team.NanaZip 7.0.1   winget\r\n";
    winget_package_list_init(&list);
    CHECK(winget_parse_table_output(no_match, WINGET_PARSE_SEARCH, &list));
    CHECK(list.count == 1);
    CHECK(!list.truncated);
    if (list.count == 1) {
        CHECK(strcmp(list.items[0].id, "M2Team.NanaZip") == 0);
        CHECK(strcmp(list.items[0].source, "winget") == 0);
    }
    winget_package_list_free(&list);

    /* Empty search output */
    winget_package_list_init(&list);
    CHECK(winget_parse_table_output("No package found matching input criteria.\r\n",
                                    WINGET_PARSE_SEARCH, &list));
    CHECK(list.count == 0);
    winget_package_list_free(&list);
}

static void test_version_and_cmdlines(void) {
    char ver[64];
    CHECK(winget_parse_version_output("\xef\xbb\xbfv1.30.320\r\n", ver, sizeof ver));
    CHECK(strcmp(ver, "v1.30.320") == 0);
    CHECK(winget_parse_version_output("  -\r1.9.25180-preview\n", ver, sizeof ver));
    CHECK(strcmp(ver, "1.9.25180-preview") == 0);
    CHECK(!winget_parse_version_output("no version here\n", ver, sizeof ver));

    CHECK(winget_is_valid_package_id("7zip.7zip"));
    CHECK(winget_is_valid_package_id("Notepad++.Notepad++"));
    CHECK(winget_is_valid_package_id("ARP\\Machine\\X64\\Windows Uninstaller_is1"));
    CHECK(!winget_is_valid_package_id(NULL));
    CHECK(!winget_is_valid_package_id(""));
    CHECK(!winget_is_valid_package_id("--force"));
    CHECK(!winget_is_valid_package_id("bad\nid"));

    CHECK(winget_is_valid_source("winget"));
    CHECK(winget_is_valid_source("msstore"));
    CHECK(!winget_is_valid_source(""));
    CHECK(!winget_is_valid_source("-bad"));
    CHECK(!winget_is_valid_source("bad source"));

    char arg[128];
    CHECK(winget_format_win32_arg("7zip.7zip", arg, sizeof arg));
    CHECK(strcmp(arg, "7zip.7zip") == 0);
    CHECK(winget_format_win32_arg("hello world", arg, sizeof arg));
    CHECK(strcmp(arg, "\"hello world\"") == 0);
    CHECK(winget_format_win32_arg("a \"b\" c\\", arg, sizeof arg));
    CHECK(strcmp(arg, "\"a \\\"b\\\" c\\\\\"") == 0);

    char cmd[512];
    CHECK(winget_build_install_cmdline("7zip.7zip", "winget", true, cmd, sizeof cmd));
    CHECK(strstr(cmd, "winget.exe install --id 7zip.7zip --exact --source winget --silent") != NULL);
    CHECK(strstr(cmd, "--accept-package-agreements") != NULL);
    CHECK(strstr(cmd, "--accept-source-agreements") != NULL);

    CHECK(winget_build_uninstall_cmdline("ARP\\Machine\\X64\\My App", "", false, cmd, sizeof cmd));
    CHECK(strstr(cmd, "\"ARP\\Machine\\X64\\My App\"") != NULL);
    CHECK(strstr(cmd, "--source") == NULL);
    CHECK(strstr(cmd, "--silent") == NULL);

    CHECK(winget_build_search_cmdline("visual studio", "winget", 50, cmd, sizeof cmd));
    CHECK(strstr(cmd, "--query \"visual studio\"") != NULL);
    CHECK(strstr(cmd, "--source winget") != NULL);
    CHECK(strstr(cmd, "--count 50") != NULL);
    CHECK(!winget_build_search_cmdline("", NULL, 50, cmd, sizeof cmd));
    CHECK(!winget_build_install_cmdline("--evil", NULL, true, cmd, sizeof cmd));

    CHECK(winget_build_upgrade_list_source_cmdline(NULL, cmd, sizeof cmd));
    CHECK(strstr(cmd, "winget.exe upgrade --accept-source-agreements") != NULL);
    CHECK(strstr(cmd, "--source") == NULL);
    CHECK(winget_build_upgrade_list_source_cmdline("winget", cmd, sizeof cmd));
    CHECK(strstr(cmd, "winget.exe upgrade --source winget --accept-source-agreements") != NULL);
    CHECK(!winget_build_upgrade_list_source_cmdline("--evil", cmd, sizeof cmd));
}

static void on_test_winget_wakeup(void *user) {
    int *count = (int *)user;
    if (count) (*count)++;
}

static void test_inventory_cache_roundtrip_and_load(void) {
    winget_package_list inst, upd;
    winget_package_list_init(&inst);
    winget_package_list_init(&upd);

    winget_package a = {
        .name = "7-Zip 26.04",
        .id = "7zip.7zip",
        .version = "26.04",
        .available = "26.06",
        .source = "winget",
        .is_pinned = true,
    };
    winget_package b = {
        .name = "Android Studio",
        .id = "Google.AndroidStudio",
        .version = "2026.2",
        .available = "2026.2.3.7",
        .source = "winget",
        .explicit_target = true,
    };
    winget_package c = {
        .name = "Local Tool",
        .id = "ARP\\Machine\\X64\\LocalTool",
        .version = "1.0",
    };
    CHECK(winget_package_list_push(&inst, &a));
    CHECK(winget_package_list_push(&inst, &b));
    CHECK(winget_package_list_push(&inst, &c));
    CHECK(winget_package_list_push(&upd, &a));
    CHECK(winget_package_list_push(&upd, &b));

    char *json = winget_inventory_cache_to_json(&inst, &upd, "v1.30.320", 1797720000ULL);
    CHECK(json != NULL);
    CHECK(strstr(json, "\"schema\":1") != NULL);

    winget_package_list inst2, upd2;
    winget_package_list_init(&inst2);
    winget_package_list_init(&upd2);
    char ver[64] = "";
    uint64_t saved_at = 0;

    CHECK(winget_inventory_cache_from_json(json, &inst2, &upd2, ver, sizeof ver, &saved_at));
    CHECK(strcmp(ver, "v1.30.320") == 0);
    CHECK(saved_at == 1797720000ULL);
    CHECK(inst2.count == 3);
    CHECK(upd2.count == 2);
    if (inst2.count == 3 && upd2.count == 2) {
        CHECK(strcmp(inst2.items[0].id, "7zip.7zip") == 0);
        CHECK(strcmp(inst2.items[0].available, "26.06") == 0);
        CHECK(inst2.items[0].is_pinned);
        CHECK(!inst2.items[1].is_pinned);
        CHECK(strcmp(inst2.items[2].id, "ARP\\Machine\\X64\\LocalTool") == 0);
        CHECK(inst2.items[2].source[0] == '\0');
        CHECK(!upd2.items[0].explicit_target);
        CHECK(upd2.items[0].is_pinned);
        CHECK(upd2.items[1].explicit_target);
    }

    /* Invalid JSON or wrong schema must fail cleanly without clobbering lists. */
    CHECK(!winget_inventory_cache_from_json("", &inst2, &upd2, ver, sizeof ver, &saved_at));
    CHECK(!winget_inventory_cache_from_json("{\"schema\":99,\"installed\":[]}", &inst2, &upd2, ver, sizeof ver, &saved_at));
    CHECK(!winget_inventory_cache_from_json("{\"schema\":1}", &inst2, &upd2, ver, sizeof ver, &saved_at));
    CHECK(inst2.count == 3);
    CHECK(upd2.count == 2);

    /* File-backed winget_service_load_cache + wakeup callback test in %TEMP%. */
    char temp_dir[MAX_PATH] = "";
    DWORD tn = GetTempPathA(MAX_PATH, temp_dir);
    CHECK(tn > 0 && tn < MAX_PATH);
    if (tn > 0 && tn < MAX_PATH) {
        char cache_file[MAX_PATH];
        snprintf(cache_file, sizeof cache_file, "%swinkit_test_apps_cache_%lu.json",
                 temp_dir, (unsigned long)GetCurrentProcessId());
        FILE *f = fopen(cache_file, "wb");
        CHECK(f != NULL);
        if (f) {
            fwrite(json, 1, strlen(json), f);
            fclose(f);

            winget_service *svc = winget_service_create();
            CHECK(svc != NULL);
            int wake_hits = 0;
            winget_service_set_wakeup(svc, on_test_winget_wakeup, &wake_hits);
            winget_service_set_cache_path(svc, cache_file);
            CHECK(winget_service_load_cache(svc));
            CHECK(wake_hits >= 1);

            winget_service_status st;
            winget_service_get_status(svc, &st);
            CHECK(st.inventory_loaded);
            CHECK(st.inventory_from_cache);
            CHECK(!st.inventory_preliminary);
            CHECK(st.installed_count == 3);
            CHECK(st.updates_count == 2);
            CHECK(strcmp(st.winget_version, "v1.30.320") == 0);

            winget_service_destroy(svc);
            DeleteFileA(cache_file);
        }
    }

    free(json);
    winget_package_list_free(&inst);
    winget_package_list_free(&upd);
    winget_package_list_free(&inst2);
    winget_package_list_free(&upd2);
}

static void test_service_and_page_ui_smoke(void) {
    winget_service *svc = winget_service_create();
    CHECK(svc != NULL);
    CHECK(!winget_service_is_busy(svc));
    winget_service_status st;
    winget_service_get_status(svc, &st);
    CHECK(st.availability == WINGET_AVAIL_UNKNOWN);
    CHECK(st.job_count == 0);
    /* Invalid IDs rejected cleanly */
    CHECK(!winget_service_enqueue(svc, WINGET_JOB_INSTALL, "--bad", "Bad", NULL, true, NULL));
    winget_service_destroy(svc);

    /* Render Apps page across all 3 tabs, narrow/wide, light/dark, and active task progress bar. */
    apps_page_state page;
    apps_page_init(&page, true);
    CHECK(page.popular_category == -1);

    /* Seed mock packages so grids and badges render non-empty rows too. */
    winget_package p1 = {
        .name = "7-Zip 26.04",
        .id = "7zip.7zip",
        .version = "26.04",
        .available = "26.06",
        .source = "winget",
    };
    winget_package p2 = {
        .name = "Android Studio",
        .id = "Google.AndroidStudio",
        .version = "2026.2",
        .available = "2026.2.3.6",
        .source = "winget",
        .explicit_target = true,
    };
    winget_package p3 = {
        .name = "Brave Browser",
        .id = "XP8C9QZMS2PC1T",
        .version = "Unknown",
        .source = "msstore",
    };
    winget_package p4 = {
        .name = "Mozilla Firefox",
        .id = "Mozilla.Firefox",
        .version = "162.0",
        .source = "winget",
    };
    CHECK(winget_package_list_push(&page.installed, &p1));
    CHECK(winget_package_list_push(&page.installed, &p2));
    CHECK(winget_package_list_push(&page.installed, &p4));
    CHECK(winget_package_list_push(&page.updates, &p1));
    CHECK(winget_package_list_push(&page.updates, &p2));
    CHECK(winget_package_list_push(&page.search_results, &p1));
    CHECK(winget_package_list_push(&page.search_results, &p3));
    page.status.inventory_loaded = true;
    page.status.availability = WINGET_AVAIL_READY;

    const char *badge = apps_page_sidebar_badge(&page);
    CHECK(badge != NULL && strcmp(badge, "2") == 0);

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    const float widths[2] = { 1024.0f, 520.0f };
    const cui_theme_mode themes[2] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
    for (int t = 0; t < 2; ++t) {
        cui_set_theme(ui, themes[t]);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], 700.0f, 1.0f);

            /* Exercise Discover landing page (with 50 popular apps) both unfiltered & category-filtered */
            page.status.search_completed = false;
            page.active_tab = APPS_TAB_DISCOVER;
            page.popular_category = -1;
            cui_begin_frame(ui, 1.0f / 60.0f);
            apps_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            page.popular_category = APPS_POPULAR_CAT_BROWSERS;
            cui_begin_frame(ui, 1.0f / 60.0f);
            apps_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            /* Exercise all 3 tabs including Discover search results view */
            page.popular_category = -1;
            page.status.search_completed = true;
            for (int tab = 0; tab < APPS_TAB_COUNT; ++tab) {
                page.active_tab = tab;
                cui_begin_frame(ui, 1.0f / 60.0f);
                apps_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                cui_end_frame(ui);
            }

            /* Exercise cached filter/sort invalidation on Installed & Updates */
            page.active_tab = APPS_TAB_INSTALLED;
            snprintf(page.installed_filter, sizeof page.installed_filter, "7-zip");
            page.installed_source_filter = 1;
            page.installed_sort.column = 1;
            page.installed_sort.descending = true;
            cui_begin_frame(ui, 1.0f / 60.0f);
            apps_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);
            CHECK(page.inst_view_valid && page.inst_view_count == 1);
            page.installed_filter[0] = '\0';
            page.installed_source_filter = 0;
            page.installed_sort.column = 0;
            page.installed_sort.descending = false;

            /* Exercise compact active progress/cancel bar (single & multi-job) */
            winget_service *saved_svc = page.service;
            page.service = NULL;
            page.status.inventory_loaded = true;
            page.status.availability = WINGET_AVAIL_READY;
            page.status.queue_running = true;
            page.status.queued_count = 0;
            page.job_count = 1;
            memset(page.jobs, 0, sizeof page.jobs[0] * 2);
            page.jobs[0].job_id = 1;
            page.jobs[0].kind = WINGET_JOB_INSTALL;
            page.jobs[0].status = WINGET_JOB_RUNNING;
            snprintf(page.jobs[0].pkg_id, sizeof page.jobs[0].pkg_id, "7zip.7zip");
            snprintf(page.jobs[0].name, sizeof page.jobs[0].name, "7-Zip 26.04");
            cui_begin_frame(ui, 1.0f / 60.0f);
            apps_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            page.status.queued_count = 1;
            page.job_count = 2;
            page.jobs[0].kind = WINGET_JOB_UPGRADE;
            page.jobs[1].job_id = 2;
            page.jobs[1].kind = WINGET_JOB_INSTALL;
            page.jobs[1].status = WINGET_JOB_QUEUED;
            snprintf(page.jobs[1].pkg_id, sizeof page.jobs[1].pkg_id, "Google.AndroidStudio");
            snprintf(page.jobs[1].name, sizeof page.jobs[1].name, "Android Studio");
            page.active_tab = APPS_TAB_UPDATES;
            cui_begin_frame(ui, 1.0f / 60.0f);
            apps_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            page.status.queue_running = false;
            page.status.queued_count = 0;
            page.job_count = 0;
            page.service = saved_svc;

            /* Exercise pinned badge, Hide pinned toggle, Leftover banner/sheet & Import dialog */
            page.installed.items[0].is_pinned = true;
            page.updates.items[0].is_pinned = true;
            page.updates_hide_pinned = true;
            page.active_tab = APPS_TAB_UPDATES;
            cui_begin_frame(ui, 1.0f / 60.0f);
            apps_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);
            CHECK(page.upd_view_valid && page.upd_view_count == 1);

            page.show_leftover_banner = true;
            snprintf(page.last_uninstalled_name, sizeof page.last_uninstalled_name, "Mozilla Firefox");
            snprintf(page.last_uninstalled_id, sizeof page.last_uninstalled_id, "Mozilla.Firefox");
            page.leftover_sheet_open = true;
            apps_leftover_list_clear(&page.leftover_items);
            apps_leftover_item lo1;
            memset(&lo1, 0, sizeof lo1);
            lo1.kind = APPS_LEFTOVER_FOLDER;
            snprintf(lo1.path, sizeof lo1.path, "C:\\Users\\test\\AppData\\Roaming\\Mozilla\\Firefox");
            snprintf(lo1.location, sizeof lo1.location, "%%APPDATA%%");
            lo1.size_bytes = 4096;
            lo1.selected = true;
            apps_leftover_list_push(&page.leftover_items, &lo1);
            apps_leftover_item lo2;
            memset(&lo2, 0, sizeof lo2);
            lo2.kind = APPS_LEFTOVER_REGKEY;
            lo2.reg_hive = APPS_LEFTOVER_HIVE_HKCU;
            snprintf(lo2.path, sizeof lo2.path, "HKCU\\Software\\Mozilla\\Firefox");
            snprintf(lo2.reg_subkey, sizeof lo2.reg_subkey, "Software\\Mozilla\\Firefox");
            snprintf(lo2.location, sizeof lo2.location, "HKCU\\Software");
            lo2.selected = true;
            apps_leftover_list_push(&page.leftover_items, &lo2);
            cui_begin_frame(ui, 1.0f / 60.0f);
            apps_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            page.leftover_sheet_open = false;
            page.import_dialog_open = true;
            winget_package_list_clear(&page.import_candidates);
            winget_package imp_pkg = { .name = "Obsidian", .id = "Obsidian.Obsidian", .source = "winget" };
            winget_package_list_push(&page.import_candidates, &imp_pkg);
            page.import_already_installed = 2;
            cui_begin_frame(ui, 1.0f / 60.0f);
            apps_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);

            page.import_dialog_open = false;
            page.show_leftover_banner = false;
            page.updates_hide_pinned = false;
            page.installed.items[0].is_pinned = false;
            page.updates.items[0].is_pinned = false;
        }
    }

    cui_destroy(ui);
    apps_page_shutdown(&page);
}

static void test_popular_catalog(void) {
    size_t count = apps_popular_count();
    CHECK(count == 50);
    CHECK(apps_popular_get(count) == NULL);
    CHECK(apps_popular_category_meta(APPS_POPULAR_CAT_COUNT) == NULL);

    size_t cat_counts[APPS_POPULAR_CAT_COUNT] = { 0 };
    for (size_t i = 0; i < count; ++i) {
        const apps_popular_entry *e = apps_popular_get(i);
        CHECK(e != NULL);
        if (!e) continue;
        CHECK(e->name && e->name[0]);
        CHECK(e->id && winget_is_valid_package_id(e->id));
        CHECK(e->description && e->description[0]);
        CHECK(e->source && winget_is_valid_source(e->source));
        CHECK(e->homepage_url && e->homepage_url[0]);
        CHECK(e->category >= 0 && e->category < APPS_POPULAR_CAT_COUNT);
        if (e->category >= 0 && e->category < APPS_POPULAR_CAT_COUNT) {
            cat_counts[e->category]++;
        }

        char host[128] = "";
        char owner[64] = "";
        CHECK(app_icons_extract_url_target(e->homepage_url, host, sizeof host, owner, sizeof owner));
        CHECK(host[0] != '\0');

        for (size_t j = 0; j < i; ++j) {
            const apps_popular_entry *prev = apps_popular_get(j);
            CHECK(!winget_str_eq_ci(e->id, prev->id));
        }
    }

    for (int c = 0; c < APPS_POPULAR_CAT_COUNT; ++c) {
        const apps_popular_category_info *info = apps_popular_category_meta((apps_popular_category)c);
        CHECK(info != NULL && info->label && info->label[0] && info->icon && info->icon[0]);
        CHECK(cat_counts[c] > 0);
    }

    const apps_popular_entry *found = apps_popular_find_by_id("7ZIP.7ZIP");
    CHECK(found != NULL && strcmp(found->id, "7zip.7zip") == 0);
    CHECK(apps_popular_find_by_id("DoesNot.Exist") == NULL);
    CHECK(apps_popular_find_by_id("") == NULL);
    CHECK(apps_popular_find_by_id(NULL) == NULL);
}

static void test_icon_helpers(void) {
    char norm[160];
    app_icons_normalize_name("7-Zip 26.04 (x64 edition)", norm, sizeof norm);
    CHECK(strcmp(norm, "7-zip") == 0);
    app_icons_normalize_name("Mozilla Firefox (x64 en-US)", norm, sizeof norm);
    CHECK(strcmp(norm, "mozilla firefox") == 0);
    app_icons_normalize_name("Intel\xc2\xae Graphics Command Center", norm, sizeof norm);
    CHECK(strcmp(norm, "intel graphics command center") == 0);
    app_icons_normalize_name("K-Lite Codec Pack 20.0.5 Full", norm, sizeof norm);
    CHECK(strcmp(norm, "k-lite codec pack") == 0);
    app_icons_normalize_name("Notepad++ (x64)", norm, sizeof norm);
    CHECK(strcmp(norm, "notepad++") == 0);
    app_icons_normalize_name("PowerToys (Preview) x64", norm, sizeof norm);
    CHECK(strcmp(norm, "powertoys") == 0);
    app_icons_normalize_name("WinSCP 6.5.7", norm, sizeof norm);
    CHECK(strcmp(norm, "winscp") == 0);

    char path[260];
    int idx = 0;
    CHECK(app_icons_parse_icon_location("C:\\Program Files\\Mozilla Firefox\\firefox.exe,0",
                                        path, sizeof path, &idx));
    CHECK(strcmp(path, "C:\\Program Files\\Mozilla Firefox\\firefox.exe") == 0);
    CHECK(idx == 0);

    CHECK(app_icons_parse_icon_location("\"C:\\Program Files\\My App\\app.exe\",-101",
                                        path, sizeof path, &idx));
    CHECK(strcmp(path, "C:\\Program Files\\My App\\app.exe") == 0);
    CHECK(idx == -101);

    CHECK(app_icons_parse_icon_location("C:\\Program Files\\Git\\git-for-windows.ico",
                                        path, sizeof path, &idx));
    CHECK(strcmp(path, "C:\\Program Files\\Git\\git-for-windows.ico") == 0);
    CHECK(idx == 0);

    CHECK(!app_icons_parse_icon_location("   ", path, sizeof path, &idx));

    char logo[128];
    const char *xml1 = "<Package><Applications><Application>"
                       "<uap:VisualElements Square44x44Logo=\"Assets\\AppList.png\" />"
                       "</Application></Applications></Package>";
    CHECK(app_icons_extract_manifest_logo(xml1, logo, sizeof logo));
    CHECK(strcmp(logo, "Assets\\AppList.png") == 0);

    const char *xml2 = "<Package><Properties><Logo>Images\\StoreLogo.png</Logo></Properties></Package>";
    CHECK(app_icons_extract_manifest_logo(xml2, logo, sizeof logo));
    CHECK(strcmp(logo, "Images\\StoreLogo.png") == 0);

    CHECK(!app_icons_extract_manifest_logo("<Package></Package>", logo, sizeof logo));

    /* MS Store ID detection */
    CHECK(app_icons_is_msstore_id("9NBLGGH4NNS1", "msstore"));
    CHECK(app_icons_is_msstore_id("XP8C9QZMS2PC1T", "msstore"));
    CHECK(app_icons_is_msstore_id("9P5BK1MJ0RDD", ""));
    CHECK(app_icons_is_msstore_id("XPFFTQ037JWMHS", NULL));
    CHECK(!app_icons_is_msstore_id("Mozilla.Firefox", "winget"));
    CHECK(!app_icons_is_msstore_id("Mozilla.Firefox", ""));
    CHECK(!app_icons_is_msstore_id("9NBLGGH4NNS1", "winget"));
    CHECK(!app_icons_is_msstore_id("../evil", "msstore"));

    /* WinGet manifest URL builder */
    char url[512];
    CHECK(app_icons_build_winget_manifest_url("Mozilla.Firefox", "162.0.1", "en-US", url, sizeof url));
    CHECK(strcmp(url, "https://raw.githubusercontent.com/microsoft/winget-pkgs/master/manifests/m/Mozilla/Firefox/162.0.1/Mozilla.Firefox.locale.en-US.yaml") == 0);
    CHECK(app_icons_build_winget_manifest_url("Alex313031.Thorium.AVX2", "159.0.8154.74", NULL, url, sizeof url));
    CHECK(strcmp(url, "https://raw.githubusercontent.com/microsoft/winget-pkgs/master/manifests/a/Alex313031/Thorium/AVX2/159.0.8154.74/Alex313031.Thorium.AVX2.yaml") == 0);
    CHECK(app_icons_build_winget_manifest_url("Ablaze.Floorp", "12.21.6@162.0.1", "en-US", url, sizeof url));
    CHECK(strstr(url, "/12.21.6@162.0.1/Ablaze.Floorp.locale.en-US.yaml") != NULL);
    CHECK(app_icons_build_winget_manifest_url("Notepad++.Notepad++", "8.9.9.1", "en-US", url, sizeof url));
    CHECK(strstr(url, "/n/Notepad++/Notepad++/8.9.9.1/Notepad++.Notepad++.locale.en-US.yaml") != NULL);
    CHECK(!app_icons_build_winget_manifest_url("Mozilla.Firefox", "Unknown", "en-US", url, sizeof url));
    CHECK(!app_icons_build_winget_manifest_url("Mozilla.Firefox", "162.0\xe2\x80\xa6", "en-US", url, sizeof url));
    CHECK(!app_icons_build_winget_manifest_url("ARP\\Machine\\X64\\App", "1.0", "en-US", url, sizeof url));
    CHECK(!app_icons_build_winget_manifest_url("NoDotId", "1.0", "en-US", url, sizeof url));
    CHECK(!app_icons_build_winget_manifest_url("Bad..Id", "1.0", "en-US", url, sizeof url));

    /* YAML field extractor */
    char field[256];
    const char *sample_yaml =
        "\xef\xbb\xbfPackageIdentifier: Mozilla.Firefox\r\n"
        "DefaultLocale: zh-CN\r\n"
        "Description: |\r\n"
        "  PackageUrl: https://ignored.example.com/\r\n"
        "PackageUrl: 'https://www.mozilla.org/firefox/'\r\n"
        "PublisherUrl: \"https://www.mozilla.org/\"\r\n";
    CHECK(app_icons_extract_yaml_field(sample_yaml, "DefaultLocale", field, sizeof field));
    CHECK(strcmp(field, "zh-CN") == 0);
    CHECK(app_icons_extract_yaml_field(sample_yaml, "PackageUrl", field, sizeof field));
    CHECK(strcmp(field, "https://www.mozilla.org/firefox/") == 0);
    CHECK(app_icons_extract_yaml_field(sample_yaml, "PublisherUrl", field, sizeof field));
    CHECK(strcmp(field, "https://www.mozilla.org/") == 0);
    CHECK(!app_icons_extract_yaml_field(sample_yaml, "Description", field, sizeof field));
    CHECK(!app_icons_extract_yaml_field(sample_yaml, "MissingKey", field, sizeof field));

    /* Microsoft Store StoreEdgeFD JSON logo selector */
    const char *store_json_9 =
        "{\"Payload\":{\"Images\":["
        "{\"ImageType\":\"screenshot\",\"Width\":1920,\"Height\":1080,\"Url\":\"https://store-images.s-microsoft.com/image/ss.png\"},"
        "{\"ImageType\":\"tile\",\"Width\":310,\"Height\":150,\"Url\":\"https://store-images.s-microsoft.com/image/wide.png\"},"
        "{\"ImageType\":\"logo\",\"Width\":50,\"Height\":50,\"Url\":\"//store-images.s-microsoft.com/image/logo50.png\"},"
        "{\"ImageType\":\"logo\",\"Width\":75,\"Height\":75,\"Url\":\"https://store-images.s-microsoft.com/image/logo75.png\"}"
        "]}}";
    CHECK(app_icons_parse_store_logo_url(store_json_9, url, sizeof url));
    CHECK(strcmp(url, "https://store-images.s-microsoft.com/image/logo75.png") == 0);

    const char *store_json_xp =
        "{\"Payload\":{\"Images\":["
        "{\"ImageType\":\"logo\",\"Width\":2160,\"Height\":2160,\"Url\":\"https://images-eds-ssl.xboxlive.com/image?url=abc&format=source\"}"
        "]}}";
    CHECK(app_icons_parse_store_logo_url(store_json_xp, url, sizeof url));
    CHECK(strcmp(url, "https://images-eds-ssl.xboxlive.com/image?url=abc&w=64&h=64&format=png") == 0);
    CHECK(!app_icons_parse_store_logo_url("{\"Payload\":{\"Images\":[]}}", url, sizeof url));

    /* URL host & GitHub owner extraction + Google favicon URL builder */
    char host[128], owner[64];
    CHECK(app_icons_extract_url_target("https://www.mozilla.org/firefox/", host, sizeof host, owner, sizeof owner));
    CHECK(strcmp(host, "www.mozilla.org") == 0);
    CHECK(owner[0] == '\0');
    CHECK(app_icons_extract_url_target("https://github.com/Alacritty/alacritty", host, sizeof host, owner, sizeof owner));
    CHECK(strcmp(host, "github.com") == 0);
    CHECK(strcmp(owner, "Alacritty") == 0);
    CHECK(app_icons_extract_url_target("https://github.com/topics/rust", host, sizeof host, owner, sizeof owner));
    CHECK(owner[0] == '\0');
    CHECK(!app_icons_extract_url_target("mailto:support@example.com", host, sizeof host, owner, sizeof owner));

    CHECK(app_icons_build_favicon_url("https://www.mozilla.org/firefox/", url, sizeof url));
    CHECK(strcmp(url, "https://www.google.com/s2/favicons?domain_url=https%3A%2F%2Fwww.mozilla.org%2Ffirefox%2F&sz=64") == 0);
    CHECK(!app_icons_build_favicon_url("ftp://example.com", url, sizeof url));

    /* Regression: scaled WIC decode must output straight RGBA (not BGRA-swapped R/B).
     * 1x1 24-bit BMP with orange pixel (B=0x10, G=0x80, R=0xF0) scaled 1x1 -> 48x48. */
    static const uint8_t orange_bmp[] = {
        'B', 'M', 58, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0,
        40, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 24, 0,
        0, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0x10, 0x80, 0xF0, 0x00
    };
    uint8_t rgba48[48 * 48 * 4];
    memset(rgba48, 0, sizeof rgba48);
    CHECK(app_icons_decode_memory_rgba48(orange_bmp, sizeof orange_bmp, rgba48));
    /* Center pixel (24, 24) must preserve R=0xF0, G=0x80, B=0x10, A=0xFF */
    size_t mid = (24u * 48u + 24u) * 4u;
    CHECK(rgba48[mid + 0] >= 230);
    CHECK(rgba48[mid + 1] >= 120 && rgba48[mid + 1] <= 136);
    CHECK(rgba48[mid + 2] <= 24);
    CHECK(rgba48[mid + 3] == 255);

    /* Pre-scaled 48x48 RGBA disk cache blob pack/unpack round-trip */
    uint8_t blob[APP_ICON_RGBA48_BLOB_BYTES];
    uint8_t unpacked[48 * 48 * 4];
    bool unpacked_local = false;
    app_icons_pack_rgba48_blob(rgba48, true, blob);
    CHECK(app_icons_unpack_rgba48_blob(blob, sizeof blob, unpacked, &unpacked_local));
    CHECK(unpacked_local == true);
    CHECK(memcmp(rgba48, unpacked, sizeof rgba48) == 0);

    app_icons_pack_rgba48_blob(rgba48, false, blob);
    CHECK(app_icons_unpack_rgba48_blob(blob, sizeof blob, unpacked, &unpacked_local));
    CHECK(unpacked_local == false);

    /* Bad length or corrupt magic must fail */
    CHECK(!app_icons_unpack_rgba48_blob(blob, sizeof blob - 1, unpacked, &unpacked_local));
    blob[0] = 'X';
    CHECK(!app_icons_unpack_rgba48_blob(blob, sizeof blob, unpacked, &unpacked_local));

    app_icon_cache *icons = app_icons_create(true);
    CHECK(icons != NULL);
    CHECK(!app_icons_is_busy(icons));
    CHECK(app_icons_get(icons, "7zip.7zip", "7-Zip") == 0);
    CHECK(app_icons_get_discover(icons, "Mozilla.Firefox", "Mozilla Firefox", "162.0.1", "winget") == 0);
    CHECK(app_icons_get_discover_url(icons, "7zip.7zip", "7-Zip", NULL, "winget", "https://www.7-zip.org/") == 0);
    CHECK(!app_icons_is_busy(icons));
    app_icons_destroy(icons);
}

static void test_pin_list_parser_and_cmdlines(void) {
    const char *sample =
        "  - \rName            Id                  Version   Source Pin type   Pinned version\r\n"
        "---------------------------------------------------------------------------------\r\n"
        "7-Zip           7zip.7zip           26.04     winget Blocking\r\n"
        "Mozilla Firefox Mozilla.Firefox     162.0     winget Gating     162.*\r\n"
        "Git             Git.Git                       winget Pinning\r\n";

    winget_package_list pins;
    winget_package_list_init(&pins);
    CHECK(winget_parse_pin_list_output(sample, &pins));
    CHECK(pins.count == 3);
    if (pins.count == 3) {
        CHECK(strcmp(pins.items[0].name, "7-Zip") == 0);
        CHECK(strcmp(pins.items[0].id, "7zip.7zip") == 0);
        CHECK(strcmp(pins.items[0].source, "winget") == 0);
        CHECK(pins.items[0].is_pinned);

        CHECK(strcmp(pins.items[1].id, "Mozilla.Firefox") == 0);
        CHECK(pins.items[1].is_pinned);

        CHECK(strcmp(pins.items[2].id, "Git.Git") == 0);
        CHECK(pins.items[2].is_pinned);
    }

    /* Cross-reference pins onto installed list (case-insensitive) */
    winget_package_list inv;
    winget_package_list_init(&inv);
    winget_package i1 = { .name = "7-Zip", .id = "7ZIP.7ZIP", .version = "26.04", .source = "winget" };
    winget_package i2 = { .name = "VLC", .id = "VideoLAN.VLC", .version = "3.0.21", .source = "winget", .is_pinned = true };
    winget_package_list_push(&inv, &i1);
    winget_package_list_push(&inv, &i2);
    CHECK(winget_apply_pins(&inv, &pins) == 1);
    CHECK(inv.items[0].is_pinned);
    CHECK(!inv.items[1].is_pinned);
    winget_package_list_free(&inv);

    /* Localized pin list header fallback */
    const char *localized =
        "Ad              Kimlik         S\xc3\xbcr\xc3\xbcm   Kaynak Sabitleme t\xc3\xbcr\xc3\xbc\r\n"
        "---------------------------------------------------------------\r\n"
        "7-Zip           7zip.7zip      26.04   winget Engelleme\r\n";
    CHECK(winget_parse_pin_list_output(localized, &pins));
    CHECK(pins.count == 1);
    if (pins.count == 1) {
        CHECK(strcmp(pins.items[0].id, "7zip.7zip") == 0);
        CHECK(pins.items[0].is_pinned);
    }

    /* Empty / no pins configured */
    CHECK(winget_parse_pin_list_output("There are no pins configured.\r\n", &pins));
    CHECK(pins.count == 0);
    winget_package_list_free(&pins);

    /* Pin command lines */
    char cmd[512];
    CHECK(winget_build_pin_list_cmdline(cmd, sizeof cmd));
    CHECK(strstr(cmd, "winget.exe pin list --accept-source-agreements") != NULL);
    CHECK(winget_build_pin_add_cmdline("7zip.7zip", "winget", true, cmd, sizeof cmd));
    CHECK(strstr(cmd, "winget.exe pin add --id 7zip.7zip --exact --source winget --blocking --accept-source-agreements") != NULL);
    CHECK(winget_build_pin_add_cmdline("7zip.7zip", NULL, false, cmd, sizeof cmd));
    CHECK(strstr(cmd, "--blocking") == NULL);
    CHECK(strstr(cmd, "--source") == NULL);
    CHECK(winget_build_pin_remove_cmdline("7zip.7zip", "winget", cmd, sizeof cmd));
    CHECK(strstr(cmd, "winget.exe pin remove --id 7zip.7zip --exact --source winget --accept-source-agreements") != NULL);
    CHECK(!winget_build_pin_add_cmdline("--evil", "winget", true, cmd, sizeof cmd));
    CHECK(!winget_build_pin_remove_cmdline("", "winget", cmd, sizeof cmd));
}

static void test_export_import_packages_json(void) {
    winget_package_list list;
    winget_package_list_init(&list);

    winget_package p1 = { .name = "7-Zip 26.04", .id = "7zip.7zip", .version = "26.04", .source = "winget", .is_pinned = true };
    winget_package p2 = { .name = "Brave", .id = "XP8C9QZMS2PC1T", .version = "159.0", .source = "msstore" };
    winget_package p3 = { .name = "Local ARP App", .id = "ARP\\Machine\\X64\\LocalApp", .version = "1.0" };
    winget_package p4 = { .name = "System MSIX", .id = "MSIX\\Foo_1.0_x64", .version = "1.0" };
    winget_package p5 = { .name = "7-Zip Duplicate", .id = "7ZIP.7ZIP", .version = "26.04", .source = "winget" };
    winget_package_list_push(&list, &p1);
    winget_package_list_push(&list, &p2);
    winget_package_list_push(&list, &p3);
    winget_package_list_push(&list, &p4);
    winget_package_list_push(&list, &p5);

    char *exported = winget_export_packages_json(&list);
    CHECK(exported != NULL);
    if (exported) {
        CHECK(strstr(exported, "\"Sources\"") != NULL);
        CHECK(strstr(exported, "\"PackageIdentifier\": \"7zip.7zip\"") != NULL);
        CHECK(strstr(exported, "\"PackageIdentifier\": \"XP8C9QZMS2PC1T\"") != NULL);
        CHECK(strstr(exported, "ARP\\\\") == NULL);
        CHECK(strstr(exported, "MSIX\\\\") == NULL);
        CHECK(strstr(exported, "\"WinKit\"") != NULL);

        winget_package_list reimported;
        winget_package_list_init(&reimported);
        CHECK(winget_import_packages_json(exported, &reimported));
        CHECK(reimported.count == 2);
        if (reimported.count == 2) {
            CHECK(strcmp(reimported.items[0].id, "7zip.7zip") == 0);
            CHECK(strcmp(reimported.items[0].name, "7-Zip 26.04") == 0);
            CHECK(strcmp(reimported.items[0].version, "26.04") == 0);
            CHECK(strcmp(reimported.items[0].source, "winget") == 0);
            CHECK(reimported.items[0].is_pinned);

            CHECK(strcmp(reimported.items[1].id, "XP8C9QZMS2PC1T") == 0);
            CHECK(strcmp(reimported.items[1].source, "msstore") == 0);
        }
        winget_package_list_free(&reimported);
        free(exported);
    }
    winget_package_list_free(&list);

    /* Official winget export JSON (without WinKit metadata block) */
    const char *official =
        "{"
        "  \"$schema\": \"https://aka.ms/winget-packages.schema.2.0.json\","
        "  \"Sources\": ["
        "    {"
        "      \"Packages\": ["
        "        { \"PackageIdentifier\": \"Mozilla.Firefox\" },"
        "        { \"PackageIdentifier\": \"Git.Git\", \"Version\": \"2.55.0\" }"
        "      ],"
        "      \"SourceDetails\": { \"Name\": \"winget\" }"
        "    }"
        "  ]"
        "}";
    winget_package_list out;
    winget_package_list_init(&out);
    CHECK(winget_import_packages_json(official, &out));
    CHECK(out.count == 2);
    if (out.count == 2) {
        CHECK(strcmp(out.items[0].id, "Mozilla.Firefox") == 0);
        CHECK(strcmp(out.items[0].name, "Mozilla.Firefox") == 0);
        CHECK(strcmp(out.items[0].source, "winget") == 0);
        CHECK(strcmp(out.items[1].id, "Git.Git") == 0);
        CHECK(strcmp(out.items[1].version, "2.55.0") == 0);
    }

    /* Simple WinKit string array JSON */
    CHECK(winget_import_packages_json("[\"Obsidian.Obsidian\", \"VideoLAN.VLC\", \"obsidian.obsidian\"]", &out));
    CHECK(out.count == 2);
    if (out.count == 2) {
        CHECK(strcmp(out.items[0].id, "Obsidian.Obsidian") == 0);
        CHECK(strcmp(out.items[1].id, "VideoLAN.VLC") == 0);
    }

    /* Object with packages array */
    CHECK(winget_import_packages_json("{\"packages\":[{\"id\":\"voidtools.Everything\",\"name\":\"Everything\"}]}", &out));
    CHECK(out.count == 1);
    if (out.count == 1) {
        CHECK(strcmp(out.items[0].id, "voidtools.Everything") == 0);
        CHECK(strcmp(out.items[0].name, "Everything") == 0);
    }

    /* Invalid / unrecognized JSON fails without clobbering existing list */
    CHECK(!winget_import_packages_json("", &out));
    CHECK(!winget_import_packages_json("not json", &out));
    CHECK(!winget_import_packages_json("{\"unrelated\":true}", &out));
    CHECK(out.count == 1);
    winget_package_list_free(&out);
}

static void delete_dir_recursive_a(const char *dir) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
            char child[MAX_PATH];
            snprintf(child, sizeof child, "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                delete_dir_recursive_a(child);
            } else {
                DeleteFileA(child);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryA(dir);
}

static void test_leftovers_safety_and_temp_scan(void) {
    /* Token safety guard */
    CHECK(!apps_leftover_is_safe_token(NULL));
    CHECK(!apps_leftover_is_safe_token(""));
    CHECK(!apps_leftover_is_safe_token("ab"));
    CHECK(!apps_leftover_is_safe_token("1234"));
    CHECK(!apps_leftover_is_safe_token("Windows"));
    CHECK(!apps_leftover_is_safe_token("Microsoft"));
    CHECK(!apps_leftover_is_safe_token("System"));
    CHECK(!apps_leftover_is_safe_token("Common"));
    CHECK(!apps_leftover_is_safe_token("App"));
    CHECK(!apps_leftover_is_safe_token("Update"));
    CHECK(!apps_leftover_is_safe_token("Driver"));
    CHECK(!apps_leftover_is_safe_token("WinKit"));
    CHECK(apps_leftover_is_safe_token("Firefox"));
    CHECK(apps_leftover_is_safe_token("7-Zip"));
    CHECK(apps_leftover_is_safe_token("Mozilla Firefox"));
    CHECK(apps_leftover_is_safe_token("Obsidian"));

    /* Path safety guard */
    CHECK(!apps_leftover_is_safe_path(NULL));
    CHECK(!apps_leftover_is_safe_path("C:\\"));
    CHECK(!apps_leftover_is_safe_path("C:\\Windows"));
    CHECK(!apps_leftover_is_safe_path("C:\\Windows\\System32"));
    CHECK(!apps_leftover_is_safe_path("C:\\Program Files"));
    CHECK(!apps_leftover_is_safe_path("C:\\Program Files\\Common Files"));
    CHECK(!apps_leftover_is_safe_path("C:\\Program Files\\WinKit"));
    CHECK(!apps_leftover_is_safe_path("C:\\Users\\alice"));
    CHECK(!apps_leftover_is_safe_path("C:\\Users\\alice\\AppData\\Roaming"));
    CHECK(!apps_leftover_is_safe_path("C:\\Users\\alice\\AppData\\Roaming\\Microsoft\\Firefox"));
    CHECK(!apps_leftover_is_safe_path("C:\\Users\\alice\\AppData\\Local\\Packages\\SomePkg"));
    CHECK(!apps_leftover_is_safe_path("C:\\Users\\alice\\AppData\\Local\\Temp"));
    CHECK(!apps_leftover_is_safe_path("C:\\Apps\\ab"));
    CHECK(!apps_leftover_is_safe_path("C:\\Apps\\..\\Windows\\Firefox"));
    CHECK(!apps_leftover_is_safe_path("relative\\Firefox"));
    CHECK(apps_leftover_is_safe_path("C:\\Program Files\\Mozilla Firefox"));
    CHECK(apps_leftover_is_safe_path("C:\\Users\\alice\\AppData\\Roaming\\Mozilla\\Firefox"));
    CHECK(apps_leftover_is_safe_path("C:\\ProgramData\\7-Zip"));

    /* Registry safety guard */
    CHECK(!apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_NONE, "Software\\Firefox"));
    CHECK(!apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKCU, "Software"));
    CHECK(!apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKCU, "Software\\"));
    CHECK(!apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKCU, "Software\\Microsoft\\Firefox"));
    CHECK(!apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKLM, "Software\\Windows\\App"));
    CHECK(!apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKCU, "Software\\WinKit"));
    CHECK(!apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKCU, "Software\\Classes\\Firefox"));
    CHECK(!apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKLM, "Software\\Policies\\Mozilla"));
    CHECK(!apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKCU, "Software\\ab"));
    CHECK(!apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKLM, "SYSTEM\\CurrentControlSet\\Services"));
    CHECK(apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKCU, "Software\\Mozilla\\Firefox"));
    CHECK(apps_leftover_is_safe_regkey(APPS_LEFTOVER_HIVE_HKLM, "Software\\7-Zip"));

    /* Temp-directory leftover scan test */
    char temp_dir[MAX_PATH] = "";
    DWORD tn = GetTempPathA(MAX_PATH, temp_dir);
    CHECK(tn > 0 && tn < MAX_PATH);
    if (tn > 0 && tn < MAX_PATH) {
        char root[MAX_PATH];
        snprintf(root, sizeof root, "%swinkit_leftover_test_%lu", temp_dir, (unsigned long)GetCurrentProcessId());
        delete_dir_recursive_a(root);

        char d_moz[MAX_PATH], d_ff[MAX_PATH], d_tb[MAX_PATH], d_mff[MAX_PATH];
        char d_ms[MAX_PATH], d_ms_ff[MAX_PATH], d_wk[MAX_PATH], d_other[MAX_PATH];
        snprintf(d_moz, sizeof d_moz, "%s\\Mozilla", root);
        snprintf(d_ff, sizeof d_ff, "%s\\Mozilla\\Firefox", root);
        snprintf(d_tb, sizeof d_tb, "%s\\Mozilla\\Thunderbird", root);
        snprintf(d_mff, sizeof d_mff, "%s\\Mozilla Firefox", root);
        snprintf(d_ms, sizeof d_ms, "%s\\Microsoft", root);
        snprintf(d_ms_ff, sizeof d_ms_ff, "%s\\Microsoft\\Firefox", root);
        snprintf(d_wk, sizeof d_wk, "%s\\WinKit", root);
        snprintf(d_other, sizeof d_other, "%s\\OtherTool", root);

        CreateDirectoryA(root, NULL);
        CreateDirectoryA(d_moz, NULL);
        CreateDirectoryA(d_ff, NULL);
        CreateDirectoryA(d_tb, NULL);
        CreateDirectoryA(d_mff, NULL);
        CreateDirectoryA(d_ms, NULL);
        CreateDirectoryA(d_ms_ff, NULL);
        CreateDirectoryA(d_wk, NULL);
        CreateDirectoryA(d_other, NULL);

        char sample_file[MAX_PATH];
        snprintf(sample_file, sizeof sample_file, "%s\\profile.dat", d_ff);
        FILE *f = fopen(sample_file, "wb");
        if (f) {
            const char payload[64] = "firefox-test-profile-bytes";
            fwrite(payload, 1, sizeof payload, f);
            fclose(f);
        }

        apps_leftover_list found;
        apps_leftover_list_init(&found);
        size_t n = apps_leftover_scan_dir_root(root, "%APPDATA%",
                                               "Mozilla Firefox (x64 en-US)",
                                               "Mozilla.Firefox", &found);
        CHECK(n == 2);
        CHECK(found.count == 2);
        CHECK(found.total_bytes >= 64);

        bool saw_sub_ff = false, saw_top_mff = false, saw_bad = false;
        for (size_t i = 0; i < found.count; ++i) {
            if (strstr(found.items[i].path, "\\Mozilla\\Firefox") != NULL) saw_sub_ff = true;
            else if (strstr(found.items[i].path, "\\Mozilla Firefox") != NULL) saw_top_mff = true;
            else saw_bad = true;
            CHECK(found.items[i].kind == APPS_LEFTOVER_FOLDER);
            CHECK(found.items[i].selected);
        }
        CHECK(saw_sub_ff);
        CHECK(saw_top_mff);
        CHECK(!saw_bad);

        /* Generic/protected query must return 0 matches */
        apps_leftover_list_clear(&found);
        CHECK(apps_leftover_scan_dir_root(root, "%APPDATA%", "Microsoft Windows", "Microsoft.Windows", &found) == 0);
        CHECK(apps_leftover_scan_dir_root(root, "%APPDATA%", "WinKit", "mzgs.WinKit", &found) == 0);
        CHECK(found.count == 0);

        apps_leftover_list_free(&found);
        delete_dir_recursive_a(root);
    }
}

int main(void) {
    test_parse_winget_list();
    test_parse_winget_upgrade();
    test_parse_winget_search();
    test_version_and_cmdlines();
    test_inventory_cache_roundtrip_and_load();
    test_pin_list_parser_and_cmdlines();
    test_export_import_packages_json();
    test_leftovers_safety_and_temp_scan();
    test_icon_helpers();
    test_popular_catalog();
    test_service_and_page_ui_smoke();
    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed\n", failures);
        return 1;
    }
    printf("apps_tests: all passed\n");
    return 0;
}
