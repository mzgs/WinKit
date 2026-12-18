#include "fresh_model.h"
#include "winkit_common.h"
#include <cui/cui_icons.h>
#include <yyjson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const fresh_profile_info k_profiles[FRESH_PROFILE_COUNT] = {
    [FRESH_PROFILE_EVERYDAY] = {
        .id = "everyday",
        .title = "Everyday",
        .description = "Safe debloat, balanced privacy & UI tweaks, core runtimes, and daily essentials.",
        .icon = CUI_ICON_SPARKLES,
        .badge = "Recommended",
    },
    [FRESH_PROFILE_DEVELOPER] = {
        .id = "developer",
        .title = "Developer",
        .description = "Dev-friendly Explorer tweaks, VC++, .NET 8, PowerShell 7, VS Code, Git, Terminal, Python & Node.",
        .icon = CUI_ICON_CODE,
        .badge = NULL,
    },
    [FRESH_PROFILE_GAMING] = {
        .id = "gaming",
        .title = "Gaming",
        .description = "Gaming tweaks, VC++ & DirectX runtimes, Steam & Discord (keeps Xbox apps intact).",
        .icon = CUI_ICON_ROCKET,
        .badge = NULL,
    },
    [FRESH_PROFILE_MINIMAL] = {
        .id = "minimal",
        .title = "Privacy & Minimal",
        .description = "Maximum debloat (including OEM & Xbox), strict privacy tweaks, and lightweight tools.",
        .icon = CUI_ICON_SHIELD,
        .badge = NULL,
    },
};

/* Verified official WinGet runtime package IDs essential on fresh Windows setups. */
static const fresh_runtime_entry k_runtimes[] = {
    {
        .id = "Microsoft.VCRedist.2015+.x64",
        .name = "Visual C++ 2015-2022 (x64)",
        .description = "64-bit C/C++ runtime required by most modern desktop apps and games.",
        .source = "winget",
        .homepage_url = "https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist",
        .icon = CUI_ICON_CPU,
        .profiles = FRESH_PROFILE_BIT_EVERYDAY | FRESH_PROFILE_BIT_DEVELOPER |
                    FRESH_PROFILE_BIT_GAMING | FRESH_PROFILE_BIT_MINIMAL,
    },
    {
        .id = "Microsoft.VCRedist.2015+.x86",
        .name = "Visual C++ 2015-2022 (x86)",
        .description = "32-bit C/C++ runtime needed by Steam, launchers, and legacy apps.",
        .source = "winget",
        .homepage_url = "https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist",
        .icon = CUI_ICON_CPU,
        .profiles = FRESH_PROFILE_BIT_EVERYDAY | FRESH_PROFILE_BIT_DEVELOPER |
                    FRESH_PROFILE_BIT_GAMING,
    },
    {
        .id = "Microsoft.DotNet.DesktopRuntime.8",
        .name = ".NET Desktop Runtime 8 (LTS)",
        .description = "Long-term support .NET 8 runtime for Windows desktop utilities.",
        .source = "winget",
        .homepage_url = "https://dotnet.microsoft.com/",
        .icon = CUI_ICON_LAYERS,
        .profiles = FRESH_PROFILE_BIT_EVERYDAY | FRESH_PROFILE_BIT_DEVELOPER |
                    FRESH_PROFILE_BIT_GAMING,
    },
    {
        .id = "Microsoft.DotNet.DesktopRuntime.9",
        .name = ".NET Desktop Runtime 9",
        .description = "Latest .NET 9 desktop runtime for newer WPF and WinForms apps.",
        .source = "winget",
        .homepage_url = "https://dotnet.microsoft.com/",
        .icon = CUI_ICON_LAYERS,
        .profiles = 0,
    },
    {
        .id = "Microsoft.DirectX",
        .name = "DirectX End-User Runtime",
        .description = "Legacy DirectX 9/10/11 libraries required by older PC games.",
        .source = "winget",
        .homepage_url = "https://www.microsoft.com/download/details.aspx?id=35",
        .icon = CUI_ICON_ZAP,
        .profiles = FRESH_PROFILE_BIT_GAMING,
    },
    {
        .id = "Microsoft.PowerShell",
        .name = "PowerShell 7",
        .description = "Modern PowerShell shell alongside Windows PowerShell 5.1.",
        .source = "winget",
        .homepage_url = "https://github.com/PowerShell/PowerShell",
        .icon = CUI_ICON_SQUARE_TERMINAL,
        .profiles = FRESH_PROFILE_BIT_DEVELOPER,
    },
    {
        .id = "Microsoft.EdgeWebView2Runtime",
        .name = "Edge WebView2 Runtime",
        .description = "Embedded web runtime used by modern Windows apps and installers.",
        .source = "winget",
        .homepage_url = "https://developer.microsoft.com/microsoft-edge/webview2/",
        .icon = CUI_ICON_GLOBE,
        .profiles = 0,
    },
};

typedef struct {
    const char *pkg_id;
    uint32_t profiles;
} fresh_app_profile_map;

static const fresh_app_profile_map k_app_profiles[] = {
    { "Google.Chrome",              FRESH_PROFILE_BIT_EVERYDAY },
    { "Mozilla.Firefox",            FRESH_PROFILE_BIT_MINIMAL },
    { "7zip.7zip",                  FRESH_PROFILE_BIT_EVERYDAY | FRESH_PROFILE_BIT_DEVELOPER |
                                    FRESH_PROFILE_BIT_GAMING | FRESH_PROFILE_BIT_MINIMAL },
    { "VideoLAN.VLC",               FRESH_PROFILE_BIT_EVERYDAY | FRESH_PROFILE_BIT_GAMING |
                                    FRESH_PROFILE_BIT_MINIMAL },
    { "Microsoft.PowerToys",        FRESH_PROFILE_BIT_EVERYDAY | FRESH_PROFILE_BIT_DEVELOPER },
    { "Microsoft.WindowsTerminal",  FRESH_PROFILE_BIT_EVERYDAY | FRESH_PROFILE_BIT_DEVELOPER },
    { "Microsoft.VisualStudioCode", FRESH_PROFILE_BIT_DEVELOPER },
    { "Git.Git",                    FRESH_PROFILE_BIT_DEVELOPER },
    { "Notepad++.Notepad++",        FRESH_PROFILE_BIT_DEVELOPER },
    { "Python.Python.3.14",         FRESH_PROFILE_BIT_DEVELOPER },
    { "OpenJS.NodeJS.LTS",          FRESH_PROFILE_BIT_DEVELOPER },
    { "voidtools.Everything",       FRESH_PROFILE_BIT_DEVELOPER },
    { "Valve.Steam",                FRESH_PROFILE_BIT_GAMING },
    { "Discord.Discord",            FRESH_PROFILE_BIT_GAMING },
    { "Guru3D.Afterburner",         FRESH_PROFILE_BIT_GAMING },
    { "REALiX.HWiNFO",              FRESH_PROFILE_BIT_GAMING },
    { "Bitwarden.Bitwarden",        FRESH_PROFILE_BIT_MINIMAL },
    { "SumatraPDF.SumatraPDF",      FRESH_PROFILE_BIT_MINIMAL },
};

static uint32_t profile_bit(fresh_profile_id profile) {
    if (profile < 0 || profile >= FRESH_PROFILE_COUNT) return 0;
    return 1u << (unsigned)profile;
}

const fresh_profile_info *fresh_profile_meta(fresh_profile_id profile) {
    if (profile < 0 || profile >= FRESH_PROFILE_COUNT) return NULL;
    return &k_profiles[profile];
}

size_t fresh_runtime_count(void) {
    return sizeof k_runtimes / sizeof k_runtimes[0];
}

const fresh_runtime_entry *fresh_runtime_get(size_t index) {
    if (index >= fresh_runtime_count()) return NULL;
    return &k_runtimes[index];
}

int fresh_runtime_find_by_id(const char *id) {
    if (!id || !id[0]) return -1;
    size_t n = fresh_runtime_count();
    for (size_t i = 0; i < n; ++i) {
        if (winkit_str_eq_ci(k_runtimes[i].id, id)) return (int)i;
    }
    return -1;
}

bool fresh_app_in_profile(const char *pkg_id, fresh_profile_id profile) {
    uint32_t bit = profile_bit(profile);
    if (!pkg_id || !pkg_id[0] || bit == 0) return false;
    size_t n = sizeof k_app_profiles / sizeof k_app_profiles[0];
    for (size_t i = 0; i < n; ++i) {
        if (winkit_str_eq_ci(k_app_profiles[i].pkg_id, pkg_id)) {
            return (k_app_profiles[i].profiles & bit) != 0;
        }
    }
    return false;
}

void fresh_plan_clear(fresh_plan *plan) {
    if (!plan) return;
    bool keep_silent = plan->silent_winget;
    memset(plan, 0, sizeof *plan);
    plan->profile = FRESH_PROFILE_CUSTOM;
    plan->silent_winget = keep_silent;
}

void fresh_plan_apply_profile(fresh_plan *plan, fresh_profile_id profile) {
    if (!plan) return;
    if (profile < 0 || profile >= FRESH_PROFILE_COUNT) {
        profile = FRESH_PROFILE_EVERYDAY;
    }

    bool keep_silent = plan->silent_winget;
    memset(plan, 0, sizeof *plan);
    plan->profile = profile;
    plan->silent_winget = keep_silent;
    plan->create_restore_point = true;
    plan->remove_bloat = true;
    plan->deprovision_bloat = true;
    plan->apply_tweaks = true;
    plan->install_runtimes = true;
    plan->install_apps = true;
    plan->upgrade_existing_apps = false;

    switch (profile) {
    case FRESH_PROFILE_EVERYDAY:
        plan->bloat_presets = BLOAT_PRESET_DEFAULT;
        plan->tweak_presets = TWEAK_PRESET_RECOMMENDED;
        break;
    case FRESH_PROFILE_DEVELOPER:
        plan->bloat_presets = BLOAT_PRESET_DEFAULT;
        plan->tweak_presets = TWEAK_PRESET_RECOMMENDED | TWEAK_PRESET_MINIMAL;
        break;
    case FRESH_PROFILE_GAMING:
        plan->bloat_presets = BLOAT_PRESET_DEFAULT | BLOAT_PRESET_OEM;
        plan->tweak_presets = TWEAK_PRESET_GAMING;
        break;
    case FRESH_PROFILE_MINIMAL:
        plan->bloat_presets = BLOAT_PRESET_DEFAULT | BLOAT_PRESET_OEM | BLOAT_PRESET_XBOX;
        plan->tweak_presets = TWEAK_PRESET_PRIVACY | TWEAK_PRESET_MINIMAL;
        break;
    default:
        break;
    }

    uint32_t bit = profile_bit(profile);
    size_t rt_count = fresh_runtime_count();
    if (rt_count > FRESH_MAX_RUNTIMES) rt_count = FRESH_MAX_RUNTIMES;
    for (size_t i = 0; i < rt_count; ++i) {
        plan->selected_runtimes[i] = (k_runtimes[i].profiles & bit) != 0;
    }

    size_t app_count = apps_popular_count();
    if (app_count > FRESH_MAX_APPS) app_count = FRESH_MAX_APPS;
    for (size_t i = 0; i < app_count; ++i) {
        const apps_popular_entry *entry = apps_popular_get(i);
        plan->selected_apps[i] = entry && fresh_app_in_profile(entry->id, profile);
    }
}

void fresh_plan_init_default(fresh_plan *plan) {
    if (!plan) return;
    memset(plan, 0, sizeof *plan);
    plan->silent_winget = true;
    fresh_plan_apply_profile(plan, FRESH_PROFILE_EVERYDAY);
}

static bool plans_match_core(const fresh_plan *a, const fresh_plan *b) {
    if (a->create_restore_point != b->create_restore_point) return false;
    if (a->remove_bloat != b->remove_bloat) return false;
    if (a->remove_bloat &&
        (a->bloat_presets != b->bloat_presets || a->deprovision_bloat != b->deprovision_bloat)) {
        return false;
    }
    if (a->apply_tweaks != b->apply_tweaks) return false;
    if (a->apply_tweaks && a->tweak_presets != b->tweak_presets) return false;
    if (a->install_runtimes != b->install_runtimes) return false;
    if (a->install_runtimes) {
        size_t rt_count = fresh_runtime_count();
        if (rt_count > FRESH_MAX_RUNTIMES) rt_count = FRESH_MAX_RUNTIMES;
        for (size_t i = 0; i < rt_count; ++i) {
            if (a->selected_runtimes[i] != b->selected_runtimes[i]) return false;
        }
    }
    if (a->install_apps != b->install_apps) return false;
    if (a->install_apps) {
        size_t app_count = apps_popular_count();
        if (app_count > FRESH_MAX_APPS) app_count = FRESH_MAX_APPS;
        for (size_t i = 0; i < app_count; ++i) {
            if (a->selected_apps[i] != b->selected_apps[i]) return false;
        }
    }
    if (a->upgrade_existing_apps != b->upgrade_existing_apps) return false;
    return true;
}

fresh_profile_id fresh_plan_detect_profile(const fresh_plan *plan) {
    if (!plan) return FRESH_PROFILE_CUSTOM;
    for (int p = 0; p < FRESH_PROFILE_COUNT; ++p) {
        fresh_plan ref;
        memset(&ref, 0, sizeof ref);
        ref.silent_winget = plan->silent_winget;
        fresh_plan_apply_profile(&ref, (fresh_profile_id)p);
        if (plans_match_core(plan, &ref)) {
            return (fresh_profile_id)p;
        }
    }
    return FRESH_PROFILE_CUSTOM;
}

size_t fresh_plan_count_selected_runtimes(const fresh_plan *plan) {
    if (!plan) return 0;
    size_t n = fresh_runtime_count();
    if (n > FRESH_MAX_RUNTIMES) n = FRESH_MAX_RUNTIMES;
    size_t count = 0;
    for (size_t i = 0; i < n; ++i) {
        if (plan->selected_runtimes[i]) count++;
    }
    return count;
}

size_t fresh_plan_count_selected_apps(const fresh_plan *plan) {
    if (!plan) return 0;
    size_t n = apps_popular_count();
    if (n > FRESH_MAX_APPS) n = FRESH_MAX_APPS;
    size_t count = 0;
    for (size_t i = 0; i < n; ++i) {
        if (plan->selected_apps[i]) count++;
    }
    return count;
}

size_t fresh_plan_total_enabled_steps(const fresh_plan *plan) {
    if (!plan) return 0;
    size_t steps = 0;
    if (plan->create_restore_point) steps++;
    if (plan->remove_bloat && plan->bloat_presets != 0) steps++;
    if (plan->apply_tweaks && plan->tweak_presets != 0) steps++;
    if (plan->install_runtimes && fresh_plan_count_selected_runtimes(plan) > 0) steps++;
    if (plan->install_apps && fresh_plan_count_selected_apps(plan) > 0) steps++;
    if (plan->upgrade_existing_apps) steps++;
    return steps;
}

bool fresh_package_is_installed(const char *pkg_id, const winget_package_list *installed) {
    if (!pkg_id || !pkg_id[0] || !installed || !installed->items) return false;
    for (size_t i = 0; i < installed->count; ++i) {
        if (winkit_str_eq_ci(installed->items[i].id, pkg_id)) {
            return true;
        }
    }
    return false;
}

size_t fresh_plan_count_matching_tweaks(uint32_t tweak_presets,
                                        const tweak_state *live_states,
                                        size_t state_count,
                                        bool is_admin,
                                        size_t *already_applied_out,
                                        size_t *admin_skipped_out) {
    size_t to_apply = 0;
    size_t already_applied = 0;
    size_t admin_skipped = 0;

    if (tweak_presets != 0) {
        size_t total = tweak_catalog_count();
        for (size_t i = 0; i < total; ++i) {
            const tweak_def *def = tweak_catalog_get(i);
            if (!def || (def->presets & tweak_presets) == 0) continue;

            bool is_applied = (live_states && i < state_count &&
                               live_states[i] == TWEAK_STATE_APPLIED);
            if (is_applied) {
                already_applied++;
                continue;
            }
            if (def->needs_admin && !is_admin) {
                admin_skipped++;
                continue;
            }
            to_apply++;
        }
    }

    if (already_applied_out) *already_applied_out = already_applied;
    if (admin_skipped_out) *admin_skipped_out = admin_skipped;
    return to_apply;
}

size_t fresh_plan_count_matching_bloat(uint32_t bloat_presets,
                                       const bloat_app_list *apps) {
    if (bloat_presets == 0 || !apps || !apps->items) return 0;
    size_t count = 0;
    for (size_t i = 0; i < apps->count; ++i) {
        const bloat_app *a = &apps->items[i];
        if (a->tier == BLOAT_TIER_PROTECTED) continue;
        if ((a->presets & bloat_presets) != 0) {
            count++;
        }
    }
    return count;
}

void fresh_plan_count_pending_packages(const fresh_plan *plan,
                                       const winget_package_list *installed,
                                       size_t *runtimes_needed_out,
                                       size_t *runtimes_installed_out,
                                       size_t *apps_needed_out,
                                       size_t *apps_installed_out) {
    size_t rt_need = 0, rt_inst = 0;
    size_t app_need = 0, app_inst = 0;

    if (plan) {
        size_t rt_count = fresh_runtime_count();
        if (rt_count > FRESH_MAX_RUNTIMES) rt_count = FRESH_MAX_RUNTIMES;
        for (size_t i = 0; i < rt_count; ++i) {
            if (!plan->selected_runtimes[i]) continue;
            if (fresh_package_is_installed(k_runtimes[i].id, installed)) rt_inst++;
            else rt_need++;
        }

        size_t app_count = apps_popular_count();
        if (app_count > FRESH_MAX_APPS) app_count = FRESH_MAX_APPS;
        for (size_t i = 0; i < app_count; ++i) {
            if (!plan->selected_apps[i]) continue;
            const apps_popular_entry *entry = apps_popular_get(i);
            if (!entry) continue;
            if (fresh_package_is_installed(entry->id, installed)) app_inst++;
            else app_need++;
        }
    }

    if (runtimes_needed_out) *runtimes_needed_out = rt_need;
    if (runtimes_installed_out) *runtimes_installed_out = rt_inst;
    if (apps_needed_out) *apps_needed_out = app_need;
    if (apps_installed_out) *apps_installed_out = app_inst;
}

/* ---------------- JSON Profile Export / Import ---------------- */

char *fresh_plan_to_json(const fresh_plan *plan) {
    if (!plan) return NULL;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;

    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    fresh_profile_id detected = fresh_plan_detect_profile(plan);
    const fresh_profile_info *pinfo = fresh_profile_meta(detected);
    yyjson_mut_obj_add_int(doc, root, "version", 1);
    yyjson_mut_obj_add_str(doc, root, "profile", pinfo ? pinfo->id : "custom");
    yyjson_mut_obj_add_bool(doc, root, "create_restore_point", plan->create_restore_point);
    yyjson_mut_obj_add_bool(doc, root, "remove_bloat", plan->remove_bloat);
    yyjson_mut_obj_add_bool(doc, root, "deprovision_bloat", plan->deprovision_bloat);

    yyjson_mut_val *bloat_arr = yyjson_mut_arr(doc);
    if (plan->bloat_presets & BLOAT_PRESET_DEFAULT) yyjson_mut_arr_add_str(doc, bloat_arr, "default");
    if (plan->bloat_presets & BLOAT_PRESET_OEM)     yyjson_mut_arr_add_str(doc, bloat_arr, "oem");
    if (plan->bloat_presets & BLOAT_PRESET_XBOX)    yyjson_mut_arr_add_str(doc, bloat_arr, "xbox");
    yyjson_mut_obj_add_val(doc, root, "bloat_presets", bloat_arr);

    yyjson_mut_obj_add_bool(doc, root, "apply_tweaks", plan->apply_tweaks);
    yyjson_mut_val *tweak_arr = yyjson_mut_arr(doc);
    if (plan->tweak_presets & TWEAK_PRESET_RECOMMENDED) yyjson_mut_arr_add_str(doc, tweak_arr, "recommended");
    if (plan->tweak_presets & TWEAK_PRESET_PRIVACY)     yyjson_mut_arr_add_str(doc, tweak_arr, "privacy");
    if (plan->tweak_presets & TWEAK_PRESET_GAMING)      yyjson_mut_arr_add_str(doc, tweak_arr, "gaming");
    if (plan->tweak_presets & TWEAK_PRESET_MINIMAL)     yyjson_mut_arr_add_str(doc, tweak_arr, "minimal");
    yyjson_mut_obj_add_val(doc, root, "tweak_presets", tweak_arr);

    yyjson_mut_obj_add_bool(doc, root, "install_runtimes", plan->install_runtimes);
    yyjson_mut_val *rt_arr = yyjson_mut_arr(doc);
    size_t rt_count = fresh_runtime_count();
    if (rt_count > FRESH_MAX_RUNTIMES) rt_count = FRESH_MAX_RUNTIMES;
    for (size_t i = 0; i < rt_count; ++i) {
        if (plan->selected_runtimes[i]) {
            yyjson_mut_arr_add_str(doc, rt_arr, k_runtimes[i].id);
        }
    }
    yyjson_mut_obj_add_val(doc, root, "runtimes", rt_arr);

    yyjson_mut_obj_add_bool(doc, root, "install_apps", plan->install_apps);
    yyjson_mut_val *apps_arr = yyjson_mut_arr(doc);
    size_t app_count = apps_popular_count();
    if (app_count > FRESH_MAX_APPS) app_count = FRESH_MAX_APPS;
    for (size_t i = 0; i < app_count; ++i) {
        if (plan->selected_apps[i]) {
            const apps_popular_entry *e = apps_popular_get(i);
            if (e) yyjson_mut_arr_add_str(doc, apps_arr, e->id);
        }
    }
    yyjson_mut_obj_add_val(doc, root, "apps", apps_arr);

    yyjson_mut_obj_add_bool(doc, root, "silent_winget", plan->silent_winget);
    yyjson_mut_obj_add_bool(doc, root, "upgrade_existing_apps", plan->upgrade_existing_apps);

    char *out = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, NULL);
    yyjson_mut_doc_free(doc);
    return out;
}

bool fresh_plan_from_json(const char *json, fresh_plan *plan_out, size_t *matched_packages_out) {
    if (matched_packages_out) *matched_packages_out = 0;
    if (!json || !json[0] || !plan_out) return false;

    yyjson_doc *doc = yyjson_read(json, strlen(json), YYJSON_READ_ALLOW_BOM);
    if (!doc) return false;

    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return false;
    }

    fresh_plan parsed;
    fresh_plan_clear(&parsed);
    parsed.silent_winget = plan_out->silent_winget;
    parsed.deprovision_bloat = true;

    bool recognized_any = false;
    size_t matched_pkgs = 0;

    yyjson_val *v = NULL;
    if ((v = yyjson_obj_get(root, "create_restore_point")) && yyjson_is_bool(v)) {
        parsed.create_restore_point = yyjson_get_bool(v);
        recognized_any = true;
    }
    if ((v = yyjson_obj_get(root, "remove_bloat")) && yyjson_is_bool(v)) {
        parsed.remove_bloat = yyjson_get_bool(v);
        recognized_any = true;
    }
    if ((v = yyjson_obj_get(root, "deprovision_bloat")) && yyjson_is_bool(v)) {
        parsed.deprovision_bloat = yyjson_get_bool(v);
        recognized_any = true;
    }
    if ((v = yyjson_obj_get(root, "bloat_presets")) && yyjson_is_arr(v)) {
        recognized_any = true;
        size_t idx = 0, max = 0;
        yyjson_val *item = NULL;
        yyjson_arr_foreach(v, idx, max, item) {
            const char *s = yyjson_get_str(item);
            if (!s) continue;
            if (winkit_str_eq_ci(s, "default")) parsed.bloat_presets |= BLOAT_PRESET_DEFAULT;
            else if (winkit_str_eq_ci(s, "oem")) parsed.bloat_presets |= BLOAT_PRESET_OEM;
            else if (winkit_str_eq_ci(s, "xbox")) parsed.bloat_presets |= BLOAT_PRESET_XBOX;
        }
    }

    if ((v = yyjson_obj_get(root, "apply_tweaks")) && yyjson_is_bool(v)) {
        parsed.apply_tweaks = yyjson_get_bool(v);
        recognized_any = true;
    }
    if ((v = yyjson_obj_get(root, "tweak_presets")) && yyjson_is_arr(v)) {
        recognized_any = true;
        size_t idx = 0, max = 0;
        yyjson_val *item = NULL;
        yyjson_arr_foreach(v, idx, max, item) {
            const char *s = yyjson_get_str(item);
            if (!s) continue;
            if (winkit_str_eq_ci(s, "recommended")) parsed.tweak_presets |= TWEAK_PRESET_RECOMMENDED;
            else if (winkit_str_eq_ci(s, "privacy")) parsed.tweak_presets |= TWEAK_PRESET_PRIVACY;
            else if (winkit_str_eq_ci(s, "gaming")) parsed.tweak_presets |= TWEAK_PRESET_GAMING;
            else if (winkit_str_eq_ci(s, "minimal")) parsed.tweak_presets |= TWEAK_PRESET_MINIMAL;
        }
    }

    if ((v = yyjson_obj_get(root, "install_runtimes")) && yyjson_is_bool(v)) {
        parsed.install_runtimes = yyjson_get_bool(v);
        recognized_any = true;
    }
    if ((v = yyjson_obj_get(root, "runtimes")) && yyjson_is_arr(v)) {
        recognized_any = true;
        size_t idx = 0, max = 0;
        yyjson_val *item = NULL;
        yyjson_arr_foreach(v, idx, max, item) {
            const char *id = yyjson_get_str(item);
            int found = fresh_runtime_find_by_id(id);
            if (found >= 0 && found < FRESH_MAX_RUNTIMES) {
                if (!parsed.selected_runtimes[found]) {
                    parsed.selected_runtimes[found] = true;
                    matched_pkgs++;
                }
            }
        }
    }

    if ((v = yyjson_obj_get(root, "install_apps")) && yyjson_is_bool(v)) {
        parsed.install_apps = yyjson_get_bool(v);
        recognized_any = true;
    }
    if ((v = yyjson_obj_get(root, "apps")) && yyjson_is_arr(v)) {
        recognized_any = true;
        size_t app_count = apps_popular_count();
        if (app_count > FRESH_MAX_APPS) app_count = FRESH_MAX_APPS;
        size_t idx = 0, max = 0;
        yyjson_val *item = NULL;
        yyjson_arr_foreach(v, idx, max, item) {
            const char *id = yyjson_get_str(item);
            if (!id || !id[0]) continue;
            for (size_t a = 0; a < app_count; ++a) {
                const apps_popular_entry *entry = apps_popular_get(a);
                if (entry && winkit_str_eq_ci(entry->id, id)) {
                    if (!parsed.selected_apps[a]) {
                        parsed.selected_apps[a] = true;
                        matched_pkgs++;
                    }
                    break;
                }
            }
        }
    }

    if ((v = yyjson_obj_get(root, "silent_winget")) && yyjson_is_bool(v)) {
        parsed.silent_winget = yyjson_get_bool(v);
        recognized_any = true;
    }
    if ((v = yyjson_obj_get(root, "upgrade_existing_apps")) && yyjson_is_bool(v)) {
        parsed.upgrade_existing_apps = yyjson_get_bool(v);
        recognized_any = true;
    }

    yyjson_doc_free(doc);
    if (!recognized_any) return false;

    parsed.profile = fresh_plan_detect_profile(&parsed);
    *plan_out = parsed;
    if (matched_packages_out) *matched_packages_out = matched_pkgs;
    return true;
}
