#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <shellapi.h>
#include "activation_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    ACT_OUTPUT_RING_CAP = 192 * 1024,
    ACT_EVENT_CAP = 16,
};

typedef struct {
    bool pending;
    char label[160];
    char cmd[2048];
    char work_dir[1024];
    bool refresh_after;
} activation_run_request;

struct activation_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;

    HANDLE ev_status;
    HANDLE th_status;
    HANDLE ev_runner;
    HANDLE th_runner;

    /* Status scan state */
    bool status_requested;
    bool status_busy;
    bool status_loaded;
    uint64_t status_generation;
    activation_status_info license;
    activation_details_info details;

    /* Script runner state */
    activation_run_request req;
    bool script_running;
    bool script_cancelling;
    char active_label[160];
    char active_command[512];
    bool has_exit_code;
    int last_exit_code;
    bool last_cancelled;
    char last_label[160];
    char last_message[160];
    uint64_t run_generation;

    HANDLE active_proc;
    HANDLE active_job;
    HANDLE active_stdin_wr;

    /* Events */
    activation_event events[ACT_EVENT_CAP];
    size_t event_head;
    size_t event_count;

    /* Live output ring buffer */
    char output_buf[ACT_OUTPUT_RING_CAP];
    size_t output_head;
    size_t output_len;
};

static void lock_svc(activation_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(activation_service *s) { LeaveCriticalSection(&s->mu); }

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

static void output_push_locked(activation_service *s, const char *data, size_t len) {
    if (!data || len == 0) return;
    if (len >= ACT_OUTPUT_RING_CAP) {
        data += (len - ACT_OUTPUT_RING_CAP);
        len = ACT_OUTPUT_RING_CAP;
        s->output_head = 0;
        s->output_len = 0;
    }
    if (s->output_len + len > ACT_OUTPUT_RING_CAP) {
        size_t drop = (s->output_len + len) - ACT_OUTPUT_RING_CAP;
        s->output_head = (s->output_head + drop) % ACT_OUTPUT_RING_CAP;
        s->output_len -= drop;
    }
    size_t write_pos = (s->output_head + s->output_len) % ACT_OUTPUT_RING_CAP;
    size_t first = ACT_OUTPUT_RING_CAP - write_pos;
    if (first > len) first = len;
    memcpy(s->output_buf + write_pos, data, first);
    if (len > first) {
        memcpy(s->output_buf, data + first, len - first);
    }
    s->output_len += len;
}

static void output_write(activation_service *s, const char *data, size_t len) {
    if (!s || !data || len == 0) return;
    lock_svc(s);
    output_push_locked(s, data, len);
    unlock_svc(s);
}

static void output_printf(activation_service *s, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = (size_t)n;
    if (len >= sizeof buf) len = sizeof buf - 1;
    output_write(s, buf, len);
}

static void event_push_locked(activation_service *s, const activation_event *ev) {
    if (s->event_count >= ACT_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % ACT_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % ACT_EVENT_CAP;
    s->events[idx] = *ev;
    s->event_count++;
}

static bool is_cancelled_or_shutdown(activation_service *s) {
    lock_svc(s);
    bool stop = s->script_cancelling || s->shutdown;
    unlock_svc(s);
    return stop;
}

/* ---------------- Status capture helper ---------------- */

static bool run_capture_command(activation_service *s, const char *cmd_utf8,
                                char **out_text, DWORD *exit_code_out) {
    if (out_text) *out_text = NULL;
    if (exit_code_out) *exit_code_out = 1;

    wchar_t *wcmd = utf8_to_wide_alloc(cmd_utf8);
    if (!wcmd) return false;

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
    BOOL started = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(wcmd);
    CloseHandle(wr);
    if (!started) {
        CloseHandle(rd);
        return false;
    }

    size_t cap = 4096;
    size_t len = 0;
    char *acc = malloc(cap);
    if (!acc) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(rd);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return false;
    }

    uint8_t buf[2048];
    DWORD elapsed_ms = 0;
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD got = 0;
            if (ReadFile(rd, buf, sizeof buf, &got, NULL) && got > 0) {
                char dec[4096];
                size_t dlen = activation_decode_process_output(buf, got, dec, sizeof dec);
                if (dlen > 0) {
                    if (len + dlen + 1 > cap && cap < 256 * 1024) {
                        size_t ncap = cap * 2;
                        while (ncap < len + dlen + 1) ncap *= 2;
                        char *next = realloc(acc, ncap);
                        if (next) {
                            acc = next;
                            cap = ncap;
                        }
                    }
                    if (len + dlen + 1 <= cap) {
                        memcpy(acc + len, dec, dlen);
                        len += dlen;
                    }
                }
            }
        } else {
            DWORD wait = WaitForSingleObject(pi.hProcess, 50);
            if (wait == WAIT_OBJECT_0) {
                for (;;) {
                    DWORD got = 0;
                    if (!ReadFile(rd, buf, sizeof buf, &got, NULL) || got == 0) break;
                    char dec[4096];
                    size_t dlen = activation_decode_process_output(buf, got, dec, sizeof dec);
                    if (dlen > 0 && len + dlen + 1 <= cap) {
                        memcpy(acc + len, dec, dlen);
                        len += dlen;
                    }
                }
                break;
            }
            elapsed_ms += 50;
            lock_svc(s);
            bool stop = s->shutdown;
            unlock_svc(s);
            if (stop || elapsed_ms >= 20000) {
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 1500);
                break;
            }
        }
    }

    acc[len] = '\0';
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (exit_code_out) *exit_code_out = code;

    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (out_text) *out_text = acc;
    else free(acc);
    return true;
}

static DWORD WINAPI status_thread_proc(void *param) {
    activation_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_status, INFINITE);

        lock_svc(s);
        if (s->shutdown) {
            unlock_svc(s);
            break;
        }
        if (!s->status_requested) {
            unlock_svc(s);
            continue;
        }
        s->status_requested = false;
        s->status_busy = true;
        unlock_svc(s);

        activation_status_info info;
        activation_details_info details;
        memset(&info, 0, sizeof info);
        memset(&details, 0, sizeof details);
        info.queried = true;
        info.has_oem_key = winkit_read_oem_product_key(info.oem_product_key,
                                                       sizeof info.oem_product_key);

        char dlv_cmd[512];
        char dli_cmd[512];
        char xpr_cmd[512];
        bool ok_info = false;
        if (activation_build_slmgr_command("/dlv", dlv_cmd, sizeof dlv_cmd)) {
            char *out = NULL;
            DWORD code = 1;
            if (run_capture_command(s, dlv_cmd, &out, &code) && out) {
                ok_info = activation_parse_slmgr_dlv(out, &details, &info);
                free(out);
            }
        }
        if (!ok_info && !info.found &&
            activation_build_slmgr_command("/dli", dli_cmd, sizeof dli_cmd)) {
            char *out = NULL;
            DWORD code = 1;
            if (run_capture_command(s, dli_cmd, &out, &code) && out) {
                ok_info = activation_parse_slmgr_dli(out, &info);
                free(out);
            }
        }
        if (activation_build_slmgr_command("/xpr", xpr_cmd, sizeof xpr_cmd)) {
            char *out = NULL;
            DWORD code = 1;
            if (run_capture_command(s, xpr_cmd, &out, &code) && out) {
                activation_parse_slmgr_xpr(out, &info);
                free(out);
            }
        }
        if (!ok_info && !info.found) {
            snprintf(info.error, sizeof info.error,
                     "Could not read Windows Software Licensing status.");
        }

        lock_svc(s);
        s->license = info;
        s->details = details;
        s->status_loaded = true;
        s->status_busy = false;
        s->status_generation++;
        unlock_svc(s);
    }
    return 0;
}

/* ---------------- Streaming script runner thread ---------------- */

typedef struct {
    char cur[256];
    size_t cur_len;
    char last[160];
    int esc_state; /* 0 = normal, 1 = saw ESC, 2 = CSI, 3 = OSC */
} output_line_tracker;

static void line_tracker_flush(output_line_tracker *t) {
    if (!t || t->cur_len == 0) return;
    size_t a = 0;
    while (a < t->cur_len && isspace((unsigned char)t->cur[a])) a++;
    size_t b = t->cur_len;
    while (b > a && isspace((unsigned char)t->cur[b - 1])) b--;
    bool meaningful = false;
    for (size_t i = a; i < b; ++i) {
        if (isalnum((unsigned char)t->cur[i])) {
            meaningful = true;
            break;
        }
    }
    if (meaningful) {
        size_t n = b - a;
        if (n >= sizeof t->last) n = sizeof t->last - 1;
        memcpy(t->last, t->cur + a, n);
        t->last[n] = '\0';
    }
    t->cur_len = 0;
}

static void line_tracker_feed(output_line_tracker *t, const char *data, size_t len) {
    if (!t || !data || len == 0) return;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)data[i];
        if (t->esc_state == 1) {
            if (c == '[') t->esc_state = 2;
            else if (c == ']') t->esc_state = 3;
            else t->esc_state = 0;
            continue;
        }
        if (t->esc_state == 2) {
            if (c >= 0x40 && c <= 0x7E) t->esc_state = 0;
            continue;
        }
        if (t->esc_state == 3) {
            if (c == '\a' || c == 0x1B) t->esc_state = 0;
            continue;
        }
        if (c == 0x1B) {
            t->esc_state = 1;
            continue;
        }
        if (c == '\n' || c == '\r') {
            line_tracker_flush(t);
            continue;
        }
        if (c >= 0x20 || c == '\t') {
            if (t->cur_len + 1 < sizeof t->cur) {
                t->cur[t->cur_len++] = (c == '\t') ? ' ' : (char)c;
            }
        }
    }
}

static void terminate_active_locked(activation_service *s) {
    if (s->active_job) {
        TerminateJobObject(s->active_job, 1);
    } else if (s->active_proc) {
        TerminateProcess(s->active_proc, 1);
    }
}

static void run_streaming_request(activation_service *s, const activation_run_request *req) {
    output_printf(s, "\x1b[36m==> %s\x1b[0m\n", req->label);
    output_printf(s, "\x1b[2m$ %s\x1b[0m\n", req->cmd);

    wchar_t *wcmd = utf8_to_wide_alloc(req->cmd);
    wchar_t *wcwd = req->work_dir[0] ? utf8_to_wide_alloc(req->work_dir) : NULL;
    if (!wcmd) {
        free(wcwd);
        output_printf(s, "\x1b[31mFailed to encode command line.\x1b[0m\n");
        lock_svc(s);
        s->script_running = false;
        s->script_cancelling = false;
        s->has_exit_code = true;
        s->last_exit_code = 1;
        s->last_cancelled = false;
        snprintf(s->last_label, sizeof s->last_label, "%s", req->label);
        snprintf(s->last_message, sizeof s->last_message, "Failed to encode command line.");
        s->run_generation++;
        activation_event ev = { .kind = ACTIVATION_EVENT_FAILED, .exit_code = 1 };
        snprintf(ev.label, sizeof ev.label, "%s", req->label);
        snprintf(ev.error, sizeof ev.error, "Failed to encode command line.");
        event_push_locked(s, &ev);
        unlock_svc(s);
        winkit_history_record("Activation", "activation", req->label,
                              ev.error, "", false);
        return;
    }

    SECURITY_ATTRIBUTES sa = { .nLength = sizeof sa, .bInheritHandle = TRUE };
    HANDLE out_rd = NULL, out_wr = NULL;
    HANDLE in_rd = NULL, in_wr = NULL;
    if (!CreatePipe(&out_rd, &out_wr, &sa, 0) || !CreatePipe(&in_rd, &in_wr, &sa, 0)) {
        if (out_rd) CloseHandle(out_rd);
        if (out_wr) CloseHandle(out_wr);
        if (in_rd) CloseHandle(in_rd);
        if (in_wr) CloseHandle(in_wr);
        free(wcmd);
        free(wcwd);
        output_printf(s, "\x1b[31mFailed to create process I/O pipes.\x1b[0m\n");
        lock_svc(s);
        s->script_running = false;
        s->script_cancelling = false;
        s->has_exit_code = true;
        s->last_exit_code = 1;
        s->last_cancelled = false;
        snprintf(s->last_label, sizeof s->last_label, "%s", req->label);
        snprintf(s->last_message, sizeof s->last_message, "Failed to create process I/O pipes.");
        s->run_generation++;
        activation_event ev = { .kind = ACTIVATION_EVENT_FAILED, .exit_code = 1 };
        snprintf(ev.label, sizeof ev.label, "%s", req->label);
        snprintf(ev.error, sizeof ev.error, "Failed to create process I/O pipes.");
        event_push_locked(s, &ev);
        unlock_svc(s);
        winkit_history_record("Activation", "activation", req->label,
                              ev.error, "", false);
        return;
    }
    SetHandleInformation(out_rd, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(in_wr, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = in_rd;
    si.hStdOutput = out_wr;
    si.hStdError = out_wr;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    BOOL started = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW | CREATE_SUSPENDED,
                                  NULL, wcwd, &si, &pi);
    DWORD launch_err = started ? 0 : GetLastError();
    free(wcmd);
    free(wcwd);
    CloseHandle(out_wr);
    CloseHandle(in_rd);

    if (!started) {
        CloseHandle(out_rd);
        CloseHandle(in_wr);
        output_printf(s, "\x1b[31mFailed to launch process (error %lu).\x1b[0m\n",
                      (unsigned long)launch_err);
        lock_svc(s);
        s->script_running = false;
        s->script_cancelling = false;
        s->has_exit_code = true;
        s->last_exit_code = (int)launch_err;
        s->last_cancelled = false;
        snprintf(s->last_label, sizeof s->last_label, "%s", req->label);
        snprintf(s->last_message, sizeof s->last_message, "Process failed to start (error %lu).",
                 (unsigned long)launch_err);
        s->run_generation++;
        activation_event ev = { .kind = ACTIVATION_EVENT_FAILED, .exit_code = (int)launch_err };
        snprintf(ev.label, sizeof ev.label, "%s", req->label);
        snprintf(ev.error, sizeof ev.error, "Process failed to start (error %lu).",
                 (unsigned long)launch_err);
        event_push_locked(s, &ev);
        unlock_svc(s);
        winkit_history_record("Activation", "activation", req->label,
                              ev.error, "", false);
        return;
    }

    /* Group process tree in a job object so Stop / shutdown kills all descendants cleanly. */
    HANDLE job = CreateJobObjectW(NULL, NULL);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli;
        memset(&jeli, 0, sizeof jeli);
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof jeli);
        if (!AssignProcessToJobObject(job, pi.hProcess)) {
            CloseHandle(job);
            job = NULL;
        }
    }

    lock_svc(s);
    s->active_proc = pi.hProcess;
    s->active_job = job;
    s->active_stdin_wr = in_wr;
    unlock_svc(s);

    ResumeThread(pi.hThread);

    uint8_t buf[2048];
    uint8_t carry = 0;
    bool has_carry = false;
    bool utf16_mode = false;
    bool cancelled = false;
    output_line_tracker tracker;
    memset(&tracker, 0, sizeof tracker);

    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(out_rd, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD offset = has_carry ? 1 : 0;
            if (has_carry) buf[0] = carry;
            has_carry = false;

            DWORD got = 0;
            if (ReadFile(out_rd, buf + offset, (DWORD)(sizeof buf - offset), &got, NULL) && got > 0) {
                size_t total = (size_t)got + (size_t)offset;
                if (!utf16_mode && total >= 4 &&
                    ((buf[0] == 0xFF && buf[1] == 0xFE) || (buf[1] == 0x00 && buf[3] == 0x00))) {
                    utf16_mode = true;
                }
                if (utf16_mode && (total & 1u) != 0) {
                    carry = buf[total - 1];
                    has_carry = true;
                    total--;
                }
                if (total > 0) {
                    char dec[4096];
                    size_t dlen = activation_decode_process_output(buf, total, dec, sizeof dec);
                    if (dlen > 0) {
                        output_write(s, dec, dlen);
                        line_tracker_feed(&tracker, dec, dlen);
                    }
                }
            }
        } else {
            DWORD wait = WaitForSingleObject(pi.hProcess, 40);
            if (wait == WAIT_OBJECT_0) {
                for (;;) {
                    DWORD avail_end = 0;
                    if (!PeekNamedPipe(out_rd, NULL, 0, NULL, &avail_end, NULL) || avail_end == 0) {
                        break;
                    }
                    DWORD offset = has_carry ? 1 : 0;
                    if (has_carry) buf[0] = carry;
                    has_carry = false;
                    DWORD got = 0;
                    if (!ReadFile(out_rd, buf + offset, (DWORD)(sizeof buf - offset), &got, NULL) || got == 0) {
                        break;
                    }
                    size_t total = (size_t)got + (size_t)offset;
                    if (utf16_mode && (total & 1u) != 0) {
                        carry = buf[total - 1];
                        has_carry = true;
                        total--;
                    }
                    if (total > 0) {
                        char dec[4096];
                        size_t dlen = activation_decode_process_output(buf, total, dec, sizeof dec);
                        if (dlen > 0) {
                            output_write(s, dec, dlen);
                            line_tracker_feed(&tracker, dec, dlen);
                        }
                    }
                }
                break;
            }
            if (is_cancelled_or_shutdown(s)) {
                cancelled = true;
                lock_svc(s);
                terminate_active_locked(s);
                unlock_svc(s);
                WaitForSingleObject(pi.hProcess, 2000);
                break;
            }
        }
    }
    line_tracker_flush(&tracker);

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (is_cancelled_or_shutdown(s)) {
        cancelled = true;
    }

    lock_svc(s);
    HANDLE stdin_to_close = s->active_stdin_wr;
    s->active_stdin_wr = NULL;
    s->active_proc = NULL;
    s->active_job = NULL;
    unlock_svc(s);

    if (stdin_to_close) CloseHandle(stdin_to_close);
    if (job) CloseHandle(job);
    CloseHandle(out_rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (cancelled) {
        output_printf(s, "\x1b[33m[stopped] Process terminated by user.\x1b[0m\n\n");
    } else if (code == 0) {
        output_printf(s, "\x1b[32m[done] Process exited with code 0.\x1b[0m\n\n");
    } else {
        output_printf(s, "\x1b[31m[error] Process exited with code %lu.\x1b[0m\n\n",
                      (unsigned long)code);
    }

    lock_svc(s);
    s->script_running = false;
    s->script_cancelling = false;
    s->has_exit_code = true;
    s->last_exit_code = (int)code;
    s->last_cancelled = cancelled;
    snprintf(s->last_label, sizeof s->last_label, "%s", req->label);
    if (cancelled) {
        snprintf(s->last_message, sizeof s->last_message, "Stopped by user.");
    } else if (tracker.last[0]) {
        snprintf(s->last_message, sizeof s->last_message, "%s", tracker.last);
    } else if (code == 0) {
        s->last_message[0] = '\0';
    } else {
        snprintf(s->last_message, sizeof s->last_message, "Exited with code %lu.", (unsigned long)code);
    }
    s->run_generation++;

    activation_event ev;
    memset(&ev, 0, sizeof ev);
    snprintf(ev.label, sizeof ev.label, "%s", req->label);
    ev.exit_code = (int)code;
    if (tracker.last[0]) {
        snprintf(ev.detail, sizeof ev.detail, "%s", tracker.last);
    }
    if (cancelled) {
        ev.kind = ACTIVATION_EVENT_CANCELLED;
    } else if (code == 0) {
        ev.kind = ACTIVATION_EVENT_SUCCEEDED;
    } else {
        ev.kind = ACTIVATION_EVENT_FAILED;
        if (tracker.last[0]) {
            snprintf(ev.error, sizeof ev.error, "%s", tracker.last);
        } else {
            snprintf(ev.error, sizeof ev.error, "Exited with code %lu.", (unsigned long)code);
        }
    }
    if (!s->shutdown) event_push_locked(s, &ev);
    bool should_refresh = req->refresh_after && !s->shutdown && !cancelled;
    unlock_svc(s);

    if (!cancelled) {
        char hist_detail[200];
        if (tracker.last[0]) {
            snprintf(hist_detail, sizeof hist_detail, "%s", tracker.last);
        } else if (code == 0) {
            snprintf(hist_detail, sizeof hist_detail, "Completed (exit 0)");
        } else {
            snprintf(hist_detail, sizeof hist_detail, "Exited with code %lu", (unsigned long)code);
        }
        winkit_history_record("Activation", "activation", req->label,
                              hist_detail, "", code == 0);
    }

    if (should_refresh) {
        activation_service_request_status_scan(s);
    }
}

static DWORD WINAPI runner_thread_proc(void *param) {
    activation_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_runner, INFINITE);

        lock_svc(s);
        if (s->shutdown) {
            unlock_svc(s);
            break;
        }
        if (!s->req.pending) {
            unlock_svc(s);
            continue;
        }
        activation_run_request req = s->req;
        s->req.pending = false;
        unlock_svc(s);

        run_streaming_request(s, &req);
    }
    return 0;
}

/* ---------------- Public API ---------------- */

activation_service *activation_service_create(void) {
    activation_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    InitializeCriticalSection(&s->mu);
    s->is_admin = app_is_process_elevated();

    s->ev_status = CreateEventW(NULL, FALSE, FALSE, NULL);
    s->ev_runner = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_status || !s->ev_runner) {
        if (s->ev_status) CloseHandle(s->ev_status);
        if (s->ev_runner) CloseHandle(s->ev_runner);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_status = CreateThread(NULL, 0, status_thread_proc, s, 0, NULL);
    s->th_runner = CreateThread(NULL, 0, runner_thread_proc, s, 0, NULL);
    if (!s->th_status || !s->th_runner) {
        activation_service_destroy(s);
        return NULL;
    }
    return s;
}

void activation_service_destroy(activation_service *s) {
    if (!s) return;
    lock_svc(s);
    s->shutdown = true;
    s->script_cancelling = true;
    terminate_active_locked(s);
    unlock_svc(s);

    if (s->ev_status) SetEvent(s->ev_status);
    if (s->ev_runner) SetEvent(s->ev_runner);

    if (s->th_status) {
        WaitForSingleObject(s->th_status, 5000);
        CloseHandle(s->th_status);
    }
    if (s->th_runner) {
        WaitForSingleObject(s->th_runner, 5000);
        CloseHandle(s->th_runner);
    }
    if (s->ev_status) CloseHandle(s->ev_status);
    if (s->ev_runner) CloseHandle(s->ev_runner);
    DeleteCriticalSection(&s->mu);
    free(s);
}

void activation_service_get_status(activation_service *s, activation_service_status *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!s) return;

    lock_svc(s);
    out->is_admin = s->is_admin;
    out->status_busy = s->status_busy;
    out->status_loaded = s->status_loaded;
    out->details_loaded = s->details.loaded && (s->details.count > 0 || s->details.raw_text[0] != '\0');
    out->status_generation = s->status_generation;
    out->license = s->license;
    out->script_running = s->script_running;
    out->script_cancelling = s->script_cancelling;
    snprintf(out->active_label, sizeof out->active_label, "%s", s->active_label);
    snprintf(out->active_command, sizeof out->active_command, "%s", s->active_command);
    out->has_exit_code = s->has_exit_code;
    out->last_exit_code = s->last_exit_code;
    out->last_cancelled = s->last_cancelled;
    snprintf(out->last_label, sizeof out->last_label, "%s", s->last_label);
    snprintf(out->last_message, sizeof out->last_message, "%s", s->last_message);
    out->run_generation = s->run_generation;
    unlock_svc(s);
}

bool activation_service_copy_details(activation_service *s, activation_details_info *out) {
    if (!out) return false;
    memset(out, 0, sizeof *out);
    if (!s) return false;
    lock_svc(s);
    *out = s->details;
    unlock_svc(s);
    return out->loaded && (out->count > 0 || out->raw_text[0] != '\0');
}

bool activation_service_is_busy(activation_service *s) {
    if (!s) return false;
    lock_svc(s);
    bool busy = s->status_busy || s->script_running;
    unlock_svc(s);
    return busy;
}

void activation_service_request_status_scan(activation_service *s) {
    if (!s) return;
    lock_svc(s);
    if (!s->shutdown) {
        s->status_requested = true;
        SetEvent(s->ev_status);
    }
    unlock_svc(s);
}

static bool extract_clean_script_path(const char *raw, char *clean_out, size_t cap) {
    if (!raw || !clean_out || cap == 0) return false;
    const char *a = raw;
    while (*a == ' ' || *a == '\t' || *a == '\r' || *a == '\n') a++;
    size_t len = strlen(a);
    while (len > 0 && (a[len - 1] == ' ' || a[len - 1] == '\t' || a[len - 1] == '\r' || a[len - 1] == '\n')) {
        len--;
    }
    if (len >= 2 && a[0] == '"' && a[len - 1] == '"') {
        a++;
        len -= 2;
        while (len > 0 && (*a == ' ' || *a == '\t' || *a == '\r' || *a == '\n')) {
            a++;
            len--;
        }
        while (len > 0 && (a[len - 1] == ' ' || a[len - 1] == '\t' || a[len - 1] == '\r' || a[len - 1] == '\n')) {
            len--;
        }
    }
    if (len == 0 || len >= cap) return false;
    memcpy(clean_out, a, len);
    clean_out[len] = '\0';
    return true;
}

static void extract_parent_dir(const char *path, char *dir_out, size_t cap) {
    if (!dir_out || cap == 0) return;
    dir_out[0] = '\0';
    if (!path || !path[0]) return;
    const char *slash1 = strrchr(path, '\\');
    const char *slash2 = strrchr(path, '/');
    const char *slash = slash1 > slash2 ? slash1 : slash2;
    if (!slash) return;
    size_t len = (size_t)(slash - path);
    if (len == 2 && path[1] == ':') len = 3; /* e.g. C:\ */
    if (len > 0 && len < cap) {
        memcpy(dir_out, path, len);
        dir_out[len] = '\0';
    }
}

static const char *path_basename(const char *path) {
    if (!path) return "";
    const char *s1 = strrchr(path, '\\');
    const char *s2 = strrchr(path, '/');
    const char *s = s1 > s2 ? s1 : s2;
    return s ? (s + 1) : path;
}

bool activation_service_run_script(activation_service *s, const char *script_path,
                                   char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!s) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Activation service unavailable.");
        return false;
    }

    char cmd[2048];
    if (!activation_build_script_command(script_path, cmd, sizeof cmd, err_out, err_cap)) {
        return false;
    }

    char clean_path[1024];
    if (!extract_clean_script_path(script_path, clean_path, sizeof clean_path)) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Invalid script path.");
        return false;
    }

    activation_script_kind kind = activation_detect_script_kind(clean_path);
    bool is_url = (kind == ACTIVATION_SCRIPT_URL);

    if (!is_url) {
        /* Verify that the local script file exists on disk and is not a directory. */
        wchar_t *wpath = utf8_to_wide_alloc(clean_path);
        if (!wpath) {
            if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Invalid UTF-8 script path.");
            return false;
        }
        DWORD attrs = GetFileAttributesW(wpath);
        free(wpath);
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Script file not found on disk.");
            return false;
        }
    }

    lock_svc(s);
    if (s->shutdown || s->script_running || s->req.pending) {
        unlock_svc(s);
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Another script is already running. Stop it first.");
        }
        return false;
    }

    memset(&s->req, 0, sizeof s->req);
    s->req.pending = true;
    snprintf(s->req.label, sizeof s->req.label, "%s",
             is_url ? clean_path : path_basename(clean_path));
    snprintf(s->req.cmd, sizeof s->req.cmd, "%s", cmd);
    if (!is_url) {
        extract_parent_dir(clean_path, s->req.work_dir, sizeof s->req.work_dir);
    }
    s->req.refresh_after = true;

    s->script_running = true;
    s->script_cancelling = false;
    s->has_exit_code = false;
    s->last_cancelled = false;
    snprintf(s->active_label, sizeof s->active_label, "%s", s->req.label);
    snprintf(s->active_command, sizeof s->active_command, "%s", s->req.cmd);
    s->run_generation++;
    SetEvent(s->ev_runner);
    unlock_svc(s);
    return true;
}

bool activation_service_run_slmgr(activation_service *s, const char *label,
                                  const char *slmgr_args, bool refresh_after,
                                  char *err_out, size_t err_cap) {
    if (err_out && err_cap > 0) err_out[0] = '\0';
    if (!s) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Activation service unavailable.");
        return false;
    }

    char cmd[2048];
    if (!activation_build_slmgr_command(slmgr_args, cmd, sizeof cmd)) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Invalid slmgr.vbs arguments.");
        return false;
    }

    lock_svc(s);
    if (s->shutdown || s->script_running || s->req.pending) {
        unlock_svc(s);
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Another script is already running. Stop it first.");
        }
        return false;
    }

    memset(&s->req, 0, sizeof s->req);
    s->req.pending = true;
    snprintf(s->req.label, sizeof s->req.label, "%s", (label && label[0]) ? label : "slmgr.vbs");
    snprintf(s->req.cmd, sizeof s->req.cmd, "%s", cmd);
    s->req.refresh_after = refresh_after;

    s->script_running = true;
    s->script_cancelling = false;
    s->has_exit_code = false;
    s->last_cancelled = false;
    snprintf(s->active_label, sizeof s->active_label, "%s", s->req.label);
    snprintf(s->active_command, sizeof s->active_command, "%s", s->req.cmd);
    s->run_generation++;
    SetEvent(s->ev_runner);
    unlock_svc(s);
    return true;
}

bool activation_service_send_input(activation_service *s, const char *line) {
    if (!s || !line) return false;

    size_t len = strlen(line);
    char *payload = malloc(len + 3);
    if (!payload) return false;
    if (len > 0) memcpy(payload, line, len);
    payload[len] = '\r';
    payload[len + 1] = '\n';
    payload[len + 2] = '\0';

    HANDLE wr_dup = NULL;
    lock_svc(s);
    if (s->script_running && s->active_stdin_wr) {
        DuplicateHandle(GetCurrentProcess(), s->active_stdin_wr,
                        GetCurrentProcess(), &wr_dup,
                        0, FALSE, DUPLICATE_SAME_ACCESS);
    }
    unlock_svc(s);

    bool ok = false;
    if (wr_dup) {
        DWORD written = 0;
        ok = WriteFile(wr_dup, payload, (DWORD)(len + 2), &written, NULL) != 0;
        CloseHandle(wr_dup);
    }
    free(payload);
    return ok;
}

void activation_service_cancel(activation_service *s) {
    if (!s) return;
    lock_svc(s);
    if (s->script_running && !s->script_cancelling) {
        s->script_cancelling = true;
        s->run_generation++;
        terminate_active_locked(s);
    }
    unlock_svc(s);
}

size_t activation_service_drain_output(activation_service *s, char *out, size_t cap) {
    if (!s || !out || cap == 0) return 0;
    lock_svc(s);
    size_t n = s->output_len;
    if (n > cap) n = cap;
    if (n > 0) {
        size_t first = ACT_OUTPUT_RING_CAP - s->output_head;
        if (first > n) first = n;
        memcpy(out, s->output_buf + s->output_head, first);
        if (n > first) {
            memcpy(out + first, s->output_buf, n - first);
        }
        s->output_head = (s->output_head + n) % ACT_OUTPUT_RING_CAP;
        s->output_len -= n;
    }
    unlock_svc(s);
    return n;
}

bool activation_service_pop_event(activation_service *s, activation_event *ev_out) {
    if (!s || !ev_out) return false;
    lock_svc(s);
    if (s->event_count == 0) {
        unlock_svc(s);
        return false;
    }
    *ev_out = s->events[s->event_head];
    s->event_head = (s->event_head + 1) % ACT_EVENT_CAP;
    s->event_count--;
    unlock_svc(s);
    return true;
}

bool activation_service_open_windows_settings(void) {
    HINSTANCE r = ShellExecuteW(NULL, L"open", L"ms-settings:activation",
                                NULL, NULL, SW_SHOWNORMAL);
    return (INT_PTR)r > 32;
}
