#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <oleauto.h>
#include <shellapi.h>
#include <tlhelp32.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4201)
#endif
#include <netfw.h>
#include <wlanapi.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include "network_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    NETWORK_EVENT_CAP = 32,
    NETWORK_ACTION_CAP = 32,
    NETWORK_MAX_FW_RULES = 4096,
    NETWORK_DNS_TIMEOUT_MS = 1200,
    NETWORK_DNS_SAMPLES = 2,
    NETWORK_CMD_TIMEOUT_MS = 15000,
};

/* Local COM GUID constants for Windows Firewall with Advanced Security so we
 * never fail to link across SDK / toolchain variations. */
static const CLSID k_clsid_netfw_policy2 = {
    0xE2B3C97F, 0x6AE1, 0x41AC, { 0x81, 0x7A, 0xF6, 0xF9, 0x21, 0x66, 0xD7, 0xDD }
};
static const IID k_iid_netfw_policy2 = {
    0x98325047, 0xC671, 0x4174, { 0x8D, 0x81, 0xDE, 0xFC, 0xD3, 0xF0, 0x31, 0x86 }
};
static const CLSID k_clsid_netfw_rule = {
    0x2C5BC43E, 0x3369, 0x4C33, { 0xAB, 0x0C, 0xBE, 0x94, 0x69, 0x67, 0x7A, 0xF4 }
};
static const IID k_iid_netfw_rule = {
    0xAF230D27, 0xBABA, 0x4E42, { 0xAC, 0xED, 0xF5, 0x24, 0xF2, 0x2C, 0xFC, 0xE2 }
};
static const IID k_iid_enum_variant = {
    0x00020404, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 }
};

/* Dynamic wlanapi.dll function pointers (no static link against wlanapi.lib) */
typedef DWORD (WINAPI *PFN_WlanOpenHandle)(DWORD, PVOID, PDWORD, PHANDLE);
typedef DWORD (WINAPI *PFN_WlanCloseHandle)(HANDLE, PVOID);
typedef DWORD (WINAPI *PFN_WlanEnumInterfaces)(HANDLE, PVOID, PWLAN_INTERFACE_INFO_LIST *);
typedef DWORD (WINAPI *PFN_WlanGetProfileList)(HANDLE, const GUID *, PVOID, PWLAN_PROFILE_INFO_LIST *);
typedef DWORD (WINAPI *PFN_WlanGetProfile)(HANDLE, const GUID *, LPCWSTR, PVOID, LPWSTR *, DWORD *, DWORD *);
typedef DWORD (WINAPI *PFN_WlanDeleteProfile)(HANDLE, const GUID *, LPCWSTR, PVOID);
typedef VOID  (WINAPI *PFN_WlanFreeMemory)(PVOID);

typedef struct {
    HMODULE mod;
    PFN_WlanOpenHandle open_handle;
    PFN_WlanCloseHandle close_handle;
    PFN_WlanEnumInterfaces enum_interfaces;
    PFN_WlanGetProfileList get_profile_list;
    PFN_WlanGetProfile get_profile;
    PFN_WlanDeleteProfile delete_profile;
    PFN_WlanFreeMemory free_memory;
} wlan_api;

typedef HRESULT (WINAPI *PFN_SHLoadIndirectString)(PCWSTR, PWSTR, UINT, void **);

typedef enum {
    ACT_NONE = 0,
    ACT_APPLY_DNS,
    ACT_FLUSH_DNS,
    ACT_SAVE_HOSTS,
    ACT_RESTORE_HOSTS,
    ACT_KILL_PROCESS,
    ACT_WIFI_REVEAL,
    ACT_WIFI_FORGET,
    ACT_FW_ADD_RULE,
    ACT_FW_ADD_PORT_RULE,
    ACT_FW_TOGGLE_RULE,
    ACT_FW_SET_ACTION,
    ACT_FW_DELETE_RULE,
} network_action_kind;

typedef struct {
    network_action_kind kind;
    char label[160];
    char name[256];
    char primary[64];
    char secondary[64];
    char extra[256];
    char path[512];
    char ports[128];
    char *heap_text;
    uint32_t pid;
    network_fw_action fw_action;
    network_fw_direction fw_dir;
    network_fw_dir_mode fw_dir_mode;
    network_port_proto_mode port_proto_mode;
    int fw_protocol;
    uint32_t fw_profiles;
    bool flag;
} network_action;

struct network_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;
    bool wsa_ready;

    char hosts_path[512];
    char hosts_backup_path[512];

    HANDLE ev_work;
    HANDLE th_worker;

    bool scan_adapters_req;
    bool bench_dns_req;
    bool scan_hosts_req;
    bool scan_conns_req;
    bool scan_wifi_req;
    bool scan_fw_req;

    bool adapters_busy;
    bool adapters_loaded;
    uint64_t adapters_gen;
    char adapters_error[256];

    bool bench_busy;
    uint64_t bench_gen;
    char bench_error[256];

    bool hosts_busy;
    bool hosts_loaded;
    bool hosts_backup_exists;
    uint64_t hosts_gen;
    char hosts_error[256];

    bool conns_busy;
    bool conns_loaded;
    uint64_t conns_gen;
    char conns_error[256];

    bool wifi_busy;
    bool wifi_loaded;
    bool wifi_available;
    size_t wifi_interface_count;
    uint64_t wifi_gen;
    char wifi_info[256];
    char wifi_error[256];

    bool fw_busy;
    bool fw_loaded;
    uint64_t fw_gen;
    char fw_error[256];

    network_adapter_list adapters;
    network_dns_bench_result bench;
    network_hosts_doc hosts;
    network_conn_list conns;
    network_wifi_list wifi;
    network_fw_status fw_status;
    network_fw_rule_list fw_rules;

    network_action actions[NETWORK_ACTION_CAP];
    size_t action_head;
    size_t action_count;
    bool action_busy;
    char active_action_label[160];

    network_event events[NETWORK_EVENT_CAP];
    size_t event_head;
    size_t event_count;
};

/* ---------------- UTF-8 / Wide / Error Helpers ---------------- */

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

static bool utf8_to_wide_buf(const char *s, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = L'\0';
    if (!s || !s[0]) return true;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
    if (n <= 0) {
        out[0] = L'\0';
        return false;
    }
    out[cap - 1] = L'\0';
    return true;
}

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

static void format_win32_error(DWORD err, char *out, size_t cap) {
    if (!out || cap == 0) return;
    wchar_t wbuf[256] = { 0 };
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, err, 0, wbuf, 255, NULL);
    if (n > 0) {
        while (n > 0 && (wbuf[n - 1] == L'\r' || wbuf[n - 1] == L'\n' || wbuf[n - 1] == L' ')) {
            wbuf[--n] = L'\0';
        }
        wide_to_utf8(wbuf, out, cap);
    } else {
        snprintf(out, cap, "Windows error 0x%08lX", (unsigned long)err);
    }
}

static bool file_exists_utf8(const char *path) {
    if (!path || !path[0]) return false;
    wchar_t wpath[1024];
    if (!utf8_to_wide_buf(path, wpath, 1024)) return false;
    DWORD attr = GetFileAttributesW(wpath);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static char *read_file_utf8(const char *path, size_t *len_out) {
    if (len_out) *len_out = 0;
    if (!path || !path[0]) return NULL;
    wchar_t wpath[1024];
    if (!utf8_to_wide_buf(path, wpath, 1024)) return NULL;

    HANDLE h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 16LL * 1024LL * 1024LL) {
        CloseHandle(h);
        return NULL;
    }
    size_t size = (size_t)sz.QuadPart;
    char *buf = malloc(size + 1);
    if (!buf) {
        CloseHandle(h);
        return NULL;
    }
    DWORD got = 0;
    BOOL ok = (size == 0) ? TRUE : ReadFile(h, buf, (DWORD)size, &got, NULL);
    CloseHandle(h);
    if (!ok) {
        free(buf);
        return NULL;
    }
    buf[got] = '\0';
    if (len_out) *len_out = (size_t)got;
    return buf;
}

static bool write_file_bytes_utf8(const char *path, const void *data, size_t len, DWORD *err_out) {
    if (err_out) *err_out = 0;
    if (!path || !path[0] || (!data && len > 0)) {
        if (err_out) *err_out = ERROR_INVALID_PARAMETER;
        return false;
    }
    wchar_t wpath[1024];
    if (!utf8_to_wide_buf(path, wpath, 1024)) {
        if (err_out) *err_out = ERROR_INVALID_NAME;
        return false;
    }

    DWORD attr = GetFileAttributesW(wpath);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY)) {
        SetFileAttributesW(wpath, attr & ~(DWORD)FILE_ATTRIBUTE_READONLY);
    }

    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD last_err = 0;
    for (int attempt = 0; attempt < 3; ++attempt) {
        h = CreateFileW(wpath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) break;
        last_err = GetLastError();
        if (last_err != ERROR_SHARING_VIOLATION) break;
        Sleep(120);
    }
    if (h == INVALID_HANDLE_VALUE) {
        if (err_out) *err_out = last_err;
        return false;
    }

    const uint8_t *bytes = (const uint8_t *)data;
    size_t written = 0;
    bool ok = true;
    while (written < len) {
        DWORD chunk = (len - written > 65536u) ? 65536u : (DWORD)(len - written);
        DWORD wrote = 0;
        if (!WriteFile(h, bytes + written, chunk, &wrote, NULL) || wrote != chunk) {
            if (err_out) *err_out = GetLastError();
            ok = false;
            break;
        }
        written += wrote;
    }
    FlushFileBuffers(h);
    CloseHandle(h);
    return ok;
}

static void push_event_locked(network_service *svc, network_event_level level, const char *msg) {
    if (!svc || !msg || !msg[0]) return;
    if (svc->event_count == NETWORK_EVENT_CAP) {
        svc->event_head = (svc->event_head + 1) % NETWORK_EVENT_CAP;
        svc->event_count--;
    }
    size_t idx = (svc->event_head + svc->event_count) % NETWORK_EVENT_CAP;
    svc->events[idx].level = level;
    snprintf(svc->events[idx].message, sizeof svc->events[idx].message, "%s", msg);
    svc->event_count++;
}

static void push_event(network_service *svc, network_event_level level, const char *msg) {
    EnterCriticalSection(&svc->mu);
    push_event_locked(svc, level, msg);
    LeaveCriticalSection(&svc->mu);
}

static bool enqueue_action(network_service *svc, const network_action *act) {
    if (!svc || !act) return false;
    EnterCriticalSection(&svc->mu);
    if (svc->shutdown || svc->action_count >= NETWORK_ACTION_CAP) {
        LeaveCriticalSection(&svc->mu);
        return false;
    }
    size_t idx = (svc->action_head + svc->action_count) % NETWORK_ACTION_CAP;
    svc->actions[idx] = *act;
    svc->action_count++;
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);
    return true;
}

/* ---------------- Hidden Process Runner (netsh / ipconfig) ---------------- */

static bool run_hidden_system_cmd(const wchar_t *exe_name, const wchar_t *args,
                                  DWORD *exit_code_out, char *output_out, size_t output_cap) {
    if (exit_code_out) *exit_code_out = 1;
    if (output_out && output_cap > 0) output_out[0] = '\0';

    wchar_t sysdir[MAX_PATH] = { 0 };
    UINT n = GetSystemDirectoryW(sysdir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;

    wchar_t cmd[1536];
    _snwprintf(cmd, 1536, L"\"%ls\\%ls\" %ls", sysdir, exe_name, args ? args : L"");
    cmd[1535] = L'\0';

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;

    HANDLE h_read = NULL, h_write = NULL;
    if (!CreatePipe(&h_read, &h_write, &sa, 0)) return false;
    SetHandleInformation(h_read, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = h_write;
    si.hStdError = h_write;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);

    BOOL created = CreateProcessW(NULL, cmd, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(h_write);
    if (!created) {
        CloseHandle(h_read);
        return false;
    }

    char buf[1024];
    size_t out_len = 0;
    ULONGLONG start_ms = GetTickCount64();

    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(h_read, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD to_read = avail < sizeof(buf) - 1 ? avail : (DWORD)(sizeof(buf) - 1);
            DWORD got = 0;
            if (ReadFile(h_read, buf, to_read, &got, NULL) && got > 0) {
                if (output_out && output_cap > 1 && out_len + 1 < output_cap) {
                    size_t copy = got;
                    if (out_len + copy >= output_cap) copy = output_cap - 1 - out_len;
                    memcpy(output_out + out_len, buf, copy);
                    out_len += copy;
                    output_out[out_len] = '\0';
                }
            }
            continue;
        }

        DWORD wr = WaitForSingleObject(pi.hProcess, 40);
        if (wr == WAIT_OBJECT_0) {
            /* Drain any remaining bytes after process exit */
            while (PeekNamedPipe(h_read, NULL, 0, NULL, &avail, NULL) && avail > 0) {
                DWORD to_read = avail < sizeof(buf) - 1 ? avail : (DWORD)(sizeof(buf) - 1);
                DWORD got = 0;
                if (!ReadFile(h_read, buf, to_read, &got, NULL) || got == 0) break;
                if (output_out && output_cap > 1 && out_len + 1 < output_cap) {
                    size_t copy = got;
                    if (out_len + copy >= output_cap) copy = output_cap - 1 - out_len;
                    memcpy(output_out + out_len, buf, copy);
                    out_len += copy;
                    output_out[out_len] = '\0';
                }
            }
            break;
        }
        if (GetTickCount64() - start_ms > NETWORK_CMD_TIMEOUT_MS) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(h_read);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return false;
        }
    }

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (exit_code_out) *exit_code_out = code;

    CloseHandle(h_read);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

static bool is_safe_adapter_name(const char *name) {
    if (!name || !name[0]) return false;
    for (const char *p = name; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == '"' || c == '\r' || c == '\n') return false;
    }
    return true;
}

/* ---------------- 1. Adapters & DNS Benchmark ---------------- */

static bool is_virtual_adapter_desc(const char *desc, const char *friendly) {
    static const char *const k_virt[] = {
        "Hyper-V", "vEthernet", "VMware", "VirtualBox", "Virtual",
        "TAP-", "Wintun", "WireGuard", "Tailscale", "ZeroTier",
        "VPN", "WSL", "Bluetooth", "Npcap", "Loopback", "KM-TEST",
        "Hamachi", "OpenVPN", "Cisco AnyConnect", "NordLynx",
    };
    for (size_t i = 0; i < sizeof(k_virt) / sizeof(k_virt[0]); ++i) {
        if (winkit_str_contains_ci(desc, k_virt[i]) ||
            winkit_str_contains_ci(friendly, k_virt[i])) {
            return true;
        }
    }
    return false;
}

static bool is_win_site_local_dns_placeholder(const char *addr) {
    return addr && winkit_str_starts_with_ci(addr, "fec0:0:0:ffff::");
}

static bool sockaddr_to_ip(const SOCKADDR *sa, char *out, size_t cap) {
    if (!sa || !out || cap == 0) return false;
    out[0] = '\0';
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;
        return InetNtopA(AF_INET, &sin->sin_addr, out, cap) != NULL;
    }
    if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)sa;
        return InetNtopA(AF_INET6, &sin6->sin6_addr, out, cap) != NULL;
    }
    return false;
}

static bool scan_adapters_impl(network_adapter_list *out, char *err, size_t err_cap) {
    network_adapter_list_free(out);
    network_adapter_list_init(out);

    ULONG flags = GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG buf_len = 64 * 1024;
    IP_ADAPTER_ADDRESSES *addrs = NULL;
    ULONG ret = ERROR_BUFFER_OVERFLOW;

    for (int tries = 0; tries < 4; ++tries) {
        free(addrs);
        addrs = malloc(buf_len);
        if (!addrs) {
            snprintf(err, err_cap, "Out of memory allocating adapter buffer.");
            return false;
        }
        ret = GetAdaptersAddresses(AF_UNSPEC, flags, NULL, addrs, &buf_len);
        if (ret != ERROR_BUFFER_OVERFLOW) break;
    }

    if (ret != ERROR_SUCCESS) {
        free(addrs);
        format_win32_error(ret, err, err_cap);
        return false;
    }

    for (const IP_ADAPTER_ADDRESSES *cur = addrs; cur != NULL; cur = cur->Next) {
        if (cur->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;

        network_adapter a;
        memset(&a, 0, sizeof a);
        if (cur->AdapterName) {
            snprintf(a.id, sizeof a.id, "%s", cur->AdapterName);
        }
        wide_to_utf8(cur->FriendlyName, a.friendly_name, sizeof a.friendly_name);
        wide_to_utf8(cur->Description, a.description, sizeof a.description);
        a.if_index = cur->IfIndex;
        a.is_up = (cur->OperStatus == IfOperStatusUp);
        a.dhcp_enabled = (cur->Flags & IP_ADAPTER_DHCP_ENABLED) != 0;
        a.link_speed_bps = cur->ReceiveLinkSpeed;

        if (cur->IfType == IF_TYPE_IEEE80211) {
            a.type = NETWORK_ADAPTER_WIFI;
        } else if (cur->IfType == IF_TYPE_ETHERNET_CSMACD) {
            a.type = is_virtual_adapter_desc(a.description, a.friendly_name)
                   ? NETWORK_ADAPTER_VIRTUAL
                   : NETWORK_ADAPTER_ETHERNET;
        } else if (cur->IfType == IF_TYPE_TUNNEL ||
                   is_virtual_adapter_desc(a.description, a.friendly_name)) {
            a.type = NETWORK_ADAPTER_VIRTUAL;
        } else {
            a.type = NETWORK_ADAPTER_OTHER;
        }

        if (cur->PhysicalAddressLength == 6) {
            snprintf(a.mac_address, sizeof a.mac_address,
                     "%02X:%02X:%02X:%02X:%02X:%02X",
                     cur->PhysicalAddress[0], cur->PhysicalAddress[1],
                     cur->PhysicalAddress[2], cur->PhysicalAddress[3],
                     cur->PhysicalAddress[4], cur->PhysicalAddress[5]);
        }

        /* Unicast IPs */
        char link_local_v6[128] = { 0 };
        for (const IP_ADAPTER_UNICAST_ADDRESS *ua = cur->FirstUnicastAddress; ua; ua = ua->Next) {
            char ipbuf[128] = { 0 };
            if (!sockaddr_to_ip(ua->Address.lpSockaddr, ipbuf, sizeof ipbuf)) continue;
            if (ua->Address.lpSockaddr->sa_family == AF_INET) {
                if (!a.ipv4[0]) snprintf(a.ipv4, sizeof a.ipv4, "%s", ipbuf);
            } else if (ua->Address.lpSockaddr->sa_family == AF_INET6) {
                if (winkit_str_starts_with_ci(ipbuf, "fe80:")) {
                    if (!link_local_v6[0]) snprintf(link_local_v6, sizeof link_local_v6, "%s", ipbuf);
                } else {
                    if (!a.ipv6[0]) snprintf(a.ipv6, sizeof a.ipv6, "%s", ipbuf);
                }
            }
        }
        if (!a.ipv6[0] && link_local_v6[0]) {
            snprintf(a.ipv6, sizeof a.ipv6, "%s", link_local_v6);
        }

        /* Skip completely inactive tunnel stubs without any IP */
        if (cur->IfType == IF_TYPE_TUNNEL && !a.is_up && !a.ipv4[0] && !a.ipv6[0]) {
            continue;
        }

        /* Gateways */
        for (const IP_ADAPTER_GATEWAY_ADDRESS_LH *gw = cur->FirstGatewayAddress; gw; gw = gw->Next) {
            char gwbuf[128] = { 0 };
            if (!sockaddr_to_ip(gw->Address.lpSockaddr, gwbuf, sizeof gwbuf)) continue;
            if (gw->Address.lpSockaddr->sa_family == AF_INET) {
                snprintf(a.gateway, sizeof a.gateway, "%s", gwbuf);
                break;
            } else if (!a.gateway[0]) {
                snprintf(a.gateway, sizeof a.gateway, "%s", gwbuf);
            }
        }

        /* DNS servers (prefer IPv4 first for primary/secondary, keep all in dns_all) */
        size_t dns_all_pos = 0;
        char first_v6_dns[64] = { 0 };
        for (const IP_ADAPTER_DNS_SERVER_ADDRESS *ds = cur->FirstDnsServerAddress; ds; ds = ds->Next) {
            char dbuf[128] = { 0 };
            if (!sockaddr_to_ip(ds->Address.lpSockaddr, dbuf, sizeof dbuf)) continue;
            if (is_win_site_local_dns_placeholder(dbuf)) continue;

            if (ds->Address.lpSockaddr->sa_family == AF_INET) {
                if (!a.dns_primary[0]) snprintf(a.dns_primary, sizeof a.dns_primary, "%s", dbuf);
                else if (!a.dns_secondary[0]) snprintf(a.dns_secondary, sizeof a.dns_secondary, "%s", dbuf);
            } else if (!first_v6_dns[0]) {
                snprintf(first_v6_dns, sizeof first_v6_dns, "%s", dbuf);
            }

            if (dns_all_pos + 2 < sizeof a.dns_all) {
                int w = snprintf(a.dns_all + dns_all_pos, sizeof(a.dns_all) - dns_all_pos,
                                 "%s%s", dns_all_pos ? ", " : "", dbuf);
                if (w > 0) dns_all_pos += (size_t)w;
            }
        }
        if (!a.dns_primary[0] && first_v6_dns[0]) {
            snprintf(a.dns_primary, sizeof a.dns_primary, "%s", first_v6_dns);
        }

        network_adapter_list_push(out, &a);
    }

    free(addrs);
    return true;
}

static bool benchmark_dns_impl(network_service *svc, network_dns_bench_result *out,
                               char *err, size_t err_cap) {
    memset(out, 0, sizeof *out);
    out->fastest_index = -1;

    if (!svc->wsa_ready) {
        snprintf(err, err_cap, "Winsock2 is not initialized.");
        return false;
    }

    size_t preset_count = 0;
    const network_dns_preset *presets = network_dns_presets(&preset_count);
    size_t target_idx[NETWORK_MAX_DNS_PRESETS];
    size_t target_count = 0;

    for (size_t i = 0; i < preset_count && target_count < NETWORK_MAX_DNS_PRESETS; ++i) {
        if (presets[i].is_dhcp || !presets[i].primary_v4[0]) continue;
        target_idx[target_count] = i;
        network_dns_bench_entry *e = &out->entries[target_count];
        snprintf(e->preset_id, sizeof e->preset_id, "%s", presets[i].id);
        snprintf(e->ip, sizeof e->ip, "%s", presets[i].primary_v4);
        e->tested = true;
        e->reachable = false;
        e->latency_ms = -1.0;
        target_count++;
    }
    out->count = target_count;

    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    double inv_freq_ms = freq.QuadPart > 0 ? (1000.0 / (double)freq.QuadPart) : 0.0;

    double sum_ms[NETWORK_MAX_DNS_PRESETS] = { 0 };
    int ok_samples[NETWORK_MAX_DNS_PRESETS] = { 0 };

    for (int sample = 0; sample < NETWORK_DNS_SAMPLES; ++sample) {
        EnterCriticalSection(&svc->mu);
        bool stop = svc->shutdown;
        LeaveCriticalSection(&svc->mu);
        if (stop) break;

        SOCKET socks[NETWORK_MAX_DNS_PRESETS];
        uint16_t tx_ids[NETWORK_MAX_DNS_PRESETS];
        LARGE_INTEGER t_start[NETWORK_MAX_DNS_PRESETS];
        bool pending[NETWORK_MAX_DNS_PRESETS];
        size_t active = 0;

        for (size_t i = 0; i < target_count; ++i) {
            socks[i] = INVALID_SOCKET;
            pending[i] = false;
            tx_ids[i] = (uint16_t)(0x4B00u + (unsigned)(sample * 32) + (unsigned)i);

            SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            if (s == INVALID_SOCKET) continue;

            u_long nonblock = 1;
            ioctlsocket(s, FIONBIO, &nonblock);

            struct sockaddr_in dst;
            memset(&dst, 0, sizeof dst);
            dst.sin_family = AF_INET;
            dst.sin_port = htons(53);
            if (InetPtonA(AF_INET, out->entries[i].ip, &dst.sin_addr) != 1) {
                closesocket(s);
                continue;
            }

            uint8_t qpkt[128];
            size_t qlen = network_build_dns_query(tx_ids[i], "example.com", qpkt, sizeof qpkt);
            if (qlen == 0) {
                closesocket(s);
                continue;
            }

            QueryPerformanceCounter(&t_start[i]);
            int sent = sendto(s, (const char *)qpkt, (int)qlen, 0,
                              (const struct sockaddr *)&dst, (int)sizeof dst);
            if (sent == (int)qlen) {
                socks[i] = s;
                pending[i] = true;
                active++;
            } else {
                closesocket(s);
            }
        }

        LARGE_INTEGER round_start;
        QueryPerformanceCounter(&round_start);

        while (active > 0) {
            EnterCriticalSection(&svc->mu);
            bool abort_now = svc->shutdown;
            LeaveCriticalSection(&svc->mu);
            if (abort_now) break;

            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            double elapsed_ms = (double)(now.QuadPart - round_start.QuadPart) * inv_freq_ms;
            if (elapsed_ms >= (double)NETWORK_DNS_TIMEOUT_MS) break;

            double remain_ms = (double)NETWORK_DNS_TIMEOUT_MS - elapsed_ms;
            if (remain_ms > 100.0) remain_ms = 100.0;

            fd_set readfds;
            FD_ZERO(&readfds);
            for (size_t i = 0; i < target_count; ++i) {
                if (pending[i] && socks[i] != INVALID_SOCKET) {
                    FD_SET(socks[i], &readfds);
                }
            }

            struct timeval tv;
            tv.tv_sec = 0;
            tv.tv_usec = (long)(remain_ms * 1000.0);
            if (tv.tv_usec < 1000) tv.tv_usec = 1000;

            int ready = select(0, &readfds, NULL, NULL, &tv);
            if (ready <= 0) continue;

            QueryPerformanceCounter(&now);
            for (size_t i = 0; i < target_count; ++i) {
                if (!pending[i] || socks[i] == INVALID_SOCKET) continue;
                if (!FD_ISSET(socks[i], &readfds)) continue;

                uint8_t rpkt[512];
                struct sockaddr_in from;
                int from_len = (int)sizeof from;
                int got = recvfrom(socks[i], (char *)rpkt, (int)sizeof rpkt, 0,
                                   (struct sockaddr *)&from, &from_len);
                if (got >= 12 && network_validate_dns_response(rpkt, (size_t)got, tx_ids[i])) {
                    double ms = (double)(now.QuadPart - t_start[i].QuadPart) * inv_freq_ms;
                    if (ms < 0.1) ms = 0.1;
                    sum_ms[i] += ms;
                    ok_samples[i]++;
                    pending[i] = false;
                    active--;
                }
            }
        }

        for (size_t i = 0; i < target_count; ++i) {
            if (socks[i] != INVALID_SOCKET) closesocket(socks[i]);
        }
    }

    int fastest = -1;
    double best_ms = 1e9;
    for (size_t i = 0; i < target_count; ++i) {
        (void)target_idx[i];
        if (ok_samples[i] > 0) {
            out->entries[i].reachable = true;
            out->entries[i].latency_ms = sum_ms[i] / (double)ok_samples[i];
            if (out->entries[i].latency_ms < best_ms) {
                best_ms = out->entries[i].latency_ms;
                fastest = (int)i;
            }
        }
    }
    if (fastest >= 0) {
        out->fastest_index = fastest;
        out->entries[fastest].is_fastest = true;
    }
    out->has_results = true;
    return true;
}

/* ---------------- 2. Hosts File Scan ---------------- */

static bool scan_hosts_impl(const network_service *svc, network_hosts_doc *out,
                            bool *backup_exists_out, char *err, size_t err_cap) {
    if (backup_exists_out) {
        *backup_exists_out = file_exists_utf8(svc->hosts_backup_path);
    }
    size_t len = 0;
    char *text = read_file_utf8(svc->hosts_path, &len);
    if (!text) {
        format_win32_error(GetLastError(), err, err_cap);
        return false;
    }
    bool ok = network_hosts_parse(text, out);
    free(text);
    if (!ok) {
        snprintf(err, err_cap, "Could not parse Windows hosts file.");
    }
    return ok;
}

/* ---------------- 3. Active Connections Scan ---------------- */

typedef struct {
    uint32_t pid;
    char name[128];
    char path[512];
} pid_info_entry;

typedef struct {
    pid_info_entry *items;
    size_t count;
    size_t cap;
} pid_cache;

static void pid_cache_free(pid_cache *c) {
    free(c->items);
    c->items = NULL;
    c->count = 0;
    c->cap = 0;
}

static bool pid_cache_push(pid_cache *c, const pid_info_entry *e) {
    if (c->count == c->cap) {
        size_t next = c->cap ? c->cap * 2 : 128;
        pid_info_entry *buf = realloc(c->items, next * sizeof(pid_info_entry));
        if (!buf) return false;
        c->items = buf;
        c->cap = next;
    }
    c->items[c->count++] = *e;
    return true;
}

static void pid_cache_seed_toolhelp(pid_cache *c) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    if (Process32FirstW(snap, &pe)) {
        do {
            pid_info_entry e;
            memset(&e, 0, sizeof e);
            e.pid = (uint32_t)pe.th32ProcessID;
            wide_to_utf8(pe.szExeFile, e.name, sizeof e.name);
            pid_cache_push(c, &e);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

static void pid_cache_lookup(pid_cache *c, uint32_t pid, char *name_out, size_t name_cap,
                             char *path_out, size_t path_cap) {
    name_out[0] = '\0';
    path_out[0] = '\0';

    if (pid == 0) {
        snprintf(name_out, name_cap, "System Idle Process");
        return;
    }
    if (pid == 4) {
        snprintf(name_out, name_cap, "System");
        return;
    }

    pid_info_entry *found = NULL;
    for (size_t i = 0; i < c->count; ++i) {
        if (c->items[i].pid == pid) {
            found = &c->items[i];
            break;
        }
    }

    if (found && found->path[0]) {
        snprintf(name_out, name_cap, "%s", found->name);
        snprintf(path_out, path_cap, "%s", found->path);
        return;
    }

    /* Try querying full image path via PROCESS_QUERY_LIMITED_INFORMATION */
    char queried_path[512] = { 0 };
    char queried_name[128] = { 0 };
    HANDLE hproc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hproc) {
        wchar_t wpath[512] = { 0 };
        DWORD wlen = 512;
        if (QueryFullProcessImageNameW(hproc, 0, wpath, &wlen)) {
            wide_to_utf8(wpath, queried_path, sizeof queried_path);
            const char *slash = strrchr(queried_path, '\\');
            snprintf(queried_name, sizeof queried_name, "%s",
                     (slash && slash[1]) ? slash + 1 : queried_path);
        }
        CloseHandle(hproc);
    }

    if (found) {
        if (queried_path[0]) snprintf(found->path, sizeof found->path, "%s", queried_path);
        if (!found->name[0] && queried_name[0]) snprintf(found->name, sizeof found->name, "%s", queried_name);
        snprintf(name_out, name_cap, "%s", found->name[0] ? found->name : "Unknown");
        snprintf(path_out, path_cap, "%s", found->path);
    } else {
        pid_info_entry e;
        memset(&e, 0, sizeof e);
        e.pid = pid;
        snprintf(e.name, sizeof e.name, "%s", queried_name[0] ? queried_name : "Unknown");
        snprintf(e.path, sizeof e.path, "%s", queried_path);
        pid_cache_push(c, &e);
        snprintf(name_out, name_cap, "%s", e.name);
        snprintf(path_out, path_cap, "%s", e.path);
    }
}

static bool scan_connections_impl(network_conn_list *out, char *err, size_t err_cap) {
    (void)err; (void)err_cap;
    network_conn_list_free(out);
    network_conn_list_init(out);

    pid_cache cache = { 0 };
    pid_cache_seed_toolhelp(&cache);

    /* TCP IPv4 */
    {
        DWORD size = 0;
        if (GetExtendedTcpTable(NULL, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == ERROR_INSUFFICIENT_BUFFER && size > 0) {
            size += 4096;
            MIB_TCPTABLE_OWNER_PID *tbl = malloc(size);
            if (tbl) {
                if (GetExtendedTcpTable(tbl, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                    for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                        const MIB_TCPROW_OWNER_PID *r = &tbl->table[i];
                        network_connection c;
                        memset(&c, 0, sizeof c);
                        c.proto = NETWORK_PROTO_TCP;
                        c.state = (r->dwState <= NETWORK_TCP_STATE_DELETE_TCB)
                                ? (network_tcp_state)r->dwState : NETWORK_TCP_STATE_NONE;
                        struct in_addr la, ra;
                        la.S_un.S_addr = r->dwLocalAddr;
                        ra.S_un.S_addr = r->dwRemoteAddr;
                        InetNtopA(AF_INET, &la, c.local_addr, sizeof c.local_addr);
                        c.local_port = ntohs((u_short)r->dwLocalPort);
                        network_format_endpoint(c.local_addr, c.local_port, false,
                                                c.local_endpoint, sizeof c.local_endpoint);
                        if (c.state == NETWORK_TCP_STATE_LISTEN) {
                            snprintf(c.remote_addr, sizeof c.remote_addr, "*");
                            c.remote_port = 0;
                            snprintf(c.remote_endpoint, sizeof c.remote_endpoint, "*:*");
                        } else {
                            InetNtopA(AF_INET, &ra, c.remote_addr, sizeof c.remote_addr);
                            c.remote_port = ntohs((u_short)r->dwRemotePort);
                            network_format_endpoint(c.remote_addr, c.remote_port, false,
                                                    c.remote_endpoint, sizeof c.remote_endpoint);
                        }
                        c.pid = r->dwOwningPid;
                        pid_cache_lookup(&cache, c.pid, c.process_name, sizeof c.process_name,
                                         c.image_path, sizeof c.image_path);
                        c.is_protected = network_is_protected_process(c.pid, c.process_name);
                        snprintf(c.id, sizeof c.id, "tcp:%s>%s:%u#%lu",
                                 c.local_endpoint, c.remote_endpoint, (unsigned)c.pid, (unsigned long)i);
                        network_conn_list_push(out, &c);
                    }
                }
                free(tbl);
            }
        }
    }

    /* TCP IPv6 */
    {
        DWORD size = 0;
        if (GetExtendedTcpTable(NULL, &size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == ERROR_INSUFFICIENT_BUFFER && size > 0) {
            size += 4096;
            MIB_TCP6TABLE_OWNER_PID *tbl = malloc(size);
            if (tbl) {
                if (GetExtendedTcpTable(tbl, &size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0) == NO_ERROR) {
                    for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                        const MIB_TCP6ROW_OWNER_PID *r = &tbl->table[i];
                        network_connection c;
                        memset(&c, 0, sizeof c);
                        c.proto = NETWORK_PROTO_TCP6;
                        c.state = (r->dwState <= NETWORK_TCP_STATE_DELETE_TCB)
                                ? (network_tcp_state)r->dwState : NETWORK_TCP_STATE_NONE;
                        InetNtopA(AF_INET6, r->ucLocalAddr, c.local_addr, sizeof c.local_addr);
                        c.local_port = ntohs((u_short)r->dwLocalPort);
                        network_format_endpoint(c.local_addr, c.local_port, true,
                                                c.local_endpoint, sizeof c.local_endpoint);
                        if (c.state == NETWORK_TCP_STATE_LISTEN) {
                            snprintf(c.remote_addr, sizeof c.remote_addr, "*");
                            c.remote_port = 0;
                            snprintf(c.remote_endpoint, sizeof c.remote_endpoint, "*:*");
                        } else {
                            InetNtopA(AF_INET6, r->ucRemoteAddr, c.remote_addr, sizeof c.remote_addr);
                            c.remote_port = ntohs((u_short)r->dwRemotePort);
                            network_format_endpoint(c.remote_addr, c.remote_port, true,
                                                    c.remote_endpoint, sizeof c.remote_endpoint);
                        }
                        c.pid = r->dwOwningPid;
                        pid_cache_lookup(&cache, c.pid, c.process_name, sizeof c.process_name,
                                         c.image_path, sizeof c.image_path);
                        c.is_protected = network_is_protected_process(c.pid, c.process_name);
                        snprintf(c.id, sizeof c.id, "tcp6:%s>%s:%u#%lu",
                                 c.local_endpoint, c.remote_endpoint, (unsigned)c.pid, (unsigned long)i);
                        network_conn_list_push(out, &c);
                    }
                }
                free(tbl);
            }
        }
    }

    /* UDP IPv4 */
    {
        DWORD size = 0;
        if (GetExtendedUdpTable(NULL, &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) == ERROR_INSUFFICIENT_BUFFER && size > 0) {
            size += 4096;
            MIB_UDPTABLE_OWNER_PID *tbl = malloc(size);
            if (tbl) {
                if (GetExtendedUdpTable(tbl, &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
                    for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                        const MIB_UDPROW_OWNER_PID *r = &tbl->table[i];
                        network_connection c;
                        memset(&c, 0, sizeof c);
                        c.proto = NETWORK_PROTO_UDP;
                        c.state = NETWORK_TCP_STATE_NONE;
                        struct in_addr la;
                        la.S_un.S_addr = r->dwLocalAddr;
                        InetNtopA(AF_INET, &la, c.local_addr, sizeof c.local_addr);
                        c.local_port = ntohs((u_short)r->dwLocalPort);
                        network_format_endpoint(c.local_addr, c.local_port, false,
                                                c.local_endpoint, sizeof c.local_endpoint);
                        snprintf(c.remote_addr, sizeof c.remote_addr, "*");
                        snprintf(c.remote_endpoint, sizeof c.remote_endpoint, "*:*");
                        c.pid = r->dwOwningPid;
                        pid_cache_lookup(&cache, c.pid, c.process_name, sizeof c.process_name,
                                         c.image_path, sizeof c.image_path);
                        c.is_protected = network_is_protected_process(c.pid, c.process_name);
                        snprintf(c.id, sizeof c.id, "udp:%s:%u#%lu",
                                 c.local_endpoint, (unsigned)c.pid, (unsigned long)i);
                        network_conn_list_push(out, &c);
                    }
                }
                free(tbl);
            }
        }
    }

    /* UDP IPv6 */
    {
        DWORD size = 0;
        if (GetExtendedUdpTable(NULL, &size, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0) == ERROR_INSUFFICIENT_BUFFER && size > 0) {
            size += 4096;
            MIB_UDP6TABLE_OWNER_PID *tbl = malloc(size);
            if (tbl) {
                if (GetExtendedUdpTable(tbl, &size, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
                    for (DWORD i = 0; i < tbl->dwNumEntries; ++i) {
                        const MIB_UDP6ROW_OWNER_PID *r = &tbl->table[i];
                        network_connection c;
                        memset(&c, 0, sizeof c);
                        c.proto = NETWORK_PROTO_UDP6;
                        c.state = NETWORK_TCP_STATE_NONE;
                        InetNtopA(AF_INET6, r->ucLocalAddr, c.local_addr, sizeof c.local_addr);
                        c.local_port = ntohs((u_short)r->dwLocalPort);
                        network_format_endpoint(c.local_addr, c.local_port, true,
                                                c.local_endpoint, sizeof c.local_endpoint);
                        snprintf(c.remote_addr, sizeof c.remote_addr, "*");
                        snprintf(c.remote_endpoint, sizeof c.remote_endpoint, "*:*");
                        c.pid = r->dwOwningPid;
                        pid_cache_lookup(&cache, c.pid, c.process_name, sizeof c.process_name,
                                         c.image_path, sizeof c.image_path);
                        c.is_protected = network_is_protected_process(c.pid, c.process_name);
                        snprintf(c.id, sizeof c.id, "udp6:%s:%u#%lu",
                                 c.local_endpoint, (unsigned)c.pid, (unsigned long)i);
                        network_conn_list_push(out, &c);
                    }
                }
                free(tbl);
            }
        }
    }

    pid_cache_free(&cache);
    return true;
}

/* ---------------- 4. Saved Wi-Fi Profiles (Dynamic wlanapi.dll) ---------------- */

static bool wlan_api_load(wlan_api *api) {
    memset(api, 0, sizeof *api);
    api->mod = LoadLibraryW(L"wlanapi.dll");
    if (!api->mod) return false;

    api->open_handle      = (PFN_WlanOpenHandle)GetProcAddress(api->mod, "WlanOpenHandle");
    api->close_handle     = (PFN_WlanCloseHandle)GetProcAddress(api->mod, "WlanCloseHandle");
    api->enum_interfaces  = (PFN_WlanEnumInterfaces)GetProcAddress(api->mod, "WlanEnumInterfaces");
    api->get_profile_list = (PFN_WlanGetProfileList)GetProcAddress(api->mod, "WlanGetProfileList");
    api->get_profile      = (PFN_WlanGetProfile)GetProcAddress(api->mod, "WlanGetProfile");
    api->delete_profile   = (PFN_WlanDeleteProfile)GetProcAddress(api->mod, "WlanDeleteProfile");
    api->free_memory      = (PFN_WlanFreeMemory)GetProcAddress(api->mod, "WlanFreeMemory");

    if (!api->open_handle || !api->close_handle || !api->enum_interfaces ||
        !api->get_profile_list || !api->get_profile || !api->delete_profile || !api->free_memory) {
        FreeLibrary(api->mod);
        memset(api, 0, sizeof *api);
        return false;
    }
    return true;
}

static void wlan_api_unload(wlan_api *api) {
    if (api && api->mod) {
        FreeLibrary(api->mod);
        memset(api, 0, sizeof *api);
    }
}

static void guid_to_str(const GUID *g, char *out, size_t cap) {
    snprintf(out, cap, "{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
             (unsigned long)g->Data1, (unsigned)g->Data2, (unsigned)g->Data3,
             (unsigned)g->Data4[0], (unsigned)g->Data4[1],
             (unsigned)g->Data4[2], (unsigned)g->Data4[3],
             (unsigned)g->Data4[4], (unsigned)g->Data4[5],
             (unsigned)g->Data4[6], (unsigned)g->Data4[7]);
}

static bool str_to_guid(const char *s, GUID *out) {
    if (!s || !out) return false;
    wchar_t ws[64];
    if (!utf8_to_wide_buf(s, ws, 64)) return false;
    return SUCCEEDED(CLSIDFromString(ws, out));
}

static bool scan_wifi_impl(network_wifi_list *out, bool *available_out,
                           size_t *iface_count_out, char *info_out, size_t info_cap,
                           char *err, size_t err_cap) {
    network_wifi_list_free(out);
    network_wifi_list_init(out);
    if (available_out) *available_out = false;
    if (iface_count_out) *iface_count_out = 0;
    if (info_out && info_cap > 0) info_out[0] = '\0';
    if (err && err_cap > 0) err[0] = '\0';

    wlan_api api;
    if (!wlan_api_load(&api)) {
        snprintf(info_out, info_cap,
                 "Windows Wireless LAN API (wlanapi.dll) is not available on this system.");
        return true;
    }

    DWORD neg_ver = 0;
    HANDLE hclient = NULL;
    DWORD r = api.open_handle(2, NULL, &neg_ver, &hclient);
    if (r != ERROR_SUCCESS) {
        wlan_api_unload(&api);
        if (r == ERROR_SERVICE_NOT_ACTIVE || r == RPC_S_SERVER_UNAVAILABLE || r == ERROR_NOT_FOUND) {
            snprintf(info_out, info_cap,
                     "WLAN AutoConfig service is not running (no active Wi-Fi subsystem detected).");
            return true;
        }
        format_win32_error(r, err, err_cap);
        return false;
    }

    PWLAN_INTERFACE_INFO_LIST if_list = NULL;
    r = api.enum_interfaces(hclient, NULL, &if_list);
    if (r != ERROR_SUCCESS || !if_list) {
        api.close_handle(hclient, NULL);
        wlan_api_unload(&api);
        snprintf(info_out, info_cap, "No wireless network adapters found on this PC.");
        return true;
    }

    if (iface_count_out) *iface_count_out = (size_t)if_list->dwNumberOfItems;
    if (if_list->dwNumberOfItems == 0) {
        api.free_memory(if_list);
        api.close_handle(hclient, NULL);
        wlan_api_unload(&api);
        snprintf(info_out, info_cap, "No wireless network adapters found on this PC.");
        return true;
    }

    if (available_out) *available_out = true;

    for (DWORD i = 0; i < if_list->dwNumberOfItems; ++i) {
        const WLAN_INTERFACE_INFO *ifi = &if_list->InterfaceInfo[i];
        char guid_str[64] = { 0 };
        char desc_str[192] = { 0 };
        guid_to_str(&ifi->InterfaceGuid, guid_str, sizeof guid_str);
        wide_to_utf8(ifi->strInterfaceDescription, desc_str, sizeof desc_str);

        PWLAN_PROFILE_INFO_LIST plist = NULL;
        if (api.get_profile_list(hclient, &ifi->InterfaceGuid, NULL, &plist) != ERROR_SUCCESS || !plist) {
            continue;
        }

        for (DWORD p = 0; p < plist->dwNumberOfItems; ++p) {
            const WLAN_PROFILE_INFO *pi = &plist->ProfileInfo[p];
            network_wifi_profile wp;
            memset(&wp, 0, sizeof wp);
            snprintf(wp.interface_guid, sizeof wp.interface_guid, "%s", guid_str);
            snprintf(wp.interface_desc, sizeof wp.interface_desc, "%s", desc_str);
            wide_to_utf8(pi->strProfileName, wp.profile_name, sizeof wp.profile_name);
            snprintf(wp.ssid, sizeof wp.ssid, "%s", wp.profile_name);
            snprintf(wp.id, sizeof wp.id, "%s::%s", wp.interface_guid, wp.profile_name);

            LPWSTR wxml = NULL;
            DWORD flags = 0;
            DWORD access = 0;
            if (api.get_profile(hclient, &ifi->InterfaceGuid, pi->strProfileName,
                                NULL, &wxml, &flags, &access) == ERROR_SUCCESS && wxml) {
                wide_to_utf8(wxml, wp.raw_xml, sizeof wp.raw_xml);
                network_parse_wifi_profile_xml(wp.raw_xml, &wp);
                api.free_memory(wxml);
            }
            network_wifi_list_push(out, &wp);
        }
        api.free_memory(plist);
    }

    api.free_memory(if_list);
    api.close_handle(hclient, NULL);
    wlan_api_unload(&api);
    return true;
}

/* ---------------- 5. App Firewall (Native COM INetFwPolicy2) ---------------- */

static void bstr_to_utf8_resolved(BSTR bstr, PFN_SHLoadIndirectString resolve_fn,
                                  char *raw_out, size_t raw_cap,
                                  char *disp_out, size_t disp_cap) {
    if (raw_out && raw_cap > 0) raw_out[0] = '\0';
    if (disp_out && disp_cap > 0) disp_out[0] = '\0';
    if (!bstr || !bstr[0]) return;

    if (raw_out && raw_cap > 0) {
        wide_to_utf8(bstr, raw_out, raw_cap);
    }
    if (disp_out && disp_cap > 0) {
        if (bstr[0] == L'@' && resolve_fn) {
            wchar_t resolved[512] = { 0 };
            if (SUCCEEDED(resolve_fn(bstr, resolved, 512, NULL)) && resolved[0]) {
                wide_to_utf8(resolved, disp_out, disp_cap);
                return;
            }
        }
        wide_to_utf8(bstr, disp_out, disp_cap);
    }
}

static bool scan_firewall_impl(network_fw_status *status_out, network_fw_rule_list *rules_out,
                               char *err, size_t err_cap) {
    memset(status_out, 0, sizeof *status_out);
    network_fw_rule_list_free(rules_out);
    network_fw_rule_list_init(rules_out);
    if (err && err_cap > 0) err[0] = '\0';

    INetFwPolicy2 *policy = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_netfw_policy2, NULL, CLSCTX_INPROC_SERVER,
                                  &k_iid_netfw_policy2, (void **)&policy);
    if (FAILED(hr) || !policy) {
        status_out->com_available = false;
        snprintf(err, err_cap,
                 "Windows Firewall COM service (INetFwPolicy2) is unavailable (HRESULT 0x%08lX).",
                 (unsigned long)hr);
        return false;
    }

    status_out->com_available = true;

    VARIANT_BOOL v_dom = VARIANT_FALSE, v_priv = VARIANT_FALSE, v_pub = VARIANT_FALSE;
    if (SUCCEEDED(INetFwPolicy2_get_FirewallEnabled(policy, NET_FW_PROFILE2_DOMAIN, &v_dom)))
        status_out->domain_enabled = (v_dom != VARIANT_FALSE);
    if (SUCCEEDED(INetFwPolicy2_get_FirewallEnabled(policy, NET_FW_PROFILE2_PRIVATE, &v_priv)))
        status_out->private_enabled = (v_priv != VARIANT_FALSE);
    if (SUCCEEDED(INetFwPolicy2_get_FirewallEnabled(policy, NET_FW_PROFILE2_PUBLIC, &v_pub)))
        status_out->public_enabled = (v_pub != VARIANT_FALSE);

    long cur_profiles = 0;
    if (SUCCEEDED(INetFwPolicy2_get_CurrentProfileTypes(policy, &cur_profiles))) {
        status_out->current_profiles = (uint32_t)cur_profiles;
    }

    HMODULE h_shlwapi = LoadLibraryW(L"shlwapi.dll");
    PFN_SHLoadIndirectString resolve_fn = h_shlwapi
        ? (PFN_SHLoadIndirectString)GetProcAddress(h_shlwapi, "SHLoadIndirectString")
        : NULL;

    INetFwRules *rules = NULL;
    hr = INetFwPolicy2_get_Rules(policy, &rules);
    if (SUCCEEDED(hr) && rules) {
        IUnknown *punk = NULL;
        if (SUCCEEDED(INetFwRules_get__NewEnum(rules, &punk)) && punk) {
            IEnumVARIANT *penum = NULL;
            if (SUCCEEDED(IUnknown_QueryInterface(punk, &k_iid_enum_variant, (void **)&penum)) && penum) {
                VARIANT var;
                VariantInit(&var);
                ULONG fetched = 0;
                size_t idx = 0;

                while (idx < NETWORK_MAX_FW_RULES &&
                       IEnumVARIANT_Next(penum, 1, &var, &fetched) == S_OK && fetched == 1) {
                    if (var.vt == VT_DISPATCH && var.pdispVal) {
                        INetFwRule *rule = NULL;
                        if (SUCCEEDED(IDispatch_QueryInterface(var.pdispVal, &k_iid_netfw_rule, (void **)&rule)) && rule) {
                            network_fw_rule item;
                            memset(&item, 0, sizeof item);

                            BSTR b = NULL;
                            if (SUCCEEDED(INetFwRule_get_Name(rule, &b)) && b) {
                                bstr_to_utf8_resolved(b, resolve_fn, item.raw_name, sizeof item.raw_name,
                                                      item.name, sizeof item.name);
                                SysFreeString(b);
                            }
                            b = NULL;
                            if (SUCCEEDED(INetFwRule_get_Description(rule, &b)) && b) {
                                bstr_to_utf8_resolved(b, resolve_fn, NULL, 0,
                                                      item.description, sizeof item.description);
                                SysFreeString(b);
                            }
                            b = NULL;
                            if (SUCCEEDED(INetFwRule_get_ApplicationName(rule, &b)) && b) {
                                wide_to_utf8(b, item.app_path, sizeof item.app_path);
                                SysFreeString(b);
                            }
                            b = NULL;
                            if (SUCCEEDED(INetFwRule_get_Grouping(rule, &b)) && b) {
                                bstr_to_utf8_resolved(b, resolve_fn, NULL, 0,
                                                      item.grouping, sizeof item.grouping);
                                SysFreeString(b);
                            }
                            b = NULL;
                            if (SUCCEEDED(INetFwRule_get_LocalPorts(rule, &b)) && b) {
                                wide_to_utf8(b, item.local_ports, sizeof item.local_ports);
                                SysFreeString(b);
                            }
                            b = NULL;
                            if (SUCCEEDED(INetFwRule_get_RemotePorts(rule, &b)) && b) {
                                wide_to_utf8(b, item.remote_ports, sizeof item.remote_ports);
                                SysFreeString(b);
                            }

                            long proto = NET_FW_IP_PROTOCOL_ANY;
                            if (SUCCEEDED(INetFwRule_get_Protocol(rule, &proto))) {
                                item.protocol = (int)proto;
                            } else {
                                item.protocol = NET_FW_IP_PROTOCOL_ANY;
                            }

                            NET_FW_RULE_DIRECTION dir = NET_FW_RULE_DIR_IN;
                            if (SUCCEEDED(INetFwRule_get_Direction(rule, &dir))) {
                                item.direction = (dir == NET_FW_RULE_DIR_OUT)
                                    ? NETWORK_FW_DIR_OUT : NETWORK_FW_DIR_IN;
                            } else {
                                item.direction = NETWORK_FW_DIR_IN;
                            }

                            NET_FW_ACTION act = NET_FW_ACTION_ALLOW;
                            if (SUCCEEDED(INetFwRule_get_Action(rule, &act))) {
                                item.action = (act == NET_FW_ACTION_BLOCK)
                                    ? NETWORK_FW_ACTION_BLOCK : NETWORK_FW_ACTION_ALLOW;
                            } else {
                                item.action = NETWORK_FW_ACTION_ALLOW;
                            }

                            long profs = NET_FW_PROFILE2_ALL;
                            if (SUCCEEDED(INetFwRule_get_Profiles(rule, &profs))) {
                                item.profiles_mask = (uint32_t)profs;
                            } else {
                                item.profiles_mask = NETWORK_FW_PROFILE_ALL;
                            }

                            VARIANT_BOOL en = VARIANT_FALSE;
                            if (SUCCEEDED(INetFwRule_get_Enabled(rule, &en))) {
                                item.enabled = (en != VARIANT_FALSE);
                            }

                            item.is_winkit_rule = network_fw_is_winkit_rule_name(item.name) ||
                                                  network_fw_is_winkit_rule_name(item.raw_name);

                            snprintf(item.id, sizeof item.id, "%d:%d:%zu:%s",
                                     (int)item.direction, (int)item.action, idx, item.name);
                            network_fw_rule_list_push(rules_out, &item);
                            INetFwRule_Release(rule);
                            ++idx;
                        }
                    }
                    VariantClear(&var);
                }
                IEnumVARIANT_Release(penum);
            }
            IUnknown_Release(punk);
        }
        INetFwRules_Release(rules);
    }

    if (h_shlwapi) FreeLibrary(h_shlwapi);
    INetFwPolicy2_Release(policy);
    return true;
}

/* ---------------- Action Execution ---------------- */

static void exec_apply_dns(network_service *svc, const network_action *act) {
    char msg[256];
    if (!svc->is_admin) {
        push_event(svc, NETWORK_EVENT_WARN,
                   "Administrator privileges are required to change DNS servers.");
        winkit_history_record("Network", "network", "Apply DNS",
                              act->name, "Restart WinKit as Administrator", false);
        return;
    }
    if (!is_safe_adapter_name(act->name)) {
        push_event(svc, NETWORK_EVENT_ERROR, "Invalid network adapter name.");
        return;
    }

    wchar_t wname[256];
    if (!utf8_to_wide_buf(act->name, wname, 256)) {
        push_event(svc, NETWORK_EVENT_ERROR, "Could not encode adapter name.");
        return;
    }

    bool ok = false;
    char cmd_out[512] = { 0 };
    DWORD code = 1;
    char detail[256] = { 0 };

    if (act->flag) {
        /* Automatic (DHCP) */
        wchar_t args[512];
        _snwprintf(args, 512, L"interface ipv4 set dnsservers name=\"%ls\" source=dhcp", wname);
        args[511] = L'\0';
        ok = run_hidden_system_cmd(L"netsh.exe", args, &code, cmd_out, sizeof cmd_out) && code == 0;
        snprintf(detail, sizeof detail, "%s -> Automatic (DHCP)", act->name);
    } else {
        if (!network_validate_ipv4(act->primary)) {
            push_event(svc, NETWORK_EVENT_ERROR, "Primary DNS must be a valid IPv4 address.");
            return;
        }
        if (act->secondary[0] && !network_validate_ipv4(act->secondary)) {
            push_event(svc, NETWORK_EVENT_ERROR, "Secondary DNS must be a valid IPv4 address.");
            return;
        }
        wchar_t wpri[64], wsec[64];
        utf8_to_wide_buf(act->primary, wpri, 64);
        utf8_to_wide_buf(act->secondary, wsec, 64);

        wchar_t args[512];
        _snwprintf(args, 512,
                   L"interface ipv4 set dnsservers name=\"%ls\" static %ls primary validate=no",
                   wname, wpri);
        args[511] = L'\0';
        ok = run_hidden_system_cmd(L"netsh.exe", args, &code, cmd_out, sizeof cmd_out) && code == 0;

        if (ok && act->secondary[0]) {
            _snwprintf(args, 512,
                       L"interface ipv4 add dnsservers name=\"%ls\" %ls index=2 validate=no",
                       wname, wsec);
            args[511] = L'\0';
            DWORD code2 = 1;
            char out2[256] = { 0 };
            if (!run_hidden_system_cmd(L"netsh.exe", args, &code2, out2, sizeof out2) || code2 != 0) {
                app_log_warn("network: add secondary dns returned %lu: %s", (unsigned long)code2, out2);
            }
        }
        snprintf(detail, sizeof detail, "%s -> %s (%s%s%s)",
                 act->name,
                 act->extra[0] ? act->extra : "Custom DNS",
                 act->primary,
                 act->secondary[0] ? " / " : "",
                 act->secondary);
    }

    if (ok) {
        DWORD fcode = 0;
        run_hidden_system_cmd(L"ipconfig.exe", L"/flushdns", &fcode, NULL, 0);
        snprintf(msg, sizeof msg, "Applied DNS on %s (%s).",
                 act->name, act->extra[0] ? act->extra : (act->flag ? "DHCP" : act->primary));
        push_event(svc, NETWORK_EVENT_OK, msg);
    } else {
        app_log_warn("network: netsh DNS apply failed (exit %lu): %s", (unsigned long)code, cmd_out);
        snprintf(msg, sizeof msg, "Could not apply DNS on %s (exit %lu).",
                 act->name, (unsigned long)code);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    winkit_history_record("Network", "network", "Apply DNS",
                          detail, "Switch back to Automatic (DHCP) in Network > DNS & Adapters", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_adapters_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_flush_dns(network_service *svc) {
    DWORD code = 1;
    char out[256] = { 0 };
    bool ok = run_hidden_system_cmd(L"ipconfig.exe", L"/flushdns", &code, out, sizeof out) && code == 0;
    push_event(svc, ok ? NETWORK_EVENT_OK : NETWORK_EVENT_ERROR,
               ok ? "Flushed Windows DNS resolver cache." : "Could not flush DNS resolver cache.");
    winkit_history_record("Network", "network", "Flush DNS Cache",
                          "ipconfig /flushdns", "", ok);
}

static void exec_save_hosts(network_service *svc, const network_action *act) {
    if (!svc->is_admin) {
        push_event(svc, NETWORK_EVENT_WARN,
                   "Administrator privileges are required to modify the Windows hosts file.");
        winkit_history_record("Network", "network", "Save Hosts File",
                              svc->hosts_path, "Restart WinKit as Administrator", false);
        return;
    }
    if (!act->heap_text) {
        push_event(svc, NETWORK_EVENT_ERROR, "No hosts file content to save.");
        return;
    }

    /* Auto-create hosts.winkit.bak before first write */
    if (svc->hosts_backup_path[0] && !file_exists_utf8(svc->hosts_backup_path)) {
        wchar_t wsrc[1024], wdst[1024];
        if (utf8_to_wide_buf(svc->hosts_path, wsrc, 1024) &&
            utf8_to_wide_buf(svc->hosts_backup_path, wdst, 1024)) {
            if (CopyFileW(wsrc, wdst, TRUE)) {
                app_log_info("network: created hosts backup at %s", svc->hosts_backup_path);
            }
        }
    }

    DWORD err = 0;
    bool ok = write_file_bytes_utf8(svc->hosts_path, act->heap_text, strlen(act->heap_text), &err);
    if (ok) {
        DWORD fcode = 0;
        run_hidden_system_cmd(L"ipconfig.exe", L"/flushdns", &fcode, NULL, 0);
        push_event(svc, NETWORK_EVENT_OK, "Saved Windows hosts file and flushed DNS cache.");
    } else {
        char ebuf[160], msg[256];
        format_win32_error(err, ebuf, sizeof ebuf);
        snprintf(msg, sizeof msg, "Could not save hosts file: %s", ebuf);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    winkit_history_record("Network", "network", "Save Hosts File",
                          svc->hosts_path, "Use Restore Backup in Network > Hosts File", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_hosts_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_restore_hosts(network_service *svc) {
    if (!svc->is_admin) {
        push_event(svc, NETWORK_EVENT_WARN,
                   "Administrator privileges are required to restore the hosts file backup.");
        return;
    }
    if (!file_exists_utf8(svc->hosts_backup_path)) {
        push_event(svc, NETWORK_EVENT_WARN, "No WinKit hosts backup file exists yet.");
        return;
    }

    size_t blen = 0;
    char *bak = read_file_utf8(svc->hosts_backup_path, &blen);
    if (!bak) {
        push_event(svc, NETWORK_EVENT_ERROR, "Could not read hosts backup file.");
        return;
    }

    DWORD err = 0;
    bool ok = write_file_bytes_utf8(svc->hosts_path, bak, blen, &err);
    free(bak);

    if (ok) {
        DWORD fcode = 0;
        run_hidden_system_cmd(L"ipconfig.exe", L"/flushdns", &fcode, NULL, 0);
        push_event(svc, NETWORK_EVENT_OK, "Restored original Windows hosts file from backup.");
    } else {
        char ebuf[160], msg[256];
        format_win32_error(err, ebuf, sizeof ebuf);
        snprintf(msg, sizeof msg, "Could not restore hosts backup: %s", ebuf);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    winkit_history_record("Network", "network", "Restore Hosts Backup",
                          svc->hosts_backup_path, "", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_hosts_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_kill_process(network_service *svc, const network_action *act) {
    char detail[192];
    snprintf(detail, sizeof detail, "%s (PID %u)", act->name[0] ? act->name : "Process", (unsigned)act->pid);

    if (network_is_protected_process(act->pid, act->name)) {
        push_event(svc, NETWORK_EVENT_WARN, "Refused to terminate protected Windows system process.");
        winkit_history_record("Network", "network", "End Process", detail, "", false);
        return;
    }

    HANDLE hproc = OpenProcess(PROCESS_TERMINATE, FALSE, act->pid);
    bool ok = false;
    DWORD err = 0;
    if (hproc) {
        ok = TerminateProcess(hproc, 1) != FALSE;
        if (!ok) err = GetLastError();
        CloseHandle(hproc);
    } else {
        err = GetLastError();
    }

    char msg[256];
    if (ok) {
        snprintf(msg, sizeof msg, "Ended process %s.", detail);
        push_event(svc, NETWORK_EVENT_OK, msg);
    } else {
        char ebuf[128];
        format_win32_error(err, ebuf, sizeof ebuf);
        snprintf(msg, sizeof msg, "Could not end %s: %s", detail, ebuf);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    winkit_history_record("Network", "network", "End Process", detail, "", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_conns_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_wifi_reveal(network_service *svc, const network_action *act) {
    wlan_api api;
    if (!wlan_api_load(&api)) {
        push_event(svc, NETWORK_EVENT_ERROR, "wlanapi.dll is unavailable.");
        return;
    }

    GUID guid;
    if (!str_to_guid(act->extra, &guid)) {
        wlan_api_unload(&api);
        push_event(svc, NETWORK_EVENT_ERROR, "Invalid Wi-Fi interface GUID.");
        return;
    }

    wchar_t wprof[256];
    if (!utf8_to_wide_buf(act->name, wprof, 256)) {
        wlan_api_unload(&api);
        return;
    }

    DWORD neg = 0;
    HANDLE hclient = NULL;
    DWORD r = api.open_handle(2, NULL, &neg, &hclient);
    if (r != ERROR_SUCCESS) {
        wlan_api_unload(&api);
        push_event(svc, NETWORK_EVENT_ERROR, "Could not open WLAN handle.");
        return;
    }

    LPWSTR wxml = NULL;
    DWORD flags = WLAN_PROFILE_GET_PLAINTEXT_KEY;
    DWORD access = 0;
    r = api.get_profile(hclient, &guid, wprof, NULL, &wxml, &flags, &access);
    if (r == ERROR_SUCCESS && wxml) {
        network_wifi_profile parsed;
        memset(&parsed, 0, sizeof parsed);
        char xml_utf8[4096];
        wide_to_utf8(wxml, xml_utf8, sizeof xml_utf8);
        api.free_memory(wxml);

        network_parse_wifi_profile_xml(xml_utf8, &parsed);

        EnterCriticalSection(&svc->mu);
        for (size_t i = 0; i < svc->wifi.count; ++i) {
            network_wifi_profile *wp = &svc->wifi.items[i];
            if (winkit_str_eq_ci(wp->interface_guid, act->extra) &&
                winkit_str_eq_ci(wp->profile_name, act->name)) {
                snprintf(wp->key_material, sizeof wp->key_material, "%s", parsed.key_material);
                wp->password_revealed = parsed.password_revealed;
                wp->key_protected = parsed.key_protected;
                svc->wifi_gen++;
                break;
            }
        }
        LeaveCriticalSection(&svc->mu);

        if (parsed.password_revealed && parsed.key_material[0]) {
            char msg[256];
            snprintf(msg, sizeof msg, "Revealed Wi-Fi password for %s.", act->name);
            push_event(svc, NETWORK_EVENT_OK, msg);
        } else {
            push_event(svc, NETWORK_EVENT_WARN,
                       "No plaintext password returned (network may be Open or protected by policy/Admin).");
        }
    } else if (r == ERROR_ACCESS_DENIED) {
        push_event(svc, NETWORK_EVENT_WARN,
                   "Administrator privileges are required to reveal this Wi-Fi password.");
    } else {
        char ebuf[128], msg[256];
        format_win32_error(r, ebuf, sizeof ebuf);
        snprintf(msg, sizeof msg, "Could not reveal password for %s: %s", act->name, ebuf);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    api.close_handle(hclient, NULL);
    wlan_api_unload(&api);
}

static void exec_wifi_forget(network_service *svc, const network_action *act) {
    wlan_api api;
    if (!wlan_api_load(&api)) {
        push_event(svc, NETWORK_EVENT_ERROR, "wlanapi.dll is unavailable.");
        return;
    }

    GUID guid;
    wchar_t wprof[256];
    if (!str_to_guid(act->extra, &guid) || !utf8_to_wide_buf(act->name, wprof, 256)) {
        wlan_api_unload(&api);
        return;
    }

    DWORD neg = 0;
    HANDLE hclient = NULL;
    DWORD r = api.open_handle(2, NULL, &neg, &hclient);
    bool ok = false;
    if (r == ERROR_SUCCESS) {
        r = api.delete_profile(hclient, &guid, wprof, NULL);
        ok = (r == ERROR_SUCCESS);
        api.close_handle(hclient, NULL);
    }
    wlan_api_unload(&api);

    char msg[256];
    if (ok) {
        snprintf(msg, sizeof msg, "Forgot saved Wi-Fi network \"%s\".", act->name);
        push_event(svc, NETWORK_EVENT_OK, msg);
    } else {
        char ebuf[128];
        format_win32_error(r, ebuf, sizeof ebuf);
        snprintf(msg, sizeof msg, "Could not forget \"%s\": %s", act->name, ebuf);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    winkit_history_record("Network", "network", "Forget Wi-Fi Profile",
                          act->name, "Reconnect to the Wi-Fi network in Windows Settings", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_wifi_req = true;
    LeaveCriticalSection(&svc->mu);
}

static bool add_single_fw_rule_com(INetFwRules *rules, const char *rule_name,
                                   const char *app_path, network_fw_action action,
                                   network_fw_direction dir, HRESULT *hr_out) {
    if (hr_out) *hr_out = E_FAIL;
    INetFwRule *rule = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_netfw_rule, NULL, CLSCTX_INPROC_SERVER,
                                  &k_iid_netfw_rule, (void **)&rule);
    if (FAILED(hr) || !rule) {
        if (hr_out) *hr_out = hr;
        return false;
    }

    wchar_t *wname = utf8_to_wide_alloc(rule_name);
    wchar_t *wapp  = utf8_to_wide_alloc(app_path);
    BSTR bname = wname ? SysAllocString(wname) : NULL;
    BSTR bapp  = wapp ? SysAllocString(wapp) : NULL;
    BSTR bdesc = SysAllocString(L"Created by WinKit Network & Firewall Manager");
    BSTR bgrp  = SysAllocString(L"WinKit");
    free(wname);
    free(wapp);

    bool ok = false;
    if (bname && bapp) {
        INetFwRule_put_Name(rule, bname);
        if (bdesc) INetFwRule_put_Description(rule, bdesc);
        if (bgrp)  INetFwRule_put_Grouping(rule, bgrp);
        INetFwRule_put_ApplicationName(rule, bapp);
        INetFwRule_put_Protocol(rule, NET_FW_IP_PROTOCOL_ANY);
        INetFwRule_put_Direction(rule, dir == NETWORK_FW_DIR_OUT ? NET_FW_RULE_DIR_OUT : NET_FW_RULE_DIR_IN);
        INetFwRule_put_Action(rule, action == NETWORK_FW_ACTION_BLOCK ? NET_FW_ACTION_BLOCK : NET_FW_ACTION_ALLOW);
        INetFwRule_put_Profiles(rule, NET_FW_PROFILE2_ALL);
        INetFwRule_put_Enabled(rule, VARIANT_TRUE);

        hr = INetFwRules_Add(rules, rule);
        if (hr_out) *hr_out = hr;
        ok = SUCCEEDED(hr);
    }

    if (bname) SysFreeString(bname);
    if (bapp)  SysFreeString(bapp);
    if (bdesc) SysFreeString(bdesc);
    if (bgrp)  SysFreeString(bgrp);
    INetFwRule_Release(rule);
    return ok;
}

static void exec_fw_add_rule(network_service *svc, const network_action *act) {
    if (!svc->is_admin) {
        push_event(svc, NETWORK_EVENT_WARN,
                   "Administrator privileges are required to add Windows Firewall rules.");
        winkit_history_record("Network", "network", "Add Firewall Rule",
                              act->path, "Restart WinKit as Administrator", false);
        return;
    }

    INetFwPolicy2 *policy = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_netfw_policy2, NULL, CLSCTX_INPROC_SERVER,
                                  &k_iid_netfw_policy2, (void **)&policy);
    if (FAILED(hr) || !policy) {
        push_event(svc, NETWORK_EVENT_ERROR, "Could not connect to Windows Firewall COM policy.");
        return;
    }

    INetFwRules *rules = NULL;
    hr = INetFwPolicy2_get_Rules(policy, &rules);
    bool ok = false;
    char detail[256] = { 0 };

    if (SUCCEEDED(hr) && rules) {
        network_fw_direction dirs[2];
        int dir_count = 0;
        if (act->fw_dir_mode == NETWORK_FW_DIR_MODE_OUT) {
            dirs[dir_count++] = NETWORK_FW_DIR_OUT;
        } else if (act->fw_dir_mode == NETWORK_FW_DIR_MODE_IN) {
            dirs[dir_count++] = NETWORK_FW_DIR_IN;
        } else {
            dirs[dir_count++] = NETWORK_FW_DIR_OUT;
            dirs[dir_count++] = NETWORK_FW_DIR_IN;
        }

        int added = 0;
        for (int i = 0; i < dir_count; ++i) {
            char rname[256];
            if (act->name[0]) {
                if (network_fw_is_winkit_rule_name(act->name)) {
                    if (dir_count > 1)
                        snprintf(rname, sizeof rname, "%s (%s)", act->name, network_fw_direction_label(dirs[i]));
                    else
                        snprintf(rname, sizeof rname, "%s", act->name);
                } else {
                    if (dir_count > 1)
                        snprintf(rname, sizeof rname, "[WinKit] %s (%s)", act->name, network_fw_direction_label(dirs[i]));
                    else
                        snprintf(rname, sizeof rname, "[WinKit] %s", act->name);
                }
            } else {
                network_fw_make_rule_name(act->path, act->fw_action, dirs[i], rname, sizeof rname);
            }
            if (add_single_fw_rule_com(rules, rname, act->path, act->fw_action, dirs[i], &hr)) {
                ++added;
            }
        }
        ok = (added == dir_count && dir_count > 0);
        snprintf(detail, sizeof detail, "%s %s (%s)",
                 network_fw_action_label(act->fw_action),
                 act->path,
                 act->fw_dir_mode == NETWORK_FW_DIR_MODE_BOTH ? "Inbound + Outbound"
                 : act->fw_dir_mode == NETWORK_FW_DIR_MODE_OUT ? "Outbound" : "Inbound");
        INetFwRules_Release(rules);
    }
    INetFwPolicy2_Release(policy);

    char msg[256];
    if (ok) {
        snprintf(msg, sizeof msg, "Added Windows Firewall rule: %s.", detail);
        push_event(svc, NETWORK_EVENT_OK, msg);
    } else {
        snprintf(msg, sizeof msg, "Could not add firewall rule (HRESULT 0x%08lX).", (unsigned long)hr);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    winkit_history_record("Network", "network", "Add Firewall Rule",
                          detail, "Delete [WinKit] rule in Network > App Firewall", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_fw_req = true;
    LeaveCriticalSection(&svc->mu);
}

static long map_fw_profiles_com(uint32_t mask) {
    uint32_t m = mask & NETWORK_FW_PROFILE_ALL;
    if (m == 0 || m == NETWORK_FW_PROFILE_ALL) {
        return NET_FW_PROFILE2_ALL;
    }
    long out = 0;
    if (m & NETWORK_FW_PROFILE_DOMAIN)  out |= NET_FW_PROFILE2_DOMAIN;
    if (m & NETWORK_FW_PROFILE_PRIVATE) out |= NET_FW_PROFILE2_PRIVATE;
    if (m & NETWORK_FW_PROFILE_PUBLIC)  out |= NET_FW_PROFILE2_PUBLIC;
    return out ? out : NET_FW_PROFILE2_ALL;
}

static void remove_conflicting_winkit_port_rules(INetFwRules *rules, int proto,
                                                 network_fw_direction dir,
                                                 const char *norm_ports,
                                                 const char *target_name) {
    char to_remove[16][256];
    size_t rem_count = 0;

    IUnknown *punk = NULL;
    if (SUCCEEDED(INetFwRules_get__NewEnum(rules, &punk)) && punk) {
        IEnumVARIANT *penum = NULL;
        if (SUCCEEDED(IUnknown_QueryInterface(punk, &k_iid_enum_variant, (void **)&penum)) && penum) {
            VARIANT var;
            VariantInit(&var);
            ULONG fetched = 0;
            while (rem_count < 16 &&
                   IEnumVARIANT_Next(penum, 1, &var, &fetched) == S_OK && fetched == 1) {
                if (var.vt == VT_DISPATCH && var.pdispVal) {
                    INetFwRule *rule = NULL;
                    if (SUCCEEDED(IDispatch_QueryInterface(var.pdispVal, &k_iid_netfw_rule, (void **)&rule)) && rule) {
                        char rname[256] = { 0 };
                        char rapp[512] = { 0 };
                        char rports[128] = { 0 };
                        BSTR bn = NULL, ba = NULL, bp = NULL;
                        if (SUCCEEDED(INetFwRule_get_Name(rule, &bn)) && bn) {
                            wide_to_utf8(bn, rname, sizeof rname);
                            SysFreeString(bn);
                        }
                        if (network_fw_is_winkit_rule_name(rname)) {
                            if (SUCCEEDED(INetFwRule_get_ApplicationName(rule, &ba)) && ba) {
                                wide_to_utf8(ba, rapp, sizeof rapp);
                                SysFreeString(ba);
                            }
                            if (SUCCEEDED(INetFwRule_get_LocalPorts(rule, &bp)) && bp) {
                                wide_to_utf8(bp, rports, sizeof rports);
                                SysFreeString(bp);
                            }
                            long rproto = NET_FW_IP_PROTOCOL_ANY;
                            INetFwRule_get_Protocol(rule, &rproto);
                            NET_FW_RULE_DIRECTION rdir_com = NET_FW_RULE_DIR_IN;
                            INetFwRule_get_Direction(rule, &rdir_com);
                            network_fw_direction rdir = (rdir_com == NET_FW_RULE_DIR_OUT)
                                ? NETWORK_FW_DIR_OUT : NETWORK_FW_DIR_IN;

                            bool match = (target_name && target_name[0] && winkit_str_eq_ci(rname, target_name));
                            if (!match && !rapp[0] && (int)rproto == proto && rdir == dir) {
                                char rports_norm[128] = { 0 };
                                if (network_validate_port_spec(rports, rports_norm, sizeof rports_norm) &&
                                    strcmp(rports_norm, norm_ports) == 0) {
                                    match = true;
                                }
                            }
                            if (match) {
                                bool dup = false;
                                for (size_t k = 0; k < rem_count; ++k) {
                                    if (winkit_str_eq_ci(to_remove[k], rname)) { dup = true; break; }
                                }
                                if (!dup) {
                                    snprintf(to_remove[rem_count], sizeof to_remove[rem_count], "%s", rname);
                                    ++rem_count;
                                }
                            }
                        }
                        INetFwRule_Release(rule);
                    }
                }
                VariantClear(&var);
            }
            IEnumVARIANT_Release(penum);
        }
        IUnknown_Release(punk);
    }

    for (size_t k = 0; k < rem_count; ++k) {
        wchar_t *wname = utf8_to_wide_alloc(to_remove[k]);
        BSTR bname = wname ? SysAllocString(wname) : NULL;
        free(wname);
        if (bname) {
            INetFwRules_Remove(rules, bname);
            SysFreeString(bname);
        }
    }
}

static bool add_single_port_rule_com(INetFwRules *rules, const char *rule_name,
                                     const char *ports, int protocol,
                                     network_fw_action action, network_fw_direction dir,
                                     uint32_t profiles_mask, HRESULT *hr_out) {
    if (hr_out) *hr_out = E_FAIL;
    INetFwRule *rule = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_netfw_rule, NULL, CLSCTX_INPROC_SERVER,
                                  &k_iid_netfw_rule, (void **)&rule);
    if (FAILED(hr) || !rule) {
        if (hr_out) *hr_out = hr;
        return false;
    }

    wchar_t *wname  = utf8_to_wide_alloc(rule_name);
    wchar_t *wports = utf8_to_wide_alloc(ports);
    BSTR bname  = wname ? SysAllocString(wname) : NULL;
    BSTR bports = wports ? SysAllocString(wports) : NULL;
    BSTR bdesc  = SysAllocString(L"Port rule created by WinKit Network & Firewall Manager");
    BSTR bgrp   = SysAllocString(L"WinKit");
    free(wname);
    free(wports);

    bool ok = false;
    if (bname && bports) {
        INetFwRule_put_Name(rule, bname);
        if (bdesc) INetFwRule_put_Description(rule, bdesc);
        if (bgrp)  INetFwRule_put_Grouping(rule, bgrp);

        /* Windows Firewall COM requires Protocol (TCP=6 / UDP=17) to be set
         * BEFORE LocalPorts, otherwise put_LocalPorts returns E_INVALIDARG. */
        hr = INetFwRule_put_Protocol(rule, (long)protocol);
        if (SUCCEEDED(hr)) {
            hr = INetFwRule_put_LocalPorts(rule, bports);
        }
        if (SUCCEEDED(hr)) {
            INetFwRule_put_Direction(rule, dir == NETWORK_FW_DIR_OUT ? NET_FW_RULE_DIR_OUT : NET_FW_RULE_DIR_IN);
            INetFwRule_put_Action(rule, action == NETWORK_FW_ACTION_BLOCK ? NET_FW_ACTION_BLOCK : NET_FW_ACTION_ALLOW);
            INetFwRule_put_Profiles(rule, map_fw_profiles_com(profiles_mask));
            INetFwRule_put_Enabled(rule, VARIANT_TRUE);
            hr = INetFwRules_Add(rules, rule);
            ok = SUCCEEDED(hr);
        }
        if (hr_out) *hr_out = hr;
    }

    if (bname)  SysFreeString(bname);
    if (bports) SysFreeString(bports);
    if (bdesc)  SysFreeString(bdesc);
    if (bgrp)   SysFreeString(bgrp);
    INetFwRule_Release(rule);
    return ok;
}

static void exec_fw_add_port_rule(network_service *svc, const network_action *act) {
    const char *verb = (act->fw_action == NETWORK_FW_ACTION_BLOCK) ? "Block Port" : "Allow Port";
    if (!svc->is_admin) {
        push_event(svc, NETWORK_EVENT_WARN,
                   "Administrator privileges are required to allow or block ports in Windows Firewall.");
        winkit_history_record("Network", "ports", verb,
                              act->ports, "Restart WinKit as Administrator", false);
        return;
    }

    char norm_ports[128] = { 0 };
    if (!network_validate_port_spec(act->ports, norm_ports, sizeof norm_ports)) {
        push_event(svc, NETWORK_EVENT_ERROR,
                   "Invalid port specification. Use a port (8080), range (8000-8010), or list (80,443).");
        return;
    }

    INetFwPolicy2 *policy = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_netfw_policy2, NULL, CLSCTX_INPROC_SERVER,
                                  &k_iid_netfw_policy2, (void **)&policy);
    if (FAILED(hr) || !policy) {
        push_event(svc, NETWORK_EVENT_ERROR, "Could not connect to Windows Firewall COM policy.");
        return;
    }

    INetFwRules *rules = NULL;
    hr = INetFwPolicy2_get_Rules(policy, &rules);
    bool ok = false;
    char detail[256] = { 0 };

    if (SUCCEEDED(hr) && rules) {
        int protos[2];
        int proto_count = 0;
        if (act->port_proto_mode == NETWORK_PORT_PROTO_TCP) {
            protos[proto_count++] = NET_FW_IP_PROTOCOL_TCP;
        } else if (act->port_proto_mode == NETWORK_PORT_PROTO_UDP) {
            protos[proto_count++] = NET_FW_IP_PROTOCOL_UDP;
        } else {
            protos[proto_count++] = NET_FW_IP_PROTOCOL_TCP;
            protos[proto_count++] = NET_FW_IP_PROTOCOL_UDP;
        }

        network_fw_direction dirs[2];
        int dir_count = 0;
        if (act->fw_dir_mode == NETWORK_FW_DIR_MODE_OUT) {
            dirs[dir_count++] = NETWORK_FW_DIR_OUT;
        } else if (act->fw_dir_mode == NETWORK_FW_DIR_MODE_IN) {
            dirs[dir_count++] = NETWORK_FW_DIR_IN;
        } else {
            dirs[dir_count++] = NETWORK_FW_DIR_IN;
            dirs[dir_count++] = NETWORK_FW_DIR_OUT;
        }

        int total = proto_count * dir_count;
        int added = 0;
        for (int p = 0; p < proto_count; ++p) {
            for (int d = 0; d < dir_count; ++d) {
                char rname[256];
                if (act->name[0]) {
                    const char *prefix = network_fw_is_winkit_rule_name(act->name) ? "" : "[WinKit] ";
                    if (total > 1) {
                        snprintf(rname, sizeof rname, "%s%s (%s %s)",
                                 prefix, act->name,
                                 network_fw_protocol_label(protos[p]),
                                 network_fw_direction_label(dirs[d]));
                    } else {
                        snprintf(rname, sizeof rname, "%s%s", prefix, act->name);
                    }
                } else {
                    network_fw_make_port_rule_name(norm_ports, protos[p],
                                                   act->fw_action, dirs[d],
                                                   rname, sizeof rname);
                }
                remove_conflicting_winkit_port_rules(rules, protos[p], dirs[d], norm_ports, rname);
                if (add_single_port_rule_com(rules, rname, norm_ports, protos[p],
                                             act->fw_action, dirs[d], act->fw_profiles, &hr)) {
                    ++added;
                }
            }
        }
        ok = (added == total && total > 0);
        const char *p_lbl = (act->port_proto_mode == NETWORK_PORT_PROTO_TCP) ? "TCP"
                          : (act->port_proto_mode == NETWORK_PORT_PROTO_UDP) ? "UDP" : "TCP+UDP";
        const char *d_lbl = (act->fw_dir_mode == NETWORK_FW_DIR_MODE_IN) ? "Inbound"
                          : (act->fw_dir_mode == NETWORK_FW_DIR_MODE_OUT) ? "Outbound" : "In+Out";
        snprintf(detail, sizeof detail, "Port %s (%s %s)", norm_ports, p_lbl, d_lbl);
        INetFwRules_Release(rules);
    }
    INetFwPolicy2_Release(policy);

    char msg[256];
    if (ok) {
        snprintf(msg, sizeof msg, "%s %s in Windows Firewall.",
                 act->fw_action == NETWORK_FW_ACTION_BLOCK ? "Blocked" : "Allowed",
                 detail);
        push_event(svc, NETWORK_EVENT_OK, msg);
    } else {
        snprintf(msg, sizeof msg, "Could not update firewall rule for %s (HRESULT 0x%08lX).",
                 norm_ports, (unsigned long)hr);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    winkit_history_record("Network", "ports", verb,
                          detail, "Manage or delete [WinKit] port rule in Network > Ports", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_fw_req = true;
    svc->scan_conns_req = true;
    LeaveCriticalSection(&svc->mu);
}

static bool fw_rule_matches_action_target(INetFwRule *rule, const network_action *act) {
    char rname[256] = { 0 };
    char rapp[512] = { 0 };
    BSTR bn = NULL, ba = NULL;
    if (SUCCEEDED(INetFwRule_get_Name(rule, &bn)) && bn) {
        wide_to_utf8(bn, rname, sizeof rname);
        SysFreeString(bn);
    }
    if (SUCCEEDED(INetFwRule_get_ApplicationName(rule, &ba)) && ba) {
        wide_to_utf8(ba, rapp, sizeof rapp);
        SysFreeString(ba);
    }
    NET_FW_RULE_DIRECTION dir = NET_FW_RULE_DIR_IN;
    INetFwRule_get_Direction(rule, &dir);
    network_fw_direction rdir = (dir == NET_FW_RULE_DIR_OUT)
        ? NETWORK_FW_DIR_OUT : NETWORK_FW_DIR_IN;

    if (!winkit_str_eq_ci(rname, act->name) ||
        rdir != act->fw_dir ||
        !winkit_str_eq_ci(rapp, act->path)) {
        return false;
    }
    if (act->fw_protocol != 0) {
        long rproto = NET_FW_IP_PROTOCOL_ANY;
        INetFwRule_get_Protocol(rule, &rproto);
        if ((int)rproto != act->fw_protocol) return false;
    }
    if (act->ports[0]) {
        char rports[128] = { 0 };
        BSTR bp = NULL;
        if (SUCCEEDED(INetFwRule_get_LocalPorts(rule, &bp)) && bp) {
            wide_to_utf8(bp, rports, sizeof rports);
            SysFreeString(bp);
        }
        if (!winkit_str_eq_ci(rports, act->ports)) return false;
    }
    return true;
}

static void exec_fw_set_rule_action(network_service *svc, const network_action *act) {
    if (!svc->is_admin) {
        push_event(svc, NETWORK_EVENT_WARN,
                   "Administrator privileges are required to modify firewall rules.");
        return;
    }

    INetFwPolicy2 *policy = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_netfw_policy2, NULL, CLSCTX_INPROC_SERVER,
                                  &k_iid_netfw_policy2, (void **)&policy);
    if (FAILED(hr) || !policy) {
        push_event(svc, NETWORK_EVENT_ERROR, "Could not connect to Windows Firewall COM policy.");
        return;
    }

    bool ok = false;
    INetFwRules *rules = NULL;
    if (SUCCEEDED(INetFwPolicy2_get_Rules(policy, &rules)) && rules) {
        IUnknown *punk = NULL;
        if (SUCCEEDED(INetFwRules_get__NewEnum(rules, &punk)) && punk) {
            IEnumVARIANT *penum = NULL;
            if (SUCCEEDED(IUnknown_QueryInterface(punk, &k_iid_enum_variant, (void **)&penum)) && penum) {
                VARIANT var;
                VariantInit(&var);
                ULONG fetched = 0;
                while (IEnumVARIANT_Next(penum, 1, &var, &fetched) == S_OK && fetched == 1) {
                    if (var.vt == VT_DISPATCH && var.pdispVal) {
                        INetFwRule *rule = NULL;
                        if (SUCCEEDED(IDispatch_QueryInterface(var.pdispVal, &k_iid_netfw_rule, (void **)&rule)) && rule) {
                            if (fw_rule_matches_action_target(rule, act)) {
                                NET_FW_ACTION target_act = (act->fw_action == NETWORK_FW_ACTION_BLOCK)
                                    ? NET_FW_ACTION_BLOCK : NET_FW_ACTION_ALLOW;
                                hr = INetFwRule_put_Action(rule, target_act);
                                if (SUCCEEDED(hr)) {
                                    INetFwRule_put_Enabled(rule, VARIANT_TRUE);
                                    char new_name[256] = { 0 };
                                    if (act->fw_action == NETWORK_FW_ACTION_BLOCK) {
                                        if (winkit_str_starts_with_ci(act->name, "[WinKit] Allow Port ")) {
                                            snprintf(new_name, sizeof new_name, "[WinKit] Block Port %s",
                                                     act->name + 20);
                                        } else if (winkit_str_starts_with_ci(act->name, "[WinKit] Open Port ")) {
                                            snprintf(new_name, sizeof new_name, "[WinKit] Block Port %s",
                                                     act->name + 19);
                                        }
                                    } else if (act->fw_action == NETWORK_FW_ACTION_ALLOW &&
                                               winkit_str_starts_with_ci(act->name, "[WinKit] Block Port ")) {
                                        snprintf(new_name, sizeof new_name, "[WinKit] Allow Port %s",
                                                 act->name + 20);
                                    }
                                    if (new_name[0]) {
                                        wchar_t *wn = utf8_to_wide_alloc(new_name);
                                        BSTR bn = wn ? SysAllocString(wn) : NULL;
                                        free(wn);
                                        if (bn) {
                                            INetFwRule_put_Name(rule, bn);
                                            SysFreeString(bn);
                                        }
                                    }
                                    ok = true;
                                }
                                INetFwRule_Release(rule);
                                VariantClear(&var);
                                break;
                            }
                            INetFwRule_Release(rule);
                        }
                    }
                    VariantClear(&var);
                }
                IEnumVARIANT_Release(penum);
            }
            IUnknown_Release(punk);
        }
        INetFwRules_Release(rules);
    }
    INetFwPolicy2_Release(policy);

    const char *disp = act->extra[0] ? act->extra : act->name;
    char msg[256];
    if (ok) {
        snprintf(msg, sizeof msg, "Switched firewall rule \"%s\" to %s.",
                 disp, act->fw_action == NETWORK_FW_ACTION_BLOCK ? "Block" : "Allow");
        push_event(svc, NETWORK_EVENT_OK, msg);
    } else {
        snprintf(msg, sizeof msg, "Could not update firewall rule \"%s\".", disp);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    winkit_history_record("Network", "ports",
                          act->fw_action == NETWORK_FW_ACTION_BLOCK ? "Block Port Rule" : "Allow Port Rule",
                          disp, "Switch back in Network > Ports", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_fw_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_fw_toggle_rule(network_service *svc, const network_action *act) {
    if (!svc->is_admin) {
        push_event(svc, NETWORK_EVENT_WARN,
                   "Administrator privileges are required to toggle firewall rules.");
        return;
    }

    INetFwPolicy2 *policy = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_netfw_policy2, NULL, CLSCTX_INPROC_SERVER,
                                  &k_iid_netfw_policy2, (void **)&policy);
    if (FAILED(hr) || !policy) {
        push_event(svc, NETWORK_EVENT_ERROR, "Could not connect to Windows Firewall COM policy.");
        return;
    }

    bool ok = false;
    INetFwRules *rules = NULL;
    if (SUCCEEDED(INetFwPolicy2_get_Rules(policy, &rules)) && rules) {
        IUnknown *punk = NULL;
        if (SUCCEEDED(INetFwRules_get__NewEnum(rules, &punk)) && punk) {
            IEnumVARIANT *penum = NULL;
            if (SUCCEEDED(IUnknown_QueryInterface(punk, &k_iid_enum_variant, (void **)&penum)) && penum) {
                VARIANT var;
                VariantInit(&var);
                ULONG fetched = 0;
                while (IEnumVARIANT_Next(penum, 1, &var, &fetched) == S_OK && fetched == 1) {
                    if (var.vt == VT_DISPATCH && var.pdispVal) {
                        INetFwRule *rule = NULL;
                        if (SUCCEEDED(IDispatch_QueryInterface(var.pdispVal, &k_iid_netfw_rule, (void **)&rule)) && rule) {
                            if (fw_rule_matches_action_target(rule, act)) {
                                hr = INetFwRule_put_Enabled(rule, act->flag ? VARIANT_TRUE : VARIANT_FALSE);
                                if (SUCCEEDED(hr)) ok = true;
                                INetFwRule_Release(rule);
                                VariantClear(&var);
                                break;
                            }
                            INetFwRule_Release(rule);
                        }
                    }
                    VariantClear(&var);
                }
                IEnumVARIANT_Release(penum);
            }
            IUnknown_Release(punk);
        }
        INetFwRules_Release(rules);
    }
    INetFwPolicy2_Release(policy);

    char msg[256];
    if (ok) {
        snprintf(msg, sizeof msg, "%s firewall rule \"%s\".",
                 act->flag ? "Enabled" : "Disabled", act->extra[0] ? act->extra : act->name);
        push_event(svc, NETWORK_EVENT_OK, msg);
    } else {
        snprintf(msg, sizeof msg, "Could not update firewall rule \"%s\".",
                 act->extra[0] ? act->extra : act->name);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    winkit_history_record("Network", "network",
                          act->flag ? "Enable Firewall Rule" : "Disable Firewall Rule",
                          act->extra[0] ? act->extra : act->name,
                          "Toggle back in Network > App Firewall", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_fw_req = true;
    LeaveCriticalSection(&svc->mu);
}

static void exec_fw_delete_rule(network_service *svc, const network_action *act) {
    if (!svc->is_admin) {
        push_event(svc, NETWORK_EVENT_WARN,
                   "Administrator privileges are required to delete firewall rules.");
        return;
    }

    INetFwPolicy2 *policy = NULL;
    HRESULT hr = CoCreateInstance(&k_clsid_netfw_policy2, NULL, CLSCTX_INPROC_SERVER,
                                  &k_iid_netfw_policy2, (void **)&policy);
    if (FAILED(hr) || !policy) {
        push_event(svc, NETWORK_EVENT_ERROR, "Could not connect to Windows Firewall COM policy.");
        return;
    }

    bool ok = false;
    INetFwRules *rules = NULL;
    if (SUCCEEDED(INetFwPolicy2_get_Rules(policy, &rules)) && rules) {
        wchar_t *wname = utf8_to_wide_alloc(act->name);
        BSTR bname = wname ? SysAllocString(wname) : NULL;
        free(wname);
        if (bname) {
            hr = INetFwRules_Remove(rules, bname);
            ok = SUCCEEDED(hr);
            SysFreeString(bname);
        }
        INetFwRules_Release(rules);
    }
    INetFwPolicy2_Release(policy);

    char msg[256];
    if (ok) {
        snprintf(msg, sizeof msg, "Deleted firewall rule \"%s\".", act->name);
        push_event(svc, NETWORK_EVENT_OK, msg);
    } else {
        snprintf(msg, sizeof msg, "Could not delete firewall rule \"%s\" (HRESULT 0x%08lX).",
                 act->name, (unsigned long)hr);
        push_event(svc, NETWORK_EVENT_ERROR, msg);
    }

    winkit_history_record("Network", "network", "Delete Firewall Rule",
                          act->name, "", ok);

    EnterCriticalSection(&svc->mu);
    svc->scan_fw_req = true;
    LeaveCriticalSection(&svc->mu);
}

/* ---------------- Worker Thread ---------------- */

static DWORD WINAPI network_worker_main(LPVOID param) {
    network_service *svc = (network_service *)param;
    HRESULT com_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);

    for (;;) {
        EnterCriticalSection(&svc->mu);
        bool stop = svc->shutdown;
        bool do_act = (!stop && svc->action_count > 0);
        network_action act;
        memset(&act, 0, sizeof act);
        if (do_act) {
            act = svc->actions[svc->action_head];
            memset(&svc->actions[svc->action_head], 0, sizeof svc->actions[svc->action_head]);
            svc->action_head = (svc->action_head + 1) % NETWORK_ACTION_CAP;
            svc->action_count--;
            svc->action_busy = true;
            snprintf(svc->active_action_label, sizeof svc->active_action_label, "%s", act.label);
        }

        bool do_adapters = false, do_bench = false, do_hosts = false;
        bool do_conns = false, do_wifi = false, do_fw = false;

        if (!stop && !do_act) {
            if (svc->scan_adapters_req) {
                svc->scan_adapters_req = false;
                svc->adapters_busy = true;
                do_adapters = true;
            } else if (svc->scan_hosts_req) {
                svc->scan_hosts_req = false;
                svc->hosts_busy = true;
                do_hosts = true;
            } else if (svc->scan_conns_req) {
                svc->scan_conns_req = false;
                svc->conns_busy = true;
                do_conns = true;
            } else if (svc->scan_wifi_req) {
                svc->scan_wifi_req = false;
                svc->wifi_busy = true;
                do_wifi = true;
            } else if (svc->scan_fw_req) {
                svc->scan_fw_req = false;
                svc->fw_busy = true;
                do_fw = true;
            } else if (svc->bench_dns_req) {
                svc->bench_dns_req = false;
                svc->bench_busy = true;
                do_bench = true;
            }
        }
        LeaveCriticalSection(&svc->mu);

        if (stop) break;

        if (do_act) {
            switch (act.kind) {
            case ACT_APPLY_DNS:      exec_apply_dns(svc, &act); break;
            case ACT_FLUSH_DNS:      exec_flush_dns(svc); break;
            case ACT_SAVE_HOSTS:     exec_save_hosts(svc, &act); break;
            case ACT_RESTORE_HOSTS:  exec_restore_hosts(svc); break;
            case ACT_KILL_PROCESS:   exec_kill_process(svc, &act); break;
            case ACT_WIFI_REVEAL:    exec_wifi_reveal(svc, &act); break;
            case ACT_WIFI_FORGET:    exec_wifi_forget(svc, &act); break;
            case ACT_FW_ADD_RULE:      exec_fw_add_rule(svc, &act); break;
            case ACT_FW_ADD_PORT_RULE: exec_fw_add_port_rule(svc, &act); break;
            case ACT_FW_TOGGLE_RULE:   exec_fw_toggle_rule(svc, &act); break;
            case ACT_FW_SET_ACTION:    exec_fw_set_rule_action(svc, &act); break;
            case ACT_FW_DELETE_RULE:   exec_fw_delete_rule(svc, &act); break;
            default: break;
            }
            free(act.heap_text);
            EnterCriticalSection(&svc->mu);
            svc->action_busy = false;
            svc->active_action_label[0] = '\0';
            LeaveCriticalSection(&svc->mu);
            continue;
        }

        if (do_adapters) {
            network_adapter_list tmp;
            network_adapter_list_init(&tmp);
            char err[256] = { 0 };
            bool ok = scan_adapters_impl(&tmp, err, sizeof err);
            EnterCriticalSection(&svc->mu);
            if (ok) {
                network_adapter_list_free(&svc->adapters);
                svc->adapters = tmp;
                svc->adapters_error[0] = '\0';
            } else {
                network_adapter_list_free(&tmp);
                snprintf(svc->adapters_error, sizeof svc->adapters_error, "%s", err);
            }
            svc->adapters_busy = false;
            svc->adapters_loaded = true;
            svc->adapters_gen++;
            LeaveCriticalSection(&svc->mu);
            continue;
        }

        if (do_hosts) {
            network_hosts_doc tmp;
            network_hosts_doc_init(&tmp);
            bool bak = false;
            char err[256] = { 0 };
            bool ok = scan_hosts_impl(svc, &tmp, &bak, err, sizeof err);
            EnterCriticalSection(&svc->mu);
            svc->hosts_backup_exists = bak;
            if (ok) {
                network_hosts_doc_free(&svc->hosts);
                svc->hosts = tmp;
                svc->hosts_error[0] = '\0';
            } else {
                network_hosts_doc_free(&tmp);
                snprintf(svc->hosts_error, sizeof svc->hosts_error, "%s", err);
            }
            svc->hosts_busy = false;
            svc->hosts_loaded = true;
            svc->hosts_gen++;
            LeaveCriticalSection(&svc->mu);
            continue;
        }

        if (do_conns) {
            network_conn_list tmp;
            network_conn_list_init(&tmp);
            char err[256] = { 0 };
            bool ok = scan_connections_impl(&tmp, err, sizeof err);
            EnterCriticalSection(&svc->mu);
            if (ok) {
                network_conn_list_free(&svc->conns);
                svc->conns = tmp;
                svc->conns_error[0] = '\0';
            } else {
                network_conn_list_free(&tmp);
                snprintf(svc->conns_error, sizeof svc->conns_error, "%s", err);
            }
            svc->conns_busy = false;
            svc->conns_loaded = true;
            svc->conns_gen++;
            LeaveCriticalSection(&svc->mu);
            continue;
        }

        if (do_wifi) {
            network_wifi_list tmp;
            network_wifi_list_init(&tmp);
            bool avail = false;
            size_t if_cnt = 0;
            char info[256] = { 0 };
            char err[256] = { 0 };
            bool ok = scan_wifi_impl(&tmp, &avail, &if_cnt, info, sizeof info, err, sizeof err);
            EnterCriticalSection(&svc->mu);
            svc->wifi_available = avail;
            svc->wifi_interface_count = if_cnt;
            snprintf(svc->wifi_info, sizeof svc->wifi_info, "%s", info);
            if (ok) {
                network_wifi_list_free(&svc->wifi);
                svc->wifi = tmp;
                svc->wifi_error[0] = '\0';
            } else {
                network_wifi_list_free(&tmp);
                snprintf(svc->wifi_error, sizeof svc->wifi_error, "%s", err);
            }
            svc->wifi_busy = false;
            svc->wifi_loaded = true;
            svc->wifi_gen++;
            LeaveCriticalSection(&svc->mu);
            continue;
        }

        if (do_fw) {
            network_fw_status st;
            network_fw_rule_list tmp;
            network_fw_rule_list_init(&tmp);
            char err[256] = { 0 };
            bool ok = scan_firewall_impl(&st, &tmp, err, sizeof err);
            EnterCriticalSection(&svc->mu);
            svc->fw_status = st;
            if (ok) {
                network_fw_rule_list_free(&svc->fw_rules);
                svc->fw_rules = tmp;
                svc->fw_error[0] = '\0';
            } else {
                network_fw_rule_list_free(&tmp);
                snprintf(svc->fw_error, sizeof svc->fw_error, "%s", err);
            }
            svc->fw_busy = false;
            svc->fw_loaded = true;
            svc->fw_gen++;
            LeaveCriticalSection(&svc->mu);
            continue;
        }

        if (do_bench) {
            network_dns_bench_result res;
            char err[256] = { 0 };
            bool ok = benchmark_dns_impl(svc, &res, err, sizeof err);
            EnterCriticalSection(&svc->mu);
            if (ok) {
                svc->bench = res;
                svc->bench_error[0] = '\0';
                if (res.fastest_index >= 0 && (size_t)res.fastest_index < res.count) {
                    const network_dns_preset *p = network_dns_find_preset(res.entries[res.fastest_index].preset_id);
                    char msg[160];
                    snprintf(msg, sizeof msg, "DNS benchmark complete — fastest: %s (%.1f ms).",
                             p ? p->name : res.entries[res.fastest_index].ip,
                             res.entries[res.fastest_index].latency_ms);
                    push_event_locked(svc, NETWORK_EVENT_OK, msg);
                } else {
                    push_event_locked(svc, NETWORK_EVENT_WARN,
                                      "DNS benchmark finished, but no providers responded (check internet connection).");
                }
            } else {
                snprintf(svc->bench_error, sizeof svc->bench_error, "%s", err);
                push_event_locked(svc, NETWORK_EVENT_ERROR, err);
            }
            svc->bench_busy = false;
            svc->bench_gen++;
            LeaveCriticalSection(&svc->mu);
            continue;
        }

        WaitForSingleObject(svc->ev_work, 250);
    }

    if (SUCCEEDED(com_hr)) {
        CoUninitialize();
    }
    return 0;
}

/* ---------------- Public Service API ---------------- */

network_service *network_service_create(const char *settings_dir) {
    network_service *svc = calloc(1, sizeof *svc);
    if (!svc) return NULL;

    InitializeCriticalSection(&svc->mu);
    svc->is_admin = app_is_process_elevated();

    WSADATA wsa;
    svc->wsa_ready = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    wchar_t wsys[MAX_PATH] = { 0 };
    char sys_utf8[MAX_PATH * 3] = { 0 };
    if (GetSystemDirectoryW(wsys, MAX_PATH) > 0) {
        wide_to_utf8(wsys, sys_utf8, sizeof sys_utf8);
        snprintf(svc->hosts_path, sizeof svc->hosts_path, "%s\\drivers\\etc\\hosts", sys_utf8);
    } else {
        snprintf(svc->hosts_path, sizeof svc->hosts_path, "C:\\Windows\\System32\\drivers\\etc\\hosts");
    }

    if (settings_dir && settings_dir[0]) {
        size_t len = strlen(settings_dir);
        const char *sep = (len > 0 && (settings_dir[len - 1] == '\\' || settings_dir[len - 1] == '/')) ? "" : "\\";
        snprintf(svc->hosts_backup_path, sizeof svc->hosts_backup_path,
                 "%s%shosts.winkit.bak", settings_dir, sep);
        svc->hosts_backup_exists = file_exists_utf8(svc->hosts_backup_path);
    }

    network_adapter_list_init(&svc->adapters);
    network_hosts_doc_init(&svc->hosts);
    network_conn_list_init(&svc->conns);
    network_wifi_list_init(&svc->wifi);
    network_fw_rule_list_init(&svc->fw_rules);
    svc->bench.fastest_index = -1;

    svc->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!svc->ev_work) {
        network_service_destroy(svc);
        return NULL;
    }

    svc->th_worker = CreateThread(NULL, 0, network_worker_main, svc, 0, NULL);
    if (!svc->th_worker) {
        network_service_destroy(svc);
        return NULL;
    }

    return svc;
}

void network_service_destroy(network_service *svc) {
    if (!svc) return;

    EnterCriticalSection(&svc->mu);
    svc->shutdown = true;
    for (size_t i = 0; i < svc->action_count; ++i) {
        size_t idx = (svc->action_head + i) % NETWORK_ACTION_CAP;
        free(svc->actions[idx].heap_text);
        svc->actions[idx].heap_text = NULL;
    }
    svc->action_count = 0;
    if (svc->ev_work) SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);

    if (svc->th_worker) {
        WaitForSingleObject(svc->th_worker, 5000);
        CloseHandle(svc->th_worker);
        svc->th_worker = NULL;
    }
    if (svc->ev_work) {
        CloseHandle(svc->ev_work);
        svc->ev_work = NULL;
    }

    network_adapter_list_free(&svc->adapters);
    network_hosts_doc_free(&svc->hosts);
    network_conn_list_free(&svc->conns);
    network_wifi_list_free(&svc->wifi);
    network_fw_rule_list_free(&svc->fw_rules);

    if (svc->wsa_ready) {
        WSACleanup();
        svc->wsa_ready = false;
    }

    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void network_service_get_status(network_service *svc, network_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!svc) return;

    EnterCriticalSection(&svc->mu);
    out->is_admin = svc->is_admin;

    out->adapters_busy = svc->adapters_busy || svc->scan_adapters_req;
    out->adapters_loaded = svc->adapters_loaded;
    out->adapters_gen = svc->adapters_gen;
    snprintf(out->adapters_error, sizeof out->adapters_error, "%s", svc->adapters_error);

    out->bench_busy = svc->bench_busy || svc->bench_dns_req;
    out->bench_gen = svc->bench_gen;
    snprintf(out->bench_error, sizeof out->bench_error, "%s", svc->bench_error);

    out->hosts_busy = svc->hosts_busy || svc->scan_hosts_req;
    out->hosts_loaded = svc->hosts_loaded;
    out->hosts_backup_exists = svc->hosts_backup_exists;
    out->hosts_gen = svc->hosts_gen;
    snprintf(out->hosts_error, sizeof out->hosts_error, "%s", svc->hosts_error);
    snprintf(out->hosts_path, sizeof out->hosts_path, "%s", svc->hosts_path);
    snprintf(out->hosts_backup_path, sizeof out->hosts_backup_path, "%s", svc->hosts_backup_path);

    out->conns_busy = svc->conns_busy || svc->scan_conns_req;
    out->conns_loaded = svc->conns_loaded;
    out->conns_gen = svc->conns_gen;
    snprintf(out->conns_error, sizeof out->conns_error, "%s", svc->conns_error);

    out->wifi_busy = svc->wifi_busy || svc->scan_wifi_req;
    out->wifi_loaded = svc->wifi_loaded;
    out->wifi_available = svc->wifi_available;
    out->wifi_interface_count = svc->wifi_interface_count;
    out->wifi_gen = svc->wifi_gen;
    snprintf(out->wifi_info, sizeof out->wifi_info, "%s", svc->wifi_info);
    snprintf(out->wifi_error, sizeof out->wifi_error, "%s", svc->wifi_error);

    out->fw_busy = svc->fw_busy || svc->scan_fw_req;
    out->fw_loaded = svc->fw_loaded;
    out->fw_gen = svc->fw_gen;
    snprintf(out->fw_error, sizeof out->fw_error, "%s", svc->fw_error);

    out->action_busy = svc->action_busy;
    out->queued_actions = svc->action_count;
    snprintf(out->active_action_label, sizeof out->active_action_label, "%s", svc->active_action_label);
    LeaveCriticalSection(&svc->mu);
}

bool network_service_is_busy(network_service *svc) {
    if (!svc) return false;
    EnterCriticalSection(&svc->mu);
    bool busy = svc->adapters_busy || svc->scan_adapters_req ||
                svc->bench_busy || svc->bench_dns_req ||
                svc->hosts_busy || svc->scan_hosts_req ||
                svc->conns_busy || svc->scan_conns_req ||
                svc->wifi_busy || svc->scan_wifi_req ||
                svc->fw_busy || svc->scan_fw_req ||
                svc->action_busy || svc->action_count > 0;
    LeaveCriticalSection(&svc->mu);
    return busy;
}

void network_service_request_scan_adapters(network_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_adapters_req = true;
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);
}

void network_service_request_benchmark_dns(network_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->bench_dns_req = true;
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);
}

void network_service_request_scan_hosts(network_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_hosts_req = true;
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);
}

void network_service_request_scan_conns(network_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_conns_req = true;
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);
}

void network_service_request_scan_wifi(network_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_wifi_req = true;
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);
}

void network_service_request_scan_firewall(network_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_fw_req = true;
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);
}

void network_service_request_scan_all(network_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_adapters_req = true;
    svc->scan_hosts_req = true;
    svc->scan_conns_req = true;
    svc->scan_wifi_req = true;
    svc->scan_fw_req = true;
    SetEvent(svc->ev_work);
    LeaveCriticalSection(&svc->mu);
}

bool network_service_copy_adapters(network_service *svc, network_adapter_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = network_adapter_list_copy(out, &svc->adapters);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool network_service_copy_bench(network_service *svc, network_dns_bench_result *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    *out = svc->bench;
    LeaveCriticalSection(&svc->mu);
    return true;
}

bool network_service_copy_hosts(network_service *svc, network_hosts_doc *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = network_hosts_doc_copy(out, &svc->hosts);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool network_service_copy_conns(network_service *svc, network_conn_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = network_conn_list_copy(out, &svc->conns);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool network_service_copy_wifi(network_service *svc, network_wifi_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = network_wifi_list_copy(out, &svc->wifi);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool network_service_copy_firewall(network_service *svc, network_fw_status *status_out,
                                   network_fw_rule_list *rules_out) {
    if (!svc) return false;
    EnterCriticalSection(&svc->mu);
    if (status_out) *status_out = svc->fw_status;
    bool ok = rules_out ? network_fw_rule_list_copy(rules_out, &svc->fw_rules) : true;
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool network_service_pop_event(network_service *svc, network_event *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    if (svc->event_count == 0) {
        LeaveCriticalSection(&svc->mu);
        return false;
    }
    *out = svc->events[svc->event_head];
    svc->event_head = (svc->event_head + 1) % NETWORK_EVENT_CAP;
    svc->event_count--;
    LeaveCriticalSection(&svc->mu);
    return true;
}

bool network_service_apply_dns(network_service *svc, const char *adapter_friendly_name,
                               bool use_dhcp, const char *primary_ip, const char *secondary_ip,
                               const char *preset_label) {
    if (!svc || !adapter_friendly_name || !adapter_friendly_name[0]) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_APPLY_DNS;
    act.flag = use_dhcp;
    snprintf(act.name, sizeof act.name, "%s", adapter_friendly_name);
    if (primary_ip) snprintf(act.primary, sizeof act.primary, "%s", primary_ip);
    if (secondary_ip) snprintf(act.secondary, sizeof act.secondary, "%s", secondary_ip);
    if (preset_label) snprintf(act.extra, sizeof act.extra, "%s", preset_label);
    snprintf(act.label, sizeof act.label, "Applying DNS to %s", adapter_friendly_name);
    return enqueue_action(svc, &act);
}

bool network_service_flush_dns(network_service *svc) {
    if (!svc) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_FLUSH_DNS;
    snprintf(act.label, sizeof act.label, "Flushing DNS resolver cache");
    return enqueue_action(svc, &act);
}

bool network_service_save_hosts(network_service *svc, const char *serialized_content) {
    if (!svc || !serialized_content) return false;
    size_t len = strlen(serialized_content);
    char *copy = malloc(len + 1);
    if (!copy) return false;
    memcpy(copy, serialized_content, len + 1);

    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_SAVE_HOSTS;
    act.heap_text = copy;
    snprintf(act.label, sizeof act.label, "Saving Windows hosts file");
    if (!enqueue_action(svc, &act)) {
        free(copy);
        return false;
    }
    return true;
}

bool network_service_restore_hosts_backup(network_service *svc) {
    if (!svc) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_RESTORE_HOSTS;
    snprintf(act.label, sizeof act.label, "Restoring hosts file backup");
    return enqueue_action(svc, &act);
}

bool network_service_kill_process(network_service *svc, uint32_t pid, const char *process_name) {
    if (!svc) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_KILL_PROCESS;
    act.pid = pid;
    if (process_name) snprintf(act.name, sizeof act.name, "%s", process_name);
    snprintf(act.label, sizeof act.label, "Ending process %s (PID %u)",
             (process_name && process_name[0]) ? process_name : "", (unsigned)pid);
    return enqueue_action(svc, &act);
}

bool network_service_reveal_wifi_password(network_service *svc, const char *interface_guid,
                                          const char *profile_name) {
    if (!svc || !interface_guid || !interface_guid[0] || !profile_name || !profile_name[0]) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_WIFI_REVEAL;
    snprintf(act.name, sizeof act.name, "%s", profile_name);
    snprintf(act.extra, sizeof act.extra, "%s", interface_guid);
    snprintf(act.label, sizeof act.label, "Revealing password for %s", profile_name);
    return enqueue_action(svc, &act);
}

void network_service_hide_wifi_password(network_service *svc, const char *interface_guid,
                                        const char *profile_name) {
    if (!svc || !interface_guid || !profile_name) return;
    EnterCriticalSection(&svc->mu);
    for (size_t i = 0; i < svc->wifi.count; ++i) {
        network_wifi_profile *wp = &svc->wifi.items[i];
        if (winkit_str_eq_ci(wp->interface_guid, interface_guid) &&
            winkit_str_eq_ci(wp->profile_name, profile_name)) {
            SecureZeroMemory(wp->key_material, sizeof wp->key_material);
            wp->password_revealed = false;
            svc->wifi_gen++;
            break;
        }
    }
    LeaveCriticalSection(&svc->mu);
}

bool network_service_forget_wifi(network_service *svc, const char *interface_guid,
                                 const char *profile_name) {
    if (!svc || !interface_guid || !interface_guid[0] || !profile_name || !profile_name[0]) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_WIFI_FORGET;
    snprintf(act.name, sizeof act.name, "%s", profile_name);
    snprintf(act.extra, sizeof act.extra, "%s", interface_guid);
    snprintf(act.label, sizeof act.label, "Forgetting Wi-Fi profile %s", profile_name);
    return enqueue_action(svc, &act);
}

bool network_service_add_fw_rule(network_service *svc, const char *rule_name,
                                 const char *app_path, network_fw_action action,
                                 network_fw_dir_mode dir_mode) {
    if (!svc || !app_path || !app_path[0]) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_FW_ADD_RULE;
    if (rule_name) snprintf(act.name, sizeof act.name, "%s", rule_name);
    snprintf(act.path, sizeof act.path, "%s", app_path);
    act.fw_action = action;
    act.fw_dir_mode = dir_mode;
    snprintf(act.label, sizeof act.label, "Adding firewall rule");
    return enqueue_action(svc, &act);
}

bool network_service_add_port_rule(network_service *svc, const char *rule_name,
                                   const char *ports, network_port_proto_mode proto_mode,
                                   network_fw_action action, network_fw_dir_mode dir_mode,
                                   uint32_t profiles_mask) {
    if (!svc || !ports || !ports[0]) return false;
    char norm_ports[128] = { 0 };
    if (!network_validate_port_spec(ports, norm_ports, sizeof norm_ports)) return false;

    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_FW_ADD_PORT_RULE;
    if (rule_name) snprintf(act.name, sizeof act.name, "%s", rule_name);
    snprintf(act.ports, sizeof act.ports, "%s", norm_ports);
    act.port_proto_mode = proto_mode;
    act.fw_action = action;
    act.fw_dir_mode = dir_mode;
    act.fw_profiles = profiles_mask ? profiles_mask : NETWORK_FW_PROFILE_ALL;
    snprintf(act.label, sizeof act.label, "%s port %s",
             action == NETWORK_FW_ACTION_BLOCK ? "Blocking" : "Allowing",
             norm_ports);
    return enqueue_action(svc, &act);
}

bool network_service_toggle_fw_rule(network_service *svc, const char *rule_name,
                                    network_fw_direction direction, const char *app_path,
                                    bool enabled) {
    if (!svc || !rule_name || !rule_name[0]) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_FW_TOGGLE_RULE;
    snprintf(act.name, sizeof act.name, "%s", rule_name);
    snprintf(act.extra, sizeof act.extra, "%s", rule_name);
    if (app_path) snprintf(act.path, sizeof act.path, "%s", app_path);
    act.fw_dir = direction;
    act.flag = enabled;
    snprintf(act.label, sizeof act.label, "%s firewall rule", enabled ? "Enabling" : "Disabling");
    return enqueue_action(svc, &act);
}

bool network_service_toggle_port_rule(network_service *svc, const char *raw_rule_name,
                                      const char *display_name, network_fw_direction direction,
                                      int protocol, const char *local_ports,
                                      const char *app_path, bool enabled) {
    if (!svc || !raw_rule_name || !raw_rule_name[0]) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_FW_TOGGLE_RULE;
    snprintf(act.name, sizeof act.name, "%s", raw_rule_name);
    snprintf(act.extra, sizeof act.extra, "%s",
             (display_name && display_name[0]) ? display_name : raw_rule_name);
    if (app_path) snprintf(act.path, sizeof act.path, "%s", app_path);
    if (local_ports) snprintf(act.ports, sizeof act.ports, "%s", local_ports);
    act.fw_dir = direction;
    act.fw_protocol = protocol;
    act.flag = enabled;
    snprintf(act.label, sizeof act.label, "%s port rule", enabled ? "Enabling" : "Disabling");
    return enqueue_action(svc, &act);
}

bool network_service_set_fw_rule_action(network_service *svc, const char *raw_rule_name,
                                        const char *display_name, network_fw_direction direction,
                                        int protocol, const char *local_ports,
                                        const char *app_path, network_fw_action action) {
    if (!svc || !raw_rule_name || !raw_rule_name[0]) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_FW_SET_ACTION;
    snprintf(act.name, sizeof act.name, "%s", raw_rule_name);
    snprintf(act.extra, sizeof act.extra, "%s",
             (display_name && display_name[0]) ? display_name : raw_rule_name);
    if (app_path) snprintf(act.path, sizeof act.path, "%s", app_path);
    if (local_ports) snprintf(act.ports, sizeof act.ports, "%s", local_ports);
    act.fw_dir = direction;
    act.fw_protocol = protocol;
    act.fw_action = action;
    snprintf(act.label, sizeof act.label, "%s port rule",
             action == NETWORK_FW_ACTION_BLOCK ? "Blocking" : "Allowing");
    return enqueue_action(svc, &act);
}

bool network_service_delete_fw_rule(network_service *svc, const char *rule_name) {
    if (!svc || !rule_name || !rule_name[0]) return false;
    network_action act;
    memset(&act, 0, sizeof act);
    act.kind = ACT_FW_DELETE_RULE;
    snprintf(act.name, sizeof act.name, "%s", rule_name);
    snprintf(act.label, sizeof act.label, "Deleting firewall rule");
    return enqueue_action(svc, &act);
}

/* ---------------- Non-blocking Shell / File Utilities ---------------- */

bool network_service_reveal_in_explorer(const char *file_path) {
    if (!file_path || !file_path[0]) return false;
    wchar_t wpath[1024];
    if (!utf8_to_wide_buf(file_path, wpath, 1024)) return false;
    wchar_t arg[1100];
    _snwprintf(arg, 1100, L"/select,\"%ls\"", wpath);
    arg[1099] = L'\0';
    HINSTANCE res = ShellExecuteW(NULL, L"open", L"explorer.exe", arg, NULL, SW_SHOWNORMAL);
    return (INT_PTR)res > 32;
}

bool network_service_write_utf8_file(const char *path, const char *content) {
    if (!path || !path[0] || !content) return false;
    return write_file_bytes_utf8(path, content, strlen(content), NULL);
}
