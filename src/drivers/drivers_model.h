#ifndef WINKIT_DRIVERS_MODEL_H
#define WINKIT_DRIVERS_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    DRIVER_CAT_DISPLAY = 0,
    DRIVER_CAT_NETWORK,
    DRIVER_CAT_AUDIO,
    DRIVER_CAT_BLUETOOTH,
    DRIVER_CAT_STORAGE,
    DRIVER_CAT_SYSTEM,
    DRIVER_CAT_USB,
    DRIVER_CAT_PRINTER,
    DRIVER_CAT_OTHER,
    DRIVER_CAT_COUNT,
} driver_category;

typedef enum {
    DRIVER_STATUS_OK = 0,
    DRIVER_STATUS_UPDATE_AVAILABLE,
    DRIVER_STATUS_MISSING,
    DRIVER_STATUS_ERROR,
    DRIVER_STATUS_DISABLED,
} driver_device_status;

enum {
    DRIVER_NAME_MAX = 160,
    DRIVER_STR_MAX = 128,
    DRIVER_CLASS_MAX = 64,
    DRIVER_VER_MAX = 64,
    DRIVER_DATE_MAX = 32,
    DRIVER_INF_MAX = 64,
    DRIVER_ID_MAX = 256,
    DRIVER_HWIDS_MAX = 1024,
    DRIVER_TITLE_MAX = 256,
    DRIVER_DESC_MAX = 384,
    DRIVER_URL_MAX = 384,
};

typedef struct {
    char name[DRIVER_NAME_MAX];
    char device_class[DRIVER_CLASS_MAX];
    driver_category category;
    char manufacturer[DRIVER_STR_MAX];
    char provider[DRIVER_STR_MAX];
    char version[DRIVER_VER_MAX];
    char date[DRIVER_DATE_MAX];      /* YYYY-MM-DD or empty */
    uint32_t date_ymd;               /* YYYYMMDD for sorting, 0 if unknown */
    char inf_name[DRIVER_INF_MAX];   /* e.g. oem42.inf or display.inf */
    bool is_third_party;             /* true if inf_name is oem*.inf */
    bool is_key_hardware;            /* true for primary hardware, third-party, or issue/update devices */
    char instance_id[DRIVER_ID_MAX];
    char hardware_id[DRIVER_ID_MAX]; /* primary Hardware ID */
    char hardware_ids_all[DRIVER_HWIDS_MAX]; /* newline-separated Hardware + Compatible IDs */
    uint32_t problem_code;           /* CM_PROB_* code, 0 if healthy */
    char problem_desc[96];
    bool is_present;
    driver_device_status status;
    int matched_update_idx;          /* index into driver_update_list, or -1 */
} driver_device;

typedef struct {
    driver_device *items;
    size_t count;
    size_t cap;
} driver_device_list;

typedef struct {
    char update_id[96];              /* WUA UpdateIdentity.UpdateID GUID */
    char title[DRIVER_TITLE_MAX];
    char description[DRIVER_DESC_MAX];
    char driver_model[DRIVER_NAME_MAX];
    char driver_manufacturer[DRIVER_STR_MAX];
    char driver_provider[DRIVER_STR_MAX];
    char driver_class[DRIVER_CLASS_MAX];
    char hardware_id[DRIVER_ID_MAX];
    char driver_date[DRIVER_DATE_MAX];
    uint32_t driver_date_ymd;
    char driver_version[DRIVER_VER_MAX];
    uint64_t download_bytes;
    bool is_mandatory;
    bool reboot_required;
    bool eula_accepted;
    driver_category category;
    int matched_device_idx;          /* index into driver_device_list, or -1 */
    char matched_device_name[DRIVER_NAME_MAX];
    char installed_version[DRIVER_VER_MAX];
    char installed_date[DRIVER_DATE_MAX];
} driver_update;

typedef struct {
    driver_update *items;
    size_t count;
    size_t cap;
} driver_update_list;

typedef struct {
    char published_name[DRIVER_INF_MAX]; /* e.g. oem12.inf */
    char original_name[DRIVER_STR_MAX];  /* e.g. nv_dispi.inf */
    char provider[DRIVER_STR_MAX];
    char class_name[DRIVER_CLASS_MAX];
    char version[DRIVER_VER_MAX];
    char date[DRIVER_DATE_MAX];
    uint32_t date_ymd;
    char signer[DRIVER_STR_MAX];
    bool in_use;                         /* true if bound to any detected device */
} driver_store_entry;

typedef struct {
    driver_store_entry *items;
    size_t count;
    size_t cap;
} driver_store_list;

typedef struct {
    char manufacturer[DRIVER_STR_MAX];
    char product_name[DRIVER_STR_MAX];
    char baseboard_manufacturer[DRIVER_STR_MAX];
    char baseboard_product[DRIVER_STR_MAX];
    char gpu_vendor[64];
    char gpu_name[DRIVER_NAME_MAX];
    char gpu_support_url[DRIVER_URL_MAX];
    char oem_support_url[DRIVER_URL_MAX];
    bool is_admin;
} driver_system_info;

/* List management */
void driver_device_list_init(driver_device_list *list);
void driver_device_list_free(driver_device_list *list);
bool driver_device_list_push(driver_device_list *list, const driver_device *item);
bool driver_device_list_copy(driver_device_list *dst, const driver_device_list *src);

void driver_update_list_init(driver_update_list *list);
void driver_update_list_free(driver_update_list *list);
bool driver_update_list_push(driver_update_list *list, const driver_update *item);
bool driver_update_list_copy(driver_update_list *dst, const driver_update_list *src);

void driver_store_list_init(driver_store_list *list);
void driver_store_list_free(driver_store_list *list);
bool driver_store_list_push(driver_store_list *list, const driver_store_entry *item);
bool driver_store_list_copy(driver_store_list *dst, const driver_store_list *src);

/* String & classification helpers */
bool drivers_str_eq_ci(const char *a, const char *b);
bool drivers_str_contains_ci(const char *haystack, const char *needle);
int drivers_str_cmp_ci(const char *a, const char *b);
bool drivers_is_oem_inf(const char *inf_name);

driver_category drivers_classify_device(const char *class_name, const char *hardware_id, const char *name);
const char *drivers_category_label(driver_category cat);
const char *drivers_category_icon(driver_category cat);
const char *drivers_problem_description(uint32_t problem_code);
bool drivers_compute_is_key_hardware(const driver_device *dev);

/* Matching, cross-referencing & parsing */
void drivers_match_updates(driver_device_list *devices, driver_update_list *updates);
void drivers_crossref_store_in_use(const driver_device_list *devices, driver_store_list *store);
bool drivers_parse_pnputil_enum(const char *text, driver_store_list *out);
bool drivers_extract_version_from_title(const char *title, char *out, size_t cap);

/* URLs & formatting */
bool drivers_catalog_search_url(const char *hardware_id, char *out, size_t cap);
bool drivers_vendor_support_url(const char *hardware_id, const char *manufacturer,
                                const char *provider, char *vendor_out, size_t vendor_cap,
                                char *url_out, size_t url_cap);
void drivers_format_bytes(uint64_t bytes, char *out, size_t cap);
void drivers_populate_system_urls(driver_system_info *info, const driver_device_list *devices);

#endif
