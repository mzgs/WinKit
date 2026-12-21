#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0602
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <winioctl.h>
#include <initguid.h>
#include <setupapi.h>
#include <devpkey.h>
#include <devguid.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4201)
#endif
#include <poclass.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <dxgi.h>
#include <powrprof.h>
#include <lm.h>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#define SYSINFO_HAVE_X86_CPUID 1
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include <cpuid.h>
#define SYSINFO_HAVE_X86_CPUID 1
#else
#define SYSINFO_HAVE_X86_CPUID 0
#endif

#include "sysinfo_service.h"
#include "sysinfo_thermal.h"
#include "platform.h"
#include "winkit_common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Per Microsoft docs, callers must define PROCESSOR_POWER_INFORMATION themselves. */
typedef struct _SYSINFO_PROCESSOR_POWER_INFO {
    ULONG Number;
    ULONG MaxMhz;
    ULONG CurrentMhz;
    ULONG MhzLimit;
    ULONG MaxIdleState;
    ULONG CurrentIdleState;
} SYSINFO_PROCESSOR_POWER_INFO;

/* Dynamic TPM query via tbs.dll */
typedef struct _SYSINFO_TPM_DEVICE_INFO {
    UINT32 structVersion;
    UINT32 tpmVersion;
    UINT32 tpmInterfaceType;
    UINT32 tpmImpRevision;
} SYSINFO_TPM_DEVICE_INFO;

typedef UINT32 (WINAPI *PFN_Tbsi_GetDeviceInfo)(UINT32 Size, PVOID Info);
typedef HRESULT (WINAPI *PFN_GetDpiForMonitor)(HMONITOR hmonitor, int dpiType, UINT *dpiX, UINT *dpiY);
typedef HRESULT (WINAPI *PFN_CreateDXGIFactory1)(REFIID riid, void **ppFactory);

struct sysinfo_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    HANDLE ev_scan;
    HANDLE th_scan;

    bool scan_requested;
    bool temp_requested;
    bool install_pawnio_requested;
    bool pawnio_installing;
    bool pawnio_result_ready;
    bool pawnio_result_ok;
    char pawnio_result_error[160];
    bool busy;
    bool loaded;
    uint64_t generation;
    sysinfo_snapshot snapshot;
    sysinfo_thermal_reading latest_thermal;

    /* Baseline for live CPU utilization delta */
    bool has_cpu_baseline;
    uint64_t prev_idle;
    uint64_t prev_kernel;
    uint64_t prev_user;
    uint32_t logical_cpu_count;
};

static void lock_svc(sysinfo_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(sysinfo_service *s) { LeaveCriticalSection(&s->mu); }

/* ---------------- String / Registry helpers ---------------- */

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

static bool read_reg_str(HKEY root, const wchar_t *subkey, const wchar_t *val_name,
                         char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    HKEY key = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    wchar_t wbuf[512] = { 0 };
    DWORD type = 0;
    DWORD bytes = sizeof wbuf - sizeof(wchar_t);
    LONG r = RegQueryValueExW(key, val_name, NULL, &type, (LPBYTE)wbuf, &bytes);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
    wide_to_utf8(wbuf, out, cap);
    sysinfo_trim_spaces(out);
    return out[0] != '\0';
}

static bool read_reg_dword(HKEY root, const wchar_t *subkey, const wchar_t *val_name, DWORD *out) {
    if (!out) return false;
    *out = 0;
    HKEY key = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    DWORD type = 0;
    DWORD val = 0;
    DWORD bytes = sizeof val;
    LONG r = RegQueryValueExW(key, val_name, NULL, &type, (LPBYTE)&val, &bytes);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS || type != REG_DWORD) return false;
    *out = val;
    return true;
}

static uint64_t filetime_to_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

static uint32_t popcount_uintptr(ULONG_PTR mask) {
    uint32_t c = 0;
    while (mask) {
        mask &= (mask - 1);
        ++c;
    }
    return c;
}

static void format_local_time(time_t t, char *out, size_t cap, bool include_time) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (t <= 0) return;
    struct tm tm_buf;
#if defined(_MSC_VER) || defined(__MINGW32__)
    if (localtime_s(&tm_buf, &t) != 0) return;
#else
    struct tm *p = localtime(&t);
    if (!p) return;
    tm_buf = *p;
#endif
    if (include_time) {
        snprintf(out, cap, "%04d-%02d-%02d %02d:%02d",
                 tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                 tm_buf.tm_hour, tm_buf.tm_min);
    } else {
        snprintf(out, cap, "%04d-%02d-%02d",
                 tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday);
    }
}

#if SYSINFO_HAVE_X86_CPUID
static void query_cpuid(int leaf, int subleaf, int regs[4]) {
#if defined(_MSC_VER)
    __cpuidex(regs, leaf, subleaf);
#else
    unsigned int a = 0, b = 0, c = 0, d = 0;
    __cpuid_count((unsigned int)leaf, (unsigned int)subleaf, a, b, c, d);
    regs[0] = (int)a;
    regs[1] = (int)b;
    regs[2] = (int)c;
    regs[3] = (int)d;
#endif
}
#endif

static void append_csv(char *dst, size_t dst_cap, const char *token) {
    if (!dst || !token || !token[0]) return;
    size_t cur = strlen(dst);
    size_t add = strlen(token);
    if (cur > 0) {
        if (cur + 2 + add + 1 >= dst_cap) return;
        dst[cur++] = ',';
        dst[cur++] = ' ';
    } else if (add + 1 >= dst_cap) {
        return;
    }
    memcpy(dst + cur, token, add + 1);
}

/* ---------------- Operating System & Security Collector ---------------- */

static void collect_os_info(sysinfo_os *os) {
    const wchar_t *nt_key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";

    read_reg_str(HKEY_LOCAL_MACHINE, nt_key, L"ProductName", os->product_name, sizeof os->product_name);
    if (!read_reg_str(HKEY_LOCAL_MACHINE, nt_key, L"DisplayVersion",
                      os->display_version, sizeof os->display_version)) {
        read_reg_str(HKEY_LOCAL_MACHINE, nt_key, L"ReleaseId",
                     os->display_version, sizeof os->display_version);
    }

    char build_str[32] = { 0 };
    read_reg_str(HKEY_LOCAL_MACHINE, nt_key, L"CurrentBuildNumber", build_str, sizeof build_str);
    os->build_major = (uint32_t)strtoul(build_str, NULL, 10);
    DWORD ubr = 0;
    if (read_reg_dword(HKEY_LOCAL_MACHINE, nt_key, L"UBR", &ubr)) {
        if (build_str[0]) {
            snprintf(os->build_number, sizeof os->build_number, "%s.%lu",
                     build_str, (unsigned long)ubr);
        }
    } else if (build_str[0]) {
        snprintf(os->build_number, sizeof os->build_number, "%s", build_str);
    }

    if (!os->product_name[0]) {
        snprintf(os->product_name, sizeof os->product_name, "Windows");
    }
    sysinfo_normalize_windows_product_name(os->product_name, sizeof os->product_name, os->build_major);

    DWORD install_ts = 0;
    if (read_reg_dword(HKEY_LOCAL_MACHINE, nt_key, L"InstallDate", &install_ts) && install_ts > 0) {
        format_local_time((time_t)install_ts, os->install_date, sizeof os->install_date, false);
    }

    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    switch (si.wProcessorArchitecture) {
    case PROCESSOR_ARCHITECTURE_AMD64: snprintf(os->arch, sizeof os->arch, "64-bit (x64)"); break;
    case PROCESSOR_ARCHITECTURE_ARM64: snprintf(os->arch, sizeof os->arch, "64-bit (ARM64)"); break;
    case PROCESSOR_ARCHITECTURE_INTEL: snprintf(os->arch, sizeof os->arch, "32-bit (x86)"); break;
    default:                           snprintf(os->arch, sizeof os->arch, "Unknown"); break;
    }

    wchar_t wcomp[128] = { 0 };
    DWORD comp_len = (DWORD)(sizeof wcomp / sizeof wcomp[0]);
    if (GetComputerNameExW(ComputerNamePhysicalDnsHostname, wcomp, &comp_len) ||
        GetComputerNameW(wcomp, &comp_len)) {
        wide_to_utf8(wcomp, os->computer_name, sizeof os->computer_name);
    }

    wchar_t wuser[128] = { 0 };
    DWORD user_len = (DWORD)(sizeof wuser / sizeof wuser[0]);
    if (GetUserNameW(wuser, &user_len)) {
        wide_to_utf8(wuser, os->user_name, sizeof os->user_name);
    }

    LPWSTR join_name = NULL;
    NETSETUP_JOIN_STATUS join_status = NetSetupUnknownStatus;
    if (NetGetJoinInformation(NULL, &join_name, &join_status) == NERR_Success && join_name) {
        wide_to_utf8(join_name, os->domain_or_workgroup, sizeof os->domain_or_workgroup);
        os->is_domain_joined = (join_status == NetSetupDomainName);
        NetApiBufferFree(join_name);
    }

    os->is_admin = app_is_process_elevated();

    wchar_t wloc[LOCALE_NAME_MAX_LENGTH] = { 0 };
    if (GetUserDefaultLocaleName(wloc, LOCALE_NAME_MAX_LENGTH) > 0) {
        wide_to_utf8(wloc, os->locale, sizeof os->locale);
    }

    DYNAMIC_TIME_ZONE_INFORMATION tz;
    memset(&tz, 0, sizeof tz);
    DWORD tz_id = GetDynamicTimeZoneInformation(&tz);
    if (tz_id != TIME_ZONE_ID_INVALID) {
        const wchar_t *tz_name = (tz_id == TIME_ZONE_ID_DAYLIGHT && tz.DaylightName[0])
            ? tz.DaylightName : tz.StandardName;
        LONG bias = tz.Bias + ((tz_id == TIME_ZONE_ID_DAYLIGHT) ? tz.DaylightBias : tz.StandardBias);
        LONG offset_min = -bias;
        char sign = offset_min >= 0 ? '+' : '-';
        if (offset_min < 0) offset_min = -offset_min;
        char tz_utf8[96];
        wide_to_utf8(tz_name, tz_utf8, sizeof tz_utf8);
        snprintf(os->timezone, sizeof os->timezone, "%s (UTC%c%02ld:%02ld)",
                 tz_utf8[0] ? tz_utf8 : "Local",
                 sign, (long)(offset_min / 60), (long)(offset_min % 60));
    }

    /* Firmware type (UEFI vs Legacy BIOS) */
    FIRMWARE_TYPE fw = FirmwareTypeUnknown;
    if (GetFirmwareType(&fw)) {
        if (fw == FirmwareTypeUefi) snprintf(os->firmware_type, sizeof os->firmware_type, "UEFI");
        else if (fw == FirmwareTypeBios) snprintf(os->firmware_type, sizeof os->firmware_type, "Legacy BIOS");
        else snprintf(os->firmware_type, sizeof os->firmware_type, "Unknown");
    } else {
        snprintf(os->firmware_type, sizeof os->firmware_type, "Unknown");
    }

    /* Secure Boot */
    DWORD sb_val = 0;
    if (read_reg_dword(HKEY_LOCAL_MACHINE,
                       L"SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State",
                       L"UEFISecureBootEnabled", &sb_val)) {
        os->secure_boot_state = sb_val ? 1 : 0;
    } else {
        os->secure_boot_state = -1;
    }

    /* Core Isolation / Memory Integrity (HVCI) */
    DWORD hvci_val = 0;
    if (read_reg_dword(HKEY_LOCAL_MACHINE,
                       L"SYSTEM\\CurrentControlSet\\Control\\DeviceGuard\\Scenarios\\HypervisorEnforcedCodeIntegrity",
                       L"Enabled", &hvci_val)) {
        os->hvci_enabled = hvci_val ? 1 : 0;
    } else {
        os->hvci_enabled = -1;
    }

    /* TPM version via dynamically loaded tbs.dll */
    snprintf(os->tpm_version, sizeof os->tpm_version, "Not detected");
    HMODULE tbs = LoadLibraryW(L"tbs.dll");
    if (tbs) {
        PFN_Tbsi_GetDeviceInfo fn = (PFN_Tbsi_GetDeviceInfo)(void *)GetProcAddress(tbs, "Tbsi_GetDeviceInfo");
        if (fn) {
            SYSINFO_TPM_DEVICE_INFO tpm;
            memset(&tpm, 0, sizeof tpm);
            if (fn(sizeof tpm, &tpm) == 0) {
                if (tpm.tpmVersion == 2) snprintf(os->tpm_version, sizeof os->tpm_version, "TPM 2.0");
                else if (tpm.tpmVersion == 1) snprintf(os->tpm_version, sizeof os->tpm_version, "TPM 1.2");
                else if (tpm.tpmVersion > 0) snprintf(os->tpm_version, sizeof os->tpm_version, "TPM %u.0", (unsigned)tpm.tpmVersion);
            }
        }
        FreeLibrary(tbs);
    }

    os->has_oem_key = winkit_read_oem_product_key(os->oem_product_key, sizeof os->oem_product_key);
    os->uptime_seconds = GetTickCount64() / 1000ULL;
}

/* ---------------- CPU Collector ---------------- */

static uint32_t query_cpu_clock_mhz(uint32_t logical_cpus, uint32_t *max_mhz_out) {
    if (max_mhz_out) *max_mhz_out = 0;
    if (logical_cpus == 0 || logical_cpus > 1024) return 0;

    SYSINFO_PROCESSOR_POWER_INFO *ppi = calloc(logical_cpus, sizeof *ppi);
    if (!ppi) return 0;

    ULONG bytes = logical_cpus * (ULONG)sizeof *ppi;
    LONG status = CallNtPowerInformation(ProcessorInformation, NULL, 0, ppi, bytes);
    uint32_t max_mhz = 0;
    uint64_t cur_sum = 0;
    uint32_t cur_count = 0;
    if (status == 0) {
        for (uint32_t i = 0; i < logical_cpus; ++i) {
            if (ppi[i].MaxMhz > max_mhz) max_mhz = (uint32_t)ppi[i].MaxMhz;
            if (ppi[i].CurrentMhz > 0) {
                cur_sum += ppi[i].CurrentMhz;
                cur_count++;
            }
        }
    }
    free(ppi);
    if (max_mhz_out) *max_mhz_out = max_mhz;
    return cur_count > 0 ? (uint32_t)(cur_sum / cur_count) : 0;
}

static void collect_cpu_info(sysinfo_cpu *cpu) {
    const wchar_t *cpu0_key = L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0";
    read_reg_str(HKEY_LOCAL_MACHINE, cpu0_key, L"ProcessorNameString", cpu->name, sizeof cpu->name);
    read_reg_str(HKEY_LOCAL_MACHINE, cpu0_key, L"VendorIdentifier", cpu->vendor, sizeof cpu->vendor);
    read_reg_str(HKEY_LOCAL_MACHINE, cpu0_key, L"Identifier", cpu->identifier, sizeof cpu->identifier);

    DWORD reg_mhz = 0;
    if (read_reg_dword(HKEY_LOCAL_MACHINE, cpu0_key, L"~MHz", &reg_mhz)) {
        cpu->base_mhz = (uint32_t)reg_mhz;
    }

    if (sysinfo_str_contains_ci(cpu->vendor, "Intel") || sysinfo_str_contains_ci(cpu->name, "Intel")) {
        snprintf(cpu->vendor_friendly, sizeof cpu->vendor_friendly, "Intel");
    } else if (sysinfo_str_contains_ci(cpu->vendor, "AMD") || sysinfo_str_contains_ci(cpu->name, "AMD")) {
        snprintf(cpu->vendor_friendly, sizeof cpu->vendor_friendly, "AMD");
    } else if (sysinfo_str_contains_ci(cpu->vendor, "Qualcomm") || sysinfo_str_contains_ci(cpu->name, "Snapdragon")) {
        snprintf(cpu->vendor_friendly, sizeof cpu->vendor_friendly, "Qualcomm");
    } else if (cpu->vendor[0]) {
        snprintf(cpu->vendor_friendly, sizeof cpu->vendor_friendly, "%s", cpu->vendor);
    }

    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    switch (si.wProcessorArchitecture) {
    case PROCESSOR_ARCHITECTURE_AMD64: snprintf(cpu->architecture, sizeof cpu->architecture, "x64"); break;
    case PROCESSOR_ARCHITECTURE_ARM64: snprintf(cpu->architecture, sizeof cpu->architecture, "ARM64"); break;
    case PROCESSOR_ARCHITECTURE_INTEL: snprintf(cpu->architecture, sizeof cpu->architecture, "x86"); break;
    default:                           snprintf(cpu->architecture, sizeof cpu->architecture, "Unknown"); break;
    }

    /* Topology and exact caches via GetLogicalProcessorInformationEx */
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationAll, NULL, &len);
    if (len > 0 && len < 4 * 1024 * 1024) {
        BYTE *buf = malloc(len);
        if (buf && GetLogicalProcessorInformationEx(RelationAll,
                                                    (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf,
                                                    &len)) {
            uint8_t min_eff = 255, max_eff = 0;
            bool any_core = false;

            /* Pass 1: count totals & discover hybrid efficiency classes */
            for (DWORD off = 0; off + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) <= len; ) {
                PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX info =
                    (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + off);
                if (info->Size == 0 || off + info->Size > len) break;

                if (info->Relationship == RelationProcessorCore) {
                    cpu->physical_cores++;
                    for (WORD g = 0; g < info->Processor.GroupCount; ++g) {
                        cpu->logical_processors += popcount_uintptr(info->Processor.GroupMask[g].Mask);
                    }
                    uint8_t eff = info->Processor.EfficiencyClass;
                    if (!any_core || eff < min_eff) min_eff = eff;
                    if (!any_core || eff > max_eff) max_eff = eff;
                    any_core = true;
                } else if (info->Relationship == RelationCache) {
                    const CACHE_RELATIONSHIP *c = &info->Cache;
                    if (c->Level == 1) {
                        if (c->Type == CacheData) cpu->l1_data_bytes += c->CacheSize;
                        else if (c->Type == CacheInstruction) cpu->l1_inst_bytes += c->CacheSize;
                        else if (c->Type == CacheUnified) cpu->l1_data_bytes += c->CacheSize;
                    } else if (c->Level == 2) {
                        cpu->l2_bytes += c->CacheSize;
                    } else if (c->Level == 3) {
                        cpu->l3_bytes += c->CacheSize;
                    }
                }
                off += info->Size;
            }

            /* Pass 2: break down P-cores vs E-cores on hybrid architectures */
            if (any_core && max_eff > min_eff) {
                for (DWORD off = 0; off + sizeof(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX) <= len; ) {
                    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX info =
                        (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf + off);
                    if (info->Size == 0 || off + info->Size > len) break;
                    if (info->Relationship == RelationProcessorCore) {
                        if (info->Processor.EfficiencyClass == max_eff) cpu->p_cores++;
                        else cpu->e_cores++;
                    }
                    off += info->Size;
                }
            }
        }
        free(buf);
    }

    if (cpu->logical_processors == 0) {
        cpu->logical_processors = si.dwNumberOfProcessors;
    }
    if (cpu->physical_cores == 0) {
        cpu->physical_cores = cpu->logical_processors;
    }

    uint32_t max_mhz = 0;
    cpu->current_mhz = query_cpu_clock_mhz(cpu->logical_processors, &max_mhz);
    cpu->max_mhz = max_mhz ? max_mhz : cpu->base_mhz;
    if (cpu->base_mhz == 0) cpu->base_mhz = cpu->max_mhz;

    /* Instruction set features */
#if SYSINFO_HAVE_X86_CPUID
    int max_leaf_regs[4] = { 0 };
    query_cpuid(0, 0, max_leaf_regs);
    int max_leaf = max_leaf_regs[0];

    int r1[4] = { 0 };
    if (max_leaf >= 1) {
        query_cpuid(1, 0, r1);
        if (r1[2] & (1 << 20)) append_csv(cpu->features, sizeof cpu->features, "SSE4.2");
        if (r1[2] & (1 << 28)) append_csv(cpu->features, sizeof cpu->features, "AVX");
        if (r1[2] & (1 << 12)) append_csv(cpu->features, sizeof cpu->features, "FMA");
        if (r1[2] & (1 << 25)) append_csv(cpu->features, sizeof cpu->features, "AES-NI");
        if (r1[2] & (1 << 5))  cpu->virtualization_supported = true; /* Intel VMX */
    }
    if (max_leaf >= 7) {
        int r7[4] = { 0 };
        query_cpuid(7, 0, r7);
        if (r7[1] & (1 << 5))  append_csv(cpu->features, sizeof cpu->features, "AVX2");
        if (r7[1] & (1 << 16)) append_csv(cpu->features, sizeof cpu->features, "AVX-512");
        if (r7[1] & (1 << 29)) append_csv(cpu->features, sizeof cpu->features, "SHA");
    }
    int ext0[4] = { 0 };
    query_cpuid((int)0x80000000u, 0, ext0);
    if ((uint32_t)ext0[0] >= 0x80000001u) {
        int ext1[4] = { 0 };
        query_cpuid((int)0x80000001u, 0, ext1);
        if (ext1[2] & (1 << 2)) cpu->virtualization_supported = true; /* AMD SVM */
    }
    if (IsProcessorFeaturePresent(PF_VIRT_FIRMWARE_ENABLED)) {
        cpu->virtualization_supported = true;
    }
    if (cpu->virtualization_supported) {
        append_csv(cpu->features, sizeof cpu->features,
                   sysinfo_str_contains_ci(cpu->vendor_friendly, "AMD") ? "AMD-V" : "VT-x");
    }
#else
    if (IsProcessorFeaturePresent(PF_ARM_V8_CRYPTO_INSTRUCTIONS_AVAILABLE)) {
        append_csv(cpu->features, sizeof cpu->features, "ARMv8 Crypto");
    }
    if (IsProcessorFeaturePresent(PF_ARM_V8_CRC32_INSTRUCTIONS_AVAILABLE)) {
        append_csv(cpu->features, sizeof cpu->features, "CRC32");
    }
    if (IsProcessorFeaturePresent(PF_VIRT_FIRMWARE_ENABLED)) {
        cpu->virtualization_supported = true;
        append_csv(cpu->features, sizeof cpu->features, "Virtualization");
    }
#endif
}

/* ---------------- SMBIOS + Board + Memory Collector ---------------- */

static void fill_board_reg_fallback(char *dst, size_t dst_cap, const wchar_t *val_name) {
    char buf[128];
    if (!dst[0] &&
        read_reg_str(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", val_name, buf, sizeof buf) &&
        !sysinfo_is_placeholder_string(buf)) {
        snprintf(dst, dst_cap, "%s", buf);
    }
}

static void collect_board_and_memory(sysinfo_board *board, sysinfo_memory *mem) {
    /* 1. Raw SMBIOS firmware table (no admin required) */
    DWORD smbios_sig = 'RSMB';
    UINT smbios_size = GetSystemFirmwareTable(smbios_sig, 0, NULL, 0);
    if (smbios_size >= 8 && smbios_size <= 2 * 1024 * 1024) {
        uint8_t *raw = malloc(smbios_size);
        if (raw) {
            if (GetSystemFirmwareTable(smbios_sig, 0, raw, smbios_size) == smbios_size) {
                sysinfo_parse_smbios_raw(raw, smbios_size, board, mem);
            }
            free(raw);
        }
    }

    /* 2. Registry fallback for BIOS / Motherboard fields */
    fill_board_reg_fallback(board->system_manufacturer, sizeof board->system_manufacturer, L"SystemManufacturer");
    fill_board_reg_fallback(board->system_product, sizeof board->system_product, L"SystemProductName");
    fill_board_reg_fallback(board->board_manufacturer, sizeof board->board_manufacturer, L"BaseBoardManufacturer");
    fill_board_reg_fallback(board->board_product, sizeof board->board_product, L"BaseBoardProduct");
    fill_board_reg_fallback(board->bios_vendor, sizeof board->bios_vendor, L"BIOSVendor");
    fill_board_reg_fallback(board->bios_version, sizeof board->bios_version, L"BIOSVersion");
    fill_board_reg_fallback(board->bios_date, sizeof board->bios_date, L"BIOSReleaseDate");

    /* 3. Live OS memory status + installed physical RAM */
    MEMORYSTATUSEX ms;
    memset(&ms, 0, sizeof ms);
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) {
        mem->total_usable_bytes = ms.ullTotalPhys;
        mem->used_bytes = ms.ullTotalPhys >= ms.ullAvailPhys ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;
        mem->load_percent = (uint32_t)ms.dwMemoryLoad;
    }

    ULONGLONG installed_kb = 0;
    if (GetPhysicallyInstalledSystemMemory(&installed_kb) && installed_kb > 0) {
        mem->installed_bytes = installed_kb * 1024ULL;
    } else {
        uint64_t slot_sum = 0;
        for (size_t i = 0; i < mem->slot_count; ++i) {
            slot_sum += mem->slots[i].size_bytes;
        }
        mem->installed_bytes = slot_sum ? slot_sum : mem->total_usable_bytes;
    }
}

/* ---------------- GPU & Displays Collector ---------------- */

typedef struct {
    char desc[160];
    char match_id[160];
    char version[64];
    char date[32];
} display_driver_reg;

static void read_subkey_str(HKEY sub, const wchar_t *val_name, char *out, size_t cap) {
    wchar_t wbuf[256];
    DWORD type = 0;
    DWORD bytes = sizeof wbuf - sizeof(wchar_t);
    if (RegQueryValueExW(sub, val_name, NULL, &type, (LPBYTE)wbuf, &bytes) == ERROR_SUCCESS &&
        type == REG_SZ) {
        wbuf[bytes / sizeof(wchar_t)] = L'\0';
        wide_to_utf8(wbuf, out, cap);
    }
}

static size_t read_display_class_drivers(display_driver_reg *out, size_t cap) {
    size_t count = 0;
    HKEY cls = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}",
                      0, KEY_READ, &cls) != ERROR_SUCCESS) {
        return 0;
    }
    for (DWORD i = 0; count < cap; ++i) {
        wchar_t subname[64];
        DWORD sublen = (DWORD)(sizeof subname / sizeof subname[0]);
        if (RegEnumKeyExW(cls, i, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        if (subname[0] < L'0' || subname[0] > L'9') continue;

        HKEY sub = NULL;
        if (RegOpenKeyExW(cls, subname, 0, KEY_READ, &sub) != ERROR_SUCCESS) continue;

        display_driver_reg rec;
        memset(&rec, 0, sizeof rec);
        read_subkey_str(sub, L"DriverDesc", rec.desc, sizeof rec.desc);
        read_subkey_str(sub, L"MatchingDeviceId", rec.match_id, sizeof rec.match_id);
        read_subkey_str(sub, L"DriverVersion", rec.version, sizeof rec.version);
        read_subkey_str(sub, L"DriverDate", rec.date, sizeof rec.date);
        RegCloseKey(sub);

        if (rec.desc[0] || rec.version[0]) {
            out[count++] = rec;
        }
    }
    RegCloseKey(cls);
    return count;
}

static void match_gpu_driver(sysinfo_gpu *gpu, const display_driver_reg *regs, size_t reg_count) {
    char ven_dev[40];
    snprintf(ven_dev, sizeof ven_dev, "ven_%04x&dev_%04x",
             (unsigned)gpu->vendor_id, (unsigned)gpu->device_id);
    for (size_t i = 0; i < reg_count; ++i) {
        if (gpu->vendor_id && gpu->device_id &&
            sysinfo_str_contains_ci(regs[i].match_id, ven_dev)) {
            snprintf(gpu->driver_version, sizeof gpu->driver_version, "%s", regs[i].version);
            snprintf(gpu->driver_date, sizeof gpu->driver_date, "%s", regs[i].date);
            return;
        }
    }
    for (size_t i = 0; i < reg_count; ++i) {
        if (regs[i].desc[0] && sysinfo_str_contains_ci(regs[i].desc, gpu->name)) {
            snprintf(gpu->driver_version, sizeof gpu->driver_version, "%s", regs[i].version);
            snprintf(gpu->driver_date, sizeof gpu->driver_date, "%s", regs[i].date);
            return;
        }
    }
}

static void collect_gpus(sysinfo_snapshot *snap) {
    display_driver_reg reg_drivers[16];
    size_t reg_count = read_display_class_drivers(reg_drivers, 16);

    bool found_hardware = false;
    sysinfo_gpu sw_fallback;
    bool has_sw_fallback = false;
    memset(&sw_fallback, 0, sizeof sw_fallback);

    HMODULE dxgi_mod = LoadLibraryW(L"dxgi.dll");
    if (dxgi_mod) {
        PFN_CreateDXGIFactory1 create_factory =
            (PFN_CreateDXGIFactory1)(void *)GetProcAddress(dxgi_mod, "CreateDXGIFactory1");
        IDXGIFactory1 *factory = NULL;
        if (create_factory && SUCCEEDED(create_factory(&IID_IDXGIFactory1, (void **)&factory)) && factory) {
            IDXGIAdapter1 *adapter = NULL;
            for (UINT i = 0; IDXGIFactory1_EnumAdapters1(factory, i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
                DXGI_ADAPTER_DESC1 desc;
                if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc))) {
                    sysinfo_gpu g;
                    memset(&g, 0, sizeof g);
                    wide_to_utf8(desc.Description, g.name, sizeof g.name);
                    sysinfo_trim_spaces(g.name);
                    g.vendor_id = desc.VendorId;
                    g.device_id = desc.DeviceId;
                    g.luid_low = (uint32_t)desc.AdapterLuid.LowPart;
                    g.luid_high = (int32_t)desc.AdapterLuid.HighPart;
                    snprintf(g.vendor, sizeof g.vendor, "%s", sysinfo_pci_vendor_name(desc.VendorId));
                    g.dedicated_vram_bytes = (uint64_t)desc.DedicatedVideoMemory;
                    g.is_software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 ||
                                    (desc.VendorId == 0x1414 && desc.DeviceId == 0x008C);
                    g.is_discrete = !g.is_software &&
                                    (desc.VendorId == 0x10DE ||
                                     (desc.VendorId == 0x8086 &&
                                      g.dedicated_vram_bytes >= 2ULL * 1024ULL * 1024ULL * 1024ULL) ||
                                     (desc.VendorId != 0x8086 &&
                                      g.dedicated_vram_bytes >= 1024ULL * 1024ULL * 1024ULL));
                    match_gpu_driver(&g, reg_drivers, reg_count);

                    /* Deduplicate identical DXGI adapters (e.g. multi-output) */
                    bool dup = false;
                    for (size_t k = 0; k < snap->gpu_count; ++k) {
                        if (snap->gpus[k].vendor_id == g.vendor_id &&
                            snap->gpus[k].device_id == g.device_id &&
                            strcmp(snap->gpus[k].name, g.name) == 0) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) {
                        if (g.is_software) {
                            if (!has_sw_fallback) {
                                sw_fallback = g;
                                has_sw_fallback = true;
                            }
                        } else {
                            found_hardware = true;
                            sysinfo_snapshot_push_gpu(snap, &g);
                        }
                    }
                }
                IDXGIAdapter1_Release(adapter);
                adapter = NULL;
            }
            IDXGIFactory1_Release(factory);
        }
        FreeLibrary(dxgi_mod);
    }

    if (!found_hardware && has_sw_fallback) {
        sysinfo_snapshot_push_gpu(snap, &sw_fallback);
    }

    /* Put discrete GPUs ahead of integrated GPUs for Overview prominence */
    if (snap->gpu_count > 1) {
        for (size_t i = 0; i < snap->gpu_count; ++i) {
            for (size_t j = i + 1; j < snap->gpu_count; ++j) {
                bool swap = false;
                if (!snap->gpus[i].is_discrete && snap->gpus[j].is_discrete) swap = true;
                else if (snap->gpus[i].is_discrete == snap->gpus[j].is_discrete &&
                         snap->gpus[j].dedicated_vram_bytes > snap->gpus[i].dedicated_vram_bytes) swap = true;
                if (swap) {
                    sysinfo_gpu tmp = snap->gpus[i];
                    snap->gpus[i] = snap->gpus[j];
                    snap->gpus[j] = tmp;
                }
            }
        }
    }
}

typedef struct {
    char gdi_name[64];
    char friendly_name[128];
} display_name_map;

static size_t query_friendly_display_names(display_name_map *out, size_t cap) {
    UINT32 path_count = 0, mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) != ERROR_SUCCESS ||
        path_count == 0) {
        return 0;
    }
    DISPLAYCONFIG_PATH_INFO *paths = calloc(path_count, sizeof *paths);
    DISPLAYCONFIG_MODE_INFO *modes = calloc(mode_count ? mode_count : 1, sizeof *modes);
    size_t count = 0;
    if (paths && modes &&
        QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths, &mode_count, modes, NULL) == ERROR_SUCCESS) {
        for (UINT32 i = 0; i < path_count && count < cap; ++i) {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME src;
            memset(&src, 0, sizeof src);
            src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            src.header.size = sizeof src;
            src.header.adapterId = paths[i].sourceInfo.adapterId;
            src.header.id = paths[i].sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS) continue;

            DISPLAYCONFIG_TARGET_DEVICE_NAME tgt;
            memset(&tgt, 0, sizeof tgt);
            tgt.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
            tgt.header.size = sizeof tgt;
            tgt.header.adapterId = paths[i].targetInfo.adapterId;
            tgt.header.id = paths[i].targetInfo.id;
            if (DisplayConfigGetDeviceInfo(&tgt.header) != ERROR_SUCCESS) continue;

            display_name_map m;
            memset(&m, 0, sizeof m);
            wide_to_utf8(src.viewGdiDeviceName, m.gdi_name, sizeof m.gdi_name);
            wide_to_utf8(tgt.monitorFriendlyDeviceName, m.friendly_name, sizeof m.friendly_name);
            sysinfo_trim_spaces(m.friendly_name);
            if (!m.friendly_name[0] &&
                tgt.outputTechnology == DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INTERNAL) {
                snprintf(m.friendly_name, sizeof m.friendly_name, "Built-in Display");
            }
            if (m.gdi_name[0] && m.friendly_name[0]) {
                out[count++] = m;
            }
        }
    }
    free(paths);
    free(modes);
    return count;
}

typedef struct {
    sysinfo_snapshot *snap;
    const display_name_map *names;
    size_t name_count;
    PFN_GetDpiForMonitor get_dpi;
} monitor_enum_ctx;

static BOOL CALLBACK enum_monitor_cb(HMONITOR hmon, HDC hdc, LPRECT rect, LPARAM lparam) {
    (void)hdc;
    (void)rect;
    monitor_enum_ctx *ctx = (monitor_enum_ctx *)lparam;
    MONITORINFOEXW mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(hmon, (LPMONITORINFO)&mi)) return TRUE;

    sysinfo_display d;
    memset(&d, 0, sizeof d);
    wide_to_utf8(mi.szDevice, d.device_name, sizeof d.device_name);
    d.is_primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    d.scale_percent = 100;

    if (ctx->get_dpi) {
        UINT dx = 96, dy = 96;
        if (SUCCEEDED(ctx->get_dpi(hmon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) {
            d.scale_percent = (uint32_t)((dx * 100 + 48) / 96);
        }
    }

    DEVMODEW dm;
    memset(&dm, 0, sizeof dm);
    dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsExW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm, 0)) {
        d.width = (uint32_t)dm.dmPelsWidth;
        d.height = (uint32_t)dm.dmPelsHeight;
        d.refresh_hz = (uint32_t)dm.dmDisplayFrequency;
        d.bpp = (uint32_t)dm.dmBitsPerPel;
    } else {
        d.width = (uint32_t)(mi.rcMonitor.right - mi.rcMonitor.left);
        d.height = (uint32_t)(mi.rcMonitor.bottom - mi.rcMonitor.top);
    }

    for (size_t i = 0; i < ctx->name_count; ++i) {
        if (strcmp(ctx->names[i].gdi_name, d.device_name) == 0) {
            snprintf(d.name, sizeof d.name, "%s", ctx->names[i].friendly_name);
            break;
        }
    }
    if (!d.name[0]) {
        DISPLAY_DEVICEW dd;
        memset(&dd, 0, sizeof dd);
        dd.cb = sizeof dd;
        if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0) && dd.DeviceString[0]) {
            wide_to_utf8(dd.DeviceString, d.name, sizeof d.name);
        } else {
            snprintf(d.name, sizeof d.name, "%s", d.device_name[0] ? d.device_name : "Display");
        }
    }

    sysinfo_snapshot_push_display(ctx->snap, &d);
    return TRUE;
}

static void collect_displays(sysinfo_snapshot *snap) {
    display_name_map names[16];
    size_t name_count = query_friendly_display_names(names, 16);

    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    PFN_GetDpiForMonitor get_dpi = shcore
        ? (PFN_GetDpiForMonitor)(void *)GetProcAddress(shcore, "GetDpiForMonitor")
        : NULL;

    monitor_enum_ctx ctx = {
        .snap = snap,
        .names = names,
        .name_count = name_count,
        .get_dpi = get_dpi,
    };
    EnumDisplayMonitors(NULL, NULL, enum_monitor_cb, (LPARAM)&ctx);
    if (shcore) FreeLibrary(shcore);

    /* Ensure primary display is first */
    for (size_t i = 1; i < snap->display_count; ++i) {
        if (snap->displays[i].is_primary && !snap->displays[0].is_primary) {
            sysinfo_display tmp = snap->displays[0];
            snap->displays[0] = snap->displays[i];
            snap->displays[i] = tmp;
            break;
        }
    }
}

/* ---------------- Storage Collector (Volumes & Physical Disks) ---------------- */

static const char *bus_type_name(STORAGE_BUS_TYPE bus) {
    switch (bus) {
    case BusTypeScsi:        return "SCSI";
    case BusTypeAtapi:       return "ATAPI";
    case BusTypeAta:         return "ATA";
    case BusType1394:        return "FireWire";
    case BusTypeSsa:         return "SSA";
    case BusTypeFibre:       return "Fibre";
    case BusTypeUsb:         return "USB";
    case BusTypeRAID:        return "RAID";
    case BusTypeiScsi:       return "iSCSI";
    case BusTypeSas:         return "SAS";
    case BusTypeSata:        return "SATA";
    case BusTypeSd:          return "SD";
    case BusTypeMmc:         return "MMC";
    case BusTypeVirtual:     return "Virtual";
    case BusTypeFileBackedVirtual: return "Virtual";
    case BusTypeSpaces:      return "Storage Spaces";
    case BusTypeNvme:        return "NVMe";
    default:                 return "Unknown";
    }
}

static int query_volume_disk_index(wchar_t drive_letter) {
    wchar_t dev[16];
    swprintf(dev, 16, L"\\\\.\\%c:", drive_letter);
    HANDLE h = CreateFileW(dev, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;

    BYTE buf[sizeof(VOLUME_DISK_EXTENTS) + 4 * sizeof(DISK_EXTENT)];
    DWORD bytes = 0;
    int disk_idx = -1;
    if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
                        NULL, 0, buf, sizeof buf, &bytes, NULL)) {
        VOLUME_DISK_EXTENTS *vde = (VOLUME_DISK_EXTENTS *)buf;
        if (vde->NumberOfDiskExtents > 0) {
            disk_idx = (int)vde->Extents[0].DiskNumber;
        }
    }
    CloseHandle(h);
    return disk_idx;
}

static void collect_volumes(sysinfo_snapshot *snap) {
    wchar_t sys_dir[MAX_PATH] = { 0 };
    wchar_t sys_drive = L'C';
    if (GetSystemDirectoryW(sys_dir, MAX_PATH) >= 2 && sys_dir[1] == L':') {
        sys_drive = sys_dir[0];
    }

    wchar_t drives[512] = { 0 };
    DWORD len = GetLogicalDriveStringsW((DWORD)(sizeof drives / sizeof drives[0]) - 1, drives);
    if (len == 0) return;

    for (const wchar_t *p = drives; *p; p += wcslen(p) + 1) {
        UINT dtype = GetDriveTypeW(p);
        if (dtype == DRIVE_UNKNOWN || dtype == DRIVE_NO_ROOT_DIR) continue;

        sysinfo_volume v;
        memset(&v, 0, sizeof v);
        v.disk_index = -1;
        wide_to_utf8(p, v.root_path, sizeof v.root_path);
        v.is_system_drive = (towupper(p[0]) == towupper(sys_drive));

        ULARGE_INTEGER avail, total, free_bytes;
        if (!GetDiskFreeSpaceExW(p, &avail, &total, &free_bytes) || total.QuadPart == 0) {
            continue; /* Skip empty CD/card-reader slots */
        }
        v.total_bytes = total.QuadPart;
        v.free_bytes = free_bytes.QuadPart;
        v.used_bytes = v.total_bytes >= v.free_bytes ? (v.total_bytes - v.free_bytes) : 0;
        v.used_percent = v.total_bytes > 0
            ? (float)((double)v.used_bytes * 100.0 / (double)v.total_bytes) : 0.0f;

        wchar_t wlabel[64] = { 0 };
        wchar_t wfs[32] = { 0 };
        if (GetVolumeInformationW(p, wlabel, 64, NULL, NULL, NULL, wfs, 32)) {
            wide_to_utf8(wlabel, v.label, sizeof v.label);
            wide_to_utf8(wfs, v.filesystem, sizeof v.filesystem);
        }

        if (dtype == DRIVE_FIXED || dtype == DRIVE_REMOVABLE) {
            v.disk_index = query_volume_disk_index(p[0]);
        }

        sysinfo_snapshot_push_volume(snap, &v);
    }
}

static void copy_storage_string(const BYTE *base, DWORD total_len, DWORD offset,
                                char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (offset == 0 || offset >= total_len) return;
    size_t max_src = total_len - offset;
    size_t len = 0;
    while (len < max_src && base[offset + len] != '\0') ++len;
    size_t take = len < cap - 1 ? len : cap - 1;
    memcpy(out, base + offset, take);
    out[take] = '\0';
    sysinfo_trim_spaces(out);
}

static void collect_physical_disks(sysinfo_snapshot *snap) {
    HDEVINFO hinfo = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_DISK, NULL, NULL,
                                          DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hinfo == INVALID_HANDLE_VALUE) return;

    SP_DEVICE_INTERFACE_DATA ifdata;
    memset(&ifdata, 0, sizeof ifdata);
    ifdata.cbSize = sizeof ifdata;

    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(hinfo, NULL, &GUID_DEVINTERFACE_DISK, idx, &ifdata); ++idx) {
        DWORD req = 0;
        SetupDiGetDeviceInterfaceDetailW(hinfo, &ifdata, NULL, 0, &req, NULL);
        if (req == 0 || req > 4096) continue;

        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail = calloc(1, req);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        SP_DEVINFO_DATA devdata;
        memset(&devdata, 0, sizeof devdata);
        devdata.cbSize = sizeof devdata;

        if (!SetupDiGetDeviceInterfaceDetailW(hinfo, &ifdata, detail, req, NULL, &devdata)) {
            free(detail);
            continue;
        }

        HANDLE h = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            free(detail);
            continue;
        }

        sysinfo_disk dk;
        memset(&dk, 0, sizeof dk);
        dk.disk_index = (int)idx;

        {
            wchar_t wpnp[256] = { 0 };
            if (SetupDiGetDeviceInstanceIdW(hinfo, &devdata, wpnp,
                                            (DWORD)(sizeof wpnp / sizeof wpnp[0]), NULL)) {
                wide_to_utf8(wpnp, dk.pnp_instance_id, sizeof dk.pnp_instance_id);
            }
        }

        STORAGE_DEVICE_NUMBER sdn;
        DWORD bytes = 0;
        if (DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0,
                            &sdn, sizeof sdn, &bytes, NULL)) {
            dk.disk_index = (int)sdn.DeviceNumber;
        }

        /* StorageDeviceProperty works without admin rights */
        STORAGE_PROPERTY_QUERY spq;
        memset(&spq, 0, sizeof spq);
        spq.PropertyId = StorageDeviceProperty;
        spq.QueryType = PropertyStandardQuery;
        BYTE prop_buf[1024];
        memset(prop_buf, 0, sizeof prop_buf);
        STORAGE_BUS_TYPE bus = BusTypeUnknown;
        bool is_removable = false;
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &spq, sizeof spq,
                            prop_buf, sizeof prop_buf, &bytes, NULL) &&
            bytes >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
            const STORAGE_DEVICE_DESCRIPTOR *desc = (const STORAGE_DEVICE_DESCRIPTOR *)prop_buf;
            bus = desc->BusType;
            is_removable = desc->RemovableMedia != 0;
            snprintf(dk.bus_type, sizeof dk.bus_type, "%s", bus_type_name(bus));

            char prod[128] = { 0 };
            copy_storage_string(prop_buf, bytes, desc->VendorIdOffset, dk.vendor, sizeof dk.vendor);
            copy_storage_string(prop_buf, bytes, desc->ProductIdOffset, prod, sizeof prod);
            copy_storage_string(prop_buf, bytes, desc->ProductRevisionOffset, dk.firmware, sizeof dk.firmware);

            if (dk.vendor[0] && prod[0] && !sysinfo_str_contains_ci(prod, dk.vendor)) {
                snprintf(dk.model, sizeof dk.model, "%s %s", dk.vendor, prod);
            } else if (prod[0]) {
                snprintf(dk.model, sizeof dk.model, "%s", prod);
            } else if (dk.vendor[0]) {
                snprintf(dk.model, sizeof dk.model, "%s", dk.vendor);
            }
        }

        /* Fallback to SetupAPI FriendlyName if StorageDeviceProperty had no model */
        if (!dk.model[0]) {
            DEVPROPTYPE pt = 0;
            BYTE nbuf[512] = { 0 };
            DWORD nreq = 0;
            if (SetupDiGetDevicePropertyW(hinfo, &devdata, &DEVPKEY_Device_FriendlyName,
                                          &pt, nbuf, sizeof nbuf - sizeof(wchar_t), &nreq, 0) &&
                pt == DEVPROP_TYPE_STRING) {
                wide_to_utf8((const wchar_t *)nbuf, dk.model, sizeof dk.model);
                sysinfo_trim_spaces(dk.model);
            }
        }

        /* Seek penalty query for SSD vs HDD detection */
        bool has_seek_info = false;
        bool incurs_seek = false;
        memset(&spq, 0, sizeof spq);
        spq.PropertyId = StorageDeviceSeekPenaltyProperty;
        spq.QueryType = PropertyStandardQuery;
        DEVICE_SEEK_PENALTY_DESCRIPTOR seek_desc;
        memset(&seek_desc, 0, sizeof seek_desc);
        if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &spq, sizeof spq,
                            &seek_desc, sizeof seek_desc, &bytes, NULL) &&
            bytes >= sizeof seek_desc) {
            has_seek_info = true;
            incurs_seek = seek_desc.IncursSeekPenalty != 0;
        }

        if (bus == BusTypeNvme) {
            snprintf(dk.media_type, sizeof dk.media_type, "NVMe SSD");
        } else if (is_removable) {
            snprintf(dk.media_type, sizeof dk.media_type, "Removable");
        } else if (bus == BusTypeVirtual || bus == BusTypeFileBackedVirtual) {
            snprintf(dk.media_type, sizeof dk.media_type, "Virtual Disk");
        } else if (has_seek_info) {
            snprintf(dk.media_type, sizeof dk.media_type, !incurs_seek ? "SSD" : "HDD");
        } else if (sysinfo_str_contains_ci(dk.model, "SSD") || sysinfo_str_contains_ci(dk.model, "NVMe")) {
            snprintf(dk.media_type, sizeof dk.media_type, "SSD");
        } else {
            snprintf(dk.media_type, sizeof dk.media_type, "Disk");
        }

        /* Disk capacity: try DriveGeometryEx (works without admin), then LengthInfo with read handle, then sum volumes */
        DISK_GEOMETRY_EX geom;
        memset(&geom, 0, sizeof geom);
        if (DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0,
                            &geom, sizeof geom, &bytes, NULL) &&
            geom.DiskSize.QuadPart > 0) {
            dk.size_bytes = (uint64_t)geom.DiskSize.QuadPart;
        } else {
            HANDLE hread = CreateFileW(detail->DevicePath, GENERIC_READ,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       NULL, OPEN_EXISTING, 0, NULL);
            if (hread != INVALID_HANDLE_VALUE) {
                GET_LENGTH_INFORMATION gli;
                if (DeviceIoControl(hread, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0,
                                    &gli, sizeof gli, &bytes, NULL) &&
                    gli.Length.QuadPart > 0) {
                    dk.size_bytes = (uint64_t)gli.Length.QuadPart;
                }
                CloseHandle(hread);
            }
        }
        if (dk.size_bytes == 0) {
            uint64_t sum = 0;
            for (size_t vi = 0; vi < snap->volume_count; ++vi) {
                if (snap->volumes[vi].disk_index == dk.disk_index) {
                    sum += snap->volumes[vi].total_bytes;
                }
            }
            dk.size_bytes = sum;
        }

        CloseHandle(h);
        free(detail);

        if (dk.model[0] || dk.size_bytes > 0) {
            sysinfo_snapshot_push_disk(snap, &dk);
        }
    }

    SetupDiDestroyDeviceInfoList(hinfo);

    /* Sort physical disks by disk_index ascending */
    for (size_t i = 0; i < snap->disk_count; ++i) {
        for (size_t j = i + 1; j < snap->disk_count; ++j) {
            if (snap->disks[j].disk_index < snap->disks[i].disk_index) {
                sysinfo_disk tmp = snap->disks[i];
                snap->disks[i] = snap->disks[j];
                snap->disks[j] = tmp;
            }
        }
    }
}

/* ---------------- Network Adapters Collector ---------------- */

static bool format_sockaddr_ip(const SOCKADDR *sa, char *out, size_t cap) {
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

static bool is_virtual_adapter_desc(IFTYPE type, const char *desc, const char *friendly) {
    if (type == IF_TYPE_SOFTWARE_LOOPBACK || type == IF_TYPE_TUNNEL) return true;
    static const char *const k_virt[] = {
        "virtual", "hyper-v", "wsl", "vmware", "virtualbox", "vbox",
        "tap-", "wintun", "wireguard", "tailscale", "zerotier", "nordlynx",
        "npcap", "kernel debug", "wan miniport", "teredo", "6to4",
        "bluetooth device (personal area", "loopback", "openvpn", "cisco anyconnect"
    };
    for (size_t i = 0; i < sizeof k_virt / sizeof k_virt[0]; ++i) {
        if (sysinfo_str_contains_ci(desc, k_virt[i]) ||
            sysinfo_str_contains_ci(friendly, k_virt[i])) {
            return true;
        }
    }
    return false;
}

static void collect_network_adapters(sysinfo_snapshot *snap) {
    ULONG flags = GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_INCLUDE_GATEWAYS;
    ULONG buf_len = 64 * 1024;
    IP_ADAPTER_ADDRESSES *addrs = malloc(buf_len);
    if (!addrs) return;

    ULONG ret = GetAdaptersAddresses(AF_UNSPEC, flags, NULL, addrs, &buf_len);
    if (ret == ERROR_BUFFER_OVERFLOW && buf_len < 4 * 1024 * 1024) {
        free(addrs);
        addrs = malloc(buf_len);
        if (!addrs) return;
        ret = GetAdaptersAddresses(AF_UNSPEC, flags, NULL, addrs, &buf_len);
    }
    if (ret != NO_ERROR) {
        free(addrs);
        return;
    }

    for (IP_ADAPTER_ADDRESSES *aa = addrs; aa; aa = aa->Next) {
        if (aa->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;

        sysinfo_net_adapter a;
        memset(&a, 0, sizeof a);
        wide_to_utf8(aa->FriendlyName, a.friendly_name, sizeof a.friendly_name);
        wide_to_utf8(aa->Description, a.description, sizeof a.description);

        a.is_up = (aa->OperStatus == IfOperStatusUp);
        a.is_virtual = is_virtual_adapter_desc(aa->IfType, a.description, a.friendly_name);

        if (aa->IfType == IF_TYPE_IEEE80211) {
            snprintf(a.adapter_type, sizeof a.adapter_type, "Wi-Fi");
        } else if (aa->IfType == IF_TYPE_ETHERNET_CSMACD) {
            snprintf(a.adapter_type, sizeof a.adapter_type, a.is_virtual ? "Virtual Ethernet" : "Ethernet");
        } else if (aa->IfType == IF_TYPE_TUNNEL) {
            snprintf(a.adapter_type, sizeof a.adapter_type, "Tunnel");
        } else if (aa->IfType == IF_TYPE_PPP) {
            snprintf(a.adapter_type, sizeof a.adapter_type, "VPN / PPP");
        } else {
            snprintf(a.adapter_type, sizeof a.adapter_type, a.is_virtual ? "Virtual" : "Network");
        }

        if (aa->OperStatus == IfOperStatusUp) snprintf(a.status, sizeof a.status, "Connected");
        else if (aa->OperStatus == IfOperStatusDown) snprintf(a.status, sizeof a.status, "Disconnected");
        else snprintf(a.status, sizeof a.status, "Unavailable");

        uint64_t tx = aa->TransmitLinkSpeed;
        uint64_t rx = aa->ReceiveLinkSpeed;
        if (tx == (uint64_t)-1) tx = 0;
        if (rx == (uint64_t)-1) rx = 0;
        a.link_speed_bps = tx >= rx ? tx : rx;

        if (aa->PhysicalAddressLength == 6) {
            snprintf(a.mac_address, sizeof a.mac_address, "%02X:%02X:%02X:%02X:%02X:%02X",
                     aa->PhysicalAddress[0], aa->PhysicalAddress[1], aa->PhysicalAddress[2],
                     aa->PhysicalAddress[3], aa->PhysicalAddress[4], aa->PhysicalAddress[5]);
        }

        /* Unicast IPs */
        char ipv6_link_local[96] = { 0 };
        for (IP_ADAPTER_UNICAST_ADDRESS *ua = aa->FirstUnicastAddress; ua; ua = ua->Next) {
            char ip[96];
            if (!format_sockaddr_ip(ua->Address.lpSockaddr, ip, sizeof ip)) continue;
            if (ua->Address.lpSockaddr->sa_family == AF_INET) {
                if (!a.ipv4[0]) {
                    snprintf(a.ipv4, sizeof a.ipv4, "%s/%u", ip, (unsigned)ua->OnLinkPrefixLength);
                }
            } else if (ua->Address.lpSockaddr->sa_family == AF_INET6) {
                if (strncmp(ip, "fe80:", 5) == 0) {
                    if (!ipv6_link_local[0]) snprintf(ipv6_link_local, sizeof ipv6_link_local, "%s", ip);
                } else if (!a.ipv6[0]) {
                    snprintf(a.ipv6, sizeof a.ipv6, "%s", ip);
                }
            }
        }
        if (!a.ipv6[0] && ipv6_link_local[0]) {
            snprintf(a.ipv6, sizeof a.ipv6, "%s", ipv6_link_local);
        }

        /* Default Gateway (prefer IPv4) */
        for (IP_ADAPTER_GATEWAY_ADDRESS_LH *gw = aa->FirstGatewayAddress; gw; gw = gw->Next) {
            char ip[64];
            if (!format_sockaddr_ip(gw->Address.lpSockaddr, ip, sizeof ip)) continue;
            if (gw->Address.lpSockaddr->sa_family == AF_INET) {
                snprintf(a.gateway, sizeof a.gateway, "%s", ip);
                break;
            } else if (!a.gateway[0]) {
                snprintf(a.gateway, sizeof a.gateway, "%s", ip);
            }
        }

        /* DNS Servers (up to 3, preferring IPv4 and skipping Windows fec0 site-local placeholders) */
        int dns_added = 0;
        for (IP_ADAPTER_DNS_SERVER_ADDRESS *dns = aa->FirstDnsServerAddress;
             dns && dns_added < 3; dns = dns->Next) {
            char ip[64];
            if (!format_sockaddr_ip(dns->Address.lpSockaddr, ip, sizeof ip)) continue;
            if (strncmp(ip, "fec0:", 5) == 0) continue;
            if (sysinfo_str_contains_ci(a.dns_servers, ip)) continue;
            append_csv(a.dns_servers, sizeof a.dns_servers, ip);
            dns_added++;
        }

        sysinfo_snapshot_push_adapter(snap, &a);
    }

    free(addrs);

    /* Sort: physical connected -> virtual connected -> physical disconnected -> virtual disconnected */
    for (size_t i = 0; i < snap->adapter_count; ++i) {
        for (size_t j = i + 1; j < snap->adapter_count; ++j) {
            const sysinfo_net_adapter *ai = &snap->adapters[i];
            const sysinfo_net_adapter *aj = &snap->adapters[j];
            int ri = (ai->is_up ? 0 : 2) + (ai->is_virtual ? 1 : 0);
            int rj = (aj->is_up ? 0 : 2) + (aj->is_virtual ? 1 : 0);
            if (rj < ri) {
                sysinfo_net_adapter tmp = snap->adapters[i];
                snap->adapters[i] = snap->adapters[j];
                snap->adapters[j] = tmp;
            }
        }
    }
}

/* ---------------- Power & Battery Collector ---------------- */

static void query_battery_string_ioctl(HANDLE hbat, ULONG tag,
                                       BATTERY_QUERY_INFORMATION_LEVEL level,
                                       char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';

    BATTERY_QUERY_INFORMATION bqi;
    memset(&bqi, 0, sizeof bqi);
    bqi.BatteryTag = tag;
    bqi.InformationLevel = level;

    wchar_t wbuf[256];
    memset(wbuf, 0, sizeof wbuf);
    DWORD ret = 0;
    if (DeviceIoControl(hbat, IOCTL_BATTERY_QUERY_INFORMATION,
                        &bqi, sizeof bqi,
                        wbuf, sizeof wbuf - sizeof(wchar_t),
                        &ret, NULL) && ret >= sizeof(wchar_t)) {
        wbuf[(sizeof wbuf / sizeof wbuf[0]) - 1] = L'\0';
        wide_to_utf8(wbuf, out, cap);
        sysinfo_trim_spaces(out);
    }
}

static void collect_battery_health_ioctl(sysinfo_power *pwr) {
    HDEVINFO hdev = SetupDiGetClassDevsW(&GUID_DEVCLASS_BATTERY, NULL, NULL,
                                         DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hdev == INVALID_HANDLE_VALUE) return;

    uint64_t sum_design = 0;
    uint64_t sum_full = 0;
    bool any_relative = false;
    bool found_system_bat = false;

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

        found_system_bat = true;
        if ((bi.Capabilities & BATTERY_CAPACITY_RELATIVE) != 0) {
            any_relative = true;
        }
        if (bi.DesignedCapacity != BATTERY_UNKNOWN_CAPACITY) {
            sum_design += (uint64_t)bi.DesignedCapacity;
        }
        if (bi.FullChargedCapacity != BATTERY_UNKNOWN_CAPACITY) {
            sum_full += (uint64_t)bi.FullChargedCapacity;
        }
        if (bi.CycleCount > pwr->cycle_count) {
            pwr->cycle_count = (uint32_t)bi.CycleCount;
        }
        if (!pwr->battery_chemistry[0]) {
            char chem[5] = { 0 };
            memcpy(chem, bi.Chemistry, 4);
            chem[4] = '\0';
            sysinfo_format_battery_chemistry(chem, pwr->battery_chemistry, sizeof pwr->battery_chemistry);
        }
        if (!pwr->battery_name[0]) {
            query_battery_string_ioctl(hbat, tag, BatteryDeviceName,
                                       pwr->battery_name, sizeof pwr->battery_name);
        }

        CloseHandle(hbat);
    }

    SetupDiDestroyDeviceInfoList(hdev);

    if (found_system_bat) {
        pwr->has_battery = true;
    }
    if (!any_relative && sum_design > 0 && sum_full > 0) {
        pwr->design_capacity_mwh = sum_design > UINT32_MAX ? UINT32_MAX : (uint32_t)sum_design;
        pwr->full_charge_capacity_mwh = sum_full > UINT32_MAX ? UINT32_MAX : (uint32_t)sum_full;
        sysinfo_compute_battery_health(pwr);
    }
}

static void collect_power_info(sysinfo_power *pwr) {
    snprintf(pwr->power_plan, sizeof pwr->power_plan, "Unknown");
    GUID *active_scheme = NULL;
    if (PowerGetActiveScheme(NULL, &active_scheme) == ERROR_SUCCESS && active_scheme) {
        DWORD sz = 0;
        if (PowerReadFriendlyName(NULL, active_scheme, NULL, NULL, NULL, &sz) == ERROR_SUCCESS &&
            sz > 0 && sz < 1024) {
            BYTE *buf = calloc(1, sz + sizeof(wchar_t));
            if (buf && PowerReadFriendlyName(NULL, active_scheme, NULL, NULL, buf, &sz) == ERROR_SUCCESS) {
                wide_to_utf8((const wchar_t *)buf, pwr->power_plan, sizeof pwr->power_plan);
            }
            free(buf);
        }
        LocalFree(active_scheme);
    }

    SYSTEM_POWER_STATUS sps;
    if (GetSystemPowerStatus(&sps)) {
        pwr->has_battery = (sps.BatteryFlag != 128 && sps.BatteryFlag != 255);
        pwr->on_ac_power = (sps.ACLineStatus == 1);
        pwr->is_charging = (sps.BatteryFlag & 8) != 0;
        pwr->battery_percent = (sps.BatteryLifePercent <= 100) ? (int)sps.BatteryLifePercent : -1;

        if (!pwr->has_battery) {
            snprintf(pwr->status_text, sizeof pwr->status_text, "AC Power (No battery)");
        } else if (pwr->is_charging) {
            snprintf(pwr->status_text, sizeof pwr->status_text, "Charging");
        } else if (pwr->on_ac_power) {
            snprintf(pwr->status_text, sizeof pwr->status_text,
                     pwr->battery_percent >= 99 ? "Fully charged" : "Plugged in");
        } else {
            snprintf(pwr->status_text, sizeof pwr->status_text, "On battery");
        }
    }

    collect_battery_health_ioctl(pwr);
}

/* ---------------- Full Scan Worker ---------------- */

static void run_full_scan(sysinfo_snapshot *out) {
    sysinfo_snapshot_init(out);
    format_local_time(time(NULL), out->collected_at, sizeof out->collected_at, true);

    collect_os_info(&out->os);
    collect_cpu_info(&out->cpu);
    collect_board_and_memory(&out->board, &out->memory);
    collect_gpus(out);
    collect_displays(out);
    collect_volumes(out);
    collect_physical_disks(out);
    collect_network_adapters(out);
    collect_power_info(&out->power);
}

static void apply_thermal_to_snapshot(sysinfo_snapshot *snap, const sysinfo_thermal_reading *tr) {
    if (!snap || !tr) return;
    snap->cpu.has_temp = tr->has_cpu_temp;
    snap->cpu.temp_c = tr->cpu_temp_c;
    snprintf(snap->cpu.temp_source, sizeof snap->cpu.temp_source, "%s", tr->cpu_source);

    for (size_t i = 0; i < snap->gpu_count && (int)i < tr->gpu_count && i < SYSINFO_MAX_GPU_TEMPS; ++i) {
        snap->gpus[i].has_temp = tr->gpu_has_temp[i];
        snap->gpus[i].temp_c = tr->gpu_temp_c[i];
        snprintf(snap->gpus[i].temp_source, sizeof snap->gpus[i].temp_source, "%s", tr->gpu_source[i]);
    }

    for (size_t i = 0; i < snap->disk_count; ++i) {
        snap->disks[i].has_temp = false;
        snap->disks[i].temp_c = 0.0f;
        snap->disks[i].temp_source[0] = '\0';
        for (int ti = 0; ti < tr->disks.count && ti < SYSINFO_MAX_DISK_TEMPS; ++ti) {
            if (tr->disks.index[ti] == snap->disks[i].disk_index && tr->disks.has_temp[ti]) {
                snap->disks[i].has_temp = true;
                snap->disks[i].temp_c = tr->disks.temp_c[ti];
                snprintf(snap->disks[i].temp_source, sizeof snap->disks[i].temp_source,
                         "%s", tr->disks.source[ti]);
                break;
            }
        }
    }
}

static DWORD WINAPI scan_worker_proc(LPVOID param) {
    sysinfo_service *s = (sysinfo_service *)param;
    sysinfo_thermal_ctx *thermal = sysinfo_thermal_create();
    uint64_t last_disk_temp_ms = 0;

    for (;;) {
        WaitForSingleObject(s->ev_scan, INFINITE);

        lock_svc(s);
        if (s->shutdown) {
            unlock_svc(s);
            break;
        }
        bool do_scan = s->scan_requested;
        bool do_temp = s->temp_requested;
        bool do_install = s->install_pawnio_requested;
        s->scan_requested = false;
        s->temp_requested = false;
        s->install_pawnio_requested = false;
        if (do_scan) {
            s->busy = true;
        }
        if (do_install) {
            s->pawnio_installing = true;
        }
        sysinfo_gpu temp_gpus[SYSINFO_MAX_GPU_TEMPS];
        size_t temp_gpu_count = 0;
        sysinfo_disk temp_disks[SYSINFO_MAX_DISK_TEMPS];
        size_t temp_disk_count = 0;
        if ((!do_scan && (do_temp || do_install)) && s->loaded) {
            temp_gpu_count = s->snapshot.gpu_count < SYSINFO_MAX_GPU_TEMPS
                ? s->snapshot.gpu_count : SYSINFO_MAX_GPU_TEMPS;
            if (temp_gpu_count > 0) {
                memcpy(temp_gpus, s->snapshot.gpus, temp_gpu_count * sizeof(sysinfo_gpu));
            }
            temp_disk_count = s->snapshot.disk_count < SYSINFO_MAX_DISK_TEMPS
                ? s->snapshot.disk_count : SYSINFO_MAX_DISK_TEMPS;
            if (temp_disk_count > 0) {
                memcpy(temp_disks, s->snapshot.disks, temp_disk_count * sizeof(sysinfo_disk));
            }
        }
        unlock_svc(s);

        if (do_install) {
            char ierr[160] = { 0 };
            bool ok = sysinfo_pawnio_install_blocking(ierr, sizeof ierr);

            sysinfo_thermal_reading reading;
            memset(&reading, 0, sizeof reading);
            if (thermal) {
                sysinfo_thermal_reset_probes(thermal);
                sysinfo_thermal_sample(thermal, temp_gpus, temp_gpu_count,
                                       temp_disks, temp_disk_count, true, &reading);
                last_disk_temp_ms = GetTickCount64();
            }

            lock_svc(s);
            s->pawnio_installing = false;
            s->pawnio_result_ready = true;
            s->pawnio_result_ok = ok;
            snprintf(s->pawnio_result_error, sizeof s->pawnio_result_error, "%s", ierr);
            if (!s->shutdown) {
                s->latest_thermal = reading;
                apply_thermal_to_snapshot(&s->snapshot, &reading);
                s->generation++;
            }
            unlock_svc(s);
        } else if (do_scan) {
            sysinfo_snapshot next;
            run_full_scan(&next);

            sysinfo_thermal_reading reading;
            memset(&reading, 0, sizeof reading);
            if (thermal) {
                sysinfo_thermal_reset_probes(thermal);
                sysinfo_thermal_sample(thermal, next.gpus, next.gpu_count,
                                       next.disks, next.disk_count, true, &reading);
                last_disk_temp_ms = GetTickCount64();
                apply_thermal_to_snapshot(&next, &reading);
            }

            lock_svc(s);
            bool stopping = s->shutdown;
            if (!stopping) {
                sysinfo_snapshot_free(&s->snapshot);
                s->snapshot = next;
                s->latest_thermal = reading;
                s->logical_cpu_count = next.cpu.logical_processors;
                s->loaded = true;
                s->generation++;
                s->busy = false;
            } else {
                sysinfo_snapshot_free(&next);
                s->busy = false;
            }
            unlock_svc(s);
            if (stopping) break;
        } else if (do_temp && thermal) {
            uint64_t now_ms = GetTickCount64();
            bool poll_disks = (last_disk_temp_ms == 0 || (now_ms - last_disk_temp_ms) >= 5000ULL);
            sysinfo_thermal_reading reading;
            sysinfo_thermal_sample(thermal, temp_gpus, temp_gpu_count,
                                   temp_disks, temp_disk_count, poll_disks, &reading);
            if (poll_disks) last_disk_temp_ms = now_ms;
            lock_svc(s);
            if (!s->shutdown) {
                s->latest_thermal = reading;
            }
            unlock_svc(s);
        }
    }

    sysinfo_thermal_destroy(thermal);
    return 0;
}

/* ---------------- Public API ---------------- */

sysinfo_service *sysinfo_service_create(void) {
    sysinfo_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    InitializeCriticalSection(&s->mu);
    sysinfo_snapshot_init(&s->snapshot);

    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    s->logical_cpu_count = si.dwNumberOfProcessors ? si.dwNumberOfProcessors : 1;

    FILETIME idle, kernel, user;
    if (GetSystemTimes(&idle, &kernel, &user)) {
        s->prev_idle = filetime_to_u64(idle);
        s->prev_kernel = filetime_to_u64(kernel);
        s->prev_user = filetime_to_u64(user);
        s->has_cpu_baseline = true;
    }

    s->ev_scan = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_scan) {
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_scan = CreateThread(NULL, 0, scan_worker_proc, s, 0, NULL);
    if (!s->th_scan) {
        CloseHandle(s->ev_scan);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }
    return s;
}

void sysinfo_service_destroy(sysinfo_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->shutdown = true;
    unlock_svc(svc);

    if (svc->ev_scan) SetEvent(svc->ev_scan);
    if (svc->th_scan) {
        WaitForSingleObject(svc->th_scan, 5000);
        CloseHandle(svc->th_scan);
    }
    if (svc->ev_scan) CloseHandle(svc->ev_scan);

    sysinfo_snapshot_free(&svc->snapshot);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void sysinfo_service_request_scan(sysinfo_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->scan_requested = true;
    svc->busy = true;
    unlock_svc(svc);
    SetEvent(svc->ev_scan);
}

void sysinfo_service_scan_sync(sysinfo_service *svc) {
    if (!svc) return;
    sysinfo_snapshot next;
    run_full_scan(&next);

    sysinfo_thermal_reading reading;
    memset(&reading, 0, sizeof reading);
    sysinfo_thermal_ctx *thermal = sysinfo_thermal_create();
    if (thermal) {
        sysinfo_thermal_sample(thermal, next.gpus, next.gpu_count,
                               next.disks, next.disk_count, true, &reading);
        apply_thermal_to_snapshot(&next, &reading);
        sysinfo_thermal_destroy(thermal);
    }

    lock_svc(svc);
    sysinfo_snapshot_free(&svc->snapshot);
    svc->snapshot = next;
    svc->latest_thermal = reading;
    svc->logical_cpu_count = next.cpu.logical_processors;
    svc->loaded = true;
    svc->busy = false;
    svc->generation++;
    unlock_svc(svc);
}

void sysinfo_service_request_temp_refresh(sysinfo_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    if (!svc->shutdown && svc->loaded && !svc->busy && !svc->pawnio_installing) {
        svc->temp_requested = true;
        SetEvent(svc->ev_scan);
    }
    unlock_svc(svc);
}

void sysinfo_service_request_install_pawnio(sysinfo_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    if (!svc->shutdown && !svc->pawnio_installing) {
        svc->install_pawnio_requested = true;
        svc->pawnio_installing = true;
        SetEvent(svc->ev_scan);
    }
    unlock_svc(svc);
}

bool sysinfo_service_pop_pawnio_result(sysinfo_service *svc, bool *ok_out,
                                       char *err_out, size_t err_cap) {
    if (!svc) return false;
    lock_svc(svc);
    bool ready = svc->pawnio_result_ready;
    if (ready) {
        svc->pawnio_result_ready = false;
        if (ok_out) *ok_out = svc->pawnio_result_ok;
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "%s", svc->pawnio_result_error);
        }
    }
    unlock_svc(svc);
    return ready;
}

void sysinfo_service_get_status(sysinfo_service *svc, sysinfo_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!svc) return;
    lock_svc(svc);
    out->busy = svc->busy;
    out->loaded = svc->loaded;
    out->generation = svc->generation;
    out->pawnio_status = svc->latest_thermal.pawnio_status;
    out->pawnio_installing = svc->pawnio_installing;
    unlock_svc(svc);
}

bool sysinfo_service_copy_snapshot(sysinfo_service *svc, sysinfo_snapshot *dst) {
    if (!svc || !dst) return false;
    lock_svc(svc);
    bool ok = sysinfo_snapshot_copy(dst, &svc->snapshot);
    unlock_svc(svc);
    return ok;
}

void sysinfo_service_sample_telemetry(sysinfo_service *svc, sysinfo_telemetry *out) {
    if (!svc || !out) return;

    /* CPU load via GetSystemTimes delta */
    FILETIME idle_ft, kernel_ft, user_ft;
    if (GetSystemTimes(&idle_ft, &kernel_ft, &user_ft)) {
        uint64_t idle = filetime_to_u64(idle_ft);
        uint64_t kernel = filetime_to_u64(kernel_ft);
        uint64_t user = filetime_to_u64(user_ft);
        if (svc->has_cpu_baseline) {
            uint64_t d_idle = idle >= svc->prev_idle ? (idle - svc->prev_idle) : 0;
            uint64_t d_kernel = kernel >= svc->prev_kernel ? (kernel - svc->prev_kernel) : 0;
            uint64_t d_user = user >= svc->prev_user ? (user - svc->prev_user) : 0;
            uint64_t total = d_kernel + d_user;
            if (total > 0) {
                uint64_t busy = total >= d_idle ? (total - d_idle) : 0;
                float pct = (float)((double)busy * 100.0 / (double)total);
                if (pct < 0.0f) pct = 0.0f;
                if (pct > 100.0f) pct = 100.0f;
                out->cpu_load_percent = pct;
            }
        }
        svc->prev_idle = idle;
        svc->prev_kernel = kernel;
        svc->prev_user = user;
        svc->has_cpu_baseline = true;
    }

    lock_svc(svc);
    uint32_t logical = svc->logical_cpu_count ? svc->logical_cpu_count : 1;
    unlock_svc(svc);
    uint32_t cur_mhz = query_cpu_clock_mhz(logical, NULL);
    if (cur_mhz > 0) out->cpu_current_mhz = cur_mhz;

    /* Live Memory */
    MEMORYSTATUSEX ms;
    memset(&ms, 0, sizeof ms);
    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) {
        out->mem_total_bytes = ms.ullTotalPhys;
        out->mem_used_bytes = ms.ullTotalPhys >= ms.ullAvailPhys ? (ms.ullTotalPhys - ms.ullAvailPhys) : 0;
        out->mem_load_percent = ms.ullTotalPhys > 0
            ? (float)((double)out->mem_used_bytes * 100.0 / (double)ms.ullTotalPhys)
            : (float)ms.dwMemoryLoad;
    }

    /* Uptime */
    out->uptime_seconds = GetTickCount64() / 1000ULL;

    /* Battery percentage */
    SYSTEM_POWER_STATUS sps;
    if (GetSystemPowerStatus(&sps)) {
        out->battery_percent = (sps.BatteryLifePercent <= 100) ? (int)sps.BatteryLifePercent : -1;
    }

    /* Copy latest asynchronously sampled CPU, GPU, and storage temperatures */
    lock_svc(svc);
    sysinfo_thermal_reading tr = svc->latest_thermal;
    unlock_svc(svc);

    out->has_cpu_temp = tr.has_cpu_temp;
    out->cpu_temp_c = tr.cpu_temp_c;
    out->gpu_temp_count = tr.gpu_count;
    for (int i = 0; i < tr.gpu_count && i < SYSINFO_MAX_GPU_TEMPS; ++i) {
        out->gpu_has_temp[i] = tr.gpu_has_temp[i];
        out->gpu_temp_c[i] = tr.gpu_temp_c[i];
    }
    out->disk_temp_count = tr.disks.count;
    for (int i = 0; i < tr.disks.count && i < SYSINFO_MAX_DISK_TEMPS; ++i) {
        out->disk_temp_index[i] = tr.disks.index[i];
        out->disk_has_temp[i] = tr.disks.has_temp[i];
        out->disk_temp_c[i] = tr.disks.temp_c[i];
    }

    /* Seed 2 points on very first sample so charts render smoothly right away */
    if (!out->valid && out->history_count == 0) {
        sysinfo_telemetry_push_sample(out, out->cpu_load_percent);
    }
    sysinfo_telemetry_push_sample(out, out->cpu_load_percent);
    out->valid = true;
}

bool sysinfo_write_utf8_file(const char *utf8_path, const char *content) {
    if (!utf8_path || !utf8_path[0] || !content) return false;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, NULL, 0);
    if (wlen <= 0) return false;
    wchar_t *wpath = malloc((size_t)wlen * sizeof(wchar_t));
    if (!wpath) return false;
    if (MultiByteToWideChar(CP_UTF8, 0, utf8_path, -1, wpath, wlen) <= 0) {
        free(wpath);
        return false;
    }
    FILE *fp = _wfopen(wpath, L"wb");
    free(wpath);
    if (!fp) return false;
    size_t len = strlen(content);
    bool ok = (len == 0) || (fwrite(content, 1, len, fp) == len);
    if (fclose(fp) != 0) ok = false;
    return ok;
}
