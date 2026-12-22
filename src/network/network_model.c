#include "network_model.h"
#include "winkit_common.h"
#include <yyjson.h>

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Dynamic List Helpers ---------------- */

#define DEFINE_LIST_OPS(PREFIX, LIST_TYPE, ITEM_TYPE, FIELD) \
void PREFIX##_init(LIST_TYPE *list) { \
    if (!list) return; \
    memset(list, 0, sizeof *list); \
} \
void PREFIX##_free(LIST_TYPE *list) { \
    if (!list) return; \
    free(list->FIELD); \
    list->FIELD = NULL; \
    list->count = 0; \
    list->capacity = 0; \
} \
bool PREFIX##_push(LIST_TYPE *list, const ITEM_TYPE *item) { \
    if (!list || !item) return false; \
    if (list->count == list->capacity) { \
        size_t next = list->capacity ? list->capacity * 2 : 16; \
        if (next < list->capacity) return false; \
        ITEM_TYPE *buf = realloc(list->FIELD, next * sizeof(ITEM_TYPE)); \
        if (!buf) return false; \
        list->FIELD = buf; \
        list->capacity = next; \
    } \
    list->FIELD[list->count++] = *item; \
    return true; \
} \
bool PREFIX##_copy(LIST_TYPE *dst, const LIST_TYPE *src) { \
    if (!dst || !src) return false; \
    if (dst == src) return true; \
    if (src->count == 0) { \
        dst->count = 0; \
        return true; \
    } \
    if (dst->capacity < src->count) { \
        ITEM_TYPE *buf = realloc(dst->FIELD, src->count * sizeof(ITEM_TYPE)); \
        if (!buf) return false; \
        dst->FIELD = buf; \
        dst->capacity = src->count; \
    } \
    memcpy(dst->FIELD, src->FIELD, src->count * sizeof(ITEM_TYPE)); \
    dst->count = src->count; \
    return true; \
}

DEFINE_LIST_OPS(network_adapter_list, network_adapter_list, network_adapter, items)
DEFINE_LIST_OPS(network_conn_list, network_conn_list, network_connection, items)
DEFINE_LIST_OPS(network_wifi_list, network_wifi_list, network_wifi_profile, items)
DEFINE_LIST_OPS(network_fw_rule_list, network_fw_rule_list, network_fw_rule, items)

void network_hosts_doc_init(network_hosts_doc *doc) {
    if (!doc) return;
    memset(doc, 0, sizeof *doc);
    doc->use_crlf = true;
}

void network_hosts_doc_free(network_hosts_doc *doc) {
    if (!doc) return;
    free(doc->lines);
    doc->lines = NULL;
    doc->count = 0;
    doc->capacity = 0;
    doc->use_crlf = true;
}

static bool hosts_doc_push(network_hosts_doc *doc, const network_hosts_line *line) {
    if (!doc || !line) return false;
    if (doc->count == doc->capacity) {
        size_t next = doc->capacity ? doc->capacity * 2 : 32;
        if (next < doc->capacity) return false;
        network_hosts_line *buf = realloc(doc->lines, next * sizeof(network_hosts_line));
        if (!buf) return false;
        doc->lines = buf;
        doc->capacity = next;
    }
    doc->lines[doc->count++] = *line;
    return true;
}

bool network_hosts_doc_copy(network_hosts_doc *dst, const network_hosts_doc *src) {
    if (!dst || !src) return false;
    if (dst == src) return true;
    dst->use_crlf = src->use_crlf;
    if (src->count == 0) {
        dst->count = 0;
        return true;
    }
    if (dst->capacity < src->count) {
        network_hosts_line *buf = realloc(dst->lines, src->count * sizeof(network_hosts_line));
        if (!buf) return false;
        dst->lines = buf;
        dst->capacity = src->count;
    }
    memcpy(dst->lines, src->lines, src->count * sizeof(network_hosts_line));
    dst->count = src->count;
    return true;
}

/* ---------------- DNS Preset Catalog ---------------- */

static const network_dns_preset k_dns_presets[] = {
    {
        .id = "dhcp",
        .name = "Automatic (DHCP)",
        .tagline = "Use router / ISP assigned DNS",
        .primary_v4 = "",
        .secondary_v4 = "",
        .primary_v6 = "",
        .secondary_v6 = "",
        .is_dhcp = true,
    },
    {
        .id = "cloudflare",
        .name = "Cloudflare",
        .tagline = "Fast & privacy-first global DNS",
        .primary_v4 = "1.1.1.1",
        .secondary_v4 = "1.0.0.1",
        .primary_v6 = "2606:4700:4700::1111",
        .secondary_v6 = "2606:4700:4700::1001",
        .is_dhcp = false,
    },
    {
        .id = "cloudflare_malware",
        .name = "Cloudflare Malware",
        .tagline = "Blocks malware & phishing domains",
        .primary_v4 = "1.1.1.2",
        .secondary_v4 = "1.0.0.2",
        .primary_v6 = "2606:4700:4700::1112",
        .secondary_v6 = "2606:4700:4700::1002",
        .is_dhcp = false,
    },
    {
        .id = "cloudflare_family",
        .name = "Cloudflare Family",
        .tagline = "Blocks malware & adult content",
        .primary_v4 = "1.1.1.3",
        .secondary_v4 = "1.0.0.3",
        .primary_v6 = "2606:4700:4700::1113",
        .secondary_v6 = "2606:4700:4700::1003",
        .is_dhcp = false,
    },
    {
        .id = "quad9",
        .name = "Quad9",
        .tagline = "Threat-blocking Swiss privacy DNS",
        .primary_v4 = "9.9.9.9",
        .secondary_v4 = "149.112.112.112",
        .primary_v6 = "2620:fe::fe",
        .secondary_v6 = "2620:fe::9",
        .is_dhcp = false,
    },
    {
        .id = "google",
        .name = "Google",
        .tagline = "Google Public DNS",
        .primary_v4 = "8.8.8.8",
        .secondary_v4 = "8.8.4.4",
        .primary_v6 = "2001:4860:4860::8888",
        .secondary_v6 = "2001:4860:4860::8844",
        .is_dhcp = false,
    },
    {
        .id = "adguard",
        .name = "AdGuard",
        .tagline = "Blocks ads, trackers & phishing",
        .primary_v4 = "94.140.14.14",
        .secondary_v4 = "94.140.15.15",
        .primary_v6 = "2a10:50c0::ad1:ff",
        .secondary_v6 = "2a10:50c0::ad2:ff",
        .is_dhcp = false,
    },
    {
        .id = "opendns",
        .name = "OpenDNS",
        .tagline = "Cisco OpenDNS Home shield",
        .primary_v4 = "208.67.222.222",
        .secondary_v4 = "208.67.220.220",
        .primary_v6 = "2620:119:35::35",
        .secondary_v6 = "2620:119:53::53",
        .is_dhcp = false,
    },
};

const network_dns_preset *network_dns_presets(size_t *count_out) {
    if (count_out) *count_out = sizeof(k_dns_presets) / sizeof(k_dns_presets[0]);
    return k_dns_presets;
}

const network_dns_preset *network_dns_find_preset(const char *id) {
    if (!id || !id[0]) return NULL;
    size_t n = sizeof(k_dns_presets) / sizeof(k_dns_presets[0]);
    for (size_t i = 0; i < n; ++i) {
        if (winkit_str_eq_ci(k_dns_presets[i].id, id)) return &k_dns_presets[i];
    }
    return NULL;
}

const network_dns_preset *network_dns_match_preset(const char *primary, const char *secondary, bool dhcp_enabled) {
    size_t n = sizeof(k_dns_presets) / sizeof(k_dns_presets[0]);
    if (primary && primary[0]) {
        for (size_t i = 0; i < n; ++i) {
            if (k_dns_presets[i].is_dhcp) continue;
            if (winkit_str_eq_ci(k_dns_presets[i].primary_v4, primary) ||
                winkit_str_eq_ci(k_dns_presets[i].primary_v6, primary)) {
                if (!secondary || !secondary[0] ||
                    winkit_str_eq_ci(k_dns_presets[i].secondary_v4, secondary) ||
                    winkit_str_eq_ci(k_dns_presets[i].secondary_v6, secondary)) {
                    return &k_dns_presets[i];
                }
            }
        }
    }
    if (dhcp_enabled) {
        return &k_dns_presets[0];
    }
    return NULL;
}

/* ---------------- DNS Packet Builders & Validators ---------------- */

size_t network_build_dns_query(uint16_t tx_id, const char *domain, uint8_t *out, size_t cap) {
    if (!domain || !domain[0] || !out || cap < 18) return 0;

    /* 12-byte RFC 1035 DNS Header */
    memset(out, 0, 12);
    out[0] = (uint8_t)((tx_id >> 8) & 0xFFu);
    out[1] = (uint8_t)(tx_id & 0xFFu);
    out[2] = 0x01; /* Standard query, RD=1 */
    out[3] = 0x00;
    out[4] = 0x00;
    out[5] = 0x01; /* QDCOUNT = 1 */

    size_t pos = 12;
    const char *p = domain;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t label_len = dot ? (size_t)(dot - p) : strlen(p);
        if (label_len == 0 || label_len > 63) return 0;
        if (pos + 1 + label_len + 5 > cap) return 0;
        out[pos++] = (uint8_t)label_len;
        memcpy(out + pos, p, label_len);
        pos += label_len;
        if (!dot) break;
        p = dot + 1;
        if (*p == '\0') break; /* allow trailing root dot */
    }

    if (pos + 5 > cap) return 0;
    out[pos++] = 0x00; /* Root terminator */
    out[pos++] = 0x00;
    out[pos++] = 0x01; /* QTYPE = A (1) */
    out[pos++] = 0x00;
    out[pos++] = 0x01; /* QCLASS = IN (1) */
    return pos;
}

bool network_validate_dns_response(const uint8_t *pkt, size_t len, uint16_t expected_tx_id) {
    if (!pkt || len < 12) return false;
    uint16_t rx_id = (uint16_t)(((uint16_t)pkt[0] << 8) | (uint16_t)pkt[1]);
    if (rx_id != expected_tx_id) return false;
    /* QR bit (0x80) in byte 2 must be set for a response */
    return (pkt[2] & 0x80u) != 0;
}

/* ---------------- IPv4 / IPv6 / Hostname Validation ---------------- */

bool network_validate_ipv4(const char *ip) {
    if (!ip || !ip[0]) return false;
    int parts = 0;
    const char *p = ip;
    while (parts < 4) {
        if (!isdigit((unsigned char)*p)) return false;
        if (*p == '0' && isdigit((unsigned char)p[1])) return false; /* reject leading zeros */
        unsigned int val = 0;
        int digits = 0;
        while (isdigit((unsigned char)*p)) {
            val = val * 10u + (unsigned int)(*p - '0');
            if (val > 255u) return false;
            ++p;
            ++digits;
            if (digits > 3) return false;
        }
        ++parts;
        if (parts < 4) {
            if (*p != '.') return false;
            ++p;
        }
    }
    return *p == '\0';
}

bool network_validate_ipv6(const char *ip) {
    if (!ip || !ip[0]) return false;
    size_t len = strlen(ip);
    if (len < 2 || len > 45) return false;

    const char *p = ip;
    bool seen_double_colon = false;
    int groups = 0;

    if (p[0] == ':') {
        if (p[1] != ':') return false;
        seen_double_colon = true;
        p += 2;
        if (*p == '\0') return true; /* "::" */
    }

    while (*p) {
        /* Check if current segment begins an IPv4 dotted-quad tail ('.' before any ':') */
        const char *dot = strchr(p, '.');
        const char *col = strchr(p, ':');
        if (dot != NULL && (col == NULL || dot < col)) {
            if (!network_validate_ipv4(p)) return false;
            groups += 2;
            if (groups > 8) return false;
            p += strlen(p);
            break;
        }

        int hex_digits = 0;
        while (isxdigit((unsigned char)*p)) {
            ++p;
            ++hex_digits;
            if (hex_digits > 4) return false;
        }
        if (hex_digits == 0) return false;
        ++groups;
        if (groups > 8) return false;

        if (*p == '\0') break;
        if (*p != ':') return false;
        ++p;

        if (*p == '\0') return false; /* trailing single ':' */
        if (*p == ':') {
            if (seen_double_colon) return false;
            seen_double_colon = true;
            ++p;
            if (*p == '\0') break; /* trailing "::" */
            if (*p == ':') return false; /* ":::" */
        }
    }

    if (seen_double_colon) {
        return groups < 8;
    }
    return groups == 8;
}

bool network_validate_ip(const char *ip) {
    return network_validate_ipv4(ip) || network_validate_ipv6(ip);
}

bool network_validate_hostname(const char *host) {
    if (!host || !host[0]) return false;
    size_t len = strlen(host);
    if (len == 0 || len > 253) return false;
    if (host[0] == '.' || host[len - 1] == '.') return false;

    const char *p = host;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t llen = dot ? (size_t)(dot - p) : strlen(p);
        if (llen == 0 || llen > 63) return false;
        if (p[0] == '-' || p[llen - 1] == '-') return false;
        for (size_t i = 0; i < llen; ++i) {
            unsigned char ch = (unsigned char)p[i];
            if (!isalnum(ch) && ch != '-') return false;
        }
        if (!dot) break;
        p = dot + 1;
    }
    return true;
}

const char *network_adapter_type_label(network_adapter_type type) {
    switch (type) {
    case NETWORK_ADAPTER_ETHERNET: return "Ethernet";
    case NETWORK_ADAPTER_WIFI:     return "Wi-Fi";
    case NETWORK_ADAPTER_VIRTUAL:  return "Virtual";
    case NETWORK_ADAPTER_LOOPBACK: return "Loopback";
    default:                       return "Other";
    }
}

void network_format_link_speed(uint64_t bps, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (bps == 0 || bps == UINT64_MAX) {
        snprintf(out, cap, "—");
    } else if (bps >= 1000000000ULL) {
        double gbps = (double)bps / 1e9;
        if (gbps >= 10.0 || (bps % 1000000000ULL) == 0)
            snprintf(out, cap, "%.0f Gbps", gbps);
        else
            snprintf(out, cap, "%.1f Gbps", gbps);
    } else if (bps >= 1000000ULL) {
        snprintf(out, cap, "%.0f Mbps", (double)bps / 1e6);
    } else if (bps >= 1000ULL) {
        snprintf(out, cap, "%.0f Kbps", (double)bps / 1e3);
    } else {
        snprintf(out, cap, "%llu bps", (unsigned long long)bps);
    }
}

/* ---------------- Hosts File Parser, Serializer & Presets ---------------- */

static const char *const k_telemetry_domains[] = {
    "vortex.data.microsoft.com",
    "vortex-win.data.microsoft.com",
    "telecommand.telemetry.microsoft.com",
    "oca.telemetry.microsoft.com",
    "sqm.telemetry.microsoft.com",
    "watson.telemetry.microsoft.com",
    "telemetry.microsoft.com",
    "telemetry.urs.microsoft.com",
    "settings-sandbox.data.microsoft.com",
    "diagnostics.support.microsoft.com",
    "corp.sts.microsoft.com",
    "feedback.windows.com",
};

static const char *const k_ad_domains[] = {
    "doubleclick.net",
    "ad.doubleclick.net",
    "googleads.g.doubleclick.net",
    "pagead2.googlesyndication.com",
    "adservice.google.com",
    "ads.pubmatic.com",
    "ads.yahoo.com",
    "advertising.com",
    "analytics.s3.amazonaws.com",
    "adserver.adtechus.com",
    "pixel.advertising.com",
    "taboola.com",
    "outbrain.com",
};

static const network_hosts_preset k_hosts_presets[] = {
    {
        .id = "telemetry",
        .name = "Block Windows Telemetry Hosts",
        .description = "Redirects common Microsoft diagnostic & telemetry endpoints to 0.0.0.0.",
        .domains = k_telemetry_domains,
        .domain_count = sizeof(k_telemetry_domains) / sizeof(k_telemetry_domains[0]),
    },
    {
        .id = "ads",
        .name = "Block Common Ad Domains",
        .description = "Blocks well-known ad-serving and tracking domains via 0.0.0.0.",
        .domains = k_ad_domains,
        .domain_count = sizeof(k_ad_domains) / sizeof(k_ad_domains[0]),
    },
};

const network_hosts_preset *network_hosts_presets(size_t *count_out) {
    if (count_out) *count_out = sizeof(k_hosts_presets) / sizeof(k_hosts_presets[0]);
    return k_hosts_presets;
}

static void trim_ws_copy(const char *start, size_t len, char *out, size_t cap) {
    if (!out || cap == 0) return;
    while (len > 0 && (*start == ' ' || *start == '\t')) {
        ++start;
        --len;
    }
    while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == '\t')) {
        --len;
    }
    if (len >= cap) len = cap - 1;
    memcpy(out, start, len);
    out[len] = '\0';
}

static void extract_preset_tag(const char *comment, char *tag_out, size_t cap) {
    if (!tag_out || cap == 0) return;
    tag_out[0] = '\0';
    if (!comment || !comment[0]) return;
    const char *p = comment;
    while (*p) {
        if (winkit_str_starts_with_ci(p, "WinKit-Preset")) {
            const char *q = p + 13;
            while (*q == ':' || *q == ' ' || *q == '\t' || *q == '-') ++q;
            size_t n = 0;
            while (q[n] && (isalnum((unsigned char)q[n]) || q[n] == '_' || q[n] == '-')) {
                ++n;
            }
            if (n > 0) {
                if (n >= cap) n = cap - 1;
                memcpy(tag_out, q, n);
                tag_out[n] = '\0';
            } else {
                snprintf(tag_out, cap, "preset");
            }
            return;
        }
        ++p;
    }
}

static bool parse_hosts_single_line(const char *line_start, size_t line_len, network_hosts_doc *out) {
    network_hosts_line raw;
    memset(&raw, 0, sizeof raw);
    raw.kind = NETWORK_HOSTS_LINE_RAW;
    size_t copy_len = line_len < sizeof(raw.raw_line) - 1 ? line_len : sizeof(raw.raw_line) - 1;
    memcpy(raw.raw_line, line_start, copy_len);
    raw.raw_line[copy_len] = '\0';

    const char *p = raw.raw_line;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '\0') {
        return hosts_doc_push(out, &raw);
    }

    bool commented = false;
    if (*p == '#') {
        commented = true;
        ++p;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '\0') {
            return hosts_doc_push(out, &raw);
        }
    }

    /* Split code section vs trailing inline comment */
    const char *hash = strchr(p, '#');
    const char *code_end = hash ? hash : (p + strlen(p));

    /* Tokenize code section */
    char tokens[16][256];
    size_t tok_count = 0;
    const char *q = p;
    while (q < code_end) {
        while (q < code_end && (*q == ' ' || *q == '\t')) ++q;
        if (q >= code_end) break;
        const char *ts = q;
        while (q < code_end && *q != ' ' && *q != '\t') ++q;
        size_t tlen = (size_t)(q - ts);
        if (tok_count >= 16 || tlen >= sizeof(tokens[0])) {
            return hosts_doc_push(out, &raw);
        }
        memcpy(tokens[tok_count], ts, tlen);
        tokens[tok_count][tlen] = '\0';
        ++tok_count;
    }

    if (tok_count < 2 || !network_validate_ip(tokens[0])) {
        return hosts_doc_push(out, &raw);
    }

    /* Validate all hostname tokens */
    for (size_t i = 1; i < tok_count; ++i) {
        if (!network_validate_hostname(tokens[i])) {
            return hosts_doc_push(out, &raw);
        }
    }

    /* Guard against English prose comments starting with an IP like "# 127.0.0.1 is loopback" */
    if (commented && tok_count > 2) {
        for (size_t i = 1; i < tok_count; ++i) {
            if (!strchr(tokens[i], '.')) {
                return hosts_doc_push(out, &raw);
            }
        }
    }

    char comment_buf[256] = { 0 };
    if (hash) {
        trim_ws_copy(hash + 1, strlen(hash + 1), comment_buf, sizeof comment_buf);
    }
    char preset_buf[48] = { 0 };
    extract_preset_tag(comment_buf, preset_buf, sizeof preset_buf);

    for (size_t i = 1; i < tok_count; ++i) {
        network_hosts_line entry;
        memset(&entry, 0, sizeof entry);
        entry.kind = NETWORK_HOSTS_LINE_ENTRY;
        entry.enabled = !commented;
        /* Preserve exact raw_line if single hostname; split lines become dirty so they serialize cleanly */
        entry.dirty = (tok_count > 2);
        snprintf(entry.ip, sizeof entry.ip, "%s", tokens[0]);
        snprintf(entry.hostname, sizeof entry.hostname, "%s", tokens[i]);
        snprintf(entry.comment, sizeof entry.comment, "%s", comment_buf);
        snprintf(entry.preset_tag, sizeof entry.preset_tag, "%s", preset_buf);
        if (!entry.dirty) {
            snprintf(entry.raw_line, sizeof entry.raw_line, "%s", raw.raw_line);
        }
        if (!hosts_doc_push(out, &entry)) return false;
    }
    return true;
}

bool network_hosts_parse(const char *text, network_hosts_doc *out) {
    if (!out) return false;
    network_hosts_doc_free(out);
    network_hosts_doc_init(out);
    if (!text) return true;

    /* Strip UTF-8 BOM if present */
    if ((unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        text += 3;
    }

    if (strchr(text, '\n') != NULL) {
        out->use_crlf = (strstr(text, "\r\n") != NULL);
    } else {
        out->use_crlf = true;
    }

    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0 && p[len - 1] == '\r') --len;
        if (!parse_hosts_single_line(p, len, out)) return false;
        if (!nl) break;
        p = nl + 1;
    }
    return true;
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} str_builder;

static bool sb_append_n(str_builder *sb, const char *s, size_t n) {
    if (sb->len + n + 1 > sb->cap) {
        size_t next = sb->cap ? sb->cap * 2 : 1024;
        while (next < sb->len + n + 1) next *= 2;
        char *buf = realloc(sb->data, next);
        if (!buf) return false;
        sb->data = buf;
        sb->cap = next;
    }
    if (n > 0) memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return true;
}

static bool sb_append(str_builder *sb, const char *s) {
    return sb_append_n(sb, s, strlen(s));
}

char *network_hosts_serialize(const network_hosts_doc *doc) {
    if (!doc) return NULL;
    str_builder sb = { 0 };
    if (!sb_append_n(&sb, "", 0)) return NULL;

    const char *eol = doc->use_crlf ? "\r\n" : "\n";
    for (size_t i = 0; i < doc->count; ++i) {
        const network_hosts_line *ln = &doc->lines[i];
        if (ln->kind == NETWORK_HOSTS_LINE_RAW || !ln->dirty) {
            if (!sb_append(&sb, ln->raw_line)) {
                free(sb.data);
                return NULL;
            }
        } else {
            char formatted[768];
            if (ln->comment[0]) {
                snprintf(formatted, sizeof formatted, "%s%s\t%s # %s",
                         ln->enabled ? "" : "# ",
                         ln->ip, ln->hostname, ln->comment);
            } else {
                snprintf(formatted, sizeof formatted, "%s%s\t%s",
                         ln->enabled ? "" : "# ",
                         ln->ip, ln->hostname);
            }
            if (!sb_append(&sb, formatted)) {
                free(sb.data);
                return NULL;
            }
        }
        if (!sb_append(&sb, eol)) {
            free(sb.data);
            return NULL;
        }
    }
    return sb.data;
}

bool network_hosts_add_entry(network_hosts_doc *doc, const char *ip, const char *hostname,
                             const char *comment, bool enabled) {
    if (!doc || !network_validate_ip(ip) || !network_validate_hostname(hostname)) return false;
    network_hosts_line ln;
    memset(&ln, 0, sizeof ln);
    ln.kind = NETWORK_HOSTS_LINE_ENTRY;
    ln.enabled = enabled;
    ln.dirty = true;
    snprintf(ln.ip, sizeof ln.ip, "%s", ip);
    snprintf(ln.hostname, sizeof ln.hostname, "%s", hostname);
    if (comment && comment[0]) {
        /* Strip newlines/carriage returns from comment for safety */
        size_t dst = 0;
        for (size_t i = 0; comment[i] && dst + 1 < sizeof ln.comment; ++i) {
            if (comment[i] == '\r' || comment[i] == '\n') continue;
            ln.comment[dst++] = comment[i];
        }
        ln.comment[dst] = '\0';
        extract_preset_tag(ln.comment, ln.preset_tag, sizeof ln.preset_tag);
    }
    return hosts_doc_push(doc, &ln);
}

bool network_hosts_toggle_entry(network_hosts_doc *doc, size_t line_index, bool enabled) {
    if (!doc || line_index >= doc->count) return false;
    network_hosts_line *ln = &doc->lines[line_index];
    if (ln->kind != NETWORK_HOSTS_LINE_ENTRY) return false;
    if (ln->enabled != enabled) {
        ln->enabled = enabled;
        ln->dirty = true;
    }
    return true;
}

bool network_hosts_delete_line(network_hosts_doc *doc, size_t line_index) {
    if (!doc || line_index >= doc->count) return false;
    if (line_index + 1 < doc->count) {
        memmove(&doc->lines[line_index], &doc->lines[line_index + 1],
                (doc->count - line_index - 1) * sizeof(network_hosts_line));
    }
    doc->count--;
    return true;
}

size_t network_hosts_count_entries(const network_hosts_doc *doc, size_t *enabled_out) {
    if (enabled_out) *enabled_out = 0;
    if (!doc) return 0;
    size_t total = 0;
    size_t enabled = 0;
    for (size_t i = 0; i < doc->count; ++i) {
        if (doc->lines[i].kind == NETWORK_HOSTS_LINE_ENTRY) {
            ++total;
            if (doc->lines[i].enabled) ++enabled;
        }
    }
    if (enabled_out) *enabled_out = enabled;
    return total;
}

static const network_hosts_preset *find_hosts_preset(const char *preset_id) {
    if (!preset_id || !preset_id[0]) return NULL;
    size_t n = sizeof(k_hosts_presets) / sizeof(k_hosts_presets[0]);
    for (size_t i = 0; i < n; ++i) {
        if (winkit_str_eq_ci(k_hosts_presets[i].id, preset_id)) return &k_hosts_presets[i];
    }
    return NULL;
}

bool network_hosts_has_preset(const network_hosts_doc *doc, const char *preset_id) {
    if (!doc || !preset_id || !preset_id[0]) return false;
    for (size_t i = 0; i < doc->count; ++i) {
        if (doc->lines[i].kind == NETWORK_HOSTS_LINE_ENTRY &&
            winkit_str_eq_ci(doc->lines[i].preset_tag, preset_id)) {
            return true;
        }
    }
    return false;
}

size_t network_hosts_apply_preset(network_hosts_doc *doc, const char *preset_id) {
    const network_hosts_preset *preset = find_hosts_preset(preset_id);
    if (!doc || !preset) return 0;

    char comment[96];
    snprintf(comment, sizeof comment, "WinKit-Preset: %s", preset->id);

    size_t added = 0;
    for (size_t d = 0; d < preset->domain_count; ++d) {
        const char *dom = preset->domains[d];
        bool exists = false;
        for (size_t i = 0; i < doc->count; ++i) {
            if (doc->lines[i].kind == NETWORK_HOSTS_LINE_ENTRY &&
                winkit_str_eq_ci(doc->lines[i].hostname, dom)) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            if (network_hosts_add_entry(doc, "0.0.0.0", dom, comment, true)) {
                ++added;
            }
        }
    }
    return added;
}

size_t network_hosts_remove_preset(network_hosts_doc *doc, const char *preset_id) {
    if (!doc) return 0;
    size_t removed = 0;
    size_t dst = 0;
    for (size_t i = 0; i < doc->count; ++i) {
        const network_hosts_line *ln = &doc->lines[i];
        bool match = false;
        if (ln->kind == NETWORK_HOSTS_LINE_ENTRY && ln->preset_tag[0]) {
            if (!preset_id || !preset_id[0] || winkit_str_eq_ci(ln->preset_tag, preset_id)) {
                match = true;
            }
        }
        if (match) {
            ++removed;
        } else {
            if (dst != i) doc->lines[dst] = doc->lines[i];
            ++dst;
        }
    }
    doc->count = dst;
    return removed;
}

/* ---------------- Active Connection Helpers ---------------- */

const char *network_proto_label(network_conn_proto proto) {
    switch (proto) {
    case NETWORK_PROTO_TCP:  return "TCP";
    case NETWORK_PROTO_TCP6: return "TCP6";
    case NETWORK_PROTO_UDP:  return "UDP";
    case NETWORK_PROTO_UDP6: return "UDP6";
    default:                 return "TCP";
    }
}

const char *network_tcp_state_label(network_tcp_state state) {
    switch (state) {
    case NETWORK_TCP_STATE_CLOSED:      return "CLOSED";
    case NETWORK_TCP_STATE_LISTEN:      return "LISTEN";
    case NETWORK_TCP_STATE_SYN_SENT:    return "SYN_SENT";
    case NETWORK_TCP_STATE_SYN_RCVD:    return "SYN_RCVD";
    case NETWORK_TCP_STATE_ESTABLISHED: return "ESTABLISHED";
    case NETWORK_TCP_STATE_FIN_WAIT1:   return "FIN_WAIT1";
    case NETWORK_TCP_STATE_FIN_WAIT2:   return "FIN_WAIT2";
    case NETWORK_TCP_STATE_CLOSE_WAIT:  return "CLOSE_WAIT";
    case NETWORK_TCP_STATE_CLOSING:     return "CLOSING";
    case NETWORK_TCP_STATE_LAST_ACK:    return "LAST_ACK";
    case NETWORK_TCP_STATE_TIME_WAIT:   return "TIME_WAIT";
    case NETWORK_TCP_STATE_DELETE_TCB:  return "DELETE_TCB";
    default:                            return "—";
    }
}

bool network_is_protected_process(uint32_t pid, const char *process_name) {
    if (pid == 0 || pid == 4) return true;
    if (!process_name || !process_name[0]) return false;
    static const char *const k_protected[] = {
        "System",
        "System Idle Process",
        "Registry",
        "smss.exe",
        "csrss.exe",
        "wininit.exe",
        "winlogon.exe",
        "services.exe",
        "lsass.exe",
        "LsaIso.exe",
        "svchost.exe",
        "dwm.exe",
        "fontdrvhost.exe",
        "Memory Compression",
    };
    for (size_t i = 0; i < sizeof(k_protected) / sizeof(k_protected[0]); ++i) {
        if (winkit_str_eq_ci(process_name, k_protected[i])) return true;
    }
    return false;
}

void network_format_endpoint(const char *addr, uint16_t port, bool is_v6, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!addr || !addr[0] || strcmp(addr, "*") == 0) {
        if (port == 0)
            snprintf(out, cap, "*:*");
        else
            snprintf(out, cap, "*:%u", (unsigned)port);
        return;
    }
    if (is_v6) {
        snprintf(out, cap, "[%s]:%u", addr, (unsigned)port);
    } else {
        snprintf(out, cap, "%s:%u", addr, (unsigned)port);
    }
}

/* ---------------- Wi-Fi Profile XML Parser ---------------- */

static void decode_xml_entities(const char *src, size_t src_len, char *out, size_t cap) {
    if (!out || cap == 0) return;
    size_t dst = 0;
    for (size_t i = 0; i < src_len && dst + 1 < cap; ++i) {
        if (src[i] == '&') {
            if (i + 5 <= src_len && strncmp(src + i, "&amp;", 5) == 0) {
                out[dst++] = '&'; i += 4; continue;
            }
            if (i + 4 <= src_len && strncmp(src + i, "&lt;", 4) == 0) {
                out[dst++] = '<'; i += 3; continue;
            }
            if (i + 4 <= src_len && strncmp(src + i, "&gt;", 4) == 0) {
                out[dst++] = '>'; i += 3; continue;
            }
            if (i + 6 <= src_len && strncmp(src + i, "&quot;", 6) == 0) {
                out[dst++] = '"'; i += 5; continue;
            }
            if (i + 6 <= src_len && strncmp(src + i, "&apos;", 6) == 0) {
                out[dst++] = '\''; i += 5; continue;
            }
            if (i + 3 < src_len && src[i + 1] == '#') {
                const char *semi = memchr(src + i, ';', src_len - i);
                if (semi && (size_t)(semi - (src + i)) <= 10) {
                    unsigned long code = 0;
                    if (src[i + 2] == 'x' || src[i + 2] == 'X') {
                        code = strtoul(src + i + 3, NULL, 16);
                    } else {
                        code = strtoul(src + i + 2, NULL, 10);
                    }
                    if (code > 0 && code < 128) {
                        out[dst++] = (char)code;
                        i = (size_t)(semi - src);
                        continue;
                    }
                }
            }
        }
        out[dst++] = src[i];
    }
    out[dst] = '\0';
}

static bool find_xml_tag_span(const char *xml, size_t xml_len, const char *tag,
                              const char **inner_start_out, size_t *inner_len_out) {
    if (!xml || !tag || !tag[0]) return false;
    size_t tag_len = strlen(tag);
    const char *end = xml + xml_len;
    const char *p = xml;

    while (p < end) {
        const char *lt = memchr(p, '<', (size_t)(end - p));
        if (!lt) return false;
        const char *gt = memchr(lt, '>', (size_t)(end - lt));
        if (!gt) return false;

        /* Opening tag matching <tag> or <tag ...> or <ns:tag ...> */
        const char *name_s = lt + 1;
        if (name_s < gt && *name_s != '/' && *name_s != '?' && *name_s != '!') {
            const char *name_e = name_s;
            while (name_e < gt && *name_e != ' ' && *name_e != '\t' &&
                   *name_e != '\r' && *name_e != '\n' && *name_e != '/') {
                ++name_e;
            }
            const char *colon = memchr(name_s, ':', (size_t)(name_e - name_s));
            const char *local_s = colon ? colon + 1 : name_s;
            size_t local_len = (size_t)(name_e - local_s);
            bool self_closing = (gt > lt && *(gt - 1) == '/');

            if (local_len == tag_len && _strnicmp(local_s, tag, tag_len) == 0 && !self_closing) {
                const char *content_s = gt + 1;
                /* Search for matching closing </tag> or </ns:tag> */
                const char *q = content_s;
                int depth = 1;
                while (q < end && depth > 0) {
                    const char *nlt = memchr(q, '<', (size_t)(end - q));
                    if (!nlt) return false;
                    const char *ngt = memchr(nlt, '>', (size_t)(end - nlt));
                    if (!ngt) return false;

                    bool is_close = (nlt + 1 < ngt && nlt[1] == '/');
                    const char *ns = is_close ? nlt + 2 : nlt + 1;
                    const char *ne = ns;
                    while (ne < ngt && *ne != ' ' && *ne != '\t' &&
                           *ne != '\r' && *ne != '\n' && *ne != '/') {
                        ++ne;
                    }
                    const char *nc = memchr(ns, ':', (size_t)(ne - ns));
                    const char *ls = nc ? nc + 1 : ns;
                    size_t ll = (size_t)(ne - ls);
                    bool sc = (!is_close && ngt > nlt && *(ngt - 1) == '/');

                    if (ll == tag_len && _strnicmp(ls, tag, tag_len) == 0) {
                        if (is_close) {
                            --depth;
                            if (depth == 0) {
                                if (inner_start_out) *inner_start_out = content_s;
                                if (inner_len_out) *inner_len_out = (size_t)(nlt - content_s);
                                return true;
                            }
                        } else if (!sc) {
                            ++depth;
                        }
                    }
                    q = ngt + 1;
                }
                return false;
            }
        }
        p = gt + 1;
    }
    return false;
}

static bool extract_xml_tag_text(const char *xml, size_t xml_len, const char *tag,
                                 char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    const char *inner = NULL;
    size_t inner_len = 0;
    if (!find_xml_tag_span(xml, xml_len, tag, &inner, &inner_len)) return false;

    /* Trim leading/trailing whitespace */
    while (inner_len > 0 && (*inner == ' ' || *inner == '\t' || *inner == '\r' || *inner == '\n')) {
        ++inner;
        --inner_len;
    }
    while (inner_len > 0 && (inner[inner_len - 1] == ' ' || inner[inner_len - 1] == '\t' ||
                             inner[inner_len - 1] == '\r' || inner[inner_len - 1] == '\n')) {
        --inner_len;
    }
    decode_xml_entities(inner, inner_len, out, cap);
    return true;
}

static int hex_val(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
    if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
    return -1;
}

static bool decode_hex_string(const char *hex, char *out, size_t cap) {
    if (!hex || !out || cap == 0) return false;
    size_t hlen = strlen(hex);
    if (hlen == 0 || (hlen % 2) != 0) return false;
    size_t dst = 0;
    for (size_t i = 0; i < hlen && dst + 1 < cap; i += 2) {
        int hi = hex_val(hex[i]);
        int lo = hex_val(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[dst++] = (char)((hi << 4) | lo);
    }
    out[dst] = '\0';
    return dst > 0;
}

bool network_parse_wifi_profile_xml(const char *xml, network_wifi_profile *out) {
    if (!xml || !xml[0] || !out) return false;
    size_t xml_len = strlen(xml);

    const char *root = xml;
    size_t root_len = xml_len;
    if (!find_xml_tag_span(xml, xml_len, "WLANProfile", &root, &root_len)) {
        return false;
    }

    char profile_name[128] = { 0 };
    if (extract_xml_tag_text(root, root_len, "name", profile_name, sizeof profile_name)) {
        if (!out->profile_name[0]) {
            snprintf(out->profile_name, sizeof out->profile_name, "%s", profile_name);
        }
    }

    const char *ssid_span = NULL;
    size_t ssid_len = 0;
    if (find_xml_tag_span(root, root_len, "SSID", &ssid_span, &ssid_len)) {
        char ssid_name[128] = { 0 };
        if (extract_xml_tag_text(ssid_span, ssid_len, "name", ssid_name, sizeof ssid_name) && ssid_name[0]) {
            snprintf(out->ssid, sizeof out->ssid, "%s", ssid_name);
        } else {
            char ssid_hex[256] = { 0 };
            if (extract_xml_tag_text(ssid_span, ssid_len, "hex", ssid_hex, sizeof ssid_hex)) {
                decode_hex_string(ssid_hex, out->ssid, sizeof out->ssid);
            }
        }
    }
    if (!out->ssid[0] && out->profile_name[0]) {
        snprintf(out->ssid, sizeof out->ssid, "%s", out->profile_name);
    }

    extract_xml_tag_text(root, root_len, "connectionMode",
                         out->connection_mode, sizeof out->connection_mode);
    if (!out->connection_mode[0]) {
        snprintf(out->connection_mode, sizeof out->connection_mode, "manual");
    }

    const char *auth_span = NULL;
    size_t auth_len = 0;
    if (find_xml_tag_span(root, root_len, "authEncryption", &auth_span, &auth_len)) {
        extract_xml_tag_text(auth_span, auth_len, "authentication", out->auth, sizeof out->auth);
        extract_xml_tag_text(auth_span, auth_len, "encryption", out->cipher, sizeof out->cipher);
    }

    const char *key_span = NULL;
    size_t key_len = 0;
    if (find_xml_tag_span(root, root_len, "sharedKey", &key_span, &key_len)) {
        char prot_buf[32] = { 0 };
        char mat_buf[128] = { 0 };
        extract_xml_tag_text(key_span, key_len, "protected", prot_buf, sizeof prot_buf);
        bool has_mat = extract_xml_tag_text(key_span, key_len, "keyMaterial", mat_buf, sizeof mat_buf) && mat_buf[0];

        out->has_password = has_mat || !winkit_str_eq_ci(out->auth, "open");
        if (winkit_str_eq_ci(prot_buf, "true")) {
            out->key_protected = true;
            out->password_revealed = false;
            out->key_material[0] = '\0';
        } else {
            out->key_protected = false;
            if (has_mat) {
                snprintf(out->key_material, sizeof out->key_material, "%s", mat_buf);
                out->password_revealed = true;
            }
        }
    } else {
        out->has_password = false;
        out->key_protected = false;
        out->password_revealed = false;
        out->key_material[0] = '\0';
    }

    return true;
}

const char *network_wifi_auth_label(const char *raw_auth) {
    if (!raw_auth || !raw_auth[0]) return "Unknown";
    if (winkit_str_eq_ci(raw_auth, "open")) return "Open";
    if (winkit_str_eq_ci(raw_auth, "shared")) return "WEP Shared";
    if (winkit_str_eq_ci(raw_auth, "WPAPSK")) return "WPA-Personal";
    if (winkit_str_eq_ci(raw_auth, "WPA2PSK")) return "WPA2-Personal";
    if (winkit_str_eq_ci(raw_auth, "WPA3SAE")) return "WPA3-Personal";
    if (winkit_str_eq_ci(raw_auth, "WPA3")) return "WPA3-Enterprise";
    if (winkit_str_eq_ci(raw_auth, "WPA2")) return "WPA2-Enterprise";
    if (winkit_str_eq_ci(raw_auth, "WPA")) return "WPA-Enterprise";
    if (winkit_str_eq_ci(raw_auth, "OWE")) return "Enhanced Open";
    return raw_auth;
}

/* ---------------- App Firewall Helpers ---------------- */

const char *network_fw_direction_label(network_fw_direction dir) {
    return (dir == NETWORK_FW_DIR_OUT) ? "Outbound" : "Inbound";
}

const char *network_fw_action_label(network_fw_action action) {
    return (action == NETWORK_FW_ACTION_BLOCK) ? "Block" : "Allow";
}

const char *network_fw_protocol_label(int protocol) {
    switch (protocol) {
    case 6:   return "TCP";
    case 17:  return "UDP";
    case 1:   return "ICMPv4";
    case 58:  return "ICMPv6";
    case 256: return "Any";
    default:  return "Any";
    }
}

void network_fw_format_profiles(uint32_t mask, char *out, size_t cap) {
    if (!out || cap == 0) return;
    bool d = (mask & NETWORK_FW_PROFILE_DOMAIN) != 0;
    bool pr = (mask & NETWORK_FW_PROFILE_PRIVATE) != 0;
    bool pu = (mask & NETWORK_FW_PROFILE_PUBLIC) != 0;
    if ((d && pr && pu) || mask == 0x7fffffffu) {
        snprintf(out, cap, "All");
        return;
    }
    out[0] = '\0';
    size_t pos = 0;
    if (d)  pos += (size_t)snprintf(out + pos, cap - pos, "%sDomain", pos ? ", " : "");
    if (pr) pos += (size_t)snprintf(out + pos, cap - pos, "%sPrivate", pos ? ", " : "");
    if (pu) pos += (size_t)snprintf(out + pos, cap - pos, "%sPublic", pos ? ", " : "");
    if (pos == 0) snprintf(out, cap, "None");
}

bool network_fw_is_winkit_rule_name(const char *name) {
    return name && winkit_str_starts_with_ci(name, "[WinKit]");
}

void network_fw_make_rule_name(const char *app_name_or_path, network_fw_action action,
                               network_fw_direction dir, char *out, size_t cap) {
    if (!out || cap == 0) return;
    const char *base = (app_name_or_path && app_name_or_path[0]) ? app_name_or_path : "Application";
    const char *bslash = strrchr(base, '\\');
    const char *fslash = strrchr(base, '/');
    const char *sep = (bslash && fslash) ? (bslash > fslash ? bslash : fslash) : (bslash ? bslash : fslash);
    if (sep && sep[1]) base = sep + 1;

    snprintf(out, cap, "[WinKit] %s %s (%s)",
             network_fw_action_label(action),
             base,
             network_fw_direction_label(dir));
}

/* ---------------- Port Validation, Matching & Well-Known Services ---------------- */

static bool parse_port_u16_span(const char *s, size_t len, uint16_t *out) {
    if (!s || len == 0 || len > 5) return false;
    unsigned long v = 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char ch = (unsigned char)s[i];
        if (!isdigit(ch)) return false;
        v = v * 10ul + (unsigned long)(ch - '0');
        if (v > 65535ul) return false;
    }
    if (v == 0ul) return false;
    if (out) *out = (uint16_t)v;
    return true;
}

static bool parse_port_token_range(const char *tok, size_t len, uint16_t *lo_out, uint16_t *hi_out) {
    while (len > 0 && (*tok == ' ' || *tok == '\t')) { ++tok; --len; }
    while (len > 0 && (tok[len - 1] == ' ' || tok[len - 1] == '\t')) { --len; }
    if (len == 0) return false;

    const char *dash = memchr(tok, '-', len);
    if (!dash) {
        uint16_t p = 0;
        if (!parse_port_u16_span(tok, len, &p)) return false;
        if (lo_out) *lo_out = p;
        if (hi_out) *hi_out = p;
        return true;
    }

    size_t left_len = (size_t)(dash - tok);
    const char *right = dash + 1;
    size_t right_len = len - left_len - 1;
    while (left_len > 0 && (tok[left_len - 1] == ' ' || tok[left_len - 1] == '\t')) --left_len;
    while (right_len > 0 && (*right == ' ' || *right == '\t')) { ++right; --right_len; }

    uint16_t lo = 0, hi = 0;
    if (!parse_port_u16_span(tok, left_len, &lo)) return false;
    if (!parse_port_u16_span(right, right_len, &hi)) return false;
    if (lo > hi) return false;
    if (lo_out) *lo_out = lo;
    if (hi_out) *hi_out = hi;
    return true;
}

bool network_validate_port_spec(const char *spec, char *normalized_out, size_t norm_cap) {
    if (normalized_out && norm_cap > 0) normalized_out[0] = '\0';
    if (!spec || !spec[0]) return false;

    char buf[128] = { 0 };
    size_t bpos = 0;
    size_t token_count = 0;

    const char *p = spec;
    for (;;) {
        const char *comma = strchr(p, ',');
        size_t tlen = comma ? (size_t)(comma - p) : strlen(p);
        uint16_t lo = 0, hi = 0;
        if (!parse_port_token_range(p, tlen, &lo, &hi)) return false;

        ++token_count;
        if (token_count > 32) return false;

        char part[24];
        if (lo == hi)
            snprintf(part, sizeof part, "%u", (unsigned)lo);
        else
            snprintf(part, sizeof part, "%u-%u", (unsigned)lo, (unsigned)hi);

        size_t plen = strlen(part);
        size_t need = (bpos > 0 ? 1 : 0) + plen;
        if (bpos + need >= sizeof(buf)) return false;
        if (bpos > 0) buf[bpos++] = ',';
        memcpy(buf + bpos, part, plen);
        bpos += plen;
        buf[bpos] = '\0';

        if (!comma) break;
        p = comma + 1;
    }

    if (token_count == 0) return false;
    if (normalized_out && norm_cap > 0) {
        if (bpos >= norm_cap) return false;
        memcpy(normalized_out, buf, bpos + 1);
    }
    return true;
}

bool network_port_spec_contains(const char *spec, uint16_t port) {
    if (!spec || !spec[0] || port == 0) return false;
    const char *p = spec;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t tlen = comma ? (size_t)(comma - p) : strlen(p);
        uint16_t lo = 0, hi = 0;
        if (parse_port_token_range(p, tlen, &lo, &hi)) {
            if (port >= lo && port <= hi) return true;
        }
        if (!comma) break;
        p = comma + 1;
    }
    return false;
}

uint16_t network_port_spec_first_port(const char *spec) {
    if (!spec || !spec[0]) return 0;
    const char *p = spec;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t tlen = comma ? (size_t)(comma - p) : strlen(p);
        uint16_t lo = 0, hi = 0;
        if (parse_port_token_range(p, tlen, &lo, &hi)) {
            return lo;
        }
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

bool network_fw_is_port_rule(const network_fw_rule *rule) {
    if (!rule || !rule->local_ports[0]) return false;
    if (strcmp(rule->local_ports, "*") == 0) return false;
    return network_port_spec_first_port(rule->local_ports) != 0;
}

bool network_conn_is_listening_port(const network_connection *conn) {
    if (!conn || conn->local_port == 0) return false;
    if (conn->proto == NETWORK_PROTO_UDP || conn->proto == NETWORK_PROTO_UDP6) {
        return true;
    }
    return conn->state == NETWORK_TCP_STATE_LISTEN;
}

network_port_scope network_port_classify_addr(const char *local_addr) {
    if (!local_addr || !local_addr[0]) return NETWORK_PORT_SCOPE_ALL;
    if (strcmp(local_addr, "0.0.0.0") == 0 ||
        strcmp(local_addr, "::") == 0 ||
        strcmp(local_addr, "*") == 0) {
        return NETWORK_PORT_SCOPE_ALL;
    }
    if (strncmp(local_addr, "127.", 4) == 0 ||
        strcmp(local_addr, "::1") == 0 ||
        winkit_str_eq_ci(local_addr, "0:0:0:0:0:0:0:1")) {
        return NETWORK_PORT_SCOPE_LOOPBACK;
    }
    return NETWORK_PORT_SCOPE_SPECIFIC;
}

const char *network_port_scope_label(network_port_scope scope) {
    switch (scope) {
    case NETWORK_PORT_SCOPE_ALL:      return "All Interfaces";
    case NETWORK_PORT_SCOPE_LOOPBACK: return "Localhost";
    case NETWORK_PORT_SCOPE_SPECIFIC: return "Interface IP";
    default:                          return "Unknown";
    }
}

const char *network_port_service_name(uint16_t port, bool is_udp) {
    switch (port) {
    case 20:    return "FTP Data";
    case 21:    return "FTP";
    case 22:    return "SSH";
    case 23:    return "Telnet";
    case 25:    return "SMTP";
    case 53:    return "DNS";
    case 67:
    case 68:    return "DHCP";
    case 69:    return "TFTP";
    case 80:    return "HTTP";
    case 88:    return "Kerberos";
    case 110:   return "POP3";
    case 123:   return "NTP";
    case 135:   return "RPC";
    case 137:
    case 138:
    case 139:   return "NetBIOS";
    case 143:   return "IMAP";
    case 161:
    case 162:   return "SNMP";
    case 389:   return "LDAP";
    case 443:   return is_udp ? "QUIC / HTTP3" : "HTTPS";
    case 445:   return "SMB";
    case 465:   return "SMTPS";
    case 500:   return "IKE / IPsec";
    case 587:   return "SMTP Sub";
    case 636:   return "LDAPS";
    case 993:   return "IMAPS";
    case 995:   return "POP3S";
    case 1433:  return "SQL Server";
    case 1521:  return "Oracle DB";
    case 1900:  return "SSDP / UPnP";
    case 2049:  return "NFS";
    case 2179:  return "Hyper-V";
    case 2375:
    case 2376:  return "Docker";
    case 3000:  return "Dev Server";
    case 3306:  return "MySQL";
    case 3389:  return "RDP";
    case 3702:  return "WS-Discovery";
    case 4500:  return "IPsec NAT-T";
    case 5000:  return "Dev / UPnP";
    case 5040:  return "Windows CDP";
    case 5173:  return "Vite Dev";
    case 5353:  return "mDNS";
    case 5355:  return "LLMNR";
    case 5432:  return "PostgreSQL";
    case 5672:  return "RabbitMQ";
    case 5900:  return "VNC";
    case 5985:
    case 5986:  return "WinRM";
    case 6379:  return "Redis";
    case 6443:  return "Kubernetes";
    case 7680:  return "Delivery Opt";
    case 8000:  return "HTTP Alt";
    case 8080:  return "HTTP Proxy";
    case 8443:  return "HTTPS Alt";
    case 8888:  return "HTTP Alt";
    case 9000:  return "Dev / App";
    case 9090:  return "Prometheus";
    case 9200:  return "Elasticsearch";
    case 11434: return "Ollama";
    case 25565: return "Minecraft";
    case 27015: return "Steam / Src";
    case 27017: return "MongoDB";
    case 51820: return "WireGuard";
    default:    return "";
    }
}

static const char *model_path_basename(const char *path) {
    if (!path || !path[0]) return "";
    const char *bs = strrchr(path, '\\');
    const char *fs = strrchr(path, '/');
    const char *sep = (bs && fs) ? (bs > fs ? bs : fs) : (bs ? bs : fs);
    return (sep && sep[1]) ? sep + 1 : path;
}

static bool fw_rule_app_matches_process(const char *rule_app_path,
                                        const char *process_name,
                                        const char *image_path) {
    if (!rule_app_path || !rule_app_path[0]) return true;
    if ((!process_name || !process_name[0]) && (!image_path || !image_path[0])) {
        return false;
    }
    if (image_path && image_path[0] && winkit_str_eq_ci(rule_app_path, image_path)) {
        return true;
    }
    const char *rule_base = model_path_basename(rule_app_path);
    const char *proc_base = (process_name && process_name[0])
                          ? process_name
                          : model_path_basename(image_path);
    if (!rule_base[0] || !proc_base[0]) return false;

    /* Windows built-in rules frequently use %SystemRoot%\... or bare "System",
     * and non-admin scans may lack full image_path for elevated processes. */
    bool rule_is_env_or_bare = (rule_app_path[0] == '%' ||
                                (strchr(rule_app_path, '\\') == NULL && strchr(rule_app_path, '/') == NULL));
    if (rule_is_env_or_bare || !image_path || !image_path[0]) {
        return winkit_str_eq_ci(rule_base, proc_base);
    }
    return false;
}

bool network_fw_rule_matches_port(const network_fw_rule *rule,
                                  uint16_t port,
                                  network_conn_proto conn_proto,
                                  const char *process_name,
                                  const char *image_path) {
    if (!rule || port == 0) return false;
    int target_proto = (conn_proto == NETWORK_PROTO_UDP || conn_proto == NETWORK_PROTO_UDP6) ? 17 : 6;
    if (rule->protocol != target_proto && rule->protocol != 256) return false;
    if (!network_port_spec_contains(rule->local_ports, port)) return false;
    return fw_rule_app_matches_process(rule->app_path, process_name, image_path);
}

network_port_fw_state network_port_eval_fw_state(const network_fw_rule_list *fw_rules,
                                                 uint16_t port,
                                                 network_conn_proto conn_proto,
                                                 const char *process_name,
                                                 const char *image_path,
                                                 size_t *matching_rules_out) {
    if (matching_rules_out) *matching_rules_out = 0;
    if (!fw_rules || port == 0) return NETWORK_PORT_FW_NONE;

    bool has_allow = false;
    bool has_block = false;
    size_t matches = 0;

    for (size_t i = 0; i < fw_rules->count; ++i) {
        const network_fw_rule *r = &fw_rules->items[i];
        if (r->direction != NETWORK_FW_DIR_IN) continue;
        if (!network_fw_rule_matches_port(r, port, conn_proto, process_name, image_path)) continue;
        ++matches;
        if (!r->enabled) continue;
        if (r->action == NETWORK_FW_ACTION_BLOCK) {
            has_block = true;
        } else {
            has_allow = true;
        }
    }

    if (matching_rules_out) *matching_rules_out = matches;
    if (has_block) return NETWORK_PORT_FW_BLOCKED;
    if (has_allow) return NETWORK_PORT_FW_ALLOWED;
    return NETWORK_PORT_FW_NONE;
}

void network_fw_make_port_rule_name(const char *ports, int protocol,
                                    network_fw_action action, network_fw_direction dir,
                                    char *out, size_t cap) {
    if (!out || cap == 0) return;
    const char *verb = (action == NETWORK_FW_ACTION_BLOCK) ? "Block" : "Allow";
    const char *pstr = (ports && ports[0]) ? ports : "Port";
    snprintf(out, cap, "[WinKit] %s Port %s (%s %s)",
             verb,
             pstr,
             network_fw_protocol_label(protocol),
             network_fw_direction_label(dir));
}

/* ---------------- JSON Snapshot Export ---------------- */

char *network_export_snapshot_json(const network_adapter_list *adapters,
                                   const network_dns_bench_result *bench,
                                   const network_hosts_doc *hosts,
                                   const network_conn_list *conns,
                                   const network_wifi_list *wifi,
                                   const network_fw_status *fw_status,
                                   const network_fw_rule_list *fw_rules) {
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_int(doc, root, "version", 1);

    /* Adapters */
    yyjson_mut_val *arr_adapters = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "adapters", arr_adapters);
    if (adapters) {
        for (size_t i = 0; i < adapters->count; ++i) {
            const network_adapter *a = &adapters->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "friendly_name", a->friendly_name);
            yyjson_mut_obj_add_str(doc, o, "description", a->description);
            yyjson_mut_obj_add_str(doc, o, "type", network_adapter_type_label(a->type));
            yyjson_mut_obj_add_bool(doc, o, "is_up", a->is_up);
            yyjson_mut_obj_add_bool(doc, o, "dhcp_enabled", a->dhcp_enabled);
            yyjson_mut_obj_add_str(doc, o, "mac_address", a->mac_address);
            yyjson_mut_obj_add_str(doc, o, "ipv4", a->ipv4);
            yyjson_mut_obj_add_str(doc, o, "ipv6", a->ipv6);
            yyjson_mut_obj_add_str(doc, o, "gateway", a->gateway);
            yyjson_mut_obj_add_str(doc, o, "dns_primary", a->dns_primary);
            yyjson_mut_obj_add_str(doc, o, "dns_secondary", a->dns_secondary);
            yyjson_mut_obj_add_str(doc, o, "dns_all", a->dns_all);
            yyjson_mut_arr_append(arr_adapters, o);
        }
    }

    /* DNS Benchmark */
    yyjson_mut_val *arr_bench = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "dns_benchmark", arr_bench);
    if (bench && bench->has_results) {
        for (size_t i = 0; i < bench->count; ++i) {
            const network_dns_bench_entry *b = &bench->entries[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "preset_id", b->preset_id);
            yyjson_mut_obj_add_str(doc, o, "ip", b->ip);
            yyjson_mut_obj_add_bool(doc, o, "reachable", b->reachable);
            yyjson_mut_obj_add_real(doc, o, "latency_ms", b->latency_ms);
            yyjson_mut_obj_add_bool(doc, o, "is_fastest", b->is_fastest);
            yyjson_mut_arr_append(arr_bench, o);
        }
    }

    /* Hosts entries */
    yyjson_mut_val *arr_hosts = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "hosts_entries", arr_hosts);
    if (hosts) {
        for (size_t i = 0; i < hosts->count; ++i) {
            const network_hosts_line *ln = &hosts->lines[i];
            if (ln->kind != NETWORK_HOSTS_LINE_ENTRY) continue;
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_bool(doc, o, "enabled", ln->enabled);
            yyjson_mut_obj_add_str(doc, o, "ip", ln->ip);
            yyjson_mut_obj_add_str(doc, o, "hostname", ln->hostname);
            yyjson_mut_obj_add_str(doc, o, "comment", ln->comment);
            yyjson_mut_obj_add_str(doc, o, "preset_tag", ln->preset_tag);
            yyjson_mut_arr_append(arr_hosts, o);
        }
    }

    /* Active connections */
    yyjson_mut_val *arr_conns = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "connections", arr_conns);
    if (conns) {
        for (size_t i = 0; i < conns->count; ++i) {
            const network_connection *c = &conns->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "protocol", network_proto_label(c->proto));
            yyjson_mut_obj_add_str(doc, o, "local", c->local_endpoint);
            yyjson_mut_obj_add_str(doc, o, "remote", c->remote_endpoint);
            yyjson_mut_obj_add_str(doc, o, "state", network_tcp_state_label(c->state));
            yyjson_mut_obj_add_uint(doc, o, "pid", c->pid);
            yyjson_mut_obj_add_str(doc, o, "process_name", c->process_name);
            yyjson_mut_obj_add_str(doc, o, "image_path", c->image_path);
            yyjson_mut_arr_append(arr_conns, o);
        }
    }

    /* Saved Wi-Fi profiles (never export plaintext passwords in snapshots) */
    yyjson_mut_val *arr_wifi = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, root, "wifi_profiles", arr_wifi);
    if (wifi) {
        for (size_t i = 0; i < wifi->count; ++i) {
            const network_wifi_profile *w = &wifi->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "interface", w->interface_desc);
            yyjson_mut_obj_add_str(doc, o, "profile_name", w->profile_name);
            yyjson_mut_obj_add_str(doc, o, "ssid", w->ssid);
            yyjson_mut_obj_add_str(doc, o, "authentication", w->auth);
            yyjson_mut_obj_add_str(doc, o, "cipher", w->cipher);
            yyjson_mut_obj_add_str(doc, o, "connection_mode", w->connection_mode);
            yyjson_mut_obj_add_bool(doc, o, "has_password", w->has_password);
            yyjson_mut_arr_append(arr_wifi, o);
        }
    }

    /* Firewall */
    yyjson_mut_val *fw_obj = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_val(doc, root, "firewall", fw_obj);
    if (fw_status) {
        yyjson_mut_obj_add_bool(doc, fw_obj, "com_available", fw_status->com_available);
        yyjson_mut_obj_add_bool(doc, fw_obj, "domain_enabled", fw_status->domain_enabled);
        yyjson_mut_obj_add_bool(doc, fw_obj, "private_enabled", fw_status->private_enabled);
        yyjson_mut_obj_add_bool(doc, fw_obj, "public_enabled", fw_status->public_enabled);
    }
    yyjson_mut_val *arr_fw = yyjson_mut_arr(doc);
    yyjson_mut_obj_add_val(doc, fw_obj, "rules", arr_fw);
    if (fw_rules) {
        for (size_t i = 0; i < fw_rules->count; ++i) {
            const network_fw_rule *r = &fw_rules->items[i];
            yyjson_mut_val *o = yyjson_mut_obj(doc);
            yyjson_mut_obj_add_str(doc, o, "name", r->name);
            yyjson_mut_obj_add_str(doc, o, "app_path", r->app_path);
            yyjson_mut_obj_add_str(doc, o, "protocol", network_fw_protocol_label(r->protocol));
            yyjson_mut_obj_add_str(doc, o, "local_ports", r->local_ports);
            yyjson_mut_obj_add_str(doc, o, "direction", network_fw_direction_label(r->direction));
            yyjson_mut_obj_add_str(doc, o, "action", network_fw_action_label(r->action));
            yyjson_mut_obj_add_bool(doc, o, "enabled", r->enabled);
            yyjson_mut_obj_add_str(doc, o, "grouping", r->grouping);
            yyjson_mut_obj_add_bool(doc, o, "is_winkit_rule", r->is_winkit_rule);
            yyjson_mut_arr_append(arr_fw, o);
        }
    }

    char *out = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, NULL);
    yyjson_mut_doc_free(doc);
    return out;
}
