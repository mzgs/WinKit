#include <cui/cui_app.h>
#include <cui/cui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_chrome.h"
#include "winkit_common.h"
#include "winkit_history.h"
#include "fresh_page.h"
#include "apps_page.h"
#include "tweak_page.h"
#include "cleaner_page.h"
#include "disk_page.h"
#include "filetools_page.h"
#include "network_page.h"
#include "env_page.h"
#include "power_page.h"
#include "drivers_page.h"
#include "startup_page.h"
#include "ctxmenu_page.h"
#include "repair_page.h"
#include "diag_page.h"
#include "activation_page.h"
#include "sysinfo_page.h"

#define SIDEBAR_NARROW_BREAKPOINT 640.0f

typedef enum {
    APP_PAGE_FRESH_INSTALL = 0,
    APP_PAGE_APPS,
    APP_PAGE_TWEAK,
    APP_PAGE_STARTUP,
    APP_PAGE_CTXMENU,
    APP_PAGE_ENV,
    APP_PAGE_CLEANER,
    APP_PAGE_DISK_TOOLS,
    APP_PAGE_FILE_TOOLS,
    APP_PAGE_NETWORK,
    APP_PAGE_POWER,
    APP_PAGE_DRIVERS,
    APP_PAGE_SYSTEM_INFO,
    APP_PAGE_REPAIR,
    APP_PAGE_DIAG,
    APP_PAGE_ACTIVATION,
    APP_PAGE_COUNT,
} app_page;

typedef enum {
    NAV_SEC_SETUP = 0,
    NAV_SEC_SYSTEM,
    NAV_SEC_STORAGE,
    NAV_SEC_HARDWARE,
    NAV_SEC_DIAGNOSTICS,
    NAV_SEC_COUNT,
} app_nav_section;

static const char *const k_nav_section_labels[NAV_SEC_COUNT] = {
    "Setup & Apps",
    "System & Tweaks",
    "Storage & Files",
    "Hardware & Network",
    "Diagnostics & Recovery",
};

typedef struct {
    const char *label;
    const char *slug;
    const char *icon;
    app_nav_section section;
    const char *description;
} app_page_info;

static const app_page_info k_pages[APP_PAGE_COUNT] = {
    {
        .label = "Fresh Install",
        .slug = "fresh-install",
        .icon = CUI_ICON_ROCKET,
        .section = NAV_SEC_SETUP,
        .description = "Guided post-install setup for a fresh Windows PC (Restore Point, debloat, tweaks, runtimes & apps).",
    },
    {
        .label = "Apps",
        .slug = "apps",
        .icon = CUI_ICON_PACKAGE,
        .section = NAV_SEC_SETUP,
        .description = "Install, update, pin, export/import, and deep-uninstall Windows applications.",
    },
    {
        .label = "Tweak",
        .slug = "tweak",
        .icon = CUI_ICON_SLIDERS_HORIZONTAL,
        .section = NAV_SEC_SYSTEM,
        .description = "Configure Windows system tweaks and remove preinstalled bloatware apps.",
    },
    {
        .label = "Startup & Services",
        .slug = "startup",
        .icon = CUI_ICON_ZAP,
        .section = NAV_SEC_SYSTEM,
        .description = "Manage Windows startup apps, scheduled tasks, Windows services, and running processes.",
    },
    {
        .label = "Context Menu",
        .slug = "context-menu",
        .icon = CUI_ICON_MENU,
        .section = NAV_SEC_SYSTEM,
        .description = "Manage Windows right-click shell verbs, shell extensions, Send To destinations, and New file templates.",
    },
    {
        .label = "Environment & PATH",
        .slug = "env",
        .icon = CUI_ICON_TERMINAL,
        .section = NAV_SEC_SYSTEM,
        .description = "Edit User and System environment variables and reorder, deduplicate, or clean PATH entries.",
    },
    {
        .label = "Cleaner",
        .slug = "cleaner",
        .icon = CUI_ICON_SPARKLES,
        .section = NAV_SEC_STORAGE,
        .description = "Clean temporary files, explore disk space usage, find duplicate files, and clean leftover AppData.",
    },
    {
        .label = "Disk Tools",
        .slug = "disk-tools",
        .icon = CUI_ICON_DATABASE,
        .section = NAV_SEC_STORAGE,
        .description = "Inspect drives, S.M.A.R.T. health, speed benchmarks, fake USB tester, USB virus cleaner, and Drive Wiper.",
    },
    {
        .label = "File Tools",
        .slug = "file-tools",
        .icon = CUI_ICON_LOCK,
        .section = NAV_SEC_STORAGE,
        .description = "Find processes locking files or folders, end blockers, or schedule delete on reboot.",
    },
    {
        .label = "Network & Firewall",
        .slug = "network",
        .icon = CUI_ICON_GLOBE,
        .section = NAV_SEC_HARDWARE,
        .description = "Benchmark & switch DNS, edit hosts file, inspect live TCP/UDP connections, saved Wi-Fi, and Firewall rules.",
    },
    {
        .label = "Power & Battery",
        .slug = "power",
        .icon = CUI_ICON_BATTERY,
        .section = NAV_SEC_HARDWARE,
        .description = "Manage Windows power plans, battery health & wear, and sleep/wake troubleshooting.",
    },
    {
        .label = "Drivers",
        .slug = "drivers",
        .icon = CUI_ICON_CPU,
        .section = NAV_SEC_HARDWARE,
        .description = "Inspect, back up, and update hardware drivers.",
    },
    {
        .label = "System Info",
        .slug = "system-info",
        .icon = CUI_ICON_MONITOR,
        .section = NAV_SEC_HARDWARE,
        .description = "Inspect hardware specs, live thermals, battery health, OEM key, and export reports.",
    },
    {
        .label = "Repair",
        .slug = "repair",
        .icon = CUI_ICON_SHIELD,
        .section = NAV_SEC_DIAGNOSTICS,
        .description = "Run SFC/DISM integrity checks, cache/spooler/time/network fixes, and manage Restore Points.",
    },
    {
        .label = "Diagnostics",
        .slug = "diagnostics",
        .icon = CUI_ICON_BUG,
        .section = NAV_SEC_DIAGNOSTICS,
        .description = "Analyze BSOD minidumps and browse Windows Critical/Error Event Logs.",
    },
    {
        .label = "Activation",
        .slug = "activation",
        .icon = CUI_ICON_KEY_ROUND,
        .section = NAV_SEC_DIAGNOSTICS,
        .description = "Inspect Windows activation status, OEM motherboard key, and run URL or local scripts.",
    },
};

typedef struct app_state app_state;

typedef struct {
    app_state *app;
    app_page page;
} app_page_nav;

struct app_state {
    app_chrome chrome;
    fresh_page_state fresh;
    apps_page_state apps;
    tweak_page_state tweak;
    cleaner_page_state cleaner;
    disk_page_state disk;
    filetools_page_state filetools;
    network_page_state network;
    env_page_state env;
    power_page_state power;
    drivers_page_state drivers;
    startup_page_state startup;
    ctxmenu_page_state ctxmenu;
    repair_page_state repair;
    diag_page_state diag;
    activation_page_state activation;
    sysinfo_page_state sysinfo;
    app_page active_page;
    bool sidebar_collapsed;
    bool drawer_open;
    app_page_nav page_navs[APP_PAGE_COUNT];

    /* Last synced General settings so Settings dialog updates propagate live
     * without clobbering unrelated per-page session toggles. */
    bool synced_silent_winget;
    bool synced_auto_open_log;
    bool synced_create_restore_point;
    uint64_t synced_bulk_revision;
};

static app_page resolve_initial_page(const char *name) {
    if (!name || !name[0]) return APP_PAGE_APPS;
    if (winkit_str_eq_ci(name, "fresh") || winkit_str_eq_ci(name, "fresh-install") ||
        winkit_str_eq_ci(name, "fresh_install") || winkit_str_eq_ci(name, "setup") ||
        winkit_str_eq_ci(name, "onboarding"))
        return APP_PAGE_FRESH_INSTALL;
    if (winkit_str_eq_ci(name, "apps")) return APP_PAGE_APPS;
    if (winkit_str_eq_ci(name, "tweak") || winkit_str_eq_ci(name, "bloat") ||
        winkit_str_eq_ci(name, "remove-bloat"))
        return APP_PAGE_TWEAK;
    if (winkit_str_eq_ci(name, "cleaner") || winkit_str_eq_ci(name, "analyzer") ||
        winkit_str_eq_ci(name, "disk-analyzer") || winkit_str_eq_ci(name, "dupes") ||
        winkit_str_eq_ci(name, "duplicates") || winkit_str_eq_ci(name, "leftovers"))
        return APP_PAGE_CLEANER;
    if (winkit_str_eq_ci(name, "disk") || winkit_str_eq_ci(name, "disks") ||
        winkit_str_eq_ci(name, "disk-tools") || winkit_str_eq_ci(name, "disk_tools") ||
        winkit_str_eq_ci(name, "wiper") || winkit_str_eq_ci(name, "drive-wiper") ||
        winkit_str_eq_ci(name, "drive_wiper") || winkit_str_eq_ci(name, "smart") ||
        winkit_str_eq_ci(name, "benchmark"))
        return APP_PAGE_DISK_TOOLS;
    if (winkit_str_eq_ci(name, "file-tools") || winkit_str_eq_ci(name, "file_tools") ||
        winkit_str_eq_ci(name, "filetools") || winkit_str_eq_ci(name, "locks") ||
        winkit_str_eq_ci(name, "unlocker"))
        return APP_PAGE_FILE_TOOLS;
    if (winkit_str_eq_ci(name, "network") || winkit_str_eq_ci(name, "dns") ||
        winkit_str_eq_ci(name, "hosts") || winkit_str_eq_ci(name, "firewall") ||
        winkit_str_eq_ci(name, "wifi") || winkit_str_eq_ci(name, "connections"))
        return APP_PAGE_NETWORK;
    if (winkit_str_eq_ci(name, "env") || winkit_str_eq_ci(name, "environment") ||
        winkit_str_eq_ci(name, "path"))
        return APP_PAGE_ENV;
    if (winkit_str_eq_ci(name, "power") || winkit_str_eq_ci(name, "battery") ||
        winkit_str_eq_ci(name, "sleep") || winkit_str_eq_ci(name, "wake"))
        return APP_PAGE_POWER;
    if (winkit_str_eq_ci(name, "drivers")) return APP_PAGE_DRIVERS;
    if (winkit_str_eq_ci(name, "startup") || winkit_str_eq_ci(name, "startup-services") ||
        winkit_str_eq_ci(name, "startup_services") || winkit_str_eq_ci(name, "autoruns") ||
        winkit_str_eq_ci(name, "tasks") || winkit_str_eq_ci(name, "scheduled-tasks") ||
        winkit_str_eq_ci(name, "scheduled_tasks") || winkit_str_eq_ci(name, "services") ||
        winkit_str_eq_ci(name, "processes"))
        return APP_PAGE_STARTUP;
    if (winkit_str_eq_ci(name, "context-menu") || winkit_str_eq_ci(name, "context_menu") ||
        winkit_str_eq_ci(name, "ctxmenu") || winkit_str_eq_ci(name, "contextmenu") ||
        winkit_str_eq_ci(name, "right-click") || winkit_str_eq_ci(name, "shell-menu") ||
        winkit_str_eq_ci(name, "shell-extensions") || winkit_str_eq_ci(name, "sendto") ||
        winkit_str_eq_ci(name, "new-menu"))
        return APP_PAGE_CTXMENU;
    if (winkit_str_eq_ci(name, "repair") || winkit_str_eq_ci(name, "maintenance") ||
        winkit_str_eq_ci(name, "restore") || winkit_str_eq_ci(name, "restore-points"))
        return APP_PAGE_REPAIR;
    if (winkit_str_eq_ci(name, "diagnostics") || winkit_str_eq_ci(name, "diag") ||
        winkit_str_eq_ci(name, "crashes") || winkit_str_eq_ci(name, "bsod") ||
        winkit_str_eq_ci(name, "events") || winkit_str_eq_ci(name, "event-log"))
        return APP_PAGE_DIAG;
    if (winkit_str_eq_ci(name, "activation") || winkit_str_eq_ci(name, "license") ||
        winkit_str_eq_ci(name, "licensing"))
        return APP_PAGE_ACTIVATION;
    if (winkit_str_eq_ci(name, "sysinfo") || winkit_str_eq_ci(name, "system-info") ||
        winkit_str_eq_ci(name, "system_info") || winkit_str_eq_ci(name, "system"))
        return APP_PAGE_SYSTEM_INFO;
    return APP_PAGE_APPS;
}

static void apply_initial_subtab(app_state *app, const char *slug) {
    if (!app || !slug || !slug[0]) return;
    if (winkit_str_eq_ci(slug, "analyzer") || winkit_str_eq_ci(slug, "disk-analyzer")) {
        app->cleaner.active_tab = CLEANER_TAB_ANALYZER;
    } else if (winkit_str_eq_ci(slug, "dupes") || winkit_str_eq_ci(slug, "duplicates")) {
        app->cleaner.active_tab = CLEANER_TAB_DUPES;
    } else if (winkit_str_eq_ci(slug, "leftovers")) {
        app->cleaner.active_tab = CLEANER_TAB_LEFTOVERS;
    } else if (winkit_str_eq_ci(slug, "wiper") || winkit_str_eq_ci(slug, "drive-wiper") ||
               winkit_str_eq_ci(slug, "drive_wiper")) {
        app->disk.active_tab = DISK_TAB_WIPER;
    } else if (winkit_str_eq_ci(slug, "smart") || winkit_str_eq_ci(slug, "benchmark")) {
        app->disk.active_tab = DISK_TAB_HEALTH;
    } else if (winkit_str_eq_ci(slug, "hosts")) {
        app->network.active_tab = NETWORK_TAB_HOSTS;
    } else if (winkit_str_eq_ci(slug, "connections")) {
        app->network.active_tab = NETWORK_TAB_CONNS;
    } else if (winkit_str_eq_ci(slug, "wifi")) {
        app->network.active_tab = NETWORK_TAB_WIFI;
    } else if (winkit_str_eq_ci(slug, "firewall")) {
        app->network.active_tab = NETWORK_TAB_FIREWALL;
    } else if (winkit_str_eq_ci(slug, "battery")) {
        app->power.active_tab = POWER_TAB_BATTERY;
    } else if (winkit_str_eq_ci(slug, "sleep") || winkit_str_eq_ci(slug, "wake")) {
        app->power.active_tab = POWER_TAB_WAKE;
    } else if (winkit_str_eq_ci(slug, "events") || winkit_str_eq_ci(slug, "event-log")) {
        app->diag.active_tab = DIAG_TAB_EVENTS;
    } else if (winkit_str_eq_ci(slug, "restore-points")) {
        app->repair.active_tab = REPAIR_TAB_RESTORE_POINTS;
    } else if (winkit_str_eq_ci(slug, "tasks") || winkit_str_eq_ci(slug, "scheduled-tasks") ||
               winkit_str_eq_ci(slug, "scheduled_tasks")) {
        app->startup.active_tab = STARTUP_TAB_TASKS;
    } else if (winkit_str_eq_ci(slug, "services")) {
        app->startup.active_tab = STARTUP_TAB_SERVICES;
    } else if (winkit_str_eq_ci(slug, "processes")) {
        app->startup.active_tab = STARTUP_TAB_PROCESSES;
    } else if (winkit_str_eq_ci(slug, "shell-extensions")) {
        app->ctxmenu.active_tab = CTXMENU_TAB_EXTS;
    } else if (winkit_str_eq_ci(slug, "sendto")) {
        app->ctxmenu.active_tab = CTXMENU_TAB_SENDTO;
    } else if (winkit_str_eq_ci(slug, "new-menu")) {
        app->ctxmenu.active_tab = CTXMENU_TAB_NEWMENU;
    }
}

static bool is_narrow_viewport(cui_ctx *ui) {
    return ui && cui_viewport_size(ui).x < SIDEBAR_NARROW_BREAKPOINT;
}

static bool page_supports_save(app_page page) {
    return page == APP_PAGE_FRESH_INSTALL ||
           page == APP_PAGE_APPS ||
           page == APP_PAGE_TWEAK ||
           page == APP_PAGE_STARTUP ||
           page == APP_PAGE_CTXMENU ||
           page == APP_PAGE_ENV ||
           page == APP_PAGE_NETWORK ||
           page == APP_PAGE_POWER ||
           page == APP_PAGE_DIAG ||
           page == APP_PAGE_SYSTEM_INFO;
}

static void select_page(app_state *app, cui_ctx *ui, app_page page) {
    if (page < 0 || page >= APP_PAGE_COUNT) return;
    if (app->active_page != page) {
        app->active_page = page;
        if (ui) cui_scroll_to(ui, "page-body", 0.0f);
    }
    app->drawer_open = false;
}

static void on_navigate_slug(cui_ctx *ui, const char *slug, void *user) {
    app_state *app = user;
    if (!app || !slug || !slug[0]) return;
    apply_initial_subtab(app, slug);
    select_page(app, ui, resolve_initial_page(slug));
}

static void on_save(cui_ctx *ui, void *user) {
    app_state *app = user;
    switch (app->active_page) {
    case APP_PAGE_FRESH_INSTALL:
        fresh_page_trigger_export(&app->fresh, ui, &app->chrome);
        break;
    case APP_PAGE_APPS:
        apps_page_trigger_export(&app->apps, ui, &app->chrome);
        break;
    case APP_PAGE_TWEAK:
        tweak_page_trigger_export(&app->tweak, ui, &app->chrome);
        break;
    case APP_PAGE_STARTUP:
        startup_page_trigger_export(&app->startup, ui, &app->chrome);
        break;
    case APP_PAGE_CTXMENU:
        ctxmenu_page_trigger_export(&app->ctxmenu, ui, &app->chrome);
        break;
    case APP_PAGE_ENV:
        env_page_trigger_export(&app->env, ui, &app->chrome);
        break;
    case APP_PAGE_NETWORK:
        network_page_trigger_export(&app->network, ui, &app->chrome);
        break;
    case APP_PAGE_POWER:
        power_page_trigger_export(&app->power, ui, &app->chrome);
        break;
    case APP_PAGE_DIAG:
        diag_page_trigger_export(&app->diag, ui, &app->chrome);
        break;
    case APP_PAGE_SYSTEM_INFO:
        sysinfo_page_trigger_export(&app->sysinfo, ui, &app->chrome);
        break;
    default:
        break;
    }
}

static void on_find(cui_ctx *ui, void *user) {
    (void)ui;
    app_state *app = user;
    switch (app->active_page) {
    case APP_PAGE_FRESH_INSTALL:
        fresh_page_focus_search(&app->fresh);
        break;
    case APP_PAGE_APPS:
        apps_page_focus_search(&app->apps);
        break;
    case APP_PAGE_TWEAK:
        tweak_page_focus_search(&app->tweak);
        break;
    case APP_PAGE_CLEANER:
        cleaner_page_focus_search(&app->cleaner);
        break;
    case APP_PAGE_DISK_TOOLS:
        disk_page_focus_search(&app->disk);
        break;
    case APP_PAGE_FILE_TOOLS:
        filetools_page_focus_search(&app->filetools);
        break;
    case APP_PAGE_NETWORK:
        network_page_focus_search(&app->network);
        break;
    case APP_PAGE_ENV:
        env_page_focus_search(&app->env);
        break;
    case APP_PAGE_POWER:
        power_page_focus_search(&app->power);
        break;
    case APP_PAGE_DRIVERS:
        drivers_page_focus_search(&app->drivers);
        break;
    case APP_PAGE_STARTUP:
        startup_page_focus_search(&app->startup);
        break;
    case APP_PAGE_CTXMENU:
        ctxmenu_page_focus_search(&app->ctxmenu);
        break;
    case APP_PAGE_REPAIR:
        repair_page_focus_search(&app->repair);
        break;
    case APP_PAGE_DIAG:
        diag_page_focus_search(&app->diag);
        break;
    case APP_PAGE_ACTIVATION:
        activation_page_focus_search(&app->activation);
        break;
    case APP_PAGE_SYSTEM_INFO:
        sysinfo_page_focus_search(&app->sysinfo);
        break;
    default:
        break;
    }
}

static void on_toggle_sidebar(cui_ctx *ui, void *user) {
    app_state *app = user;
    bool narrow = is_narrow_viewport(ui);
    if (narrow) {
        app->drawer_open = !app->drawer_open;
    } else {
        app->sidebar_collapsed = !app->sidebar_collapsed;
    }
    app_chrome_set_action_checked(&app->chrome, "toggle_sidebar",
                                  narrow ? app->drawer_open : !app->sidebar_collapsed);
}

static void on_select_page_command(cui_ctx *ui, void *user) {
    const app_page_nav *nav = user;
    select_page(nav->app, ui, nav->page);
}

static void on_elevate_command(cui_ctx *ui, void *user) {
    app_state *app = user;
    if (!app) return;
    const char *slug = (app->active_page >= 0 && app->active_page < APP_PAGE_COUNT)
        ? k_pages[app->active_page].slug
        : "apps";
    app_chrome_relaunch_as_admin(&app->chrome, ui, slug);
}

static void provide_palette_commands(app_palette_builder *builder, void *user) {
    app_state *app = user;
    if (!app_chrome_is_admin(&app->chrome)) {
        app_palette_add(builder, &(app_palette_command){
            .title = "Restart as Administrator",
            .icon = CUI_ICON_SHIELD,
            .group = "System",
            .on_trigger = on_elevate_command,
            .user = app,
        });
    }
    for (int i = 0; i < APP_PAGE_COUNT; ++i) {
        char title[64];
        snprintf(title, sizeof title, "Go to %s", k_pages[i].label);
        app_palette_add(builder, &(app_palette_command){
            .title = title,
            .icon = k_pages[i].icon,
            .group = "Navigation",
            .on_trigger = on_select_page_command,
            .user = &app->page_navs[i],
        });
    }
    fresh_page_provide_palette_commands(&app->fresh, builder);
    apps_page_provide_palette_commands(&app->apps, builder);
    tweak_page_provide_palette_commands(&app->tweak, builder);
    cleaner_page_provide_palette_commands(&app->cleaner, builder);
    disk_page_provide_palette_commands(&app->disk, builder);
    filetools_page_provide_palette_commands(&app->filetools, builder);
    network_page_provide_palette_commands(&app->network, builder);
    env_page_provide_palette_commands(&app->env, builder);
    power_page_provide_palette_commands(&app->power, builder);
    drivers_page_provide_palette_commands(&app->drivers, builder);
    startup_page_provide_palette_commands(&app->startup, builder);
    ctxmenu_page_provide_palette_commands(&app->ctxmenu, builder);
    repair_page_provide_palette_commands(&app->repair, builder);
    diag_page_provide_palette_commands(&app->diag, builder);
    activation_page_provide_palette_commands(&app->activation, builder);
    sysinfo_page_provide_palette_commands(&app->sysinfo, builder);
}

static const char *sidebar_shortcut_label(const app_state *app, cui_ctx *ui) {
    const app_settings *settings = app_chrome_settings(&app->chrome);
    int idx = app_settings_find_keybinding(settings, "toggle_sidebar");
    if (idx < 0 || settings->keybindings[idx].combo.key == CUI_KEY_NONE) return NULL;
    return cui_shortcut_label(ui, settings->keybindings[idx].combo);
}

static const char *page_sidebar_badge(app_state *app, app_page i) {
    switch (i) {
    case APP_PAGE_FRESH_INSTALL: return fresh_page_sidebar_badge(&app->fresh);
    case APP_PAGE_APPS:          return apps_page_sidebar_badge(&app->apps);
    case APP_PAGE_TWEAK:         return tweak_page_sidebar_badge(&app->tweak);
    case APP_PAGE_CLEANER:       return cleaner_page_sidebar_badge(&app->cleaner);
    case APP_PAGE_DISK_TOOLS:    return disk_page_sidebar_badge(&app->disk);
    case APP_PAGE_FILE_TOOLS:    return filetools_page_sidebar_badge(&app->filetools);
    case APP_PAGE_NETWORK:       return network_page_sidebar_badge(&app->network);
    case APP_PAGE_ENV:           return env_page_sidebar_badge(&app->env);
    case APP_PAGE_POWER:         return power_page_sidebar_badge(&app->power);
    case APP_PAGE_DRIVERS:       return drivers_page_sidebar_badge(&app->drivers);
    case APP_PAGE_STARTUP:       return startup_page_sidebar_badge(&app->startup);
    case APP_PAGE_CTXMENU:       return ctxmenu_page_sidebar_badge(&app->ctxmenu);
    case APP_PAGE_REPAIR:        return repair_page_sidebar_badge(&app->repair);
    case APP_PAGE_DIAG:          return diag_page_sidebar_badge(&app->diag);
    case APP_PAGE_ACTIVATION:    return activation_page_sidebar_badge(&app->activation);
    default:                     return NULL;
    }
}

static void draw_sidebar_items(cui_ctx *ui, app_state *app, const char *group) {
    for (int s = 0; s < NAV_SEC_COUNT; ++s) {
        cui_nav_section(ui, k_nav_section_labels[s]);
        for (int i = 0; i < APP_PAGE_COUNT; ++i) {
            const app_page_info *page = &k_pages[i];
            if ((int)page->section != s) continue;
            const char *badge = page_sidebar_badge(app, (app_page)i);
            if (cui_nav_item(ui, page->label,
                             .icon = page->icon,
                             .badge = badge,
                             .selected = app->active_page == (app_page)i,
                             .group = group)) {
                select_page(app, ui, (app_page)i);
            }
        }
    }
}

static void draw_sidebar_footer(cui_ctx *ui, app_state *app) {
    cui_separator(ui);
    cui_row(ui, .width = CUI_FILL, .pad_top = 8, .gap = 8, .align = CUI_ALIGN_CENTER) {
        if (app_chrome_is_admin(&app->chrome)) {
            cui_badge(ui, "Admin", .icon = CUI_ICON_SHIELD,
                      .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
        } else {
            cui_badge(ui, "Standard", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            cui_spacer(ui);
            if (cui_button(ui, "Elevate", .icon = CUI_ICON_SHIELD,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                           .tooltip = "Restart WinKit as Administrator")) {
                const char *slug = (app->active_page >= 0 && app->active_page < APP_PAGE_COUNT)
                    ? k_pages[app->active_page].slug
                    : "apps";
                app_chrome_relaunch_as_admin(&app->chrome, ui, slug);
            }
        }
    }
}

static void draw_sidebar(cui_ctx *ui, app_state *app) {
    cui_column(ui, .width = CUI_PX(224), .height = CUI_FILL,
               .bg = CUI_COLOR_SURFACE_MUTED,
               .pad_x = 12, .pad_top = 4, .pad_bottom = 12) {
        cui_scroll(ui, .id = "sidebar-nav", .height = CUI_FILL, .gap = 2) {
            draw_sidebar_items(ui, app, "sidebar");
        }
        draw_sidebar_footer(ui, app);
    }
}

static void tick_inactive_pages(app_state *app, cui_ctx *ui) {
    if (app->active_page != APP_PAGE_FRESH_INSTALL)
        fresh_page_tick_background(&app->fresh, ui, &app->chrome);
    if (app->active_page != APP_PAGE_APPS)
        apps_page_tick_background(&app->apps, ui, &app->chrome);
    if (app->active_page != APP_PAGE_TWEAK)
        tweak_page_tick_background(&app->tweak, ui, &app->chrome);
    if (app->active_page != APP_PAGE_CLEANER)
        cleaner_page_tick_background(&app->cleaner, ui, &app->chrome);
    if (app->active_page != APP_PAGE_DISK_TOOLS)
        disk_page_tick_background(&app->disk, ui, &app->chrome);
    if (app->active_page != APP_PAGE_FILE_TOOLS)
        filetools_page_tick_background(&app->filetools, ui, &app->chrome);
    if (app->active_page != APP_PAGE_NETWORK)
        network_page_tick_background(&app->network, ui, &app->chrome);
    if (app->active_page != APP_PAGE_ENV)
        env_page_tick_background(&app->env, ui, &app->chrome);
    if (app->active_page != APP_PAGE_POWER)
        power_page_tick_background(&app->power, ui, &app->chrome);
    if (app->active_page != APP_PAGE_DRIVERS)
        drivers_page_tick_background(&app->drivers, ui, &app->chrome);
    if (app->active_page != APP_PAGE_STARTUP)
        startup_page_tick_background(&app->startup, ui, &app->chrome);
    if (app->active_page != APP_PAGE_CTXMENU)
        ctxmenu_page_tick_background(&app->ctxmenu, ui, &app->chrome);
    if (app->active_page != APP_PAGE_REPAIR)
        repair_page_tick_background(&app->repair, ui, &app->chrome);
    if (app->active_page != APP_PAGE_DIAG)
        diag_page_tick_background(&app->diag, ui, &app->chrome);
    if (app->active_page != APP_PAGE_ACTIVATION)
        activation_page_tick_background(&app->activation, ui, &app->chrome);
    if (app->active_page != APP_PAGE_SYSTEM_INFO)
        sysinfo_page_tick_background(&app->sysinfo, ui, &app->chrome);
}

static void draw_main_content(cui_ctx *ui, app_state *app, bool narrow) {
    if (app->active_page < 0 || app->active_page >= APP_PAGE_COUNT)
        app->active_page = APP_PAGE_APPS;
    const app_page_info *page = &k_pages[app->active_page];

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        cui_row(ui, .width = CUI_FILL, .pad_x = narrow ? 16.0f : 24.0f, .pad_y = 10,
                .gap = 10, .align = CUI_ALIGN_CENTER) {
            if (cui_icon_button(ui, CUI_ICON_PANEL_LEFT,
                                .size = CUI_SIZE_SM,
                                .tooltip = "Toggle sidebar",
                                .shortcut = sidebar_shortcut_label(app, ui))) {
                on_toggle_sidebar(ui, app);
            }
            cui_heading(ui, page->label, 4);
        }
        cui_separator(ui);
        tick_inactive_pages(app, ui);

        switch (app->active_page) {
        case APP_PAGE_FRESH_INSTALL:
            fresh_page_draw(&app->fresh, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_APPS:
            apps_page_draw(&app->apps, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_TWEAK:
            tweak_page_draw(&app->tweak, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_CLEANER:
            cleaner_page_draw(&app->cleaner, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_DISK_TOOLS:
            disk_page_draw(&app->disk, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_FILE_TOOLS:
            filetools_page_draw(&app->filetools, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_NETWORK:
            network_page_draw(&app->network, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_ENV:
            env_page_draw(&app->env, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_POWER:
            power_page_draw(&app->power, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_DRIVERS:
            drivers_page_draw(&app->drivers, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_STARTUP:
            startup_page_draw(&app->startup, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_CTXMENU:
            ctxmenu_page_draw(&app->ctxmenu, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_REPAIR:
            repair_page_draw(&app->repair, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_DIAG:
            diag_page_draw(&app->diag, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_ACTIVATION:
            activation_page_draw(&app->activation, ui, &app->chrome, narrow);
            break;
        case APP_PAGE_SYSTEM_INFO:
            sysinfo_page_draw(&app->sysinfo, ui, &app->chrome, narrow);
            break;
        default:
            apps_page_draw(&app->apps, ui, &app->chrome, narrow);
            break;
        }
    }
}

static void sync_general_settings(app_state *app, bool force_all) {
    if (!app) return;
    const app_settings *st = app_chrome_settings(&app->chrome);
    bool bulk = force_all || (app->chrome.settings_bulk_revision != app->synced_bulk_revision);

    if (bulk || st->general.silent_winget != app->synced_silent_winget) {
        app->fresh.plan.silent_winget = st->general.silent_winget;
        app->apps.silent_mode = st->general.silent_winget;
        app->synced_silent_winget = st->general.silent_winget;
    }
    if (bulk || st->general.auto_open_log != app->synced_auto_open_log) {
        app->fresh.auto_open_log = st->general.auto_open_log;
        app->repair.auto_open_log = st->general.auto_open_log;
        app->synced_auto_open_log = st->general.auto_open_log;
    }
    if (bulk || st->general.create_restore_point != app->synced_create_restore_point) {
        app->fresh.plan.create_restore_point = st->general.create_restore_point;
        app->fresh.plan.profile = fresh_plan_detect_profile(&app->fresh.plan);
        app->tweak.create_restore_point = st->general.create_restore_point;
        app->synced_create_restore_point = st->general.create_restore_point;
    }
    app->synced_bulk_revision = app->chrome.settings_bulk_revision;
}

static void append_busy_line(char *summary, size_t cap, size_t *pos, const char *line) {
    if (!summary || cap == 0 || !pos || !line || !line[0] || *pos + 1 >= cap) return;
    int n = snprintf(summary + *pos, cap - *pos, "%s%s", *pos > 0 ? "\n" : "", line);
    if (n > 0) {
        size_t added = (size_t)n;
        *pos = (*pos + added < cap) ? (*pos + added) : (cap - 1);
    }
}

static bool check_active_jobs(char *summary, size_t summary_cap, void *user) {
    app_state *app = user;
    if (summary && summary_cap > 0) summary[0] = '\0';
    if (!app) return false;

    bool busy = false;
    size_t pos = 0;

    if (app->fresh.service) {
        fresh_service_status st;
        fresh_service_get_status(app->fresh.service, &st);
        if (st.run_active) {
            busy = true;
            char line[128];
            snprintf(line, sizeof line, "Fresh Install (setup in progress, %zu/%zu steps done)",
                     st.steps_done, st.steps_planned);
            append_busy_line(summary, summary_cap, &pos, line);
        }
    }

    if (app->apps.service) {
        winget_service_status st;
        winget_service_get_status(app->apps.service, &st);
        if (st.queue_running || st.queued_count > 0) {
            busy = true;
            size_t total = st.queued_count + (st.queue_running ? 1 : 0);
            char line[96];
            snprintf(line, sizeof line, "Apps (%zu WinGet %s in progress)",
                     total, total == 1 ? "task" : "tasks");
            append_busy_line(summary, summary_cap, &pos, line);
        }
    }

    if (app->tweak.service) {
        tweak_service_status st;
        tweak_service_get_status(app->tweak.service, &st);
        if (st.apply_busy) {
            busy = true;
            append_busy_line(summary, summary_cap, &pos, "Tweak (applying Windows changes)");
        }
    }

    if (app->tweak.bloat_service) {
        bloat_service_status st;
        bloat_service_get_status(app->tweak.bloat_service, &st);
        if (st.queue_running || st.queued_count > 0) {
            busy = true;
            size_t total = st.queued_count + (st.queue_running ? 1 : 0);
            char line[96];
            snprintf(line, sizeof line, "Tweak (%zu app removal %s in progress)",
                     total, total == 1 ? "task" : "tasks");
            append_busy_line(summary, summary_cap, &pos, line);
        }
    }

    if (app->cleaner.service) {
        cleaner_service_status st;
        cleaner_service_get_status(app->cleaner.service, &st);
        if (st.clean_busy && !st.clean_dry_run) {
            busy = true;
            append_busy_line(summary, summary_cap, &pos, "Cleaner (deleting cleanup targets)");
        }
    }

    if (app->disk.service) {
        disk_service_status st;
        disk_service_get_status(app->disk.service, &st);
        if (st.wipe_active) {
            busy = true;
            char line[224];
            snprintf(line, sizeof line, "Disk Tools (wiping %s — %.0f%%)",
                     st.wipe_target_label[0] ? st.wipe_target_label : "drive",
                     (double)(st.overall_progress * 100.0f));
            append_busy_line(summary, summary_cap, &pos, line);
        } else if (st.fix_active) {
            busy = true;
            char line[224];
            snprintf(line, sizeof line, "Disk Tools (restoring full capacity on %s)",
                     st.wipe_target_label[0] ? st.wipe_target_label : "drive");
            append_busy_line(summary, summary_cap, &pos, line);
        } else if (st.bench_active) {
            busy = true;
            append_busy_line(summary, summary_cap, &pos, "Disk Tools (running speed benchmark)");
        } else if (st.usb_test_active) {
            busy = true;
            append_busy_line(summary, summary_cap, &pos, "Disk Tools (running USB capacity verification)");
        }
    }

    if (app->filetools.service && filetools_service_is_busy(app->filetools.service)) {
        busy = true;
        append_busy_line(summary, summary_cap, &pos, "File Tools (file operation in progress)");
    }

    if (app->network.service && network_service_is_busy(app->network.service)) {
        busy = true;
        append_busy_line(summary, summary_cap, &pos, "Network & Firewall (applying network changes)");
    }

    if (app->env.service && env_service_is_busy(app->env.service)) {
        busy = true;
        append_busy_line(summary, summary_cap, &pos, "Environment & PATH (saving environment variables)");
    }

    if (app->power.service && power_service_is_busy(app->power.service)) {
        busy = true;
        append_busy_line(summary, summary_cap, &pos, "Power & Battery (applying power plan settings)");
    }

    if (app->drivers.service) {
        drivers_service_status st;
        drivers_service_get_status(app->drivers.service, &st);
        if (st.queue_running || st.queued_count > 0) {
            busy = true;
            size_t total = st.queued_count + (st.queue_running ? 1 : 0);
            char line[96];
            snprintf(line, sizeof line, "Drivers (%zu %s in progress)",
                     total, total == 1 ? "task" : "tasks");
            append_busy_line(summary, summary_cap, &pos, line);
        }
    }

    if (app->startup.service) {
        startup_service_status st;
        startup_service_get_status(app->startup.service, &st);
        if (st.action_busy || st.queued_actions > 0) {
            busy = true;
            size_t total = st.queued_actions + (st.action_busy ? 1 : 0);
            char line[128];
            snprintf(line, sizeof line, "Startup & Services (%zu %s in progress)",
                     total, total == 1 ? "change" : "changes");
            append_busy_line(summary, summary_cap, &pos, line);
        }
    }

    if (app->ctxmenu.service) {
        ctxmenu_service_status st;
        ctxmenu_service_get_status(app->ctxmenu.service, &st);
        if (st.action_busy || st.queued_actions > 0) {
            busy = true;
            size_t total = st.queued_actions + (st.action_busy ? 1 : 0);
            char line[128];
            snprintf(line, sizeof line, "Context Menu (%zu %s in progress)",
                     total, total == 1 ? "change" : "changes");
            append_busy_line(summary, summary_cap, &pos, line);
        }
    }

    if (app->repair.service) {
        repair_service_status st;
        repair_service_get_status(app->repair.service, &st);
        if (st.queue_running || st.queued_count > 0) {
            busy = true;
            size_t total = st.queued_count + (st.queue_running ? 1 : 0);
            char line[96];
            snprintf(line, sizeof line, "Repair (%zu repair %s in progress)",
                     total, total == 1 ? "task" : "tasks");
            append_busy_line(summary, summary_cap, &pos, line);
        }
    }

    if (app->activation.service) {
        activation_service_status st;
        activation_service_get_status(app->activation.service, &st);
        if (st.script_running) {
            busy = true;
            char line[128];
            snprintf(line, sizeof line, "Activation (running %s)",
                     st.active_label[0] ? st.active_label : "script");
            append_busy_line(summary, summary_cap, &pos, line);
        }
    }

    if (app->sysinfo.service) {
        sysinfo_service_status st;
        sysinfo_service_get_status(app->sysinfo.service, &st);
        if (st.pawnio_installing) {
            busy = true;
            append_busy_line(summary, summary_cap, &pos,
                             "System Info (installing PawnIO sensor driver)");
        }
    }

    return busy;
}

static void frame(cui_ctx *ui, void *user) {
    app_state *app = user;
    sync_general_settings(app, false);
    bool narrow = is_narrow_viewport(ui);
    if (!narrow) app->drawer_open = false;
    app_chrome_set_action_checked(&app->chrome, "toggle_sidebar",
                                  narrow ? app->drawer_open : !app->sidebar_collapsed);
    app_chrome_set_action_enabled(&app->chrome, "save", page_supports_save(app->active_page));

    app_chrome_begin_frame(&app->chrome, ui);

    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL,
            .align = CUI_ALIGN_STRETCH, .bg = CUI_COLOR_BACKGROUND) {
        if (!narrow && !app->sidebar_collapsed) {
            draw_sidebar(ui, app);
            cui_separator(ui);
        }
        draw_main_content(ui, app, narrow);
    }

    cui_sheet(ui, APP_NAME, &app->drawer_open, .side = CUI_SIDE_LEFT, .size = 260) {
        cui_id_scope(ui, "sidebar-drawer") {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 2) {
                cui_scroll(ui, .id = "sidebar-drawer-nav", .height = CUI_FILL, .gap = 2) {
                    draw_sidebar_items(ui, app, "sidebar-drawer");
                }
                draw_sidebar_footer(ui, app);
            }
        }
    }

    app_chrome_end_frame(&app->chrome, ui);
    sync_general_settings(app, false);

    bool ch_bloat = false, ch_tweaks = false, ch_apps = false;
    if (fresh_page_consume_changes(&app->fresh, &ch_bloat, &ch_tweaks, &ch_apps)) {
        if (ch_bloat && app->tweak.bloat_service && app->tweak.bloat_initial_scan_started) {
            bloat_service_request_apps_scan(app->tweak.bloat_service);
        }
        if (ch_tweaks && app->tweak.service && app->tweak.initial_scan_started) {
            tweak_service_request_scan(app->tweak.service);
        }
        if (ch_apps && app->apps.service && app->apps.initial_refresh_started) {
            winget_service_request_refresh(app->apps.service);
            if (app->apps.icons) app_icons_refresh_index(app->apps.icons);
        }
    }
}

/* ---------------- Headless / Scriptable CLI Runners ---------------- */

static void headless_plan_log(const char *line, void *user) {
    (void)user;
    if (line) fputs(line, stdout);
    fflush(stdout);
}

static char *read_text_file_alloc(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 16 * 1024 * 1024) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

static int run_headless_apply_plan(const char *plan_path, const char *settings_dir) {
    char *json = read_text_file_alloc(plan_path);
    if (!json) {
        fprintf(stderr, "WinKit: could not read plan file '%s'\n", plan_path);
        return 1;
    }
    fresh_plan plan;
    size_t matched = 0;
    bool parsed = fresh_plan_from_json(json, &plan, &matched);
    free(json);
    if (!parsed) {
        fprintf(stderr, "WinKit: invalid Fresh Install JSON plan '%s'\n", plan_path);
        return 1;
    }
    fprintf(stdout, "WinKit: applying Fresh Install plan '%s' (%zu packages matched)...\n",
            plan_path, matched);
    fflush(stdout);
    char err[256] = "";
    bool ok = fresh_service_run_plan_sync(&plan, settings_dir, headless_plan_log, NULL,
                                          err, sizeof err);
    if (!ok) {
        fprintf(stderr, "WinKit: plan completed with errors: %s\n",
                err[0] ? err : "see log above");
        return 1;
    }
    fprintf(stdout, "WinKit: Fresh Install plan completed successfully.\n");
    return 0;
}

static int run_headless_clean_safe(bool dry_run, bool is_admin) {
    cleaner_target targets[CLEANER_MAX_TARGETS];
    size_t count = cleaner_build_default_targets(targets, CLEANER_MAX_TARGETS);
    uint64_t total_bytes = 0, total_files = 0, total_skipped = 0;
    size_t ran_targets = 0;
    bool cancel = false;

    fprintf(stdout, "WinKit: %s default safe cleanup targets...\n",
            dry_run ? "previewing (dry-run)" : "cleaning");
    for (size_t i = 0; i < count; ++i) {
        const cleaner_target *t = &targets[i];
        if (!t->default_selected) continue;
        if (t->needs_admin && !is_admin) {
            fprintf(stdout, "  [skip admin] %s\n", t->name);
            continue;
        }
        if (t->kind != CLEANER_KIND_DIRS) continue;
        uint64_t t_bytes = 0, t_files = 0, t_skip = 0;
        for (size_t p = 0; p < t->path_count; ++p) {
            cleaner_dir_stats st;
            memset(&st, 0, sizeof st);
            uint64_t min_age = t->respect_recent_filter ? (24ULL * 3600ULL) : 0ULL;
            if (cleaner_clean_directory(t->paths[p], t->file_pattern, min_age,
                                        dry_run, &cancel, &st)) {
                t_bytes += st.bytes;
                t_files += st.files;
                t_skip += st.skipped;
            }
        }
        char sz[32];
        winkit_format_bytes(t_bytes, WINKIT_BYTES_DEFAULT, sz, sizeof sz);
        fprintf(stdout, "  %-34s %10s (%llu files)\n",
                t->name, sz, (unsigned long long)t_files);
        total_bytes += t_bytes;
        total_files += t_files;
        total_skipped += t_skip;
        ran_targets++;
    }
    char total_sz[32];
    winkit_format_bytes(total_bytes, WINKIT_BYTES_DEFAULT, total_sz, sizeof total_sz);
    fprintf(stdout, "Total %s: %s (%llu files, %llu skipped across %zu targets)\n",
            dry_run ? "reclaimable" : "freed",
            total_sz, (unsigned long long)total_files,
            (unsigned long long)total_skipped, ran_targets);
    if (!dry_run) {
        char det[192];
        snprintf(det, sizeof det, "Freed %s (%llu files across %zu targets)",
                 total_sz, (unsigned long long)total_files, ran_targets);
        winkit_history_record("Cleaner", "cleaner", "CLI safe cleanup (--clean-safe)",
                              det, "", true);
    }
    return 0;
}

static int run_headless_export_sysinfo(const char *out_path) {
    sysinfo_service *svc = sysinfo_service_create();
    if (!svc) {
        fprintf(stderr, "WinKit: could not create sysinfo service.\n");
        return 1;
    }
    sysinfo_service_scan_sync(svc);
    sysinfo_snapshot snap;
    sysinfo_snapshot_init(&snap);
    sysinfo_telemetry tel;
    memset(&tel, 0, sizeof tel);
    bool got = sysinfo_service_copy_snapshot(svc, &snap);
    sysinfo_service_sample_telemetry(svc, &tel);
    sysinfo_service_destroy(svc);
    if (!got) {
        sysinfo_snapshot_free(&snap);
        fprintf(stderr, "WinKit: failed to collect system snapshot.\n");
        return 1;
    }

    char *content = NULL;
    if (winkit_str_ends_with_ci(out_path, ".json")) {
        content = sysinfo_format_full_report_json(&snap, &tel);
    } else if (winkit_str_ends_with_ci(out_path, ".md")) {
        content = sysinfo_format_full_report_markdown(&snap, &tel);
    } else if (winkit_str_ends_with_ci(out_path, ".html") || winkit_str_ends_with_ci(out_path, ".htm")) {
        content = sysinfo_format_full_report_html(&snap, &tel);
    } else {
        content = sysinfo_format_full_report_text(&snap, &tel);
    }
    sysinfo_snapshot_free(&snap);

    if (!content) {
        fprintf(stderr, "WinKit: failed to format system info report.\n");
        return 1;
    }
    bool ok = sysinfo_write_utf8_file(out_path, content);
    free(content);
    if (!ok) {
        fprintf(stderr, "WinKit: could not write '%s'\n", out_path);
        return 1;
    }
    fprintf(stdout, "WinKit: exported system info report to '%s'\n", out_path);
    return 0;
}

int main(int argc, char **argv) {
    static app_state app;
    static const app_action_desc actions[] = {
        {
            .id = "save",
            .title = "Export…",
            .icon = CUI_ICON_SAVE,
            .menu = APP_MENU_FILE,
            .default_combo = { CUI_MOD_PRIMARY, CUI_KEY_S },
            .on_trigger = on_save,
        },
        {
            .id = "find",
            .title = "Find",
            .icon = CUI_ICON_SEARCH,
            .menu = APP_MENU_EDIT,
            .default_combo = { CUI_MOD_PRIMARY, CUI_KEY_F },
            .on_trigger = on_find,
        },
        {
            .id = "toggle_sidebar",
            .title = "Show Sidebar",
            .icon = CUI_ICON_PANEL_LEFT,
            .menu = APP_MENU_VIEW,
            .default_combo = { CUI_MOD_PRIMARY, CUI_KEY_B },
            .checked = true,
            .on_trigger = on_toggle_sidebar,
        },
    };

    for (int i = 0; i < APP_PAGE_COUNT; ++i) {
        app.page_navs[i] = (app_page_nav){ .app = &app, .page = (app_page)i };
    }

    int exit_code = 0;
    if (!app_chrome_init(&app.chrome, argc, argv, &exit_code))
        return exit_code;

    char settings_dir[4096] = { 0 };
    app_settings_dir(settings_dir, sizeof settings_dir, app.chrome.cli.settings_path, true);
    winkit_history_init(settings_dir);

    /* Headless CLI automation modes exit without creating a GUI window. */
    if (app.chrome.cli.apply_plan_path || app.chrome.cli.clean_safe ||
        app.chrome.cli.clean_dry_run || app.chrome.cli.export_sysinfo_path) {
        int rc = 0;
        if (app.chrome.cli.apply_plan_path) {
            rc = run_headless_apply_plan(app.chrome.cli.apply_plan_path, settings_dir);
        }
        if (rc == 0 && (app.chrome.cli.clean_safe || app.chrome.cli.clean_dry_run)) {
            rc = run_headless_clean_safe(app.chrome.cli.clean_dry_run,
                                         app_chrome_is_admin(&app.chrome));
        }
        if (rc == 0 && app.chrome.cli.export_sysinfo_path) {
            rc = run_headless_export_sysinfo(app.chrome.cli.export_sysinfo_path);
        }
        winkit_history_shutdown();
        app_chrome_shutdown(&app.chrome);
        return rc;
    }

    const app_settings *st = app_chrome_settings(&app.chrome);
    const char *start_page = (app.chrome.cli.initial_page && app.chrome.cli.initial_page[0])
        ? app.chrome.cli.initial_page
        : st->general.default_page;
    app.active_page = resolve_initial_page(start_page);

    fresh_page_init(&app.fresh, app.chrome.env_screenshot_mode, settings_dir);
    fresh_page_set_navigator(&app.fresh, on_navigate_slug, &app);
    apps_page_init(&app.apps, app.chrome.env_screenshot_mode);
    apps_page_configure_cache(&app.apps, settings_dir);
    fresh_page_set_icon_cache(&app.fresh, app.apps.icons);
    fresh_page_set_winget_service(&app.fresh, app.apps.service);
    tweak_page_init(&app.tweak, app.chrome.env_screenshot_mode, settings_dir);
    cleaner_page_init(&app.cleaner, app.chrome.env_screenshot_mode);
    disk_page_init(&app.disk, app.chrome.env_screenshot_mode);
    disk_page_set_navigator(&app.disk, on_navigate_slug, &app);
    filetools_page_init(&app.filetools, app.chrome.env_screenshot_mode, settings_dir);
    network_page_init(&app.network, app.chrome.env_screenshot_mode, settings_dir);
    env_page_init(&app.env, app.chrome.env_screenshot_mode, settings_dir);
    power_page_init(&app.power, app.chrome.env_screenshot_mode, settings_dir);
    drivers_page_init(&app.drivers, app.chrome.env_screenshot_mode);
    startup_page_init(&app.startup, app.chrome.env_screenshot_mode);
    ctxmenu_page_init(&app.ctxmenu, app.chrome.env_screenshot_mode, settings_dir);
    repair_page_init(&app.repair, app.chrome.env_screenshot_mode);
    diag_page_init(&app.diag, app.chrome.env_screenshot_mode, settings_dir);
    activation_page_init(&app.activation, app.chrome.env_screenshot_mode);
    sysinfo_page_init(&app.sysinfo, app.chrome.env_screenshot_mode);

    apply_initial_subtab(&app, start_page);
    sync_general_settings(&app, true);

    app_chrome_register_actions(&app.chrome, actions,
                                sizeof actions / sizeof actions[0], &app);
    app_chrome_set_action_enabled(&app.chrome, "save", page_supports_save(app.active_page));
    app_chrome_set_palette_provider(&app.chrome, provide_palette_commands, &app);
    app_chrome_set_quit_guard(&app.chrome, check_active_jobs, &app);

    cui_app_desc desc = app_chrome_app_desc(&app.chrome);
    int status = cui_app_run(&desc, frame, &app);

    sysinfo_page_shutdown(&app.sysinfo);
    activation_page_shutdown(&app.activation);
    diag_page_shutdown(&app.diag);
    repair_page_shutdown(&app.repair);
    ctxmenu_page_shutdown(&app.ctxmenu);
    startup_page_shutdown(&app.startup);
    drivers_page_shutdown(&app.drivers);
    power_page_shutdown(&app.power);
    env_page_shutdown(&app.env);
    network_page_shutdown(&app.network);
    filetools_page_shutdown(&app.filetools);
    disk_page_shutdown(&app.disk);
    cleaner_page_shutdown(&app.cleaner);
    tweak_page_shutdown(&app.tweak);
    fresh_page_shutdown(&app.fresh);
    apps_page_shutdown(&app.apps);
    winkit_history_shutdown();
    app_chrome_shutdown(&app.chrome);
    return status;
}
