#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include "winkit_common.h"
#include "platform.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

/* ---------------- Case-insensitive ASCII string helpers ---------------- */

bool winkit_str_eq_ci(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool winkit_str_contains_ci(const char *haystack, const char *needle) {
    if (!needle || !needle[0]) return true;
    if (!haystack || !haystack[0]) return false;
    for (; *haystack; ++haystack) {
        const char *a = haystack;
        const char *b = needle;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            ++a;
            ++b;
        }
        if (*b == '\0') return true;
    }
    return false;
}

int winkit_str_cmp_ci(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return ca - cb;
        ++a;
        ++b;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

bool winkit_str_starts_with_ci(const char *text, const char *prefix) {
    if (!text || !prefix) return false;
    while (*prefix) {
        if (!*text || tolower((unsigned char)*text) != tolower((unsigned char)*prefix))
            return false;
        ++text;
        ++prefix;
    }
    return true;
}

bool winkit_str_ends_with_ci(const char *text, const char *suffix) {
    if (!text || !suffix) return false;
    size_t sl = strlen(text);
    size_t pl = strlen(suffix);
    if (pl > sl) return false;
    return winkit_str_eq_ci(text + (sl - pl), suffix);
}

/* ---------------- Byte size formatting ---------------- */

void winkit_format_bytes(uint64_t bytes, winkit_bytes_style style, char *out, size_t cap) {
    if (!out || cap == 0) return;

    if (style == WINKIT_BYTES_DECIMAL_DISK) {
        if (bytes == 0) {
            snprintf(out, cap, "\xE2\x80\x94");
            return;
        }
        double b = (double)bytes;
        if (b >= 1e12) {
            snprintf(out, cap, "%.2f TB", b / 1e12);
        } else if (b >= 1e9) {
            snprintf(out, cap, "%.0f GB", b / 1e9);
        } else if (b >= 1e6) {
            snprintf(out, cap, "%.0f MB", b / 1e6);
        } else {
            winkit_format_bytes(bytes, WINKIT_BYTES_EXACT_WHOLE, out, cap);
        }
        return;
    }

    if (style == WINKIT_BYTES_DASH_ZERO) {
        if (bytes == 0) {
            snprintf(out, cap, "\xE2\x80\x94");
        } else if (bytes < 1024ULL) {
            snprintf(out, cap, "%llu B", (unsigned long long)bytes);
        } else if (bytes < 1024ULL * 1024ULL) {
            snprintf(out, cap, "%.1f KB", (double)bytes / 1024.0);
        } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
            snprintf(out, cap, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
        } else if (bytes < 1024ULL * 1024ULL * 1024ULL * 1024ULL) {
            snprintf(out, cap, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
        } else {
            snprintf(out, cap, "%.2f TB", (double)bytes / (1024.0 * 1024.0 * 1024.0 * 1024.0));
        }
        return;
    }

    if (style == WINKIT_BYTES_EXACT_WHOLE) {
        if (bytes == 0) {
            snprintf(out, cap, "0 B");
            return;
        }
        const double kib = 1024.0;
        const double mib = kib * 1024.0;
        const double gib = mib * 1024.0;
        const double tib = gib * 1024.0;
        double b = (double)bytes;
        if (b >= tib) {
            snprintf(out, cap, "%.2f TB", b / tib);
        } else if (b >= gib) {
            snprintf(out, cap, "%.1f GB", b / gib);
        } else if (b >= mib) {
            if (bytes % (1024ULL * 1024ULL) == 0 && bytes < 1024ULL * 1024ULL * 1024ULL) {
                snprintf(out, cap, "%llu MB", (unsigned long long)(bytes / (1024ULL * 1024ULL)));
            } else {
                snprintf(out, cap, "%.1f MB", b / mib);
            }
        } else if (b >= kib) {
            if (bytes % 1024ULL == 0) {
                snprintf(out, cap, "%llu KB", (unsigned long long)(bytes / 1024ULL));
            } else {
                snprintf(out, cap, "%.1f KB", b / kib);
            }
        } else {
            snprintf(out, cap, "%llu B", (unsigned long long)bytes);
        }
        return;
    }

    /* WINKIT_BYTES_DEFAULT */
    static const char *const units[] = { "B", "KB", "MB", "GB", "TB" };
    double val = (double)bytes;
    int unit = 0;
    while (val >= 1024.0 && unit < 4) {
        val /= 1024.0;
        unit++;
    }
    if (unit == 0) {
        snprintf(out, cap, "%llu B", (unsigned long long)bytes);
    } else if (val >= 100.0) {
        snprintf(out, cap, "%.0f %s", val, units[unit]);
    } else {
        snprintf(out, cap, "%.1f %s", val, units[unit]);
    }
}

bool winkit_format_badge_bytes(uint64_t bytes, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    if (bytes < 1024ULL * 1024ULL) return false;
    double mb = (double)bytes / (1024.0 * 1024.0);
    if (mb >= 1024.0) {
        snprintf(out, cap, "%.1f GB", mb / 1024.0);
    } else if (mb >= 100.0) {
        snprintf(out, cap, "%.0f MB", mb);
    } else {
        snprintf(out, cap, "%.1f MB", mb);
    }
    return true;
}

/* ---------------- Windows System Restore Point helper ---------------- */

bool winkit_build_restore_point_cmd(const char *description, char *out, size_t cap) {
    if (!description || !description[0] || !out || cap == 0) return false;
    out[0] = '\0';

    size_t len = 0;
    for (const char *p = description; *p; ++p, ++len) {
        unsigned char c = (unsigned char)*p;
        if (len >= 96) return false;
        /* Allow clean ASCII label characters only; prevent PowerShell/cmd injection. */
        bool ok = isalnum(c) || c == ' ' || c == '-' || c == '_' || c == '.' ||
                  c == '(' || c == ')';
        if (!ok) return false;
    }

    int n = snprintf(out, cap,
                     "powershell.exe -NoProfile -NonInteractive -Command "
                     "\"Checkpoint-Computer -Description '%s' -RestorePointType MODIFY_SETTINGS\"",
                     description);
    if (n <= 0 || (size_t)n >= cap) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static void set_err_msg(char *err, size_t err_cap, const char *msg) {
    if (!err || err_cap == 0) return;
    snprintf(err, err_cap, "%s", msg ? msg : "");
}

bool winkit_create_restore_point(const char *description,
                                 winkit_output_cb on_output,
                                 winkit_cancel_cb should_cancel,
                                 void *user,
                                 bool *cancelled_out,
                                 int *exit_code_out,
                                 char *err, size_t err_cap) {
    if (cancelled_out) *cancelled_out = false;
    if (exit_code_out) *exit_code_out = -1;
    set_err_msg(err, err_cap, "");

    if (!app_is_process_elevated()) {
        set_err_msg(err, err_cap, "Administrator privileges required to create a restore point.");
        return false;
    }

    char cmd_utf8[512];
    if (!winkit_build_restore_point_cmd(description, cmd_utf8, sizeof cmd_utf8)) {
        set_err_msg(err, err_cap, "Invalid restore point description.");
        return false;
    }

    wchar_t wcmd[512];
    int wn = MultiByteToWideChar(CP_UTF8, 0, cmd_utf8, -1,
                                 wcmd, (int)(sizeof wcmd / sizeof wcmd[0]));
    if (wn <= 0 || (size_t)wn > sizeof wcmd / sizeof wcmd[0]) {
        set_err_msg(err, err_cap, "Could not encode restore point command.");
        return false;
    }

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;

    HANDLE read_pipe = NULL, write_pipe = NULL;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        set_err_msg(err, err_cap, "Could not create pipe for restore point process.");
        return false;
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;

    BOOL started = CreateProcessW(NULL, wcmd, NULL, NULL, TRUE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(write_pipe);
    if (!started) {
        CloseHandle(read_pipe);
        set_err_msg(err, err_cap, "Could not start PowerShell to create a restore point.");
        return false;
    }

    bool cancelled = false;
    char buf[1024];
    for (;;) {
        DWORD avail = 0;
        while (PeekNamedPipe(read_pipe, NULL, 0, NULL, &avail, NULL) && avail > 0) {
            DWORD to_read = avail > sizeof buf ? (DWORD)sizeof buf : avail;
            DWORD got = 0;
            if (!ReadFile(read_pipe, buf, to_read, &got, NULL) || got == 0) break;
            if (on_output) on_output(buf, (size_t)got, user);
        }

        if (should_cancel && should_cancel(user)) {
            cancelled = true;
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 1500);
            break;
        }

        DWORD wait = WaitForSingleObject(pi.hProcess, 50);
        if (wait == WAIT_OBJECT_0) {
            /* Drain any remaining pipe output after process exit. */
            while (PeekNamedPipe(read_pipe, NULL, 0, NULL, &avail, NULL) && avail > 0) {
                DWORD to_read = avail > sizeof buf ? (DWORD)sizeof buf : avail;
                DWORD got = 0;
                if (!ReadFile(read_pipe, buf, to_read, &got, NULL) || got == 0) break;
                if (on_output) on_output(buf, (size_t)got, user);
            }
            break;
        }
        if (wait != WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 1000);
            break;
        }
    }

    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(read_pipe);

    if (cancelled_out) *cancelled_out = cancelled;
    if (exit_code_out) *exit_code_out = (int)code;

    if (cancelled) {
        set_err_msg(err, err_cap, "Restore point creation cancelled.");
        return false;
    }
    if (code != 0) {
        set_err_msg(err, err_cap,
                    "Could not create restore point (may be disabled or created within 24h).");
        return false;
    }
    return true;
}
