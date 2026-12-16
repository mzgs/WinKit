#ifndef WINKIT_APP_ICONS_H
#define WINKIT_APP_ICONS_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct app_icon_cache app_icon_cache;

/* Create an async icon resolver & GPU texture cache.
 * When screenshot_mode is true, skips background indexing and network fetches. */
app_icon_cache *app_icons_create(bool screenshot_mode);

/* Stop worker thread cleanly and free CPU-side resources. */
void app_icons_destroy(app_icon_cache *cache);

/* Re-scan local Windows app icon sources (e.g. after installs or uninstalls). */
void app_icons_refresh_index(app_icon_cache *cache);

/* Upload ready RGBA icons into CUI textures (bounded per frame) and request wakeup while busy. */
void app_icons_poll(app_icon_cache *cache, cui_ctx *ui);

/* Look up or asynchronously request an icon texture for an app.
 * Returns a valid cui_texture when ready, or 0 if pending or unavailable. */
cui_texture app_icons_get(app_icon_cache *cache, const char *pkg_id,
                          const char *name, const char *domain);

/* Pure testable helpers. */
void app_icons_normalize_name(const char *raw, char *out, size_t cap);
bool app_icons_parse_icon_location(const char *raw, char *path_out, size_t path_cap, int *index_out);
bool app_icons_extract_manifest_logo(const char *xml, char *rel_path_out, size_t cap);

#endif
