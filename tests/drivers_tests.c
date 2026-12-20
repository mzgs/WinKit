#include "drivers_model.h"
#include "drivers_page.h"
#include "drivers_service.h"
#include <stdio.h>
#include <string.h>
#include <windows.h>

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static void test_classification_and_key_hardware(void) {
    CHECK(drivers_classify_device("Display", "PCI\\VEN_10DE&DEV_2684", "NVIDIA GeForce RTX 4090") == DRIVER_CAT_DISPLAY);
    CHECK(drivers_classify_device("Net", "PCI\\VEN_8086&DEV_2725", "Intel Wi-Fi 6E AX210") == DRIVER_CAT_NETWORK);
    CHECK(drivers_classify_device("MEDIA", "HDAUDIO\\FUNC_01&VEN_10EC", "Realtek High Definition Audio") == DRIVER_CAT_AUDIO);
    CHECK(drivers_classify_device("Bluetooth", "USB\\VID_8087&PID_0032", "Intel Wireless Bluetooth") == DRIVER_CAT_BLUETOOTH);
    CHECK(drivers_classify_device("DiskDrive", "SCSI\\DISK&VEN_NVME", "Samsung SSD 990 PRO") == DRIVER_CAT_STORAGE);
    CHECK(drivers_classify_device("USB", "PCI\\VEN_8086&DEV_7AE0", "USB xHCI Host Controller") == DRIVER_CAT_USB);
    CHECK(drivers_classify_device("Printer", "USBPRINT\\HP", "HP LaserJet") == DRIVER_CAT_PRINTER);
    CHECK(drivers_classify_device("System", "ACPI\\PNP0C02", "Motherboard resources") == DRIVER_CAT_SYSTEM);
    CHECK(drivers_classify_device("", "", "Unknown Wi-Fi Adapter") == DRIVER_CAT_NETWORK);

    CHECK(drivers_is_oem_inf("oem0.inf"));
    CHECK(drivers_is_oem_inf("OEM142.INF"));
    CHECK(!drivers_is_oem_inf("display.inf"));
    CHECK(!drivers_is_oem_inf("oem.inf"));
    CHECK(!drivers_is_oem_inf("oem12.sys"));

    driver_device gpu;
    memset(&gpu, 0, sizeof gpu);
    snprintf(gpu.device_class, sizeof gpu.device_class, "Display");
    snprintf(gpu.instance_id, sizeof gpu.instance_id, "PCI\\VEN_10DE&DEV_2684\\0001");
    gpu.category = DRIVER_CAT_DISPLAY;
    gpu.status = DRIVER_STATUS_OK;
    CHECK(drivers_compute_is_key_hardware(&gpu));

    driver_device cpu_core;
    memset(&cpu_core, 0, sizeof cpu_core);
    snprintf(cpu_core.device_class, sizeof cpu_core.device_class, "Processor");
    snprintf(cpu_core.instance_id, sizeof cpu_core.instance_id, "ACPI\\GENUINEINTEL_-_INTEL64\\0");
    cpu_core.category = DRIVER_CAT_SYSTEM;
    cpu_core.status = DRIVER_STATUS_OK;
    CHECK(!drivers_compute_is_key_hardware(&cpu_core));

    /* Missing/error devices must always be shown even if in System or SWD */
    cpu_core.status = DRIVER_STATUS_MISSING;
    cpu_core.problem_code = 28;
    CHECK(drivers_compute_is_key_hardware(&cpu_core));
}

static void test_match_updates(void) {
    driver_device_list devs;
    driver_update_list upds;
    driver_device_list_init(&devs);
    driver_update_list_init(&upds);

    driver_device d0;
    memset(&d0, 0, sizeof d0);
    snprintf(d0.name, sizeof d0.name, "Intel(R) Wi-Fi 6E AX210 160MHz");
    snprintf(d0.device_class, sizeof d0.device_class, "Net");
    snprintf(d0.version, sizeof d0.version, "22.250.1.2");
    snprintf(d0.date, sizeof d0.date, "2023-07-18");
    snprintf(d0.hardware_id, sizeof d0.hardware_id, "PCI\\VEN_8086&DEV_2725&SUBSYS_00248086&REV_1A");
    snprintf(d0.hardware_ids_all, sizeof d0.hardware_ids_all,
             "PCI\\VEN_8086&DEV_2725&SUBSYS_00248086&REV_1A\nPCI\\VEN_8086&DEV_2725&SUBSYS_00248086\nPCI\\VEN_8086&DEV_2725");
    d0.category = DRIVER_CAT_NETWORK;
    d0.is_present = true;
    d0.status = DRIVER_STATUS_OK;
    d0.matched_update_idx = -1;
    driver_device_list_push(&devs, &d0);

    driver_device d1;
    memset(&d1, 0, sizeof d1);
    snprintf(d1.name, sizeof d1.name, "PCI Simple Communications Controller");
    snprintf(d1.hardware_id, sizeof d1.hardware_id, "PCI\\VEN_8086&DEV_7AE8&SUBSYS_86941043");
    snprintf(d1.hardware_ids_all, sizeof d1.hardware_ids_all, "PCI\\VEN_8086&DEV_7AE8&SUBSYS_86941043");
    d1.category = DRIVER_CAT_SYSTEM;
    d1.is_present = true;
    d1.status = DRIVER_STATUS_MISSING;
    d1.problem_code = 28;
    d1.matched_update_idx = -1;
    driver_device_list_push(&devs, &d1);

    driver_update u0;
    memset(&u0, 0, sizeof u0);
    snprintf(u0.update_id, sizeof u0.update_id, "11111111-2222-3333-4444-555555555555");
    snprintf(u0.title, sizeof u0.title, "Intel - Net - 23.80.0.7");
    snprintf(u0.hardware_id, sizeof u0.hardware_id, "pci\\ven_8086&dev_2725&subsys_00248086");
    driver_update_list_push(&upds, &u0);

    /* Prefix match against missing device */
    driver_update u1;
    memset(&u1, 0, sizeof u1);
    snprintf(u1.update_id, sizeof u1.update_id, "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee");
    snprintf(u1.title, sizeof u1.title, "Intel - System - 2340.5.36.0");
    snprintf(u1.hardware_id, sizeof u1.hardware_id, "PCI\\VEN_8086&DEV_7AE8");
    driver_update_list_push(&upds, &u1);

    drivers_match_updates(&devs, &upds);

    CHECK(devs.items[0].status == DRIVER_STATUS_UPDATE_AVAILABLE);
    CHECK(devs.items[0].matched_update_idx == 0);
    CHECK(upds.items[0].matched_device_idx == 0);
    CHECK(strcmp(upds.items[0].installed_version, "22.250.1.2") == 0);
    CHECK(upds.items[0].category == DRIVER_CAT_NETWORK);

    /* Missing device stays MISSING while still linking the matched update */
    CHECK(devs.items[1].status == DRIVER_STATUS_MISSING);
    CHECK(devs.items[1].matched_update_idx == 1);
    CHECK(upds.items[1].matched_device_idx == 1);

    driver_device_list_free(&devs);
    driver_update_list_free(&upds);
}

static void test_pnputil_parser_and_crossref(void) {
    const char *sample =
        "Microsoft PnP Utility\r\n"
        "\r\n"
        "Published Name:     oem1.inf\r\n"
        "Original Name:      appleaudio_1884106b.inf\r\n"
        "Provider Name:      Apple\r\n"
        "Class Name:         Extensions\r\n"
        "Class GUID:         {e2f84ce7-8efa-411c-aa69-97454ca4cb57}\r\n"
        "Extension ID:       {0782725c-53e5-4667-ac1b-65061f3c4dfa}\r\n"
        "Driver Version:     09/13/2018 6.1.7100.0\r\n"
        "Signer Name:        Microsoft Windows Hardware Compatibility Publisher\r\n"
        "\r\n"
        "Published Name:     oem42.inf\r\n"
        "Original Name:      nv_dispi.inf\r\n"
        "Provider Name:      NVIDIA\r\n"
        "Class Name:         Display adapters\r\n"
        "Class GUID:         {4d36e968-e325-11ce-bfc1-08002be10318}\r\n"
        "Driver Version:     11/12/2025 32.0.15.6636\r\n"
        "Signer Name:        Microsoft Windows Hardware Compatibility Publisher\r\n";

    driver_store_list store;
    driver_store_list_init(&store);
    CHECK(drivers_parse_pnputil_enum(sample, &store));
    CHECK(store.count == 2);
    if (store.count == 2) {
        CHECK(strcmp(store.items[0].published_name, "oem1.inf") == 0);
        CHECK(strcmp(store.items[0].original_name, "appleaudio_1884106b.inf") == 0);
        CHECK(strcmp(store.items[0].provider, "Apple") == 0);
        CHECK(strcmp(store.items[0].class_name, "Extensions") == 0);
        CHECK(strcmp(store.items[0].date, "2018-09-13") == 0);
        CHECK(store.items[0].date_ymd == 20180913u);
        CHECK(strcmp(store.items[0].version, "6.1.7100.0") == 0);

        CHECK(strcmp(store.items[1].published_name, "oem42.inf") == 0);
        CHECK(strcmp(store.items[1].original_name, "nv_dispi.inf") == 0);
        CHECK(strcmp(store.items[1].provider, "NVIDIA") == 0);
        CHECK(strcmp(store.items[1].version, "32.0.15.6636") == 0);
    }

    driver_device_list devs;
    driver_device_list_init(&devs);
    driver_device gpu;
    memset(&gpu, 0, sizeof gpu);
    snprintf(gpu.inf_name, sizeof gpu.inf_name, "OEM42.INF");
    driver_device_list_push(&devs, &gpu);

    drivers_crossref_store_in_use(&devs, &store);
    CHECK(store.count == 2);
    if (store.count == 2) {
        CHECK(!store.items[0].in_use);
        CHECK(store.items[1].in_use);
    }
    driver_device_list_free(&devs);
    driver_store_list_free(&store);

    /* Localized non-English output fallback */
    const char *localized =
        "Yay\xc4\xb1mlanan Ad:       oem9.inf\n"
        "\xc3\x96zg\xc3\xbcn Ad:           netwtw10.inf\n"
        "Sa\xc4\x9flay\xc4\xb1" "c\xc4\xb1 Ad\xc4\xb1:       Intel\n"
        "S\xc4\xb1n\xc4\xb1" "f Ad\xc4\xb1:           Net\n"
        "S\xc4\xb1n\xc4\xb1" "f GUID:          {4d36e972-e325-11ce-bfc1-08002be10318}\n"
        "S\xc3\xbcr\xc3\xbc" "c\xc3\xbc S\xc3\xbcr\xc3\xbcm\xc3\xbc:     04/22/2025 23.120.0.3\n"
        "\xc4\xb0mzalayan Ad\xc4\xb1:       Microsoft Windows\n";
    driver_store_list_init(&store);
    CHECK(drivers_parse_pnputil_enum(localized, &store));
    CHECK(store.count == 1);
    if (store.count == 1) {
        CHECK(strcmp(store.items[0].published_name, "oem9.inf") == 0);
        CHECK(strcmp(store.items[0].original_name, "netwtw10.inf") == 0);
        CHECK(strcmp(store.items[0].provider, "Intel") == 0);
        CHECK(strcmp(store.items[0].date, "2025-04-22") == 0);
        CHECK(strcmp(store.items[0].version, "23.120.0.3") == 0);
    }
    driver_store_list_free(&store);
}

static void test_urls_versions_and_bytes(void) {
    char ver[64];
    CHECK(drivers_extract_version_from_title("Intel Corporation - Net - 23.80.0.7", ver, sizeof ver));
    CHECK(strcmp(ver, "23.80.0.7") == 0);
    CHECK(drivers_extract_version_from_title("NVIDIA - Display - 32.0.15.6636", ver, sizeof ver));
    CHECK(strcmp(ver, "32.0.15.6636") == 0);
    CHECK(!drivers_extract_version_from_title("Generic Driver Update 2025", ver, sizeof ver));

    char url[DRIVER_URL_MAX];
    CHECK(drivers_catalog_search_url("PCI\\VEN_10DE&DEV_2684", url, sizeof url));
    CHECK(strcmp(url, "https://www.catalog.update.microsoft.com/Search.aspx?q=PCI%5CVEN_10DE%26DEV_2684") == 0);

    char vendor[64];
    CHECK(drivers_vendor_support_url("PCI\\VEN_10DE&DEV_2684", "", "", vendor, sizeof vendor, url, sizeof url));
    CHECK(strcmp(vendor, "NVIDIA") == 0);
    CHECK(strstr(url, "nvidia.com") != NULL);

    CHECK(drivers_vendor_support_url("", "ASUSTeK COMPUTER INC.", "", vendor, sizeof vendor, url, sizeof url));
    CHECK(strcmp(vendor, "ASUS") == 0);
    CHECK(strstr(url, "asus.com") != NULL);

    /* Ensure "HP" doesn't false-positive inside "Graphics" */
    CHECK(!drivers_vendor_support_url("", "Standard Graphics", "", vendor, sizeof vendor, url, sizeof url));

    char sz[32];
    drivers_format_bytes(0, sz, sizeof sz);
    CHECK(sz[0] != '\0');
    drivers_format_bytes(1536, sz, sizeof sz);
    CHECK(strcmp(sz, "1.5 KB") == 0);
    drivers_format_bytes(15 * 1024 * 1024, sz, sizeof sz);
    CHECK(strcmp(sz, "15.0 MB") == 0);

    /* System URL population prefers discrete NVIDIA GPU over Intel integrated */
    driver_device_list devs;
    driver_device_list_init(&devs);
    driver_device igpu, dgpu;
    memset(&igpu, 0, sizeof igpu);
    memset(&dgpu, 0, sizeof dgpu);
    snprintf(igpu.name, sizeof igpu.name, "Intel UHD Graphics");
    snprintf(igpu.device_class, sizeof igpu.device_class, "Display");
    snprintf(igpu.hardware_id, sizeof igpu.hardware_id, "PCI\\VEN_8086&DEV_4680");
    snprintf(dgpu.name, sizeof dgpu.name, "NVIDIA GeForce RTX 4070");
    snprintf(dgpu.device_class, sizeof dgpu.device_class, "Display");
    snprintf(dgpu.hardware_id, sizeof dgpu.hardware_id, "PCI\\VEN_10DE&DEV_2786");
    driver_device_list_push(&devs, &igpu);
    driver_device_list_push(&devs, &dgpu);

    driver_system_info info;
    memset(&info, 0, sizeof info);
    snprintf(info.manufacturer, sizeof info.manufacturer, "Lenovo");
    drivers_populate_system_urls(&info, &devs);
    CHECK(strcmp(info.gpu_vendor, "NVIDIA") == 0);
    CHECK(strcmp(info.gpu_name, "NVIDIA GeForce RTX 4070") == 0);
    CHECK(strstr(info.oem_support_url, "lenovo.com") != NULL);
    driver_device_list_free(&devs);
}

static void test_live_local_scan_and_page_lifecycle(void) {
    drivers_service *svc = drivers_service_create();
    CHECK(svc != NULL);
    if (svc) {
        drivers_service_request_local_scan(svc);
        drivers_service_status st;
        bool loaded = false;
        for (int i = 0; i < 100; ++i) {
            Sleep(50);
            drivers_service_get_status(svc, &st);
            if (st.local_loaded && !st.local_busy) {
                loaded = true;
                break;
            }
        }
        CHECK(loaded);
        CHECK(st.device_count > 0);
        CHECK(st.local_error[0] == '\0');

        driver_device_list devs;
        driver_device_list_init(&devs);
        CHECK(drivers_service_copy_devices(svc, &devs));
        CHECK(devs.count == st.device_count);
        driver_device_list_free(&devs);

        drivers_service_destroy(svc);
    }

    drivers_page_state page;
    drivers_page_init(&page, true);
    CHECK(!page.create_restore_point);
    CHECK(drivers_page_sidebar_badge(&page) == NULL);

    /* Seed mock devices, updates, and store entries so all 3 tabs and activity bar render. */
    driver_device dev;
    memset(&dev, 0, sizeof dev);
    snprintf(dev.name, sizeof dev.name, "NVIDIA GeForce RTX 4090");
    snprintf(dev.device_class, sizeof dev.device_class, "Display");
    snprintf(dev.provider, sizeof dev.provider, "NVIDIA");
    snprintf(dev.version, sizeof dev.version, "32.0.15.6636");
    snprintf(dev.date, sizeof dev.date, "2025-11-12");
    dev.date_ymd = 20251112u;
    snprintf(dev.inf_name, sizeof dev.inf_name, "oem42.inf");
    dev.is_third_party = true;
    dev.is_key_hardware = true;
    snprintf(dev.instance_id, sizeof dev.instance_id, "PCI\\VEN_10DE&DEV_2684\\0001");
    snprintf(dev.hardware_id, sizeof dev.hardware_id, "PCI\\VEN_10DE&DEV_2684");
    dev.category = DRIVER_CAT_DISPLAY;
    dev.is_present = true;
    dev.status = DRIVER_STATUS_UPDATE_AVAILABLE;
    dev.matched_update_idx = 0;
    CHECK(driver_device_list_push(&page.devices, &dev));

    driver_update upd;
    memset(&upd, 0, sizeof upd);
    snprintf(upd.update_id, sizeof upd.update_id, "11111111-2222-3333-4444-555555555555");
    snprintf(upd.title, sizeof upd.title, "NVIDIA - Display - 32.0.15.7216");
    snprintf(upd.driver_model, sizeof upd.driver_model, "NVIDIA GeForce RTX 4090");
    snprintf(upd.driver_provider, sizeof upd.driver_provider, "NVIDIA");
    snprintf(upd.driver_version, sizeof upd.driver_version, "32.0.15.7216");
    snprintf(upd.driver_date, sizeof upd.driver_date, "2026-01-15");
    upd.driver_date_ymd = 20260115u;
    upd.download_bytes = 640ULL * 1024ULL * 1024ULL;
    upd.category = DRIVER_CAT_DISPLAY;
    upd.matched_device_idx = 0;
    snprintf(upd.matched_device_name, sizeof upd.matched_device_name, "NVIDIA GeForce RTX 4090");
    snprintf(upd.installed_version, sizeof upd.installed_version, "32.0.15.6636");
    CHECK(driver_update_list_push(&page.updates, &upd));

    driver_store_entry se;
    memset(&se, 0, sizeof se);
    snprintf(se.published_name, sizeof se.published_name, "oem42.inf");
    snprintf(se.original_name, sizeof se.original_name, "nv_dispi.inf");
    snprintf(se.provider, sizeof se.provider, "NVIDIA");
    snprintf(se.class_name, sizeof se.class_name, "Display adapters");
    snprintf(se.version, sizeof se.version, "32.0.15.6636");
    snprintf(se.date, sizeof se.date, "2025-11-12");
    se.date_ymd = 20251112u;
    se.in_use = true;
    CHECK(driver_store_list_push(&page.store, &se));

    const char *badge = drivers_page_sidebar_badge(&page);
    CHECK(badge != NULL && strcmp(badge, "1") == 0);

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    if (ui) {
        cui_set_reduced_motion(ui, true);
        drivers_service *saved_svc = page.service;
        page.service = NULL;
        page.status.local_loaded = true;
        page.status.wua_loaded = true;
        page.status.wua_status = WUA_STATUS_READY;
        page.status.key_device_count = 1;
        page.status.store_count = 1;

        const float widths[2] = { 1024.0f, 520.0f };
        const cui_theme_mode themes[2] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
        for (int t = 0; t < 2; ++t) {
            cui_set_theme(ui, themes[t]);
            for (int w = 0; w < 2; ++w) {
                cui_set_viewport(ui, widths[w], 700.0f, 1.0f);
                for (int tab = 0; tab < DRIVERS_TAB_COUNT; ++tab) {
                    page.active_tab = tab;
                    cui_begin_frame(ui, 1.0f / 60.0f);
                    drivers_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                    cui_end_frame(ui);
                }

                /* Exercise compact active progress/cancel bar (single & multi-job) */
                page.active_tab = DRIVERS_TAB_UPDATES;
                page.status.queue_running = true;
                page.status.queued_count = 0;
                page.job_count = 1;
                memset(page.jobs, 0, sizeof page.jobs[0] * 2);
                page.jobs[0].job_id = 1;
                page.jobs[0].kind = DRIVER_JOB_INSTALL_UPDATE;
                page.jobs[0].status = DRIVER_JOB_RUNNING;
                snprintf(page.jobs[0].target_id, sizeof page.jobs[0].target_id, "%s", upd.update_id);
                snprintf(page.jobs[0].name, sizeof page.jobs[0].name, "NVIDIA GeForce RTX 4090");
                cui_begin_frame(ui, 1.0f / 60.0f);
                drivers_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                cui_end_frame(ui);

                page.status.queued_count = 1;
                page.job_count = 2;
                page.jobs[1].job_id = 2;
                page.jobs[1].kind = DRIVER_JOB_BACKUP_ALL;
                page.jobs[1].status = DRIVER_JOB_QUEUED;
                snprintf(page.jobs[1].name, sizeof page.jobs[1].name, "Backup all third-party drivers");
                cui_begin_frame(ui, 1.0f / 60.0f);
                drivers_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                cui_end_frame(ui);

                page.status.queue_running = false;
                page.status.queued_count = 0;
                page.job_count = 0;
            }
        }
        page.service = saved_svc;
        cui_destroy(ui);
    }

    drivers_page_shutdown(&page);
}

int main(void) {
    test_classification_and_key_hardware();
    test_match_updates();
    test_pnputil_parser_and_crossref();
    test_urls_versions_and_bytes();
    test_live_local_scan_and_page_lifecycle();

    if (failures > 0) {
        fprintf(stderr, "drivers_tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("drivers_tests: all tests passed\n");
    return 0;
}
