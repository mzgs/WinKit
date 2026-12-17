#ifndef WINKIT_BLOAT_MODEL_H
#define WINKIT_BLOAT_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    BLOAT_TIER_RECOMMENDED = 0, /* Safe to remove bloatware / preinstalled promos */
    BLOAT_TIER_OPTIONAL,        /* Optional built-in Windows apps & OEM utilities */
    BLOAT_TIER_CAUTION,         /* Removing may impact Store, WinGet, Edge, Terminal, or Xbox auth */
    BLOAT_TIER_PROTECTED,       /* Core system hosts / frameworks — blocked from removal */
    BLOAT_TIER_COUNT,
} bloat_tier;

typedef enum {
    BLOAT_METHOD_APPX = 0,
    BLOAT_METHOD_WINGET,
} bloat_removal_method;

typedef enum {
    BLOAT_PRESET_DEFAULT = 1u << 0, /* Win11Debloat SelectedByDefault safe bloatware */
    BLOAT_PRESET_OEM     = 1u << 1, /* OEM software (Acer, ASUS, Dell, HP, Lenovo, LG, MSI, Samsung) */
    BLOAT_PRESET_XBOX    = 1u << 2, /* Xbox gaming apps (GamingApp, Game Bar, Game Overlay) */
} bloat_preset_bit;

typedef struct {
    char name[128];
    char full_name[220];
    char provisioned_name[220];
    char display_name[128];
    char description[256];
    char category[48];
    char publisher[128];
    char version[48];
    char install_location[320];
    char reinstall_hint[192];
    bloat_tier tier;
    bloat_removal_method method;
    uint32_t presets;
    bool is_framework;
    bool non_removable;
    bool is_provisioned;
} bloat_app;

typedef struct {
    bloat_app *items;
    size_t count;
    size_t cap;
} bloat_app_list;

typedef struct {
    char name[160];
    char display_name[128];
    char description[200];
    char state[32];
    bool is_capability; /* true: Remove-WindowsCapability, false: Disable-WindowsOptionalFeature */
    bloat_tier tier;
} bloat_feature;

typedef struct {
    bloat_feature *items;
    size_t count;
    size_t cap;
} bloat_feature_list;

typedef struct {
    char name[128];
    char command[320];
    char location[64];
    bool is_hklm;
    bool is_wow64;
    bool is_folder;
    bool enabled;
} bloat_startup;

typedef struct {
    bloat_startup *items;
    size_t count;
    size_t cap;
} bloat_startup_list;

/* ---------------- Lists & Parsers ---------------- */

void bloat_app_list_init(bloat_app_list *list);
void bloat_app_list_free(bloat_app_list *list);
bool bloat_app_list_push(bloat_app_list *list, const bloat_app *item);
bool bloat_app_list_copy(bloat_app_list *dst, const bloat_app_list *src);

void bloat_feature_list_init(bloat_feature_list *list);
void bloat_feature_list_free(bloat_feature_list *list);
bool bloat_feature_list_push(bloat_feature_list *list, const bloat_feature *item);
bool bloat_feature_list_copy(bloat_feature_list *dst, const bloat_feature_list *src);

void bloat_startup_list_init(bloat_startup_list *list);
void bloat_startup_list_free(bloat_startup_list *list);
bool bloat_startup_list_push(bloat_startup_list *list, const bloat_startup *item);
bool bloat_startup_list_copy(bloat_startup_list *dst, const bloat_startup_list *src);

const char *bloat_tier_label(bloat_tier tier);
bool bloat_str_eq_ci(const char *a, const char *b);
bool bloat_str_contains_ci(const char *text, const char *query);

/* Strict package/capability identifier check (prevents shell/PowerShell injection). */
bool bloat_is_safe_identifier(const char *id);

/* Extract a readable publisher string from X.500 DN (e.g. "CN=Microsoft Corporation, ..."). */
void bloat_clean_publisher(const char *raw, char *out, size_t cap);

/* Classify a package using the curated Win11Debloat-informed catalog and safety rules. */
void bloat_classify_package(const char *pkg_name, bool is_framework, bool non_removable,
                            bloat_app *out);

/* Parse PowerShell ConvertTo-Json outputs using yyjson. */
bool bloat_parse_appx_json(const char *json, bloat_app_list *out);
void bloat_merge_provisioned_json(const char *json, bloat_app_list *apps);
bool bloat_parse_capabilities_json(const char *json, bloat_feature_list *out);

/* Scan `winget list` text output for known WinGet-removable bloat (OneDrive, Copilot, Edge). */
size_t bloat_merge_winget_list(const char *winget_output, bloat_app_list *apps);

/* Task Manager StartupApproved 12-byte binary state helpers. */
bool bloat_startup_approved_is_enabled(const uint8_t *data, size_t len);
void bloat_startup_approved_make(bool enabled, uint8_t out[12]);

#endif
