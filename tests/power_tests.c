#include "power_model.h"
#include "power_service.h"
#include "power_page.h"
#include "winkit_common.h"
#include <cui/cui.h>
#include <yyjson.h>
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static bool approx_eq(float a, float b, float eps) {
    return fabsf(a - b) <= eps;
}

static void test_guid_and_plan_helpers(void) {
    power_guid g = {
        0x381b4222u, 0xf694u, 0x41f0u,
        { 0x96u, 0x85u, 0xffu, 0x5bu, 0xb2u, 0x60u, 0xdfu, 0x2eu }
    };
    char buf[48] = { 0 };
    CHECK(power_format_guid(&g, buf, sizeof buf));
    CHECK(strcmp(buf, "381b4222-f694-41f0-9685-ff5bb260df2e") == 0);
    CHECK(!power_format_guid(&g, buf, 16)); /* Too small */

    power_guid parsed;
    CHECK(power_parse_guid("381B4222-F694-41F0-9685-FF5BB260DF2E", &parsed));
    CHECK(power_guid_equals(&g, &parsed));

    CHECK(power_parse_guid("  {381b4222-f694-41f0-9685-ff5bb260df2e}  ", &parsed));
    CHECK(power_guid_equals(&g, &parsed));

    CHECK(!power_parse_guid("{381b4222-f694-41f0-9685-ff5bb260df2e", &parsed));
    CHECK(!power_parse_guid("not-a-guid", &parsed));
    CHECK(!power_parse_guid("381b4222-f694-41f0-9685-ff5bb260df2g", &parsed));
    CHECK(!power_parse_guid("", &parsed));
    CHECK(!power_parse_guid(NULL, &parsed));

    CHECK(power_is_builtin_scheme_guid("381b4222-f694-41f0-9685-ff5bb260df2e"));
    CHECK(power_is_builtin_scheme_guid("8C5E7FDA-E8BF-4A96-9A85-A6E23A8C635C"));
    CHECK(power_is_builtin_scheme_guid("a1841308-3541-4fab-bc81-f71556f20b4a"));
    CHECK(!power_is_builtin_scheme_guid("e9a42b02-d5df-448d-aa00-03f14749eb61"));

    CHECK(power_is_ultimate_scheme("e9a42b02-d5df-448d-aa00-03f14749eb61", "Custom"));
    CHECK(power_is_ultimate_scheme("11111111-2222-3333-4444-555555555555", "Ultimate Performance"));
    CHECK(!power_is_ultimate_scheme("381b4222-f694-41f0-9685-ff5bb260df2e", "Balanced"));

    /* Timeout conversions & labels */
    CHECK(power_seconds_to_minutes(0) == 0);
    CHECK(power_seconds_to_minutes(30) == 1);
    CHECK(power_seconds_to_minutes(600) == 10);
    CHECK(power_minutes_to_seconds(0) == 0);
    CHECK(power_minutes_to_seconds(15) == 900);

    char tbuf[32];
    power_format_timeout_min(0, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "Never") == 0);
    power_format_timeout_min(15, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "15 min") == 0);
    power_format_timeout_min(60, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "1 hr") == 0);
    power_format_timeout_min(90, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "1h 30m") == 0);

    /* Boost mode & lid action mapping */
    CHECK(power_boost_mode_to_ui_index(0) == 0);
    CHECK(power_boost_mode_to_ui_index(1) == 1);
    CHECK(power_boost_mode_to_ui_index(2) == 2);
    CHECK(power_boost_mode_to_ui_index(4) == 3);
    CHECK(power_boost_mode_from_ui_index(0) == 0);
    CHECK(power_boost_mode_from_ui_index(1) == 1);
    CHECK(power_boost_mode_from_ui_index(2) == 2);
    CHECK(power_boost_mode_from_ui_index(3) == 4);
    CHECK(strcmp(power_boost_mode_label(4), "Efficient Aggressive") == 0);
    CHECK(strcmp(power_lid_action_label(0), "Do nothing") == 0);
    CHECK(strcmp(power_lid_action_label(1), "Sleep") == 0);
    CHECK(strcmp(power_lid_action_label(2), "Hibernate") == 0);
    CHECK(strcmp(power_lid_action_label(3), "Shut down") == 0);
}

static void test_battery_health_and_chemistry(void) {
    char chem[48];
    power_format_chemistry("LION", chem, sizeof chem);
    CHECK(strcmp(chem, "Lithium-Ion (Li-Ion)") == 0);
    power_format_chemistry("LiP ", chem, sizeof chem);
    CHECK(strcmp(chem, "Lithium-Polymer (Li-Po)") == 0);
    power_format_chemistry("LiFe", chem, sizeof chem);
    CHECK(strcmp(chem, "Lithium Iron Phosphate (LiFePO4)") == 0);
    power_format_chemistry("NiMH", chem, sizeof chem);
    CHECK(strcmp(chem, "Nickel-Metal Hydride (NiMH)") == 0);
    power_format_chemistry("NiCd", chem, sizeof chem);
    CHECK(strcmp(chem, "Nickel-Cadmium (NiCd)") == 0);
    power_format_chemistry("PbAc", chem, sizeof chem);
    CHECK(strcmp(chem, "Lead-Acid (PbAc)") == 0);
    power_format_chemistry("XYZ1", chem, sizeof chem);
    CHECK(strcmp(chem, "XYZ1") == 0);
    power_format_chemistry("   ", chem, sizeof chem);
    CHECK(strcmp(chem, "Unknown") == 0);
    power_format_chemistry(NULL, chem, sizeof chem);
    CHECK(strcmp(chem, "Unknown") == 0);

    /* Normal battery wear math + charge % + estimated runtime */
    power_battery_info bat;
    memset(&bat, 0, sizeof bat);
    bat.present = true;
    bat.battery_count = 1;
    bat.ac_status = POWER_AC_OFFLINE;
    bat.is_discharging = true;
    snprintf(bat.chemistry_raw, sizeof bat.chemistry_raw, "LION");
    bat.design_capacity_mwh = 50000;
    bat.full_charged_capacity_mwh = 42500;
    bat.has_current_charge = true;
    bat.current_charge_mwh = 21250;
    bat.has_rate = true;
    bat.rate_mw = -10625; /* Should estimate exactly 2.0h = 7200s */

    power_compute_battery_metrics(&bat);
    CHECK(bat.has_health);
    CHECK(approx_eq(bat.health_pct, 85.0f, 0.05f));
    CHECK(approx_eq(bat.wear_pct, 15.0f, 0.05f));
    CHECK(bat.has_charge_pct);
    CHECK(approx_eq(bat.charge_pct, 50.0f, 0.05f));
    CHECK(bat.has_estimated_time);
    CHECK(bat.estimated_seconds == 7200u);
    CHECK(strcmp(bat.chemistry_label, "Lithium-Ion (Li-Ion)") == 0);
    CHECK(strcmp(power_battery_health_grade(bat.health_pct, bat.has_health), "Good") == 0);
    CHECK(strcmp(power_battery_status_label(&bat), "Discharging") == 0);

    /* Over-capacity brand-new battery clamps cleanly to 100% health / 0% wear */
    memset(&bat, 0, sizeof bat);
    bat.present = true;
    bat.design_capacity_mwh = 50000;
    bat.full_charged_capacity_mwh = 51800;
    power_compute_battery_metrics(&bat);
    CHECK(bat.has_health);
    CHECK(approx_eq(bat.health_pct, 100.0f, 0.01f));
    CHECK(approx_eq(bat.wear_pct, 0.0f, 0.01f));
    CHECK(strcmp(power_battery_health_grade(bat.health_pct, bat.has_health), "Excellent") == 0);

    /* Degraded battery */
    memset(&bat, 0, sizeof bat);
    bat.present = true;
    bat.design_capacity_mwh = 60000;
    bat.full_charged_capacity_mwh = 30000;
    power_compute_battery_metrics(&bat);
    CHECK(bat.has_health);
    CHECK(approx_eq(bat.health_pct, 50.0f, 0.05f));
    CHECK(approx_eq(bat.wear_pct, 50.0f, 0.05f));
    CHECK(strcmp(power_battery_health_grade(bat.health_pct, bat.has_health), "Degraded") == 0);

    /* Relative capacity -> no mWh health */
    memset(&bat, 0, sizeof bat);
    bat.present = true;
    bat.capacity_relative = true;
    bat.design_capacity_mwh = 100;
    bat.full_charged_capacity_mwh = 95;
    power_compute_battery_metrics(&bat);
    CHECK(!bat.has_health);

    /* Duration formatting */
    char dur[32];
    power_format_duration(0, dur, sizeof dur);
    CHECK(strcmp(dur, "—") == 0);
    power_format_duration(30, dur, sizeof dur);
    CHECK(strcmp(dur, "< 1m") == 0);
    power_format_duration(2700, dur, sizeof dur);
    CHECK(strcmp(dur, "45m") == 0);
    power_format_duration(7200, dur, sizeof dur);
    CHECK(strcmp(dur, "2h") == 0);
    power_format_duration(9300, dur, sizeof dur);
    CHECK(strcmp(dur, "2h 35m") == 0);
}

static void test_powercfg_parsers(void) {
    /* 1. powercfg /requests with active blockers */
    const char *req_sample =
        "DISPLAY:\r\n"
        "[PROCESS] \\Device\\HarddiskVolume3\\Program Files\\Google\\Chrome\\Application\\chrome.exe\r\n"
        "Video Wake Lock\r\n"
        "\r\n"
        "SYSTEM:\r\n"
        "[DRIVER] Realtek High Definition Audio (HDAUDIO\\FUNC_01&VEN_10EC)\r\n"
        "An audio stream is currently in use.\r\n"
        "[SERVICE] \\Device\\HarddiskVolume3\\Windows\\System32\\svchost.exe (wuauserv)\r\n"
        "Windows Update\r\n"
        "\r\n"
        "AWAYMODE:\r\n"
        "None.\r\n"
        "\r\n"
        "EXECUTION:\r\n"
        "[PROCESS] \\Device\\HarddiskVolume3\\Tools\\backup.exe\r\n"
        "Backup job active\r\n"
        "\r\n"
        "PERFBOOST:\r\n"
        "[DRIVER] Legacy Kernel Caller\r\n"
        "Power Manager\r\n"
        "\r\n"
        "ACTIVELOCKSCREEN:\r\n"
        "None.\r\n";

    power_request_list reqs;
    power_request_list_init(&reqs);
    bool needs_admin = true;
    size_t n = power_parse_requests(req_sample, &reqs, &needs_admin);
    CHECK(!needs_admin);
    CHECK(n == 5);
    CHECK(reqs.count == 5);
    if (reqs.count == 5) {
        CHECK(reqs.items[0].category == POWER_REQ_DISPLAY);
        CHECK(strcmp(reqs.items[0].caller_type, "PROCESS") == 0);
        CHECK(strcmp(reqs.items[0].short_name, "chrome.exe") == 0);
        CHECK(strcmp(reqs.items[0].reason, "Video Wake Lock") == 0);

        CHECK(reqs.items[1].category == POWER_REQ_SYSTEM);
        CHECK(strcmp(reqs.items[1].caller_type, "DRIVER") == 0);
        CHECK(strstr(reqs.items[1].short_name, "Realtek") != NULL);
        CHECK(strcmp(reqs.items[1].reason, "An audio stream is currently in use.") == 0);

        CHECK(reqs.items[2].category == POWER_REQ_SYSTEM);
        CHECK(strcmp(reqs.items[2].caller_type, "SERVICE") == 0);
        CHECK(strcmp(reqs.items[2].short_name, "svchost.exe (wuauserv)") == 0);
        CHECK(strcmp(reqs.items[2].reason, "Windows Update") == 0);

        CHECK(reqs.items[3].category == POWER_REQ_EXECUTION);
        CHECK(strcmp(reqs.items[3].short_name, "backup.exe") == 0);

        CHECK(reqs.items[4].category == POWER_REQ_PERFBOOST);
        CHECK(strcmp(reqs.items[4].short_name, "Legacy Kernel Caller") == 0);
    }

    /* powercfg /requests needing admin */
    const char *req_admin =
        "This command requires administrator privileges and must be executed from an elevated command prompt.\r\n";
    n = power_parse_requests(req_admin, &reqs, &needs_admin);
    CHECK(needs_admin);
    CHECK(n == 0);
    CHECK(reqs.count == 0);

    /* powercfg /requests all None */
    const char *req_none =
        "DISPLAY:\nNone.\n\nSYSTEM:\nNone.\n\nAWAYMODE:\nNone.\n\nEXECUTION:\nNone.\n\nPERFBOOST:\nNone.\n";
    n = power_parse_requests(req_none, &reqs, &needs_admin);
    CHECK(!needs_admin);
    CHECK(n == 0);
    power_request_list_free(&reqs);

    /* 2. powercfg /waketimers */
    const char *timers_sample =
        "Timer set by [SERVICE] \\Device\\HarddiskVolume3\\Windows\\System32\\svchost.exe (SystemEventsBroker) expires at 2:59:30 AM on 12/21/2026.\r\n"
        "  Reason: Windows will execute 'NT TASK\\Microsoft\\Windows\\UpdateOrchestrator\\Schedule Wake To Work' scheduled task.\r\n"
        "Timer set by [PROCESS] \\Device\\HarddiskVolume3\\Program Files\\Backup\\sync.exe expires at 4:00:00 AM on 12/22/2026.\r\n"
        "  Reason: Scheduled nightly backup.\r\n";

    power_waketimer_list timers;
    power_waketimer_list_init(&timers);
    n = power_parse_waketimers(timers_sample, &timers);
    CHECK(n == 2);
    CHECK(timers.count == 2);
    if (timers.count == 2) {
        CHECK(strcmp(timers.items[0].owner_type, "SERVICE") == 0);
        CHECK(strcmp(timers.items[0].short_name, "svchost.exe (SystemEventsBroker)") == 0);
        CHECK(strcmp(timers.items[0].expires_at, "2:59:30 AM on 12/21/2026") == 0);
        CHECK(strstr(timers.items[0].reason, "UpdateOrchestrator") != NULL);

        CHECK(strcmp(timers.items[1].owner_type, "PROCESS") == 0);
        CHECK(strcmp(timers.items[1].short_name, "sync.exe") == 0);
        CHECK(strcmp(timers.items[1].expires_at, "4:00:00 AM on 12/22/2026") == 0);
        CHECK(strcmp(timers.items[1].reason, "Scheduled nightly backup.") == 0);
    }

    n = power_parse_waketimers("There are no active wake timers in the system.\r\n", &timers);
    CHECK(n == 0);
    CHECK(timers.count == 0);
    power_waketimer_list_free(&timers);

    /* 3. powercfg /lastwake */
    power_lastwake_info lw;
    CHECK(power_parse_lastwake("Wake History Count - 0\r\n", &lw));
    CHECK(lw.history_count == 0);
    CHECK(strstr(lw.summary, "No wake events") != NULL);

    const char *lw_dev =
        "Wake History Count - 1\r\n"
        "Wake History [0]\r\n"
        "  Wake Source Count - 1\r\n"
        "  Wake Source [0]\r\n"
        "    Type: Device\r\n"
        "    Instance Path: PCI\\VEN_8086&DEV_A36D\\3&11583659&0&A0\r\n"
        "    Friendly Name: Intel(R) USB 3.1 eXtensible Host Controller\r\n"
        "    Description: USB xHCI Compliant Host Controller\r\n"
        "    Manufacturer: Generic USB xHCI Host Controller\r\n";
    CHECK(power_parse_lastwake(lw_dev, &lw));
    CHECK(lw.history_count == 1);
    CHECK(lw.source_count == 1);
    CHECK(strcmp(lw.source_type, "Device") == 0);
    CHECK(strcmp(lw.friendly_name, "Intel(R) USB 3.1 eXtensible Host Controller") == 0);
    CHECK(strcmp(lw.description, "USB xHCI Compliant Host Controller") == 0);
    CHECK(strcmp(lw.manufacturer, "Generic USB xHCI Host Controller") == 0);
    CHECK(strstr(lw.summary, "Intel(R) USB 3.1") != NULL);

    const char *lw_btn =
        "Wake History Count - 1\n"
        "Wake History [0]\n"
        "  Wake Source Count - 1\n"
        "  Wake Source [0]\n"
        "    Type: Fixed Feature\n"
        "    Power Button\n";
    CHECK(power_parse_lastwake(lw_btn, &lw));
    CHECK(strcmp(lw.source_type, "Fixed Feature") == 0);
    CHECK(strcmp(lw.friendly_name, "Power Button") == 0);
    CHECK(strstr(lw.summary, "Power Button") != NULL);

    /* 4. powercfg /devicequery wake_armed */
    const char *armed_sample =
        "Aquantia AQtion 10Gbit Network Adapter\r\n"
        "HID Keyboard Device (001)\r\n"
        "HID-compliant mouse\r\n"
        "HID-compliant mouse\r\n"
        "\r\n";
    power_wake_device_list devs;
    power_wake_device_list_init(&devs);
    n = power_parse_wake_armed(armed_sample, &devs);
    CHECK(n == 3);
    CHECK(devs.count == 3);
    if (devs.count == 3) {
        CHECK(strcmp(devs.items[0].name, "Aquantia AQtion 10Gbit Network Adapter") == 0);
        CHECK(strcmp(devs.items[1].name, "HID Keyboard Device (001)") == 0);
        CHECK(strcmp(devs.items[2].name, "HID-compliant mouse") == 0);
    }

    n = power_parse_wake_armed("NONE\r\n", &devs);
    CHECK(n == 0);
    CHECK(devs.count == 0);
    power_wake_device_list_free(&devs);

    /* Device name validation */
    CHECK(power_is_safe_device_name("Intel(R) Ethernet Connection (7) I219-V"));
    CHECK(power_is_safe_device_name("HID Keyboard Device #2"));
    CHECK(!power_is_safe_device_name("Bad\"Quote"));
    CHECK(!power_is_safe_device_name("Bad\nNewline"));
    CHECK(!power_is_safe_device_name(""));
    CHECK(!power_is_safe_device_name(NULL));
}

static void test_json_snapshot_export(void) {
    power_plan_list plans;
    power_request_list reqs;
    power_waketimer_list timers;
    power_wake_device_list devs;
    power_plan_list_init(&plans);
    power_request_list_init(&reqs);
    power_waketimer_list_init(&timers);
    power_wake_device_list_init(&devs);

    power_plan_item p1 = {
        .guid = "381b4222-f694-41f0-9685-ff5bb260df2e",
        .name = "Balanced",
        .description = "Automatically balances performance with energy consumption.",
        .is_active = true,
        .is_builtin = true,
    };
    power_plan_list_push(&plans, &p1);

    power_plan_settings st = {
        .valid = true,
        .scheme_guid = "381b4222-f694-41f0-9685-ff5bb260df2e",
        .scheme_name = "Balanced",
        .has_display_timeout = true,
        .display_timeout_ac_min = 10,
        .display_timeout_dc_min = 5,
        .has_sleep_timeout = true,
        .sleep_timeout_ac_min = 30,
        .sleep_timeout_dc_min = 15,
        .has_cpu_max = true,
        .cpu_max_ac_pct = 100,
        .cpu_max_dc_pct = 85,
        .has_cpu_min = true,
        .cpu_min_ac_pct = 5,
        .cpu_min_dc_pct = 5,
        .has_boost_mode = true,
        .boost_mode_ac = 2,
        .boost_mode_dc = 4,
        .has_lid_action = true,
        .lid_action_ac = 1,
        .lid_action_dc = 1,
    };

    power_battery_info bat;
    memset(&bat, 0, sizeof bat);
    bat.present = true;
    bat.battery_count = 1;
    bat.ac_status = POWER_AC_ONLINE;
    bat.is_charging = true;
    snprintf(bat.name, sizeof bat.name, "DELL 4GVMP");
    snprintf(bat.manufacturer, sizeof bat.manufacturer, "SMP");
    snprintf(bat.chemistry_raw, sizeof bat.chemistry_raw, "LiP ");
    bat.design_capacity_mwh = 56000;
    bat.full_charged_capacity_mwh = 50400;
    bat.has_cycle_count = true;
    bat.cycle_count = 88;
    bat.has_current_charge = true;
    bat.current_charge_mwh = 40320;
    bat.has_rate = true;
    bat.rate_mw = 24500;
    bat.has_voltage = true;
    bat.voltage_mv = 12350;
    power_compute_battery_metrics(&bat);

    power_lastwake_info lw;
    power_parse_lastwake("Wake History Count - 0\n", &lw);

    power_request_item r1 = {
        .category = POWER_REQ_DISPLAY,
        .caller_type = "PROCESS",
        .caller = "\\Device\\HarddiskVolume3\\chrome.exe",
        .short_name = "chrome.exe",
        .reason = "Video playback",
    };
    power_request_list_push(&reqs, &r1);

    power_waketimer_item t1 = {
        .owner_type = "SERVICE",
        .owner = "svchost.exe (SystemEventsBroker)",
        .short_name = "svchost.exe (SystemEventsBroker)",
        .expires_at = "3:00:00 AM on 12/21/2026",
        .reason = "Maintenance",
    };
    power_waketimer_list_push(&timers, &t1);

    power_wake_device_item d1 = { .name = "HID Keyboard Device" };
    power_wake_device_list_push(&devs, &d1);

    char *json = power_export_snapshot_json(&plans, &st, true, &bat, &lw, &reqs, &timers, &devs);
    CHECK(json != NULL);
    if (json) {
        yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
        CHECK(doc != NULL);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            CHECK(yyjson_get_int(yyjson_obj_get(root, "schema_version")) == 1);
            CHECK(yyjson_get_bool(yyjson_obj_get(root, "hibernation_enabled")) == true);

            yyjson_val *jp = yyjson_obj_get(root, "power_plans");
            CHECK(yyjson_arr_size(jp) == 1);

            yyjson_val *js = yyjson_obj_get(root, "active_plan_settings");
            CHECK(yyjson_get_uint(yyjson_obj_get(js, "display_timeout_ac_min")) == 10);
            CHECK(strcmp(yyjson_get_str(yyjson_obj_get(js, "boost_mode_dc")), "Efficient Aggressive") == 0);

            yyjson_val *jb = yyjson_obj_get(root, "battery");
            CHECK(yyjson_get_bool(yyjson_obj_get(jb, "present")) == true);
            CHECK(approx_eq((float)yyjson_get_real(yyjson_obj_get(jb, "health_pct")), 90.0f, 0.05f));
            CHECK(approx_eq((float)yyjson_get_real(yyjson_obj_get(jb, "wear_pct")), 10.0f, 0.05f));
            CHECK(yyjson_get_uint(yyjson_obj_get(jb, "cycle_count")) == 88);

            yyjson_val *jw = yyjson_obj_get(root, "sleep_and_wake");
            CHECK(yyjson_arr_size(yyjson_obj_get(jw, "requests")) == 1);
            CHECK(yyjson_arr_size(yyjson_obj_get(jw, "wake_timers")) == 1);
            CHECK(yyjson_arr_size(yyjson_obj_get(jw, "wake_armed_devices")) == 1);

            yyjson_doc_free(doc);
        }
        free(json);
    }

    power_plan_list_free(&plans);
    power_request_list_free(&reqs);
    power_waketimer_list_free(&timers);
    power_wake_device_list_free(&devs);
}

static void test_live_readonly_service_scan(void) {
    /* Direct reusable battery query helper must succeed cleanly without crashing */
    power_battery_info direct_bat;
    bool has_bat = power_query_battery_health(&direct_bat);
    CHECK(direct_bat.present == has_bat);

    /* Service lifecycle + lazy worker + full read-only scan */
    power_service *svc = power_service_create(NULL);
    CHECK(svc != NULL);
    CHECK(!power_service_is_busy(svc));

    power_service_request_scan_all(svc);

    power_service_status st;
    bool completed = false;
    for (int i = 0; i < 200; ++i) {
        power_service_get_status(svc, &st);
        if (st.plans_loaded && st.battery_loaded && st.wake_loaded && !power_service_is_busy(svc)) {
            completed = true;
            break;
        }
        Sleep(50);
    }
    CHECK(completed);

    power_plan_list plans;
    power_plan_list_init(&plans);
    power_plan_settings settings;
    CHECK(power_service_copy_plans(svc, &plans));
    CHECK(power_service_copy_settings(svc, &settings));
    CHECK(plans.count >= 1);
    CHECK(settings.valid);

    bool found_active = false;
    for (size_t i = 0; i < plans.count; ++i) {
        if (plans.items[i].is_active) found_active = true;
    }
    CHECK(found_active);

    power_plan_list_free(&plans);
    power_service_destroy(svc);
}

static void test_power_page_headless_render(void) {
    power_page_state page;
    power_page_init(&page, true, NULL);
    CHECK(page.screenshot_mode);
    CHECK(!power_service_is_busy(page.service));

    /* Populate realistic state covering plans, laptop battery, and wake diagnostics */
    page.status.plans_loaded = true;
    page.status.battery_loaded = true;
    page.status.wake_loaded = true;
    page.status.hibernation_supported = true;
    page.status.hibernation_enabled = true;
    page.status.hiberfile_bytes = 6ULL * 1024ULL * 1024ULL * 1024ULL;
    page.status.is_admin = false;
    page.status.requests_requires_admin = true;

    power_plan_item p1 = {
        .guid = "381b4222-f694-41f0-9685-ff5bb260df2e",
        .name = "Balanced",
        .description = "Automatically balances performance with energy consumption.",
        .is_active = true,
        .is_builtin = true,
    };
    power_plan_item p2 = {
        .guid = "8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c",
        .name = "High performance",
        .description = "Favors performance, but may use more energy.",
        .is_active = false,
        .is_builtin = true,
    };
    power_plan_item p3 = {
        .guid = "11223344-5566-7788-99aa-bbccddeeff00",
        .name = "Ultimate Performance",
        .description = "Provides ultimate performance on higher end PCs.",
        .is_active = false,
        .is_builtin = false,
        .is_ultimate = true,
    };
    power_plan_list_push(&page.plans, &p1);
    power_plan_list_push(&page.plans, &p2);
    power_plan_list_push(&page.plans, &p3);

    page.settings = (power_plan_settings){
        .valid = true,
        .scheme_guid = "381b4222-f694-41f0-9685-ff5bb260df2e",
        .scheme_name = "Balanced",
        .has_display_timeout = true,
        .display_timeout_ac_min = 10,
        .display_timeout_dc_min = 5,
        .has_sleep_timeout = true,
        .sleep_timeout_ac_min = 30,
        .sleep_timeout_dc_min = 15,
        .has_cpu_max = true,
        .cpu_max_ac_pct = 100,
        .cpu_max_dc_pct = 90,
        .has_cpu_min = true,
        .cpu_min_ac_pct = 5,
        .cpu_min_dc_pct = 5,
        .has_boost_mode = true,
        .boost_mode_ac = 2,
        .boost_mode_dc = 4,
        .has_lid_action = true,
        .lid_action_ac = 1,
        .lid_action_dc = 1,
    };
    page.draft_settings = page.settings;
    page.draft_initialized = true;

    memset(&page.battery, 0, sizeof page.battery);
    page.battery.present = true;
    page.battery.battery_count = 1;
    page.battery.ac_status = POWER_AC_OFFLINE;
    page.battery.is_discharging = true;
    snprintf(page.battery.name, sizeof page.battery.name, "LGC 01AV490");
    snprintf(page.battery.manufacturer, sizeof page.battery.manufacturer, "LGC");
    snprintf(page.battery.chemistry_raw, sizeof page.battery.chemistry_raw, "LION");
    page.battery.design_capacity_mwh = 57000;
    page.battery.full_charged_capacity_mwh = 51300;
    page.battery.has_cycle_count = true;
    page.battery.cycle_count = 142;
    page.battery.has_current_charge = true;
    page.battery.current_charge_mwh = 38475;
    page.battery.has_rate = true;
    page.battery.rate_mw = -12500;
    page.battery.has_voltage = true;
    page.battery.voltage_mv = 11840;
    power_compute_battery_metrics(&page.battery);

    const char *badge = power_page_sidebar_badge(&page);
    CHECK(badge != NULL && strcmp(badge, "75%") == 0);

    power_parse_lastwake(
        "Wake History Count - 1\n"
        "Wake History [0]\n"
        "  Wake Source Count - 1\n"
        "  Wake Source [0]\n"
        "    Type: Device\n"
        "    Friendly Name: USB Root Hub\n",
        &page.lastwake);

    power_wake_device_item d1 = { .name = "Intel(R) Wi-Fi 6 AX201" };
    power_wake_device_list_push(&page.wake_devices, &d1);

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    static const float widths[] = { 1120.0f, 520.0f };
    static const cui_theme_mode themes[] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
    for (int t = 0; t < 2; ++t) {
        cui_set_theme(ui, themes[t]);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], 760.0f, 1.0f);
            for (int tab = 0; tab < POWER_TAB_COUNT; ++tab) {
                page.active_tab = tab;
                cui_begin_frame(ui, 1.0f / 60.0f);
                power_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                cui_end_frame(ui);
            }
        }
    }

    /* Also test desktop (no battery) mode + active requests + wake timers + activity bar */
    page.battery.present = false;
    page.battery.ac_status = POWER_AC_ONLINE;
    CHECK(power_page_sidebar_badge(&page) == NULL);

    page.status.is_admin = true;
    page.status.requests_requires_admin = false;
    page.status.action_busy = true;
    snprintf(page.status.active_action_label, sizeof page.status.active_action_label,
             "Applying power plan settings");
    CHECK(strcmp(power_page_sidebar_badge(&page), "1") == 0);

    power_request_item r1 = {
        .category = POWER_REQ_SYSTEM,
        .caller_type = "PROCESS",
        .caller = "\\Device\\HarddiskVolume3\\app.exe",
        .short_name = "app.exe",
        .reason = "Active render",
    };
    power_request_list_push(&page.requests, &r1);

    power_waketimer_item t1 = {
        .owner_type = "SERVICE",
        .owner = "svchost.exe (wuauserv)",
        .short_name = "svchost.exe (wuauserv)",
        .expires_at = "3:00 AM",
        .reason = "Windows Update",
    };
    power_waketimer_list_push(&page.timers, &t1);
    page.lastwake_raw_open = true;

    cui_set_viewport(ui, 1120.0f, 760.0f, 1.0f);
    for (int tab = 0; tab < POWER_TAB_COUNT; ++tab) {
        page.active_tab = tab;
        cui_begin_frame(ui, 1.0f / 60.0f);
        power_page_draw(&page, ui, NULL, false);
        cui_end_frame(ui);
    }

    /* Ensure screenshot_mode never kicked off background worker */
    CHECK(!page.initial_scan_started);
    CHECK(!power_service_is_busy(page.service));

    cui_destroy(ui);
    power_page_shutdown(&page);
}

int main(void) {
    test_guid_and_plan_helpers();
    test_battery_health_and_chemistry();
    test_powercfg_parsers();
    test_json_snapshot_export();
    test_live_readonly_service_scan();
    test_power_page_headless_render();

    if (failures > 0) {
        fprintf(stderr, "power_tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("All power & battery tests passed.");
    return 0;
}
