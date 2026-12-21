#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <winevt.h>
#include <shellapi.h>

#include "diag_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    DIAG_NOTICE_CAP = 16,
    DIAG_MAX_MINIDUMP_FILES = 64,
    DIAG_MAX_BUGCHECK_EVENTS = 30,
    DIAG_MAX_SYSTEM_EVENTS = 150,
    DIAG_MAX_APP_EVENTS = 100,
    DIAG_EVT_BATCH = 32,
};

struct diag_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;
    char minidump_dir[512];

    HANDLE ev_work;
    HANDLE th_worker;

    bool scan_crashes_req;
    bool scan_events_req;

    bool crashes_busy;
    bool crashes_loaded;
    uint64_t crashes_gen;
    char crashes_error[256];
    bool memory_dmp_exists;
    uint64_t memory_dmp_size;
    uint32_t last_crashes_ms;

    bool events_busy;
    bool events_loaded;
    uint64_t events_gen;
    char events_error[256];
    uint32_t last_events_ms;

    diag_crash_list crashes;
    diag_event_list events;

    diag_notice notices[DIAG_NOTICE_CAP];
    size_t notice_head;
    size_t notice_count;
};

/* ---------------- UTF-8 / Wide Helpers ---------------- */

static wchar_t *utf8_to_wide_alloc(const char *s) {
    if (!s) return NULL;
    int need = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (need <= 0) return NULL;
    wchar_t *w = malloc((size_t)need * sizeof(wchar_t));
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, need) <= 0) {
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
}

static void get_windows_dir_w(wchar_t *out, size_t cap) {
    UINT n = GetWindowsDirectoryW(out, (UINT)cap);
    if (n == 0 || n >= cap) {
        _snwprintf(out, cap, L"C:\\Windows");
        out[cap - 1] = L'\0';
    }
    size_t len = wcslen(out);
    while (len > 3 && (out[len - 1] == L'\\' || out[len - 1] == L'/')) {
        out[--len] = L'\0';
    }
}

static void push_notice_locked(diag_service *svc, diag_notice_level level, const char *msg) {
    if (!svc || !msg || !msg[0]) return;
    size_t slot = (svc->notice_head + svc->notice_count) % DIAG_NOTICE_CAP;
    if (svc->notice_count == DIAG_NOTICE_CAP) {
        svc->notice_head = (svc->notice_head + 1) % DIAG_NOTICE_CAP;
    } else {
        svc->notice_count++;
    }
    svc->notices[slot].level = level;
    snprintf(svc->notices[slot].message, sizeof svc->notices[slot].message, "%s", msg);
}

static bool is_shutting_down(diag_service *svc) {
    EnterCriticalSection(&svc->mu);
    bool s = svc->shutdown;
    LeaveCriticalSection(&svc->mu);
    return s;
}

/* ---------------- Sorting Helpers ---------------- */

static int cmp_crash_newest(const void *pa, const void *pb) {
    const diag_crash_item *a = (const diag_crash_item *)pa;
    const diag_crash_item *b = (const diag_crash_item *)pb;
    if (a->timestamp > b->timestamp) return -1;
    if (a->timestamp < b->timestamp) return 1;
    return winkit_str_cmp_ci(a->dump_filename, b->dump_filename);
}

static int cmp_event_newest(const void *pa, const void *pb) {
    const diag_event_item *a = (const diag_event_item *)pa;
    const diag_event_item *b = (const diag_event_item *)pb;
    if (a->timestamp > b->timestamp) return -1;
    if (a->timestamp < b->timestamp) return 1;
    if (a->record_id > b->record_id) return -1;
    if (a->record_id < b->record_id) return 1;
    return 0;
}

/* ---------------- Windows Event Log (wevtapi) Query ---------------- */

typedef struct {
    wchar_t *wbuf;
    size_t wcap_bytes;
    char *ubuf;
    size_t ucap;
} evt_render_scratch;

static void scratch_init(evt_render_scratch *sc) {
    sc->wcap_bytes = 16384;
    sc->wbuf = malloc(sc->wcap_bytes);
    sc->ucap = 16384;
    sc->ubuf = malloc(sc->ucap);
}

static void scratch_free(evt_render_scratch *sc) {
    free(sc->wbuf);
    free(sc->ubuf);
    sc->wbuf = NULL;
    sc->ubuf = NULL;
    sc->wcap_bytes = 0;
    sc->ucap = 0;
}

static bool render_event_to_utf8(EVT_HANDLE hEvent, evt_render_scratch *sc) {
    if (!hEvent || !sc || !sc->wbuf || !sc->ubuf) return false;
    DWORD used = 0;
    DWORD prop_count = 0;
    if (!EvtRender(NULL, hEvent, EvtRenderEventXml, (DWORD)sc->wcap_bytes, sc->wbuf, &used, &prop_count)) {
        DWORD err = GetLastError();
        if (err != ERROR_INSUFFICIENT_BUFFER || used > 256u * 1024u) {
            return false;
        }
        wchar_t *grown = realloc(sc->wbuf, (size_t)used + 4u);
        if (!grown) return false;
        sc->wbuf = grown;
        sc->wcap_bytes = (size_t)used + 4u;
        if (!EvtRender(NULL, hEvent, EvtRenderEventXml, (DWORD)sc->wcap_bytes, sc->wbuf, &used, &prop_count)) {
            return false;
        }
    }

    int utf8_need = WideCharToMultiByte(CP_UTF8, 0, sc->wbuf, -1, NULL, 0, NULL, NULL);
    if (utf8_need <= 0) return false;
    if ((size_t)utf8_need > sc->ucap) {
        char *grown = realloc(sc->ubuf, (size_t)utf8_need + 64u);
        if (!grown) return false;
        sc->ubuf = grown;
        sc->ucap = (size_t)utf8_need + 64u;
    }
    int written = WideCharToMultiByte(CP_UTF8, 0, sc->wbuf, -1, sc->ubuf, (int)sc->ucap, NULL, NULL);
    return written > 0;
}

static bool query_channel_events(diag_service *svc,
                                 const wchar_t *channel_w,
                                 const wchar_t *xpath_w,
                                 size_t max_count,
                                 evt_render_scratch *sc,
                                 diag_event_list *out_list,
                                 DWORD *err_out) {
    if (err_out) *err_out = ERROR_SUCCESS;
    EVT_HANDLE hQuery = EvtQuery(NULL, channel_w, xpath_w,
                                 EvtQueryChannelPath | EvtQueryReverseDirection);
    if (!hQuery) {
        if (err_out) *err_out = GetLastError();
        return false;
    }

    size_t collected = 0;
    EVT_HANDLE batch[DIAG_EVT_BATCH];
    for (;;) {
        if (collected >= max_count || is_shutting_down(svc)) break;

        DWORD want = (DWORD)(max_count - collected);
        if (want > DIAG_EVT_BATCH) want = DIAG_EVT_BATCH;

        DWORD returned = 0;
        if (!EvtNext(hQuery, want, batch, 2000, 0, &returned)) {
            DWORD err = GetLastError();
            if (err != ERROR_NO_MORE_ITEMS && err_out) {
                *err_out = err;
            }
            break;
        }
        if (returned == 0) break;

        for (DWORD i = 0; i < returned; ++i) {
            if (collected < max_count && render_event_to_utf8(batch[i], sc)) {
                diag_event_item item;
                if (diag_parse_event_xml(sc->ubuf, &item)) {
                    if (item.timestamp > 0) {
                        diag_format_timestamp_local(item.timestamp, item.time_display, sizeof item.time_display);
                    }
                    if (diag_event_list_push(out_list, &item)) {
                        collected++;
                    }
                }
            }
            EvtClose(batch[i]);
        }
    }

    EvtClose(hQuery);
    return true;
}

/* ---------------- Minidump & BugCheck 1001 Scan ---------------- */

static uint64_t filetime_to_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

static bool read_dump_file(const wchar_t *wpath, const char *utf8_path, const char *filename,
                           diag_crash_source source, uint64_t file_size, FILETIME mtime,
                           uint8_t *read_buf, size_t max_read, diag_crash_item *out) {
    memset(out, 0, sizeof *out);
    snprintf(out->id, sizeof out->id, "%s", utf8_path);
    out->source = source;
    out->dump_exists = true;
    out->dump_size_bytes = file_size;
    snprintf(out->dump_path, sizeof out->dump_path, "%s", utf8_path);
    snprintf(out->dump_filename, sizeof out->dump_filename, "%s", filename);
    snprintf(out->arch, sizeof out->arch, "—");

    int64_t file_ts = diag_filetime_to_unix(filetime_to_u64(mtime));
    out->timestamp = file_ts;
    if (file_ts > 0) {
        diag_format_timestamp_local(file_ts, out->time_display, sizeof out->time_display);
    }

    HANDLE h = CreateFileW(wpath, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED) {
            out->access_denied = true;
            snprintf(out->raw_note, sizeof out->raw_note,
                     "Access denied opening dump file (Win32 error 5). Run as Administrator to parse binary header.");
        } else {
            snprintf(out->raw_note, sizeof out->raw_note,
                     "Could not open dump file (Win32 error %lu).", (unsigned long)err);
        }
        diag_crash_populate_bugcheck_meta(out);
        return true;
    }

    size_t to_read = (file_size > 0 && file_size < max_read) ? (size_t)file_size : max_read;
    size_t got_total = 0;
    while (got_total < to_read) {
        DWORD chunk = (DWORD)((to_read - got_total > 65536u) ? 65536u : (to_read - got_total));
        DWORD got = 0;
        if (!ReadFile(h, read_buf + got_total, chunk, &got, NULL) || got == 0) {
            break;
        }
        got_total += got;
    }
    CloseHandle(h);

    if (got_total >= 8 && diag_parse_dump_buffer(read_buf, got_total, out)) {
        /* Prefer header timestamp when valid; otherwise keep file's mtime */
        if (out->timestamp <= 0 && file_ts > 0) {
            out->timestamp = file_ts;
        }
        if (out->timestamp > 0) {
            diag_format_timestamp_local(out->timestamp, out->time_display, sizeof out->time_display);
        }
    } else {
        snprintf(out->raw_note, sizeof out->raw_note,
                 "Unrecognized or incomplete dump header (%zu bytes read).", got_total);
        diag_crash_populate_bugcheck_meta(out);
    }

    return true;
}

static bool crashes_correspond(const diag_crash_item *existing, const diag_crash_item *ev_crash) {
    if (existing->dump_path[0] && ev_crash->dump_path[0] &&
        winkit_str_eq_ci(existing->dump_path, ev_crash->dump_path)) {
        return true;
    }
    if (existing->dump_filename[0] && ev_crash->dump_filename[0] &&
        winkit_str_eq_ci(existing->dump_filename, ev_crash->dump_filename)) {
        return true;
    }
    if (existing->timestamp > 0 && ev_crash->timestamp > 0) {
        int64_t diff = existing->timestamp - ev_crash->timestamp;
        if (diff < 0) diff = -diff;
        if (diff <= 180) {
            if (existing->bugcheck_code != 0 && existing->bugcheck_code == ev_crash->bugcheck_code) {
                return true;
            }
            if (existing->access_denied && !existing->header_parsed) {
                return true;
            }
        }
    }
    return false;
}

static void scan_crashes_impl(diag_service *svc) {
    ULONGLONG t0 = GetTickCount64();

    diag_crash_list result;
    diag_crash_list_init(&result);
    bool mem_exists = false;
    uint64_t mem_size = 0;
    char err_msg[256] = { 0 };

    wchar_t win_dir[MAX_PATH] = { 0 };
    get_windows_dir_w(win_dir, MAX_PATH);

    uint8_t *read_buf = malloc(DIAG_MAX_DUMP_SCAN_BYTES);
    if (!read_buf) {
        snprintf(err_msg, sizeof err_msg, "Out of memory allocating dump read buffer.");
    } else {
        /* 1. Scan <WinDir>\Minidump\*.dmp */
        wchar_t pattern[MAX_PATH + 64];
        _snwprintf(pattern, sizeof pattern / sizeof pattern[0], L"%ls\\Minidump\\*.dmp", win_dir);
        pattern[(sizeof pattern / sizeof pattern[0]) - 1] = L'\0';

        WIN32_FIND_DATAW fd;
        HANDLE hFind = FindFirstFileW(pattern, &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            size_t found = 0;
            do {
                if (is_shutting_down(svc)) break;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

                wchar_t full_w[MAX_PATH + 128];
                _snwprintf(full_w, sizeof full_w / sizeof full_w[0],
                           L"%ls\\Minidump\\%ls", win_dir, fd.cFileName);
                full_w[(sizeof full_w / sizeof full_w[0]) - 1] = L'\0';

                char full_utf8[512] = { 0 };
                char name_utf8[128] = { 0 };
                wide_to_utf8(full_w, full_utf8, sizeof full_utf8);
                wide_to_utf8(fd.cFileName, name_utf8, sizeof name_utf8);

                uint64_t fsize = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
                diag_crash_item item;
                if (read_dump_file(full_w, full_utf8, name_utf8, DIAG_CRASH_MINIDUMP,
                                   fsize, fd.ftLastWriteTime, read_buf,
                                   DIAG_MAX_DUMP_SCAN_BYTES, &item)) {
                    diag_crash_list_push(&result, &item);
                    found++;
                }
            } while (found < DIAG_MAX_MINIDUMP_FILES && FindNextFileW(hFind, &fd));
            FindClose(hFind);
        }

        /* 2. Check <WinDir>\MEMORY.DMP */
        wchar_t mem_w[MAX_PATH + 32];
        _snwprintf(mem_w, sizeof mem_w / sizeof mem_w[0], L"%ls\\MEMORY.DMP", win_dir);
        mem_w[(sizeof mem_w / sizeof mem_w[0]) - 1] = L'\0';

        WIN32_FILE_ATTRIBUTE_DATA fad;
        if (!is_shutting_down(svc) &&
            GetFileAttributesExW(mem_w, GetFileExInfoStandard, &fad) &&
            !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            mem_exists = true;
            mem_size = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
            char mem_utf8[512] = { 0 };
            wide_to_utf8(mem_w, mem_utf8, sizeof mem_utf8);

            diag_crash_item mem_item;
            if (read_dump_file(mem_w, mem_utf8, "MEMORY.DMP", DIAG_CRASH_MEMORY_DMP,
                               mem_size, fad.ftLastWriteTime, read_buf,
                               DIAG_MAX_MEMORY_DMP_SCAN_BYTES, &mem_item)) {
                diag_crash_list_push(&result, &mem_item);
            }
        }

        free(read_buf);
    }

    /* 3. Query System Event Log for BugCheck 1001 records (even if minidumps were cleaned) */
    if (!is_shutting_down(svc)) {
        evt_render_scratch sc;
        scratch_init(&sc);
        diag_event_list bc_events;
        diag_event_list_init(&bc_events);

        static const wchar_t k_bugcheck_xpath[] =
            L"*[System[(EventID=1001) and "
            L"(Provider[@Name='Microsoft-Windows-WER-SystemErrorReporting' or @Name='BugCheck'])]]";
        DWORD qerr = ERROR_SUCCESS;
        query_channel_events(svc, L"System", k_bugcheck_xpath,
                             DIAG_MAX_BUGCHECK_EVENTS, &sc, &bc_events, &qerr);

        for (size_t i = 0; i < bc_events.count; ++i) {
            diag_crash_item ev_crash;
            if (!diag_event_to_bugcheck_crash(&bc_events.items[i], &ev_crash)) continue;

            /* Merge with existing dump file record if they correspond to the same BSOD */
            bool merged = false;
            for (size_t j = 0; j < result.count; ++j) {
                diag_crash_item *ex = &result.items[j];
                if (crashes_correspond(ex, &ev_crash)) {
                    if (ex->access_denied && !ex->header_parsed && ev_crash.bugcheck_code != 0) {
                        ex->bugcheck_code = ev_crash.bugcheck_code;
                        ex->param1 = ev_crash.param1;
                        ex->param2 = ev_crash.param2;
                        ex->param3 = ev_crash.param3;
                        ex->param4 = ev_crash.param4;
                        diag_crash_populate_bugcheck_meta(ex);
                    }
                    if (!ex->report_id[0] && ev_crash.report_id[0]) {
                        snprintf(ex->report_id, sizeof ex->report_id, "%s", ev_crash.report_id);
                    }
                    if (!ex->raw_note[0] && ev_crash.raw_note[0]) {
                        snprintf(ex->raw_note, sizeof ex->raw_note, "%s", ev_crash.raw_note);
                    }
                    merged = true;
                    break;
                }
            }

            if (!merged) {
                if (ev_crash.dump_path[0]) {
                    wchar_t *wdmp = utf8_to_wide_alloc(ev_crash.dump_path);
                    if (wdmp) {
                        DWORD attrs = GetFileAttributesW(wdmp);
                        ev_crash.dump_exists = (attrs != INVALID_FILE_ATTRIBUTES &&
                                                !(attrs & FILE_ATTRIBUTE_DIRECTORY));
                        free(wdmp);
                    }
                }
                diag_crash_list_push(&result, &ev_crash);
            }
        }

        diag_event_list_free(&bc_events);
        scratch_free(&sc);
    }

    if (result.count > 1) {
        qsort(result.items, result.count, sizeof(diag_crash_item), cmp_crash_newest);
    }

    uint32_t elapsed = (uint32_t)(GetTickCount64() - t0);
    app_log_info("Diagnostics: scanned %zu crash record(s) (MEMORY.DMP=%d) in %u ms",
                 result.count, mem_exists ? 1 : 0, (unsigned)elapsed);

    EnterCriticalSection(&svc->mu);
    diag_crash_list_free(&svc->crashes);
    svc->crashes = result;
    svc->memory_dmp_exists = mem_exists;
    svc->memory_dmp_size = mem_size;
    svc->crashes_loaded = true;
    svc->crashes_busy = false;
    svc->crashes_gen++;
    svc->last_crashes_ms = elapsed;
    snprintf(svc->crashes_error, sizeof svc->crashes_error, "%s", err_msg);
    LeaveCriticalSection(&svc->mu);
}

static void scan_events_impl(diag_service *svc) {
    ULONGLONG t0 = GetTickCount64();

    diag_event_list result;
    diag_event_list_init(&result);
    char err_msg[256] = { 0 };

    evt_render_scratch sc;
    scratch_init(&sc);

    static const wchar_t k_crit_err_warn_xpath[] =
        L"*[System[(Level=1 or Level=2 or Level=3)]]";

    DWORD sys_err = ERROR_SUCCESS;
    DWORD app_err = ERROR_SUCCESS;
    bool sys_ok = query_channel_events(svc, L"System", k_crit_err_warn_xpath,
                                       DIAG_MAX_SYSTEM_EVENTS, &sc, &result, &sys_err);
    bool app_ok = false;
    if (!is_shutting_down(svc)) {
        app_ok = query_channel_events(svc, L"Application", k_crit_err_warn_xpath,
                                      DIAG_MAX_APP_EVENTS, &sc, &result, &app_err);
    }

    scratch_free(&sc);

    if (!sys_ok && !app_ok) {
        snprintf(err_msg, sizeof err_msg,
                 "Could not query Windows Event Log (System error %lu, Application error %lu).",
                 (unsigned long)sys_err, (unsigned long)app_err);
    }

    if (result.count > 1) {
        qsort(result.items, result.count, sizeof(diag_event_item), cmp_event_newest);
    }

    uint32_t elapsed = (uint32_t)(GetTickCount64() - t0);
    app_log_info("Diagnostics: queried %zu Critical/Error/Warning event(s) in %u ms",
                 result.count, (unsigned)elapsed);

    EnterCriticalSection(&svc->mu);
    diag_event_list_free(&svc->events);
    svc->events = result;
    svc->events_loaded = true;
    svc->events_busy = false;
    svc->events_gen++;
    svc->last_events_ms = elapsed;
    snprintf(svc->events_error, sizeof svc->events_error, "%s", err_msg);
    if (err_msg[0]) {
        push_notice_locked(svc, DIAG_NOTICE_ERROR, err_msg);
    }
    LeaveCriticalSection(&svc->mu);
}

/* ---------------- Background Worker Thread ---------------- */

static DWORD WINAPI worker_thread_proc(LPVOID param) {
    diag_service *svc = (diag_service *)param;
    for (;;) {
        WaitForSingleObject(svc->ev_work, INFINITE);

        bool do_crashes = false;
        bool do_events = false;

        EnterCriticalSection(&svc->mu);
        if (svc->shutdown) {
            LeaveCriticalSection(&svc->mu);
            break;
        }
        if (svc->scan_crashes_req) {
            svc->scan_crashes_req = false;
            svc->crashes_busy = true;
            do_crashes = true;
        }
        if (svc->scan_events_req) {
            svc->scan_events_req = false;
            svc->events_busy = true;
            do_events = true;
        }
        LeaveCriticalSection(&svc->mu);

        if (do_crashes && !is_shutting_down(svc)) {
            scan_crashes_impl(svc);
        }
        if (do_events && !is_shutting_down(svc)) {
            scan_events_impl(svc);
        }
    }
    return 0;
}

/* ---------------- Public Service API ---------------- */

diag_service *diag_service_create(const char *settings_dir) {
    (void)settings_dir;
    diag_service *svc = calloc(1, sizeof *svc);
    if (!svc) return NULL;

    InitializeCriticalSection(&svc->mu);
    svc->is_admin = app_is_process_elevated();

    wchar_t win_dir[MAX_PATH] = { 0 };
    get_windows_dir_w(win_dir, MAX_PATH);
    wchar_t md_w[MAX_PATH + 32];
    _snwprintf(md_w, sizeof md_w / sizeof md_w[0], L"%ls\\Minidump", win_dir);
    md_w[(sizeof md_w / sizeof md_w[0]) - 1] = L'\0';
    wide_to_utf8(md_w, svc->minidump_dir, sizeof svc->minidump_dir);

    diag_crash_list_init(&svc->crashes);
    diag_event_list_init(&svc->events);

    svc->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!svc->ev_work) {
        DeleteCriticalSection(&svc->mu);
        free(svc);
        return NULL;
    }

    svc->th_worker = CreateThread(NULL, 0, worker_thread_proc, svc, 0, NULL);
    if (!svc->th_worker) {
        CloseHandle(svc->ev_work);
        DeleteCriticalSection(&svc->mu);
        free(svc);
        return NULL;
    }

    return svc;
}

void diag_service_destroy(diag_service *svc) {
    if (!svc) return;

    EnterCriticalSection(&svc->mu);
    svc->shutdown = true;
    LeaveCriticalSection(&svc->mu);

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

    diag_crash_list_free(&svc->crashes);
    diag_event_list_free(&svc->events);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void diag_service_get_status(diag_service *svc, diag_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!svc) return;

    EnterCriticalSection(&svc->mu);
    out->is_admin = svc->is_admin;
    out->crashes_busy = svc->crashes_busy || svc->scan_crashes_req;
    out->crashes_loaded = svc->crashes_loaded;
    out->crashes_gen = svc->crashes_gen;
    snprintf(out->crashes_error, sizeof out->crashes_error, "%s", svc->crashes_error);
    out->memory_dmp_exists = svc->memory_dmp_exists;
    out->memory_dmp_size = svc->memory_dmp_size;
    snprintf(out->minidump_dir, sizeof out->minidump_dir, "%s", svc->minidump_dir);

    out->events_busy = svc->events_busy || svc->scan_events_req;
    out->events_loaded = svc->events_loaded;
    out->events_gen = svc->events_gen;
    snprintf(out->events_error, sizeof out->events_error, "%s", svc->events_error);
    out->last_crashes_ms = svc->last_crashes_ms;
    out->last_events_ms = svc->last_events_ms;
    LeaveCriticalSection(&svc->mu);
}

bool diag_service_is_busy(diag_service *svc) {
    if (!svc) return false;
    EnterCriticalSection(&svc->mu);
    bool busy = svc->crashes_busy || svc->events_busy ||
                svc->scan_crashes_req || svc->scan_events_req;
    LeaveCriticalSection(&svc->mu);
    return busy;
}

void diag_service_request_scan_crashes(diag_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_crashes_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

void diag_service_request_scan_events(diag_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_events_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

void diag_service_request_scan_all(diag_service *svc) {
    if (!svc) return;
    EnterCriticalSection(&svc->mu);
    svc->scan_crashes_req = true;
    svc->scan_events_req = true;
    LeaveCriticalSection(&svc->mu);
    SetEvent(svc->ev_work);
}

bool diag_service_copy_crashes(diag_service *svc, diag_crash_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = diag_crash_list_copy(out, &svc->crashes);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool diag_service_copy_events(diag_service *svc, diag_event_list *out) {
    if (!svc || !out) return false;
    EnterCriticalSection(&svc->mu);
    bool ok = diag_event_list_copy(out, &svc->events);
    LeaveCriticalSection(&svc->mu);
    return ok;
}

bool diag_service_pop_notice(diag_service *svc, diag_notice *out) {
    if (!svc || !out) return false;
    bool got = false;
    EnterCriticalSection(&svc->mu);
    if (svc->notice_count > 0) {
        *out = svc->notices[svc->notice_head];
        svc->notice_head = (svc->notice_head + 1) % DIAG_NOTICE_CAP;
        svc->notice_count--;
        got = true;
    }
    LeaveCriticalSection(&svc->mu);
    return got;
}

/* ---------------- Non-blocking OS/Shell Utilities ---------------- */

bool diag_service_reveal_in_explorer(const char *file_path) {
    if (!file_path || !file_path[0]) return false;
    char arg[1100];
    snprintf(arg, sizeof arg, "/select,\"%s\"", file_path);
    wchar_t *warg = utf8_to_wide_alloc(arg);
    if (!warg) return false;
    HINSTANCE res = ShellExecuteW(NULL, L"open", L"explorer.exe", warg, NULL, SW_SHOWNORMAL);
    free(warg);
    return (INT_PTR)res > 32;
}

bool diag_service_open_minidump_folder(void) {
    wchar_t win_dir[MAX_PATH] = { 0 };
    get_windows_dir_w(win_dir, MAX_PATH);
    wchar_t md_dir[MAX_PATH + 32];
    _snwprintf(md_dir, sizeof md_dir / sizeof md_dir[0], L"%ls\\Minidump", win_dir);
    md_dir[(sizeof md_dir / sizeof md_dir[0]) - 1] = L'\0';

    DWORD attrs = GetFileAttributesW(md_dir);
    const wchar_t *target = (attrs != INVALID_FILE_ATTRIBUTES &&
                             (attrs & FILE_ATTRIBUTE_DIRECTORY))
                            ? md_dir : win_dir;
    HINSTANCE res = ShellExecuteW(NULL, L"open", target, NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)res > 32;
}

bool diag_service_open_event_viewer(void) {
    HINSTANCE res = ShellExecuteW(NULL, L"open", L"eventvwr.msc", NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)res > 32;
}

bool diag_service_write_utf8_file(const char *path, const char *content) {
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
