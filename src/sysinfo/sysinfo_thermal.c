#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0602
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif

#include <windows.h>
#include <winioctl.h>
#include <objbase.h>
#include <oleauto.h>
#include <wbemidl.h>

#include "sysinfo_thermal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- D3DKMT (WDDM 2.4+ Task Manager GPU Temp) ---------------- */

typedef UINT32 KMT_HANDLE;

typedef struct {
    LUID AdapterLuid;
    KMT_HANDLE hAdapter;
} KMT_OPENADAPTERFROMLUID;

typedef struct {
    KMT_HANDLE hAdapter;
} KMT_CLOSEADAPTER;

typedef struct {
    KMT_HANDLE hAdapter;
    UINT32 Type;
    union {
        void *ptr;
        uint64_t pad64;
    } pPrivateDriverData;
    UINT32 PrivateDriverDataSize;
} KMT_QUERYADAPTERINFO;

typedef struct {
    UINT32 PhysicalAdapterIndex;
    UINT32 _pad0;
    uint64_t MemoryFrequency;
    uint64_t MaxMemoryFrequency;
    uint64_t MaxMemoryFrequencyOC;
    uint64_t MemoryBandwidth;
    uint64_t PCIEBandwidth;
    ULONG FanRPM;
    ULONG Power;
    ULONG Temperature; /* deci-Celsius (1 = 0.1 C) */
    UCHAR PowerStateOverride;
    UCHAR _pad1[3];
} KMT_ADAPTER_PERFDATA;

#define KMT_QAITYPE_ADAPTERPERFDATA 62u

typedef LONG (WINAPI *PFN_D3DKMTOpenAdapterFromLuid)(KMT_OPENADAPTERFROMLUID *);
typedef LONG (WINAPI *PFN_D3DKMTQueryAdapterInfo)(KMT_QUERYADAPTERINFO *);
typedef LONG (WINAPI *PFN_D3DKMTCloseAdapter)(const KMT_CLOSEADAPTER *);

/* ---------------- NVIDIA NVML dynamic bindings ---------------- */

typedef int NVML_Return;
typedef void *NVML_Device;

typedef struct {
    char busIdLegacy[16];
    unsigned int domain;
    unsigned int bus;
    unsigned int device;
    unsigned int pciDeviceId; /* (deviceId << 16) | vendorId */
    unsigned int pciSubSystemId;
    char busId[32];
} NVML_PciInfo;

typedef NVML_Return (__cdecl *PFN_nvmlInit)(void);
typedef NVML_Return (__cdecl *PFN_nvmlShutdown)(void);
typedef NVML_Return (__cdecl *PFN_nvmlDeviceGetCount)(unsigned int *);
typedef NVML_Return (__cdecl *PFN_nvmlDeviceGetHandleByIndex)(unsigned int, NVML_Device *);
typedef NVML_Return (__cdecl *PFN_nvmlDeviceGetName)(NVML_Device, char *, unsigned int);
typedef NVML_Return (__cdecl *PFN_nvmlDeviceGetPciInfo)(NVML_Device, NVML_PciInfo *);
typedef NVML_Return (__cdecl *PFN_nvmlDeviceGetTemperature)(NVML_Device, int, unsigned int *);

/* ---------------- AMD ADL dynamic bindings ---------------- */

typedef void *(__cdecl *PFN_ADL_Alloc)(int size);
typedef void *ADL_Context;

typedef struct {
    int iSize;
    int iAdapterIndex;
    char strUDID[256];
    int iBusNumber;
    int iDeviceNumber;
    int iFunctionNumber;
    int iVendorID;
    char strAdapterName[256];
    char strDisplayName[256];
    int iPresent;
    int iExist;
    char strDriverPath[256];
    char strDriverPathExt[256];
    char strPNPString[256];
    int iOSDisplayIndex;
} ADL_AdapterInfo;

typedef struct {
    int iSize;
    int iTemperature; /* millidegrees Celsius */
} ADL_Temperature;

typedef int (__cdecl *PFN_ADL2_Main_Control_Create)(PFN_ADL_Alloc, int, ADL_Context *);
typedef int (__cdecl *PFN_ADL2_Main_Control_Destroy)(ADL_Context);
typedef int (__cdecl *PFN_ADL2_Adapter_NumberOfAdapters_Get)(ADL_Context, int *);
typedef int (__cdecl *PFN_ADL2_Adapter_AdapterInfo_Get)(ADL_Context, ADL_AdapterInfo *, int);
typedef int (__cdecl *PFN_ADL2_OverdriveN_Temperature_Get)(ADL_Context, int, int, int *);
typedef int (__cdecl *PFN_ADL2_Overdrive5_Temperature_Get)(ADL_Context, int, int, ADL_Temperature *);

/* ---------------- Intel IGCL (ControlLib.dll) dynamic bindings ---------------- */

typedef struct {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t Data4[8];
} IGCL_AppId;

typedef struct {
    uint32_t Size;
    uint8_t Version;
    uint32_t AppVersion;
    uint32_t flags;
    uint32_t SupportedVersion;
    IGCL_AppId ApplicationUID;
} IGCL_InitArgs;

typedef struct {
    uint32_t Size;
    uint8_t Version;
    int32_t type; /* 0 = GLOBAL, 1 = GPU, 2 = MEMORY */
    double maxTemperature;
} IGCL_TempProps;

typedef int32_t (__cdecl *PFN_ctlInit)(IGCL_InitArgs *, void **);
typedef int32_t (__cdecl *PFN_ctlClose)(void *);
typedef int32_t (__cdecl *PFN_ctlEnumDevices)(void *, uint32_t *, void **);
typedef int32_t (__cdecl *PFN_ctlEnumTemp)(void *, uint32_t *, void **);
typedef int32_t (__cdecl *PFN_ctlTempProps)(void *, IGCL_TempProps *);
typedef int32_t (__cdecl *PFN_ctlTempState)(void *, double *);

/* ---------------- Thermal Context ---------------- */

struct sysinfo_thermal_ctx {
    /* COM / WMI */
    bool com_initialized;
    IWbemLocator *wbem_locator;
    IWbemServices *wmi_cimv2;
    IWbemServices *wmi_rootwmi;
    IWbemServices *wmi_storage;
    bool probed_cimv2;
    bool probed_rootwmi;
    bool probed_storage;
    bool cim_tz_empty;
    bool acpi_tz_unsupported;
    bool probe_empty;
    bool smart_wmi_empty;

    /* Cached disk temps (sampled gently every ~5s, copied on intermediate ticks) */
    bool disk_cache_valid;
    sysinfo_disk_temp_batch disk_cache;

    /* D3DKMT */
    HMODULE gdi32_mod;
    PFN_D3DKMTOpenAdapterFromLuid kmt_open_luid;
    PFN_D3DKMTQueryAdapterInfo kmt_query;
    PFN_D3DKMTCloseAdapter kmt_close;

    /* Intel IGCL */
    bool igcl_probed;
    bool igcl_ready;
    HMODULE igcl_mod;
    void *igcl_api;
    PFN_ctlInit igcl_init;
    PFN_ctlClose igcl_close;
    PFN_ctlEnumDevices igcl_enum_devs;
    PFN_ctlEnumTemp igcl_enum_temp;
    PFN_ctlTempProps igcl_temp_props;
    PFN_ctlTempState igcl_temp_state;

    /* NVML */
    bool nvml_probed;
    bool nvml_ready;
    HMODULE nvml_mod;
    PFN_nvmlInit nvml_init;
    PFN_nvmlShutdown nvml_shutdown;
    PFN_nvmlDeviceGetCount nvml_count;
    PFN_nvmlDeviceGetHandleByIndex nvml_handle;
    PFN_nvmlDeviceGetName nvml_name;
    PFN_nvmlDeviceGetPciInfo nvml_pci;
    PFN_nvmlDeviceGetTemperature nvml_temp;

    /* AMD ADL */
    bool adl_probed;
    bool adl_ready;
    HMODULE adl_mod;
    ADL_Context adl_ctx;
    PFN_ADL2_Main_Control_Create adl_create;
    PFN_ADL2_Main_Control_Destroy adl_destroy;
    PFN_ADL2_Adapter_NumberOfAdapters_Get adl_num;
    PFN_ADL2_Adapter_AdapterInfo_Get adl_info;
    PFN_ADL2_OverdriveN_Temperature_Get adl_odn_temp;
    PFN_ADL2_Overdrive5_Temperature_Get adl_od5_temp;

    /* PawnIO direct hardware sensor driver */
    sysinfo_pawnio_ctx *pawnio;
};

static void *__cdecl adl_alloc_cb(int size) {
    return malloc(size > 0 ? (size_t)size : 1);
}

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

/* ---------------- D3DKMT GPU Temp Reader ---------------- */

static void init_d3dkmt(sysinfo_thermal_ctx *ctx) {
    ctx->gdi32_mod = LoadLibraryW(L"gdi32.dll");
    if (!ctx->gdi32_mod) return;
    ctx->kmt_open_luid = (PFN_D3DKMTOpenAdapterFromLuid)(void *)GetProcAddress(
        ctx->gdi32_mod, "D3DKMTOpenAdapterFromLuid");
    ctx->kmt_query = (PFN_D3DKMTQueryAdapterInfo)(void *)GetProcAddress(
        ctx->gdi32_mod, "D3DKMTQueryAdapterInfo");
    ctx->kmt_close = (PFN_D3DKMTCloseAdapter)(void *)GetProcAddress(
        ctx->gdi32_mod, "D3DKMTCloseAdapter");
}

/* ---------------- Intel IGCL GPU Temp Reader ---------------- */

static void ensure_igcl(sysinfo_thermal_ctx *ctx) {
    if (ctx->igcl_probed) return;
    ctx->igcl_probed = true;

    ctx->igcl_mod = LoadLibraryW(L"ControlLib.dll");
    if (!ctx->igcl_mod) return;

    ctx->igcl_init = (PFN_ctlInit)(void *)GetProcAddress(ctx->igcl_mod, "ctlInit");
    ctx->igcl_close = (PFN_ctlClose)(void *)GetProcAddress(ctx->igcl_mod, "ctlClose");
    ctx->igcl_enum_devs = (PFN_ctlEnumDevices)(void *)GetProcAddress(ctx->igcl_mod, "ctlEnumerateDevices");
    ctx->igcl_enum_temp = (PFN_ctlEnumTemp)(void *)GetProcAddress(ctx->igcl_mod, "ctlEnumTemperatureSensors");
    ctx->igcl_temp_props = (PFN_ctlTempProps)(void *)GetProcAddress(ctx->igcl_mod, "ctlTemperatureGetProperties");
    ctx->igcl_temp_state = (PFN_ctlTempState)(void *)GetProcAddress(ctx->igcl_mod, "ctlTemperatureGetState");

    if (ctx->igcl_init && ctx->igcl_close && ctx->igcl_enum_devs &&
        ctx->igcl_enum_temp && ctx->igcl_temp_state) {
        IGCL_InitArgs args;
        memset(&args, 0, sizeof args);
        args.Size = (uint32_t)sizeof args;
        args.Version = 0;
        args.AppVersion = (1u << 16) | 0u;
        args.flags = 1u; /* CTL_INIT_FLAG_USE_LEVEL_ZERO */
        void *api = NULL;
        if (ctx->igcl_init(&args, &api) == 0 && api) {
            ctx->igcl_api = api;
            ctx->igcl_ready = true;
            return;
        }
    }
    FreeLibrary(ctx->igcl_mod);
    ctx->igcl_mod = NULL;
}

static void sample_gpus_igcl(sysinfo_thermal_ctx *ctx,
                             const sysinfo_gpu *gpus, size_t gpu_count,
                             sysinfo_thermal_reading *out) {
    bool has_intel = false;
    for (size_t i = 0; i < gpu_count && i < SYSINFO_MAX_GPU_TEMPS; ++i) {
        if (!out->gpu_has_temp[i] && gpus[i].vendor_id == 0x8086) { has_intel = true; break; }
    }
    if (!has_intel) return;

    ensure_igcl(ctx);
    if (!ctx->igcl_ready) return;

    uint32_t dev_count = 0;
    if (ctx->igcl_enum_devs(ctx->igcl_api, &dev_count, NULL) != 0 || dev_count == 0) return;
    if (dev_count > SYSINFO_MAX_GPU_TEMPS) dev_count = SYSINFO_MAX_GPU_TEMPS;

    void *devs[SYSINFO_MAX_GPU_TEMPS] = { 0 };
    if (ctx->igcl_enum_devs(ctx->igcl_api, &dev_count, devs) != 0) return;

    uint32_t intel_ord = 0;
    for (size_t gi = 0; gi < gpu_count && gi < SYSINFO_MAX_GPU_TEMPS; ++gi) {
        if (out->gpu_has_temp[gi] || gpus[gi].vendor_id != 0x8086) continue;
        if (intel_ord >= dev_count) break;
        void *dev = devs[intel_ord++];

        uint32_t sc = 0;
        if (ctx->igcl_enum_temp(dev, &sc, NULL) != 0 || sc == 0) continue;
        if (sc > 16) sc = 16;
        void *sens[16] = { 0 };
        if (ctx->igcl_enum_temp(dev, &sc, sens) != 0) continue;

        int best_rank = 0;
        float best_c = 0.0f;
        for (uint32_t s = 0; s < sc; ++s) {
            double val = 0.0;
            if (ctx->igcl_temp_state(sens[s], &val) != 0) continue;
            float c = (float)val;
            if (!sysinfo_is_valid_temp_c(c)) continue;
            int rank = 10;
            if (ctx->igcl_temp_props) {
                IGCL_TempProps tp;
                memset(&tp, 0, sizeof tp);
                tp.Size = (uint32_t)sizeof tp;
                if (ctx->igcl_temp_props(sens[s], &tp) == 0) {
                    if (tp.type == 1) rank = 100;      /* CTL_TEMP_SENSORS_GPU */
                    else if (tp.type == 0) rank = 80;  /* CTL_TEMP_SENSORS_GLOBAL */
                }
            }
            if (rank > best_rank) {
                best_rank = rank;
                best_c = c;
            }
        }
        if (best_rank > 0) {
            out->gpu_has_temp[gi] = true;
            out->gpu_temp_c[gi] = best_c;
            snprintf(out->gpu_source[gi], sizeof out->gpu_source[gi], "Intel IGCL");
        }
    }
}

static bool sample_gpu_d3dkmt(sysinfo_thermal_ctx *ctx, const sysinfo_gpu *gpu, float *temp_out) {
    if (!ctx->kmt_open_luid || !ctx->kmt_query || !ctx->kmt_close) return false;
    if (!gpu || (gpu->luid_low == 0 && gpu->luid_high == 0)) return false;

    KMT_OPENADAPTERFROMLUID open_arg;
    memset(&open_arg, 0, sizeof open_arg);
    open_arg.AdapterLuid.LowPart = gpu->luid_low;
    open_arg.AdapterLuid.HighPart = gpu->luid_high;
    if (ctx->kmt_open_luid(&open_arg) != 0 || open_arg.hAdapter == 0) return false;

    KMT_ADAPTER_PERFDATA perf;
    memset(&perf, 0, sizeof perf);
    KMT_QUERYADAPTERINFO q;
    memset(&q, 0, sizeof q);
    q.hAdapter = open_arg.hAdapter;
    q.Type = KMT_QAITYPE_ADAPTERPERFDATA;
    q.pPrivateDriverData.ptr = &perf;
    q.PrivateDriverDataSize = (UINT32)sizeof perf;

    LONG st = ctx->kmt_query(&q);
    KMT_CLOSEADAPTER cl = { .hAdapter = open_arg.hAdapter };
    ctx->kmt_close(&cl);

    if (st != 0 || perf.Temperature == 0) return false;
    float c = sysinfo_deci_c_to_c((uint32_t)perf.Temperature);
    if (!sysinfo_is_valid_temp_c(c)) return false;
    *temp_out = c;
    return true;
}

/* ---------------- NVIDIA NVML Reader ---------------- */

static void ensure_nvml(sysinfo_thermal_ctx *ctx) {
    if (ctx->nvml_probed) return;
    ctx->nvml_probed = true;

    ctx->nvml_mod = LoadLibraryW(L"nvml.dll");
    if (!ctx->nvml_mod) {
        wchar_t pf[MAX_PATH] = { 0 };
        if (GetEnvironmentVariableW(L"ProgramFiles", pf, MAX_PATH) > 0) {
            wchar_t path[MAX_PATH + 64];
            swprintf(path, sizeof path / sizeof path[0], L"%ls\\NVIDIA Corporation\\NVSMI\\nvml.dll", pf);
            ctx->nvml_mod = LoadLibraryW(path);
        }
    }
    if (!ctx->nvml_mod) return;

    ctx->nvml_init = (PFN_nvmlInit)(void *)GetProcAddress(ctx->nvml_mod, "nvmlInit_v2");
    if (!ctx->nvml_init) ctx->nvml_init = (PFN_nvmlInit)(void *)GetProcAddress(ctx->nvml_mod, "nvmlInit");
    ctx->nvml_shutdown = (PFN_nvmlShutdown)(void *)GetProcAddress(ctx->nvml_mod, "nvmlShutdown");
    ctx->nvml_count = (PFN_nvmlDeviceGetCount)(void *)GetProcAddress(ctx->nvml_mod, "nvmlDeviceGetCount_v2");
    if (!ctx->nvml_count) ctx->nvml_count = (PFN_nvmlDeviceGetCount)(void *)GetProcAddress(ctx->nvml_mod, "nvmlDeviceGetCount");
    ctx->nvml_handle = (PFN_nvmlDeviceGetHandleByIndex)(void *)GetProcAddress(ctx->nvml_mod, "nvmlDeviceGetHandleByIndex_v2");
    if (!ctx->nvml_handle) ctx->nvml_handle = (PFN_nvmlDeviceGetHandleByIndex)(void *)GetProcAddress(ctx->nvml_mod, "nvmlDeviceGetHandleByIndex");
    ctx->nvml_name = (PFN_nvmlDeviceGetName)(void *)GetProcAddress(ctx->nvml_mod, "nvmlDeviceGetName");
    ctx->nvml_pci = (PFN_nvmlDeviceGetPciInfo)(void *)GetProcAddress(ctx->nvml_mod, "nvmlDeviceGetPciInfo_v3");
    if (!ctx->nvml_pci) ctx->nvml_pci = (PFN_nvmlDeviceGetPciInfo)(void *)GetProcAddress(ctx->nvml_mod, "nvmlDeviceGetPciInfo_v2");
    ctx->nvml_temp = (PFN_nvmlDeviceGetTemperature)(void *)GetProcAddress(ctx->nvml_mod, "nvmlDeviceGetTemperature");

    if (ctx->nvml_init && ctx->nvml_count && ctx->nvml_handle && ctx->nvml_temp) {
        if (ctx->nvml_init() == 0) {
            ctx->nvml_ready = true;
            return;
        }
    }
    FreeLibrary(ctx->nvml_mod);
    ctx->nvml_mod = NULL;
}

static void sample_gpus_nvml(sysinfo_thermal_ctx *ctx,
                             const sysinfo_gpu *gpus, size_t gpu_count,
                             sysinfo_thermal_reading *out) {
    bool has_nvidia = false;
    for (size_t i = 0; i < gpu_count && i < SYSINFO_MAX_GPU_TEMPS; ++i) {
        if (gpus[i].vendor_id == 0x10DE) { has_nvidia = true; break; }
    }
    if (!has_nvidia) return;

    ensure_nvml(ctx);
    if (!ctx->nvml_ready) return;

    unsigned int dev_count = 0;
    if (ctx->nvml_count(&dev_count) != 0 || dev_count == 0) return;
    if (dev_count > SYSINFO_MAX_GPU_TEMPS) dev_count = SYSINFO_MAX_GPU_TEMPS;

    unsigned int nv_ordinal = 0;
    for (size_t gi = 0; gi < gpu_count && gi < SYSINFO_MAX_GPU_TEMPS; ++gi) {
        if (gpus[gi].vendor_id != 0x10DE) continue;
        NVML_Device matched = NULL;

        /* 1. Match by PCI Device ID */
        if (ctx->nvml_pci && gpus[gi].device_id) {
            for (unsigned int d = 0; d < dev_count; ++d) {
                NVML_Device h = NULL;
                NVML_PciInfo pci;
                memset(&pci, 0, sizeof pci);
                if (ctx->nvml_handle(d, &h) == 0 && ctx->nvml_pci(h, &pci) == 0) {
                    if (((pci.pciDeviceId >> 16) & 0xFFFFu) == gpus[gi].device_id) {
                        matched = h;
                        break;
                    }
                }
            }
        }
        /* 2. Fallback match by name or NVIDIA ordinal */
        if (!matched && ctx->nvml_name) {
            for (unsigned int d = 0; d < dev_count; ++d) {
                NVML_Device h = NULL;
                char name[128] = { 0 };
                if (ctx->nvml_handle(d, &h) == 0 && ctx->nvml_name(h, name, sizeof name) == 0) {
                    if (sysinfo_str_contains_ci(gpus[gi].name, name) ||
                        sysinfo_str_contains_ci(name, gpus[gi].name)) {
                        matched = h;
                        break;
                    }
                }
            }
        }
        if (!matched && nv_ordinal < dev_count) {
            ctx->nvml_handle(nv_ordinal, &matched);
        }
        nv_ordinal++;

        if (matched) {
            unsigned int temp_u = 0;
            if (ctx->nvml_temp(matched, 0 /* NVML_TEMPERATURE_GPU */, &temp_u) == 0) {
                float c = (float)temp_u;
                if (sysinfo_is_valid_temp_c(c)) {
                    out->gpu_has_temp[gi] = true;
                    out->gpu_temp_c[gi] = c;
                    snprintf(out->gpu_source[gi], sizeof out->gpu_source[gi], "NVML");
                }
            }
        }
    }
}

/* ---------------- AMD ADL Reader ---------------- */

static void ensure_adl(sysinfo_thermal_ctx *ctx) {
    if (ctx->adl_probed) return;
    ctx->adl_probed = true;

#if defined(_WIN64)
    ctx->adl_mod = LoadLibraryW(L"atiadlxx.dll");
#else
    ctx->adl_mod = LoadLibraryW(L"atiadlxy.dll");
    if (!ctx->adl_mod) ctx->adl_mod = LoadLibraryW(L"atiadlxx.dll");
#endif
    if (!ctx->adl_mod) return;

    ctx->adl_create = (PFN_ADL2_Main_Control_Create)(void *)GetProcAddress(ctx->adl_mod, "ADL2_Main_Control_Create");
    ctx->adl_destroy = (PFN_ADL2_Main_Control_Destroy)(void *)GetProcAddress(ctx->adl_mod, "ADL2_Main_Control_Destroy");
    ctx->adl_num = (PFN_ADL2_Adapter_NumberOfAdapters_Get)(void *)GetProcAddress(ctx->adl_mod, "ADL2_Adapter_NumberOfAdapters_Get");
    ctx->adl_info = (PFN_ADL2_Adapter_AdapterInfo_Get)(void *)GetProcAddress(ctx->adl_mod, "ADL2_Adapter_AdapterInfo_Get");
    ctx->adl_odn_temp = (PFN_ADL2_OverdriveN_Temperature_Get)(void *)GetProcAddress(ctx->adl_mod, "ADL2_OverdriveN_Temperature_Get");
    ctx->adl_od5_temp = (PFN_ADL2_Overdrive5_Temperature_Get)(void *)GetProcAddress(ctx->adl_mod, "ADL2_Overdrive5_Temperature_Get");

    if (ctx->adl_create && ctx->adl_destroy && ctx->adl_num && ctx->adl_info &&
        (ctx->adl_odn_temp || ctx->adl_od5_temp)) {
        if (ctx->adl_create(adl_alloc_cb, 1, &ctx->adl_ctx) == 0 && ctx->adl_ctx) {
            ctx->adl_ready = true;
            return;
        }
    }
    FreeLibrary(ctx->adl_mod);
    ctx->adl_mod = NULL;
}

static bool query_adl_adapter_temp(sysinfo_thermal_ctx *ctx, int adl_idx, float *temp_out) {
    if (ctx->adl_odn_temp) {
        int milli_c = 0;
        if (ctx->adl_odn_temp(ctx->adl_ctx, adl_idx, 1 /* EDGE */, &milli_c) == 0) {
            float c = (float)milli_c / 1000.0f;
            if (sysinfo_is_valid_temp_c(c)) {
                *temp_out = c;
                return true;
            }
        }
    }
    if (ctx->adl_od5_temp) {
        ADL_Temperature t;
        memset(&t, 0, sizeof t);
        t.iSize = (int)sizeof t;
        if (ctx->adl_od5_temp(ctx->adl_ctx, adl_idx, 0, &t) == 0) {
            float c = (float)t.iTemperature / 1000.0f;
            if (sysinfo_is_valid_temp_c(c)) {
                *temp_out = c;
                return true;
            }
        }
    }
    return false;
}

static void sample_gpus_adl(sysinfo_thermal_ctx *ctx,
                            const sysinfo_gpu *gpus, size_t gpu_count,
                            sysinfo_thermal_reading *out) {
    bool has_amd = false;
    for (size_t i = 0; i < gpu_count && i < SYSINFO_MAX_GPU_TEMPS; ++i) {
        if (gpus[i].vendor_id == 0x1002 || gpus[i].vendor_id == 0x1022) { has_amd = true; break; }
    }
    if (!has_amd) return;

    ensure_adl(ctx);
    if (!ctx->adl_ready) return;

    int num = 0;
    if (ctx->adl_num(ctx->adl_ctx, &num) != 0 || num <= 0 || num > 64) return;
    ADL_AdapterInfo *infos = calloc((size_t)num, sizeof *infos);
    if (!infos) return;
    if (ctx->adl_info(ctx->adl_ctx, infos, num * (int)sizeof *infos) != 0) {
        free(infos);
        return;
    }

    for (size_t gi = 0; gi < gpu_count && gi < SYSINFO_MAX_GPU_TEMPS; ++gi) {
        if (out->gpu_has_temp[gi]) continue;
        if (gpus[gi].vendor_id != 0x1002 && gpus[gi].vendor_id != 0x1022) continue;

        /* Match by name first, then any active AMD adapter */
        int match_idx = -1;
        for (int a = 0; a < num; ++a) {
            if (infos[a].iVendorID != 1002 && infos[a].iVendorID != 0x1002) continue;
            if (sysinfo_str_contains_ci(infos[a].strAdapterName, gpus[gi].name) ||
                sysinfo_str_contains_ci(gpus[gi].name, infos[a].strAdapterName)) {
                match_idx = infos[a].iAdapterIndex;
                break;
            }
        }
        if (match_idx < 0) {
            for (int a = 0; a < num; ++a) {
                if (infos[a].iVendorID == 1002 || infos[a].iVendorID == 0x1002) {
                    match_idx = infos[a].iAdapterIndex;
                    break;
                }
            }
        }
        if (match_idx >= 0) {
            float c = 0.0f;
            if (query_adl_adapter_temp(ctx, match_idx, &c)) {
                out->gpu_has_temp[gi] = true;
                out->gpu_temp_c[gi] = c;
                snprintf(out->gpu_source[gi], sizeof out->gpu_source[gi], "AMD ADL");
            }
        }
    }
    free(infos);
}

/* ---------------- WMI COM Helpers ---------------- */

static IWbemServices *connect_wmi_ns(sysinfo_thermal_ctx *ctx, const wchar_t *ns) {
    if (!ctx->wbem_locator) {
        HRESULT hr = CoCreateInstance(&CLSID_WbemLocator, NULL, CLSCTX_INPROC_SERVER,
                                      &IID_IWbemLocator, (void **)&ctx->wbem_locator);
        if (FAILED(hr) || !ctx->wbem_locator) return NULL;
    }

    BSTR bns = SysAllocString(ns);
    if (!bns) return NULL;

    IWbemServices *svc = NULL;
    HRESULT hr = IWbemLocator_ConnectServer(ctx->wbem_locator, bns, NULL, NULL, NULL,
                                            0, NULL, NULL, &svc);
    SysFreeString(bns);
    if (FAILED(hr) || !svc) return NULL;

    CoSetProxyBlanket((IUnknown *)svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, NULL,
                      RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, EOAC_NONE);
    return svc;
}

static bool variant_to_double(const VARIANT *vt, double *out) {
    if (!vt || !out) return false;
    switch (vt->vt) {
    case VT_I1:   *out = (double)vt->cVal; return true;
    case VT_UI1:  *out = (double)vt->bVal; return true;
    case VT_I2:   *out = (double)vt->iVal; return true;
    case VT_I4:   *out = (double)vt->lVal; return true;
    case VT_UI2:  *out = (double)vt->uiVal; return true;
    case VT_UI4:  *out = (double)vt->ulVal; return true;
    case VT_INT:  *out = (double)vt->intVal; return true;
    case VT_UINT: *out = (double)vt->uintVal; return true;
    case VT_R4:   *out = (double)vt->fltVal; return true;
    case VT_R8:   *out = vt->dblVal; return true;
    case VT_BSTR:
        if (vt->bstrVal && vt->bstrVal[0]) {
            wchar_t *end = NULL;
            double v = wcstod(vt->bstrVal, &end);
            if (end && end != vt->bstrVal) {
                *out = v;
                return true;
            }
        }
        return false;
    default: return false;
    }
}

static bool wmi_get_str(IWbemClassObject *obj, const wchar_t *prop, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    VARIANT vt;
    VariantInit(&vt);
    HRESULT hr = IWbemClassObject_Get(obj, prop, 0, &vt, NULL, NULL);
    bool ok = false;
    if (SUCCEEDED(hr) && vt.vt == VT_BSTR && vt.bstrVal) {
        wide_to_utf8(vt.bstrVal, out, cap);
        ok = out[0] != '\0';
    }
    VariantClear(&vt);
    return ok;
}

static bool wmi_get_double(IWbemClassObject *obj, const wchar_t *prop, double *out) {
    VARIANT vt;
    VariantInit(&vt);
    HRESULT hr = IWbemClassObject_Get(obj, prop, 0, &vt, NULL, NULL);
    bool ok = SUCCEEDED(hr) && variant_to_double(&vt, out);
    VariantClear(&vt);
    return ok;
}

static int thermal_zone_rank(const char *name) {
    if (!name || !name[0]) return 10;
    if (sysinfo_str_contains_ci(name, "CPU") || sysinfo_str_contains_ci(name, "PKG")) return 100;
    if (sysinfo_str_contains_ci(name, "TZ00") || sysinfo_str_contains_ci(name, "TZ0") ||
        sysinfo_str_contains_ci(name, "THRM") || sysinfo_str_contains_ci(name, "THM0")) return 80;
    if (sysinfo_str_contains_ci(name, "TZ")) return 40;
    return 20;
}

static IWbemServices *wmi_connect_once(sysinfo_thermal_ctx *ctx, bool *probed,
                                       IWbemServices **svc, const wchar_t *ns) {
    if (!*probed) {
        *probed = true;
        *svc = connect_wmi_ns(ctx, ns);
    }
    return *svc;
}

static IEnumWbemClassObject *wmi_exec_query(IWbemServices *svc, const wchar_t *wql) {
    if (!svc || !wql) return NULL;
    BSTR lang = SysAllocString(L"WQL");
    BSTR query = SysAllocString(wql);
    IEnumWbemClassObject *en = NULL;
    if (lang && query) {
        if (FAILED(IWbemServices_ExecQuery(svc, lang, query,
                                           WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
                                           NULL, &en))) {
            en = NULL;
        }
    }
    SysFreeString(lang);
    SysFreeString(query);
    return en;
}

static bool any_disk_temp_missing(const sysinfo_disk_temp_batch *b, size_t n) {
    for (size_t i = 0; i < n && i < SYSINFO_MAX_DISK_TEMPS; ++i) {
        if (!b->has_temp[i]) return true;
    }
    return false;
}

static void sample_wmi_cim_thermal_zone(sysinfo_thermal_ctx *ctx, sysinfo_thermal_reading *out) {
    if (out->has_cpu_temp || ctx->cim_tz_empty) return;
    IWbemServices *svc = wmi_connect_once(ctx, &ctx->probed_cimv2, &ctx->wmi_cimv2, L"ROOT\\CIMV2");
    if (!svc) return;

    IEnumWbemClassObject *en = wmi_exec_query(
        svc, L"SELECT Name, HighPrecisionTemperature, Temperature FROM Win32_PerfFormattedData_Counters_ThermalZoneInformation");
    if (!en) {
        ctx->cim_tz_empty = true;
        return;
    }

    int rows = 0;
    int best_rank = 0;
    float best_c = 0.0f;

    for (;;) {
        IWbemClassObject *obj = NULL;
        ULONG ret = 0;
        HRESULT hr = IEnumWbemClassObject_Next(en, 1500, 1, &obj, &ret);
        if (FAILED(hr) || ret == 0 || !obj) break;
        rows++;

        char name[128];
        wmi_get_str(obj, L"Name", name, sizeof name);
        double hi = 0.0, lo = 0.0;
        float c = 0.0f;
        if (wmi_get_double(obj, L"HighPrecisionTemperature", &hi) && hi > 2000.0) {
            c = sysinfo_kelvin_tenths_to_c((uint32_t)hi);
        } else if (wmi_get_double(obj, L"Temperature", &lo) && lo > 200.0) {
            c = sysinfo_kelvin_to_c((uint32_t)lo);
        }
        if (sysinfo_is_valid_temp_c(c)) {
            int r = thermal_zone_rank(name);
            if (r > best_rank || (r == best_rank && c > best_c)) {
                best_rank = r;
                best_c = c;
            }
        }
        IWbemClassObject_Release(obj);
    }
    IEnumWbemClassObject_Release(en);

    if (rows == 0) {
        ctx->cim_tz_empty = true;
    } else if (best_rank > 0) {
        out->has_cpu_temp = true;
        out->cpu_temp_c = best_c;
        snprintf(out->cpu_source, sizeof out->cpu_source, "Thermal Zone");
    }
}

static void sample_wmi_acpi_thermal_zone(sysinfo_thermal_ctx *ctx, sysinfo_thermal_reading *out) {
    if (out->has_cpu_temp || ctx->acpi_tz_unsupported) return;
    IWbemServices *svc = wmi_connect_once(ctx, &ctx->probed_rootwmi, &ctx->wmi_rootwmi, L"ROOT\\WMI");
    if (!svc) return;

    IEnumWbemClassObject *en = wmi_exec_query(
        svc, L"SELECT InstanceName, CurrentTemperature FROM MSAcpi_ThermalZoneTemperature");
    if (!en) {
        ctx->acpi_tz_unsupported = true;
        return;
    }

    int rows = 0;
    int best_rank = 0;
    float best_c = 0.0f;
    bool got_error = false;

    for (;;) {
        IWbemClassObject *obj = NULL;
        ULONG ret = 0;
        HRESULT hr = IEnumWbemClassObject_Next(en, 1500, 1, &obj, &ret);
        if (FAILED(hr)) {
            got_error = true;
            break;
        }
        if (ret == 0 || !obj) break;
        rows++;

        char name[128];
        wmi_get_str(obj, L"InstanceName", name, sizeof name);
        double raw = 0.0;
        if (wmi_get_double(obj, L"CurrentTemperature", &raw) && raw > 2000.0) {
            float c = sysinfo_kelvin_tenths_to_c((uint32_t)raw);
            if (sysinfo_is_valid_temp_c(c)) {
                int r = thermal_zone_rank(name);
                if (r > best_rank || (r == best_rank && c > best_c)) {
                    best_rank = r;
                    best_c = c;
                }
            }
        }
        IWbemClassObject_Release(obj);
    }
    IEnumWbemClassObject_Release(en);

    if (got_error || rows == 0) {
        ctx->acpi_tz_unsupported = true;
    } else if (best_rank > 0) {
        out->has_cpu_temp = true;
        out->cpu_temp_c = best_c;
        snprintf(out->cpu_source, sizeof out->cpu_source, "ACPI");
    }
}

static void sample_wmi_temp_probe(sysinfo_thermal_ctx *ctx, sysinfo_thermal_reading *out) {
    if (out->has_cpu_temp || ctx->probe_empty) return;
    IWbemServices *svc = wmi_connect_once(ctx, &ctx->probed_cimv2, &ctx->wmi_cimv2, L"ROOT\\CIMV2");
    if (!svc) return;

    IEnumWbemClassObject *en = wmi_exec_query(
        svc, L"SELECT Name, CurrentReading FROM Win32_TemperatureProbe");
    if (!en) {
        ctx->probe_empty = true;
        return;
    }

    int rows = 0;
    for (;;) {
        IWbemClassObject *obj = NULL;
        ULONG ret = 0;
        HRESULT hr = IEnumWbemClassObject_Next(en, 1500, 1, &obj, &ret);
        if (FAILED(hr) || ret == 0 || !obj) break;
        rows++;

        double raw = 0.0;
        if (wmi_get_double(obj, L"CurrentReading", &raw) && raw > 0.0) {
            float c = sysinfo_deci_c_to_c((uint32_t)raw);
            if (sysinfo_is_valid_temp_c(c)) {
                out->has_cpu_temp = true;
                out->cpu_temp_c = c;
                snprintf(out->cpu_source, sizeof out->cpu_source, "SMBIOS Probe");
                IWbemClassObject_Release(obj);
                break;
            }
        }
        IWbemClassObject_Release(obj);
    }
    IEnumWbemClassObject_Release(en);

    if (rows == 0) ctx->probe_empty = true;
}

/* ---------------- Native Windows Storage Drive Temp Readers ---------------- */

typedef struct {
    WORD Index;
    SHORT Temperature;
    SHORT OverThreshold;
    SHORT UnderThreshold;
    BOOLEAN OverThresholdChangable;
    BOOLEAN UnderThresholdChangable;
    BOOLEAN EventGenerated;
    BYTE Reserved0;
    DWORD Reserved1;
} SYSINFO_STORAGE_TEMP_INFO;

typedef struct {
    DWORD Version;
    DWORD Size;
    SHORT CriticalTemperature;
    SHORT WarningTemperature;
    WORD InfoCount;
    BYTE Reserved0[2];
    DWORD Reserved1[2];
    SYSINFO_STORAGE_TEMP_INFO TemperatureInfo[8];
} SYSINFO_STORAGE_TEMP_DATA_DESC;

static bool sample_disk_ioctl_temp(int disk_index, float *temp_out) {
    if (disk_index < 0 || !temp_out) return false;

    wchar_t path[64];
    swprintf(path, sizeof path / sizeof path[0], L"\\\\.\\PhysicalDrive%d", disk_index);

    static const DWORD accesses[2] = { 0u, GENERIC_READ };
    for (int a = 0; a < 2; ++a) {
        HANDLE h = CreateFileW(path, accesses[a], FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;

        STORAGE_PROPERTY_QUERY spq;
        memset(&spq, 0, sizeof spq);
        spq.PropertyId = (STORAGE_PROPERTY_ID)39; /* StorageDeviceTemperatureProperty */
        spq.QueryType = PropertyStandardQuery;

        SYSINFO_STORAGE_TEMP_DATA_DESC desc;
        memset(&desc, 0, sizeof desc);
        DWORD bytes = 0;
        BOOL ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY,
                                  &spq, sizeof spq, &desc, sizeof desc, &bytes, NULL);
        CloseHandle(h);

        if (ok && bytes >= 40 && desc.InfoCount > 0) {
            WORD cnt = desc.InfoCount < 8 ? desc.InfoCount : 8;
            for (WORD i = 0; i < cnt; ++i) {
                float c = (float)desc.TemperatureInfo[i].Temperature;
                if (c >= 5.0f && c <= 105.0f) {
                    *temp_out = c;
                    return true;
                }
            }
        }
    }
    return false;
}

static bool wmi_get_wstr(IWbemClassObject *obj, const wchar_t *prop, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = L'\0';
    VARIANT vt;
    VariantInit(&vt);
    HRESULT hr = IWbemClassObject_Get(obj, prop, 0, &vt, NULL, NULL);
    bool ok = false;
    if (SUCCEEDED(hr) && vt.vt == VT_BSTR && vt.bstrVal && vt.bstrVal[0]) {
        wcsncpy(out, vt.bstrVal, cap - 1);
        out[cap - 1] = L'\0';
        ok = true;
    }
    VariantClear(&vt);
    return ok;
}

static void sample_disks_wmi_storage(sysinfo_thermal_ctx *ctx,
                                     const sysinfo_disk *disks, size_t disk_count,
                                     sysinfo_disk_temp_batch *out) {
    if (!any_disk_temp_missing(out, disk_count)) return;
    IWbemServices *svc = wmi_connect_once(ctx, &ctx->probed_storage, &ctx->wmi_storage,
                                          L"ROOT\\Microsoft\\Windows\\Storage");
    if (!svc) return;

    IEnumWbemClassObject *en = wmi_exec_query(svc, L"SELECT DeviceId, ObjectId FROM MSFT_PhysicalDisk");
    if (!en) return;

    for (;;) {
        IWbemClassObject *obj = NULL;
        ULONG ret = 0;
        if (FAILED(IEnumWbemClassObject_Next(en, 1500, 1, &obj, &ret)) || ret == 0 || !obj) break;

        char dev_id_str[32];
        if (wmi_get_str(obj, L"DeviceId", dev_id_str, sizeof dev_id_str)) {
            char *endp = NULL;
            long did = strtol(dev_id_str, &endp, 10);
            if (endp && endp != dev_id_str) {
                int target = -1;
                for (size_t i = 0; i < disk_count && i < SYSINFO_MAX_DISK_TEMPS; ++i) {
                    if (!out->has_temp[i] && disks[i].disk_index == (int)did) {
                        target = (int)i;
                        break;
                    }
                }
                if (target >= 0) {
                    wchar_t relpath[512];
                    if (wmi_get_wstr(obj, L"__RELPATH", relpath, sizeof relpath / sizeof relpath[0])) {
                        wchar_t aq_buf[640];
                        swprintf(aq_buf, sizeof aq_buf / sizeof aq_buf[0],
                                 L"ASSOCIATORS OF {%ls} WHERE ResultClass=MSFT_StorageReliabilityCounter",
                                 relpath);
                        IEnumWbemClassObject *aen = wmi_exec_query(svc, aq_buf);
                        if (aen) {
                            IWbemClassObject *rc = NULL;
                            ULONG rcret = 0;
                            if (SUCCEEDED(IEnumWbemClassObject_Next(aen, 1500, 1, &rc, &rcret)) &&
                                rcret > 0 && rc) {
                                double tv = 0.0;
                                if (wmi_get_double(rc, L"Temperature", &tv)) {
                                    float c = (float)tv;
                                    if (c >= 5.0f && c <= 105.0f) {
                                        out->has_temp[target] = true;
                                        out->temp_c[target] = c;
                                        snprintf(out->source[target], sizeof out->source[target], "Storage WMI");
                                    }
                                }
                                IWbemClassObject_Release(rc);
                            }
                            IEnumWbemClassObject_Release(aen);
                        }
                    }
                }
            }
        }
        IWbemClassObject_Release(obj);
    }
    IEnumWbemClassObject_Release(en);
}

static void sample_disks_wmi_smart(sysinfo_thermal_ctx *ctx,
                                   const sysinfo_disk *disks, size_t disk_count,
                                   sysinfo_disk_temp_batch *out) {
    if (ctx->smart_wmi_empty || !any_disk_temp_missing(out, disk_count)) return;
    IWbemServices *svc = wmi_connect_once(ctx, &ctx->probed_rootwmi, &ctx->wmi_rootwmi, L"ROOT\\WMI");
    if (!svc) return;

    IEnumWbemClassObject *en = wmi_exec_query(
        svc, L"SELECT InstanceName, VendorSpecific FROM MSStorageDriver_ATAPISmartData WHERE Active=TRUE");
    if (!en) {
        ctx->smart_wmi_empty = true;
        return;
    }

    int rows = 0;
    for (;;) {
        IWbemClassObject *obj = NULL;
        ULONG ret = 0;
        if (FAILED(IEnumWbemClassObject_Next(en, 1500, 1, &obj, &ret)) || ret == 0 || !obj) break;
        rows++;

        char inst[256];
        if (wmi_get_str(obj, L"InstanceName", inst, sizeof inst)) {
            int match = -1;
            /* 1. Exact PnP Device Instance ID match (WMI appends "_0") */
            for (size_t i = 0; i < disk_count && i < SYSINFO_MAX_DISK_TEMPS; ++i) {
                if (out->has_temp[i]) continue;
                if (disks[i].pnp_instance_id[0] &&
                    sysinfo_str_contains_ci(inst, disks[i].pnp_instance_id)) {
                    match = (int)i;
                    break;
                }
            }
            /* 2. Fallback: match model substring when PnP ID unavailable */
            if (match < 0) {
                for (size_t i = 0; i < disk_count && i < SYSINFO_MAX_DISK_TEMPS; ++i) {
                    if (out->has_temp[i]) continue;
                    if (disks[i].model[0] && sysinfo_str_contains_ci(inst, disks[i].model)) {
                        match = (int)i;
                        break;
                    }
                }
            }

            if (match >= 0) {
                VARIANT vt;
                VariantInit(&vt);
                if (SUCCEEDED(IWbemClassObject_Get(obj, L"VendorSpecific", 0, &vt, NULL, NULL)) &&
                    (vt.vt == (VT_ARRAY | VT_UI1)) && vt.parray) {
                    LONG lb = 0, ub = -1;
                    if (SUCCEEDED(SafeArrayGetLBound(vt.parray, 1, &lb)) &&
                        SUCCEEDED(SafeArrayGetUBound(vt.parray, 1, &ub)) && ub >= lb) {
                        const uint8_t *raw = NULL;
                        if (SUCCEEDED(SafeArrayAccessData(vt.parray, (void **)&raw)) && raw) {
                            float c = 0.0f;
                            if (sysinfo_decode_smart_temp_c(raw, (size_t)(ub - lb + 1), &c)) {
                                out->has_temp[match] = true;
                                out->temp_c[match] = c;
                                snprintf(out->source[match], sizeof out->source[match], "SMART");
                            }
                            SafeArrayUnaccessData(vt.parray);
                        }
                    }
                }
                VariantClear(&vt);
            }
        }
        IWbemClassObject_Release(obj);
    }
    IEnumWbemClassObject_Release(en);

    if (rows == 0) ctx->smart_wmi_empty = true;
}

static void sample_disks_all(sysinfo_thermal_ctx *ctx,
                             const sysinfo_disk *disks, size_t disk_count,
                             sysinfo_disk_temp_batch *out) {
    size_t n = disk_count < SYSINFO_MAX_DISK_TEMPS ? disk_count : SYSINFO_MAX_DISK_TEMPS;
    out->count = (int)n;
    for (size_t i = 0; i < n; ++i) {
        out->index[i] = disks[i].disk_index;
        float c = 0.0f;
        if (sample_disk_ioctl_temp(disks[i].disk_index, &c)) {
            out->has_temp[i] = true;
            out->temp_c[i] = c;
            snprintf(out->source[i], sizeof out->source[i], "NVMe / Storage");
        }
    }
    sample_disks_wmi_storage(ctx, disks, n, out);
    sample_disks_wmi_smart(ctx, disks, n, out);

    ctx->disk_cache_valid = true;
    ctx->disk_cache = *out;
}

/* ---------------- Public Thermal API ---------------- */

sysinfo_thermal_ctx *sysinfo_thermal_create(void) {
    sysinfo_thermal_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return NULL;

    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        ctx->com_initialized = true;
    }
    init_d3dkmt(ctx);
    ctx->pawnio = sysinfo_pawnio_create();
    return ctx;
}

void sysinfo_thermal_destroy(sysinfo_thermal_ctx *ctx) {
    if (!ctx) return;

    if (ctx->pawnio) {
        sysinfo_pawnio_destroy(ctx->pawnio);
        ctx->pawnio = NULL;
    }

    if (ctx->nvml_ready && ctx->nvml_shutdown) {
        ctx->nvml_shutdown();
    }
    if (ctx->nvml_mod) FreeLibrary(ctx->nvml_mod);

    if (ctx->adl_ready && ctx->adl_destroy && ctx->adl_ctx) {
        ctx->adl_destroy(ctx->adl_ctx);
    }
    if (ctx->adl_mod) FreeLibrary(ctx->adl_mod);

    if (ctx->igcl_ready && ctx->igcl_close && ctx->igcl_api) {
        ctx->igcl_close(ctx->igcl_api);
    }
    if (ctx->igcl_mod) FreeLibrary(ctx->igcl_mod);
    if (ctx->gdi32_mod) FreeLibrary(ctx->gdi32_mod);

    if (ctx->wmi_storage) IWbemServices_Release(ctx->wmi_storage);
    if (ctx->wmi_rootwmi) IWbemServices_Release(ctx->wmi_rootwmi);
    if (ctx->wmi_cimv2) IWbemServices_Release(ctx->wmi_cimv2);
    if (ctx->wbem_locator) IWbemLocator_Release(ctx->wbem_locator);

    if (ctx->com_initialized) CoUninitialize();
    free(ctx);
}

void sysinfo_thermal_reset_probes(sysinfo_thermal_ctx *ctx) {
    if (!ctx) return;
    ctx->cim_tz_empty = false;
    ctx->acpi_tz_unsupported = false;
    ctx->probe_empty = false;
    ctx->smart_wmi_empty = false;
    ctx->disk_cache_valid = false;
    if (ctx->pawnio) {
        sysinfo_pawnio_reset(ctx->pawnio);
    }
}

void sysinfo_thermal_sample(sysinfo_thermal_ctx *ctx,
                            const sysinfo_gpu *gpus, size_t gpu_count,
                            const sysinfo_disk *disks, size_t disk_count,
                            bool sample_disks,
                            sysinfo_thermal_reading *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->gpu_count = (int)(gpu_count < SYSINFO_MAX_GPU_TEMPS ? gpu_count : SYSINFO_MAX_GPU_TEMPS);
    if (!ctx) return;

    /* 1. Vendor-native GPU APIs (NVML for NVIDIA, ADL for AMD, IGCL for Intel Arc/Xe) */
    sample_gpus_nvml(ctx, gpus, gpu_count, out);
    sample_gpus_adl(ctx, gpus, gpu_count, out);
    sample_gpus_igcl(ctx, gpus, gpu_count, out);

    /* 2. Windows WDDM D3DKMT perf data (covers NVIDIA, AMD, and supported Intel GPUs natively) */
    for (size_t i = 0; i < gpu_count && i < SYSINFO_MAX_GPU_TEMPS; ++i) {
        if (out->gpu_has_temp[i] || gpus[i].is_software) continue;
        float c = 0.0f;
        if (sample_gpu_d3dkmt(ctx, &gpus[i], &c)) {
            out->gpu_has_temp[i] = true;
            out->gpu_temp_c[i] = c;
            snprintf(out->gpu_source[i], sizeof out->gpu_source[i], "WDDM");
        }
    }

    /* 3. Direct hardware sensors via signed PawnIO driver (Intel MSR, AMD SMN, Apple T2 SMC) */
    if (ctx->pawnio) {
        out->pawnio_status = sysinfo_pawnio_get_status(ctx->pawnio);
        bool has_igpu = false;
        float igpu_c = 0.0f;
        char igpu_src[32] = { 0 };
        sysinfo_pawnio_sample(ctx->pawnio,
                              &out->has_cpu_temp, &out->cpu_temp_c, out->cpu_source, sizeof out->cpu_source,
                              &has_igpu, &igpu_c, igpu_src, sizeof igpu_src);
        if (has_igpu) {
            for (size_t i = 0; i < gpu_count && i < SYSINFO_MAX_GPU_TEMPS; ++i) {
                if (!out->gpu_has_temp[i] && !gpus[i].is_software) {
                    out->gpu_has_temp[i] = true;
                    out->gpu_temp_c[i] = igpu_c;
                    snprintf(out->gpu_source[i], sizeof out->gpu_source[i], "%s", igpu_src);
                    break;
                }
            }
        }
    }

    /* 4. Native Windows CPU thermal zones (no-admin PerfCounters -> ACPI -> SMBIOS Probe) */
    if (!out->has_cpu_temp) sample_wmi_cim_thermal_zone(ctx, out);
    if (!out->has_cpu_temp) sample_wmi_acpi_thermal_zone(ctx, out);
    if (!out->has_cpu_temp) sample_wmi_temp_probe(ctx, out);

    /* 5. Native Windows Storage Drive Temperatures (IOCTL -> Storage WMI -> SMART WMI) */
    if (disks && disk_count > 0) {
        if (sample_disks || !ctx->disk_cache_valid) {
            sample_disks_all(ctx, disks, disk_count, &out->disks);
        } else {
            out->disks = ctx->disk_cache;
        }
    }
}
