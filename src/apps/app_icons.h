#ifndef WINKIT_APP_ICONS_H
#define WINKIT_APP_ICONS_H

#include <cui/cui.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct app_icon_cache app_icon_cache;
typedef void (*app_icons_wakeup_fn)(void *user);

/* Create an async icon resolver & GPU texture cache.
 * When screenshot_mode is true, skips background indexing and network fetches. */
app_icon_cache *app_icons_create(bool screenshot_mode);

/* Stop worker threads cleanly and free CPU-side resources. */
void app_icons_destroy(app_icon_cache *cache);

/* Optional thread-safe UI wakeup callback invoked when decoded icons are ready. */
void app_icons_set_wakeup(app_icon_cache *cache, app_icons_wakeup_fn fn, void *user);

/* Re-scan local Windows app icon sources (e.g. after installs or uninstalls). */
void app_icons_refresh_index(app_icon_cache *cache);

/* Upload ready RGBA icons into CUI textures (bounded per frame) and request wakeup while busy. */
void app_icons_poll(app_icon_cache *cache, cui_ctx *ui);

/* True when local indexing, remote icon fetches, or pending GPU uploads are in flight. */
bool app_icons_is_busy(app_icon_cache *cache);

/* Look up or asynchronously request a local icon texture for an installed app.
 * Returns a valid cui_texture when ready, or 0 if pending or unavailable. */
cui_texture app_icons_get(app_icon_cache *cache, const char *pkg_id,
                          const char *name);

/* Look up or asynchronously request an icon texture for a Discover search result.
 * Tries local Windows icons first, then disk cache and remote resolution.
 * Returns a valid cui_texture when ready, or 0 if pending or unavailable. */
cui_texture app_icons_get_discover(app_icon_cache *cache, const char *pkg_id,
                                   const char *name, const char *version,
                                   const char *source);

/* Same as app_icons_get_discover, with an optional official homepage URL hint used when
 * a package version is not known or its WinGet manifest does not specify a URL. */
cui_texture app_icons_get_discover_url(app_icon_cache *cache, const char *pkg_id,
                                       const char *name, const char *version,
                                       const char *source, const char *homepage_url);

/* Pure testable helpers. */
void app_icons_normalize_name(const char *raw, char *out, size_t cap);
bool app_icons_parse_icon_location(const char *raw, char *path_out, size_t path_cap, int *index_out);
bool app_icons_extract_manifest_logo(const char *xml, char *rel_path_out, size_t cap);
bool app_icons_is_msstore_id(const char *pkg_id, const char *source);
bool app_icons_build_winget_manifest_url(const char *pkg_id, const char *version,
                                         const char *locale, char *out, size_t cap);
bool app_icons_extract_yaml_field(const char *yaml, const char *key, char *out, size_t cap);
bool app_icons_parse_store_logo_url(const char *json, char *url_out, size_t cap);
bool app_icons_extract_url_target(const char *url, char *host_out, size_t host_cap,
                                  char *github_owner_out, size_t owner_cap);
bool app_icons_build_favicon_url(const char *page_url, char *out, size_t cap);
/* Decode & scale an in-memory image (BMP/PNG/ICO/JPEG) to 48x48 straight RGBA8. */
bool app_icons_decode_memory_rgba48(const uint8_t *bytes, size_t len, uint8_t out_rgba[48 * 48 * 4]);

/* Encode / decode pre-scaled 48x48 RGBA8 disk cache blobs. */
enum { APP_ICON_RGBA48_BLOB_BYTES = 8 + 48 * 48 * 4 };
void app_icons_pack_rgba48_blob(const uint8_t rgba[48 * 48 * 4], bool from_local,
                                uint8_t out_blob[APP_ICON_RGBA48_BLOB_BYTES]);
bool app_icons_unpack_rgba48_blob(const uint8_t *blob, size_t len,
                                  uint8_t out_rgba[48 * 48 * 4], bool *from_local_out);

#endif
