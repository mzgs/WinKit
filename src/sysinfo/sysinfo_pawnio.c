#define WIN32_LEAN_AND_MEAN
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0602
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif

#include <windows.h>
#include <shellapi.h>

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
#define PAWNIO_HAVE_X86_CPUID 1
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
#include <cpuid.h>
#define PAWNIO_HAVE_X86_CPUID 1
#else
#define PAWNIO_HAVE_X86_CPUID 0
#endif

#include "sysinfo_pawnio.h"
#include "pawnio_modules.h"
#include "app_log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Official PawnIOLib.dll C API (STDAPICALLTYPE = __stdcall / WINAPI) */
typedef HRESULT (WINAPI *PFN_pawnio_open)(PHANDLE);
typedef HRESULT (WINAPI *PFN_pawnio_load)(HANDLE, const UCHAR *, SIZE_T);
typedef HRESULT (WINAPI *PFN_pawnio_execute)(HANDLE, PCSTR, const ULONG64 *, SIZE_T,
                                             PULONG64, SIZE_T, PSIZE_T);
typedef HRESULT (WINAPI *PFN_pawnio_close)(HANDLE);

enum {
    CPU_VENDOR_OTHER = 0,
    CPU_VENDOR_INTEL,
    CPU_VENDOR_AMD,
};

enum {
    MSR_IA32_THERM_STATUS         = 0x0000019Cu,
    MSR_IA32_TEMPERATURE_TARGET   = 0x000001A2u,
    MSR_IA32_PACKAGE_THERM_STATUS = 0x000001B1u,
    AMD_SMN_THM_TCON_CUR_TMP      = 0x00059800u,
};

typedef struct {
    char key[5];
    char type[5];
    uint8_t data_len;
    bool valid;
} cached_smc_key;

struct sysinfo_pawnio_ctx {
    bool probed;
    sysinfo_pawnio_status status;

    HMODULE dll;
    PFN_pawnio_open fn_open;
    PFN_pawnio_load fn_load;
    PFN_pawnio_execute fn_execute;
    PFN_pawnio_close fn_close;

    int cpu_vendor;
    bool is_x64;
    bool is_apple;

    /* Intel MSR */
    HANDLE h_intel;
    bool intel_has_pkg_therm;
    bool intel_has_dts;
    uint32_t intel_tjmax;

    /* AMD Family 17h-1Ah SMN */
    HANDLE h_amd;
    float amd_tdie_offset_c;
    HANDLE pci_mutex;

    /* Apple T2 SMC */
    HANDLE h_smc;
    bool smc_keys_probed;
    cached_smc_key smc_gpu_key;
    cached_smc_key smc_cpu_key;
};

/* ---------------- Pure Temperature Decoders ---------------- */

uint32_t sysinfo_decode_intel_tjmax(uint64_t temp_target_msr) {
    uint32_t t = (uint32_t)((temp_target_msr >> 16) & 0xFFu);
    return (t >= 50u && t <= 125u) ? t : 100u;
}

bool sysinfo_decode_intel_msr_temp(uint64_t therm_status_msr, uint32_t tjmax,
                                   bool require_valid_bit, float *temp_c_out) {
    if (!temp_c_out) return false;
    if (require_valid_bit && !(therm_status_msr & (1ULL << 31))) {
        return false;
    }
    if (tjmax < 50u || tjmax > 125u) tjmax = 100u;
    uint32_t readout = (uint32_t)((therm_status_msr >> 16) & 0x7Fu);
    float c = (float)((int)tjmax - (int)readout);
    if (!sysinfo_is_valid_temp_c(c)) return false;
    *temp_c_out = c;
    return true;
}

bool sysinfo_decode_amd_smn_temp(uint32_t smn_val, float tdie_offset_c, float *temp_c_out) {
    if (!temp_c_out) return false;
    float tctl = (float)((smn_val >> 21) & 0x7FFu) * 0.125f;
    if ((smn_val & (1u << 19)) != 0) {
        tctl -= 49.0f;
    }
    float c = tctl - tdie_offset_c;
    if (!sysinfo_is_valid_temp_c(c)) return false;
    *temp_c_out = c;
    return true;
}

bool sysinfo_decode_apple_smc_temp(const char type_code[4], const uint8_t *bytes,
                                   size_t len, float *temp_c_out) {
    if (!type_code || !bytes || !temp_c_out) return false;
    float c = 0.0f;

    if ((memcmp(type_code, "flt ", 4) == 0 || memcmp(type_code, " tlf", 4) == 0) && len >= 4) {
        float le = 0.0f;
        memcpy(&le, bytes, 4);
        if (sysinfo_is_valid_temp_c(le)) {
            *temp_c_out = le;
            return true;
        }
        uint8_t rev[4] = { bytes[3], bytes[2], bytes[1], bytes[0] };
        float be = 0.0f;
        memcpy(&be, rev, 4);
        if (sysinfo_is_valid_temp_c(be)) {
            *temp_c_out = be;
            return true;
        }
        return false;
    }
    if ((memcmp(type_code, "sp78", 4) == 0 || memcmp(type_code, "87ps", 4) == 0) && len >= 2) {
        int16_t raw = (int16_t)(((uint16_t)bytes[0] << 8) | (uint16_t)bytes[1]);
        c = (float)raw / 256.0f;
        if (!sysinfo_is_valid_temp_c(c)) return false;
        *temp_c_out = c;
        return true;
    }
    if ((memcmp(type_code, "fpe2", 4) == 0 || memcmp(type_code, "2epf", 4) == 0) && len >= 2) {
        uint16_t raw = (uint16_t)(((uint16_t)bytes[0] << 8) | (uint16_t)bytes[1]);
        c = (float)raw / 4.0f;
        if (!sysinfo_is_valid_temp_c(c)) return false;
        *temp_c_out = c;
        return true;
    }
    return false;
}

/* ---------------- Hardware Detection Helpers ---------------- */

#if PAWNIO_HAVE_X86_CPUID
static void pawnio_cpuid(int leaf, int subleaf, int regs[4]) {
#if defined(_MSC_VER)
    __cpuidex(regs, leaf, subleaf);
#else
    unsigned int a = 0, b = 0, c = 0, d = 0;
    __cpuid_count((unsigned int)leaf, (unsigned int)subleaf, a, b, c, d);
    regs[0] = (int)a; regs[1] = (int)b; regs[2] = (int)c; regs[3] = (int)d;
#endif
}
#endif

static bool read_reg_wstr(HKEY root, const wchar_t *subkey, const wchar_t *val_name,
                          wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = L'\0';
    HKEY key = NULL;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    DWORD type = 0;
    DWORD bytes = (DWORD)((cap - 1) * sizeof(wchar_t));
    LONG r = RegQueryValueExW(key, val_name, NULL, &type, (LPBYTE)out, &bytes);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        out[0] = L'\0';
        return false;
    }
    out[cap - 1] = L'\0';
    return out[0] != L'\0';
}

static float detect_amd_tdie_offset(void) {
    wchar_t wbrand[160] = { 0 };
    if (!read_reg_wstr(HKEY_LOCAL_MACHINE,
                       L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                       L"ProcessorNameString", wbrand, sizeof wbrand / sizeof wbrand[0])) {
        return 0.0f;
    }
    char brand[160] = { 0 };
    WideCharToMultiByte(CP_UTF8, 0, wbrand, -1, brand, (int)sizeof brand, NULL, NULL);
    if (sysinfo_str_contains_ci(brand, "1600X") ||
        sysinfo_str_contains_ci(brand, "1700X") ||
        sysinfo_str_contains_ci(brand, "1800X")) {
        return 20.0f;
    }
    if (sysinfo_str_contains_ci(brand, "2700X")) {
        return 10.0f;
    }
    if (sysinfo_str_contains_ci(brand, "Threadripper 19") ||
        sysinfo_str_contains_ci(brand, "Threadripper 29")) {
        return 27.0f;
    }
    return 0.0f;
}

static void detect_host_caps(sysinfo_pawnio_ctx *ctx) {
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    ctx->is_x64 = (si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64);

    wchar_t mfr[128] = { 0 };
    if (read_reg_wstr(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS",
                      L"SystemManufacturer", mfr, sizeof mfr / sizeof mfr[0])) {
        ctx->is_apple = (wcsstr(mfr, L"Apple") != NULL);
    }

#if PAWNIO_HAVE_X86_CPUID
    int r0[4] = { 0 };
    pawnio_cpuid(0, 0, r0);
    char vendor[13];
    memcpy(vendor + 0, &r0[1], 4);
    memcpy(vendor + 4, &r0[3], 4);
    memcpy(vendor + 8, &r0[2], 4);
    vendor[12] = '\0';

    if (strcmp(vendor, "GenuineIntel") == 0) {
        ctx->cpu_vendor = CPU_VENDOR_INTEL;
        if (r0[0] >= 6) {
            int r6[4] = { 0 };
            pawnio_cpuid(6, 0, r6);
            ctx->intel_has_dts = (r6[0] & (1 << 0)) != 0;
            ctx->intel_has_pkg_therm = (r6[0] & (1 << 6)) != 0;
        }
    } else if (strcmp(vendor, "AuthenticAMD") == 0) {
        ctx->cpu_vendor = CPU_VENDOR_AMD;
        ctx->amd_tdie_offset_c = detect_amd_tdie_offset();
    }
#endif
}

/* ---------------- PawnIOLib.dll Loader ---------------- */

static HMODULE load_pawnio_dll(void) {
    wchar_t dir[MAX_PATH] = { 0 };
    wchar_t path[MAX_PATH + 64] = { 0 };

    if (read_reg_wstr(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PawnIO",
                      L"InstallLocation", dir, MAX_PATH) ||
        read_reg_wstr(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PawnIO",
                      L"InstallLocation", dir, MAX_PATH)) {
        size_t len = wcslen(dir);
        while (len > 0 && (dir[len - 1] == L'\\' || dir[len - 1] == L'/')) dir[--len] = L'\0';
        swprintf(path, sizeof path / sizeof path[0], L"%ls\\PawnIOLib.dll", dir);
        HMODULE m = LoadLibraryW(path);
        if (m) return m;
    }

    if (GetEnvironmentVariableW(L"ProgramFiles", dir, MAX_PATH) > 0) {
        swprintf(path, sizeof path / sizeof path[0], L"%ls\\PawnIO\\PawnIOLib.dll", dir);
        HMODULE m = LoadLibraryW(path);
        if (m) return m;
    }

    return LoadLibraryW(L"PawnIOLib.dll");
}

static bool pawnio_open_and_load(sysinfo_pawnio_ctx *ctx, const unsigned char *blob, size_t blob_len,
                                 HANDLE *handle_out) {
    *handle_out = NULL;
    if (!ctx || !ctx->fn_open || !ctx->fn_load || !ctx->fn_close) return false;

    HANDLE h = NULL;
    HRESULT hr = ctx->fn_open(&h);
    if (FAILED(hr) || !h) return false;

    hr = ctx->fn_load(h, blob, (SIZE_T)blob_len);
    if (FAILED(hr)) {
        ctx->fn_close(h);
        return false;
    }
    *handle_out = h;
    return true;
}

static void close_handles(sysinfo_pawnio_ctx *ctx) {
    if (!ctx) return;
    if (ctx->h_intel && ctx->fn_close) { ctx->fn_close(ctx->h_intel); ctx->h_intel = NULL; }
    if (ctx->h_amd && ctx->fn_close) { ctx->fn_close(ctx->h_amd); ctx->h_amd = NULL; }
    if (ctx->h_smc && ctx->fn_close) { ctx->fn_close(ctx->h_smc); ctx->h_smc = NULL; }
    ctx->smc_keys_probed = false;
    memset(&ctx->smc_gpu_key, 0, sizeof ctx->smc_gpu_key);
    memset(&ctx->smc_cpu_key, 0, sizeof ctx->smc_cpu_key);
}

static void ensure_initialized(sysinfo_pawnio_ctx *ctx) {
    if (!ctx || ctx->probed) return;
    ctx->probed = true;

    if (!ctx->is_x64) {
        ctx->status = SYSINFO_PAWNIO_UNAVAILABLE;
        return;
    }

    if (!ctx->dll) {
        ctx->dll = load_pawnio_dll();
    }
    if (!ctx->dll) {
        ctx->status = SYSINFO_PAWNIO_NOT_INSTALLED;
        return;
    }

    ctx->fn_open = (PFN_pawnio_open)(void *)GetProcAddress(ctx->dll, "pawnio_open");
    ctx->fn_load = (PFN_pawnio_load)(void *)GetProcAddress(ctx->dll, "pawnio_load");
    ctx->fn_execute = (PFN_pawnio_execute)(void *)GetProcAddress(ctx->dll, "pawnio_execute");
    ctx->fn_close = (PFN_pawnio_close)(void *)GetProcAddress(ctx->dll, "pawnio_close");
    if (!ctx->fn_open || !ctx->fn_load || !ctx->fn_execute || !ctx->fn_close) {
        ctx->status = SYSINFO_PAWNIO_UNAVAILABLE;
        return;
    }

    /* Probe driver access first */
    HANDLE probe_h = NULL;
    HRESULT probe_hr = ctx->fn_open(&probe_h);
    if (FAILED(probe_hr) || !probe_h) {
        if (probe_hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED) || probe_hr == E_ACCESSDENIED) {
            ctx->status = SYSINFO_PAWNIO_NEEDS_ADMIN;
        } else if (probe_hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
                   probe_hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
            ctx->status = SYSINFO_PAWNIO_NOT_INSTALLED;
        } else {
            ctx->status = SYSINFO_PAWNIO_UNAVAILABLE;
        }
        return;
    }
    ctx->fn_close(probe_h);

    /* Load CPU module for this processor vendor */
    if (ctx->cpu_vendor == CPU_VENDOR_INTEL) {
        if (pawnio_open_and_load(ctx, k_pawnio_intel_msr, sizeof k_pawnio_intel_msr, &ctx->h_intel)) {
            ULONG64 in_msr = MSR_IA32_TEMPERATURE_TARGET;
            ULONG64 out_val = 0;
            SIZE_T ret = 0;
            if (SUCCEEDED(ctx->fn_execute(ctx->h_intel, "ioctl_read_msr", &in_msr, 1, &out_val, 1, &ret)) && ret >= 1) {
                ctx->intel_tjmax = sysinfo_decode_intel_tjmax((uint64_t)out_val);
            } else {
                ctx->intel_tjmax = 100u;
            }
        }
    } else if (ctx->cpu_vendor == CPU_VENDOR_AMD) {
        pawnio_open_and_load(ctx, k_pawnio_amd_fam17, sizeof k_pawnio_amd_fam17, &ctx->h_amd);
        if (ctx->h_amd && !ctx->pci_mutex) {
            ctx->pci_mutex = CreateMutexW(NULL, FALSE, L"Global\\Access_PCI");
        }
    }

    /* On Apple Intel T2 Macs, also load AppleT2Smc for Intel iGPU + SMC sensors */
    if (ctx->is_apple) {
        pawnio_open_and_load(ctx, k_pawnio_apple_t2_smc, sizeof k_pawnio_apple_t2_smc, &ctx->h_smc);
    }

    ctx->status = (ctx->h_intel || ctx->h_amd || ctx->h_smc)
        ? SYSINFO_PAWNIO_READY : SYSINFO_PAWNIO_UNAVAILABLE;
}

/* ---------------- Apple T2 SMC Helpers ---------------- */

static uint32_t pack_smc_key_le(const char key[4]) {
    return (uint32_t)(uint8_t)key[0] |
           ((uint32_t)(uint8_t)key[1] << 8) |
           ((uint32_t)(uint8_t)key[2] << 16) |
           ((uint32_t)(uint8_t)key[3] << 24);
}

static bool smc_probe_key(sysinfo_pawnio_ctx *ctx, const char key[4], cached_smc_key *out, float *temp_out) {
    if (!ctx || !ctx->h_smc || !ctx->fn_execute) return false;
    uint32_t packed = pack_smc_key_le(key);

    /* Query key type & data length (SMC_GET_TYPE_CMD = 0x13) */
    ULONG64 in_type[3] = { 0x13u, packed, 6u };
    ULONG64 out_buf[32] = { 0 };
    SIZE_T ret = 0;
    if (FAILED(ctx->fn_execute(ctx->h_smc, "ioctl_smc_read", in_type, 3, out_buf, 32, &ret)) || ret < 6) {
        return false;
    }

    /* AppleT2Smc.p repacks SMC_GET_TYPE_CMD as [len, type0, type1, type2, type3, flags]. */
    uint8_t dlen = (uint8_t)(out_buf[0] & 0xFFu);
    char type_code[5];
    type_code[0] = (char)(out_buf[1] & 0xFFu);
    type_code[1] = (char)(out_buf[2] & 0xFFu);
    type_code[2] = (char)(out_buf[3] & 0xFFu);
    type_code[3] = (char)(out_buf[4] & 0xFFu);
    type_code[4] = '\0';
    if (dlen < 2 || dlen > 8) return false;

    /* Read key value (SMC_READ_CMD = 0x10) */
    ULONG64 in_read[3] = { 0x10u, packed, dlen };
    memset(out_buf, 0, sizeof out_buf);
    ret = 0;
    if (FAILED(ctx->fn_execute(ctx->h_smc, "ioctl_smc_read", in_read, 3, out_buf, 32, &ret)) || ret < dlen) {
        return false;
    }

    uint8_t raw[8] = { 0 };
    for (uint8_t i = 0; i < dlen; ++i) raw[i] = (uint8_t)(out_buf[i] & 0xFFu);

    float c = 0.0f;
    if (!sysinfo_decode_apple_smc_temp(type_code, raw, dlen, &c)) return false;

    memcpy(out->key, key, 4);
    out->key[4] = '\0';
    memcpy(out->type, type_code, 5);
    out->data_len = dlen;
    out->valid = true;
    if (temp_out) *temp_out = c;
    return true;
}

static bool smc_read_cached(sysinfo_pawnio_ctx *ctx, const cached_smc_key *k, float *temp_out) {
    if (!ctx || !ctx->h_smc || !k || !k->valid) return false;
    ULONG64 in_read[3] = { 0x10u, pack_smc_key_le(k->key), k->data_len };
    ULONG64 out_buf[32] = { 0 };
    SIZE_T ret = 0;
    if (FAILED(ctx->fn_execute(ctx->h_smc, "ioctl_smc_read", in_read, 3, out_buf, 32, &ret)) || ret < k->data_len) {
        return false;
    }
    uint8_t raw[8] = { 0 };
    for (uint8_t i = 0; i < k->data_len && i < 8; ++i) raw[i] = (uint8_t)(out_buf[i] & 0xFFu);
    return sysinfo_decode_apple_smc_temp(k->type, raw, k->data_len, temp_out);
}

/* ---------------- Public API ---------------- */

sysinfo_pawnio_ctx *sysinfo_pawnio_create(void) {
    sysinfo_pawnio_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return NULL;
    ctx->intel_tjmax = 100u;
    detect_host_caps(ctx);
    return ctx;
}

void sysinfo_pawnio_destroy(sysinfo_pawnio_ctx *ctx) {
    if (!ctx) return;
    close_handles(ctx);
    if (ctx->pci_mutex) CloseHandle(ctx->pci_mutex);
    if (ctx->dll) FreeLibrary(ctx->dll);
    free(ctx);
}

void sysinfo_pawnio_reset(sysinfo_pawnio_ctx *ctx) {
    if (!ctx) return;
    close_handles(ctx);
    if (ctx->dll) {
        FreeLibrary(ctx->dll);
        ctx->dll = NULL;
    }
    ctx->probed = false;
    ctx->status = SYSINFO_PAWNIO_NOT_INSTALLED;
}

sysinfo_pawnio_status sysinfo_pawnio_get_status(sysinfo_pawnio_ctx *ctx) {
    if (!ctx) return SYSINFO_PAWNIO_UNAVAILABLE;
    ensure_initialized(ctx);
    return ctx->status;
}

void sysinfo_pawnio_sample(sysinfo_pawnio_ctx *ctx,
                           bool *has_cpu_temp, float *cpu_temp_c, char *cpu_src, size_t cpu_src_cap,
                           bool *has_igpu_temp, float *igpu_temp_c, char *igpu_src, size_t igpu_src_cap) {
    if (!ctx) return;
    ensure_initialized(ctx);
    if (ctx->status != SYSINFO_PAWNIO_READY) return;

    /* 1. Intel CPU MSR (Package Thermal Status 0x1B1 -> Core Thermal Status 0x19C) */
    if (has_cpu_temp && !*has_cpu_temp && ctx->h_intel) {
        float c = 0.0f;
        bool ok = false;
        if (ctx->intel_has_pkg_therm) {
            ULONG64 msr = MSR_IA32_PACKAGE_THERM_STATUS;
            ULONG64 val = 0;
            SIZE_T ret = 0;
            if (SUCCEEDED(ctx->fn_execute(ctx->h_intel, "ioctl_read_msr", &msr, 1, &val, 1, &ret)) && ret >= 1) {
                ok = sysinfo_decode_intel_msr_temp((uint64_t)val, ctx->intel_tjmax, false, &c);
            }
        }
        if (!ok && ctx->intel_has_dts) {
            ULONG64 msr = MSR_IA32_THERM_STATUS;
            ULONG64 val = 0;
            SIZE_T ret = 0;
            if (SUCCEEDED(ctx->fn_execute(ctx->h_intel, "ioctl_read_msr", &msr, 1, &val, 1, &ret)) && ret >= 1) {
                ok = sysinfo_decode_intel_msr_temp((uint64_t)val, ctx->intel_tjmax, true, &c);
            }
        }
        if (ok) {
            *has_cpu_temp = true;
            if (cpu_temp_c) *cpu_temp_c = c;
            if (cpu_src && cpu_src_cap > 0) snprintf(cpu_src, cpu_src_cap, "PawnIO (Intel MSR)");
        }
    }

    /* 2. AMD Ryzen Family 17h-1Ah SMN (THM_TCON_CUR_TMP 0x00059800) */
    if (has_cpu_temp && !*has_cpu_temp && ctx->h_amd) {
        bool locked = false;
        if (ctx->pci_mutex) {
            DWORD w = WaitForSingleObject(ctx->pci_mutex, 100);
            locked = (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED);
        }
        ULONG64 smn_addr = AMD_SMN_THM_TCON_CUR_TMP;
        ULONG64 val = 0;
        SIZE_T ret = 0;
        HRESULT hr = ctx->fn_execute(ctx->h_amd, "ioctl_read_smn", &smn_addr, 1, &val, 1, &ret);
        if (locked) ReleaseMutex(ctx->pci_mutex);

        if (SUCCEEDED(hr) && ret >= 1) {
            float c = 0.0f;
            if (sysinfo_decode_amd_smn_temp((uint32_t)val, ctx->amd_tdie_offset_c, &c)) {
                *has_cpu_temp = true;
                if (cpu_temp_c) *cpu_temp_c = c;
                if (cpu_src && cpu_src_cap > 0) snprintf(cpu_src, cpu_src_cap, "PawnIO (AMD SMN)");
            }
        }
    }

    /* 3. Apple T2 SMC (GPU temp + CPU fallback on 2018-2020 T2 Macs) */
    if (ctx->h_smc) {
        if (!ctx->smc_keys_probed) {
            ctx->smc_keys_probed = true;
            static const char *const k_gpu_keys[] = { "TCGC", "TG0D", "TG0P", "TGDD", "IG0C" };
            for (size_t i = 0; i < sizeof k_gpu_keys / sizeof k_gpu_keys[0]; ++i) {
                float tmp = 0.0f;
                if (smc_probe_key(ctx, k_gpu_keys[i], &ctx->smc_gpu_key, &tmp)) break;
            }
            static const char *const k_cpu_keys[] = { "TC0P", "TC0D", "TC0E", "TC0F", "TCXC" };
            for (size_t i = 0; i < sizeof k_cpu_keys / sizeof k_cpu_keys[0]; ++i) {
                float tmp = 0.0f;
                if (smc_probe_key(ctx, k_cpu_keys[i], &ctx->smc_cpu_key, &tmp)) break;
            }
        }

        if (has_igpu_temp && !*has_igpu_temp && ctx->smc_gpu_key.valid) {
            float c = 0.0f;
            if (smc_read_cached(ctx, &ctx->smc_gpu_key, &c)) {
                *has_igpu_temp = true;
                if (igpu_temp_c) *igpu_temp_c = c;
                if (igpu_src && igpu_src_cap > 0) snprintf(igpu_src, igpu_src_cap, "PawnIO (Apple SMC)");
            }
        }

        if (has_cpu_temp && !*has_cpu_temp && ctx->smc_cpu_key.valid) {
            float c = 0.0f;
            if (smc_read_cached(ctx, &ctx->smc_cpu_key, &c)) {
                *has_cpu_temp = true;
                if (cpu_temp_c) *cpu_temp_c = c;
                if (cpu_src && cpu_src_cap > 0) snprintf(cpu_src, cpu_src_cap, "PawnIO (Apple SMC)");
            }
        }
    }
}

/* ---------------- WinGet Installer & Admin Elevation Helpers ---------------- */

bool sysinfo_pawnio_install_blocking(char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';

    wchar_t cmd[] =
        L"winget.exe install --id namazso.PawnIO --exact --source winget "
        L"--silent --accept-source-agreements --accept-package-agreements "
        L"--disable-interactivity";

    app_log_info("System Info: installing PawnIO driver via WinGet");

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);

    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        app_log_error("System Info: CreateProcessW failed for PawnIO install (err=%lu)",
                      (unsigned long)GetLastError());
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Could not start WinGet. Visit pawnio.eu to install PawnIO.");
        }
        return false;
    }

    DWORD wait = WaitForSingleObject(pi.hProcess, 180000);
    DWORD code = 1;
    if (wait == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &code);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    /* 0 = success, 0x8A15002B = already installed, 3010 / 0x8A150109 = reboot required */
    if (code == 0 || code == 0x8A15002Bu || code == 3010u || code == 0x8A150109u) {
        app_log_info("System Info: PawnIO install completed (exit=0x%08lX)", (unsigned long)code);
        return true;
    }

    app_log_warn("System Info: PawnIO install failed (exit=0x%08lX)", (unsigned long)code);
    if (err_out && err_cap > 0) {
        snprintf(err_out, err_cap,
                 "WinGet exited with code 0x%08lX. You can also install PawnIO from pawnio.eu.",
                 (unsigned long)code);
    }
    return false;
}

bool sysinfo_relaunch_as_admin(const char *settings_path, bool software_renderer,
                               bool *user_cancelled_out) {
    if (user_cancelled_out) *user_cancelled_out = false;

    wchar_t exe_path[MAX_PATH] = { 0 };
    DWORD exe_len = GetModuleFileNameW(NULL, exe_path, MAX_PATH);
    if (exe_len == 0 || exe_len >= MAX_PATH) return false;

    char params_utf8[1024];
    int pos = snprintf(params_utf8, sizeof params_utf8, "--page system-info");
    if (software_renderer && pos > 0 && (size_t)pos < sizeof params_utf8) {
        pos += snprintf(params_utf8 + pos, sizeof params_utf8 - (size_t)pos, " --software");
    }
    if (settings_path && settings_path[0] && pos > 0 && (size_t)pos < sizeof params_utf8) {
        snprintf(params_utf8 + pos, sizeof params_utf8 - (size_t)pos, " --settings \"%s\"", settings_path);
    }

    int wlen = MultiByteToWideChar(CP_UTF8, 0, params_utf8, -1, NULL, 0);
    if (wlen <= 0) return false;
    wchar_t *wparams = malloc((size_t)wlen * sizeof(wchar_t));
    if (!wparams) return false;
    MultiByteToWideChar(CP_UTF8, 0, params_utf8, -1, wparams, wlen);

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
