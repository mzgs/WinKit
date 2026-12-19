#include "bloat_model.h"
#include "bloat_service.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static void test_identifier_sanitization(void) {
    CHECK(bloat_is_safe_identifier("Microsoft.BingNews_4.8.11001.0_x64__8wekyb3d8bbwe"));
    CHECK(bloat_is_safe_identifier("App.StepsRecorder~~~~0.0.1.0"));
    CHECK(bloat_is_safe_identifier("Clipchamp.Clipchamp-2.9.0+1"));
    CHECK(!bloat_is_safe_identifier(NULL));
    CHECK(!bloat_is_safe_identifier(""));
    CHECK(!bloat_is_safe_identifier("pkg'; calc.exe; '"));
    CHECK(!bloat_is_safe_identifier("pkg$(whoami)"));
    CHECK(!bloat_is_safe_identifier("pkg with spaces"));
    CHECK(!bloat_is_safe_identifier("pkg`nnewline"));
    CHECK(!bloat_is_safe_identifier("pkg|other"));
}

static void test_publisher_and_classification(void) {
    char pub[128];
    bloat_clean_publisher("CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US",
                          pub, sizeof pub);
    CHECK(strcmp(pub, "Microsoft Corporation") == 0);

    bloat_app app;
    memset(&app, 0, sizeof app);
    bloat_classify_package("Microsoft.BingNews", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_RECOMMENDED);
    CHECK((app.presets & BLOAT_PRESET_DEFAULT) != 0);
    CHECK(app.method == BLOAT_METHOD_APPX);
    CHECK(strcmp(app.display_name, "Microsoft News") == 0);

    /* Wildcard catalog match */
    memset(&app, 0, sizeof app);
    bloat_classify_package("king.com.CandyCrushSaga", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_RECOMMENDED);
    CHECK((app.presets & BLOAT_PRESET_DEFAULT) != 0);

    /* Win11Debloat safety corrections: caution packages must not be Recommended or in presets */
    const char *caution_pkgs[] = {
        "Microsoft.Xbox.TCUI",
        "Microsoft.XboxIdentityProvider",
        "Microsoft.XboxSpeechToTextOverlay",
        "Microsoft.SecHealthUI",
    };
    for (size_t i = 0; i < sizeof caution_pkgs / sizeof caution_pkgs[0]; ++i) {
        memset(&app, 0, sizeof app);
        bloat_classify_package(caution_pkgs[i], false, false, &app);
        CHECK(app.tier == BLOAT_TIER_CAUTION);
        CHECK(app.presets == 0);
    }

    /* Widgets (WebExperience) is Optional, while Client.CBS stays Protected */
    memset(&app, 0, sizeof app);
    bloat_classify_package("MicrosoftWindows.Client.WebExperience", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_OPTIONAL);

    memset(&app, 0, sizeof app);
    bloat_classify_package("MicrosoftWindows.Client.CBS", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_PROTECTED);

    /* OEM preset classification */
    const char *oem_pkgs[] = {
        "AD2F1837.HPSupportAssistant",
        "E046963F.LenovoCompanion",
        "B9ECED6F.ASUSPCAssistant",
        "DellInc.DellSupportAssistforPCs",
        "SAMSUNGELECTRONICSCoLtd.SamsungNotes",
    };
    for (size_t i = 0; i < sizeof oem_pkgs / sizeof oem_pkgs[0]; ++i) {
        memset(&app, 0, sizeof app);
        bloat_classify_package(oem_pkgs[i], false, false, &app);
        CHECK(app.tier == BLOAT_TIER_OPTIONAL);
        CHECK((app.presets & BLOAT_PRESET_OEM) != 0);
    }

    /* Xbox preset includes GamingApp & Game Bar overlays, never IdentityProvider */
    memset(&app, 0, sizeof app);
    bloat_classify_package("Microsoft.GamingApp", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_OPTIONAL);
    CHECK((app.presets & BLOAT_PRESET_XBOX) != 0);

    memset(&app, 0, sizeof app);
    bloat_classify_package("Microsoft.XboxGamingOverlay", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_OPTIONAL);
    CHECK((app.presets & BLOAT_PRESET_XBOX) != 0);

    /* WinGet-managed OneDrive & Store Copilot */
    memset(&app, 0, sizeof app);
    bloat_classify_package("Microsoft.OneDrive", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_OPTIONAL);
    CHECK(app.method == BLOAT_METHOD_WINGET);

    memset(&app, 0, sizeof app);
    bloat_classify_package("XP9CXNGPPJ97XX", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_RECOMMENDED);
    CHECK(app.method == BLOAT_METHOD_WINGET);
    CHECK((app.presets & BLOAT_PRESET_DEFAULT) != 0);

    /* Protected frameworks / NonRemovable override even known apps */
    memset(&app, 0, sizeof app);
    bloat_classify_package("Microsoft.VCLibs.140.00", true, false, &app);
    CHECK(app.tier == BLOAT_TIER_PROTECTED);

    memset(&app, 0, sizeof app);
    bloat_classify_package("Microsoft.BingNews", false, true, &app);
    CHECK(app.tier == BLOAT_TIER_PROTECTED);
    CHECK(app.presets == 0);

    memset(&app, 0, sizeof app);
    bloat_classify_package("Microsoft.Windows.ShellExperienceHost", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_PROTECTED);

    /* Windows Terminal is strictly protected from removal */
    memset(&app, 0, sizeof app);
    bloat_classify_package("Microsoft.WindowsTerminal", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_PROTECTED);
    CHECK(app.presets == 0);

    memset(&app, 0, sizeof app);
    bloat_classify_package("Microsoft.WindowsTerminalPreview", false, false, &app);
    CHECK(app.tier == BLOAT_TIER_PROTECTED);
    CHECK(app.presets == 0);

    /* Store, App Installer (WinGet), Edge, WinAppRuntime & Winget.Source stay protected and out of catalog */
    const char *protected_store_pkgs[] = {
        "MicrosoftCorporationII.WinAppRuntime.Main.2",
        "Microsoft.DesktopAppInstaller",
        "Microsoft.Winget.Source",
        "Microsoft.WindowsStore",
        "Microsoft.StorePurchaseApp",
        "Microsoft.Edge",
        "Microsoft.MicrosoftEdge.Stable",
    };
    for (size_t i = 0; i < sizeof protected_store_pkgs / sizeof protected_store_pkgs[0]; ++i) {
        memset(&app, 0, sizeof app);
        bloat_classify_package(protected_store_pkgs[i], false, false, &app);
        CHECK(!app.in_catalog);
        CHECK(app.tier == BLOAT_TIER_PROTECTED);
        CHECK(app.presets == 0);
    }

    /* Built-in media/image codec extensions stay protected and out of the bloat catalog */
    const char *codec_pkgs[] = {
        "Microsoft.HEIFImageExtension",
        "Microsoft.HEVCVideoExtension",
        "Microsoft.VP9VideoExtensions",
        "Microsoft.WebMediaExtensions",
        "Microsoft.WebpImageExtension",
        "Microsoft.AV1VideoExtension",
        "Microsoft.RawImageExtension",
        "Microsoft.MPEG2VideoExtension",
    };
    for (size_t i = 0; i < sizeof codec_pkgs / sizeof codec_pkgs[0]; ++i) {
        memset(&app, 0, sizeof app);
        bloat_classify_package(codec_pkgs[i], false, false, &app);
        CHECK(!app.in_catalog);
        CHECK(app.tier == BLOAT_TIER_PROTECTED);
        CHECK(app.presets == 0);
    }

    memset(&app, 0, sizeof app);
    bloat_classify_package("Mozilla.Firefox", false, false, &app);
    CHECK(!app.in_catalog);
    CHECK(app.presets == 0);

    memset(&app, 0, sizeof app);
    bloat_classify_package("Microsoft.BingNews", false, false, &app);
    CHECK(app.in_catalog);
    CHECK((app.presets & BLOAT_PRESET_RECOMMENDED) != 0);

    /* Apps kept in list for manual removal, excluded from "Check Recommended" */
    const char *kept_apps[] = {
        "Microsoft.WindowsCalculator",
        "Microsoft.WindowsCamera",
        "Microsoft.WindowsNotepad",
        "Microsoft.Paint",
        "Microsoft.Windows.Photos",
        "Microsoft.MicrosoftStickyNotes",
        "Microsoft.PowerAutomateDesktop",
        "Microsoft.ZuneMusic",
        "Microsoft.YourPhone",
        "MicrosoftWindows.CrossDevice",
        "Microsoft.RemoteDesktop",
        "MicrosoftCorporationII.Windows365",
    };
    for (size_t i = 0; i < sizeof kept_apps / sizeof kept_apps[0]; ++i) {
        memset(&app, 0, sizeof app);
        bloat_classify_package(kept_apps[i], false, false, &app);
        CHECK(app.in_catalog);
        CHECK(app.tier == BLOAT_TIER_OPTIONAL);
        CHECK((app.presets & BLOAT_PRESET_RECOMMENDED) == 0);
        CHECK((app.presets & BLOAT_PRESET_DEFAULT) == 0);
    }

    /* Key apps included in "Check Recommended" */
    const char *rec_apps[] = {
        "Clipchamp.Clipchamp",
        "Microsoft.Windows.DevHome",
        "Microsoft.BingSearch",
        "Microsoft.OneDrive",
        "Microsoft.OutlookForWindows",
        "Microsoft.ScreenSketch",
        "Microsoft.MSPaint",
        "Microsoft.GetHelp",
        "Microsoft.WindowsSoundRecorder",
        "Microsoft.GamingApp",
    };
    for (size_t i = 0; i < sizeof rec_apps / sizeof rec_apps[0]; ++i) {
        memset(&app, 0, sizeof app);
        bloat_classify_package(rec_apps[i], false, false, &app);
        CHECK(app.in_catalog);
        CHECK((app.presets & BLOAT_PRESET_RECOMMENDED) != 0);
    }
}

static void test_winget_list_merge(void) {
    const char *wg_sample =
        "Name                         Id                      Version      Source\r\n"
        "------------------------------------------------------------------------\r\n"
        "Git                          Git.Git                 2.47.1       winget\r\n"
        "Microsoft OneDrive           Microsoft.OneDrive      24.206.1013  winget\r\n"
        "Microsoft Copilot            XP9CXNGPPJ97XX          1.24112.118  msstore\r\n"
        "Microsoft Edge               Microsoft.Edge          131.0.2903   winget\r\n"
        "Microsoft Edge WebView2      Microsoft.EdgeWebView2  131.0.2903   winget\r\n";

    bloat_app_list list;
    bloat_app_list_init(&list);
    size_t added = bloat_merge_winget_list(wg_sample, &list);
    CHECK(added == 2);
    CHECK(list.count == 2);
    CHECK(list.items[0].method == BLOAT_METHOD_WINGET);
    CHECK(strcmp(list.items[0].name, "Microsoft.OneDrive") == 0);
    CHECK(strcmp(list.items[1].name, "XP9CXNGPPJ97XX") == 0);
    CHECK(list.items[1].tier == BLOAT_TIER_RECOMMENDED);

    /* Calling again should not duplicate */
    CHECK(bloat_merge_winget_list(wg_sample, &list) == 0);
    CHECK(list.count == 2);
    bloat_app_list_free(&list);

    /* Deduplicate XP9CXNGPPJ97XX if Microsoft.Copilot Appx is already present */
    bloat_app_list_init(&list);
    bloat_app existing;
    memset(&existing, 0, sizeof existing);
    snprintf(existing.name, sizeof existing.name, "Microsoft.Copilot");
    snprintf(existing.full_name, sizeof existing.full_name, "Microsoft.Copilot_1.0_x64__8wekyb3d8bbwe");
    bloat_classify_package(existing.name, false, false, &existing);
    bloat_app_list_push(&list, &existing);

    added = bloat_merge_winget_list(wg_sample, &list);
    CHECK(added == 1); /* OneDrive only; Copilot deduplicated and Edge excluded */
    bloat_app_list_free(&list);
}

static void test_appx_and_provisioned_json_parsing(void) {
    /* UTF-8 BOM + JSON array */
    const char *appx_json =
        "\xEF\xBB\xBF"
        "["
        "{\"Name\":\"Microsoft.BingNews\",\"PackageFullName\":\"Microsoft.BingNews_1.0_x64__8wekyb3d8bbwe\","
        "\"Publisher\":\"CN=Microsoft Corporation, O=Microsoft\",\"Version\":\"1.0\",\"InstallLocation\":\"C:\\\\Apps\\\\News\","
        "\"IsFramework\":false,\"IsResourcePackage\":false,\"NonRemovable\":false},"
        "{\"Name\":\"Microsoft.VCLibs.140.00\",\"PackageFullName\":\"Microsoft.VCLibs.140.00_14.0_x64__8wekyb3d8bbwe\","
        "\"Publisher\":\"CN=Microsoft Corporation\",\"Version\":\"14.0\",\"InstallLocation\":\"\","
        "\"IsFramework\":true,\"IsResourcePackage\":false,\"NonRemovable\":false}"
        "]";

    bloat_app_list list;
    bloat_app_list_init(&list);
    CHECK(bloat_parse_appx_json(appx_json, &list));
    CHECK(list.count == 2);
    CHECK(list.items[0].tier == BLOAT_TIER_RECOMMENDED);
    CHECK(strcmp(list.items[0].publisher, "Microsoft Corporation") == 0);
    CHECK(!list.items[0].is_provisioned);
    CHECK(list.items[1].tier == BLOAT_TIER_PROTECTED);

    /* Single object from PowerShell ConvertTo-Json (when only 1 provisioned package exists) */
    const char *prov_json =
        "{\"DisplayName\":\"Microsoft.BingNews\",\"PackageName\":\"Microsoft.BingNews_1.0_neutral_~_8wekyb3d8bbwe\"}";
    bloat_merge_provisioned_json(prov_json, &list);
    CHECK(list.items[0].is_provisioned);
    CHECK(strcmp(list.items[0].provisioned_name, "Microsoft.BingNews_1.0_neutral_~_8wekyb3d8bbwe") == 0);

    bloat_app_list_free(&list);
}

static void test_live_bloat_scan_fast(void) {
    bloat_service *svc = bloat_service_create();
    CHECK(svc != NULL);
    if (!svc) return;

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    bloat_service_request_apps_scan(svc);
    bloat_service_status st;
    memset(&st, 0, sizeof st);
    for (int wait = 0; wait < 1000; ++wait) {
        bloat_service_get_status(svc, &st);
        if ((st.apps_loaded || st.apps_error[0]) && !st.apps_busy) break;
        Sleep(5);
    }
    QueryPerformanceCounter(&t1);
    double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;

    CHECK(st.apps_loaded && !st.apps_busy);
    CHECK(st.apps_error[0] == '\0');
    CHECK(st.app_count > 0);

    bloat_app_list list;
    bloat_app_list_init(&list);
    CHECK(bloat_service_copy_apps(svc, &list));
    CHECK(list.count == st.app_count);
    for (size_t i = 0; i < list.count; ++i) {
        CHECK(list.items[i].name[0] != '\0');
        CHECK(list.items[i].full_name[0] != '\0');
    }
    printf("bloat_service full live scan: %.1f ms (%zu packages, %zu provisioned, %zu default bloat)\n",
           ms, st.app_count, st.provisioned_count, st.default_preset_count);

    bloat_app_list_free(&list);
    bloat_service_destroy(svc);
}

int main(void) {
    test_identifier_sanitization();
    test_publisher_and_classification();
    test_winget_list_merge();
    test_appx_and_provisioned_json_parsing();
    test_live_bloat_scan_fast();
    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed.\n", failures);
        return 1;
    }
    puts("All bloat tests passed.");
    return 0;
}
