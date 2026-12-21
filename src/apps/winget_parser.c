#include "winget_parser.h"
#include "winkit_common.h"
#include <yyjson.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void winget_package_list_init(winget_package_list *list) {
    if (!list) return;
    memset(list, 0, sizeof *list);
}

void winget_package_list_clear(winget_package_list *list) {
    if (!list) return;
    list->count = 0;
    list->truncated = false;
}

void winget_package_list_free(winget_package_list *list) {
    if (!list) return;
    free(list->items);
    memset(list, 0, sizeof *list);
}

bool winget_package_list_push(winget_package_list *list, const winget_package *pkg) {
    if (!list || !pkg) return false;
    if (list->count >= list->capacity) {
        size_t next_cap = list->capacity ? list->capacity * 2 : 32;
        if (next_cap < list->capacity) return false;
        winget_package *grown = realloc(list->items, next_cap * sizeof *grown);
        if (!grown) return false;
        list->items = grown;
        list->capacity = next_cap;
    }
    list->items[list->count++] = *pkg;
    return true;
}

bool winget_str_eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    return winkit_str_eq_ci(a, b);
}

static bool starts_with_ci(const char *text, const char *prefix) {
    return winkit_str_starts_with_ci(text, prefix);
}

/* Decode one UTF-8 codepoint starting at p (bounded by end). Returns byte count (>= 1). */
static size_t decode_utf8(const char *p, const char *end, uint32_t *cp_out) {
    unsigned char b0 = (unsigned char)p[0];
    if (b0 < 0x80u) {
        *cp_out = b0;
        return 1;
    }
    if ((b0 & 0xE0u) == 0xC0u && p + 2 <= end &&
        (((unsigned char)p[1] & 0xC0u) == 0x80u)) {
        uint32_t cp = ((uint32_t)(b0 & 0x1Fu) << 6) | (uint32_t)((unsigned char)p[1] & 0x3Fu);
        if (cp >= 0x80u) {
            *cp_out = cp;
            return 2;
        }
    } else if ((b0 & 0xF0u) == 0xE0u && p + 3 <= end &&
               (((unsigned char)p[1] & 0xC0u) == 0x80u) &&
               (((unsigned char)p[2] & 0xC0u) == 0x80u)) {
        uint32_t cp = ((uint32_t)(b0 & 0x0Fu) << 12) |
                      ((uint32_t)((unsigned char)p[1] & 0x3Fu) << 6) |
                      (uint32_t)((unsigned char)p[2] & 0x3Fu);
        if (cp >= 0x800u) {
            *cp_out = cp;
            return 3;
        }
    } else if ((b0 & 0xF8u) == 0xF0u && p + 4 <= end &&
               (((unsigned char)p[1] & 0xC0u) == 0x80u) &&
               (((unsigned char)p[2] & 0xC0u) == 0x80u) &&
               (((unsigned char)p[3] & 0xC0u) == 0x80u)) {
        uint32_t cp = ((uint32_t)(b0 & 0x07u) << 18) |
                      ((uint32_t)((unsigned char)p[1] & 0x3Fu) << 12) |
                      ((uint32_t)((unsigned char)p[2] & 0x3Fu) << 6) |
                      (uint32_t)((unsigned char)p[3] & 0x3Fu);
        if (cp >= 0x10000u && cp <= 0x10FFFFu) {
            *cp_out = cp;
            return 4;
        }
    }
    *cp_out = 0xFFFDu;
    return 1;
}

/* Approximate terminal display cell width (0, 1, or 2) for winget column alignment. */
static int codepoint_display_width(uint32_t cp) {
    if (cp == 0 || cp < 0x20u || (cp >= 0x7Fu && cp < 0xA0u)) return 0;
    if ((cp >= 0x0300u && cp <= 0x036Fu) ||
        (cp >= 0x1AB0u && cp <= 0x1AFFu) ||
        (cp >= 0x1DC0u && cp <= 0x1DFFu) ||
        (cp >= 0x200Bu && cp <= 0x200Fu) ||
        (cp >= 0x202Au && cp <= 0x202Eu) ||
        (cp >= 0x2060u && cp <= 0x206Fu) ||
        (cp >= 0x20D0u && cp <= 0x20FFu) ||
        (cp >= 0xFE00u && cp <= 0xFE0Fu) ||
        (cp >= 0xFE20u && cp <= 0xFE2Fu) ||
        cp == 0xFEFFu) {
        return 0;
    }
    if ((cp >= 0x1100u && cp <= 0x115Fu) ||
        cp == 0x2329u || cp == 0x232Au ||
        (cp >= 0x2E80u && cp <= 0x303Eu) ||
        (cp >= 0x3040u && cp <= 0xA4CFu) ||
        (cp >= 0xAC00u && cp <= 0xD7A3u) ||
        (cp >= 0xF900u && cp <= 0xFAFFu) ||
        (cp >= 0xFE10u && cp <= 0xFE19u) ||
        (cp >= 0xFE30u && cp <= 0xFE6Fu) ||
        (cp >= 0xFF00u && cp <= 0xFF60u) ||
        (cp >= 0xFFE0u && cp <= 0xFFE6u) ||
        (cp >= 0x1F300u && cp <= 0x1FAFFu) ||
        (cp >= 0x20000u && cp <= 0x3FFFDu)) {
        return 2;
    }
    return 1;
}

/* Clean a raw line: resolve '\r' overwrites, strip UTF-8 BOM and ANSI escapes. */
static size_t sanitize_line(const char *src, size_t len, char *dst, size_t cap) {
    if (!dst || cap == 0) return 0;
    dst[0] = '\0';
    if (!src || len == 0) return 0;

    /* Strip trailing CRs */
    while (len > 0 && src[len - 1] == '\r') --len;

    /* If progress spinners wrote '\r' earlier on the line, keep text after the last '\r'. */
    const char *last_cr = NULL;
    for (size_t i = 0; i < len; ++i) {
        if (src[i] == '\r') last_cr = src + i;
    }
    if (last_cr) {
        size_t offset = (size_t)(last_cr - src) + 1;
        src += offset;
        len -= offset;
    }

    /* Strip leading UTF-8 BOM if present. */
    if (len >= 3 && (unsigned char)src[0] == 0xEF &&
        (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) {
        src += 3;
        len -= 3;
    }

    size_t out = 0;
    size_t i = 0;
    while (i < len && out + 1 < cap) {
        unsigned char c = (unsigned char)src[i];
        if (c == 0x1Bu) {
            ++i;
            if (i < len && src[i] == '[') {
                /* CSI sequence: ESC [ params final_byte (0x40..0x7E) */
                ++i;
                while (i < len && !((unsigned char)src[i] >= 0x40u && (unsigned char)src[i] <= 0x7Eu)) {
                    ++i;
                }
                if (i < len) ++i;
            } else if (i < len && src[i] == ']') {
                /* OSC sequence: terminated by BEL or ESC \ */
                ++i;
                while (i < len) {
                    if (src[i] == '\a') {
                        ++i;
                        break;
                    }
                    if (src[i] == 0x1Bu && i + 1 < len && src[i + 1] == '\\') {
                        i += 2;
                        break;
                    }
                    ++i;
                }
            } else if (i < len) {
                ++i;
            }
            continue;
        }
        if (c == '\t') {
            dst[out++] = ' ';
            ++i;
            continue;
        }
        if (c < 0x20u || c == 0x7Fu) {
            ++i;
            continue;
        }
        dst[out++] = src[i++];
    }
    dst[out] = '\0';
    return out;
}

static bool is_blank_line(const char *s) {
    while (*s) {
        if (*s != ' ' && *s != '\t') return false;
        ++s;
    }
    return true;
}

static bool is_dash_separator(const char *s) {
    size_t dashes = 0;
    while (*s == '-') {
        ++dashes;
        ++s;
    }
    if (dashes < 20) return false;
    while (*s) {
        if (*s != ' ' && *s != '\t') return false;
        ++s;
    }
    return true;
}

enum { MAX_TABLE_COLS = 6 };

typedef struct {
    int count;
    int col_starts[MAX_TABLE_COLS];
    char headers[MAX_TABLE_COLS][32];
    int idx_name;
    int idx_id;
    int idx_version;
    int idx_available;
    int idx_match;
    int idx_source;
} table_layout;

static bool parse_header_layout(const char *header, winget_parse_mode mode, table_layout *layout) {
    memset(layout, 0, sizeof *layout);
    layout->idx_name = -1;
    layout->idx_id = -1;
    layout->idx_version = -1;
    layout->idx_available = -1;
    layout->idx_match = -1;
    layout->idx_source = -1;

    const char *p = header;
    const char *end = header + strlen(header);
    int dcol = 0;
    bool in_word = false;
    size_t tok_len = 0;

    while (p < end) {
        uint32_t cp = 0;
        size_t adv = decode_utf8(p, end, &cp);
        bool is_space = (cp == ' ' || cp == '\t');
        if (!is_space && !in_word) {
            if (layout->count >= MAX_TABLE_COLS) break;
            layout->col_starts[layout->count] = dcol;
            layout->headers[layout->count][0] = '\0';
            tok_len = 0;
            in_word = true;
            ++layout->count;
        } else if (is_space && in_word) {
            in_word = false;
        }
        if (in_word) {
            int cur = layout->count - 1;
            if (tok_len + adv < sizeof layout->headers[cur]) {
                memcpy(layout->headers[cur] + tok_len, p, adv);
                tok_len += adv;
                layout->headers[cur][tok_len] = '\0';
            }
        }
        dcol += codepoint_display_width(cp);
        p += adv;
    }

    if (layout->count < 3) return false;

    /* First try matching standard English column headers (case-insensitive). */
    for (int i = 0; i < layout->count; ++i) {
        const char *h = layout->headers[i];
        if (winget_str_eq_ci(h, "Name")) layout->idx_name = i;
        else if (winget_str_eq_ci(h, "Id")) layout->idx_id = i;
        else if (winget_str_eq_ci(h, "Version")) layout->idx_version = i;
        else if (winget_str_eq_ci(h, "Available")) layout->idx_available = i;
        else if (winget_str_eq_ci(h, "Match")) layout->idx_match = i;
        else if (winget_str_eq_ci(h, "Source")) layout->idx_source = i;
    }

    /* Locale-independent positional fallback for non-English Windows installations. */
    if (layout->idx_name < 0 || layout->idx_id < 0 || layout->idx_version < 0) {
        layout->idx_name = 0;
        layout->idx_id = 1;
        layout->idx_version = 2;
        layout->idx_available = -1;
        layout->idx_match = -1;
        layout->idx_source = -1;
        if (mode == WINGET_PARSE_SEARCH) {
            if (layout->count >= 5) {
                layout->idx_match = 3;
                layout->idx_source = 4;
            } else if (layout->count == 4) {
                layout->idx_source = 3;
            }
        } else {
            if (layout->count >= 5) {
                layout->idx_available = 3;
                layout->idx_source = 4;
            } else if (layout->count == 4) {
                if (mode == WINGET_PARSE_UPGRADE) layout->idx_available = 3;
                else layout->idx_source = 3;
            }
        }
    }

    return layout->idx_name >= 0 && layout->idx_id >= 0 && layout->idx_version >= 0;
}

/* Convert a target display column to a byte offset in line, adjusting if width landed mid-word. */
static size_t display_col_to_byte(const char *line, size_t line_len, int target_col, bool adjust_word) {
    if (target_col <= 0) return 0;
    const char *p = line;
    const char *end = line + line_len;
    int dcol = 0;
    while (p < end && dcol < target_col) {
        uint32_t cp = 0;
        size_t adv = decode_utf8(p, end, &cp);
        dcol += codepoint_display_width(cp);
        p += adv;
    }
    size_t pos = (size_t)(p - line);
    if (!adjust_word || pos == 0 || pos >= line_len) return pos;

    /* If we landed cleanly on whitespace or immediately after whitespace, keep exact position. */
    if (line[pos] == ' ' || line[pos - 1] == ' ') return pos;

    /* Otherwise a previous field's wide glyph shifted alignment by a few cells; snap to nearest space. */
    size_t back = pos;
    size_t back_steps = 0;
    while (back > 0 && line[back - 1] != ' ' && back_steps < 16) {
        --back;
        ++back_steps;
    }
    bool have_back = (back > 0 && line[back - 1] == ' ');

    size_t fwd = pos;
    size_t fwd_steps = 0;
    while (fwd < line_len && line[fwd] != ' ' && fwd_steps < 16) {
        ++fwd;
        ++fwd_steps;
    }
    while (fwd < line_len && line[fwd] == ' ') {
        ++fwd;
    }
    bool have_fwd = (fwd < line_len && fwd > pos && line[fwd - 1] == ' ');

    if (have_back && (!have_fwd || back_steps <= fwd_steps)) return back;
    if (have_fwd) return fwd;
    return pos;
}

static void copy_trimmed_slice(const char *line, size_t start, size_t end,
                               char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (start >= end) return;
    while (start < end && (line[start] == ' ' || line[start] == '\t')) ++start;
    while (end > start && (line[end - 1] == ' ' || line[end - 1] == '\t')) --end;
    size_t len = end - start;
    if (len >= cap) len = cap - 1;
    /* Do not split a multi-byte UTF-8 sequence when truncating. */
    while (len > 0 && (((unsigned char)line[start + len] & 0xC0u) == 0x80u)) {
        --len;
    }
    memcpy(out, line + start, len);
    out[len] = '\0';
}

static bool extract_row(const char *line, const table_layout *layout,
                        bool explicit_target, winget_package *out) {
    memset(out, 0, sizeof *out);
    size_t line_len = strlen(line);
    size_t offsets[MAX_TABLE_COLS + 1];
    for (int i = 0; i < layout->count; ++i) {
        offsets[i] = display_col_to_byte(line, line_len, layout->col_starts[i], i > 0);
        if (i > 0 && offsets[i] < offsets[i - 1]) offsets[i] = offsets[i - 1];
    }
    offsets[layout->count] = line_len;

    if (layout->idx_name >= 0) {
        copy_trimmed_slice(line, offsets[layout->idx_name], offsets[layout->idx_name + 1],
                           out->name, sizeof out->name);
    }
    if (layout->idx_id >= 0) {
        copy_trimmed_slice(line, offsets[layout->idx_id], offsets[layout->idx_id + 1],
                           out->id, sizeof out->id);
    }
    if (layout->idx_version >= 0) {
        copy_trimmed_slice(line, offsets[layout->idx_version], offsets[layout->idx_version + 1],
                           out->version, sizeof out->version);
    }
    if (layout->idx_available >= 0) {
        copy_trimmed_slice(line, offsets[layout->idx_available], offsets[layout->idx_available + 1],
                           out->available, sizeof out->available);
    }
    if (layout->idx_match >= 0) {
        copy_trimmed_slice(line, offsets[layout->idx_match], offsets[layout->idx_match + 1],
                           out->match, sizeof out->match);
    }
    if (layout->idx_source >= 0) {
        copy_trimmed_slice(line, offsets[layout->idx_source], offsets[layout->idx_source + 1],
                           out->source, sizeof out->source);
    }
    out->explicit_target = explicit_target;

    if (!out->name[0] || !out->id[0] || !out->version[0]) return false;

    /* Package IDs never contain spaces except ARP\... or MSIX\... system IDs. */
    if (!starts_with_ci(out->id, "ARP\\") && !starts_with_ci(out->id, "MSIX\\")) {
        if (strchr(out->id, ' ') != NULL) return false;
    }
    /* Source, when present, is a single token. */
    if (out->source[0] && strchr(out->source, ' ') != NULL) return false;

    return true;
}

bool winget_parse_table_output(const char *raw_output, winget_parse_mode mode,
                               winget_package_list *out) {
    if (!out) return false;
    winget_package_list_clear(out);
    if (!raw_output || !raw_output[0]) return true;

    char prev_line[2048] = "";
    char line[2048];
    table_layout layout;
    memset(&layout, 0, sizeof layout);
    bool in_table = false;
    int table_count = 0;

    const char *p = raw_output;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t raw_len = nl ? (size_t)(nl - p) : strlen(p);
        sanitize_line(p, raw_len, line, sizeof line);
        p = nl ? nl + 1 : p + raw_len;

        if (is_dash_separator(line)) {
            if (prev_line[0] && parse_header_layout(prev_line, mode, &layout)) {
                in_table = true;
                ++table_count;
            } else {
                in_table = false;
            }
            prev_line[0] = '\0';
            continue;
        }

        if (in_table) {
            if (is_blank_line(line)) {
                in_table = false;
                prev_line[0] = '\0';
                continue;
            }
            if (line[0] == '<') {
                if (mode == WINGET_PARSE_SEARCH) out->truncated = true;
                in_table = false;
                prev_line[0] = '\0';
                continue;
            }
            winget_package pkg;
            bool explicit_target = (mode == WINGET_PARSE_UPGRADE && table_count > 1);
            if (extract_row(line, &layout, explicit_target, &pkg)) {
                if (!winget_package_list_push(out, &pkg)) return false;
            } else {
                /* Footer summary line (e.g. "25 upgrades available.") ends the table. */
                in_table = false;
                snprintf(prev_line, sizeof prev_line, "%s", line);
            }
            continue;
        }

        if (!is_blank_line(line)) {
            snprintf(prev_line, sizeof prev_line, "%s", line);
        } else {
            prev_line[0] = '\0';
        }
    }

    return true;
}

/* ---------------- `winget pin list` Parser & Pin Matching ---------------- */

enum { MAX_PIN_COLS = 8 };

typedef struct {
    int count;
    int col_starts[MAX_PIN_COLS];
    char headers[MAX_PIN_COLS][32];
    int idx_name;
    int idx_id;
    int idx_version;
    int idx_source;
} pin_table_layout;

static bool parse_pin_header_layout(const char *header, pin_table_layout *layout) {
    memset(layout, 0, sizeof *layout);
    layout->idx_name = -1;
    layout->idx_id = -1;
    layout->idx_version = -1;
    layout->idx_source = -1;

    const char *p = header;
    const char *end = header + strlen(header);
    int dcol = 0;
    bool in_word = false;
    size_t tok_len = 0;

    while (p < end) {
        uint32_t cp = 0;
        size_t adv = decode_utf8(p, end, &cp);
        bool is_space = (cp == ' ' || cp == '\t');
        if (!is_space && !in_word) {
            if (layout->count >= MAX_PIN_COLS) break;
            layout->col_starts[layout->count] = dcol;
            layout->headers[layout->count][0] = '\0';
            tok_len = 0;
            in_word = true;
            ++layout->count;
        } else if (is_space && in_word) {
            in_word = false;
        }
        if (in_word) {
            int cur = layout->count - 1;
            if (tok_len + adv < sizeof layout->headers[cur]) {
                memcpy(layout->headers[cur] + tok_len, p, adv);
                tok_len += adv;
                layout->headers[cur][tok_len] = '\0';
            }
        }
        dcol += codepoint_display_width(cp);
        p += adv;
    }

    if (layout->count < 3) return false;

    for (int i = 0; i < layout->count; ++i) {
        const char *h = layout->headers[i];
        if (winget_str_eq_ci(h, "Name")) layout->idx_name = i;
        else if (winget_str_eq_ci(h, "Id")) layout->idx_id = i;
        else if (winget_str_eq_ci(h, "Version")) layout->idx_version = i;
        else if (winget_str_eq_ci(h, "Source")) layout->idx_source = i;
    }

    if (layout->idx_name < 0 || layout->idx_id < 0 || layout->idx_version < 0) {
        layout->idx_name = 0;
        layout->idx_id = 1;
        layout->idx_version = 2;
        layout->idx_source = (layout->count >= 4) ? 3 : -1;
    }

    return layout->idx_name >= 0 && layout->idx_id >= 0 && layout->idx_version >= 0;
}

static bool extract_pin_row(const char *line, const pin_table_layout *layout,
                            winget_package *out) {
    memset(out, 0, sizeof *out);
    size_t line_len = strlen(line);
    size_t offsets[MAX_PIN_COLS + 1];
    for (int i = 0; i < layout->count; ++i) {
        offsets[i] = display_col_to_byte(line, line_len, layout->col_starts[i], i > 0);
        if (i > 0 && offsets[i] < offsets[i - 1]) offsets[i] = offsets[i - 1];
    }
    offsets[layout->count] = line_len;

    if (layout->idx_name >= 0) {
        copy_trimmed_slice(line, offsets[layout->idx_name], offsets[layout->idx_name + 1],
                           out->name, sizeof out->name);
    }
    if (layout->idx_id >= 0) {
        copy_trimmed_slice(line, offsets[layout->idx_id], offsets[layout->idx_id + 1],
                           out->id, sizeof out->id);
    }
    if (layout->idx_version >= 0) {
        copy_trimmed_slice(line, offsets[layout->idx_version], offsets[layout->idx_version + 1],
                           out->version, sizeof out->version);
    }
    if (layout->idx_source >= 0) {
        copy_trimmed_slice(line, offsets[layout->idx_source], offsets[layout->idx_source + 1],
                           out->source, sizeof out->source);
    }
    out->is_pinned = true;

    if (!out->id[0] || !winget_is_valid_package_id(out->id)) return false;
    if (!starts_with_ci(out->id, "ARP\\") && !starts_with_ci(out->id, "MSIX\\")) {
        if (strchr(out->id, ' ') != NULL) return false;
    }
    if (out->source[0] && strchr(out->source, ' ') != NULL) {
        /* If localized header had no Source column at index 3, clear non-token text. */
        out->source[0] = '\0';
    }
    if (!out->name[0]) {
        snprintf(out->name, sizeof out->name, "%s", out->id);
    }
    return true;
}

bool winget_parse_pin_list_output(const char *raw_output, winget_package_list *out) {
    if (!out) return false;
    winget_package_list_clear(out);
    if (!raw_output || !raw_output[0]) return true;

    char prev_line[2048] = "";
    char line[2048];
    pin_table_layout layout;
    memset(&layout, 0, sizeof layout);
    bool in_table = false;

    const char *p = raw_output;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t raw_len = nl ? (size_t)(nl - p) : strlen(p);
        sanitize_line(p, raw_len, line, sizeof line);
        p = nl ? nl + 1 : p + raw_len;

        if (is_dash_separator(line)) {
            in_table = prev_line[0] && parse_pin_header_layout(prev_line, &layout);
            prev_line[0] = '\0';
            continue;
        }

        if (in_table) {
            if (is_blank_line(line) || line[0] == '<') {
                in_table = false;
                prev_line[0] = '\0';
                continue;
            }
            winget_package pkg;
            if (extract_pin_row(line, &layout, &pkg)) {
                if (!winget_package_list_push(out, &pkg)) return false;
            } else {
                in_table = false;
                snprintf(prev_line, sizeof prev_line, "%s", line);
            }
            continue;
        }

        if (!is_blank_line(line)) {
            snprintf(prev_line, sizeof prev_line, "%s", line);
        } else {
            prev_line[0] = '\0';
        }
    }

    return true;
}

size_t winget_apply_pins(winget_package_list *list, const winget_package_list *pins) {
    if (!list || !list->items) return 0;
    size_t pinned_count = 0;
    for (size_t i = 0; i < list->count; ++i) {
        bool matched = false;
        if (pins && pins->items) {
            for (size_t j = 0; j < pins->count; ++j) {
                if (winget_str_eq_ci(list->items[i].id, pins->items[j].id)) {
                    matched = true;
                    break;
                }
            }
        }
        list->items[i].is_pinned = matched;
        if (matched) pinned_count++;
    }
    return pinned_count;
}

bool winget_parse_version_output(const char *raw_output, char *version_out, size_t cap) {
    if (!version_out || cap == 0) return false;
    version_out[0] = '\0';
    if (!raw_output || !raw_output[0]) return false;

    char line[256];
    const char *p = raw_output;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t raw_len = nl ? (size_t)(nl - p) : strlen(p);
        sanitize_line(p, raw_len, line, sizeof line);
        p = nl ? nl + 1 : p + raw_len;

        const char *s = line;
        while (*s == ' ') ++s;
        if (!*s) continue;

        /* Expected forms like "v1.30.320" or "1.30.320-preview". */
        const char *start = s;
        if (*s == 'v' || *s == 'V') ++s;
        if (!isdigit((unsigned char)*s)) continue;

        const char *end = s;
        while (*end && *end != ' ' && *end != '\t') ++end;
        size_t len = (size_t)(end - start);
        if (len == 0 || len >= cap) return false;
        memcpy(version_out, start, len);
        version_out[len] = '\0';
        return true;
    }
    return false;
}

bool winget_is_valid_package_id(const char *id) {
    if (!id || !id[0]) return false;
    if (id[0] == '-') return false;
    size_t len = 0;
    for (const char *p = id; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20u || c == 0x7Fu) return false;
        ++len;
        if (len >= WINGET_ID_MAX) return false;
    }
    return true;
}

bool winget_is_valid_source(const char *source) {
    if (!source || !source[0]) return false;
    if (source[0] == '-') return false;
    size_t len = 0;
    for (const char *p = source; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '-' || c == '_' || c == '.')) return false;
        ++len;
        if (len >= WINGET_SOURCE_MAX) return false;
    }
    return true;
}

/* Windows CommandLineToArgvW-compatible argument quoting. */
bool winget_format_win32_arg(const char *arg, char *out, size_t cap) {
    if (!arg || !out || cap == 0) return false;
    bool need_quotes = (arg[0] == '\0');
    for (const char *p = arg; *p; ++p) {
        if (*p == ' ' || *p == '\t' || *p == '"' || *p == '\n' || *p == '\v') {
            need_quotes = true;
            break;
        }
    }

    size_t pos = 0;
    if (!need_quotes) {
        size_t len = strlen(arg);
        if (len + 1 > cap) return false;
        memcpy(out, arg, len + 1);
        return true;
    }

    if (pos + 1 >= cap) return false;
    out[pos++] = '"';
    const char *p = arg;
    while (*p) {
        size_t backslashes = 0;
        while (*p == '\\') {
            ++backslashes;
            ++p;
        }
        if (*p == '\0') {
            if (pos + backslashes * 2 + 2 > cap) return false;
            for (size_t i = 0; i < backslashes * 2; ++i) out[pos++] = '\\';
            break;
        } else if (*p == '"') {
            if (pos + backslashes * 2 + 2 >= cap) return false;
            for (size_t i = 0; i < backslashes * 2 + 1; ++i) out[pos++] = '\\';
            out[pos++] = '"';
            ++p;
        } else {
            if (pos + backslashes + 2 > cap) return false;
            for (size_t i = 0; i < backslashes; ++i) out[pos++] = '\\';
            out[pos++] = *p++;
        }
    }
    if (pos + 2 > cap) return false;
    out[pos++] = '"';
    out[pos] = '\0';
    return true;
}

static bool append_raw(char *out, size_t cap, size_t *pos, const char *text) {
    size_t len = strlen(text);
    if (*pos + len + 1 > cap) return false;
    memcpy(out + *pos, text, len);
    *pos += len;
    out[*pos] = '\0';
    return true;
}

static bool append_arg(char *out, size_t cap, size_t *pos, const char *arg) {
    char quoted[512];
    if (!winget_format_win32_arg(arg, quoted, sizeof quoted)) return false;
    if (*pos > 0 && !append_raw(out, cap, pos, " ")) return false;
    return append_raw(out, cap, pos, quoted);
}

bool winget_build_list_cmdline(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    int n = snprintf(out, cap, "winget.exe list --accept-source-agreements --disable-interactivity");
    return n > 0 && (size_t)n < cap;
}

bool winget_build_upgrade_list_cmdline(char *out, size_t cap) {
    return winget_build_upgrade_list_source_cmdline(NULL, out, cap);
}

bool winget_build_upgrade_list_source_cmdline(const char *source, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    if (source && source[0]) {
        if (!winget_is_valid_source(source)) return false;
        size_t pos = 0;
        if (!append_raw(out, cap, &pos, "winget.exe upgrade --source")) return false;
        if (!append_arg(out, cap, &pos, source)) return false;
        return append_raw(out, cap, &pos, " --accept-source-agreements --disable-interactivity");
    }
    int n = snprintf(out, cap, "winget.exe upgrade --accept-source-agreements --disable-interactivity");
    return n > 0 && (size_t)n < cap;
}

bool winget_build_search_cmdline(const char *query, const char *source, int count,
                                 char *out, size_t cap) {
    if (!query || !query[0] || !out || cap == 0) return false;
    for (const char *p = query; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20u || c == 0x7Fu) return false;
    }
    if (source && source[0] && !winget_is_valid_source(source)) return false;

    size_t pos = 0;
    if (!append_raw(out, cap, &pos, "winget.exe search --query")) return false;
    if (!append_arg(out, cap, &pos, query)) return false;
    if (source && source[0]) {
        if (!append_raw(out, cap, &pos, " --source")) return false;
        if (!append_arg(out, cap, &pos, source)) return false;
    }
    if (count > 0) {
        char count_buf[16];
        snprintf(count_buf, sizeof count_buf, "%d", count);
        if (!append_raw(out, cap, &pos, " --count")) return false;
        if (!append_arg(out, cap, &pos, count_buf)) return false;
    }
    return append_raw(out, cap, &pos, " --accept-source-agreements --disable-interactivity");
}

static bool build_pkg_action_cmdline(const char *verb, const char *id, const char *source,
                                     bool include_pkg_agreements, bool silent,
                                     char *out, size_t cap) {
    if (!winget_is_valid_package_id(id) || !out || cap == 0) return false;
    if (source && source[0] && !winget_is_valid_source(source)) return false;

    size_t pos = 0;
    if (!append_raw(out, cap, &pos, "winget.exe ")) return false;
    if (!append_raw(out, cap, &pos, verb)) return false;
    if (!append_raw(out, cap, &pos, " --id")) return false;
    if (!append_arg(out, cap, &pos, id)) return false;
    if (!append_raw(out, cap, &pos, " --exact")) return false;
    if (source && source[0]) {
        if (!append_raw(out, cap, &pos, " --source")) return false;
        if (!append_arg(out, cap, &pos, source)) return false;
    }
    if (silent) {
        if (!append_raw(out, cap, &pos, " --silent")) return false;
    }
    if (include_pkg_agreements) {
        if (!append_raw(out, cap, &pos, " --accept-package-agreements")) return false;
    }
    return append_raw(out, cap, &pos, " --accept-source-agreements --disable-interactivity");
}

bool winget_build_install_cmdline(const char *id, const char *source, bool silent,
                                  char *out, size_t cap) {
    return build_pkg_action_cmdline("install", id, source, true, silent, out, cap);
}

bool winget_build_upgrade_cmdline(const char *id, const char *source, bool silent,
                                  char *out, size_t cap) {
    return build_pkg_action_cmdline("upgrade", id, source, true, silent, out, cap);
}

bool winget_build_uninstall_cmdline(const char *id, const char *source, bool silent,
                                    char *out, size_t cap) {
    return build_pkg_action_cmdline("uninstall", id, source, false, silent, out, cap);
}

bool winget_build_pin_list_cmdline(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    int n = snprintf(out, cap, "winget.exe pin list --accept-source-agreements");
    return n > 0 && (size_t)n < cap;
}

bool winget_build_pin_add_cmdline(const char *id, const char *source, bool blocking,
                                  char *out, size_t cap) {
    if (!winget_is_valid_package_id(id) || !out || cap == 0) return false;
    if (source && source[0] && !winget_is_valid_source(source)) return false;

    size_t pos = 0;
    if (!append_raw(out, cap, &pos, "winget.exe pin add --id")) return false;
    if (!append_arg(out, cap, &pos, id)) return false;
    if (!append_raw(out, cap, &pos, " --exact")) return false;
    if (source && source[0]) {
        if (!append_raw(out, cap, &pos, " --source")) return false;
        if (!append_arg(out, cap, &pos, source)) return false;
    }
    if (blocking) {
        if (!append_raw(out, cap, &pos, " --blocking")) return false;
    }
    return append_raw(out, cap, &pos, " --accept-source-agreements");
}

bool winget_build_pin_remove_cmdline(const char *id, const char *source,
                                     char *out, size_t cap) {
    if (!winget_is_valid_package_id(id) || !out || cap == 0) return false;
    if (source && source[0] && !winget_is_valid_source(source)) return false;

    size_t pos = 0;
    if (!append_raw(out, cap, &pos, "winget.exe pin remove --id")) return false;
    if (!append_arg(out, cap, &pos, id)) return false;
    if (!append_raw(out, cap, &pos, " --exact")) return false;
    if (source && source[0]) {
        if (!append_raw(out, cap, &pos, " --source")) return false;
        if (!append_arg(out, cap, &pos, source)) return false;
    }
    return append_raw(out, cap, &pos, " --accept-source-agreements");
}

/* ---------------- Inventory Cache JSON Serialization ---------------- */

static void append_pkg_array_json(yyjson_mut_doc *doc, yyjson_mut_val *arr,
                                  const winget_package_list *list) {
    if (!list) return;
    for (size_t i = 0; i < list->count; ++i) {
        const winget_package *p = &list->items[i];
        if (!p->name[0] || !p->id[0]) continue;
        yyjson_mut_val *obj = yyjson_mut_obj(doc);
        if (!obj) continue;
        yyjson_mut_obj_add_str(doc, obj, "name", p->name);
        yyjson_mut_obj_add_str(doc, obj, "id", p->id);
        yyjson_mut_obj_add_str(doc, obj, "version", p->version);
        if (p->available[0]) {
            yyjson_mut_obj_add_str(doc, obj, "available", p->available);
        }
        if (p->source[0]) {
            yyjson_mut_obj_add_str(doc, obj, "source", p->source);
        }
        if (p->explicit_target) {
            yyjson_mut_obj_add_bool(doc, obj, "explicit_target", true);
        }
        if (p->is_pinned) {
            yyjson_mut_obj_add_bool(doc, obj, "pinned", true);
        }
        yyjson_mut_arr_append(arr, obj);
    }
}

static bool parse_pkg_array_json(yyjson_val *arr, winget_package_list *out) {
    if (!yyjson_is_arr(arr) || !out) return false;
    size_t idx = 0, max = 0;
    yyjson_val *item = NULL;
    yyjson_arr_foreach(arr, idx, max, item) {
        if (!yyjson_is_obj(item)) continue;
        yyjson_val *v_name = yyjson_obj_get(item, "name");
        yyjson_val *v_id = yyjson_obj_get(item, "id");
        if (!yyjson_is_str(v_name) || !yyjson_is_str(v_id)) continue;

        const char *name = yyjson_get_str(v_name);
        const char *id = yyjson_get_str(v_id);
        if (!name || !name[0] || !id || !id[0]) continue;

        winget_package pkg;
        memset(&pkg, 0, sizeof pkg);
        snprintf(pkg.name, sizeof pkg.name, "%s", name);
        snprintf(pkg.id, sizeof pkg.id, "%s", id);

        yyjson_val *v_ver = yyjson_obj_get(item, "version");
        if (yyjson_is_str(v_ver)) {
            snprintf(pkg.version, sizeof pkg.version, "%s", yyjson_get_str(v_ver));
        }
        yyjson_val *v_avail = yyjson_obj_get(item, "available");
        if (yyjson_is_str(v_avail)) {
            snprintf(pkg.available, sizeof pkg.available, "%s", yyjson_get_str(v_avail));
        }
        yyjson_val *v_src = yyjson_obj_get(item, "source");
        if (yyjson_is_str(v_src)) {
            snprintf(pkg.source, sizeof pkg.source, "%s", yyjson_get_str(v_src));
        }
        yyjson_val *v_exp = yyjson_obj_get(item, "explicit_target");
        if (yyjson_is_bool(v_exp)) {
            pkg.explicit_target = yyjson_get_bool(v_exp);
        }
        yyjson_val *v_pin = yyjson_obj_get(item, "pinned");
        if (yyjson_is_bool(v_pin)) {
            pkg.is_pinned = yyjson_get_bool(v_pin);
        }
        if (!winget_package_list_push(out, &pkg)) return false;
    }
    return true;
}

char *winget_inventory_cache_to_json(const winget_package_list *installed,
                                     const winget_package_list *updates,
                                     const char *winget_version,
                                     uint64_t saved_at_epoch) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_int(doc, root, "schema", 1);
    yyjson_mut_obj_add_uint(doc, root, "saved_at", saved_at_epoch);
    if (winget_version && winget_version[0]) {
        yyjson_mut_obj_add_str(doc, root, "winget_version", winget_version);
    }

    yyjson_mut_val *inst_arr = yyjson_mut_arr(doc);
    append_pkg_array_json(doc, inst_arr, installed);
    yyjson_mut_obj_add_val(doc, root, "installed", inst_arr);

    yyjson_mut_val *upd_arr = yyjson_mut_arr(doc);
    append_pkg_array_json(doc, upd_arr, updates);
    yyjson_mut_obj_add_val(doc, root, "updates", upd_arr);

    char *out = yyjson_mut_write(doc, 0, NULL);
    yyjson_mut_doc_free(doc);
    return out;
}

bool winget_inventory_cache_from_json(const char *json,
                                      winget_package_list *installed_out,
                                      winget_package_list *updates_out,
                                      char *version_out, size_t version_cap,
                                      uint64_t *saved_at_out) {
    if (!json || !json[0] || !installed_out || !updates_out) return false;

    yyjson_doc *doc = yyjson_read(json, strlen(json), 0);
    if (!doc) return false;

    bool ok = false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_obj(root)) {
        yyjson_val *v_schema = yyjson_obj_get(root, "schema");
        yyjson_val *v_inst = yyjson_obj_get(root, "installed");
        yyjson_val *v_upd = yyjson_obj_get(root, "updates");

        if (yyjson_is_int(v_schema) && yyjson_get_int(v_schema) == 1 &&
            yyjson_is_arr(v_inst)) {
            winget_package_list parsed_inst, parsed_upd;
            winget_package_list_init(&parsed_inst);
            winget_package_list_init(&parsed_upd);

            bool inst_ok = parse_pkg_array_json(v_inst, &parsed_inst);
            bool upd_ok = !v_upd || parse_pkg_array_json(v_upd, &parsed_upd);
            if (inst_ok && upd_ok) {
                winget_package_list_free(installed_out);
                winget_package_list_free(updates_out);
                *installed_out = parsed_inst;
                *updates_out = parsed_upd;

                if (version_out && version_cap > 0) {
                    version_out[0] = '\0';
                    yyjson_val *v_ver = yyjson_obj_get(root, "winget_version");
                    if (yyjson_is_str(v_ver)) {
                        snprintf(version_out, version_cap, "%s", yyjson_get_str(v_ver));
                    }
                }
                if (saved_at_out) {
                    *saved_at_out = 0;
                    yyjson_val *v_ts = yyjson_obj_get(root, "saved_at");
                    if (yyjson_is_uint(v_ts)) {
                        *saved_at_out = yyjson_get_uint(v_ts);
                    } else if (yyjson_is_int(v_ts) && yyjson_get_sint(v_ts) > 0) {
                        *saved_at_out = (uint64_t)yyjson_get_sint(v_ts);
                    }
                }
                ok = true;
            } else {
                winget_package_list_free(&parsed_inst);
                winget_package_list_free(&parsed_upd);
            }
        }
    }

    yyjson_doc_free(doc);
    return ok;
}

/* ---------------- WinGet / WinKit Export & Import JSON ---------------- */

static bool is_local_only_id(const char *id) {
    return !id || !id[0] || starts_with_ci(id, "ARP\\") || starts_with_ci(id, "MSIX\\");
}

static bool pkg_list_has_id(const winget_package_list *list, const char *id) {
    if (!list || !id || !id[0]) return false;
    for (size_t i = 0; i < list->count; ++i) {
        if (winget_str_eq_ci(list->items[i].id, id)) return true;
    }
    return false;
}

static void add_source_details_json(yyjson_mut_doc *doc, yyjson_mut_val *src_obj,
                                    const char *source_name) {
    yyjson_mut_val *details = yyjson_mut_obj(doc);
    if (!details) return;
    if (winget_str_eq_ci(source_name, "winget")) {
        yyjson_mut_obj_add_str(doc, details, "Argument", "https://cdn.winget.microsoft.com/cache");
        yyjson_mut_obj_add_str(doc, details, "Identifier", "Microsoft.Winget.Source_8wekyb3d8bbwe");
        yyjson_mut_obj_add_str(doc, details, "Name", "winget");
        yyjson_mut_obj_add_str(doc, details, "Type", "Microsoft.PreIndexed.Package");
    } else if (winget_str_eq_ci(source_name, "msstore")) {
        yyjson_mut_obj_add_str(doc, details, "Argument", "https://storeedgefd.dsx.mp.microsoft.com/v9.0");
        yyjson_mut_obj_add_str(doc, details, "Identifier", "StoreEdgeFD");
        yyjson_mut_obj_add_str(doc, details, "Name", "msstore");
        yyjson_mut_obj_add_str(doc, details, "Type", "Microsoft.Rest");
    } else {
        yyjson_mut_obj_add_strcpy(doc, details, "Name", source_name);
    }
    yyjson_mut_obj_add_val(doc, src_obj, "SourceDetails", details);
}

char *winget_export_packages_json(const winget_package_list *list) {
    if (!list) return NULL;

    /* Deduplicate exportable packages (skipping ARP\ / MSIX\ local-only IDs). */
    winget_package_list unique;
    winget_package_list_init(&unique);
    for (size_t i = 0; i < list->count; ++i) {
        const winget_package *p = &list->items[i];
        if (is_local_only_id(p->id) || !winget_is_valid_package_id(p->id)) continue;
        if (pkg_list_has_id(&unique, p->id)) continue;
        winget_package copy = *p;
        if (!copy.source[0]) {
            snprintf(copy.source, sizeof copy.source, "winget");
        }
        if (!winget_package_list_push(&unique, &copy)) {
            winget_package_list_free(&unique);
            return NULL;
        }
    }

    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        winget_package_list_free(&unique);
        return NULL;
    }

    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);

    yyjson_mut_obj_add_str(doc, root, "$schema", "https://aka.ms/winget-packages.schema.2.0.json");

    char created_at[40] = "1970-01-01T00:00:00.000-00:00";
    time_t now = time(NULL);
    struct tm utc_tm;
    memset(&utc_tm, 0, sizeof utc_tm);
    if (gmtime_s(&utc_tm, &now) == 0) {
        snprintf(created_at, sizeof created_at,
                 "%04d-%02d-%02dT%02d:%02d:%02d.000-00:00",
                 utc_tm.tm_year + 1900, utc_tm.tm_mon + 1, utc_tm.tm_mday,
                 utc_tm.tm_hour, utc_tm.tm_min, utc_tm.tm_sec);
    }
    yyjson_mut_obj_add_strcpy(doc, root, "CreationDate", created_at);

    /* Collect distinct sources preserving insertion order. */
    char sources[16][WINGET_SOURCE_MAX];
    size_t source_count = 0;
    for (size_t i = 0; i < unique.count; ++i) {
        const char *src = unique.items[i].source[0] ? unique.items[i].source : "winget";
        bool seen = false;
        for (size_t s = 0; s < source_count; ++s) {
            if (winget_str_eq_ci(sources[s], src)) {
                seen = true;
                break;
            }
        }
        if (!seen && source_count < 16) {
            snprintf(sources[source_count++], WINGET_SOURCE_MAX, "%s", src);
        }
    }

    yyjson_mut_val *sources_arr = yyjson_mut_arr(doc);
    for (size_t s = 0; s < source_count; ++s) {
        yyjson_mut_val *src_obj = yyjson_mut_obj(doc);
        yyjson_mut_val *pkgs_arr = yyjson_mut_arr(doc);
        for (size_t i = 0; i < unique.count; ++i) {
            const winget_package *p = &unique.items[i];
            if (!winget_str_eq_ci(p->source, sources[s])) continue;
            yyjson_mut_val *pobj = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_strcpy(doc, pobj, "PackageIdentifier", p->id);
            yyjson_mut_arr_append(pkgs_arr, pobj);
        }
        yyjson_mut_obj_add_val(doc, src_obj, "Packages", pkgs_arr);
        add_source_details_json(doc, src_obj, sources[s]);
        yyjson_mut_arr_append(sources_arr, src_obj);
    }
    yyjson_mut_obj_add_val(doc, root, "Sources", sources_arr);

    /* Friendly WinKit metadata block (ignored by `winget import`, used by WinKit on re-import). */
    yyjson_mut_val *wk_obj = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_int(doc, wk_obj, "schema", 1);
    yyjson_mut_obj_add_str(doc, wk_obj, "generator", "WinKit");
    yyjson_mut_val *meta_arr = yyjson_mut_arr(doc);
    for (size_t i = 0; i < unique.count; ++i) {
        const winget_package *p = &unique.items[i];
        yyjson_mut_val *m = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_strcpy(doc, m, "id", p->id);
        yyjson_mut_obj_add_strcpy(doc, m, "name", p->name[0] ? p->name : p->id);
        if (p->version[0]) yyjson_mut_obj_add_strcpy(doc, m, "version", p->version);
        if (p->source[0]) yyjson_mut_obj_add_strcpy(doc, m, "source", p->source);
        if (p->is_pinned) yyjson_mut_obj_add_bool(doc, m, "pinned", true);
        yyjson_mut_arr_append(meta_arr, m);
    }
    yyjson_mut_obj_add_val(doc, wk_obj, "packages", meta_arr);
    yyjson_mut_obj_add_val(doc, root, "WinKit", wk_obj);

    char *out = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, NULL);
    yyjson_mut_doc_free(doc);
    winget_package_list_free(&unique);
    return out;
}

static bool import_push_pkg(winget_package_list *dst, const char *id, const char *name,
                            const char *version, const char *source, bool pinned) {
    if (is_local_only_id(id) || !winget_is_valid_package_id(id)) return true;
    if (pkg_list_has_id(dst, id)) return true;

    winget_package pkg;
    memset(&pkg, 0, sizeof pkg);
    snprintf(pkg.id, sizeof pkg.id, "%s", id);
    snprintf(pkg.name, sizeof pkg.name, "%s", (name && name[0]) ? name : id);
    if (version && version[0]) snprintf(pkg.version, sizeof pkg.version, "%s", version);
    if (source && source[0] && winget_is_valid_source(source)) {
        snprintf(pkg.source, sizeof pkg.source, "%s", source);
    }
    pkg.is_pinned = pinned;
    return winget_package_list_push(dst, &pkg);
}

static bool import_array_entries(yyjson_val *arr, const char *default_source,
                                 winget_package_list *dst) {
    if (!yyjson_is_arr(arr)) return false;
    size_t idx = 0, max = 0;
    yyjson_val *item = NULL;
    yyjson_arr_foreach(arr, idx, max, item) {
        if (yyjson_is_str(item)) {
            const char *id = yyjson_get_str(item);
            if (!import_push_pkg(dst, id, NULL, NULL, default_source, false)) return false;
        } else if (yyjson_is_obj(item)) {
            yyjson_val *v_id = yyjson_obj_get(item, "PackageIdentifier");
            if (!yyjson_is_str(v_id)) v_id = yyjson_obj_get(item, "id");
            if (!yyjson_is_str(v_id)) continue;

            yyjson_val *v_name = yyjson_obj_get(item, "Name");
            if (!yyjson_is_str(v_name)) v_name = yyjson_obj_get(item, "name");
            yyjson_val *v_ver = yyjson_obj_get(item, "Version");
            if (!yyjson_is_str(v_ver)) v_ver = yyjson_obj_get(item, "version");
            yyjson_val *v_src = yyjson_obj_get(item, "Source");
            if (!yyjson_is_str(v_src)) v_src = yyjson_obj_get(item, "source");
            yyjson_val *v_pin = yyjson_obj_get(item, "pinned");

            const char *src = yyjson_is_str(v_src) ? yyjson_get_str(v_src) : default_source;
            if (!import_push_pkg(dst,
                                 yyjson_get_str(v_id),
                                 yyjson_is_str(v_name) ? yyjson_get_str(v_name) : NULL,
                                 yyjson_is_str(v_ver) ? yyjson_get_str(v_ver) : NULL,
                                 src,
                                 yyjson_is_bool(v_pin) ? yyjson_get_bool(v_pin) : false)) {
                return false;
            }
        }
    }
    return true;
}

static void enrich_from_winkit_meta(winget_package_list *dst, yyjson_val *meta_arr) {
    if (!dst || !yyjson_is_arr(meta_arr)) return;
    size_t idx = 0, max = 0;
    yyjson_val *item = NULL;
    yyjson_arr_foreach(meta_arr, idx, max, item) {
        if (!yyjson_is_obj(item)) continue;
        yyjson_val *v_id = yyjson_obj_get(item, "id");
        if (!yyjson_is_str(v_id)) continue;
        const char *id = yyjson_get_str(v_id);
        for (size_t i = 0; i < dst->count; ++i) {
            if (!winget_str_eq_ci(dst->items[i].id, id)) continue;
            yyjson_val *v_name = yyjson_obj_get(item, "name");
            if (yyjson_is_str(v_name) && yyjson_get_str(v_name)[0]) {
                snprintf(dst->items[i].name, sizeof dst->items[i].name, "%s", yyjson_get_str(v_name));
            }
            yyjson_val *v_ver = yyjson_obj_get(item, "version");
            if (yyjson_is_str(v_ver) && yyjson_get_str(v_ver)[0] && !dst->items[i].version[0]) {
                snprintf(dst->items[i].version, sizeof dst->items[i].version, "%s", yyjson_get_str(v_ver));
            }
            yyjson_val *v_pin = yyjson_obj_get(item, "pinned");
            if (yyjson_is_bool(v_pin)) {
                dst->items[i].is_pinned = yyjson_get_bool(v_pin);
            }
            break;
        }
    }
}

bool winget_import_packages_json(const char *json, winget_package_list *out) {
    if (!json || !json[0] || !out) return false;

    yyjson_doc *doc = yyjson_read(json, strlen(json), YYJSON_READ_ALLOW_BOM);
    if (!doc) return false;

    winget_package_list parsed;
    winget_package_list_init(&parsed);
    bool recognized = false;
    bool ok = true;

    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_arr(root)) {
        recognized = true;
        ok = import_array_entries(root, NULL, &parsed);
    } else if (yyjson_is_obj(root)) {
        yyjson_val *v_sources = yyjson_obj_get(root, "Sources");
        if (yyjson_is_arr(v_sources)) {
            recognized = true;
            size_t sidx = 0, smax = 0;
            yyjson_val *src_obj = NULL;
            yyjson_arr_foreach(v_sources, sidx, smax, src_obj) {
                if (!yyjson_is_obj(src_obj)) continue;
                const char *src_name = NULL;
                yyjson_val *v_det = yyjson_obj_get(src_obj, "SourceDetails");
                if (yyjson_is_obj(v_det)) {
                    yyjson_val *v_sname = yyjson_obj_get(v_det, "Name");
                    if (yyjson_is_str(v_sname)) src_name = yyjson_get_str(v_sname);
                }
                yyjson_val *v_pkgs = yyjson_obj_get(src_obj, "Packages");
                if (yyjson_is_arr(v_pkgs)) {
                    if (!import_array_entries(v_pkgs, src_name, &parsed)) {
                        ok = false;
                        break;
                    }
                }
            }
            yyjson_val *v_wk = yyjson_obj_get(root, "WinKit");
            if (ok && yyjson_is_obj(v_wk)) {
                enrich_from_winkit_meta(&parsed, yyjson_obj_get(v_wk, "packages"));
            }
        }

        if (ok && !recognized) {
            yyjson_val *v_pkgs = yyjson_obj_get(root, "packages");
            if (!yyjson_is_arr(v_pkgs)) v_pkgs = yyjson_obj_get(root, "Packages");
            if (yyjson_is_arr(v_pkgs)) {
                recognized = true;
                ok = import_array_entries(v_pkgs, NULL, &parsed);
            }
        }

        if (ok && !recognized) {
            yyjson_val *v_apps = yyjson_obj_get(root, "apps");
            yyjson_val *v_extra = yyjson_obj_get(root, "extra_apps");
            if (yyjson_is_arr(v_apps) || yyjson_is_arr(v_extra)) {
                recognized = true;
                if (yyjson_is_arr(v_apps) && !import_array_entries(v_apps, "winget", &parsed)) {
                    ok = false;
                }
                if (ok && yyjson_is_arr(v_extra) && !import_array_entries(v_extra, NULL, &parsed)) {
                    ok = false;
                }
            }
        }
    }

    yyjson_doc_free(doc);
    if (!recognized || !ok) {
        winget_package_list_free(&parsed);
        return false;
    }

    winget_package_list_free(out);
    *out = parsed;
    return true;
}
