#ifndef WINKIT_NETWORK_MODEL_H
#define WINKIT_NETWORK_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------------- Network Adapters & DNS ---------------- */

typedef enum {
    NETWORK_ADAPTER_OTHER = 0,
    NETWORK_ADAPTER_ETHERNET,
    NETWORK_ADAPTER_WIFI,
    NETWORK_ADAPTER_VIRTUAL,
    NETWORK_ADAPTER_LOOPBACK,
} network_adapter_type;

typedef struct {
    char id[128];
    char friendly_name[192];
    char description[256];
    network_adapter_type type;
    bool is_up;
    bool dhcp_enabled;
    uint32_t if_index;
    uint64_t link_speed_bps;
    char mac_address[32];
    char ipv4[64];
    char ipv6[128];
    char gateway[64];
    char dns_primary[64];
    char dns_secondary[64];
    char dns_all[256];
} network_adapter;

typedef struct {
    network_adapter *items;
    size_t count;
    size_t capacity;
} network_adapter_list;

typedef struct {
    const char *id;
    const char *name;
    const char *tagline;
    const char *primary_v4;
    const char *secondary_v4;
    const char *primary_v6;
    const char *secondary_v6;
    bool is_dhcp;
} network_dns_preset;

enum {
    NETWORK_MAX_DNS_PRESETS = 16,
};

typedef struct {
    char preset_id[48];
    char ip[64];
    bool tested;
    bool reachable;
    double latency_ms;
    bool is_fastest;
} network_dns_bench_entry;

typedef struct {
    network_dns_bench_entry entries[NETWORK_MAX_DNS_PRESETS];
    size_t count;
    int fastest_index;
    bool has_results;
} network_dns_bench_result;

/* ---------------- Hosts File ---------------- */

typedef enum {
    NETWORK_HOSTS_LINE_RAW = 0,   /* Blank line or pure comment preserved verbatim */
    NETWORK_HOSTS_LINE_ENTRY = 1, /* Active or #-commented IP->hostname mapping */
} network_hosts_line_kind;

typedef struct {
    network_hosts_line_kind kind;
    bool enabled;
    bool dirty;
    char ip[64];
    char hostname[256];
    char comment[256];
    char raw_line[512];
    char preset_tag[48];
} network_hosts_line;

typedef struct {
    network_hosts_line *lines;
    size_t count;
    size_t capacity;
    bool use_crlf;
} network_hosts_doc;

typedef struct {
    const char *id;
    const char *name;
    const char *description;
    const char *const *domains;
    size_t domain_count;
} network_hosts_preset;

/* ---------------- Active Connections ---------------- */

typedef enum {
    NETWORK_PROTO_TCP = 0,
    NETWORK_PROTO_TCP6,
    NETWORK_PROTO_UDP,
    NETWORK_PROTO_UDP6,
} network_conn_proto;

typedef enum {
    NETWORK_TCP_STATE_NONE = 0,
    NETWORK_TCP_STATE_CLOSED = 1,
    NETWORK_TCP_STATE_LISTEN = 2,
    NETWORK_TCP_STATE_SYN_SENT = 3,
    NETWORK_TCP_STATE_SYN_RCVD = 4,
    NETWORK_TCP_STATE_ESTABLISHED = 5,
    NETWORK_TCP_STATE_FIN_WAIT1 = 6,
    NETWORK_TCP_STATE_FIN_WAIT2 = 7,
    NETWORK_TCP_STATE_CLOSE_WAIT = 8,
    NETWORK_TCP_STATE_CLOSING = 9,
    NETWORK_TCP_STATE_LAST_ACK = 10,
    NETWORK_TCP_STATE_TIME_WAIT = 11,
    NETWORK_TCP_STATE_DELETE_TCB = 12,
} network_tcp_state;

typedef struct {
    char id[192];
    network_conn_proto proto;
    network_tcp_state state;
    char local_addr[64];
    uint16_t local_port;
    char local_endpoint[80];
    char remote_addr[64];
    uint16_t remote_port;
    char remote_endpoint[80];
    uint32_t pid;
    char process_name[128];
    char image_path[512];
    bool is_protected;
} network_connection;

typedef struct {
    network_connection *items;
    size_t count;
    size_t capacity;
} network_conn_list;

/* ---------------- Saved Wi-Fi Profiles ---------------- */

typedef struct {
    char id[256];
    char interface_guid[64];
    char interface_desc[192];
    char profile_name[128];
    char ssid[128];
    char auth[64];
    char cipher[64];
    char connection_mode[32];
    char key_material[128];
    bool key_protected;
    bool password_revealed;
    bool has_password;
    char raw_xml[4096];
} network_wifi_profile;

typedef struct {
    network_wifi_profile *items;
    size_t count;
    size_t capacity;
} network_wifi_list;

/* ---------------- App Firewall ---------------- */

typedef enum {
    NETWORK_FW_DIR_IN = 1,
    NETWORK_FW_DIR_OUT = 2,
} network_fw_direction;

typedef enum {
    NETWORK_FW_ACTION_BLOCK = 0,
    NETWORK_FW_ACTION_ALLOW = 1,
} network_fw_action;

typedef enum {
    NETWORK_PORT_PROTO_TCP = 0,
    NETWORK_PORT_PROTO_UDP = 1,
    NETWORK_PORT_PROTO_BOTH = 2,
} network_port_proto_mode;

typedef enum {
    NETWORK_PORT_SCOPE_ALL = 0,      /* 0.0.0.0 or :: (all interfaces) */
    NETWORK_PORT_SCOPE_LOOPBACK = 1, /* 127.0.0.0/8 or ::1 (localhost only) */
    NETWORK_PORT_SCOPE_SPECIFIC = 2, /* Specific interface / LAN IP */
} network_port_scope;

typedef enum {
    NETWORK_PORT_FW_NONE = 0,    /* No explicit enabled inbound port rule */
    NETWORK_PORT_FW_ALLOWED = 1, /* Enabled inbound Allow port rule matches */
    NETWORK_PORT_FW_BLOCKED = 2, /* Enabled inbound Block port rule matches (takes precedence) */
} network_port_fw_state;

enum {
    NETWORK_FW_PROFILE_DOMAIN  = 0x1,
    NETWORK_FW_PROFILE_PRIVATE = 0x2,
    NETWORK_FW_PROFILE_PUBLIC  = 0x4,
    NETWORK_FW_PROFILE_ALL     = 0x7,
};

typedef struct {
    bool com_available;
    bool domain_enabled;
    bool private_enabled;
    bool public_enabled;
    uint32_t current_profiles;
} network_fw_status;

typedef struct {
    char id[320];
    char name[256];
    char raw_name[256];
    char description[256];
    char app_path[512];
    char grouping[192];
    char local_ports[128];
    char remote_ports[128];
    int protocol;
    network_fw_direction direction;
    network_fw_action action;
    uint32_t profiles_mask;
    bool enabled;
    bool is_winkit_rule;
} network_fw_rule;

typedef struct {
    network_fw_rule *items;
    size_t count;
    size_t capacity;
} network_fw_rule_list;

/* ---------------- Dynamic List Operations ---------------- */

void network_adapter_list_init(network_adapter_list *list);
void network_adapter_list_free(network_adapter_list *list);
bool network_adapter_list_push(network_adapter_list *list, const network_adapter *item);
bool network_adapter_list_copy(network_adapter_list *dst, const network_adapter_list *src);

void network_hosts_doc_init(network_hosts_doc *doc);
void network_hosts_doc_free(network_hosts_doc *doc);
bool network_hosts_doc_copy(network_hosts_doc *dst, const network_hosts_doc *src);

void network_conn_list_init(network_conn_list *list);
void network_conn_list_free(network_conn_list *list);
bool network_conn_list_push(network_conn_list *list, const network_connection *item);
bool network_conn_list_copy(network_conn_list *dst, const network_conn_list *src);

void network_wifi_list_init(network_wifi_list *list);
void network_wifi_list_free(network_wifi_list *list);
bool network_wifi_list_push(network_wifi_list *list, const network_wifi_profile *item);
bool network_wifi_list_copy(network_wifi_list *dst, const network_wifi_list *src);

void network_fw_rule_list_init(network_fw_rule_list *list);
void network_fw_rule_list_free(network_fw_rule_list *list);
bool network_fw_rule_list_push(network_fw_rule_list *list, const network_fw_rule *item);
bool network_fw_rule_list_copy(network_fw_rule_list *dst, const network_fw_rule_list *src);

/* ---------------- DNS Catalog, Packets & Validators ---------------- */

const network_dns_preset *network_dns_presets(size_t *count_out);
const network_dns_preset *network_dns_find_preset(const char *id);
const network_dns_preset *network_dns_match_preset(const char *primary, const char *secondary, bool dhcp_enabled);

size_t network_build_dns_query(uint16_t tx_id, const char *domain, uint8_t *out, size_t cap);
bool network_validate_dns_response(const uint8_t *pkt, size_t len, uint16_t expected_tx_id);

bool network_validate_ipv4(const char *ip);
bool network_validate_ipv6(const char *ip);
bool network_validate_ip(const char *ip);
bool network_validate_hostname(const char *host);

const char *network_adapter_type_label(network_adapter_type type);
void network_format_link_speed(uint64_t bps, char *out, size_t cap);

/* ---------------- Hosts File Parser, Serializer & Presets ---------------- */

bool network_hosts_parse(const char *text, network_hosts_doc *out);
char *network_hosts_serialize(const network_hosts_doc *doc);
bool network_hosts_add_entry(network_hosts_doc *doc, const char *ip, const char *hostname,
                             const char *comment, bool enabled);
bool network_hosts_toggle_entry(network_hosts_doc *doc, size_t line_index, bool enabled);
bool network_hosts_delete_line(network_hosts_doc *doc, size_t line_index);
size_t network_hosts_count_entries(const network_hosts_doc *doc, size_t *enabled_out);

const network_hosts_preset *network_hosts_presets(size_t *count_out);
bool network_hosts_has_preset(const network_hosts_doc *doc, const char *preset_id);
size_t network_hosts_apply_preset(network_hosts_doc *doc, const char *preset_id);
size_t network_hosts_remove_preset(network_hosts_doc *doc, const char *preset_id);

/* ---------------- Active Connection Helpers ---------------- */

const char *network_proto_label(network_conn_proto proto);
const char *network_tcp_state_label(network_tcp_state state);
bool network_is_protected_process(uint32_t pid, const char *process_name);
void network_format_endpoint(const char *addr, uint16_t port, bool is_v6, char *out, size_t cap);

/* ---------------- Wi-Fi Profile XML Parser ---------------- */

bool network_parse_wifi_profile_xml(const char *xml, network_wifi_profile *out);
const char *network_wifi_auth_label(const char *raw_auth);

/* ---------------- App Firewall & Port Helpers ---------------- */

const char *network_fw_direction_label(network_fw_direction dir);
const char *network_fw_action_label(network_fw_action action);
const char *network_fw_protocol_label(int protocol);
void network_fw_format_profiles(uint32_t mask, char *out, size_t cap);
bool network_fw_is_winkit_rule_name(const char *name);
void network_fw_make_rule_name(const char *app_name_or_path, network_fw_action action,
                               network_fw_direction dir, char *out, size_t cap);

bool network_validate_port_spec(const char *spec, char *normalized_out, size_t norm_cap);
bool network_port_spec_contains(const char *spec, uint16_t port);
uint16_t network_port_spec_first_port(const char *spec);
bool network_fw_is_port_rule(const network_fw_rule *rule);
bool network_conn_is_listening_port(const network_connection *conn);
network_port_scope network_port_classify_addr(const char *local_addr);
const char *network_port_scope_label(network_port_scope scope);
const char *network_port_service_name(uint16_t port, bool is_udp);
network_port_fw_state network_port_eval_fw_state(const network_fw_rule_list *fw_rules,
                                                 uint16_t port,
                                                 network_conn_proto conn_proto,
                                                 const char *process_name,
                                                 const char *image_path,
                                                 size_t *matching_rules_out);
bool network_fw_rule_matches_port(const network_fw_rule *rule,
                                  uint16_t port,
                                  network_conn_proto conn_proto,
                                  const char *process_name,
                                  const char *image_path);
void network_fw_make_port_rule_name(const char *ports, int protocol,
                                    network_fw_action action, network_fw_direction dir,
                                    char *out, size_t cap);

/* ---------------- JSON Snapshot Export ---------------- */

char *network_export_snapshot_json(const network_adapter_list *adapters,
                                   const network_dns_bench_result *bench,
                                   const network_hosts_doc *hosts,
                                   const network_conn_list *conns,
                                   const network_wifi_list *wifi,
                                   const network_fw_status *fw_status,
                                   const network_fw_rule_list *fw_rules);

#endif
