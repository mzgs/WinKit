#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include "app_config.h"
#include "platform.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>

int app_system_dark(void) {
    HKEY key;
    DWORD value = 1, size = sizeof value;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &key) != ERROR_SUCCESS)
        return -1;
    LONG r = RegQueryValueExW(key, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&value, &size);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS) return -1;
    return value == 0 ? 1 : 0;
}

bool app_os_info(char *out, size_t capacity) {
    if (!out || capacity == 0) return false;
#if defined(_M_ARM64) || defined(__aarch64__)
    const char *arch = "arm64";
#elif defined(_M_X64) || defined(__x86_64__)
    const char *arch = "x64";
#elif defined(_M_IX86) || defined(__i386__)
    const char *arch = "x86";
#else
    const char *arch = "unknown";
#endif
    int n = snprintf(out, capacity, "Windows (%s)", arch);
    return n > 0 && (size_t)n < capacity;
}

bool app_is_process_elevated(void) {
    HANDLE token = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elev;
    DWORD ret_len = 0;
    BOOL ok = GetTokenInformation(token, TokenElevation, &elev, sizeof elev, &ret_len);
    CloseHandle(token);
    return ok && elev.TokenIsElevated != 0;
}

bool app_relaunch_as_admin(const char *page_slug, const char *settings_path,
                           bool software_renderer, bool *user_cancelled_out) {
    if (user_cancelled_out) *user_cancelled_out = false;

    wchar_t exe_path[MAX_PATH] = { 0 };
    DWORD exe_len = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    if (exe_len == 0 || exe_len >= MAX_PATH) return false;

    char params_utf8[1024];
    int pos = 0;
    params_utf8[0] = '\0';
    if (page_slug && page_slug[0]) {
        pos += snprintf(params_utf8 + pos, sizeof params_utf8 - (size_t)pos,
                        "--page %s", page_slug);
    }
    if (software_renderer && pos >= 0 && (size_t)pos < sizeof params_utf8) {
        pos += snprintf(params_utf8 + pos, sizeof params_utf8 - (size_t)pos,
                        "%s--software", pos > 0 ? " " : "");
    }
    if (settings_path && settings_path[0] && pos >= 0 && (size_t)pos < sizeof params_utf8) {
        snprintf(params_utf8 + pos, sizeof params_utf8 - (size_t)pos,
                 "%s--settings \"%s\"", pos > 0 ? " " : "", settings_path);
    }

    int wlen = MultiByteToWideChar(CP_UTF8, 0, params_utf8, -1, NULL, 0);
    if (wlen <= 0) return false;
    wchar_t *wparams = malloc((size_t)wlen * sizeof(wchar_t));
    if (!wparams) return false;
    if (MultiByteToWideChar(CP_UTF8, 0, params_utf8, -1, wparams, wlen) <= 0) {
        free(wparams);
        return false;
    }

    SHELLEXECUTEINFOW sei;
    memset(&sei, 0, sizeof sei);
    sei.cbSize = sizeof sei;
    sei.lpVerb = L"runas";
    sei.lpFile = exe_path;
    sei.lpParameters = wparams;
    sei.nShow = SW_SHOWNORMAL;

    BOOL ok = ShellExecuteExW(&sei);
    DWORD err = ok ? 0 : GetLastError();
    free(wparams);

    if (!ok) {
        if (err == ERROR_CANCELLED && user_cancelled_out) {
            *user_cancelled_out = true;
        }
        return false;
    }
    return true;
}

typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);

static HWND g_hook_hwnd = NULL;
static WNDPROC g_prev_wndproc = NULL;
static app_window_hooks g_window_hooks = { 0 };

static LRESULT CALLBACK win32_window_hook_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC prev = g_prev_wndproc;
    app_window_hooks hooks = g_window_hooks;
    if (msg == WM_CLOSE && hooks.on_closing) {
        if (!hooks.on_closing(hooks.user)) {
            return 0;
        }
    } else if (msg == WM_EXITSIZEMOVE && hooks.on_moved) {
        hooks.on_moved(hooks.user);
    } else if (msg == WM_SETTINGCHANGE && lp &&
               lstrcmpW((LPCWSTR)lp, L"ImmersiveColorSet") == 0 &&
               hooks.on_theme_changed) {
        hooks.on_theme_changed(hooks.user);
    } else if (msg == WM_NCDESTROY && hwnd == g_hook_hwnd) {
        if (prev) SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)prev);
        g_hook_hwnd = NULL;
        g_prev_wndproc = NULL;
        memset(&g_window_hooks, 0, sizeof g_window_hooks);
    }
    return prev ? CallWindowProcW(prev, hwnd, msg, wp, lp)
                : DefWindowProcW(hwnd, msg, wp, lp);
}

bool app_window_is_normal(void *native_window, const char *backend) {
    if (!native_window || !backend || strcmp(backend, "win32") != 0) return true;
    HWND hwnd = (HWND)native_window;
    return !IsIconic(hwnd) && !IsZoomed(hwnd);
}

bool app_window_get_pos(void *native_window, const char *backend, int *x, int *y) {
    if (!native_window || !backend || !x || !y || strcmp(backend, "win32") != 0) return false;
    HWND hwnd = (HWND)native_window;
    if (IsIconic(hwnd) || IsZoomed(hwnd)) return false;
    RECT r;
    if (!GetWindowRect(hwnd, &r)) return false;
    *x = (int)r.left;
    *y = (int)r.top;
    return true;
}

bool app_window_get_bounds(void *native_window, const char *backend,
                           bool *fullscreen, bool *normal,
                           int *width, int *height,
                           bool *has_pos, int *x, int *y) {
    (void)native_window;
    (void)backend;
    (void)fullscreen;
    (void)normal;
    (void)width;
    (void)height;
    (void)has_pos;
    (void)x;
    (void)y;
    return false;
}

bool app_window_set_pos(void *native_window, const char *backend, int x, int y) {
    if (!native_window || !backend || strcmp(backend, "win32") != 0) return false;
    if (x < APP_WINDOW_POS_MIN || x > APP_WINDOW_POS_MAX ||
        y < APP_WINDOW_POS_MIN || y > APP_WINDOW_POS_MAX)
        return false;
    HWND hwnd = (HWND)native_window;
    RECT cur;
    if (!GetWindowRect(hwnd, &cur)) return false;
    LONG w = cur.right - cur.left;
    LONG h = cur.bottom - cur.top;
    LONG bar_h = h < 32 ? h : 32;
    RECT titlebar = { x, y, x + w, y + bar_h };
    HMONITOR mon = MonitorFromRect(&titlebar, MONITOR_DEFAULTTONULL);
    if (!mon) return false;
    MONITORINFO mi = { .cbSize = sizeof mi };
    if (!GetMonitorInfoW(mon, &mi)) return false;
    RECT overlap;
    if (!IntersectRect(&overlap, &titlebar, &mi.rcWork) ||
        (overlap.right - overlap.left) < 64 || (overlap.bottom - overlap.top) < 16)
        return false;
    return SetWindowPos(hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) != 0;
}

void app_window_center(void *native_window, const char *backend, int width, int height) {
    (void)width;
    (void)height;
    if (!native_window || !backend || strcmp(backend, "win32") != 0) return;
    HWND hwnd = (HWND)native_window;
    RECT r;
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { .cbSize = sizeof mi };
    if (GetWindowRect(hwnd, &r) && mon && GetMonitorInfoW(mon, &mi)) {
        int w = r.right - r.left;
        int h = r.bottom - r.top;
        int cx = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - w) / 2;
        int cy = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - h) / 2;
        SetWindowPos(hwnd, NULL, cx, cy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void app_window_apply_metadata(void *native_window, const char *backend) {
    if (!native_window || !backend || strcmp(backend, "win32") != 0) return;
    HWND hwnd = (HWND)native_window;
    HINSTANCE inst = GetModuleHandleW(NULL);
    HANDLE small_icon = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON),
                                   LR_DEFAULTCOLOR | LR_SHARED);
    if (small_icon) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)small_icon);
    }
    HANDLE big_icon = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                 GetSystemMetrics(SM_CXICON),
                                 GetSystemMetrics(SM_CYICON),
                                 LR_DEFAULTCOLOR | LR_SHARED);
    if (big_icon) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)big_icon);
    }
}

void app_window_set_hooks(void *native_window, const char *backend, const app_window_hooks *hooks) {
    if (!native_window || !backend || strcmp(backend, "win32") != 0) return;
    HWND hwnd = (HWND)native_window;
    if (!hooks) {
        if (hwnd == g_hook_hwnd && g_prev_wndproc) {
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)g_prev_wndproc);
            g_hook_hwnd = NULL;
            g_prev_wndproc = NULL;
            memset(&g_window_hooks, 0, sizeof g_window_hooks);
        }
        return;
    }
    if (hwnd != g_hook_hwnd) {
        if (g_hook_hwnd && IsWindow(g_hook_hwnd) && g_prev_wndproc) {
            SetWindowLongPtrW(g_hook_hwnd, GWLP_WNDPROC, (LONG_PTR)g_prev_wndproc);
        }
        WNDPROC prev = (WNDPROC)(LONG_PTR)SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                                                            (LONG_PTR)win32_window_hook_proc);
        if (!prev) return;
        g_hook_hwnd = hwnd;
        g_prev_wndproc = prev;
    }
    g_window_hooks = *hooks;
}

void app_window_set_dark(void *native_window, const char *backend, bool dark) {
    if (!native_window || !backend || strcmp(backend, "win32") != 0) return;
    static PFN_DwmSetWindowAttribute set_attr = NULL;
    static bool tried = false;
    static HWND last_hwnd = NULL;
    static int last_dark = -1;
    HWND hwnd = (HWND)native_window;
    int want = dark ? 1 : 0;
    if (hwnd == last_hwnd && want == last_dark) return;
    if (!tried) {
        tried = true;
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (dwm) {
            set_attr = (PFN_DwmSetWindowAttribute)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
        }
    }
    if (!set_attr) return;
    BOOL v = dark ? TRUE : FALSE;
    if (FAILED(set_attr(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &v, sizeof v))) {
        set_attr(hwnd, 19 /* pre-20H1 DWMWA_USE_IMMERSIVE_DARK_MODE */, &v, sizeof v);
    }
    last_hwnd = hwnd;
    last_dark = want;
}

void app_platform_shutdown(void) {
    if (g_hook_hwnd && IsWindow(g_hook_hwnd) && g_prev_wndproc) {
        SetWindowLongPtrW(g_hook_hwnd, GWLP_WNDPROC, (LONG_PTR)g_prev_wndproc);
    }
    g_hook_hwnd = NULL;
    g_prev_wndproc = NULL;
    memset(&g_window_hooks, 0, sizeof g_window_hooks);
}

static void win32_set_err(char *err, size_t err_cap, const char *msg) {
    if (!err || err_cap == 0) return;
    snprintf(err, err_cap, "%s", msg ? msg : "Unknown error.");
}

bool app_http_resolve_redirect(const char *url, char *final_url, size_t capacity,
                               app_updater_abort_fn should_abort, void *abort_user,
                               char *err, size_t err_cap) {
    if (!url || !final_url || capacity == 0) {
        win32_set_err(err, err_cap, "Invalid update check request.");
        return false;
    }
    final_url[0] = '\0';
    if (should_abort && should_abort(abort_user)) {
        win32_set_err(err, err_cap, "Update check cancelled.");
        return false;
    }

    wchar_t wide_url[2048];
    if (MultiByteToWideChar(CP_UTF8, 0, url, -1, wide_url,
                            (int)(sizeof wide_url / sizeof wide_url[0])) <= 0) {
        win32_set_err(err, err_cap, "Invalid update URL.");
        return false;
    }

    wchar_t host[256] = { 0 }, path[1536] = { 0 };
    URL_COMPONENTSW parts = {
        .dwStructSize = sizeof parts,
        .lpszHostName = host,
        .dwHostNameLength = (DWORD)(sizeof host / sizeof host[0]),
        .lpszUrlPath = path,
        .dwUrlPathLength = (DWORD)(sizeof path / sizeof path[0]),
    };
    if (!WinHttpCrackUrl(wide_url, 0, 0, &parts) || !host[0]) {
        win32_set_err(err, err_cap, "Invalid update URL.");
        return false;
    }

    bool ok = false;
    HINTERNET session = NULL, connect = NULL, request = NULL;

    do {
        wchar_t ua_buf[256];
        const wchar_t *user_agent =
            MultiByteToWideChar(CP_UTF8, 0, APP_NAME "/" APP_VERSION, -1,
                                ua_buf, (int)(sizeof ua_buf / sizeof ua_buf[0])) > 0
                ? ua_buf : L"CUIApp";
#ifdef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
        session = WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session && GetLastError() == ERROR_INVALID_PARAMETER) {
            session = WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        }
#else
        session = WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
#endif
        if (!session) {
            win32_set_err(err, err_cap, "Could not initialize HTTP client.");
            break;
        }
        WinHttpSetTimeouts(session, 10000, 10000, 15000, 15000);

        if (should_abort && should_abort(abort_user)) {
            win32_set_err(err, err_cap, "Update check cancelled.");
            break;
        }

        connect = WinHttpConnect(session, host, parts.nPort, 0);
        if (!connect) {
            win32_set_err(err, err_cap, "Could not connect to GitHub.");
            break;
        }

        DWORD flags = (parts.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        request = WinHttpOpenRequest(connect, L"HEAD", path[0] ? path : L"/",
                                     NULL, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!request) {
            win32_set_err(err, err_cap, "Could not create HTTP request.");
            break;
        }

        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, NULL)) {
            win32_set_err(err, err_cap, "Could not reach GitHub.");
            break;
        }
        if (should_abort && should_abort(abort_user)) {
            win32_set_err(err, err_cap, "Update check cancelled.");
            break;
        }

        DWORD status = 0;
        DWORD status_size = sizeof status;
        if (!WinHttpQueryHeaders(request,
                                 WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                                 WINHTTP_NO_HEADER_INDEX) ||
            status < 200 || status >= 400) {
            char buf[64];
            snprintf(buf, sizeof buf, "Server returned HTTP %lu.", (unsigned long)status);
            win32_set_err(err, err_cap, buf);
            break;
        }

        wchar_t resolved[2048];
        DWORD resolved_bytes = (DWORD)sizeof resolved;
        if (!WinHttpQueryOption(request, WINHTTP_OPTION_URL, resolved, &resolved_bytes)) {
            win32_set_err(err, err_cap, "Could not read resolved update URL.");
            break;
        }
        int utf8_len = WideCharToMultiByte(CP_UTF8, 0, resolved, -1,
                                           final_url, (int)capacity, NULL, NULL);
        if (utf8_len <= 0) {
            final_url[0] = '\0';
            win32_set_err(err, err_cap, "Resolved URL is too long.");
            break;
        }
        ok = true;
    } while (0);

    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    return ok;
}

static const char *win32_release_arch(void) {
#if defined(_M_ARM64) || defined(__aarch64__)
    return "arm64";
#elif defined(_M_X64) || defined(__x86_64__)
    return "x64";
#elif defined(_M_IX86) || defined(__i386__)
    return "x86";
#else
    return NULL;
#endif
}

static bool win32_is_slug_char(char c) {
    return isalnum((unsigned char)c) || c == '.' || c == '_' || c == '-';
}

static bool win32_is_tag_char(char c) {
    return win32_is_slug_char(c) || c == '+';
}

bool app_updater_build_asset_url(const char *repo, const char *tag, const char *arch,
                                 char *out, size_t capacity) {
    if (!repo || !tag || !arch || !out || capacity == 0) return false;
    out[0] = '\0';

    const char *slash = strchr(repo, '/');
    if (!slash || slash == repo || !slash[1] || strchr(slash + 1, '/') || strstr(repo, ".."))
        return false;
    for (const char *p = repo; *p; ++p) {
        if (*p != '/' && !win32_is_slug_char(*p)) return false;
    }

    if (!tag[0] || strcmp(tag, ".") == 0 || strcmp(tag, "..") == 0 || strstr(tag, ".."))
        return false;
    for (const char *p = tag; *p; ++p) {
        if (!win32_is_tag_char(*p)) return false;
    }

    if (strcmp(arch, "x64") != 0 && strcmp(arch, "arm64") != 0 && strcmp(arch, "x86") != 0)
        return false;

    const char *repo_name = slash + 1;
    int n = snprintf(out, capacity,
                     "https://github.com/%s/releases/download/%s/%s-%s-windows-%s.zip",
                     repo, tag, repo_name, tag, arch);
    if (n <= 0 || (size_t)n >= capacity) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static bool win32_utf8_to_wide(const char *utf8, wchar_t *out, size_t cap) {
    if (!utf8 || !utf8[0] || !out || cap == 0) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, (int)cap);
    if (n <= 0 || (size_t)n > cap) {
        out[0] = L'\0';
        return false;
    }
    return true;
}

static bool win32_wide_to_utf8(const wchar_t *wide, char *out, size_t cap) {
    if (!wide || !wide[0] || !out || cap == 0) return false;
    int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, (int)cap, NULL, NULL);
    if (n <= 0 || (size_t)n > cap) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static bool win32_get_current_exe_wide(wchar_t *out, size_t cap) {
    if (!out || cap < 4) return false;
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)cap);
    if (n == 0 || n >= (DWORD)cap) {
        out[0] = L'\0';
        return false;
    }
    return true;
}

static const wchar_t *win32_path_basename(const wchar_t *path) {
    if (!path) return L"";
    const wchar_t *s1 = wcsrchr(path, L'\\');
    const wchar_t *s2 = wcsrchr(path, L'/');
    const wchar_t *sep = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
    return sep ? sep + 1 : path;
}

static bool win32_path_parent(const wchar_t *path, wchar_t *parent, size_t cap) {
    if (!path || !parent || cap == 0) return false;
    const wchar_t *base = win32_path_basename(path);
    if (base <= path) return false;
    size_t len = (size_t)(base - path);
    while (len > 1 && (path[len - 1] == L'\\' || path[len - 1] == L'/')) {
        if (len == 3 && path[1] == L':') break;
        --len;
    }
    if (len == 0 || len >= cap) return false;
    wmemcpy(parent, path, len);
    parent[len] = L'\0';
    return true;
}

static bool win32_has_ext_ci(const wchar_t *name, const wchar_t *ext) {
    if (!name || !ext) return false;
    size_t nlen = wcslen(name);
    size_t elen = wcslen(ext);
    if (nlen < elen) return false;
    return _wcsicmp(name + (nlen - elen), ext) == 0;
}

static void win32_remove_tree(const wchar_t *dir_path) {
    if (!dir_path || !dir_path[0]) return;
    DWORD attrs = GetFileAttributesW(dir_path);
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
        RemoveDirectoryW(dir_path);
        return;
    }

    wchar_t pattern[4096];
    int pn = _snwprintf(pattern, sizeof pattern / sizeof pattern[0], L"%ls\\*", dir_path);
    if (pn <= 0 || (size_t)pn >= sizeof pattern / sizeof pattern[0]) return;

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            wchar_t child[4096];
            int cn = _snwprintf(child, sizeof child / sizeof child[0], L"%ls\\%ls",
                                dir_path, fd.cFileName);
            if (cn <= 0 || (size_t)cn >= sizeof child / sizeof child[0]) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    RemoveDirectoryW(child);
                } else {
                    win32_remove_tree(child);
                }
            } else {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {
                    SetFileAttributesW(child, fd.dwFileAttributes & ~(DWORD)FILE_ATTRIBUTE_READONLY);
                }
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(dir_path);
}

static bool win32_make_temp_dir(const wchar_t *prefix, wchar_t *out, size_t cap) {
    wchar_t base[MAX_PATH] = { 0 };
    DWORD n = GetTempPathW(MAX_PATH, base);
    if (n == 0 || n >= MAX_PATH) return false;
    while (n > 0 && (base[n - 1] == L'\\' || base[n - 1] == L'/')) {
        base[--n] = L'\0';
    }
    DWORD pid = GetCurrentProcessId();
    DWORD tick = GetTickCount();
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        int wn = _snwprintf(out, cap, L"%ls\\%ls-%lu-%lu-%u",
                            base, prefix, (unsigned long)pid, (unsigned long)tick, attempt);
        if (wn <= 0 || (size_t)wn >= cap) return false;
        if (CreateDirectoryW(out, NULL)) return true;
        if (GetLastError() != ERROR_ALREADY_EXISTS) return false;
    }
    return false;
}

static char *win32_encode_base64_utf16le(const wchar_t *text) {
    static const char k_b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!text) return NULL;
    size_t wlen = wcslen(text);
    size_t byte_len = wlen * 2;
    uint8_t *bytes = malloc(byte_len > 0 ? byte_len : 1);
    if (!bytes) return NULL;
    for (size_t i = 0; i < wlen; ++i) {
        uint16_t u = (uint16_t)text[i];
        bytes[i * 2] = (uint8_t)(u & 0xFFu);
        bytes[i * 2 + 1] = (uint8_t)((u >> 8) & 0xFFu);
    }
    size_t out_len = ((byte_len + 2) / 3) * 4;
    char *out = malloc(out_len + 1);
    if (!out) {
        free(bytes);
        return NULL;
    }
    size_t j = 0;
    for (size_t i = 0; i < byte_len; i += 3) {
        uint32_t a = bytes[i];
        uint32_t b = (i + 1 < byte_len) ? bytes[i + 1] : 0;
        uint32_t c = (i + 2 < byte_len) ? bytes[i + 2] : 0;
        uint32_t triple = (a << 16) | (b << 8) | c;
        out[j++] = k_b64[(triple >> 18) & 0x3Fu];
        out[j++] = k_b64[(triple >> 12) & 0x3Fu];
        out[j++] = (i + 1 < byte_len) ? k_b64[(triple >> 6) & 0x3Fu] : '=';
        out[j++] = (i + 2 < byte_len) ? k_b64[triple & 0x3Fu] : '=';
    }
    out[j] = '\0';
    free(bytes);
    return out;
}

static bool win32_append_ps_single_quoted(wchar_t *dst, size_t cap, size_t *pos, const wchar_t *val) {
    if (!dst || !pos || !val) return false;
    if (*pos + 2 >= cap) return false;
    dst[(*pos)++] = L'\'';
    for (const wchar_t *p = val; *p; ++p) {
        if (*p == L'\'') {
            if (*pos + 3 >= cap) return false;
            dst[(*pos)++] = L'\'';
            dst[(*pos)++] = L'\'';
        } else {
            if (*pos + 2 >= cap) return false;
            dst[(*pos)++] = *p;
        }
    }
    dst[(*pos)++] = L'\'';
    dst[*pos] = L'\0';
    return true;
}

static bool win32_run_hidden_process(const wchar_t *app_path, wchar_t *cmdline,
                                     app_updater_abort_fn should_abort, void *abort_user,
                                     DWORD timeout_ms, DWORD *exit_code_out) {
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    if (!CreateProcessW(app_path, cmdline, NULL, NULL, FALSE,
                        CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        return false;
    }

    DWORD elapsed = 0;
    bool ok = false;
    for (;;) {
        DWORD w = WaitForSingleObject(pi.hProcess, 50);
        if (w == WAIT_OBJECT_0) {
            DWORD code = 1;
            if (GetExitCodeProcess(pi.hProcess, &code)) {
                if (exit_code_out) *exit_code_out = code;
                ok = true;
            }
            break;
        }
        if (w != WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 1000);
            break;
        }
        elapsed += 50;
        if ((should_abort && should_abort(abort_user)) || elapsed >= timeout_ms) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 1000);
            break;
        }
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return ok;
}

static bool win32_extract_zip(const wchar_t *zip_path, const wchar_t *extract_dir,
                              app_updater_abort_fn should_abort, void *abort_user,
                              char *err, size_t err_cap) {
    if (should_abort && should_abort(abort_user)) {
        win32_set_err(err, err_cap, "Update cancelled.");
        return false;
    }

    /* Fast path: built-in Windows bsdtar (Windows 10 1803+ / Windows 11). */
    wchar_t sys_dir[MAX_PATH] = { 0 };
    UINT slen = GetSystemDirectoryW(sys_dir, MAX_PATH);
    if (slen > 0 && slen < MAX_PATH) {
        wchar_t tar_exe[MAX_PATH + 32];
        int tn = _snwprintf(tar_exe, sizeof tar_exe / sizeof tar_exe[0], L"%ls\\tar.exe", sys_dir);
        if (tn > 0 && (size_t)tn < sizeof tar_exe / sizeof tar_exe[0] &&
            GetFileAttributesW(tar_exe) != INVALID_FILE_ATTRIBUTES) {
            wchar_t cmd[8192];
            int cn = _snwprintf(cmd, sizeof cmd / sizeof cmd[0],
                                L"\"%ls\" -xf \"%ls\" -C \"%ls\"",
                                tar_exe, zip_path, extract_dir);
            if (cn > 0 && (size_t)cn < sizeof cmd / sizeof cmd[0]) {
                DWORD code = 1;
                if (win32_run_hidden_process(tar_exe, cmd, should_abort, abort_user, 120000, &code) &&
                    code == 0) {
                    return true;
                }
                if (should_abort && should_abort(abort_user)) {
                    win32_set_err(err, err_cap, "Update cancelled.");
                    return false;
                }
            }
        }
    }

    /* Fallback: Windows PowerShell Expand-Archive via Base64 -EncodedCommand. */
    wchar_t script[8192];
    size_t pos = 0;
    const wchar_t *prefix = L"Expand-Archive -LiteralPath ";
    size_t plen = wcslen(prefix);
    wmemcpy(script, prefix, plen);
    pos = plen;
    script[pos] = L'\0';
    if (!win32_append_ps_single_quoted(script, sizeof script / sizeof script[0], &pos, zip_path)) {
        win32_set_err(err, err_cap, "Archive path is too long.");
        return false;
    }
    const wchar_t *mid = L" -DestinationPath ";
    size_t mlen = wcslen(mid);
    if (pos + mlen + 16 >= sizeof script / sizeof script[0]) {
        win32_set_err(err, err_cap, "Extraction path is too long.");
        return false;
    }
    wmemcpy(script + pos, mid, mlen);
    pos += mlen;
    script[pos] = L'\0';
    if (!win32_append_ps_single_quoted(script, sizeof script / sizeof script[0], &pos, extract_dir)) {
        win32_set_err(err, err_cap, "Extraction path is too long.");
        return false;
    }
    const wchar_t *suffix = L" -Force";
    size_t suflen = wcslen(suffix);
    if (pos + suflen + 1 >= sizeof script / sizeof script[0]) {
        win32_set_err(err, err_cap, "Extraction command is too long.");
        return false;
    }
    wmemcpy(script + pos, suffix, suflen + 1);

    char *b64 = win32_encode_base64_utf16le(script);
    if (!b64) {
        win32_set_err(err, err_cap, "Out of memory extracting update archive.");
        return false;
    }

    wchar_t ps_exe[MAX_PATH + 64] = L"powershell.exe";
    if (slen > 0 && slen < MAX_PATH) {
        wchar_t candidate[MAX_PATH + 64];
        int pn = _snwprintf(candidate, sizeof candidate / sizeof candidate[0],
                            L"%ls\\WindowsPowerShell\\v1.0\\powershell.exe", sys_dir);
        if (pn > 0 && (size_t)pn < sizeof candidate / sizeof candidate[0] &&
            GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES) {
            wcscpy(ps_exe, candidate);
        }
    }

    size_t b64_len = strlen(b64);
    size_t cmd_cap = b64_len + 512;
    wchar_t *cmd = malloc(cmd_cap * sizeof(wchar_t));
    if (!cmd) {
        free(b64);
        win32_set_err(err, err_cap, "Out of memory extracting update archive.");
        return false;
    }
    int cn = _snwprintf(cmd, cmd_cap,
                        L"\"%ls\" -NoProfile -NonInteractive -WindowStyle Hidden -EncodedCommand %hs",
                        ps_exe, b64);
    free(b64);
    if (cn <= 0 || (size_t)cn >= cmd_cap) {
        free(cmd);
        win32_set_err(err, err_cap, "Extraction command is too long.");
        return false;
    }

    DWORD code = 1;
    bool ran = win32_run_hidden_process(NULL, cmd, should_abort, abort_user, 120000, &code);
    free(cmd);
    if (should_abort && should_abort(abort_user)) {
        win32_set_err(err, err_cap, "Update cancelled.");
        return false;
    }
    if (!ran || code != 0) {
        win32_set_err(err, err_cap, "Could not extract update archive.");
        return false;
    }
    return true;
}

static bool win32_validate_pe_exe(const wchar_t *path) {
    DWORD attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES ||
        (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        return false;
    }
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;

    bool valid = false;
    LARGE_INTEGER sz;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart >= 64 && sz.QuadPart <= (LONGLONG)(256LL * 1024LL * 1024LL)) {
        uint8_t dos[64];
        DWORD got = 0;
        if (ReadFile(h, dos, sizeof dos, &got, NULL) && got == sizeof dos &&
            dos[0] == 'M' && dos[1] == 'Z') {
            uint32_t pe_off = (uint32_t)dos[0x3C] |
                              ((uint32_t)dos[0x3D] << 8) |
                              ((uint32_t)dos[0x3E] << 16) |
                              ((uint32_t)dos[0x3F] << 24);
            if (pe_off >= 64 && (LONGLONG)pe_off + 4 <= sz.QuadPart) {
                LARGE_INTEGER move;
                move.QuadPart = (LONGLONG)pe_off;
                uint8_t pe_sig[4];
                if (SetFilePointerEx(h, move, NULL, FILE_BEGIN) &&
                    ReadFile(h, pe_sig, sizeof pe_sig, &got, NULL) &&
                    got == sizeof pe_sig &&
                    pe_sig[0] == 'P' && pe_sig[1] == 'E' && pe_sig[2] == 0 && pe_sig[3] == 0) {
                    valid = true;
                }
            }
        }
    }
    CloseHandle(h);
    return valid;
}

static void win32_find_extracted_exe_rec(const wchar_t *dir_path, const wchar_t *preferred_name,
                                         int depth, wchar_t *exact_out, size_t exact_cap,
                                         wchar_t *fallback_out, size_t fallback_cap) {
    if (depth > 2 || exact_out[0]) return;
    wchar_t pattern[4096];
    int pn = _snwprintf(pattern, sizeof pattern / sizeof pattern[0], L"%ls\\*", dir_path);
    if (pn <= 0 || (size_t)pn >= sizeof pattern / sizeof pattern[0]) return;

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        wchar_t child[4096];
        int cn = _snwprintf(child, sizeof child / sizeof child[0], L"%ls\\%ls",
                            dir_path, fd.cFileName);
        if (cn <= 0 || (size_t)cn >= sizeof child / sizeof child[0]) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            win32_find_extracted_exe_rec(child, preferred_name, depth + 1,
                                         exact_out, exact_cap, fallback_out, fallback_cap);
            if (exact_out[0]) break;
        } else if (win32_has_ext_ci(fd.cFileName, L".exe")) {
            if (preferred_name && preferred_name[0] && _wcsicmp(fd.cFileName, preferred_name) == 0) {
                wcsncpy(exact_out, child, exact_cap - 1);
                exact_out[exact_cap - 1] = L'\0';
                break;
            }
            if (!fallback_out[0]) {
                wcsncpy(fallback_out, child, fallback_cap - 1);
                fallback_out[fallback_cap - 1] = L'\0';
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static bool win32_http_download_file(const char *url, const wchar_t *dest_path,
                                     app_updater_abort_fn should_abort, void *abort_user,
                                     char *err, size_t err_cap) {
    static const uint64_t k_max_bytes = 256ULL * 1024ULL * 1024ULL;
    if (should_abort && should_abort(abort_user)) {
        win32_set_err(err, err_cap, "Update cancelled.");
        return false;
    }

    wchar_t wide_url[2048];
    if (!win32_utf8_to_wide(url, wide_url, sizeof wide_url / sizeof wide_url[0])) {
        win32_set_err(err, err_cap, "Invalid release download URL.");
        return false;
    }

    wchar_t host[256] = { 0 }, path[1536] = { 0 };
    URL_COMPONENTSW parts = {
        .dwStructSize = sizeof parts,
        .lpszHostName = host,
        .dwHostNameLength = (DWORD)(sizeof host / sizeof host[0]),
        .lpszUrlPath = path,
        .dwUrlPathLength = (DWORD)(sizeof path / sizeof path[0]),
    };
    if (!WinHttpCrackUrl(wide_url, 0, 0, &parts) || !host[0] ||
        parts.nScheme != INTERNET_SCHEME_HTTPS) {
        win32_set_err(err, err_cap, "Release download URL must use HTTPS.");
        return false;
    }

    bool ok = false;
    HINTERNET session = NULL, connect = NULL, request = NULL;
    HANDLE file = INVALID_HANDLE_VALUE;
    uint8_t *buf = malloc(32768);
    if (!buf) {
        win32_set_err(err, err_cap, "Out of memory downloading update.");
        return false;
    }

    do {
        wchar_t ua_buf[256];
        const wchar_t *user_agent =
            win32_utf8_to_wide(APP_NAME "/" APP_VERSION, ua_buf, sizeof ua_buf / sizeof ua_buf[0])
                ? ua_buf : L"WinKit";
#ifdef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
        session = WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session && GetLastError() == ERROR_INVALID_PARAMETER) {
            session = WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        }
#else
        session = WinHttpOpen(user_agent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
#endif
        if (!session) {
            win32_set_err(err, err_cap, "Could not initialize HTTP client.");
            break;
        }
        WinHttpSetTimeouts(session, 15000, 15000, 30000, 60000);
#if defined(WINHTTP_OPTION_REDIRECT_POLICY) && defined(WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP)
        DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
        WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY,
                         &redirect_policy, sizeof redirect_policy);
#endif

        connect = WinHttpConnect(session, host, parts.nPort, 0);
        if (!connect) {
            win32_set_err(err, err_cap, "Could not connect to GitHub.");
            break;
        }

        request = WinHttpOpenRequest(connect, L"GET", path[0] ? path : L"/",
                                     NULL, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!request) {
            win32_set_err(err, err_cap, "Could not create download request.");
            break;
        }

        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, NULL)) {
            win32_set_err(err, err_cap, "Could not download the Windows release archive.");
            break;
        }

        DWORD status = 0;
        DWORD status_size = sizeof status;
        if (!WinHttpQueryHeaders(request,
                                 WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                                 WINHTTP_NO_HEADER_INDEX) ||
            status != 200) {
            char msg[96];
            if (status == 404) {
                snprintf(msg, sizeof msg, "Release archive not found on GitHub (HTTP 404).");
            } else {
                snprintf(msg, sizeof msg, "Download failed with HTTP %lu.", (unsigned long)status);
            }
            win32_set_err(err, err_cap, msg);
            break;
        }

        file = CreateFileW(dest_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            win32_set_err(err, err_cap, "Could not create temporary download file.");
            break;
        }

        uint64_t total = 0;
        uint8_t magic[4] = { 0 };
        size_t magic_got = 0;
        bool read_ok = true;
        for (;;) {
            if (should_abort && should_abort(abort_user)) {
                win32_set_err(err, err_cap, "Update cancelled.");
                read_ok = false;
                break;
            }
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(request, &avail)) {
                win32_set_err(err, err_cap, "Download interrupted.");
                read_ok = false;
                break;
            }
            if (avail == 0) break;
            DWORD to_read = avail > 32768 ? 32768 : avail;
            DWORD got = 0;
            if (!WinHttpReadData(request, buf, to_read, &got)) {
                win32_set_err(err, err_cap, "Download interrupted.");
                read_ok = false;
                break;
            }
            if (got == 0) break;
            if (total + got > k_max_bytes) {
                win32_set_err(err, err_cap, "Release archive exceeds maximum allowed size.");
                read_ok = false;
                break;
            }
            for (DWORD bi = 0; bi < got && magic_got < 4; ++bi) {
                magic[magic_got++] = buf[bi];
            }
            DWORD written = 0;
            if (!WriteFile(file, buf, got, &written, NULL) || written != got) {
                win32_set_err(err, err_cap, "Could not write downloaded update to disk.");
                read_ok = false;
                break;
            }
            total += got;
        }

        if (!read_ok) break;
        if (total < 4 || magic[0] != 0x50 || magic[1] != 0x4B ||
            magic[2] != 0x03 || magic[3] != 0x04) {
            win32_set_err(err, err_cap, "Downloaded file is not a valid ZIP archive.");
            break;
        }
        ok = true;
    } while (0);

    free(buf);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (!ok) DeleteFileW(dest_path);
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    if (session) WinHttpCloseHandle(session);
    return ok;
}

void app_updater_cleanup_old_binary(void) {
    wchar_t exe_path[4096];
    if (!win32_get_current_exe_wide(exe_path, sizeof exe_path / sizeof exe_path[0])) return;
    wchar_t old_path[4096];
    int n = _snwprintf(old_path, sizeof old_path / sizeof old_path[0], L"%ls.old", exe_path);
    if (n <= 0 || (size_t)n >= sizeof old_path / sizeof old_path[0]) return;
    if (GetFileAttributesW(old_path) != INVALID_FILE_ATTRIBUTES) {
        DeleteFileW(old_path);
    }
}

bool app_updater_can_self_update(void) {
    static volatile LONG cached = -1;
    LONG cur = InterlockedCompareExchange(&cached, -1, -1);
    if (cur >= 0) return cur != 0;

    bool can = false;
    if (win32_release_arch() != NULL) {
        wchar_t exe_path[4096];
        wchar_t parent_dir[4096];
        if (win32_get_current_exe_wide(exe_path, sizeof exe_path / sizeof exe_path[0]) &&
            win32_path_parent(exe_path, parent_dir, sizeof parent_dir / sizeof parent_dir[0])) {
            wchar_t probe[4096];
            int pn = _snwprintf(probe, sizeof probe / sizeof probe[0],
                                L"%ls\\.winkit-update-probe-%lu-%lu.tmp",
                                parent_dir, (unsigned long)GetCurrentProcessId(),
                                (unsigned long)GetTickCount());
            if (pn > 0 && (size_t)pn < sizeof probe / sizeof probe[0]) {
                HANDLE h = CreateFileW(probe, GENERIC_WRITE | DELETE, 0, NULL, CREATE_NEW,
                                       FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_TEMPORARY |
                                       FILE_FLAG_DELETE_ON_CLOSE, NULL);
                if (h != INVALID_HANDLE_VALUE) {
                    CloseHandle(h);
                    can = true;
                }
            }
        }
    }

    InterlockedCompareExchange(&cached, can ? 1 : 0, -1);
    return can;
}

bool app_updater_install_archive(const char *zip_path, const char *target_exe_path,
                                 app_updater_abort_fn should_abort, void *abort_user,
                                 char *err, size_t err_cap) {
    if (!zip_path || !zip_path[0] || !target_exe_path || !target_exe_path[0]) {
        win32_set_err(err, err_cap, "Invalid update archive or target executable path.");
        return false;
    }

    wchar_t wzip[4096], wtarget[4096], parent_dir[4096];
    if (!win32_utf8_to_wide(zip_path, wzip, sizeof wzip / sizeof wzip[0]) ||
        !win32_utf8_to_wide(target_exe_path, wtarget, sizeof wtarget / sizeof wtarget[0]) ||
        !win32_path_parent(wtarget, parent_dir, sizeof parent_dir / sizeof parent_dir[0])) {
        win32_set_err(err, err_cap, "Update path is invalid or too long.");
        return false;
    }

    if (GetFileAttributesW(wzip) == INVALID_FILE_ATTRIBUTES) {
        win32_set_err(err, err_cap, "Update archive does not exist.");
        return false;
    }

    wchar_t tmp_dir[4096] = { 0 };
    wchar_t extract_dir[4096] = { 0 };
    wchar_t staged_path[4096] = { 0 };
    bool ok = false;

    do {
        if (!win32_make_temp_dir(L"winkit-upd", tmp_dir, sizeof tmp_dir / sizeof tmp_dir[0])) {
            win32_set_err(err, err_cap, "Could not create a temporary directory.");
            break;
        }
        int en = _snwprintf(extract_dir, sizeof extract_dir / sizeof extract_dir[0],
                            L"%ls\\extract", tmp_dir);
        if (en <= 0 || (size_t)en >= sizeof extract_dir / sizeof extract_dir[0] ||
            !CreateDirectoryW(extract_dir, NULL)) {
            win32_set_err(err, err_cap, "Could not create extraction directory.");
            break;
        }

        if (!win32_extract_zip(wzip, extract_dir, should_abort, abort_user, err, err_cap)) {
            break;
        }

        const wchar_t *exe_name = win32_path_basename(wtarget);
        wchar_t exact_exe[4096] = { 0 };
        wchar_t fallback_exe[4096] = { 0 };
        win32_find_extracted_exe_rec(extract_dir, exe_name, 0,
                                     exact_exe, sizeof exact_exe / sizeof exact_exe[0],
                                     fallback_exe, sizeof fallback_exe / sizeof fallback_exe[0]);
        const wchar_t *src_exe = exact_exe[0] ? exact_exe : fallback_exe;
        if (!src_exe[0]) {
            win32_set_err(err, err_cap, "Downloaded archive does not contain an executable.");
            break;
        }
        if (!win32_validate_pe_exe(src_exe)) {
            win32_set_err(err, err_cap, "Extracted update binary is not a valid Windows executable.");
            break;
        }

        int sn = _snwprintf(staged_path, sizeof staged_path / sizeof staged_path[0],
                            L"%ls\\%ls.new.%lu",
                            parent_dir, exe_name, (unsigned long)GetCurrentProcessId());
        if (sn <= 0 || (size_t)sn >= sizeof staged_path / sizeof staged_path[0]) {
            staged_path[0] = L'\0';
            win32_set_err(err, err_cap, "Destination path is too long.");
            break;
        }
        DeleteFileW(staged_path);
        if (!CopyFileW(src_exe, staged_path, FALSE)) {
            staged_path[0] = L'\0';
            win32_set_err(err, err_cap, "Could not stage updated executable (check folder permissions).");
            break;
        }

        if (should_abort && should_abort(abort_user)) {
            win32_set_err(err, err_cap, "Update cancelled.");
            break;
        }

        wchar_t old_path[4096];
        int on = _snwprintf(old_path, sizeof old_path / sizeof old_path[0], L"%ls.old", wtarget);
        if (on <= 0 || (size_t)on >= sizeof old_path / sizeof old_path[0]) {
            win32_set_err(err, err_cap, "Backup path is too long.");
            break;
        }
        if (GetFileAttributesW(old_path) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(old_path)) {
            /* Previous .old is still locked; pick a unique backup name. */
            on = _snwprintf(old_path, sizeof old_path / sizeof old_path[0],
                            L"%ls.old.%lu", wtarget, (unsigned long)GetTickCount());
            if (on <= 0 || (size_t)on >= sizeof old_path / sizeof old_path[0]) {
                win32_set_err(err, err_cap, "Backup path is too long.");
                break;
            }
        }

        bool had_existing = GetFileAttributesW(wtarget) != INVALID_FILE_ATTRIBUTES;
        if (had_existing && !MoveFileExW(wtarget, old_path, MOVEFILE_REPLACE_EXISTING)) {
            win32_set_err(err, err_cap, "Could not move the current executable aside.");
            break;
        }

        if (!MoveFileExW(staged_path, wtarget, MOVEFILE_REPLACE_EXISTING)) {
            if (had_existing) {
                MoveFileExW(old_path, wtarget, MOVEFILE_REPLACE_EXISTING);
            }
            win32_set_err(err, err_cap, "Could not replace the installed executable.");
            break;
        }
        staged_path[0] = L'\0';

        if (had_existing) {
            /* Succeeds immediately if wtarget wasn't locked; otherwise cleaned on relaunch/startup. */
            DeleteFileW(old_path);
        }
        ok = true;
    } while (0);

    if (staged_path[0]) DeleteFileW(staged_path);
    if (tmp_dir[0]) win32_remove_tree(tmp_dir);
    return ok;
}

bool app_updater_install_release(const char *repo, const char *tag,
                                 char *relaunch_path, size_t relaunch_cap,
                                 app_updater_abort_fn should_abort, void *abort_user,
                                 char *err, size_t err_cap) {
    const char *arch = win32_release_arch();
    char url[1024];
    if (!arch || !app_updater_build_asset_url(repo, tag, arch, url, sizeof url)) {
        win32_set_err(err, err_cap, "Invalid repository, release tag, or architecture.");
        return false;
    }

    wchar_t exe_wide[4096];
    char exe_utf8[4096];
    if (!win32_get_current_exe_wide(exe_wide, sizeof exe_wide / sizeof exe_wide[0]) ||
        !win32_wide_to_utf8(exe_wide, exe_utf8, sizeof exe_utf8)) {
        win32_set_err(err, err_cap, "Could not locate current executable.");
        return false;
    }

    wchar_t dl_dir[4096] = { 0 };
    wchar_t zip_wide[4096] = { 0 };
    char zip_utf8[4096] = { 0 };
    bool ok = false;

    do {
        if (!win32_make_temp_dir(L"winkit-dl", dl_dir, sizeof dl_dir / sizeof dl_dir[0])) {
            win32_set_err(err, err_cap, "Could not create temporary download directory.");
            break;
        }
        int zn = _snwprintf(zip_wide, sizeof zip_wide / sizeof zip_wide[0],
                            L"%ls\\update.zip", dl_dir);
        if (zn <= 0 || (size_t)zn >= sizeof zip_wide / sizeof zip_wide[0] ||
            !win32_wide_to_utf8(zip_wide, zip_utf8, sizeof zip_utf8)) {
            win32_set_err(err, err_cap, "Temporary download path is too long.");
            break;
        }

        if (!win32_http_download_file(url, zip_wide, should_abort, abort_user, err, err_cap)) {
            break;
        }

        if (!app_updater_install_archive(zip_utf8, exe_utf8, should_abort, abort_user, err, err_cap)) {
            break;
        }

        if (relaunch_path && relaunch_cap > 0) {
            int rn = snprintf(relaunch_path, relaunch_cap, "%s", exe_utf8);
            if (rn <= 0 || (size_t)rn >= relaunch_cap) {
                win32_set_err(err, err_cap, "Executable path is too long.");
                break;
            }
        }
        ok = true;
    } while (0);

    if (dl_dir[0]) win32_remove_tree(dl_dir);
    return ok;
}
