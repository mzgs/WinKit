#ifndef WINKIT_FRESH_MODEL_H
#define WINKIT_FRESH_MODEL_H

#include "apps_popular.h"
#include "bloat_model.h"
#include "tweak_model.h"
#include "winget_parser.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    FRESH_PROFILE_EVERYDAY = 0,
    FRESH_PROFILE_DEVELOPER,
    FRESH_PROFILE_GAMING,
    FRESH_PROFILE_MINIMAL,
    FRESH_PROFILE_COUNT,
    FRESH_PROFILE_CUSTOM = FRESH_PROFILE_COUNT,
} fresh_profile_id;

enum {
    FRESH_PROFILE_BIT_EVERYDAY  = 1u << 0,
    FRESH_PROFILE_BIT_DEVELOPER = 1u << 1,
    FRESH_PROFILE_BIT_GAMING    = 1u << 2,
    FRESH_PROFILE_BIT_MINIMAL   = 1u << 3,
};

enum {
    FRESH_MAX_RUNTIMES = 16,
    FRESH_MAX_APPS = 64,
    FRESH_MAX_EXTRA_APPS = 64,
};

typedef struct {
    const char *id;
    const char *title;
    const char *description;
    const char *icon;
    const char *badge;
} fresh_profile_info;

typedef struct {
    const char *id;
    const char *name;
    const char *description;
    const char *source;
    const char *homepage_url;
    const char *icon;
    uint32_t profiles;
} fresh_runtime_entry;

typedef struct {
    fresh_profile_id profile;

    /* Step 1: Safety Restore Point */
    bool create_restore_point;

    /* Step 2: Preinstalled Bloatware Removal */
    bool remove_bloat;
    uint32_t bloat_presets;       /* BLOAT_PRESET_DEFAULT | OEM | XBOX */
    bool deprovision_bloat;       /* AllUsers + deprovision when Admin */

    /* Step 3: Windows Tweaks */
    bool apply_tweaks;
    uint32_t tweak_presets;       /* TWEAK_PRESET_RECOMMENDED | PRIVACY | GAMING | MINIMAL */

    /* Step 4: Essential Runtimes */
    bool install_runtimes;
    bool selected_runtimes[FRESH_MAX_RUNTIMES];

    /* Step 5: Essential Apps (indexed parallel to apps_popular_get()) + custom WinGet IDs */
    bool install_apps;
    bool selected_apps[FRESH_MAX_APPS];
    char extra_app_ids[FRESH_MAX_EXTRA_APPS][WINGET_ID_MAX];
    size_t extra_app_count;
    bool silent_winget;

    /* Step 6: Upgrade Existing WinGet Apps */
    bool upgrade_existing_apps;
} fresh_plan;

/* ---------------- Profiles & Runtime Catalog ---------------- */

const fresh_profile_info *fresh_profile_meta(fresh_profile_id profile);
size_t fresh_runtime_count(void);
const fresh_runtime_entry *fresh_runtime_get(size_t index);
int fresh_runtime_find_by_id(const char *id);

/* Whether a popular app package ID is preselected for a built-in profile. */
bool fresh_app_in_profile(const char *pkg_id, fresh_profile_id profile);

/* ---------------- Plan Construction & Analysis ---------------- */

void fresh_plan_init_default(fresh_plan *plan);
void fresh_plan_apply_profile(fresh_plan *plan, fresh_profile_id profile);
void fresh_plan_clear(fresh_plan *plan);
fresh_profile_id fresh_plan_detect_profile(const fresh_plan *plan);

size_t fresh_plan_count_selected_runtimes(const fresh_plan *plan);
size_t fresh_plan_count_selected_apps(const fresh_plan *plan);
size_t fresh_plan_total_enabled_steps(const fresh_plan *plan);

/* Manage custom WinGet package IDs beyond the curated popular apps catalog. */
bool fresh_plan_add_extra_app(fresh_plan *plan, const char *pkg_id);
bool fresh_plan_remove_extra_app(fresh_plan *plan, size_t index);
void fresh_plan_clear_extra_apps(fresh_plan *plan);

/* Capture this PC's installed WinGet apps, runtimes, and applied tweak presets into a custom plan.
 * Returns total packages captured (matched runtimes + popular apps + extra WinGet package IDs). */
size_t fresh_plan_capture_from_system(fresh_plan *plan,
                                      const winget_package_list *installed,
                                      const tweak_state *live_tweaks,
                                      size_t tweak_count);

bool fresh_package_is_installed(const char *pkg_id, const winget_package_list *installed);

/* Count tweaks matching tweak_presets that are not yet applied (and optional
 * counts of already-applied and admin-gated tweaks skipped when non-admin). */
size_t fresh_plan_count_matching_tweaks(uint32_t tweak_presets,
                                        const tweak_state *live_states,
                                        size_t state_count,
                                        bool is_admin,
                                        size_t *already_applied_out,
                                        size_t *admin_skipped_out);

/* Count removable (non-protected) bloat apps matching bloat_presets. */
size_t fresh_plan_count_matching_bloat(uint32_t bloat_presets,
                                       const bloat_app_list *apps);

/* Count selected runtimes/apps that are not already present in installed. */
void fresh_plan_count_pending_packages(const fresh_plan *plan,
                                       const winget_package_list *installed,
                                       size_t *runtimes_needed_out,
                                       size_t *runtimes_installed_out,
                                       size_t *apps_needed_out,
                                       size_t *apps_installed_out);

/* ---------------- JSON Profile Export / Import ---------------- */

/* Caller must free() returned string. */
char *fresh_plan_to_json(const fresh_plan *plan);
bool fresh_plan_from_json(const char *json, fresh_plan *plan_out, size_t *matched_packages_out);

#endif
