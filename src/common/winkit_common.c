#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0A00
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include "winkit_common.h"
#include "platform.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <bcrypt.h>
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable: 4201)
#endif
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>
#include <mscat.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#ifndef CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBEDDED
#define CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBEDDED (1u << 10)
#endif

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

/* ---------------- Native CNG cryptographic hashing ---------------- */

const char *winkit_hash_alg_name(winkit_hash_alg alg) {
    switch (alg) {
    case WINKIT_HASH_MD5:    return "MD5";
    case WINKIT_HASH_SHA1:   return "SHA-1";
    case WINKIT_HASH_SHA256: return "SHA-256";
    case WINKIT_HASH_SHA512: return "SHA-512";
    default:                 return "Unknown";
    }
}

static LPCWSTR hash_alg_bcrypt_id(winkit_hash_alg alg) {
    switch (alg) {
    case WINKIT_HASH_MD5:    return BCRYPT_MD5_ALGORITHM;
    case WINKIT_HASH_SHA1:   return BCRYPT_SHA1_ALGORITHM;
    case WINKIT_HASH_SHA256: return BCRYPT_SHA256_ALGORITHM;
    case WINKIT_HASH_SHA512: return BCRYPT_SHA512_ALGORITHM;
    default:                 return NULL;
    }
}

static bool bytes_to_lower_hex(const uint8_t *bytes, size_t len, char *out, size_t cap) {
    static const char k_hex[] = "0123456789abcdef";
    if (!bytes || !out || cap < len * 2 + 1) return false;
    for (size_t i = 0; i < len; ++i) {
        out[i * 2]     = k_hex[(bytes[i] >> 4) & 0x0F];
        out[i * 2 + 1] = k_hex[bytes[i] & 0x0F];
    }
    out[len * 2] = '\0';
    return true;
}

bool winkit_hash_buffer(const void *data, size_t len, winkit_hash_alg alg,
                        char *hex_out, size_t hex_cap) {
    if (!hex_out || hex_cap == 0) return false;
    hex_out[0] = '\0';
    LPCWSTR alg_id = hash_alg_bcrypt_id(alg);
    if (!alg_id) return false;

    BCRYPT_ALG_HANDLE h_alg = NULL;
    BCRYPT_HASH_HANDLE h_hash = NULL;
    uint8_t *hash_obj = NULL;
    uint8_t digest[64];
    bool ok = false;

    if (BCryptOpenAlgorithmProvider(&h_alg, alg_id, NULL, 0) != 0) goto cleanup;

    DWORD obj_len = 0, digest_len = 0, cb_data = 0;
    if (BCryptGetProperty(h_alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len, sizeof obj_len, &cb_data, 0) != 0)
        goto cleanup;
    if (BCryptGetProperty(h_alg, BCRYPT_HASH_LENGTH, (PUCHAR)&digest_len, sizeof digest_len, &cb_data, 0) != 0)
        goto cleanup;
    if (digest_len == 0 || digest_len > sizeof digest) goto cleanup;

    hash_obj = malloc(obj_len);
    if (!hash_obj) goto cleanup;

    if (BCryptCreateHash(h_alg, &h_hash, hash_obj, obj_len, NULL, 0, 0) != 0) goto cleanup;
    if (data && len > 0) {
        const uint8_t *p = (const uint8_t *)data;
        size_t rem = len;
        while (rem > 0) {
            ULONG chunk = (rem > 0x40000000u) ? 0x40000000u : (ULONG)rem;
            if (BCryptHashData(h_hash, (PUCHAR)p, chunk, 0) != 0) goto cleanup;
            p += chunk;
            rem -= chunk;
        }
    }
    if (BCryptFinishHash(h_hash, digest, digest_len, 0) != 0) goto cleanup;
    ok = bytes_to_lower_hex(digest, (size_t)digest_len, hex_out, hex_cap);

cleanup:
    if (h_hash) BCryptDestroyHash(h_hash);
    if (hash_obj) free(hash_obj);
    if (h_alg) BCryptCloseAlgorithmProvider(h_alg, 0);
    return ok;
}

bool winkit_hash_file(const char *path_utf8, winkit_hash_alg alg,
                      char *hex_out, size_t hex_cap,
                      winkit_cancel_cb should_cancel, void *user,
                      float *progress_out,
                      char *err, size_t err_cap) {
    if (hex_out && hex_cap > 0) hex_out[0] = '\0';
    if (progress_out) *progress_out = 0.0f;
    set_err_msg(err, err_cap, "");

    if (!path_utf8 || !path_utf8[0] || !hex_out || hex_cap == 0) {
        set_err_msg(err, err_cap, "Invalid file path or output buffer.");
        return false;
    }
    LPCWSTR alg_id = hash_alg_bcrypt_id(alg);
    if (!alg_id) {
        set_err_msg(err, err_cap, "Unsupported hash algorithm.");
        return false;
    }

    wchar_t wpath[4096];
    if (MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, wpath, 4096) <= 0) {
        set_err_msg(err, err_cap, "Could not encode file path.");
        return false;
    }

    HANDLE h_file = CreateFileW(wpath, GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h_file == INVALID_HANDLE_VALUE) {
        set_err_msg(err, err_cap, "Could not open file for reading.");
        return false;
    }

    LARGE_INTEGER fsz;
    fsz.QuadPart = 0;
    GetFileSizeEx(h_file, &fsz);
    uint64_t total_bytes = (fsz.QuadPart > 0) ? (uint64_t)fsz.QuadPart : 0;

    BCRYPT_ALG_HANDLE h_alg = NULL;
    BCRYPT_HASH_HANDLE h_hash = NULL;
    uint8_t *hash_obj = NULL;
    uint8_t *io_buf = NULL;
    uint8_t digest[64];
    bool ok = false;

    if (BCryptOpenAlgorithmProvider(&h_alg, alg_id, NULL, 0) != 0) {
        set_err_msg(err, err_cap, "Could not initialize Windows CNG hash provider.");
        goto cleanup;
    }

    DWORD obj_len = 0, digest_len = 0, cb_data = 0;
    if (BCryptGetProperty(h_alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len, sizeof obj_len, &cb_data, 0) != 0 ||
        BCryptGetProperty(h_alg, BCRYPT_HASH_LENGTH, (PUCHAR)&digest_len, sizeof digest_len, &cb_data, 0) != 0 ||
        digest_len == 0 || digest_len > sizeof digest) {
        set_err_msg(err, err_cap, "Could not query CNG algorithm properties.");
        goto cleanup;
    }

    hash_obj = malloc(obj_len);
    io_buf = malloc(262144u);
    if (!hash_obj || !io_buf) {
        set_err_msg(err, err_cap, "Out of memory allocating hash buffers.");
        goto cleanup;
    }

    if (BCryptCreateHash(h_alg, &h_hash, hash_obj, obj_len, NULL, 0, 0) != 0) {
        set_err_msg(err, err_cap, "Could not create CNG hash handle.");
        goto cleanup;
    }

    uint64_t done_bytes = 0;
    for (;;) {
        if (should_cancel && should_cancel(user)) {
            set_err_msg(err, err_cap, "Hashing cancelled.");
            goto cleanup;
        }
        DWORD got = 0;
        if (!ReadFile(h_file, io_buf, 262144u, &got, NULL)) {
            set_err_msg(err, err_cap, "Error reading file during hashing.");
            goto cleanup;
        }
        if (got == 0) break;
        if (BCryptHashData(h_hash, io_buf, got, 0) != 0) {
            set_err_msg(err, err_cap, "Error updating CNG hash.");
            goto cleanup;
        }
        done_bytes += got;
        if (progress_out && total_bytes > 0) {
            float p = (float)((double)done_bytes / (double)total_bytes);
            if (p > 1.0f) p = 1.0f;
            *progress_out = p;
        }
    }

    if (BCryptFinishHash(h_hash, digest, digest_len, 0) != 0) {
        set_err_msg(err, err_cap, "Error finalizing CNG hash.");
        goto cleanup;
    }

    if (!bytes_to_lower_hex(digest, (size_t)digest_len, hex_out, hex_cap)) {
        set_err_msg(err, err_cap, "Hash output buffer too small.");
        goto cleanup;
    }
    if (progress_out) *progress_out = 1.0f;
    ok = true;

cleanup:
    if (h_hash) BCryptDestroyHash(h_hash);
    if (io_buf) free(io_buf);
    if (hash_obj) free(hash_obj);
    if (h_alg) BCryptCloseAlgorithmProvider(h_alg, 0);
    CloseHandle(h_file);
    return ok;
}

/* ---------------- Authenticode digital signature verification ---------------- */

const char *winkit_sig_status_label(winkit_sig_status status) {
    switch (status) {
    case WINKIT_SIG_SIGNED_VALID: return "Signed";
    case WINKIT_SIG_UNSIGNED:     return "Unsigned";
    case WINKIT_SIG_INVALID:      return "Invalid";
    case WINKIT_SIG_NOT_FOUND:    return "Missing";
    default:                      return "Unknown";
    }
}

static void extract_signer_from_file_w(const wchar_t *wpath, char *signer_out, size_t signer_cap) {
    if (!wpath || !signer_out || signer_cap == 0) return;
    signer_out[0] = '\0';

    HCERTSTORE h_store = NULL;
    HCRYPTMSG h_msg = NULL;
    DWORD encoding = 0, content_type = 0, format_type = 0;

    if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, wpath,
                          CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBEDDED,
                          CERT_QUERY_FORMAT_FLAG_BINARY, 0,
                          &encoding, &content_type, &format_type,
                          &h_store, &h_msg, NULL)) {
        return;
    }

    DWORD signer_info_size = 0;
    if (CryptMsgGetParam(h_msg, CMSG_SIGNER_INFO_PARAM, 0, NULL, &signer_info_size) && signer_info_size > 0) {
        CMSG_SIGNER_INFO *signer_info = malloc(signer_info_size);
        if (signer_info) {
            if (CryptMsgGetParam(h_msg, CMSG_SIGNER_INFO_PARAM, 0, signer_info, &signer_info_size)) {
                CERT_INFO ci;
                memset(&ci, 0, sizeof ci);
                ci.Issuer = signer_info->Issuer;
                ci.SerialNumber = signer_info->SerialNumber;
                PCCERT_CONTEXT cert = CertFindCertificateInStore(
                    h_store, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0,
                    CERT_FIND_SUBJECT_CERT, &ci, NULL);
                if (cert) {
                    wchar_t wname[256] = { 0 };
                    if (CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, wname, 256) > 1) {
                        WideCharToMultiByte(CP_UTF8, 0, wname, -1, signer_out, (int)signer_cap, NULL, NULL);
                        signer_out[signer_cap - 1] = '\0';
                    }
                    CertFreeCertificateContext(cert);
                }
            }
            free(signer_info);
        }
    }

    if (h_store) CertCloseStore(h_store, 0);
    if (h_msg) CryptMsgClose(h_msg);
}

winkit_sig_status winkit_verify_file_signature(const char *path_utf8,
                                               char *signer_out, size_t signer_cap) {
    if (signer_out && signer_cap > 0) signer_out[0] = '\0';
    if (!path_utf8 || !path_utf8[0]) return WINKIT_SIG_NOT_FOUND;

    wchar_t wpath[4096];
    if (MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, wpath, 4096) <= 0)
        return WINKIT_SIG_UNKNOWN;

    DWORD attrs = GetFileAttributesW(wpath);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY))
        return WINKIT_SIG_NOT_FOUND;

    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_FILE_INFO file_info;
    memset(&file_info, 0, sizeof file_info);
    file_info.cbStruct = sizeof file_info;
    file_info.pcwszFilePath = wpath;

    WINTRUST_DATA wt;
    memset(&wt, 0, sizeof wt);
    wt.cbStruct = sizeof wt;
    wt.dwUIChoice = WTD_UI_NONE;
    wt.fdwRevocationChecks = WTD_REVOKE_NONE;
    wt.dwUnionChoice = WTD_CHOICE_FILE;
    wt.pFile = &file_info;
    wt.dwStateAction = WTD_STATEACTION_VERIFY;
    wt.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;

    LONG status = WinVerifyTrust(NULL, &action, &wt);
    wt.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(NULL, &action, &wt);

    if (status == ERROR_SUCCESS) {
        extract_signer_from_file_w(wpath, signer_out, signer_cap);
        return WINKIT_SIG_SIGNED_VALID;
    }

    /* Fallback: check Windows system catalogs (many inbox OS binaries are catalog-signed). */
    if (status == TRUST_E_NOSIGNATURE) {
        HCATADMIN h_cat_admin = NULL;
        if (CryptCATAdminAcquireContext2(&h_cat_admin, NULL, BCRYPT_SHA256_ALGORITHM, NULL, 0) ||
            CryptCATAdminAcquireContext(&h_cat_admin, NULL, 0)) {
            HANDLE h_file = CreateFileW(wpath, GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h_file != INVALID_HANDLE_VALUE) {
                DWORD hash_len = 0;
                CryptCATAdminCalcHashFromFileHandle2(h_cat_admin, h_file, &hash_len, NULL, 0);
                if (hash_len > 0 && hash_len <= 128) {
                    BYTE hash_buf[128];
                    if (CryptCATAdminCalcHashFromFileHandle2(h_cat_admin, h_file, &hash_len, hash_buf, 0)) {
                        HCATINFO h_cat = CryptCATAdminEnumCatalogFromHash(h_cat_admin, hash_buf, hash_len, 0, NULL);
                        if (h_cat) {
                            CATALOG_INFO cat_info;
                            memset(&cat_info, 0, sizeof cat_info);
                            cat_info.cbStruct = sizeof cat_info;
                            if (CryptCATCatalogInfoFromContext(h_cat, &cat_info, 0)) {
                                wchar_t tag[257];
                                for (DWORD i = 0; i < hash_len && i < 128; ++i) {
                                    static const wchar_t k_wh[] = L"0123456789ABCDEF";
                                    tag[i * 2]     = k_wh[(hash_buf[i] >> 4) & 0x0F];
                                    tag[i * 2 + 1] = k_wh[hash_buf[i] & 0x0F];
                                }
                                tag[hash_len * 2] = L'\0';

                                WINTRUST_CATALOG_INFO wci;
                                memset(&wci, 0, sizeof wci);
                                wci.cbStruct = sizeof wci;
                                wci.pcwszCatalogFilePath = cat_info.wszCatalogFile;
                                wci.pcwszMemberFilePath = wpath;
                                wci.pcwszMemberTag = tag;
                                wci.pbCalculatedFileHash = hash_buf;
                                wci.cbCalculatedFileHash = hash_len;

                                WINTRUST_DATA cat_wt;
                                memset(&cat_wt, 0, sizeof cat_wt);
                                cat_wt.cbStruct = sizeof cat_wt;
                                cat_wt.dwUIChoice = WTD_UI_NONE;
                                cat_wt.fdwRevocationChecks = WTD_REVOKE_NONE;
                                cat_wt.dwUnionChoice = WTD_CHOICE_CATALOG;
                                cat_wt.pCatalog = &wci;
                                cat_wt.dwStateAction = WTD_STATEACTION_VERIFY;
                                cat_wt.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;

                                LONG cat_status = WinVerifyTrust(NULL, &action, &cat_wt);
                                cat_wt.dwStateAction = WTD_STATEACTION_CLOSE;
                                WinVerifyTrust(NULL, &action, &cat_wt);

                                if (cat_status == ERROR_SUCCESS) {
                                    extract_signer_from_file_w(cat_info.wszCatalogFile, signer_out, signer_cap);
                                    if (signer_out && signer_cap > 0 && !signer_out[0]) {
                                        snprintf(signer_out, signer_cap, "Microsoft Windows (Catalog)");
                                    }
                                    CryptCATAdminReleaseCatalogContext(h_cat_admin, h_cat, 0);
                                    CloseHandle(h_file);
                                    CryptCATAdminReleaseContext(h_cat_admin, 0);
                                    return WINKIT_SIG_SIGNED_VALID;
                                }
                            }
                            CryptCATAdminReleaseCatalogContext(h_cat_admin, h_cat, 0);
                        }
                    }
                }
                CloseHandle(h_file);
            }
            CryptCATAdminReleaseContext(h_cat_admin, 0);
        }
        return WINKIT_SIG_UNSIGNED;
    }

    extract_signer_from_file_w(wpath, signer_out, signer_cap);
    return WINKIT_SIG_INVALID;
}

/* ---------------- System state & ACPI OEM key helpers ---------------- */

bool winkit_is_reboot_pending(char *reason_out, size_t reason_cap) {
    if (reason_out && reason_cap > 0) reason_out[0] = '\0';

    HKEY h = NULL;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Component Based Servicing\\RebootPending",
                      0, KEY_READ | KEY_WOW64_64KEY, &h) == ERROR_SUCCESS) {
        RegCloseKey(h);
        if (reason_out && reason_cap > 0)
            snprintf(reason_out, reason_cap, "Component Based Servicing update pending");
        return true;
    }
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WindowsUpdate\\Auto Update\\RebootRequired",
                      0, KEY_READ | KEY_WOW64_64KEY, &h) == ERROR_SUCCESS) {
        RegCloseKey(h);
        if (reason_out && reason_cap > 0)
            snprintf(reason_out, reason_cap, "Windows Update restart required");
        return true;
    }
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Control\\Session Manager",
                      0, KEY_READ | KEY_WOW64_64KEY, &h) == ERROR_SUCCESS) {
        DWORD type = 0, cb = 0;
        LONG rc = RegQueryValueExW(h, L"PendingFileRenameOperations", NULL, &type, NULL, &cb);
        RegCloseKey(h);
        if (rc == ERROR_SUCCESS && type == REG_MULTI_SZ && cb > sizeof(wchar_t) * 2) {
            if (reason_out && reason_cap > 0)
                snprintf(reason_out, reason_cap, "Pending file rename operations");
            return true;
        }
    }
    return false;
}

bool winkit_parse_msdm_table(const uint8_t *buf, size_t len, char *key_out, size_t key_cap) {
    if (key_out && key_cap > 0) key_out[0] = '\0';
    if (!buf || !key_out || key_cap < 30) return false;
    /* Standard ACPI MSDM table header is 36 bytes + 20 bytes SLS header = 56 bytes,
     * followed by the 29-byte ASCII product key ("XXXXX-XXXXX-XXXXX-XXXXX-XXXXX"). */
    if (len < 56 + 29) return false;
    if (memcmp(buf, "MSDM", 4) != 0) return false;

    uint32_t data_len = (uint32_t)buf[52] |
                        ((uint32_t)buf[53] << 8) |
                        ((uint32_t)buf[54] << 16) |
                        ((uint32_t)buf[55] << 24);
    if (data_len < 29 || 56 + (size_t)data_len > len) {
        /* Fallback: accept standard 29-byte key at offset 56 if table length allows. */
        data_len = 29;
    }
    if (data_len > 64) data_len = 29;

    char candidate[65];
    size_t n = 0;
    for (size_t i = 0; i < data_len && n < sizeof candidate - 1; ++i) {
        uint8_t c = buf[56 + i];
        if (c == 0) break;
        if (c < 0x20 || c > 0x7E) return false;
        candidate[n++] = (char)c;
    }
    candidate[n] = '\0';

    /* Validate XXXXX-XXXXX-XXXXX-XXXXX-XXXXX pattern (29 chars). */
    if (n != 29) return false;
    for (size_t i = 0; i < 29; ++i) {
        if (i == 5 || i == 11 || i == 17 || i == 23) {
            if (candidate[i] != '-') return false;
        } else {
            if (!isalnum((unsigned char)candidate[i])) return false;
        }
    }

    snprintf(key_out, key_cap, "%s", candidate);
    return true;
}

bool winkit_read_oem_product_key(char *key_out, size_t key_cap) {
    if (key_out && key_cap > 0) key_out[0] = '\0';
    if (!key_out || key_cap < 30) return false;

    const DWORD sig_acpi = (DWORD)'ACPI';
    const DWORD tbl_msdm = (DWORD)('M' | ('S' << 8) | ('D' << 16) | ('M' << 24));
    UINT need = GetSystemFirmwareTable(sig_acpi, tbl_msdm, NULL, 0);
    if (need < 85 || need > 4096) return false;

    uint8_t *buf = malloc(need);
    if (!buf) return false;
    UINT got = GetSystemFirmwareTable(sig_acpi, tbl_msdm, buf, need);
    bool ok = (got >= 85) && winkit_parse_msdm_table(buf, got, key_out, key_cap);
    free(buf);
    return ok;
}
