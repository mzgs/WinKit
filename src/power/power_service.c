#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <winioctl.h>
#include <initguid.h>
#include <setupapi.h>
#include <devguid.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4201)
#endif
#include <poclass.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <powrprof.h>

#include "power_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    POWER_EVENT_CAP = 32,
    POWER_ACTION_CAP = 32,
    POWER_CMD_OUT_CAP = 256 * 1024,
};

/* Standard Windows Power Subgroup & Setting GUIDs */
static const GUID k_sub_video = {
    0x7516b95fu, 0xf776u, 0x4464u,
    { 0x8cu, 0x53u, 0x06u, 0x16u, 0x7fu, 0x40u, 0xccu, 0x99u }
};
static const GUID k_set_video_idle = {
    0x3c0bc021u, 0xc8a8u, 0x4e07u,
    { 0xa9u, 0x73u, 0x6bu, 0x14u, 0xcbu, 0xcbu, 0x2bu, 0x7eu }
};

static const GUID k_sub_sleep = {
    0x238c9fa8u, 0x0aadu, 0x41edu,
    { 0x83u, 0xf4u, 0x97u, 0xbeu, 0x24u, 0x2cu, 0x8fu, 0x20u }
};
static const GUID k_set_standby_idle = {
    0x29f6c1dbu, 0x86dau, 0x48c5u,
    { 0x9fu, 0xdbu, 0xf2u, 0xb6u, 0x7bu, 0x1fu, 0x44u, 0xdau }
};

static const GUID k_sub_processor = {
    0x54533251u, 0x82beu, 0x4824u,
    { 0x96u, 0xc1u, 0x47u, 0xb6u, 0x0bu, 0x74u, 0x0du, 0x00u }
};
static const GUID k_set_proc_max = {
    0xbc5038f7u, 0x23e0u, 0x4960u,
    { 0x96u, 0xdau, 0x33u, 0xabu, 0xafu, 0x59u, 0x35u, 0xecu }
};
static const GUID k_set_proc_min = {
    0x893dee8eu, 0x2befu, 0x41e0u,
    { 0x89u, 0xc6u, 0xb5u, 0x5du, 0x09u, 0x29u, 0x96u, 0x4cu }
};
static const GUID k_set_proc_boost = {
    0xbe337238u, 0x0d82u, 0x4146u,
    { 0xa9u, 0x60u, 0x4fu, 0x37u, 0x49u, 0xd4u, 0x70u, 0xc7u }
};

static const GUID k_sub_buttons = {
    0x4f971e89u, 0xeebdu, 0x4455u,
    { 0xa8u, 0xdeu, 0x9eu, 0x59u, 0x04u, 0x0eu, 0x73u, 0x47u }
};
static const GUID k_set_lid_action = {
    0x5ca83367u, 0x6e45u, 0x459fu,
    { 0xa2u, 0x7bu, 0x47u, 0x6bu, 0x1du, 0x01u, 0xc9u, 0x36u }
};

typedef enum {
    PWR_ACT_NONE = 0,
    PWR_ACT_ACTIVATE_PLAN,
    PWR_ACT_DELETE_PLAN,
    PWR_ACT_UNLOCK_ULTIMATE,
    PWR_ACT_SET_HIBERNATION,
    PWR_ACT_APPLY_SETTINGS,
    PWR_ACT_BATTERY_REPORT,
    PWR_ACT_DISARM_WAKE_DEVICE,
} power_action_kind;

typedef struct {
    power_action_kind kind;
    char label[160];
    char guid[48];
    char name[256];
    bool flag;
    power_plan_settings settings;
} power_action;

struct power_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;
    char settings_dir[1024];

    HANDLE ev_work;
    HANDLE th_worker;

    bool scan_plans_req;
    bool scan_battery_req;
    bool scan_wake_req;

    bool hibernation_supported;
    bool hibernation_enabled;
    uint64_t hiberfile_bytes;

    bool plans_busy;
    bool plans_loaded;
    uint64_t plans_gen;
    char plans_error[256];

    bool battery_busy;
    bool battery_loaded;
    uint64_t battery_gen;
    char battery_error[256];

    bool wake_busy;
    bool wake_loaded;
    uint64_t wake_gen;
    char wake_error[256];
    bool requests_requires_admin;

    power_plan_list plans;
    power_plan_settings settings;
    power_battery_info battery;
    power_lastwake_info lastwake;
    power_request_list requests;
    power_waketimer_list timers;
    power_wake_device_list wake_devices;

    power_action actions[POWER_ACTION_CAP];
    size_t action_head;
    size_t action_count;
    bool action_busy;
    char active_action_label[160];

    power_event events[POWER_EVENT_CAP];
    size_t event_head;
    size_t event_count;

    char last_battery_report_path[1024];
    bool report_pending_open;
};

/* ---------------- UTF-8 / Wide / GUID Helpers ---------------- */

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

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

static void trim_inplace(char *s) {
    if (!s) return;
    char *p = s;
    while (*p && isspace((unsigned char)*p)) ++p;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
}

static void format_win32_error(DWORD err, char *out, size_t cap) {
    if (!out || cap == 0) return;
    wchar_t wbuf[256] = { 0 };
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, err, 0, wbuf, (DWORD)(sizeof wbuf / sizeof wbuf[0]), NULL);
    if (n > 0) {
        wide_to_utf8(wbuf, out, cap);
        trim_inplace(out);
        for (char *p = out; *p; ++p) {
            if (*p == '\r' || *p == '\n') *p = ' ';
        }
        return;
    }
    snprintf(out, cap, "Windows error %lu", (unsigned long)err);
}

static power_guid win_guid_to_power_guid(const GUID *g) {
    power_guid out;
    out.data1 = (uint32_t)g->Data1;
    out.data2 = (uint16_t)g->Data2;
    out.data3 = (uint16_t)g->Data3;
    memcpy(out.data4, g->Data4, 8);
    return out;
}

static GUID power_guid_to_win_guid(const power_guid *g) {
    GUID out;
    out.Data1 = (unsigned long)g->data1;
    out.Data2 = (unsigned short)g->data2;
    out.Data3 = (unsigned short)g->data3;
    memcpy(out.Data4, g->data4, 8);
    return out;
}

static bool ensure_dir_recursive_w(const wchar_t *dir) {
    if (!dir || !dir[0]) return false;
    DWORD attr = GetFileAttributesW(dir);
    if (attr != INVALID_FILE_ATTRIBUTES) return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;

    wchar_t copy[1024] = { 0 };
    wcsncpy(copy, dir, (sizeof copy / sizeof copy[0]) - 1);
    wchar_t *slash = wcsrchr(copy, L'\\');
    if (slash && slash != copy && !(slash == copy + 2 && copy[1] == L':')) {
        *slash = L'\0';
        if (!ensure_dir_recursive_w(copy)) return false;
    }
    if (CreateDirectoryW(dir, NULL)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

static void push_event(power_service *svc, power_event_level level, const char *msg) {
    if (!svc || !msg) return;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count >= POWER_EVENT_CAP) {
        svc->event_head = (svc->event_head + 1) % POWER_EVENT_CAP;
        svc->event_count--;
    }
    size_t idx = (svc->event_head + svc->event_count) % POWER_EVENT_CAP;
    svc->events[idx].level = level;
    snprintf(svc->events[idx].message, sizeof svc->events[idx].message, "%s", msg);
    svc->event_count++;
    LeaveCriticalSection(&svc->mu);
}

/* ---------------- Hidden powercfg.exe Runner ---------------- */

static bool run_powercfg_capture(const char *args_utf8, char *out_utf8, size_t out_cap, DWORD *exit_code_out) {
    if (out_utf8 && out_cap > 0) out_utf8[0] = '\0';
    if (exit_code_out) *exit_code_out = 1;

    wchar_t sysdir[MAX_PATH] = { 0 };
    UINT slen = GetSystemDirectoryW(sysdir, (UINT)(sizeof sysdir / sizeof sysdir[0]));
    if (slen == 0 || slen >= MAX_PATH) return false;

    wchar_t *wargs = utf8_to_wide_alloc(args_utf8 ? args_utf8 : "");
    if (!wargs) return false;

    size_t cmd_cap = (size_t)slen + wcslen(wargs) + 32;
    wchar_t *wcmd = calloc(cmd_cap, sizeof(wchar_t));
    if (!wcmd) {
        free(wargs);
        return false;
    }
    _snwprintf(wcmd, cmd_cap - 1, L"\"%ls\\powercfg.exe\" %ls", sysdir, wargs);
    free(wargs);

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
    BOOL ok = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(wcmd);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return false;
    }

    size_t raw_cap = (out_utf8 && out_cap > 0) ? (out_cap < POWER_CMD_OUT_CAP ? out_cap : POWER_CMD_OUT_CAP) : 4096;
    char *raw = malloc(raw_cap);
    size_t raw_used = 0;

    char tmp[4096];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(rd, tmp, sizeof tmp, &got, NULL) || got == 0) break;
        if (raw && raw_used + 1 < raw_cap) {
            size_t copy = (size_t)got;
            if (raw_used + copy >= raw_cap) copy = (raw_cap - 1) - raw_used;
            memcpy(raw + raw_used, tmp, copy);
            raw_used += copy;
        }
    }
    if (raw) raw[raw_used] = '\0';

    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (exit_code_out) *exit_code_out = code;

    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (out_utf8 && out_cap > 0 && raw && raw_used > 0) {
        /* powercfg outputs console OEM codepage text; convert cleanly to UTF-8. */
        UINT cp = GetOEMCP();
        int wlen = MultiByteToWideChar(cp, 0, raw, (int)raw_used, NULL, 0);
        if (wlen > 0) {
            wchar_t *wbuf = malloc(((size_t)wlen + 1) * sizeof(wchar_t));
            if (wbuf) {
                if (MultiByteToWideChar(cp, 0, raw, (int)raw_used, wbuf, wlen) > 0) {
                    wbuf[wlen] = L'\0';
                    wide_to_utf8(wbuf, out_utf8, out_cap);
                }
                free(wbuf);
            }
        }
        if (!out_utf8[0]) {
            size_t copy = raw_used < out_cap - 1 ? raw_used : out_cap - 1;
            memcpy(out_utf8, raw, copy);
            out_utf8[copy] = '\0';
        }
    }

    free(raw);
    return true;
}

/* ---------------- Native PowrProf Queries ---------------- */

static void read_power_friendly_name(const GUID *scheme, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    DWORD cb = 0;
    DWORD r = PowerReadFriendlyName(NULL, scheme, NULL, NULL, NULL, &cb);
    if ((r != ERROR_SUCCESS && r != ERROR_MORE_DATA) || cb == 0 || cb > 32768) return;
    UCHAR *buf = calloc((size_t)cb + sizeof(wchar_t), 1);
    if (!buf) return;
    if (PowerReadFriendlyName(NULL, scheme, NULL, NULL, buf, &cb) == ERROR_SUCCESS) {
        wide_to_utf8((const wchar_t *)buf, out, cap);
        trim_inplace(out);
    }
    free(buf);
}

static void read_power_description(const GUID *scheme, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    DWORD cb = 0;
    DWORD r = PowerReadDescription(NULL, scheme, NULL, NULL, NULL, &cb);
    if ((r != ERROR_SUCCESS && r != ERROR_MORE_DATA) || cb == 0 || cb > 32768) return;
    UCHAR *buf = calloc((size_t)cb + sizeof(wchar_t), 1);
    if (!buf) return;
    if (PowerReadDescription(NULL, scheme, NULL, NULL, buf, &cb) == ERROR_SUCCESS) {
        wide_to_utf8((const wchar_t *)buf, out, cap);
        trim_inplace(out);
    }
    free(buf);
}

static void query_hibernation_state(bool *supported_out, bool *enabled_out, uint64_t *hiberfile_bytes_out) {
    bool supported = false;
    bool enabled = false;
    uint64_t file_bytes = 0;

    SYSTEM_POWER_CAPABILITIES spc;
    memset(&spc, 0, sizeof spc);
    if (GetPwrCapabilities(&spc)) {
        supported = (spc.SystemS4 != FALSE);
        enabled = (spc.HiberFilePresent != FALSE);
    }

    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Power",
                      0, KEY_READ | KEY_WOW64_64KEY, &h) == ERROR_SUCCESS) {
        DWORD val = 0, type = 0, sz = sizeof val;
        if (RegQueryValueExW(h, L"HibernateEnabled", NULL, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS &&
            type == REG_DWORD) {
            enabled = (val != 0);
        }
        RegCloseKey(h);
    }

    if (enabled) {
        wchar_t sysdir[MAX_PATH] = { 0 };
        if (GetSystemDirectoryW(sysdir, (UINT)(sizeof sysdir / sizeof sysdir[0])) >= 2 &&
            sysdir[1] == L':') {
            wchar_t hiber_path[32];
            _snwprintf(hiber_path, (sizeof hiber_path / sizeof hiber_path[0]) - 1,
                       L"%lc:\\hiberfil.sys", sysdir[0]);
            hiber_path[(sizeof hiber_path / sizeof hiber_path[0]) - 1] = L'\0';
            WIN32_FILE_ATTRIBUTE_DATA fad;
            memset(&fad, 0, sizeof fad);
            if (GetFileAttributesExW(hiber_path, GetFileExInfoStandard, &fad)) {
                file_bytes = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
            }
        }
    }

    if (supported_out) *supported_out = supported;
    if (enabled_out) *enabled_out = enabled;
    if (hiberfile_bytes_out) *hiberfile_bytes_out = file_bytes;
}

static void query_active_plan_settings(const GUID *active_scheme, const char *scheme_guid_str,
                                       const char *scheme_name, power_plan_settings *out) {
    memset(out, 0, sizeof *out);
    if (!active_scheme) return;

    out->valid = true;
    snprintf(out->scheme_guid, sizeof out->scheme_guid, "%s", scheme_guid_str ? scheme_guid_str : "");
    snprintf(out->scheme_name, sizeof out->scheme_name, "%s", scheme_name ? scheme_name : "");

    DWORD ac = 0, dc = 0;

    if (PowerReadACValueIndex(NULL, active_scheme, &k_sub_video, &k_set_video_idle, &ac) == ERROR_SUCCESS &&
        PowerReadDCValueIndex(NULL, active_scheme, &k_sub_video, &k_set_video_idle, &dc) == ERROR_SUCCESS) {
        out->has_display_timeout = true;
        out->display_timeout_ac_min = power_seconds_to_minutes((uint32_t)ac);
        out->display_timeout_dc_min = power_seconds_to_minutes((uint32_t)dc);
    }

    if (PowerReadACValueIndex(NULL, active_scheme, &k_sub_sleep, &k_set_standby_idle, &ac) == ERROR_SUCCESS &&
        PowerReadDCValueIndex(NULL, active_scheme, &k_sub_sleep, &k_set_standby_idle, &dc) == ERROR_SUCCESS) {
        out->has_sleep_timeout = true;
        out->sleep_timeout_ac_min = power_seconds_to_minutes((uint32_t)ac);
        out->sleep_timeout_dc_min = power_seconds_to_minutes((uint32_t)dc);
    }

    if (PowerReadACValueIndex(NULL, active_scheme, &k_sub_processor, &k_set_proc_max, &ac) == ERROR_SUCCESS &&
        PowerReadDCValueIndex(NULL, active_scheme, &k_sub_processor, &k_set_proc_max, &dc) == ERROR_SUCCESS) {
        out->has_cpu_max = true;
        out->cpu_max_ac_pct = ac > 100u ? 100u : (uint32_t)ac;
        out->cpu_max_dc_pct = dc > 100u ? 100u : (uint32_t)dc;
    }

    if (PowerReadACValueIndex(NULL, active_scheme, &k_sub_processor, &k_set_proc_min, &ac) == ERROR_SUCCESS &&
        PowerReadDCValueIndex(NULL, active_scheme, &k_sub_processor, &k_set_proc_min, &dc) == ERROR_SUCCESS) {
        out->has_cpu_min = true;
        out->cpu_min_ac_pct = ac > 100u ? 100u : (uint32_t)ac;
        out->cpu_min_dc_pct = dc > 100u ? 100u : (uint32_t)dc;
    }

    if (PowerReadACValueIndex(NULL, active_scheme, &k_sub_processor, &k_set_proc_boost, &ac) == ERROR_SUCCESS &&
        PowerReadDCValueIndex(NULL, active_scheme, &k_sub_processor, &k_set_proc_boost, &dc) == ERROR_SUCCESS) {
        out->has_boost_mode = true;
        out->boost_mode_ac = (uint32_t)ac;
        out->boost_mode_dc = (uint32_t)dc;
    }

    if (PowerReadACValueIndex(NULL, active_scheme, &k_sub_buttons, &k_set_lid_action, &ac) == ERROR_SUCCESS &&
        PowerReadDCValueIndex(NULL, active_scheme, &k_sub_buttons, &k_set_lid_action, &dc) == ERROR_SUCCESS) {
        out->has_lid_action = true;
        out->lid_action_ac = ac > 3u ? 1u : (uint32_t)ac;
        out->lid_action_dc = dc > 3u ? 1u : (uint32_t)dc;
    }
}

static bool scan_plans_native(power_plan_list *plans_out, power_plan_settings *settings_out,
                              bool *hiber_sup_out, bool *hiber_en_out, uint64_t *hiber_bytes_out,
                              char *err_out, size_t err_cap) {
    power_plan_list_clear(plans_out);
    memset(settings_out, 0, sizeof *settings_out);
    if (err_out && err_cap) err_out[0] = '\0';

    query_hibernation_state(hiber_sup_out, hiber_en_out, hiber_bytes_out);

    GUID *active_guid = NULL;
    DWORD ar = PowerGetActiveScheme(NULL, &active_guid);
    if (ar != ERROR_SUCCESS || !active_guid) {
        format_win32_error(ar, err_out, err_cap);
        if (active_guid) LocalFree(active_guid);
        return false;
    }

    power_guid active_pg = win_guid_to_power_guid(active_guid);
    char active_guid_str[48] = { 0 };
    power_format_guid(&active_pg, active_guid_str, sizeof active_guid_str);
    char active_name[160] = { 0 };

    for (ULONG idx = 0; idx < 256; ++idx) {
        GUID scheme;
        memset(&scheme, 0, sizeof scheme);
        DWORD cb = sizeof scheme;
        DWORD er = PowerEnumerate(NULL, NULL, NULL, ACCESS_SCHEME, idx, (UCHAR *)&scheme, &cb);
        if (er == ERROR_NO_MORE_ITEMS) break;
        if (er != ERROR_SUCCESS) {
            if (idx == 0) format_win32_error(er, err_out, err_cap);
            break;
        }

        power_plan_item item;
        memset(&item, 0, sizeof item);
        power_guid pg = win_guid_to_power_guid(&scheme);
        power_format_guid(&pg, item.guid, sizeof item.guid);
        read_power_friendly_name(&scheme, item.name, sizeof item.name);
        if (!item.name[0]) snprintf(item.name, sizeof item.name, "Power Plan");
        read_power_description(&scheme, item.description, sizeof item.description);
        item.is_active = power_guid_equals(&pg, &active_pg);
        item.is_builtin = power_is_builtin_scheme_guid(item.guid);
        item.is_ultimate = power_is_ultimate_scheme(item.guid, item.name);

        if (item.is_active) {
            snprintf(active_name, sizeof active_name, "%s", item.name);
        }
        power_plan_list_push(plans_out, &item);
    }

    if (!active_name[0]) {
        read_power_friendly_name(active_guid, active_name, sizeof active_name);
    }
    query_active_plan_settings(active_guid, active_guid_str, active_name, settings_out);

    LocalFree(active_guid);
    return true;
}

/* ---------------- Native Hardware Battery Query ---------------- */

static bool query_battery_string_ioctl(HANDLE hbat, ULONG tag, BATTERY_QUERY_INFORMATION_LEVEL level,
                                       char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    BATTERY_QUERY_INFORMATION bqi;
    memset(&bqi, 0, sizeof bqi);
    bqi.BatteryTag = tag;
    bqi.InformationLevel = level;

    wchar_t wbuf[MAX_BATTERY_STRING_SIZE] = { 0 };
    DWORD ret = 0;
    if (!DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_INFORMATION,
                         &bqi, sizeof bqi,
                         wbuf, sizeof wbuf - sizeof(wchar_t),
                         &ret, NULL) || ret == 0) {
        return false;
    }
    wbuf[MAX_BATTERY_STRING_SIZE - 1] = L'\0';
    wide_to_utf8(wbuf, out, cap);
    trim_inplace(out);
    return out[0] != '\0';
}

bool power_query_battery_health(power_battery_info *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);

    SYSTEM_POWER_STATUS sps;
    memset(&sps, 0, sizeof sps);
    bool have_sps = (GetSystemPowerStatus(&sps) != FALSE);
    if (have_sps) {
        if (sps.ACLineStatus == 1) out->ac_status = POWER_AC_ONLINE;
        else if (sps.ACLineStatus == 0) out->ac_status = POWER_AC_OFFLINE;
        else out->ac_status = POWER_AC_UNKNOWN;
        out->battery_saver_on = (sps.SystemStatusFlag != 0);
    }

    HDEVINFO hdev = SetupDiGetClassDevsW(&GUID_DEVCLASS_BATTERY, NULL, NULL,
                                         DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hdev == INVALID_HANDLE_VALUE) {
        power_compute_battery_metrics(out);
        return false;
    }

    uint64_t sum_design = 0;
    uint64_t sum_full = 0;
    uint64_t sum_current = 0;
    int64_t sum_rate = 0;
    bool any_current = false;
    bool any_rate = false;
    bool any_relative = false;
    uint32_t max_est_sec = 0;
    bool any_est = false;

    for (DWORD idx = 0; idx < 16; ++idx) {
        SP_DEVICE_INTERFACE_DATA did;
        memset(&did, 0, sizeof did);
        did.cbSize = sizeof did;
        if (!SetupDiEnumDeviceInterfaces(hdev, NULL, &GUID_DEVCLASS_BATTERY, idx, &did)) {
            break;
        }

        DWORD cb_req = 0;
        SetupDiGetDeviceInterfaceDetailW(hdev, &did, NULL, 0, &cb_req, NULL);
        if (cb_req == 0 || cb_req > 65536) continue;

        PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail = calloc(1, cb_req);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        if (!SetupDiGetDeviceInterfaceDetailW(hdev, &did, detail, cb_req, &cb_req, NULL)) {
            free(detail);
            continue;
        }

        HANDLE hbat = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hbat == INVALID_HANDLE_VALUE) {
            hbat = CreateFileW(detail->DevicePath, GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        }
        free(detail);
        if (hbat == INVALID_HANDLE_VALUE) continue;

        ULONG wait_ms = 0;
        ULONG tag = BATTERY_TAG_INVALID;
        DWORD ret = 0;
        if (!DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_TAG,
                             &wait_ms, sizeof wait_ms,
                             &tag, sizeof tag,
                             &ret, NULL) || tag == BATTERY_TAG_INVALID) {
            CloseHandle(hbat);
            continue;
        }

        BATTERY_QUERY_INFORMATION bqi;
        memset(&bqi, 0, sizeof bqi);
        bqi.BatteryTag = tag;
        bqi.InformationLevel = BatteryInformation;

        BATTERY_INFORMATION bi;
        memset(&bi, 0, sizeof bi);
        if (!DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_INFORMATION,
                             &bqi, sizeof bqi,
                             &bi, sizeof bi,
                             &ret, NULL)) {
            CloseHandle(hbat);
            continue;
        }

        /* Skip non-system or short-term UPS batteries */
        if ((bi.Capabilities & BATTERY_SYSTEM_BATTERY) == 0 ||
            (bi.Capabilities & BATTERY_IS_SHORT_TERM) != 0) {
            CloseHandle(hbat);
            continue;
        }

        out->present = true;
        out->battery_count++;

        if ((bi.Capabilities & BATTERY_CAPACITY_RELATIVE) != 0) {
            any_relative = true;
        }
        if (bi.DesignedCapacity != BATTERY_UNKNOWN_CAPACITY) {
            sum_design += (uint64_t)bi.DesignedCapacity;
        }
        if (bi.FullChargedCapacity != BATTERY_UNKNOWN_CAPACITY) {
            sum_full += (uint64_t)bi.FullChargedCapacity;
        }

        if (bi.CycleCount > 0) {
            if (!out->has_cycle_count || bi.CycleCount > out->cycle_count) {
                out->cycle_count = (uint32_t)bi.CycleCount;
                out->has_cycle_count = true;
            }
        }

        if (!out->chemistry_raw[0]) {
            char chem[5] = { 0 };
            memcpy(chem, bi.Chemistry, 4);
            chem[4] = '\0';
            snprintf(out->chemistry_raw, sizeof out->chemistry_raw, "%s", chem);
        }

        if (!out->name[0]) {
            query_battery_string_ioctl(hbat, tag, BatteryDeviceName, out->name, sizeof out->name);
        }
        if (!out->manufacturer[0]) {
            query_battery_string_ioctl(hbat, tag, BatteryManufactureName,
                                       out->manufacturer, sizeof out->manufacturer);
        }
        if (!out->serial_number[0]) {
            query_battery_string_ioctl(hbat, tag, BatterySerialNumber,
                                       out->serial_number, sizeof out->serial_number);
        }

        /* Live status: capacity, voltage, rate, state flags */
        BATTERY_WAIT_STATUS bws;
        memset(&bws, 0, sizeof bws);
        bws.BatteryTag = tag;
        BATTERY_STATUS bs;
        memset(&bs, 0, sizeof bs);
        if (DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_STATUS,
                            &bws, sizeof bws,
                            &bs, sizeof bs,
                            &ret, NULL)) {
            if (bs.PowerState & BATTERY_POWER_ON_LINE) out->ac_status = POWER_AC_ONLINE;
            if (bs.PowerState & BATTERY_CHARGING)      out->is_charging = true;
            if (bs.PowerState & BATTERY_DISCHARGING)   out->is_discharging = true;
            if (bs.PowerState & BATTERY_CRITICAL)      out->is_critical = true;

            if (bs.Capacity != BATTERY_UNKNOWN_CAPACITY) {
                sum_current += (uint64_t)bs.Capacity;
                any_current = true;
            }
            if (bs.Voltage != BATTERY_UNKNOWN_VOLTAGE && bs.Voltage > 0 && !out->has_voltage) {
                out->voltage_mv = (uint32_t)bs.Voltage;
                out->has_voltage = true;
            }
            if ((ULONG)bs.Rate != BATTERY_UNKNOWN_RATE) {
                sum_rate += (int64_t)bs.Rate;
                any_rate = true;
            }
        }

        /* Estimated time remaining */
        bqi.InformationLevel = BatteryEstimatedTime;
        bqi.AtRate = 0;
        ULONG est_sec = BATTERY_UNKNOWN_TIME;
        if (DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_INFORMATION,
                            &bqi, sizeof bqi,
                            &est_sec, sizeof est_sec,
                            &ret, NULL) &&
            est_sec != BATTERY_UNKNOWN_TIME && est_sec > 0) {
            if (est_sec > max_est_sec) max_est_sec = (uint32_t)est_sec;
            any_est = true;
        }

        CloseHandle(hbat);
    }

    SetupDiDestroyDeviceInfoList(hdev);

    out->capacity_relative = any_relative;
    out->design_capacity_mwh = sum_design > UINT32_MAX ? UINT32_MAX : (uint32_t)sum_design;
    out->full_charged_capacity_mwh = sum_full > UINT32_MAX ? UINT32_MAX : (uint32_t)sum_full;

    if (any_current) {
        out->has_current_charge = true;
        out->current_charge_mwh = sum_current > UINT32_MAX ? UINT32_MAX : (uint32_t)sum_current;
    }
    if (any_rate) {
        out->has_rate = true;
        if (sum_rate > INT32_MAX) sum_rate = INT32_MAX;
        if (sum_rate < INT32_MIN) sum_rate = INT32_MIN;
        out->rate_mw = (int32_t)sum_rate;
    }
    if (any_est) {
        out->has_estimated_time = true;
        out->estimated_seconds = max_est_sec;
    }

    /* Fallbacks from GetSystemPowerStatus when IOCTL fields are unknown */
    if (have_sps && out->present) {
        if (sps.BatteryLifePercent <= 100 && !out->has_current_charge) {
            out->charge_pct = (float)sps.BatteryLifePercent;
            out->has_charge_pct = true;
        }
        if (!out->has_estimated_time && out->is_discharging &&
            sps.BatteryLifeTime != (DWORD)-1 && sps.BatteryLifeTime > 0) {
            out->estimated_seconds = (uint32_t)sps.BatteryLifeTime;
            out->has_estimated_time = true;
        }
    }

    power_compute_battery_metrics(out);
    return out->present;
}

/* ---------------- Sleep & Wake Diagnostics Scan ---------------- */

static bool scan_wake_diagnostics(power_lastwake_info *lw_out,
                                  power_request_list *reqs_out,
                                  power_waketimer_list *timers_out,
                                  power_wake_device_list *devs_out,
                                  bool *reqs_admin_out,
                                  char *err_out, size_t err_cap) {
    memset(lw_out, 0, sizeof *lw_out);
    power_request_list_clear(reqs_out);
    power_waketimer_list_clear(timers_out);
    power_wake_device_list_clear(devs_out);
    if (reqs_admin_out) *reqs_admin_out = false;
    if (err_out && err_cap) err_out[0] = '\0';

    char *buf = malloc(POWER_CMD_OUT_CAP);
    if (!buf) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Out of memory running powercfg.");
        return false;
    }

    DWORD code = 0;
    bool any_ok = false;

    if (run_powercfg_capture("/lastwake", buf, POWER_CMD_OUT_CAP, &code)) {
        power_parse_lastwake(buf, lw_out);
        any_ok = true;
    }

    if (run_powercfg_capture("/requests", buf, POWER_CMD_OUT_CAP, &code)) {
        bool need_admin = false;
        power_parse_requests(buf, reqs_out, &need_admin);
        if (code != 0 && reqs_out->count == 0 && !need_admin && !app_is_process_elevated()) {
            need_admin = true;
        }
        if (reqs_admin_out) *reqs_admin_out = need_admin;
        any_ok = true;
    }

    if (run_powercfg_capture("/waketimers", buf, POWER_CMD_OUT_CAP, &code)) {
        power_parse_waketimers(buf, timers_out);
        any_ok = true;
    }

    if (run_powercfg_capture("/devicequery wake_armed", buf, POWER_CMD_OUT_CAP, &code)) {
        power_parse_wake_armed(buf, devs_out);
        any_ok = true;
    }

    free(buf);
    if (!any_ok && err_out && err_cap) {
        snprintf(err_out, err_cap, "Could not execute powercfg.exe.");
    }
    return any_ok;
}

/* ---------------- Mutation Executors ---------------- */

static void exec_activate_plan(power_service *svc, const power_action *act) {
    power_guid pg;
    if (!power_parse_guid(act->guid, &pg)) {
        push_event(svc, POWER_EVENT_ERROR, "Invalid power plan GUID.");
        return;
    }
    GUID g = power_guid_to_win_guid(&pg);
    DWORD r = PowerSetActiveScheme(NULL, &g);
    bool ok = (r == ERROR_SUCCESS);

    char msg[256];
    if (ok) {
        snprintf(msg, sizeof msg, "Activated power plan \"%s\".",
                 act->name[0] ? act->name : act->guid);
        push_event(svc, POWER_EVENT_OK, msg);
    } else {
        char err[160];
        format_win32_error(r, err, sizeof err);
        snprintf(msg, sizeof msg, "Could not activate power plan: %s", err);
        push_event(svc, POWER_EVENT_ERROR, msg);
    }

    char detail[256];
    snprintf(detail, sizeof detail, "%s (%s)", act->name[0] ? act->name : "Power Plan", act->guid);
    winkit_history_record("Power", "power", "Activated power plan", detail,
                          "Switch back in Power Plans tab", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_plans_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_delete_plan(power_service *svc, const power_action *act) {
    if (power_is_builtin_scheme_guid(act->guid)) {
        push_event(svc, POWER_EVENT_WARN, "Built-in Windows power plans cannot be deleted.");
        return;
    }
    power_guid pg;
    if (!power_parse_guid(act->guid, &pg)) {
        push_event(svc, POWER_EVENT_ERROR, "Invalid power plan GUID.");
        return;
    }

    GUID *active = NULL;
    if (PowerGetActiveScheme(NULL, &active) == ERROR_SUCCESS && active) {
        power_guid apg = win_guid_to_power_guid(active);
        LocalFree(active);
        if (power_guid_equals(&pg, &apg)) {
            push_event(svc, POWER_EVENT_WARN, "Cannot delete the currently active power plan.");
            return;
        }
    }

    GUID g = power_guid_to_win_guid(&pg);
    DWORD r = PowerDeleteScheme(NULL, &g);
    bool ok = (r == ERROR_SUCCESS);

    char msg[256];
    if (ok) {
        snprintf(msg, sizeof msg, "Deleted custom power plan \"%s\".",
                 act->name[0] ? act->name : act->guid);
        push_event(svc, POWER_EVENT_OK, msg);
    } else {
        char err[160];
        format_win32_error(r, err, sizeof err);
        snprintf(msg, sizeof msg, "Could not delete power plan: %s", err);
        push_event(svc, POWER_EVENT_ERROR, msg);
    }

    char detail[256];
    snprintf(detail, sizeof detail, "%s (%s)", act->name[0] ? act->name : "Custom Plan", act->guid);
    winkit_history_record("Power", "power", "Deleted power plan", detail,
                          "Deleted custom power scheme", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_plans_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_unlock_ultimate(power_service *svc) {
    char out[2048] = { 0 };
    DWORD code = 1;
    bool ran = run_powercfg_capture("-duplicatescheme e9a42b02-d5df-448d-aa00-03f14749eb61",
                                    out, sizeof out, &code);
    bool ok = ran && (code == 0);

    if (ok) {
        push_event(svc, POWER_EVENT_OK, "Unlocked Ultimate Performance power plan.");
    } else {
        trim_inplace(out);
        char msg[256];
        snprintf(msg, sizeof msg, "Could not unlock Ultimate Performance%s%s",
                 out[0] ? ": " : ".", out[0] ? out : "");
        push_event(svc, POWER_EVENT_ERROR, msg);
    }

    winkit_history_record("Power", "power", "Unlocked Ultimate Performance plan",
                          "e9a42b02-d5df-448d-aa00-03f14749eb61",
                          "Delete custom scheme in Power Plans tab if unneeded", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_plans_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_set_hibernation(power_service *svc, bool enabled) {
    char out[2048] = { 0 };
    DWORD code = 1;
    bool ran = run_powercfg_capture(enabled ? "/hibernate on" : "/hibernate off",
                                    out, sizeof out, &code);
    bool ok = ran && (code == 0);

    if (ok) {
        push_event(svc, POWER_EVENT_OK,
                   enabled ? "Hibernation enabled." : "Hibernation disabled (hiberfil.sys removed).");
    } else {
        trim_inplace(out);
        char msg[256];
        if (!svc->is_admin) {
            snprintf(msg, sizeof msg, "Administrator privileges are required to toggle Hibernation.");
        } else {
            snprintf(msg, sizeof msg, "Could not %s Hibernation%s%s",
                     enabled ? "enable" : "disable",
                     out[0] ? ": " : ".", out[0] ? out : "");
        }
        push_event(svc, POWER_EVENT_ERROR, msg);
    }

    winkit_history_record("Power", "power",
                          enabled ? "Enabled Hibernation" : "Disabled Hibernation",
                          enabled ? "powercfg /hibernate on" : "powercfg /hibernate off",
                          enabled ? "Run powercfg /hibernate off to revert"
                                  : "Run powercfg /hibernate on to revert",
                          ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_plans_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_apply_settings(power_service *svc, const power_action *act) {
    const power_plan_settings *d = &act->settings;
    power_guid pg;
    GUID scheme;
    if (d->scheme_guid[0] && power_parse_guid(d->scheme_guid, &pg)) {
        scheme = power_guid_to_win_guid(&pg);
    } else {
        GUID *active = NULL;
        if (PowerGetActiveScheme(NULL, &active) != ERROR_SUCCESS || !active) {
            push_event(svc, POWER_EVENT_ERROR, "Could not resolve active power plan.");
            return;
        }
        scheme = *active;
        LocalFree(active);
    }

    DWORD first_err = ERROR_SUCCESS;
    int written = 0;

    if (d->has_display_timeout) {
        DWORD ac_sec = (DWORD)power_minutes_to_seconds(d->display_timeout_ac_min);
        DWORD dc_sec = (DWORD)power_minutes_to_seconds(d->display_timeout_dc_min);
        DWORD r1 = PowerWriteACValueIndex(NULL, &scheme, &k_sub_video, &k_set_video_idle, ac_sec);
        DWORD r2 = PowerWriteDCValueIndex(NULL, &scheme, &k_sub_video, &k_set_video_idle, dc_sec);
        if (r1 == ERROR_SUCCESS && r2 == ERROR_SUCCESS) written++;
        else if (first_err == ERROR_SUCCESS) first_err = (r1 != ERROR_SUCCESS) ? r1 : r2;
    }

    if (d->has_sleep_timeout) {
        DWORD ac_sec = (DWORD)power_minutes_to_seconds(d->sleep_timeout_ac_min);
        DWORD dc_sec = (DWORD)power_minutes_to_seconds(d->sleep_timeout_dc_min);
        DWORD r1 = PowerWriteACValueIndex(NULL, &scheme, &k_sub_sleep, &k_set_standby_idle, ac_sec);
        DWORD r2 = PowerWriteDCValueIndex(NULL, &scheme, &k_sub_sleep, &k_set_standby_idle, dc_sec);
        if (r1 == ERROR_SUCCESS && r2 == ERROR_SUCCESS) written++;
        else if (first_err == ERROR_SUCCESS) first_err = (r1 != ERROR_SUCCESS) ? r1 : r2;
    }

    if (d->has_cpu_max) {
        uint32_t max_ac = d->cpu_max_ac_pct < 50u ? 50u : (d->cpu_max_ac_pct > 100u ? 100u : d->cpu_max_ac_pct);
        uint32_t max_dc = d->cpu_max_dc_pct < 50u ? 50u : (d->cpu_max_dc_pct > 100u ? 100u : d->cpu_max_dc_pct);
        DWORD r1 = PowerWriteACValueIndex(NULL, &scheme, &k_sub_processor, &k_set_proc_max, (DWORD)max_ac);
        DWORD r2 = PowerWriteDCValueIndex(NULL, &scheme, &k_sub_processor, &k_set_proc_max, (DWORD)max_dc);
        if (r1 == ERROR_SUCCESS && r2 == ERROR_SUCCESS) written++;
        else if (first_err == ERROR_SUCCESS) first_err = (r1 != ERROR_SUCCESS) ? r1 : r2;
    }

    if (d->has_cpu_min) {
        uint32_t min_ac = d->cpu_min_ac_pct > 100u ? 100u : d->cpu_min_ac_pct;
        uint32_t min_dc = d->cpu_min_dc_pct > 100u ? 100u : d->cpu_min_dc_pct;
        if (d->has_cpu_max) {
            uint32_t max_ac = d->cpu_max_ac_pct < 50u ? 50u : (d->cpu_max_ac_pct > 100u ? 100u : d->cpu_max_ac_pct);
            uint32_t max_dc = d->cpu_max_dc_pct < 50u ? 50u : (d->cpu_max_dc_pct > 100u ? 100u : d->cpu_max_dc_pct);
            if (min_ac > max_ac) min_ac = max_ac;
            if (min_dc > max_dc) min_dc = max_dc;
        }
        DWORD r1 = PowerWriteACValueIndex(NULL, &scheme, &k_sub_processor, &k_set_proc_min, (DWORD)min_ac);
        DWORD r2 = PowerWriteDCValueIndex(NULL, &scheme, &k_sub_processor, &k_set_proc_min, (DWORD)min_dc);
        if (r1 == ERROR_SUCCESS && r2 == ERROR_SUCCESS) written++;
        else if (first_err == ERROR_SUCCESS) first_err = (r1 != ERROR_SUCCESS) ? r1 : r2;
    }

    if (d->has_boost_mode) {
        DWORD r1 = PowerWriteACValueIndex(NULL, &scheme, &k_sub_processor, &k_set_proc_boost, (DWORD)d->boost_mode_ac);
        DWORD r2 = PowerWriteDCValueIndex(NULL, &scheme, &k_sub_processor, &k_set_proc_boost, (DWORD)d->boost_mode_dc);
        if (r1 == ERROR_SUCCESS && r2 == ERROR_SUCCESS) written++;
        else if (first_err == ERROR_SUCCESS) first_err = (r1 != ERROR_SUCCESS) ? r1 : r2;
    }

    if (d->has_lid_action) {
        DWORD lid_ac = d->lid_action_ac > 3u ? 1u : (DWORD)d->lid_action_ac;
        DWORD lid_dc = d->lid_action_dc > 3u ? 1u : (DWORD)d->lid_action_dc;
        DWORD r1 = PowerWriteACValueIndex(NULL, &scheme, &k_sub_buttons, &k_set_lid_action, lid_ac);
        DWORD r2 = PowerWriteDCValueIndex(NULL, &scheme, &k_sub_buttons, &k_set_lid_action, lid_dc);
        if (r1 == ERROR_SUCCESS && r2 == ERROR_SUCCESS) written++;
        else if (first_err == ERROR_SUCCESS) first_err = (r1 != ERROR_SUCCESS) ? r1 : r2;
    }

    DWORD apply_r = PowerSetActiveScheme(NULL, &scheme);
    if (first_err == ERROR_SUCCESS && apply_r != ERROR_SUCCESS) {
        first_err = apply_r;
    }

    bool ok = (first_err == ERROR_SUCCESS && written > 0);
    if (ok) {
        char msg[256];
        snprintf(msg, sizeof msg, "Applied settings to \"%s\".",
                 d->scheme_name[0] ? d->scheme_name : "active power plan");
        push_event(svc, POWER_EVENT_OK, msg);
    } else {
        char err[160];
        format_win32_error(first_err, err, sizeof err);
        char msg[256];
        snprintf(msg, sizeof msg, "Could not apply power settings: %s", err);
        push_event(svc, POWER_EVENT_ERROR, msg);
    }

    char detail[256];
    snprintf(detail, sizeof detail,
             "%s — Display %u/%u min, Sleep %u/%u min, CPU %u-%u%% AC / %u-%u%% DC",
             d->scheme_name[0] ? d->scheme_name : d->scheme_guid,
             (unsigned)d->display_timeout_ac_min, (unsigned)d->display_timeout_dc_min,
             (unsigned)d->sleep_timeout_ac_min, (unsigned)d->sleep_timeout_dc_min,
             (unsigned)d->cpu_min_ac_pct, (unsigned)d->cpu_max_ac_pct,
             (unsigned)d->cpu_min_dc_pct, (unsigned)d->cpu_max_dc_pct);
    winkit_history_record("Power", "power", "Updated active power plan settings", detail,
                          "Re-adjust values in Power Plans tab", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_plans_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_battery_report(power_service *svc) {
    char out_path[1024] = { 0 };
    if (svc->settings_dir[0]) {
        wchar_t *wdir = utf8_to_wide_alloc(svc->settings_dir);
        if (wdir) {
            ensure_dir_recursive_w(wdir);
            free(wdir);
        }
        size_t dlen = strlen(svc->settings_dir);
        bool has_sep = (dlen > 0 && (svc->settings_dir[dlen - 1] == '\\' || svc->settings_dir[dlen - 1] == '/'));
        snprintf(out_path, sizeof out_path, "%s%sbattery-report.html",
                 svc->settings_dir, has_sep ? "" : "\\");
    } else {
        wchar_t wtmp[MAX_PATH] = { 0 };
        DWORD n = GetTempPathW((DWORD)(sizeof wtmp / sizeof wtmp[0]), wtmp);
        if (n > 0 && n < MAX_PATH) {
            char tmp_utf8[512] = { 0 };
            wide_to_utf8(wtmp, tmp_utf8, sizeof tmp_utf8);
            snprintf(out_path, sizeof out_path, "%swinkit-battery-report.html", tmp_utf8);
        } else {
            snprintf(out_path, sizeof out_path, "battery-report.html");
        }
    }

    char args[1200];
    snprintf(args, sizeof args, "/batteryreport /output \"%s\"", out_path);

    char cmd_out[2048] = { 0 };
    DWORD code = 1;
    bool ran = run_powercfg_capture(args, cmd_out, sizeof cmd_out, &code);
    bool ok = ran && (code == 0);

    if (ok) {
        EnterCriticalSection(&svc->mu);
        snprintf(svc->last_battery_report_path, sizeof svc->last_battery_report_path, "%s", out_path);
        svc->report_pending_open = true;
        LeaveCriticalSection(&svc->mu);
        push_event(svc, POWER_EVENT_OK, "Generated Windows HTML Battery Report — opening in browser.");
    } else {
        trim_inplace(cmd_out);
        char msg[256];
        snprintf(msg, sizeof msg, "Could not generate battery report%s%s",
                 cmd_out[0] ? ": " : ".", cmd_out[0] ? cmd_out : "");
        push_event(svc, POWER_EVENT_ERROR, msg);
    }

    winkit_history_record("Power", "power", "Generated Windows Battery Report", out_path,
                          "HTML report file saved on disk", ok);
}

static void exec_disarm_wake_device(power_service *svc, const power_action *act) {
    if (!power_is_safe_device_name(act->name)) {
        push_event(svc, POWER_EVENT_ERROR, "Invalid wake device name.");
        return;
    }

    char args[512];
    snprintf(args, sizeof args, "/devicedisablewake \"%s\"", act->name);
    char cmd_out[2048] = { 0 };
    DWORD code = 1;
    bool ran = run_powercfg_capture(args, cmd_out, sizeof cmd_out, &code);
    bool ok = ran && (code == 0);

    if (ok) {
        char msg[256];
        snprintf(msg, sizeof msg, "Disarmed wake capability for \"%s\".", act->name);
        push_event(svc, POWER_EVENT_OK, msg);
    } else {
        trim_inplace(cmd_out);
        char msg[256];
        if (!svc->is_admin) {
            snprintf(msg, sizeof msg, "Administrator privileges are required to disarm wake devices.");
        } else {
            snprintf(msg, sizeof msg, "Could not disarm \"%s\"%s%s",
                     act->name, cmd_out[0] ? ": " : ".", cmd_out[0] ? cmd_out : "");
        }
        push_event(svc, POWER_EVENT_ERROR, msg);
    }

    char undo[160];
    snprintf(undo, sizeof undo, "Re-enable via: powercfg /deviceenablewake \"%s\"", act->name);
    winkit_history_record("Power", "power", "Disarmed wake-capable device", act->name, undo, ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_wake_req = true;
    LeaveCriticalSection(&svc->mu);
}

/* ---------------- Worker Thread ---------------- */

static DWORD WINAPI power_worker_proc(LPVOID param) {
    power_service *svc = (power_service *)param;

    for (;;) {
        WaitForSingleObject(svc->ev_work, INFINITE);

        for (;;) {
            bool do_shutdown = false;
            bool do_plans = false;
            bool do_battery = false;
            bool do_wake = false;
            bool do_action = false;
            power_action act;
            memset(&act, 0, sizeof act);

            EnterCriticalSection(&svc->mu);
            do_shutdown = svc->shutdown;
            if (!do_shutdown) {
                if (svc->action_count > 0) {
                    act = svc->actions[svc->action_head];
                    svc->action_head = (svc->action_head + 1) % POWER_ACTION_CAP;
                    svc->action_count--;
                    svc->action_busy = true;
                    snprintf(svc->active_action_label, sizeof svc->active_action_label, "%s", act.label);
                    do_action = true;
                } else if (svc->scan_plans_req) {
                    svc->scan_plans_req = false;
                    svc->plans_busy = true;
                    do_plans = true;
                } else if (svc->scan_battery_req) {
                    svc->scan_battery_req = false;
                    svc->battery_busy = true;
                    do_battery = true;
                } else if (svc->scan_wake_req) {
                    svc->scan_wake_req = false;
                    svc->wake_busy = true;
                    do_wake = true;
                }
            }
            LeaveCriticalSection(&svc->mu);

            if (do_shutdown) return 0;
            if (!do_action && !do_plans && !do_battery && !do_wake) break;

            if (do_action) {
                switch (act.kind) {
                case PWR_ACT_ACTIVATE_PLAN:
                    exec_activate_plan(svc, &act);
                    break;
                case PWR_ACT_DELETE_PLAN:
                    exec_delete_plan(svc, &act);
                    break;
                case PWR_ACT_UNLOCK_ULTIMATE:
                    exec_unlock_ultimate(svc);
                    break;
                case PWR_ACT_SET_HIBERNATION:
                    exec_set_hibernation(svc, act.flag);
                    break;
                case PWR_ACT_APPLY_SETTINGS:
                    exec_apply_settings(svc, &act);
                    break;
                case PWR_ACT_BATTERY_REPORT:
                    exec_battery_report(svc);
                    break;
                case PWR_ACT_DISARM_WAKE_DEVICE:
                    exec_disarm_wake_device(svc, &act);
                    break;
                default:
                    break;
                }
                EnterCriticalSection(&svc->mu);
                svc->action_busy = false;
                svc->active_action_label[0] = '\0';
                LeaveCriticalSection(&svc->mu);
                continue;
            }

            if (do_plans) {
                power_plan_list tmp_plans;
                power_plan_list_init(&tmp_plans);
                power_plan_settings tmp_settings;
                bool h_sup = false, h_en = false;
                uint64_t h_bytes = 0;
                char err[256] = { 0 };
                bool ok = scan_plans_native(&tmp_plans, &tmp_settings, &h_sup, &h_en, &h_bytes,
                                            err, sizeof err);

                EnterCriticalSection(&svc->mu);
                if (ok) {
                    power_plan_list_copy(&tmp_plans, &svc->plans);
                    svc->settings = tmp_settings;
                    svc->hibernation_supported = h_sup;
                    svc->hibernation_enabled = h_en;
                    svc->hiberfile_bytes = h_bytes;
                    svc->plans_error[0] = '\0';
                    svc->plans_loaded = true;
                } else {
                    snprintf(svc->plans_error, sizeof svc->plans_error, "%s",
                             err[0] ? err : "Could not enumerate Windows power plans.");
                }
                svc->plans_busy = false;
                svc->plans_gen++;
                LeaveCriticalSection(&svc->mu);

                power_plan_list_free(&tmp_plans);
                continue;
            }

            if (do_battery) {
                power_battery_info tmp_bat;
                (void)power_query_battery_health(&tmp_bat);

                EnterCriticalSection(&svc->mu);
                svc->battery = tmp_bat;
                svc->battery_error[0] = '\0';
                svc->battery_loaded = true;
                svc->battery_busy = false;
                svc->battery_gen++;
                LeaveCriticalSection(&svc->mu);
                continue;
            }

            if (do_wake) {
                power_lastwake_info tmp_lw;
                power_request_list tmp_reqs;
                power_waketimer_list tmp_timers;
                power_wake_device_list tmp_devs;
                power_request_list_init(&tmp_reqs);
                power_waketimer_list_init(&tmp_timers);
                power_wake_device_list_init(&tmp_devs);
                bool reqs_admin = false;
                char err[256] = { 0 };

                bool ok = scan_wake_diagnostics(&tmp_lw, &tmp_reqs, &tmp_timers, &tmp_devs,
                                                &reqs_admin, err, sizeof err);

                EnterCriticalSection(&svc->mu);
                if (ok) {
                    svc->lastwake = tmp_lw;
                    power_request_list_copy(&tmp_reqs, &svc->requests);
                    power_waketimer_list_copy(&tmp_timers, &svc->timers);
                    power_wake_device_list_copy(&tmp_devs, &svc->wake_devices);
                    svc->requests_requires_admin = reqs_admin;
                    svc->wake_error[0] = '\0';
                    svc->wake_loaded = true;
                } else {
                    snprintf(svc->wake_error, sizeof svc->wake_error, "%s",
                             err[0] ? err : "Could not query sleep and wake diagnostics.");
                }
                svc->wake_busy = false;
                svc->wake_gen++;
                LeaveCriticalSection(&svc->mu);

                power_request_list_free(&tmp_reqs);
                power_waketimer_list_free(&tmp_timers);
                power_wake_device_list_free(&tmp_devs);
                continue;
            }
        }
    }
}

static bool ensure_worker_started_locked(power_service *svc) {
    if (!svc || svc->shutdown) return false;
    if (svc->th_worker) return true;
    svc->th_worker = CreateThread(NULL, 0, power_worker_proc, svc, 0, NULL);
    return svc->th_worker != NULL;
}

static bool enqueue_action(power_service *svc, const power_action *act) {
    if (!svc || !act) return false;
    bool ok = false;
    EnterCriticalSection(&svc->mu);
    if (!svc->shutdown && svc->action_count < POWER_ACTION_CAP && ensure_worker_started_locked(svc)) {
        size_t idx = (svc->action_head + svc->action_count) % POWER_ACTION_CAP;
        svc->actions[idx] = *act;
        svc->action_count++;
        SetEvent(svc->ev_work);
        ok = true;
    }
    LeaveCriticalSection(&svc->mu);
    return ok;
}

/* ---------------- Public Service API ---------------- */

power_service *power_service_create(const char *settings_dir) {
    power_service *svc = calloc(1, sizeof *svc);
    if (!svc) return NULL;

    InitializeCriticalSection(&svc->mu);
    svc->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!svc->ev_work) {
        DeleteCriticalSection(&svc->mu);
        free(svc);
        return NULL;
    }

    svc->is_admin = app_is_process_elevated();
    if (settings_dir && settings_dir[0]) {
        snprintf(svc->settings_dir, sizeof svc->settings_dir, "%s", settings_dir);
    }

    power_plan_list_init(&svc->plans);
    power_request_list_init(&svc->requests);
    power_waketimer_list_init(&svc->timers);
    power_wake_device_list_init(&svc->wake_devices);
    return svc;
}

void power_service_destroy(power_service *svc) {
    if (!svc) return;

    HANDLE th = NULL;
    EnterCriticalSection(&svc->mu);
    svc->shutdown = true;
    th = svc->th_worker;
    svc->th_worker = NULL;
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);

    if (th) {
        WaitForSingleObject(th, 10000);
        CloseHandle(th);
    }
    if (svc->ev_work) CloseHandle(svc->ev_work);

    power_plan_list_free(&svc->plans);
    power_request_list_free(&svc->requests);
    power_waketimer_list_free(&svc->timers);
    power_wake_device_list_free(&svc->wake_devices);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void power_service_get_status(power_service *svc, power_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!svc) return;

    EnterCriticalSection(&svc->mu);
    out->is_admin = svc->is_admin;
    out->hibernation_supported = svc->hibernation_supported;
    out->hibernation_enabled = svc->hibernation_enabled;
    out->hiberfile_bytes = svc->hiberfile_bytes;

    out->plans_busy = svc->plans_busy || svc->scan_plans_req;
    out->plans_loaded = svc->plans_loaded;
    out->plans_gen = svc->plans_gen;
    snprintf(out->plans_error, sizeof out->plans_error, "%s", svc->plans_error);

    out->battery_busy = svc->battery_busy || svc->scan_battery_req;
    out->battery_loaded = svc->battery_loaded;
    out->battery_gen = svc->battery_gen;
    snprintf(out->battery_error, sizeof out->battery_error, "%s", svc->battery_error);

    out->wake_busy = svc->wake_busy || svc->scan_wake_req;
    out->wake_loaded = svc->wake_loaded;
    out->wake_gen = svc->wake_gen;
    snprintf(out->wake_error, sizeof out->wake_error, "%s", svc->wake_error);
    out->requests_requires_admin = svc->requests_requires_admin;

    out->action_busy = svc->action_busy;
    out->queued_actions = svc->action_count;
    snprintf(out->active_action_label, sizeof out->active_action_label, "%s", svc->active_action_label);
    snprintf(out->last_battery_report_path, sizeof out->last_battery_report_path, "%s",
             svc->last_battery_report_path);
    LeaveCriticalSection(&svc->mu);
}

bool power_service_is_busy(power_service *svc) {
    if (!svc) return false;
    EnterCriticalSection(&svc->mu);
    bool busy = svc->plans_busy || svc->scan_plans_req ||
                svc->battery_busy || svc->scan_battery_req ||
                svc->wake_busy || svc->scan_wake_req ||
                svc->action_busy || svc->action_count > 0;
    LeaveCriticalSection(&svc->mu);
    return busy;
}

void power_service_request_scan_plans(power_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    if (!svc->shutdown && ensure_worker_started_locked(svc)) {
        svc->scan_plans_req = true;
        SetEvent(svc->ev_work);
    }
    LeaveCriticalSection(&svc->mu);
}

void power_service_request_scan_battery(power_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    if (!svc->shutdown && ensure_worker_started_locked(svc)) {
        svc->scan_battery_req = true;
        SetEvent(svc->ev_work);
    }
    LeaveCriticalSection(&svc->mu);
}

void power_service_request_scan_wake(power_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    if (!svc->shutdown && ensure_worker_started_locked(svc)) {
        svc->scan_wake_req = true;
        SetEvent(svc->ev_work);
    }
    LeaveCriticalSection(&svc->mu);
}

void power_service_request_scan_all(power_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    if (!svc->shutdown && ensure_worker_started_locked(svc)) {
        svc->scan_plans_req = true;
        svc->scan_battery_req = true;
        svc->scan_wake_req = true;
        SetEvent(svc->ev_work);
    }
    LeaveCriticalSection(&svc->mu);
}

bool power_service_copy_plans(power_service *svc, power_plan_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = power_plan_list_copy(&svc->plans, out);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool power_service_copy_settings(power_service *svc, power_plan_settings *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    *out = svc->settings;
    LeaveCriticalSection(&svc->mu);
    return true;
}

bool power_service_copy_battery(power_service *svc, power_battery_info *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    *out = svc->battery;
    LeaveCriticalSection(&svc->mu);
    return true;
}

bool power_service_copy_wake(power_service *svc,
                             power_lastwake_info *lastwake_out,
                             power_request_list *requests_out,
                             power_waketimer_list *timers_out,
                             power_wake_device_list *devices_out) {
    if (!svc) return false;
    bool ok = true;
    EnterCriticalSection(&svc->mu);
    if (lastwake_out) *lastwake_out = svc->lastwake;
    if (requests_out) ok = power_request_list_copy(&svc->requests, requests_out) && ok;
    if (timers_out) ok = power_waketimer_list_copy(&svc->timers, timers_out) && ok;
    if (devices_out) ok = power_wake_device_list_copy(&svc->wake_devices, devices_out) && ok;
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool power_service_pop_event(power_service *svc, power_event *out) {
    if (!svc || !out) return false;
    bool has = false;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count > 0) {
        *out = svc->events[svc->event_head];
        svc->event_head = (svc->event_head + 1) % POWER_EVENT_CAP;
        svc->event_count--;
        has = true;
    }
    LeaveCriticalSection(&svc->mu);
    return has;
}

bool power_service_consume_open_report(power_service *svc, char *path_out, size_t cap) {
    if (path_out && cap) path_out[0] = '\0';
    if (!svc) return false;
    bool open_now = false;
    EnterCriticalSection(&svc->mu);
    if (svc->report_pending_open && svc->last_battery_report_path[0]) {
        svc->report_pending_open = false;
        if (path_out && cap) {
            snprintf(path_out, cap, "%s", svc->last_battery_report_path);
        }
        open_now = true;
    }
    LeaveCriticalSection(&svc->mu);
    return open_now;
}

bool power_service_activate_plan(power_service *svc, const char *guid_str, const char *plan_name) {
    if (!svc || !guid_str || !guid_str[0]) return false;
    power_action act;
    memset(&act, 0, sizeof act);
    act.kind = PWR_ACT_ACTIVATE_PLAN;
    snprintf(act.guid, sizeof act.guid, "%s", guid_str);
    snprintf(act.name, sizeof act.name, "%s", plan_name ? plan_name : "");
    snprintf(act.label, sizeof act.label, "Activating %s",
             (plan_name && plan_name[0]) ? plan_name : "power plan");
    return enqueue_action(svc, &act);
}

bool power_service_delete_plan(power_service *svc, const char *guid_str, const char *plan_name) {
    if (!svc || !guid_str || !guid_str[0]) return false;
    power_action act;
    memset(&act, 0, sizeof act);
    act.kind = PWR_ACT_DELETE_PLAN;
    snprintf(act.guid, sizeof act.guid, "%s", guid_str);
    snprintf(act.name, sizeof act.name, "%s", plan_name ? plan_name : "");
    snprintf(act.label, sizeof act.label, "Deleting %s",
             (plan_name && plan_name[0]) ? plan_name : "power plan");
    return enqueue_action(svc, &act);
}

bool power_service_unlock_ultimate_plan(power_service *svc) {
    if (!svc) return false;
    power_action act;
    memset(&act, 0, sizeof act);
    act.kind = PWR_ACT_UNLOCK_ULTIMATE;
    snprintf(act.label, sizeof act.label, "Unlocking Ultimate Performance plan");
    return enqueue_action(svc, &act);
}

bool power_service_set_hibernation(power_service *svc, bool enabled) {
    if (!svc) return false;
    power_action act;
    memset(&act, 0, sizeof act);
    act.kind = PWR_ACT_SET_HIBERNATION;
    act.flag = enabled;
    snprintf(act.label, sizeof act.label, "%s Hibernation", enabled ? "Enabling" : "Disabling");
    return enqueue_action(svc, &act);
}

bool power_service_apply_plan_settings(power_service *svc, const power_plan_settings *desired) {
    if (!svc || !desired) return false;
    power_action act;
    memset(&act, 0, sizeof act);
    act.kind = PWR_ACT_APPLY_SETTINGS;
    act.settings = *desired;
    snprintf(act.label, sizeof act.label, "Applying power plan settings");
    return enqueue_action(svc, &act);
}

bool power_service_generate_battery_report(power_service *svc) {
    if (!svc) return false;
    power_action act;
    memset(&act, 0, sizeof act);
    act.kind = PWR_ACT_BATTERY_REPORT;
    snprintf(act.label, sizeof act.label, "Generating Windows Battery Report");
    return enqueue_action(svc, &act);
}

bool power_service_disarm_wake_device(power_service *svc, const char *device_name) {
    if (!svc || !power_is_safe_device_name(device_name)) return false;
    power_action act;
    memset(&act, 0, sizeof act);
    act.kind = PWR_ACT_DISARM_WAKE_DEVICE;
    snprintf(act.name, sizeof act.name, "%s", device_name);
    snprintf(act.label, sizeof act.label, "Disarming wake device");
    return enqueue_action(svc, &act);
}

bool power_service_write_utf8_file(const char *path, const char *content) {
    if (!path || !path[0] || !content) return false;
    wchar_t *wpath = utf8_to_wide_alloc(path);
    if (!wpath) return false;
    FILE *fp = _wfopen(wpath, L"wb");
    free(wpath);
    if (!fp) return false;
    size_t len = strlen(content);
    bool ok = (len == 0) || (fwrite(content, 1, len, fp) == len);
    if (fclose(fp) != 0) ok = false;
    return ok;
}
