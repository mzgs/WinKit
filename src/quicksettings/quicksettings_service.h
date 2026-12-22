#ifndef WINKIT_QUICKSETTINGS_SERVICE_H
#define WINKIT_QUICKSETTINGS_SERVICE_H

#include "quicksettings_model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct qs_service qs_service;

typedef enum {
    QS_EVENT_INFO = 0,
    QS_EVENT_SUCCESS,
    QS_EVENT_WARNING,
    QS_EVENT_ERROR,
} qs_event_level;

typedef struct {
    qs_event_level level;
    char message[256];
} qs_event;

typedef struct {
    bool is_admin;
    bool scan_busy;
    bool loaded;
    bool action_busy;
    bool keep_awake_active;
    uint64_t generation;
    uint64_t submitted_seq;
    uint64_t completed_seq;
} qs_service_status;

qs_service *qs_service_create(void);
void qs_service_destroy(qs_service *svc);

void qs_service_get_status(qs_service *svc, qs_service_status *out);
bool qs_service_is_busy(qs_service *svc);
bool qs_service_copy_snapshot(qs_service *svc, qs_snapshot *out);
bool qs_service_pop_event(qs_service *svc, qs_event *out);

/* Async live state scan */
void qs_service_request_scan(qs_service *svc);

/* Coalesced continuous slider controls */
void qs_service_set_audio_out_volume(qs_service *svc, int percent);
void qs_service_set_audio_in_volume(qs_service *svc, int percent);
void qs_service_set_brightness(qs_service *svc, int percent);
void qs_service_set_mouse_speed(qs_service *svc, int speed);
void qs_service_set_scroll_lines(qs_service *svc, int lines);

/* Discrete live setting setters (async, immediate apply) */
bool qs_service_set_audio_out_mute(qs_service *svc, bool muted);
bool qs_service_set_audio_in_mute(qs_service *svc, bool muted);
bool qs_service_set_apps_dark(qs_service *svc, bool dark);
bool qs_service_set_system_dark(qs_service *svc, bool dark);
bool qs_service_set_both_dark(qs_service *svc, bool dark);
bool qs_service_set_transparency(qs_service *svc, bool enabled);
bool qs_service_set_accent_taskbar(qs_service *svc, bool enabled);
bool qs_service_set_accent_titlebars(qs_service *svc, bool enabled);
bool qs_service_set_animations(qs_service *svc, bool enabled);

bool qs_service_set_power_plan(qs_service *svc, const char *guid_str, const char *plan_name);
bool qs_service_set_keep_awake(qs_service *svc, bool enable, bool keep_display);
bool qs_service_set_screen_timeout(qs_service *svc, bool on_battery, uint32_t seconds);
bool qs_service_set_sleep_timeout(qs_service *svc, bool on_battery, uint32_t seconds);
bool qs_service_set_fast_startup(qs_service *svc, bool enabled);
bool qs_service_set_hibernation(qs_service *svc, bool enabled);

bool qs_service_set_taskbar_center(qs_service *svc, bool center);
bool qs_service_set_taskbar_search(qs_service *svc, int mode);
bool qs_service_set_taskbar_autohide(qs_service *svc, bool autohide);
bool qs_service_set_taskbar_seconds(qs_service *svc, bool show);
bool qs_service_set_taskbar_end_task(qs_service *svc, bool enabled);
bool qs_service_set_show_file_ext(qs_service *svc, bool show);
bool qs_service_set_show_hidden(qs_service *svc, bool show);
bool qs_service_set_show_protected(qs_service *svc, bool show);
bool qs_service_set_show_desktop_icons(qs_service *svc, bool show);
bool qs_service_set_explorer_compact(qs_service *svc, bool compact);

bool qs_service_set_mouse_accel(qs_service *svc, bool enabled);
bool qs_service_set_mouse_swap(qs_service *svc, bool swapped);
bool qs_service_set_window_snapping(qs_service *svc, bool enabled);
bool qs_service_set_clipboard_history(qs_service *svc, bool enabled);
bool qs_service_set_prtsc_snip(qs_service *svc, bool enabled);
bool qs_service_set_numlock_startup(qs_service *svc, bool enabled);

bool qs_service_set_notifications(qs_service *svc, bool enabled);
bool qs_service_set_lockscreen_notifs(qs_service *svc, bool enabled);
bool qs_service_set_game_mode(qs_service *svc, bool enabled);
bool qs_service_set_storage_sense(qs_service *svc, bool enabled);
bool qs_service_set_dev_mode(qs_service *svc, bool enabled);
bool qs_service_set_rdp(qs_service *svc, bool enabled);
bool qs_service_set_rdp_nla(qs_service *svc, bool require_nla);
bool qs_service_set_rdp_port(qs_service *svc, uint32_t port);
bool qs_service_set_antivirus(qs_service *svc, bool enabled);
bool qs_service_set_long_paths(qs_service *svc, bool enabled);

/* Quick actions & Windows Settings / Control Panel shortcuts */
bool qs_service_run_action(qs_service *svc, qs_quick_action_id action_id);
bool qs_service_open_shortcut(qs_service *svc, const char *label, const char *target);

#endif /* WINKIT_QUICKSETTINGS_SERVICE_H */
