#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include "activation_model.h"
#include "winkit_common.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void trim_copy(const char *src, size_t len, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    if (!src || len == 0) {
        dst[0] = '\0';
        return;
    }
    size_t a = 0;
    while (a < len && isspace((unsigned char)src[a])) a++;
    size_t b = len;
    while (b > a && isspace((unsigned char)src[b - 1])) b--;
    size_t n = b - a;
    if (n >= cap) n = cap - 1;
    if (n > 0) memmove(dst, src + a, n);
    dst[n] = '\0';
}

const char *activation_license_status_label(activation_license_status st) {
    switch (st) {
    case ACTIVATION_LICENSE_LICENSED:       return "Licensed";
    case ACTIVATION_LICENSE_UNLICENSED:     return "Unlicensed";
    case ACTIVATION_LICENSE_OOB_GRACE:      return "Initial Grace";
    case ACTIVATION_LICENSE_OOT_GRACE:      return "Out-of-Tolerance Grace";
    case ACTIVATION_LICENSE_NON_GENUINE:    return "Non-Genuine Grace";
    case ACTIVATION_LICENSE_NOTIFICATION:   return "Notification";
    case ACTIVATION_LICENSE_EXTENDED_GRACE: return "Extended Grace";
    default:                                return "Unknown";
    }
}

static void normalize_script_input(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw) return;
    trim_copy(raw, strlen(raw), out, cap);
    size_t len = strlen(out);
    if (len >= 2 && out[0] == '"' && out[len - 1] == '"') {
        memmove(out, out + 1, len - 2);
        out[len - 2] = '\0';
        trim_copy(out, strlen(out), out, cap);
    }
}

static bool is_valid_https_url(const char *s) {
    if (!s || !winkit_str_starts_with_ci(s, "https://")) return false;
    const char *p = s + 8; /* after "https://" */
    if (!*p) return false;

    const char *host_start = p;
    const char *colon = NULL;
    while (*p && *p != '/' && *p != '?' && *p != '#') {
        unsigned char c = (unsigned char)*p;
        if (c == ':') {
            if (colon) return false;
            colon = p;
        } else if (!colon) {
            if (!(isalnum(c) || c == '.' || c == '-')) return false;
        } else {
            if (!isdigit(c)) return false;
        }
        p++;
    }

    size_t host_len = (size_t)((colon ? colon : p) - host_start);
    if (host_len == 0) return false;
    if (host_start[0] == '.' || host_start[0] == '-' ||
        host_start[host_len - 1] == '.' || host_start[host_len - 1] == '-') {
        return false;
    }
    for (size_t i = 1; i < host_len; ++i) {
        if (host_start[i] == '.' && host_start[i - 1] == '.') return false;
    }
    if (colon) {
        size_t port_len = (size_t)(p - (colon + 1));
        if (port_len == 0 || port_len > 5) return false;
        unsigned long port = strtoul(colon + 1, NULL, 10);
        if (port == 0 || port > 65535) return false;
    }

    for (; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7F) return false;
        if (c == '\'' || c == '"' || c == '\\' || c == '`' ||
            c == '$' || c == ';' || c == '|' || c == '<' || c == '>' ||
            c == '(' || c == ')' || c == '{' || c == '}' || c == '^') {
            return false;
        }
    }
    return true;
}

activation_script_kind activation_detect_script_kind(const char *path) {
    if (!path || !path[0]) return ACTIVATION_SCRIPT_NONE;

    char clean[1024];
    normalize_script_input(path, clean, sizeof clean);
    if (!clean[0]) return ACTIVATION_SCRIPT_NONE;

    if (winkit_str_starts_with_ci(clean, "https://")) {
        return is_valid_https_url(clean) ? ACTIVATION_SCRIPT_URL : ACTIVATION_SCRIPT_NONE;
    }
    if (strstr(clean, "://") != NULL) {
        return ACTIVATION_SCRIPT_NONE;
    }

    size_t len = strlen(clean);
    if (len < 4) return ACTIVATION_SCRIPT_NONE;

    char ext[8] = { 0 };
    size_t start = len - 4;
    for (size_t i = 0; i < 4; ++i) {
        ext[i] = (char)tolower((unsigned char)clean[start + i]);
    }
    ext[4] = '\0';

    if (strcmp(ext, ".ps1") == 0) return ACTIVATION_SCRIPT_PS1;
    if (strcmp(ext, ".cmd") == 0 || strcmp(ext, ".bat") == 0) return ACTIVATION_SCRIPT_CMD;
    if (strcmp(ext, ".vbs") == 0) return ACTIVATION_SCRIPT_VBS;
    return ACTIVATION_SCRIPT_NONE;
}

const char *activation_script_kind_label(activation_script_kind kind) {
    switch (kind) {
    case ACTIVATION_SCRIPT_PS1: return "PowerShell (.ps1)";
    case ACTIVATION_SCRIPT_CMD: return "Batch / CMD (.cmd/.bat)";
    case ACTIVATION_SCRIPT_VBS: return "VBScript (.vbs)";
    case ACTIVATION_SCRIPT_URL: return "PowerShell URL (HTTPS)";
    default:                    return "Unsupported";
    }
}

static activation_license_status parse_license_status_text(const char *val) {
    if (!val || !val[0]) return ACTIVATION_LICENSE_UNKNOWN;
    if (winkit_str_eq_ci(val, "Licensed")) return ACTIVATION_LICENSE_LICENSED;
    if (winkit_str_eq_ci(val, "Unlicensed")) return ACTIVATION_LICENSE_UNLICENSED;
    if (winkit_str_contains_ci(val, "Out-of-Box") || winkit_str_contains_ci(val, "Initial grace"))
        return ACTIVATION_LICENSE_OOB_GRACE;
    if (winkit_str_contains_ci(val, "Out-of-Tolerance"))
        return ACTIVATION_LICENSE_OOT_GRACE;
    if (winkit_str_contains_ci(val, "Non-Genuine"))
        return ACTIVATION_LICENSE_NON_GENUINE;
    if (winkit_str_contains_ci(val, "Extended grace"))
        return ACTIVATION_LICENSE_EXTENDED_GRACE;
    if (winkit_str_contains_ci(val, "Notification"))
        return ACTIVATION_LICENSE_NOTIFICATION;
    if (winkit_str_contains_ci(val, "Unlicensed"))
        return ACTIVATION_LICENSE_UNLICENSED;
    if (winkit_str_contains_ci(val, "Licensed"))
        return ACTIVATION_LICENSE_LICENSED;
    return ACTIVATION_LICENSE_UNKNOWN;
}

static void extract_channel_from_description(const char *desc, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!desc || !desc[0]) return;
    const char *comma = strrchr(desc, ',');
    const char *part = comma ? (comma + 1) : desc;
    while (*part && isspace((unsigned char)*part)) part++;
    size_t len = strlen(part);
    while (len > 0 && isspace((unsigned char)part[len - 1])) len--;
    /* Strip trailing " channel" suffix if present */
    if (len > 8 && winkit_str_ends_with_ci(part, " channel")) {
        len -= 8;
        while (len > 0 && isspace((unsigned char)part[len - 1])) len--;
    }
    trim_copy(part, len, out, cap);
}

bool activation_parse_slmgr_dli(const char *text, activation_status_info *out) {
    if (!out) return false;
    char saved_exp[sizeof out->expiration_text];
    bool saved_has_oem = out->has_oem_key;
    char saved_oem[sizeof out->oem_product_key];
    snprintf(saved_exp, sizeof saved_exp, "%s", out->expiration_text);
    snprintf(saved_oem, sizeof saved_oem, "%s", out->oem_product_key);

    memset(out, 0, sizeof *out);
    out->queried = true;
    snprintf(out->expiration_text, sizeof out->expiration_text, "%s", saved_exp);
    out->has_oem_key = saved_has_oem;
    snprintf(out->oem_product_key, sizeof out->oem_product_key, "%s", saved_oem);

    if (!text || !text[0]) return false;

    const char *p = text;
    while (*p) {
        const char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') eol++;
        size_t llen = (size_t)(eol - p);

        const char *colon = memchr(p, ':', llen);
        if (colon) {
            char key[64];
            char val[256];
            trim_copy(p, (size_t)(colon - p), key, sizeof key);
            trim_copy(colon + 1, llen - (size_t)(colon - p) - 1, val, sizeof val);

            if (winkit_str_eq_ci(key, "Name") && val[0]) {
                snprintf(out->product_name, sizeof out->product_name, "%s", val);
                out->found = true;
            } else if (winkit_str_eq_ci(key, "Description") && val[0]) {
                snprintf(out->description, sizeof out->description, "%s", val);
                extract_channel_from_description(val, out->channel, sizeof out->channel);
                out->found = true;
            } else if (winkit_str_eq_ci(key, "Partial Product Key") && val[0]) {
                snprintf(out->partial_key, sizeof out->partial_key, "%s", val);
                out->found = true;
            } else if (winkit_str_eq_ci(key, "Product Key Channel") && val[0] && !out->channel[0]) {
                snprintf(out->channel, sizeof out->channel, "%s", val);
                out->found = true;
            } else if (winkit_str_eq_ci(key, "License Status") && val[0]) {
                snprintf(out->status_text, sizeof out->status_text, "%s", val);
                out->status = parse_license_status_text(val);
                out->found = true;
            }
        }

        p = eol;
        while (*p == '\r' || *p == '\n') p++;
    }

    if (out->found && !out->status_text[0]) {
        snprintf(out->status_text, sizeof out->status_text, "%s",
                 activation_license_status_label(out->status));
    }
    return out->found;
}

bool activation_parse_slmgr_dlv(const char *text,
                                activation_details_info *details_out,
                                activation_status_info *status_out) {
    bool status_ok = false;
    if (status_out) {
        status_ok = activation_parse_slmgr_dli(text, status_out);
    }
    if (!details_out) return status_ok;

    memset(details_out, 0, sizeof *details_out);
    details_out->loaded = true;
    if (!text || !text[0]) return status_ok;

    size_t raw_len = 0;
    const char *p = text;
    while (*p) {
        const char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') eol++;

        char line[384];
        trim_copy(p, (size_t)(eol - p), line, sizeof line);
        if (line[0] &&
            !winkit_str_starts_with_ci(line, "Microsoft (R) Windows Script Host") &&
            !winkit_str_starts_with_ci(line, "Copyright (C) Microsoft Corporation")) {
            size_t l = strlen(line);
            if (raw_len > 0 && raw_len + 1 < sizeof details_out->raw_text) {
                details_out->raw_text[raw_len++] = '\n';
            }
            if (raw_len + 1 < sizeof details_out->raw_text) {
                size_t avail = sizeof details_out->raw_text - 1 - raw_len;
                size_t copy = l < avail ? l : avail;
                memcpy(details_out->raw_text + raw_len, line, copy);
                raw_len += copy;
                details_out->raw_text[raw_len] = '\0';
            }

            if (details_out->count < ACTIVATION_MAX_DETAIL_ENTRIES) {
                activation_detail_entry *e = &details_out->entries[details_out->count];
                const char *colon = strchr(line, ':');
                bool is_url_line = winkit_str_starts_with_ci(line, "http://") ||
                                   winkit_str_starts_with_ci(line, "https://");
                if (colon && !is_url_line && colon > line) {
                    trim_copy(line, (size_t)(colon - line), e->key, sizeof e->key);
                    trim_copy(colon + 1, strlen(colon + 1), e->value, sizeof e->value);
                } else {
                    e->key[0] = '\0';
                    snprintf(e->value, sizeof e->value, "%s", line);
                }
                if (e->key[0] || e->value[0]) {
                    details_out->count++;
                }
            }
        }

        p = eol;
        while (*p == '\r' || *p == '\n') p++;
    }

    return details_out->count > 0 || status_ok;
}

bool activation_parse_slmgr_xpr(const char *text, activation_status_info *out) {
    if (!out) return false;
    out->expiration_text[0] = '\0';
    if (!text || !text[0]) return false;

    const char *p = text;
    char candidate[sizeof out->expiration_text] = { 0 };
    while (*p) {
        const char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') eol++;
        char line[256];
        trim_copy(p, (size_t)(eol - p), line, sizeof line);
        if (line[0] &&
            !winkit_str_starts_with_ci(line, "Windows(R)") &&
            !winkit_str_starts_with_ci(line, "Microsoft (R)")) {
            /* Prefer explicit activation / expiration / grace messages */
            if (winkit_str_contains_ci(line, "activated") ||
                winkit_str_contains_ci(line, "expire") ||
                winkit_str_contains_ci(line, "grace") ||
                winkit_str_contains_ci(line, "notification") ||
                winkit_str_contains_ci(line, "unlicensed") ||
                !candidate[0]) {
                snprintf(candidate, sizeof candidate, "%s", line);
            }
        }
        p = eol;
        while (*p == '\r' || *p == '\n') p++;
    }

    if (candidate[0]) {
        snprintf(out->expiration_text, sizeof out->expiration_text, "%s", candidate);
        return true;
    }
    return false;
}

bool activation_validate_product_key(const char *raw, char *normalized_out, size_t cap) {
    if (normalized_out && cap > 0) normalized_out[0] = '\0';
    if (!raw || !raw[0]) return false;

    char chars[25];
    size_t count = 0;
    for (const char *p = raw; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c == '-' || isspace(c)) continue;
        if (!isalnum(c)) return false;
        if (count >= 25) return false;
        chars[count++] = (char)toupper(c);
    }
    if (count != 25) return false;

    if (normalized_out) {
        if (cap < 30) return false; /* 25 + 4 hyphens + NUL */
        size_t o = 0;
        for (size_t i = 0; i < 25; ++i) {
            if (i > 0 && (i % 5) == 0) normalized_out[o++] = '-';
            normalized_out[o++] = chars[i];
        }
        normalized_out[o] = '\0';
    }
    return true;
}

bool activation_mask_product_key(const char *raw, char *masked_out, size_t cap) {
    if (!masked_out || cap == 0) return false;
    masked_out[0] = '\0';
    if (cap < 30) return false;

    char norm[32];
    if (!activation_validate_product_key(raw, norm, sizeof norm)) return false;

    snprintf(masked_out, cap, "XXXXX-XXXXX-XXXXX-XXXXX-%s", norm + 24);
    return true;
}

static bool has_forbidden_script_chars(const char *s, bool for_cmd) {
    for (const char *p = s; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7F || c == '"') return true;
        if (for_cmd && (c == '&' || c == '|' || c == '<' || c == '>' || c == '^' || c == '%' || c == '!')) {
            return true;
        }
    }
    return false;
}

bool activation_build_script_command(const char *script_path,
                                     char *cmd_out, size_t cmd_cap,
                                     char *err_out, size_t err_cap) {
    if (cmd_out && cmd_cap > 0) cmd_out[0] = '\0';
    if (err_out && err_cap > 0) err_out[0] = '\0';

    if (!script_path || !cmd_out || cmd_cap == 0) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "No script path provided.");
        return false;
    }

    char clean[1024];
    normalize_script_input(script_path, clean, sizeof clean);

    if (!clean[0]) {
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Enter an HTTPS script URL or select a local script file.");
        return false;
    }

    if (winkit_str_starts_with_ci(clean, "https://")) {
        if (!is_valid_https_url(clean)) {
            if (err_out && err_cap > 0) {
                snprintf(err_out, err_cap, "Enter a valid HTTPS script URL without quotes or shell characters.");
            }
            return false;
        }
        int n = snprintf(cmd_out, cmd_cap,
                         "powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "
                         "\"$ProgressPreference = 'SilentlyContinue'; "
                         "[Net.ServicePointManager]::SecurityProtocol = "
                         "[Net.ServicePointManager]::SecurityProtocol -bor 3072; "
                         "Invoke-RestMethod -UseBasicParsing -ErrorAction Stop -Uri '%s' | Invoke-Expression\"",
                         clean);
        if (n <= 0 || (size_t)n >= cmd_cap) {
            cmd_out[0] = '\0';
            if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Script URL is too long.");
            return false;
        }
        return true;
    }

    /* Reject insecure or non-HTTPS URL schemes (http://, ftp://, file://, etc.). */
    if (strstr(clean, "://") != NULL) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Only HTTPS script URLs (https://...) or local files (.ps1, .cmd, .bat, .vbs) are supported.");
        }
        return false;
    }

    activation_script_kind kind = activation_detect_script_kind(clean);
    if (kind == ACTIVATION_SCRIPT_NONE) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Unsupported script target. Enter an https:// URL or a .ps1, .cmd, .bat, or .vbs file.");
        }
        return false;
    }

    if (has_forbidden_script_chars(clean, kind == ACTIVATION_SCRIPT_CMD)) {
        if (err_out && err_cap > 0) {
            snprintf(err_out, err_cap, "Script path contains unsupported control or shell characters.");
        }
        return false;
    }

    int n = -1;
    switch (kind) {
    case ACTIVATION_SCRIPT_PS1:
        n = snprintf(cmd_out, cmd_cap,
                     "powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"%s\"",
                     clean);
        break;
    case ACTIVATION_SCRIPT_CMD:
        n = snprintf(cmd_out, cmd_cap,
                     "cmd.exe /d /c call \"%s\"",
                     clean);
        break;
    case ACTIVATION_SCRIPT_VBS:
        n = snprintf(cmd_out, cmd_cap,
                     "cscript.exe //nologo \"%s\"",
                     clean);
        break;
    default:
        break;
    }

    if (n <= 0 || (size_t)n >= cmd_cap) {
        cmd_out[0] = '\0';
        if (err_out && err_cap > 0) snprintf(err_out, err_cap, "Script path is too long.");
        return false;
    }
    return true;
}

bool activation_build_slmgr_command(const char *args, char *cmd_out, size_t cmd_cap) {
    if (!cmd_out || cmd_cap == 0) return false;
    cmd_out[0] = '\0';
    if (!args || !args[0]) return false;

    /* Reject shell metacharacters or control characters in arguments */
    for (const char *p = args; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7F || c == '"' || c == '&' || c == '|' ||
            c == ';' || c == '<' || c == '>' || c == '^' || c == '`') {
            return false;
        }
    }

    wchar_t sysdir_w[MAX_PATH];
    char sysdir[MAX_PATH * 3] = "C:\\Windows\\System32";
    UINT slen = GetSystemDirectoryW(sysdir_w, MAX_PATH);
    if (slen > 0 && slen < MAX_PATH) {
        int u8 = WideCharToMultiByte(CP_UTF8, 0, sysdir_w, (int)slen,
                                     sysdir, (int)sizeof sysdir - 1, NULL, NULL);
        if (u8 > 0) sysdir[u8] = '\0';
    }

    int n = snprintf(cmd_out, cmd_cap,
                     "cscript.exe //nologo \"%s\\slmgr.vbs\" %s",
                     sysdir, args);
    if (n <= 0 || (size_t)n >= cmd_cap) {
        cmd_out[0] = '\0';
        return false;
    }
    return true;
}

/* ---------------- Process Output Decoder ---------------- */

static bool looks_like_utf16le(const uint8_t *raw, size_t len) {
    if (!raw || len < 2) return false;
    if (raw[0] == 0xFF && raw[1] == 0xFE) return true;
    if ((len & 1u) != 0 && len < 4) return false;

    size_t pairs = len / 2;
    size_t sample = pairs > 64 ? 64 : pairs;
    size_t ascii_wide = 0;
    size_t nul_odd = 0;
    for (size_t i = 0; i < sample; ++i) {
        uint8_t lo = raw[i * 2];
        uint8_t hi = raw[i * 2 + 1];
        if (hi == 0x00) {
            nul_odd++;
            if ((lo >= 0x20 && lo <= 0x7E) || lo == '\r' || lo == '\n' || lo == '\t') {
                ascii_wide++;
            }
        }
    }
    return sample >= 2 && nul_odd * 2 >= sample && ascii_wide >= 1;
}

static bool is_valid_utf8(const uint8_t *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        uint8_t c = s[i];
        if (c < 0x80) {
            i++;
        } else if ((c & 0xE0) == 0xC0) {
            if (i + 1 >= len || (s[i + 1] & 0xC0) != 0x80 || c < 0xC2) return false;
            i += 2;
        } else if ((c & 0xF0) == 0xE0) {
            if (i + 2 >= len || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80) return false;
            i += 3;
        } else if ((c & 0xF8) == 0xF0) {
            if (i + 3 >= len || (s[i + 1] & 0xC0) != 0x80 || (s[i + 2] & 0xC0) != 0x80 ||
                (s[i + 3] & 0xC0) != 0x80 || c > 0xF4) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

size_t activation_decode_process_output(const uint8_t *raw, size_t raw_len,
                                        char *out, size_t out_cap) {
    if (!out || out_cap == 0) return 0;
    out[0] = '\0';
    if (!raw || raw_len == 0) return 0;

    char temp_stack[4096];
    char *decoded = temp_stack;
    size_t decoded_len = 0;
    bool heap_alloc = false;

    if (looks_like_utf16le(raw, raw_len)) {
        size_t offset = (raw_len >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) ? 2 : 0;
        int wchars = (int)((raw_len - offset) / 2);
        if (wchars > 0) {
            int need = WideCharToMultiByte(CP_UTF8, 0,
                                           (const wchar_t *)(raw + offset), wchars,
                                           NULL, 0, NULL, NULL);
            if (need > 0) {
                if ((size_t)need >= sizeof temp_stack) {
                    decoded = malloc((size_t)need + 1);
                    if (!decoded) return 0;
                    heap_alloc = true;
                }
                int got = WideCharToMultiByte(CP_UTF8, 0,
                                              (const wchar_t *)(raw + offset), wchars,
                                              decoded, need, NULL, NULL);
                if (got > 0) {
                    decoded[got] = '\0';
                    decoded_len = (size_t)got;
                }
            }
        }
    } else if (is_valid_utf8(raw, raw_len)) {
        size_t offset = (raw_len >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) ? 3 : 0;
        size_t src_len = raw_len - offset;
        if (src_len >= sizeof temp_stack) {
            decoded = malloc(src_len + 1);
            if (!decoded) return 0;
            heap_alloc = true;
        }
        for (size_t i = offset; i < raw_len; ++i) {
            if (raw[i] != '\0') decoded[decoded_len++] = (char)raw[i];
        }
        decoded[decoded_len] = '\0';
    } else {
        /* Fallback: decode Windows console OEM code page to UTF-8 */
        int wneed = MultiByteToWideChar(CP_OEMCP, 0, (const char *)raw, (int)raw_len, NULL, 0);
        if (wneed > 0) {
            wchar_t *wbuf = malloc((size_t)wneed * sizeof(wchar_t));
            if (wbuf) {
                int wgot = MultiByteToWideChar(CP_OEMCP, 0, (const char *)raw, (int)raw_len, wbuf, wneed);
                if (wgot > 0) {
                    int need = WideCharToMultiByte(CP_UTF8, 0, wbuf, wgot, NULL, 0, NULL, NULL);
                    if (need > 0) {
                        if ((size_t)need >= sizeof temp_stack) {
                            decoded = malloc((size_t)need + 1);
                            if (!decoded) {
                                free(wbuf);
                                return 0;
                            }
                            heap_alloc = true;
                        }
                        int got = WideCharToMultiByte(CP_UTF8, 0, wbuf, wgot, decoded, need, NULL, NULL);
                        if (got > 0) {
                            decoded[got] = '\0';
                            decoded_len = (size_t)got;
                        }
                    }
                }
                free(wbuf);
            }
        }
    }

    size_t o = 0;
    for (size_t i = 0; i < decoded_len && o + 1 < out_cap; ++i) {
        char c = decoded[i];
        if (c == '\r') {
            if (i + 1 < decoded_len && decoded[i + 1] == '\n') continue;
            if (o > 0 && out[o - 1] != '\n') out[o++] = '\n';
        } else {
            out[o++] = c;
        }
    }
    out[o] = '\0';

    if (heap_alloc) free(decoded);
    return o;
}
