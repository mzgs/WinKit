#define COBJMACROS
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <initguid.h>
#include <cfgmgr32.h>
#include <devpkey.h>
#include <setupapi.h>
#include <shellapi.h>
#include <oleauto.h>
#include <wuapi.h>
#include <wuerror.h>

#include "drivers_service.h"
#include "app_log.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    DRV_OUTPUT_RING_CAP = 128 * 1024,
    DRV_JOB_EVENT_CAP = 64,
    DRV_CAPTURE_MAX_BYTES = 4 * 1024 * 1024,
};

struct drivers_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;

    HANDLE ev_local;
    HANDLE ev_wua;
    HANDLE ev_queue;
    HANDLE th_local;
    HANDLE th_wua;
    HANDLE th_queue;

    /* Local inventory + Driver Store */
    bool local_requested;
    bool local_busy;
    bool local_loaded;
    char local_error[160];
    uint64_t local_generation;
    driver_device_list devices;
    driver_store_list store;
    driver_system_info sys_info;
    HANDLE active_local_proc;

    /* Windows Update Agent (WUA) driver updates */
    bool wua_requested;
    bool wua_busy;
    bool wua_loaded;
    wua_scan_status wua_status;
    char wua_error[200];
    uint64_t wua_generation;
    driver_update_list updates;

    /* Action queue */
    driver_job jobs[DRIVER_MAX_JOBS];
    size_t job_count;
    uint64_t next_job_id;
    uint64_t queue_generation;
    bool queue_running;
    bool cancel_current_job;
    bool reboot_required;
    HANDLE active_job_proc;

    /* Completion events for UI toasts */
    driver_job events[DRV_JOB_EVENT_CAP];
    size_t event_head;
    size_t event_count;

    /* Streaming output ring buffer */
    char output_buf[DRV_OUTPUT_RING_CAP];
    size_t output_head;
    size_t output_len;
};

static void lock_svc(drivers_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(drivers_service *s) { LeaveCriticalSection(&s->mu); }

static void output_push_locked(drivers_service *s, const char *data, size_t len) {
    if (!data || len == 0) return;
    if (len >= DRV_OUTPUT_RING_CAP) {
        data += (len - DRV_OUTPUT_RING_CAP);
        len = DRV_OUTPUT_RING_CAP;
        s->output_head = 0;
        s->output_len = 0;
    }
    if (s->output_len + len > DRV_OUTPUT_RING_CAP) {
        size_t drop = (s->output_len + len) - DRV_OUTPUT_RING_CAP;
        s->output_head = (s->output_head + drop) % DRV_OUTPUT_RING_CAP;
        s->output_len -= drop;
    }
    size_t write_pos = (s->output_head + s->output_len) % DRV_OUTPUT_RING_CAP;
    size_t first = DRV_OUTPUT_RING_CAP - write_pos;
    if (first > len) first = len;
    memcpy(s->output_buf + write_pos, data, first);
    if (len > first) {
        memcpy(s->output_buf, data + first, len - first);
    }
    s->output_len += len;
}

static void output_push(drivers_service *s, const char *data, size_t len) {
    lock_svc(s);
    output_push_locked(s, data, len);
    unlock_svc(s);
}

static void output_printf(drivers_service *s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = (size_t)n;
    if (len >= sizeof buf) len = sizeof buf - 1;
    output_push(s, buf, len);
}

static void event_push_locked(drivers_service *s, const driver_job *job) {
    if (s->event_count >= DRV_JOB_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % DRV_JOB_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % DRV_JOB_EVENT_CAP;
    s->events[idx] = *job;
    s->event_count++;
}

/* ---------------- UTF-16 / UTF-8 helpers ---------------- */

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) {
        out[0] = '\0';
    } else {
        out[cap - 1] = '\0';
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

static void bstr_to_utf8(BSTR b, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!b) return;
    wide_to_utf8(b, out, cap);
}

static uint64_t decimal_to_u64(const DECIMAL *d) {
    if (!d) return 0;
    if (d->sign & DECIMAL_NEG) return 0;
    uint64_t v = ((uint64_t)d->Mid32 << 32) | (uint64_t)d->Lo32;
    for (BYTE sc = 0; sc < d->scale; ++sc) {
        v /= 10ULL;
    }
    return v;
}

static void format_hresult(HRESULT hr, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (hr == WU_E_DS_SERVICEEXPIRED || hr == WU_E_NO_SERVICE || hr == HRESULT_FROM_WIN32(ERROR_SERVICE_DISABLED)) {
        snprintf(out, cap, "Windows Update service is disabled or unavailable (0x%08lX)", (unsigned long)hr);
        return;
    }
    if (hr == E_ACCESSDENIED || hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)) {
        snprintf(out, cap, "Administrator privileges required (0x%08lX)", (unsigned long)hr);
        return;
    }
    if (hr == WU_E_PT_HTTP_STATUS_NOT_FOUND || hr == WU_E_PT_WINHTTP_NAME_NOT_RESOLVED ||
        hr == (HRESULT)0x8024402FL /* WU_E_PT_ECP_SUCCEEDED_WITH_ERRORS / network failure */ ||
        hr == (HRESULT)0x80072EE7L || hr == (HRESULT)0x80072EFDL || hr == (HRESULT)0x80072EE2L) {
        snprintf(out, cap, "Could not reach Windows Update servers (0x%08lX)", (unsigned long)hr);
        return;
    }

    wchar_t wmsg[256] = { 0 };
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, (DWORD)hr, 0, wmsg, (DWORD)(sizeof wmsg / sizeof wmsg[0]) - 1, NULL);
    if (n > 0) {
        while (n > 0 && (wmsg[n - 1] == L'\r' || wmsg[n - 1] == L'\n' || wmsg[n - 1] == L' ')) {
            wmsg[--n] = L'\0';
        }
        char utf8[220];
        wide_to_utf8(wmsg, utf8, sizeof utf8);
        snprintf(out, cap, "%s (0x%08lX)", utf8, (unsigned long)hr);
    } else {
        snprintf(out, cap, "Windows Update error 0x%08lX", (unsigned long)hr);
    }
}

/* ---------------- Privilege & elevation helpers ---------------- */

bool drivers_is_process_elevated(void) {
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

bool drivers_relaunch_as_admin(const char *settings_path, bool software_renderer,
                               bool *user_cancelled_out) {
    if (user_cancelled_out) *user_cancelled_out = false;

    wchar_t exe_path[MAX_PATH] = { 0 };
    DWORD exe_len = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    if (exe_len == 0 || exe_len >= MAX_PATH) return false;

    char params_utf8[1024];
    int pos = snprintf(params_utf8, sizeof params_utf8, "--page drivers");
    if (software_renderer && pos > 0 && (size_t)pos < sizeof params_utf8) {
        pos += snprintf(params_utf8 + pos, sizeof params_utf8 - (size_t)pos, " --software");
    }
    if (settings_path && settings_path[0] && pos > 0 && (size_t)pos < sizeof params_utf8) {
        snprintf(params_utf8 + pos, sizeof params_utf8 - (size_t)pos, " --settings \"%s\"", settings_path);
    }

    wchar_t *wparams = utf8_to_wide_alloc(params_utf8);
    if (!wparams) return false;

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

/* ---------------- Process execution helper ---------------- */

typedef bool (*drv_cancel_fn)(void *user);
typedef void (*drv_chunk_fn)(const char *data, size_t len, void *user);

typedef struct {
    bool started;
    bool cancelled;
    DWORD exit_code;
    DWORD win32_err;
} drv_proc_result;

static drv_proc_result run_hidden_process(drivers_service *s, const wchar_t *cmdline_in,
                                          HANDLE *active_proc_slot,
                                          drv_cancel_fn should_cancel,
                                          drv_chunk_fn on_chunk, void *user) {
    drv_proc_result res;
    memset(&res, 0, sizeof res);
    if (!cmdline_in || !cmdline_in[0]) {
        res.win32_err = ERROR_INVALID_PARAMETER;
        return res;
    }

    size_t wlen = wcslen(cmdline_in) + 1;
    wchar_t *wcmd = malloc(wlen * sizeof(wchar_t));
    if (!wcmd) {
        res.win32_err = ERROR_OUTOFMEMORY;
        return res;
    }
    memcpy(wcmd, cmdline_in, wlen * sizeof(wchar_t));

    SECURITY_ATTRIBUTES sa = {
        .nLength = sizeof sa,
        .lpSecurityDescriptor = NULL,
        .bInheritHandle = TRUE,
    };
    HANDLE read_pipe = NULL;
    HANDLE write_pipe = NULL;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        res.win32_err = GetLastError();
        free(wcmd);
        return res;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);

    BOOL ok = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                             NULL, NULL, &si, &pi);
    DWORD err = ok ? 0 : GetLastError();
    CloseHandle(write_pipe);
    free(wcmd);

    if (!ok) {
        CloseHandle(read_pipe);
        res.win32_err = err;
        return res;
    }

    res.started = true;
    lock_svc(s);
    if (active_proc_slot) *active_proc_slot = pi.hProcess;
    unlock_svc(s);

    char chunk[4096];
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(read_pipe, NULL, 0, NULL, &avail, NULL)) {
            break;
        }
        if (avail > 0) {
            DWORD to_read = avail < sizeof chunk ? avail : (DWORD)sizeof chunk;
            DWORD got = 0;
            if (!ReadFile(read_pipe, chunk, to_read, &got, NULL) || got == 0) {
                break;
            }
            if (on_chunk) on_chunk(chunk, got, user);
            continue;
        }
        if (should_cancel && should_cancel(user)) {
            TerminateProcess(pi.hProcess, 1);
            res.cancelled = true;
            break;
        }
        DWORD wait = WaitForSingleObject(pi.hProcess, 35);
        if (wait == WAIT_OBJECT_0) {
            for (;;) {
                DWORD left = 0;
                if (!PeekNamedPipe(read_pipe, NULL, 0, NULL, &left, NULL) || left == 0) break;
                DWORD to_read = left < sizeof chunk ? left : (DWORD)sizeof chunk;
                DWORD got = 0;
                if (!ReadFile(read_pipe, chunk, to_read, &got, NULL) || got == 0) break;
                if (on_chunk) on_chunk(chunk, got, user);
            }
            break;
        }
    }

    WaitForSingleObject(pi.hProcess, 3000);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    res.exit_code = exit_code;

    lock_svc(s);
    if (active_proc_slot && *active_proc_slot == pi.hProcess) {
        *active_proc_slot = NULL;
    }
    unlock_svc(s);

    CloseHandle(read_pipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return res;
}

typedef struct {
    drivers_service *svc;
    char *buf;
    size_t len;
    size_t cap;
    bool stream_to_output;
    bool is_job;
} capture_ctx;

static bool capture_should_cancel(void *user) {
    capture_ctx *c = user;
    lock_svc(c->svc);
    bool stop = c->svc->shutdown || (c->is_job && c->svc->cancel_current_job);
    unlock_svc(c->svc);
    return stop;
}

static void capture_on_chunk(const char *data, size_t len, void *user) {
    capture_ctx *c = user;
    if (c->stream_to_output) {
        output_push(c->svc, data, len);
    }
    if (c->buf && c->len < DRV_CAPTURE_MAX_BYTES) {
        size_t avail = DRV_CAPTURE_MAX_BYTES - c->len;
        size_t take = len < avail ? len : avail;
        if (c->len + take + 1 > c->cap) {
            size_t next = c->cap ? c->cap * 2 : 16384;
            while (next < c->len + take + 1) next *= 2;
            char *grown = realloc(c->buf, next);
            if (!grown) return;
            c->buf = grown;
            c->cap = next;
        }
        memcpy(c->buf + c->len, data, take);
        c->len += take;
        c->buf[c->len] = '\0';
    }
}

/* Convert OEM/ANSI console output from pnputil to UTF-8 for clean parsing & display. */
static char *oem_to_utf8_alloc(const char *oem_str, size_t len) {
    if (!oem_str || len == 0) return NULL;
    UINT cp = GetOEMCP();
    int wlen = MultiByteToWideChar(cp, 0, oem_str, (int)len, NULL, 0);
    if (wlen <= 0) return NULL;
    wchar_t *wbuf = malloc(((size_t)wlen + 1) * sizeof(wchar_t));
    if (!wbuf) return NULL;
    MultiByteToWideChar(cp, 0, oem_str, (int)len, wbuf, wlen);
    wbuf[wlen] = L'\0';

    int ulen = WideCharToMultiByte(CP_UTF8, 0, wbuf, wlen, NULL, 0, NULL, NULL);
    if (ulen <= 0) {
        free(wbuf);
        return NULL;
    }
    char *ubuf = malloc((size_t)ulen + 1);
    if (!ubuf) {
        free(wbuf);
        return NULL;
    }
    WideCharToMultiByte(CP_UTF8, 0, wbuf, wlen, ubuf, ulen, NULL, NULL);
    ubuf[ulen] = '\0';
    free(wbuf);
    return ubuf;
}

/* ---------------- Local Hardware Detection (SetupAPI / CfgMgr32) ---------------- */

static bool read_dev_string_prop(HDEVINFO hinfo, SP_DEVINFO_DATA *dev_data,
                                 const DEVPROPKEY *key, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    DEVPROPTYPE prop_type = 0;
    BYTE buf[1024];
    DWORD req = 0;
    if (!SetupDiGetDevicePropertyW(hinfo, dev_data, key, &prop_type,
                                   buf, sizeof buf - sizeof(wchar_t), &req, 0)) {
        return false;
    }
    if (prop_type != DEVPROP_TYPE_STRING) return false;
    buf[req] = 0;
    buf[req + 1] = 0;
    wide_to_utf8((const wchar_t *)buf, out, cap);
    return out[0] != '\0';
}

static bool read_dev_filetime_prop(HDEVINFO hinfo, SP_DEVINFO_DATA *dev_data,
                                   const DEVPROPKEY *key, char *date_out, size_t date_cap,
                                   uint32_t *ymd_out) {
    if (date_out && date_cap > 0) date_out[0] = '\0';
    if (ymd_out) *ymd_out = 0;
    DEVPROPTYPE prop_type = 0;
    FILETIME ft;
    DWORD req = 0;
    if (!SetupDiGetDevicePropertyW(hinfo, dev_data, key, &prop_type,
                                   (BYTE *)&ft, sizeof ft, &req, 0)) {
        return false;
    }
    if (prop_type != DEVPROP_TYPE_FILETIME) return false;
    SYSTEMTIME st;
    if (!FileTimeToSystemTime(&ft, &st) || st.wYear < 1980 || st.wYear > 2100) return false;
    if (date_out && date_cap > 0) {
        snprintf(date_out, date_cap, "%04u-%02u-%02u",
                 (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay);
    }
    if (ymd_out) {
        *ymd_out = (uint32_t)st.wYear * 10000u + (uint32_t)st.wMonth * 100u + (uint32_t)st.wDay;
    }
    return true;
}

static void append_hwid_line(char *dst, size_t dst_cap, const char *line) {
    if (!dst || !line || !line[0]) return;
    size_t cur = strlen(dst);
    size_t add = strlen(line);
    if (cur > 0) {
        if (cur + 1 + add + 1 >= dst_cap) return;
        dst[cur++] = '\n';
    } else if (add + 1 >= dst_cap) {
        return;
    }
    memcpy(dst + cur, line, add + 1);
}

static void read_dev_string_list_prop(HDEVINFO hinfo, SP_DEVINFO_DATA *dev_data,
                                      const DEVPROPKEY *key,
                                      char *first_out, size_t first_cap,
                                      char *all_out, size_t all_cap) {
    DEVPROPTYPE prop_type = 0;
    DWORD req = 0;
    SetupDiGetDevicePropertyW(hinfo, dev_data, key, &prop_type, NULL, 0, &req, 0);
    if (req == 0 || req > 16384) return;
    BYTE *buf = calloc(1, req + sizeof(wchar_t) * 2);
    if (!buf) return;
    if (SetupDiGetDevicePropertyW(hinfo, dev_data, key, &prop_type, buf, req, &req, 0) &&
        prop_type == DEVPROP_TYPE_STRING_LIST) {
        const wchar_t *p = (const wchar_t *)buf;
        while (*p) {
            char line[DRIVER_ID_MAX];
            wide_to_utf8(p, line, sizeof line);
            if (line[0]) {
                if (first_out && first_cap > 0 && !first_out[0]) {
                    snprintf(first_out, first_cap, "%s", line);
                }
                append_hwid_line(all_out, all_cap, line);
            }
            p += wcslen(p) + 1;
        }
    }
    free(buf);
}

static void read_reg_bios_string(HKEY key, const wchar_t *val_name, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    wchar_t wbuf[256] = { 0 };
    DWORD type = 0;
    DWORD bytes = sizeof wbuf - sizeof(wchar_t);
    if (RegQueryValueExW(key, val_name, NULL, &type, (LPBYTE)wbuf, &bytes) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        wide_to_utf8(wbuf, out, cap);
    }
}

static void collect_system_info(driver_system_info *info, const driver_device_list *devices, bool is_admin) {
    memset(info, 0, sizeof *info);
    info->is_admin = is_admin;

    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"HARDWARE\\DESCRIPTION\\System\\BIOS", 0, KEY_READ, &key) == ERROR_SUCCESS) {
        read_reg_bios_string(key, L"SystemManufacturer", info->manufacturer, sizeof info->manufacturer);
        read_reg_bios_string(key, L"SystemProductName", info->product_name, sizeof info->product_name);
        read_reg_bios_string(key, L"BaseBoardManufacturer",
                             info->baseboard_manufacturer, sizeof info->baseboard_manufacturer);
        read_reg_bios_string(key, L"BaseBoardProduct",
                             info->baseboard_product, sizeof info->baseboard_product);
        RegCloseKey(key);
    }
    drivers_populate_system_urls(info, devices);
}

static bool enumerate_local_devices(driver_device_list *out, char *err, size_t err_cap) {
    driver_device_list_free(out);

    HDEVINFO hinfo = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (hinfo == INVALID_HANDLE_VALUE) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "SetupDiGetClassDevs failed (error %lu).", (unsigned long)GetLastError());
        }
        return false;
    }

    SP_DEVINFO_DATA dev_data;
    memset(&dev_data, 0, sizeof dev_data);
    dev_data.cbSize = sizeof dev_data;

    for (DWORD idx = 0; SetupDiEnumDeviceInfo(hinfo, idx, &dev_data); ++idx) {
        driver_device d;
        memset(&d, 0, sizeof d);
        d.is_present = true;
        d.matched_update_idx = -1;

        wchar_t winst[DRIVER_ID_MAX] = { 0 };
        if (CM_Get_Device_IDW(dev_data.DevInst, winst, DRIVER_ID_MAX - 1, 0) == CR_SUCCESS) {
            wide_to_utf8(winst, d.instance_id, sizeof d.instance_id);
        }

        if (!read_dev_string_prop(hinfo, &dev_data, &DEVPKEY_Device_FriendlyName,
                                  d.name, sizeof d.name)) {
            read_dev_string_prop(hinfo, &dev_data, &DEVPKEY_Device_DeviceDesc,
                                 d.name, sizeof d.name);
        }
        if (!d.name[0]) {
            snprintf(d.name, sizeof d.name, "%s",
                     d.instance_id[0] ? d.instance_id : "Unknown Device");
        }

        read_dev_string_prop(hinfo, &dev_data, &DEVPKEY_Device_Class,
                             d.device_class, sizeof d.device_class);
        read_dev_string_prop(hinfo, &dev_data, &DEVPKEY_Device_Manufacturer,
                             d.manufacturer, sizeof d.manufacturer);
        read_dev_string_prop(hinfo, &dev_data, &DEVPKEY_Device_DriverProvider,
                             d.provider, sizeof d.provider);
        read_dev_string_prop(hinfo, &dev_data, &DEVPKEY_Device_DriverVersion,
                             d.version, sizeof d.version);
        read_dev_filetime_prop(hinfo, &dev_data, &DEVPKEY_Device_DriverDate,
                               d.date, sizeof d.date, &d.date_ymd);
        read_dev_string_prop(hinfo, &dev_data, &DEVPKEY_Device_DriverInfPath,
                             d.inf_name, sizeof d.inf_name);

        read_dev_string_list_prop(hinfo, &dev_data, &DEVPKEY_Device_HardwareIds,
                                  d.hardware_id, sizeof d.hardware_id,
                                  d.hardware_ids_all, sizeof d.hardware_ids_all);
        read_dev_string_list_prop(hinfo, &dev_data, &DEVPKEY_Device_CompatibleIds,
                                  NULL, 0,
                                  d.hardware_ids_all, sizeof d.hardware_ids_all);

        ULONG status_flags = 0;
        ULONG problem = 0;
        if (CM_Get_DevNode_Status(&status_flags, &problem, dev_data.DevInst, 0) == CR_SUCCESS) {
            if (status_flags & DN_HAS_PROBLEM) {
                d.problem_code = (uint32_t)problem;
            }
        }

        /* Skip entries that have neither a driver nor a problem (e.g. root bus containers) */
        if (!d.inf_name[0] && !d.version[0] && d.problem_code == 0) {
            continue;
        }

        d.is_third_party = drivers_is_oem_inf(d.inf_name);
        d.category = drivers_classify_device(d.device_class, d.hardware_id, d.name);

        if (d.problem_code == CM_PROB_FAILED_INSTALL || d.problem_code == CM_PROB_REINSTALL) {
            d.status = DRIVER_STATUS_MISSING;
        } else if (d.problem_code == CM_PROB_DISABLED || d.problem_code == CM_PROB_HARDWARE_DISABLED) {
            d.status = DRIVER_STATUS_DISABLED;
        } else if (d.problem_code != 0) {
            d.status = DRIVER_STATUS_ERROR;
        } else {
            d.status = DRIVER_STATUS_OK;
        }
        snprintf(d.problem_desc, sizeof d.problem_desc, "%s",
                 drivers_problem_description(d.problem_code));

        d.is_key_hardware = drivers_compute_is_key_hardware(&d);
        driver_device_list_push(out, &d);
    }

    SetupDiDestroyDeviceInfoList(hinfo);
    return true;
}

static bool enumerate_driver_store(drivers_service *s, driver_store_list *out) {
    driver_store_list_free(out);
    capture_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.svc = s;
    ctx.buf = calloc(1, 16384);
    ctx.cap = ctx.buf ? 16384 : 0;
    ctx.stream_to_output = false;
    ctx.is_job = false;

    drv_proc_result r = run_hidden_process(s, L"pnputil.exe /enum-drivers",
                                           &s->active_local_proc,
                                           capture_should_cancel, capture_on_chunk, &ctx);
    bool ok = false;
    if (r.started && !r.cancelled && ctx.buf && ctx.len > 0) {
        char *utf8 = oem_to_utf8_alloc(ctx.buf, ctx.len);
        ok = drivers_parse_pnputil_enum(utf8 ? utf8 : ctx.buf, out);
        free(utf8);
    }
    free(ctx.buf);
    return ok;
}

/* ---------------- Windows Update Agent (WUA) COM integration ---------------- */

static bool is_wua_service_disabled(void) {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return false;
    SC_HANDLE svc = OpenServiceW(scm, L"wuauserv", SERVICE_QUERY_CONFIG);
    if (!svc) {
        CloseServiceHandle(scm);
        return false;
    }
    bool disabled = false;
    DWORD needed = 0;
    QueryServiceConfigW(svc, NULL, 0, &needed);
    if (needed > 0 && needed < 65536) {
        QUERY_SERVICE_CONFIGW *cfg = malloc(needed);
        if (cfg) {
            if (QueryServiceConfigW(svc, cfg, needed, &needed)) {
                disabled = (cfg->dwStartType == SERVICE_DISABLED);
            }
            free(cfg);
        }
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return disabled;
}

static bool scan_wua_driver_updates(driver_update_list *out, wua_scan_status *status_out,
                                    char *err_out, size_t err_cap) {
    driver_update_list_free(out);
    if (err_out && err_cap > 0) err_out[0] = '\0';

    if (is_wua_service_disabled()) {
        if (status_out) *status_out = WUA_STATUS_SERVICE_DISABLED;
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap,
                     "The Windows Update service (wuauserv) is disabled. Enable it to scan and install driver updates.");
        }
        return false;
    }

    HRESULT hr_co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool co_init = SUCCEEDED(hr_co);

    IUpdateSession *session = NULL;
    IUpdateSearcher *searcher = NULL;
    ISearchResult *result = NULL;
    IUpdateCollection *updates = NULL;
    BSTR app_id = NULL;
    BSTR criteria = NULL;

    HRESULT hr = CoCreateInstance(&CLSID_UpdateSession, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IUpdateSession, (void **)&session);
    if (FAILED(hr) || !session) {
        format_hresult(hr, err_out, err_cap);
        if (status_out) *status_out = WUA_STATUS_ERROR;
        goto cleanup;
    }

    app_id = SysAllocString(L"WinKit Drivers");
    if (app_id) {
        IUpdateSession_put_ClientApplicationID(session, app_id);
    }

    hr = IUpdateSession_CreateUpdateSearcher(session, &searcher);
    if (FAILED(hr) || !searcher) {
        format_hresult(hr, err_out, err_cap);
        if (status_out) *status_out = WUA_STATUS_ERROR;
        goto cleanup;
    }

    IUpdateSearcher_put_Online(searcher, VARIANT_TRUE);
    criteria = SysAllocString(L"IsInstalled=0 and Type='Driver' and IsHidden=0");
    hr = IUpdateSearcher_Search(searcher, criteria, &result);
    if (FAILED(hr) || !result) {
        format_hresult(hr, err_out, err_cap);
        if (status_out) *status_out = WUA_STATUS_ERROR;
        goto cleanup;
    }

    hr = ISearchResult_get_Updates(result, &updates);
    if (FAILED(hr) || !updates) {
        format_hresult(hr, err_out, err_cap);
        if (status_out) *status_out = WUA_STATUS_ERROR;
        goto cleanup;
    }

    LONG count = 0;
    IUpdateCollection_get_Count(updates, &count);
    for (LONG i = 0; i < count; ++i) {
        IUpdate *upd = NULL;
        if (FAILED(IUpdateCollection_get_Item(updates, i, &upd)) || !upd) continue;

        driver_update item;
        memset(&item, 0, sizeof item);
        item.matched_device_idx = -1;

        BSTR bstr = NULL;
        if (SUCCEEDED(IUpdate_get_Title(upd, &bstr)) && bstr) {
            bstr_to_utf8(bstr, item.title, sizeof item.title);
            SysFreeString(bstr);
            bstr = NULL;
        }
        if (SUCCEEDED(IUpdate_get_Description(upd, &bstr)) && bstr) {
            bstr_to_utf8(bstr, item.description, sizeof item.description);
            SysFreeString(bstr);
            bstr = NULL;
        }

        IUpdateIdentity *ident = NULL;
        if (SUCCEEDED(IUpdate_get_Identity(upd, &ident)) && ident) {
            if (SUCCEEDED(IUpdateIdentity_get_UpdateID(ident, &bstr)) && bstr) {
                bstr_to_utf8(bstr, item.update_id, sizeof item.update_id);
                SysFreeString(bstr);
                bstr = NULL;
            }
            IUpdateIdentity_Release(ident);
        }

        DECIMAL max_size;
        memset(&max_size, 0, sizeof max_size);
        if (SUCCEEDED(IUpdate_get_MaxDownloadSize(upd, &max_size))) {
            item.download_bytes = decimal_to_u64(&max_size);
        }

        VARIANT_BOOL vb = VARIANT_FALSE;
        if (SUCCEEDED(IUpdate_get_IsMandatory(upd, &vb))) {
            item.is_mandatory = (vb != VARIANT_FALSE);
        }
        if (SUCCEEDED(IUpdate_get_EulaAccepted(upd, &vb))) {
            item.eula_accepted = (vb != VARIANT_FALSE);
        }

        IWindowsDriverUpdate *drv = NULL;
        if (SUCCEEDED(IUpdate_QueryInterface(upd, &IID_IWindowsDriverUpdate, (void **)&drv)) && drv) {
            if (SUCCEEDED(IWindowsDriverUpdate_get_DriverHardwareID(drv, &bstr)) && bstr) {
                bstr_to_utf8(bstr, item.hardware_id, sizeof item.hardware_id);
                SysFreeString(bstr);
                bstr = NULL;
            }
            if (SUCCEEDED(IWindowsDriverUpdate_get_DriverModel(drv, &bstr)) && bstr) {
                bstr_to_utf8(bstr, item.driver_model, sizeof item.driver_model);
                SysFreeString(bstr);
                bstr = NULL;
            }
            if (SUCCEEDED(IWindowsDriverUpdate_get_DriverManufacturer(drv, &bstr)) && bstr) {
                bstr_to_utf8(bstr, item.driver_manufacturer, sizeof item.driver_manufacturer);
                SysFreeString(bstr);
                bstr = NULL;
            }
            if (SUCCEEDED(IWindowsDriverUpdate_get_DriverProvider(drv, &bstr)) && bstr) {
                bstr_to_utf8(bstr, item.driver_provider, sizeof item.driver_provider);
                SysFreeString(bstr);
                bstr = NULL;
            }
            if (SUCCEEDED(IWindowsDriverUpdate_get_DriverClass(drv, &bstr)) && bstr) {
                bstr_to_utf8(bstr, item.driver_class, sizeof item.driver_class);
                SysFreeString(bstr);
                bstr = NULL;
            }
            DATE ver_date = 0.0;
            if (SUCCEEDED(IWindowsDriverUpdate_get_DriverVerDate(drv, &ver_date)) && ver_date > 0.0) {
                SYSTEMTIME st;
                if (VariantTimeToSystemTime(ver_date, &st) && st.wYear >= 1980 && st.wYear <= 2100) {
                    snprintf(item.driver_date, sizeof item.driver_date, "%04u-%02u-%02u",
                             (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay);
                    item.driver_date_ymd = (uint32_t)st.wYear * 10000u +
                                           (uint32_t)st.wMonth * 100u +
                                           (uint32_t)st.wDay;
                }
            }
            IWindowsDriverUpdate_Release(drv);
        }

        drivers_extract_version_from_title(item.title, item.driver_version, sizeof item.driver_version);
        item.category = drivers_classify_device(item.driver_class, item.hardware_id,
                                                item.driver_model[0] ? item.driver_model : item.title);
        if (item.update_id[0] || item.title[0]) {
            driver_update_list_push(out, &item);
        }
        IUpdate_Release(upd);
    }

    if (status_out) *status_out = WUA_STATUS_READY;
    hr = S_OK;

cleanup:
    if (criteria) SysFreeString(criteria);
    if (app_id) SysFreeString(app_id);
    if (updates) IUpdateCollection_Release(updates);
    if (result) ISearchResult_Release(result);
    if (searcher) IUpdateSearcher_Release(searcher);
    if (session) IUpdateSession_Release(session);
    if (co_init) CoUninitialize();
    return SUCCEEDED(hr);
}

static bool install_wua_driver_update(drivers_service *s, const char *update_id, const char *title,
                                      bool *reboot_out, char *err_out, size_t err_cap) {
    if (reboot_out) *reboot_out = false;
    if (err_out && err_cap > 0) err_out[0] = '\0';

    if (!s->is_admin) {
        snprintf(err_out, err_cap, "Administrator privileges required to install driver updates.");
        return false;
    }

    HRESULT hr_co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool co_init = SUCCEEDED(hr_co);

    IUpdateSession *session = NULL;
    IUpdateSearcher *searcher = NULL;
    ISearchResult *search_res = NULL;
    IUpdateCollection *found_list = NULL;
    IUpdateCollection *single_coll = NULL;
    IUpdate *target_update = NULL;
    IUpdateDownloader *downloader = NULL;
    IDownloadResult *dl_res = NULL;
    IUpdateInstaller *installer = NULL;
    IInstallationResult *inst_res = NULL;
    BSTR app_id = NULL;
    BSTR criteria = NULL;
    bool ok = false;

    output_printf(s, "\x1b[36m==> Installing driver update: %s\x1b[0m\n", title);

    HRESULT hr = CoCreateInstance(&CLSID_UpdateSession, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IUpdateSession, (void **)&session);
    if (FAILED(hr) || !session) {
        format_hresult(hr, err_out, err_cap);
        goto cleanup;
    }

    app_id = SysAllocString(L"WinKit Drivers");
    if (app_id) IUpdateSession_put_ClientApplicationID(session, app_id);

    hr = IUpdateSession_CreateUpdateSearcher(session, &searcher);
    if (FAILED(hr) || !searcher) {
        format_hresult(hr, err_out, err_cap);
        goto cleanup;
    }

    criteria = SysAllocString(L"IsInstalled=0 and Type='Driver' and IsHidden=0");

    /* Try offline cache first for speed, then online if not cached. */
    for (int pass = 0; pass < 2 && !target_update; ++pass) {
        IUpdateSearcher_put_Online(searcher, pass == 0 ? VARIANT_FALSE : VARIANT_TRUE);
        if (pass == 0) {
            output_printf(s, "Locating update package in Windows Update cache...\n");
        } else {
            output_printf(s, "Querying Windows Update online catalog...\n");
        }
        hr = IUpdateSearcher_Search(searcher, criteria, &search_res);
        if (FAILED(hr) || !search_res) continue;

        if (SUCCEEDED(ISearchResult_get_Updates(search_res, &found_list)) && found_list) {
            LONG cnt = 0;
            IUpdateCollection_get_Count(found_list, &cnt);
            for (LONG i = 0; i < cnt; ++i) {
                IUpdate *u = NULL;
                if (FAILED(IUpdateCollection_get_Item(found_list, i, &u)) || !u) continue;
                IUpdateIdentity *id = NULL;
                bool match = false;
                if (SUCCEEDED(IUpdate_get_Identity(u, &id)) && id) {
                    BSTR bid = NULL;
                    if (SUCCEEDED(IUpdateIdentity_get_UpdateID(id, &bid)) && bid) {
                        char uid[96];
                        bstr_to_utf8(bid, uid, sizeof uid);
                        if (drivers_str_eq_ci(uid, update_id)) match = true;
                        SysFreeString(bid);
                    }
                    IUpdateIdentity_Release(id);
                }
                if (match) {
                    target_update = u;
                    break;
                }
                IUpdate_Release(u);
            }
            IUpdateCollection_Release(found_list);
            found_list = NULL;
        }
        ISearchResult_Release(search_res);
        search_res = NULL;
    }

    if (!target_update) {
        snprintf(err_out, err_cap, "Driver update is no longer offered by Windows Update (may already be installed).");
        goto cleanup;
    }

    VARIANT_BOOL eula_ok = VARIANT_TRUE;
    if (SUCCEEDED(IUpdate_get_EulaAccepted(target_update, &eula_ok)) && eula_ok == VARIANT_FALSE) {
        IUpdate_AcceptEula(target_update);
    }

    hr = CoCreateInstance(&CLSID_UpdateCollection, NULL, CLSCTX_INPROC_SERVER,
                          &IID_IUpdateCollection, (void **)&single_coll);
    if (FAILED(hr) || !single_coll) {
        format_hresult(hr, err_out, err_cap);
        goto cleanup;
    }

    LONG added_idx = 0;
    hr = IUpdateCollection_Add(single_coll, target_update, &added_idx);
    if (FAILED(hr)) {
        format_hresult(hr, err_out, err_cap);
        goto cleanup;
    }

    VARIANT_BOOL is_downloaded = VARIANT_FALSE;
    IUpdate_get_IsDownloaded(target_update, &is_downloaded);
    if (is_downloaded == VARIANT_FALSE) {
        output_printf(s, "Downloading signed driver package from Microsoft Windows Update...\n");
        hr = IUpdateSession_CreateUpdateDownloader(session, &downloader);
        if (FAILED(hr) || !downloader) {
            format_hresult(hr, err_out, err_cap);
            goto cleanup;
        }
        IUpdateDownloader_put_Updates(downloader, single_coll);
        hr = IUpdateDownloader_Download(downloader, &dl_res);
        if (FAILED(hr) || !dl_res) {
            format_hresult(hr, err_out, err_cap);
            goto cleanup;
        }
        OperationResultCode dl_code = orcNotStarted;
        IDownloadResult_get_ResultCode(dl_res, &dl_code);
        if (dl_code != orcSucceeded && dl_code != orcSucceededWithErrors) {
            snprintf(err_out, err_cap, "Download failed (Windows Update result code %d).", (int)dl_code);
            goto cleanup;
        }
        output_printf(s, "Download complete.\n");
    } else {
        output_printf(s, "Package already downloaded in cache.\n");
    }

    output_printf(s, "Installing driver via Windows Update Agent...\n");
    hr = IUpdateSession_CreateUpdateInstaller(session, &installer);
    if (FAILED(hr) || !installer) {
        format_hresult(hr, err_out, err_cap);
        goto cleanup;
    }
    IUpdateInstaller_put_Updates(installer, single_coll);
    hr = IUpdateInstaller_Install(installer, &inst_res);
    if (FAILED(hr) || !inst_res) {
        format_hresult(hr, err_out, err_cap);
        goto cleanup;
    }

    OperationResultCode inst_code = orcNotStarted;
    IInstallationResult_get_ResultCode(inst_res, &inst_code);
    VARIANT_BOOL reboot = VARIANT_FALSE;
    IInstallationResult_get_RebootRequired(inst_res, &reboot);
    if (reboot_out) *reboot_out = (reboot != VARIANT_FALSE);

    if (inst_code == orcSucceeded || inst_code == orcSucceededWithErrors) {
        output_printf(s, "\x1b[32mDriver installed successfully%s.\x1b[0m\n",
                      reboot != VARIANT_FALSE ? " (reboot required)" : "");
        ok = true;
    } else {
        snprintf(err_out, err_cap, "Installation failed (Windows Update result code %d).", (int)inst_code);
    }

cleanup:
    if (criteria) SysFreeString(criteria);
    if (app_id) SysFreeString(app_id);
    if (inst_res) IInstallationResult_Release(inst_res);
    if (installer) IUpdateInstaller_Release(installer);
    if (dl_res) IDownloadResult_Release(dl_res);
    if (downloader) IUpdateDownloader_Release(downloader);
    if (single_coll) IUpdateCollection_Release(single_coll);
    if (target_update) IUpdate_Release(target_update);
    if (found_list) IUpdateCollection_Release(found_list);
    if (search_res) ISearchResult_Release(search_res);
    if (searcher) IUpdateSearcher_Release(searcher);
    if (session) IUpdateSession_Release(session);
    if (co_init) CoUninitialize();
    return ok;
}

/* ---------------- Worker threads ---------------- */

static DWORD WINAPI local_scan_thread(LPVOID param) {
    drivers_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_local, INFINITE);

        lock_svc(s);
        if (s->shutdown) {
            unlock_svc(s);
            break;
        }
        if (!s->local_requested) {
            unlock_svc(s);
            continue;
        }
        s->local_requested = false;
        s->local_busy = true;
        s->local_error[0] = '\0';
        bool is_admin = s->is_admin;
        unlock_svc(s);

        driver_device_list next_devices;
        driver_device_list_init(&next_devices);
        driver_store_list next_store;
        driver_store_list_init(&next_store);
        driver_system_info next_info;
        memset(&next_info, 0, sizeof next_info);
        char err[160] = { 0 };

        bool ok = enumerate_local_devices(&next_devices, err, sizeof err);
        if (ok) {
            enumerate_driver_store(s, &next_store);
            drivers_crossref_store_in_use(&next_devices, &next_store);
            collect_system_info(&next_info, &next_devices, is_admin);
        }

        lock_svc(s);
        if (ok) {
            driver_device_list_free(&s->devices);
            s->devices = next_devices;
            driver_store_list_free(&s->store);
            s->store = next_store;
            s->sys_info = next_info;
            /* Re-match existing WUA updates against fresh local device list */
            if (s->updates.count > 0) {
                drivers_match_updates(&s->devices, &s->updates);
                s->wua_generation++;
            }
            s->local_loaded = true;
            s->local_generation++;
            app_log_info("Drivers: scanned %zu PnP devices, %zu Driver Store packages",
                         s->devices.count, s->store.count);
        } else {
            driver_device_list_free(&next_devices);
            driver_store_list_free(&next_store);
            snprintf(s->local_error, sizeof s->local_error, "%s", err);
            app_log_error("Drivers: local scan failed: %s", err);
        }
        s->local_busy = false;
        bool again = s->local_requested && !s->shutdown;
        unlock_svc(s);

        if (again) SetEvent(s->ev_local);
    }
    return 0;
}

static DWORD WINAPI wua_scan_thread(LPVOID param) {
    drivers_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_wua, INFINITE);

        lock_svc(s);
        if (s->shutdown) {
            unlock_svc(s);
            break;
        }
        if (!s->wua_requested) {
            unlock_svc(s);
            continue;
        }
        s->wua_requested = false;
        s->wua_busy = true;
        s->wua_status = WUA_STATUS_SCANNING;
        s->wua_error[0] = '\0';
        unlock_svc(s);

        driver_update_list next_updates;
        driver_update_list_init(&next_updates);
        wua_scan_status st = WUA_STATUS_READY;
        char err[200] = { 0 };

        bool ok = scan_wua_driver_updates(&next_updates, &st, err, sizeof err);

        lock_svc(s);
        if (ok) {
            driver_update_list_free(&s->updates);
            s->updates = next_updates;
            drivers_match_updates(&s->devices, &s->updates);
            s->wua_status = WUA_STATUS_READY;
            s->wua_loaded = true;
            s->wua_generation++;
            s->local_generation++; /* matched statuses on devices changed */
            app_log_info("Drivers: Windows Update found %zu driver updates", s->updates.count);
        } else {
            driver_update_list_free(&next_updates);
            s->wua_status = st;
            snprintf(s->wua_error, sizeof s->wua_error, "%s", err);
            app_log_warn("Drivers: WUA scan failed: %s", err);
        }
        s->wua_busy = false;
        bool again = s->wua_requested && !s->shutdown;
        unlock_svc(s);

        if (again) SetEvent(s->ev_wua);
    }
    return 0;
}

static bool run_pnputil_job(drivers_service *s, const char *cmdline_utf8,
                            const char *header, bool *cancelled_out,
                            int *exit_code_out, char *err_out, size_t err_cap) {
    if (cancelled_out) *cancelled_out = false;
    if (exit_code_out) *exit_code_out = 0;

    output_printf(s, "\x1b[36m==> %s\x1b[0m\n$ %s\n", header, cmdline_utf8);

    wchar_t *wcmd = utf8_to_wide_alloc(cmdline_utf8);
    if (!wcmd) {
        snprintf(err_out, err_cap, "Out of memory building command.");
        return false;
    }

    capture_ctx ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.svc = s;
    ctx.stream_to_output = true;
    ctx.is_job = true;

    drv_proc_result r = run_hidden_process(s, wcmd, &s->active_job_proc,
                                           capture_should_cancel, capture_on_chunk, &ctx);
    free(wcmd);

    if (cancelled_out) *cancelled_out = r.cancelled;
    if (exit_code_out) *exit_code_out = (int)r.exit_code;

    if (!r.started) {
        snprintf(err_out, err_cap, "Failed to start process (error %lu).", (unsigned long)r.win32_err);
        return false;
    }
    if (r.cancelled) {
        snprintf(err_out, err_cap, "Cancelled by user.");
        return false;
    }
    /* pnputil returns 0 (success), 3010 (ERROR_SUCCESS_REBOOT_REQUIRED), or 259 (no more items) */
    if (r.exit_code == 0 || r.exit_code == ERROR_SUCCESS_REBOOT_REQUIRED) {
        output_printf(s, "\x1b[32mCompleted successfully%s.\x1b[0m\n\n",
                      r.exit_code == ERROR_SUCCESS_REBOOT_REQUIRED ? " (reboot required)" : "");
        return true;
    }
    snprintf(err_out, err_cap, "Command exited with code %lu. See output log for details.",
             (unsigned long)r.exit_code);
    output_printf(s, "\x1b[31mFailed with exit code %lu.\x1b[0m\n\n", (unsigned long)r.exit_code);
    return false;
}

static DWORD WINAPI queue_worker_thread(LPVOID param) {
    drivers_service *s = param;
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
                if (s->jobs[i].status == DRIVER_JOB_QUEUED) {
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
            s->jobs[next_idx].status = DRIVER_JOB_RUNNING;
            s->jobs[next_idx].error[0] = '\0';
            s->jobs[next_idx].exit_code = 0;
            s->jobs[next_idx].reboot_required = false;
            s->queue_generation++;
            driver_job job = s->jobs[next_idx];
            uint64_t running_id = job.job_id;
            unlock_svc(s);

            bool ok = false;
            bool cancelled = false;
            bool reboot = false;
            int exit_code = 0;
            char err[200] = { 0 };
            char cmd[1024];

            switch (job.kind) {
            case DRIVER_JOB_INSTALL_UPDATE:
                ok = install_wua_driver_update(s, job.target_id, job.name, &reboot, err, sizeof err);
                break;
            case DRIVER_JOB_BACKUP_ALL:
                snprintf(cmd, sizeof cmd, "pnputil.exe /export-driver * \"%s\"", job.extra_path);
                ok = run_pnputil_job(s, cmd, "Exporting all third-party drivers",
                                     &cancelled, &exit_code, err, sizeof err);
                break;
            case DRIVER_JOB_BACKUP_ONE:
                snprintf(cmd, sizeof cmd, "pnputil.exe /export-driver %s \"%s\"",
                         job.target_id, job.extra_path);
                ok = run_pnputil_job(s, cmd, job.name, &cancelled, &exit_code, err, sizeof err);
                break;
            case DRIVER_JOB_RESTORE_FOLDER:
                if (!s->is_admin) {
                    snprintf(err, sizeof err, "Administrator privileges required to install drivers.");
                } else {
                    snprintf(cmd, sizeof cmd, "pnputil.exe /add-driver \"%s\\*.inf\" /subdirs /install",
                             job.target_id);
                    ok = run_pnputil_job(s, cmd, "Installing drivers from folder",
                                         &cancelled, &exit_code, err, sizeof err);
                    if (exit_code == ERROR_SUCCESS_REBOOT_REQUIRED) reboot = true;
                }
                break;
            case DRIVER_JOB_DELETE_STORE_PKG:
                if (!s->is_admin) {
                    snprintf(err, sizeof err, "Administrator privileges required to remove Driver Store packages.");
                } else {
                    snprintf(cmd, sizeof cmd, "pnputil.exe /delete-driver %s", job.target_id);
                    ok = run_pnputil_job(s, cmd, job.name, &cancelled, &exit_code, err, sizeof err);
                }
                break;
            case DRIVER_JOB_CREATE_RESTORE_POINT:
                if (!s->is_admin) {
                    snprintf(err, sizeof err, "Administrator privileges required to create a restore point.");
                } else {
                    snprintf(cmd, sizeof cmd,
                             "powershell.exe -NoProfile -NonInteractive -Command "
                             "\"Checkpoint-Computer -Description 'WinKit Driver Update' -RestorePointType MODIFY_SETTINGS\"");
                    ok = run_pnputil_job(s, cmd, "Creating Windows System Restore Point",
                                         &cancelled, &exit_code, err, sizeof err);
                }
                break;
            }

            bool trigger_local = false;
            bool trigger_wua = false;

            lock_svc(s);
            for (size_t i = 0; i < s->job_count; ++i) {
                if (s->jobs[i].job_id == running_id) {
                    s->jobs[i].exit_code = exit_code;
                    s->jobs[i].reboot_required = reboot;
                    if (reboot) s->reboot_required = true;
                    if (cancelled) {
                        s->jobs[i].status = DRIVER_JOB_CANCELLED;
                        snprintf(s->jobs[i].error, sizeof s->jobs[i].error, "Cancelled");
                    } else if (ok) {
                        s->jobs[i].status = DRIVER_JOB_SUCCEEDED;
                        if (reboot) {
                            snprintf(s->jobs[i].error, sizeof s->jobs[i].error, "Reboot required");
                        }
                    } else {
                        s->jobs[i].status = DRIVER_JOB_FAILED;
                        snprintf(s->jobs[i].error, sizeof s->jobs[i].error, "%s",
                                 err[0] ? err : "Operation failed");
                    }
                    event_push_locked(s, &s->jobs[i]);
                    s->queue_generation++;
                    break;
                }
            }

            if (ok && (job.kind == DRIVER_JOB_INSTALL_UPDATE ||
                       job.kind == DRIVER_JOB_RESTORE_FOLDER ||
                       job.kind == DRIVER_JOB_DELETE_STORE_PKG)) {
                s->local_requested = true;
                trigger_local = true;
                if (job.kind == DRIVER_JOB_INSTALL_UPDATE || job.kind == DRIVER_JOB_RESTORE_FOLDER) {
                    s->wua_requested = true;
                    trigger_wua = true;
                }
            }
            unlock_svc(s);

            if (trigger_local) SetEvent(s->ev_local);
            if (trigger_wua) SetEvent(s->ev_wua);
        }
    }
}

/* ---------------- Public API ---------------- */

drivers_service *drivers_service_create(void) {
    drivers_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;

    InitializeCriticalSection(&s->mu);
    s->is_admin = drivers_is_process_elevated();
    s->sys_info.is_admin = s->is_admin;
    s->next_job_id = 1;
    driver_device_list_init(&s->devices);
    driver_update_list_init(&s->updates);
    driver_store_list_init(&s->store);

    s->ev_local = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_wua = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_queue = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_local || !s->ev_wua || !s->ev_queue) {
        drivers_service_destroy(s);
        return NULL;
    }

    s->th_local = CreateThread(NULL, 0, local_scan_thread, s, 0, NULL);
    s->th_wua = CreateThread(NULL, 0, wua_scan_thread, s, 0, NULL);
    s->th_queue = CreateThread(NULL, 0, queue_worker_thread, s, 0, NULL);
    return s;
}

void drivers_service_destroy(drivers_service *s) {
    if (!s) return;

    lock_svc(s);
    s->shutdown = true;
    s->cancel_current_job = true;
    if (s->active_local_proc) TerminateProcess(s->active_local_proc, 1);
    if (s->active_job_proc) TerminateProcess(s->active_job_proc, 1);
    unlock_svc(s);

    if (s->ev_local) SetEvent(s->ev_local);
    if (s->ev_wua) SetEvent(s->ev_wua);
    if (s->ev_queue) SetEvent(s->ev_queue);

    /* Wait briefly for threads; WUA COM Search may still be in flight if user closes mid-scan. */
    HANDLE threads[3];
    DWORD n = 0;
    if (s->th_local) threads[n++] = s->th_local;
    if (s->th_queue) threads[n++] = s->th_queue;
    if (n > 0) WaitForMultipleObjects(n, threads, TRUE, 3000);
    if (s->th_wua) WaitForSingleObject(s->th_wua, 1500);

    if (s->th_local) CloseHandle(s->th_local);
    if (s->th_wua) CloseHandle(s->th_wua);
    if (s->th_queue) CloseHandle(s->th_queue);
    if (s->ev_local) CloseHandle(s->ev_local);
    if (s->ev_wua) CloseHandle(s->ev_wua);
    if (s->ev_queue) CloseHandle(s->ev_queue);

    driver_device_list_free(&s->devices);
    driver_update_list_free(&s->updates);
    driver_store_list_free(&s->store);
    DeleteCriticalSection(&s->mu);
    free(s);
}

void drivers_service_request_local_scan(drivers_service *s) {
    if (!s) return;
    lock_svc(s);
    s->local_requested = true;
    unlock_svc(s);
    SetEvent(s->ev_local);
}

void drivers_service_request_wua_scan(drivers_service *s) {
    if (!s) return;
    lock_svc(s);
    s->wua_requested = true;
    unlock_svc(s);
    SetEvent(s->ev_wua);
}

static bool enqueue_internal(drivers_service *s, driver_job_kind kind,
                             const char *target_id, const char *extra_path,
                             const char *name, uint64_t *job_id_out) {
    if (!s || !name || !name[0]) return false;

    lock_svc(s);
    /* Prevent duplicate active job for the same target & kind */
    if (target_id && target_id[0]) {
        for (size_t i = 0; i < s->job_count; ++i) {
            const driver_job *j = &s->jobs[i];
            if ((j->status == DRIVER_JOB_QUEUED || j->status == DRIVER_JOB_RUNNING) &&
                j->kind == kind && drivers_str_eq_ci(j->target_id, target_id)) {
                unlock_svc(s);
                return false;
            }
        }
    }

    if (s->job_count >= DRIVER_MAX_JOBS) {
        /* Evict oldest finished job if full */
        size_t evict = DRIVER_MAX_JOBS;
        for (size_t i = 0; i < s->job_count; ++i) {
            if (s->jobs[i].status != DRIVER_JOB_QUEUED && s->jobs[i].status != DRIVER_JOB_RUNNING) {
                evict = i;
                break;
            }
        }
        if (evict >= DRIVER_MAX_JOBS) {
            unlock_svc(s);
            return false;
        }
        memmove(&s->jobs[evict], &s->jobs[evict + 1],
                (s->job_count - evict - 1) * sizeof s->jobs[0]);
        s->job_count--;
    }

    driver_job *job = &s->jobs[s->job_count++];
    memset(job, 0, sizeof *job);
    job->job_id = s->next_job_id++;
    job->kind = kind;
    job->status = DRIVER_JOB_QUEUED;
    if (target_id) snprintf(job->target_id, sizeof job->target_id, "%s", target_id);
    if (extra_path) snprintf(job->extra_path, sizeof job->extra_path, "%s", extra_path);
    snprintf(job->name, sizeof job->name, "%s", name);
    s->queue_generation++;
    if (job_id_out) *job_id_out = job->job_id;
    unlock_svc(s);

    SetEvent(s->ev_queue);
    return true;
}

bool drivers_service_enqueue_update(drivers_service *svc, const char *update_id,
                                    const char *title, uint64_t *job_id_out) {
    if (!update_id || !update_id[0]) return false;
    return enqueue_internal(svc, DRIVER_JOB_INSTALL_UPDATE, update_id, NULL,
                            (title && title[0]) ? title : update_id, job_id_out);
}

bool drivers_service_enqueue_backup_all(drivers_service *svc, const char *dest_folder,
                                        uint64_t *job_id_out) {
    if (!dest_folder || !dest_folder[0]) return false;
    return enqueue_internal(svc, DRIVER_JOB_BACKUP_ALL, "*", dest_folder,
                            "Backup all third-party drivers", job_id_out);
}

bool drivers_service_enqueue_backup_one(drivers_service *svc, const char *oem_inf,
                                        const char *device_name, const char *dest_folder,
                                        uint64_t *job_id_out) {
    if (!oem_inf || !oem_inf[0] || !dest_folder || !dest_folder[0]) return false;
    char title[DRIVER_TITLE_MAX];
    snprintf(title, sizeof title, "Backup %s (%s)",
             (device_name && device_name[0]) ? device_name : oem_inf, oem_inf);
    return enqueue_internal(svc, DRIVER_JOB_BACKUP_ONE, oem_inf, dest_folder, title, job_id_out);
}

bool drivers_service_enqueue_restore_folder(drivers_service *svc, const char *src_folder,
                                            uint64_t *job_id_out) {
    if (!src_folder || !src_folder[0]) return false;
    char title[DRIVER_TITLE_MAX];
    snprintf(title, sizeof title, "Install drivers from %s", src_folder);
    return enqueue_internal(svc, DRIVER_JOB_RESTORE_FOLDER, src_folder, NULL, title, job_id_out);
}

bool drivers_service_enqueue_delete_store_pkg(drivers_service *svc, const char *oem_inf,
                                              const char *display_name, uint64_t *job_id_out) {
    if (!oem_inf || !oem_inf[0]) return false;
    char title[DRIVER_TITLE_MAX];
    snprintf(title, sizeof title, "Remove %s (%s)",
             oem_inf, (display_name && display_name[0]) ? display_name : "Driver Store package");
    return enqueue_internal(svc, DRIVER_JOB_DELETE_STORE_PKG, oem_inf, NULL, title, job_id_out);
}

bool drivers_service_enqueue_restore_point(drivers_service *svc, uint64_t *job_id_out) {
    return enqueue_internal(svc, DRIVER_JOB_CREATE_RESTORE_POINT, "restore-point", NULL,
                            "Create System Restore Point", job_id_out);
}

bool drivers_service_cancel_current(drivers_service *s) {
    if (!s) return false;
    lock_svc(s);
    bool had = s->queue_running;
    if (had) {
        s->cancel_current_job = true;
    }
    unlock_svc(s);
    return had;
}

void drivers_service_cancel_all(drivers_service *s) {
    if (!s) return;
    lock_svc(s);
    if (s->queue_running) s->cancel_current_job = true;
    for (size_t i = 0; i < s->job_count; ++i) {
        if (s->jobs[i].status == DRIVER_JOB_QUEUED) {
            s->jobs[i].status = DRIVER_JOB_CANCELLED;
            snprintf(s->jobs[i].error, sizeof s->jobs[i].error, "Cancelled");
            s->queue_generation++;
        }
    }
    unlock_svc(s);
}

bool drivers_service_remove_job(drivers_service *s, uint64_t job_id) {
    if (!s) return false;
    lock_svc(s);
    for (size_t i = 0; i < s->job_count; ++i) {
        if (s->jobs[i].job_id == job_id && s->jobs[i].status != DRIVER_JOB_RUNNING) {
            memmove(&s->jobs[i], &s->jobs[i + 1], (s->job_count - i - 1) * sizeof s->jobs[0]);
            s->job_count--;
            s->queue_generation++;
            unlock_svc(s);
            return true;
        }
    }
    unlock_svc(s);
    return false;
}

bool drivers_service_retry_job(drivers_service *s, uint64_t job_id) {
    if (!s) return false;
    lock_svc(s);
    bool retried = false;
    for (size_t i = 0; i < s->job_count; ++i) {
        if (s->jobs[i].job_id == job_id &&
            (s->jobs[i].status == DRIVER_JOB_FAILED || s->jobs[i].status == DRIVER_JOB_CANCELLED)) {
            s->jobs[i].status = DRIVER_JOB_QUEUED;
            s->jobs[i].error[0] = '\0';
            s->jobs[i].exit_code = 0;
            s->queue_generation++;
            retried = true;
            break;
        }
    }
    unlock_svc(s);
    if (retried) SetEvent(s->ev_queue);
    return retried;
}

void drivers_service_clear_finished(drivers_service *s) {
    if (!s) return;
    lock_svc(s);
    size_t dst = 0;
    for (size_t i = 0; i < s->job_count; ++i) {
        if (s->jobs[i].status == DRIVER_JOB_QUEUED || s->jobs[i].status == DRIVER_JOB_RUNNING) {
            if (dst != i) s->jobs[dst] = s->jobs[i];
            dst++;
        }
    }
    if (dst != s->job_count) {
        s->job_count = dst;
        s->queue_generation++;
    }
    unlock_svc(s);
}

void drivers_service_get_status(drivers_service *s, drivers_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!s) return;

    lock_svc(s);
    out->local_busy = s->local_busy || s->local_requested;
    out->local_loaded = s->local_loaded;
    snprintf(out->local_error, sizeof out->local_error, "%s", s->local_error);
    out->local_generation = s->local_generation;
    out->device_count = s->devices.count;

    size_t key_cnt = 0, miss_cnt = 0, err_cnt = 0, tp_cnt = 0;
    for (size_t i = 0; i < s->devices.count; ++i) {
        const driver_device *d = &s->devices.items[i];
        if (d->is_key_hardware) key_cnt++;
        if (d->status == DRIVER_STATUS_MISSING) miss_cnt++;
        else if (d->status == DRIVER_STATUS_ERROR) err_cnt++;
        if (d->is_third_party) tp_cnt++;
    }
    out->key_device_count = key_cnt;
    out->missing_count = miss_cnt;
    out->error_count = err_cnt;
    out->third_party_count = tp_cnt;

    out->store_count = s->store.count;
    size_t unused = 0;
    for (size_t i = 0; i < s->store.count; ++i) {
        if (!s->store.items[i].in_use) unused++;
    }
    out->store_unused_count = unused;

    out->wua_status = s->wua_status;
    out->wua_busy = s->wua_busy || s->wua_requested;
    out->wua_loaded = s->wua_loaded;
    snprintf(out->wua_error, sizeof out->wua_error, "%s", s->wua_error);
    out->wua_generation = s->wua_generation;
    out->updates_count = s->updates.count;

    out->queue_running = s->queue_running;
    out->queue_generation = s->queue_generation;
    out->job_count = s->job_count;
    for (size_t i = 0; i < s->job_count; ++i) {
        if (s->jobs[i].status == DRIVER_JOB_QUEUED) out->queued_count++;
        else if (s->jobs[i].status == DRIVER_JOB_SUCCEEDED) out->succeeded_count++;
        else if (s->jobs[i].status == DRIVER_JOB_FAILED) out->failed_count++;
    }
    out->reboot_required = s->reboot_required;
    out->has_pending_output = s->output_len > 0;
    out->is_admin = s->is_admin;
    unlock_svc(s);
}

bool drivers_service_is_busy(drivers_service *s) {
    if (!s) return false;
    lock_svc(s);
    bool busy = s->local_busy || s->local_requested ||
                s->wua_busy || s->wua_requested ||
                s->queue_running || s->output_len > 0 || s->event_count > 0;
    unlock_svc(s);
    return busy;
}

bool drivers_service_copy_devices(drivers_service *s, driver_device_list *dst) {
    if (!s || !dst) return false;
    lock_svc(s);
    bool ok = driver_device_list_copy(dst, &s->devices);
    unlock_svc(s);
    return ok;
}

bool drivers_service_copy_updates(drivers_service *s, driver_update_list *dst) {
    if (!s || !dst) return false;
    lock_svc(s);
    bool ok = driver_update_list_copy(dst, &s->updates);
    unlock_svc(s);
    return ok;
}

bool drivers_service_copy_store(drivers_service *s, driver_store_list *dst) {
    if (!s || !dst) return false;
    lock_svc(s);
    bool ok = driver_store_list_copy(dst, &s->store);
    unlock_svc(s);
    return ok;
}

void drivers_service_copy_system_info(drivers_service *s, driver_system_info *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!s) return;
    lock_svc(s);
    *out = s->sys_info;
    unlock_svc(s);
}

size_t drivers_service_copy_jobs(drivers_service *s, driver_job *out, size_t cap) {
    if (!s || !out || cap == 0) return 0;
    lock_svc(s);
    size_t n = s->job_count < cap ? s->job_count : cap;
    if (n > 0) memcpy(out, s->jobs, n * sizeof *out);
    unlock_svc(s);
    return n;
}

size_t drivers_service_drain_output(drivers_service *s, char *out, size_t cap) {
    if (!s || !out || cap == 0) return 0;
    lock_svc(s);
    size_t take = s->output_len < cap ? s->output_len : cap;
    if (take > 0) {
        size_t first = DRV_OUTPUT_RING_CAP - s->output_head;
        if (first > take) first = take;
        memcpy(out, s->output_buf + s->output_head, first);
        if (take > first) {
            memcpy(out + first, s->output_buf, take - first);
        }
        s->output_head = (s->output_head + take) % DRV_OUTPUT_RING_CAP;
        s->output_len -= take;
    }
    unlock_svc(s);
    return take;
}

bool drivers_service_pop_event(drivers_service *s, driver_job *out) {
    if (!s || !out) return false;
    lock_svc(s);
    if (s->event_count == 0) {
        unlock_svc(s);
        return false;
    }
    *out = s->events[s->event_head];
    s->event_head = (s->event_head + 1) % DRV_JOB_EVENT_CAP;
    s->event_count--;
    unlock_svc(s);
    return true;
}
