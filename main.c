#include <cui/cui_app.h>
#include <cui/cui.h>
#include <stdio.h>
#include "app_chrome.h"
#include "apps_page.h"
#include "drivers_page.h"
#include "sysinfo_page.h"
#include <ctype.h>

#define SIDEBAR_NARROW_BREAKPOINT 640.0f

typedef enum {
    APP_PAGE_APPS = 0,
    APP_PAGE_TWEAK,
    APP_PAGE_CLEANER,
    APP_PAGE_DRIVERS,
    APP_PAGE_REMOVE_BLOAT,
    APP_PAGE_SYSTEM_INFO,
    APP_PAGE_COUNT,
} app_page;

typedef struct {
    const char *label;
    const char *icon;
    const char *description;
} app_page_info;

static const app_page_info k_pages[APP_PAGE_COUNT] = {
    {
        .label = "Apps",
        .icon = CUI_ICON_PACKAGE,
        .description = "Install, update, and manage Windows applications.",
    },
    {
        .label = "Tweak",
        .icon = CUI_ICON_SLIDERS_HORIZONTAL,
        .description = "Configure Windows system and performance tweaks.",
    },
    {
        .label = "Cleaner",
        .icon = CUI_ICON_SPARKLES,
        .description = "Clean temporary files, caches, and system clutter.",
    },
    {
        .label = "Drivers",
        .icon = CUI_ICON_CPU,
        .description = "Inspect, back up, and update hardware drivers.",
    },
    {
        .label = "Remove Bloat",
        .icon = CUI_ICON_TRASH_2,
        .description = "Remove preinstalled apps and unwanted components.",
    },
    {
        .label = "System Info",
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
    apps_page_state apps;
    drivers_page_state drivers;
    sysinfo_page_state sysinfo;
    app_page active_page;
    bool sidebar_collapsed;
    bool drawer_open;
    app_page_nav page_navs[APP_PAGE_COUNT];
};

static bool page_name_eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static app_page resolve_initial_page(const char *name) {
    if (!name || !name[0]) return APP_PAGE_APPS;
    if (page_name_eq_ci(name, "apps")) return APP_PAGE_APPS;
    if (page_name_eq_ci(name, "tweak")) return APP_PAGE_TWEAK;
    if (page_name_eq_ci(name, "cleaner")) return APP_PAGE_CLEANER;
    if (page_name_eq_ci(name, "drivers")) return APP_PAGE_DRIVERS;
    if (page_name_eq_ci(name, "bloat") || page_name_eq_ci(name, "remove-bloat"))
        return APP_PAGE_REMOVE_BLOAT;
    if (page_name_eq_ci(name, "sysinfo") || page_name_eq_ci(name, "system-info") ||
        page_name_eq_ci(name, "system_info") || page_name_eq_ci(name, "system"))
        return APP_PAGE_SYSTEM_INFO;
    return APP_PAGE_APPS;
}

static bool is_narrow_viewport(cui_ctx *ui) {
    return ui && cui_viewport_size(ui).x < SIDEBAR_NARROW_BREAKPOINT;
}

static void select_page(app_state *app, cui_ctx *ui, app_page page) {
    if (page < 0 || page >= APP_PAGE_COUNT) return;
    if (app->active_page != page) {
        app->active_page = page;
        if (ui) cui_scroll_to(ui, "page-body", 0.0f);
    }
    app->drawer_open = false;
}

static void on_save(cui_ctx *ui, void *user) {
    app_state *app = user;
    if (app->active_page == APP_PAGE_SYSTEM_INFO) {
        sysinfo_page_trigger_export(&app->sysinfo, ui, &app->chrome);
    } else {
        app_chrome_notify(&app->chrome, ui, "Save triggered.", CUI_TONE_SUCCESS);
    }
}

static void on_find(cui_ctx *ui, void *user) {
    app_state *app = user;
    if (app->active_page == APP_PAGE_APPS) {
        apps_page_focus_search(&app->apps);
    } else if (app->active_page == APP_PAGE_DRIVERS) {
        drivers_page_focus_search(&app->drivers);
    } else if (app->active_page == APP_PAGE_SYSTEM_INFO) {
        sysinfo_page_focus_search(&app->sysinfo);
    } else {
        app_chrome_notify(&app->chrome, ui, "Find triggered.", CUI_TONE_INFO);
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

static void provide_palette_commands(app_palette_builder *builder, void *user) {
    app_state *app = user;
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
    apps_page_provide_palette_commands(&app->apps, builder);
    drivers_page_provide_palette_commands(&app->drivers, builder);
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
        if (i == APP_PAGE_APPS) badge = apps_page_sidebar_badge(&app->apps);
        else if (i == APP_PAGE_DRIVERS) badge = drivers_page_sidebar_badge(&app->drivers);
        if (cui_nav_item(ui, page->label,
                         .icon = page->icon,
                         .badge = badge,
                         .selected = app->active_page == (app_page)i,
                         .group = group)) {
            select_page(app, ui, (app_page)i);
        }
    }
}

static void draw_sidebar(cui_ctx *ui, app_state *app) {
    cui_column(ui, .width = CUI_PX(220), .height = CUI_FILL,
               .bg = CUI_COLOR_SURFACE_MUTED,
               .pad_x = 12, .pad_top = 4, .pad_bottom = 12) {
        cui_scroll(ui, .id = "sidebar-nav", .gap = 2) {
            draw_sidebar_items(ui, app, "sidebar");
        }
    }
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
        if (app->active_page == APP_PAGE_APPS) {
            drivers_page_tick_background(&app->drivers, ui, &app->chrome);
            sysinfo_page_tick_background(&app->sysinfo, ui, &app->chrome);
            apps_page_draw(&app->apps, ui, &app->chrome, narrow);
        } else if (app->active_page == APP_PAGE_DRIVERS) {
            apps_page_tick_background(&app->apps, ui, &app->chrome);
            sysinfo_page_tick_background(&app->sysinfo, ui, &app->chrome);
            drivers_page_draw(&app->drivers, ui, &app->chrome, narrow);
        } else if (app->active_page == APP_PAGE_SYSTEM_INFO) {
            apps_page_tick_background(&app->apps, ui, &app->chrome);
            drivers_page_tick_background(&app->drivers, ui, &app->chrome);
            sysinfo_page_draw(&app->sysinfo, ui, &app->chrome, narrow);
        } else {
            apps_page_tick_background(&app->apps, ui, &app->chrome);
            drivers_page_tick_background(&app->drivers, ui, &app->chrome);
            sysinfo_page_tick_background(&app->sysinfo, ui, &app->chrome);
            cui_scroll(ui, .id = "page-body", .width = CUI_FILL, .height = CUI_FILL,
                       .pad = narrow ? 16.0f : 28.0f, .gap = 16, .fade_edges = true) {
                cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
                           .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                    cui_empty_state(ui, page->label,
                                    .icon = page->icon,
                                    .description = page->description);
                }
            }
        }
    }
}

static void frame(cui_ctx *ui, void *user) {
    app_state *app = user;
    bool narrow = is_narrow_viewport(ui);
    if (!narrow) app->drawer_open = false;
    app_chrome_set_action_checked(&app->chrome, "toggle_sidebar",
                                  narrow ? app->drawer_open : !app->sidebar_collapsed);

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
            cui_column(ui, .width = CUI_FILL, .gap = 2) {
                draw_sidebar_items(ui, app, "sidebar-drawer");
            }
        }
    }

    app_chrome_end_frame(&app->chrome, ui);
}

int main(int argc, char **argv) {
    static app_state app;
    static const app_action_desc actions[] = {
        {
            .id = "save",
            .title = "Save",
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
    app.active_page = resolve_initial_page(app.chrome.cli.initial_page);
    apps_page_init(&app.apps, app.chrome.env_screenshot_mode);
    drivers_page_init(&app.drivers, app.chrome.env_screenshot_mode);
    sysinfo_page_init(&app.sysinfo, app.chrome.env_screenshot_mode);
    app_chrome_register_actions(&app.chrome, actions,
                                sizeof actions / sizeof actions[0], &app);
    app_chrome_set_palette_provider(&app.chrome, provide_palette_commands, &app);

    cui_app_desc desc = app_chrome_app_desc(&app.chrome);
    int status = cui_app_run(&desc, frame, &app);
    sysinfo_page_shutdown(&app.sysinfo);
    drivers_page_shutdown(&app.drivers);
    apps_page_shutdown(&app.apps);
    app_chrome_shutdown(&app.chrome);
    return status;
}
