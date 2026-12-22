#include "quicksettings_model.h"
#include "quicksettings_page.h"
#include "quicksettings_service.h"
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

static void test_model_catalogs_and_helpers(void) {
    /* Categories */
    for (int c = 0; c < QS_CAT_COUNT; ++c) {
        const char *lbl = qs_category_label((qs_category)c);
        const char *ic = qs_category_icon((qs_category)c);
        CHECK(lbl && lbl[0]);
        CHECK(ic && ic[0]);
    }

    /* Quick actions catalog integrity */
    size_t act_count = qs_quick_action_count();
    CHECK(act_count == QS_ACTION_COUNT);
    for (size_t i = 0; i < act_count; ++i) {
        const qs_quick_action_def *a = qs_quick_action_get(i);
        CHECK(a != NULL);
        CHECK(a->slug && a->slug[0]);
        CHECK(a->label && a->label[0]);
        CHECK(a->description && a->description[0]);
        CHECK(a->icon && a->icon[0]);
        CHECK(qs_quick_action_find(a->id) == a);
        if (a->needs_confirm) {
            CHECK(a->confirm_title && a->confirm_title[0]);
            CHECK(a->confirm_body && a->confirm_body[0]);
            CHECK(a->confirm_button && a->confirm_button[0]);
        }
        for (size_t j = i + 1; j < act_count; ++j) {
            const qs_quick_action_def *b = qs_quick_action_get(j);
            CHECK(a->id != b->id);
            CHECK(strcmp(a->slug, b->slug) != 0);
        }
    }
    CHECK(qs_quick_action_get(act_count) == NULL);

    /* Windows Settings & Classic Panels shortcuts catalog integrity */
    size_t sc_count = qs_shortcut_count();
    CHECK(sc_count >= 16);
    size_t win_settings = 0, classic_panels = 0;
    for (size_t i = 0; i < sc_count; ++i) {
        const qs_shortcut_def *sc = qs_shortcut_get(i);
        CHECK(sc != NULL);
        CHECK(sc->id && sc->id[0]);
        CHECK(sc->label && sc->label[0]);
        CHECK(sc->target && sc->target[0]);
        CHECK(sc->icon && sc->icon[0]);
        CHECK(sc->group && sc->group[0]);
        if (strcmp(sc->group, "Windows Settings") == 0) win_settings++;
        else classic_panels++;
        for (size_t j = i + 1; j < sc_count; ++j) {
            CHECK(strcmp(sc->id, qs_shortcut_get(j)->id) != 0);
        }
    }
    CHECK(win_settings >= 10);
    CHECK(classic_panels >= 5);
    CHECK(qs_shortcut_get(sc_count) == NULL);

    /* Timeout presets & formatting */
    CHECK(qs_screen_timeout_preset_count() >= 6);
    CHECK(qs_sleep_timeout_preset_count() >= 5);
    CHECK(qs_find_timeout_preset(qs_screen_timeout_presets(),
                                 qs_screen_timeout_preset_count(), 600) >= 0);
    CHECK(qs_find_timeout_preset(qs_screen_timeout_presets(),
                                 qs_screen_timeout_preset_count(), 0) >= 0);
    CHECK(qs_find_timeout_preset(qs_screen_timeout_presets(),
                                 qs_screen_timeout_preset_count(), 420) == -1);

    char tbuf[32];
    qs_format_timeout_label(0, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "Never") == 0);
    qs_format_timeout_label(45, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "45 sec") == 0);
    qs_format_timeout_label(60, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "1 minute") == 0);
    qs_format_timeout_label(420, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "7 minutes") == 0);
    qs_format_timeout_label(3600, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "1 hour") == 0);
    qs_format_timeout_label(7200, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "2 hours") == 0);
    qs_format_timeout_label(95, tbuf, sizeof tbuf);
    CHECK(strcmp(tbuf, "1m 35s") == 0);

    /* Clamping */
    CHECK(qs_clamp_percent(-10) == 0);
    CHECK(qs_clamp_percent(0) == 0);
    CHECK(qs_clamp_percent(57) == 57);
    CHECK(qs_clamp_percent(150) == 100);
    CHECK(qs_clamp_mouse_speed(0) == 1);
    CHECK(qs_clamp_mouse_speed(10) == 10);
    CHECK(qs_clamp_mouse_speed(99) == 20);
    CHECK(qs_clamp_scroll_lines(0) == 1);
    CHECK(qs_clamp_scroll_lines(3) == 3);
    CHECK(qs_clamp_scroll_lines(25) == 12);

    /* NumLock InitialKeyboardIndicators parsing & high-bit preservation */
    CHECK(!qs_parse_numlock_indicators(NULL));
    CHECK(!qs_parse_numlock_indicators(""));
    CHECK(!qs_parse_numlock_indicators("0"));
    CHECK(qs_parse_numlock_indicators("2"));
    CHECK(!qs_parse_numlock_indicators("2147483648"));
    CHECK(qs_parse_numlock_indicators("2147483650"));

    char ind[32];
    qs_format_numlock_indicators("2147483648", true, ind, sizeof ind);
    CHECK(strcmp(ind, "2147483650") == 0);
    CHECK(qs_parse_numlock_indicators(ind));
    qs_format_numlock_indicators("2147483650", false, ind, sizeof ind);
    CHECK(strcmp(ind, "2147483648") == 0);
    CHECK(!qs_parse_numlock_indicators(ind));
    qs_format_numlock_indicators("", true, ind, sizeof ind);
    CHECK(strcmp(ind, "2147483650") == 0);

    /* Search query matching */
    CHECK(qs_matches_query("", "Volume", "Audio", "sound"));
    CHECK(qs_matches_query("VOL", "Output Volume", NULL, NULL));
    CHECK(qs_matches_query("caffeine", "Keep Awake", "Prevent sleep", "caffeine awake"));
    CHECK(!qs_matches_query("bluetooth", "Mouse Speed", "Cursor", "pointer"));

    /* Brightness backend labels */
    CHECK(strcmp(qs_brightness_backend_label(QS_BRIGHTNESS_WMI), "Built-in Display") == 0);
    CHECK(strcmp(qs_brightness_backend_label(QS_BRIGHTNESS_DDCCI), "External Monitor (DDC/CI)") == 0);
    CHECK(strcmp(qs_brightness_backend_label(QS_BRIGHTNESS_NONE), "Unavailable") == 0);

    /* Shortcut target resolution (.cpl -> control.exe, .msc -> mmc.exe, .exe -> System32, URI -> URI) */
    qs_launch_spec spec;
    CHECK(qs_resolve_shortcut_target("ncpa.cpl", "C:\\Windows\\System32", &spec));
    CHECK(!spec.is_uri);
    CHECK(strcmp(spec.file, "C:\\Windows\\System32\\control.exe") == 0);
    CHECK(strcmp(spec.params, "ncpa.cpl") == 0);

    CHECK(qs_resolve_shortcut_target("mmsys.cpl", "C:\\Windows\\System32\\", &spec));
    CHECK(!spec.is_uri);
    CHECK(strcmp(spec.file, "C:\\Windows\\System32\\control.exe") == 0);
    CHECK(strcmp(spec.params, "mmsys.cpl") == 0);

    CHECK(qs_resolve_shortcut_target("devmgmt.msc", "C:\\Windows\\System32", &spec));
    CHECK(!spec.is_uri);
    CHECK(strcmp(spec.file, "C:\\Windows\\System32\\mmc.exe") == 0);
    CHECK(strcmp(spec.params, "\"C:\\Windows\\System32\\devmgmt.msc\"") == 0);

    CHECK(qs_resolve_shortcut_target("taskmgr.exe", "C:\\Windows\\System32", &spec));
    CHECK(!spec.is_uri);
    CHECK(strcmp(spec.file, "C:\\Windows\\System32\\taskmgr.exe") == 0);
    CHECK(spec.params[0] == '\0');

    CHECK(qs_resolve_shortcut_target("ms-settings:network-status", "C:\\Windows\\System32", &spec));
    CHECK(spec.is_uri);
    CHECK(strcmp(spec.file, "ms-settings:network-status") == 0);
    CHECK(spec.params[0] == '\0');

    CHECK(!qs_resolve_shortcut_target("", "C:\\Windows\\System32", &spec));
    CHECK(!qs_resolve_shortcut_target(NULL, "C:\\Windows\\System32", &spec));

    /* Every catalog shortcut resolves cleanly */
    for (size_t i = 0; i < sc_count; ++i) {
        const qs_shortcut_def *sc = qs_shortcut_get(i);
        CHECK(qs_resolve_shortcut_target(sc->target, "C:\\Windows\\System32", &spec));
        CHECK(spec.file[0] != '\0');
    }
}

static void test_live_scan_and_keep_awake(void) {
    qs_service *svc = qs_service_create();
    CHECK(svc != NULL);
    if (!svc) return;

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    qs_service_request_scan(svc);
    qs_service_status st;
    memset(&st, 0, sizeof st);
    for (int i = 0; i < 600; ++i) {
        qs_service_get_status(svc, &st);
        if (st.loaded && !st.scan_busy) break;
        Sleep(10);
    }
    QueryPerformanceCounter(&t1);
    double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;

    CHECK(st.loaded && !st.scan_busy);
    qs_snapshot snap;
    CHECK(qs_service_copy_snapshot(svc, &snap));
    CHECK(snap.audio_out_volume >= 0 && snap.audio_out_volume <= 100);
    CHECK(snap.audio_in_volume >= 0 && snap.audio_in_volume <= 100);
    CHECK(snap.mouse_speed >= 1 && snap.mouse_speed <= 20);
    CHECK(snap.scroll_lines >= 1 && snap.scroll_lines <= 12);
    CHECK(snap.power_plan_count <= QS_MAX_POWER_PLANS);
    if (snap.power_plan_count > 0) {
        CHECK(snap.active_power_plan_idx >= -1 &&
              snap.active_power_plan_idx < (int)snap.power_plan_count);
    }
    printf("quicksettings_service live scan: %.1f ms (plans=%zu, audio_out=%s %d%%, bright=%s)\n",
           ms, snap.power_plan_count,
           snap.audio_out_available ? "yes" : "no", snap.audio_out_volume,
           qs_brightness_backend_label(snap.brightness_backend));

    /* Exercise Keep Awake on and back off cleanly (process-local execution state only) */
    CHECK(qs_service_set_keep_awake(svc, true, true));
    for (int i = 0; i < 200; ++i) {
        qs_service_get_status(svc, &st);
        if (st.completed_seq == st.submitted_seq && st.keep_awake_active) break;
        Sleep(5);
    }
    CHECK(st.keep_awake_active);

    CHECK(qs_service_set_keep_awake(svc, false, true));
    for (int i = 0; i < 200; ++i) {
        qs_service_get_status(svc, &st);
        if (st.completed_seq == st.submitted_seq && !st.keep_awake_active) break;
        Sleep(5);
    }
    CHECK(!st.keep_awake_active);

    /* Drain generated toast events */
    qs_event ev;
    int ev_count = 0;
    while (qs_service_pop_event(svc, &ev)) {
        CHECK(ev.message[0] != '\0');
        ev_count++;
    }
    CHECK(ev_count >= 2);

    qs_service_destroy(svc);
}

static void test_page_headless_render(void) {
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .theme = CUI_THEME_LIGHT, .no_system_fonts = true });
    CHECK(ui != NULL);
    if (!ui) return;

    quicksettings_page_state page;
    quicksettings_page_init(&page, true);
    page.status.loaded = true;
    page.status.is_admin = false;

    /* Populate rich synthetic snapshot (laptop with battery, audio, DDC/CI brightness, custom timeout) */
    page.snap.audio_out_available = true;
    page.snap.audio_out_volume = 64;
    snprintf(page.snap.audio_out_name, sizeof page.snap.audio_out_name, "Speakers (Realtek Audio)");
    page.snap.audio_in_available = true;
    page.snap.audio_in_volume = 82;
    page.snap.audio_in_muted = true;
    snprintf(page.snap.audio_in_name, sizeof page.snap.audio_in_name, "USB Condenser Mic");
    page.snap.brightness_supported = true;
    page.snap.brightness_backend = QS_BRIGHTNESS_WMI;
    page.snap.brightness_level = 75;
    page.snap.has_battery = true;
    page.snap.on_ac_power = false;
    page.snap.battery_percent = 84;
    page.snap.power_plan_count = 2;
    page.snap.active_power_plan_idx = 0;
    snprintf(page.snap.power_plans[0].guid, sizeof page.snap.power_plans[0].guid,
             "381b4222-f694-41f0-9685-ff5bb260df2e");
    snprintf(page.snap.power_plans[0].name, sizeof page.snap.power_plans[0].name, "Balanced");
    page.snap.power_plans[0].is_active = true;
    snprintf(page.snap.power_plans[1].guid, sizeof page.snap.power_plans[1].guid,
             "8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c");
    snprintf(page.snap.power_plans[1].name, sizeof page.snap.power_plans[1].name, "High Performance");
    page.snap.screen_timeout_supported = true;
    page.snap.screen_timeout_ac_sec = 420; /* Custom non-preset value */
    page.snap.screen_timeout_dc_sec = 300;
    page.snap.sleep_timeout_supported = true;
    page.snap.sleep_timeout_ac_sec = 1800;
    page.snap.sleep_timeout_dc_sec = 900;
    page.snap.hibernation_supported = true;
    page.snap.hibernation_enabled = true;
    page.snap.hiberfile_bytes = 6ULL * 1024ULL * 1024ULL * 1024ULL;

    /* Render across wide/medium/narrow and Light/Dark themes */
    const float widths[] = { 1280.0f, 920.0f, 520.0f };
    for (int theme = 0; theme < 2; ++theme) {
        cui_set_theme(ui, theme == 0 ? CUI_THEME_LIGHT : CUI_THEME_DARK);
        for (int w = 0; w < 3; ++w) {
            cui_set_viewport(ui, widths[w], 800.0f, 1.0f);
            cui_begin_frame(ui, 0.016f);
            quicksettings_page_draw(&page, ui, NULL, widths[w] < 640.0f);
            cui_end_frame(ui);
        }
    }

    /* Sidebar badge reflects Keep Awake state */
    CHECK(quicksettings_page_sidebar_badge(&page) == NULL);
    page.snap.keep_awake = true;
    page.status.keep_awake_active = true;
    const char *badge = quicksettings_page_sidebar_badge(&page);
    CHECK(badge != NULL && strcmp(badge, "Awake") == 0);

    /* Render every category filter */
    cui_set_viewport(ui, 1240.0f, 800.0f, 1.0f);
    for (int c = 0; c < QS_CAT_COUNT; ++c) {
        page.active_category = (qs_category)c;
        cui_begin_frame(ui, 0.016f);
        quicksettings_page_draw(&page, ui, NULL, false);
        cui_end_frame(ui);
    }

    /* Render desktop mode with unavailable brightness & elevated admin state */
    page.active_category = QS_CAT_ALL;
    page.status.is_admin = true;
    page.snap.has_battery = false;
    page.snap.brightness_supported = false;
    page.snap.brightness_backend = QS_BRIGHTNESS_NONE;
    cui_begin_frame(ui, 0.016f);
    quicksettings_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    /* Render search hit and search miss states */
    snprintf(page.filter, sizeof page.filter, "taskbar");
    quicksettings_page_focus_search(&page);
    cui_begin_frame(ui, 0.016f);
    quicksettings_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    snprintf(page.filter, sizeof page.filter, "definitely-no-setting-xyz");
    cui_begin_frame(ui, 0.016f);
    quicksettings_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    /* Render loading spinner state */
    page.status.loaded = false;
    page.status.scan_busy = true;
    cui_begin_frame(ui, 0.016f);
    quicksettings_page_draw(&page, ui, NULL, false);
    cui_end_frame(ui);

    quicksettings_page_shutdown(&page);
    cui_destroy(ui);
}

int main(void) {
    test_model_catalogs_and_helpers();
    test_live_scan_and_keep_awake();
    test_page_headless_render();
    if (failures > 0) {
        fprintf(stderr, "%d test(s) failed.\n", failures);
        return 1;
    }
    puts("All quicksettings tests passed.");
    return 0;
}
