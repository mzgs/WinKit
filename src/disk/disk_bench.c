#define WIN32_LEAN_AND_MEAN
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0602
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif

#include <windows.h>
#include <bcrypt.h>

#include "disk_bench.h"
#include "disk_model.h"
#include "winkit_common.h"

#include <ctype.h>
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    DISK_BENCH_ALIGN = 4096,
    DISK_BENCH_SEQ_CHUNK = 1024 * 1024,          /* 1 MiB sequential I/O buffer */
    DISK_BENCH_RAND_BLOCK = 4096,                /* 4 KiB random I/O size */
    DISK_BENCH_RAND_READ_MAX_OPS = 2048,
    DISK_BENCH_RAND_READ_MIN_OPS = 32,
    DISK_BENCH_RAND_WRITE_MAX_OPS = 1024,
    DISK_BENCH_RAND_WRITE_MIN_OPS = 16,

    DISK_USB_PAGE_BYTES = 4096,
    DISK_USB_IO_SLICE = 1024 * 1024,             /* 1 MiB aligned read/write buffer */
    DISK_USB_QUICK_CHUNK_BYTES = 1024 * 1024,    /* 1 MiB files in Quick Spot-Check */
    DISK_USB_FULL_CHUNK_BYTES = 64 * 1024 * 1024,/* 64 MiB FAT32-safe files in Full Verify */
    DISK_USB_QUICK_CAP_BYTES = 256 * 1024 * 1024,/* 256 MiB Quick Spot-Check default ceiling */
};

static const uint64_t k_usb_block_magic = 0x574B555342544553ULL; /* "WKUSBTES" */

/* ---------------- Pure Math & Classification Helpers ---------------- */

uint64_t disk_bench_preset_bytes(int preset) {
    switch (preset) {
    case DISK_BENCH_SIZE_64MB:  return 64ULL * 1024ULL * 1024ULL;
    case DISK_BENCH_SIZE_256MB: return 256ULL * 1024ULL * 1024ULL;
    case DISK_BENCH_SIZE_128MB:
    default:                    return 128ULL * 1024ULL * 1024ULL;
    }
}

const char *disk_bench_preset_label(int preset) {
    switch (preset) {
    case DISK_BENCH_SIZE_64MB:  return "64 MB";
    case DISK_BENCH_SIZE_256MB: return "256 MB";
    case DISK_BENCH_SIZE_128MB:
    default:                    return "128 MB";
    }
}

double disk_bench_calc_mbps(uint64_t bytes, double seconds) {
    if (bytes == 0 || !isfinite(seconds) || seconds <= 1e-9) return 0.0;
    return ((double)bytes / (1024.0 * 1024.0)) / seconds;
}

double disk_bench_calc_iops(uint64_t ops, double seconds) {
    if (ops == 0 || !isfinite(seconds) || seconds <= 1e-9) return 0.0;
    return (double)ops / seconds;
}

const char *disk_bench_classify_tier(double seq_read_mbps, double rand4k_read_iops) {
    if (seq_read_mbps >= 3500.0) return "NVMe PCIe Gen4/5 Class";
    if (seq_read_mbps >= 1200.0) return "NVMe PCIe Gen3 Class";
    if (seq_read_mbps >= 350.0)  return "SATA SSD / Fast USB 3.2";
    if (seq_read_mbps >= 100.0)  return (rand4k_read_iops >= 2500.0) ? "SSD / USB 3.0 Flash" : "HDD / USB 3.0 Class";
    if (seq_read_mbps >= 35.0)   return "Standard USB 3.0 / HDD";
    if (seq_read_mbps > 0.0)     return "USB 2.0 / Slow Flash";
    return "—";
}

const char *disk_usb_verdict_label(disk_usb_verdict verdict) {
    switch (verdict) {
    case DISK_USB_VERDICT_GENUINE:        return "Genuine Capacity Verified";
    case DISK_USB_VERDICT_FAKE_OR_FAULTY: return "Counterfeit / Faulty Storage Detected";
    case DISK_USB_VERDICT_CANCELLED:      return "Test Cancelled";
    case DISK_USB_VERDICT_ERROR:          return "Test Error";
    case DISK_USB_VERDICT_NONE:
    default:                              return "Not Tested";
    }
}

/* ---------------- Pure Cryptographic/Deterministic Block Tagging ---------------- */

static uint64_t splitmix64_next(uint64_t *state) {
    uint64_t z = (*state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static uint64_t read_u64_le(const uint8_t *p) {
    return ((uint64_t)p[0]) |
           ((uint64_t)p[1] << 8) |
           ((uint64_t)p[2] << 16) |
           ((uint64_t)p[3] << 24) |
           ((uint64_t)p[4] << 32) |
           ((uint64_t)p[5] << 40) |
           ((uint64_t)p[6] << 48) |
           ((uint64_t)p[7] << 56);
}

static void write_u64_le(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
    p[4] = (uint8_t)((v >> 32) & 0xFFu);
    p[5] = (uint8_t)((v >> 40) & 0xFFu);
    p[6] = (uint8_t)((v >> 48) & 0xFFu);
    p[7] = (uint8_t)((v >> 56) & 0xFFu);
}

static uint64_t hash_page_words(const uint8_t *page, size_t bytes) {
    uint64_t h = 0xCBF29CE484222325ULL;
    size_t words = bytes / 8;
    for (size_t i = 0; i < words; ++i) {
        uint64_t w = read_u64_le(page + i * 8);
        h ^= w;
        h *= 0x100000001B3ULL;
        h ^= (h >> 33);
    }
    return h;
}

static void fill_single_usb_page(uint8_t *page, uint64_t nonce_lo, uint64_t nonce_hi,
                                 uint64_t logical_offset) {
    write_u64_le(page + 0, k_usb_block_magic);
    write_u64_le(page + 8, nonce_lo);
    write_u64_le(page + 16, nonce_hi);
    write_u64_le(page + 24, logical_offset);

    uint64_t st = nonce_lo ^ logical_offset ^ (nonce_hi * 0x9E3779B97F4A7C15ULL) ^ 0xA5A55A5AF0F00F0FULL;
    for (size_t off = 32; off < DISK_USB_PAGE_BYTES - 8; off += 8) {
        write_u64_le(page + off, splitmix64_next(&st));
    }

    uint64_t crc = hash_page_words(page, DISK_USB_PAGE_BYTES - 8);
    write_u64_le(page + DISK_USB_PAGE_BYTES - 8, crc);
}

static disk_usb_block_status verify_single_usb_page(const uint8_t *page,
                                                    uint64_t nonce_lo, uint64_t nonce_hi,
                                                    uint64_t expected_offset,
                                                    uint64_t *found_offset_out) {
    uint64_t magic = read_u64_le(page + 0);
    uint64_t nlo = read_u64_le(page + 8);
    uint64_t nhi = read_u64_le(page + 16);
    uint64_t got_off = read_u64_le(page + 24);
    uint64_t stored_crc = read_u64_le(page + DISK_USB_PAGE_BYTES - 8);

    if (magic != k_usb_block_magic || nlo != nonce_lo || nhi != nonce_hi) {
        return DISK_USB_BLOCK_CORRUPTED;
    }

    uint64_t calc_crc = hash_page_words(page, DISK_USB_PAGE_BYTES - 8);
    if (calc_crc != stored_crc) {
        return DISK_USB_BLOCK_CORRUPTED;
    }

    /* Check deterministic payload words against the block's claimed offset */
    uint64_t st = nonce_lo ^ got_off ^ (nonce_hi * 0x9E3779B97F4A7C15ULL) ^ 0xA5A55A5AF0F00F0FULL;
    for (size_t off = 32; off < DISK_USB_PAGE_BYTES - 8; off += 8) {
        if (read_u64_le(page + off) != splitmix64_next(&st)) {
            return DISK_USB_BLOCK_CORRUPTED;
        }
    }

    if (got_off != expected_offset) {
        if (found_offset_out) *found_offset_out = got_off;
        return DISK_USB_BLOCK_WRAPPED;
    }
    return DISK_USB_BLOCK_OK;
}

void disk_usb_fill_tagged_block(uint8_t *buf, size_t len,
                                uint64_t nonce_lo, uint64_t nonce_hi,
                                uint64_t logical_offset) {
    if (!buf || len < DISK_USB_PAGE_BYTES) return;
    size_t pages = len / DISK_USB_PAGE_BYTES;
    for (size_t i = 0; i < pages; ++i) {
        fill_single_usb_page(buf + i * DISK_USB_PAGE_BYTES,
                             nonce_lo, nonce_hi,
                             logical_offset + (uint64_t)i * DISK_USB_PAGE_BYTES);
    }
}

disk_usb_block_status disk_usb_verify_tagged_block(const uint8_t *buf, size_t len,
                                                   uint64_t nonce_lo, uint64_t nonce_hi,
                                                   uint64_t expected_offset,
                                                   uint64_t *found_offset_out) {
    if (!buf || len < DISK_USB_PAGE_BYTES) return DISK_USB_BLOCK_CORRUPTED;
    size_t pages = len / DISK_USB_PAGE_BYTES;
    for (size_t i = 0; i < pages; ++i) {
        disk_usb_block_status st = verify_single_usb_page(
            buf + i * DISK_USB_PAGE_BYTES,
            nonce_lo, nonce_hi,
            expected_offset + (uint64_t)i * DISK_USB_PAGE_BYTES,
            found_offset_out);
        if (st != DISK_USB_BLOCK_OK) return st;
    }
    return DISK_USB_BLOCK_OK;
}

/* ---------------- Win32 File & Timing Helpers ---------------- */

static double qpc_now_sec(void) {
    static LARGE_INTEGER freq = { 0 };
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return freq.QuadPart > 0 ? ((double)now.QuadPart / (double)freq.QuadPart) : 0.0;
}

static bool utf8_to_wide_local(const char *s, wchar_t *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = L'\0';
    if (!s || !s[0]) return false;
    return MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap) > 0;
}

static void wide_to_utf8_local(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

static void format_io_error(DWORD code, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (code == ERROR_ACCESS_DENIED) {
        snprintf(out, cap, "Access denied writing to this drive. Pick a writable drive or run as Administrator.");
        return;
    }
    if (code == ERROR_WRITE_PROTECT) {
        snprintf(out, cap, "Drive is write-protected.");
        return;
    }
    if (code == ERROR_DISK_FULL || code == ERROR_HANDLE_DISK_FULL) {
        snprintf(out, cap, "Not enough free space available on this volume.");
        return;
    }
    if (code == ERROR_DEV_NOT_EXIST || code == ERROR_DEVICE_NOT_CONNECTED || code == ERROR_NOT_READY) {
        snprintf(out, cap, "Drive was disconnected or is not ready.");
        return;
    }
    wchar_t wbuf[256] = { 0 };
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL, code, 0, wbuf, (DWORD)(sizeof wbuf / sizeof wbuf[0]), NULL);
    if (n > 0) {
        wide_to_utf8_local(wbuf, out, cap);
        disk_trim_and_sanitize(out);
    } else {
        snprintf(out, cap, "Windows I/O error %lu", (unsigned long)code);
    }
}

static void delete_file_with_retry(const wchar_t *wpath) {
    if (!wpath || !wpath[0]) return;
    SetFileAttributesW(wpath, FILE_ATTRIBUTE_NORMAL);
    for (int i = 0; i < 6; ++i) {
        if (DeleteFileW(wpath)) return;
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return;
        Sleep(40);
    }
}

static void remove_test_dir_recursive(const wchar_t *wdir) {
    if (!wdir || !wdir[0]) return;
    wchar_t pattern[MAX_PATH + 32];
    swprintf(pattern, sizeof pattern / sizeof pattern[0], L"%ls\\*", wdir);

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            wchar_t child[MAX_PATH + 64];
            swprintf(child, sizeof child / sizeof child[0], L"%ls\\%ls", wdir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                remove_test_dir_recursive(child);
            } else {
                delete_file_with_retry(child);
            }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }

    SetFileAttributesW(wdir, FILE_ATTRIBUTE_NORMAL);
    for (int i = 0; i < 6; ++i) {
        if (RemoveDirectoryW(wdir)) return;
        DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return;
        Sleep(40);
    }
}

static bool join_path_w(const char *dir_utf8, const wchar_t *leaf, wchar_t *out, size_t out_cap) {
    wchar_t wdir[MAX_PATH] = { 0 };
    if (!utf8_to_wide_local(dir_utf8, wdir, MAX_PATH)) return false;
    size_t len = wcslen(wdir);
    while (len > 0 && (wdir[len - 1] == L'\\' || wdir[len - 1] == L'/')) {
        /* Preserve "C:\" root slash */
        if (len == 3 && wdir[1] == L':') break;
        wdir[--len] = L'\0';
    }
    bool need_sep = (len > 0 && wdir[len - 1] != L'\\' && wdir[len - 1] != L'/');
    int n = swprintf(out, out_cap, L"%ls%ls%ls", wdir, need_sep ? L"\\" : L"", leaf);
    return n > 0 && (size_t)n < out_cap;
}

static bool is_system_drive_path(const char *path) {
    if (!path || !isalpha((unsigned char)path[0]) || path[1] != ':') return false;
    wchar_t sys_dir[MAX_PATH] = { 0 };
    wchar_t sys_ltr = L'C';
    if (GetSystemDirectoryW(sys_dir, MAX_PATH) >= 2 && sys_dir[1] == L':') {
        sys_ltr = towupper(sys_dir[0]);
    }
    return (wchar_t)toupper((unsigned char)path[0]) == sys_ltr;
}

static void generate_session_nonce(uint64_t *lo, uint64_t *hi) {
    uint64_t vals[2] = { 0, 0 };
    if (BCryptGenRandom(NULL, (PUCHAR)vals, (ULONG)sizeof vals, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        LARGE_INTEGER pc;
        QueryPerformanceCounter(&pc);
        uint64_t s = (uint64_t)pc.QuadPart ^ ((uint64_t)GetCurrentProcessId() << 32) ^ GetTickCount64();
        vals[0] = splitmix64_next(&s);
        vals[1] = splitmix64_next(&s);
    }
    if (vals[0] == 0) vals[0] = 0x517CC1B727220A95ULL;
    if (vals[1] == 0) vals[1] = 0x9E3779B97F4A7C15ULL;
    *lo = vals[0];
    *hi = vals[1];
}

static void emit_progress(disk_bench_progress_fn cb, void *user,
                          const char *phase, float progress,
                          uint64_t done, uint64_t total,
                          double speed_bps, double eta_sec) {
    if (!cb) return;
    if (progress < 0.0f) progress = 0.0f;
    if (progress > 1.0f) progress = 1.0f;
    disk_bench_progress p;
    memset(&p, 0, sizeof p);
    p.phase = phase;
    p.progress = progress;
    p.bytes_done = done;
    p.bytes_total = total;
    p.speed_bps = speed_bps;
    p.eta_seconds = eta_sec;
    cb(&p, user);
}

static bool write_all_handle(HANDLE h, const uint8_t *buf, DWORD len, DWORD *err_out) {
    DWORD done = 0;
    while (done < len) {
        DWORD n = 0;
        if (!WriteFile(h, buf + done, len - done, &n, NULL)) {
            if (err_out) *err_out = GetLastError();
            return false;
        }
        if (n == 0) {
            if (err_out) *err_out = ERROR_WRITE_FAULT;
            return false;
        }
        done += n;
    }
    return true;
}

static bool read_all_handle(HANDLE h, uint8_t *buf, DWORD len, DWORD *err_out) {
    DWORD done = 0;
    while (done < len) {
        DWORD n = 0;
        if (!ReadFile(h, buf + done, len - done, &n, NULL)) {
            if (err_out) *err_out = GetLastError();
            return false;
        }
        if (n == 0) {
            if (err_out) *err_out = ERROR_HANDLE_EOF;
            return false;
        }
        done += n;
    }
    return true;
}

/* ---------------- Feature 2: Quick Disk Speed Benchmark ---------------- */

bool disk_bench_run_in_dir(const char *dir_path, uint64_t test_size_bytes,
                           bool enforce_free_margin,
                           const volatile bool *cancel_flag,
                           disk_bench_progress_fn progress_cb, void *progress_user,
                           disk_bench_result *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);

    if (!dir_path || !dir_path[0]) {
        snprintf(out->error, sizeof out->error, "No target drive selected.");
        return false;
    }
    snprintf(out->volume_root, sizeof out->volume_root, "%s", dir_path);

    if (test_size_bytes == 0) {
        test_size_bytes = disk_bench_preset_bytes(DISK_BENCH_SIZE_128MB);
    }
    /* Round down to 4 KiB sector alignment, minimum 64 KiB */
    test_size_bytes = (test_size_bytes / DISK_BENCH_ALIGN) * DISK_BENCH_ALIGN;
    if (test_size_bytes < 64ULL * 1024ULL) {
        test_size_bytes = 64ULL * 1024ULL;
    }
    out->test_size_bytes = test_size_bytes;

    /* Check free space before creating temp file */
    wchar_t wdir[MAX_PATH] = { 0 };
    if (!utf8_to_wide_local(dir_path, wdir, MAX_PATH)) {
        snprintf(out->error, sizeof out->error, "Invalid drive path.");
        return false;
    }
    ULARGE_INTEGER avail = { 0 }, total = { 0 }, free_b = { 0 };
    if (GetDiskFreeSpaceExW(wdir, &avail, &total, &free_b)) {
        uint64_t margin = enforce_free_margin ? (64ULL * 1024ULL * 1024ULL) : (4ULL * 1024ULL * 1024ULL);
        if (avail.QuadPart < test_size_bytes + margin) {
            char need_s[32], free_s[32];
            winkit_format_bytes(test_size_bytes + margin, WINKIT_BYTES_DEFAULT, need_s, sizeof need_s);
            winkit_format_bytes(avail.QuadPart, WINKIT_BYTES_DEFAULT, free_s, sizeof free_s);
            snprintf(out->error, sizeof out->error,
                     "Not enough free space on %s (%s free, need at least %s).",
                     dir_path, free_s, need_s);
            return false;
        }
    }

    wchar_t leaf[64];
    swprintf(leaf, sizeof leaf / sizeof leaf[0], L"winkit_bench_tmp_%lu.bin",
             (unsigned long)GetCurrentProcessId());
    wchar_t tmp_path[MAX_PATH + 64] = { 0 };
    if (!join_path_w(dir_path, leaf, tmp_path, sizeof tmp_path / sizeof tmp_path[0])) {
        snprintf(out->error, sizeof out->error, "Could not construct temporary benchmark file path.");
        return false;
    }

    uint8_t *buf = (uint8_t *)_aligned_malloc(DISK_BENCH_SEQ_CHUNK, DISK_BENCH_ALIGN);
    if (!buf) {
        snprintf(out->error, sizeof out->error, "Out of memory allocating aligned benchmark buffer.");
        return false;
    }

    /* Non-compressible pattern so SSD compression cannot skew throughput */
    uint64_t rng = 0x9E3779B97F4A7C15ULL ^ (uint64_t)GetTickCount64();
    for (size_t off = 0; off < DISK_BENCH_SEQ_CHUNK; off += 8) {
        write_u64_le(buf + off, splitmix64_next(&rng));
    }

    double t_all_start = qpc_now_sec();
    HANDLE h = INVALID_HANDLE_VALUE;
    bool unbuffered = true;
    DWORD flags = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_TEMPORARY |
                  FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH;

    h = CreateFileW(tmp_path, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                    CREATE_ALWAYS, flags, NULL);
    if (h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_INVALID_PARAMETER) {
        unbuffered = false;
        flags = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_WRITE_THROUGH;
        h = CreateFileW(tmp_path, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                        CREATE_ALWAYS, flags, NULL);
    }
    if (h == INVALID_HANDLE_VALUE) {
        format_io_error(GetLastError(), out->error, sizeof out->error);
        _aligned_free(buf);
        return false;
    }
    out->unbuffered = unbuffered;

    bool ok = true;
    bool cancelled = false;
    DWORD io_err = 0;

    /* ---- Phase 1: Sequential Write (0.00 -> 0.30) ---- */
    emit_progress(progress_cb, progress_user, "Sequential Write…", 0.0f, 0, test_size_bytes, 0.0, -1.0);
    double t0 = qpc_now_sec();
    uint64_t written = 0;
    while (written < test_size_bytes) {
        if (cancel_flag && *cancel_flag) { cancelled = true; ok = false; break; }
        uint64_t rem = test_size_bytes - written;
        DWORD chunk = rem > DISK_BENCH_SEQ_CHUNK ? DISK_BENCH_SEQ_CHUNK : (DWORD)rem;
        /* Twiddle first word so each megabyte is distinct */
        write_u64_le(buf, written ^ 0x574B42454E434831ULL);
        if (!write_all_handle(h, buf, chunk, &io_err)) {
            ok = false;
            break;
        }
        written += chunk;
        double dt = qpc_now_sec() - t0;
        double bps = dt > 1e-6 ? (double)written / dt : 0.0;
        float prog = 0.30f * (float)((double)written / (double)test_size_bytes);
        emit_progress(progress_cb, progress_user, "Sequential Write…", prog, written, test_size_bytes, bps, -1.0);
    }
    if (ok) {
        FlushFileBuffers(h);
        double dt = qpc_now_sec() - t0;
        out->seq_write_mbps = disk_bench_calc_mbps(written, dt);
    }
    CloseHandle(h);
    h = INVALID_HANDLE_VALUE;

    /* ---- Phase 2: Sequential Read (0.30 -> 0.60) ---- */
    if (ok && !cancelled) {
        DWORD read_flags = unbuffered
            ? (FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN)
            : FILE_FLAG_SEQUENTIAL_SCAN;
        h = CreateFileW(tmp_path, GENERIC_READ, 0, NULL, OPEN_EXISTING, read_flags, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            io_err = GetLastError();
            ok = false;
        } else {
            emit_progress(progress_cb, progress_user, "Sequential Read…", 0.30f, 0, test_size_bytes, 0.0, -1.0);
            t0 = qpc_now_sec();
            uint64_t got = 0;
            while (got < test_size_bytes) {
                if (cancel_flag && *cancel_flag) { cancelled = true; ok = false; break; }
                uint64_t rem = test_size_bytes - got;
                DWORD chunk = rem > DISK_BENCH_SEQ_CHUNK ? DISK_BENCH_SEQ_CHUNK : (DWORD)rem;
                if (!read_all_handle(h, buf, chunk, &io_err)) {
                    ok = false;
                    break;
                }
                got += chunk;
                double dt = qpc_now_sec() - t0;
                double bps = dt > 1e-6 ? (double)got / dt : 0.0;
                float prog = 0.30f + 0.30f * (float)((double)got / (double)test_size_bytes);
                emit_progress(progress_cb, progress_user, "Sequential Read…", prog, got, test_size_bytes, bps, -1.0);
            }
            if (ok) {
                double dt = qpc_now_sec() - t0;
                out->seq_read_mbps = disk_bench_calc_mbps(got, dt);
            }
            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
        }
    }

    /* ---- Phase 3: Random 4K Read (0.60 -> 0.80) ---- */
    if (ok && !cancelled) {
        DWORD rand_r_flags = unbuffered
            ? (FILE_FLAG_NO_BUFFERING | FILE_FLAG_RANDOM_ACCESS)
            : FILE_FLAG_RANDOM_ACCESS;
        h = CreateFileW(tmp_path, GENERIC_READ, 0, NULL, OPEN_EXISTING, rand_r_flags, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            io_err = GetLastError();
            ok = false;
        } else {
            uint64_t page_count = test_size_bytes / DISK_BENCH_RAND_BLOCK;
            if (page_count == 0) page_count = 1;
            uint64_t prng = 0x243F6A8885A308D3ULL;
            emit_progress(progress_cb, progress_user, "Random 4K Read…", 0.60f, 0, DISK_BENCH_RAND_READ_MAX_OPS, 0.0, -1.0);
            t0 = qpc_now_sec();
            uint64_t ops = 0;
            while (ops < DISK_BENCH_RAND_READ_MAX_OPS) {
                if (cancel_flag && *cancel_flag) { cancelled = true; ok = false; break; }
                uint64_t page_idx = splitmix64_next(&prng) % page_count;
                LARGE_INTEGER pos;
                pos.QuadPart = (LONGLONG)(page_idx * DISK_BENCH_RAND_BLOCK);
                if (!SetFilePointerEx(h, pos, NULL, FILE_BEGIN) ||
                    !read_all_handle(h, buf, DISK_BENCH_RAND_BLOCK, &io_err)) {
                    ok = false;
                    break;
                }
                ops++;
                double dt = qpc_now_sec() - t0;
                if ((ops & 31u) == 0) {
                    double bps = dt > 1e-6 ? ((double)ops * DISK_BENCH_RAND_BLOCK) / dt : 0.0;
                    float frac = (float)ops / (float)DISK_BENCH_RAND_READ_MAX_OPS;
                    float time_frac = (float)(dt / 2.5);
                    if (time_frac > frac) frac = time_frac;
                    if (frac > 1.0f) frac = 1.0f;
                    emit_progress(progress_cb, progress_user, "Random 4K Read…",
                                  0.60f + 0.20f * frac, ops, DISK_BENCH_RAND_READ_MAX_OPS, bps, -1.0);
                }
                if (ops >= DISK_BENCH_RAND_READ_MIN_OPS && dt >= 2.5) break;
            }
            if (ok && ops > 0) {
                double dt = qpc_now_sec() - t0;
                out->rand4k_read_iops = disk_bench_calc_iops(ops, dt);
                out->rand4k_read_mbps = disk_bench_calc_mbps(ops * DISK_BENCH_RAND_BLOCK, dt);
            }
            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
        }
    }

    /* ---- Phase 4: Random 4K Write (0.80 -> 1.00) ---- */
    if (ok && !cancelled) {
        DWORD rand_w_flags = unbuffered
            ? (FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_RANDOM_ACCESS)
            : (FILE_FLAG_WRITE_THROUGH | FILE_FLAG_RANDOM_ACCESS);
        h = CreateFileW(tmp_path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, rand_w_flags, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            io_err = GetLastError();
            ok = false;
        } else {
            uint64_t page_count = test_size_bytes / DISK_BENCH_RAND_BLOCK;
            if (page_count == 0) page_count = 1;
            uint64_t prng = 0x13198A2E03707344ULL;
            emit_progress(progress_cb, progress_user, "Random 4K Write…", 0.80f, 0, DISK_BENCH_RAND_WRITE_MAX_OPS, 0.0, -1.0);
            t0 = qpc_now_sec();
            uint64_t ops = 0;
            while (ops < DISK_BENCH_RAND_WRITE_MAX_OPS) {
                if (cancel_flag && *cancel_flag) { cancelled = true; ok = false; break; }
                uint64_t page_idx = splitmix64_next(&prng) % page_count;
                LARGE_INTEGER pos;
                pos.QuadPart = (LONGLONG)(page_idx * DISK_BENCH_RAND_BLOCK);
                write_u64_le(buf, ops ^ 0x574B344B57524954ULL);
                if (!SetFilePointerEx(h, pos, NULL, FILE_BEGIN) ||
                    !write_all_handle(h, buf, DISK_BENCH_RAND_BLOCK, &io_err)) {
                    ok = false;
                    break;
                }
                ops++;
                double dt = qpc_now_sec() - t0;
                if ((ops & 15u) == 0) {
                    double bps = dt > 1e-6 ? ((double)ops * DISK_BENCH_RAND_BLOCK) / dt : 0.0;
                    float frac = (float)ops / (float)DISK_BENCH_RAND_WRITE_MAX_OPS;
                    float time_frac = (float)(dt / 2.5);
                    if (time_frac > frac) frac = time_frac;
                    if (frac > 1.0f) frac = 1.0f;
                    emit_progress(progress_cb, progress_user, "Random 4K Write…",
                                  0.80f + 0.20f * frac, ops, DISK_BENCH_RAND_WRITE_MAX_OPS, bps, -1.0);
                }
                if (ops >= DISK_BENCH_RAND_WRITE_MIN_OPS && dt >= 2.5) break;
            }
            if (ok && ops > 0) {
                FlushFileBuffers(h);
                double dt = qpc_now_sec() - t0;
                out->rand4k_write_iops = disk_bench_calc_iops(ops, dt);
                out->rand4k_write_mbps = disk_bench_calc_mbps(ops * DISK_BENCH_RAND_BLOCK, dt);
            }
            CloseHandle(h);
            h = INVALID_HANDLE_VALUE;
        }
    }

    /* ALWAYS delete temporary benchmark file on completion, error, or cancellation */
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    delete_file_with_retry(tmp_path);
    _aligned_free(buf);

    out->elapsed_seconds = qpc_now_sec() - t_all_start;
    out->cancelled = cancelled;
    out->completed = ok && !cancelled;

    if (cancelled) {
        snprintf(out->summary, sizeof out->summary,
                 "Speed benchmark cancelled on %s (temporary file deleted).", dir_path);
        return false;
    }
    if (!ok) {
        format_io_error(io_err, out->error, sizeof out->error);
        return false;
    }

    snprintf(out->tier_label, sizeof out->tier_label, "%s",
             disk_bench_classify_tier(out->seq_read_mbps, out->rand4k_read_iops));
    snprintf(out->summary, sizeof out->summary,
             "%s — Seq Read %.1f MB/s · Seq Write %.1f MB/s · 4K Read %.0f IOPS · 4K Write %.0f IOPS",
             dir_path, out->seq_read_mbps, out->seq_write_mbps,
             out->rand4k_read_iops, out->rand4k_write_iops);
    emit_progress(progress_cb, progress_user, "Completed", 1.0f, test_size_bytes, test_size_bytes, 0.0, 0.0);
    return true;
}

bool disk_bench_run_volume(const char *volume_root, uint64_t test_size_bytes,
                           const volatile bool *cancel_flag,
                           disk_bench_progress_fn progress_cb, void *progress_user,
                           disk_bench_result *out) {
    return disk_bench_run_in_dir(volume_root, test_size_bytes, true,
                                 cancel_flag, progress_cb, progress_user, out);
}

/* ---------------- Feature 3: Fake USB Capacity Tester ---------------- */

typedef struct {
    uint64_t start_offset;
    uint64_t length_bytes;
} usb_chunk_record;

bool disk_usb_capacity_test_bounded_ex(const char *dir_root, uint64_t max_bytes,
                                       disk_usb_test_mode mode,
                                       bool enforce_free_margin,
                                       const volatile bool *cancel_flag,
                                       disk_bench_progress_fn progress_cb, void *progress_user,
                                       disk_usb_post_write_hook post_write_hook, void *hook_user,
                                       disk_usb_test_result *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    out->mode = mode;
    out->verdict = DISK_USB_VERDICT_ERROR;

    if (!dir_root || !dir_root[0]) {
        snprintf(out->error, sizeof out->error, "No target volume selected.");
        return false;
    }
    snprintf(out->volume_root, sizeof out->volume_root, "%s", dir_root);

    wchar_t wroot[MAX_PATH] = { 0 };
    if (!utf8_to_wide_local(dir_root, wroot, MAX_PATH)) {
        snprintf(out->error, sizeof out->error, "Invalid volume path.");
        return false;
    }

    ULARGE_INTEGER avail = { 0 }, total = { 0 }, free_b = { 0 };
    if (!GetDiskFreeSpaceExW(wroot, &avail, &total, &free_b)) {
        format_io_error(GetLastError(), out->error, sizeof out->error);
        return false;
    }

    uint64_t reserve = 0;
    if (enforce_free_margin) {
        if (is_system_drive_path(dir_root)) {
            reserve = 256ULL * 1024ULL * 1024ULL;
        } else {
            reserve = 16ULL * 1024ULL * 1024ULL;
            if (avail.QuadPart < 128ULL * 1024ULL * 1024ULL) {
                reserve = 2ULL * 1024ULL * 1024ULL;
            }
        }
    }

    uint64_t usable = avail.QuadPart > reserve ? (avail.QuadPart - reserve) : 0;
    if (max_bytes > 0 && max_bytes < usable) {
        usable = max_bytes;
    } else if (max_bytes == 0 && mode == DISK_USB_TEST_QUICK && usable > DISK_USB_QUICK_CAP_BYTES) {
        usable = DISK_USB_QUICK_CAP_BYTES;
    }
    usable = (usable / DISK_USB_PAGE_BYTES) * DISK_USB_PAGE_BYTES;

    if (usable < DISK_USB_PAGE_BYTES) {
        snprintf(out->error, sizeof out->error,
                 "Not enough free space on %s to run a capacity test safely.", dir_root);
        return false;
    }
    out->planned_bytes = usable;

    /* Create isolated temporary test folder (never touches existing user files!) */
    wchar_t dir_leaf[64];
    swprintf(dir_leaf, sizeof dir_leaf / sizeof dir_leaf[0], L".winkit_usbtest_%lu",
             (unsigned long)GetCurrentProcessId());
    wchar_t test_dir_w[MAX_PATH + 64] = { 0 };
    if (!join_path_w(dir_root, dir_leaf, test_dir_w, sizeof test_dir_w / sizeof test_dir_w[0])) {
        snprintf(out->error, sizeof out->error, "Could not construct temporary test folder path.");
        return false;
    }
    remove_test_dir_recursive(test_dir_w);
    if (!CreateDirectoryW(test_dir_w, NULL)) {
        format_io_error(GetLastError(), out->error, sizeof out->error);
        return false;
    }
    SetFileAttributesW(test_dir_w, FILE_ATTRIBUTE_HIDDEN);

    char test_dir_utf8[MAX_PATH * 2] = { 0 };
    wide_to_utf8_local(test_dir_w, test_dir_utf8, sizeof test_dir_utf8);

    uint8_t *buf = (uint8_t *)_aligned_malloc(DISK_USB_IO_SLICE, DISK_BENCH_ALIGN);
    if (!buf) {
        remove_test_dir_recursive(test_dir_w);
        snprintf(out->error, sizeof out->error, "Out of memory allocating aligned verification buffer.");
        return false;
    }

    const uint64_t chunk_target = (mode == DISK_USB_TEST_QUICK)
        ? (uint64_t)DISK_USB_QUICK_CHUNK_BYTES
        : (uint64_t)DISK_USB_FULL_CHUNK_BYTES;

    size_t chunk_cap = (size_t)((usable + chunk_target - 1) / chunk_target) + 1;
    if (chunk_cap > 131072) chunk_cap = 131072;
    usb_chunk_record *chunks = calloc(chunk_cap, sizeof *chunks);
    if (!chunks) {
        _aligned_free(buf);
        remove_test_dir_recursive(test_dir_w);
        snprintf(out->error, sizeof out->error, "Out of memory allocating chunk manifest.");
        return false;
    }

    uint64_t nonce_lo = 0, nonce_hi = 0;
    generate_session_nonce(&nonce_lo, &nonce_hi);

    double t_all_start = qpc_now_sec();
    bool cancelled = false;
    bool hw_write_error = false;
    DWORD last_io_err = 0;
    size_t chunk_count = 0;
    uint64_t total_written = 0;
    bool unbuffered_ok = true;

    /* ---- Phase 1: Write uniquely tagged chunks & flush to hardware (0.00 -> 0.50) ---- */
    double t_write_start = qpc_now_sec();
    emit_progress(progress_cb, progress_user, "Phase 1/2: Writing tagged test blocks…",
                  0.0f, 0, usable, 0.0, -1.0);

    while (total_written < usable && chunk_count < chunk_cap) {
        if (cancel_flag && *cancel_flag) { cancelled = true; break; }

        uint64_t rem = usable - total_written;
        uint64_t this_len = rem > chunk_target ? chunk_target : rem;
        this_len = (this_len / DISK_USB_PAGE_BYTES) * DISK_USB_PAGE_BYTES;
        if (this_len == 0) break;

        wchar_t cpath[MAX_PATH + 96];
        swprintf(cpath, sizeof cpath / sizeof cpath[0], L"%ls\\chunk_%05zu.bin", test_dir_w, chunk_count);

        DWORD wflags = unbuffered_ok
            ? (FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH)
            : (FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_WRITE_THROUGH);
        HANDLE h = CreateFileW(cpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, wflags, NULL);
        if (h == INVALID_HANDLE_VALUE && unbuffered_ok && GetLastError() == ERROR_INVALID_PARAMETER) {
            unbuffered_ok = false;
            h = CreateFileW(cpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_WRITE_THROUGH, NULL);
        }
        if (h == INVALID_HANDLE_VALUE) {
            last_io_err = GetLastError();
            if (last_io_err == ERROR_DISK_FULL || last_io_err == ERROR_HANDLE_DISK_FULL) {
                break;
            }
            hw_write_error = true;
            break;
        }

        uint64_t chunk_start_off = total_written;
        uint64_t chunk_done = 0;
        bool disk_full = false;
        while (chunk_done < this_len) {
            if (cancel_flag && *cancel_flag) { cancelled = true; break; }
            uint64_t slice = this_len - chunk_done;
            if (slice > DISK_USB_IO_SLICE) slice = DISK_USB_IO_SLICE;
            slice = (slice / DISK_USB_PAGE_BYTES) * DISK_USB_PAGE_BYTES;

            disk_usb_fill_tagged_block(buf, (size_t)slice, nonce_lo, nonce_hi,
                                       chunk_start_off + chunk_done);

            DWORD werr = 0;
            if (!write_all_handle(h, buf, (DWORD)slice, &werr)) {
                last_io_err = werr;
                if (werr == ERROR_DISK_FULL || werr == ERROR_HANDLE_DISK_FULL) {
                    disk_full = true;
                } else {
                    hw_write_error = true;
                }
                break;
            }
            chunk_done += slice;
            total_written += slice;

            double dt = qpc_now_sec() - t_write_start;
            double bps = dt > 1e-6 ? (double)total_written / dt : 0.0;
            double rem_b = (double)(usable - total_written) + (double)usable; /* remaining write + full read */
            double eta = bps > 1.0 ? rem_b / bps : -1.0;
            float prog = 0.50f * (float)((double)total_written / (double)usable);
            emit_progress(progress_cb, progress_user, "Phase 1/2: Writing tagged test blocks…",
                          prog, total_written, usable, bps, eta);
        }

        FlushFileBuffers(h);
        CloseHandle(h);

        if (chunk_done > 0) {
            chunks[chunk_count].start_offset = chunk_start_off;
            chunks[chunk_count].length_bytes = chunk_done;
            chunk_count++;
        }
        if (cancelled || disk_full || hw_write_error) break;
    }

    double write_sec = qpc_now_sec() - t_write_start;
    out->written_bytes = total_written;
    out->avg_write_mbps = disk_bench_calc_mbps(total_written, write_sec);

    /* Optional unit-test hook to simulate counterfeit wrap-around or black-hole corruption */
    if (!cancelled && total_written > 0 && post_write_hook) {
        post_write_hook(test_dir_utf8, hook_user);
    }

    /* ---- Phase 2: Uncached Readback & Integrity Verification (0.50 -> 1.00) ---- */
    uint64_t total_read = 0;
    double t_read_start = qpc_now_sec();
    if (!cancelled && total_written > 0) {
        emit_progress(progress_cb, progress_user, "Phase 2/2: Verifying written data integrity…",
                      0.50f, 0, total_written, 0.0, -1.0);

        for (size_t ci = 0; ci < chunk_count; ++ci) {
            if (cancel_flag && *cancel_flag) { cancelled = true; break; }

            wchar_t cpath[MAX_PATH + 96];
            swprintf(cpath, sizeof cpath / sizeof cpath[0], L"%ls\\chunk_%05zu.bin", test_dir_w, ci);

            DWORD rflags = unbuffered_ok
                ? (FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN)
                : FILE_FLAG_SEQUENTIAL_SCAN;
            HANDLE h = CreateFileW(cpath, GENERIC_READ, 0, NULL, OPEN_EXISTING, rflags, NULL);
            if (h == INVALID_HANDLE_VALUE && unbuffered_ok && GetLastError() == ERROR_INVALID_PARAMETER) {
                unbuffered_ok = false;
                h = CreateFileW(cpath, GENERIC_READ, 0, NULL, OPEN_EXISTING,
                                FILE_FLAG_SEQUENTIAL_SCAN, NULL);
            }
            if (h == INVALID_HANDLE_VALUE) {
                last_io_err = GetLastError();
                out->corrupted_bytes += chunks[ci].length_bytes;
                if (!out->has_first_bad_offset) {
                    out->has_first_bad_offset = true;
                    out->first_bad_offset = chunks[ci].start_offset;
                }
                total_read += chunks[ci].length_bytes;
                continue;
            }

            uint64_t cdone = 0;
            while (cdone < chunks[ci].length_bytes) {
                if (cancel_flag && *cancel_flag) { cancelled = true; break; }
                uint64_t slice = chunks[ci].length_bytes - cdone;
                if (slice > DISK_USB_IO_SLICE) slice = DISK_USB_IO_SLICE;
                slice = (slice / DISK_USB_PAGE_BYTES) * DISK_USB_PAGE_BYTES;

                DWORD rerr = 0;
                if (!read_all_handle(h, buf, (DWORD)slice, &rerr)) {
                    last_io_err = rerr;
                    uint64_t bad_rem = chunks[ci].length_bytes - cdone;
                    out->corrupted_bytes += bad_rem;
                    if (!out->has_first_bad_offset) {
                        out->has_first_bad_offset = true;
                        out->first_bad_offset = chunks[ci].start_offset + cdone;
                    }
                    total_read += bad_rem;
                    break;
                }

                /* Verify every 4 KiB page inside this slice */
                size_t pages = (size_t)(slice / DISK_USB_PAGE_BYTES);
                for (size_t pi = 0; pi < pages; ++pi) {
                    uint64_t page_off = chunks[ci].start_offset + cdone + (uint64_t)pi * DISK_USB_PAGE_BYTES;
                    uint64_t found_off = 0;
                    disk_usb_block_status bst = verify_single_usb_page(
                        buf + pi * DISK_USB_PAGE_BYTES,
                        nonce_lo, nonce_hi, page_off, &found_off);
                    if (bst == DISK_USB_BLOCK_OK) {
                        out->verified_bytes += DISK_USB_PAGE_BYTES;
                    } else if (bst == DISK_USB_BLOCK_WRAPPED) {
                        out->wrapped_bytes += DISK_USB_PAGE_BYTES;
                        if (!out->has_first_bad_offset) {
                            out->has_first_bad_offset = true;
                            out->first_bad_offset = page_off;
                        }
                        if (!out->has_wrap_target_offset) {
                            out->has_wrap_target_offset = true;
                            out->wrap_target_offset = found_off;
                        }
                    } else {
                        out->corrupted_bytes += DISK_USB_PAGE_BYTES;
                        if (!out->has_first_bad_offset) {
                            out->has_first_bad_offset = true;
                            out->first_bad_offset = page_off;
                        }
                    }
                }

                cdone += slice;
                total_read += slice;

                double dt = qpc_now_sec() - t_read_start;
                double bps = dt > 1e-6 ? (double)total_read / dt : 0.0;
                double eta = bps > 1.0 ? (double)(total_written - total_read) / bps : -1.0;
                float prog = 0.50f + 0.50f * (float)((double)total_read / (double)total_written);
                emit_progress(progress_cb, progress_user, "Phase 2/2: Verifying written data integrity…",
                              prog, total_read, total_written, bps, eta);
            }
            CloseHandle(h);
        }
    }

    double read_sec = qpc_now_sec() - t_read_start;
    out->avg_read_mbps = disk_bench_calc_mbps(total_read, read_sec);

    /* ---- Phase 3: UNCONDITIONAL Cleanup ---- */
    emit_progress(progress_cb, progress_user, "Cleaning up temporary test files…",
                  0.99f, total_read, total_written, 0.0, 0.0);
    remove_test_dir_recursive(test_dir_w);
    free(chunks);
    _aligned_free(buf);

    out->elapsed_seconds = qpc_now_sec() - t_all_start;

    if (cancelled) {
        out->verdict = DISK_USB_VERDICT_CANCELLED;
        snprintf(out->summary, sizeof out->summary,
                 "Capacity test cancelled on %s. Temporary test folder was cleanly removed.", dir_root);
        return false;
    }

    if (total_written == 0 && !hw_write_error) {
        out->verdict = DISK_USB_VERDICT_ERROR;
        format_io_error(last_io_err, out->error, sizeof out->error);
        snprintf(out->summary, sizeof out->summary, "Could not write test data to %s.", dir_root);
        return false;
    }

    uint64_t total_bad = out->corrupted_bytes + out->wrapped_bytes;
    char ver_s[32], bad_s[32], wrap_s[32];
    winkit_format_bytes(out->verified_bytes, WINKIT_BYTES_DEFAULT, ver_s, sizeof ver_s);
    winkit_format_bytes(total_bad, WINKIT_BYTES_DEFAULT, bad_s, sizeof bad_s);
    winkit_format_bytes(out->wrapped_bytes, WINKIT_BYTES_DEFAULT, wrap_s, sizeof wrap_s);

    if (total_bad > 0 || hw_write_error || out->verified_bytes < total_written) {
        out->verdict = DISK_USB_VERDICT_FAKE_OR_FAULTY;
        if (out->wrapped_bytes > 0) {
            snprintf(out->summary, sizeof out->summary,
                     "Counterfeit / Wrapped Storage Detected on %s! Verified %s, %s corrupted/wrapped (%s address wrap-around).",
                     dir_root, ver_s, bad_s, wrap_s);
        } else if (hw_write_error && total_bad == 0) {
            format_io_error(last_io_err, out->error, sizeof out->error);
            snprintf(out->summary, sizeof out->summary,
                     "Faulty Storage Detected on %s! Hardware I/O error during write after %s verified.",
                     dir_root, ver_s);
        } else {
            snprintf(out->summary, sizeof out->summary,
                     "Counterfeit / Faulty Storage Detected on %s! Verified %s, but %s returned corrupted or black-holed data.",
                     dir_root, ver_s, bad_s);
        }
        emit_progress(progress_cb, progress_user, "Completed (Issues Detected)", 1.0f, total_read, total_written, 0.0, 0.0);
        return true; /* Test completed and produced a definitive verdict */
    }

    out->verdict = DISK_USB_VERDICT_GENUINE;
    snprintf(out->summary, sizeof out->summary,
             "Genuine Capacity Verified on %s — %s written and verified with 0 errors (Write %.1f MB/s · Read %.1f MB/s).",
             dir_root, ver_s, out->avg_write_mbps, out->avg_read_mbps);
    emit_progress(progress_cb, progress_user, "Completed (Genuine)", 1.0f, total_read, total_written, 0.0, 0.0);
    return true;
}

bool disk_usb_capacity_test_bounded(const char *dir_root, uint64_t max_bytes,
                                    disk_usb_test_mode mode,
                                    const volatile bool *cancel_flag,
                                    disk_bench_progress_fn progress_cb, void *progress_user,
                                    disk_usb_test_result *out) {
    return disk_usb_capacity_test_bounded_ex(dir_root, max_bytes, mode, false,
                                             cancel_flag, progress_cb, progress_user,
                                             NULL, NULL, out);
}

bool disk_usb_capacity_test_volume(const char *volume_root, disk_usb_test_mode mode,
                                   const volatile bool *cancel_flag,
                                   disk_bench_progress_fn progress_cb, void *progress_user,
                                   disk_usb_test_result *out) {
    return disk_usb_capacity_test_bounded_ex(volume_root, 0, mode, true,
                                             cancel_flag, progress_cb, progress_user,
                                             NULL, NULL, out);
}
