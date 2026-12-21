#include "startup_model.h"
#include "startup_service.h"
#include "startup_page.h"
#include "winkit_common.h"
#include <cui/cui.h>
#include <yyjson.h>
#include <windows.h>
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

static void test_exe_extraction_and_cmd_builder(void) {
    char out[256];

    CHECK(startup_extract_exe_path("\"C:\\Program Files\\My App\\app.exe\" --minimized", out, sizeof out));
    CHECK(strcmp(out, "C:\\Program Files\\My App\\app.exe") == 0);

    CHECK(startup_extract_exe_path("C:\\Program Files\\Vendor\\Tool.exe /silent /tray", out, sizeof out));
    CHECK(strcmp(out, "C:\\Program Files\\Vendor\\Tool.exe") == 0);

    CHECK(startup_extract_exe_path("\\??\\C:\\Windows\\System32\\svchost.exe -k netsvcs", out, sizeof out));
    CHECK(strcmp(out, "C:\\Windows\\System32\\svchost.exe") == 0);

    CHECK(startup_extract_exe_path("  %SystemRoot%\\System32\\SecurityHealthSystray.exe  ", out, sizeof out));
    CHECK(strcmp(out, "%SystemRoot%\\System32\\SecurityHealthSystray.exe") == 0);

    CHECK(!startup_extract_exe_path("   ", out, sizeof out));
    CHECK(!startup_extract_exe_path(NULL, out, sizeof out));

    CHECK(startup_build_command_line("C:\\Program Files\\Foo\\bar.exe", "--tray", out, sizeof out));
    CHECK(strcmp(out, "\"C:\\Program Files\\Foo\\bar.exe\" --tray") == 0);

    CHECK(startup_build_command_line("C:\\Tools\\app.exe", "", out, sizeof out));
    CHECK(strcmp(out, "C:\\Tools\\app.exe") == 0);

    CHECK(startup_build_command_line("\"C:\\Program Files\\Foo\\bar.exe\"", "-q", out, sizeof out));
    CHECK(strcmp(out, "\"C:\\Program Files\\Foo\\bar.exe\" -q") == 0);
}

static void test_startup_approved_and_uwp(void) {
    uint8_t blob[12];
    startup_approved_build(true, 0, blob);
    CHECK(blob[0] == 0x02);
    CHECK(startup_approved_is_enabled(blob, sizeof blob));

    uint64_t ft = 0x01DB123456789ABCull;
    startup_approved_build(false, ft, blob);
    CHECK(blob[0] == 0x03);
    CHECK(!startup_approved_is_enabled(blob, sizeof blob));
    CHECK(blob[4] == 0xBC && blob[5] == 0x9A && blob[11] == 0x01);

    /* Alternate Windows Task Manager states */
    uint8_t enabled_alt[12] = { 0x06, 0, 0, 0 };
    uint8_t disabled_alt[12] = { 0x07, 0, 0, 0 };
    CHECK(startup_approved_is_enabled(enabled_alt, sizeof enabled_alt));
    CHECK(!startup_approved_is_enabled(disabled_alt, sizeof disabled_alt));

    /* UWP StartupTask states 0..4 */
    bool en = false, locked = false;
    startup_uwp_state_info(0, &en, &locked); CHECK(!en && !locked);
    startup_uwp_state_info(1, &en, &locked); CHECK(!en && !locked);
    startup_uwp_state_info(2, &en, &locked); CHECK(en && !locked);
    startup_uwp_state_info(3, &en, &locked); CHECK(!en && locked);
    startup_uwp_state_info(4, &en, &locked); CHECK(en && locked);
}

static void test_safety_guards_and_formatting(void) {
    CHECK(startup_is_protected_service("RpcSs"));
    CHECK(startup_is_protected_service("rpcss"));
    CHECK(startup_is_protected_service("WinDefend"));
    CHECK(startup_is_protected_service("EventLog"));
    CHECK(!startup_is_protected_service("MyCustomUpdaterSvc"));

    CHECK(startup_is_critical_process(0, "System Idle Process"));
    CHECK(startup_is_critical_process(4, "System"));
    CHECK(startup_is_critical_process(800, "lsass.exe"));
    CHECK(startup_is_critical_process(512, "CSRSS.EXE"));
    CHECK(!startup_is_critical_process(4242, "notepad.exe"));

    CHECK(startup_is_microsoft_publisher("Microsoft Corporation", ""));
    CHECK(startup_is_microsoft_publisher("", "\\Microsoft\\Windows\\UpdateOrchestrator"));
    CHECK(startup_is_microsoft_publisher("", "C:\\Windows\\System32\\svchost.exe"));
    CHECK(!startup_is_microsoft_publisher("Discord Inc.", "C:\\Users\\Me\\AppData\\Local\\Discord\\Update.exe"));

    char buf[64];
    startup_format_task_result(0, buf, sizeof buf);
    CHECK(strstr(buf, "Success") != NULL);
    startup_format_task_result(0x00041303u, buf, sizeof buf);
    CHECK(strstr(buf, "Never run") != NULL);
    startup_format_task_result(0x80070005u, buf, sizeof buf);
    CHECK(strstr(buf, "Access denied") != NULL);

    startup_format_cpu_time(0, buf, sizeof buf);
    CHECK(strcmp(buf, "0.0 s") == 0);
    startup_format_cpu_time(12500, buf, sizeof buf);
    CHECK(strcmp(buf, "12.5 s") == 0);
    startup_format_cpu_time(125000, buf, sizeof buf);
    CHECK(strcmp(buf, "2m 05s") == 0);
    startup_format_cpu_time(3720000, buf, sizeof buf);
    CHECK(strcmp(buf, "1h 02m") == 0);

    CHECK(startup_compute_cpu_percent(0, 1000000) == 0.0f);
    CHECK(startup_compute_cpu_percent(500000, 0) == 0.0f);
    float pct = startup_compute_cpu_percent(250000, 1000000);
    CHECK(pct > 24.9f && pct < 25.1f);
    CHECK(startup_compute_cpu_percent(2000000, 1000000) == 100.0f);

    startup_format_cpu_percent(0.0f, false, buf, sizeof buf);
    CHECK(strcmp(buf, "—") == 0);
    startup_format_cpu_percent(0.01f, true, buf, sizeof buf);
    CHECK(strcmp(buf, "0.0%") == 0);
    startup_format_cpu_percent(12.34f, true, buf, sizeof buf);
    CHECK(strcmp(buf, "12.3%") == 0);
    startup_format_cpu_percent(100.0f, true, buf, sizeof buf);
    CHECK(strcmp(buf, "100%") == 0);
}

static void test_json_snapshot_export(void) {
    startup_item_list startups;
    sched_task_list tasks;
    win_service_list services;
    win_process_list procs;
    startup_item_list_init(&startups);
    sched_task_list_init(&tasks);
    win_service_list_init(&services);
    win_process_list_init(&procs);

    startup_item si = {
        .id = "hkcu-run:SampleApp",
        .name = "SampleApp",
        .value_name = "SampleApp",
        .location = "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        .command = "\"C:\\Apps\\SampleApp.exe\" --tray",
        .target_path = "C:\\Apps\\SampleApp.exe",
        .publisher = "Sample Co",
        .source = STARTUP_SRC_HKCU_RUN,
        .enabled = true,
        .can_toggle = true,
        .can_delete = true,
        .sig_status = WINKIT_SIG_SIGNED_VALID,
        .sig_signer = "Sample Co LLC",
    };
    CHECK(startup_item_list_push(&startups, &si));

    sched_task_item ti = {
        .name = "SampleBackup",
        .folder_path = "\\",
        .full_path = "\\SampleBackup",
        .triggers = "Daily",
        .command = "C:\\Apps\\backup.exe",
        .state = SCHED_STATE_READY,
        .enabled = true,
        .sig_status = WINKIT_SIG_UNSIGNED,
    };
    CHECK(sched_task_list_push(&tasks, &ti));

    win_service_item sv = {
        .name = "SampleSvc",
        .display_name = "Sample Service",
        .state = SVC_STATE_RUNNING,
        .start_type = SVC_START_AUTO_DELAYED,
        .pid = 1234,
        .can_stop = true,
        .sig_status = WINKIT_SIG_INVALID,
        .sig_signer = "Untrusted Cert",
    };
    CHECK(win_service_list_push(&services, &sv));

    win_process_item pr = {
        .pid = 1234,
        .parent_pid = 500,
        .thread_count = 6,
        .working_set_bytes = 42 * 1024 * 1024,
        .name = "sample.exe",
        .image_path = "C:\\Apps\\sample.exe",
        .priority_class = ABOVE_NORMAL_PRIORITY_CLASS,
        .affinity_mask = 0x0Full,
        .system_affinity_mask = 0xFFull,
        .sig_status = WINKIT_SIG_SIGNED_VALID,
        .sig_signer = "Sample Co LLC",
    };
    CHECK(win_process_list_push(&procs, &pr));

    char *json = startup_export_snapshot_json(&startups, &tasks, &services, &procs);
    CHECK(json != NULL);
    if (json) {
        yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
        CHECK(doc != NULL);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            CHECK(yyjson_is_obj(root));
            yyjson_val *arr_s = yyjson_obj_get(root, "startup_entries");
            yyjson_val *arr_t = yyjson_obj_get(root, "scheduled_tasks");
            yyjson_val *arr_v = yyjson_obj_get(root, "services");
            yyjson_val *arr_p = yyjson_obj_get(root, "processes");
            CHECK(yyjson_arr_size(arr_s) == 1);
            CHECK(yyjson_arr_size(arr_t) == 1);
            CHECK(yyjson_arr_size(arr_v) == 1);
            CHECK(yyjson_arr_size(arr_p) == 1);

            yyjson_val *s0 = yyjson_arr_get_first(arr_s);
            CHECK(strcmp(yyjson_get_str(yyjson_obj_get(s0, "sig_status")), "Signed") == 0);
            CHECK(strcmp(yyjson_get_str(yyjson_obj_get(s0, "sig_signer")), "Sample Co LLC") == 0);
            CHECK(yyjson_get_bool(yyjson_obj_get(s0, "is_nonstandard")) == false);

            yyjson_val *t0 = yyjson_arr_get_first(arr_t);
            CHECK(strcmp(yyjson_get_str(yyjson_obj_get(t0, "sig_status")), "Unsigned") == 0);

            yyjson_val *v0 = yyjson_arr_get_first(arr_v);
            CHECK(strcmp(yyjson_get_str(yyjson_obj_get(v0, "sig_status")), "Invalid") == 0);
            CHECK(strcmp(yyjson_get_str(yyjson_obj_get(v0, "sig_signer")), "Untrusted Cert") == 0);

            yyjson_val *p0 = yyjson_arr_get_first(arr_p);
            CHECK(strcmp(yyjson_get_str(yyjson_obj_get(p0, "sig_status")), "Signed") == 0);
            CHECK(strcmp(yyjson_get_str(yyjson_obj_get(p0, "sig_signer")), "Sample Co LLC") == 0);
            CHECK(strcmp(yyjson_get_str(yyjson_obj_get(p0, "priority")), "Above Normal") == 0);
            CHECK(yyjson_get_uint(yyjson_obj_get(p0, "affinity_mask")) == 0x0Full);

            yyjson_doc_free(doc);
        }
        free(json);
    }

    startup_item_list_free(&startups);
    sched_task_list_free(&tasks);
    win_service_list_free(&services);
    win_process_list_free(&procs);
}

static void test_autorun_sources_and_winlogon_checks(void) {
    CHECK(strcmp(startup_source_short_label(STARTUP_SRC_WINLOGON), "Winlogon") == 0);
    CHECK(strcmp(startup_source_short_label(STARTUP_SRC_IFEO), "IFEO") == 0);
    CHECK(strcmp(startup_source_short_label(STARTUP_SRC_BHO), "BHO") == 0);

    CHECK(strstr(startup_source_label(STARTUP_SRC_WINLOGON), "Winlogon") != NULL);
    CHECK(strstr(startup_source_label(STARTUP_SRC_IFEO), "IFEO") != NULL);
    CHECK(strstr(startup_source_label(STARTUP_SRC_BHO), "Browser Helper Object") != NULL);

    CHECK(startup_source_is_machine(STARTUP_SRC_WINLOGON));
    CHECK(startup_source_is_machine(STARTUP_SRC_IFEO));
    CHECK(startup_source_is_machine(STARTUP_SRC_BHO));
    CHECK(startup_source_is_registry(STARTUP_SRC_WINLOGON));
    CHECK(startup_source_is_registry(STARTUP_SRC_IFEO));
    CHECK(startup_source_is_registry(STARTUP_SRC_BHO));
    CHECK(!startup_source_is_folder(STARTUP_SRC_WINLOGON));
    CHECK(!startup_source_is_folder(STARTUP_SRC_IFEO));
    CHECK(!startup_source_is_folder(STARTUP_SRC_BHO));
    CHECK(startup_source_is_advanced_autorun(STARTUP_SRC_WINLOGON));
    CHECK(startup_source_is_advanced_autorun(STARTUP_SRC_IFEO));
    CHECK(startup_source_is_advanced_autorun(STARTUP_SRC_BHO));
    CHECK(!startup_source_is_advanced_autorun(STARTUP_SRC_HKCU_RUN));

    /* Winlogon standard vs non-standard detection */
    CHECK(!startup_winlogon_is_nonstandard("Userinit", "C:\\Windows\\system32\\userinit.exe,"));
    CHECK(!startup_winlogon_is_nonstandard("Userinit", "C:\\Windows\\System32\\userinit.exe"));
    CHECK(!startup_winlogon_is_nonstandard("Userinit", "%SystemRoot%\\System32\\userinit.exe,"));
    CHECK(!startup_winlogon_is_nonstandard("Userinit", "userinit.exe,"));
    CHECK(startup_winlogon_is_nonstandard("Userinit", "C:\\Windows\\system32\\userinit.exe, C:\\evil.exe"));
    CHECK(startup_winlogon_is_nonstandard("Userinit", "C:\\Temp\\fake.exe"));
    CHECK(startup_winlogon_is_nonstandard("Userinit", "   "));

    CHECK(!startup_winlogon_is_nonstandard("Shell", "explorer.exe"));
    CHECK(!startup_winlogon_is_nonstandard("Shell", "C:\\Windows\\explorer.exe"));
    CHECK(!startup_winlogon_is_nonstandard("Shell", "%SystemRoot%\\explorer.exe"));
    CHECK(startup_winlogon_is_nonstandard("Shell", "explorer.exe, evil.exe"));
    CHECK(startup_winlogon_is_nonstandard("Shell", "cmd.exe"));
    CHECK(startup_winlogon_is_nonstandard("Shell", ""));

    CHECK(!startup_sig_is_unsigned(WINKIT_SIG_SIGNED_VALID));
    CHECK(!startup_sig_is_unsigned(WINKIT_SIG_UNKNOWN));
    CHECK(!startup_sig_is_unsigned(WINKIT_SIG_NOT_FOUND));
    CHECK(startup_sig_is_unsigned(WINKIT_SIG_UNSIGNED));
    CHECK(startup_sig_is_unsigned(WINKIT_SIG_INVALID));
}

static void test_priority_affinity_and_pid_tree(void) {
    /* Priority labels & mappings */
    CHECK(strcmp(startup_priority_class_label(IDLE_PRIORITY_CLASS), "Idle") == 0);
    CHECK(strcmp(startup_priority_class_label(BELOW_NORMAL_PRIORITY_CLASS), "Below Normal") == 0);
    CHECK(strcmp(startup_priority_class_label(NORMAL_PRIORITY_CLASS), "Normal") == 0);
    CHECK(strcmp(startup_priority_class_label(ABOVE_NORMAL_PRIORITY_CLASS), "Above Normal") == 0);
    CHECK(strcmp(startup_priority_class_label(HIGH_PRIORITY_CLASS), "High") == 0);
    CHECK(strcmp(startup_priority_class_label(REALTIME_PRIORITY_CLASS), "Realtime") == 0);
    CHECK(strcmp(startup_priority_class_label(0), "Unknown") == 0);

    CHECK(startup_priority_class_is_allowed(IDLE_PRIORITY_CLASS));
    CHECK(startup_priority_class_is_allowed(BELOW_NORMAL_PRIORITY_CLASS));
    CHECK(startup_priority_class_is_allowed(NORMAL_PRIORITY_CLASS));
    CHECK(startup_priority_class_is_allowed(ABOVE_NORMAL_PRIORITY_CLASS));
    CHECK(startup_priority_class_is_allowed(HIGH_PRIORITY_CLASS));
    CHECK(!startup_priority_class_is_allowed(REALTIME_PRIORITY_CLASS));
    CHECK(!startup_priority_class_is_allowed(0));

    for (int i = 0; i < 5; ++i) {
        uint32_t cls = startup_index_to_priority_class(i);
        CHECK(startup_priority_class_is_allowed(cls));
        CHECK(startup_priority_class_to_index(cls) == i);
    }

    /* Affinity validation & formatting */
    CHECK(startup_affinity_mask_is_valid(0x01ull, 0x0Full));
    CHECK(startup_affinity_mask_is_valid(0x0Full, 0x0Full));
    CHECK(startup_affinity_mask_is_valid(0x05ull, 0x0Full));
    CHECK(!startup_affinity_mask_is_valid(0x00ull, 0x0Full));
    CHECK(!startup_affinity_mask_is_valid(0x10ull, 0x0Full));
    CHECK(!startup_affinity_mask_is_valid(0x01ull, 0x00ull));
    CHECK(startup_affinity_mask_count_cores(0x00ull) == 0u);
    CHECK(startup_affinity_mask_count_cores(0x0Full) == 4u);
    CHECK(startup_affinity_mask_count_cores(0xA5ull) == 4u);

    char abuf[64];
    startup_format_affinity_mask(0x0Full, 0x0Full, abuf, sizeof abuf);
    CHECK(strcmp(abuf, "All 4 cores") == 0);
    startup_format_affinity_mask(0x03ull, 0x0Full, abuf, sizeof abuf);
    CHECK(strstr(abuf, "2 / 4 cores") != NULL);
    startup_format_affinity_mask(0x00ull, 0x0Full, abuf, sizeof abuf);
    CHECK(strcmp(abuf, "—") == 0);

    /* Pure descendant PID tree collector */
    static const startup_pid_node snap[] = {
        { .pid = 4,    .parent_pid = 0,   .name = "System" },
        { .pid = 100,  .parent_pid = 4,   .name = "launcher.exe" },
        { .pid = 200,  .parent_pid = 100, .name = "worker_a.exe" },
        { .pid = 201,  .parent_pid = 100, .name = "worker_b.exe" },
        { .pid = 300,  .parent_pid = 200, .name = "subtask.exe" },
        { .pid = 301,  .parent_pid = 100, .name = "lsass.exe" },     /* critical child -> skip */
        { .pid = 302,  .parent_pid = 301, .name = "under_crit.exe" },/* child of skipped -> skip */
        { .pid = 999,  .parent_pid = 100, .name = "winkit.exe" },    /* self_pid -> skip */
        { .pid = 500,  .parent_pid = 501, .name = "cycle_a.exe" },   /* cycle pair */
        { .pid = 501,  .parent_pid = 500, .name = "cycle_b.exe" },
    };
    size_t n_snap = sizeof snap / sizeof snap[0];
    uint32_t out[16];

    size_t got = startup_collect_descendant_pids(snap, n_snap, 100, 999, out, 16);
    CHECK(got == 4);
    if (got == 4) {
        /* Deepest descendant first, root last */
        CHECK(out[0] == 300);
        CHECK(out[3] == 100);
        bool has_200 = (out[1] == 200 || out[2] == 200);
        bool has_201 = (out[1] == 201 || out[2] == 201);
        CHECK(has_200 && has_201);
    }

    /* Cycle resistance */
    got = startup_collect_descendant_pids(snap, n_snap, 500, 999, out, 16);
    CHECK(got == 2);
    if (got == 2) {
        CHECK(out[0] == 501 && out[1] == 500);
    }

    /* Refuse critical root, self root, and missing PID */
    CHECK(startup_collect_descendant_pids(snap, n_snap, 4, 999, out, 16) == 0);
    CHECK(startup_collect_descendant_pids(snap, n_snap, 301, 999, out, 16) == 0);
    CHECK(startup_collect_descendant_pids(snap, n_snap, 999, 999, out, 16) == 0);
    CHECK(startup_collect_descendant_pids(snap, n_snap, 77777, 999, out, 16) == 0);
}

static void test_live_readonly_service_scan(void) {
    startup_service *svc = startup_service_create();
    CHECK(svc != NULL);
    if (!svc) return;

    startup_service_request_scan_all(svc);

    startup_service_status st;
    for (int i = 0; i < 150; ++i) {
        startup_service_get_status(svc, &st);
        if (st.startup_loaded && st.services_loaded && st.tasks_loaded && st.processes_loaded) {
            break;
        }
        Sleep(50);
    }

    CHECK(st.startup_loaded);
    CHECK(st.services_loaded);
    CHECK(st.tasks_loaded);
    CHECK(st.processes_loaded);

    /* Request a second process sample after a brief interval to verify live CPU % delta */
    uint64_t prev_pgen = st.processes_gen;
    Sleep(200);
    startup_service_request_scan_processes(svc);
    for (int i = 0; i < 60; ++i) {
        startup_service_get_status(svc, &st);
        if (st.processes_gen != prev_pgen && !st.processes_busy) break;
        Sleep(25);
    }
    CHECK(st.has_cpu_sample);
    CHECK(st.total_cpu_percent >= 0.0f && st.total_cpu_percent <= 100.0f);
    CHECK(st.system_affinity_mask != 0);
    CHECK(st.logical_cpu_count >= 1);

    startup_item_list startups;
    win_service_list svcs;
    win_process_list procs;
    sched_task_list tasks;
    startup_item_list_init(&startups);
    win_service_list_init(&svcs);
    win_process_list_init(&procs);
    sched_task_list_init(&tasks);

    CHECK(startup_service_copy_startups(svc, &startups));
    CHECK(startup_service_copy_services(svc, &svcs));
    CHECK(startup_service_copy_processes(svc, &procs));
    CHECK(startup_service_copy_tasks(svc, &tasks));
    CHECK(svcs.count > 10);
    CHECK(procs.count > 5);

    /* Verify Winlogon autoruns and signature verification populate on live Windows */
    bool found_winlogon = false;
    for (size_t i = 0; i < startups.count; ++i) {
        if (startups.items[i].source == STARTUP_SRC_WINLOGON) {
            found_winlogon = true;
            break;
        }
    }
    CHECK(found_winlogon);

    bool found_signed_svc = false;
    for (size_t i = 0; i < svcs.count; ++i) {
        if (svcs.items[i].sig_status == WINKIT_SIG_SIGNED_VALID) {
            found_signed_svc = true;
            break;
        }
    }
    CHECK(found_signed_svc);

    /* Ensure our own process is found, flagged as is_self, and has priority, affinity & signature */
    bool found_self = false;
    bool self_has_prio_aff_sig = false;
    DWORD my_pid = GetCurrentProcessId();
    for (size_t i = 0; i < procs.count; ++i) {
        if (procs.items[i].pid == my_pid) {
            found_self = procs.items[i].is_self;
            self_has_prio_aff_sig =
                procs.items[i].priority_class != 0 &&
                procs.items[i].affinity_mask != 0 &&
                startup_affinity_mask_is_valid(procs.items[i].affinity_mask,
                                               procs.items[i].system_affinity_mask) &&
                procs.items[i].sig_status != WINKIT_SIG_UNKNOWN;
            break;
        }
    }
    CHECK(found_self);
    CHECK(self_has_prio_aff_sig);

    startup_item_list_free(&startups);
    win_service_list_free(&svcs);
    win_process_list_free(&procs);
    sched_task_list_free(&tasks);
    startup_service_destroy(svc);
}

static void test_startup_page_headless_render(void) {
    startup_page_state page;
    startup_page_init(&page, true);

    page.status.is_admin = true;
    page.status.startup_loaded = true;
    page.status.tasks_loaded = true;
    page.status.services_loaded = true;
    page.status.processes_loaded = true;

    startup_item si = {
        .id = "hkcu-run:Discord",
        .name = "Discord",
        .value_name = "Discord",
        .location = "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        .command = "\"C:\\Users\\Test\\AppData\\Local\\Discord\\Update.exe\" --processStart Discord.exe",
        .target_path = "C:\\Users\\Test\\AppData\\Local\\Discord\\Update.exe",
        .publisher = "Discord Inc.",
        .source = STARTUP_SRC_HKCU_RUN,
        .enabled = true,
        .can_toggle = true,
        .can_delete = true,
    };
    startup_item si_missing = {
        .id = "hklm-run:OldTool",
        .name = "OldTool",
        .value_name = "OldTool",
        .location = "HKLM\\Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        .command = "C:\\Removed\\oldtool.exe",
        .target_path = "C:\\Removed\\oldtool.exe",
        .source = STARTUP_SRC_HKLM_RUN,
        .enabled = false,
        .can_toggle = true,
        .can_delete = true,
        .needs_admin = true,
        .target_missing = true,
    };
    startup_item_list_push(&page.startups, &si);
    startup_item_list_push(&page.startups, &si_missing);

    sched_task_item ti = {
        .name = "NightlySync",
        .folder_path = "\\UserTools",
        .full_path = "\\UserTools\\NightlySync",
        .author = "UserTools",
        .triggers = "Daily, At log on",
        .command = "C:\\Tools\\sync.exe",
        .arguments = "--quiet",
        .next_run = "2026-12-21 03:00",
        .last_run = "2026-12-20 03:00",
        .state = SCHED_STATE_READY,
        .enabled = true,
    };
    sched_task_list_push(&page.tasks, &ti);

    win_service_item sv = {
        .name = "Spooler",
        .display_name = "Print Spooler",
        .description = "Loads files to memory for later printing.",
        .binary_path = "C:\\Windows\\System32\\spoolsv.exe",
        .target_path = "C:\\Windows\\System32\\spoolsv.exe",
        .account = "LocalSystem",
        .publisher = "Microsoft Corporation",
        .state = SVC_STATE_RUNNING,
        .start_type = SVC_START_AUTO,
        .pid = 2120,
        .can_stop = true,
        .is_microsoft = true,
    };
    win_service_list_push(&page.services, &sv);

    win_process_item pr = {
        .pid = 2120,
        .parent_pid = 688,
        .thread_count = 14,
        .working_set_bytes = 28 * 1024 * 1024,
        .private_bytes = 19 * 1024 * 1024,
        .cpu_time_ms = 4200,
        .name = "spoolsv.exe",
        .image_path = "C:\\Windows\\System32\\spoolsv.exe",
        .publisher = "Microsoft Corporation",
        .hosted_services = "Spooler",
        .hosted_service_count = 1,
        .is_microsoft = true,
        .priority_class = NORMAL_PRIORITY_CLASS,
        .affinity_mask = 0x0Full,
        .system_affinity_mask = 0x0Full,
        .sig_status = WINKIT_SIG_SIGNED_VALID,
        .sig_signer = "Microsoft Windows",
    };
    win_process_list_push(&page.processes, &pr);

    CHECK(startup_page_sidebar_badge(&page) != NULL);
    CHECK(strcmp(startup_page_sidebar_badge(&page), "1") == 0);

    /* Add deeper autoruns & unsigned items after badge check to exercise new UI widgets */
    startup_item si_winlogon = {
        .id = "winlogon:Shell",
        .name = "Winlogon: Shell",
        .value_name = "Shell",
        .location = "HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon",
        .command = "explorer.exe, C:\\Temp\\hook.exe",
        .target_path = "C:\\Temp\\hook.exe",
        .source = STARTUP_SRC_WINLOGON,
        .enabled = true,
        .can_toggle = false,
        .can_delete = false,
        .needs_admin = true,
        .is_nonstandard = true,
        .sig_status = WINKIT_SIG_UNSIGNED,
    };
    startup_item si_ifeo = {
        .id = "ifeo:notepad.exe",
        .name = "IFEO: notepad.exe",
        .value_name = "notepad.exe",
        .location = "HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options\\notepad.exe",
        .command = "C:\\Tools\\dbg.exe",
        .target_path = "C:\\Tools\\dbg.exe",
        .source = STARTUP_SRC_IFEO,
        .enabled = true,
        .can_toggle = false,
        .can_delete = true,
        .needs_admin = true,
        .sig_status = WINKIT_SIG_INVALID,
        .sig_signer = "Bad Cert",
    };
    startup_item si_bho = {
        .id = "bho:{11111111-2222-3333-4444-555555555555}",
        .name = "Sample BHO",
        .value_name = "{11111111-2222-3333-4444-555555555555}",
        .location = "HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Browser Helper Objects",
        .command = "C:\\Program Files\\Sample\\bho.dll",
        .target_path = "C:\\Program Files\\Sample\\bho.dll",
        .source = STARTUP_SRC_BHO,
        .enabled = true,
        .can_toggle = false,
        .can_delete = true,
        .needs_admin = true,
        .sig_status = WINKIT_SIG_SIGNED_VALID,
        .sig_signer = "Sample Corp",
    };
    startup_item_list_push(&page.startups, &si_winlogon);
    startup_item_list_push(&page.startups, &si_ifeo);
    startup_item_list_push(&page.startups, &si_bho);

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    cui_set_reduced_motion(ui, true);

    static const float widths[] = { 1120.0f, 520.0f };
    static const cui_theme_mode themes[] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
    for (int t = 0; t < 2; ++t) {
        cui_set_theme(ui, themes[t]);
        for (int w = 0; w < 2; ++w) {
            cui_set_viewport(ui, widths[w], 760.0f, 1.0f);
            for (int tab = 0; tab < STARTUP_TAB_COUNT; ++tab) {
                page.active_tab = tab;
                cui_begin_frame(ui, 1.0f / 60.0f);
                startup_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                cui_end_frame(ui);
            }
        }
    }

    /* Render inspector sheets for all 4 kinds and the Add Startup modal */
    cui_set_viewport(ui, 1120.0f, 760.0f, 1.0f);
    page.inspector_open = true;
    page.inspect_kind = STARTUP_INSPECT_STARTUP;
    snprintf(page.inspect_key, sizeof page.inspect_key, "%s", si.id);
    cui_begin_frame(ui, 1.0f / 60.0f);
    startup_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.inspect_kind = STARTUP_INSPECT_TASK;
    snprintf(page.inspect_key, sizeof page.inspect_key, "%s", ti.full_path);
    cui_begin_frame(ui, 1.0f / 60.0f);
    startup_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.inspect_kind = STARTUP_INSPECT_SERVICE;
    snprintf(page.inspect_key, sizeof page.inspect_key, "%s", sv.name);
    cui_begin_frame(ui, 1.0f / 60.0f);
    startup_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    page.inspect_kind = STARTUP_INSPECT_PROCESS;
    page.inspect_pid = pr.pid;
    cui_begin_frame(ui, 1.0f / 60.0f);
    startup_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    /* Also exercise Unsigned Only filter across all 4 tabs and Winlogon inspector */
    page.inspector_open = true;
    page.inspect_kind = STARTUP_INSPECT_STARTUP;
    snprintf(page.inspect_key, sizeof page.inspect_key, "%s", si_winlogon.id);
    page.startup_unsigned_only = true;
    page.tasks_unsigned_only = true;
    page.services_unsigned_only = true;
    page.procs_unsigned_only = true;
    for (int tab = 0; tab < STARTUP_TAB_COUNT; ++tab) {
        page.active_tab = tab;
        cui_begin_frame(ui, 1.0f / 60.0f);
        startup_page_draw(&page, ui, NULL, false);
        cui_end_frame(ui);
    }

    page.inspector_open = false;
    page.add_dialog_open = true;
    snprintf(page.add_name, sizeof page.add_name, "TestApp");
    snprintf(page.add_exe, sizeof page.add_exe, "C:\\Program Files\\Test\\app.exe");
    cui_begin_frame(ui, 1.0f / 60.0f);
    startup_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    cui_destroy(ui);
    startup_page_shutdown(&page);
}

int main(void) {
    test_exe_extraction_and_cmd_builder();
    test_startup_approved_and_uwp();
    test_safety_guards_and_formatting();
    test_autorun_sources_and_winlogon_checks();
    test_priority_affinity_and_pid_tree();
    test_json_snapshot_export();
    test_live_readonly_service_scan();
    test_startup_page_headless_render();
    if (failures > 0) {
        fprintf(stderr, "startup_tests: %d failure(s)\n", failures);
        return 1;
    }
    puts("All startup tests passed.");
    return 0;
}
