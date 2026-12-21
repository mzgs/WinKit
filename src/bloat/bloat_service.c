#define COBJMACROS
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4201 4115)
#endif
#include <windows.management.deployment.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include "bloat_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    BLOAT_OUTPUT_RING_CAP = 128 * 1024,
    BLOAT_EVENT_CAP = 64,
    BLOAT_CAPTURE_MAX = 4 * 1024 * 1024,
};

struct bloat_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;

    HANDLE ev_scan;
    HANDLE ev_queue;
    HANDLE th_scan;
    HANDLE th_queue;

    bool apps_requested;
    bool apps_busy;
    bool apps_loaded;
    char apps_error[160];
    uint64_t apps_generation;
    bloat_app_list apps;

    HANDLE active_scan_proc;

    bloat_job jobs[BLOAT_MAX_JOBS];
    size_t job_count;
    uint64_t next_job_id;
    uint64_t queue_generation;
    bool queue_running;
    bool cancel_current_job;
    HANDLE active_job_proc;

    bloat_job events[BLOAT_EVENT_CAP];
    size_t event_head;
    size_t event_count;

    char output_buf[BLOAT_OUTPUT_RING_CAP];
    size_t output_head;
    size_t output_len;
};

static void lock_svc(bloat_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(bloat_service *s) { LeaveCriticalSection(&s->mu); }

static void output_push_locked(bloat_service *s, const char *data, size_t len) {
    if (!data || len == 0) return;
    if (len >= BLOAT_OUTPUT_RING_CAP) {
        data += (len - BLOAT_OUTPUT_RING_CAP);
        len = BLOAT_OUTPUT_RING_CAP;
        s->output_head = 0;
        s->output_len = 0;
    }
    if (s->output_len + len > BLOAT_OUTPUT_RING_CAP) {
        size_t drop = (s->output_len + len) - BLOAT_OUTPUT_RING_CAP;
        s->output_head = (s->output_head + drop) % BLOAT_OUTPUT_RING_CAP;
        s->output_len -= drop;
    }
    size_t write_pos = (s->output_head + s->output_len) % BLOAT_OUTPUT_RING_CAP;
    size_t first = BLOAT_OUTPUT_RING_CAP - write_pos;
    if (first > len) first = len;
    memcpy(s->output_buf + write_pos, data, first);
    if (len > first) memcpy(s->output_buf, data + first, len - first);
    s->output_len += len;
}

static void output_printf(bloat_service *s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = (size_t)n;
    if (len >= sizeof buf) len = sizeof buf - 1;
    lock_svc(s);
    output_push_locked(s, buf, len);
    unlock_svc(s);
}

static void bloat_rp_output_cb(const char *text, size_t len, void *user) {
    bloat_service *s = (bloat_service *)user;
    lock_svc(s);
    output_push_locked(s, text, len);
    unlock_svc(s);
}

static bool bloat_rp_cancel_cb(void *user) {
    bloat_service *s = (bloat_service *)user;
    lock_svc(s);
    bool stop = s->cancel_current_job || s->shutdown;
    unlock_svc(s);
    return stop;
}

static void event_push_locked(bloat_service *s, const bloat_job *job) {
    if (s->event_count >= BLOAT_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % BLOAT_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % BLOAT_EVENT_CAP;
    s->events[idx] = *job;
    s->event_count++;
    if (job->status == BLOAT_JOB_SUCCEEDED || job->status == BLOAT_JOB_FAILED) {
        char act[96];
        snprintf(act, sizeof act, "%s: %s",
                 job->kind == BLOAT_JOB_CREATE_RESTORE_POINT ? "Create Restore Point" : "Remove App",
                 job->name[0] ? job->name : job->target_id);
        winkit_history_record("Tweak", "tweak", act,
                              job->status == BLOAT_JOB_SUCCEEDED ? "Completed" : job->error,
                              "", job->status == BLOAT_JOB_SUCCEEDED);
    }
}

static wchar_t *utf8_to_wide_alloc(const char *s) {
    if (!s) return NULL;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (wlen <= 0) return NULL;
    wchar_t *w = malloc((size_t)wlen * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, wlen) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

/* ---------------- Hidden Process Runner ---------------- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool stream_to_output;
    bloat_service *svc;
} proc_capture;

static void proc_capture_append(proc_capture *c, const char *data, size_t n) {
    if (c->stream_to_output && c->svc) {
        lock_svc(c->svc);
        output_push_locked(c->svc, data, n);
        unlock_svc(c->svc);
    }
    if (!c->buf && c->cap == 0) {
        c->cap = 8192;
        c->buf = malloc(c->cap);
        if (!c->buf) { c->cap = 0; return; }
        c->buf[0] = '\0';
    }
    if (!c->buf || c->len >= BLOAT_CAPTURE_MAX) return;
    if (c->len + n + 1 > c->cap) {
        size_t next = c->cap * 2;
        while (next < c->len + n + 1 && next < BLOAT_CAPTURE_MAX + 1) next *= 2;
        if (next > BLOAT_CAPTURE_MAX + 1) next = BLOAT_CAPTURE_MAX + 1;
        char *grown = realloc(c->buf, next);
        if (!grown) return;
        c->buf = grown;
        c->cap = next;
    }
    size_t room = (c->cap - 1) - c->len;
    if (n > room) n = room;
    memcpy(c->buf + c->len, data, n);
    c->len += n;
    c->buf[c->len] = '\0';
}

static bool run_cmdline(bloat_service *s, const char *full_cmd, bool is_job,
                        bool stream_output, char **stdout_out,
                        DWORD *exit_code_out, bool *cancelled_out) {
    if (stdout_out) *stdout_out = NULL;
    if (exit_code_out) *exit_code_out = 1;
    if (cancelled_out) *cancelled_out = false;

    wchar_t *wcmd = utf8_to_wide_alloc(full_cmd);
    if (!wcmd) return false;

    SECURITY_ATTRIBUTES sa = { .nLength = sizeof sa, .bInheritHandle = TRUE };
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        free(wcmd);
        return false;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL started = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(wcmd);
    CloseHandle(wr);
    if (!started) {
        CloseHandle(rd);
        return false;
    }

    lock_svc(s);
    if (is_job) s->active_job_proc = pi.hProcess;
    else s->active_scan_proc = pi.hProcess;
    unlock_svc(s);

    proc_capture cap;
    memset(&cap, 0, sizeof cap);
    cap.stream_to_output = stream_output;
    cap.svc = s;

    bool cancelled = false;
    char chunk[4096];
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD got = 0;
            if (ReadFile(rd, chunk, sizeof chunk, &got, NULL) && got > 0) {
                proc_capture_append(&cap, chunk, got);
            }
        } else {
            DWORD wait = WaitForSingleObject(pi.hProcess, 60);
            if (wait == WAIT_OBJECT_0) {
                for (;;) {
                    DWORD got = 0;
                    if (!ReadFile(rd, chunk, sizeof chunk, &got, NULL) || got == 0) break;
                    proc_capture_append(&cap, chunk, got);
                }
                break;
            }
            lock_svc(s);
            bool stop = s->shutdown || (is_job && s->cancel_current_job);
            unlock_svc(s);
            if (stop) {
                cancelled = true;
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 2000);
                break;
            }
        }
    }

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);

    lock_svc(s);
    if (is_job) s->active_job_proc = NULL;
    else s->active_scan_proc = NULL;
    unlock_svc(s);

    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (exit_code_out) *exit_code_out = code;
    if (cancelled_out) *cancelled_out = cancelled;
    if (stdout_out) *stdout_out = cap.buf;
    else free(cap.buf);

    return !cancelled && code == 0;
}

static bool run_ps_command(bloat_service *s, const char *ps_cmd, bool is_job,
                           bool stream_output, char **stdout_out,
                           DWORD *exit_code_out, bool *cancelled_out) {
    size_t cmd_cap = strlen(ps_cmd) + 128;
    char *full_cmd = malloc(cmd_cap);
    if (!full_cmd) return false;
    snprintf(full_cmd, cmd_cap,
             "powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \"%s\"",
             ps_cmd);
    bool ok = run_cmdline(s, full_cmd, is_job, stream_output, stdout_out, exit_code_out, cancelled_out);
    free(full_cmd);
    return ok;
}

/* ---------------- Native WinRT & Registry App Discovery ---------------- */

static const IID k_iid_IPackageManager = {
    0x9a7d4b65u, 0x5e8fu, 0x4fc7u,
    { 0xa2u, 0xe5u, 0x7fu, 0x69u, 0x25u, 0xcbu, 0x8bu, 0x53u }
};
static const IID k_iid_IPackage2 = {
    0xa6612fb6u, 0x7688u, 0x4aceu,
    { 0x95u, 0xfbu, 0x35u, 0x95u, 0x38u, 0xe7u, 0xaau, 0x01u }
};
static const IID k_iid_IPackage4 = {
    0x65aed1aeu, 0xb95bu, 0x450cu,
    { 0x88u, 0x2bu, 0x62u, 0x55u, 0x18u, 0x7fu, 0x39u, 0x7eu }
};
static const IID k_iid_IPackage8 = {
    0x2c584f7bu, 0xce2au, 0x4be6u,
    { 0xa0u, 0x93u, 0x77u, 0xcfu, 0xbbu, 0x2au, 0x7eu, 0xa1u }
};
static const IID k_iid_IStorageItem = {
    0x4207a996u, 0xca2fu, 0x42f7u,
    { 0xbdu, 0xe8u, 0x8bu, 0x10u, 0x45u, 0x7au, 0x7fu, 0x30u }
};

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

static void hstring_to_utf8(HSTRING hs, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!hs) return;
    UINT32 wlen = 0;
    const wchar_t *raw = WindowsGetStringRawBuffer(hs, &wlen);
    if (!raw || wlen == 0) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, raw, (int)wlen, out, (int)(cap - 1), NULL, NULL);
    if (n > 0) out[n] = '\0';
    else out[0] = '\0';
}

static bool scan_appx_via_winrt(bool is_admin, bloat_app_list *out) {
    if (!out) return false;
    bloat_app_list_free(out);

    static const wchar_t k_class[] = L"Windows.Management.Deployment.PackageManager";
    HSTRING_HEADER hdr;
    HSTRING hclass = NULL;
    HRESULT hr = WindowsCreateStringReference(
        k_class, (UINT32)(sizeof(k_class) / sizeof(k_class[0]) - 1), &hdr, &hclass);
    if (FAILED(hr)) return false;

    IInspectable *insp = NULL;
    hr = RoActivateInstance(hclass, &insp);
    if (FAILED(hr) || !insp) return false;

    __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager *pm = NULL;
    hr = IInspectable_QueryInterface(insp, &k_iid_IPackageManager, (void **)&pm);
    IInspectable_Release(insp);
    if (FAILED(hr) || !pm) return false;

    __FIIterable_1_Windows__CApplicationModel__CPackage *iterable = NULL;
    if (is_admin) {
        hr = __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager_FindPackages(pm, &iterable);
        if (hr == E_ACCESSDENIED) {
            hr = __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager_FindPackagesByUserSecurityId(
                pm, NULL, &iterable);
        }
    } else {
        hr = __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager_FindPackagesByUserSecurityId(
            pm, NULL, &iterable);
    }
    if (FAILED(hr) || !iterable) {
        __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager_Release(pm);
        return false;
    }

    __FIIterator_1_Windows__CApplicationModel__CPackage *iter = NULL;
    hr = __FIIterable_1_Windows__CApplicationModel__CPackage_First(iterable, &iter);
    if (FAILED(hr) || !iter) {
        __FIIterable_1_Windows__CApplicationModel__CPackage_Release(iterable);
        __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager_Release(pm);
        return false;
    }

    boolean has_cur = FALSE;
    hr = __FIIterator_1_Windows__CApplicationModel__CPackage_get_HasCurrent(iter, &has_cur);
    while (SUCCEEDED(hr) && has_cur) {
        __x_ABI_CWindows_CApplicationModel_CIPackage *pkg = NULL;
        if (SUCCEEDED(__FIIterator_1_Windows__CApplicationModel__CPackage_get_Current(iter, &pkg)) && pkg) {
            __x_ABI_CWindows_CApplicationModel_CIPackageId *pid = NULL;
            if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackage_get_Id(pkg, &pid)) && pid) {
                bloat_app app;
                memset(&app, 0, sizeof app);

                HSTRING hs = NULL;
                if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackageId_get_Name(pid, &hs)) && hs) {
                    hstring_to_utf8(hs, app.name, sizeof app.name);
                    WindowsDeleteString(hs);
                }
                hs = NULL;
                if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackageId_get_FullName(pid, &hs)) && hs) {
                    hstring_to_utf8(hs, app.full_name, sizeof app.full_name);
                    WindowsDeleteString(hs);
                }

                if (app.name[0] && app.full_name[0]) {
                    bool dup = false;
                    for (size_t i = 0; i < out->count; ++i) {
                        if (bloat_str_eq_ci(out->items[i].full_name, app.full_name)) {
                            dup = true;
                            break;
                        }
                    }

                    if (!dup) {
                        hs = NULL;
                        if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackageId_get_Publisher(pid, &hs)) && hs) {
                            char raw_pub[256] = { 0 };
                            hstring_to_utf8(hs, raw_pub, sizeof raw_pub);
                            WindowsDeleteString(hs);
                            bloat_clean_publisher(raw_pub, app.publisher, sizeof app.publisher);
                        }

                        __x_ABI_CWindows_CApplicationModel_CPackageVersion ver;
                        memset(&ver, 0, sizeof ver);
                        if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackageId_get_Version(pid, &ver))) {
                            snprintf(app.version, sizeof app.version, "%u.%u.%u.%u",
                                     (unsigned)ver.Major, (unsigned)ver.Minor,
                                     (unsigned)ver.Build, (unsigned)ver.Revision);
                        }

                        boolean is_fw = FALSE;
                        (void)__x_ABI_CWindows_CApplicationModel_CIPackage_get_IsFramework(pkg, &is_fw);

                        boolean is_res = FALSE;
                        __x_ABI_CWindows_CApplicationModel_CIPackage2 *pkg2 = NULL;
                        if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackage_QueryInterface(
                                pkg, &k_iid_IPackage2, (void **)&pkg2)) && pkg2) {
                            (void)__x_ABI_CWindows_CApplicationModel_CIPackage2_get_IsResourcePackage(pkg2, &is_res);
                            __x_ABI_CWindows_CApplicationModel_CIPackage2_Release(pkg2);
                        }

                        bool non_rem = false;
                        __x_ABI_CWindows_CApplicationModel_CIPackage4 *pkg4 = NULL;
                        if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackage_QueryInterface(
                                pkg, &k_iid_IPackage4, (void **)&pkg4)) && pkg4) {
                            enum __x_ABI_CWindows_CApplicationModel_CPackageSignatureKind sig =
                                PackageSignatureKind_None;
                            if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackage4_get_SignatureKind(pkg4, &sig))) {
                                non_rem = (sig == PackageSignatureKind_System);
                            }
                            __x_ABI_CWindows_CApplicationModel_CIPackage4_Release(pkg4);
                        }

                        bloat_classify_package(app.name, (is_fw != FALSE) || (is_res != FALSE), non_rem, &app);
                        app.method = BLOAT_METHOD_APPX;

                        /* IPackage8::get_InstalledPath reads the path string directly without
                         * constructing a StorageFolder COM object (fast on Win10 1903+ / Win11). */
                        __x_ABI_CWindows_CApplicationModel_CIPackage8 *pkg8 = NULL;
                        if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackage_QueryInterface(
                                pkg, &k_iid_IPackage8, (void **)&pkg8)) && pkg8) {
                            hs = NULL;
                            if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackage8_get_InstalledPath(pkg8, &hs)) && hs) {
                                hstring_to_utf8(hs, app.install_location, sizeof app.install_location);
                                WindowsDeleteString(hs);
                            }
                            __x_ABI_CWindows_CApplicationModel_CIPackage8_Release(pkg8);
                        } else if (app.in_catalog && app.tier != BLOAT_TIER_PROTECTED) {
                            __x_ABI_CWindows_CStorage_CIStorageFolder *folder = NULL;
                            if (SUCCEEDED(__x_ABI_CWindows_CApplicationModel_CIPackage_get_InstalledLocation(
                                    pkg, &folder)) && folder) {
                                __x_ABI_CWindows_CStorage_CIStorageItem *item = NULL;
                                if (SUCCEEDED(__x_ABI_CWindows_CStorage_CIStorageFolder_QueryInterface(
                                        folder, &k_iid_IStorageItem, (void **)&item)) && item) {
                                    hs = NULL;
                                    if (SUCCEEDED(__x_ABI_CWindows_CStorage_CIStorageItem_get_Path(item, &hs)) && hs) {
                                        hstring_to_utf8(hs, app.install_location, sizeof app.install_location);
                                        WindowsDeleteString(hs);
                                    }
                                    __x_ABI_CWindows_CStorage_CIStorageItem_Release(item);
                                }
                                __x_ABI_CWindows_CStorage_CIStorageFolder_Release(folder);
                            }
                        }

                        bloat_app_list_push(out, &app);
                    }
                }
                __x_ABI_CWindows_CApplicationModel_CIPackageId_Release(pid);
            }
            __x_ABI_CWindows_CApplicationModel_CIPackage_Release(pkg);
        }

        has_cur = FALSE;
        hr = __FIIterator_1_Windows__CApplicationModel__CPackage_MoveNext(iter, &has_cur);
    }

    __FIIterator_1_Windows__CApplicationModel__CPackage_Release(iter);
    __FIIterable_1_Windows__CApplicationModel__CPackage_Release(iterable);
    __x_ABI_CWindows_CManagement_CDeployment_CIPackageManager_Release(pm);
    return true;
}

static bool merge_provisioned_from_registry(bloat_app_list *apps) {
    if (!apps) return false;
    HKEY h = NULL;
    LONG r = RegOpenKeyExW(
        HKEY_LOCAL_MACHINE,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Appx\\AppxAllUserStore\\Applications",
        0, KEY_READ | KEY_WOW64_64KEY, &h);
    if (r == ERROR_FILE_NOT_FOUND) return true;
    if (r != ERROR_SUCCESS) return false;

    for (DWORD idx = 0; ; ++idx) {
        wchar_t wname[260];
        DWORD wlen = (DWORD)(sizeof wname / sizeof wname[0]);
        LONG er = RegEnumKeyExW(h, idx, wname, &wlen, NULL, NULL, NULL, NULL);
        if (er == ERROR_NO_MORE_ITEMS) break;
        if (er != ERROR_SUCCESS) continue;

        char pkg_name[220];
        wide_to_utf8(wname, pkg_name, sizeof pkg_name);
        const char *us = strchr(pkg_name, '_');
        if (!us || us == pkg_name) continue;

        char disp[128];
        size_t dlen = (size_t)(us - pkg_name);
        if (dlen >= sizeof disp) dlen = sizeof disp - 1;
        memcpy(disp, pkg_name, dlen);
        disp[dlen] = '\0';

        for (size_t i = 0; i < apps->count; ++i) {
            if (bloat_str_eq_ci(apps->items[i].name, disp)) {
                apps->items[i].is_provisioned = true;
                snprintf(apps->items[i].provisioned_name, sizeof apps->items[i].provisioned_name,
                         "%s", pkg_name);
            }
        }
    }

    RegCloseKey(h);
    return true;
}

static bool reg_read_sz(HKEY h, const wchar_t *name, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    wchar_t wbuf[512];
    DWORD type = 0;
    DWORD sz = sizeof wbuf - sizeof(wchar_t);
    if (RegQueryValueExW(h, name, NULL, &type, (LPBYTE)wbuf, &sz) != ERROR_SUCCESS) return false;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
    wbuf[sz / sizeof(wchar_t)] = L'\0';
    wide_to_utf8(wbuf, out, cap);
    return out[0] != '\0';
}

static bool has_app_by_id(const bloat_app_list *apps, const char *id) {
    if (!apps || !id) return false;
    for (size_t i = 0; i < apps->count; ++i) {
        if (bloat_str_eq_ci(apps->items[i].name, id) ||
            bloat_str_eq_ci(apps->items[i].full_name, id) ||
            (bloat_str_eq_ci(id, "XP9CXNGPPJ97XX") &&
             bloat_str_eq_ci(apps->items[i].name, "Microsoft.Copilot"))) {
            return true;
        }
    }
    return false;
}

static void push_winget_bloat_entry(bloat_app_list *apps, const char *id,
                                    const char *publisher, const char *version,
                                    const char *install_location) {
    if (!apps || !id || has_app_by_id(apps, id)) return;
    bloat_app app;
    memset(&app, 0, sizeof app);
    snprintf(app.name, sizeof app.name, "%s", id);
    snprintf(app.full_name, sizeof app.full_name, "%s", id);
    snprintf(app.publisher, sizeof app.publisher, "%s",
             (publisher && publisher[0]) ? publisher : "Microsoft Corporation");
    if (version && version[0]) snprintf(app.version, sizeof app.version, "%s", version);
    if (install_location && install_location[0]) {
        snprintf(app.install_location, sizeof app.install_location, "%s", install_location);
    }
    bloat_classify_package(id, false, false, &app);
    app.method = BLOAT_METHOD_WINGET;
    bloat_app_list_push(apps, &app);
}

/* Detect WinGet-removable desktop bloat (Microsoft OneDrive, Store Copilot) directly from
 * Windows ARP Uninstall registry keys instead of spawning `winget.exe list`. */
static void merge_winget_bloat_from_registry(bloat_app_list *apps) {
    if (!apps) return;

    static const struct {
        HKEY root;
        const wchar_t *path;
        REGSAM flags;
    } k_roots[] = {
        { HKEY_CURRENT_USER,  L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_READ },
        { HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_READ | KEY_WOW64_64KEY },
        { HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_READ | KEY_WOW64_32KEY },
    };

    bool have_onedrive = has_app_by_id(apps, "Microsoft.OneDrive");
    bool have_copilot = has_app_by_id(apps, "XP9CXNGPPJ97XX");

    for (size_t ri = 0; ri < sizeof k_roots / sizeof k_roots[0] && !(have_onedrive && have_copilot); ++ri) {
        HKEY parent = NULL;
        if (RegOpenKeyExW(k_roots[ri].root, k_roots[ri].path, 0, k_roots[ri].flags, &parent) != ERROR_SUCCESS) {
            continue;
        }

        for (DWORD idx = 0; !(have_onedrive && have_copilot); ++idx) {
            wchar_t wsub[260];
            DWORD wlen = (DWORD)(sizeof wsub / sizeof wsub[0]);
            LONG er = RegEnumKeyExW(parent, idx, wsub, &wlen, NULL, NULL, NULL, NULL);
            if (er == ERROR_NO_MORE_ITEMS) break;
            if (er != ERROR_SUCCESS) continue;

            HKEY child = NULL;
            if (RegOpenKeyExW(parent, wsub, 0, k_roots[ri].flags, &child) != ERROR_SUCCESS) continue;

            DWORD sys_comp = 0, type = 0, sz = sizeof sys_comp;
            if (RegQueryValueExW(child, L"SystemComponent", NULL, &type, (LPBYTE)&sys_comp, &sz) == ERROR_SUCCESS &&
                type == REG_DWORD && sys_comp == 1) {
                RegCloseKey(child);
                continue;
            }

            char sub_u8[260];
            wide_to_utf8(wsub, sub_u8, sizeof sub_u8);
            char disp[256] = { 0 };
            reg_read_sz(child, L"DisplayName", disp, sizeof disp);

            bool match_od = !have_onedrive &&
                (bloat_str_eq_ci(sub_u8, "OneDriveSetup.exe") ||
                 bloat_str_eq_ci(disp, "Microsoft OneDrive"));
            bool match_cp = !have_copilot &&
                (bloat_str_eq_ci(sub_u8, "XP9CXNGPPJ97XX") ||
                 bloat_str_eq_ci(disp, "Microsoft Copilot"));

            if (match_od || match_cp) {
                char uninst[512] = { 0 };
                bool has_uninst = reg_read_sz(child, L"UninstallString", uninst, sizeof uninst) ||
                                  reg_read_sz(child, L"QuietUninstallString", uninst, sizeof uninst);
                if (has_uninst) {
                    char pub[128] = { 0 }, ver[48] = { 0 }, loc[320] = { 0 };
                    reg_read_sz(child, L"Publisher", pub, sizeof pub);
                    reg_read_sz(child, L"DisplayVersion", ver, sizeof ver);
                    reg_read_sz(child, L"InstallLocation", loc, sizeof loc);
                    if (match_od) {
                        push_winget_bloat_entry(apps, "Microsoft.OneDrive", pub, ver, loc);
                        have_onedrive = true;
                    } else if (match_cp) {
                        push_winget_bloat_entry(apps, "XP9CXNGPPJ97XX", pub, ver, loc);
                        have_copilot = true;
                    }
                }
            }

            RegCloseKey(child);
        }

        RegCloseKey(parent);
    }
}

/* ---------------- Worker Threads ---------------- */

static DWORD WINAPI scan_worker_thread(LPVOID param) {
    bloat_service *s = param;
    HRESULT hr_ro = RoInitialize(RO_INIT_MULTITHREADED);
    bool did_roinit = SUCCEEDED(hr_ro);

    for (;;) {
        WaitForSingleObject(s->ev_scan, INFINITE);

        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                unlock_svc(s);
                if (did_roinit) RoUninitialize();
                return 0;
            }
            bool do_apps = s->apps_requested;
            bool is_admin = s->is_admin;
            if (!do_apps) {
                unlock_svc(s);
                break;
            }
            s->apps_requested = false;
            s->apps_busy = true;
            s->apps_error[0] = '\0';
            unlock_svc(s);

            bloat_app_list next_apps;
            bloat_app_list_init(&next_apps);
            bool parsed = false;
            DWORD code = 0;

            /* Fast native path: WinRT PackageManager + Registry (no PowerShell / WinGet spawn). */
            if (did_roinit || hr_ro == RPC_E_CHANGED_MODE) {
                parsed = scan_appx_via_winrt(is_admin, &next_apps);
            }

            if (parsed) {
                if (is_admin && !merge_provisioned_from_registry(&next_apps)) {
                    char *prov_json = NULL;
                    if (run_ps_command(
                            s,
                            "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
                            "@(Get-AppxProvisionedPackage -Online | Select-Object DisplayName,PackageName) | ConvertTo-Json -Compress",
                            false, false, &prov_json, NULL, NULL) && prov_json) {
                        bloat_merge_provisioned_json(prov_json, &next_apps);
                    }
                    free(prov_json);
                }
                merge_winget_bloat_from_registry(&next_apps);
            } else {
                /* Fallback: PowerShell Get-AppxPackage + DISM + WinGet CLI */
                char *json = NULL;
                const char *appx_cmd = is_admin
                    ? "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
                      "@(Get-AppxPackage -AllUsers | Select-Object Name,PackageFullName,Publisher,Version,InstallLocation,IsFramework,IsResourcePackage,NonRemovable) | ConvertTo-Json -Compress"
                    : "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
                      "@(Get-AppxPackage | Select-Object Name,PackageFullName,Publisher,Version,InstallLocation,IsFramework,IsResourcePackage,NonRemovable) | ConvertTo-Json -Compress";
                bool ok = run_ps_command(s, appx_cmd, false, false, &json, &code, NULL);
                parsed = ok && json && bloat_parse_appx_json(json, &next_apps);
                free(json);

                if (parsed && is_admin) {
                    char *prov_json = NULL;
                    if (run_ps_command(
                            s,
                            "[Console]::OutputEncoding=[System.Text.Encoding]::UTF8; "
                            "@(Get-AppxProvisionedPackage -Online | Select-Object DisplayName,PackageName) | ConvertTo-Json -Compress",
                            false, false, &prov_json, NULL, NULL) && prov_json) {
                        bloat_merge_provisioned_json(prov_json, &next_apps);
                    }
                    free(prov_json);
                }

                if (parsed) {
                    char *wg_out = NULL;
                    if (run_cmdline(s, "winget.exe list --accept-source-agreements --disable-interactivity",
                                    false, false, &wg_out, NULL, NULL) && wg_out) {
                        bloat_merge_winget_list(wg_out, &next_apps);
                    }
                    free(wg_out);
                }
            }

            lock_svc(s);
            if (parsed) {
                bloat_app_list_free(&s->apps);
                s->apps = next_apps;
                s->apps_loaded = true;
                s->apps_generation++;
                app_log_info("Bloat: scanned %zu packages", s->apps.count);
            } else {
                bloat_app_list_free(&next_apps);
                snprintf(s->apps_error, sizeof s->apps_error,
                         "Could not enumerate Windows apps (error %lu).", (unsigned long)code);
            }
            s->apps_busy = false;
            unlock_svc(s);
        }
    }
}

static DWORD WINAPI queue_worker_thread(LPVOID param) {
    bloat_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_queue, INFINITE);

        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                s->queue_running = false;
                unlock_svc(s);
                return 0;
            }
            int next_idx = -1;
            for (size_t i = 0; i < s->job_count; ++i) {
                if (s->jobs[i].status == BLOAT_JOB_QUEUED) {
                    next_idx = (int)i;
                    break;
                }
            }
            if (next_idx < 0) {
                s->queue_running = false;
                unlock_svc(s);
                break;
            }
            s->queue_running = true;
            s->cancel_current_job = false;
            s->jobs[next_idx].status = BLOAT_JOB_RUNNING;
            s->jobs[next_idx].error[0] = '\0';
            s->jobs[next_idx].exit_code = 0;
            s->queue_generation++;
            bloat_job job = s->jobs[next_idx];
            bool is_admin = s->is_admin;
            unlock_svc(s);

            bool ok = false;
            bool cancelled = false;
            DWORD code = 0;
            char err[200] = { 0 };
            char cmd[1280];

            if (job.kind == BLOAT_JOB_CREATE_RESTORE_POINT) {
                output_printf(s, "\x1b[36m==> Creating Windows System Restore Point…\x1b[0m\n");
                int rp_code = -1;
                ok = winkit_create_restore_point("WinKit Remove Bloat",
                                                 bloat_rp_output_cb, bloat_rp_cancel_cb, s,
                                                 &cancelled, &rp_code, err, sizeof err);
                code = (DWORD)rp_code;
            } else if (job.kind == BLOAT_JOB_REMOVE_APP) {
                if (!bloat_is_safe_identifier(job.target_id)) {
                    snprintf(err, sizeof err, "Rejected unsafe package identifier.");
                } else if (job.method == BLOAT_METHOD_WINGET) {
                    output_printf(s, "\x1b[36m==> Uninstalling via WinGet: %s (%s)\x1b[0m\n",
                                  job.name, job.target_id);
                    snprintf(cmd, sizeof cmd,
                             "winget.exe uninstall --accept-source-agreements --disable-interactivity --id \"%s\"",
                             job.target_id);
                    char *wg_out = NULL;
                    ok = run_cmdline(s, cmd, true, true, &wg_out, &code, &cancelled);
                    if (!ok && !cancelled) {
                        /* Win11Debloat check: APPINSTALLER_CLI_ERROR_ADMIN_CONTEXT_ACTION_PROHIBITED (0x8A15007D) */
                        if (code == 0x8A15007Du ||
                            (wg_out && bloat_str_contains_ci(wg_out, "user scope cannot be uninstalled"))) {
                            snprintf(err, sizeof err,
                                     "User-scope package cannot be removed while elevated; run WinKit without Admin to uninstall it.");
                        } else {
                            snprintf(err, sizeof err, "WinGet uninstall exited with code 0x%08lX.", (unsigned long)code);
                        }
                    }
                    free(wg_out);
                } else {
                    output_printf(s, "\x1b[36m==> Removing app: %s (%s)\x1b[0m\n", job.name, job.target_id);
                    /* Win11Debloat technique: AllUsers scope when elevated + verify absence on Win10 0x80070002 */
                    const char *scope = (job.deprovision && is_admin) ? "-AllUsers " : "";
                    snprintf(cmd, sizeof cmd,
                             "try { Remove-AppxPackage %s-Package '%s' -ErrorAction Stop } "
                             "catch { "
                             "if ($_.Exception.HResult -eq -2147024894 -or $_.ToString() -match '0x80070002') { "
                             "$rem = @(Get-AppxPackage %s| Where-Object { $_.PackageFullName -eq '%s' }); "
                             "if ($rem.Count -eq 0) { Write-Output 'Removed (verified after Win10 0x80070002)'; exit 0 } "
                             "} throw }",
                             scope, job.target_id, scope, job.target_id);
                    ok = run_ps_command(s, cmd, true, true, NULL, &code, &cancelled);
                    if (ok && job.deprovision && job.extra_id[0] && is_admin &&
                        bloat_is_safe_identifier(job.extra_id)) {
                        output_printf(s, "Deprovisioning %s for all new users…\n", job.extra_id);
                        snprintf(cmd, sizeof cmd,
                                 "Remove-AppxProvisionedPackage -Online -AllUsers -PackageName '%s' -ErrorAction Stop | Out-Null",
                                 job.extra_id);
                        if (!run_ps_command(s, cmd, true, true, NULL, &code, &cancelled)) {
                            output_printf(s, "\x1b[33mWarning: removed installed package, but deprovisioning failed.\x1b[0m\n");
                        }
                    }
                    if (!ok && !cancelled) {
                        snprintf(err, sizeof err, "Remove-AppxPackage exited with code %lu.", (unsigned long)code);
                    }
                }
            }

            if (ok) {
                output_printf(s, "\x1b[32mCompleted: %s.\x1b[0m\n\n", job.name);
            } else if (!cancelled) {
                output_printf(s, "\x1b[31mFailed: %s — %s\x1b[0m\n\n", job.name, err);
            }

            bool trigger_scan = false;

            lock_svc(s);
            for (size_t i = 0; i < s->job_count; ++i) {
                if (s->jobs[i].job_id == job.job_id) {
                    s->jobs[i].exit_code = (int)code;
                    if (cancelled) {
                        s->jobs[i].status = BLOAT_JOB_CANCELLED;
                        snprintf(s->jobs[i].error, sizeof s->jobs[i].error, "Cancelled");
                    } else if (ok) {
                        s->jobs[i].status = BLOAT_JOB_SUCCEEDED;
                    } else {
                        s->jobs[i].status = BLOAT_JOB_FAILED;
                        snprintf(s->jobs[i].error, sizeof s->jobs[i].error, "%s",
                                 err[0] ? err : "Operation failed");
                    }
                    event_push_locked(s, &s->jobs[i]);
                    s->queue_generation++;
                    break;
                }
            }
            if (ok && job.kind == BLOAT_JOB_REMOVE_APP) {
                s->apps_requested = true;
                trigger_scan = true;
            }
            unlock_svc(s);

            if (trigger_scan) SetEvent(s->ev_scan);
        }
    }
}

/* ---------------- Public API ---------------- */

bloat_service *bloat_service_create(void) {
    bloat_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;

    InitializeCriticalSection(&s->mu);
    s->is_admin = app_is_process_elevated();
    s->next_job_id = 1;
    bloat_app_list_init(&s->apps);

    s->ev_scan = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_queue = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_scan || !s->ev_queue) {
        if (s->ev_scan) CloseHandle(s->ev_scan);
        if (s->ev_queue) CloseHandle(s->ev_queue);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_scan = CreateThread(NULL, 0, scan_worker_thread, s, 0, NULL);
    s->th_queue = CreateThread(NULL, 0, queue_worker_thread, s, 0, NULL);
    if (!s->th_scan || !s->th_queue) {
        bloat_service_destroy(s);
        return NULL;
    }
    return s;
}

void bloat_service_destroy(bloat_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->shutdown = true;
    svc->cancel_current_job = true;
    HANDLE p1 = svc->active_scan_proc;
    HANDLE p2 = svc->active_job_proc;
    unlock_svc(svc);

    if (p1) TerminateProcess(p1, 1);
    if (p2) TerminateProcess(p2, 1);
    if (svc->ev_scan) SetEvent(svc->ev_scan);
    if (svc->ev_queue) SetEvent(svc->ev_queue);
    if (svc->th_scan) {
        WaitForSingleObject(svc->th_scan, 5000);
        CloseHandle(svc->th_scan);
    }
    if (svc->th_queue) {
        WaitForSingleObject(svc->th_queue, 5000);
        CloseHandle(svc->th_queue);
    }
    if (svc->ev_scan) CloseHandle(svc->ev_scan);
    if (svc->ev_queue) CloseHandle(svc->ev_queue);
    bloat_app_list_free(&svc->apps);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void bloat_service_request_apps_scan(bloat_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->apps_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_scan);
}

static bool enqueue_job_common(bloat_service *svc, bloat_job_kind kind,
                               bloat_removal_method method,
                               const char *target_id, const char *extra_id,
                               const char *name, bool deprovision,
                               uint64_t *job_id_out) {
    if (!svc) return false;
    lock_svc(svc);
    if (svc->job_count >= BLOAT_MAX_JOBS) {
        unlock_svc(svc);
        return false;
    }
    if (target_id && target_id[0]) {
        for (size_t i = 0; i < svc->job_count; ++i) {
            if ((svc->jobs[i].status == BLOAT_JOB_QUEUED || svc->jobs[i].status == BLOAT_JOB_RUNNING) &&
                svc->jobs[i].kind == kind &&
                bloat_str_eq_ci(svc->jobs[i].target_id, target_id)) {
                unlock_svc(svc);
                return false;
            }
        }
    }
    bloat_job *j = &svc->jobs[svc->job_count++];
    memset(j, 0, sizeof *j);
    j->job_id = svc->next_job_id++;
    j->kind = kind;
    j->status = BLOAT_JOB_QUEUED;
    j->method = method;
    if (target_id) snprintf(j->target_id, sizeof j->target_id, "%s", target_id);
    if (extra_id) snprintf(j->extra_id, sizeof j->extra_id, "%s", extra_id);
    snprintf(j->name, sizeof j->name, "%s", (name && name[0]) ? name : "Task");
    j->deprovision = deprovision;
    svc->queue_generation++;
    if (job_id_out) *job_id_out = j->job_id;
    unlock_svc(svc);

    SetEvent(svc->ev_queue);
    return true;
}

bool bloat_service_enqueue_remove_app(bloat_service *svc, const bloat_app *app,
                                      bool deprovision, uint64_t *job_id_out) {
    if (!svc || !app || app->tier == BLOAT_TIER_PROTECTED || app->non_removable) return false;
    return enqueue_job_common(svc, BLOAT_JOB_REMOVE_APP, app->method, app->full_name,
                              app->is_provisioned ? app->provisioned_name : "",
                              app->display_name[0] ? app->display_name : app->name,
                              deprovision, job_id_out);
}

bool bloat_service_enqueue_restore_point(bloat_service *svc, uint64_t *job_id_out) {
    return enqueue_job_common(svc, BLOAT_JOB_CREATE_RESTORE_POINT, BLOAT_METHOD_APPX,
                              "restore-point", "", "Create System Restore Point",
                              false, job_id_out);
}

bool bloat_service_cancel_current(bloat_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    svc->cancel_current_job = true;
    HANDLE p = svc->active_job_proc;
    unlock_svc(svc);
    if (p) TerminateProcess(p, 1);
    return true;
}

void bloat_service_cancel_all(bloat_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->cancel_current_job = true;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == BLOAT_JOB_QUEUED) {
            svc->jobs[i].status = BLOAT_JOB_CANCELLED;
            snprintf(svc->jobs[i].error, sizeof svc->jobs[i].error, "Cancelled");
        }
    }
    svc->queue_generation++;
    HANDLE p = svc->active_job_proc;
    unlock_svc(svc);
    if (p) TerminateProcess(p, 1);
}

bool bloat_service_remove_job(bloat_service *svc, uint64_t job_id) {
    if (!svc) return false;
    lock_svc(svc);
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].job_id == job_id && svc->jobs[i].status == BLOAT_JOB_QUEUED) {
            memmove(&svc->jobs[i], &svc->jobs[i + 1], (svc->job_count - i - 1) * sizeof(bloat_job));
            svc->job_count--;
            svc->queue_generation++;
            unlock_svc(svc);
            return true;
        }
    }
    unlock_svc(svc);
    return false;
}

bool bloat_service_retry_job(bloat_service *svc, uint64_t job_id) {
    if (!svc) return false;
    lock_svc(svc);
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].job_id == job_id &&
            (svc->jobs[i].status == BLOAT_JOB_FAILED || svc->jobs[i].status == BLOAT_JOB_CANCELLED)) {
            svc->jobs[i].status = BLOAT_JOB_QUEUED;
            svc->jobs[i].error[0] = '\0';
            svc->queue_generation++;
            unlock_svc(svc);
            SetEvent(svc->ev_queue);
            return true;
        }
    }
    unlock_svc(svc);
    return false;
}

void bloat_service_clear_finished(bloat_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    size_t write = 0;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == BLOAT_JOB_QUEUED || svc->jobs[i].status == BLOAT_JOB_RUNNING) {
            if (write != i) svc->jobs[write] = svc->jobs[i];
            write++;
        }
    }
    svc->job_count = write;
    svc->queue_generation++;
    unlock_svc(svc);
}

void bloat_service_get_status(bloat_service *svc, bloat_service_status *out) {
    if (!svc || !out) return;
    memset(out, 0, sizeof *out);
    lock_svc(svc);
    out->is_admin = svc->is_admin;
    out->apps_busy = svc->apps_busy || svc->apps_requested;
    out->apps_loaded = svc->apps_loaded;
    snprintf(out->apps_error, sizeof out->apps_error, "%s", svc->apps_error);
    out->apps_generation = svc->apps_generation;
    out->app_count = svc->apps.count;
    for (size_t i = 0; i < svc->apps.count; ++i) {
        const bloat_app *a = &svc->apps.items[i];
        if (a->tier == BLOAT_TIER_RECOMMENDED) out->recommended_count++;
        if (a->presets & BLOAT_PRESET_DEFAULT) out->default_preset_count++;
        if (a->presets & BLOAT_PRESET_OEM) out->oem_preset_count++;
        if (a->presets & BLOAT_PRESET_XBOX) out->xbox_preset_count++;
        if (a->is_provisioned) out->provisioned_count++;
    }

    out->queue_running = svc->queue_running;
    out->queue_generation = svc->queue_generation;
    out->job_count = svc->job_count;
    for (size_t i = 0; i < svc->job_count; ++i) {
        if (svc->jobs[i].status == BLOAT_JOB_QUEUED) out->queued_count++;
        else if (svc->jobs[i].status == BLOAT_JOB_SUCCEEDED) out->succeeded_count++;
        else if (svc->jobs[i].status == BLOAT_JOB_FAILED) out->failed_count++;
    }
    out->has_pending_output = svc->output_len > 0;
    unlock_svc(svc);
}

bool bloat_service_is_busy(bloat_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    bool busy = svc->apps_busy || svc->apps_requested ||
                svc->queue_running || svc->output_len > 0 || svc->event_count > 0;
    unlock_svc(svc);
    return busy;
}

bool bloat_service_copy_apps(bloat_service *svc, bloat_app_list *dst) {
    if (!svc || !dst) return false;
    lock_svc(svc);
    bool ok = bloat_app_list_copy(dst, &svc->apps);
    unlock_svc(svc);
    return ok;
}

size_t bloat_service_copy_jobs(bloat_service *svc, bloat_job *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->job_count < cap ? svc->job_count : cap;
    memcpy(out, svc->jobs, n * sizeof(bloat_job));
    unlock_svc(svc);
    return n;
}

size_t bloat_service_drain_output(bloat_service *svc, char *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->output_len < cap ? svc->output_len : cap;
    if (n > 0) {
        size_t first = BLOAT_OUTPUT_RING_CAP - svc->output_head;
        if (first > n) first = n;
        memcpy(out, svc->output_buf + svc->output_head, first);
        if (n > first) memcpy(out + first, svc->output_buf, n - first);
        svc->output_head = (svc->output_head + n) % BLOAT_OUTPUT_RING_CAP;
        svc->output_len -= n;
    }
    unlock_svc(svc);
    return n;
}

bool bloat_service_pop_event(bloat_service *svc, bloat_job *out) {
    if (!svc || !out) return false;
    lock_svc(svc);
    if (svc->event_count == 0) {
        unlock_svc(svc);
        return false;
    }
    *out = svc->events[svc->event_head];
    svc->event_head = (svc->event_head + 1) % BLOAT_EVENT_CAP;
    svc->event_count--;
    unlock_svc(svc);
    return true;
}
