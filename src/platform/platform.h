#ifndef APP_PLATFORM_H
#define APP_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

enum {
    APP_WINDOW_POS_MIN = -32768,
    APP_WINDOW_POS_MAX = 32768,
};

/* Platform system theme: 1 dark, 0 light, -1 unknown. */
int app_system_dark(void);

/* Human-readable OS and architecture summary (e.g. "Windows (x64)"). */
bool app_os_info(char *out, size_t capacity);

/* Privilege helpers: check UAC elevation and relaunch elevated on a given page slug. */
bool app_is_process_elevated(void);
bool app_relaunch_as_admin(const char *page_slug, const char *settings_path,
                           bool software_renderer, bool *user_cancelled_out);

/* Native window helpers (backend is cui_app_backend(NULL)). */
bool app_window_is_normal(void *native_window, const char *backend);
bool app_window_get_pos(void *native_window, const char *backend, int *x, int *y);
bool app_window_get_bounds(void *native_window, const char *backend,
                           bool *fullscreen, bool *normal,
                           int *width, int *height,
                           bool *has_pos, int *x, int *y);
bool app_window_set_pos(void *native_window, const char *backend, int x, int y);
void app_window_center(void *native_window, const char *backend, int width, int height);
void app_window_apply_metadata(void *native_window, const char *backend);
void app_window_set_dark(void *native_window, const char *backend, bool dark);
void app_platform_shutdown(void);

typedef struct {
    void *user;
    void (*on_moved)(void *user);
    /* Return true to allow the window to close, or false to veto WM_CLOSE. */
    bool (*on_closing)(void *user);
    void (*on_theme_changed)(void *user);
} app_window_hooks;
void app_window_set_hooks(void *native_window, const char *backend, const app_window_hooks *hooks);

/* Callback polled by the updater before swapping installed files on disk. */
typedef bool (*app_updater_abort_fn)(void *user);

/* Resolve HTTP(S) redirects via HEAD and write the final URL. */
bool app_http_resolve_redirect(const char *url, char *final_url, size_t capacity,
                               app_updater_abort_fn should_abort, void *abort_user,
                               char *err, size_t err_cap);

/* Build the expected GitHub release zip asset URL for Windows. */
bool app_updater_build_asset_url(const char *repo, const char *tag, const char *arch,
                                 char *out, size_t capacity);

/* Remove any leftover .old executable left behind by a prior in-place self-update. */
void app_updater_cleanup_old_binary(void);

/* True when the running installation can be updated in place. */
bool app_updater_can_self_update(void);

/* Extract a release zip archive and atomically replace target_exe_path on disk. */
bool app_updater_install_archive(const char *zip_path, const char *target_exe_path,
                                 app_updater_abort_fn should_abort, void *abort_user,
                                 char *err, size_t err_cap);

/* Download, extract, and atomically replace the running app on disk. */
bool app_updater_install_release(const char *repo, const char *tag,
                                 char *relaunch_path, size_t relaunch_cap,
                                 app_updater_abort_fn should_abort, void *abort_user,
                                 char *err, size_t err_cap);

#endif
