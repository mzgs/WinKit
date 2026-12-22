#include "quicksettings_model.h"
#include "winkit_common.h"
#include <cui/cui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void qs_snapshot_init(qs_snapshot *snap) {
    if (!snap) return;
    memset(snap, 0, sizeof *snap);
    snap->active_power_plan_idx = -1;
    snap->battery_percent = -1;
    snap->on_ac_power = true;
    snap->keep_display_awake = true;
    snap->animations_enabled = true;
    snap->show_desktop_icons = true;
    snap->taskbar_center = true;
    snap->taskbar_search_mode = QS_SEARCH_BOX;
    snap->mouse_speed = 10;
    snap->mouse_acceleration = true;
    snap->scroll_lines = 3;
    snap->window_snapping = true;
    snap->rdp_nla_enabled = true;
    snap->rdp_port = 3389;
    snap->notifications_enabled = true;
    snap->lockscreen_notifications = true;
    snap->game_mode_enabled = true;
    snap->screen_timeout_ac_sec = 600;
    snap->screen_timeout_dc_sec = 300;
    snap->sleep_timeout_ac_sec = 1800;
    snap->sleep_timeout_dc_sec = 900;
}

const char *qs_category_label(qs_category cat) {
    switch (cat) {
    case QS_CAT_ALL:           return "All";
    case QS_CAT_AUDIO_DISPLAY: return "Audio & Display";
    case QS_CAT_APPEARANCE:    return "Appearance";
    case QS_CAT_POWER:         return "Power";
    case QS_CAT_EXPLORER:      return "Taskbar";
    case QS_CAT_INPUT:         return "Input";
    case QS_CAT_SECURITY:      return "Security";
    case QS_CAT_SYSTEM:        return "System";
    case QS_CAT_SHORTCUTS:     return "Shortcuts";
    default:                   return "Quick Settings";
    }
}

const char *qs_category_icon(qs_category cat) {
    switch (cat) {
    case QS_CAT_ALL:           return CUI_ICON_LAYOUT_DASHBOARD;
    case QS_CAT_AUDIO_DISPLAY: return CUI_ICON_VOLUME_2;
    case QS_CAT_APPEARANCE:    return CUI_ICON_PALETTE;
    case QS_CAT_POWER:         return CUI_ICON_BATTERY;
    case QS_CAT_EXPLORER:      return CUI_ICON_FOLDER;
    case QS_CAT_INPUT:         return CUI_ICON_KEYBOARD;
    case QS_CAT_SECURITY:      return CUI_ICON_SHIELD;
    case QS_CAT_SYSTEM:        return CUI_ICON_SLIDERS_HORIZONTAL;
    case QS_CAT_SHORTCUTS:     return CUI_ICON_EXTERNAL_LINK;
    default:                   return CUI_ICON_SETTINGS;
    }
}

static const qs_quick_action_def k_quick_actions[QS_ACTION_COUNT] = {
    {
        .id = QS_ACTION_LOCK_PC,
        .slug = "lock-pc",
        .label = "Lock PC",
        .description = "Lock the Windows session immediately (Win+L).",
        .icon = CUI_ICON_LOCK,
        .keywords = "lock screen workstation security sign out",
        .needs_confirm = false,
    },
    {
        .id = QS_ACTION_DISPLAY_OFF,
        .slug = "display-off",
        .label = "Display Off",
        .description = "Put connected monitors into standby power-saving mode.",
        .icon = CUI_ICON_MONITOR,
        .keywords = "screen monitor sleep blank turn off display power",
        .needs_confirm = false,
    },
    {
        .id = QS_ACTION_SLEEP_PC,
        .slug = "sleep-pc",
        .label = "Sleep",
        .description = "Put Windows into Sleep / Standby mode.",
        .icon = CUI_ICON_MOON,
        .keywords = "suspend standby sleep power",
        .needs_confirm = true,
        .confirm_title = "Put PC to sleep?",
        .confirm_body = "Windows will suspend active sessions and enter Sleep mode now.",
        .confirm_button = "Sleep Now",
    },
    {
        .id = QS_ACTION_RESTART_EXPLORER,
        .slug = "restart-explorer",
        .label = "Restart Explorer",
        .description = "Restart explorer.exe to refresh the taskbar, desktop, and shell.",
        .icon = CUI_ICON_REFRESH_CW,
        .keywords = "shell taskbar desktop refresh file explorer hang freeze",
        .needs_confirm = false,
    },
    {
        .id = QS_ACTION_EMPTY_RECYCLE_BIN,
        .slug = "empty-recycle-bin",
        .label = "Empty Recycle Bin",
        .description = "Permanently delete all items currently in the Windows Recycle Bin.",
        .icon = CUI_ICON_TRASH_2,
        .keywords = "trash delete clean bin storage",
        .needs_confirm = true,
        .confirm_title = "Empty Recycle Bin?",
        .confirm_body = "All files currently in the Recycle Bin will be permanently deleted.",
        .confirm_button = "Empty Bin",
    },
    {
        .id = QS_ACTION_FLUSH_DNS,
        .slug = "flush-dns",
        .label = "Flush DNS",
        .description = "Clear the Windows DNS resolver cache immediately.",
        .icon = CUI_ICON_GLOBE,
        .keywords = "dns network cache ipconfig resolver",
        .needs_confirm = false,
    },
    {
        .id = QS_ACTION_CLEAR_CLIPBOARD,
        .slug = "clear-clipboard",
        .label = "Clear Clipboard",
        .description = "Erase the current Windows clipboard contents for privacy.",
        .icon = CUI_ICON_CLIPBOARD,
        .keywords = "copy paste privacy clear clipboard",
        .needs_confirm = false,
    },
    {
        .id = QS_ACTION_SNIPPING_TOOL,
        .slug = "snipping-tool",
        .label = "Snip Screen",
        .description = "Launch Windows Screen Snipping overlay (Win+Shift+S).",
        .icon = CUI_ICON_SCISSORS,
        .keywords = "screenshot capture snip image",
        .needs_confirm = false,
    },
};

size_t qs_quick_action_count(void) {
    return sizeof k_quick_actions / sizeof k_quick_actions[0];
}

const qs_quick_action_def *qs_quick_action_get(size_t index) {
    if (index >= qs_quick_action_count()) return NULL;
    return &k_quick_actions[index];
}

const qs_quick_action_def *qs_quick_action_find(qs_quick_action_id id) {
    for (size_t i = 0; i < qs_quick_action_count(); ++i) {
        if (k_quick_actions[i].id == id) return &k_quick_actions[i];
    }
    return NULL;
}

static const qs_shortcut_def k_shortcuts[] = {
    /* Modern Windows Settings */
    { "win_display",       "Display",            "ms-settings:display",          CUI_ICON_MONITOR,      "Windows Settings", "monitor resolution scale refresh hdr" },
    { "win_nightlight",    "Night Light",        "ms-settings:nightlight",       CUI_ICON_SUN,          "Windows Settings", "blue light warm color schedule eye" },
    { "win_sound",         "Sound",              "ms-settings:sound",            CUI_ICON_VOLUME_2,     "Windows Settings", "audio output input speaker mic mixer" },
    { "win_bluetooth",     "Bluetooth",          "ms-settings:bluetooth",        CUI_ICON_RADIO,        "Windows Settings", "devices pair headphones mouse keyboard" },
    { "win_network",       "Network & Internet", "ms-settings:network-status",   CUI_ICON_WIFI,         "Windows Settings", "wifi internet ethernet hotspot vpn status" },
    { "win_update",        "Windows Update",     "ms-settings:windowsupdate",    CUI_ICON_REFRESH_CW,   "Windows Settings", "patches security restart pause updates" },
    { "win_default_apps",  "Default Apps",       "ms-settings:defaultapps",      CUI_ICON_LAYERS,       "Windows Settings", "browser file associations open with" },
    { "win_notifications", "Notifications",      "ms-settings:notifications",    CUI_ICON_BELL,         "Windows Settings", "do not disturb focus assist banners" },
    { "win_defender",      "Windows Security",   "windowsdefender://threatsettings", CUI_ICON_SHIELD,   "Windows Settings", "antivirus defender virus threat tamper protection security" },
    { "win_rdp",           "Remote Desktop",     "ms-settings:remotedesktop",    CUI_ICON_MONITOR,      "Windows Settings", "rdp remote desktop connection mstsc terminal" },
    { "win_privacy",       "Privacy & Security", "ms-settings:privacy",          CUI_ICON_LOCK,         "Windows Settings", "permissions camera microphone location defender" },
    { "win_storage",       "Storage",            "ms-settings:storagesense",     CUI_ICON_DATABASE,     "Windows Settings", "disk space cleanup temporary files" },
    { "win_apps",          "Installed Apps",     "ms-settings:appsfeatures",     CUI_ICON_PACKAGE,      "Windows Settings", "programs uninstall optional features" },
    { "win_personalize",   "Personalization",    "ms-settings:personalization",  CUI_ICON_PALETTE,      "Windows Settings", "wallpaper background colors themes" },
    /* Classic Windows Admin & Control Panels */
    { "cpl_sound",         "Sound Control Panel","mmsys.cpl",                    CUI_ICON_AUDIO_LINES,  "Classic Panels",   "playback recording communications classic audio" },
    { "cpl_network",       "Network Adapters",   "ncpa.cpl",                     CUI_ICON_GLOBE,        "Classic Panels",   "ethernet wifi adapter ipv4 dns properties" },
    { "cpl_power",         "Power Options",      "powercfg.cpl",                 CUI_ICON_BATTERY,      "Classic Panels",   "power plan lid sleep buttons advanced" },
    { "msc_devmgmt",       "Device Manager",     "devmgmt.msc",                  CUI_ICON_CPU,          "Classic Panels",   "hardware drivers usb pci yellow bang" },
    { "msc_diskmgmt",      "Disk Management",    "diskmgmt.msc",                 CUI_ICON_DATABASE,     "Classic Panels",   "partitions drive letters format volumes" },
    { "exe_taskmgr",       "Task Manager",       "taskmgr.exe",                  CUI_ICON_ACTIVITY,     "Classic Panels",   "processes cpu ram gpu performance startup" },
    { "cpl_control",       "Control Panel",      "control.exe",                  CUI_ICON_SETTINGS,     "Classic Panels",   "classic settings legacy windows" },
};

size_t qs_shortcut_count(void) {
    return sizeof k_shortcuts / sizeof k_shortcuts[0];
}

const qs_shortcut_def *qs_shortcut_get(size_t index) {
    if (index >= qs_shortcut_count()) return NULL;
    return &k_shortcuts[index];
}

static void join_sys_path(const char *system_dir, const char *name, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!system_dir || !system_dir[0]) {
        snprintf(out, cap, "%s", name ? name : "");
        return;
    }
    size_t len = strlen(system_dir);
    bool has_sep = (len > 0 && (system_dir[len - 1] == '\\' || system_dir[len - 1] == '/'));
    snprintf(out, cap, "%s%s%s", system_dir, has_sep ? "" : "\\", name ? name : "");
}

static bool is_uri_scheme_prefix(const char *s, size_t len) {
    if (!s || len < 2) return false;
    unsigned char c0 = (unsigned char)s[0];
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z'))) return false;
    for (size_t i = 1; i < len; ++i) {
        unsigned char c = (unsigned char)s[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

bool qs_resolve_shortcut_target(const char *target, const char *system_dir, qs_launch_spec *out) {
    if (!target || !target[0] || !out) return false;
    memset(out, 0, sizeof *out);

    /* Protocol URIs (ms-settings:*, ms-screenclip:, windowsdefender://*, etc.) */
    const char *colon = strchr(target, ':');
    if (colon && is_uri_scheme_prefix(target, (size_t)(colon - target))) {
        snprintf(out->file, sizeof out->file, "%s", target);
        out->is_uri = true;
        return true;
    }

    /* Control Panel applets (*.cpl): launch via control.exe since HKCR\cplfile uses "cplopen", not "open". */
    if (winkit_str_ends_with_ci(target, ".cpl")) {
        join_sys_path(system_dir, "control.exe", out->file, sizeof out->file);
        snprintf(out->params, sizeof out->params, "%s", target);
        return true;
    }

    /* MMC snap-ins (*.msc): launch via mmc.exe with quoted System32 path. */
    if (winkit_str_ends_with_ci(target, ".msc")) {
        char msc_path[260];
        join_sys_path(system_dir, target, msc_path, sizeof msc_path);
        join_sys_path(system_dir, "mmc.exe", out->file, sizeof out->file);
        snprintf(out->params, sizeof out->params, "\"%s\"", msc_path);
        return true;
    }

    /* System executables (*.exe) without an explicit path */
    if (winkit_str_ends_with_ci(target, ".exe") &&
        !strchr(target, '\\') && !strchr(target, '/')) {
        join_sys_path(system_dir, target, out->file, sizeof out->file);
        return true;
    }

    snprintf(out->file, sizeof out->file, "%s", target);
    return true;
}

static const qs_timeout_preset k_screen_timeout_presets[] = {
    { 60,   "1 minute" },
    { 180,  "3 minutes" },
    { 300,  "5 minutes" },
    { 600,  "10 minutes" },
    { 900,  "15 minutes" },
    { 1800, "30 minutes" },
    { 3600, "1 hour" },
    { 0,    "Never" },
};

static const qs_timeout_preset k_sleep_timeout_presets[] = {
    { 300,  "5 minutes" },
    { 600,  "10 minutes" },
    { 900,  "15 minutes" },
    { 1800, "30 minutes" },
    { 3600, "1 hour" },
    { 7200, "2 hours" },
    { 0,    "Never" },
};

size_t qs_screen_timeout_preset_count(void) {
    return sizeof k_screen_timeout_presets / sizeof k_screen_timeout_presets[0];
}

const qs_timeout_preset *qs_screen_timeout_presets(void) {
    return k_screen_timeout_presets;
}

size_t qs_sleep_timeout_preset_count(void) {
    return sizeof k_sleep_timeout_presets / sizeof k_sleep_timeout_presets[0];
}

const qs_timeout_preset *qs_sleep_timeout_presets(void) {
    return k_sleep_timeout_presets;
}

int qs_find_timeout_preset(const qs_timeout_preset *presets, size_t count, uint32_t seconds) {
    if (!presets) return -1;
    for (size_t i = 0; i < count; ++i) {
        if (presets[i].seconds == seconds) return (int)i;
    }
    return -1;
}

void qs_format_timeout_label(uint32_t seconds, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (seconds == 0) {
        snprintf(out, cap, "Never");
    } else if (seconds < 60) {
        snprintf(out, cap, "%u sec", (unsigned)seconds);
    } else if (seconds % 3600 == 0) {
        unsigned hrs = (unsigned)(seconds / 3600);
        snprintf(out, cap, "%u %s", hrs, hrs == 1 ? "hour" : "hours");
    } else if (seconds % 60 == 0) {
        unsigned mins = (unsigned)(seconds / 60);
        snprintf(out, cap, "%u %s", mins, mins == 1 ? "minute" : "minutes");
    } else {
        unsigned mins = (unsigned)(seconds / 60);
        unsigned rem = (unsigned)(seconds % 60);
        snprintf(out, cap, "%um %us", mins, rem);
    }
}

int qs_clamp_percent(int v) {
    if (v < 0) return 0;
    if (v > 100) return 100;
    return v;
}

int qs_clamp_mouse_speed(int v) {
    if (v < 1) return 1;
    if (v > 20) return 20;
    return v;
}

int qs_clamp_scroll_lines(int v) {
    if (v < 1) return 1;
    if (v > 12) return 12;
    return v;
}

bool qs_parse_numlock_indicators(const char *raw_sz) {
    if (!raw_sz || !raw_sz[0]) return false;
    char *end = NULL;
    unsigned long val = strtoul(raw_sz, &end, 10);
    if (end == raw_sz) return false;
    return (val & 2UL) != 0;
}

void qs_format_numlock_indicators(const char *existing_sz, bool enable_numlock,
                                  char *out, size_t cap) {
    if (!out || cap == 0) return;
    unsigned long base = 2147483648UL; /* Windows default high bit (0x80000000) */
    if (existing_sz && existing_sz[0]) {
        char *end = NULL;
        unsigned long parsed = strtoul(existing_sz, &end, 10);
        if (end != existing_sz) base = parsed;
    }
    if (enable_numlock) base |= 2UL;
    else base &= ~2UL;
    snprintf(out, cap, "%lu", base);
}

bool qs_matches_query(const char *query, const char *title, const char *desc, const char *keywords) {
    if (!query || !query[0]) return true;
    if (title && winkit_str_contains_ci(title, query)) return true;
    if (desc && winkit_str_contains_ci(desc, query)) return true;
    if (keywords && winkit_str_contains_ci(keywords, query)) return true;
    return false;
}

const char *qs_brightness_backend_label(qs_brightness_backend backend) {
    switch (backend) {
    case QS_BRIGHTNESS_WMI:   return "Built-in Display";
    case QS_BRIGHTNESS_DDCCI: return "External Monitor (DDC/CI)";
    default:                  return "Unavailable";
    }
}

bool qs_parse_rdp_port(const char *text, uint32_t *port_out) {
    if (!text) return false;
    const unsigned char *p = (const unsigned char *)text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p < '0' || *p > '9') return false;

    uint32_t val = 0;
    while (*p >= '0' && *p <= '9') {
        uint32_t digit = (uint32_t)(*p - '0');
        if (val > ((uint32_t)QS_RDP_MAX_PORT - digit) / 10u) return false;
        val = val * 10u + digit;
        ++p;
    }
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p != '\0') return false;
    if (val < (uint32_t)QS_RDP_MIN_PORT || val > (uint32_t)QS_RDP_MAX_PORT) return false;

    if (port_out) *port_out = val;
    return true;
}

bool qs_is_windows_home_edition(const char *edition_id) {
    if (!edition_id || !edition_id[0]) return false;
    static const char *const k_home_editions[] = {
        "Core",
        "CoreN",
        "CoreSingleLanguage",
        "CoreCountrySpecific",
        "CoreConnected",
        "CoreConnectedN",
        "CoreConnectedSingleLanguage",
        "CoreConnectedCountrySpecific",
    };
    for (size_t i = 0; i < sizeof k_home_editions / sizeof k_home_editions[0]; ++i) {
        if (winkit_str_eq_ci(edition_id, k_home_editions[i])) return true;
    }
    return false;
}

bool qs_wsc_product_is_enabled(uint32_t product_state) {
    return ((product_state >> 12) & 0xFu) == 0x1u;
}

bool qs_is_defender_product_name(const char *display_name) {
    if (!display_name || !display_name[0]) return false;
    return winkit_str_contains_ci(display_name, "Windows Defender") ||
           winkit_str_contains_ci(display_name, "Microsoft Defender");
}
