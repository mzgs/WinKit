#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <windows.h>
#include "cleaner_dupes.h"
#include "cleaner_analyzer.h"
#include "cleaner_model.h"
#include "app_log.h"
#include "winkit_common.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    DUPES_MAX_DEPTH = 64,
    DUPES_PARTIAL_CHUNK = 4096,
};

/* ---------------- String & path helpers ---------------- */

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

static void wide_to_utf8(const wchar_t *w, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!w || !w[0]) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, (int)cap, NULL, NULL);
    if (n <= 0) out[0] = '\0';
    else out[cap - 1] = '\0';
}

static bool normalize_local_path(const char *in, char *out, size_t cap) {
    if (!in || !in[0] || !out || cap < 4) return false;
    while (*in == ' ' || *in == '\t') ++in;
    size_t len = strlen(in);
    while (len > 0 && (in[len - 1] == ' ' || in[len - 1] == '\t')) --len;
    if (len < 2 || len >= cap) return false;
    if (!isalpha((unsigned char)in[0]) || in[1] != ':') return false;

    size_t o = 0;
    out[o++] = (char)toupper((unsigned char)in[0]);
    out[o++] = ':';
    if (len == 2) {
        out[o++] = '\\';
        out[o] = '\0';
        return true;
    }
    if (in[2] != '\\' && in[2] != '/') return false;

    bool prev_slash = false;
    for (size_t i = 2; i < len; ++i) {
        char c = (in[i] == '/') ? '\\' : in[i];
        if (c == '\\') {
            if (prev_slash) continue;
            prev_slash = true;
        } else {
            prev_slash = false;
        }
        if (o + 1 >= cap) return false;
        out[o++] = c;
    }
    while (o > 3 && out[o - 1] == '\\') --o;
    out[o] = '\0';
    return o >= 3;
}

static void join_path_utf8(const char *base, const char *child, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!base || !base[0]) return;
    if (!child || !child[0]) {
        snprintf(out, cap, "%s", base);
        return;
    }
    size_t blen = strlen(base);
    bool has_slash = blen > 0 && (base[blen - 1] == '\\' || base[blen - 1] == '/');
    snprintf(out, cap, "%s%s%s", base, has_slash ? "" : "\\", child);
}

static uint64_t filetime_to_u64(FILETIME ft) {
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

static void format_filetime_local(uint64_t ft_u64, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (ft_u64 == 0) {
        snprintf(out, cap, "—");
        return;
    }
    FILETIME ft, lft;
    ft.dwLowDateTime = (DWORD)(ft_u64 & 0xFFFFFFFFULL);
    ft.dwHighDateTime = (DWORD)(ft_u64 >> 32);
    SYSTEMTIME st;
    if (FileTimeToLocalFileTime(&ft, &lft) && FileTimeToSystemTime(&lft, &st)) {
        snprintf(out, cap, "%04u-%02u-%02u %02u:%02u",
                 (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
                 (unsigned)st.wHour, (unsigned)st.wMinute);
    } else {
        snprintf(out, cap, "—");
    }
}

static const char *path_basename(const char *path) {
    if (!path) return "";
    const char *slash = strrchr(path, '\\');
    const char *fslash = strrchr(path, '/');
    if (fslash && (!slash || fslash > slash)) slash = fslash;
    return (slash && slash[1]) ? (slash + 1) : path;
}

/* ---------------- Pure filters & classifiers ---------------- */

const char *cleaner_dupes_stage_label(cleaner_dupes_stage stage) {
    switch (stage) {
    case CLEANER_DUPES_STAGE_WALKING:      return "Stage 1/3 · Grouping by size";
    case CLEANER_DUPES_STAGE_PARTIAL_HASH: return "Stage 2/3 · Partial head+tail hash";
    case CLEANER_DUPES_STAGE_FULL_HASH:    return "Stage 3/3 · Full SHA-256 verification";
    case CLEANER_DUPES_STAGE_DONE:         return "Complete";
    case CLEANER_DUPES_STAGE_IDLE:
    default:                               return "Idle";
    }
}

bool cleaner_dupes_is_skipped_dir(const char *full_dir_path) {
    if (!full_dir_path || !full_dir_path[0]) return true;
    char norm[CLEANER_DUPES_PATH_MAX];
    if (!normalize_local_path(full_dir_path, norm, sizeof norm)) return false;
    if (strlen(norm) <= 3) return false; /* Drive root itself is walkable */

    const char *p = norm + 3;
    const char *s0_start = p;
    while (*p && *p != '\\') ++p;
    size_t s0_len = (size_t)(p - s0_start);
    if (s0_len == 0 || s0_len >= 64) return false;

    char s0[64];
    memcpy(s0, s0_start, s0_len);
    s0[s0_len] = '\0';

    if (winkit_str_eq_ci(s0, "Windows") ||
        winkit_str_eq_ci(s0, "$Recycle.Bin") ||
        winkit_str_eq_ci(s0, "System Volume Information") ||
        winkit_str_eq_ci(s0, "Recovery") ||
        winkit_str_eq_ci(s0, "Boot") ||
        winkit_str_eq_ci(s0, "EFI") ||
        winkit_str_eq_ci(s0, "PerfLogs") ||
        winkit_str_eq_ci(s0, "$WINDOWS.~BT") ||
        winkit_str_eq_ci(s0, "$WinREAgent") ||
        winkit_str_eq_ci(s0, "Config.Msi") ||
        winkit_str_eq_ci(s0, "MSOCache")) {
        return true;
    }

    if (*p == '\\') {
        ++p;
        const char *s1_start = p;
        while (*p && *p != '\\') ++p;
        size_t s1_len = (size_t)(p - s1_start);
        if (s1_len > 0 && s1_len < 64) {
            char s1[64];
            memcpy(s1, s1_start, s1_len);
            s1[s1_len] = '\0';
            if ((winkit_str_eq_ci(s0, "Program Files") ||
                 winkit_str_eq_ci(s0, "Program Files (x86)")) &&
                winkit_str_eq_ci(s1, "WindowsApps")) {
                return true;
            }
            if (winkit_str_eq_ci(s0, "ProgramData") &&
                winkit_str_eq_ci(s1, "Microsoft")) {
                return true;
            }
        }
    }

    return false;
}

bool cleaner_dupes_matches_extensions(const char *filename, const char *ext_filter) {
    if (!ext_filter) return true;
    const char *p = ext_filter;
    while (*p && (*p == ' ' || *p == '\t' || *p == ',' || *p == ';')) ++p;
    if (*p == '\0') return true;
    if (!filename || !filename[0]) return false;

    const char *base = path_basename(filename);
    const char *dot = strrchr(base, '.');
    const char *file_ext = (dot && dot[1]) ? (dot + 1) : "";

    while (*p) {
        while (*p && (*p == ' ' || *p == '\t' || *p == ',' || *p == ';')) ++p;
        if (!*p) break;
        const char *tok_start = p;
        while (*p && *p != ',' && *p != ';' && *p != ' ' && *p != '\t') ++p;
        size_t tlen = (size_t)(p - tok_start);
        while (tlen > 0 && (tok_start[0] == '*' || tok_start[0] == '.')) {
            tok_start++;
            tlen--;
        }
        if (tlen == 0) return true; /* "*" or "*.*" matches all */

        if (file_ext[0] && strlen(file_ext) == tlen) {
            bool eq = true;
            for (size_t i = 0; i < tlen; ++i) {
                if (tolower((unsigned char)file_ext[i]) != tolower((unsigned char)tok_start[i])) {
                    eq = false;
                    break;
                }
            }
            if (eq) return true;
        }
    }
    return false;
}

/* ---------------- Result lifecycle ---------------- */

void cleaner_dupes_result_init(cleaner_dupes_result *res) {
    if (!res) return;
    memset(res, 0, sizeof *res);
}

void cleaner_dupes_result_free(cleaner_dupes_result *res) {
    if (!res) return;
    free(res->groups);
    free(res->files);
    memset(res, 0, sizeof *res);
}

bool cleaner_dupes_result_clone(const cleaner_dupes_result *src, cleaner_dupes_result *dst) {
    if (!dst) return false;
    cleaner_dupes_result_free(dst);
    if (!src) return true;

    *dst = *src;
    dst->groups = NULL;
    dst->files = NULL;

    if (src->group_count > 0) {
        dst->groups = malloc(src->group_count * sizeof(cleaner_dupe_group));
        if (!dst->groups) {
            memset(dst, 0, sizeof *dst);
            return false;
        }
        memcpy(dst->groups, src->groups, src->group_count * sizeof(cleaner_dupe_group));
    }
    if (src->file_count > 0) {
        dst->files = malloc(src->file_count * sizeof(cleaner_dupe_file));
        if (!dst->files) {
            free(dst->groups);
            memset(dst, 0, sizeof *dst);
            return false;
        }
        memcpy(dst->files, src->files, src->file_count * sizeof(cleaner_dupe_file));
    }
    return true;
}

/* ---------------- 3-Stage Pipeline ---------------- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} path_arena;

static bool arena_push(path_arena *a, const char *s, uint32_t *off_out) {
    size_t slen = strlen(s) + 1;
    if (a->len + slen > 0x7FFFFFFFu) return false;
    if (a->len + slen > a->cap) {
        size_t ncap = a->cap ? a->cap * 2 : 65536;
        while (ncap < a->len + slen) ncap *= 2;
        char *next = realloc(a->data, ncap);
        if (!next) return false;
        a->data = next;
        a->cap = ncap;
    }
    *off_out = (uint32_t)a->len;
    memcpy(a->data + a->len, s, slen);
    a->len += slen;
    return true;
}

typedef struct {
    uint64_t size;
    uint64_t modified_ft;
    uint32_t path_off;
} stage1_cand;

typedef struct {
    uint64_t size;
    uint64_t modified_ft;
    uint32_t path_off;
    char partial_hash[65];
    bool valid;
} stage2_cand;

typedef struct {
    uint64_t size;
    uint64_t modified_ft;
    uint32_t path_off;
    char full_hash[65];
    bool valid;
} stage3_cand;

typedef void (*dupes_progress_cb)(cleaner_dupes_stage stage, float progress,
                                  uint64_t walked, uint64_t done, uint64_t total,
                                  const char *current_path, void *user);

typedef struct {
    path_arena arena;
    stage1_cand *items;
    size_t count;
    size_t cap;
    uint64_t walked_files;
    uint64_t min_size;
    const char *extensions;
    bool *cancel_flag;
    bool cancelled;
    bool truncated;
    dupes_progress_cb on_progress;
    void *progress_user;
    uint64_t reports_since;
} walk_ctx;

static void walk_stage1_dir(walk_ctx *ctx, const wchar_t *dir_w, const char *dir_utf8, int depth) {
    if (depth > DUPES_MAX_DEPTH) return;
    if (ctx->cancel_flag && *ctx->cancel_flag) {
        ctx->cancelled = true;
        return;
    }
    if (ctx->truncated) return;

    size_t wlen = wcslen(dir_w);
    bool has_slash = wlen > 0 && (dir_w[wlen - 1] == L'\\' || dir_w[wlen - 1] == L'/');
    size_t pat_cap = wlen + 4;
    wchar_t *pat = malloc(pat_cap * sizeof(wchar_t));
    if (!pat) return;
    swprintf(pat, pat_cap, L"%ls%ls*", dir_w, has_slash ? L"" : L"\\");

    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(pat, FindExInfoBasic, &fd,
                                FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pat);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (ctx->cancel_flag && *ctx->cancel_flag) {
            ctx->cancelled = true;
            break;
        }
        if (ctx->truncated) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;

        char name_utf8[260];
        wide_to_utf8(fd.cFileName, name_utf8, sizeof name_utf8);
        if (!name_utf8[0]) continue;

        char child_utf8[CLEANER_DUPES_PATH_MAX];
        join_path_utf8(dir_utf8, name_utf8, child_utf8, sizeof child_utf8);

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (cleaner_dupes_is_skipped_dir(child_utf8)) continue;

            size_t fn_len = wcslen(fd.cFileName);
            size_t cw_cap = wlen + fn_len + 4;
            wchar_t *child_w = malloc(cw_cap * sizeof(wchar_t));
            if (!child_w) continue;
            swprintf(child_w, cw_cap, L"%ls%ls%ls", dir_w, has_slash ? L"" : L"\\", fd.cFileName);

            ctx->reports_since++;
            if (ctx->on_progress && ctx->reports_since >= 64) {
                ctx->reports_since = 0;
                ctx->on_progress(CLEANER_DUPES_STAGE_WALKING, 0.0f,
                                 ctx->walked_files, ctx->count, 0,
                                 child_utf8, ctx->progress_user);
            }

            walk_stage1_dir(ctx, child_w, child_utf8, depth + 1);
            free(child_w);
        } else {
            ctx->walked_files++;
            uint64_t fsz = ((uint64_t)fd.nFileSizeHigh << 32) | (uint64_t)fd.nFileSizeLow;
            if (fsz < ctx->min_size) continue;
            if (!cleaner_dupes_matches_extensions(name_utf8, ctx->extensions)) continue;

            if (ctx->count >= CLEANER_DUPES_MAX_CANDIDATES) {
                ctx->truncated = true;
                break;
            }
            if (ctx->count >= ctx->cap) {
                size_t ncap = ctx->cap ? ctx->cap * 2 : 1024;
                if (ncap > CLEANER_DUPES_MAX_CANDIDATES) ncap = CLEANER_DUPES_MAX_CANDIDATES;
                stage1_cand *next = realloc(ctx->items, ncap * sizeof *next);
                if (!next) {
                    ctx->truncated = true;
                    break;
                }
                ctx->items = next;
                ctx->cap = ncap;
            }

            uint32_t off = 0;
            if (!arena_push(&ctx->arena, child_utf8, &off)) {
                ctx->truncated = true;
                break;
            }
            stage1_cand *c = &ctx->items[ctx->count++];
            c->size = fsz;
            c->modified_ft = filetime_to_u64(fd.ftLastWriteTime);
            c->path_off = off;

            ctx->reports_since++;
            if (ctx->on_progress && ctx->reports_since >= 256) {
                ctx->reports_since = 0;
                ctx->on_progress(CLEANER_DUPES_STAGE_WALKING, 0.0f,
                                 ctx->walked_files, ctx->count, 0,
                                 child_utf8, ctx->progress_user);
            }
        }
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

static int cmp_stage1_by_size(const void *pa, const void *pb) {
    const stage1_cand *a = pa;
    const stage1_cand *b = pb;
    if (a->size < b->size) return -1;
    if (a->size > b->size) return 1;
    if (a->path_off < b->path_off) return -1;
    if (a->path_off > b->path_off) return 1;
    return 0;
}

static bool read_exact_bytes(HANDLE h, uint8_t *dst, DWORD need) {
    DWORD got_total = 0;
    while (got_total < need) {
        DWORD got = 0;
        if (!ReadFile(h, dst + got_total, need - got_total, &got, NULL) || got == 0) {
            return false;
        }
        got_total += got;
    }
    return true;
}

static bool compute_partial_head_tail_hash(const char *path_utf8, uint64_t expected_size,
                                           char hex_out[65]) {
    hex_out[0] = '\0';
    wchar_t *wpath = utf8_to_wide_alloc(path_utf8);
    if (!wpath) return false;

    HANDLE h = CreateFileW(wpath, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wpath);
    if (h == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER fsz;
    fsz.QuadPart = 0;
    if (!GetFileSizeEx(h, &fsz) || fsz.QuadPart <= 0 || (uint64_t)fsz.QuadPart != expected_size) {
        CloseHandle(h);
        return false;
    }

    uint8_t buf[DUPES_PARTIAL_CHUNK * 2];
    size_t total_read = 0;
    bool ok = false;

    if (expected_size <= (uint64_t)(DUPES_PARTIAL_CHUNK * 2)) {
        DWORD need = (DWORD)expected_size;
        ok = read_exact_bytes(h, buf, need);
        total_read = (size_t)need;
    } else {
        if (read_exact_bytes(h, buf, DUPES_PARTIAL_CHUNK)) {
            LARGE_INTEGER tail_off;
            tail_off.QuadPart = (LONGLONG)(expected_size - (uint64_t)DUPES_PARTIAL_CHUNK);
            if (SetFilePointerEx(h, tail_off, NULL, FILE_BEGIN) &&
                read_exact_bytes(h, buf + DUPES_PARTIAL_CHUNK, DUPES_PARTIAL_CHUNK)) {
                total_read = DUPES_PARTIAL_CHUNK * 2;
                ok = true;
            }
        }
    }
    CloseHandle(h);
    if (!ok) return false;

    return winkit_hash_buffer(buf, total_read, WINKIT_HASH_SHA256, hex_out, 65);
}

static int cmp_stage2(const void *pa, const void *pb) {
    const stage2_cand *a = pa;
    const stage2_cand *b = pb;
    if (a->size < b->size) return -1;
    if (a->size > b->size) return 1;
    int c = strcmp(a->partial_hash, b->partial_hash);
    if (c != 0) return c;
    if (a->path_off < b->path_off) return -1;
    if (a->path_off > b->path_off) return 1;
    return 0;
}

typedef struct {
    bool *cancel_flag;
    dupes_progress_cb on_progress;
    void *progress_user;
    uint64_t walked_files;
    uint64_t stage_done;
    uint64_t stage_total;
    uint64_t bytes_before;
    uint64_t cur_file_size;
    uint64_t total_bytes;
    float *file_prog;
    const char *current_path;
    unsigned chunks_since_report;
} stage3_cb_ctx;

static bool stage3_cancel_and_progress(void *user) {
    stage3_cb_ctx *cb = user;
    if (cb->cancel_flag && *cb->cancel_flag) return true;
    cb->chunks_since_report++;
    if (cb->on_progress && cb->chunks_since_report >= 4) {
        cb->chunks_since_report = 0;
        double done_b = (double)cb->bytes_before +
                        (double)cb->cur_file_size * (double)(*cb->file_prog);
        float p = cb->total_bytes > 0 ? (float)(done_b / (double)cb->total_bytes) : 0.0f;
        if (p > 1.0f) p = 1.0f;
        cb->on_progress(CLEANER_DUPES_STAGE_FULL_HASH, p,
                        cb->walked_files, cb->stage_done, cb->stage_total,
                        cb->current_path, cb->progress_user);
    }
    return false;
}

static int cmp_stage3(void *ctx, const void *pa, const void *pb) {
    const char *arena = ctx;
    const stage3_cand *a = pa;
    const stage3_cand *b = pb;
    if (a->size < b->size) return -1;
    if (a->size > b->size) return 1;
    int c = strcmp(a->full_hash, b->full_hash);
    if (c != 0) return c;
    return _stricmp(arena + a->path_off, arena + b->path_off);
}

static int cmp_groups_by_wasted_desc(const void *pa, const void *pb) {
    const cleaner_dupe_group *a = pa;
    const cleaner_dupe_group *b = pb;
    if (a->wasted_bytes > b->wasted_bytes) return -1;
    if (a->wasted_bytes < b->wasted_bytes) return 1;
    if (a->file_size > b->file_size) return -1;
    if (a->file_size < b->file_size) return 1;
    return strcmp(a->sha256, b->sha256);
}

static bool scan_dupes_internal(const cleaner_dupes_options *opts, bool *cancel_flag,
                                dupes_progress_cb on_progress, void *progress_user,
                                cleaner_dupes_result *out) {
    if (!opts || !out || !opts->root_path[0]) return false;
    cleaner_dupes_result_free(out);
    cleaner_dupes_result_init(out);

    char norm[CLEANER_DUPES_PATH_MAX];
    if (!normalize_local_path(opts->root_path, norm, sizeof norm)) return false;

    wchar_t *wroot = utf8_to_wide_alloc(norm);
    if (!wroot) return false;
    DWORD attrs = GetFileAttributesW(wroot);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        free(wroot);
        return false;
    }

    /* ---------------- Stage 1: Walk & group by file size ---------------- */
    walk_ctx wctx;
    memset(&wctx, 0, sizeof wctx);
    wctx.min_size = opts->min_size_bytes > 0 ? opts->min_size_bytes : 1ULL;
    wctx.extensions = opts->extensions;
    wctx.cancel_flag = cancel_flag;
    wctx.on_progress = on_progress;
    wctx.progress_user = progress_user;

    if (on_progress) {
        on_progress(CLEANER_DUPES_STAGE_WALKING, 0.0f, 0, 0, 0, norm, progress_user);
    }
    walk_stage1_dir(&wctx, wroot, norm, 0);
    free(wroot);

    out->total_scanned_files = wctx.walked_files;
    out->cancelled = wctx.cancelled;
    out->truncated = wctx.truncated;

    if (wctx.cancelled || wctx.count < 2) {
        free(wctx.items);
        free(wctx.arena.data);
        return true;
    }

    qsort(wctx.items, wctx.count, sizeof(stage1_cand), cmp_stage1_by_size);

    /* Count & extract only files sharing a size with at least one other file */
    size_t s2_count = 0;
    for (size_t i = 0; i < wctx.count; ) {
        size_t j = i + 1;
        while (j < wctx.count && wctx.items[j].size == wctx.items[i].size) ++j;
        if (j - i >= 2) s2_count += (j - i);
        i = j;
    }
    out->size_candidates = s2_count;

    if (s2_count < 2) {
        free(wctx.items);
        free(wctx.arena.data);
        return true;
    }

    stage2_cand *s2 = calloc(s2_count, sizeof *s2);
    if (!s2) {
        free(wctx.items);
        free(wctx.arena.data);
        return false;
    }
    size_t s2_pos = 0;
    for (size_t i = 0; i < wctx.count; ) {
        size_t j = i + 1;
        while (j < wctx.count && wctx.items[j].size == wctx.items[i].size) ++j;
        if (j - i >= 2) {
            for (size_t k = i; k < j; ++k) {
                s2[s2_pos].size = wctx.items[k].size;
                s2[s2_pos].modified_ft = wctx.items[k].modified_ft;
                s2[s2_pos].path_off = wctx.items[k].path_off;
                s2_pos++;
            }
        }
        i = j;
    }
    free(wctx.items);
    wctx.items = NULL;

    /* ---------------- Stage 2: Partial 4 KiB head + 4 KiB tail hash ---------------- */
    size_t s2_valid = 0;
    for (size_t i = 0; i < s2_count; ++i) {
        if (cancel_flag && *cancel_flag) {
            out->cancelled = true;
            break;
        }
        const char *fpath = wctx.arena.data + s2[i].path_off;
        if (on_progress && (i == 0 || (i & 15u) == 0 || i + 1 == s2_count)) {
            float prog = (float)((double)i / (double)s2_count);
            on_progress(CLEANER_DUPES_STAGE_PARTIAL_HASH, prog,
                        wctx.walked_files, i, s2_count, fpath, progress_user);
        }
        if (compute_partial_head_tail_hash(fpath, s2[i].size, s2[i].partial_hash)) {
            s2[i].valid = true;
            if (s2_valid != i) s2[s2_valid] = s2[i];
            s2_valid++;
        }
    }

    if (out->cancelled || s2_valid < 2) {
        free(s2);
        free(wctx.arena.data);
        return true;
    }

    qsort(s2, s2_valid, sizeof(stage2_cand), cmp_stage2);

    size_t s3_count = 0;
    for (size_t i = 0; i < s2_valid; ) {
        size_t j = i + 1;
        while (j < s2_valid &&
               s2[j].size == s2[i].size &&
               strcmp(s2[j].partial_hash, s2[i].partial_hash) == 0) {
            ++j;
        }
        if (j - i >= 2) s3_count += (j - i);
        i = j;
    }
    out->partial_candidates = s3_count;

    if (s3_count < 2) {
        free(s2);
        free(wctx.arena.data);
        return true;
    }

    stage3_cand *s3 = calloc(s3_count, sizeof *s3);
    if (!s3) {
        free(s2);
        free(wctx.arena.data);
        return false;
    }

    size_t s3_pos = 0;
    uint64_t total_s3_bytes = 0;
    for (size_t i = 0; i < s2_valid; ) {
        size_t j = i + 1;
        while (j < s2_valid &&
               s2[j].size == s2[i].size &&
               strcmp(s2[j].partial_hash, s2[i].partial_hash) == 0) {
            ++j;
        }
        if (j - i >= 2) {
            for (size_t k = i; k < j; ++k) {
                s3[s3_pos].size = s2[k].size;
                s3[s3_pos].modified_ft = s2[k].modified_ft;
                s3[s3_pos].path_off = s2[k].path_off;
                total_s3_bytes += s2[k].size;
                s3_pos++;
            }
        }
        i = j;
    }
    free(s2);
    s2 = NULL;

    /* ---------------- Stage 3: Full SHA-256 verification ---------------- */
    size_t s3_valid = 0;
    uint64_t bytes_hashed = 0;
    for (size_t i = 0; i < s3_count; ++i) {
        if (cancel_flag && *cancel_flag) {
            out->cancelled = true;
            break;
        }
        const char *fpath = wctx.arena.data + s3[i].path_off;
        float file_prog = 0.0f;
        char herr[128] = { 0 };

        stage3_cb_ctx cb = {
            .cancel_flag = cancel_flag,
            .on_progress = on_progress,
            .progress_user = progress_user,
            .walked_files = wctx.walked_files,
            .stage_done = i,
            .stage_total = s3_count,
            .bytes_before = bytes_hashed,
            .cur_file_size = s3[i].size,
            .total_bytes = total_s3_bytes,
            .file_prog = &file_prog,
            .current_path = fpath,
            .chunks_since_report = 0,
        };
        if (on_progress) {
            float prog = total_s3_bytes > 0
                ? (float)((double)bytes_hashed / (double)total_s3_bytes)
                : (float)((double)i / (double)s3_count);
            on_progress(CLEANER_DUPES_STAGE_FULL_HASH, prog,
                        wctx.walked_files, i, s3_count, fpath, progress_user);
        }

        if (winkit_hash_file(fpath, WINKIT_HASH_SHA256,
                             s3[i].full_hash, sizeof s3[i].full_hash,
                             stage3_cancel_and_progress, &cb,
                             &file_prog, herr, sizeof herr)) {
            s3[i].valid = true;
            if (s3_valid != i) s3[s3_valid] = s3[i];
            s3_valid++;
        } else if (cancel_flag && *cancel_flag) {
            out->cancelled = true;
            break;
        }
        bytes_hashed += s3[i].size;
    }

    if (out->cancelled || s3_valid < 2) {
        free(s3);
        free(wctx.arena.data);
        return true;
    }

    qsort_s(s3, s3_valid, sizeof(stage3_cand), cmp_stage3, wctx.arena.data);

    /* Count confirmed groups & total files */
    size_t g_count = 0;
    size_t f_count = 0;
    for (size_t i = 0; i < s3_valid; ) {
        size_t j = i + 1;
        while (j < s3_valid &&
               s3[j].size == s3[i].size &&
               strcmp(s3[j].full_hash, s3[i].full_hash) == 0) {
            ++j;
        }
        if (j - i >= 2) {
            g_count++;
            f_count += (j - i);
        }
        i = j;
    }

    if (g_count == 0) {
        free(s3);
        free(wctx.arena.data);
        return true;
    }

    /* Build temporary groups storing original slice start in s3, sort by wasted_bytes desc */
    typedef struct {
        cleaner_dupe_group g;
        size_t s3_start;
    } temp_group;

    temp_group *tgroups = calloc(g_count, sizeof *tgroups);
    cleaner_dupe_group *groups = calloc(g_count, sizeof *groups);
    cleaner_dupe_file *files = calloc(f_count, sizeof *files);
    if (!tgroups || !groups || !files) {
        free(tgroups);
        free(groups);
        free(files);
        free(s3);
        free(wctx.arena.data);
        return false;
    }

    size_t gi = 0;
    for (size_t i = 0; i < s3_valid; ) {
        size_t j = i + 1;
        while (j < s3_valid &&
               s3[j].size == s3[i].size &&
               strcmp(s3[j].full_hash, s3[i].full_hash) == 0) {
            ++j;
        }
        if (j - i >= 2) {
            size_t cnt = j - i;
            tgroups[gi].s3_start = i;
            tgroups[gi].g.file_size = s3[i].size;
            tgroups[gi].g.wasted_bytes = s3[i].size * (uint64_t)(cnt - 1);
            snprintf(tgroups[gi].g.sha256, sizeof tgroups[gi].g.sha256, "%s", s3[i].full_hash);
            tgroups[gi].g.file_count = cnt;
            tgroups[gi].g.expanded = true;
            gi++;
        }
        i = j;
    }

    /* Sort temp_groups by cleaner_dupe_group's wasted_bytes descending
     * (g is the first field of temp_group so cmp_groups_by_wasted_desc applies directly). */
    qsort(tgroups, g_count, sizeof(temp_group), cmp_groups_by_wasted_desc);

    size_t f_pos = 0;
    uint64_t total_wasted = 0;
    for (size_t i = 0; i < g_count; ++i) {
        groups[i] = tgroups[i].g;
        groups[i].first_file = f_pos;
        total_wasted += groups[i].wasted_bytes;
        for (size_t k = 0; k < groups[i].file_count; ++k) {
            const stage3_cand *sc = &s3[tgroups[i].s3_start + k];
            const char *fpath = wctx.arena.data + sc->path_off;
            cleaner_dupe_file *df = &files[f_pos++];
            snprintf(df->path, sizeof df->path, "%s", fpath);
            snprintf(df->name, sizeof df->name, "%s", path_basename(fpath));
            df->size_bytes = sc->size;
            df->modified_ft = sc->modified_ft;
            format_filetime_local(sc->modified_ft, df->modified_display, sizeof df->modified_display);
            df->selected = false;
            df->can_recycle = cleaner_is_safe_recycle_path(df->path);
        }
    }

    free(tgroups);
    free(s3);
    free(wctx.arena.data);

    out->groups = groups;
    out->group_count = g_count;
    out->files = files;
    out->file_count = f_count;
    out->total_wasted_bytes = total_wasted;

    if (on_progress) {
        on_progress(CLEANER_DUPES_STAGE_DONE, 1.0f,
                    wctx.walked_files, s3_count, s3_count, "", progress_user);
    }
    return true;
}

bool cleaner_dupes_scan_sync(const cleaner_dupes_options *opts, bool *cancel_flag,
                             cleaner_dupes_result *out) {
    return scan_dupes_internal(opts, cancel_flag, NULL, NULL, out);
}

/* ---------------- Smart Auto-Select Presets ---------------- */

static bool is_better_keep(const cleaner_dupe_file *cand, const cleaner_dupe_file *best,
                           cleaner_dupes_preset preset) {
    size_t clen = strlen(cand->path);
    size_t blen = strlen(best->path);

    switch (preset) {
    case CLEANER_DUPES_KEEP_OLDEST:
        if (cand->modified_ft != best->modified_ft) return cand->modified_ft < best->modified_ft;
        if (clen != blen) return clen < blen;
        return _stricmp(cand->path, best->path) < 0;

    case CLEANER_DUPES_KEEP_NEWEST:
        if (cand->modified_ft != best->modified_ft) return cand->modified_ft > best->modified_ft;
        if (clen != blen) return clen < blen;
        return _stricmp(cand->path, best->path) < 0;

    case CLEANER_DUPES_KEEP_SHORTEST_PATH:
        if (clen != blen) return clen < blen;
        if (cand->modified_ft != best->modified_ft) return cand->modified_ft < best->modified_ft;
        return _stricmp(cand->path, best->path) < 0;

    case CLEANER_DUPES_CLEAR_SELECTION:
    default:
        return false;
    }
}

void cleaner_dupes_apply_preset(cleaner_dupes_result *res, cleaner_dupes_preset preset) {
    if (!res || !res->files) return;

    if (preset == CLEANER_DUPES_CLEAR_SELECTION) {
        for (size_t i = 0; i < res->file_count; ++i) {
            res->files[i].selected = false;
        }
        return;
    }

    for (size_t g = 0; g < res->group_count; ++g) {
        const cleaner_dupe_group *grp = &res->groups[g];
        if (grp->first_file + grp->file_count > res->file_count) continue;
        if (grp->file_count <= 1) {
            for (size_t k = 0; k < grp->file_count; ++k) {
                res->files[grp->first_file + k].selected = false;
            }
            continue;
        }

        /* Prefer keeping a non-recyclable (protected) copy if one exists, otherwise
         * pick strictly the best copy per preset. Always guarantees >= 1 copy kept. */
        size_t keep_k = 0;
        for (size_t k = 1; k < grp->file_count; ++k) {
            const cleaner_dupe_file *cur = &res->files[grp->first_file + k];
            const cleaner_dupe_file *best = &res->files[grp->first_file + keep_k];
            if (!cur->can_recycle && best->can_recycle) {
                keep_k = k;
            } else if (cur->can_recycle == best->can_recycle &&
                       is_better_keep(cur, best, preset)) {
                keep_k = k;
            }
        }

        for (size_t k = 0; k < grp->file_count; ++k) {
            cleaner_dupe_file *f = &res->files[grp->first_file + k];
            f->selected = (k != keep_k) && f->can_recycle;
        }
    }
}

void cleaner_dupes_count_selection(const cleaner_dupes_result *res,
                                   size_t *sel_files_out,
                                   uint64_t *sel_bytes_out,
                                   size_t *fully_selected_groups_out) {
    size_t sel_files = 0;
    uint64_t sel_bytes = 0;
    size_t full_groups = 0;

    if (res && res->groups && res->files) {
        for (size_t g = 0; g < res->group_count; ++g) {
            const cleaner_dupe_group *grp = &res->groups[g];
            if (grp->first_file + grp->file_count > res->file_count) continue;
            size_t g_sel = 0;
            for (size_t k = 0; k < grp->file_count; ++k) {
                const cleaner_dupe_file *f = &res->files[grp->first_file + k];
                if (f->selected) {
                    sel_files++;
                    sel_bytes += f->size_bytes;
                    g_sel++;
                }
            }
            if (grp->file_count > 0 && g_sel == grp->file_count) {
                full_groups++;
            }
        }
    }

    if (sel_files_out) *sel_files_out = sel_files;
    if (sel_bytes_out) *sel_bytes_out = sel_bytes;
    if (fully_selected_groups_out) *fully_selected_groups_out = full_groups;
}

/* ---------------- Recycle Selected & Prune ---------------- */

size_t cleaner_dupes_recycle_selected(cleaner_dupes_result *res,
                                      uint64_t *freed_bytes_out,
                                      size_t *failed_count_out,
                                      char *last_err, size_t err_cap) {
    if (freed_bytes_out) *freed_bytes_out = 0;
    if (failed_count_out) *failed_count_out = 0;
    if (last_err && err_cap > 0) last_err[0] = '\0';
    if (!res || !res->files || res->file_count == 0) return 0;

    bool *deleted = calloc(res->file_count, sizeof(bool));
    if (!deleted) return 0;

    size_t deleted_count = 0;
    size_t failed_count = 0;
    uint64_t freed_bytes = 0;

    for (size_t i = 0; i < res->file_count; ++i) {
        if (!res->files[i].selected) continue;
        char err[200] = { 0 };
        if (cleaner_send_to_recycle_bin(res->files[i].path, err, sizeof err)) {
            deleted[i] = true;
            res->files[i].selected = false;
            deleted_count++;
            freed_bytes += res->files[i].size_bytes;
        } else {
            failed_count++;
            if (last_err && err_cap > 0 && err[0]) {
                snprintf(last_err, err_cap, "%s", err);
            }
        }
    }

    if (deleted_count > 0) {
        /* Rebuild groups & files keeping only groups that still have >= 2 remaining files */
        size_t new_gcount = 0;
        size_t new_fcount = 0;
        for (size_t g = 0; g < res->group_count; ++g) {
            const cleaner_dupe_group *grp = &res->groups[g];
            size_t rem = 0;
            for (size_t k = 0; k < grp->file_count; ++k) {
                if (!deleted[grp->first_file + k]) rem++;
            }
            if (rem >= 2) {
                new_gcount++;
                new_fcount += rem;
            }
        }

        if (new_gcount == 0) {
            free(res->groups);
            free(res->files);
            res->groups = NULL;
            res->files = NULL;
            res->group_count = 0;
            res->file_count = 0;
            res->total_wasted_bytes = 0;
        } else {
            cleaner_dupe_group *ng = calloc(new_gcount, sizeof *ng);
            cleaner_dupe_file *nf = calloc(new_fcount, sizeof *nf);
            if (ng && nf) {
                size_t gi = 0, fi = 0;
                uint64_t wasted = 0;
                for (size_t g = 0; g < res->group_count; ++g) {
                    const cleaner_dupe_group *grp = &res->groups[g];
                    size_t rem = 0;
                    for (size_t k = 0; k < grp->file_count; ++k) {
                        if (!deleted[grp->first_file + k]) rem++;
                    }
                    if (rem < 2) continue;
                    ng[gi] = *grp;
                    ng[gi].first_file = fi;
                    ng[gi].file_count = rem;
                    ng[gi].wasted_bytes = grp->file_size * (uint64_t)(rem - 1);
                    wasted += ng[gi].wasted_bytes;
                    for (size_t k = 0; k < grp->file_count; ++k) {
                        if (!deleted[grp->first_file + k]) {
                            nf[fi++] = res->files[grp->first_file + k];
                        }
                    }
                    gi++;
                }
                if (new_gcount > 1) {
                    qsort(ng, new_gcount, sizeof *ng, cmp_groups_by_wasted_desc);
                }
                free(res->groups);
                free(res->files);
                res->groups = ng;
                res->files = nf;
                res->group_count = new_gcount;
                res->file_count = new_fcount;
                res->total_wasted_bytes = wasted;
            } else {
                free(ng);
                free(nf);
            }
        }
    }

    free(deleted);
    if (freed_bytes_out) *freed_bytes_out = freed_bytes;
    if (failed_count_out) *failed_count_out = failed_count;
    return deleted_count;
}

/* ---------------- Async Duplicate Service ---------------- */

struct cleaner_dupes_service {
    CRITICAL_SECTION mu;
    bool shutdown;

    HANDLE ev_work;
    HANDLE th_worker;

    /* Pending request */
    bool scan_requested;
    cleaner_dupes_options req_opts;
    bool cancel_flag;

    /* Live progress & status */
    bool scan_busy;
    bool scan_loaded;
    cleaner_dupes_stage stage;
    float progress;
    uint64_t generation;

    char active_root[CLEANER_DUPES_PATH_MAX];
    char current_path[CLEANER_DUPES_PATH_MAX];
    uint64_t files_walked;
    uint64_t stage_done;
    uint64_t stage_total;
    char error[160];

    /* Latest completed result */
    cleaner_dupes_result result;
};

static void lock_dp(cleaner_dupes_service *s) { EnterCriticalSection(&s->mu); }
static void unlock_dp(cleaner_dupes_service *s) { LeaveCriticalSection(&s->mu); }

static void on_dupes_progress(cleaner_dupes_stage stage, float progress,
                              uint64_t walked, uint64_t done, uint64_t total,
                              const char *current_path, void *user) {
    cleaner_dupes_service *s = user;
    lock_dp(s);
    s->stage = stage;
    s->progress = progress;
    s->files_walked = walked;
    s->stage_done = done;
    s->stage_total = total;
    if (current_path) {
        snprintf(s->current_path, sizeof s->current_path, "%s", current_path);
    }
    unlock_dp(s);
}

static DWORD WINAPI dupes_worker_thread(LPVOID param) {
    cleaner_dupes_service *s = param;
    for (;;) {
        WaitForSingleObject(s->ev_work, INFINITE);

        for (;;) {
            lock_dp(s);
            if (s->shutdown) {
                unlock_dp(s);
                return 0;
            }
            if (!s->scan_requested) {
                unlock_dp(s);
                break;
            }

            cleaner_dupes_options opts = s->req_opts;
            s->scan_requested = false;
            s->scan_busy = true;
            s->cancel_flag = false;
            s->stage = CLEANER_DUPES_STAGE_WALKING;
            s->progress = 0.0f;
            s->files_walked = 0;
            s->stage_done = 0;
            s->stage_total = 0;
            s->error[0] = '\0';
            snprintf(s->active_root, sizeof s->active_root, "%s", opts.root_path);
            snprintf(s->current_path, sizeof s->current_path, "%s", opts.root_path);
            unlock_dp(s);

            cleaner_dupes_result next_res;
            cleaner_dupes_result_init(&next_res);
            bool ok = scan_dupes_internal(&opts, &s->cancel_flag,
                                          on_dupes_progress, s, &next_res);

            lock_dp(s);
            if (ok) {
                cleaner_dupes_result_free(&s->result);
                s->result = next_res;
                s->scan_loaded = true;
                s->stage = CLEANER_DUPES_STAGE_DONE;
                s->progress = 1.0f;
                s->error[0] = '\0';
            } else {
                cleaner_dupes_result_free(&next_res);
                s->stage = CLEANER_DUPES_STAGE_IDLE;
                snprintf(s->error, sizeof s->error,
                         "Could not scan '%s' (folder missing or inaccessible).",
                         opts.root_path);
            }
            s->scan_busy = false;
            s->cancel_flag = false;
            s->current_path[0] = '\0';
            s->generation++;
            size_t gcount = s->result.group_count;
            uint64_t wasted = s->result.total_wasted_bytes;
            bool cancelled = s->result.cancelled;
            unlock_dp(s);

            if (ok) {
                char sz[32];
                cleaner_format_bytes(wasted, sz, sizeof sz);
                app_log_info("Duplicate Finder: scanned %s (%zu groups, %s wasted%s)",
                             opts.root_path, gcount, sz, cancelled ? ", cancelled" : "");
            }
        }
    }
}

cleaner_dupes_service *cleaner_dupes_service_create(void) {
    cleaner_dupes_service *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    InitializeCriticalSection(&s->mu);
    cleaner_dupes_result_init(&s->result);
    s->generation = 1;

    s->ev_work = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!s->ev_work) {
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }

    s->th_worker = CreateThread(NULL, 0, dupes_worker_thread, s, 0, NULL);
    if (!s->th_worker) {
        CloseHandle(s->ev_work);
        DeleteCriticalSection(&s->mu);
        free(s);
        return NULL;
    }
    return s;
}

void cleaner_dupes_service_destroy(cleaner_dupes_service *svc) {
    if (!svc) return;
    lock_dp(svc);
    svc->shutdown = true;
    svc->cancel_flag = true;
    unlock_dp(svc);

    SetEvent(svc->ev_work);
    if (svc->th_worker) {
        WaitForSingleObject(svc->th_worker, 5000);
        CloseHandle(svc->th_worker);
    }
    if (svc->ev_work) CloseHandle(svc->ev_work);
    cleaner_dupes_result_free(&svc->result);
    DeleteCriticalSection(&svc->mu);
    free(svc);
}

bool cleaner_dupes_service_request_scan(cleaner_dupes_service *svc,
                                        const cleaner_dupes_options *opts) {
    if (!svc || !opts || !opts->root_path[0]) return false;
    char norm[CLEANER_DUPES_PATH_MAX];
    if (!normalize_local_path(opts->root_path, norm, sizeof norm)) return false;

    lock_dp(svc);
    svc->req_opts = *opts;
    snprintf(svc->req_opts.root_path, sizeof svc->req_opts.root_path, "%s", norm);
    svc->scan_requested = true;
    if (svc->scan_busy) svc->cancel_flag = true;
    unlock_dp(svc);

    SetEvent(svc->ev_work);
    return true;
}

void cleaner_dupes_service_cancel(cleaner_dupes_service *svc) {
    if (!svc) return;
    lock_dp(svc);
    svc->cancel_flag = true;
    svc->scan_requested = false;
    unlock_dp(svc);
}

void cleaner_dupes_service_get_status(cleaner_dupes_service *svc, cleaner_dupes_status *out) {
    if (!svc || !out) return;
    memset(out, 0, sizeof *out);
    lock_dp(svc);
    out->scan_busy = svc->scan_busy || svc->scan_requested;
    out->scan_loaded = svc->scan_loaded;
    out->cancel_requested = svc->cancel_flag;
    out->cancelled = svc->result.cancelled;
    out->truncated = svc->result.truncated;
    out->stage = svc->stage;
    out->progress = svc->progress;
    out->generation = svc->generation;
    snprintf(out->root_path, sizeof out->root_path, "%s", svc->active_root);
    snprintf(out->current_path, sizeof out->current_path, "%s", svc->current_path);
    out->files_walked = svc->files_walked;
    out->stage_done = svc->stage_done;
    out->stage_total = svc->stage_total;
    out->group_count = svc->result.group_count;
    out->duplicate_file_count = svc->result.file_count;
    out->total_wasted_bytes = svc->result.total_wasted_bytes;
    snprintf(out->error, sizeof out->error, "%s", svc->error);
    unlock_dp(svc);
}

bool cleaner_dupes_service_is_busy(cleaner_dupes_service *svc) {
    if (!svc) return false;
    lock_dp(svc);
    bool busy = svc->scan_busy || svc->scan_requested;
    unlock_dp(svc);
    return busy;
}

bool cleaner_dupes_service_copy_result(cleaner_dupes_service *svc, cleaner_dupes_result *out) {
    if (!svc || !out) return false;
    lock_dp(svc);
    bool ok = cleaner_dupes_result_clone(&svc->result, out);
    unlock_dp(svc);
    return ok;
}
