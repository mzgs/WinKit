#define COBJMACROS
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0601
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4201)
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <powrprof.h>
#include <oleauto.h>
#include <wbemidl.h>
#include <netfw.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <propsys.h>
#include <physicalmonitorenumerationapi.h>
#include <highlevelmonitorconfigurationapi.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include "quicksettings_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"
#include <math.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Explicit COM / Power / Property GUIDs ---------------- */

static const CLSID k_clsid_mmdevice_enum = {
    0xbcde0395u, 0xe52fu, 0x467cu,
    { 0x8eu, 0x3du, 0xc4u, 0x57u, 0x92u, 0x91u, 0x69u, 0x2eu }
};

static const IID k_iid_mmdevice_enum = {
    0xa95664d2u, 0x9614u, 0x4f35u,
    { 0xa7u, 0x46u, 0xdeu, 0x8du, 0xb6u, 0x36u, 0x17u, 0xe6u }
};

static const IID k_iid_audio_endpoint_vol = {
    0x5cdf2c82u, 0x841eu, 0x4546u,
    { 0x97u, 0x22u, 0x0cu, 0xf7u, 0x40u, 0x78u, 0x22u, 0x9au }
};

static const PROPERTYKEY k_pkey_device_friendly_name = {
    { 0xa45c254eu, 0xdf1cu, 0x4efdu,
      { 0x80u, 0x20u, 0x67u, 0xd1u, 0x46u, 0xa8u, 0x50u, 0xe0u } },
    14
};

static const GUID k_guid_video_subgroup = {
    0x7516b95fu, 0xf776u, 0x4464u,
    { 0x8cu, 0x53u, 0x06u, 0x16u, 0x7fu, 0x40u, 0xccu, 0x99u }
};

static const GUID k_guid_video_powerdown = {
    0x3c0bc021u, 0xc8a8u, 0x4e07u,
    { 0xa9u, 0x73u, 0x6bu, 0x14u, 0xcbu, 0xcbu, 0x2bu, 0x7eu }
};

static const GUID k_guid_sleep_subgroup = {
    0x238c9fa8u, 0x0aadu, 0x41edu,
    { 0x83u, 0xf4u, 0x97u, 0xbeu, 0x24u, 0x2cu, 0x8fu, 0x20u }
};

static const GUID k_guid_standby_timeout = {
    0x29f6c1dbu, 0x86dau, 0x48c5u,
    { 0x9fu, 0xdbu, 0xf2u, 0xb6u, 0x7bu, 0x1fu, 0x44u, 0xdau }
};

static const CLSID k_clsid_netfw_rule = {
    0x2c5bc43eu, 0x3369u, 0x4c33u,
    { 0xabu, 0x0cu, 0xbeu, 0x94u, 0x69u, 0x67u, 0x7au, 0xf4u }
};

static const IID k_iid_netfw_rule = {
    0xaf230d27u, 0xbabau, 0x4e42u,
    { 0xacu, 0xedu, 0xf5u, 0x24u, 0xf2u, 0x2cu, 0xfcu, 0xe2u }
};

/* ---------------- Internal Service Structures ---------------- */

enum {
    QS_CMD_QUEUE_CAP = 64,
    QS_EVENT_CAP = 24,
};

typedef enum {
    QS_CMD_SET_AUDIO_OUT_MUTE = 0,
    QS_CMD_SET_AUDIO_IN_MUTE,
    QS_CMD_SET_APPS_DARK,
    QS_CMD_SET_SYSTEM_DARK,
    QS_CMD_SET_BOTH_DARK,
    QS_CMD_SET_TRANSPARENCY,
    QS_CMD_SET_ACCENT_TASKBAR,
    QS_CMD_SET_ACCENT_TITLEBARS,
    QS_CMD_SET_ANIMATIONS,
    QS_CMD_SET_POWER_PLAN,
    QS_CMD_SET_KEEP_AWAKE,
    QS_CMD_SET_SCREEN_TIMEOUT,
    QS_CMD_SET_SLEEP_TIMEOUT,
    QS_CMD_SET_FAST_STARTUP,
    QS_CMD_SET_HIBERNATION,
    QS_CMD_SET_TASKBAR_CENTER,
    QS_CMD_SET_TASKBAR_SEARCH,
    QS_CMD_SET_TASKBAR_AUTOHIDE,
    QS_CMD_SET_TASKBAR_SECONDS,
    QS_CMD_SET_TASKBAR_END_TASK,
    QS_CMD_SET_SHOW_FILE_EXT,
    QS_CMD_SET_SHOW_HIDDEN,
    QS_CMD_SET_SHOW_PROTECTED,
    QS_CMD_SET_SHOW_DESKTOP_ICONS,
    QS_CMD_SET_EXPLORER_COMPACT,
    QS_CMD_SET_MOUSE_ACCEL,
    QS_CMD_SET_MOUSE_SWAP,
    QS_CMD_SET_WINDOW_SNAPPING,
    QS_CMD_SET_CLIPBOARD_HISTORY,
    QS_CMD_SET_PRTSC_SNIP,
    QS_CMD_SET_NUMLOCK_STARTUP,
    QS_CMD_SET_NOTIFICATIONS,
    QS_CMD_SET_LOCKSCREEN_NOTIFS,
    QS_CMD_SET_GAME_MODE,
    QS_CMD_SET_STORAGE_SENSE,
    QS_CMD_SET_DEV_MODE,
    QS_CMD_SET_RDP,
    QS_CMD_SET_RDP_NLA,
    QS_CMD_SET_RDP_PORT,
    QS_CMD_SET_ANTIVIRUS,
    QS_CMD_SET_LONG_PATHS,
    QS_CMD_RUN_ACTION,
} qs_cmd_kind;

typedef struct {
    qs_cmd_kind kind;
    bool bval;
    bool bval2;
    int ival;
    uint32_t uval;
    char text1[128];
    char text2[128];
    uint64_t seq;
} qs_cmd;

struct qs_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;

    HANDLE ev_work;
    HANDLE th_worker;

    bool scan_requested;
    bool scan_busy;
    bool loaded;
    bool action_busy;

    uint64_t generation;
    uint64_t submitted_seq;
    uint64_t completed_seq;

    /* Coalesced slider slots */
    bool dirty_audio_out_vol;
    int target_audio_out_vol;
    uint64_t seq_audio_out_vol;

    bool dirty_audio_in_vol;
    int target_audio_in_vol;
    uint64_t seq_audio_in_vol;

    bool dirty_brightness;
    int target_brightness;
    uint64_t seq_brightness;

    bool dirty_mouse_speed;
    int target_mouse_speed;
    uint64_t seq_mouse_speed;

    bool dirty_scroll_lines;
    int target_scroll_lines;
    uint64_t seq_scroll_lines;

    /* Discrete command ring */
    qs_cmd cmds[QS_CMD_QUEUE_CAP];
    size_t cmd_head;
    size_t cmd_count;

    /* Live snapshot */
    qs_snapshot snap;

    /* Worker-owned Keep Awake state */
    bool worker_keep_awake;
    bool worker_keep_display;
    qs_brightness_backend worker_brightness_backend;

    /* Toast event ring */
    qs_event events[QS_EVENT_CAP];
    size_t event_head;
    size_t event_count;
};

static void lock_svc(qs_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(qs_service *s) { LeaveCriticalSection(&s->mu); }

static void push_event_locked(qs_service *s, qs_event_level level, const char *msg) {
    if (!s || !msg || !msg[0]) return;
    if (s->event_count >= QS_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % QS_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % QS_EVENT_CAP;
    s->events[idx].level = level;
    snprintf(s->events[idx].message, sizeof s->events[idx].message, "%s", msg);
    s->event_count++;
}

static void push_event(qs_service *s, qs_event_level level, const char *msg) {
    lock_svc(s);
    push_event_locked(s, level, msg);
    unlock_svc(s);
}

/* ---------------- UTF-8 / Wide String Helpers ---------------- */

static wchar_t *utf8_to_wide_alloc(const char *s) {
    if (!s) return NULL;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc((size_t)n * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) {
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

static void format_guid_str(const GUID *g, char *out, size_t cap) {
    if (!g || !out || cap == 0) return;
    snprintf(out, cap,
             "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             (unsigned long)g->Data1, (unsigned)g->Data2, (unsigned)g->Data3,
             (unsigned)g->Data4[0], (unsigned)g->Data4[1],
             (unsigned)g->Data4[2], (unsigned)g->Data4[3],
             (unsigned)g->Data4[4], (unsigned)g->Data4[5],
             (unsigned)g->Data4[6], (unsigned)g->Data4[7]);
}

static bool parse_guid_str(const char *s, GUID *out) {
    if (!s || !out) return false;
    unsigned long d1 = 0;
    unsigned d2 = 0, d3 = 0;
    unsigned d4[8] = { 0 };
    if (sscanf(s, "%8lx-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x",
               &d1, &d2, &d3,
               &d4[0], &d4[1], &d4[2], &d4[3], &d4[4], &d4[5], &d4[6], &d4[7]) != 11) {
        return false;
    }
    out->Data1 = (DWORD)d1;
    out->Data2 = (WORD)d2;
    out->Data3 = (WORD)d3;
    for (int i = 0; i < 8; ++i) out->Data4[i] = (BYTE)d4[i];
    return true;
}

/* ---------------- Registry Helpers ---------------- */

static bool reg_read_dword(HKEY root, const wchar_t *subkey, const wchar_t *name, DWORD *out) {
    if (!subkey || !name || !out) return false;
    HKEY h = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) {
        return false;
    }
    DWORD val = 0, type = 0, sz = sizeof val;
    bool ok = (RegQueryValueExW(h, name, NULL, &type, (LPBYTE)&val, &sz) == ERROR_SUCCESS &&
               type == REG_DWORD);
    RegCloseKey(h);
    if (ok) *out = val;
    return ok;
}

static bool reg_write_dword(HKEY root, const wchar_t *subkey, const wchar_t *name, DWORD val) {
    if (!subkey || !name) return false;
    HKEY h = NULL;
    LONG r = RegCreateKeyExW(root, subkey, 0, NULL, 0,
                             KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
    if (r != ERROR_SUCCESS) return false;
    r = RegSetValueExW(h, name, 0, REG_DWORD, (const BYTE *)&val, sizeof val);
    RegCloseKey(h);
    return r == ERROR_SUCCESS;
}

static bool reg_read_sz(HKEY root, const wchar_t *subkey, const wchar_t *name,
                        char *out, size_t cap) {
    if (!subkey || !name || !out || cap == 0) return false;
    out[0] = '\0';
    HKEY h = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ | KEY_WOW64_64KEY, &h) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t wbuf[256] = { 0 };
    DWORD type = 0, sz = sizeof wbuf - sizeof(wchar_t);
    bool ok = (RegQueryValueExW(h, name, NULL, &type, (LPBYTE)wbuf, &sz) == ERROR_SUCCESS &&
               (type == REG_SZ || type == REG_EXPAND_SZ));
    RegCloseKey(h);
    if (ok) wide_to_utf8(wbuf, out, cap);
    return ok;
}

static bool reg_write_sz(HKEY root, const wchar_t *subkey, const wchar_t *name,
                         const char *val_utf8) {
    if (!subkey || !name || !val_utf8) return false;
    wchar_t *wval = utf8_to_wide_alloc(val_utf8);
    if (!wval) return false;
    HKEY h = NULL;
    LONG r = RegCreateKeyExW(root, subkey, 0, NULL, 0,
                             KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
    if (r != ERROR_SUCCESS) {
        free(wval);
        return false;
    }
    DWORD bytes = (DWORD)((wcslen(wval) + 1) * sizeof(wchar_t));
    r = RegSetValueExW(h, name, 0, REG_SZ, (const BYTE *)wval, bytes);
    RegCloseKey(h);
    free(wval);
    return r == ERROR_SUCCESS;
}

static bool reg_delete_value(HKEY root, const wchar_t *subkey, const wchar_t *name) {
    if (!subkey || !name) return false;
    HKEY h = NULL;
    LONG r = RegOpenKeyExW(root, subkey, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &h);
    if (r != ERROR_SUCCESS) return false;
    r = RegDeleteValueW(h, name);
    RegCloseKey(h);
    return r == ERROR_SUCCESS;
}

/* ---------------- Broadcast & Shell Refresh Helpers ---------------- */

static void broadcast_setting_change(const wchar_t *area) {
    DWORD_PTR res = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                        (LPARAM)area, SMTO_ABORTIFHUNG, 500, &res);
}

static BOOL CALLBACK refresh_explorer_window_cb(HWND hwnd, LPARAM lp) {
    (void)lp;
    wchar_t cls[64] = { 0 };
    if (GetClassNameW(hwnd, cls, (int)(sizeof cls / sizeof cls[0])) > 0) {
        if (wcscmp(cls, L"CabinetWClass") == 0 || wcscmp(cls, L"ExploreWClass") == 0) {
            PostMessageW(hwnd, WM_COMMAND, 0x7103, 0);
        }
    }
    return TRUE;
}

static void notify_explorer_settings(void) {
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    broadcast_setting_change(L"ShellState");
    broadcast_setting_change(L"TraySettings");
    EnumWindows(refresh_explorer_window_cb, 0);
}

typedef struct {
    HWND defview;
} desktop_find_ctx;

static BOOL CALLBACK find_desktop_defview_cb(HWND hwnd, LPARAM lp) {
    desktop_find_ctx *ctx = (desktop_find_ctx *)lp;
    if (ctx->defview) return FALSE;
    HWND dv = FindWindowExW(hwnd, NULL, L"SHELLDLL_DefView", NULL);
    if (dv) {
        ctx->defview = dv;
        return FALSE;
    }
    return TRUE;
}

static HWND find_desktop_defview(void) {
    HWND progman = FindWindowW(L"Progman", NULL);
    if (progman) {
        HWND dv = FindWindowExW(progman, NULL, L"SHELLDLL_DefView", NULL);
        if (dv) return dv;
    }
    desktop_find_ctx ctx = { NULL };
    EnumWindows(find_desktop_defview_cb, (LPARAM)&ctx);
    return ctx.defview;
}

/* ---------------- Hidden Process Helper ---------------- */

static bool run_hidden_cmd(const char *cmd_utf8, DWORD *exit_code_out) {
    if (exit_code_out) *exit_code_out = 1;
    wchar_t *wcmd = utf8_to_wide_alloc(cmd_utf8);
    if (!wcmd) return false;

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL ok = CreateProcessW(NULL, wcmd, NULL, NULL, FALSE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(wcmd);
    if (!ok) return false;

    WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (exit_code_out) *exit_code_out = code;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

/* ---------------- Core Audio (Output & Microphone) ---------------- */

static bool open_default_audio_endpoint(EDataFlow flow,
                                        IMMDevice **dev_out,
                                        IAudioEndpointVolume **vol_out) {
    if (dev_out) *dev_out = NULL;
    if (vol_out) *vol_out = NULL;

    IMMDeviceEnumerator *en = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_mmdevice_enum, NULL, CLSCTX_ALL,
                                  &k_iid_mmdevice_enum, (void **)&en);
    if (FAILED(hr) || !en) return false;

    IMMDevice *dev = NULL;
    ERole primary_role = (flow == eCapture) ? eCommunications : eConsole;
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, flow, primary_role, &dev);
    if (FAILED(hr) || !dev) {
        ERole fallback_role = (flow == eCapture) ? eConsole : eMultimedia;
        hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, flow, fallback_role, &dev);
    }
    IMMDeviceEnumerator_Release(en);
    if (FAILED(hr) || !dev) return false;

    IAudioEndpointVolume *vol = NULL;
    hr = IMMDevice_Activate(dev, &k_iid_audio_endpoint_vol, CLSCTX_ALL, NULL, (void **)&vol);
    if (FAILED(hr) || !vol) {
        IMMDevice_Release(dev);
        return false;
    }

    if (dev_out) *dev_out = dev;
    else IMMDevice_Release(dev);
    if (vol_out) *vol_out = vol;
    else IAudioEndpointVolume_Release(vol);
    return true;
}

static void read_audio_endpoint_state(EDataFlow flow, bool *avail_out,
                                      int *vol_pct_out, bool *muted_out,
                                      char *name_out, size_t name_cap) {
    if (avail_out) *avail_out = false;
    if (vol_pct_out) *vol_pct_out = 0;
    if (muted_out) *muted_out = false;
    if (name_out && name_cap > 0) name_out[0] = '\0';

    IMMDevice *dev = NULL;
    IAudioEndpointVolume *vol = NULL;
    if (!open_default_audio_endpoint(flow, &dev, &vol)) return;

    float scalar = 0.0f;
    BOOL muted = FALSE;
    if (SUCCEEDED(IAudioEndpointVolume_GetMasterVolumeLevelScalar(vol, &scalar)) &&
        SUCCEEDED(IAudioEndpointVolume_GetMute(vol, &muted))) {
        if (avail_out) *avail_out = true;
        if (vol_pct_out) *vol_pct_out = qs_clamp_percent((int)lroundf(scalar * 100.0f));
        if (muted_out) *muted_out = (muted != FALSE);
    }

    if (name_out && name_cap > 0) {
        IPropertyStore *props = NULL;
        if (SUCCEEDED(IMMDevice_OpenPropertyStore(dev, STGM_READ, &props)) && props) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(IPropertyStore_GetValue(props, &k_pkey_device_friendly_name, &pv))) {
                if (pv.vt == VT_LPWSTR && pv.pwszVal) {
                    wide_to_utf8(pv.pwszVal, name_out, name_cap);
                }
                PropVariantClear(&pv);
            }
            IPropertyStore_Release(props);
        }
    }

    IAudioEndpointVolume_Release(vol);
    IMMDevice_Release(dev);
}

static bool write_audio_volume(EDataFlow flow, int pct) {
    pct = qs_clamp_percent(pct);
    IAudioEndpointVolume *vol = NULL;
    if (!open_default_audio_endpoint(flow, NULL, &vol)) return false;
    HRESULT hr = IAudioEndpointVolume_SetMasterVolumeLevelScalar(vol, (float)pct / 100.0f, NULL);
    IAudioEndpointVolume_Release(vol);
    return SUCCEEDED(hr);
}

static bool write_audio_mute(EDataFlow flow, bool muted) {
    IAudioEndpointVolume *vol = NULL;
    if (!open_default_audio_endpoint(flow, NULL, &vol)) return false;
    HRESULT hr = IAudioEndpointVolume_SetMute(vol, muted ? TRUE : FALSE, NULL);
    IAudioEndpointVolume_Release(vol);
    return SUCCEEDED(hr);
}

/* ---------------- Display Brightness (WMI Internal Panel + DDC/CI) ---------------- */

static bool connect_wmi_ns(const wchar_t *ns_path, IWbemServices **svc_out) {
    if (!ns_path || !svc_out) return false;
    *svc_out = NULL;
    IWbemLocator *loc = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IWbemLocator, (void **)&loc);
    if (FAILED(hr) || !loc) return false;

    BSTR ns = SysAllocString(ns_path);
    if (!ns) {
        IWbemLocator_Release(loc);
        return false;
    }
    IWbemServices *svc = NULL;
    hr = IWbemLocator_ConnectServer(loc, ns, NULL, NULL, NULL, 0, NULL, NULL, &svc);
    SysFreeString(ns);
    IWbemLocator_Release(loc);
    if (FAILED(hr) || !svc) return false;

    (void)CoSetProxyBlanket((IUnknown *)svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL,
                            RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE,
                            NULL, EOAC_NONE);
    *svc_out = svc;
    return true;
}

static bool connect_wmi_root(IWbemServices **svc_out) {
    return connect_wmi_ns(L"ROOT\\WMI", svc_out);
}

static bool wbem_get_bool(IWbemClassObject *obj, const wchar_t *prop, bool *out) {
    if (!obj || !prop || !out) return false;
    VARIANT vt;
    VariantInit(&vt);
    bool ok = false;
    if (SUCCEEDED(IWbemClassObject_Get(obj, prop, 0, &vt, NULL, NULL))) {
        if (vt.vt == VT_BOOL) {
            *out = (vt.boolVal != VARIANT_FALSE);
            ok = true;
        }
    }
    VariantClear(&vt);
    return ok;
}

static bool wbem_get_u32(IWbemClassObject *obj, const wchar_t *prop, uint32_t *out) {
    if (!obj || !prop || !out) return false;
    VARIANT vt;
    VariantInit(&vt);
    bool ok = false;
    if (SUCCEEDED(IWbemClassObject_Get(obj, prop, 0, &vt, NULL, NULL))) {
        if (vt.vt == VT_UI4) {
            *out = (uint32_t)vt.ulVal;
            ok = true;
        } else if (vt.vt == VT_I4) {
            *out = (uint32_t)vt.lVal;
            ok = true;
        } else if (vt.vt == VT_UI2) {
            *out = (uint32_t)vt.uiVal;
            ok = true;
        } else if (vt.vt == VT_I2) {
            *out = (uint32_t)vt.iVal;
            ok = true;
        } else if (vt.vt == VT_UI1) {
            *out = (uint32_t)vt.bVal;
            ok = true;
        }
    }
    VariantClear(&vt);
    return ok;
}

static bool wmi_read_brightness(int *level_out) {
    if (!level_out) return false;
    IWbemServices *svc = NULL;
    if (!connect_wmi_root(&svc)) return false;

    BSTR lang = SysAllocString(L"WQL");
    BSTR query = SysAllocString(L"SELECT CurrentBrightness FROM WmiMonitorBrightness");
    bool ok = false;
    if (lang && query) {
        IEnumWbemClassObject *en = NULL;
        HRESULT hr = IWbemServices_ExecQuery(
            svc, lang, query,
            WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
            NULL, &en);
        if (SUCCEEDED(hr) && en) {
            IWbemClassObject *obj = NULL;
            ULONG got = 0;
            if (SUCCEEDED(IEnumWbemClassObject_Next(en, 1500, 1, &obj, &got)) && got == 1 && obj) {
                VARIANT vt;
                VariantInit(&vt);
                if (SUCCEEDED(IWbemClassObject_Get(obj, L"CurrentBrightness", 0, &vt, NULL, NULL))) {
                    int val = -1;
                    if (vt.vt == VT_UI1) val = (int)vt.bVal;
                    else if (vt.vt == VT_I4) val = (int)vt.lVal;
                    else if (vt.vt == VT_UI4) val = (int)vt.ulVal;
                    else if (vt.vt == VT_I2) val = (int)vt.iVal;
                    else if (vt.vt == VT_UI2) val = (int)vt.uiVal;
                    if (val >= 0 && val <= 100) {
                        *level_out = val;
                        ok = true;
                    }
                }
                VariantClear(&vt);
                IWbemClassObject_Release(obj);
            }
            IEnumWbemClassObject_Release(en);
        }
    }
    SysFreeString(lang);
    SysFreeString(query);
    IWbemServices_Release(svc);
    return ok;
}

static bool wmi_write_brightness(int level) {
    level = qs_clamp_percent(level);
    IWbemServices *svc = NULL;
    if (!connect_wmi_root(&svc)) return false;

    BSTR lang = SysAllocString(L"WQL");
    BSTR query = SysAllocString(L"SELECT __PATH FROM WmiMonitorBrightnessMethods");
    BSTR cls_name = SysAllocString(L"WmiMonitorBrightnessMethods");
    BSTR method_name = SysAllocString(L"WmiSetBrightness");
    bool ok = false;

    if (lang && query && cls_name && method_name) {
        IWbemClassObject *cls = NULL;
        IWbemClassObject *in_def = NULL;
        if (SUCCEEDED(IWbemServices_GetObject(svc, cls_name, 0, NULL, &cls, NULL)) && cls) {
            if (SUCCEEDED(IWbemClassObject_GetMethod(cls, method_name, 0, &in_def, NULL)) && in_def) {
                IEnumWbemClassObject *en = NULL;
                if (SUCCEEDED(IWbemServices_ExecQuery(
                        svc, lang, query,
                        WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                        NULL, &en)) && en) {
                    IWbemClassObject *obj = NULL;
                    ULONG got = 0;
                    while (SUCCEEDED(IEnumWbemClassObject_Next(en, 1500, 1, &obj, &got)) &&
                           got == 1 && obj) {
                        VARIANT path_vt;
                        VariantInit(&path_vt);
                        if (SUCCEEDED(IWbemClassObject_Get(obj, L"__PATH", 0, &path_vt, NULL, NULL)) &&
                            path_vt.vt == VT_BSTR && path_vt.bstrVal) {
                            IWbemClassObject *in_inst = NULL;
                            if (SUCCEEDED(IWbemClassObject_SpawnInstance(in_def, 0, &in_inst)) && in_inst) {
                                VARIANT v_timeout, v_bright;
                                VariantInit(&v_timeout);
                                VariantInit(&v_bright);
                                v_timeout.vt = VT_I4;
                                v_timeout.lVal = 1;
                                v_bright.vt = VT_UI1;
                                v_bright.bVal = (BYTE)level;
                                IWbemClassObject_Put(in_inst, L"Timeout", 0, &v_timeout, 0);
                                IWbemClassObject_Put(in_inst, L"Brightness", 0, &v_bright, 0);

                                IWbemClassObject *out_params = NULL;
                                if (SUCCEEDED(IWbemServices_ExecMethod(svc, path_vt.bstrVal, method_name,
                                                                       0, NULL, in_inst, &out_params, NULL))) {
                                    ok = true;
                                }
                                if (out_params) IWbemClassObject_Release(out_params);
                                IWbemClassObject_Release(in_inst);
                            }
                        }
                        VariantClear(&path_vt);
                        IWbemClassObject_Release(obj);
                    }
                    IEnumWbemClassObject_Release(en);
                }
                IWbemClassObject_Release(in_def);
            }
            IWbemClassObject_Release(cls);
        }
    }

    SysFreeString(lang);
    SysFreeString(query);
    SysFreeString(cls_name);
    SysFreeString(method_name);
    IWbemServices_Release(svc);
    return ok;
}

typedef struct {
    bool write;
    int level;
    bool ok;
} ddcci_ctx;

static BOOL CALLBACK ddcci_enum_mon_cb(HMONITOR hmon, HDC hdc, LPRECT rc, LPARAM lp) {
    (void)hdc;
    (void)rc;
    ddcci_ctx *ctx = (ddcci_ctx *)lp;
    DWORD count = 0;
    if (!GetNumberOfPhysicalMonitorsFromHMONITOR(hmon, &count) || count == 0) return TRUE;
    PHYSICAL_MONITOR *mons = calloc(count, sizeof *mons);
    if (!mons) return TRUE;
    if (GetPhysicalMonitorsFromHMONITOR(hmon, count, mons)) {
        for (DWORD i = 0; i < count; ++i) {
            DWORD min_b = 0, cur_b = 0, max_b = 0;
            if (GetMonitorBrightness(mons[i].hPhysicalMonitor, &min_b, &cur_b, &max_b) &&
                max_b > min_b) {
                if (!ctx->write) {
                    uint64_t span = (uint64_t)(max_b - min_b);
                    uint64_t off = cur_b > min_b ? (uint64_t)(cur_b - min_b) : 0ULL;
                    ctx->level = qs_clamp_percent((int)((off * 100ULL + span / 2ULL) / span));
                    ctx->ok = true;
                    break;
                } else {
                    uint64_t span = (uint64_t)(max_b - min_b);
                    DWORD target = min_b + (DWORD)(((uint64_t)ctx->level * span + 50ULL) / 100ULL);
                    if (SetMonitorBrightness(mons[i].hPhysicalMonitor, target)) {
                        ctx->ok = true;
                    }
                }
            }
        }
        DestroyPhysicalMonitors(count, mons);
    }
    free(mons);
    return (!ctx->write && ctx->ok) ? FALSE : TRUE;
}

static bool read_brightness_state(bool *supported_out, qs_brightness_backend *backend_out,
                                  int *level_out) {
    int lvl = 0;
    if (wmi_read_brightness(&lvl)) {
        if (supported_out) *supported_out = true;
        if (backend_out) *backend_out = QS_BRIGHTNESS_WMI;
        if (level_out) *level_out = lvl;
        return true;
    }
    ddcci_ctx ctx = { .write = false, .level = 0, .ok = false };
    EnumDisplayMonitors(NULL, NULL, ddcci_enum_mon_cb, (LPARAM)&ctx);
    if (ctx.ok) {
        if (supported_out) *supported_out = true;
        if (backend_out) *backend_out = QS_BRIGHTNESS_DDCCI;
        if (level_out) *level_out = ctx.level;
        return true;
    }
    if (supported_out) *supported_out = false;
    if (backend_out) *backend_out = QS_BRIGHTNESS_NONE;
    if (level_out) *level_out = 0;
    return false;
}

static bool write_brightness_state(qs_brightness_backend backend, int level) {
    level = qs_clamp_percent(level);
    if (backend == QS_BRIGHTNESS_WMI) {
        return wmi_write_brightness(level);
    }
    if (backend == QS_BRIGHTNESS_DDCCI) {
        ddcci_ctx ctx = { .write = true, .level = level, .ok = false };
        EnumDisplayMonitors(NULL, NULL, ddcci_enum_mon_cb, (LPARAM)&ctx);
        return ctx.ok;
    }
    if (wmi_write_brightness(level)) return true;
    ddcci_ctx ctx = { .write = true, .level = level, .ok = false };
    EnumDisplayMonitors(NULL, NULL, ddcci_enum_mon_cb, (LPARAM)&ctx);
    return ctx.ok;
}

/* ---------------- Power Plans, Timeouts & Hibernation ---------------- */

static void read_power_state(qs_snapshot *out) {
    SYSTEM_POWER_STATUS sps;
    if (GetSystemPowerStatus(&sps)) {
        out->has_battery = (sps.BatteryFlag != 128 && sps.BatteryFlag != 255);
        out->on_ac_power = (sps.ACLineStatus != 0);
        out->battery_percent = (out->has_battery && sps.BatteryLifePercent <= 100)
            ? (int)sps.BatteryLifePercent : -1;
    }

    out->power_plan_count = 0;
    out->active_power_plan_idx = -1;

    GUID *active_scheme = NULL;
    if (PowerGetActiveScheme(NULL, &active_scheme) != ERROR_SUCCESS) {
        active_scheme = NULL;
    }

    for (ULONG idx = 0; out->power_plan_count < QS_MAX_POWER_PLANS; ++idx) {
        GUID scheme;
        DWORD cb = sizeof scheme;
        DWORD er = PowerEnumerate(NULL, NULL, NULL, ACCESS_SCHEME, idx, (UCHAR *)&scheme, &cb);
        if (er != ERROR_SUCCESS) break;

        qs_power_plan *p = &out->power_plans[out->power_plan_count];
        memset(p, 0, sizeof *p);
        format_guid_str(&scheme, p->guid, sizeof p->guid);
        snprintf(p->name, sizeof p->name, "%s", p->guid);

        DWORD ncb = 0;
        if (PowerReadFriendlyName(NULL, &scheme, NULL, NULL, NULL, &ncb) == ERROR_SUCCESS &&
            ncb >= sizeof(wchar_t) && ncb < 4096) {
            UCHAR *buf = calloc(1, ncb + sizeof(wchar_t));
            if (buf) {
                if (PowerReadFriendlyName(NULL, &scheme, NULL, NULL, buf, &ncb) == ERROR_SUCCESS) {
                    wide_to_utf8((const wchar_t *)buf, p->name, sizeof p->name);
                }
                free(buf);
            }
        }

        if (active_scheme && memcmp(active_scheme, &scheme, sizeof(GUID)) == 0) {
            p->is_active = true;
            out->active_power_plan_idx = (int)out->power_plan_count;
        }
        out->power_plan_count++;
    }

    out->screen_timeout_supported = false;
    out->sleep_timeout_supported = false;
    if (active_scheme) {
        DWORD ac = 0, dc = 0;
        if (PowerReadACValueIndex(NULL, active_scheme, &k_guid_video_subgroup,
                                  &k_guid_video_powerdown, &ac) == ERROR_SUCCESS) {
            out->screen_timeout_ac_sec = ac;
            out->screen_timeout_supported = true;
            if (PowerReadDCValueIndex(NULL, active_scheme, &k_guid_video_subgroup,
                                      &k_guid_video_powerdown, &dc) == ERROR_SUCCESS) {
                out->screen_timeout_dc_sec = dc;
            } else {
                out->screen_timeout_dc_sec = ac;
            }
        }
        if (PowerReadACValueIndex(NULL, active_scheme, &k_guid_sleep_subgroup,
                                  &k_guid_standby_timeout, &ac) == ERROR_SUCCESS) {
            out->sleep_timeout_ac_sec = ac;
            out->sleep_timeout_supported = true;
            if (PowerReadDCValueIndex(NULL, active_scheme, &k_guid_sleep_subgroup,
                                      &k_guid_standby_timeout, &dc) == ERROR_SUCCESS) {
                out->sleep_timeout_dc_sec = dc;
            } else {
                out->sleep_timeout_dc_sec = ac;
            }
        }
        LocalFree(active_scheme);
    }

    DWORD hiberboot = 0;
    out->fast_startup_enabled =
        reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power",
                       L"HiberbootEnabled", &hiberboot) && (hiberboot != 0);

    SYSTEM_POWER_CAPABILITIES spc;
    memset(&spc, 0, sizeof spc);
    bool hiber_supported = false;
    bool hiber_enabled = false;
    if (GetPwrCapabilities(&spc)) {
        hiber_supported = (spc.SystemS4 != FALSE);
        hiber_enabled = (spc.HiberFilePresent != FALSE);
    }
    DWORD hiber_reg = 0;
    if (reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SYSTEM\\CurrentControlSet\\Control\\Power",
                       L"HibernateEnabled", &hiber_reg)) {
        hiber_enabled = (hiber_reg != 0);
        if (hiber_enabled) hiber_supported = true;
    }
    out->hibernation_supported = hiber_supported;
    out->hibernation_enabled = hiber_enabled;

    uint64_t hiber_bytes = 0;
    wchar_t sysdir[MAX_PATH] = { 0 };
    if (GetSystemDirectoryW(sysdir, MAX_PATH) >= 2) {
        wchar_t hpath[32];
        _snwprintf(hpath, (sizeof hpath / sizeof hpath[0]) - 1, L"%lc:\\hiberfil.sys", sysdir[0]);
        hpath[(sizeof hpath / sizeof hpath[0]) - 1] = L'\0';
        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (GetFileAttributesExW(hpath, GetFileExInfoStandard, &fad)) {
            hiber_bytes = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
        }
    }
    out->hiberfile_bytes = hiber_bytes;
}

static bool write_power_timeout(const GUID *subgroup, const GUID *setting,
                                bool on_battery, uint32_t seconds) {
    GUID *active = NULL;
    if (PowerGetActiveScheme(NULL, &active) != ERROR_SUCCESS || !active) return false;
    DWORD r = on_battery
        ? PowerWriteDCValueIndex(NULL, active, subgroup, setting, (DWORD)seconds)
        : PowerWriteACValueIndex(NULL, active, subgroup, setting, (DWORD)seconds);
    if (r == ERROR_SUCCESS) {
        r = PowerSetActiveScheme(NULL, active);
    }
    LocalFree(active);
    return r == ERROR_SUCCESS;
}

/* ---------------- SCM, Remote Desktop & Microsoft Defender Helpers ---------------- */

static void query_service_state(const wchar_t *svc_name, bool *installed_out, bool *running_out) {
    if (installed_out) *installed_out = false;
    if (running_out) *running_out = false;
    if (!svc_name || !svc_name[0]) return;

    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return;
    SC_HANDLE svc = OpenServiceW(scm, svc_name, SERVICE_QUERY_STATUS);
    if (svc) {
        if (installed_out) *installed_out = true;
        SERVICE_STATUS ss;
        memset(&ss, 0, sizeof ss);
        if (QueryServiceStatus(svc, &ss)) {
            if (running_out) {
                *running_out = (ss.dwCurrentState == SERVICE_RUNNING ||
                                ss.dwCurrentState == SERVICE_START_PENDING);
            }
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
}

static bool ensure_service_started(const wchar_t *svc_name, bool allow_enable_disabled) {
    if (!svc_name || !svc_name[0]) return false;
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return false;

    DWORD access = SERVICE_QUERY_STATUS | SERVICE_START |
                   (allow_enable_disabled ? (SERVICE_QUERY_CONFIG | SERVICE_CHANGE_CONFIG) : 0);
    SC_HANDLE svc = OpenServiceW(scm, svc_name, access);
    if (!svc) svc = OpenServiceW(scm, svc_name, SERVICE_QUERY_STATUS | SERVICE_START);
    if (!svc) {
        CloseServiceHandle(scm);
        return false;
    }

    if (allow_enable_disabled) {
        DWORD needed = 0;
        QueryServiceConfigW(svc, NULL, 0, &needed);
        if (needed >= sizeof(QUERY_SERVICE_CONFIGW) && needed < 65536) {
            QUERY_SERVICE_CONFIGW *cfg = malloc(needed);
            if (cfg) {
                if (QueryServiceConfigW(svc, cfg, needed, &needed) &&
                    cfg->dwStartType == SERVICE_DISABLED) {
                    (void)ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, SERVICE_DEMAND_START,
                                               SERVICE_NO_CHANGE, NULL, NULL, NULL,
                                               NULL, NULL, NULL, NULL);
                }
                free(cfg);
            }
        }
    }

    bool running = false;
    SERVICE_STATUS ss;
    memset(&ss, 0, sizeof ss);
    if (QueryServiceStatus(svc, &ss)) {
        if (ss.dwCurrentState == SERVICE_RUNNING) {
            running = true;
        } else {
            if (StartServiceW(svc, 0, NULL) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) {
                for (int i = 0; i < 10; ++i) {
                    memset(&ss, 0, sizeof ss);
                    if (QueryServiceStatus(svc, &ss)) {
                        if (ss.dwCurrentState == SERVICE_RUNNING) {
                            running = true;
                            break;
                        }
                        if (ss.dwCurrentState != SERVICE_START_PENDING) break;
                    }
                    Sleep(150);
                }
            }
        }
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return running;
}

static bool rdp_set_firewall_group(bool enable) {
    INetFwPolicy2 *policy = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_INetFwPolicy2, (void **)&policy);
    if (FAILED(hr) || !policy) return false;
    bool ok = false;
    static const wchar_t *const k_groups[] = {
        L"@FirewallAPI.dll,-28752",
        L"Remote Desktop",
    };
    for (size_t i = 0; i < sizeof k_groups / sizeof k_groups[0]; ++i) {
        BSTR grp = SysAllocString(k_groups[i]);
        if (!grp) continue;
        hr = INetFwPolicy2_EnableRuleGroup(policy, NET_FW_PROFILE2_ALL, grp,
                                           enable ? VARIANT_TRUE : VARIANT_FALSE);
        SysFreeString(grp);
        if (SUCCEEDED(hr)) {
            ok = true;
            break;
        }
    }
    INetFwPolicy2_Release(policy);
    return ok;
}

static bool rdp_add_custom_port_rule(INetFwRules *rules, const wchar_t *name,
                                     const wchar_t *port_str, long protocol) {
    if (!rules || !name || !port_str) return false;
    INetFwRule *rule = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_netfw_rule, NULL, CLSCTX_INPROC_SERVER,
                                  &k_iid_netfw_rule, (void **)&rule);
    if (FAILED(hr) || !rule) return false;

    BSTR bname = SysAllocString(name);
    BSTR bports = SysAllocString(port_str);
    BSTR bdesc = SysAllocString(L"Allows inbound Remote Desktop traffic on the custom port configured in WinKit.");
    BSTR bgrp = SysAllocString(L"WinKit");
    bool ok = false;

    if (bname && bports) {
        INetFwRule_put_Name(rule, bname);
        if (bdesc) INetFwRule_put_Description(rule, bdesc);
        if (bgrp)  INetFwRule_put_Grouping(rule, bgrp);
        /* Protocol must be set before LocalPorts in Windows Firewall COM. */
        if (SUCCEEDED(INetFwRule_put_Protocol(rule, protocol)) &&
            SUCCEEDED(INetFwRule_put_LocalPorts(rule, bports))) {
            INetFwRule_put_Direction(rule, NET_FW_RULE_DIR_IN);
            INetFwRule_put_Action(rule, NET_FW_ACTION_ALLOW);
            INetFwRule_put_Profiles(rule, NET_FW_PROFILE2_ALL);
            INetFwRule_put_Enabled(rule, VARIANT_TRUE);
            ok = SUCCEEDED(INetFwRules_Add(rules, rule));
        }
    }

    if (bname)  SysFreeString(bname);
    if (bports) SysFreeString(bports);
    if (bdesc)  SysFreeString(bdesc);
    if (bgrp)   SysFreeString(bgrp);
    INetFwRule_Release(rule);
    return ok;
}

/* Synchronize WinKit custom RDP port inbound TCP/UDP Firewall rules.
 * Removes stale custom rules whenever RDP is off or using the default port 3389. */
static bool rdp_sync_custom_port_firewall(uint32_t port, bool allow_open) {
    static const wchar_t k_tcp_rule[] = L"WinKit - Remote Desktop Custom Port (TCP-In)";
    static const wchar_t k_udp_rule[] = L"WinKit - Remote Desktop Custom Port (UDP-In)";

    INetFwPolicy2 *policy = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_INetFwPolicy2, (void **)&policy);
    if (FAILED(hr) || !policy) return false;

    INetFwRules *rules = NULL;
    hr = INetFwPolicy2_get_Rules(policy, &rules);
    if (FAILED(hr) || !rules) {
        INetFwPolicy2_Release(policy);
        return false;
    }

    BSTR btcp = SysAllocString(k_tcp_rule);
    BSTR budp = SysAllocString(k_udp_rule);
    if (btcp) { INetFwRules_Remove(rules, btcp); SysFreeString(btcp); }
    if (budp) { INetFwRules_Remove(rules, budp); SysFreeString(budp); }

    bool ok = true;
    if (allow_open && port != (uint32_t)QS_RDP_DEFAULT_PORT &&
        port >= (uint32_t)QS_RDP_MIN_PORT && port <= (uint32_t)QS_RDP_MAX_PORT) {
        wchar_t wport[16];
        _snwprintf(wport, (sizeof wport / sizeof wport[0]) - 1, L"%u", (unsigned)port);
        wport[(sizeof wport / sizeof wport[0]) - 1] = L'\0';
        bool tcp_ok = rdp_add_custom_port_rule(rules, k_tcp_rule, wport, NET_FW_IP_PROTOCOL_TCP);
        bool udp_ok = rdp_add_custom_port_rule(rules, k_udp_rule, wport, NET_FW_IP_PROTOCOL_UDP);
        ok = tcp_ok && udp_ok;
    }

    INetFwRules_Release(rules);
    INetFwPolicy2_Release(policy);
    return ok;
}

static bool stop_service_wait(SC_HANDLE svc, int timeout_ms) {
    SERVICE_STATUS ss;
    memset(&ss, 0, sizeof ss);
    if (!QueryServiceStatus(svc, &ss)) return false;
    if (ss.dwCurrentState == SERVICE_STOPPED) return true;
    if (ss.dwCurrentState != SERVICE_STOP_PENDING) {
        if (!ControlService(svc, SERVICE_CONTROL_STOP, &ss) &&
            GetLastError() != ERROR_SERVICE_NOT_ACTIVE) {
            return false;
        }
    }
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        Sleep(150);
        elapsed += 150;
        memset(&ss, 0, sizeof ss);
        if (QueryServiceStatus(svc, &ss)) {
            if (ss.dwCurrentState == SERVICE_STOPPED) return true;
            if (ss.dwCurrentState != SERVICE_STOP_PENDING) return false;
        }
    }
    return false;
}

/* Restart TermService (and any active dependent services like UmRdpService) so a
 * newly saved RDP port starts listening immediately without a full reboot. */
static bool restart_term_service(void) {
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return false;

    SC_HANDLE svc = OpenServiceW(scm, L"TermService",
                                 SERVICE_QUERY_STATUS | SERVICE_STOP | SERVICE_START |
                                 SERVICE_ENUMERATE_DEPENDENTS);
    if (!svc) {
        CloseServiceHandle(scm);
        return false;
    }

    SERVICE_STATUS ss;
    memset(&ss, 0, sizeof ss);
    if (!QueryServiceStatus(svc, &ss)) {
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
        return false;
    }
    if (ss.dwCurrentState == SERVICE_STOPPED) {
        CloseServiceHandle(svc);
        CloseServiceHandle(scm);
        return ensure_service_started(L"TermService", false);
    }

    /* Stop any running dependent services (e.g., UmRdpService) first. */
    DWORD dep_bytes = 0, dep_count = 0;
    LPENUM_SERVICE_STATUSW deps = NULL;
    if (!EnumDependentServicesW(svc, SERVICE_ACTIVE, NULL, 0, &dep_bytes, &dep_count) &&
        GetLastError() == ERROR_MORE_DATA && dep_bytes > 0 && dep_bytes < 65536) {
        deps = malloc(dep_bytes);
        if (deps && EnumDependentServicesW(svc, SERVICE_ACTIVE, deps, dep_bytes,
                                           &dep_bytes, &dep_count)) {
            for (DWORD i = 0; i < dep_count; ++i) {
                SC_HANDLE dsvc = OpenServiceW(scm, deps[i].lpServiceName,
                                              SERVICE_QUERY_STATUS | SERVICE_STOP);
                if (dsvc) {
                    (void)stop_service_wait(dsvc, 4000);
                    CloseServiceHandle(dsvc);
                }
            }
        } else {
            free(deps);
            deps = NULL;
            dep_count = 0;
        }
    }

    bool stopped = stop_service_wait(svc, 5000);
    bool restarted = false;
    if (stopped) {
        if (StartServiceW(svc, 0, NULL) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) {
            for (int i = 0; i < 30; ++i) {
                memset(&ss, 0, sizeof ss);
                if (QueryServiceStatus(svc, &ss)) {
                    if (ss.dwCurrentState == SERVICE_RUNNING) {
                        restarted = true;
                        break;
                    }
                    if (ss.dwCurrentState != SERVICE_START_PENDING) break;
                }
                Sleep(150);
            }
        }
    }

    if (deps) {
        if (restarted) {
            for (DWORD i = 0; i < dep_count; ++i) {
                (void)ensure_service_started(deps[i].lpServiceName, false);
            }
        }
        free(deps);
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return restarted;
}

static void read_rdp_state(qs_snapshot *out) {
    if (!out) return;
    DWORD dw = 0;
    out->rdp_enabled =
        reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server",
                       L"fDenyTSConnections", &dw) && (dw == 0);
    if (reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server\\WinStations\\RDP-Tcp",
                       L"UserAuthentication", &dw)) {
        out->rdp_nla_enabled = (dw != 0);
    } else {
        out->rdp_nla_enabled = true;
    }
    if (reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server\\WinStations\\RDP-Tcp",
                       L"PortNumber", &dw) && dw >= 1 && dw <= 65535) {
        out->rdp_port = dw;
    } else {
        out->rdp_port = 3389;
    }

    char edition[64] = { 0 };
    if (reg_read_sz(HKEY_LOCAL_MACHINE,
                    L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                    L"EditionID", edition, sizeof edition)) {
        out->rdp_home_edition = qs_is_windows_home_edition(edition);
    } else {
        out->rdp_home_edition = false;
    }

    query_service_state(L"TermService", &out->rdp_service_installed, &out->rdp_service_running);
}

static bool defender_policy_disables_realtime(void) {
    DWORD dw = 0;
    if (reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SOFTWARE\\Policies\\Microsoft\\Windows Defender\\Real-Time Protection",
                       L"DisableRealtimeMonitoring", &dw) && dw != 0) {
        return true;
    }
    if (reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SOFTWARE\\Policies\\Microsoft\\Windows Defender",
                       L"DisableRealtimeMonitoring", &dw) && dw != 0) {
        return true;
    }
    if (reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SOFTWARE\\Policies\\Microsoft\\Windows Defender",
                       L"DisableAntiSpyware", &dw) && dw != 0) {
        return true;
    }
    return false;
}

static bool clear_defender_realtime_policy(void) {
    bool cleared = false;
    DWORD dw = 0;
    if (reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SOFTWARE\\Policies\\Microsoft\\Windows Defender\\Real-Time Protection",
                       L"DisableRealtimeMonitoring", &dw) && dw != 0) {
        if (reg_delete_value(HKEY_LOCAL_MACHINE,
                             L"SOFTWARE\\Policies\\Microsoft\\Windows Defender\\Real-Time Protection",
                             L"DisableRealtimeMonitoring")) {
            cleared = true;
        }
    }
    if (reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SOFTWARE\\Policies\\Microsoft\\Windows Defender",
                       L"DisableRealtimeMonitoring", &dw) && dw != 0) {
        if (reg_delete_value(HKEY_LOCAL_MACHINE,
                             L"SOFTWARE\\Policies\\Microsoft\\Windows Defender",
                             L"DisableRealtimeMonitoring")) {
            cleared = true;
        }
    }
    if (reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SOFTWARE\\Policies\\Microsoft\\Windows Defender",
                       L"DisableAntiSpyware", &dw) && dw != 0) {
        if (reg_delete_value(HKEY_LOCAL_MACHINE,
                             L"SOFTWARE\\Policies\\Microsoft\\Windows Defender",
                             L"DisableAntiSpyware")) {
            cleared = true;
        }
    }
    return cleared;
}

static void read_antivirus_state(qs_snapshot *out) {
    if (!out) return;
    out->antivirus_available = false;
    out->antivirus_enabled = false;
    out->antivirus_service_enabled = false;
    out->antivirus_tamper_protected = false;
    out->antivirus_policy_disabled = defender_policy_disables_realtime();
    out->antivirus_third_party = false;
    out->antivirus_product[0] = '\0';

    /* 1. Primary authoritative query: ROOT\Microsoft\Windows\Defender\MSFT_MpComputerStatus */
    IWbemServices *def_svc = NULL;
    if (connect_wmi_ns(L"ROOT\\Microsoft\\Windows\\Defender", &def_svc)) {
        BSTR lang = SysAllocString(L"WQL");
        BSTR query = SysAllocString(
            L"SELECT AMServiceEnabled, AntivirusEnabled, RealTimeProtectionEnabled, IsTamperProtected "
            L"FROM MSFT_MpComputerStatus");
        if (lang && query) {
            IEnumWbemClassObject *en = NULL;
            if (SUCCEEDED(IWbemServices_ExecQuery(
                    def_svc, lang, query,
                    WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                    NULL, &en)) && en) {
                IWbemClassObject *obj = NULL;
                ULONG got = 0;
                if (SUCCEEDED(IEnumWbemClassObject_Next(en, 2000, 1, &obj, &got)) &&
                    got == 1 && obj) {
                    out->antivirus_available = true;
                    bool av_en = false;
                    (void)wbem_get_bool(obj, L"AMServiceEnabled", &out->antivirus_service_enabled);
                    (void)wbem_get_bool(obj, L"AntivirusEnabled", &av_en);
                    (void)wbem_get_bool(obj, L"RealTimeProtectionEnabled", &out->antivirus_enabled);
                    (void)wbem_get_bool(obj, L"IsTamperProtected", &out->antivirus_tamper_protected);
                    if (av_en || out->antivirus_service_enabled) {
                        snprintf(out->antivirus_product, sizeof out->antivirus_product,
                                 "Microsoft Defender");
                    }
                    IWbemClassObject_Release(obj);
                }
                IEnumWbemClassObject_Release(en);
            }
        }
        SysFreeString(lang);
        SysFreeString(query);
        IWbemServices_Release(def_svc);
    }

    /* 2. Fallback if Defender WMI did not respond (e.g., WinDefend stopped or unavailable) */
    if (!out->antivirus_available) {
        bool svc_inst = false, svc_run = false;
        query_service_state(L"WinDefend", &svc_inst, &svc_run);
        if (svc_inst) {
            out->antivirus_available = true;
            out->antivirus_service_enabled = svc_run;
            DWORD tp = 0;
            if (reg_read_dword(HKEY_LOCAL_MACHINE,
                               L"SOFTWARE\\Microsoft\\Windows Defender\\Features",
                               L"TamperProtection", &tp)) {
                out->antivirus_tamper_protected = ((tp & 1u) != 0);
            }
            if (svc_run && !out->antivirus_policy_disabled) {
                DWORD dis = 0;
                bool rtp_off = reg_read_dword(
                    HKEY_LOCAL_MACHINE,
                    L"SOFTWARE\\Microsoft\\Windows Defender\\Real-Time Protection",
                    L"DisableRealtimeMonitoring", &dis) && (dis != 0);
                out->antivirus_enabled = !rtp_off;
            }
            snprintf(out->antivirus_product, sizeof out->antivirus_product, "Microsoft Defender");
        }
    }

    /* 3. Supplementary SecurityCenter2 query to detect active third-party antivirus products */
    IWbemServices *sc_svc = NULL;
    if (connect_wmi_ns(L"ROOT\\SecurityCenter2", &sc_svc)) {
        BSTR lang = SysAllocString(L"WQL");
        BSTR query = SysAllocString(L"SELECT displayName, productState FROM AntiVirusProduct");
        if (lang && query) {
            IEnumWbemClassObject *en = NULL;
            if (SUCCEEDED(IWbemServices_ExecQuery(
                    sc_svc, lang, query,
                    WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                    NULL, &en)) && en) {
                IWbemClassObject *obj = NULL;
                ULONG got = 0;
                while (SUCCEEDED(IEnumWbemClassObject_Next(en, 1500, 1, &obj, &got)) &&
                       got == 1 && obj) {
                    char name[128] = { 0 };
                    VARIANT vt;
                    VariantInit(&vt);
                    if (SUCCEEDED(IWbemClassObject_Get(obj, L"displayName", 0, &vt, NULL, NULL))) {
                        if (vt.vt == VT_BSTR && vt.bstrVal) {
                            wide_to_utf8(vt.bstrVal, name, sizeof name);
                        }
                    }
                    VariantClear(&vt);

                    uint32_t state = 0;
                    bool has_state = wbem_get_u32(obj, L"productState", &state);
                    if (name[0]) {
                        if (!qs_is_defender_product_name(name) &&
                            has_state && qs_wsc_product_is_enabled(state)) {
                            out->antivirus_third_party = true;
                            snprintf(out->antivirus_product, sizeof out->antivirus_product,
                                     "%s", name);
                        } else if (!out->antivirus_product[0]) {
                            snprintf(out->antivirus_product, sizeof out->antivirus_product,
                                     "%s", name);
                        }
                    }
                    IWbemClassObject_Release(obj);
                }
                IEnumWbemClassObject_Release(en);
            }
        }
        SysFreeString(lang);
        SysFreeString(query);
        IWbemServices_Release(sc_svc);
    }
}

static bool defender_set_realtime_wmi(bool disable_realtime, DWORD *ret_code_out) {
    if (ret_code_out) *ret_code_out = 1;
    IWbemServices *svc = NULL;
    if (!connect_wmi_ns(L"ROOT\\Microsoft\\Windows\\Defender", &svc)) return false;

    BSTR cls_name = SysAllocString(L"MSFT_MpPreference");
    BSTR method_name = SysAllocString(L"Set");
    bool ok = false;

    if (cls_name && method_name) {
        IWbemClassObject *cls = NULL;
        IWbemClassObject *in_def = NULL;
        if (SUCCEEDED(IWbemServices_GetObject(svc, cls_name, 0, NULL, &cls, NULL)) && cls) {
            if (SUCCEEDED(IWbemClassObject_GetMethod(cls, method_name, 0, &in_def, NULL)) && in_def) {
                IWbemClassObject *in_inst = NULL;
                if (SUCCEEDED(IWbemClassObject_SpawnInstance(in_def, 0, &in_inst)) && in_inst) {
                    VARIANT v_dis;
                    VariantInit(&v_dis);
                    v_dis.vt = VT_BOOL;
                    v_dis.boolVal = disable_realtime ? VARIANT_TRUE : VARIANT_FALSE;
                    if (SUCCEEDED(IWbemClassObject_Put(in_inst, L"DisableRealtimeMonitoring",
                                                       0, &v_dis, 0))) {
                        IWbemClassObject *out_params = NULL;
                        HRESULT hr = IWbemServices_ExecMethod(svc, cls_name, method_name,
                                                              0, NULL, in_inst, &out_params, NULL);
                        if (SUCCEEDED(hr)) {
                            uint32_t rc = 0;
                            if (out_params && wbem_get_u32(out_params, L"ReturnValue", &rc)) {
                                if (ret_code_out) *ret_code_out = (DWORD)rc;
                                ok = (rc == 0);
                            } else {
                                if (ret_code_out) *ret_code_out = 0;
                                ok = true;
                            }
                        } else if (ret_code_out) {
                            *ret_code_out = (DWORD)hr;
                        }
                        if (out_params) IWbemClassObject_Release(out_params);
                    }
                    IWbemClassObject_Release(in_inst);
                }
                IWbemClassObject_Release(in_def);
            }
            IWbemClassObject_Release(cls);
        }
    }

    SysFreeString(cls_name);
    SysFreeString(method_name);
    IWbemServices_Release(svc);
    return ok;
}

/* ---------------- Full Live System Scan ---------------- */

static void collect_full_snapshot(qs_service *s, qs_snapshot *out) {
    qs_snapshot_init(out);

    /* Audio */
    read_audio_endpoint_state(eRender, &out->audio_out_available,
                              &out->audio_out_volume, &out->audio_out_muted,
                              out->audio_out_name, sizeof out->audio_out_name);
    read_audio_endpoint_state(eCapture, &out->audio_in_available,
                              &out->audio_in_volume, &out->audio_in_muted,
                              out->audio_in_name, sizeof out->audio_in_name);

    /* Brightness */
    read_brightness_state(&out->brightness_supported,
                          &out->brightness_backend,
                          &out->brightness_level);
    s->worker_brightness_backend = out->brightness_backend;

    /* Appearance & Theme */
    DWORD dw = 0;
    out->apps_dark_mode =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                       L"AppsUseLightTheme", &dw) ? (dw == 0) : false;
    out->system_dark_mode =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                       L"SystemUsesLightTheme", &dw) ? (dw == 0) : false;
    out->transparency_enabled =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                       L"EnableTransparency", &dw) ? (dw != 0) : true;
    out->accent_on_taskbar =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                       L"ColorPrevalence", &dw) && (dw != 0);
    out->accent_on_titlebars =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\DWM",
                       L"ColorPrevalence", &dw) && (dw != 0);
    BOOL client_anim = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &client_anim, 0)) {
        out->animations_enabled = (client_anim != FALSE);
    }

    /* Power & Sleep */
    read_power_state(out);
    out->keep_awake = s->worker_keep_awake;
    out->keep_display_awake = s->worker_keep_display;

    /* Taskbar & File Explorer */
    if (reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                       L"TaskbarAl", &dw)) {
        out->taskbar_center = (dw != 0);
    } else {
        out->taskbar_center = true;
    }
    if (reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Search",
                       L"SearchboxTaskbarMode", &dw)) {
        if (dw == 0) out->taskbar_search_mode = QS_SEARCH_HIDDEN;
        else if (dw == 1) out->taskbar_search_mode = QS_SEARCH_ICON;
        else out->taskbar_search_mode = QS_SEARCH_BOX;
    } else {
        out->taskbar_search_mode = QS_SEARCH_BOX;
    }
    APPBARDATA abd;
    memset(&abd, 0, sizeof abd);
    abd.cbSize = sizeof abd;
    UINT_PTR ab_state = SHAppBarMessage(ABM_GETSTATE, &abd);
    out->taskbar_autohide = (ab_state & ABS_AUTOHIDE) != 0;

    out->taskbar_show_seconds =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                       L"ShowSecondsInSystemClock", &dw) && (dw != 0);
    out->taskbar_end_task =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced\\TaskbarDeveloperSettings",
                       L"TaskbarEndTask", &dw) && (dw != 0);
    out->show_file_extensions =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                       L"HideFileExt", &dw) ? (dw == 0) : false;
    out->show_hidden_files =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                       L"Hidden", &dw) && (dw == 1);
    out->show_protected_files =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                       L"ShowSuperHidden", &dw) && (dw != 0);
    out->show_desktop_icons =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                       L"HideIcons", &dw) ? (dw == 0) : true;
    out->explorer_compact_mode =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                       L"UseCompactMode", &dw) && (dw != 0);

    /* Input & Productivity */
    int mouse_speed = 10;
    if (SystemParametersInfoW(SPI_GETMOUSESPEED, 0, &mouse_speed, 0)) {
        out->mouse_speed = qs_clamp_mouse_speed(mouse_speed);
    }
    int mouse_params[3] = { 6, 10, 1 };
    if (SystemParametersInfoW(SPI_GETMOUSE, 0, mouse_params, 0)) {
        out->mouse_acceleration = (mouse_params[2] != 0);
    }
    UINT wheel_lines = 3;
    if (SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &wheel_lines, 0)) {
        if (wheel_lines == WHEEL_PAGESCROLL || wheel_lines > 12) wheel_lines = 12;
        out->scroll_lines = qs_clamp_scroll_lines((int)wheel_lines);
    }
    out->mouse_swap_buttons = (GetSystemMetrics(SM_SWAPBUTTON) != 0);

    BOOL win_arr = TRUE;
    if (SystemParametersInfoW(SPI_GETWINARRANGING, 0, &win_arr, 0)) {
        out->window_snapping = (win_arr != FALSE);
    }
    out->clipboard_history =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Clipboard",
                       L"EnableClipboardHistory", &dw) && (dw != 0);
    out->prtsc_snipping_tool =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Control Panel\\Keyboard",
                       L"PrintScreenKeyForSnippingEnabled", &dw) && (dw != 0);
    char kbd_ind[64] = { 0 };
    if (reg_read_sz(HKEY_CURRENT_USER, L"Control Panel\\Keyboard",
                    L"InitialKeyboardIndicators", kbd_ind, sizeof kbd_ind)) {
        out->numlock_on_startup = qs_parse_numlock_indicators(kbd_ind);
    }

    /* Security & Remote Access */
    read_antivirus_state(out);
    read_rdp_state(out);

    /* Notifications & System */
    out->notifications_enabled =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications",
                       L"ToastEnabled", &dw) ? (dw != 0) : true;
    out->lockscreen_notifications =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\Notifications\\Settings",
                       L"NOC_GLOBAL_SETTING_ALLOW_TOASTS_ABOVE_LOCK", &dw) ? (dw != 0) : true;
    out->game_mode_enabled =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\GameBar",
                       L"AutoGameModeEnabled", &dw) ? (dw != 0) : true;
    out->storage_sense_enabled =
        reg_read_dword(HKEY_CURRENT_USER,
                       L"Software\\Microsoft\\Windows\\CurrentVersion\\StorageSense\\Parameters\\StoragePolicy",
                       L"01", &dw) && (dw != 0);
    out->developer_mode_enabled =
        reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AppModelUnlock",
                       L"AllowDevelopmentWithoutDevLicense", &dw) && (dw != 0);
    out->long_paths_enabled =
        reg_read_dword(HKEY_LOCAL_MACHINE,
                       L"SYSTEM\\CurrentControlSet\\Control\\FileSystem",
                       L"LongPathsEnabled", &dw) && (dw != 0);
}

/* ---------------- STA-Safe Windows Shortcut & Tool Launcher ---------------- */

static bool shell_exec_on_current_sta(const qs_launch_spec *spec, const wchar_t *wsysdir) {
    if (!spec || !spec->file[0]) return false;
    wchar_t *wfile = utf8_to_wide_alloc(spec->file);
    wchar_t *wparams = spec->params[0] ? utf8_to_wide_alloc(spec->params) : NULL;
    if (!wfile) {
        free(wparams);
        return false;
    }

    SHELLEXECUTEINFOW sei;
    memset(&sei, 0, sizeof sei);
    sei.cbSize = sizeof sei;
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = NULL; /* Default registered verb (handles cplopen, open, DelegateExecute, UAC manifests) */
    sei.lpFile = wfile;
    sei.lpParameters = wparams;
    sei.lpDirectory = (!spec->is_uri && wsysdir && wsysdir[0]) ? wsysdir : NULL;
    sei.nShow = SW_SHOWNORMAL;

    BOOL ok = ShellExecuteExW(&sei);
    if (!ok && spec->is_uri) {
        wchar_t win_dir[MAX_PATH] = { 0 };
        wchar_t explorer_path[MAX_PATH + 32] = L"explorer.exe";
        if (GetWindowsDirectoryW(win_dir, MAX_PATH) > 0) {
            _snwprintf(explorer_path, (sizeof explorer_path / sizeof explorer_path[0]) - 1,
                       L"%ls\\explorer.exe", win_dir);
            explorer_path[(sizeof explorer_path / sizeof explorer_path[0]) - 1] = L'\0';
        }
        memset(&sei, 0, sizeof sei);
        sei.cbSize = sizeof sei;
        sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        sei.lpFile = explorer_path;
        sei.lpParameters = wfile;
        sei.nShow = SW_SHOWNORMAL;
        ok = ShellExecuteExW(&sei);
    }

    free(wfile);
    free(wparams);
    return ok != FALSE;
}

typedef struct {
    qs_launch_spec spec;
    wchar_t wsysdir[MAX_PATH];
    bool ok;
} sta_launch_ctx;

static unsigned __stdcall sta_launch_thread(void *arg) {
    sta_launch_ctx *ctx = arg;
    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool did_co = SUCCEEDED(hr);
    ctx->ok = shell_exec_on_current_sta(&ctx->spec, ctx->wsysdir);
    if (did_co) CoUninitialize();
    return 0;
}

static bool launch_target_sta(const char *target) {
    if (!target || !target[0]) return false;

    wchar_t wsysdir[MAX_PATH] = { 0 };
    char sysdir_utf8[MAX_PATH] = { 0 };
    if (GetSystemDirectoryW(wsysdir, MAX_PATH) > 0) {
        wide_to_utf8(wsysdir, sysdir_utf8, sizeof sysdir_utf8);
    }

    qs_launch_spec spec;
    if (!qs_resolve_shortcut_target(target, sysdir_utf8, &spec)) return false;

    if (!spec.is_uri && sysdir_utf8[0]) {
        wchar_t *wchk = utf8_to_wide_alloc(spec.file);
        if (wchk) {
            DWORD attrs = GetFileAttributesW(wchk);
            free(wchk);
            if (attrs == INVALID_FILE_ATTRIBUTES) {
                qs_resolve_shortcut_target(target, "", &spec);
            }
        }
    }

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (SUCCEEDED(hr)) {
        bool ok = shell_exec_on_current_sta(&spec, wsysdir);
        CoUninitialize();
        return ok;
    }
    if (hr == RPC_E_CHANGED_MODE) {
        sta_launch_ctx ctx;
        memset(&ctx, 0, sizeof ctx);
        ctx.spec = spec;
        wcsncpy(ctx.wsysdir, wsysdir, MAX_PATH - 1);
        uintptr_t th = _beginthreadex(NULL, 0, sta_launch_thread, &ctx, 0, NULL);
        if (!th) return false;
        WaitForSingleObject((HANDLE)th, INFINITE);
        CloseHandle((HANDLE)th);
        return ctx.ok;
    }
    return shell_exec_on_current_sta(&spec, wsysdir);
}

/* ---------------- Quick Actions Execution ---------------- */

typedef BOOL (WINAPI *PFN_DnsFlushResolverCache)(void);

static void execute_quick_action(qs_service *s, qs_quick_action_id id) {
    switch (id) {
    case QS_ACTION_LOCK_PC:
        if (LockWorkStation()) {
            winkit_history_record("Quick Settings", "quick-settings", "Lock PC",
                                  "Locked Windows workstation", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not lock the workstation.");
        }
        break;

    case QS_ACTION_DISPLAY_OFF:
        /* Brief delay lets the mouse button release complete before powering down displays. */
        Sleep(400);
        SendNotifyMessageW(HWND_BROADCAST, WM_SYSCOMMAND, SC_MONITORPOWER, (LPARAM)2);
        winkit_history_record("Quick Settings", "quick-settings", "Turn Off Display",
                              "Sent display power-off command", "", true);
        break;

    case QS_ACTION_SLEEP_PC:
        winkit_history_record("Quick Settings", "quick-settings", "Sleep PC",
                              "Suspended Windows to Sleep mode", "", true);
        Sleep(250);
        if (!SetSuspendState(FALSE, FALSE, FALSE)) {
            push_event(s, QS_EVENT_ERROR, "Could not put PC to sleep.");
        }
        break;

    case QS_ACTION_RESTART_EXPLORER: {
        DWORD code = 0;
        run_hidden_cmd("taskkill.exe /F /IM explorer.exe", &code);
        HINSTANCE res = ShellExecuteW(NULL, L"open", L"explorer.exe", NULL, NULL, SW_SHOWNORMAL);
        bool ok = (INT_PTR)res > 32;
        winkit_history_record("Quick Settings", "quick-settings", "Restart Explorer",
                              ok ? "Restarted explorer.exe" : "Failed to relaunch explorer.exe",
                              "", ok);
        push_event(s, ok ? QS_EVENT_SUCCESS : QS_EVENT_ERROR,
                   ok ? "Windows Explorer restarted." : "Could not relaunch explorer.exe.");
        break;
    }

    case QS_ACTION_EMPTY_RECYCLE_BIN: {
        SHQUERYRBINFO rb;
        memset(&rb, 0, sizeof rb);
        rb.cbSize = sizeof rb;
        if (SUCCEEDED(SHQueryRecycleBinW(NULL, &rb)) && rb.i64NumItems == 0) {
            push_event(s, QS_EVENT_INFO, "Recycle Bin is already empty.");
            break;
        }
        HRESULT hr = SHEmptyRecycleBinW(NULL, NULL,
                                        SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
        bool ok = SUCCEEDED(hr);
        winkit_history_record("Quick Settings", "quick-settings", "Empty Recycle Bin",
                              ok ? "Emptied Windows Recycle Bin" : "Failed to empty Recycle Bin",
                              "", ok);
        push_event(s, ok ? QS_EVENT_SUCCESS : QS_EVENT_ERROR,
                   ok ? "Recycle Bin emptied." : "Could not empty Recycle Bin.");
        break;
    }

    case QS_ACTION_FLUSH_DNS: {
        bool ok = false;
        HMODULE hdns = LoadLibraryW(L"dnsapi.dll");
        if (hdns) {
            PFN_DnsFlushResolverCache fn =
                (PFN_DnsFlushResolverCache)(void *)GetProcAddress(hdns, "DnsFlushResolverCache");
            if (fn) ok = (fn() != FALSE);
            FreeLibrary(hdns);
        }
        if (!ok) {
            DWORD code = 1;
            ok = run_hidden_cmd("ipconfig.exe /flushdns", &code);
        }
        winkit_history_record("Quick Settings", "quick-settings", "Flush DNS Cache",
                              ok ? "Cleared Windows DNS resolver cache" : "DNS flush failed",
                              "", ok);
        push_event(s, ok ? QS_EVENT_SUCCESS : QS_EVENT_ERROR,
                   ok ? "DNS resolver cache flushed." : "Could not flush DNS cache.");
        break;
    }

    case QS_ACTION_CLEAR_CLIPBOARD: {
        bool ok = false;
        if (OpenClipboard(NULL)) {
            ok = (EmptyClipboard() != FALSE);
            CloseClipboard();
        }
        winkit_history_record("Quick Settings", "quick-settings", "Clear Clipboard",
                              ok ? "Cleared clipboard contents" : "Clipboard busy",
                              "", ok);
        push_event(s, ok ? QS_EVENT_SUCCESS : QS_EVENT_WARNING,
                   ok ? "Clipboard cleared." : "Clipboard is currently locked by another app.");
        break;
    }

    case QS_ACTION_SNIPPING_TOOL:
        if (!launch_target_sta("ms-screenclip:") &&
            !launch_target_sta("SnippingTool.exe")) {
            push_event(s, QS_EVENT_ERROR, "Could not launch Windows Snipping Tool.");
        }
        break;

    default:
        break;
    }
}

/* ---------------- Discrete Setting Command Execution ---------------- */

static void execute_cmd(qs_service *s, const qs_cmd *c, qs_snapshot *live) {
    bool ok = false;
    char msg[200] = { 0 };

    switch (c->kind) {
    case QS_CMD_SET_AUDIO_OUT_MUTE:
        ok = write_audio_mute(eRender, c->bval);
        if (ok) {
            live->audio_out_muted = c->bval;
            winkit_history_record("Quick Settings", "quick-settings",
                                  c->bval ? "Mute Audio Output" : "Unmute Audio Output",
                                  live->audio_out_name[0] ? live->audio_out_name : "Default output",
                                  "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not change speaker mute state.");
        }
        break;

    case QS_CMD_SET_AUDIO_IN_MUTE:
        ok = write_audio_mute(eCapture, c->bval);
        if (ok) {
            live->audio_in_muted = c->bval;
            winkit_history_record("Quick Settings", "quick-settings",
                                  c->bval ? "Mute Microphone" : "Unmute Microphone",
                                  live->audio_in_name[0] ? live->audio_in_name : "Default microphone",
                                  "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not change microphone mute state.");
        }
        break;

    case QS_CMD_SET_APPS_DARK:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                             L"AppsUseLightTheme", c->bval ? 0u : 1u);
        if (ok) {
            live->apps_dark_mode = c->bval;
            broadcast_setting_change(L"ImmersiveColorSet");
            winkit_history_record("Quick Settings", "quick-settings", "App Theme",
                                  c->bval ? "Switched Windows apps to Dark mode"
                                          : "Switched Windows apps to Light mode", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Windows App theme.");
        }
        break;

    case QS_CMD_SET_SYSTEM_DARK:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                             L"SystemUsesLightTheme", c->bval ? 0u : 1u);
        if (ok) {
            live->system_dark_mode = c->bval;
            broadcast_setting_change(L"ImmersiveColorSet");
            winkit_history_record("Quick Settings", "quick-settings", "Windows & Taskbar Theme",
                                  c->bval ? "Switched Windows shell to Dark mode"
                                          : "Switched Windows shell to Light mode", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Windows shell theme.");
        }
        break;

    case QS_CMD_SET_BOTH_DARK: {
        bool ok1 = reg_write_dword(HKEY_CURRENT_USER,
                                   L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                                   L"AppsUseLightTheme", c->bval ? 0u : 1u);
        bool ok2 = reg_write_dword(HKEY_CURRENT_USER,
                                   L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                                   L"SystemUsesLightTheme", c->bval ? 0u : 1u);
        if (ok1 || ok2) {
            if (ok1) live->apps_dark_mode = c->bval;
            if (ok2) live->system_dark_mode = c->bval;
            broadcast_setting_change(L"ImmersiveColorSet");
            snprintf(msg, sizeof msg, "Windows switched to %s Mode.", c->bval ? "Dark" : "Light");
            push_event(s, QS_EVENT_SUCCESS, msg);
            winkit_history_record("Quick Settings", "quick-settings", "Windows Theme", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not switch Windows theme.");
        }
        break;
    }

    case QS_CMD_SET_TRANSPARENCY:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                             L"EnableTransparency", c->bval ? 1u : 0u);
        if (ok) {
            live->transparency_enabled = c->bval;
            broadcast_setting_change(L"ImmersiveColorSet");
            winkit_history_record("Quick Settings", "quick-settings", "Transparency Effects",
                                  c->bval ? "Enabled Acrylic/Mica transparency"
                                          : "Disabled transparency effects", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update transparency setting.");
        }
        break;

    case QS_CMD_SET_ACCENT_TASKBAR:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                             L"ColorPrevalence", c->bval ? 1u : 0u);
        if (ok) {
            live->accent_on_taskbar = c->bval;
            broadcast_setting_change(L"ImmersiveColorSet");
            winkit_history_record("Quick Settings", "quick-settings", "Accent on Start & Taskbar",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update taskbar accent setting.");
        }
        break;

    case QS_CMD_SET_ACCENT_TITLEBARS:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\DWM",
                             L"ColorPrevalence", c->bval ? 1u : 0u);
        if (ok) {
            live->accent_on_titlebars = c->bval;
            broadcast_setting_change(L"ImmersiveColorSet");
            winkit_history_record("Quick Settings", "quick-settings", "Accent on Title Bars",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update title bar accent setting.");
        }
        break;

    case QS_CMD_SET_ANIMATIONS: {
        BOOL en = c->bval ? TRUE : FALSE;
        bool ok1 = SystemParametersInfoW(SPI_SETCLIENTAREAANIMATION, 0,
                                         (PVOID)(intptr_t)en,
                                         SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
        ANIMATIONINFO ai;
        ai.cbSize = sizeof ai;
        ai.iMinAnimate = c->bval ? 1 : 0;
        bool ok2 = SystemParametersInfoW(SPI_SETANIMATION, sizeof ai, &ai,
                                         SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
        if (ok1 || ok2) {
            live->animations_enabled = c->bval;
            winkit_history_record("Quick Settings", "quick-settings", "Window Animations",
                                  c->bval ? "Enabled UI animations" : "Reduced motion / disabled animations",
                                  "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update window animations.");
        }
        break;
    }

    case QS_CMD_SET_POWER_PLAN: {
        GUID g;
        if (parse_guid_str(c->text1, &g) && PowerSetActiveScheme(NULL, &g) == ERROR_SUCCESS) {
            read_power_state(live);
            snprintf(msg, sizeof msg, "Power plan switched to %s.",
                     c->text2[0] ? c->text2 : c->text1);
            push_event(s, QS_EVENT_SUCCESS, msg);
            winkit_history_record("Quick Settings", "quick-settings", "Active Power Plan", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not activate selected power plan.");
        }
        break;
    }

    case QS_CMD_SET_KEEP_AWAKE: {
        EXECUTION_STATE flags = ES_CONTINUOUS;
        if (c->bval) {
            flags |= ES_SYSTEM_REQUIRED;
            if (c->bval2) flags |= ES_DISPLAY_REQUIRED;
        }
        if (SetThreadExecutionState(flags) != 0) {
            s->worker_keep_awake = c->bval;
            s->worker_keep_display = c->bval2;
            live->keep_awake = c->bval;
            live->keep_display_awake = c->bval2;
            snprintf(msg, sizeof msg, "%s",
                     c->bval ? (c->bval2 ? "Keep Awake enabled (system & display)."
                                         : "Keep Awake enabled (system only).")
                             : "Keep Awake disabled — normal sleep restored.");
            push_event(s, QS_EVENT_INFO, msg);
            winkit_history_record("Quick Settings", "quick-settings", "Keep Awake", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Keep Awake execution state.");
        }
        break;
    }

    case QS_CMD_SET_SCREEN_TIMEOUT:
        ok = write_power_timeout(&k_guid_video_subgroup, &k_guid_video_powerdown,
                                 c->bval, c->uval);
        if (ok) {
            if (c->bval) live->screen_timeout_dc_sec = c->uval;
            else live->screen_timeout_ac_sec = c->uval;
            char tbuf[48];
            qs_format_timeout_label(c->uval, tbuf, sizeof tbuf);
            snprintf(msg, sizeof msg, "Screen timeout (%s): %s",
                     c->bval ? "Battery" : "Plugged in", tbuf);
            winkit_history_record("Quick Settings", "quick-settings", "Screen Timeout", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update screen turn-off timeout.");
        }
        break;

    case QS_CMD_SET_SLEEP_TIMEOUT:
        ok = write_power_timeout(&k_guid_sleep_subgroup, &k_guid_standby_timeout,
                                 c->bval, c->uval);
        if (ok) {
            if (c->bval) live->sleep_timeout_dc_sec = c->uval;
            else live->sleep_timeout_ac_sec = c->uval;
            char tbuf[48];
            qs_format_timeout_label(c->uval, tbuf, sizeof tbuf);
            snprintf(msg, sizeof msg, "Sleep timeout (%s): %s",
                     c->bval ? "Battery" : "Plugged in", tbuf);
            winkit_history_record("Quick Settings", "quick-settings", "Sleep Timeout", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update sleep timeout.");
        }
        break;

    case QS_CMD_SET_FAST_STARTUP:
        if (!s->is_admin) {
            push_event(s, QS_EVENT_WARNING, "Administrator privileges required to toggle Fast Startup.");
            break;
        }
        ok = reg_write_dword(HKEY_LOCAL_MACHINE,
                             L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Power",
                             L"HiberbootEnabled", c->bval ? 1u : 0u);
        if (ok) {
            live->fast_startup_enabled = c->bval;
            snprintf(msg, sizeof msg, "Windows Fast Startup %s.", c->bval ? "enabled" : "disabled");
            push_event(s, QS_EVENT_SUCCESS, msg);
            winkit_history_record("Quick Settings", "quick-settings", "Fast Startup", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Fast Startup setting.");
        }
        break;

    case QS_CMD_SET_HIBERNATION: {
        if (!s->is_admin) {
            push_event(s, QS_EVENT_WARNING, "Administrator privileges required to toggle Hibernation.");
            break;
        }
        DWORD code = 1;
        ok = run_hidden_cmd(c->bval ? "powercfg.exe /hibernate on" : "powercfg.exe /hibernate off", &code);
        if (ok) {
            read_power_state(live);
            snprintf(msg, sizeof msg, "Hibernation %s.", c->bval ? "enabled" : "disabled");
            push_event(s, QS_EVENT_SUCCESS, msg);
            winkit_history_record("Quick Settings", "quick-settings", "Hibernation", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "powercfg /hibernate failed (may not be supported on this PC).");
        }
        break;
    }

    case QS_CMD_SET_TASKBAR_CENTER:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                             L"TaskbarAl", c->bval ? 1u : 0u);
        if (ok) {
            live->taskbar_center = c->bval;
            broadcast_setting_change(L"TraySettings");
            winkit_history_record("Quick Settings", "quick-settings", "Taskbar Alignment",
                                  c->bval ? "Centered taskbar icons" : "Aligned taskbar icons left",
                                  "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update taskbar alignment.");
        }
        break;

    case QS_CMD_SET_TASKBAR_SEARCH: {
        DWORD v = 0;
        if (c->ival == QS_SEARCH_ICON) v = 1;
        else if (c->ival == QS_SEARCH_BOX) v = 2;
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Search",
                             L"SearchboxTaskbarMode", v);
        if (ok) {
            live->taskbar_search_mode = c->ival;
            broadcast_setting_change(L"TraySettings");
            static const char *const labels[] = { "Hidden", "Icon", "Search Box" };
            int li = (c->ival >= 0 && c->ival <= 2) ? c->ival : 0;
            snprintf(msg, sizeof msg, "Taskbar search set to %s", labels[li]);
            winkit_history_record("Quick Settings", "quick-settings", "Taskbar Search", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update taskbar search bar mode.");
        }
        break;
    }

    case QS_CMD_SET_TASKBAR_AUTOHIDE: {
        APPBARDATA abd;
        memset(&abd, 0, sizeof abd);
        abd.cbSize = sizeof abd;
        abd.lParam = c->bval ? ABS_AUTOHIDE : 0;
        SHAppBarMessage(ABM_SETSTATE, &abd);
        UINT_PTR st = SHAppBarMessage(ABM_GETSTATE, &abd);
        live->taskbar_autohide = (st & ABS_AUTOHIDE) != 0;
        winkit_history_record("Quick Settings", "quick-settings", "Auto-Hide Taskbar",
                              live->taskbar_autohide ? "Enabled" : "Disabled", "", true);
        break;
    }

    case QS_CMD_SET_TASKBAR_SECONDS:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                             L"ShowSecondsInSystemClock", c->bval ? 1u : 0u);
        if (ok) {
            live->taskbar_show_seconds = c->bval;
            broadcast_setting_change(L"TraySettings");
            winkit_history_record("Quick Settings", "quick-settings", "Taskbar Clock Seconds",
                                  c->bval ? "Shown" : "Hidden", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update taskbar clock seconds.");
        }
        break;

    case QS_CMD_SET_TASKBAR_END_TASK:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced\\TaskbarDeveloperSettings",
                             L"TaskbarEndTask", c->bval ? 1u : 0u);
        if (ok) {
            live->taskbar_end_task = c->bval;
            broadcast_setting_change(L"TraySettings");
            winkit_history_record("Quick Settings", "quick-settings", "Taskbar End Task",
                                  c->bval ? "Enabled right-click End Task" : "Disabled right-click End Task",
                                  "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Taskbar End Task setting.");
        }
        break;

    case QS_CMD_SET_SHOW_FILE_EXT: {
        SHELLSTATE ss;
        memset(&ss, 0, sizeof ss);
        ss.fShowExtensions = c->bval ? 1 : 0;
        SHGetSetSettings(&ss, SSF_SHOWEXTENSIONS, TRUE);
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                             L"HideFileExt", c->bval ? 0u : 1u);
        if (ok) {
            live->show_file_extensions = c->bval;
            notify_explorer_settings();
            winkit_history_record("Quick Settings", "quick-settings", "Show File Extensions",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update file extensions visibility.");
        }
        break;
    }

    case QS_CMD_SET_SHOW_HIDDEN: {
        SHELLSTATE ss;
        memset(&ss, 0, sizeof ss);
        ss.fShowAllObjects = c->bval ? 1 : 0;
        SHGetSetSettings(&ss, SSF_SHOWALLOBJECTS, TRUE);
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                             L"Hidden", c->bval ? 1u : 2u);
        if (ok) {
            live->show_hidden_files = c->bval;
            notify_explorer_settings();
            winkit_history_record("Quick Settings", "quick-settings", "Show Hidden Files",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update hidden files visibility.");
        }
        break;
    }

    case QS_CMD_SET_SHOW_PROTECTED: {
        SHELLSTATE ss;
        memset(&ss, 0, sizeof ss);
        ss.fShowSuperHidden = c->bval ? 1 : 0;
        SHGetSetSettings(&ss, SSF_SHOWSUPERHIDDEN, TRUE);
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                             L"ShowSuperHidden", c->bval ? 1u : 0u);
        if (ok) {
            live->show_protected_files = c->bval;
            notify_explorer_settings();
            winkit_history_record("Quick Settings", "quick-settings", "Show Protected System Files",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update protected system files visibility.");
        }
        break;
    }

    case QS_CMD_SET_SHOW_DESKTOP_ICONS: {
        HWND defview = find_desktop_defview();
        if (defview) {
            HWND lv = FindWindowExW(defview, NULL, L"SysListView32", NULL);
            if (lv) {
                bool currently_visible = (IsWindowVisible(lv) != FALSE);
                if (currently_visible != c->bval) {
                    DWORD_PTR res = 0;
                    SendMessageTimeoutW(defview, WM_COMMAND, 0x7402, 0,
                                        SMTO_ABORTIFHUNG, 500, &res);
                }
            }
        }
        SHELLSTATE ss;
        memset(&ss, 0, sizeof ss);
        ss.fHideIcons = c->bval ? 0 : 1;
        SHGetSetSettings(&ss, SSF_HIDEICONS, TRUE);
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                             L"HideIcons", c->bval ? 0u : 1u);
        if (ok) {
            live->show_desktop_icons = c->bval;
            broadcast_setting_change(L"ShellState");
            winkit_history_record("Quick Settings", "quick-settings", "Desktop Icons",
                                  c->bval ? "Shown" : "Hidden", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update desktop icons visibility.");
        }
        break;
    }

    case QS_CMD_SET_EXPLORER_COMPACT:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced",
                             L"UseCompactMode", c->bval ? 1u : 0u);
        if (ok) {
            live->explorer_compact_mode = c->bval;
            notify_explorer_settings();
            winkit_history_record("Quick Settings", "quick-settings", "Explorer Compact View",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Explorer compact view.");
        }
        break;

    case QS_CMD_SET_MOUSE_ACCEL: {
        int params[3] = { c->bval ? 6 : 0, c->bval ? 10 : 0, c->bval ? 1 : 0 };
        ok = SystemParametersInfoW(SPI_SETMOUSE, 0, params,
                                   SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
        if (ok) {
            live->mouse_acceleration = c->bval;
            winkit_history_record("Quick Settings", "quick-settings", "Mouse Acceleration",
                                  c->bval ? "Enabled pointer precision" : "Disabled pointer precision (1:1)",
                                  "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update mouse acceleration.");
        }
        break;
    }

    case QS_CMD_SET_MOUSE_SWAP:
        ok = SystemParametersInfoW(SPI_SETMOUSEBUTTONSWAP, c->bval ? TRUE : FALSE, NULL,
                                   SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
        if (ok) {
            live->mouse_swap_buttons = c->bval;
            winkit_history_record("Quick Settings", "quick-settings", "Primary Mouse Button",
                                  c->bval ? "Swapped (Left-handed)" : "Standard (Right-handed)",
                                  "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not swap primary mouse button.");
        }
        break;

    case QS_CMD_SET_WINDOW_SNAPPING:
        ok = SystemParametersInfoW(SPI_SETWINARRANGING, 0,
                                   (PVOID)(intptr_t)(c->bval ? TRUE : FALSE),
                                   SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
        if (ok) {
            live->window_snapping = c->bval;
            winkit_history_record("Quick Settings", "quick-settings", "Window Snapping",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update window snapping.");
        }
        break;

    case QS_CMD_SET_CLIPBOARD_HISTORY:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Clipboard",
                             L"EnableClipboardHistory", c->bval ? 1u : 0u);
        if (ok) {
            live->clipboard_history = c->bval;
            winkit_history_record("Quick Settings", "quick-settings", "Clipboard History",
                                  c->bval ? "Enabled (Win+V)" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Clipboard History setting.");
        }
        break;

    case QS_CMD_SET_PRTSC_SNIP:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Control Panel\\Keyboard",
                             L"PrintScreenKeyForSnippingEnabled", c->bval ? 1u : 0u);
        if (ok) {
            live->prtsc_snipping_tool = c->bval;
            broadcast_setting_change(L"Keyboard");
            winkit_history_record("Quick Settings", "quick-settings", "Print Screen Snipping",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Print Screen shortcut setting.");
        }
        break;

    case QS_CMD_SET_NUMLOCK_STARTUP: {
        char existing[64] = { 0 };
        reg_read_sz(HKEY_CURRENT_USER, L"Control Panel\\Keyboard",
                    L"InitialKeyboardIndicators", existing, sizeof existing);
        char updated[64] = { 0 };
        qs_format_numlock_indicators(existing, c->bval, updated, sizeof updated);
        ok = reg_write_sz(HKEY_CURRENT_USER, L"Control Panel\\Keyboard",
                          L"InitialKeyboardIndicators", updated);
        if (ok) {
            live->numlock_on_startup = c->bval;
            winkit_history_record("Quick Settings", "quick-settings", "Num Lock on Startup",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Num Lock startup setting.");
        }
        break;
    }

    case QS_CMD_SET_NOTIFICATIONS:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications",
                             L"ToastEnabled", c->bval ? 1u : 0u);
        if (ok) {
            live->notifications_enabled = c->bval;
            winkit_history_record("Quick Settings", "quick-settings", "System Notifications",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Windows notifications setting.");
        }
        break;

    case QS_CMD_SET_LOCKSCREEN_NOTIFS:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\Notifications\\Settings",
                             L"NOC_GLOBAL_SETTING_ALLOW_TOASTS_ABOVE_LOCK", c->bval ? 1u : 0u);
        if (ok) {
            live->lockscreen_notifications = c->bval;
            winkit_history_record("Quick Settings", "quick-settings", "Lock Screen Notifications",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update lock screen notifications.");
        }
        break;

    case QS_CMD_SET_GAME_MODE: {
        bool ok1 = reg_write_dword(HKEY_CURRENT_USER, L"Software\\Microsoft\\GameBar",
                                   L"AutoGameModeEnabled", c->bval ? 1u : 0u);
        bool ok2 = reg_write_dword(HKEY_CURRENT_USER, L"Software\\Microsoft\\GameBar",
                                   L"AllowAutoGameMode", c->bval ? 1u : 0u);
        if (ok1 || ok2) {
            live->game_mode_enabled = c->bval;
            winkit_history_record("Quick Settings", "quick-settings", "Windows Game Mode",
                                  c->bval ? "Enabled" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Game Mode setting.");
        }
        break;
    }

    case QS_CMD_SET_STORAGE_SENSE:
        ok = reg_write_dword(HKEY_CURRENT_USER,
                             L"Software\\Microsoft\\Windows\\CurrentVersion\\StorageSense\\Parameters\\StoragePolicy",
                             L"01", c->bval ? 1u : 0u);
        if (ok) {
            live->storage_sense_enabled = c->bval;
            winkit_history_record("Quick Settings", "quick-settings", "Storage Sense",
                                  c->bval ? "Enabled automatic cleanup" : "Disabled", "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Storage Sense setting.");
        }
        break;

    case QS_CMD_SET_DEV_MODE:
        if (!s->is_admin) {
            push_event(s, QS_EVENT_WARNING, "Administrator privileges required to toggle Developer Mode.");
            break;
        }
        ok = reg_write_dword(HKEY_LOCAL_MACHINE,
                             L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AppModelUnlock",
                             L"AllowDevelopmentWithoutDevLicense", c->bval ? 1u : 0u);
        if (ok) {
            live->developer_mode_enabled = c->bval;
            snprintf(msg, sizeof msg, "Windows Developer Mode %s.", c->bval ? "enabled" : "disabled");
            push_event(s, QS_EVENT_SUCCESS, msg);
            winkit_history_record("Quick Settings", "quick-settings", "Developer Mode", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Windows Developer Mode.");
        }
        break;

    case QS_CMD_SET_RDP: {
        if (!s->is_admin) {
            push_event(s, QS_EVENT_WARNING, "Administrator privileges required to toggle Remote Desktop.");
            break;
        }
        ok = reg_write_dword(HKEY_LOCAL_MACHINE,
                             L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server",
                             L"fDenyTSConnections", c->bval ? 0u : 1u);
        if (ok) {
            read_rdp_state(live);
            bool fw_ok = rdp_set_firewall_group(c->bval);
            bool custom_fw_ok = rdp_sync_custom_port_firewall(live->rdp_port, c->bval);
            if (c->bval) {
                (void)ensure_service_started(L"TermService", true);
            }
            read_rdp_state(live);
            if (c->bval) {
                if (live->rdp_home_edition) {
                    snprintf(msg, sizeof msg,
                             "Remote Desktop enabled in registry (note: Windows Home does not include native RDP host support).");
                    push_event(s, QS_EVENT_WARNING, msg);
                } else if (fw_ok && custom_fw_ok) {
                    snprintf(msg, sizeof msg,
                             "Remote Desktop (RDP) enabled on port %u — Firewall rule opened and service ready.",
                             (unsigned)live->rdp_port);
                    push_event(s, QS_EVENT_SUCCESS, msg);
                } else {
                    snprintf(msg, sizeof msg,
                             "Remote Desktop (RDP) enabled on port %u (verify Windows Firewall rules).",
                             (unsigned)live->rdp_port);
                    push_event(s, QS_EVENT_INFO, msg);
                }
            } else {
                snprintf(msg, sizeof msg,
                         (fw_ok && custom_fw_ok) ? "Remote Desktop (RDP) disabled and Firewall rules closed."
                                                 : "Remote Desktop (RDP) disabled.");
                push_event(s, QS_EVENT_SUCCESS, msg);
            }
            winkit_history_record("Quick Settings", "quick-settings", "Remote Desktop (RDP)", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Remote Desktop setting.");
        }
        break;
    }

    case QS_CMD_SET_RDP_NLA:
        if (!s->is_admin) {
            push_event(s, QS_EVENT_WARNING,
                       "Administrator privileges required to change Remote Desktop NLA.");
            break;
        }
        ok = reg_write_dword(HKEY_LOCAL_MACHINE,
                             L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server\\WinStations\\RDP-Tcp",
                             L"UserAuthentication", c->bval ? 1u : 0u);
        if (ok) {
            live->rdp_nla_enabled = c->bval;
            snprintf(msg, sizeof msg, "Remote Desktop Network Level Authentication (NLA) %s.",
                     c->bval ? "enabled" : "disabled");
            push_event(s, QS_EVENT_SUCCESS, msg);
            winkit_history_record("Quick Settings", "quick-settings", "Remote Desktop NLA", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Remote Desktop NLA setting.");
        }
        break;

    case QS_CMD_SET_RDP_PORT: {
        if (!s->is_admin) {
            push_event(s, QS_EVENT_WARNING,
                       "Administrator privileges required to change the Remote Desktop port.");
            break;
        }
        uint32_t port = c->uval;
        if (port < (uint32_t)QS_RDP_MIN_PORT || port > (uint32_t)QS_RDP_MAX_PORT) {
            push_event(s, QS_EVENT_ERROR, "Invalid Remote Desktop port (must be 1–65535).");
            break;
        }
        ok = reg_write_dword(HKEY_LOCAL_MACHINE,
                             L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server\\WinStations\\RDP-Tcp",
                             L"PortNumber", (DWORD)port);
        if (!ok) {
            push_event(s, QS_EVENT_ERROR, "Could not write Remote Desktop port to registry.");
            break;
        }

        read_rdp_state(live);
        bool fw_ok = rdp_sync_custom_port_firewall(port, live->rdp_enabled);
        if (live->rdp_enabled && port == (uint32_t)QS_RDP_DEFAULT_PORT) {
            (void)rdp_set_firewall_group(true);
        }

        if (live->rdp_enabled && !live->rdp_home_edition) {
            bool in_rdp_session = (GetSystemMetrics(SM_REMOTESESSION) != 0);
            if (in_rdp_session) {
                snprintf(msg, sizeof msg,
                         "RDP port saved as %u%s. Restart TermService or reboot when ready to reconnect.",
                         (unsigned)port, fw_ok ? " and Firewall updated" : "");
                push_event(s, QS_EVENT_INFO, msg);
            } else {
                bool svc_restarted = restart_term_service();
                read_rdp_state(live);
                if (svc_restarted) {
                    snprintf(msg, sizeof msg,
                             "Remote Desktop port changed to %u (%sTermService restarted).",
                             (unsigned)port, fw_ok ? "Firewall updated & " : "");
                    push_event(s, QS_EVENT_SUCCESS, msg);
                } else {
                    snprintf(msg, sizeof msg,
                             "RDP port saved as %u%s. Restart Remote Desktop Services or reboot to apply.",
                             (unsigned)port, fw_ok ? " and Firewall updated" : "");
                    push_event(s, QS_EVENT_INFO, msg);
                }
            }
        } else {
            snprintf(msg, sizeof msg,
                     "Remote Desktop port set to %u (will apply when Remote Desktop is enabled).",
                     (unsigned)port);
            push_event(s, QS_EVENT_SUCCESS, msg);
        }
        winkit_history_record("Quick Settings", "quick-settings", "Remote Desktop Port", msg, "", true);
        break;
    }

    case QS_CMD_SET_ANTIVIRUS: {
        if (!s->is_admin) {
            push_event(s, QS_EVENT_WARNING,
                       "Administrator privileges required to change Microsoft Defender Antivirus.");
            break;
        }
        read_antivirus_state(live);
        if (!live->antivirus_available) {
            push_event(s, QS_EVENT_ERROR,
                       "Microsoft Defender Antivirus is not available on this system.");
            break;
        }
        if (live->antivirus_third_party && !live->antivirus_service_enabled) {
            snprintf(msg, sizeof msg,
                     "Antivirus protection is managed by %s. Manage it in that app or Windows Security.",
                     live->antivirus_product[0] ? live->antivirus_product : "a third-party antivirus");
            push_event(s, QS_EVENT_WARNING, msg);
            break;
        }
        if (live->antivirus_tamper_protected) {
            push_event(s, QS_EVENT_WARNING,
                       "Tamper Protection is active in Windows Security. Turn it off there first to toggle Defender from WinKit.");
            break;
        }

        bool target_enable = c->bval;
        bool cleared_policy = false;
        if (target_enable) {
            if (live->antivirus_policy_disabled) {
                cleared_policy = clear_defender_realtime_policy();
            }
            if (!live->antivirus_service_enabled) {
                (void)ensure_service_started(L"WinDefend", false);
            }
        }

        DWORD wmi_rc = 0;
        bool wmi_ok = defender_set_realtime_wmi(!target_enable, &wmi_rc);

        for (int attempt = 0; attempt < 10; ++attempt) {
            read_antivirus_state(live);
            if (live->antivirus_enabled == target_enable) break;
            Sleep(150);
        }

        if (live->antivirus_enabled == target_enable) {
            if (target_enable) {
                snprintf(msg, sizeof msg, "%s",
                         cleared_policy
                             ? "Microsoft Defender Real-Time Protection enabled (local policy override cleared)."
                             : "Microsoft Defender Real-Time Protection enabled.");
                push_event(s, QS_EVENT_SUCCESS, msg);
            } else {
                snprintf(msg, sizeof msg, "Microsoft Defender Real-Time Protection disabled.");
                push_event(s, QS_EVENT_WARNING, msg);
            }
            winkit_history_record("Quick Settings", "quick-settings",
                                  "Microsoft Defender Antivirus", msg, "", true);
        } else if (live->antivirus_tamper_protected) {
            push_event(s, QS_EVENT_WARNING,
                       "Tamper Protection blocked the change. Turn off Tamper Protection in Windows Security first.");
            winkit_history_record("Quick Settings", "quick-settings",
                                  "Microsoft Defender Antivirus",
                                  "Blocked by Windows Security Tamper Protection", "", false);
        } else if (live->antivirus_policy_disabled) {
            push_event(s, QS_EVENT_WARNING,
                       "Microsoft Defender Real-Time Protection is locked by Windows Group Policy.");
            winkit_history_record("Quick Settings", "quick-settings",
                                  "Microsoft Defender Antivirus",
                                  "Blocked by Windows Group Policy", "", false);
        } else {
            snprintf(msg, sizeof msg,
                     "Could not %s Microsoft Defender Real-Time Protection%s (code 0x%08lx). Check Windows Security.",
                     target_enable ? "enable" : "disable",
                     wmi_ok ? "" : " via WMI",
                     (unsigned long)wmi_rc);
            push_event(s, QS_EVENT_ERROR, msg);
            winkit_history_record("Quick Settings", "quick-settings",
                                  "Microsoft Defender Antivirus", msg, "", false);
        }
        break;
    }

    case QS_CMD_SET_LONG_PATHS:
        if (!s->is_admin) {
            push_event(s, QS_EVENT_WARNING, "Administrator privileges required to toggle Long Paths.");
            break;
        }
        ok = reg_write_dword(HKEY_LOCAL_MACHINE,
                             L"SYSTEM\\CurrentControlSet\\Control\\FileSystem",
                             L"LongPathsEnabled", c->bval ? 1u : 0u);
        if (ok) {
            live->long_paths_enabled = c->bval;
            snprintf(msg, sizeof msg, "Win32 Long File Paths %s.", c->bval ? "enabled" : "disabled");
            push_event(s, QS_EVENT_SUCCESS, msg);
            winkit_history_record("Quick Settings", "quick-settings", "Win32 Long Paths", msg, "", true);
        } else {
            push_event(s, QS_EVENT_ERROR, "Could not update Win32 Long File Paths.");
        }
        break;

    case QS_CMD_RUN_ACTION:
        execute_quick_action(s, (qs_quick_action_id)c->ival);
        break;

    default:
        break;
    }
}

/* ---------------- Background Worker Loop ---------------- */

static unsigned __stdcall worker_main(void *arg) {
    qs_service *s = arg;
    HRESULT hr_co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool did_co = SUCCEEDED(hr_co);

    for (;;) {
        WaitForSingleObject(s->ev_work, INFINITE);

        for (;;) {
            bool do_shutdown = false;
            bool do_scan = false;

            bool do_vol_out = false; int vol_out = 0; uint64_t seq_vol_out = 0;
            bool do_vol_in = false;  int vol_in = 0;  uint64_t seq_vol_in = 0;
            bool do_bright = false;  int bright = 0;  uint64_t seq_bright = 0;
            bool do_mspeed = false;  int mspeed = 0;  uint64_t seq_mspeed = 0;
            bool do_scroll = false;  int scroll = 0;  uint64_t seq_scroll = 0;

            bool has_cmd = false;
            qs_cmd cmd;
            memset(&cmd, 0, sizeof cmd);

            qs_snapshot live_copy;

            lock_svc(s);
            if (s->shutdown) {
                do_shutdown = true;
            } else if (s->dirty_audio_out_vol) {
                do_vol_out = true;
                vol_out = s->target_audio_out_vol;
                seq_vol_out = s->seq_audio_out_vol;
                s->dirty_audio_out_vol = false;
                s->action_busy = true;
            } else if (s->dirty_audio_in_vol) {
                do_vol_in = true;
                vol_in = s->target_audio_in_vol;
                seq_vol_in = s->seq_audio_in_vol;
                s->dirty_audio_in_vol = false;
                s->action_busy = true;
            } else if (s->dirty_brightness) {
                do_bright = true;
                bright = s->target_brightness;
                seq_bright = s->seq_brightness;
                s->dirty_brightness = false;
                s->action_busy = true;
            } else if (s->dirty_mouse_speed) {
                do_mspeed = true;
                mspeed = s->target_mouse_speed;
                seq_mspeed = s->seq_mouse_speed;
                s->dirty_mouse_speed = false;
                s->action_busy = true;
            } else if (s->dirty_scroll_lines) {
                do_scroll = true;
                scroll = s->target_scroll_lines;
                seq_scroll = s->seq_scroll_lines;
                s->dirty_scroll_lines = false;
                s->action_busy = true;
            } else if (s->cmd_count > 0) {
                cmd = s->cmds[s->cmd_head];
                s->cmd_head = (s->cmd_head + 1) % QS_CMD_QUEUE_CAP;
                s->cmd_count--;
                has_cmd = true;
                s->action_busy = true;
            } else if (s->scan_requested) {
                do_scan = true;
                s->scan_requested = false;
                s->scan_busy = true;
            }
            live_copy = s->snap;
            unlock_svc(s);

            if (do_shutdown) break;
            if (!do_vol_out && !do_vol_in && !do_bright && !do_mspeed && !do_scroll &&
                !has_cmd && !do_scan) {
                break;
            }

            if (do_vol_out) {
                if (write_audio_volume(eRender, vol_out)) {
                    live_copy.audio_out_volume = vol_out;
                }
                lock_svc(s);
                s->snap.audio_out_volume = live_copy.audio_out_volume;
                if (seq_vol_out > s->completed_seq) s->completed_seq = seq_vol_out;
                s->generation++;
                s->action_busy = false;
                unlock_svc(s);
            } else if (do_vol_in) {
                if (write_audio_volume(eCapture, vol_in)) {
                    live_copy.audio_in_volume = vol_in;
                }
                lock_svc(s);
                s->snap.audio_in_volume = live_copy.audio_in_volume;
                if (seq_vol_in > s->completed_seq) s->completed_seq = seq_vol_in;
                s->generation++;
                s->action_busy = false;
                unlock_svc(s);
            } else if (do_bright) {
                if (write_brightness_state(s->worker_brightness_backend, bright)) {
                    live_copy.brightness_level = bright;
                }
                lock_svc(s);
                s->snap.brightness_level = live_copy.brightness_level;
                if (seq_bright > s->completed_seq) s->completed_seq = seq_bright;
                s->generation++;
                s->action_busy = false;
                unlock_svc(s);
            } else if (do_mspeed) {
                if (SystemParametersInfoW(SPI_SETMOUSESPEED, 0,
                                          (PVOID)(intptr_t)mspeed,
                                          SPIF_UPDATEINIFILE | SPIF_SENDCHANGE)) {
                    live_copy.mouse_speed = mspeed;
                }
                lock_svc(s);
                s->snap.mouse_speed = live_copy.mouse_speed;
                if (seq_mspeed > s->completed_seq) s->completed_seq = seq_mspeed;
                s->generation++;
                s->action_busy = false;
                unlock_svc(s);
            } else if (do_scroll) {
                if (SystemParametersInfoW(SPI_SETWHEELSCROLLLINES, (UINT)scroll, NULL,
                                          SPIF_UPDATEINIFILE | SPIF_SENDCHANGE)) {
                    live_copy.scroll_lines = scroll;
                }
                lock_svc(s);
                s->snap.scroll_lines = live_copy.scroll_lines;
                if (seq_scroll > s->completed_seq) s->completed_seq = seq_scroll;
                s->generation++;
                s->action_busy = false;
                unlock_svc(s);
            } else if (has_cmd) {
                execute_cmd(s, &cmd, &live_copy);
                lock_svc(s);
                s->snap = live_copy;
                if (cmd.seq > s->completed_seq) s->completed_seq = cmd.seq;
                s->generation++;
                s->action_busy = false;
                unlock_svc(s);
            } else if (do_scan) {
                qs_snapshot fresh;
                collect_full_snapshot(s, &fresh);
                lock_svc(s);
                s->snap = fresh;
                s->loaded = true;
                s->scan_busy = false;
                s->generation++;
                unlock_svc(s);
            }
        }

        lock_svc(s);
        bool exit_now = s->shutdown;
        unlock_svc(s);
        if (exit_now) break;
    }

    if (s->worker_keep_awake) {
        SetThreadExecutionState(ES_CONTINUOUS);
        s->worker_keep_awake = false;
    }
    if (did_co) CoUninitialize();
    return 0;
}

/* ---------------- Public Lifecycle & API ---------------- */

qs_service *qs_service_create(void) {
    qs_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    InitializeCriticalSection(&s->mu);
    s->is_admin = app_is_process_elevated();
    qs_snapshot_init(&s->snap);
    s->worker_keep_display = true;

    s->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_work) {
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    uintptr_t th = _beginthreadex(NULL, 0, worker_main, s, 0, NULL);
    if (!th) {
        CloseHandle(s->ev_work);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }
    s->th_worker = (HANDLE)th;
    return s;
}

void qs_service_destroy(qs_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->shutdown = true;
    unlock_svc(svc);
    if (svc->ev_work) SetEvent(svc->ev_work);
    if (svc->th_worker) {
        WaitForSingleObject(svc->th_worker, 5000);
        CloseHandle(svc->th_worker);
        svc->th_worker = NULL;
    }
    if (svc->ev_work) {
        CloseHandle(svc->ev_work);
        svc->ev_work = NULL;
    }
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void qs_service_get_status(qs_service *svc, qs_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!svc) return;
    lock_svc(svc);
    out->is_admin = svc->is_admin;
    out->scan_busy = svc->scan_busy;
    out->loaded = svc->loaded;
    out->action_busy = svc->action_busy || svc->cmd_count > 0 ||
                       svc->dirty_audio_out_vol || svc->dirty_audio_in_vol ||
                       svc->dirty_brightness || svc->dirty_mouse_speed ||
                       svc->dirty_scroll_lines;
    out->keep_awake_active = svc->snap.keep_awake;
    out->generation = svc->generation;
    out->submitted_seq = svc->submitted_seq;
    out->completed_seq = svc->completed_seq;
    unlock_svc(svc);
}

bool qs_service_is_busy(qs_service *svc) {
    if (!svc) return false;
    qs_service_status st;
    qs_service_get_status(svc, &st);
    return st.scan_busy || st.action_busy;
}

bool qs_service_copy_snapshot(qs_service *svc, qs_snapshot *out) {
    if (!svc || !out) return false;
    lock_svc(svc);
    *out = svc->snap;
    bool loaded = svc->loaded;
    unlock_svc(svc);
    return loaded;
}

bool qs_service_pop_event(qs_service *svc, qs_event *out) {
    if (!svc || !out) return false;
    bool got = false;
    lock_svc(svc);
    if (svc->event_count > 0) {
        *out = svc->events[svc->event_head];
        svc->event_head = (svc->event_head + 1) % QS_EVENT_CAP;
        svc->event_count--;
        got = true;
    }
    unlock_svc(svc);
    return got;
}

void qs_service_request_scan(qs_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->scan_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
}

static bool enqueue_cmd(qs_service *svc, const qs_cmd *cmd) {
    if (!svc || !cmd) return false;
    bool ok = false;
    lock_svc(svc);
    if (!svc->shutdown && svc->cmd_count < QS_CMD_QUEUE_CAP) {
        size_t idx = (svc->cmd_head + svc->cmd_count) % QS_CMD_QUEUE_CAP;
        svc->cmds[idx] = *cmd;
        svc->cmds[idx].seq = ++svc->submitted_seq;
        svc->cmd_count++;
        ok = true;
    }
    unlock_svc(svc);
    if (ok) SetEvent(svc->ev_work);
    return ok;
}

void qs_service_set_audio_out_volume(qs_service *svc, int percent) {
    if (!svc) return;
    lock_svc(svc);
    svc->target_audio_out_vol = qs_clamp_percent(percent);
    svc->seq_audio_out_vol = ++svc->submitted_seq;
    svc->dirty_audio_out_vol = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
}

void qs_service_set_audio_in_volume(qs_service *svc, int percent) {
    if (!svc) return;
    lock_svc(svc);
    svc->target_audio_in_vol = qs_clamp_percent(percent);
    svc->seq_audio_in_vol = ++svc->submitted_seq;
    svc->dirty_audio_in_vol = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
}

void qs_service_set_brightness(qs_service *svc, int percent) {
    if (!svc) return;
    lock_svc(svc);
    svc->target_brightness = qs_clamp_percent(percent);
    svc->seq_brightness = ++svc->submitted_seq;
    svc->dirty_brightness = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
}

void qs_service_set_mouse_speed(qs_service *svc, int speed) {
    if (!svc) return;
    lock_svc(svc);
    svc->target_mouse_speed = qs_clamp_mouse_speed(speed);
    svc->seq_mouse_speed = ++svc->submitted_seq;
    svc->dirty_mouse_speed = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
}

void qs_service_set_scroll_lines(qs_service *svc, int lines) {
    if (!svc) return;
    lock_svc(svc);
    svc->target_scroll_lines = qs_clamp_scroll_lines(lines);
    svc->seq_scroll_lines = ++svc->submitted_seq;
    svc->dirty_scroll_lines = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
}

static bool enqueue_bool_cmd(qs_service *svc, qs_cmd_kind kind, bool val) {
    qs_cmd c;
    memset(&c, 0, sizeof c);
    c.kind = kind;
    c.bval = val;
    return enqueue_cmd(svc, &c);
}

bool qs_service_set_audio_out_mute(qs_service *svc, bool muted) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_AUDIO_OUT_MUTE, muted);
}
bool qs_service_set_audio_in_mute(qs_service *svc, bool muted) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_AUDIO_IN_MUTE, muted);
}
bool qs_service_set_apps_dark(qs_service *svc, bool dark) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_APPS_DARK, dark);
}
bool qs_service_set_system_dark(qs_service *svc, bool dark) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_SYSTEM_DARK, dark);
}
bool qs_service_set_both_dark(qs_service *svc, bool dark) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_BOTH_DARK, dark);
}
bool qs_service_set_transparency(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_TRANSPARENCY, enabled);
}
bool qs_service_set_accent_taskbar(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_ACCENT_TASKBAR, enabled);
}
bool qs_service_set_accent_titlebars(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_ACCENT_TITLEBARS, enabled);
}
bool qs_service_set_animations(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_ANIMATIONS, enabled);
}

bool qs_service_set_power_plan(qs_service *svc, const char *guid_str, const char *plan_name) {
    if (!guid_str || !guid_str[0]) return false;
    qs_cmd c;
    memset(&c, 0, sizeof c);
    c.kind = QS_CMD_SET_POWER_PLAN;
    snprintf(c.text1, sizeof c.text1, "%s", guid_str);
    if (plan_name) snprintf(c.text2, sizeof c.text2, "%s", plan_name);
    return enqueue_cmd(svc, &c);
}

bool qs_service_set_keep_awake(qs_service *svc, bool enable, bool keep_display) {
    qs_cmd c;
    memset(&c, 0, sizeof c);
    c.kind = QS_CMD_SET_KEEP_AWAKE;
    c.bval = enable;
    c.bval2 = keep_display;
    return enqueue_cmd(svc, &c);
}

bool qs_service_set_screen_timeout(qs_service *svc, bool on_battery, uint32_t seconds) {
    qs_cmd c;
    memset(&c, 0, sizeof c);
    c.kind = QS_CMD_SET_SCREEN_TIMEOUT;
    c.bval = on_battery;
    c.uval = seconds;
    return enqueue_cmd(svc, &c);
}

bool qs_service_set_sleep_timeout(qs_service *svc, bool on_battery, uint32_t seconds) {
    qs_cmd c;
    memset(&c, 0, sizeof c);
    c.kind = QS_CMD_SET_SLEEP_TIMEOUT;
    c.bval = on_battery;
    c.uval = seconds;
    return enqueue_cmd(svc, &c);
}

bool qs_service_set_fast_startup(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_FAST_STARTUP, enabled);
}
bool qs_service_set_hibernation(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_HIBERNATION, enabled);
}
bool qs_service_set_taskbar_center(qs_service *svc, bool center) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_TASKBAR_CENTER, center);
}
bool qs_service_set_taskbar_search(qs_service *svc, int mode) {
    qs_cmd c;
    memset(&c, 0, sizeof c);
    c.kind = QS_CMD_SET_TASKBAR_SEARCH;
    c.ival = mode;
    return enqueue_cmd(svc, &c);
}
bool qs_service_set_taskbar_autohide(qs_service *svc, bool autohide) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_TASKBAR_AUTOHIDE, autohide);
}
bool qs_service_set_taskbar_seconds(qs_service *svc, bool show) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_TASKBAR_SECONDS, show);
}
bool qs_service_set_taskbar_end_task(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_TASKBAR_END_TASK, enabled);
}
bool qs_service_set_show_file_ext(qs_service *svc, bool show) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_SHOW_FILE_EXT, show);
}
bool qs_service_set_show_hidden(qs_service *svc, bool show) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_SHOW_HIDDEN, show);
}
bool qs_service_set_show_protected(qs_service *svc, bool show) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_SHOW_PROTECTED, show);
}
bool qs_service_set_show_desktop_icons(qs_service *svc, bool show) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_SHOW_DESKTOP_ICONS, show);
}
bool qs_service_set_explorer_compact(qs_service *svc, bool compact) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_EXPLORER_COMPACT, compact);
}
bool qs_service_set_mouse_accel(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_MOUSE_ACCEL, enabled);
}
bool qs_service_set_mouse_swap(qs_service *svc, bool swapped) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_MOUSE_SWAP, swapped);
}
bool qs_service_set_window_snapping(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_WINDOW_SNAPPING, enabled);
}
bool qs_service_set_clipboard_history(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_CLIPBOARD_HISTORY, enabled);
}
bool qs_service_set_prtsc_snip(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_PRTSC_SNIP, enabled);
}
bool qs_service_set_numlock_startup(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_NUMLOCK_STARTUP, enabled);
}
bool qs_service_set_notifications(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_NOTIFICATIONS, enabled);
}
bool qs_service_set_lockscreen_notifs(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_LOCKSCREEN_NOTIFS, enabled);
}
bool qs_service_set_game_mode(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_GAME_MODE, enabled);
}
bool qs_service_set_storage_sense(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_STORAGE_SENSE, enabled);
}
bool qs_service_set_dev_mode(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_DEV_MODE, enabled);
}
bool qs_service_set_rdp(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_RDP, enabled);
}
bool qs_service_set_rdp_nla(qs_service *svc, bool require_nla) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_RDP_NLA, require_nla);
}
bool qs_service_set_rdp_port(qs_service *svc, uint32_t port) {
    qs_cmd c;
    memset(&c, 0, sizeof c);
    c.kind = QS_CMD_SET_RDP_PORT;
    c.uval = port;
    return enqueue_cmd(svc, &c);
}
bool qs_service_set_antivirus(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_ANTIVIRUS, enabled);
}
bool qs_service_set_long_paths(qs_service *svc, bool enabled) {
    return enqueue_bool_cmd(svc, QS_CMD_SET_LONG_PATHS, enabled);
}

bool qs_service_run_action(qs_service *svc, qs_quick_action_id action_id) {
    if (action_id < 0 || action_id >= QS_ACTION_COUNT) return false;
    qs_cmd c;
    memset(&c, 0, sizeof c);
    c.kind = QS_CMD_RUN_ACTION;
    c.ival = (int)action_id;
    return enqueue_cmd(svc, &c);
}

bool qs_service_open_shortcut(qs_service *svc, const char *label, const char *target) {
    if (!target || !target[0]) return false;
    bool ok = launch_target_sta(target);
    if (!ok && svc) {
        char msg[200];
        snprintf(msg, sizeof msg, "Could not open %s.", (label && label[0]) ? label : target);
        push_event(svc, QS_EVENT_ERROR, msg);
    }
    return ok;
}
