#define COBJMACROS
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include "app_icons.h"
#include "app_config.h"
#include "app_log.h"
#include "winget_parser.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <winhttp.h>
#include <yyjson.h>

enum {
    ICON_TEX_SIZE = 48,
    ICON_RGBA_BYTES = ICON_TEX_SIZE * ICON_TEX_SIZE * 4,
    ICON_CACHE_CAP = 1024,
    ICON_SLOT_HASH_CAP = 2048,
    ICON_MAX_UPLOADS_PER_FRAME = 24,
    ICON_REMOTE_WORKERS = 4,
    ICON_HTTP_MAX_BYTES = 512 * 1024,
    ICON_URL_MAX = 1024,
    ICON_MISS_TTL_HOURS = 24,
};

typedef enum {
    ICON_STATE_EMPTY = 0,
    ICON_STATE_PENDING_LOCAL,
    ICON_STATE_PENDING_REMOTE,
    ICON_STATE_RESOLVING_REMOTE,
    ICON_STATE_DECODED,
    ICON_STATE_UPLOADING,
    ICON_STATE_READY,
    ICON_STATE_NONE,
} icon_slot_state;

typedef struct {
    char pkg_id[WINGET_ID_MAX];
    char name[WINGET_NAME_MAX];
    char version[WINGET_VERSION_MAX];
    char source[WINGET_SOURCE_MAX];
    char homepage_url[256];
    icon_slot_state state;
    bool allow_remote;
    bool from_local;
    bool retry_local;
    uint64_t priority;
    uint8_t *rgba;
    cui_texture tex;
} icon_slot;

typedef enum {
    LOCAL_SRC_ARP = 0,
    LOCAL_SRC_MSI,
    LOCAL_SRC_MSIX,
    LOCAL_SRC_LNK,
} local_source_kind;

typedef struct {
    local_source_kind kind;
    char key[160];       /* ARP subkey or MSIX package full name */
    char norm_name[160]; /* Normalized lowercase display name */
    uint32_t norm_hash;
    uint32_t stripped_hash;
    wchar_t path[MAX_PATH];
    wchar_t alt_dir[MAX_PATH];
    int icon_index;
} local_icon_entry;

typedef struct {
    app_icon_cache *cache;
    int worker_index;
} remote_worker_ctx;

struct app_icon_cache {
    CRITICAL_SECTION mu;
    bool screenshot_mode;
    bool shutdown;
    bool index_dirty;
    bool index_built;
    bool local_busy;
    bool remote_started;
    int remote_active;
    uint32_t decoded_count;
    uint64_t priority_clock;

    app_icons_wakeup_fn wakeup_fn;
    void *wakeup_user;

    HANDLE ev_local;
    HANDLE th_local;
    HANDLE ev_remote;
    HANDLE th_remote[ICON_REMOTE_WORKERS];
    remote_worker_ctx remote_ctx[ICON_REMOTE_WORKERS];
    HINTERNET remote_reqs[ICON_REMOTE_WORKERS];

    wchar_t cache_dir[MAX_PATH];
    bool has_cache_dir;

    local_icon_entry *local_entries;
    size_t local_count;
    size_t local_cap;

    icon_slot slots[ICON_CACHE_CAP];
    size_t slot_count;
    uint16_t slot_hash[ICON_SLOT_HASH_CAP]; /* 0 = empty, otherwise slot_index + 1 */
};

static void lock_cache(app_icon_cache *c) { EnterCriticalSection(&c->mu); }
static void unlock_cache(app_icon_cache *c) { LeaveCriticalSection(&c->mu); }

static void notify_icon_wakeup(app_icon_cache *c) {
    if (!c) return;
    app_icons_wakeup_fn fn = NULL;
    void *user = NULL;
    lock_cache(c);
    if (!c->shutdown) {
        fn = c->wakeup_fn;
        user = c->wakeup_user;
    }
    unlock_cache(c);
    if (fn) fn(user);
}

static void close_worker_http_req(app_icon_cache *c, int worker_idx) {
    if (!c || worker_idx < 0 || worker_idx >= ICON_REMOTE_WORKERS) return;
    HINTERNET req = NULL;
    lock_cache(c);
    req = c->remote_reqs[worker_idx];
    c->remote_reqs[worker_idx] = NULL;
    unlock_cache(c);
    if (req) WinHttpCloseHandle(req);
}

/* ---------------- Pure normalization & parsing helpers ---------------- */

static bool is_version_like_token(const char *tok, size_t len) {
    if (len == 0) return false;
    size_t i = 0;
    if ((tok[0] == 'v' || tok[0] == 'V') && len >= 2 && isdigit((unsigned char)tok[1])) {
        i = 1;
    }
    if (!isdigit((unsigned char)tok[i])) return false;
    bool has_dot = false;
    bool all_digits = true;
    for (; i < len; ++i) {
        char c = tok[i];
        if (c == '.') {
            has_dot = true;
            all_digits = false;
        } else if (!isdigit((unsigned char)c) && c != '-' && c != '+') {
            return false;
        }
    }
    return has_dot || (all_digits && len >= 4);
}

static bool is_arch_or_edition_tail(const char *tok, size_t len) {
    static const char *const k_tails[] = {
        "x64", "x86", "arm64", "64-bit", "32-bit", "64bit", "32bit",
        "win64", "win32", "full", "lite", "edition", "preview", "user",
    };
    for (size_t i = 0; i < sizeof k_tails / sizeof k_tails[0]; ++i) {
        if (strlen(k_tails[i]) == len && _strnicmp(tok, k_tails[i], len) == 0) return true;
    }
    return false;
}

void app_icons_normalize_name(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!raw || !raw[0]) return;

    char tmp[256];
    size_t n = 0;
    int paren_depth = 0;
    bool prev_space = true;

    for (const char *p = raw; *p && n + 1 < sizeof tmp; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c == '(' || c == '[') {
            ++paren_depth;
            continue;
        }
        if (c == ')' || c == ']') {
            if (paren_depth > 0) --paren_depth;
            continue;
        }
        if (paren_depth > 0) continue;

        /* Skip UTF-8 trademark/registered symbols (®, ™, ©). */
        if (c == 0xC2 && ((unsigned char)p[1] == 0xAE || (unsigned char)p[1] == 0xA9)) {
            ++p;
            continue;
        }
        if (c == 0xE2 && (unsigned char)p[1] == 0x84 && (unsigned char)p[2] == 0xA2) {
            p += 2;
            continue;
        }

        if (isspace(c)) {
            if (!prev_space) {
                tmp[n++] = ' ';
                prev_space = true;
            }
        } else {
            tmp[n++] = (char)tolower(c);
            prev_space = false;
        }
    }
    while (n > 0 && tmp[n - 1] == ' ') --n;
    tmp[n] = '\0';

    /* Strip trailing version numbers, dash separators, and arch/edition tags while keeping >= 1 word. */
    for (;;) {
        if (n == 0) break;
        size_t end = n;
        while (end > 0 && tmp[end - 1] == ' ') --end;
        size_t start = end;
        while (start > 0 && tmp[start - 1] != ' ') --start;
        if (start == 0) break; /* Always preserve the first token (e.g. "7-zip"). */

        const char *tok = tmp + start;
        size_t tlen = end - start;
        if ((tlen == 1 && tok[0] == '-') ||
            is_version_like_token(tok, tlen) ||
            is_arch_or_edition_tail(tok, tlen)) {
            n = start;
            while (n > 0 && tmp[n - 1] == ' ') --n;
            tmp[n] = '\0';
            continue;
        }
        break;
    }

    snprintf(out, cap, "%s", tmp);
}

bool app_icons_parse_icon_location(const char *raw, char *path_out, size_t path_cap, int *index_out) {
    if (path_out && path_cap > 0) path_out[0] = '\0';
    if (index_out) *index_out = 0;
    if (!raw || !path_out || path_cap == 0) return false;

    while (*raw == ' ' || *raw == '\t') ++raw;
    if (!*raw) return false;

    const char *end = raw + strlen(raw);
    while (end > raw && (end[-1] == ' ' || end[-1] == '\t')) --end;

    int idx = 0;
    const char *comma = NULL;
    /* Only consider a trailing ",<integer>" outside quotes. */
    bool in_quotes = false;
    for (const char *p = raw; p < end; ++p) {
        if (*p == '"') in_quotes = !in_quotes;
        else if (*p == ',' && !in_quotes) comma = p;
    }
    if (comma) {
        const char *num = comma + 1;
        while (num < end && (*num == ' ' || *num == '\t')) ++num;
        const char *p = num;
        if (p < end && (*p == '-' || *p == '+')) ++p;
        bool valid_int = (p < end);
        while (p < end) {
            if (!isdigit((unsigned char)*p)) {
                valid_int = false;
                break;
            }
            ++p;
        }
        if (valid_int) {
            idx = atoi(num);
            end = comma;
            while (end > raw && (end[-1] == ' ' || end[-1] == '\t')) --end;
        }
    }

    if (end - raw >= 2 && raw[0] == '"' && end[-1] == '"') {
        ++raw;
        --end;
    }
    while (raw < end && (*raw == ' ' || *raw == '\t')) ++raw;
    while (end > raw && (end[-1] == ' ' || end[-1] == '\t')) --end;

    size_t len = (size_t)(end - raw);
    if (len == 0 || len >= path_cap) return false;
    memcpy(path_out, raw, len);
    path_out[len] = '\0';
    if (index_out) *index_out = idx;
    return true;
}

static bool extract_xml_attr(const char *xml, const char *attr_name, char *out, size_t cap) {
    char needle[64];
    snprintf(needle, sizeof needle, "%s=\"", attr_name);
    const char *p = strstr(xml, needle);
    if (!p) return false;
    p += strlen(needle);
    const char *end = strchr(p, '"');
    if (!end || end == p) return false;
    size_t len = (size_t)(end - p);
    if (len >= cap) return false;
    memcpy(out, p, len);
    out[len] = '\0';
    return true;
}

bool app_icons_extract_manifest_logo(const char *xml, char *rel_path_out, size_t cap) {
    if (!xml || !rel_path_out || cap == 0) return false;
    rel_path_out[0] = '\0';

    if (extract_xml_attr(xml, "Square44x44Logo", rel_path_out, cap)) return true;
    if (extract_xml_attr(xml, "Square150x150Logo", rel_path_out, cap)) return true;

    const char *open = strstr(xml, "<Logo>");
    if (!open) return false;
    open += 6;
    const char *close = strstr(open, "</Logo>");
    if (!close || close == open) return false;
    while (open < close && isspace((unsigned char)*open)) ++open;
    while (close > open && isspace((unsigned char)close[-1])) --close;
    size_t len = (size_t)(close - open);
    if (len == 0 || len >= cap) return false;
    memcpy(rel_path_out, open, len);
    rel_path_out[len] = '\0';
    return true;
}

static bool has_utf8_ellipsis(const char *s) {
    if (!s) return false;
    return strstr(s, "\xe2\x80\xa6") != NULL;
}

static bool is_safe_url_path_seg(const char *s) {
    if (!s || !s[0]) return false;
    if (strcmp(s, ".") == 0 || strcmp(s, "..") == 0) return false;
    if (strstr(s, "..") != NULL) return false;
    if (has_utf8_ellipsis(s)) return false;
    for (const char *p = s; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20u || c == 0x7Fu || c == '/' || c == '\\' || c == '?' || c == '#') {
            return false;
        }
    }
    return true;
}

static bool append_str(char *out, size_t cap, size_t *pos, const char *s) {
    size_t len = strlen(s);
    if (*pos + len + 1 > cap) return false;
    memcpy(out + *pos, s, len);
    *pos += len;
    out[*pos] = '\0';
    return true;
}

static bool append_pct_encoded(char *out, size_t cap, size_t *pos, const char *s, bool allow_path_plus_at) {
    static const char k_hex[] = "0123456789ABCDEF";
    for (const char *p = s; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        bool safe = isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~' ||
                    (allow_path_plus_at && (c == '+' || c == '@'));
        if (safe) {
            if (*pos + 2 > cap) return false;
            out[(*pos)++] = (char)c;
            out[*pos] = '\0';
        } else {
            if (*pos + 4 > cap) return false;
            out[(*pos)++] = '%';
            out[(*pos)++] = k_hex[(c >> 4) & 0xFu];
            out[(*pos)++] = k_hex[c & 0xFu];
            out[*pos] = '\0';
        }
    }
    return true;
}

bool app_icons_is_msstore_id(const char *pkg_id, const char *source) {
    if (!pkg_id || !pkg_id[0]) return false;
    size_t len = strlen(pkg_id);
    for (size_t i = 0; i < len; ++i) {
        if (!isalnum((unsigned char)pkg_id[i])) return false;
    }
    if (source && source[0]) {
        return winget_str_eq_ci(source, "msstore");
    }
    if (len < 12 || len > 14) return false;
    if (pkg_id[0] == '9') return true;
    if ((pkg_id[0] == 'X' || pkg_id[0] == 'x') &&
        (pkg_id[1] == 'P' || pkg_id[1] == 'p')) {
        return true;
    }
    return false;
}

bool app_icons_build_winget_manifest_url(const char *pkg_id, const char *version,
                                         const char *locale, char *out, size_t cap) {
    if (out && cap > 0) out[0] = '\0';
    if (!pkg_id || !pkg_id[0] || !version || !version[0] || !out || cap == 0) return false;
    if (winget_str_eq_ci(version, "Unknown")) return false;
    if (_strnicmp(pkg_id, "ARP\\", 4) == 0 || _strnicmp(pkg_id, "MSIX\\", 5) == 0) return false;
    if (!isalnum((unsigned char)pkg_id[0])) return false;
    if (!is_safe_url_path_seg(pkg_id) || !is_safe_url_path_seg(version)) return false;
    if (strchr(pkg_id, ' ') != NULL) return false;

    /* Must have at least Publisher.Package with non-empty dot-separated segments. */
    const char *first_dot = strchr(pkg_id, '.');
    if (!first_dot || first_dot == pkg_id || first_dot[1] == '\0') return false;
    for (const char *p = pkg_id; *p; ++p) {
        if (*p == '.' && (p[1] == '.' || p[1] == '\0')) return false;
    }

    if (locale && locale[0]) {
        for (const char *p = locale; *p; ++p) {
            unsigned char c = (unsigned char)*p;
            if (!(isalnum(c) || c == '-' || c == '_')) return false;
        }
    }

    size_t pos = 0;
    char bucket[3] = { (char)tolower((unsigned char)pkg_id[0]), '/', '\0' };
    if (!append_str(out, cap, &pos,
                    "https://raw.githubusercontent.com/microsoft/winget-pkgs/master/manifests/")) {
        return false;
    }
    if (!append_str(out, cap, &pos, bucket)) return false;

    const char *seg = pkg_id;
    while (*seg) {
        const char *dot = strchr(seg, '.');
        size_t slen = dot ? (size_t)(dot - seg) : strlen(seg);
        if (slen == 0 || slen >= 128) return false;
        char part[128];
        memcpy(part, seg, slen);
        part[slen] = '\0';
        if (!append_pct_encoded(out, cap, &pos, part, true)) return false;
        if (!append_str(out, cap, &pos, "/")) return false;
        if (!dot) break;
        seg = dot + 1;
    }

    if (!append_pct_encoded(out, cap, &pos, version, true)) return false;
    if (!append_str(out, cap, &pos, "/")) return false;
    if (!append_pct_encoded(out, cap, &pos, pkg_id, true)) return false;
    if (locale && locale[0]) {
        if (!append_str(out, cap, &pos, ".locale.")) return false;
        if (!append_str(out, cap, &pos, locale)) return false;
    }
    if (!append_str(out, cap, &pos, ".yaml")) return false;
    return true;
}

bool app_icons_extract_yaml_field(const char *yaml, const char *key, char *out, size_t cap) {
    if (out && cap > 0) out[0] = '\0';
    if (!yaml || !key || !key[0] || !out || cap == 0) return false;

    /* Skip optional UTF-8 BOM at start of document. */
    if ((unsigned char)yaml[0] == 0xEF &&
        (unsigned char)yaml[1] == 0xBB &&
        (unsigned char)yaml[2] == 0xBF) {
        yaml += 3;
    }

    size_t klen = strlen(key);
    const char *p = yaml;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t line_len = nl ? (size_t)(nl - p) : strlen(p);
        while (line_len > 0 && p[line_len - 1] == '\r') --line_len;

        /* Match top-level YAML keys starting at column 0 to avoid Description text matches. */
        if (line_len > klen && strncmp(p, key, klen) == 0 && p[klen] == ':') {
            const char *v = p + klen + 1;
            const char *end = p + line_len;
            while (v < end && (*v == ' ' || *v == '\t')) ++v;
            while (end > v && (end[-1] == ' ' || end[-1] == '\t')) --end;
            if (end - v >= 2 &&
                ((v[0] == '\'' && end[-1] == '\'') || (v[0] == '"' && end[-1] == '"'))) {
                ++v;
                --end;
            }
            size_t vlen = (size_t)(end - v);
            if (vlen == 0 || vlen >= cap) return false;
            if ((vlen == 1 && (v[0] == '|' || v[0] == '>')) ||
                (vlen == 2 && (v[0] == '|' || v[0] == '>') && (v[1] == '-' || v[1] == '+'))) {
                return false;
            }
            memcpy(out, v, vlen);
            out[vlen] = '\0';
            return true;
        }

        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

static bool format_store_logo_url(const char *raw_url, int width, int height,
                                  char *out, size_t cap) {
    if (!raw_url || !raw_url[0] || !out || cap == 0) return false;
    char norm[ICON_URL_MAX];
    if (strncmp(raw_url, "//", 2) == 0) {
        if (snprintf(norm, sizeof norm, "https:%s", raw_url) >= (int)sizeof norm) return false;
    } else if (_strnicmp(raw_url, "http://", 7) == 0) {
        if (snprintf(norm, sizeof norm, "https://%s", raw_url + 7) >= (int)sizeof norm) return false;
    } else if (_strnicmp(raw_url, "https://", 8) == 0) {
        if (snprintf(norm, sizeof norm, "%s", raw_url) >= (int)sizeof norm) return false;
    } else {
        return false;
    }

    /* Request compact 64x64 transparent PNGs from Microsoft's XboxLive/Store image resizer
     * instead of downloading multi-megabyte 2160x2160 source logos. */
    if (strstr(norm, "images-eds-ssl.xboxlive.com/image?") != NULL) {
        char cleaned[ICON_URL_MAX];
        const char *fmt = strstr(norm, "&format=source");
        if (fmt) {
            size_t prefix = (size_t)(fmt - norm);
            if (snprintf(cleaned, sizeof cleaned, "%.*s%s", (int)prefix, norm, fmt + 14) >= (int)sizeof cleaned) {
                return false;
            }
        } else {
            snprintf(cleaned, sizeof cleaned, "%s", norm);
        }
        int n = snprintf(out, cap, "%s&w=64&h=64&format=png", cleaned);
        return n > 0 && (size_t)n < cap;
    }

    int dim = width < height ? width : height;
    if (strstr(norm, "store-images.s-microsoft.com/image/") != NULL &&
        dim > 160 && strchr(norm, '?') == NULL) {
        int n = snprintf(out, cap, "%s?w=64&h=64&mode=scale", norm);
        return n > 0 && (size_t)n < cap;
    }

    int n = snprintf(out, cap, "%s", norm);
    return n > 0 && (size_t)n < cap;
}

bool app_icons_parse_store_logo_url(const char *json, char *url_out, size_t cap) {
    if (url_out && cap > 0) url_out[0] = '\0';
    if (!json || !json[0] || !url_out || cap == 0) return false;

    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    if (!doc) return false;

    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *payload = yyjson_is_obj(root) ? yyjson_obj_get(root, "Payload") : NULL;
    yyjson_val *images = yyjson_is_obj(payload) ? yyjson_obj_get(payload, "Images") : NULL;

    const char *best_url = NULL;
    int best_w = 0;
    int best_h = 0;
    int best_score = -1000000;

    if (yyjson_is_arr(images)) {
        size_t idx = 0, max = 0;
        yyjson_val *img = NULL;
        yyjson_arr_foreach(images, idx, max, img) {
            if (!yyjson_is_obj(img)) continue;
            yyjson_val *v_type = yyjson_obj_get(img, "ImageType");
            yyjson_val *v_url = yyjson_obj_get(img, "Url");
            if (!yyjson_is_str(v_type) || !yyjson_is_str(v_url)) continue;

            const char *itype = yyjson_get_str(v_type);
            const char *iurl = yyjson_get_str(v_url);
            if (!itype || !iurl || !iurl[0]) continue;

            int score = 0;
            if (winget_str_eq_ci(itype, "logo")) score = 1000;
            else if (winget_str_eq_ci(itype, "tile")) score = 500;
            else continue;

            yyjson_val *v_w = yyjson_obj_get(img, "Width");
            yyjson_val *v_h = yyjson_obj_get(img, "Height");
            int w = yyjson_is_num(v_w) ? yyjson_get_int(v_w) : 0;
            int h = yyjson_is_num(v_h) ? yyjson_get_int(v_h) : 0;

            if (w > 0 && h > 0) {
                if (w == h) score += 200;
                int dim = w < h ? w : h;
                if (dim >= ICON_TEX_SIZE && dim <= 150) {
                    score += 150 - abs(dim - 64);
                } else if (dim > 150) {
                    int penalty = dim / 64;
                    if (penalty > 99) penalty = 99;
                    score += 100 - penalty;
                } else {
                    score += dim;
                }
            }

            if (score > best_score) {
                best_score = score;
                best_url = iurl;
                best_w = w;
                best_h = h;
            }
        }
    }

    bool ok = best_url != NULL && format_store_logo_url(best_url, best_w, best_h, url_out, cap);
    yyjson_doc_free(doc);
    return ok;
}

static bool is_generic_hosting_domain(const char *host) {
    static const char *const k_hosts[] = {
        "github.com", "www.github.com", "gist.github.com", "raw.githubusercontent.com",
        "gitlab.com", "www.gitlab.com",
        "bitbucket.org", "www.bitbucket.org",
        "sourceforge.net", "www.sourceforge.net",
        "codeberg.org", "gitee.com",
        "npmjs.com", "www.npmjs.com",
        "pypi.org", "crates.io",
    };
    for (size_t i = 0; i < sizeof k_hosts / sizeof k_hosts[0]; ++i) {
        if (winget_str_eq_ci(host, k_hosts[i])) return true;
    }
    return false;
}

static bool is_reserved_github_owner(const char *owner) {
    static const char *const k_reserved[] = {
        "about", "apps", "collections", "enterprise", "events", "explore",
        "features", "issues", "join", "login", "marketplace", "new",
        "notifications", "orgs", "pricing", "pulls", "search", "security",
        "settings", "signup", "sponsors", "topics", "trending",
    };
    for (size_t i = 0; i < sizeof k_reserved / sizeof k_reserved[0]; ++i) {
        if (winget_str_eq_ci(owner, k_reserved[i])) return true;
    }
    return false;
}

bool app_icons_extract_url_target(const char *url, char *host_out, size_t host_cap,
                                  char *github_owner_out, size_t owner_cap) {
    if (host_out && host_cap > 0) host_out[0] = '\0';
    if (github_owner_out && owner_cap > 0) github_owner_out[0] = '\0';
    if (!url || !url[0]) return false;

    const char *p = NULL;
    if (_strnicmp(url, "https://", 8) == 0) p = url + 8;
    else if (_strnicmp(url, "http://", 7) == 0) p = url + 7;
    else return false;

    const char *host_start = p;
    while (*p && *p != '/' && *p != '?' && *p != '#' && *p != ':') ++p;
    size_t hlen = (size_t)(p - host_start);
    if (hlen == 0 || hlen >= 128) return false;

    char host[128];
    bool has_dot = false;
    for (size_t i = 0; i < hlen; ++i) {
        unsigned char c = (unsigned char)host_start[i];
        if (!(isalnum(c) || c == '.' || c == '-')) return false;
        if (c == '.') has_dot = true;
        host[i] = (char)tolower(c);
    }
    host[hlen] = '\0';
    if (!has_dot || host[0] == '.' || host[hlen - 1] == '.') return false;

    if (host_out && host_cap > 0) {
        snprintf(host_out, host_cap, "%s", host);
    }

    if ((strcmp(host, "github.com") == 0 || strcmp(host, "www.github.com") == 0) &&
        github_owner_out && owner_cap > 0) {
        /* Skip optional :port before path. */
        while (*p && *p != '/' && *p != '?' && *p != '#') ++p;
        if (*p == '/') {
            ++p;
            const char *owner_start = p;
            while (*p && *p != '/' && *p != '?' && *p != '#') ++p;
            size_t olen = (size_t)(p - owner_start);
            if (olen > 0 && olen < 64 && olen < owner_cap) {
                char owner[64];
                bool valid = true;
                for (size_t i = 0; i < olen; ++i) {
                    unsigned char c = (unsigned char)owner_start[i];
                    if (!(isalnum(c) || c == '-' || c == '_')) {
                        valid = false;
                        break;
                    }
                    owner[i] = (char)c;
                }
                owner[olen] = '\0';
                if (valid && owner[0] != '-' && !is_reserved_github_owner(owner)) {
                    snprintf(github_owner_out, owner_cap, "%s", owner);
                }
            }
        }
    }

    return true;
}

bool app_icons_build_favicon_url(const char *page_url, char *out, size_t cap) {
    if (out && cap > 0) out[0] = '\0';
    if (!page_url || !page_url[0] || !out || cap == 0) return false;
    if (_strnicmp(page_url, "https://", 8) != 0 && _strnicmp(page_url, "http://", 7) != 0) {
        return false;
    }

    size_t pos = 0;
    if (!append_str(out, cap, &pos, "https://www.google.com/s2/favicons?domain_url=")) return false;
    if (!append_pct_encoded(out, cap, &pos, page_url, false)) return false;
    if (!append_str(out, cap, &pos, "&sz=64")) return false;
    return true;
}

/* ---------------- UTF-8 / wide helpers & local disk cache path ---------------- */

static bool wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!w || !out || cap == 0) return false;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static bool utf8_to_wide(const char *s, wchar_t *out, size_t cap) {
    if (!s || !out || cap == 0) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
    if (n <= 0) {
        out[0] = L'\0';
        return false;
    }
    return true;
}

static uint32_t fnv1a_ci32(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        h ^= (uint32_t)tolower(*p);
        h *= 16777619u;
    }
    return h;
}

static void init_disk_cache_dir(app_icon_cache *c) {
    wchar_t local_app[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;

    wchar_t app_dir[MAX_PATH];
    wchar_t app_name_w[64];
    if (!utf8_to_wide(APP_NAME, app_name_w, sizeof app_name_w / sizeof app_name_w[0])) return;

    int w1 = _snwprintf(app_dir, MAX_PATH, L"%ls\\%ls", local_app, app_name_w);
    if (w1 <= 0 || w1 >= MAX_PATH) return;
    CreateDirectoryW(app_dir, NULL);

    int w2 = _snwprintf(c->cache_dir, MAX_PATH, L"%ls\\icons", app_dir);
    if (w2 <= 0 || w2 >= MAX_PATH) return;
    CreateDirectoryW(c->cache_dir, NULL);
    c->has_cache_dir = true;
}

static bool build_pkg_cache_path_ext(const app_icon_cache *c, const char *pkg_id,
                                     const wchar_t *ext, wchar_t *out, size_t cap) {
    if (!c->has_cache_dir || !pkg_id || !pkg_id[0] || !ext || !out || cap == 0) return false;
    wchar_t safe[96];
    size_t j = 0;
    bool sanitized = false;
    for (const char *p = pkg_id; *p; ++p) {
        unsigned char ch = (unsigned char)*p;
        if (j + 1 >= 80) {
            sanitized = true;
            break;
        }
        if (isalnum(ch) || ch == '.' || ch == '-' || ch == '_') {
            safe[j++] = (wchar_t)tolower(ch);
        } else {
            safe[j++] = L'_';
            sanitized = true;
        }
    }
    safe[j] = L'\0';
    if (j == 0) return false;

    int n = 0;
    if (sanitized) {
        n = _snwprintf(out, cap, L"%ls\\id_%ls_%08x%ls", c->cache_dir, safe, fnv1a_ci32(pkg_id), ext);
    } else {
        n = _snwprintf(out, cap, L"%ls\\id_%ls%ls", c->cache_dir, safe, ext);
    }
    return n > 0 && (size_t)n < cap;
}

static bool build_pkg_cache_path(const app_icon_cache *c, const char *pkg_id,
                                 wchar_t *out, size_t cap) {
    return build_pkg_cache_path_ext(c, pkg_id, L".img", out, cap);
}

static bool build_pkg_rgba_cache_path(const app_icon_cache *c, const char *pkg_id,
                                      wchar_t *out, size_t cap) {
    return build_pkg_cache_path_ext(c, pkg_id, L".rgba48", out, cap);
}

static bool build_pkg_miss_cache_path(const app_icon_cache *c, const char *pkg_id,
                                      wchar_t *out, size_t cap) {
    return build_pkg_cache_path_ext(c, pkg_id, L".miss", out, cap);
}

void app_icons_pack_rgba48_blob(const uint8_t rgba[ICON_RGBA_BYTES], bool from_local,
                                uint8_t out_blob[APP_ICON_RGBA48_BLOB_BYTES]) {
    if (!rgba || !out_blob) return;
    out_blob[0] = 'W';
    out_blob[1] = 'K';
    out_blob[2] = 'I';
    out_blob[3] = 'C';
    out_blob[4] = 1;
    out_blob[5] = from_local ? 1 : 0;
    out_blob[6] = 0;
    out_blob[7] = 0;
    memcpy(out_blob + 8, rgba, ICON_RGBA_BYTES);
}

bool app_icons_unpack_rgba48_blob(const uint8_t *blob, size_t len,
                                  uint8_t out_rgba[ICON_RGBA_BYTES], bool *from_local_out) {
    if (!blob || !out_rgba || len != APP_ICON_RGBA48_BLOB_BYTES) return false;
    if (blob[0] != 'W' || blob[1] != 'K' || blob[2] != 'I' || blob[3] != 'C' || blob[4] != 1) {
        return false;
    }
    if (from_local_out) *from_local_out = (blob[5] & 1u) != 0;
    memcpy(out_rgba, blob + 8, ICON_RGBA_BYTES);
    return true;
}

static void save_cache_file_atomic(const wchar_t *disk_path, const uint8_t *bytes, size_t len) {
    if (!disk_path || !disk_path[0] || !bytes || len == 0) return;
    wchar_t tmp_path[MAX_PATH];
    int n = _snwprintf(tmp_path, MAX_PATH, L"%ls.%lu.tmp",
                       disk_path, (unsigned long)GetCurrentThreadId());
    if (n <= 0 || n >= MAX_PATH) return;

    FILE *f = _wfopen(tmp_path, L"wb");
    if (!f) return;
    size_t wrote = fwrite(bytes, 1, len, f);
    fclose(f);
    if (wrote == len) {
        if (!MoveFileExW(tmp_path, disk_path, MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmp_path);
        }
    } else {
        DeleteFileW(tmp_path);
    }
}

static bool load_rgba48_cache_file(const app_icon_cache *c, const char *pkg_id,
                                   uint8_t out_rgba[ICON_RGBA_BYTES], bool *from_local_out) {
    wchar_t path[MAX_PATH];
    if (!build_pkg_rgba_cache_path(c, pkg_id, path, MAX_PATH)) return false;
    FILE *f = _wfopen(path, L"rb");
    if (!f) return false;
    uint8_t blob[APP_ICON_RGBA48_BLOB_BYTES];
    size_t nread = fread(blob, 1, sizeof blob, f);
    fclose(f);
    return app_icons_unpack_rgba48_blob(blob, nread, out_rgba, from_local_out);
}

static void save_rgba48_cache_file(const app_icon_cache *c, const char *pkg_id,
                                   const uint8_t rgba[ICON_RGBA_BYTES], bool from_local) {
    wchar_t path[MAX_PATH];
    if (build_pkg_rgba_cache_path(c, pkg_id, path, MAX_PATH)) {
        uint8_t blob[APP_ICON_RGBA48_BLOB_BYTES];
        app_icons_pack_rgba48_blob(rgba, from_local, blob);
        save_cache_file_atomic(path, blob, sizeof blob);
    }
    wchar_t miss_path[MAX_PATH];
    if (build_pkg_miss_cache_path(c, pkg_id, miss_path, MAX_PATH)) {
        DeleteFileW(miss_path);
    }
}

static bool has_fresh_miss_marker(const app_icon_cache *c, const char *pkg_id) {
    wchar_t path[MAX_PATH];
    if (!build_pkg_miss_cache_path(c, pkg_id, path, MAX_PATH)) return false;
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data)) return false;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;

    FILETIME now_ft;
    GetSystemTimeAsFileTime(&now_ft);
    ULARGE_INTEGER now_u, file_u;
    now_u.LowPart = now_ft.dwLowDateTime;
    now_u.HighPart = now_ft.dwHighDateTime;
    file_u.LowPart = data.ftLastWriteTime.dwLowDateTime;
    file_u.HighPart = data.ftLastWriteTime.dwHighDateTime;
    if (now_u.QuadPart < file_u.QuadPart) return false;

    const ULONGLONG ttl_100ns = (ULONGLONG)ICON_MISS_TTL_HOURS * 3600ULL * 10000000ULL;
    return (now_u.QuadPart - file_u.QuadPart) < ttl_100ns;
}

static void write_miss_marker(const app_icon_cache *c, const char *pkg_id) {
    wchar_t path[MAX_PATH];
    if (!build_pkg_miss_cache_path(c, pkg_id, path, MAX_PATH)) return;
    static const uint8_t marker[4] = { 'M', 'I', 'S', 'S' };
    save_cache_file_atomic(path, marker, sizeof marker);
}

/* ---------------- Local Windows Icon Index Builder ---------------- */

static const char *strip_vendor_prefix(const char *norm);

static bool local_index_push(app_icon_cache *c, const local_icon_entry *e) {
    if (c->local_count >= c->local_cap) {
        size_t next = c->local_cap ? c->local_cap * 2 : 128;
        local_icon_entry *grown = realloc(c->local_entries, next * sizeof *grown);
        if (!grown) return false;
        c->local_entries = grown;
        c->local_cap = next;
    }
    local_icon_entry copy = *e;
    if (copy.norm_name[0]) {
        copy.norm_hash = fnv1a_ci32(copy.norm_name);
        copy.stripped_hash = fnv1a_ci32(strip_vendor_prefix(copy.norm_name));
    } else {
        copy.norm_hash = 0;
        copy.stripped_hash = 0;
    }
    c->local_entries[c->local_count++] = copy;
    return true;
}

static bool reg_read_wstr(HKEY key, const wchar_t *value_name, wchar_t *out, size_t cap) {
    DWORD type = 0;
    DWORD bytes = (DWORD)(cap * sizeof(wchar_t));
    if (RegQueryValueExW(key, value_name, NULL, &type, (LPBYTE)out, &bytes) != ERROR_SUCCESS)
        return false;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
    out[cap - 1] = L'\0';
    if (type == REG_EXPAND_SZ && wcschr(out, L'%')) {
        wchar_t expanded[MAX_PATH];
        DWORD en = ExpandEnvironmentStringsW(out, expanded, MAX_PATH);
        if (en > 0 && en < MAX_PATH) {
            wcsncpy(out, expanded, cap - 1);
            out[cap - 1] = L'\0';
        }
    }
    return out[0] != L'\0';
}

static bool is_uninstaller_or_generic_path(const wchar_t *path) {
    if (!path || !path[0]) return true;
    const wchar_t *base = wcsrchr(path, L'\\');
    base = base ? base + 1 : path;
    if (_wcsnicmp(base, L"msiexec", 7) == 0) return true;
    if (_wcsnicmp(base, L"unins", 5) == 0) return true;
    if (_wcsnicmp(base, L"uninstall", 9) == 0) return true;
    return false;
}

static void scan_uninstall_hive(app_icon_cache *c, HKEY root, const wchar_t *subpath) {
    HKEY hroot = NULL;
    if (RegOpenKeyExW(root, subpath, 0, KEY_READ, &hroot) != ERROR_SUCCESS) return;

    wchar_t subname[256];
    for (DWORD i = 0; ; ++i) {
        DWORD sublen = sizeof subname / sizeof subname[0];
        if (RegEnumKeyExW(hroot, i, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;

        HKEY hsub = NULL;
        if (RegOpenKeyExW(hroot, subname, 0, KEY_READ, &hsub) != ERROR_SUCCESS) continue;

        wchar_t disp_w[256] = { 0 };
        if (reg_read_wstr(hsub, L"DisplayName", disp_w, sizeof disp_w / sizeof disp_w[0])) {
            wchar_t icon_w[MAX_PATH] = { 0 };
            wchar_t loc_w[MAX_PATH] = { 0 };
            bool has_icon = reg_read_wstr(hsub, L"DisplayIcon", icon_w, MAX_PATH);
            bool has_loc = reg_read_wstr(hsub, L"InstallLocation", loc_w, MAX_PATH);

            if (has_icon || has_loc) {
                local_icon_entry entry;
                memset(&entry, 0, sizeof entry);
                entry.kind = LOCAL_SRC_ARP;
                wide_to_utf8(subname, entry.key, sizeof entry.key);

                char disp_utf8[256];
                wide_to_utf8(disp_w, disp_utf8, sizeof disp_utf8);
                app_icons_normalize_name(disp_utf8, entry.norm_name, sizeof entry.norm_name);

                if (has_icon) {
                    char icon_utf8[MAX_PATH * 2];
                    char parsed_path[MAX_PATH * 2];
                    int icon_idx = 0;
                    if (wide_to_utf8(icon_w, icon_utf8, sizeof icon_utf8) &&
                        app_icons_parse_icon_location(icon_utf8, parsed_path, sizeof parsed_path, &icon_idx)) {
                        utf8_to_wide(parsed_path, entry.path, MAX_PATH);
                        entry.icon_index = icon_idx;
                    }
                }
                if (has_loc) {
                    wcsncpy(entry.alt_dir, loc_w, MAX_PATH - 1);
                }
                if (entry.path[0] || entry.alt_dir[0]) {
                    local_index_push(c, &entry);
                }
            }
        }
        RegCloseKey(hsub);
    }
    RegCloseKey(hroot);
}

static void scan_msi_products_hive(app_icon_cache *c, HKEY root, const wchar_t *subpath) {
    HKEY hroot = NULL;
    if (RegOpenKeyExW(root, subpath, 0, KEY_READ, &hroot) != ERROR_SUCCESS) return;

    wchar_t subname[128];
    for (DWORD i = 0; ; ++i) {
        DWORD sublen = sizeof subname / sizeof subname[0];
        if (RegEnumKeyExW(hroot, i, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;

        HKEY hsub = NULL;
        if (RegOpenKeyExW(hroot, subname, 0, KEY_READ, &hsub) != ERROR_SUCCESS) continue;

        wchar_t name_w[256] = { 0 };
        wchar_t icon_w[MAX_PATH] = { 0 };
        if (reg_read_wstr(hsub, L"ProductName", name_w, sizeof name_w / sizeof name_w[0]) &&
            reg_read_wstr(hsub, L"ProductIcon", icon_w, MAX_PATH)) {
            local_icon_entry entry;
            memset(&entry, 0, sizeof entry);
            entry.kind = LOCAL_SRC_MSI;

            char name_utf8[256];
            wide_to_utf8(name_w, name_utf8, sizeof name_utf8);
            app_icons_normalize_name(name_utf8, entry.norm_name, sizeof entry.norm_name);

            char icon_utf8[MAX_PATH * 2];
            char parsed_path[MAX_PATH * 2];
            int icon_idx = 0;
            if (wide_to_utf8(icon_w, icon_utf8, sizeof icon_utf8) &&
                app_icons_parse_icon_location(icon_utf8, parsed_path, sizeof parsed_path, &icon_idx)) {
                utf8_to_wide(parsed_path, entry.path, MAX_PATH);
                entry.icon_index = icon_idx;
                local_index_push(c, &entry);
            }
        }
        RegCloseKey(hsub);
    }
    RegCloseKey(hroot);
}

static void scan_msix_packages(app_icon_cache *c) {
    HKEY hroot = NULL;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages",
            0, KEY_READ, &hroot) != ERROR_SUCCESS) {
        return;
    }

    wchar_t subname[256];
    for (DWORD i = 0; ; ++i) {
        DWORD sublen = sizeof subname / sizeof subname[0];
        if (RegEnumKeyExW(hroot, i, subname, &sublen, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;

        HKEY hsub = NULL;
        if (RegOpenKeyExW(hroot, subname, 0, KEY_READ, &hsub) != ERROR_SUCCESS) continue;

        wchar_t root_w[MAX_PATH] = { 0 };
        if (reg_read_wstr(hsub, L"PackageRootFolder", root_w, MAX_PATH)) {
            local_icon_entry entry;
            memset(&entry, 0, sizeof entry);
            entry.kind = LOCAL_SRC_MSIX;
            wide_to_utf8(subname, entry.key, sizeof entry.key);
            wcsncpy(entry.path, root_w, MAX_PATH - 1);

            wchar_t disp_w[256] = { 0 };
            if (reg_read_wstr(hsub, L"DisplayName", disp_w, sizeof disp_w / sizeof disp_w[0]) &&
                disp_w[0] != L'@') {
                char disp_utf8[256];
                wide_to_utf8(disp_w, disp_utf8, sizeof disp_utf8);
                app_icons_normalize_name(disp_utf8, entry.norm_name, sizeof entry.norm_name);
            }
            local_index_push(c, &entry);
        }
        RegCloseKey(hsub);
    }
    RegCloseKey(hroot);
}

static bool is_ignored_shortcut_name(const char *norm) {
    if (!norm || !norm[0]) return true;
    static const char *const k_skip[] = {
        "uninstall", "help", "readme", "manual", "website", "documentation", "release notes"
    };
    for (size_t i = 0; i < sizeof k_skip / sizeof k_skip[0]; ++i) {
        if (strstr(norm, k_skip[i]) != NULL) return true;
    }
    return false;
}

static void scan_start_menu_dir(app_icon_cache *c, const wchar_t *dir, int depth) {
    if (depth > 4) return;
    wchar_t pattern[MAX_PATH];
    int n = _snwprintf(pattern, MAX_PATH, L"%ls\\*", dir);
    if (n <= 0 || n >= MAX_PATH) return;

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        wchar_t full[MAX_PATH];
        int fn = _snwprintf(full, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
        if (fn <= 0 || fn >= MAX_PATH) continue;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            scan_start_menu_dir(c, full, depth + 1);
        } else {
            size_t flen = wcslen(fd.cFileName);
            if (flen > 4 && _wcsicmp(fd.cFileName + flen - 4, L".lnk") == 0) {
                wchar_t base_w[256];
                size_t blen = flen - 4;
                if (blen >= sizeof base_w / sizeof base_w[0]) blen = sizeof base_w / sizeof base_w[0] - 1;
                memcpy(base_w, fd.cFileName, blen * sizeof(wchar_t));
                base_w[blen] = L'\0';

                char base_utf8[256];
                char norm[160];
                wide_to_utf8(base_w, base_utf8, sizeof base_utf8);
                app_icons_normalize_name(base_utf8, norm, sizeof norm);
                if (!is_ignored_shortcut_name(norm)) {
                    local_icon_entry entry;
                    memset(&entry, 0, sizeof entry);
                    entry.kind = LOCAL_SRC_LNK;
                    snprintf(entry.norm_name, sizeof entry.norm_name, "%s", norm);
                    wcsncpy(entry.path, full, MAX_PATH - 1);
                    local_index_push(c, &entry);
                }
            }
        }
    } while (FindNextFileW(hf, &fd));

    FindClose(hf);
}

static void rebuild_local_index(app_icon_cache *c) {
    c->local_count = 0;

    scan_uninstall_hive(c, HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall");
    scan_uninstall_hive(c, HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall");
    scan_uninstall_hive(c, HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall");

    scan_msi_products_hive(c, HKEY_LOCAL_MACHINE, L"SOFTWARE\\Classes\\Installer\\Products");
    scan_msi_products_hive(c, HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Installer\\Products");

    scan_msix_packages(c);

    wchar_t dir[MAX_PATH];
    wchar_t sm[MAX_PATH];
    if (GetEnvironmentVariableW(L"ProgramData", dir, MAX_PATH) > 0) {
        if (_snwprintf(sm, MAX_PATH, L"%ls\\Microsoft\\Windows\\Start Menu\\Programs", dir) > 0) {
            scan_start_menu_dir(c, sm, 0);
        }
    }
    if (GetEnvironmentVariableW(L"APPDATA", dir, MAX_PATH) > 0) {
        if (_snwprintf(sm, MAX_PATH, L"%ls\\Microsoft\\Windows\\Start Menu\\Programs", dir) > 0) {
            scan_start_menu_dir(c, sm, 0);
        }
    }
}

/* ---------------- WIC Decoding & Scaling to 48x48 Straight RGBA8 ---------------- */

static bool wic_source_to_rgba48(IWICImagingFactory *factory, IWICBitmapSource *source,
                                 uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!factory || !source || !out_rgba) return false;
    UINT sw = 0, sh = 0;
    if (FAILED(IWICBitmapSource_GetSize(source, &sw, &sh)) || sw == 0 || sh == 0) return false;

    /* Preserve aspect ratio inside 48x48 with transparent padding if non-square. */
    UINT dw = ICON_TEX_SIZE;
    UINT dh = ICON_TEX_SIZE;
    if (sw > sh) {
        dh = (UINT)((sh * ICON_TEX_SIZE + sw / 2) / sw);
        if (dh == 0) dh = 1;
    } else if (sh > sw) {
        dw = (UINT)((sw * ICON_TEX_SIZE + sh / 2) / sh);
        if (dw == 0) dw = 1;
    }

    IWICFormatConverter *pre = NULL;
    IWICBitmapScaler *scaler = NULL;
    IWICFormatConverter *post = NULL;
    IWICBitmapSource *cur = source;
    bool scale_ok = true;
    bool ok = false;

    if (sw != dw || sh != dh) {
        /* Scale in premultiplied BGRA before converting to RGBA:
         * IWICBitmapScaler silently outputs 32bppBGRA even when given 32bppRGBA,
         * which would swap R/B if conversion ran before scaling. Premultiplied
         * alpha also avoids dark fringes around transparent icon edges. */
        if (SUCCEEDED(IWICImagingFactory_CreateFormatConverter(factory, &pre)) &&
            SUCCEEDED(IWICFormatConverter_Initialize(
                pre, source, &GUID_WICPixelFormat32bppPBGRA,
                WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) {
            cur = (IWICBitmapSource *)pre;
        }
        if (SUCCEEDED(IWICImagingFactory_CreateBitmapScaler(factory, &scaler)) &&
            SUCCEEDED(IWICBitmapScaler_Initialize(
                scaler, cur, dw, dh, WICBitmapInterpolationModeFant))) {
            cur = (IWICBitmapSource *)scaler;
        } else {
            scale_ok = false;
        }
    }

    if (scale_ok &&
        SUCCEEDED(IWICImagingFactory_CreateFormatConverter(factory, &post)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(
            post, cur, &GUID_WICPixelFormat32bppRGBA,
            WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom))) {
        memset(out_rgba, 0, ICON_RGBA_BYTES);
        UINT ox = (ICON_TEX_SIZE - dw) / 2;
        UINT oy = (ICON_TEX_SIZE - dh) / 2;
        uint8_t *tmp = malloc((size_t)dw * dh * 4);
        if (tmp) {
            if (SUCCEEDED(IWICFormatConverter_CopyPixels(
                    post, NULL, dw * 4, dw * dh * 4, tmp))) {
                bool any_alpha = false;
                for (UINT y = 0; y < dh; ++y) {
                    const uint8_t *src_row = tmp + (size_t)y * dw * 4;
                    uint8_t *dst_row = out_rgba + ((size_t)(oy + y) * ICON_TEX_SIZE + ox) * 4;
                    memcpy(dst_row, src_row, (size_t)dw * 4);
                    for (UINT x = 0; x < dw; ++x) {
                        if (src_row[x * 4 + 3] > 0) any_alpha = true;
                    }
                }
                ok = any_alpha;
            }
            free(tmp);
        }
    }

    if (post) IWICFormatConverter_Release(post);
    if (scaler) IWICBitmapScaler_Release(scaler);
    if (pre) IWICFormatConverter_Release(pre);
    return ok;
}

static bool wic_decoder_best_frame_to_rgba48(IWICImagingFactory *factory,
                                             IWICBitmapDecoder *decoder,
                                             uint8_t out_rgba[ICON_RGBA_BYTES]) {
    UINT count = 0;
    if (FAILED(IWICBitmapDecoder_GetFrameCount(decoder, &count)) || count == 0) return false;

    UINT best_idx = 0;
    int best_score = -1000000;
    for (UINT i = 0; i < count; ++i) {
        IWICBitmapFrameDecode *frame = NULL;
        if (SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, i, &frame))) {
            UINT w = 0, h = 0;
            if (SUCCEEDED(IWICBitmapFrameDecode_GetSize(frame, &w, &h)) && w > 0 && h > 0) {
                /* Prefer frames >= 48px closest to 48..96px; otherwise largest available. */
                int dim = (int)(w < h ? w : h);
                int score = (dim >= ICON_TEX_SIZE)
                    ? (10000 - abs(dim - 64))
                    : (dim * 10);
                if (score > best_score) {
                    best_score = score;
                    best_idx = i;
                }
            }
            IWICBitmapFrameDecode_Release(frame);
        }
    }

    IWICBitmapFrameDecode *best = NULL;
    bool ok = false;
    if (SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, best_idx, &best))) {
        ok = wic_source_to_rgba48(factory, (IWICBitmapSource *)best, out_rgba);
        IWICBitmapFrameDecode_Release(best);
    }
    return ok;
}

static bool decode_image_file_rgba48(IWICImagingFactory *factory, const wchar_t *wpath,
                                     uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!factory || !wpath || !wpath[0]) return false;
    IWICBitmapDecoder *decoder = NULL;
    bool ok = false;
    if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(
            factory, wpath, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) {
        ok = wic_decoder_best_frame_to_rgba48(factory, decoder, out_rgba);
        IWICBitmapDecoder_Release(decoder);
    }
    return ok;
}

static bool decode_image_memory_rgba48(IWICImagingFactory *factory,
                                       const uint8_t *bytes, size_t len,
                                       uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!factory || !bytes || len == 0 || len > ICON_HTTP_MAX_BYTES) return false;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    bool ok = false;
    if (SUCCEEDED(IWICImagingFactory_CreateStream(factory, &stream))) {
        if (SUCCEEDED(IWICStream_InitializeFromMemory(stream, (BYTE *)bytes, (DWORD)len))) {
            if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(
                    factory, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand, &decoder))) {
                ok = wic_decoder_best_frame_to_rgba48(factory, decoder, out_rgba);
                IWICBitmapDecoder_Release(decoder);
            }
        }
        IWICStream_Release(stream);
    }
    return ok;
}

bool app_icons_decode_memory_rgba48(const uint8_t *bytes, size_t len, uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!bytes || len == 0 || !out_rgba) return false;
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IWICImagingFactory *factory = NULL;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IWICImagingFactory, (void **)&factory)) && factory) {
        ok = decode_image_memory_rgba48(factory, bytes, len, out_rgba);
        IWICImagingFactory_Release(factory);
    }
    if (SUCCEEDED(co_hr)) CoUninitialize();
    return ok;
}

static bool extract_hicon_rgba48(IWICImagingFactory *factory, const wchar_t *wpath,
                                 int icon_index, uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!factory || !wpath || !wpath[0]) return false;

    /* For standalone image/icon files (.ico, .png, .jpg), WIC decodes multi-res frames directly. */
    size_t len = wcslen(wpath);
    if (len > 4) {
        const wchar_t *ext = wpath + len - 4;
        if (_wcsicmp(ext, L".ico") == 0 || _wcsicmp(ext, L".png") == 0 ||
            _wcsicmp(ext, L".jpg") == 0 || _wcsicmp(ext, L".bmp") == 0) {
            if (decode_image_file_rgba48(factory, wpath, out_rgba)) return true;
        }
    }

    HICON hicon = NULL;
    UINT icon_id = 0;
    UINT got = PrivateExtractIconsW(wpath, icon_index, ICON_TEX_SIZE, ICON_TEX_SIZE,
                                    &hicon, &icon_id, 1, LR_DEFAULTCOLOR);
    if ((got == 0 || !hicon) && icon_index != 0) {
        got = PrivateExtractIconsW(wpath, 0, ICON_TEX_SIZE, ICON_TEX_SIZE,
                                   &hicon, &icon_id, 1, LR_DEFAULTCOLOR);
    }
    if (got == 0 || !hicon) {
        ExtractIconExW(wpath, icon_index, &hicon, NULL, 1);
    }
    if (!hicon) return false;

    IWICBitmap *bmp = NULL;
    bool ok = false;
    if (SUCCEEDED(IWICImagingFactory_CreateBitmapFromHICON(factory, hicon, &bmp))) {
        ok = wic_source_to_rgba48(factory, (IWICBitmapSource *)bmp, out_rgba);
        IWICBitmap_Release(bmp);
    }
    DestroyIcon(hicon);
    return ok;
}

static bool extract_from_install_dir(IWICImagingFactory *factory, const wchar_t *dir,
                                     const char *norm_name, uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!dir || !dir[0]) return false;
    wchar_t clean_dir[MAX_PATH];
    wcsncpy(clean_dir, dir, MAX_PATH - 1);
    clean_dir[MAX_PATH - 1] = L'\0';
    size_t dlen = wcslen(clean_dir);
    while (dlen > 0 && (clean_dir[dlen - 1] == L'\\' || clean_dir[dlen - 1] == L'/')) {
        clean_dir[--dlen] = L'\0';
    }
    if (dlen == 0) return false;

    wchar_t pattern[MAX_PATH];
    if (_snwprintf(pattern, MAX_PATH, L"%ls\\*.exe", clean_dir) <= 0) return false;

    WIN32_FIND_DATAW fd;
    HANDLE hf = FindFirstFileW(pattern, &fd);
    if (hf == INVALID_HANDLE_VALUE) return false;

    wchar_t best_exe[MAX_PATH] = { 0 };
    int best_score = -1;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (is_uninstaller_or_generic_path(fd.cFileName)) continue;

        char exe_utf8[256];
        char exe_norm[160];
        wide_to_utf8(fd.cFileName, exe_utf8, sizeof exe_utf8);
        char *dot = strrchr(exe_utf8, '.');
        if (dot) *dot = '\0';
        app_icons_normalize_name(exe_utf8, exe_norm, sizeof exe_norm);

        int score = 1;
        if (norm_name && norm_name[0]) {
            if (strcmp(exe_norm, norm_name) == 0) score = 100;
            else if (strstr(norm_name, exe_norm) != NULL || strstr(exe_norm, norm_name) != NULL) score = 50;
        }
        if (score > best_score) {
            best_score = score;
            _snwprintf(best_exe, MAX_PATH, L"%ls\\%ls", clean_dir, fd.cFileName);
        }
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);

    return best_exe[0] ? extract_hicon_rgba48(factory, best_exe, 0, out_rgba) : false;
}

static bool resolve_msix_logo_rgba48(IWICImagingFactory *factory, const wchar_t *pkg_root,
                                     uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!pkg_root || !pkg_root[0]) return false;
    wchar_t manifest_path[MAX_PATH];
    if (_snwprintf(manifest_path, MAX_PATH, L"%ls\\AppxManifest.xml", pkg_root) <= 0) return false;

    FILE *f = _wfopen(manifest_path, L"rb");
    if (!f) return false;
    char *xml = malloc(65536);
    if (!xml) {
        fclose(f);
        return false;
    }
    size_t nread = fread(xml, 1, 65535, f);
    fclose(f);
    xml[nread] = '\0';

    char rel_utf8[256];
    bool has_logo = app_icons_extract_manifest_logo(xml, rel_utf8, sizeof rel_utf8);
    free(xml);
    if (!has_logo) return false;

    for (char *p = rel_utf8; *p; ++p) {
        if (*p == '/') *p = '\\';
    }
    wchar_t rel_w[256];
    if (!utf8_to_wide(rel_utf8, rel_w, sizeof rel_w / sizeof rel_w[0])) return false;

    /* Try exact path first if it exists, otherwise search qualified assets (<stem>*.png). */
    wchar_t full[MAX_PATH];
    if (_snwprintf(full, MAX_PATH, L"%ls\\%ls", pkg_root, rel_w) <= 0) return false;

    /* Search directory for best scale/unplated variant (avoids contrast-black/white monochrome tiles). */
    wchar_t dir_w[MAX_PATH];
    wchar_t stem_w[128];
    const wchar_t *slash = wcsrchr(full, L'\\');
    if (slash) {
        size_t dlen = (size_t)(slash - full);
        if (dlen >= MAX_PATH) dlen = MAX_PATH - 1;
        memcpy(dir_w, full, dlen * sizeof(wchar_t));
        dir_w[dlen] = L'\0';

        const wchar_t *fname = slash + 1;
        const wchar_t *dot = wcsrchr(fname, L'.');
        size_t slen = dot ? (size_t)(dot - fname) : wcslen(fname);
        if (slen >= 128) slen = 127;
        memcpy(stem_w, fname, slen * sizeof(wchar_t));
        stem_w[slen] = L'\0';

        wchar_t pattern[MAX_PATH];
        if (_snwprintf(pattern, MAX_PATH, L"%ls\\%ls*.png", dir_w, stem_w) > 0) {
            WIN32_FIND_DATAW fd;
            HANDLE hf = FindFirstFileW(pattern, &fd);
            if (hf != INVALID_HANDLE_VALUE) {
                wchar_t best_file[MAX_PATH] = { 0 };
                int best_score = -1000;
                do {
                    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    wchar_t lower[MAX_PATH];
                    wcsncpy(lower, fd.cFileName, MAX_PATH - 1);
                    lower[MAX_PATH - 1] = L'\0';
                    _wcslwr(lower);

                    if (wcsstr(lower, L"contrast-black") || wcsstr(lower, L"contrast-white"))
                        continue;

                    int score = 10;
                    if (wcsstr(lower, L"altform-unplated")) score += 80;
                    else if (wcsstr(lower, L"altform-lightunplated")) score += 30;
                    if (wcsstr(lower, L"targetsize-48")) score += 60;
                    else if (wcsstr(lower, L"targetsize-64") || wcsstr(lower, L"targetsize-96")) score += 50;
                    else if (wcsstr(lower, L"targetsize-32") || wcsstr(lower, L"targetsize-256")) score += 40;
                    else if (wcsstr(lower, L"scale-200")) score += 45;
                    else if (wcsstr(lower, L"scale-150")) score += 40;
                    else if (wcsstr(lower, L"scale-125")) score += 30;
                    else if (wcsstr(lower, L"scale-100")) score += 20;

                    if (score > best_score) {
                        best_score = score;
                        _snwprintf(best_file, MAX_PATH, L"%ls\\%ls", dir_w, fd.cFileName);
                    }
                } while (FindNextFileW(hf, &fd));
                FindClose(hf);

                if (best_file[0] && decode_image_file_rgba48(factory, best_file, out_rgba)) {
                    return true;
                }
            }
        }
    }

    return decode_image_file_rgba48(factory, full, out_rgba);
}

static bool resolve_lnk_icon_rgba48(IWICImagingFactory *factory,
                                    IShellLinkW *reused_link, IPersistFile *reused_pf,
                                    const wchar_t *lnk_path,
                                    uint8_t out_rgba[ICON_RGBA_BYTES]) {
    IShellLinkW *link = reused_link;
    IPersistFile *pf = reused_pf;
    bool owned = false;
    bool ok = false;

    if (!link || !pf) {
        link = NULL;
        pf = NULL;
        if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                       &IID_IShellLinkW, (void **)&link))) {
            if (SUCCEEDED(IShellLinkW_QueryInterface(link, &IID_IPersistFile, (void **)&pf))) {
                owned = true;
            } else {
                IShellLinkW_Release(link);
                link = NULL;
            }
        }
    }

    if (link && pf) {
        if (SUCCEEDED(IPersistFile_Load(pf, lnk_path, STGM_READ))) {
            wchar_t icon_loc[MAX_PATH] = { 0 };
            int icon_idx = 0;
            if (SUCCEEDED(IShellLinkW_GetIconLocation(link, icon_loc, MAX_PATH, &icon_idx)) &&
                icon_loc[0]) {
                wchar_t expanded[MAX_PATH];
                DWORD en = ExpandEnvironmentStringsW(icon_loc, expanded, MAX_PATH);
                const wchar_t *p = (en > 0 && en < MAX_PATH) ? expanded : icon_loc;
                ok = extract_hicon_rgba48(factory, p, icon_idx, out_rgba);
            }
            if (!ok) {
                wchar_t target[MAX_PATH] = { 0 };
                if (SUCCEEDED(IShellLinkW_GetPath(link, target, MAX_PATH, NULL, SLGP_RAWPATH)) &&
                    target[0]) {
                    wchar_t expanded[MAX_PATH];
                    DWORD en = ExpandEnvironmentStringsW(target, expanded, MAX_PATH);
                    const wchar_t *p = (en > 0 && en < MAX_PATH) ? expanded : target;
                    if (!is_uninstaller_or_generic_path(p)) {
                        ok = extract_hicon_rgba48(factory, p, 0, out_rgba);
                    }
                }
            }
        }
    }

    if (owned) {
        if (pf) IPersistFile_Release(pf);
        if (link) IShellLinkW_Release(link);
    }
    return ok;
}

/* ---------------- Local Index Matching ---------------- */

static const char *strip_vendor_prefix(const char *norm) {
    static const char *const k_prefixes[] = { "microsoft ", "mozilla ", "google " };
    for (size_t i = 0; i < sizeof k_prefixes / sizeof k_prefixes[0]; ++i) {
        size_t len = strlen(k_prefixes[i]);
        if (strncmp(norm, k_prefixes[i], len) == 0 && norm[len]) return norm + len;
    }
    return norm;
}

static bool normalized_names_match(const char *a, const char *b) {
    if (!a[0] || !b[0]) return false;
    if (strcmp(a, b) == 0) return true;
    const char *sa = strip_vendor_prefix(a);
    const char *sb = strip_vendor_prefix(b);
    if (strcmp(sa, sb) == 0) return true;
    return false;
}

static bool normalized_prefix_word_match(const char *query, const char *candidate) {
    const char *sq = strip_vendor_prefix(query);
    const char *sc = strip_vendor_prefix(candidate);
    size_t qlen = strlen(sq);
    size_t clen = strlen(sc);
    if (qlen < 4 || clen <= qlen) return false;
    return strncmp(sc, sq, qlen) == 0 && sc[qlen] == ' ';
}

static bool extract_from_local_entry(IWICImagingFactory *factory,
                                     IShellLinkW *shell_link, IPersistFile *persist_file,
                                     const local_icon_entry *e,
                                     const char *norm_name, uint8_t out_rgba[ICON_RGBA_BYTES]) {
    switch (e->kind) {
    case LOCAL_SRC_ARP:
        if (e->path[0] && !is_uninstaller_or_generic_path(e->path) &&
            extract_hicon_rgba48(factory, e->path, e->icon_index, out_rgba)) {
            return true;
        }
        if (e->alt_dir[0] && extract_from_install_dir(factory, e->alt_dir, norm_name, out_rgba)) {
            return true;
        }
        if (e->path[0] && extract_hicon_rgba48(factory, e->path, e->icon_index, out_rgba)) {
            return true;
        }
        return false;
    case LOCAL_SRC_MSI:
        return e->path[0] && extract_hicon_rgba48(factory, e->path, e->icon_index, out_rgba);
    case LOCAL_SRC_MSIX:
        return resolve_msix_logo_rgba48(factory, e->path, out_rgba);
    case LOCAL_SRC_LNK:
        return resolve_lnk_icon_rgba48(factory, shell_link, persist_file, e->path, out_rgba);
    default:
        return false;
    }
}

static bool resolve_local_icon(app_icon_cache *c, IWICImagingFactory *factory,
                               IShellLinkW *shell_link, IPersistFile *persist_file,
                               const char *pkg_id, const char *name,
                               uint8_t out_rgba[ICON_RGBA_BYTES]) {
    char norm[160];
    app_icons_normalize_name(name, norm, sizeof norm);
    uint32_t norm_h = norm[0] ? fnv1a_ci32(norm) : 0;
    uint32_t stripped_h = norm[0] ? fnv1a_ci32(strip_vendor_prefix(norm)) : 0;

    /* 1. Exact MSIX\<PackageFullName> match */
    if (_strnicmp(pkg_id, "MSIX\\", 5) == 0) {
        const char *full = pkg_id + 5;
        for (size_t i = 0; i < c->local_count; ++i) {
            const local_icon_entry *e = &c->local_entries[i];
            if (e->kind == LOCAL_SRC_MSIX && winget_str_eq_ci(e->key, full)) {
                if (extract_from_local_entry(factory, shell_link, persist_file, e, norm, out_rgba))
                    return true;
            }
        }
    }

    /* 2. Exact ARP\...\<SubKey> match */
    if (_strnicmp(pkg_id, "ARP\\", 4) == 0) {
        const char *last_slash = strrchr(pkg_id, '\\');
        if (last_slash && last_slash[1]) {
            const char *subkey = last_slash + 1;
            for (size_t i = 0; i < c->local_count; ++i) {
                const local_icon_entry *e = &c->local_entries[i];
                if (e->kind == LOCAL_SRC_ARP && winget_str_eq_ci(e->key, subkey)) {
                    if (extract_from_local_entry(factory, shell_link, persist_file, e, norm, out_rgba))
                        return true;
                }
            }
        }
    }

    /* 3. MSIX Package Name prefix match (e.g. "Microsoft.WindowsTerminal" -> "Microsoft.WindowsTerminal_1.25...") */
    if (pkg_id[0] && _strnicmp(pkg_id, "ARP\\", 4) != 0 && _strnicmp(pkg_id, "MSIX\\", 5) != 0) {
        size_t id_len = strlen(pkg_id);
        for (size_t i = 0; i < c->local_count; ++i) {
            const local_icon_entry *e = &c->local_entries[i];
            if (e->kind == LOCAL_SRC_MSIX && _strnicmp(e->key, pkg_id, id_len) == 0 &&
                e->key[id_len] == '_') {
                if (extract_from_local_entry(factory, shell_link, persist_file, e, norm, out_rgba))
                    return true;
            }
        }
        /* Secondary MSIX prefix match for apps like "Microsoft.Outlook" -> "Microsoft.OutlookForWindows_..." */
        if (id_len >= 8 && strchr(pkg_id, '.') != NULL) {
            for (size_t i = 0; i < c->local_count; ++i) {
                const local_icon_entry *e = &c->local_entries[i];
                if (e->kind == LOCAL_SRC_MSIX && _strnicmp(e->key, pkg_id, id_len) == 0 &&
                    e->key[id_len] != '_' && e->key[id_len] != '.') {
                    if (extract_from_local_entry(factory, shell_link, persist_file, e, norm, out_rgba))
                        return true;
                }
            }
        }
    }

    /* 4. Exact normalized display-name match: prefer ARP (non-uninstaller) -> MSI -> LNK -> MSIX */
    if (norm[0]) {
        static const local_source_kind k_order[4] = {
            LOCAL_SRC_ARP, LOCAL_SRC_MSI, LOCAL_SRC_LNK, LOCAL_SRC_MSIX
        };
        for (int pass = 0; pass < 4; ++pass) {
            local_source_kind want = k_order[pass];
            for (size_t i = 0; i < c->local_count; ++i) {
                const local_icon_entry *e = &c->local_entries[i];
                if (e->kind != want) continue;
                if (e->norm_hash != norm_h && e->stripped_hash != stripped_h) continue;
                if (normalized_names_match(norm, e->norm_name)) {
                    if (extract_from_local_entry(factory, shell_link, persist_file, e, norm, out_rgba))
                        return true;
                }
            }
        }
    }

    /* 5. Prefix word match on Start Menu shortcuts (e.g. "7-zip" -> "7-zip file manager") */
    for (size_t i = 0; i < c->local_count; ++i) {
        const local_icon_entry *e = &c->local_entries[i];
        if (e->kind == LOCAL_SRC_LNK && normalized_prefix_word_match(norm, e->norm_name)) {
            if (extract_from_local_entry(factory, shell_link, persist_file, e, norm, out_rgba))
                return true;
        }
    }

    return false;
}

/* ---------------- Remote Icon Resolution (Discover Search Results) ---------------- */

static HINTERNET open_icon_http_session(void) {
    wchar_t ua_w[128];
    const wchar_t *ua = utf8_to_wide(APP_NAME "/" APP_VERSION, ua_w,
                                     sizeof ua_w / sizeof ua_w[0]) ? ua_w : L"WinKit/1.0";
    HINTERNET session = NULL;
#ifdef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
    session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session && GetLastError() == ERROR_INVALID_PARAMETER) {
        session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
#else
    session = WinHttpOpen(ua, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                          WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
#endif
    if (session) {
        WinHttpSetTimeouts(session, 3000, 3000, 4000, 4000);
    }
    return session;
}

typedef struct {
    HINTERNET connect;
    wchar_t host[256];
    INTERNET_PORT port;
} worker_http_conn;

static void close_worker_conn(worker_http_conn *conn) {
    if (!conn) return;
    if (conn->connect) {
        WinHttpCloseHandle(conn->connect);
        conn->connect = NULL;
    }
    conn->host[0] = L'\0';
    conn->port = 0;
}

static bool http_get_https_bytes(app_icon_cache *c, int worker_idx, HINTERNET session,
                                 worker_http_conn *conn,
                                 const char *url_utf8, size_t max_bytes,
                                 uint8_t **bytes_out, size_t *len_out, DWORD *status_out) {
    if (bytes_out) *bytes_out = NULL;
    if (len_out) *len_out = 0;
    if (status_out) *status_out = 0;
    if (!c || !session || !url_utf8 || !url_utf8[0] || !bytes_out || !len_out) return false;

    lock_cache(c);
    bool aborted = c->shutdown;
    unlock_cache(c);
    if (aborted) return false;

    wchar_t wide_url[ICON_URL_MAX];
    if (!utf8_to_wide(url_utf8, wide_url, sizeof wide_url / sizeof wide_url[0])) return false;

    wchar_t host[256] = { 0 };
    wchar_t path[ICON_URL_MAX] = { 0 };
    wchar_t extra[ICON_URL_MAX] = { 0 };
    URL_COMPONENTSW parts;
    memset(&parts, 0, sizeof parts);
    parts.dwStructSize = sizeof parts;
    parts.lpszHostName = host;
    parts.dwHostNameLength = (DWORD)(sizeof host / sizeof host[0]);
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = (DWORD)(sizeof path / sizeof path[0]);
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = (DWORD)(sizeof extra / sizeof extra[0]);

    if (!WinHttpCrackUrl(wide_url, 0, 0, &parts) || !host[0] ||
        parts.nScheme != INTERNET_SCHEME_HTTPS) {
        return false;
    }

    wchar_t full_path[ICON_URL_MAX];
    int pn = _snwprintf(full_path, sizeof full_path / sizeof full_path[0],
                        L"%ls%ls", path[0] ? path : L"/", extra);
    if (pn <= 0 || pn >= (int)(sizeof full_path / sizeof full_path[0])) return false;

    HINTERNET connect = NULL;
    bool owned_connect = false;
    HINTERNET request = NULL;
    uint8_t *buf = NULL;
    size_t len = 0;
    bool ok = false;
    bool transport_err = false;

    do {
        if (conn) {
            if (!conn->connect || conn->port != parts.nPort || _wcsicmp(conn->host, host) != 0) {
                close_worker_conn(conn);
                conn->connect = WinHttpConnect(session, host, parts.nPort, 0);
                if (conn->connect) {
                    wcsncpy(conn->host, host, (sizeof conn->host / sizeof conn->host[0]) - 1);
                    conn->host[(sizeof conn->host / sizeof conn->host[0]) - 1] = L'\0';
                    conn->port = parts.nPort;
                }
            }
            connect = conn->connect;
        } else {
            connect = WinHttpConnect(session, host, parts.nPort, 0);
            owned_connect = (connect != NULL);
        }
        if (!connect) break;

        request = WinHttpOpenRequest(connect, L"GET", full_path, NULL, WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (!request) {
            transport_err = true;
            break;
        }

        lock_cache(c);
        if (c->shutdown) {
            unlock_cache(c);
            WinHttpCloseHandle(request);
            request = NULL;
            break;
        }
        c->remote_reqs[worker_idx] = request;
        unlock_cache(c);

        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(request, NULL)) {
            transport_err = true;
            break;
        }

        DWORD status = 0;
        DWORD status_size = sizeof status;
        if (!WinHttpQueryHeaders(request,
                                 WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size,
                                 WINHTTP_NO_HEADER_INDEX)) {
            transport_err = true;
            break;
        }
        if (status_out) *status_out = status;
        if (status != 200) break;

        size_t cap = 4096;
        buf = malloc(cap + 1);
        if (!buf) break;

        bool read_err = false;
        for (;;) {
            lock_cache(c);
            aborted = c->shutdown;
            unlock_cache(c);
            if (aborted) {
                read_err = true;
                break;
            }

            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(request, &avail)) {
                read_err = true;
                transport_err = true;
                break;
            }
            if (avail == 0) break;
            if (len + (size_t)avail > max_bytes) {
                read_err = true;
                break;
            }
            if (len + (size_t)avail > cap) {
                while (cap < len + (size_t)avail) cap *= 2;
                if (cap > max_bytes) cap = max_bytes;
                uint8_t *grown = realloc(buf, cap + 1);
                if (!grown) {
                    read_err = true;
                    break;
                }
                buf = grown;
            }
            DWORD got = 0;
            if (!WinHttpReadData(request, buf + len, avail, &got)) {
                read_err = true;
                transport_err = true;
                break;
            }
            if (got == 0) break;
            len += (size_t)got;
        }
        if (!read_err && len > 0) {
            buf[len] = '\0';
            ok = true;
        }
    } while (0);

    close_worker_http_req(c, worker_idx);
    if (owned_connect && connect) WinHttpCloseHandle(connect);
    else if (transport_err && conn) close_worker_conn(conn);

    if (ok) {
        *bytes_out = buf;
        *len_out = len;
        return true;
    }
    free(buf);
    return false;
}

static bool download_and_decode_icon_url(app_icon_cache *c, int worker_idx, HINTERNET session,
                                         worker_http_conn *conn,
                                         IWICImagingFactory *factory, const char *url,
                                         const char *pkg_id,
                                         uint8_t out_rgba[ICON_RGBA_BYTES]) {
    uint8_t *bytes = NULL;
    size_t len = 0;
    DWORD status = 0;
    if (!http_get_https_bytes(c, worker_idx, session, conn, url, ICON_HTTP_MAX_BYTES,
                              &bytes, &len, &status)) {
        return false;
    }

    bool decoded = len > 32 && decode_image_memory_rgba48(factory, bytes, len, out_rgba);
    if (decoded && pkg_id && pkg_id[0]) {
        save_rgba48_cache_file(c, pkg_id, out_rgba, false);
    }
    free(bytes);
    return decoded;
}

static bool resolve_msstore_icon(app_icon_cache *c, int worker_idx, HINTERNET session,
                                 worker_http_conn *conn,
                                 IWICImagingFactory *factory, const char *pkg_id,
                                 uint8_t out_rgba[ICON_RGBA_BYTES]) {
    char api_url[256];
    int n = snprintf(api_url, sizeof api_url,
                     "https://storeedgefd.dsx.mp.microsoft.com/v9.0/products/%s"
                     "?market=US&locale=en-US&deviceFamily=Windows.Desktop",
                     pkg_id);
    if (n <= 0 || n >= (int)sizeof api_url) return false;

    uint8_t *json_bytes = NULL;
    size_t json_len = 0;
    DWORD status = 0;
    if (!http_get_https_bytes(c, worker_idx, session, conn, api_url, ICON_HTTP_MAX_BYTES,
                              &json_bytes, &json_len, &status)) {
        return false;
    }

    char logo_url[ICON_URL_MAX];
    bool has_logo = app_icons_parse_store_logo_url((const char *)json_bytes,
                                                   logo_url, sizeof logo_url);
    free(json_bytes);
    if (!has_logo) return false;

    return download_and_decode_icon_url(c, worker_idx, session, conn, factory,
                                        logo_url, pkg_id, out_rgba);
}

static bool push_candidate_url(char list[][ICON_URL_MAX], size_t *count, size_t max_count,
                               const char *url) {
    if (!url || !url[0] || *count >= max_count) return false;
    for (size_t i = 0; i < *count; ++i) {
        if (strcmp(list[i], url) == 0) return false;
    }
    snprintf(list[*count], ICON_URL_MAX, "%s", url);
    (*count)++;
    return true;
}

static bool fetch_winget_manifest_urls(app_icon_cache *c, int worker_idx, HINTERNET session,
                                       worker_http_conn *conn,
                                       const char *pkg_id, const char *version,
                                       char *pkg_url_out, size_t pkg_cap,
                                       char *pub_url_out, size_t pub_cap) {
    pkg_url_out[0] = '\0';
    pub_url_out[0] = '\0';

    char url[ICON_URL_MAX];
    if (!app_icons_build_winget_manifest_url(pkg_id, version, "en-US", url, sizeof url)) {
        return false;
    }

    uint8_t *yaml_bytes = NULL;
    size_t yaml_len = 0;
    DWORD status = 0;
    if (http_get_https_bytes(c, worker_idx, session, conn, url, ICON_HTTP_MAX_BYTES,
                             &yaml_bytes, &yaml_len, &status)) {
        app_icons_extract_yaml_field((const char *)yaml_bytes, "PackageUrl", pkg_url_out, pkg_cap);
        app_icons_extract_yaml_field((const char *)yaml_bytes, "PublisherUrl", pub_url_out, pub_cap);
        free(yaml_bytes);
        if (pkg_url_out[0] != '\0' || pub_url_out[0] != '\0') return true;
        /* Secondary en-US locale overrides often omit PackageUrl/PublisherUrl; check DefaultLocale. */
    } else if (status != 404) {
        return false;
    }

    /* Fall back to version/singleton manifest when default locale is non-en-US (e.g. zh-CN). */
    if (!app_icons_build_winget_manifest_url(pkg_id, version, NULL, url, sizeof url)) {
        return false;
    }

    if (!http_get_https_bytes(c, worker_idx, session, conn, url, ICON_HTTP_MAX_BYTES,
                              &yaml_bytes, &yaml_len, &status)) {
        return false;
    }

    app_icons_extract_yaml_field((const char *)yaml_bytes, "PackageUrl", pkg_url_out, pkg_cap);
    app_icons_extract_yaml_field((const char *)yaml_bytes, "PublisherUrl", pub_url_out, pub_cap);
    if (pkg_url_out[0] || pub_url_out[0]) {
        free(yaml_bytes);
        return true;
    }

    char def_locale[32] = "";
    bool has_loc = app_icons_extract_yaml_field((const char *)yaml_bytes, "DefaultLocale",
                                                def_locale, sizeof def_locale);
    free(yaml_bytes);
    if (!has_loc || winget_str_eq_ci(def_locale, "en-US")) return false;

    if (!app_icons_build_winget_manifest_url(pkg_id, version, def_locale, url, sizeof url)) {
        return false;
    }
    if (!http_get_https_bytes(c, worker_idx, session, conn, url, ICON_HTTP_MAX_BYTES,
                              &yaml_bytes, &yaml_len, &status)) {
        return false;
    }
    app_icons_extract_yaml_field((const char *)yaml_bytes, "PackageUrl", pkg_url_out, pkg_cap);
    app_icons_extract_yaml_field((const char *)yaml_bytes, "PublisherUrl", pub_url_out, pub_cap);
    free(yaml_bytes);
    return pkg_url_out[0] != '\0' || pub_url_out[0] != '\0';
}

static bool try_favicon_candidates(app_icon_cache *c, int worker_idx, HINTERNET session,
                                   worker_http_conn *conn, IWICImagingFactory *factory,
                                   const char *pkg_id, const char *pkg_url, const char *pub_url,
                                   uint8_t out_rgba[ICON_RGBA_BYTES]) {
    char pkg_host[128] = "";
    char pkg_gh_owner[64] = "";
    char pub_host[128] = "";
    char pub_gh_owner[64] = "";
    app_icons_extract_url_target(pkg_url, pkg_host, sizeof pkg_host,
                                 pkg_gh_owner, sizeof pkg_gh_owner);
    app_icons_extract_url_target(pub_url, pub_host, sizeof pub_host,
                                 pub_gh_owner, sizeof pub_gh_owner);

    char candidates[6][ICON_URL_MAX];
    size_t cand_count = 0;
    char tmp[ICON_URL_MAX];

    if (pkg_host[0] && !is_generic_hosting_domain(pkg_host)) {
        if (app_icons_build_favicon_url(pkg_url, tmp, sizeof tmp)) {
            push_candidate_url(candidates, &cand_count, 6, tmp);
        }
        if (snprintf(tmp, sizeof tmp, "https://icons.duckduckgo.com/ip3/%s.ico", pkg_host) < (int)sizeof tmp) {
            push_candidate_url(candidates, &cand_count, 6, tmp);
        }
    }

    if (pub_host[0] && !is_generic_hosting_domain(pub_host) &&
        (!pkg_host[0] || !winget_str_eq_ci(pub_host, pkg_host))) {
        if (app_icons_build_favicon_url(pub_url, tmp, sizeof tmp)) {
            push_candidate_url(candidates, &cand_count, 6, tmp);
        }
        if (snprintf(tmp, sizeof tmp, "https://icons.duckduckgo.com/ip3/%s.ico", pub_host) < (int)sizeof tmp) {
            push_candidate_url(candidates, &cand_count, 6, tmp);
        }
    }

    const char *gh_owner = pkg_gh_owner[0] ? pkg_gh_owner : pub_gh_owner;
    if (gh_owner[0]) {
        if (snprintf(tmp, sizeof tmp, "https://github.com/%s.png?size=64", gh_owner) < (int)sizeof tmp) {
            push_candidate_url(candidates, &cand_count, 6, tmp);
        }
    }

    for (size_t i = 0; i < cand_count; ++i) {
        if (download_and_decode_icon_url(c, worker_idx, session, conn, factory,
                                         candidates[i], pkg_id, out_rgba)) {
            return true;
        }
    }
    return false;
}

static bool resolve_winget_icon(app_icon_cache *c, int worker_idx, HINTERNET session,
                                worker_http_conn *conn,
                                IWICImagingFactory *factory, const char *pkg_id,
                                const char *version, const char *homepage_url,
                                uint8_t out_rgba[ICON_RGBA_BYTES]) {
    /* Fast path: when a curated homepage URL is already provided, try it directly
     * without hitting GitHub for the WinGet YAML manifest first. */
    if (homepage_url && homepage_url[0]) {
        if (try_favicon_candidates(c, worker_idx, session, conn, factory,
                                   pkg_id, homepage_url, "", out_rgba)) {
            return true;
        }
    }

    char pkg_url[512] = "";
    char pub_url[512] = "";
    if (version && version[0]) {
        fetch_winget_manifest_urls(c, worker_idx, session, conn, pkg_id, version,
                                   pkg_url, sizeof pkg_url,
                                   pub_url, sizeof pub_url);
    }
    if (!pkg_url[0] && !pub_url[0]) {
        return false;
    }
    return try_favicon_candidates(c, worker_idx, session, conn, factory,
                                  pkg_id, pkg_url, pub_url, out_rgba);
}

static bool resolve_remote_icon(app_icon_cache *c, int worker_idx, HINTERNET session,
                                worker_http_conn *conn,
                                IWICImagingFactory *factory, const char *pkg_id,
                                const char *version, const char *source,
                                const char *homepage_url,
                                uint8_t out_rgba[ICON_RGBA_BYTES]) {
    if (!c || !factory || !pkg_id || !pkg_id[0]) return false;

    bool from_local = false;
    if (load_rgba48_cache_file(c, pkg_id, out_rgba, &from_local)) {
        return true;
    }

    wchar_t legacy_path[MAX_PATH] = { 0 };
    if (build_pkg_cache_path(c, pkg_id, legacy_path, MAX_PATH) &&
        GetFileAttributesW(legacy_path) != INVALID_FILE_ATTRIBUTES) {
        if (decode_image_file_rgba48(factory, legacy_path, out_rgba)) {
            save_rgba48_cache_file(c, pkg_id, out_rgba, false);
            return true;
        }
    }

    if (has_fresh_miss_marker(c, pkg_id)) return false;
    if (!session) return false;

    bool ok = false;
    if (app_icons_is_msstore_id(pkg_id, source)) {
        ok = resolve_msstore_icon(c, worker_idx, session, conn, factory, pkg_id, out_rgba);
    } else {
        ok = resolve_winget_icon(c, worker_idx, session, conn, factory, pkg_id, version,
                                 homepage_url, out_rgba);
    }
    if (!ok) {
        lock_cache(c);
        bool aborted = c->shutdown;
        unlock_cache(c);
        if (!aborted) {
            write_miss_marker(c, pkg_id);
        }
    }
    return ok;
}

/* ---------------- Worker Threads ---------------- */

static void mark_slot_decoded_locked(app_icon_cache *c, icon_slot *slot,
                                     uint8_t *rgba, bool from_local) {
    free(slot->rgba);
    slot->rgba = rgba;
    slot->from_local = from_local;
    if (slot->state != ICON_STATE_DECODED) {
        c->decoded_count++;
        slot->state = ICON_STATE_DECODED;
    }
}

static size_t find_slot_locked(const app_icon_cache *cache, const char *pkg_id) {
    uint32_t mask = ICON_SLOT_HASH_CAP - 1;
    uint32_t h = fnv1a_ci32(pkg_id) & mask;
    for (uint32_t step = 0; step < ICON_SLOT_HASH_CAP; ++step) {
        uint16_t entry = cache->slot_hash[(h + step) & mask];
        if (entry == 0) return ICON_CACHE_CAP;
        size_t idx = (size_t)(entry - 1);
        if (idx < cache->slot_count && winget_str_eq_ci(cache->slots[idx].pkg_id, pkg_id)) {
            return idx;
        }
    }
    return ICON_CACHE_CAP;
}

static void insert_slot_hash_locked(app_icon_cache *cache, const char *pkg_id, size_t idx) {
    uint32_t mask = ICON_SLOT_HASH_CAP - 1;
    uint32_t h = fnv1a_ci32(pkg_id) & mask;
    for (uint32_t step = 0; step < ICON_SLOT_HASH_CAP; ++step) {
        uint32_t pos = (h + step) & mask;
        if (cache->slot_hash[pos] == 0) {
            cache->slot_hash[pos] = (uint16_t)(idx + 1);
            return;
        }
    }
}

static DWORD WINAPI remote_worker_main(LPVOID param) {
    remote_worker_ctx *ctx = param;
    app_icon_cache *c = ctx->cache;
    int worker_idx = ctx->worker_index;

    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory *factory = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory))) {
        factory = NULL;
    }
    HINTERNET session = open_icon_http_session();
    worker_http_conn conn;
    memset(&conn, 0, sizeof conn);

    for (;;) {
        WaitForSingleObject(c->ev_remote, INFINITE);

        for (;;) {
            size_t slot_idx = ICON_CACHE_CAP;
            uint64_t best_prio = 0;
            char pkg_id[WINGET_ID_MAX] = "";
            char version[WINGET_VERSION_MAX] = "";
            char source[WINGET_SOURCE_MAX] = "";
            char homepage_url[256] = "";

            lock_cache(c);
            if (c->shutdown) {
                unlock_cache(c);
                goto done;
            }
            for (size_t i = 0; i < c->slot_count; ++i) {
                if (c->slots[i].state == ICON_STATE_PENDING_REMOTE &&
                    (slot_idx >= ICON_CACHE_CAP || c->slots[i].priority >= best_prio)) {
                    slot_idx = i;
                    best_prio = c->slots[i].priority;
                }
            }
            if (slot_idx < ICON_CACHE_CAP) {
                icon_slot *slot = &c->slots[slot_idx];
                slot->state = ICON_STATE_RESOLVING_REMOTE;
                snprintf(pkg_id, sizeof pkg_id, "%s", slot->pkg_id);
                snprintf(version, sizeof version, "%s", slot->version);
                snprintf(source, sizeof source, "%s", slot->source);
                snprintf(homepage_url, sizeof homepage_url, "%s", slot->homepage_url);
                c->remote_active++;
            } else {
                ResetEvent(c->ev_remote);
            }
            unlock_cache(c);

            if (slot_idx >= ICON_CACHE_CAP) break;

            uint8_t *rgba = NULL;
            bool got_remote = false;
            if (factory) {
                rgba = malloc(ICON_RGBA_BYTES);
                if (rgba) {
                    got_remote = resolve_remote_icon(c, worker_idx, session, &conn, factory,
                                                     pkg_id, version, source, homepage_url, rgba);
                    if (!got_remote) {
                        free(rgba);
                        rgba = NULL;
                    }
                }
            }

            bool wake = false;
            lock_cache(c);
            c->remote_active--;
            if (!c->shutdown && slot_idx < c->slot_count) {
                icon_slot *slot = &c->slots[slot_idx];
                if (slot->state == ICON_STATE_RESOLVING_REMOTE) {
                    if (got_remote) {
                        mark_slot_decoded_locked(c, slot, rgba, false);
                        rgba = NULL;
                        wake = true;
                    } else {
                        slot->state = ICON_STATE_NONE;
                    }
                }
            }
            unlock_cache(c);
            free(rgba);
            if (wake) notify_icon_wakeup(c);
        }
    }

done:
    close_worker_http_req(c, worker_idx);
    close_worker_conn(&conn);
    if (session) WinHttpCloseHandle(session);
    if (factory) IWICImagingFactory_Release(factory);
    if (SUCCEEDED(co_hr)) CoUninitialize();
    return 0;
}

static void ensure_remote_workers_locked(app_icon_cache *c) {
    if (c->remote_started || c->shutdown || c->screenshot_mode || !c->ev_remote) return;
    c->remote_started = true;
    for (int i = 0; i < ICON_REMOTE_WORKERS; ++i) {
        c->remote_ctx[i].cache = c;
        c->remote_ctx[i].worker_index = i;
        c->th_remote[i] = CreateThread(NULL, 0, remote_worker_main, &c->remote_ctx[i], 0, NULL);
    }
}

static DWORD WINAPI local_worker_main(LPVOID param) {
    app_icon_cache *c = param;
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory *factory = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
                                &IID_IWICImagingFactory, (void **)&factory))) {
        factory = NULL;
        app_log_warn("Could not initialize WIC imaging factory for app icons");
    }

    IShellLinkW *shell_link = NULL;
    IPersistFile *persist_file = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IShellLinkW, (void **)&shell_link))) {
        if (FAILED(IShellLinkW_QueryInterface(shell_link, &IID_IPersistFile,
                                              (void **)&persist_file))) {
            IShellLinkW_Release(shell_link);
            shell_link = NULL;
            persist_file = NULL;
        }
    }

    for (;;) {
        WaitForSingleObject(c->ev_local, INFINITE);

        for (;;) {
            bool do_index = false;
            bool only_local_upgrade = false;
            size_t slot_idx = ICON_CACHE_CAP;
            uint64_t best_prio = 0;
            char pkg_id[WINGET_ID_MAX] = "";
            char name[WINGET_NAME_MAX] = "";

            lock_cache(c);
            if (c->shutdown) {
                c->local_busy = false;
                unlock_cache(c);
                goto done;
            }
            if (c->index_dirty) {
                do_index = true;
                c->index_dirty = false;
                c->local_busy = true;
            } else {
                for (size_t i = 0; i < c->slot_count; ++i) {
                    if (c->slots[i].state == ICON_STATE_PENDING_LOCAL || c->slots[i].retry_local) {
                        if (slot_idx >= ICON_CACHE_CAP || c->slots[i].priority >= best_prio) {
                            slot_idx = i;
                            best_prio = c->slots[i].priority;
                        }
                    }
                }
                if (slot_idx < ICON_CACHE_CAP) {
                    icon_slot *slot = &c->slots[slot_idx];
                    only_local_upgrade = (slot->state != ICON_STATE_PENDING_LOCAL && slot->retry_local);
                    slot->retry_local = false;
                    snprintf(pkg_id, sizeof pkg_id, "%s", slot->pkg_id);
                    snprintf(name, sizeof name, "%s", slot->name);
                    c->local_busy = true;
                } else {
                    c->local_busy = false;
                }
            }
            unlock_cache(c);

            if (do_index) {
                rebuild_local_index(c);
                lock_cache(c);
                c->index_built = true;
                unlock_cache(c);
                continue;
            }

            if (slot_idx >= ICON_CACHE_CAP) break;

            uint8_t *rgba = malloc(ICON_RGBA_BYTES);
            bool got_icon = false;
            bool icon_from_local = false;

            if (rgba) {
                /* Fast path: check pre-scaled 48x48 RGBA disk cache (~0.04 ms) before
                 * touching Registry, Start Menu, PE resources, or WIC. */
                if (!only_local_upgrade) {
                    if (load_rgba48_cache_file(c, pkg_id, rgba, &icon_from_local)) {
                        got_icon = true;
                    } else if (factory) {
                        wchar_t legacy_path[MAX_PATH] = { 0 };
                        if (build_pkg_cache_path(c, pkg_id, legacy_path, MAX_PATH) &&
                            GetFileAttributesW(legacy_path) != INVALID_FILE_ATTRIBUTES &&
                            decode_image_file_rgba48(factory, legacy_path, rgba)) {
                            save_rgba48_cache_file(c, pkg_id, rgba, false);
                            icon_from_local = false;
                            got_icon = true;
                        }
                    }
                }

                if (!got_icon && factory) {
                    if (!c->index_built) {
                        rebuild_local_index(c);
                        lock_cache(c);
                        c->index_built = true;
                        unlock_cache(c);
                    }
                    if (resolve_local_icon(c, factory, shell_link, persist_file,
                                           pkg_id, name, rgba)) {
                        save_rgba48_cache_file(c, pkg_id, rgba, true);
                        icon_from_local = true;
                        got_icon = true;
                    }
                }

                if (!got_icon) {
                    free(rgba);
                    rgba = NULL;
                }
            }

            bool skip_remote_due_to_miss = false;
            if (!got_icon && !only_local_upgrade) {
                skip_remote_due_to_miss = has_fresh_miss_marker(c, pkg_id);
            }

            bool wake = false;
            lock_cache(c);
            if (!c->shutdown && slot_idx < c->slot_count) {
                icon_slot *slot = &c->slots[slot_idx];
                if (got_icon) {
                    mark_slot_decoded_locked(c, slot, rgba, icon_from_local);
                    rgba = NULL;
                    wake = true;
                } else if (!only_local_upgrade) {
                    if (slot->allow_remote && !skip_remote_due_to_miss) {
                        slot->state = ICON_STATE_PENDING_REMOTE;
                        ensure_remote_workers_locked(c);
                        if (c->ev_remote) SetEvent(c->ev_remote);
                    } else {
                        slot->state = ICON_STATE_NONE;
                    }
                }
            }
            unlock_cache(c);
            free(rgba);
            if (wake) notify_icon_wakeup(c);
        }
    }

done:
    if (persist_file) IPersistFile_Release(persist_file);
    if (shell_link) IShellLinkW_Release(shell_link);
    if (factory) IWICImagingFactory_Release(factory);
    if (SUCCEEDED(co_hr)) CoUninitialize();
    return 0;
}

/* ---------------- Public API ---------------- */

app_icon_cache *app_icons_create(bool screenshot_mode) {
    app_icon_cache *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    InitializeCriticalSection(&c->mu);
    c->screenshot_mode = screenshot_mode;

    if (!screenshot_mode) {
        init_disk_cache_dir(c);
        c->ev_local = CreateEventW(NULL, FALSE, FALSE, NULL);
        c->ev_remote = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!c->ev_local || !c->ev_remote) {
            app_icons_destroy(c);
            return NULL;
        }
        c->th_local = CreateThread(NULL, 0, local_worker_main, c, 0, NULL);
        if (!c->th_local) {
            app_icons_destroy(c);
            return NULL;
        }
    }
    return c;
}

void app_icons_set_wakeup(app_icon_cache *cache, app_icons_wakeup_fn fn, void *user) {
    if (!cache) return;
    lock_cache(cache);
    cache->wakeup_fn = fn;
    cache->wakeup_user = user;
    unlock_cache(cache);
}

void app_icons_destroy(app_icon_cache *cache) {
    if (!cache) return;
    HINTERNET reqs[ICON_REMOTE_WORKERS] = { 0 };
    lock_cache(cache);
    cache->shutdown = true;
    cache->wakeup_fn = NULL;
    cache->wakeup_user = NULL;
    for (int i = 0; i < ICON_REMOTE_WORKERS; ++i) {
        reqs[i] = cache->remote_reqs[i];
        cache->remote_reqs[i] = NULL;
    }
    if (cache->ev_local) SetEvent(cache->ev_local);
    if (cache->ev_remote) SetEvent(cache->ev_remote);
    unlock_cache(cache);

    for (int i = 0; i < ICON_REMOTE_WORKERS; ++i) {
        if (reqs[i]) WinHttpCloseHandle(reqs[i]);
    }

    HANDLE threads[1 + ICON_REMOTE_WORKERS];
    DWORD tcount = 0;
    if (cache->th_local) threads[tcount++] = cache->th_local;
    for (int i = 0; i < ICON_REMOTE_WORKERS; ++i) {
        if (cache->th_remote[i]) threads[tcount++] = cache->th_remote[i];
    }
    if (tcount > 0) {
        WaitForMultipleObjects(tcount, threads, TRUE, INFINITE);
    }
    for (DWORD i = 0; i < tcount; ++i) {
        CloseHandle(threads[i]);
    }
    if (cache->ev_local) CloseHandle(cache->ev_local);
    if (cache->ev_remote) CloseHandle(cache->ev_remote);

    for (size_t i = 0; i < cache->slot_count; ++i) {
        free(cache->slots[i].rgba);
    }
    free(cache->local_entries);
    DeleteCriticalSection(&cache->mu);
    free(cache);
}

void app_icons_refresh_index(app_icon_cache *cache) {
    if (!cache || cache->screenshot_mode) return;
    lock_cache(cache);
    cache->index_dirty = true;
    for (size_t i = 0; i < cache->slot_count; ++i) {
        icon_slot *slot = &cache->slots[i];
        if (!slot->from_local &&
            (slot->state == ICON_STATE_NONE || slot->state == ICON_STATE_READY)) {
            slot->retry_local = true;
        }
    }
    if (cache->ev_local) SetEvent(cache->ev_local);
    unlock_cache(cache);
}

static bool has_pending_work_locked(const app_icon_cache *cache) {
    if (cache->local_busy || cache->index_dirty || cache->remote_active > 0 ||
        cache->decoded_count > 0) {
        return true;
    }
    for (size_t i = 0; i < cache->slot_count; ++i) {
        const icon_slot *slot = &cache->slots[i];
        if (slot->state == ICON_STATE_PENDING_LOCAL ||
            slot->state == ICON_STATE_PENDING_REMOTE ||
            slot->state == ICON_STATE_RESOLVING_REMOTE ||
            slot->state == ICON_STATE_DECODED ||
            slot->retry_local) {
            return true;
        }
    }
    return false;
}

bool app_icons_is_busy(app_icon_cache *cache) {
    if (!cache || cache->screenshot_mode) return false;
    lock_cache(cache);
    bool busy = has_pending_work_locked(cache);
    unlock_cache(cache);
    return busy;
}

void app_icons_poll(app_icon_cache *cache, cui_ctx *ui) {
    if (!cache || !ui || cache->screenshot_mode) return;

    int uploaded = 0;
    size_t count = 0;
    uint32_t decoded_pending = 0;
    lock_cache(cache);
    count = cache->slot_count;
    decoded_pending = cache->decoded_count;
    unlock_cache(cache);

    if (decoded_pending > 0) {
        for (size_t i = 0; i < count && uploaded < ICON_MAX_UPLOADS_PER_FRAME; ++i) {
            uint8_t *rgba = NULL;
            cui_texture old_tex = 0;

            lock_cache(cache);
            icon_slot *slot = &cache->slots[i];
            if (slot->state == ICON_STATE_DECODED && slot->rgba) {
                rgba = slot->rgba;
                slot->rgba = NULL;
                old_tex = slot->tex;
                slot->state = ICON_STATE_UPLOADING;
                if (cache->decoded_count > 0) cache->decoded_count--;
            }
            unlock_cache(cache);

            if (rgba) {
                cui_texture tex = cui_image_create(ui, ICON_TEX_SIZE, ICON_TEX_SIZE, rgba);
                free(rgba);
                if (old_tex) cui_image_destroy(ui, old_tex);

                lock_cache(cache);
                cache->slots[i].tex = tex;
                if (cache->slots[i].state == ICON_STATE_UPLOADING) {
                    cache->slots[i].state = tex ? ICON_STATE_READY : ICON_STATE_NONE;
                }
                unlock_cache(cache);
                ++uploaded;
            }
        }
    }

    lock_cache(cache);
    bool busy = has_pending_work_locked(cache);
    bool has_wakeup = cache->wakeup_fn != NULL;
    unlock_cache(cache);

    if (uploaded > 0) {
        cui_request_redraw(ui);
    }
    if (busy) {
        cui_request_wakeup(ui, has_wakeup ? 0.25f : 0.08f);
    }
}

static cui_texture icons_get_internal(app_icon_cache *cache, const char *pkg_id,
                                      const char *name, const char *version,
                                      const char *source, const char *homepage_url,
                                      bool allow_remote) {
    if (!cache || cache->screenshot_mode || !pkg_id || !pkg_id[0]) return 0;

    cui_texture tex = 0;

    lock_cache(cache);
    size_t existing = find_slot_locked(cache, pkg_id);
    if (existing < cache->slot_count) {
        icon_slot *slot = &cache->slots[existing];
        tex = slot->tex;
        bool added_hint = false;
        if (version && version[0] && !slot->version[0]) {
            snprintf(slot->version, sizeof slot->version, "%s", version);
            added_hint = true;
        }
        if (source && source[0] && !slot->source[0]) {
            snprintf(slot->source, sizeof slot->source, "%s", source);
        }
        if (homepage_url && homepage_url[0] && !slot->homepage_url[0]) {
            snprintf(slot->homepage_url, sizeof slot->homepage_url, "%s", homepage_url);
            added_hint = true;
        }
        if (allow_remote && (!slot->allow_remote || added_hint)) {
            slot->allow_remote = true;
            if (slot->state == ICON_STATE_NONE) {
                slot->priority = ++cache->priority_clock;
                if (slot->retry_local) {
                    slot->retry_local = false;
                    slot->state = ICON_STATE_PENDING_LOCAL;
                    if (cache->ev_local) SetEvent(cache->ev_local);
                } else {
                    slot->state = ICON_STATE_PENDING_REMOTE;
                    ensure_remote_workers_locked(cache);
                    if (cache->ev_remote) SetEvent(cache->ev_remote);
                }
            }
        } else if (allow_remote &&
                   (slot->state == ICON_STATE_PENDING_LOCAL ||
                    slot->state == ICON_STATE_PENDING_REMOTE)) {
            slot->priority = ++cache->priority_clock;
        }
        unlock_cache(cache);
        return tex;
    }

    if (cache->slot_count < ICON_CACHE_CAP) {
        size_t new_idx = cache->slot_count++;
        icon_slot *slot = &cache->slots[new_idx];
        memset(slot, 0, sizeof *slot);
        snprintf(slot->pkg_id, sizeof slot->pkg_id, "%s", pkg_id);
        snprintf(slot->name, sizeof slot->name, "%s", (name && name[0]) ? name : pkg_id);
        if (version && version[0]) {
            snprintf(slot->version, sizeof slot->version, "%s", version);
        }
        if (source && source[0]) {
            snprintf(slot->source, sizeof slot->source, "%s", source);
        }
        if (homepage_url && homepage_url[0]) {
            snprintf(slot->homepage_url, sizeof slot->homepage_url, "%s", homepage_url);
        }
        slot->allow_remote = allow_remote;
        slot->state = ICON_STATE_PENDING_LOCAL;
        slot->priority = ++cache->priority_clock;
        insert_slot_hash_locked(cache, pkg_id, new_idx);
        if (cache->ev_local) SetEvent(cache->ev_local);
    }
    unlock_cache(cache);
    return 0;
}

cui_texture app_icons_get(app_icon_cache *cache, const char *pkg_id,
                          const char *name) {
    return icons_get_internal(cache, pkg_id, name, NULL, NULL, NULL, false);
}

cui_texture app_icons_get_discover(app_icon_cache *cache, const char *pkg_id,
                                   const char *name, const char *version,
                                   const char *source) {
    return icons_get_internal(cache, pkg_id, name, version, source, NULL, true);
}

cui_texture app_icons_get_discover_url(app_icon_cache *cache, const char *pkg_id,
                                       const char *name, const char *version,
                                       const char *source, const char *homepage_url) {
    return icons_get_internal(cache, pkg_id, name, version, source, homepage_url, true);
}
