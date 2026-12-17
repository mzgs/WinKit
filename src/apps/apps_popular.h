#ifndef WINKIT_APPS_POPULAR_H
#define WINKIT_APPS_POPULAR_H

#include <stddef.h>

typedef enum {
    APPS_POPULAR_CAT_BROWSERS = 0,
    APPS_POPULAR_CAT_DEVELOPMENT,
    APPS_POPULAR_CAT_UTILITIES,
    APPS_POPULAR_CAT_MEDIA,
    APPS_POPULAR_CAT_COMMUNICATION,
    APPS_POPULAR_CAT_PRODUCTIVITY,
    APPS_POPULAR_CAT_GAMING,
    APPS_POPULAR_CAT_COUNT,
} apps_popular_category;

typedef struct {
    const char *label;
    const char *icon;
} apps_popular_category_info;

typedef struct {
    const char *name;
    const char *id;
    const char *description;
    const char *source;
    const char *homepage_url;
    apps_popular_category category;
} apps_popular_entry;

const apps_popular_category_info *apps_popular_category_meta(apps_popular_category cat);
size_t apps_popular_count(void);
const apps_popular_entry *apps_popular_get(size_t index);
const apps_popular_entry *apps_popular_find_by_id(const char *id);

#endif
