#ifndef WINKIT_QUICKSETTINGS_MODEL_H
#define WINKIT_QUICKSETTINGS_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    QS_CAT_ALL = 0,
    QS_CAT_AUDIO_DISPLAY,
    QS_CAT_APPEARANCE,
    QS_CAT_POWER,
    QS_CAT_EXPLORER,
    QS_CAT_INPUT,
    QS_CAT_SECURITY,
    QS_CAT_SYSTEM,
    QS_CAT_SHORTCUTS,
    QS_CAT_COUNT,
} qs_category;

typedef enum {
    QS_BRIGHTNESS_NONE = 0,
    QS_BRIGHTNESS_WMI,
    QS_BRIGHTNESS_DDCCI,
} qs_brightness_backend;

typedef enum {
    QS_SEARCH_HIDDEN = 0,
    QS_SEARCH_ICON   = 1,
    QS_SEARCH_BOX    = 2,
} qs_taskbar_search_mode;

typedef enum {
    QS_ACTION_LOCK_PC = 0,
    QS_ACTION_DISPLAY_OFF,
    QS_ACTION_SLEEP_PC,
    QS_ACTION_RESTART_EXPLORER,
    QS_ACTION_EMPTY_RECYCLE_BIN,
    QS_ACTION_FLUSH_DNS,
    QS_ACTION_CLEAR_CLIPBOARD,
    QS_ACTION_SNIPPING_TOOL,
    QS_ACTION_COUNT,
} qs_quick_action_id;

typedef struct {
    qs_quick_action_id id;
    const char *slug;
    const char *label;
    const char *description;
    const char *icon;
    const char *keywords;
    bool needs_confirm;
    const char *confirm_title;
    const char *confirm_body;
    const char *confirm_button;
} qs_quick_action_def;

typedef struct {
    const char *id;
    const char *label;
    const char *target;      /* ms-settings:... URI, .cpl, .msc, or executable */
    const char *icon;
    const char *group;       /* "Settings" or "Classic Tools" */
    const char *keywords;
} qs_shortcut_def;

typedef struct {
    uint32_t seconds;
    const char *label;
} qs_timeout_preset;

enum {
    QS_MAX_POWER_PLANS = 16,
};

typedef struct {
    char guid[48];
    char name[96];
    bool is_active;
} qs_power_plan;

typedef struct {
    /* Audio */
    bool audio_out_available;
    int audio_out_volume;        /* 0..100 */
    bool audio_out_muted;
    char audio_out_name[128];

    bool audio_in_available;
    int audio_in_volume;         /* 0..100 */
    bool audio_in_muted;
    char audio_in_name[128];

    /* Display brightness */
    bool brightness_supported;
    qs_brightness_backend brightness_backend;
    int brightness_level;        /* 0..100 */

    /* Appearance & Theme */
    bool apps_dark_mode;
    bool system_dark_mode;
    bool transparency_enabled;
    bool accent_on_taskbar;
    bool accent_on_titlebars;
    bool animations_enabled;

    /* Power & Sleep */
    qs_power_plan power_plans[QS_MAX_POWER_PLANS];
    size_t power_plan_count;
    int active_power_plan_idx;
    bool has_battery;
    bool on_ac_power;
    int battery_percent;         /* -1 if unknown / no battery */
    bool keep_awake;
    bool keep_display_awake;
    bool screen_timeout_supported;
    uint32_t screen_timeout_ac_sec;
    uint32_t screen_timeout_dc_sec;
    bool sleep_timeout_supported;
    uint32_t sleep_timeout_ac_sec;
    uint32_t sleep_timeout_dc_sec;
    bool fast_startup_enabled;
    bool hibernation_supported;
    bool hibernation_enabled;
    uint64_t hiberfile_bytes;

    /* Taskbar & File Explorer */
    bool taskbar_center;         /* true = Center (1), false = Left (0) */
    int taskbar_search_mode;     /* QS_SEARCH_HIDDEN / ICON / BOX */
    bool taskbar_autohide;
    bool taskbar_show_seconds;
    bool taskbar_end_task;
    bool show_file_extensions;
    bool show_hidden_files;
    bool show_protected_files;
    bool show_desktop_icons;
    bool explorer_compact_mode;

    /* Input & Productivity */
    int mouse_speed;             /* 1..20 (default 10) */
    bool mouse_acceleration;
    int scroll_lines;            /* 1..12 (default 3) */
    bool mouse_swap_buttons;
    bool window_snapping;
    bool clipboard_history;
    bool prtsc_snipping_tool;
    bool numlock_on_startup;

    /* Security & Remote Access (Antivirus & RDP) */
    bool antivirus_available;        /* Defender WMI/service detected */
    bool antivirus_enabled;          /* Real-Time Protection currently active */
    bool antivirus_service_enabled;  /* AMServiceEnabled (WinDefend running) */
    bool antivirus_tamper_protected; /* Tamper Protection enabled in Windows Security */
    bool antivirus_policy_disabled;  /* Disabled by HKLM\SOFTWARE\Policies\Microsoft\Windows Defender */
    bool antivirus_third_party;      /* Active third-party antivirus registered in SecurityCenter2 */
    char antivirus_product[128];     /* Active AV display name */

    bool rdp_enabled;                /* fDenyTSConnections == 0 */
    bool rdp_nla_enabled;            /* RDP-Tcp\UserAuthentication != 0 */
    bool rdp_service_running;        /* TermService currently running */
    bool rdp_service_installed;      /* TermService exists in SCM */
    bool rdp_home_edition;           /* Windows Home edition (no native RDP host) */
    uint32_t rdp_port;               /* RDP-Tcp\PortNumber (default 3389) */

    /* Notifications & System */
    bool notifications_enabled;
    bool lockscreen_notifications;
    bool game_mode_enabled;
    bool storage_sense_enabled;
    bool developer_mode_enabled;
    bool long_paths_enabled;
} qs_snapshot;

/* Initialize a snapshot with sane Windows defaults. */
void qs_snapshot_init(qs_snapshot *snap);

/* Category metadata */
const char *qs_category_label(qs_category cat);
const char *qs_category_icon(qs_category cat);

/* Quick Actions catalog */
size_t qs_quick_action_count(void);
const qs_quick_action_def *qs_quick_action_get(size_t index);
const qs_quick_action_def *qs_quick_action_find(qs_quick_action_id id);

/* Windows Settings & Control Panel shortcuts catalog */
size_t qs_shortcut_count(void);
const qs_shortcut_def *qs_shortcut_get(size_t index);

typedef struct {
    char file[260];
    char params[320];
    bool is_uri;
} qs_launch_spec;

/* Resolve a shortcut target (ms-settings:*, *.cpl, *.msc, *.exe) into executable + parameters. */
bool qs_resolve_shortcut_target(const char *target, const char *system_dir, qs_launch_spec *out);

/* Timeout preset tables & formatting helpers */
size_t qs_screen_timeout_preset_count(void);
const qs_timeout_preset *qs_screen_timeout_presets(void);
size_t qs_sleep_timeout_preset_count(void);
const qs_timeout_preset *qs_sleep_timeout_presets(void);
int qs_find_timeout_preset(const qs_timeout_preset *presets, size_t count, uint32_t seconds);
void qs_format_timeout_label(uint32_t seconds, char *out, size_t cap);

/* Pure value clamping & parsing helpers */
int qs_clamp_percent(int v);
int qs_clamp_mouse_speed(int v);
int qs_clamp_scroll_lines(int v);

/* Parse/update HKCU\Control Panel\Keyboard\InitialKeyboardIndicators preserving high bits. */
bool qs_parse_numlock_indicators(const char *raw_sz);
void qs_format_numlock_indicators(const char *existing_sz, bool enable_numlock, char *out, size_t cap);

/* Search matching helpers (case-insensitive substring match against label, description, keywords). */
bool qs_matches_query(const char *query, const char *title, const char *desc, const char *keywords);

/* Brightness backend display label */
const char *qs_brightness_backend_label(qs_brightness_backend backend);

/* Security & Remote Desktop classification helpers */
enum {
    QS_RDP_DEFAULT_PORT = 3389,
    QS_RDP_MIN_PORT     = 1,
    QS_RDP_MAX_PORT     = 65535,
};

bool qs_parse_rdp_port(const char *text, uint32_t *port_out);
bool qs_is_windows_home_edition(const char *edition_id);
bool qs_wsc_product_is_enabled(uint32_t product_state);
bool qs_is_defender_product_name(const char *display_name);

#endif /* WINKIT_QUICKSETTINGS_MODEL_H */
