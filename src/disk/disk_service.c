#define WIN32_LEAN_AND_MEAN
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0602
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif

#include <windows.h>
#include <winioctl.h>
#include <initguid.h>
#include <setupapi.h>
#include <devpkey.h>
#include <cfgmgr32.h>
#include <shellapi.h>
#include <bcrypt.h>

#include "disk_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    DISK_EVENT_CAP = 16,
    DISK_WIPE_CHUNK_BYTES = 4 * 1024 * 1024,   /* 4 MiB page-aligned I/O chunks */
    DISK_VERIFY_CHECKPOINTS = 32,
    DISK_VERIFY_SAMPLE_BYTES = 64 * 1024,      /* 64 KiB spot-check per checkpoint */
    DISK_FREE_FILE_MAX_BYTES = 2ULL * 1024ULL * 1024ULL * 1024ULL, /* 2 GiB (FAT32-safe) */
    DISK_MFT_SCRUB_COUNT = 2048,
    DISK_MAX_LOCKED_VOLS = 32,
};

struct disk_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;

    HANDLE ev_scan;
    HANDLE th_scan;
    HANDLE ev_wipe;
    HANDLE th_wipe;
    HANDLE ev_virus;
    HANDLE th_virus;
    HANDLE ev_bench;
    HANDLE th_bench;

    /* Scan state */
    bool scan_requested;
    bool scan_busy;
    bool scan_loaded;
    uint64_t generation;
    disk_inventory inventory;

    /* S.M.A.R.T. health state */
    bool smart_requested;
    bool smart_busy;
    bool smart_loaded;
    uint64_t smart_generation;
    disk_smart_info *smart_items;
    size_t smart_count;

    /* Speed Benchmark state */
    bool bench_requested;
    disk_bench_request bench_req;
    bool bench_active;
    bool bench_cancelling;
    volatile bool bench_cancel_flag;
    char bench_target[16];
    char bench_phase[96];
    float bench_progress;
    double bench_live_mbps;
    uint64_t bench_generation;
    bool has_bench_result;
    disk_bench_result bench_result;

    /* Fake USB Capacity Test state */
    bool usb_test_requested;
    disk_usb_test_request usb_test_req;
    bool usb_test_active;
    bool usb_test_cancelling;
    volatile bool usb_test_cancel_flag;
    disk_usb_test_mode usb_test_mode;
    char usb_test_target[16];
    char usb_test_phase[96];
    float usb_test_progress;
    uint64_t usb_test_bytes_done;
    uint64_t usb_test_bytes_total;
    double usb_test_speed_bps;
    double usb_test_eta_seconds;
    uint64_t usb_test_generation;
    bool has_usb_test_result;
    disk_usb_test_result usb_test_result;

    /* Active wipe / fix state */
    bool wipe_requested;
    disk_wipe_request active_req;
    bool fix_requested;
    disk_fix_request active_fix_req;
    volatile bool wipe_cancel_flag;

    bool wipe_active;
    bool fix_active;
    bool wipe_cancelling;
    disk_wipe_scope wipe_scope;
    disk_wipe_method wipe_method;
    int wipe_disk_index;
    char wipe_target_label[192];
    char wipe_phase[96];
    int pass_current;
    int pass_total;
    uint64_t pass_bytes_done;
    uint64_t pass_bytes_total;
    uint64_t overall_bytes_done;
    uint64_t overall_bytes_total;
    float overall_progress;
    double speed_bps;
    double eta_seconds;
    double elapsed_seconds;

    /* USB Virus Cleaner & Defender state */
    bool virus_scan_requested;
    char virus_scan_root[16];
    bool virus_scan_busy;
    uint64_t virus_generation;
    disk_virus_report virus_report;

    bool virus_clean_requested;
    bool virus_clean_busy;
    disk_virus_report virus_clean_req_report;
    bool *virus_clean_req_sel;
    size_t virus_clean_req_sel_count;

    bool defender_requested;
    char defender_target[16];
    bool defender_busy;
    bool defender_available;
    volatile bool defender_cancel_flag;
    uint64_t defender_generation;
    bool has_defender_result;
    disk_defender_result defender_result;

    /* Events ring */
    disk_service_event events[DISK_EVENT_CAP];
    size_t event_head;
    size_t event_count;
};

static void lock_svc(disk_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(disk_service *s) { LeaveCriticalSection(&s->mu); }

static void event_push_locked(disk_service *s, const disk_service_event *ev) {
    if (s->event_count >= DISK_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % DISK_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % DISK_EVENT_CAP;
    s->events[idx] = *ev;
    s->event_count++;
}

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

static bool utf8_to_wide(const char *s, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = L'\0';
    if (!s || !s[0]) return true;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
    return n > 0;
}

static void format_win32_error(DWORD code, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (code == ERROR_ACCESS_DENIED) {
        snprintf(out, cap, "Access denied (close apps or Explorer windows using this drive, and ensure Administrator mode).");
        return;
    }
    if (code == ERROR_WRITE_PROTECT) {
        snprintf(out, cap, "Drive is write-protected.");
        return;
    }
    if (code == ERROR_DEV_NOT_EXIST || code == ERROR_DEVICE_NOT_CONNECTED || code == ERROR_NOT_READY) {
        snprintf(out, cap, "Drive was disconnected or is not ready.");
        return;
    }
    if (code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION) {
        snprintf(out, cap, "Drive is locked by another process. Close open files on this drive and retry.");
        return;
    }
    wchar_t wbuf[256] = { 0 };
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, code, 0, wbuf, (DWORD)(sizeof wbuf / sizeof wbuf[0]), NULL);
    if (n > 0) {
        wide_to_utf8(wbuf, out, cap);
        disk_trim_and_sanitize(out);
    } else {
        snprintf(out, cap, "Windows I/O error %lu", (unsigned long)code);
    }
}

/* ---------------- Cryptographic Random Stream (ChaCha20 seeded via BCryptGenRandom) ---------------- */

typedef struct {
    uint32_t state[16];
    uint64_t bytes_since_reseed;
} disk_csprng;

static uint32_t rotl32(uint32_t v, int c) {
    return (v << c) | (v >> (32 - c));
}

#define CHACHA_QR(a, b, c, d) do { \
    a += b; d ^= a; d = rotl32(d, 16); \
    c += d; b ^= c; b = rotl32(b, 12); \
    a += b; d ^= a; d = rotl32(d, 8);  \
    c += d; b ^= c; b = rotl32(b, 7);  \
} while (0)

static void csprng_seed(disk_csprng *rng) {
    uint8_t seed[44];
    NTSTATUS st = BCryptGenRandom(NULL, seed, (ULONG)sizeof seed, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (st != 0) {
        /* Fallback entropy mix if system RNG unavailable */
        LARGE_INTEGER pc;
        QueryPerformanceCounter(&pc);
        uint64_t x = (uint64_t)pc.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32) ^ GetTickCount64();
        for (size_t i = 0; i < sizeof seed; ++i) {
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            seed[i] = (uint8_t)((x * 0x2545F4914F6CDD1DULL) >> 56);
        }
    }
    rng->state[0] = 0x61707865u; /* "expa" */
    rng->state[1] = 0x3320646eu; /* "nd 3" */
    rng->state[2] = 0x79622d32u; /* "2-by" */
    rng->state[3] = 0x6b206574u; /* "te k" */
    memcpy(&rng->state[4], seed, 32);
    rng->state[12] = 1u; /* block counter */
    memcpy(&rng->state[13], seed + 32, 12);
    rng->bytes_since_reseed = 0;
}

static void csprng_fill(disk_csprng *rng, uint8_t *dst, size_t len) {
    if (rng->bytes_since_reseed >= (64ULL * 1024ULL * 1024ULL)) {
        csprng_seed(rng);
    }
    uint32_t block[16];
    size_t pos = 0;
    while (pos < len) {
        memcpy(block, rng->state, sizeof block);
        for (int r = 0; r < 10; ++r) {
            CHACHA_QR(block[0], block[4], block[8],  block[12]);
            CHACHA_QR(block[1], block[5], block[9],  block[13]);
            CHACHA_QR(block[2], block[6], block[10], block[14]);
            CHACHA_QR(block[3], block[7], block[11], block[15]);
            CHACHA_QR(block[0], block[5], block[10], block[15]);
            CHACHA_QR(block[1], block[6], block[11], block[12]);
            CHACHA_QR(block[2], block[7], block[8],  block[13]);
            CHACHA_QR(block[3], block[4], block[9],  block[14]);
        }
        for (int i = 0; i < 16; ++i) block[i] += rng->state[i];
        rng->state[12]++;
        if (rng->state[12] == 0) rng->state[13]++;

        size_t take = len - pos;
        if (take > 64) take = 64;
        memcpy(dst + pos, block, take);
        pos += take;
    }
    rng->bytes_since_reseed += len;
}

static uint64_t fnv1a_64(const uint8_t *data, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint64_t)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static void fill_pass_buffer(disk_csprng *rng, const disk_wipe_pass_spec *pass,
                             uint8_t *buf, size_t len) {
    switch (pass->kind) {
    case DISK_PASS_ZERO:
        memset(buf, 0x00, len);
        break;
    case DISK_PASS_ONES:
        memset(buf, 0xFF, len);
        break;
    case DISK_PASS_BYTE:
        memset(buf, pass->byte_value, len);
        break;
    case DISK_PASS_RANDOM:
    default:
        csprng_fill(rng, buf, len);
        break;
    }
}

/* ---------------- Bus & Disk Property Enumeration ---------------- */

static const char *bus_type_name(STORAGE_BUS_TYPE bus) {
    switch (bus) {
    case BusTypeScsi:              return "SCSI";
    case BusTypeAtapi:             return "ATAPI";
    case BusTypeAta:               return "ATA";
    case BusType1394:              return "FireWire";
    case BusTypeSsa:               return "SSA";
    case BusTypeFibre:             return "Fibre";
    case BusTypeUsb:               return "USB";
    case BusTypeRAID:              return "RAID";
    case BusTypeiScsi:             return "iSCSI";
    case BusTypeSas:               return "SAS";
    case BusTypeSata:              return "SATA";
    case BusTypeSd:                return "SD";
    case BusTypeMmc:               return "MMC";
    case BusTypeVirtual:           return "Virtual";
    case BusTypeFileBackedVirtual: return "Virtual";
    case BusTypeSpaces:            return "Storage Spaces";
    case BusTypeNvme:              return "NVMe";
    default:                       return "Unknown";
    }
}

static void copy_storage_string(const BYTE *base, DWORD total_len, DWORD offset,
                                char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (offset == 0 || offset >= total_len) return;
    size_t max_src = (size_t)(total_len - offset);
    size_t len = 0;
    while (len < max_src && base[offset + len] != '\0') ++len;
    size_t take = len < cap - 1 ? len : cap - 1;
    memcpy(out, base + offset, take);
    out[take] = '\0';
    disk_trim_and_sanitize(out);
}

static size_t query_volume_disk_numbers(const wchar_t *vol_device_path, int *out_disks, size_t max_disks) {
    if (!vol_device_path || !out_disks || max_disks == 0) return 0;
    HANDLE h = CreateFileW(vol_device_path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;

    BYTE buf[sizeof(VOLUME_DISK_EXTENTS) + 16 * sizeof(DISK_EXTENT)];
    memset(buf, 0, sizeof buf);
    DWORD bytes = 0;
    size_t count = 0;
    if (DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
                        NULL, 0, buf, sizeof buf, &bytes, NULL)) {
        const VOLUME_DISK_EXTENTS *vde = (const VOLUME_DISK_EXTENTS *)buf;
        for (DWORD i = 0; i < vde->NumberOfDiskExtents && count < max_disks; ++i) {
            int dn = (int)vde->Extents[i].DiskNumber;
            bool dup = false;
            for (size_t j = 0; j < count; ++j) {
                if (out_disks[j] == dn) { dup = true; break; }
            }
            if (!dup) out_disks[count++] = dn;
        }
    }
    CloseHandle(h);
    return count;
}

static int query_drive_letter_disk_index(wchar_t letter) {
    if (!iswalpha(letter)) return -1;
    wchar_t dev[16];
    swprintf(dev, 16, L"\\\\.\\%c:", towupper(letter));
    int disks[4];
    if (query_volume_disk_numbers(dev, disks, 4) > 0) {
        return disks[0];
    }
    return -1;
}

static void mark_pagefile_disks(disk_inventory *inv) {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management",
                      0, KEY_READ, &key) != ERROR_SUCCESS) {
        return;
    }
    wchar_t buf[2048] = { 0 };
    DWORD type = 0;
    DWORD bytes = sizeof buf - sizeof(wchar_t);
    LONG r = RegQueryValueExW(key, L"ExistingPageFiles", NULL, &type, (LPBYTE)buf, &bytes);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS || type != REG_MULTI_SZ) return;

    for (const wchar_t *p = buf; *p; p += wcslen(p) + 1) {
        const wchar_t *colon = wcschr(p, L':');
        if (colon && colon > p && iswalpha(colon[-1])) {
            int dn = query_drive_letter_disk_index(colon[-1]);
            if (dn >= 0) {
                for (size_t i = 0; i < inv->drive_count; ++i) {
                    if (inv->drives[i].disk_index == dn) {
                        inv->drives[i].has_pagefile = true;
                    }
                }
            }
        }
    }
}

static void collect_volumes(disk_inventory *inv, wchar_t sys_letter, wchar_t win_letter, wchar_t exe_letter) {
    wchar_t drives[512] = { 0 };
    DWORD len = GetLogicalDriveStringsW((DWORD)(sizeof drives / sizeof drives[0]) - 1, drives);
    if (len == 0) return;

    for (const wchar_t *p = drives; *p; p += wcslen(p) + 1) {
        UINT dtype = GetDriveTypeW(p);
        if (dtype != DRIVE_FIXED && dtype != DRIVE_REMOVABLE) continue;

        ULARGE_INTEGER avail, total, free_b;
        if (!GetDiskFreeSpaceExW(p, &avail, &total, &free_b) || total.QuadPart == 0) {
            continue; /* Skip empty card reader slots */
        }

        disk_volume_info v;
        memset(&v, 0, sizeof v);
        v.disk_index = -1;
        v.drive_type = (uint32_t)dtype;
        wide_to_utf8(p, v.root_path, sizeof v.root_path);

        wchar_t letter = towupper(p[0]);
        v.is_system_volume = (letter == sys_letter || letter == win_letter);
        v.hosts_winkit = (exe_letter != 0 && letter == exe_letter);

        v.total_bytes = total.QuadPart;
        v.free_bytes = free_b.QuadPart;
        v.used_bytes = v.total_bytes >= v.free_bytes ? (v.total_bytes - v.free_bytes) : 0;
        v.used_percent = v.total_bytes > 0
            ? (float)((double)v.used_bytes * 100.0 / (double)v.total_bytes) : 0.0f;

        wchar_t wlabel[64] = { 0 };
        wchar_t wfs[32] = { 0 };
        DWORD fs_flags = 0;
        if (GetVolumeInformationW(p, wlabel, 64, NULL, NULL, &fs_flags, wfs, 32)) {
            wide_to_utf8(wlabel, v.label, sizeof v.label);
            wide_to_utf8(wfs, v.filesystem, sizeof v.filesystem);
            if (fs_flags & FILE_READ_ONLY_VOLUME) v.is_read_only = true;
        }

        wchar_t wguid[64] = { 0 };
        if (GetVolumeNameForVolumeMountPointW(p, wguid, 64)) {
            wide_to_utf8(wguid, v.volume_guid, sizeof v.volume_guid);
        }

        v.disk_index = query_drive_letter_disk_index(letter);
        disk_inventory_push_volume(inv, &v);
    }
}

static bool query_single_physical_disk(HANDLE h, const wchar_t *open_path,
                                       HDEVINFO hinfo, SP_DEVINFO_DATA *devdata,
                                       disk_drive_info *dk) {
    memset(dk, 0, sizeof *dk);
    dk->disk_index = -1;
    dk->sector_size = 512;

    STORAGE_DEVICE_NUMBER sdn;
    memset(&sdn, 0, sizeof sdn);
    DWORD bytes = 0;
    if (!DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0,
                         &sdn, sizeof sdn, &bytes, NULL)) {
        return false;
    }
    dk->disk_index = (int)sdn.DeviceNumber;
    snprintf(dk->device_path, sizeof dk->device_path, "\\\\.\\PhysicalDrive%d", dk->disk_index);

    if (hinfo && devdata) {
        wchar_t wpnp[256] = { 0 };
        if (SetupDiGetDeviceInstanceIdW(hinfo, devdata, wpnp,
                                        (DWORD)(sizeof wpnp / sizeof wpnp[0]), NULL)) {
            wide_to_utf8(wpnp, dk->pnp_instance_id, sizeof dk->pnp_instance_id);
        }
    }

    /* StorageDeviceProperty (works without admin) */
    STORAGE_PROPERTY_QUERY spq;
    memset(&spq, 0, sizeof spq);
    spq.PropertyId = StorageDeviceProperty;
    spq.QueryType = PropertyStandardQuery;
    BYTE prop_buf[1024];
    memset(prop_buf, 0, sizeof prop_buf);
    STORAGE_BUS_TYPE bus = BusTypeUnknown;
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &spq, sizeof spq,
                        prop_buf, sizeof prop_buf, &bytes, NULL) &&
        bytes >= sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
        const STORAGE_DEVICE_DESCRIPTOR *desc = (const STORAGE_DEVICE_DESCRIPTOR *)prop_buf;
        bus = desc->BusType;
        dk->is_removable = desc->RemovableMedia != 0;
        snprintf(dk->bus_type, sizeof dk->bus_type, "%s", bus_type_name(bus));

        char prod[128] = { 0 };
        copy_storage_string(prop_buf, bytes, desc->VendorIdOffset, dk->vendor, sizeof dk->vendor);
        copy_storage_string(prop_buf, bytes, desc->ProductIdOffset, prod, sizeof prod);
        copy_storage_string(prop_buf, bytes, desc->ProductRevisionOffset, dk->firmware, sizeof dk->firmware);
        copy_storage_string(prop_buf, bytes, desc->SerialNumberOffset, dk->serial, sizeof dk->serial);

        if (dk->vendor[0] && prod[0] && !winkit_str_contains_ci(prod, dk->vendor)) {
            snprintf(dk->model, sizeof dk->model, "%s %s", dk->vendor, prod);
        } else if (prod[0]) {
            snprintf(dk->model, sizeof dk->model, "%s", prod);
        } else if (dk->vendor[0]) {
            snprintf(dk->model, sizeof dk->model, "%s", dk->vendor);
        }
    } else {
        snprintf(dk->bus_type, sizeof dk->bus_type, "Unknown");
    }

    /* FriendlyName fallback via SetupAPI */
    if (!dk->model[0] && hinfo && devdata) {
        DEVPROPTYPE pt = 0;
        BYTE nbuf[512] = { 0 };
        DWORD nreq = 0;
        if (SetupDiGetDevicePropertyW(hinfo, devdata, &DEVPKEY_Device_FriendlyName,
                                      &pt, nbuf, sizeof nbuf - sizeof(wchar_t), &nreq, 0) &&
            pt == DEVPROP_TYPE_STRING) {
            wide_to_utf8((const wchar_t *)nbuf, dk->model, sizeof dk->model);
            disk_trim_and_sanitize(dk->model);
        }
    }
    if (!dk->model[0]) {
        snprintf(dk->model, sizeof dk->model, "Disk %d", dk->disk_index);
    }

    /* Seek penalty (SSD vs HDD) */
    bool has_seek = false;
    bool incurs_seek = false;
    memset(&spq, 0, sizeof spq);
    spq.PropertyId = StorageDeviceSeekPenaltyProperty;
    spq.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR seek_desc;
    memset(&seek_desc, 0, sizeof seek_desc);
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &spq, sizeof spq,
                        &seek_desc, sizeof seek_desc, &bytes, NULL) &&
        bytes >= sizeof seek_desc) {
        has_seek = true;
        incurs_seek = seek_desc.IncursSeekPenalty != 0;
    }

    /* TRIM property */
    memset(&spq, 0, sizeof spq);
    spq.PropertyId = StorageDeviceTrimProperty;
    spq.QueryType = PropertyStandardQuery;
    DEVICE_TRIM_DESCRIPTOR trim_desc;
    memset(&trim_desc, 0, sizeof trim_desc);
    if (DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &spq, sizeof spq,
                        &trim_desc, sizeof trim_desc, &bytes, NULL) &&
        bytes >= sizeof trim_desc) {
        dk->trim_enabled = trim_desc.TrimEnabled != 0;
    }

    dk->category = disk_classify_device(dk->bus_type, dk->is_removable);
    dk->can_eject = (dk->category == DISK_CAT_EXTERNAL_DRIVE || dk->category == DISK_CAT_USB_REMOVABLE);

    if (bus == BusTypeNvme) {
        snprintf(dk->media_type, sizeof dk->media_type, "NVMe SSD");
        dk->is_ssd = true;
    } else if (bus == BusTypeSd || bus == BusTypeMmc) {
        snprintf(dk->media_type, sizeof dk->media_type, "SD / Memory Card");
        dk->is_ssd = true;
    } else if (bus == BusTypeUsb && dk->is_removable) {
        snprintf(dk->media_type, sizeof dk->media_type, "USB Flash");
        dk->is_ssd = true;
    } else if (bus == BusTypeVirtual || bus == BusTypeFileBackedVirtual || bus == BusTypeSpaces) {
        snprintf(dk->media_type, sizeof dk->media_type, "Virtual Disk");
    } else if (has_seek) {
        dk->is_ssd = !incurs_seek;
        snprintf(dk->media_type, sizeof dk->media_type, dk->is_ssd ? "SSD" : "HDD");
    } else if (winkit_str_contains_ci(dk->model, "SSD") || winkit_str_contains_ci(dk->model, "NVMe") ||
               winkit_str_contains_ci(dk->model, "Flash")) {
        dk->is_ssd = true;
        snprintf(dk->media_type, sizeof dk->media_type, "SSD");
    } else if (dk->is_removable) {
        snprintf(dk->media_type, sizeof dk->media_type, "Removable");
        dk->is_ssd = true;
    } else {
        snprintf(dk->media_type, sizeof dk->media_type, "HDD / Disk");
    }

    /* Geometry & capacity (works without admin) */
    DISK_GEOMETRY_EX geom;
    memset(&geom, 0, sizeof geom);
    BOOL geom_ok = DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0,
                                   &geom, sizeof geom, &bytes, NULL);
    DWORD geom_err = geom_ok ? 0 : GetLastError();
    if (geom_ok) {
        if (geom.DiskSize.QuadPart > 0) dk->size_bytes = (uint64_t)geom.DiskSize.QuadPart;
        if (geom.Geometry.BytesPerSector >= 512 && geom.Geometry.BytesPerSector <= 65536) {
            dk->sector_size = (uint32_t)geom.Geometry.BytesPerSector;
        }
    } else if (geom_err == ERROR_NOT_READY && dk->is_removable) {
        /* Empty card-reader slot with no inserted card */
        return false;
    }

    /* Disk attributes (read-only / offline) */
    GET_DISK_ATTRIBUTES attrs;
    memset(&attrs, 0, sizeof attrs);
    if (DeviceIoControl(h, IOCTL_DISK_GET_DISK_ATTRIBUTES, NULL, 0,
                        &attrs, sizeof attrs, &bytes, NULL)) {
        if (attrs.Attributes & DISK_ATTRIBUTE_READ_ONLY) dk->is_read_only = true;
        if (attrs.Attributes & DISK_ATTRIBUTE_OFFLINE) dk->is_offline = true;
    }

    /* Write-protect check */
    if (!DeviceIoControl(h, IOCTL_DISK_IS_WRITABLE, NULL, 0, NULL, 0, &bytes, NULL)) {
        if (GetLastError() == ERROR_WRITE_PROTECT) {
            dk->is_read_only = true;
        }
    }

    /* Optional read-handle queries (partition style GPT/MBR/RAW + exact length fallback) */
    if (open_path && open_path[0]) {
        HANDLE hread = CreateFileW(open_path, GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   NULL, OPEN_EXISTING, 0, NULL);
        if (hread != INVALID_HANDLE_VALUE) {
            if (dk->size_bytes == 0) {
                GET_LENGTH_INFORMATION gli;
                if (DeviceIoControl(hread, IOCTL_DISK_GET_LENGTH_INFO, NULL, 0,
                                    &gli, sizeof gli, &bytes, NULL) &&
                    gli.Length.QuadPart > 0) {
                    dk->size_bytes = (uint64_t)gli.Length.QuadPart;
                }
            }
            size_t lcap = sizeof(DRIVE_LAYOUT_INFORMATION_EX) + 128 * sizeof(PARTITION_INFORMATION_EX);
            BYTE *lbuf = calloc(1, lcap);
            if (lbuf) {
                if (DeviceIoControl(hread, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0,
                                    lbuf, (DWORD)lcap, &bytes, NULL)) {
                    const DRIVE_LAYOUT_INFORMATION_EX *lay = (const DRIVE_LAYOUT_INFORMATION_EX *)lbuf;
                    if (lay->PartitionStyle == PARTITION_STYLE_GPT) dk->part_style = DISK_PART_GPT;
                    else if (lay->PartitionStyle == PARTITION_STYLE_MBR) dk->part_style = DISK_PART_MBR;
                    else if (lay->PartitionStyle == PARTITION_STYLE_RAW) dk->part_style = DISK_PART_RAW;

                    uint32_t valid_parts = 0;
                    for (DWORD pi = 0; pi < lay->PartitionCount && pi < 128; ++pi) {
                        const PARTITION_INFORMATION_EX *pe = &lay->PartitionEntry[pi];
                        if (pe->PartitionLength.QuadPart > 0) {
                            if (lay->PartitionStyle == PARTITION_STYLE_MBR &&
                                pe->Mbr.PartitionType == PARTITION_ENTRY_UNUSED) {
                                continue;
                            }
                            valid_parts++;
                        }
                    }
                    dk->partition_count = valid_parts;
                }
                free(lbuf);
            }
            CloseHandle(hread);
        }
    }

    return true;
}

static bool inventory_has_disk_index(const disk_inventory *inv, int disk_index) {
    for (size_t i = 0; i < inv->drive_count; ++i) {
        if (inv->drives[i].disk_index == disk_index) return true;
    }
    return false;
}

bool disk_enumerate_all(disk_inventory *out) {
    if (!out) return false;
    disk_inventory_clear(out);

    /* Identify Windows system drive letter & WinKit exe drive letter */
    wchar_t sys_dir[MAX_PATH] = { 0 };
    wchar_t win_dir[MAX_PATH] = { 0 };
    wchar_t exe_path[MAX_PATH] = { 0 };
    wchar_t sys_letter = L'C';
    wchar_t win_letter = L'C';
    wchar_t exe_letter = 0;

    if (GetSystemDirectoryW(sys_dir, MAX_PATH) >= 2 && sys_dir[1] == L':') {
        sys_letter = towupper(sys_dir[0]);
    }
    if (GetWindowsDirectoryW(win_dir, MAX_PATH) >= 2 && win_dir[1] == L':') {
        win_letter = towupper(win_dir[0]);
    }
    if (GetModuleFileNameW(NULL, exe_path, MAX_PATH) >= 2 && exe_path[1] == L':') {
        exe_letter = towupper(exe_path[0]);
    }

    out->system_disk_index = query_drive_letter_disk_index(sys_letter);
    if (out->system_disk_index < 0 && win_letter != sys_letter) {
        out->system_disk_index = query_drive_letter_disk_index(win_letter);
    }
    if (exe_letter != 0) {
        out->winkit_disk_index = query_drive_letter_disk_index(exe_letter);
    }

    /* 1. Collect all mounted fixed/removable volumes */
    collect_volumes(out, sys_letter, win_letter, exe_letter);

    /* 2. Enumerate physical disks via SetupAPI (captures internal, external HDD/SSD, USB, SD, virtual) */
    HDEVINFO hinfo = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_DISK, NULL, NULL,
                                          DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (hinfo != INVALID_HANDLE_VALUE) {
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
            if (h != INVALID_HANDLE_VALUE) {
                disk_drive_info dk;
                if (query_single_physical_disk(h, detail->DevicePath, hinfo, &devdata, &dk)) {
                    if (!inventory_has_disk_index(out, dk.disk_index)) {
                        disk_inventory_push_drive(out, &dk);
                    }
                }
                CloseHandle(h);
            }
            free(detail);
        }
        SetupDiDestroyDeviceInfoList(hinfo);
    }

    /* 3. Fallback probe for \\.\PhysicalDrive0..31 in case any virtual/driver disk wasn't in SetupAPI */
    for (int n = 0; n < 32; ++n) {
        if (inventory_has_disk_index(out, n)) continue;
        wchar_t path[48];
        swprintf(path, 48, L"\\\\.\\PhysicalDrive%d", n);
        HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) continue;
        disk_drive_info dk;
        if (query_single_physical_disk(h, path, NULL, NULL, &dk)) {
            if (!inventory_has_disk_index(out, dk.disk_index)) {
                disk_inventory_push_drive(out, &dk);
            }
        }
        CloseHandle(h);
    }

    /* 4. Attach volumes to their physical disks & propagate protection flags */
    for (size_t di = 0; di < out->drive_count; ++di) {
        disk_drive_info *dk = &out->drives[di];
        if (out->system_disk_index >= 0 && dk->disk_index == out->system_disk_index) {
            dk->is_system_disk = true;
        }
        if (out->winkit_disk_index >= 0 && dk->disk_index == out->winkit_disk_index) {
            dk->hosts_winkit = true;
        }

        uint64_t vol_sum = 0;
        size_t letters_pos = 0;
        dk->drive_letters[0] = '\0';
        dk->volume_count = 0;

        for (size_t vi = 0; vi < out->volume_count; ++vi) {
            const disk_volume_info *v = &out->volumes[vi];
            if (v->disk_index != dk->disk_index) continue;

            vol_sum += v->total_bytes;
            if (v->is_system_volume) {
                dk->is_system_disk = true;
                if (out->system_disk_index < 0) out->system_disk_index = dk->disk_index;
            }
            if (v->hosts_winkit) dk->hosts_winkit = true;

            if (dk->volume_count < DISK_MAX_VOLUMES_PER_DISK) {
                dk->volumes[dk->volume_count++] = *v;
            }
            char ltr[4] = { v->root_path[0], ':', '\0', '\0' };
            int added = snprintf(dk->drive_letters + letters_pos,
                                 sizeof dk->drive_letters - letters_pos,
                                 "%s%s", letters_pos > 0 ? ", " : "", ltr);
            if (added > 0 && letters_pos + (size_t)added < sizeof dk->drive_letters) {
                letters_pos += (size_t)added;
            }
        }
        if (dk->size_bytes == 0 && vol_sum > 0) {
            dk->size_bytes = vol_sum;
        }
        if (dk->is_system_disk) {
            dk->can_eject = false;
        }
    }

    /* 5. Mark disks hosting active Windows pagefiles */
    mark_pagefile_disks(out);

    /* 6. Sort physical disks ascending by disk_index */
    for (size_t i = 0; i < out->drive_count; ++i) {
        for (size_t j = i + 1; j < out->drive_count; ++j) {
            if (out->drives[j].disk_index < out->drives[i].disk_index) {
                disk_drive_info tmp = out->drives[i];
                out->drives[i] = out->drives[j];
                out->drives[j] = tmp;
            }
        }
    }

    /* Timestamp */
    time_t now = time(NULL);
    struct tm tm_buf;
#if defined(_MSC_VER) || defined(__MINGW32__)
    if (localtime_s(&tm_buf, &now) == 0)
#else
    struct tm *ptm = localtime(&now);
    if (ptm && (tm_buf = *ptm, true))
#endif
    {
        snprintf(out->collected_at, sizeof out->collected_at, "%04d-%02d-%02d %02d:%02d:%02d",
                 tm_buf.tm_year + 1900, tm_buf.tm_mon + 1, tm_buf.tm_mday,
                 tm_buf.tm_hour, tm_buf.tm_min, tm_buf.tm_sec);
    }

    return true;
}

/* ---------------- Core Raw Overwrite & Verification Engine ---------------- */

typedef struct {
    uint64_t offset;
    uint32_t length;
    uint64_t expected_hash;
    bool hash_started;
    bool constant_byte;
    uint8_t expected_byte;
} verify_checkpoint;

typedef void (*wipe_progress_cb)(void *user, const char *phase,
                                 int pass_cur, int pass_tot,
                                 uint64_t pass_done, uint64_t pass_total,
                                 uint64_t overall_done, uint64_t overall_total,
                                 double speed_bps, double eta_sec, double elapsed_sec);

static void build_verify_checkpoints(verify_checkpoint *cps, size_t *count_out,
                                     uint64_t total_len, uint32_t sector_size,
                                     const disk_wipe_pass_spec *final_pass) {
    *count_out = 0;
    if (total_len == 0 || sector_size == 0) return;
    uint32_t sample = DISK_VERIFY_SAMPLE_BYTES;
    if (sample < sector_size) sample = sector_size;
    sample = (sample / sector_size) * sector_size;
    if (sample == 0) sample = sector_size;
    if (total_len < sample) {
        sample = (uint32_t)((total_len / sector_size) * sector_size);
        if (sample == 0) return;
    }

    uint64_t max_off = total_len - sample;
    size_t n = (total_len <= (uint64_t)sample * 2ULL) ? 1 : DISK_VERIFY_CHECKPOINTS;
    if (n > DISK_VERIFY_CHECKPOINTS) n = DISK_VERIFY_CHECKPOINTS;

    size_t out = 0;
    for (size_t i = 0; i < n; ++i) {
        uint64_t off = (n == 1) ? 0 : (max_off * i) / (n - 1);
        off = (off / sector_size) * sector_size;
        if (off + sample > total_len) {
            off = ((total_len - sample) / sector_size) * sector_size;
        }
        bool dup = false;
        for (size_t j = 0; j < out; ++j) {
            if (cps[j].offset == off) { dup = true; break; }
        }
        if (dup) continue;
        cps[out].offset = off;
        cps[out].length = sample;
        cps[out].expected_hash = 14695981039346656037ULL;
        cps[out].hash_started = false;
        cps[out].constant_byte = (final_pass->kind != DISK_PASS_RANDOM);
        cps[out].expected_byte = (final_pass->kind == DISK_PASS_ONES) ? 0xFF
                               : (final_pass->kind == DISK_PASS_BYTE) ? final_pass->byte_value
                               : 0x00;
        out++;
    }
    *count_out = out;
}

static bool overwrite_handle_passes(HANDLE h, uint64_t length_bytes, uint32_t sector_size,
                                    disk_wipe_method method, bool verify,
                                    const volatile bool *cancel_flag,
                                    wipe_progress_cb progress_cb, void *cb_user,
                                    uint64_t *bytes_written_out, bool *verified_out,
                                    bool *cancelled_out, char *err, size_t err_cap) {
    if (bytes_written_out) *bytes_written_out = 0;
    if (verified_out) *verified_out = false;
    if (cancelled_out) *cancelled_out = false;

    const disk_wipe_method_def *mdef = disk_wipe_method_get(method);
    if (!mdef || mdef->pass_count <= 0) {
        snprintf(err, err_cap, "Invalid wipe method.");
        return false;
    }
    if (sector_size < 512 || (sector_size & (sector_size - 1)) != 0) {
        sector_size = 512;
    }

    /* Align total length down to sector boundary */
    uint64_t aligned_len = (length_bytes / sector_size) * sector_size;
    if (aligned_len == 0) {
        snprintf(err, err_cap, "Target size is zero or smaller than one sector.");
        return false;
    }

    size_t chunk_size = DISK_WIPE_CHUNK_BYTES;
    if (chunk_size < sector_size) chunk_size = sector_size;
    chunk_size = (chunk_size / sector_size) * sector_size;

    uint8_t *io_buf = VirtualAlloc(NULL, chunk_size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!io_buf) {
        snprintf(err, err_cap, "Out of memory allocating wipe buffer.");
        return false;
    }

    disk_csprng rng;
    csprng_seed(&rng);

    verify_checkpoint cps[DISK_VERIFY_CHECKPOINTS];
    size_t cp_count = 0;
    if (verify) {
        build_verify_checkpoints(cps, &cp_count, aligned_len, sector_size,
                                 &mdef->passes[mdef->pass_count - 1]);
    }

    uint64_t overall_total = aligned_len * (uint64_t)mdef->pass_count;
    uint64_t overall_done = 0;
    uint64_t start_ms = GetTickCount64();
    uint64_t last_cb_ms = 0;
    bool ok = true;

    for (int p = 0; p < mdef->pass_count && ok; ++p) {
        if (cancel_flag && *cancel_flag) {
            if (cancelled_out) *cancelled_out = true;
            ok = false;
            break;
        }
        const disk_wipe_pass_spec *pass = &mdef->passes[p];
        bool is_final_pass = (p == mdef->pass_count - 1);
        bool is_random_pass = (pass->kind == DISK_PASS_RANDOM);
        if (is_random_pass) {
            csprng_seed(&rng);
        } else {
            fill_pass_buffer(&rng, pass, io_buf, chunk_size);
        }

        LARGE_INTEGER zero_pos;
        zero_pos.QuadPart = 0;
        if (!SetFilePointerEx(h, zero_pos, NULL, FILE_BEGIN)) {
            format_win32_error(GetLastError(), err, err_cap);
            ok = false;
            break;
        }

        char phase[96];
        snprintf(phase, sizeof phase, "Pass %d/%d · %s", p + 1, mdef->pass_count, pass->label);

        uint64_t offset = 0;
        while (offset < aligned_len) {
            if (cancel_flag && *cancel_flag) {
                if (cancelled_out) *cancelled_out = true;
                ok = false;
                break;
            }

            uint64_t rem = aligned_len - offset;
            DWORD to_write = (rem >= (uint64_t)chunk_size) ? (DWORD)chunk_size : (DWORD)rem;

            if (is_random_pass) {
                fill_pass_buffer(&rng, pass, io_buf, to_write);
            }

            /* Update incremental expected hashes for verification checkpoints overlapping this chunk */
            if (verify && is_final_pass && is_random_pass) {
                uint64_t chunk_end = offset + (uint64_t)to_write;
                for (size_t ci = 0; ci < cp_count; ++ci) {
                    uint64_t cp_start = cps[ci].offset;
                    uint64_t cp_end = cp_start + cps[ci].length;
                    if (cp_end <= offset || cp_start >= chunk_end) continue;
                    uint64_t lo = cp_start > offset ? cp_start : offset;
                    uint64_t hi = cp_end < chunk_end ? cp_end : chunk_end;
                    size_t rel = (size_t)(lo - offset);
                    size_t span = (size_t)(hi - lo);
                    uint64_t hval = cps[ci].expected_hash;
                    for (size_t b = 0; b < span; ++b) {
                        hval ^= (uint64_t)io_buf[rel + b];
                        hval *= 1099511628211ULL;
                    }
                    cps[ci].expected_hash = hval;
                    cps[ci].hash_started = true;
                }
            }

            DWORD written = 0;
            if (!WriteFile(h, io_buf, to_write, &written, NULL) || written != to_write) {
                DWORD le = GetLastError();
                if (le == 0) le = ERROR_WRITE_FAULT;
                format_win32_error(le, err, err_cap);
                ok = false;
                break;
            }

            offset += written;
            overall_done += written;

            uint64_t now_ms = GetTickCount64();
            if (progress_cb && (now_ms - last_cb_ms >= 100 || offset >= aligned_len)) {
                last_cb_ms = now_ms;
                double elapsed = (double)(now_ms - start_ms) / 1000.0;
                double speed = elapsed > 0.05 ? ((double)overall_done / elapsed) : 0.0;
                double eta = (speed > 1.0 && overall_total >= overall_done)
                    ? ((double)(overall_total - overall_done) / speed) : -1.0;
                progress_cb(cb_user, phase, p + 1, mdef->pass_count,
                            offset, aligned_len, overall_done, overall_total,
                            speed, eta, elapsed);
            }
        }

        if (ok) {
            FlushFileBuffers(h);
        }
    }

    /* Post-wipe readback verification */
    if (ok && verify && cp_count > 0) {
        if (progress_cb) {
            double elapsed = (double)(GetTickCount64() - start_ms) / 1000.0;
            progress_cb(cb_user, "Verifying wiped sectors…", mdef->pass_count, mdef->pass_count,
                        aligned_len, aligned_len, overall_total, overall_total,
                        0.0, 0.0, elapsed);
        }

        bool all_verified = true;
        for (size_t ci = 0; ci < cp_count; ++ci) {
            if (cancel_flag && *cancel_flag) {
                if (cancelled_out) *cancelled_out = true;
                ok = false;
                all_verified = false;
                break;
            }
            LARGE_INTEGER pos;
            pos.QuadPart = (LONGLONG)cps[ci].offset;
            if (!SetFilePointerEx(h, pos, NULL, FILE_BEGIN)) {
                format_win32_error(GetLastError(), err, err_cap);
                ok = false;
                all_verified = false;
                break;
            }
            DWORD got = 0;
            if (!ReadFile(h, io_buf, cps[ci].length, &got, NULL) || got != cps[ci].length) {
                format_win32_error(GetLastError(), err, err_cap);
                ok = false;
                all_verified = false;
                break;
            }
            if (cps[ci].constant_byte) {
                uint8_t exp = cps[ci].expected_byte;
                for (DWORD b = 0; b < got; ++b) {
                    if (io_buf[b] != exp) {
                        snprintf(err, err_cap,
                                 "Verification failed at offset %llu (expected 0x%02X, read 0x%02X).",
                                 (unsigned long long)(cps[ci].offset + b), (unsigned)exp, (unsigned)io_buf[b]);
                        ok = false;
                        all_verified = false;
                        break;
                    }
                }
                if (!all_verified) break;
            } else if (cps[ci].hash_started) {
                uint64_t actual = fnv1a_64(io_buf, got);
                if (actual != cps[ci].expected_hash) {
                    snprintf(err, err_cap,
                             "Verification mismatch at offset %llu (written random data did not persist).",
                             (unsigned long long)cps[ci].offset);
                    ok = false;
                    all_verified = false;
                    break;
                }
            }
        }
        if (verified_out) *verified_out = all_verified;
    }

    VirtualFree(io_buf, 0, MEM_RELEASE);
    if (bytes_written_out) *bytes_written_out = overall_done;
    return ok;
}

/* ---------------- Lock & Dismount All Volumes on a Physical Disk ---------------- */

static size_t lock_and_dismount_disk_volumes(int target_disk_index,
                                             HANDLE *locked_handles, size_t max_handles) {
    size_t count = 0;
    wchar_t vol_name[MAX_PATH] = { 0 };
    HANDLE hfind = FindFirstVolumeW(vol_name, MAX_PATH);
    if (hfind == INVALID_HANDLE_VALUE) return 0;

    do {
        size_t vlen = wcslen(vol_name);
        if (vlen > 0 && vol_name[vlen - 1] == L'\\') {
            vol_name[vlen - 1] = L'\0'; /* Strip trailing backslash to open volume device */
        }

        int disks[16];
        size_t nd = query_volume_disk_numbers(vol_name, disks, 16);
        bool touches_target = false;
        for (size_t i = 0; i < nd; ++i) {
            if (disks[i] == target_disk_index) {
                touches_target = true;
                break;
            }
        }
        if (!touches_target) continue;

        HANDLE hv = CreateFileW(vol_name, GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE,
                                NULL, OPEN_EXISTING, 0, NULL);
        if (hv == INVALID_HANDLE_VALUE) continue;

        DWORD bytes = 0;
        for (int attempt = 0; attempt < 5; ++attempt) {
            if (DeviceIoControl(hv, FSCTL_LOCK_VOLUME, NULL, 0, NULL, 0, &bytes, NULL)) {
                break;
            }
            Sleep(120);
        }
        /* Always dismount to detach filesystem drivers even if Explorer had a transient handle */
        DeviceIoControl(hv, FSCTL_DISMOUNT_VOLUME, NULL, 0, NULL, 0, &bytes, NULL);

        if (count < max_handles) {
            locked_handles[count++] = hv;
        } else {
            CloseHandle(hv);
        }
    } while (FindNextVolumeW(hfind, vol_name, MAX_PATH));

    FindVolumeClose(hfind);
    return count;
}

static void release_locked_volumes(HANDLE *handles, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (handles[i] && handles[i] != INVALID_HANDLE_VALUE) {
            DWORD bytes = 0;
            DeviceIoControl(handles[i], FSCTL_UNLOCK_VOLUME, NULL, 0, NULL, 0, &bytes, NULL);
            CloseHandle(handles[i]);
            handles[i] = INVALID_HANDLE_VALUE;
        }
    }
}

/* ---------------- Optional Post-Wipe Re-Format (diskpart) ---------------- */

static bool run_diskpart_format(int disk_index, disk_format_fs fs, bool use_gpt,
                                const char *label, char *err, size_t err_cap) {
    if (disk_index < 0) {
        snprintf(err, err_cap, "Invalid disk index for formatting.");
        return false;
    }
    if (!disk_is_valid_volume_label(label, fs)) {
        snprintf(err, err_cap, "Invalid volume label.");
        return false;
    }

    wchar_t temp_dir[MAX_PATH] = { 0 };
    if (GetTempPathW(MAX_PATH, temp_dir) == 0) {
        snprintf(err, err_cap, "Could not resolve temporary directory for formatting.");
        return false;
    }
    wchar_t script_path[MAX_PATH] = { 0 };
    swprintf(script_path, MAX_PATH, L"%ls\\winkit_dp_%lu_%llu.txt",
             temp_dir, (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64());

    FILE *fp = _wfopen(script_path, L"wb");
    if (!fp) {
        snprintf(err, err_cap, "Could not create diskpart script.");
        return false;
    }
    fprintf(fp, "select disk %d\r\n", disk_index);
    fprintf(fp, "clean\r\n");
    fprintf(fp, "convert %s\r\n", use_gpt ? "gpt" : "mbr");
    fprintf(fp, "create partition primary\r\n");
    if (label && label[0]) {
        fprintf(fp, "format fs=%s quick label=\"%s\"\r\n", disk_format_fs_arg(fs), label);
    } else {
        fprintf(fp, "format fs=%s quick\r\n", disk_format_fs_arg(fs));
    }
    fprintf(fp, "assign\r\n");
    fprintf(fp, "exit\r\n");
    fclose(fp);

    wchar_t sys_dir[MAX_PATH] = { 0 };
    GetSystemDirectoryW(sys_dir, MAX_PATH);
    wchar_t cmd[MAX_PATH * 2] = { 0 };
    swprintf(cmd, MAX_PATH * 2, L"\"%ls\\diskpart.exe\" /s \"%ls\"", sys_dir, script_path);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL started = CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (!started) {
        DeleteFileW(script_path);
        format_win32_error(GetLastError(), err, err_cap);
        return false;
    }

    WaitForSingleObject(pi.hProcess, 120000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    DeleteFileW(script_path);

    if (exit_code != 0) {
        snprintf(err, err_cap, "Formatting via diskpart exited with code %lu. You can inspect or format the drive in Windows Disk Management.",
                 (unsigned long)exit_code);
        return false;
    }
    return true;
}

/* Zeroes the first 4 MiB (MBR, primary GPT, ISO9660/EFI/boot headers) and last 1 MiB (backup GPT) */
static bool zero_disk_head_and_tail(HANDLE h, uint64_t disk_size, uint32_t sector_size,
                                    char *err, size_t err_cap) {
    if (sector_size < 512 || (sector_size & (sector_size - 1)) != 0) {
        sector_size = 512;
    }
    uint64_t aligned_len = (disk_size / sector_size) * sector_size;
    if (aligned_len == 0) {
        snprintf(err, err_cap, "Disk size is zero or smaller than one sector.");
        return false;
    }

    const uint64_t head_max = 4ULL * 1024ULL * 1024ULL;
    const uint64_t tail_max = 1ULL * 1024ULL * 1024ULL;
    uint64_t head_len = aligned_len < head_max ? aligned_len : head_max;
    head_len = (head_len / sector_size) * sector_size;

    uint8_t *zbuf = VirtualAlloc(NULL, (size_t)head_max, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!zbuf) {
        snprintf(err, err_cap, "Out of memory allocating zero buffer.");
        return false;
    }

    bool ok = true;
    LARGE_INTEGER pos;
    pos.QuadPart = 0;
    DWORD written = 0;
    if (!SetFilePointerEx(h, pos, NULL, FILE_BEGIN) ||
        !WriteFile(h, zbuf, (DWORD)head_len, &written, NULL) || written != (DWORD)head_len) {
        format_win32_error(GetLastError(), err, err_cap);
        ok = false;
    }

    if (ok && aligned_len > head_len) {
        uint64_t tail_len = (aligned_len - head_len) < tail_max ? (aligned_len - head_len) : tail_max;
        tail_len = (tail_len / sector_size) * sector_size;
        if (tail_len > 0) {
            uint64_t tail_off = ((aligned_len - tail_len) / sector_size) * sector_size;
            pos.QuadPart = (LONGLONG)tail_off;
            written = 0;
            if (!SetFilePointerEx(h, pos, NULL, FILE_BEGIN) ||
                !WriteFile(h, zbuf, (DWORD)tail_len, &written, NULL) || written != (DWORD)tail_len) {
                format_win32_error(GetLastError(), err, err_cap);
                ok = false;
            }
        }
    }

    if (ok) {
        FlushFileBuffers(h);
    }
    VirtualFree(zbuf, 0, MEM_RELEASE);
    return ok;
}

/* ---------------- Free Space Wipe Engine ---------------- */

static void remove_temp_wipe_dir(const wchar_t *dir_path) {
    if (!dir_path || !dir_path[0]) return;
    wchar_t pattern[MAX_PATH + 32];
    swprintf(pattern, MAX_PATH + 32, L"%ls\\*", dir_path);
    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            wchar_t child[MAX_PATH + 64];
            swprintf(child, MAX_PATH + 64, L"%ls\\%ls", dir_path, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                remove_temp_wipe_dir(child);
            } else {
                SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child);
            }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    SetFileAttributesW(dir_path, FILE_ATTRIBUTE_NORMAL);
    RemoveDirectoryW(dir_path);
}

static bool execute_free_space_wipe(const char *root_utf8, bool is_system_volume,
                                    uint64_t cap_bytes, /* 0 = fill available free space */
                                    disk_wipe_method method, bool scrub_filenames,
                                    const volatile bool *cancel_flag,
                                    wipe_progress_cb progress_cb, void *cb_user,
                                    uint64_t *bytes_written_out, bool *cancelled_out,
                                    char *err, size_t err_cap) {
    if (bytes_written_out) *bytes_written_out = 0;
    if (cancelled_out) *cancelled_out = false;

    const disk_wipe_method_def *mdef = disk_wipe_method_get(method);
    if (!mdef || mdef->pass_count <= 0) {
        snprintf(err, err_cap, "Invalid wipe method.");
        return false;
    }

    wchar_t wroot[MAX_PATH] = { 0 };
    if (!utf8_to_wide(root_utf8, wroot, MAX_PATH) || !wroot[0]) {
        snprintf(err, err_cap, "Invalid volume path.");
        return false;
    }
    size_t rlen = wcslen(wroot);
    while (rlen > 0 && (wroot[rlen - 1] == L'\\' || wroot[rlen - 1] == L'/')) {
        wroot[--rlen] = L'\0';
    }

    wchar_t root_slash[MAX_PATH + 4];
    swprintf(root_slash, MAX_PATH + 4, L"%ls\\", wroot);

    uint64_t target_bytes = cap_bytes;
    if (target_bytes == 0) {
        ULARGE_INTEGER avail, total, free_b;
        if (!GetDiskFreeSpaceExW(root_slash, &avail, &total, &free_b)) {
            format_win32_error(GetLastError(), err, err_cap);
            return false;
        }
        uint64_t headroom = is_system_volume ? (32ULL * 1024ULL * 1024ULL) : (1ULL * 1024ULL * 1024ULL);
        if (avail.QuadPart <= headroom) {
            snprintf(err, err_cap, "Not enough free space on %s to wipe safely.", root_utf8);
            return false;
        }
        target_bytes = avail.QuadPart - headroom;
    }

    wchar_t work_dir[MAX_PATH + 64];
    swprintf(work_dir, MAX_PATH + 64, L"%ls\\.winkit_wipe_%lu_%llu",
             wroot, (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    if (!CreateDirectoryW(work_dir, NULL)) {
        format_win32_error(GetLastError(), err, err_cap);
        return false;
    }
    SetFileAttributesW(work_dir, FILE_ATTRIBUTE_HIDDEN);

    uint8_t *buf = VirtualAlloc(NULL, DISK_WIPE_CHUNK_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) {
        remove_temp_wipe_dir(work_dir);
        snprintf(err, err_cap, "Out of memory allocating free-space wipe buffer.");
        return false;
    }

    disk_csprng rng;
    csprng_seed(&rng);

    /* Track created temporary files for multi-pass in-place overwrite */
    typedef struct {
        uint32_t index;
        uint64_t size;
    } wipe_file_rec;
    wipe_file_rec *files = NULL;
    size_t file_count = 0;
    size_t file_cap = 0;

    uint64_t start_ms = GetTickCount64();
    uint64_t last_cb_ms = 0;
    uint64_t overall_total = target_bytes * (uint64_t)mdef->pass_count;
    uint64_t overall_done = 0;
    bool ok = true;

    /* Pass 1: Allocate & write files until target_bytes reached or disk full */
    {
        const disk_wipe_pass_spec *pass0 = &mdef->passes[0];
        bool is_rand0 = (pass0->kind == DISK_PASS_RANDOM);
        if (!is_rand0) fill_pass_buffer(&rng, pass0, buf, DISK_WIPE_CHUNK_BYTES);

        char phase[96];
        snprintf(phase, sizeof phase, "Pass 1/%d · %s", mdef->pass_count, pass0->label);

        uint64_t pass0_written = 0;
        uint32_t fidx = 0;
        bool disk_full = false;

        while (pass0_written < target_bytes && !disk_full && ok) {
            if (cancel_flag && *cancel_flag) {
                if (cancelled_out) *cancelled_out = true;
                ok = false;
                break;
            }

            wchar_t fpath[MAX_PATH + 96];
            swprintf(fpath, MAX_PATH + 96, L"%ls\\wipe_%04u.tmp", work_dir, (unsigned)fidx);
            HANDLE hf = CreateFileW(fpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_WRITE_THROUGH, NULL);
            if (hf == INVALID_HANDLE_VALUE) {
                DWORD le = GetLastError();
                if (le == ERROR_DISK_FULL || le == ERROR_HANDLE_DISK_FULL) {
                    disk_full = true;
                    break;
                }
                format_win32_error(le, err, err_cap);
                ok = false;
                break;
            }

            uint64_t this_file_written = 0;
            DWORD chunk_try = DISK_WIPE_CHUNK_BYTES;

            while (this_file_written < DISK_FREE_FILE_MAX_BYTES && pass0_written < target_bytes && ok) {
                if (cancel_flag && *cancel_flag) {
                    if (cancelled_out) *cancelled_out = true;
                    ok = false;
                    break;
                }

                uint64_t rem_total = target_bytes - pass0_written;
                uint64_t rem_file = DISK_FREE_FILE_MAX_BYTES - this_file_written;
                uint64_t want = rem_total < rem_file ? rem_total : rem_file;
                if (want > (uint64_t)chunk_try) want = (uint64_t)chunk_try;
                DWORD to_write = (DWORD)want;
                if (to_write == 0) break;

                if (is_rand0) fill_pass_buffer(&rng, pass0, buf, to_write);

                DWORD wrote = 0;
                if (!WriteFile(hf, buf, to_write, &wrote, NULL)) {
                    DWORD le = GetLastError();
                    if (le == ERROR_DISK_FULL || le == ERROR_HANDLE_DISK_FULL) {
                        if (chunk_try > 4096) {
                            chunk_try /= 4;
                            if (chunk_try < 4096) chunk_try = 4096;
                            continue;
                        }
                        disk_full = true;
                        break;
                    }
                    format_win32_error(le, err, err_cap);
                    ok = false;
                    break;
                }
                if (wrote == 0) {
                    disk_full = true;
                    break;
                }

                this_file_written += wrote;
                pass0_written += wrote;
                overall_done += wrote;

                uint64_t now_ms = GetTickCount64();
                if (progress_cb && (now_ms - last_cb_ms >= 100 || pass0_written >= target_bytes)) {
                    last_cb_ms = now_ms;
                    double elapsed = (double)(now_ms - start_ms) / 1000.0;
                    double speed = elapsed > 0.05 ? ((double)overall_done / elapsed) : 0.0;
                    double eta = (speed > 1.0 && overall_total >= overall_done)
                        ? ((double)(overall_total - overall_done) / speed) : -1.0;
                    progress_cb(cb_user, phase, 1, mdef->pass_count,
                                pass0_written, target_bytes, overall_done, overall_total,
                                speed, eta, elapsed);
                }
            }

            FlushFileBuffers(hf);
            CloseHandle(hf);

            if (this_file_written > 0) {
                if (file_count >= file_cap) {
                    size_t ncap = file_cap ? file_cap * 2 : 16;
                    wipe_file_rec *next = realloc(files, ncap * sizeof *next);
                    if (next) {
                        files = next;
                        file_cap = ncap;
                    }
                }
                if (file_count < file_cap) {
                    files[file_count].index = fidx;
                    files[file_count].size = this_file_written;
                    file_count++;
                }
                fidx++;
            }
        }

        /* Adjust target_bytes for subsequent passes to actual allocated total */
        if (ok && pass0_written > 0) {
            target_bytes = pass0_written;
            overall_total = target_bytes * (uint64_t)mdef->pass_count;
        }
    }

    /* Passes 2..N: Overwrite the exact same allocated clusters in-place */
    for (int p = 1; p < mdef->pass_count && ok; ++p) {
        const disk_wipe_pass_spec *pass = &mdef->passes[p];
        bool is_rand = (pass->kind == DISK_PASS_RANDOM);
        if (is_rand) csprng_seed(&rng);
        else fill_pass_buffer(&rng, pass, buf, DISK_WIPE_CHUNK_BYTES);

        char phase[96];
        snprintf(phase, sizeof phase, "Pass %d/%d · %s", p + 1, mdef->pass_count, pass->label);
        uint64_t pass_written = 0;

        for (size_t fi = 0; fi < file_count && ok; ++fi) {
            if (cancel_flag && *cancel_flag) {
                if (cancelled_out) *cancelled_out = true;
                ok = false;
                break;
            }
            wchar_t fpath[MAX_PATH + 96];
            swprintf(fpath, MAX_PATH + 96, L"%ls\\wipe_%04u.tmp", work_dir, (unsigned)files[fi].index);
            HANDLE hf = CreateFileW(fpath, GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_WRITE_THROUGH, NULL);
            if (hf == INVALID_HANDLE_VALUE) {
                format_win32_error(GetLastError(), err, err_cap);
                ok = false;
                break;
            }

            uint64_t rem = files[fi].size;
            while (rem > 0 && ok) {
                if (cancel_flag && *cancel_flag) {
                    if (cancelled_out) *cancelled_out = true;
                    ok = false;
                    break;
                }
                DWORD to_write = rem > DISK_WIPE_CHUNK_BYTES ? DISK_WIPE_CHUNK_BYTES : (DWORD)rem;
                if (is_rand) fill_pass_buffer(&rng, pass, buf, to_write);
                DWORD wrote = 0;
                if (!WriteFile(hf, buf, to_write, &wrote, NULL) || wrote == 0) {
                    format_win32_error(GetLastError(), err, err_cap);
                    ok = false;
                    break;
                }
                rem -= wrote;
                pass_written += wrote;
                overall_done += wrote;

                uint64_t now_ms = GetTickCount64();
                if (progress_cb && (now_ms - last_cb_ms >= 100 || pass_written >= target_bytes)) {
                    last_cb_ms = now_ms;
                    double elapsed = (double)(now_ms - start_ms) / 1000.0;
                    double speed = elapsed > 0.05 ? ((double)overall_done / elapsed) : 0.0;
                    double eta = (speed > 1.0 && overall_total >= overall_done)
                        ? ((double)(overall_total - overall_done) / speed) : -1.0;
                    progress_cb(cb_user, phase, p + 1, mdef->pass_count,
                                pass_written, target_bytes, overall_done, overall_total,
                                speed, eta, elapsed);
                }
            }
            FlushFileBuffers(hf);
            CloseHandle(hf);
        }
    }

    /* Delete bulk wipe files first so free space is available for MFT/filename scrub */
    if (progress_cb) {
        double elapsed = (double)(GetTickCount64() - start_ms) / 1000.0;
        progress_cb(cb_user, "Reclaiming temporary wipe files…",
                    mdef->pass_count, mdef->pass_count,
                    target_bytes, target_bytes, overall_done, overall_total,
                    0.0, 0.0, elapsed);
    }
    for (size_t fi = 0; fi < file_count; ++fi) {
        wchar_t fpath[MAX_PATH + 96];
        swprintf(fpath, MAX_PATH + 96, L"%ls\\wipe_%04u.tmp", work_dir, (unsigned)files[fi].index);
        DeleteFileW(fpath);
    }

    /* Optional MFT / deleted filename scrub */
    if (ok && scrub_filenames) {
        if (progress_cb) {
            double elapsed = (double)(GetTickCount64() - start_ms) / 1000.0;
            progress_cb(cb_user, "Scrubbing deleted filenames & directory entries…",
                        mdef->pass_count, mdef->pass_count,
                        target_bytes, target_bytes, overall_done, overall_total,
                        0.0, 0.0, elapsed);
        }
        wchar_t mft_dir[MAX_PATH + 96];
        swprintf(mft_dir, MAX_PATH + 96, L"%ls\\mft", work_dir);
        if (CreateDirectoryW(mft_dir, NULL)) {
            int created = 0;
            for (int i = 0; i < DISK_MFT_SCRUB_COUNT; ++i) {
                if (cancel_flag && *cancel_flag) break;
                uint8_t rbytes[16];
                csprng_fill(&rng, rbytes, sizeof rbytes);
                wchar_t fn[MAX_PATH + 128];
                swprintf(fn, MAX_PATH + 128,
                         L"%ls\\%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x_%04d.tmp",
                         mft_dir,
                         rbytes[0], rbytes[1], rbytes[2], rbytes[3],
                         rbytes[4], rbytes[5], rbytes[6], rbytes[7],
                         rbytes[8], rbytes[9], rbytes[10], rbytes[11], i);
                HANDLE hf = CreateFileW(fn, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                        FILE_ATTRIBUTE_TEMPORARY, NULL);
                if (hf == INVALID_HANDLE_VALUE) break;
                CloseHandle(hf);
                created++;
            }
            (void)created;
            remove_temp_wipe_dir(mft_dir);
        }
    }

    /* Guaranteed cleanup */
    remove_temp_wipe_dir(work_dir);
    free(files);
    VirtualFree(buf, 0, MEM_RELEASE);

    if (bytes_written_out) *bytes_written_out = overall_done;
    return ok;
}

/* ---------------- Service Progress Callback ---------------- */

static void service_wipe_progress_cb(void *user, const char *phase,
                                     int pass_cur, int pass_tot,
                                     uint64_t pass_done, uint64_t pass_total,
                                     uint64_t overall_done, uint64_t overall_total,
                                     double speed_bps, double eta_sec, double elapsed_sec) {
    disk_service *s = (disk_service *)user;
    lock_svc(s);
    if (phase) snprintf(s->wipe_phase, sizeof s->wipe_phase, "%s", phase);
    s->pass_current = pass_cur;
    s->pass_total = pass_tot;
    s->pass_bytes_done = pass_done;
    s->pass_bytes_total = pass_total;
    s->overall_bytes_done = overall_done;
    s->overall_bytes_total = overall_total;
    s->overall_progress = overall_total > 0
        ? (float)((double)overall_done / (double)overall_total) : 0.0f;
    if (s->overall_progress < 0.0f) s->overall_progress = 0.0f;
    if (s->overall_progress > 1.0f) s->overall_progress = 1.0f;
    s->speed_bps = speed_bps;
    s->eta_seconds = eta_sec;
    s->elapsed_seconds = elapsed_sec;
    unlock_svc(s);
}

static void set_wipe_phase(disk_service *s, const char *phase) {
    lock_svc(s);
    snprintf(s->wipe_phase, sizeof s->wipe_phase, "%s", phase ? phase : "");
    unlock_svc(s);
}

/* ---------------- Worker Threads ---------------- */

typedef struct {
    int disk_index;
    char bus_type[32];
} smart_target_entry;

static DWORD WINAPI scan_thread_proc(LPVOID param) {
    disk_service *s = (disk_service *)param;
    bool running = true;
    while (running) {
        WaitForSingleObject(s->ev_scan, INFINITE);

        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                running = false;
                unlock_svc(s);
                break;
            }
            if (s->scan_requested) {
                s->scan_requested = false;
                s->scan_busy = true;
                unlock_svc(s);

                disk_inventory fresh;
                disk_inventory_init(&fresh);
                disk_enumerate_all(&fresh);

                lock_svc(s);
                disk_inventory_free(&s->inventory);
                s->inventory = fresh;
                s->scan_busy = false;
                s->scan_loaded = true;
                s->generation++;
                s->smart_requested = true;
                unlock_svc(s);
                continue;
            }
            if (s->smart_requested) {
                s->smart_requested = false;
                s->smart_busy = true;
                size_t cnt = s->inventory.drive_count;
                smart_target_entry *targets = cnt > 0 ? calloc(cnt, sizeof *targets) : NULL;
                if (targets) {
                    for (size_t i = 0; i < cnt; ++i) {
                        targets[i].disk_index = s->inventory.drives[i].disk_index;
                        snprintf(targets[i].bus_type, sizeof targets[i].bus_type, "%s",
                                 s->inventory.drives[i].bus_type);
                    }
                } else {
                    cnt = 0;
                }
                unlock_svc(s);

                disk_smart_info *results = cnt > 0 ? calloc(cnt, sizeof *results) : NULL;
                size_t res_count = 0;
                if (results && targets) {
                    for (size_t i = 0; i < cnt; ++i) {
                        lock_svc(s);
                        bool stop = s->shutdown;
                        unlock_svc(s);
                        if (stop) break;
                        disk_smart_query_drive(targets[i].disk_index, targets[i].bus_type, &results[res_count]);
                        res_count++;
                    }
                }
                free(targets);

                lock_svc(s);
                free(s->smart_items);
                s->smart_items = results;
                s->smart_count = results ? res_count : 0;
                s->smart_busy = false;
                s->smart_loaded = true;
                s->smart_generation++;
                unlock_svc(s);
                continue;
            }
            unlock_svc(s);
            break;
        }
    }
    return 0;
}

static void run_entire_drive_wipe(disk_service *s, const disk_wipe_request *req,
                                  disk_service_event *ev) {
    char err[256] = { 0 };
    uint64_t start_ms = GetTickCount64();

    if (!app_is_process_elevated()) {
        snprintf(ev->error, sizeof ev->error, "Administrator privileges are required to wipe an entire physical drive.");
        return;
    }

    /* Layer 3 Safety Re-Verification right before touching raw sectors */
    set_wipe_phase(s, "Verifying target drive identity & safety guards…");
    disk_inventory verify_inv;
    disk_inventory_init(&verify_inv);
    disk_enumerate_all(&verify_inv);

    const disk_drive_info *target = NULL;
    for (size_t i = 0; i < verify_inv.drive_count; ++i) {
        if (verify_inv.drives[i].disk_index == req->disk_index) {
            target = &verify_inv.drives[i];
            break;
        }
    }
    if (!target) {
        snprintf(ev->error, sizeof ev->error,
                 "Disk %d is no longer connected. Wipe aborted safely.", req->disk_index);
        disk_inventory_free(&verify_inv);
        return;
    }

    if (!disk_can_wipe_entire_disk(target, verify_inv.system_disk_index, err, sizeof err)) {
        snprintf(ev->error, sizeof ev->error, "%s", err);
        disk_inventory_free(&verify_inv);
        return;
    }

    /* Ensure the same physical disk is still at this disk_index (guards against hot-swap races) */
    if (req->expected_size_bytes > 0 && target->size_bytes != req->expected_size_bytes) {
        snprintf(ev->error, sizeof ev->error,
                 "Disk %d capacity changed since confirmation. Refresh drives and re-confirm.", req->disk_index);
        disk_inventory_free(&verify_inv);
        return;
    }
    if (req->expected_serial[0] && target->serial[0] &&
        !winkit_str_eq_ci(req->expected_serial, target->serial)) {
        snprintf(ev->error, sizeof ev->error,
                 "Disk %d serial number changed since confirmation. Wipe aborted safely.", req->disk_index);
        disk_inventory_free(&verify_inv);
        return;
    }
    if (req->expected_model[0] && target->model[0] &&
        !winkit_str_eq_ci(req->expected_model, target->model)) {
        snprintf(ev->error, sizeof ev->error,
                 "Disk %d model changed since confirmation. Wipe aborted safely.", req->disk_index);
        disk_inventory_free(&verify_inv);
        return;
    }

    uint64_t disk_size = target->size_bytes;
    uint32_t sector_size = target->sector_size ? target->sector_size : 512;
    disk_inventory_free(&verify_inv);

    app_log_info("Starting irreversible full-disk wipe on PhysicalDrive%d (%llu bytes, method=%d)",
                 req->disk_index, (unsigned long long)disk_size, (int)req->method);

    /* Lock & dismount all mounted volumes belonging to this physical disk */
    set_wipe_phase(s, "Locking & dismounting volumes…");
    HANDLE locked_vols[DISK_MAX_LOCKED_VOLS];
    size_t locked_count = lock_and_dismount_disk_volumes(req->disk_index, locked_vols, DISK_MAX_LOCKED_VOLS);

    wchar_t dev_path[64];
    swprintf(dev_path, 64, L"\\\\.\\PhysicalDrive%d", req->disk_index);
    HANDLE hDisk = CreateFileW(dev_path, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING,
                               FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH, NULL);
    if (hDisk == INVALID_HANDLE_VALUE) {
        format_win32_error(GetLastError(), ev->error, sizeof ev->error);
        release_locked_volumes(locked_vols, locked_count);
        return;
    }

    /* Clear partition table so Windows detaches partition device objects before raw writes */
    DWORD bytes = 0;
    DeviceIoControl(hDisk, IOCTL_DISK_DELETE_DRIVE_LAYOUT, NULL, 0, NULL, 0, &bytes, NULL);
    DeviceIoControl(hDisk, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &bytes, NULL);

    uint64_t written = 0;
    bool verified = false;
    bool cancelled = false;
    bool ok = overwrite_handle_passes(hDisk, disk_size, sector_size,
                                      req->method, req->verify_after_wipe,
                                      &s->wipe_cancel_flag,
                                      service_wipe_progress_cb, s,
                                      &written, &verified, &cancelled,
                                      err, sizeof err);

    DeviceIoControl(hDisk, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &bytes, NULL);
    CloseHandle(hDisk);
    release_locked_volumes(locked_vols, locked_count);

    ev->bytes_overwritten = written;
    ev->verified = verified;
    ev->cancelled = cancelled;
    ev->elapsed_seconds = (double)(GetTickCount64() - start_ms) / 1000.0;

    const disk_wipe_method_def *mdef = disk_wipe_method_get(req->method);
    ev->passes_completed = (ok && mdef) ? mdef->pass_count : 0;

    if (!ok) {
        if (cancelled) {
            snprintf(ev->summary, sizeof ev->summary, "Wipe cancelled on %s.", ev->target_label);
        } else {
            snprintf(ev->error, sizeof ev->error, "%s", err[0] ? err : "Raw disk write failed.");
        }
        return;
    }

    /* Optional post-wipe re-initialize & format */
    if (req->format_after_wipe && !s->wipe_cancel_flag) {
        set_wipe_phase(s, "Creating clean partition & formatting…");
        Sleep(400);
        char fmt_err[256] = { 0 };
        if (run_diskpart_format(req->disk_index, req->format_fs, req->format_use_gpt,
                                req->format_label, fmt_err, sizeof fmt_err)) {
            ev->formatted = true;
        } else {
            app_log_warn("Post-wipe format failed on Disk %d: %s", req->disk_index, fmt_err);
            snprintf(ev->error, sizeof ev->error, "%s", fmt_err);
        }
    }

    ev->succeeded = true;
    char sz_str[32], dur_str[32];
    winkit_format_bytes(disk_size, WINKIT_BYTES_DEFAULT, sz_str, sizeof sz_str);
    disk_format_eta(ev->elapsed_seconds, dur_str, sizeof dur_str);
    snprintf(ev->summary, sizeof ev->summary,
             "Permanently wiped %s (%s, %d pass%s, %s)%s%s.",
             ev->target_label, sz_str,
             ev->passes_completed, ev->passes_completed == 1 ? "" : "es",
             dur_str,
             ev->verified ? " · Verified" : "",
             ev->formatted ? " · Formatted" : " · Blank RAW");
    app_log_info("%s", ev->summary);
}

static void run_free_space_wipe(disk_service *s, const disk_wipe_request *req,
                                disk_service_event *ev) {
    char err[256] = { 0 };
    uint64_t start_ms = GetTickCount64();

    wchar_t sys_dir[MAX_PATH] = { 0 };
    wchar_t sys_letter = L'C';
    if (GetSystemDirectoryW(sys_dir, MAX_PATH) >= 2 && sys_dir[1] == L':') {
        sys_letter = towupper(sys_dir[0]);
    }
    bool is_sys = (req->volume_root[0] != '\0' &&
                   (wchar_t)toupper((unsigned char)req->volume_root[0]) == sys_letter);

    app_log_info("Starting free-space wipe on %s (method=%d, scrub_mft=%d)",
                 req->volume_root, (int)req->method, req->scrub_filenames ? 1 : 0);

    uint64_t written = 0;
    bool cancelled = false;
    bool ok = execute_free_space_wipe(req->volume_root, is_sys, 0,
                                      req->method, req->scrub_filenames,
                                      &s->wipe_cancel_flag,
                                      service_wipe_progress_cb, s,
                                      &written, &cancelled,
                                      err, sizeof err);

    ev->bytes_overwritten = written;
    ev->cancelled = cancelled;
    ev->elapsed_seconds = (double)(GetTickCount64() - start_ms) / 1000.0;

    const disk_wipe_method_def *mdef = disk_wipe_method_get(req->method);
    ev->passes_completed = (ok && mdef) ? mdef->pass_count : 0;

    if (!ok) {
        if (cancelled) {
            snprintf(ev->summary, sizeof ev->summary,
                     "Free-space wipe cancelled on %s (temp files cleaned up).", req->volume_root);
        } else {
            snprintf(ev->error, sizeof ev->error, "%s", err[0] ? err : "Free-space wipe failed.");
        }
        return;
    }

    ev->succeeded = true;
    char sz_str[32], dur_str[32];
    winkit_format_bytes(written, WINKIT_BYTES_DEFAULT, sz_str, sizeof sz_str);
    disk_format_eta(ev->elapsed_seconds, dur_str, sizeof dur_str);
    snprintf(ev->summary, sizeof ev->summary,
             "Shredded deleted free space on %s (%s overwritten, %d pass%s, %s).",
             req->volume_root, sz_str,
             ev->passes_completed, ev->passes_completed == 1 ? "" : "es", dur_str);
    app_log_info("%s", ev->summary);
}

static void run_fix_disk_capacity(disk_service *s, const disk_fix_request *req,
                                  disk_service_event *ev) {
    char err[256] = { 0 };
    uint64_t start_ms = GetTickCount64();

    if (!app_is_process_elevated()) {
        snprintf(ev->error, sizeof ev->error, "Administrator privileges are required to reset partitions and restore full capacity.");
        return;
    }

    set_wipe_phase(s, "Verifying drive identity & safety guards…");
    disk_inventory verify_inv;
    disk_inventory_init(&verify_inv);
    disk_enumerate_all(&verify_inv);

    const disk_drive_info *target = NULL;
    for (size_t i = 0; i < verify_inv.drive_count; ++i) {
        if (verify_inv.drives[i].disk_index == req->disk_index) {
            target = &verify_inv.drives[i];
            break;
        }
    }
    if (!target) {
        snprintf(ev->error, sizeof ev->error, "Disk %d is no longer connected.", req->disk_index);
        disk_inventory_free(&verify_inv);
        return;
    }
    if (!disk_can_wipe_entire_disk(target, verify_inv.system_disk_index, err, sizeof err)) {
        snprintf(ev->error, sizeof ev->error, "%s", err);
        disk_inventory_free(&verify_inv);
        return;
    }
    if (req->expected_size_bytes > 0 && target->size_bytes != req->expected_size_bytes) {
        snprintf(ev->error, sizeof ev->error, "Disk %d capacity changed since confirmation. Refresh drives and retry.", req->disk_index);
        disk_inventory_free(&verify_inv);
        return;
    }
    if (req->expected_serial[0] && target->serial[0] &&
        !winkit_str_eq_ci(req->expected_serial, target->serial)) {
        snprintf(ev->error, sizeof ev->error, "Disk %d serial number changed since confirmation. Aborted safely.", req->disk_index);
        disk_inventory_free(&verify_inv);
        return;
    }
    if (req->expected_model[0] && target->model[0] &&
        !winkit_str_eq_ci(req->expected_model, target->model)) {
        snprintf(ev->error, sizeof ev->error, "Disk %d model changed since confirmation. Aborted safely.", req->disk_index);
        disk_inventory_free(&verify_inv);
        return;
    }

    uint64_t disk_size = target->size_bytes;
    uint32_t sector_size = target->sector_size ? target->sector_size : 512;
    disk_inventory_free(&verify_inv);

    app_log_info("Starting Fix & Restore Full Capacity on PhysicalDrive%d (%llu bytes, fs=%s, gpt=%d)",
                 req->disk_index, (unsigned long long)disk_size,
                 disk_format_fs_arg(req->format_fs), req->format_use_gpt ? 1 : 0);

    set_wipe_phase(s, "Locking & dismounting existing partitions…");
    HANDLE locked_vols[DISK_MAX_LOCKED_VOLS];
    size_t locked_count = lock_and_dismount_disk_volumes(req->disk_index, locked_vols, DISK_MAX_LOCKED_VOLS);

    wchar_t dev_path[64];
    swprintf(dev_path, 64, L"\\\\.\\PhysicalDrive%d", req->disk_index);
    HANDLE hDisk = CreateFileW(dev_path, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING,
                               FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH, NULL);
    if (hDisk == INVALID_HANDLE_VALUE) {
        format_win32_error(GetLastError(), ev->error, sizeof ev->error);
        release_locked_volumes(locked_vols, locked_count);
        return;
    }

    set_wipe_phase(s, "Clearing partition tables & boot headers…");
    DWORD bytes = 0;
    DeviceIoControl(hDisk, IOCTL_DISK_DELETE_DRIVE_LAYOUT, NULL, 0, NULL, 0, &bytes, NULL);
    DeviceIoControl(hDisk, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &bytes, NULL);

    bool cleared = zero_disk_head_and_tail(hDisk, disk_size, sector_size, err, sizeof err);
    DeviceIoControl(hDisk, IOCTL_DISK_UPDATE_PROPERTIES, NULL, 0, NULL, 0, &bytes, NULL);
    CloseHandle(hDisk);
    release_locked_volumes(locked_vols, locked_count);

    if (!cleared) {
        snprintf(ev->error, sizeof ev->error, "%s", err[0] ? err : "Could not clear partition table sectors.");
        return;
    }

    char phase[96];
    snprintf(phase, sizeof phase, "Creating full-capacity partition & formatting (%s)…",
             disk_format_fs_arg(req->format_fs));
    set_wipe_phase(s, phase);
    Sleep(450);

    char fmt_err[256] = { 0 };
    if (!run_diskpart_format(req->disk_index, req->format_fs, req->format_use_gpt,
                             req->format_label, fmt_err, sizeof fmt_err)) {
        snprintf(ev->error, sizeof ev->error, "%s", fmt_err);
        return;
    }

    ev->succeeded = true;
    ev->formatted = true;
    ev->elapsed_seconds = (double)(GetTickCount64() - start_ms) / 1000.0;
    char sz_str[32];
    winkit_format_bytes(disk_size, WINKIT_BYTES_DECIMAL_DISK, sz_str, sizeof sz_str);
    snprintf(ev->summary, sizeof ev->summary,
             "Restored full capacity on %s (%s · %s %s).",
             ev->target_label, sz_str,
             disk_format_fs_arg(req->format_fs),
             req->format_use_gpt ? "GPT" : "MBR");
    app_log_info("%s", ev->summary);
}

static DWORD WINAPI wipe_thread_proc(LPVOID param) {
    disk_service *s = (disk_service *)param;
    for (;;) {
        WaitForSingleObject(s->ev_wipe, INFINITE);

        lock_svc(s);
        if (s->shutdown) {
            unlock_svc(s);
            break;
        }
        if (s->fix_requested) {
            disk_fix_request freq = s->active_fix_req;
            s->fix_requested = false;
            s->fix_active = true;
            s->wipe_active = false;
            s->wipe_cancelling = false;
            s->wipe_cancel_flag = false;
            s->wipe_disk_index = freq.disk_index;
            s->overall_bytes_done = 0;
            s->overall_bytes_total = 0;
            s->overall_progress = 0.0f;
            s->speed_bps = 0.0;
            s->eta_seconds = -1.0;
            s->elapsed_seconds = 0.0;

            char tlabel[192];
            snprintf(tlabel, sizeof tlabel, "Disk %d (%s)",
                     freq.disk_index, freq.expected_model[0] ? freq.expected_model : "Physical Drive");
            snprintf(s->wipe_target_label, sizeof s->wipe_target_label, "%s", tlabel);
            snprintf(s->wipe_phase, sizeof s->wipe_phase, "Preparing capacity reset…");
            unlock_svc(s);

            disk_service_event ev;
            memset(&ev, 0, sizeof ev);
            ev.is_fix = true;
            ev.disk_index = freq.disk_index;
            snprintf(ev.target_label, sizeof ev.target_label, "%s", tlabel);

            run_fix_disk_capacity(s, &freq, &ev);

            lock_svc(s);
            s->fix_active = false;
            event_push_locked(s, &ev);
            s->scan_requested = true;
            unlock_svc(s);
            SetEvent(s->ev_scan);
            continue;
        }
        if (!s->wipe_requested) {
            unlock_svc(s);
            continue;
        }
        disk_wipe_request req = s->active_req;
        s->wipe_requested = false;
        s->wipe_active = true;
        s->wipe_cancelling = false;
        s->wipe_cancel_flag = false;
        s->wipe_scope = req.scope;
        s->wipe_method = req.method;
        s->wipe_disk_index = req.disk_index;
        const disk_wipe_method_def *mdef = disk_wipe_method_get(req.method);
        s->pass_current = 0;
        s->pass_total = mdef ? mdef->pass_count : 1;
        s->pass_bytes_done = 0;
        s->pass_bytes_total = 0;
        s->overall_bytes_done = 0;
        s->overall_bytes_total = 0;
        s->overall_progress = 0.0f;
        s->speed_bps = 0.0;
        s->eta_seconds = -1.0;
        s->elapsed_seconds = 0.0;

        char tlabel[192];
        if (req.scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE) {
            snprintf(tlabel, sizeof tlabel, "Disk %d (%s)",
                     req.disk_index, req.expected_model[0] ? req.expected_model : "Physical Drive");
        } else {
            snprintf(tlabel, sizeof tlabel, "Free Space on %s", req.volume_root);
        }
        snprintf(s->wipe_target_label, sizeof s->wipe_target_label, "%s", tlabel);
        snprintf(s->wipe_phase, sizeof s->wipe_phase, "Preparing…");
        unlock_svc(s);

        disk_service_event ev;
        memset(&ev, 0, sizeof ev);
        ev.is_wipe = true;
        ev.scope = req.scope;
        ev.disk_index = req.disk_index;
        snprintf(ev.target_label, sizeof ev.target_label, "%s", tlabel);

        if (req.scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE) {
            run_entire_drive_wipe(s, &req, &ev);
        } else {
            run_free_space_wipe(s, &req, &ev);
        }

        lock_svc(s);
        s->wipe_active = false;
        s->wipe_cancelling = false;
        event_push_locked(s, &ev);
        /* Trigger fresh inventory scan so UI reflects updated partition/free-space state */
        s->scan_requested = true;
        unlock_svc(s);
        SetEvent(s->ev_scan);
    }
    return 0;
}

static DWORD WINAPI virus_thread_proc(LPVOID param) {
    disk_service *s = (disk_service *)param;
    bool running = true;
    while (running) {
        WaitForSingleObject(s->ev_virus, INFINITE);

        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                running = false;
                unlock_svc(s);
                break;
            }

            if (s->virus_scan_requested) {
                char root[16];
                snprintf(root, sizeof root, "%s", s->virus_scan_root);
                s->virus_scan_requested = false;
                s->virus_scan_busy = true;
                unlock_svc(s);

                disk_virus_report rep;
                disk_virus_report_init(&rep);
                disk_virus_scan_directory(root, true, &rep);

                lock_svc(s);
                disk_virus_report_free(&s->virus_report);
                s->virus_report = rep;
                s->virus_scan_busy = false;
                s->virus_generation++;
                unlock_svc(s);
                continue;
            }

            if (s->virus_clean_requested) {
                disk_virus_report req_rep;
                disk_virus_report_init(&req_rep);
                disk_virus_report_copy(&req_rep, &s->virus_clean_req_report);
                bool *sel = s->virus_clean_req_sel;
                size_t sel_cnt = s->virus_clean_req_sel_count;
                s->virus_clean_req_sel = NULL;
                s->virus_clean_req_sel_count = 0;
                disk_virus_report_clear(&s->virus_clean_req_report);
                s->virus_clean_requested = false;
                s->virus_clean_busy = true;
                unlock_svc(s);

                disk_virus_clean_result res;
                bool ok = disk_virus_clean_selected(&req_rep, sel, sel_cnt, true, &res);
                free(sel);

                /* Immediately re-scan to show updated clean state */
                disk_virus_report fresh;
                disk_virus_report_init(&fresh);
                if (req_rep.volume_root[0]) {
                    disk_virus_scan_directory(req_rep.volume_root, true, &fresh);
                }

                disk_service_event ev;
                memset(&ev, 0, sizeof ev);
                ev.is_virus_clean = true;
                ev.succeeded = ok;
                snprintf(ev.target_label, sizeof ev.target_label, "%s", req_rep.volume_root);
                snprintf(ev.summary, sizeof ev.summary, "%s", res.summary);
                snprintf(ev.error, sizeof ev.error, "%s", res.error);
                disk_virus_report_free(&req_rep);

                lock_svc(s);
                disk_virus_report_free(&s->virus_report);
                s->virus_report = fresh;
                s->virus_clean_busy = false;
                s->virus_generation++;
                event_push_locked(s, &ev);
                unlock_svc(s);
                continue;
            }

            if (s->defender_requested) {
                char target[16];
                snprintf(target, sizeof target, "%s", s->defender_target);
                s->defender_requested = false;
                s->defender_busy = true;
                s->defender_cancel_flag = false;
                unlock_svc(s);

                disk_defender_result dres;
                disk_virus_run_defender_scan(target, &s->defender_cancel_flag, &dres);

                lock_svc(s);
                s->defender_result = dres;
                s->has_defender_result = true;
                s->defender_busy = false;
                s->defender_generation++;
                unlock_svc(s);
                continue;
            }

            unlock_svc(s);
            break;
        }
    }
    return 0;
}

static void service_bench_progress_cb(const disk_bench_progress *p, void *user) {
    disk_service *s = (disk_service *)user;
    if (!s || !p) return;
    lock_svc(s);
    if (p->phase) snprintf(s->bench_phase, sizeof s->bench_phase, "%s", p->phase);
    s->bench_progress = p->progress;
    s->bench_live_mbps = p->speed_bps / (1024.0 * 1024.0);
    unlock_svc(s);
}

static void service_usb_test_progress_cb(const disk_bench_progress *p, void *user) {
    disk_service *s = (disk_service *)user;
    if (!s || !p) return;
    lock_svc(s);
    if (p->phase) snprintf(s->usb_test_phase, sizeof s->usb_test_phase, "%s", p->phase);
    s->usb_test_progress = p->progress;
    s->usb_test_bytes_done = p->bytes_done;
    s->usb_test_bytes_total = p->bytes_total;
    s->usb_test_speed_bps = p->speed_bps;
    s->usb_test_eta_seconds = p->eta_seconds;
    unlock_svc(s);
}

static DWORD WINAPI bench_thread_proc(LPVOID param) {
    disk_service *s = (disk_service *)param;
    bool running = true;
    while (running) {
        WaitForSingleObject(s->ev_bench, INFINITE);

        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                running = false;
                unlock_svc(s);
                break;
            }

            if (s->bench_requested) {
                disk_bench_request req = s->bench_req;
                s->bench_requested = false;
                s->bench_active = true;
                s->bench_cancelling = false;
                s->bench_cancel_flag = false;
                snprintf(s->bench_target, sizeof s->bench_target, "%s", req.volume_root);
                snprintf(s->bench_phase, sizeof s->bench_phase, "Preparing unbuffered benchmark…");
                s->bench_progress = 0.0f;
                s->bench_live_mbps = 0.0;
                unlock_svc(s);

                app_log_info("Starting disk speed benchmark on %s (%llu bytes)",
                             req.volume_root, (unsigned long long)req.test_size_bytes);
                disk_bench_result res;
                bool ok = disk_bench_run_volume(req.volume_root, req.test_size_bytes,
                                                &s->bench_cancel_flag,
                                                service_bench_progress_cb, s, &res);

                if (!res.cancelled) {
                    const char *detail = res.completed ? res.summary
                        : (res.error[0] ? res.error : "Benchmark failed");
                    winkit_history_record("Disk Tools", "disk-tools",
                                          "Disk Speed Benchmark", detail, "", res.completed);
                }

                disk_service_event ev;
                memset(&ev, 0, sizeof ev);
                ev.is_bench = true;
                ev.succeeded = ok && res.completed;
                ev.cancelled = res.cancelled;
                ev.elapsed_seconds = res.elapsed_seconds;
                snprintf(ev.target_label, sizeof ev.target_label, "%s", req.volume_root);
                snprintf(ev.summary, sizeof ev.summary, "%s", res.summary);
                snprintf(ev.error, sizeof ev.error, "%s", res.error);

                lock_svc(s);
                s->bench_result = res;
                s->has_bench_result = true;
                s->bench_active = false;
                s->bench_cancelling = false;
                s->bench_generation++;
                event_push_locked(s, &ev);
                unlock_svc(s);
                continue;
            }

            if (s->usb_test_requested) {
                disk_usb_test_request req = s->usb_test_req;
                s->usb_test_requested = false;
                s->usb_test_active = true;
                s->usb_test_cancelling = false;
                s->usb_test_cancel_flag = false;
                s->usb_test_mode = req.mode;
                snprintf(s->usb_test_target, sizeof s->usb_test_target, "%s", req.volume_root);
                snprintf(s->usb_test_phase, sizeof s->usb_test_phase, "Preparing capacity test…");
                s->usb_test_progress = 0.0f;
                s->usb_test_bytes_done = 0;
                s->usb_test_bytes_total = 0;
                s->usb_test_speed_bps = 0.0;
                s->usb_test_eta_seconds = -1.0;
                unlock_svc(s);

                app_log_info("Starting Fake USB Capacity Test on %s (mode=%d)",
                             req.volume_root, (int)req.mode);
                disk_usb_test_result res;
                disk_usb_capacity_test_volume(req.volume_root, req.mode,
                                              &s->usb_test_cancel_flag,
                                              service_usb_test_progress_cb, s, &res);

                if (res.verdict != DISK_USB_VERDICT_CANCELLED) {
                    const char *detail = res.summary[0] ? res.summary
                        : (res.error[0] ? res.error : "USB capacity test finished");
                    winkit_history_record("Disk Tools", "disk-tools",
                                          "Fake USB Capacity Test", detail, "",
                                          res.verdict == DISK_USB_VERDICT_GENUINE);
                }

                disk_service_event ev;
                memset(&ev, 0, sizeof ev);
                ev.is_usb_test = true;
                ev.usb_genuine = (res.verdict == DISK_USB_VERDICT_GENUINE);
                ev.succeeded = (res.verdict == DISK_USB_VERDICT_GENUINE ||
                                res.verdict == DISK_USB_VERDICT_FAKE_OR_FAULTY);
                ev.cancelled = (res.verdict == DISK_USB_VERDICT_CANCELLED);
                ev.elapsed_seconds = res.elapsed_seconds;
                snprintf(ev.target_label, sizeof ev.target_label, "%s", req.volume_root);
                snprintf(ev.summary, sizeof ev.summary, "%s", res.summary);
                snprintf(ev.error, sizeof ev.error, "%s", res.error);

                lock_svc(s);
                s->usb_test_result = res;
                s->has_usb_test_result = true;
                s->usb_test_active = false;
                s->usb_test_cancelling = false;
                s->usb_test_generation++;
                event_push_locked(s, &ev);
                unlock_svc(s);
                continue;
            }

            unlock_svc(s);
            break;
        }
    }
    return 0;
}

/* ---------------- Public Service API ---------------- */

disk_service *disk_service_create(void) {
    disk_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    InitializeCriticalSection(&s->mu);
    disk_inventory_init(&s->inventory);
    disk_virus_report_init(&s->virus_report);
    disk_virus_report_init(&s->virus_clean_req_report);
    s->is_admin = app_is_process_elevated();
    s->defender_available = disk_virus_defender_available();
    s->wipe_disk_index = -1;

    s->ev_scan = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_wipe = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_virus = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_bench = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_scan || !s->ev_wipe || !s->ev_virus || !s->ev_bench) {
        disk_service_destroy(s);
        return NULL;
    }

    s->th_scan = CreateThread(NULL, 0, scan_thread_proc, s, 0, NULL);
    s->th_wipe = CreateThread(NULL, 0, wipe_thread_proc, s, 0, NULL);
    s->th_virus = CreateThread(NULL, 0, virus_thread_proc, s, 0, NULL);
    s->th_bench = CreateThread(NULL, 0, bench_thread_proc, s, 0, NULL);
    if (!s->th_scan || !s->th_wipe || !s->th_virus || !s->th_bench) {
        disk_service_destroy(s);
        return NULL;
    }
    return s;
}

void disk_service_destroy(disk_service *s) {
    if (!s) return;
    lock_svc(s);
    s->shutdown = true;
    s->wipe_cancel_flag = true;
    s->defender_cancel_flag = true;
    s->bench_cancel_flag = true;
    s->usb_test_cancel_flag = true;
    unlock_svc(s);

    if (s->ev_scan) SetEvent(s->ev_scan);
    if (s->ev_wipe) SetEvent(s->ev_wipe);
    if (s->ev_virus) SetEvent(s->ev_virus);
    if (s->ev_bench) SetEvent(s->ev_bench);

    if (s->th_scan) {
        WaitForSingleObject(s->th_scan, 3000);
        CloseHandle(s->th_scan);
    }
    if (s->th_wipe) {
        WaitForSingleObject(s->th_wipe, 5000);
        CloseHandle(s->th_wipe);
    }
    if (s->th_virus) {
        WaitForSingleObject(s->th_virus, 4000);
        CloseHandle(s->th_virus);
    }
    if (s->th_bench) {
        WaitForSingleObject(s->th_bench, 5000);
        CloseHandle(s->th_bench);
    }
    if (s->ev_scan) CloseHandle(s->ev_scan);
    if (s->ev_wipe) CloseHandle(s->ev_wipe);
    if (s->ev_virus) CloseHandle(s->ev_virus);
    if (s->ev_bench) CloseHandle(s->ev_bench);

    free(s->smart_items);
    free(s->virus_clean_req_sel);
    disk_virus_report_free(&s->virus_clean_req_report);
    disk_virus_report_free(&s->virus_report);
    disk_inventory_free(&s->inventory);
    DeleteCriticalSection(&s->mu);
    free(s);
}

void disk_service_request_scan(disk_service *s) {
    if (!s) return;
    lock_svc(s);
    s->scan_requested = true;
    unlock_svc(s);
    SetEvent(s->ev_scan);
}

void disk_service_scan_sync(disk_service *s) {
    if (!s) return;
    disk_inventory fresh;
    disk_inventory_init(&fresh);
    disk_enumerate_all(&fresh);

    lock_svc(s);
    disk_inventory_free(&s->inventory);
    s->inventory = fresh;
    s->scan_loaded = true;
    s->scan_busy = false;
    s->generation++;
    unlock_svc(s);
}

void disk_service_get_status(disk_service *s, disk_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->wipe_disk_index = -1;
    if (!s) return;

    lock_svc(s);
    out->is_admin = s->is_admin;
    out->scan_busy = s->scan_busy;
    out->scan_loaded = s->scan_loaded;
    out->generation = s->generation;
    out->wipe_active = s->wipe_active || s->wipe_requested;
    out->fix_active = s->fix_active || s->fix_requested;
    out->wipe_cancelling = s->wipe_cancelling;
    out->virus_scan_busy = s->virus_scan_busy || s->virus_scan_requested;
    out->virus_clean_busy = s->virus_clean_busy || s->virus_clean_requested;
    out->defender_busy = s->defender_busy || s->defender_requested;
    out->defender_available = s->defender_available;
    out->virus_generation = s->virus_generation;
    out->defender_generation = s->defender_generation;
    out->smart_busy = s->smart_busy || s->smart_requested;
    out->smart_loaded = s->smart_loaded;
    out->smart_generation = s->smart_generation;
    out->bench_active = s->bench_active || s->bench_requested;
    out->bench_cancelling = s->bench_cancelling;
    snprintf(out->bench_target, sizeof out->bench_target, "%s", s->bench_target);
    snprintf(out->bench_phase, sizeof out->bench_phase, "%s", s->bench_phase);
    out->bench_progress = s->bench_progress;
    out->bench_live_mbps = s->bench_live_mbps;
    out->bench_generation = s->bench_generation;
    out->usb_test_active = s->usb_test_active || s->usb_test_requested;
    out->usb_test_cancelling = s->usb_test_cancelling;
    out->usb_test_mode = s->usb_test_mode;
    snprintf(out->usb_test_target, sizeof out->usb_test_target, "%s", s->usb_test_target);
    snprintf(out->usb_test_phase, sizeof out->usb_test_phase, "%s", s->usb_test_phase);
    out->usb_test_progress = s->usb_test_progress;
    out->usb_test_bytes_done = s->usb_test_bytes_done;
    out->usb_test_bytes_total = s->usb_test_bytes_total;
    out->usb_test_speed_bps = s->usb_test_speed_bps;
    out->usb_test_eta_seconds = s->usb_test_eta_seconds;
    out->usb_test_generation = s->usb_test_generation;
    out->wipe_scope = s->wipe_scope;
    out->wipe_method = s->wipe_method;
    out->wipe_disk_index = s->wipe_disk_index;
    snprintf(out->wipe_target_label, sizeof out->wipe_target_label, "%s", s->wipe_target_label);
    snprintf(out->wipe_phase, sizeof out->wipe_phase, "%s", s->wipe_phase);
    out->pass_current = s->pass_current;
    out->pass_total = s->pass_total;
    out->pass_bytes_done = s->pass_bytes_done;
    out->pass_bytes_total = s->pass_bytes_total;
    out->overall_bytes_done = s->overall_bytes_done;
    out->overall_bytes_total = s->overall_bytes_total;
    out->overall_progress = s->overall_progress;
    out->speed_bps = s->speed_bps;
    out->eta_seconds = s->eta_seconds;
    out->elapsed_seconds = s->elapsed_seconds;
    unlock_svc(s);
}

bool disk_service_copy_inventory(disk_service *s, disk_inventory *out) {
    if (!s || !out) return false;
    lock_svc(s);
    bool ok = disk_inventory_copy(out, &s->inventory);
    unlock_svc(s);
    return ok;
}

bool disk_service_is_busy(disk_service *s) {
    if (!s) return false;
    lock_svc(s);
    bool busy = s->scan_busy || s->smart_busy || s->smart_requested ||
                s->wipe_active || s->wipe_requested ||
                s->fix_active || s->fix_requested ||
                s->bench_active || s->bench_requested ||
                s->usb_test_active || s->usb_test_requested ||
                s->virus_scan_busy || s->virus_scan_requested ||
                s->virus_clean_busy || s->virus_clean_requested ||
                s->defender_busy || s->defender_requested;
    unlock_svc(s);
    return busy;
}

bool disk_service_start_wipe(disk_service *s, const disk_wipe_request *req,
                             char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!s || !req) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Invalid wipe request.");
        return false;
    }
    if (!disk_wipe_method_get(req->method)) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Unsupported wipe method.");
        return false;
    }

    lock_svc(s);
    if (s->wipe_active || s->wipe_requested || s->fix_active || s->fix_requested ||
        s->bench_active || s->bench_requested || s->usb_test_active || s->usb_test_requested) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "Another disk operation or test is already in progress.");
        return false;
    }

    if (req->scope == DISK_WIPE_SCOPE_ENTIRE_DRIVE) {
        if (!s->is_admin) {
            unlock_svc(s);
            if (err && err_cap > 0) snprintf(err, err_cap, "Administrator privileges are required to wipe an entire drive.");
            return false;
        }
        const disk_drive_info *found = NULL;
        for (size_t i = 0; i < s->inventory.drive_count; ++i) {
            if (s->inventory.drives[i].disk_index == req->disk_index) {
                found = &s->inventory.drives[i];
                break;
            }
        }
        char guard_err[256] = { 0 };
        if (!disk_can_wipe_entire_disk(found, s->inventory.system_disk_index, guard_err, sizeof guard_err)) {
            unlock_svc(s);
            if (err && err_cap > 0) snprintf(err, err_cap, "%s", guard_err);
            return false;
        }
        if (req->format_after_wipe) {
            if (!disk_is_valid_volume_label(req->format_label, req->format_fs)) {
                unlock_svc(s);
                if (err && err_cap > 0) snprintf(err, err_cap, "Invalid volume label for selected filesystem.");
                return false;
            }
            if (!disk_fs_supports_capacity(req->format_fs, found->size_bytes)) {
                unlock_svc(s);
                if (err && err_cap > 0) snprintf(err, err_cap, "Selected filesystem does not support this drive's capacity (FAT32 max is 32 GB).");
                return false;
            }
            if (!disk_part_style_supports_capacity(req->format_use_gpt, found->size_bytes)) {
                unlock_svc(s);
                if (err && err_cap > 0) snprintf(err, err_cap, "Drives larger than 2 TB require GPT to use full capacity.");
                return false;
            }
        }
    } else if (req->scope == DISK_WIPE_SCOPE_FREE_SPACE) {
        if (!req->volume_root[0]) {
            unlock_svc(s);
            if (err && err_cap > 0) snprintf(err, err_cap, "No volume selected for free-space wipe.");
            return false;
        }
    }

    s->active_req = *req;
    s->wipe_requested = true;
    s->wipe_cancel_flag = false;
    s->wipe_cancelling = false;
    unlock_svc(s);

    SetEvent(s->ev_wipe);
    return true;
}

void disk_service_cancel_wipe(disk_service *s) {
    if (!s) return;
    lock_svc(s);
    if (s->wipe_active || s->wipe_requested) {
        s->wipe_cancel_flag = true;
        s->wipe_cancelling = true;
        snprintf(s->wipe_phase, sizeof s->wipe_phase, "Cancelling…");
    }
    unlock_svc(s);
}

bool disk_service_start_fix_capacity(disk_service *s, const disk_fix_request *req,
                                     char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!s || !req) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Invalid fix request.");
        return false;
    }

    lock_svc(s);
    if (s->wipe_active || s->wipe_requested || s->fix_active || s->fix_requested ||
        s->bench_active || s->bench_requested || s->usb_test_active || s->usb_test_requested) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "Another disk operation or test is already in progress.");
        return false;
    }
    if (!s->is_admin) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "Administrator privileges are required to reset partitions and format.");
        return false;
    }

    const disk_drive_info *found = NULL;
    for (size_t i = 0; i < s->inventory.drive_count; ++i) {
        if (s->inventory.drives[i].disk_index == req->disk_index) {
            found = &s->inventory.drives[i];
            break;
        }
    }
    char guard_err[256] = { 0 };
    if (!disk_can_wipe_entire_disk(found, s->inventory.system_disk_index, guard_err, sizeof guard_err)) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "%s", guard_err);
        return false;
    }
    if (!disk_is_valid_volume_label(req->format_label, req->format_fs)) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "Invalid volume label for selected filesystem.");
        return false;
    }
    if (!disk_fs_supports_capacity(req->format_fs, found->size_bytes)) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "FAT32 is limited to drives <= 32 GB on Windows. Choose exFAT or NTFS.");
        return false;
    }
    if (!disk_part_style_supports_capacity(req->format_use_gpt, found->size_bytes)) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "Drives larger than 2 TB require GPT to restore full capacity.");
        return false;
    }

    s->active_fix_req = *req;
    s->fix_requested = true;
    unlock_svc(s);

    SetEvent(s->ev_wipe);
    return true;
}

/* ---------------- USB Virus Cleaner & Defender Service API ---------------- */

bool disk_service_request_virus_scan(disk_service *s, const char *volume_root,
                                     char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!s || !volume_root || !volume_root[0]) {
        if (err && err_cap > 0) snprintf(err, err_cap, "No volume selected.");
        return false;
    }
    wchar_t sys_dir[MAX_PATH] = { 0 };
    char sys_letter = 'C';
    if (GetSystemDirectoryW(sys_dir, MAX_PATH) >= 2 && sys_dir[1] == L':') {
        sys_letter = (char)toupper((unsigned char)sys_dir[0]);
    }
    if (!disk_virus_is_safe_volume_root(volume_root, sys_letter)) {
        if (err && err_cap > 0) snprintf(err, err_cap, "USB Virus Cleaner only scans non-system external/USB volumes.");
        return false;
    }
    lock_svc(s);
    if (s->virus_clean_busy || s->virus_clean_requested) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "Cleaning is already in progress.");
        return false;
    }
    snprintf(s->virus_scan_root, sizeof s->virus_scan_root, "%s", volume_root);
    s->virus_scan_requested = true;
    unlock_svc(s);
    SetEvent(s->ev_virus);
    return true;
}

bool disk_service_copy_virus_report(disk_service *s, disk_virus_report *out) {
    if (!s || !out) return false;
    lock_svc(s);
    bool ok = disk_virus_report_copy(out, &s->virus_report);
    unlock_svc(s);
    return ok;
}

bool disk_service_start_virus_clean(disk_service *s, const disk_virus_report *report,
                                    const bool *selected, size_t count,
                                    char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!s || !report || report->count == 0) {
        if (err && err_cap > 0) snprintf(err, err_cap, "No findings to clean.");
        return false;
    }
    lock_svc(s);
    if (s->virus_clean_busy || s->virus_clean_requested || s->wipe_active || s->fix_active) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "Another disk operation is already running.");
        return false;
    }
    bool *sel_copy = NULL;
    if (selected && count > 0) {
        sel_copy = malloc(count * sizeof(bool));
        if (!sel_copy) {
            unlock_svc(s);
            if (err && err_cap > 0) snprintf(err, err_cap, "Out of memory.");
            return false;
        }
        memcpy(sel_copy, selected, count * sizeof(bool));
    }
    free(s->virus_clean_req_sel);
    s->virus_clean_req_sel = sel_copy;
    s->virus_clean_req_sel_count = sel_copy ? count : 0;
    disk_virus_report_copy(&s->virus_clean_req_report, report);
    s->virus_clean_requested = true;
    unlock_svc(s);
    SetEvent(s->ev_virus);
    return true;
}

bool disk_service_start_defender_scan(disk_service *s, const char *volume_root,
                                      char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!s || !volume_root || !volume_root[0]) {
        if (err && err_cap > 0) snprintf(err, err_cap, "No volume selected.");
        return false;
    }
    if (!s->defender_available) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Microsoft Defender CLI (MpCmdRun.exe) is not available.");
        return false;
    }
    lock_svc(s);
    if (s->defender_busy || s->defender_requested) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "Microsoft Defender scan is already running.");
        return false;
    }
    snprintf(s->defender_target, sizeof s->defender_target, "%s", volume_root);
    s->defender_requested = true;
    s->defender_cancel_flag = false;
    s->has_defender_result = false;
    unlock_svc(s);
    SetEvent(s->ev_virus);
    return true;
}

void disk_service_cancel_defender_scan(disk_service *s) {
    if (!s) return;
    lock_svc(s);
    s->defender_cancel_flag = true;
    unlock_svc(s);
}

bool disk_service_copy_defender_result(disk_service *s, disk_defender_result *out) {
    if (!s || !out) return false;
    lock_svc(s);
    bool has = s->has_defender_result;
    if (has) *out = s->defender_result;
    unlock_svc(s);
    return has;
}

bool disk_service_pop_event(disk_service *s, disk_service_event *out) {
    if (!s || !out) return false;
    lock_svc(s);
    if (s->event_count == 0) {
        unlock_svc(s);
        return false;
    }
    *out = s->events[s->event_head];
    s->event_head = (s->event_head + 1) % DISK_EVENT_CAP;
    s->event_count--;
    unlock_svc(s);
    return true;
}

/* ---------------- Safe Eject (USB & External Drives) ---------------- */

bool disk_service_eject_disk(disk_service *s, int disk_index, const char *pnp_instance_id,
                             char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (disk_index < 0) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Invalid disk index.");
        return false;
    }

    /* Try locking & dismounting volumes gracefully first (best-effort) */
    HANDLE locked[DISK_MAX_LOCKED_VOLS];
    size_t nlocked = lock_and_dismount_disk_volumes(disk_index, locked, DISK_MAX_LOCKED_VOLS);
    release_locked_volumes(locked, nlocked);

    bool ejected = false;
    if (pnp_instance_id && pnp_instance_id[0]) {
        wchar_t wpnp[256] = { 0 };
        if (utf8_to_wide(pnp_instance_id, wpnp, 256)) {
            DEVINST dev = 0;
            if (CM_Locate_DevNodeW(&dev, wpnp, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) {
                /* Walk up to removable USB Mass Storage ancestor if needed */
                DEVINST target = dev;
                for (int depth = 0; depth < 4; ++depth) {
                    DWORD caps = 0;
                    ULONG len = sizeof caps;
                    if (CM_Get_DevNode_Registry_PropertyW(target, CM_DRP_CAPABILITIES, NULL,
                                                          &caps, &len, 0) == CR_SUCCESS &&
                        (caps & CM_DEVCAP_REMOVABLE)) {
                        break;
                    }
                    DEVINST parent = 0;
                    if (CM_Get_Parent(&parent, target, 0) != CR_SUCCESS) break;
                    target = parent;
                }

                PNP_VETO_TYPE veto_type = PNP_VetoTypeUnknown;
                wchar_t veto_name[MAX_PATH] = { 0 };
                CONFIGRET cr = CM_Request_Device_EjectW(target, &veto_type, veto_name, MAX_PATH, 0);
                if (cr == CR_SUCCESS && veto_type == PNP_VetoTypeUnknown) {
                    ejected = true;
                } else if (cr == CR_REMOVE_VETOED) {
                    char vbuf[160] = { 0 };
                    wide_to_utf8(veto_name, vbuf, sizeof vbuf);
                    if (err && err_cap > 0) {
                        snprintf(err, err_cap, "Drive is currently in use%s%s. Close open files and retry.",
                                 vbuf[0] ? " by " : "", vbuf);
                    }
                    return false;
                }
            }
        }
    }

    if (!ejected) {
        /* Fallback: IOCTL_STORAGE_EJECT_MEDIA */
        wchar_t path[64];
        swprintf(path, 64, L"\\\\.\\PhysicalDrive%d", disk_index);
        HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               NULL, OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD bytes = 0;
            if (DeviceIoControl(h, IOCTL_STORAGE_EJECT_MEDIA, NULL, 0, NULL, 0, &bytes, NULL)) {
                ejected = true;
            }
            CloseHandle(h);
        }
    }

    if (ejected && s) {
        disk_service_request_scan(s);
    } else if (!ejected && err && err_cap > 0 && !err[0]) {
        snprintf(err, err_cap, "Could not eject Disk %d. Close any open folders or use Windows Safely Remove.", disk_index);
    }
    return ejected;
}

/* ---------------- S.M.A.R.T., Speed Benchmark & Fake USB Tester API ---------------- */

void disk_service_request_smart_scan(disk_service *s) {
    if (!s) return;
    lock_svc(s);
    if (!s->scan_loaded) s->scan_requested = true;
    s->smart_requested = true;
    unlock_svc(s);
    SetEvent(s->ev_scan);
}

size_t disk_service_copy_smart_all(disk_service *s, disk_smart_info *out, size_t cap) {
    if (!s || !out || cap == 0) return 0;
    lock_svc(s);
    size_t n = s->smart_count < cap ? s->smart_count : cap;
    if (n > 0 && s->smart_items) {
        memcpy(out, s->smart_items, n * sizeof *out);
    } else {
        n = 0;
    }
    unlock_svc(s);
    return n;
}

bool disk_service_copy_smart_for_disk(disk_service *s, int disk_index, disk_smart_info *out) {
    if (!s || !out || disk_index < 0) return false;
    lock_svc(s);
    bool found = false;
    for (size_t i = 0; i < s->smart_count; ++i) {
        if (s->smart_items && s->smart_items[i].disk_index == disk_index) {
            *out = s->smart_items[i];
            found = true;
            break;
        }
    }
    unlock_svc(s);
    return found;
}

bool disk_service_start_benchmark(disk_service *s, const disk_bench_request *req,
                                  char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!s || !req || !req->volume_root[0]) {
        if (err && err_cap > 0) snprintf(err, err_cap, "No target volume selected for speed benchmark.");
        return false;
    }
    lock_svc(s);
    if (s->wipe_active || s->wipe_requested || s->fix_active || s->fix_requested ||
        s->bench_active || s->bench_requested || s->usb_test_active || s->usb_test_requested) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "Another disk operation or test is already in progress.");
        return false;
    }
    s->bench_req = *req;
    if (s->bench_req.test_size_bytes == 0) {
        s->bench_req.test_size_bytes = disk_bench_preset_bytes(DISK_BENCH_SIZE_128MB);
    }
    s->bench_requested = true;
    s->bench_cancel_flag = false;
    s->bench_cancelling = false;
    unlock_svc(s);
    SetEvent(s->ev_bench);
    return true;
}

void disk_service_cancel_benchmark(disk_service *s) {
    if (!s) return;
    lock_svc(s);
    if (s->bench_active || s->bench_requested) {
        s->bench_cancel_flag = true;
        s->bench_cancelling = true;
        snprintf(s->bench_phase, sizeof s->bench_phase, "Cancelling & deleting temp file…");
    }
    unlock_svc(s);
}

bool disk_service_copy_bench_result(disk_service *s, disk_bench_result *out) {
    if (!s || !out) return false;
    lock_svc(s);
    bool has = s->has_bench_result;
    if (has) *out = s->bench_result;
    unlock_svc(s);
    return has;
}

bool disk_service_start_usb_test(disk_service *s, const disk_usb_test_request *req,
                                 char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!s || !req || !req->volume_root[0]) {
        if (err && err_cap > 0) snprintf(err, err_cap, "No target volume selected for USB capacity test.");
        return false;
    }
    lock_svc(s);
    if (s->wipe_active || s->wipe_requested || s->fix_active || s->fix_requested ||
        s->bench_active || s->bench_requested || s->usb_test_active || s->usb_test_requested) {
        unlock_svc(s);
        if (err && err_cap > 0) snprintf(err, err_cap, "Another disk operation or test is already in progress.");
        return false;
    }
    s->usb_test_req = *req;
    s->usb_test_requested = true;
    s->usb_test_cancel_flag = false;
    s->usb_test_cancelling = false;
    unlock_svc(s);
    SetEvent(s->ev_bench);
    return true;
}

void disk_service_cancel_usb_test(disk_service *s) {
    if (!s) return;
    lock_svc(s);
    if (s->usb_test_active || s->usb_test_requested) {
        s->usb_test_cancel_flag = true;
        s->usb_test_cancelling = true;
        snprintf(s->usb_test_phase, sizeof s->usb_test_phase, "Cancelling & cleaning up temp folder…");
    }
    unlock_svc(s);
}

bool disk_service_copy_usb_test_result(disk_service *s, disk_usb_test_result *out) {
    if (!s || !out) return false;
    lock_svc(s);
    bool has = s->has_usb_test_result;
    if (has) *out = s->usb_test_result;
    unlock_svc(s);
    return has;
}

/* ---------------- Utility Launchers ---------------- */

bool disk_open_in_explorer(const char *root_path) {
    if (!root_path || !root_path[0]) return false;
    wchar_t wpath[MAX_PATH] = { 0 };
    if (!utf8_to_wide(root_path, wpath, MAX_PATH)) return false;
    HINSTANCE res = ShellExecuteW(NULL, L"open", wpath, NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)res > 32;
}

bool disk_open_disk_management(void) {
    HINSTANCE res = ShellExecuteW(NULL, L"open", L"diskmgmt.msc", NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)res > 32;
}

/* ---------------- Sandbox-Safe Unit Test Hooks ---------------- */

bool disk_wipe_test_file(const char *file_path, uint64_t length_bytes, uint32_t sector_size,
                         disk_wipe_method method, bool verify,
                         const volatile bool *cancel_flag,
                         uint64_t *bytes_written_out, bool *verified_out,
                         char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    wchar_t wpath[MAX_PATH] = { 0 };
    if (!utf8_to_wide(file_path, wpath, MAX_PATH) || !wpath[0]) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Invalid test file path.");
        return false;
    }
    HANDLE h = CreateFileW(wpath, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, FILE_FLAG_WRITE_THROUGH, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        format_win32_error(GetLastError(), err, err_cap);
        return false;
    }
    bool cancelled = false;
    bool ok = overwrite_handle_passes(h, length_bytes, sector_size, method, verify,
                                      cancel_flag, NULL, NULL,
                                      bytes_written_out, verified_out, &cancelled,
                                      err, err_cap);
    CloseHandle(h);
    return ok && !cancelled;
}

bool disk_wipe_free_space_bounded(const char *dir_root, uint64_t max_bytes,
                                  disk_wipe_method method, bool scrub_filenames,
                                  const volatile bool *cancel_flag,
                                  uint64_t *bytes_written_out,
                                  char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    if (!dir_root || !dir_root[0] || max_bytes == 0) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Invalid bounded wipe parameters.");
        return false;
    }
    bool cancelled = false;
    bool ok = execute_free_space_wipe(dir_root, false, max_bytes, method, scrub_filenames,
                                      cancel_flag, NULL, NULL,
                                      bytes_written_out, &cancelled, err, err_cap);
    return ok && !cancelled;
}

bool disk_clear_layout_test_file(const char *file_path, uint64_t length_bytes,
                                 uint32_t sector_size, char *err, size_t err_cap) {
    if (err && err_cap > 0) err[0] = '\0';
    wchar_t wpath[MAX_PATH] = { 0 };
    if (!utf8_to_wide(file_path, wpath, MAX_PATH) || !wpath[0]) {
        if (err && err_cap > 0) snprintf(err, err_cap, "Invalid test file path.");
        return false;
    }
    HANDLE h = CreateFileW(wpath, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING, FILE_FLAG_WRITE_THROUGH, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        format_win32_error(GetLastError(), err, err_cap);
        return false;
    }
    bool ok = zero_disk_head_and_tail(h, length_bytes, sector_size, err, err_cap);
    CloseHandle(h);
    return ok;
}
