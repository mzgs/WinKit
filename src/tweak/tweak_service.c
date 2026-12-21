#define COBJMACROS
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include <oleauto.h>
#include <powrprof.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4201)
#endif
#include <netfw.h>
#include <taskschd.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <shellapi.h>
#include <shlobj.h>
#include <yyjson.h>
#include "tweak_service.h"
#include "app_log.h"
#include "platform.h"
#include "winkit_common.h"
#include "winkit_history.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    TWK_OUTPUT_RING_CAP = 128 * 1024,
    TWK_EVENT_CAP = 16,
};

struct tweak_service {
    CRITICAL_SECTION mu;
    bool shutdown;
    bool is_admin;
    char backup_path[1024];

    HANDLE ev_work;
    HANDLE th_worker;

    bool scan_requested;
    bool apply_requested;
    bool restore_backup_requested;
    bool reinforce_requested;
    bool apply_create_rp;
    bool apply_mask[TWEAK_MAX_ITEMS];
    bool apply_desired[TWEAK_MAX_ITEMS];

    bool scan_busy;
    bool scan_loaded;
    bool apply_busy;
    bool has_backup;
    bool explorer_restart_recommended;
    bool reboot_recommended;
    uint64_t generation;

    tweak_state states[TWEAK_MAX_ITEMS];
    size_t total_count;

    tweak_event events[TWK_EVENT_CAP];
    size_t event_head;
    size_t event_count;

    char output_buf[TWK_OUTPUT_RING_CAP];
    size_t output_head;
    size_t output_len;
};

static void lock_svc(tweak_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_svc(tweak_service *s) { LeaveCriticalSection(&s->mu); }

static void output_push_locked(tweak_service *s, const char *data, size_t len) {
    if (!data || len == 0) return;
    if (len >= TWK_OUTPUT_RING_CAP) {
        data += (len - TWK_OUTPUT_RING_CAP);
        len = TWK_OUTPUT_RING_CAP;
        s->output_head = 0;
        s->output_len = 0;
    }
    if (s->output_len + len > TWK_OUTPUT_RING_CAP) {
        size_t drop = (s->output_len + len) - TWK_OUTPUT_RING_CAP;
        s->output_head = (s->output_head + drop) % TWK_OUTPUT_RING_CAP;
        s->output_len -= drop;
    }
    size_t write_pos = (s->output_head + s->output_len) % TWK_OUTPUT_RING_CAP;
    size_t first = TWK_OUTPUT_RING_CAP - write_pos;
    if (first > len) first = len;
    memcpy(s->output_buf + write_pos, data, first);
    if (len > first) memcpy(s->output_buf, data + first, len - first);
    s->output_len += len;
}

static void output_printf(tweak_service *s, const char *fmt, ...) {
    if (!s) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    size_t len = (size_t)n;
    if (len >= sizeof buf) len = sizeof buf - 1;
    lock_svc(s);
    output_push_locked(s, buf, len);
    unlock_svc(s);
}

static void event_push_locked(tweak_service *s, const tweak_event *ev) {
    if (s->event_count >= TWK_EVENT_CAP) {
        s->event_head = (s->event_head + 1) % TWK_EVENT_CAP;
        s->event_count--;
    }
    size_t idx = (s->event_head + s->event_count) % TWK_EVENT_CAP;
    s->events[idx] = *ev;
    s->event_count++;
}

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

static wchar_t *utf8_to_wide_buf(const char *s, wchar_t *stack_buf, size_t stack_cap) {
    if (!s) return NULL;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (wlen <= 0) return NULL;
    if (stack_buf && (size_t)wlen <= stack_cap) {
        if (MultiByteToWideChar(CP_UTF8, 0, s, -1, stack_buf, wlen) > 0) return stack_buf;
        return NULL;
    }
    return utf8_to_wide_alloc(s);
}

static void free_wide_buf(wchar_t *w, wchar_t *stack_buf) {
    if (w && w != stack_buf) free(w);
}

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

/* ---------------- UTF-8 File I/O ---------------- */

bool tweak_write_utf8_file(const char *path, const char *content) {
    if (!path || !path[0] || !content) return false;
    wchar_t *wpath = utf8_to_wide_alloc(path);
    if (!wpath) return false;
    FILE *f = _wfopen(wpath, L"wb");
    free(wpath);
    if (!f) return false;
    size_t len = strlen(content);
    bool ok = fwrite(content, 1, len, f) == len;
    if (fclose(f) != 0) ok = false;
    return ok;
}

char *tweak_read_utf8_file(const char *path) {
    if (!path || !path[0]) return NULL;
    wchar_t *wpath = utf8_to_wide_alloc(path);
    if (!wpath) return NULL;
    FILE *f = _wfopen(wpath, L"rb");
    free(wpath);
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || sz > 4 * 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

/* ---------------- Hidden Process Helper ---------------- */

static bool run_hidden_capture(const char *cmd_utf8, char *out, size_t out_cap, DWORD *exit_code_out) {
    if (out && out_cap > 0) out[0] = '\0';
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
    BOOL ok = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE,
                             CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(wcmd);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        return false;
    }

    size_t used = 0;
    char tmp[1024];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(rd, tmp, sizeof tmp, &got, NULL) || got == 0) break;
        if (out && out_cap > 1 && used < out_cap - 1) {
            size_t copy = got;
            if (used + copy > out_cap - 1) copy = (out_cap - 1) - used;
            memcpy(out + used, tmp, copy);
            used += copy;
            out[used] = '\0';
        }
    }

    WaitForSingleObject(pi.hProcess, 15000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    if (exit_code_out) *exit_code_out = code;

    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

/* ---------------- Registry & Power Evaluation / Mutation ---------------- */

static HKEY hive_to_hkey(tweak_reg_hive hive) {
    return hive == TWEAK_HIVE_HKLM ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
}

static bool eval_service_start_op(const tweak_op *op) {
    char subkey[256];
    snprintf(subkey, sizeof subkey, "SYSTEM\\CurrentControlSet\\Services\\%s", op->subkey);
    wchar_t wsub_stack[256];
    wchar_t *wsub = utf8_to_wide_buf(subkey, wsub_stack, sizeof wsub_stack / sizeof wsub_stack[0]);
    if (!wsub) return false;

    HKEY h = NULL;
    LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, wsub, 0, KEY_READ | KEY_WOW64_64KEY, &h);
    free_wide_buf(wsub, wsub_stack);
    if (r == ERROR_FILE_NOT_FOUND) {
        /* If the service is not installed on this Windows build, a disable rule is already satisfied. */
        return op->apply_dword >= 3;
    }
    if (r != ERROR_SUCCESS) return false;

    DWORD v = 0, type = 0, sz = sizeof v;
    bool matched = false;
    if (RegQueryValueExW(h, L"Start", NULL, &type, (LPBYTE)&v, &sz) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        if (v == op->apply_dword || (op->apply_dword >= 3 && v >= op->apply_dword)) {
            matched = true;
        }
    }
    RegCloseKey(h);
    return matched;
}

static void normalize_task_folder_path(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!in || !in[0]) return;
    size_t len = strlen(in);
    while (len > 1 && in[len - 1] == '\\') --len;
    if (len >= cap) len = cap - 1;
    memcpy(out, in, len);
    out[len] = '\0';
}

/* Native Task Scheduler 2.0 COM implementation (avoids spawning powershell.exe). */
static bool telemetry_tasks_com_exec(tweak_service *s, bool write, bool disable_tasks,
                                     tweak_state *state_out, char *err_out, size_t err_cap) {
    if (state_out) *state_out = TWEAK_STATE_UNKNOWN;

    HRESULT hr_co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool did_coinit = SUCCEEDED(hr_co);
    if (FAILED(hr_co) && hr_co != RPC_E_CHANGED_MODE) {
        if (write && err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "CoInitializeEx failed (0x%08lX).", (unsigned long)hr_co);
        }
        return false;
    }

    ITaskService *ts = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_TaskScheduler, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_ITaskService, (void **)&ts);
    if (FAILED(hr) || !ts) {
        if (write && err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Could not open Task Scheduler service (0x%08lX).",
                     (unsigned long)hr);
        }
        if (did_coinit) CoUninitialize();
        return false;
    }

    VARIANT empty;
    VariantInit(&empty);
    hr = ITaskService_Connect(ts, empty, empty, empty, empty);
    if (FAILED(hr)) {
        if (write && err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Task Scheduler Connect failed (0x%08lX).",
                     (unsigned long)hr);
        }
        ITaskService_Release(ts);
        if (did_coinit) CoUninitialize();
        return false;
    }

    size_t task_count = tweak_telemetry_task_count();
    size_t found = 0;
    size_t disabled = 0;
    size_t updated = 0;
    size_t failed = 0;
    HRESULT first_err = S_OK;

    char last_folder_path[256] = { 0 };
    ITaskFolder *folder = NULL;
    bool folder_valid = false;

    for (size_t i = 0; i < task_count; ++i) {
        const tweak_sched_task *t = tweak_telemetry_task_get(i);
        if (!t || !t->task_path || !t->task_name) continue;

        char fpath[256];
        normalize_task_folder_path(t->task_path, fpath, sizeof fpath);
        if (!folder_valid || strcmp(fpath, last_folder_path) != 0) {
            if (folder) {
                ITaskFolder_Release(folder);
                folder = NULL;
            }
            snprintf(last_folder_path, sizeof last_folder_path, "%s", fpath);
            folder_valid = true;

            wchar_t wf_stack[256];
            wchar_t *wf = utf8_to_wide_buf(fpath, wf_stack, sizeof wf_stack / sizeof wf_stack[0]);
            if (wf) {
                BSTR bf = SysAllocString(wf);
                free_wide_buf(wf, wf_stack);
                if (bf) {
                    if (FAILED(ITaskService_GetFolder(ts, bf, &folder))) {
                        folder = NULL;
                    }
                    SysFreeString(bf);
                }
            }
        }
        if (!folder) continue;

        wchar_t wn_stack[256];
        wchar_t *wn = utf8_to_wide_buf(t->task_name, wn_stack, sizeof wn_stack / sizeof wn_stack[0]);
        if (!wn) continue;
        BSTR bn = SysAllocString(wn);
        free_wide_buf(wn, wn_stack);
        if (!bn) continue;

        IRegisteredTask *reg_task = NULL;
        HRESULT thr = ITaskFolder_GetTask(folder, bn, &reg_task);
        SysFreeString(bn);
        if (FAILED(thr) || !reg_task) continue;

        found++;
        if (!write) {
            TASK_STATE st = TASK_STATE_UNKNOWN;
            if (SUCCEEDED(IRegisteredTask_get_State(reg_task, &st))) {
                if (st == TASK_STATE_DISABLED) disabled++;
            } else {
                VARIANT_BOOL en = VARIANT_TRUE;
                if (SUCCEEDED(IRegisteredTask_get_Enabled(reg_task, &en)) && en == VARIANT_FALSE) {
                    disabled++;
                }
            }
        } else {
            HRESULT er = IRegisteredTask_put_Enabled(reg_task,
                                                     disable_tasks ? VARIANT_FALSE : VARIANT_TRUE);
            if (SUCCEEDED(er)) {
                updated++;
                output_printf(s, "Updated: %s%s\n", t->task_path, t->task_name);
            } else {
                failed++;
                if (SUCCEEDED(first_err)) first_err = er;
                output_printf(s, "  \x1b[33mWarning: could not update %s%s (0x%08lX)\x1b[0m\n",
                              t->task_path, t->task_name, (unsigned long)er);
            }
        }

        IRegisteredTask_Release(reg_task);
    }

    if (folder) ITaskFolder_Release(folder);
    ITaskService_Release(ts);
    if (did_coinit) CoUninitialize();

    if (!write) {
        if (state_out && found > 0) *state_out = tweak_eval_state(disabled, found);
        return true;
    }

    if (failed > 0 && updated == 0) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Scheduled task update failed (0x%08lX).",
                     (unsigned long)first_err);
        }
        return false;
    }
    return true;
}

static tweak_state eval_telemetry_tasks_live(void) {
    tweak_state st = TWEAK_STATE_UNKNOWN;
    if (telemetry_tasks_com_exec(NULL, false, true, &st, NULL, 0)) {
        return st;
    }
    return TWEAK_STATE_UNKNOWN;
}

static bool apply_telemetry_tasks_op(tweak_service *s, bool disable_tasks, char *err_out, size_t err_cap) {
    return telemetry_tasks_com_exec(s, true, disable_tasks, NULL, err_out, err_cap);
}

static bool apply_service_start_op(tweak_service *s, const tweak_op *op, bool apply,
                                   char *err_out, size_t err_cap) {
    char subkey[256];
    snprintf(subkey, sizeof subkey, "SYSTEM\\CurrentControlSet\\Services\\%s", op->subkey);
    wchar_t *wsub = utf8_to_wide_alloc(subkey);
    wchar_t *wsvc = utf8_to_wide_alloc(op->subkey);
    if (!wsub || !wsvc) {
        free(wsub);
        free(wsvc);
        return false;
    }

    /* Never invent a stub SCM service key if the service isn't installed on this Windows build. */
    HKEY hchk = NULL;
    LONG chk = RegOpenKeyExW(HKEY_LOCAL_MACHINE, wsub, 0, KEY_READ | KEY_WOW64_64KEY, &hchk);
    if (chk == ERROR_FILE_NOT_FOUND) {
        free(wsub);
        free(wsvc);
        output_printf(s, "  \x1b[2m[INFO] Service \"%s\" is not installed on this PC — skipped.\x1b[0m\n",
                      op->subkey);
        return true;
    }
    if (chk == ERROR_SUCCESS) RegCloseKey(hchk);

    DWORD target_start = apply ? (DWORD)op->apply_dword : (DWORD)op->revert_dword;
    bool config_ok = false;

    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (scm) {
        DWORD access = SERVICE_CHANGE_CONFIG | SERVICE_QUERY_STATUS |
                       (target_start >= 3 ? SERVICE_STOP : SERVICE_START);
        SC_HANDLE svc = OpenServiceW(scm, wsvc, access);
        if (!svc) svc = OpenServiceW(scm, wsvc, SERVICE_CHANGE_CONFIG);
        if (svc) {
            if (ChangeServiceConfigW(svc, SERVICE_NO_CHANGE, target_start, SERVICE_NO_CHANGE,
                                     NULL, NULL, NULL, NULL, NULL, NULL, NULL)) {
                config_ok = true;
            }
            if (apply && target_start >= 3) {
                SERVICE_STATUS ss;
                memset(&ss, 0, sizeof ss);
                (void)ControlService(svc, SERVICE_CONTROL_STOP, &ss);
            } else if (!apply && target_start == 2) {
                (void)StartServiceW(svc, 0, NULL);
            }
            CloseServiceHandle(svc);
        }
        CloseServiceHandle(scm);
    }

    if (!config_ok) {
        HKEY h = NULL;
        LONG r = RegOpenKeyExW(HKEY_LOCAL_MACHINE, wsub, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &h);
        if (r == ERROR_SUCCESS) {
            r = RegSetValueExW(h, L"Start", 0, REG_DWORD, (const BYTE *)&target_start, sizeof target_start);
            RegCloseKey(h);
            config_ok = (r == ERROR_SUCCESS);
        }
        if (!config_ok) {
            snprintf(err_out, err_cap, "Could not update service \"%s\" start type (error %ld).",
                     op->subkey, r);
        }
    }

    free(wsub);
    free(wsvc);
    return config_ok;
}

typedef enum {
    OP_EVAL_NOT_MATCHED = 0,
    OP_EVAL_MATCHED,
    OP_EVAL_NOT_APPLICABLE,
} op_eval_result;

static op_eval_result visit_reg_subkeys_dword(tweak_service *s, const tweak_op *op,
                                              bool write, bool apply,
                                              char *err_out, size_t err_cap) {
    if (!op || !op->subkey || !op->value_name) return OP_EVAL_NOT_MATCHED;

    wchar_t *wsub = utf8_to_wide_alloc(op->subkey);
    wchar_t *wval = utf8_to_wide_alloc(op->value_name);
    HKEY parent = NULL;
    LONG r = (wsub && wval)
        ? RegOpenKeyExW(hive_to_hkey(op->hive), wsub, 0,
                        (write ? KEY_ENUMERATE_SUB_KEYS : KEY_READ) | KEY_WOW64_64KEY, &parent)
        : ERROR_OUTOFMEMORY;
    free(wsub);
    if (r != ERROR_SUCCESS) {
        free(wval);
        if (r == ERROR_FILE_NOT_FOUND) {
            if (write) {
                output_printf(s, "  \x1b[2m[INFO] %s\\%s not present — skipped.\x1b[0m\n",
                              tweak_hive_label(op->hive), op->subkey);
            }
            return OP_EVAL_NOT_APPLICABLE;
        }
        if (write && err_out && err_cap > 0) snprintf(err_out, err_cap, "RegOpenKeyExW failed (%ld).", r);
        return OP_EVAL_NOT_MATCHED;
    }

    size_t total = 0, ok_count = 0;
    LONG first_err = ERROR_SUCCESS;
    REGSAM child_access = (write ? KEY_SET_VALUE : KEY_READ) | KEY_WOW64_64KEY;
    DWORD target = apply ? (DWORD)op->apply_dword : (DWORD)op->revert_dword;

    for (DWORD idx = 0; ; ++idx) {
        wchar_t name[260];
        DWORD nlen = (DWORD)(sizeof name / sizeof name[0]);
        LONG er = RegEnumKeyExW(parent, idx, name, &nlen, NULL, NULL, NULL, NULL);
        if (er == ERROR_NO_MORE_ITEMS) break;
        total++;
        if (er != ERROR_SUCCESS) { if (!first_err) first_err = er; break; }

        HKEY child = NULL;
        LONG cr = RegOpenKeyExW(parent, name, 0, child_access, &child);
        if (cr != ERROR_SUCCESS) { if (!first_err) first_err = cr; continue; }

        if (write) {
            LONG vr = RegSetValueExW(child, wval, 0, REG_DWORD, (const BYTE *)&target, sizeof target);
            if (vr == ERROR_SUCCESS) ok_count++;
            else if (!first_err) first_err = vr;
        } else {
            DWORD v = 0, type = 0, sz = sizeof v;
            if (RegQueryValueExW(child, wval, NULL, &type, (LPBYTE)&v, &sz) == ERROR_SUCCESS &&
                type == REG_DWORD && v == op->apply_dword) {
                ok_count++;
            }
        }
        RegCloseKey(child);
    }

    RegCloseKey(parent);
    free(wval);

    if (!write) {
        if (total == 0) return OP_EVAL_NOT_APPLICABLE;
        return ok_count == total ? OP_EVAL_MATCHED : OP_EVAL_NOT_MATCHED;
    }
    if (ok_count < total) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Failed to update %zu subkey(s) (error %ld).",
                     total - ok_count, first_err);
        }
        return OP_EVAL_NOT_MATCHED;
    }
    output_printf(s, "  \x1b[2m[INFO] Updated %zu subkey(s) under %s\\%s.\x1b[0m\n",
                  ok_count, tweak_hive_label(op->hive), op->subkey);
    return OP_EVAL_MATCHED;
}

static bool firewall_rule_group_exec(const tweak_op *op, bool write, bool apply,
                                     bool *matched_out, char *err_out, size_t err_cap) {
    if (matched_out) *matched_out = false;
    if (!op || !op->subkey || !op->subkey[0]) return false;

    HRESULT hr_co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool did_coinit = SUCCEEDED(hr_co);
    if (FAILED(hr_co) && hr_co != RPC_E_CHANGED_MODE) {
        if (write && err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "CoInitializeEx failed (0x%08lX).", (unsigned long)hr_co);
        }
        return false;
    }

    INetFwPolicy2 *policy = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_INetFwPolicy2, (void **)&policy);
    if (FAILED(hr) || !policy) {
        if (write && err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Could not open Windows Firewall policy (0x%08lX).",
                     (unsigned long)hr);
        }
        if (did_coinit) CoUninitialize();
        return false;
    }

    wchar_t *wgrp = utf8_to_wide_alloc(op->subkey);
    BSTR bgrp = wgrp ? SysAllocString(wgrp) : NULL;
    free(wgrp);
    if (!bgrp) {
        INetFwPolicy2_Release(policy);
        if (did_coinit) CoUninitialize();
        if (write && err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Out of memory allocating firewall rule group.");
        }
        return false;
    }

    bool ok = false;
    if (write) {
        bool want_enable = apply ? (op->apply_dword != 0) : (op->revert_dword != 0);
        hr = INetFwPolicy2_EnableRuleGroup(policy, NET_FW_PROFILE2_ALL, bgrp,
                                           want_enable ? VARIANT_TRUE : VARIANT_FALSE);
        if (SUCCEEDED(hr)) {
            ok = true;
        } else if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Firewall EnableRuleGroup(\"%s\") failed (0x%08lX).",
                     op->value_name ? op->value_name : op->subkey, (unsigned long)hr);
        }
    } else {
        VARIANT_BOOL enabled = VARIANT_FALSE;
        hr = INetFwPolicy2_IsRuleGroupEnabled(policy, NET_FW_PROFILE2_ALL, bgrp, &enabled);
        if (SUCCEEDED(hr)) {
            bool is_enabled = (enabled != VARIANT_FALSE);
            if (matched_out) *matched_out = (is_enabled == (op->apply_dword != 0));
            ok = true;
        }
    }

    SysFreeString(bgrp);
    INetFwPolicy2_Release(policy);
    if (did_coinit) CoUninitialize();
    return ok;
}

typedef struct {
    bool valid;
    tweak_reg_hive hive;
    const char *subkey;
    HKEY hkey; /* NULL when the cached subkey could not be opened */
} reg_read_cache;

static void reg_read_cache_close(reg_read_cache *c) {
    if (!c) return;
    if (c->hkey) {
        RegCloseKey(c->hkey);
        c->hkey = NULL;
    }
    c->valid = false;
    c->subkey = NULL;
}

static HKEY reg_read_cache_open(reg_read_cache *c, tweak_reg_hive hive, const char *subkey) {
    if (!subkey) return NULL;
    if (c && c->valid && c->hive == hive && c->subkey &&
        (c->subkey == subkey || strcmp(c->subkey, subkey) == 0)) {
        return c->hkey;
    }
    if (c) reg_read_cache_close(c);

    wchar_t wsub_stack[256];
    wchar_t *wsub = utf8_to_wide_buf(subkey, wsub_stack, sizeof wsub_stack / sizeof wsub_stack[0]);
    if (!wsub) return NULL;

    HKEY h = NULL;
    LONG r = RegOpenKeyExW(hive_to_hkey(hive), wsub, 0, KEY_READ | KEY_WOW64_64KEY, &h);
    free_wide_buf(wsub, wsub_stack);
    if (r != ERROR_SUCCESS) h = NULL;

    if (c) {
        c->valid = true;
        c->hive = hive;
        c->subkey = subkey;
        c->hkey = h;
    }
    return h;
}

static op_eval_result eval_single_op(const tweak_op *op, reg_read_cache *cache) {
    if (!op) return OP_EVAL_NOT_MATCHED;

    if (op->kind == TWEAK_OP_SERVICE_START) {
        return eval_service_start_op(op) ? OP_EVAL_MATCHED : OP_EVAL_NOT_MATCHED;
    }

    if (op->kind == TWEAK_OP_REG_SUBKEYS_DWORD) {
        return visit_reg_subkeys_dword(NULL, op, false, true, NULL, 0);
    }

    if (op->kind == TWEAK_OP_FIREWALL_RULE_GROUP) {
        bool matched = false;
        return (firewall_rule_group_exec(op, false, true, &matched, NULL, 0) && matched)
            ? OP_EVAL_MATCHED : OP_EVAL_NOT_MATCHED;
    }

    if (op->kind == TWEAK_OP_POWER_HIGH_PERF) {
        static const GUID k_guid_high_perf = {
            0x8c5e7fdau, 0xe8bfu, 0x4a96u,
            { 0x9au, 0x85u, 0xa6u, 0xe2u, 0x3au, 0x8cu, 0x63u, 0x5cu }
        };
        GUID *active = NULL;
        if (PowerGetActiveScheme(NULL, &active) == ERROR_SUCCESS && active) {
            bool matched = memcmp(active, &k_guid_high_perf, sizeof(GUID)) == 0;
            LocalFree(active);
            return matched ? OP_EVAL_MATCHED : OP_EVAL_NOT_MATCHED;
        }
        return OP_EVAL_NOT_MATCHED;
    }

    HKEY h = reg_read_cache_open(cache, op->hive, op->subkey);
    if (!h) return OP_EVAL_NOT_MATCHED;

    bool matched = false;
    if (op->kind == TWEAK_OP_REG_KEY_DEFAULT_EMPTY) {
        wchar_t val[64] = { 0 };
        DWORD type = 0;
        DWORD sz = sizeof val;
        if (RegQueryValueExW(h, L"", NULL, &type, (LPBYTE)val, &sz) == ERROR_SUCCESS &&
            type == REG_SZ && val[0] == L'\0') {
            matched = true;
        }
    } else if (op->kind == TWEAK_OP_FSUTIL_LAST_ACCESS) {
        wchar_t wval_stack[128];
        wchar_t *wval = utf8_to_wide_buf(op->value_name, wval_stack, sizeof wval_stack / sizeof wval_stack[0]);
        if (wval) {
            DWORD v = 0, type = 0, sz = sizeof v;
            if (RegQueryValueExW(h, wval, NULL, &type, (LPBYTE)&v, &sz) == ERROR_SUCCESS &&
                type == REG_DWORD && (v & 1u) != 0) {
                matched = true;
            }
            free_wide_buf(wval, wval_stack);
        }
    } else if (op->kind == TWEAK_OP_REG_DWORD || op->kind == TWEAK_OP_HIBERNATE_OFF) {
        wchar_t wval_stack[128];
        wchar_t *wval = utf8_to_wide_buf(op->value_name, wval_stack, sizeof wval_stack / sizeof wval_stack[0]);
        if (wval) {
            DWORD v = 0, type = 0, sz = sizeof v;
            if (RegQueryValueExW(h, wval, NULL, &type, (LPBYTE)&v, &sz) == ERROR_SUCCESS &&
                type == REG_DWORD && v == op->apply_dword) {
                matched = true;
            }
            free_wide_buf(wval, wval_stack);
        }
    } else if (op->kind == TWEAK_OP_REG_SZ) {
        wchar_t wval_stack[128];
        wchar_t *wval = utf8_to_wide_buf(op->value_name, wval_stack, sizeof wval_stack / sizeof wval_stack[0]);
        if (wval) {
            wchar_t wbuf[256] = { 0 };
            DWORD type = 0, sz = sizeof wbuf - sizeof(wchar_t);
            if (RegQueryValueExW(h, wval, NULL, &type, (LPBYTE)wbuf, &sz) == ERROR_SUCCESS &&
                (type == REG_SZ || type == REG_EXPAND_SZ)) {
                char utf8[256] = { 0 };
                wide_to_utf8(wbuf, utf8, sizeof utf8);
                if (tweak_str_eq_ci(utf8, op->apply_sz ? op->apply_sz : "")) {
                    matched = true;
                }
            }
            free_wide_buf(wval, wval_stack);
        }
    }

    if (!cache) RegCloseKey(h);
    return matched ? OP_EVAL_MATCHED : OP_EVAL_NOT_MATCHED;
}

static tweak_state evaluate_tweak_live_cached(const tweak_def *def, reg_read_cache *cache) {
    if (!def || def->op_count == 0) return TWEAK_STATE_UNKNOWN;
    if (def->op_count == 1 && def->ops[0].kind == TWEAK_OP_TELEMETRY_TASKS) {
        return eval_telemetry_tasks_live();
    }
    size_t matched = 0;
    size_t applicable = 0;
    for (size_t i = 0; i < def->op_count; ++i) {
        op_eval_result er = eval_single_op(&def->ops[i], cache);
        if (er == OP_EVAL_NOT_APPLICABLE) continue;
        applicable++;
        if (er == OP_EVAL_MATCHED) matched++;
    }
    return tweak_eval_state(matched, applicable);
}

static tweak_state evaluate_tweak_live(const tweak_def *def) {
    reg_read_cache cache = { 0 };
    tweak_state st = evaluate_tweak_live_cached(def, &cache);
    reg_read_cache_close(&cache);
    return st;
}

static bool apply_single_op(tweak_service *s, const tweak_op *op, bool apply, char *err_out, size_t err_cap) {
    char desc[320];
    tweak_format_op_summary(op, apply, desc, sizeof desc);
    output_printf(s, "  %s %s\n", apply ? "[APPLY]" : "[REVERT]", desc);

    if (op->kind == TWEAK_OP_SERVICE_START) {
        return apply_service_start_op(s, op, apply, err_out, err_cap);
    }

    if (op->kind == TWEAK_OP_REG_SUBKEYS_DWORD) {
        return visit_reg_subkeys_dword(s, op, true, apply, err_out, err_cap) != OP_EVAL_NOT_MATCHED;
    }

    if (op->kind == TWEAK_OP_FIREWALL_RULE_GROUP) {
        return firewall_rule_group_exec(op, true, apply, NULL, err_out, err_cap);
    }

    if (op->kind == TWEAK_OP_TELEMETRY_TASKS) {
        return apply_telemetry_tasks_op(s, apply, err_out, err_cap);
    }

    if (op->kind == TWEAK_OP_FSUTIL_LAST_ACCESS) {
        const char *cmd = apply ? "fsutil.exe behavior set disablelastaccess 1"
                                : "fsutil.exe behavior set disablelastaccess 2";
        char out[256] = { 0 };
        DWORD code = 0;
        bool ok = run_hidden_capture(cmd, out, sizeof out, &code);
        if (!ok) snprintf(err_out, err_cap, "fsutil exited with code %lu.", (unsigned long)code);
        return ok;
    }

    if (op->kind == TWEAK_OP_POWER_HIGH_PERF) {
        const char *cmd = apply
            ? "powercfg.exe /setactive 8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c"
            : "powercfg.exe /setactive 381b4222-f694-41f0-9685-ff5bb260df2e";
        char out[256] = { 0 };
        DWORD code = 0;
        bool ok = run_hidden_capture(cmd, out, sizeof out, &code);
        if (!ok && apply) {
            /* Some Modern Standby laptops hide High Performance; try duplicating scheme first */
            run_hidden_capture("powercfg.exe -duplicatescheme 8c5e7fda-e8bf-4a96-9a85-a6e23a8c635c",
                               out, sizeof out, NULL);
            ok = run_hidden_capture(cmd, out, sizeof out, &code);
        }
        if (!ok) {
            snprintf(err_out, err_cap, "powercfg exited with code %lu (scheme may be unavailable on Modern Standby).",
                     (unsigned long)code);
        }
        return ok;
    }

    if (op->kind == TWEAK_OP_HIBERNATE_OFF) {
        const char *cmd = apply ? "powercfg.exe /hibernate off" : "powercfg.exe /hibernate on";
        char out[256] = { 0 };
        DWORD code = 0;
        bool ok = run_hidden_capture(cmd, out, sizeof out, &code);
        if (!ok) snprintf(err_out, err_cap, "powercfg /hibernate exited with code %lu.", (unsigned long)code);
        return ok;
    }

    HKEY root = hive_to_hkey(op->hive);

    if (op->kind == TWEAK_OP_REG_KEY_DEFAULT_EMPTY) {
        if (apply) {
            wchar_t *wsub = utf8_to_wide_alloc(op->subkey);
            if (!wsub) return false;
            HKEY h = NULL;
            LONG r = RegCreateKeyExW(root, wsub, 0, NULL, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
            free(wsub);
            if (r != ERROR_SUCCESS) {
                snprintf(err_out, err_cap, "RegCreateKeyExW failed (%ld).", r);
                return false;
            }
            const wchar_t empty[1] = { L'\0' };
            r = RegSetValueExW(h, L"", 0, REG_SZ, (const BYTE *)empty, sizeof empty);
            RegCloseKey(h);
            if (r != ERROR_SUCCESS) {
                snprintf(err_out, err_cap, "RegSetValueExW failed (%ld).", r);
                return false;
            }
            return true;
        } else {
            /* Delete parent CLSID key cleanly: trim trailing \InprocServer32 */
            char parent[256];
            snprintf(parent, sizeof parent, "%s", op->subkey);
            char *last = strrchr(parent, '\\');
            if (last) *last = '\0';
            wchar_t *wparent = utf8_to_wide_alloc(parent);
            if (!wparent) return false;
            LONG r = RegDeleteTreeW(root, wparent);
            free(wparent);
            if (r != ERROR_SUCCESS && r != ERROR_FILE_NOT_FOUND) {
                snprintf(err_out, err_cap, "RegDeleteTreeW failed (%ld).", r);
                return false;
            }
            return true;
        }
    }

    wchar_t *wsub = utf8_to_wide_alloc(op->subkey);
    wchar_t *wval = utf8_to_wide_alloc(op->value_name);
    if (!wsub || !wval) {
        free(wsub);
        free(wval);
        return false;
    }

    if (!apply && !op->has_revert_value) {
        HKEY h = NULL;
        LONG r = RegOpenKeyExW(root, wsub, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &h);
        if (r == ERROR_SUCCESS) {
            r = RegDeleteValueW(h, wval);
            RegCloseKey(h);
            if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
        } else if (r == ERROR_FILE_NOT_FOUND) {
            r = ERROR_SUCCESS;
        }
        free(wsub);
        free(wval);
        if (r != ERROR_SUCCESS) {
            snprintf(err_out, err_cap, "RegDeleteValueW failed (%ld).", r);
            return false;
        }
        return true;
    }

    HKEY h = NULL;
    LONG r = RegCreateKeyExW(root, wsub, 0, NULL, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
    free(wsub);
    if (r != ERROR_SUCCESS) {
        free(wval);
        snprintf(err_out, err_cap, "RegCreateKeyExW failed (%ld).", r);
        return false;
    }

    if (op->kind == TWEAK_OP_REG_DWORD) {
        DWORD v = apply ? (DWORD)op->apply_dword : (DWORD)op->revert_dword;
        r = RegSetValueExW(h, wval, 0, REG_DWORD, (const BYTE *)&v, sizeof v);
    } else {
        const char *str = apply ? (op->apply_sz ? op->apply_sz : "")
                                : (op->revert_sz ? op->revert_sz : "");
        wchar_t *wstr = utf8_to_wide_alloc(str);
        if (!wstr) {
            RegCloseKey(h);
            free(wval);
            return false;
        }
        r = RegSetValueExW(h, wval, 0, REG_SZ, (const BYTE *)wstr,
                           (DWORD)((wcslen(wstr) + 1) * sizeof(wchar_t)));
        free(wstr);
    }
    RegCloseKey(h);
    free(wval);
    if (r != ERROR_SUCCESS) {
        snprintf(err_out, err_cap, "RegSetValueExW failed (%ld).", r);
        return false;
    }
    return true;
}

/* ---------------- Automatic Pre-Change Backup Snapshot ---------------- */

static bool backup_file_exists(const char *path) {
    if (!path || !path[0]) return false;
    wchar_t *wpath = utf8_to_wide_alloc(path);
    if (!wpath) return false;
    DWORD attr = GetFileAttributesW(wpath);
    free(wpath);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static void record_prechange_backup(tweak_service *s, const bool *change_mask, size_t count) {
    if (!s->backup_path[0]) return;

    /* Preserve original pre-WinKit states: load existing backup if present, only insert new keys. */
    bool orig[TWEAK_MAX_ITEMS] = { 0 };
    bool have[TWEAK_MAX_ITEMS] = { 0 };

    char *existing = tweak_read_utf8_file(s->backup_path);
    if (existing) {
        yyjson_doc *doc = yyjson_read(existing, strlen(existing), 0);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            yyjson_val *tw = yyjson_is_obj(root) ? yyjson_obj_get(root, "tweaks") : NULL;
            if (yyjson_is_obj(tw)) {
                size_t idx = 0, max = 0;
                yyjson_val *k = NULL, *v = NULL;
                yyjson_obj_foreach(tw, idx, max, k, v) {
                    if (!yyjson_is_str(k) || !yyjson_is_bool(v)) continue;
                    int ti = tweak_catalog_find(yyjson_get_str(k));
                    if (ti >= 0 && (size_t)ti < TWEAK_MAX_ITEMS) {
                        orig[ti] = yyjson_get_bool(v);
                        have[ti] = true;
                    }
                }
            }
            yyjson_doc_free(doc);
        }
        free(existing);
    }

    bool updated = false;
    for (size_t i = 0; i < count; ++i) {
        if (!change_mask[i] || have[i]) continue;
        const tweak_def *def = tweak_catalog_get(i);
        if (!def) continue;
        tweak_state cur = evaluate_tweak_live(def);
        orig[i] = (cur == TWEAK_STATE_APPLIED);
        have[i] = true;
        updated = true;
    }

    if (!updated) return;

    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc) return;
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);
    yyjson_mut_obj_add_int(mdoc, root, "schema_version", 1);
    yyjson_mut_val *tw = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_val(mdoc, root, "tweaks", tw);

    for (size_t i = 0; i < count; ++i) {
        if (!have[i]) continue;
        const tweak_def *def = tweak_catalog_get(i);
        if (def) yyjson_mut_obj_add_bool(mdoc, tw, def->id, orig[i]);
    }

    char *json = yyjson_mut_write(mdoc, YYJSON_WRITE_PRETTY_TWO_SPACES, NULL);
    yyjson_mut_doc_free(mdoc);
    if (json) {
        if (tweak_write_utf8_file(s->backup_path, json)) {
            lock_svc(s);
            s->has_backup = true;
            unlock_svc(s);
            output_printf(s, "\x1b[2mSaved pre-change snapshot to %s\x1b[0m\n", s->backup_path);
        }
        free(json);
    }
}

/* ---------------- Worker Thread ---------------- */

static void run_scan(tweak_service *s) {
    size_t n = tweak_catalog_count();
    if (n > TWEAK_MAX_ITEMS) n = TWEAK_MAX_ITEMS;

    reg_read_cache cache = { 0 };
    tweak_state next[TWEAK_MAX_ITEMS];
    for (size_t i = 0; i < n; ++i) {
        next[i] = evaluate_tweak_live_cached(tweak_catalog_get(i), &cache);
    }
    reg_read_cache_close(&cache);

    bool has_bak = backup_file_exists(s->backup_path);

    lock_svc(s);
    memcpy(s->states, next, n * sizeof(tweak_state));
    s->total_count = n;
    s->scan_loaded = true;
    s->has_backup = has_bak;
    s->generation++;
    unlock_svc(s);
}

static void run_apply_batch(tweak_service *s, const bool *mask, const bool *desired,
                            bool create_rp, bool is_restore_backup, bool is_reinforce) {
    size_t n = tweak_catalog_count();
    if (n > TWEAK_MAX_ITEMS) n = TWEAK_MAX_ITEMS;
    bool is_admin = s->is_admin;

    output_printf(s, "\x1b[36m==> %s system tweaks…\x1b[0m\n",
                  is_restore_backup ? "Restoring original backup of"
                                    : (is_reinforce ? "Reinforcing active" : "Applying staged"));

    if (!is_restore_backup && !is_reinforce) {
        record_prechange_backup(s, mask, n);
    }

    if (create_rp && is_admin) {
        output_printf(s, "Creating Windows System Restore Point (WinKit System Tweaks)…\n");
        char rp_err[200] = "";
        if (winkit_create_restore_point("WinKit System Tweaks",
                                        NULL, NULL, NULL, NULL, NULL,
                                        rp_err, sizeof rp_err)) {
            output_printf(s, "\x1b[32mSystem Restore Point created.\x1b[0m\n");
        } else {
            output_printf(s, "\x1b[33mWarning: %s\x1b[0m\n",
                          rp_err[0] ? rp_err : "could not create restore point.");
        }
    }

    size_t applied_ok = 0;
    size_t reverted_ok = 0;
    size_t failed = 0;
    bool explorer_needed = false;
    bool reboot_needed = false;

    for (size_t i = 0; i < n; ++i) {
        if (!mask[i]) continue;
        const tweak_def *def = tweak_catalog_get(i);
        if (!def) continue;

        bool want = desired[i];
        if (def->needs_admin && !is_admin) {
            output_printf(s, "\x1b[33m[SKIP] %s — Administrator privileges required.\x1b[0m\n", def->name);
            failed++;
            continue;
        }

        output_printf(s, "%s: %s\n", want ? "Applying" : "Reverting", def->name);
        bool ok = true;
        char err[200] = { 0 };
        for (size_t k = 0; k < def->op_count; ++k) {
            if (!apply_single_op(s, &def->ops[k], want, err, sizeof err)) {
                ok = false;
                output_printf(s, "\x1b[31m  Error: %s\x1b[0m\n", err[0] ? err : "Registry update failed");
            }
        }

        if (ok) {
            if (want) applied_ok++;
            else reverted_ok++;
            if (def->needs_explorer_restart) explorer_needed = true;
            if (def->needs_reboot) reboot_needed = true;
        } else {
            failed++;
        }
    }

    /* Notify Windows Shell / Explorer of setting changes */
    if (applied_ok + reverted_ok > 0) {
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
        DWORD_PTR res = 0;
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                            (LPARAM)L"TraySettings", SMTO_ABORTIFHUNG, 500, &res);
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                            (LPARAM)L"Policy", SMTO_ABORTIFHUNG, 500, &res);
    }

    /* Rescan live states to confirm exact on-disk values */
    run_scan(s);

    tweak_event ev;
    memset(&ev, 0, sizeof ev);
    ev.is_restore_backup = is_restore_backup;
    ev.is_reinforce = is_reinforce;
    ev.had_errors = failed > 0;
    ev.applied_ok = applied_ok;
    ev.reverted_ok = reverted_ok;
    ev.failed_count = failed;
    ev.explorer_restart_needed = explorer_needed;
    ev.reboot_needed = reboot_needed;

    if (is_restore_backup) {
        snprintf(ev.summary, sizeof ev.summary,
                 "Restored %zu tweak%s from backup%s.",
                 applied_ok + reverted_ok, (applied_ok + reverted_ok) == 1 ? "" : "s",
                 failed > 0 ? " (some skipped/failed)" : "");
    } else if (is_reinforce) {
        snprintf(ev.summary, sizeof ev.summary,
                 "Reinforced %zu active tweak%s%s.",
                 applied_ok, applied_ok == 1 ? "" : "s",
                 failed > 0 ? " (some require Admin or failed)" : "");
    } else if (failed == 0) {
        snprintf(ev.summary, sizeof ev.summary,
                 "Updated %zu tweak%s (%zu applied, %zu reverted).",
                 applied_ok + reverted_ok, (applied_ok + reverted_ok) == 1 ? "" : "s",
                 applied_ok, reverted_ok);
    } else {
        snprintf(ev.summary, sizeof ev.summary,
                 "Updated %zu tweak%s; %zu failed/skipped (see output log).",
                 applied_ok + reverted_ok, (applied_ok + reverted_ok) == 1 ? "" : "s",
                 failed);
    }

    output_printf(s, "\x1b[32m==> %s\x1b[0m\n\n", ev.summary);
    app_log_info("Tweak: %s", ev.summary);
    winkit_history_record("Tweak", "tweak",
                          is_restore_backup ? "Restored tweak backup"
                                            : (is_reinforce ? "Reinforced active tweaks" : "Applied Windows tweaks"),
                          ev.summary,
                          is_restore_backup ? "" : "Backup saved to tweak-backup.json",
                          failed == 0);

    lock_svc(s);
    if (explorer_needed) s->explorer_restart_recommended = true;
    if (reboot_needed) s->reboot_recommended = true;
    event_push_locked(s, &ev);
    s->generation++;
    unlock_svc(s);
}

static DWORD WINAPI tweak_worker_thread(LPVOID param) {
    tweak_service *s = param;
    HRESULT hr_co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    bool did_coinit = SUCCEEDED(hr_co);

    for (;;) {
        WaitForSingleObject(s->ev_work, INFINITE);

        for (;;) {
            lock_svc(s);
            if (s->shutdown) {
                unlock_svc(s);
                if (did_coinit) CoUninitialize();
                return 0;
            }
            if (s->restore_backup_requested) {
                s->restore_backup_requested = false;
                s->apply_busy = true;
                unlock_svc(s);

                char *json = tweak_read_utf8_file(s->backup_path);
                if (json) {
                    bool mask[TWEAK_MAX_ITEMS] = { 0 };
                    bool desired[TWEAK_MAX_ITEMS] = { 0 };
                    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
                    if (doc) {
                        yyjson_val *root = yyjson_doc_get_root(doc);
                        yyjson_val *tw = yyjson_is_obj(root) ? yyjson_obj_get(root, "tweaks") : NULL;
                        if (yyjson_is_obj(tw)) {
                            size_t idx = 0, max = 0;
                            yyjson_val *k = NULL, *v = NULL;
                            yyjson_obj_foreach(tw, idx, max, k, v) {
                                if (!yyjson_is_str(k) || !yyjson_is_bool(v)) continue;
                                int ti = tweak_catalog_find(yyjson_get_str(k));
                                if (ti >= 0 && (size_t)ti < TWEAK_MAX_ITEMS) {
                                    mask[ti] = true;
                                    desired[ti] = yyjson_get_bool(v);
                                }
                            }
                        }
                        yyjson_doc_free(doc);
                    }
                    free(json);
                    run_apply_batch(s, mask, desired, false, true, false);
                }

                lock_svc(s);
                s->apply_busy = false;
                unlock_svc(s);
                continue;
            }

            if (s->reinforce_requested) {
                s->reinforce_requested = false;
                s->apply_busy = true;
                bool mask[TWEAK_MAX_ITEMS] = { 0 };
                bool desired[TWEAK_MAX_ITEMS] = { 0 };
                size_t any = 0;
                for (size_t i = 0; i < s->total_count; ++i) {
                    const tweak_def *def = tweak_catalog_get(i);
                    if (!def) continue;
                    if (s->states[i] == TWEAK_STATE_APPLIED || s->states[i] == TWEAK_STATE_PARTIAL) {
                        if (!def->needs_admin || s->is_admin) {
                            mask[i] = true;
                            desired[i] = true;
                            any++;
                        }
                    }
                }
                unlock_svc(s);

                if (any > 0) {
                    run_apply_batch(s, mask, desired, false, false, true);
                } else {
                    tweak_event ev;
                    memset(&ev, 0, sizeof ev);
                    ev.is_reinforce = true;
                    snprintf(ev.summary, sizeof ev.summary, "No active tweaks available to reinforce.");
                    lock_svc(s);
                    event_push_locked(s, &ev);
                    unlock_svc(s);
                }

                lock_svc(s);
                s->apply_busy = false;
                unlock_svc(s);
                continue;
            }

            if (s->apply_requested) {
                bool mask[TWEAK_MAX_ITEMS];
                bool desired[TWEAK_MAX_ITEMS];
                memcpy(mask, s->apply_mask, sizeof mask);
                memcpy(desired, s->apply_desired, sizeof desired);
                bool rp = s->apply_create_rp;
                s->apply_requested = false;
                s->apply_busy = true;
                unlock_svc(s);

                run_apply_batch(s, mask, desired, rp, false, false);

                lock_svc(s);
                s->apply_busy = false;
                unlock_svc(s);
                continue;
            }

            if (s->scan_requested) {
                s->scan_requested = false;
                s->scan_busy = true;
                unlock_svc(s);

                run_scan(s);

                lock_svc(s);
                s->scan_busy = false;
                unlock_svc(s);
                continue;
            }

            unlock_svc(s);
            break;
        }
    }
}

tweak_state tweak_service_evaluate_def(const tweak_def *def) {
    return evaluate_tweak_live(def);
}

bool tweak_service_apply_op(const tweak_op *op, bool apply, char *err_out, size_t err_cap) {
    if (!op) return false;
    char fallback[200] = { 0 };
    char *ebuf = (err_out && err_cap > 0) ? err_out : fallback;
    size_t ecap = (err_out && err_cap > 0) ? err_cap : sizeof fallback;
    ebuf[0] = '\0';
    return apply_single_op(NULL, op, apply, ebuf, ecap);
}

/* ---------------- Public API ---------------- */

tweak_service *tweak_service_create(const char *backup_dir) {
    tweak_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;

    InitializeCriticalSection(&s->mu);
    s->is_admin = app_is_process_elevated();
    s->total_count = tweak_catalog_count();
    if (s->total_count > TWEAK_MAX_ITEMS) s->total_count = TWEAK_MAX_ITEMS;

    if (backup_dir && backup_dir[0]) {
        size_t dlen = strlen(backup_dir);
        const char *sep = (dlen > 0 && (backup_dir[dlen - 1] == '\\' || backup_dir[dlen - 1] == '/')) ? "" : "\\";
        snprintf(s->backup_path, sizeof s->backup_path, "%s%stweak-backup.json", backup_dir, sep);
        s->has_backup = backup_file_exists(s->backup_path);
    }

    s->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_work) {
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_worker = CreateThread(NULL, 0, tweak_worker_thread, s, 0, NULL);
    if (!s->th_worker) {
        CloseHandle(s->ev_work);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }
    return s;
}

void tweak_service_destroy(tweak_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->shutdown = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
    if (svc->th_worker) {
        WaitForSingleObject(svc->th_worker, 5000);
        CloseHandle(svc->th_worker);
    }
    if (svc->ev_work) CloseHandle(svc->ev_work);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

void tweak_service_request_scan(tweak_service *svc) {
    if (!svc) return;
    lock_svc(svc);
    svc->scan_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
}

bool tweak_service_request_apply(tweak_service *svc,
                                 const bool *change_mask,
                                 const bool *desired_values,
                                 size_t count,
                                 bool create_restore_point) {
    if (!svc || !change_mask || !desired_values || count == 0) return false;
    lock_svc(svc);
    if (svc->apply_busy || svc->apply_requested) {
        unlock_svc(svc);
        return false;
    }
    memset(svc->apply_mask, 0, sizeof svc->apply_mask);
    memset(svc->apply_desired, 0, sizeof svc->apply_desired);
    size_t n = count < svc->total_count ? count : svc->total_count;
    size_t any = 0;
    for (size_t i = 0; i < n; ++i) {
        svc->apply_mask[i] = change_mask[i];
        svc->apply_desired[i] = desired_values[i];
        if (change_mask[i]) any++;
    }
    if (any == 0) {
        unlock_svc(svc);
        return false;
    }
    svc->apply_create_rp = create_restore_point;
    svc->apply_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
    return true;
}

bool tweak_service_request_restore_backup(tweak_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    if (!svc->has_backup || svc->apply_busy || svc->restore_backup_requested || svc->reinforce_requested) {
        unlock_svc(svc);
        return false;
    }
    svc->restore_backup_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
    return true;
}

bool tweak_service_request_reinforce(tweak_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    if (svc->apply_busy || svc->apply_requested || svc->restore_backup_requested || svc->reinforce_requested) {
        unlock_svc(svc);
        return false;
    }
    svc->reinforce_requested = true;
    unlock_svc(svc);
    SetEvent(svc->ev_work);
    return true;
}

bool tweak_service_restart_explorer(tweak_service *svc) {
    if (!svc) return false;
    output_printf(svc, "\x1b[36m==> Restarting Windows Explorer…\x1b[0m\n");
    DWORD code = 0;
    run_hidden_capture("taskkill.exe /F /IM explorer.exe", NULL, 0, &code);
    HINSTANCE res = ShellExecuteW(NULL, L"open", L"explorer.exe", NULL, NULL, SW_SHOWNORMAL);
    bool ok = (INT_PTR)res > 32;
    if (ok) {
        lock_svc(svc);
        svc->explorer_restart_recommended = false;
        unlock_svc(svc);
        output_printf(svc, "\x1b[32mExplorer restarted.\x1b[0m\n\n");
    } else {
        output_printf(svc, "\x1b[31mCould not relaunch explorer.exe.\x1b[0m\n\n");
    }
    return ok;
}

void tweak_service_get_status(tweak_service *svc, tweak_service_status *out) {
    if (!svc || !out) return;
    memset(out, 0, sizeof *out);
    lock_svc(svc);
    out->is_admin = svc->is_admin;
    out->scan_busy = svc->scan_busy || svc->scan_requested;
    out->scan_loaded = svc->scan_loaded;
    out->apply_busy = svc->apply_busy || svc->apply_requested ||
                      svc->restore_backup_requested || svc->reinforce_requested;
    out->has_backup = svc->has_backup;
    out->explorer_restart_recommended = svc->explorer_restart_recommended;
    out->reboot_recommended = svc->reboot_recommended;
    out->generation = svc->generation;
    out->total_count = svc->total_count;
    for (size_t i = 0; i < svc->total_count; ++i) {
        if (svc->states[i] == TWEAK_STATE_APPLIED) out->applied_count++;
        else if (svc->states[i] == TWEAK_STATE_PARTIAL) out->partial_count++;
    }
    out->has_pending_output = svc->output_len > 0;
    unlock_svc(svc);
}

bool tweak_service_is_busy(tweak_service *svc) {
    if (!svc) return false;
    lock_svc(svc);
    bool busy = svc->scan_busy || svc->scan_requested ||
                svc->apply_busy || svc->apply_requested ||
                svc->restore_backup_requested || svc->reinforce_requested ||
                svc->output_len > 0 || svc->event_count > 0;
    unlock_svc(svc);
    return busy;
}

size_t tweak_service_copy_states(tweak_service *svc, tweak_state *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->total_count < cap ? svc->total_count : cap;
    memcpy(out, svc->states, n * sizeof(tweak_state));
    unlock_svc(svc);
    return n;
}

size_t tweak_service_drain_output(tweak_service *svc, char *out, size_t cap) {
    if (!svc || !out || cap == 0) return 0;
    lock_svc(svc);
    size_t n = svc->output_len < cap ? svc->output_len : cap;
    if (n > 0) {
        size_t first = TWK_OUTPUT_RING_CAP - svc->output_head;
        if (first > n) first = n;
        memcpy(out, svc->output_buf + svc->output_head, first);
        if (n > first) memcpy(out + first, svc->output_buf, n - first);
        svc->output_head = (svc->output_head + n) % TWK_OUTPUT_RING_CAP;
        svc->output_len -= n;
    }
    unlock_svc(svc);
    return n;
}

bool tweak_service_pop_event(tweak_service *svc, tweak_event *out) {
    if (!svc || !out) return false;
    lock_svc(svc);
    if (svc->event_count == 0) {
        unlock_svc(svc);
        return false;
    }
    *out = svc->events[svc->event_head];
    svc->event_head = (svc->event_head + 1) % TWK_EVENT_CAP;
    svc->event_count--;
    unlock_svc(svc);
    return true;
}
