#include <cui/cui_app.h>
#include <cui/cui.h>
#include <stdio.h>
#include "app_chrome.h"
#include "winkit_common.h"
#include "fresh_page.h"
#include "apps_page.h"
#include "tweak_page.h"
#include "cleaner_page.h"
#include "disk_page.h"
#include "drivers_page.h"
#include "startup_page.h"
#include "ctxmenu_page.h"
#include "repair_page.h"
#include "activation_page.h"
#include "sysinfo_page.h"

#define SIDEBAR_NARROW_BREAKPOINT 640.0f

typedef enum {
    APP_PAGE_FRESH_INSTALL = 0,
    APP_PAGE_APPS,
    APP_PAGE_TWEAK,
    APP_PAGE_CLEANER,
    APP_PAGE_DISK_TOOLS,
    APP_PAGE_DRIVERS,
    APP_PAGE_STARTUP,
    APP_PAGE_CTXMENU,
    APP_PAGE_REPAIR,
    APP_PAGE_ACTIVATION,
    APP_PAGE_SYSTEM_INFO,
    APP_PAGE_COUNT,
} app_page;

typedef struct {
    const char *label;
    const char *slug;
    const char *icon;
    const char *description;
} app_page_info;

static const app_page_info k_pages[APP_PAGE_COUNT] = {
    {
        .label = "Fresh Install",
        .slug = "fresh-install",
        .icon = CUI_ICON_ROCKET,
        .description = "Guided post-install setup for a fresh Windows PC (Restore Point, debloat, tweaks, runtimes & apps).",
    },
    {
        .label = "Apps",
        .slug = "apps",
        .icon = CUI_ICON_PACKAGE,
        .description = "Install, update, and manage Windows applications.",
    },
    {
        .label = "Tweak",
        .slug = "tweak",
        .icon = CUI_ICON_SLIDERS_HORIZONTAL,
        .description = "Configure Windows system tweaks and remove preinstalled bloatware apps.",
    },
    {
        .label = "Cleaner",
        .slug = "cleaner",
        .icon = CUI_ICON_SPARKLES,
        .description = "Clean temporary files, caches, and explore disk space usage.",
    },
    {
        .label = "Disk Tools",
        .slug = "disk-tools",
        .icon = CUI_ICON_DATABASE,
        .description = "Inspect internal, external, and USB drives and permanently wipe drives or free space.",
    },
    {
        .label = "Drivers",
        .slug = "drivers",
        .icon = CUI_ICON_CPU,
        .description = "Inspect, back up, and update hardware drivers.",
    },
    {
        .label = "Startup & Services",
        .slug = "startup",
        .icon = CUI_ICON_ZAP,
        .description = "Manage Windows startup apps, scheduled tasks, Windows services, and running processes.",
    },
    {
        .label = "Context Menu",
        .slug = "context-menu",
        .icon = CUI_ICON_MENU,
        .description = "Manage Windows right-click shell verbs, shell extensions, Send To destinations, and New file templates.",
    },
    {
        .label = "Repair",
        .slug = "repair",
        .icon = CUI_ICON_SHIELD,
        .description = "Run SFC/DISM integrity checks, reset Windows Update or network stack, and manage Restore Points.",
    },
    {
        .label = "Activation",
        .slug = "activation",
        .icon = CUI_ICON_KEY_ROUND,
        .description = "Inspect Windows activation status and run URL or local scripts.",
    },
    {
        .label = "System Info",
        .slug = "system-info",
        .icon = CUI_ICON_MONITOR,
        .description = "Inspect hardware specs, storage, network, and Windows details.",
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
    drivers_page_state drivers;
    startup_page_state startup;
    ctxmenu_page_state ctxmenu;
    repair_page_state repair;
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
        winkit_str_eq_ci(name, "disk-analyzer"))
        return APP_PAGE_CLEANER;
    if (winkit_str_eq_ci(name, "disk") || winkit_str_eq_ci(name, "disks") ||
        winkit_str_eq_ci(name, "disk-tools") || winkit_str_eq_ci(name, "disk_tools") ||
        winkit_str_eq_ci(name, "wiper") || winkit_str_eq_ci(name, "drive-wiper") ||
        winkit_str_eq_ci(name, "drive_wiper"))
        return APP_PAGE_DISK_TOOLS;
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
    if (winkit_str_eq_ci(name, "activation") || winkit_str_eq_ci(name, "license") ||
        winkit_str_eq_ci(name, "licensing"))
        return APP_PAGE_ACTIVATION;
    if (winkit_str_eq_ci(name, "sysinfo") || winkit_str_eq_ci(name, "system-info") ||
        winkit_str_eq_ci(name, "system_info") || winkit_str_eq_ci(name, "system"))
        return APP_PAGE_SYSTEM_INFO;
    return APP_PAGE_APPS;
}

static bool is_narrow_viewport(cui_ctx *ui) {
    return ui && cui_viewport_size(ui).x < SIDEBAR_NARROW_BREAKPOINT;
}

static bool page_supports_save(app_page page) {
    return page == APP_PAGE_FRESH_INSTALL || page == APP_PAGE_SYSTEM_INFO ||
           page == APP_PAGE_TWEAK || page == APP_PAGE_STARTUP ||
           page == APP_PAGE_CTXMENU;
}

static void select_page(app_state *app, cui_ctx *ui, app_page page) {
    if (page < 0 || page >= APP_PAGE_COUNT) return;
    if (app->active_page != page) {
        app->active_page = page;
        if (ui) cui_scroll_to(ui, "page-body", 0.0f);
    }
    app->drawer_open = false;
}

static void on_fresh_navigate(cui_ctx *ui, const char *slug, void *user) {
    app_state *app = user;
    if (!app || !slug || !slug[0]) return;
    select_page(app, ui, resolve_initial_page(slug));
}

static void on_save(cui_ctx *ui, void *user) {
    app_state *app = user;
    if (app->active_page == APP_PAGE_FRESH_INSTALL) {
        fresh_page_trigger_export(&app->fresh, ui, &app->chrome);
    } else if (app->active_page == APP_PAGE_SYSTEM_INFO) {
        sysinfo_page_trigger_export(&app->sysinfo, ui, &app->chrome);
    } else if (app->active_page == APP_PAGE_TWEAK) {
        tweak_page_trigger_export(&app->tweak, ui, &app->chrome);
    } else if (app->active_page == APP_PAGE_STARTUP) {
        startup_page_trigger_export(&app->startup, ui, &app->chrome);
    } else if (app->active_page == APP_PAGE_CTXMENU) {
        ctxmenu_page_trigger_export(&app->ctxmenu, ui, &app->chrome);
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
    drivers_page_provide_palette_commands(&app->drivers, builder);
    startup_page_provide_palette_commands(&app->startup, builder);
    ctxmenu_page_provide_palette_commands(&app->ctxmenu, builder);
    repair_page_provide_palette_commands(&app->repair, builder);
    activation_page_provide_palette_commands(&app->activation, builder);
    sysinfo_page_provide_palette_commands(&app->sysinfo, builder);
}

static const char *sidebar_shortcut_label(const app_state *app, cui_ctx *ui) {
    const app_settings *settings = app_chrome_settings(&app->chrome);
    int idx = app_settings_find_keybinding(settings, "toggle_sidebar");
    if (idx < 0 || settings->keybindings[idx].combo.key == CUI_KEY_NONE) return NULL;
    return cui_shortcut_label(ui, settings->keybindings[idx].combo);
}

static void draw_sidebar_items(cui_ctx *ui, app_state *app, const char *group) {
    cui_nav_section(ui, "Tools");
    for (int i = 0; i < APP_PAGE_COUNT; ++i) {
        const app_page_info *page = &k_pages[i];
        const char *badge = NULL;
        if (i == APP_PAGE_FRESH_INSTALL) badge = fresh_page_sidebar_badge(&app->fresh);
        else if (i == APP_PAGE_APPS) badge = apps_page_sidebar_badge(&app->apps);
        else if (i == APP_PAGE_TWEAK) badge = tweak_page_sidebar_badge(&app->tweak);
        else if (i == APP_PAGE_CLEANER) badge = cleaner_page_sidebar_badge(&app->cleaner);
        else if (i == APP_PAGE_DISK_TOOLS) badge = disk_page_sidebar_badge(&app->disk);
        else if (i == APP_PAGE_DRIVERS) badge = drivers_page_sidebar_badge(&app->drivers);
        else if (i == APP_PAGE_STARTUP) badge = startup_page_sidebar_badge(&app->startup);
        else if (i == APP_PAGE_CTXMENU) badge = ctxmenu_page_sidebar_badge(&app->ctxmenu);
        else if (i == APP_PAGE_REPAIR) badge = repair_page_sidebar_badge(&app->repair);
        else if (i == APP_PAGE_ACTIVATION) badge = activation_page_sidebar_badge(&app->activation);
        if (cui_nav_item(ui, page->label,
                         .icon = page->icon,
                         .badge = badge,
                         .selected = app->active_page == (app_page)i,
                         .group = group)) {
            select_page(app, ui, (app_page)i);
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
    cui_column(ui, .width = CUI_PX(220), .height = CUI_FILL,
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
    if (app->active_page != APP_PAGE_DRIVERS)
        drivers_page_tick_background(&app->drivers, ui, &app->chrome);
    if (app->active_page != APP_PAGE_STARTUP)
        startup_page_tick_background(&app->startup, ui, &app->chrome);
    if (app->active_page != APP_PAGE_CTXMENU)
        ctxmenu_page_tick_background(&app->ctxmenu, ui, &app->chrome);
    if (app->active_page != APP_PAGE_REPAIR)
        repair_page_tick_background(&app->repair, ui, &app->chrome);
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
        }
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

    const app_settings *st = app_chrome_settings(&app.chrome);
    const char *start_page = (app.chrome.cli.initial_page && app.chrome.cli.initial_page[0])
        ? app.chrome.cli.initial_page
        : st->general.default_page;
    app.active_page = resolve_initial_page(start_page);

    char settings_dir[4096] = { 0 };
    app_settings_dir(settings_dir, sizeof settings_dir, app.chrome.cli.settings_path, true);

    fresh_page_init(&app.fresh, app.chrome.env_screenshot_mode, settings_dir);
    fresh_page_set_navigator(&app.fresh, on_fresh_navigate, &app);
    apps_page_init(&app.apps, app.chrome.env_screenshot_mode);
    apps_page_configure_cache(&app.apps, settings_dir);
    fresh_page_set_icon_cache(&app.fresh, app.apps.icons);
    fresh_page_set_winget_service(&app.fresh, app.apps.service);
    tweak_page_init(&app.tweak, app.chrome.env_screenshot_mode, settings_dir);
    cleaner_page_init(&app.cleaner, app.chrome.env_screenshot_mode);
    disk_page_init(&app.disk, app.chrome.env_screenshot_mode);
    disk_page_set_navigator(&app.disk, on_fresh_navigate, &app);
    drivers_page_init(&app.drivers, app.chrome.env_screenshot_mode);
    startup_page_init(&app.startup, app.chrome.env_screenshot_mode);
    ctxmenu_page_init(&app.ctxmenu, app.chrome.env_screenshot_mode, settings_dir);
    repair_page_init(&app.repair, app.chrome.env_screenshot_mode);
    activation_page_init(&app.activation, app.chrome.env_screenshot_mode);
    sysinfo_page_init(&app.sysinfo, app.chrome.env_screenshot_mode);
    if (start_page && (winkit_str_eq_ci(start_page, "analyzer") ||
                       winkit_str_eq_ci(start_page, "disk-analyzer"))) {
        app.cleaner.active_tab = CLEANER_TAB_ANALYZER;
    } else if (start_page && (winkit_str_eq_ci(start_page, "wiper") ||
                              winkit_str_eq_ci(start_page, "drive-wiper") ||
                              winkit_str_eq_ci(start_page, "drive_wiper"))) {
        app.disk.active_tab = DISK_TAB_WIPER;
    } else if (start_page && winkit_str_eq_ci(start_page, "restore-points")) {
        app.repair.active_tab = REPAIR_TAB_RESTORE_POINTS;
    } else if (start_page && (winkit_str_eq_ci(start_page, "tasks") ||
                              winkit_str_eq_ci(start_page, "scheduled-tasks") ||
                              winkit_str_eq_ci(start_page, "scheduled_tasks"))) {
        app.startup.active_tab = STARTUP_TAB_TASKS;
    } else if (start_page && winkit_str_eq_ci(start_page, "services")) {
        app.startup.active_tab = STARTUP_TAB_SERVICES;
    } else if (start_page && winkit_str_eq_ci(start_page, "processes")) {
        app.startup.active_tab = STARTUP_TAB_PROCESSES;
    } else if (start_page && winkit_str_eq_ci(start_page, "shell-extensions")) {
        app.ctxmenu.active_tab = CTXMENU_TAB_EXTS;
    } else if (start_page && winkit_str_eq_ci(start_page, "sendto")) {
        app.ctxmenu.active_tab = CTXMENU_TAB_SENDTO;
    } else if (start_page && winkit_str_eq_ci(start_page, "new-menu")) {
        app.ctxmenu.active_tab = CTXMENU_TAB_NEWMENU;
    }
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
    repair_page_shutdown(&app.repair);
    ctxmenu_page_shutdown(&app.ctxmenu);
    startup_page_shutdown(&app.startup);
    drivers_page_shutdown(&app.drivers);
    disk_page_shutdown(&app.disk);
    cleaner_page_shutdown(&app.cleaner);
    tweak_page_shutdown(&app.tweak);
    fresh_page_shutdown(&app.fresh);
    apps_page_shutdown(&app.apps);
    app_chrome_shutdown(&app.chrome);
    return status;
}
