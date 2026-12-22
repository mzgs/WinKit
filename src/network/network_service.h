#ifndef WINKIT_NETWORK_SERVICE_H
#define WINKIT_NETWORK_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "network_model.h"

typedef struct network_service network_service;

typedef enum {
    NETWORK_EVENT_OK = 0,
    NETWORK_EVENT_WARN,
    NETWORK_EVENT_ERROR,
} network_event_level;

typedef struct {
    network_event_level level;
    char message[256];
} network_event;

typedef enum {
    NETWORK_FW_DIR_MODE_OUT = 0,
    NETWORK_FW_DIR_MODE_IN = 1,
    NETWORK_FW_DIR_MODE_BOTH = 2,
} network_fw_dir_mode;

typedef struct {
    bool is_admin;

    bool adapters_busy;
    bool adapters_loaded;
    uint64_t adapters_gen;
    char adapters_error[256];

    bool bench_busy;
    uint64_t bench_gen;
    char bench_error[256];

    bool hosts_busy;
    bool hosts_loaded;
    bool hosts_backup_exists;
    uint64_t hosts_gen;
    char hosts_error[256];
    char hosts_path[512];
    char hosts_backup_path[512];

    bool conns_busy;
    bool conns_loaded;
    uint64_t conns_gen;
    char conns_error[256];

    bool wifi_busy;
    bool wifi_loaded;
    bool wifi_available;
    size_t wifi_interface_count;
    uint64_t wifi_gen;
    char wifi_info[256];
    char wifi_error[256];

    bool fw_busy;
    bool fw_loaded;
    uint64_t fw_gen;
    char fw_error[256];

    bool action_busy;
    size_t queued_actions;
    char active_action_label[160];
} network_service_status;

network_service *network_service_create(const char *settings_dir);
void network_service_destroy(network_service *svc);

void network_service_get_status(network_service *svc, network_service_status *out);
bool network_service_is_busy(network_service *svc);

/* Async scan & benchmark triggers */
void network_service_request_scan_adapters(network_service *svc);
void network_service_request_benchmark_dns(network_service *svc);
void network_service_request_scan_hosts(network_service *svc);
void network_service_request_scan_conns(network_service *svc);
void network_service_request_scan_wifi(network_service *svc);
void network_service_request_scan_firewall(network_service *svc);
void network_service_request_scan_all(network_service *svc);

/* Thread-safe snapshot copy helpers */
bool network_service_copy_adapters(network_service *svc, network_adapter_list *out);
bool network_service_copy_bench(network_service *svc, network_dns_bench_result *out);
bool network_service_copy_hosts(network_service *svc, network_hosts_doc *out);
bool network_service_copy_conns(network_service *svc, network_conn_list *out);
bool network_service_copy_wifi(network_service *svc, network_wifi_list *out);
bool network_service_copy_firewall(network_service *svc, network_fw_status *status_out,
                                   network_fw_rule_list *rules_out);

/* Event queue for UI toasts */
bool network_service_pop_event(network_service *svc, network_event *out);

/* Queued async mutations */
bool network_service_apply_dns(network_service *svc, const char *adapter_friendly_name,
                               bool use_dhcp, const char *primary_ip, const char *secondary_ip,
                               const char *preset_label);
bool network_service_flush_dns(network_service *svc);
bool network_service_save_hosts(network_service *svc, const char *serialized_content);
bool network_service_restore_hosts_backup(network_service *svc);
bool network_service_kill_process(network_service *svc, uint32_t pid, const char *process_name);
bool network_service_reveal_wifi_password(network_service *svc, const char *interface_guid,
                                          const char *profile_name);
void network_service_hide_wifi_password(network_service *svc, const char *interface_guid,
                                        const char *profile_name);
bool network_service_forget_wifi(network_service *svc, const char *interface_guid,
                                 const char *profile_name);
bool network_service_add_fw_rule(network_service *svc, const char *rule_name,
                                 const char *app_path, network_fw_action action,
                                 network_fw_dir_mode dir_mode);
bool network_service_add_port_rule(network_service *svc, const char *rule_name,
                                   const char *ports, network_port_proto_mode proto_mode,
                                   network_fw_action action, network_fw_dir_mode dir_mode,
                                   uint32_t profiles_mask);
bool network_service_toggle_fw_rule(network_service *svc, const char *rule_name,
                                    network_fw_direction direction, const char *app_path,
                                    bool enabled);
bool network_service_toggle_port_rule(network_service *svc, const char *raw_rule_name,
                                      const char *display_name, network_fw_direction direction,
                                      int protocol, const char *local_ports,
                                      const char *app_path, bool enabled);
bool network_service_set_fw_rule_action(network_service *svc, const char *raw_rule_name,
                                        const char *display_name, network_fw_direction direction,
                                        int protocol, const char *local_ports,
                                        const char *app_path, network_fw_action action);
bool network_service_delete_fw_rule(network_service *svc, const char *rule_name);

/* Non-blocking OS/file utilities */
bool network_service_reveal_in_explorer(const char *file_path);
bool network_service_write_utf8_file(const char *path, const char *content);

#endif
