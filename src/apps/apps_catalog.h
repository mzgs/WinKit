#ifndef WINKIT_APPS_CATALOG_H
#define WINKIT_APPS_CATALOG_H

#include <stddef.h>

typedef enum {
    APPS_CAT_BROWSERS = 0,
    APPS_CAT_DEVELOPMENT,
    APPS_CAT_UTILITIES,
    APPS_CAT_MEDIA,
    APPS_CAT_COMMUNICATION,
    APPS_CAT_DOCUMENTS,
    APPS_CAT_GAMING,
    APPS_CAT_COUNT,
} apps_category;

typedef struct {
    const char *label;
    const char *icon;
} apps_category_info;

typedef struct {
    const char *name;
    const char *id;
    const char *description;
    const char *domain;
    apps_category category;
} apps_catalog_entry;

const apps_category_info *apps_catalog_category_info(apps_category cat);
size_t apps_catalog_count(void);
const apps_catalog_entry *apps_catalog_get(size_t index);
const apps_catalog_entry *apps_catalog_find_by_id(const char *id);

#endif
