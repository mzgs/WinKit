#ifndef WINKIT_SYSINFO_MODEL_H
#define WINKIT_SYSINFO_MODEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    SYSINFO_HISTORY_CAP = 60,
    SYSINFO_MAX_GPU_TEMPS = 8,
    SYSINFO_MAX_DISK_TEMPS = 16,
};

typedef struct {
    char product_name[128];
    char display_version[32];
    char build_number[64];
    uint32_t build_major;
    char arch[32];
    char install_date[32];
    char computer_name[128];
    char user_name[128];
    char domain_or_workgroup[128];
    bool is_domain_joined;
    char locale[64];
    char timezone[128];
    bool is_admin;
    char firmware_type[32];
    int secure_boot_state;   /* -1 = Unknown/N/A, 0 = Disabled, 1 = Enabled */
    char tpm_version[32];
    int hvci_enabled;        /* -1 = Unknown, 0 = Off, 1 = Enabled */
    uint64_t uptime_seconds;
    bool has_oem_key;
    char oem_product_key[36];
} sysinfo_os;

typedef struct {
    char name[160];
    char vendor[64];
    char vendor_friendly[32];
    char identifier[160];
    char architecture[32];
    uint32_t physical_cores;
    uint32_t logical_processors;
    uint32_t p_cores;
    uint32_t e_cores;
    uint32_t base_mhz;
    uint32_t max_mhz;
    uint32_t current_mhz;
    uint64_t l1_data_bytes;
    uint64_t l1_inst_bytes;
    uint64_t l2_bytes;
    uint64_t l3_bytes;
    char features[192];
    bool virtualization_supported;
    bool has_temp;
    float temp_c;
    char temp_source[32];
} sysinfo_cpu;

typedef struct {
    char device_locator[64];
    uint64_t size_bytes;
    char memory_type[32];
    char form_factor[32];
    uint32_t speed_mts;
    uint32_t configured_speed_mts;
    char manufacturer[64];
    char part_number[64];
    bool populated;
} sysinfo_ram_slot;

typedef struct {
    uint64_t installed_bytes;
    uint64_t total_usable_bytes;
    uint64_t used_bytes;
    uint32_t load_percent;
    uint32_t total_slots;
    uint32_t used_slots;
    char primary_type[32];
    uint32_t primary_speed_mts;
    sysinfo_ram_slot *slots;
    size_t slot_count;
    size_t slot_cap;
} sysinfo_memory;

typedef struct {
    char system_manufacturer[128];
    char system_product[128];
    char chassis_type[48];
    char board_manufacturer[128];
    char board_product[128];
    char board_version[64];
    char bios_vendor[128];
    char bios_version[128];
    char bios_date[32];
    char smbios_version[32];
} sysinfo_board;

typedef struct {
    char name[160];
    char vendor[48];
    uint32_t vendor_id;
    uint32_t device_id;
    uint32_t luid_low;
    int32_t luid_high;
    uint64_t dedicated_vram_bytes;
    char driver_version[64];
    char driver_date[32];
    bool is_software;
    bool is_discrete;
    bool has_temp;
    float temp_c;
    char temp_source[32];
} sysinfo_gpu;

typedef struct {
    char name[128];
    char device_name[64];
    uint32_t width;
    uint32_t height;
    uint32_t refresh_hz;
    uint32_t bpp;
    uint32_t scale_percent;
    bool is_primary;
} sysinfo_display;

typedef struct {
    int disk_index;
    char model[160];
    char vendor[64];
    char firmware[48];
    char bus_type[32];
    char media_type[32];
    char pnp_instance_id[192];
    uint64_t size_bytes;
    bool has_temp;
    float temp_c;
    char temp_source[32];
} sysinfo_disk;

typedef struct {
    char root_path[16];
    char label[64];
    char filesystem[32];
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint64_t used_bytes;
    float used_percent;
    int disk_index;
    bool is_system_drive;
} sysinfo_volume;

typedef struct {
    char friendly_name[128];
    char description[160];
    char adapter_type[32];
    char status[24];
    bool is_up;
    bool is_virtual;
    uint64_t link_speed_bps;
    char mac_address[32];
    char ipv4[64];
    char ipv6[96];
    char gateway[64];
    char dns_servers[160];
} sysinfo_net_adapter;

typedef struct {
    char power_plan[128];
    bool has_battery;
    bool on_ac_power;
    bool is_charging;
    int battery_percent;      /* 0..100, or -1 if unavailable */
    char status_text[64];
    bool has_battery_health;
    uint32_t design_capacity_mwh;
    uint32_t full_charge_capacity_mwh;
    uint32_t cycle_count;
    float health_percent;
    float wear_percent;
    char battery_chemistry[24];
    char battery_name[96];
} sysinfo_power;

typedef struct {
    bool valid;
    float cpu_load_percent;
    uint32_t cpu_current_mhz;
    float mem_load_percent;
    uint64_t mem_used_bytes;
    uint64_t mem_total_bytes;
    uint64_t uptime_seconds;
    int battery_percent;
    float cpu_history[SYSINFO_HISTORY_CAP];
    int history_count;

    bool has_cpu_temp;
    float cpu_temp_c;

    int gpu_temp_count;
    bool gpu_has_temp[SYSINFO_MAX_GPU_TEMPS];
    float gpu_temp_c[SYSINFO_MAX_GPU_TEMPS];

    int disk_temp_count;
    int disk_temp_index[SYSINFO_MAX_DISK_TEMPS];
    bool disk_has_temp[SYSINFO_MAX_DISK_TEMPS];
    float disk_temp_c[SYSINFO_MAX_DISK_TEMPS];
} sysinfo_telemetry;

typedef struct {
    sysinfo_os os;
    sysinfo_cpu cpu;
    sysinfo_memory memory;
    sysinfo_board board;
    sysinfo_power power;

    sysinfo_gpu *gpus;
    size_t gpu_count;
    size_t gpu_cap;

    sysinfo_display *displays;
    size_t display_count;
    size_t display_cap;

    sysinfo_disk *disks;
    size_t disk_count;
    size_t disk_cap;

    sysinfo_volume *volumes;
    size_t volume_count;
    size_t volume_cap;

    sysinfo_net_adapter *adapters;
    size_t adapter_count;
    size_t adapter_cap;

    char collected_at[32];
} sysinfo_snapshot;

/* Snapshot lifecycle & list helpers */
void sysinfo_snapshot_init(sysinfo_snapshot *snap);
void sysinfo_snapshot_free(sysinfo_snapshot *snap);
bool sysinfo_snapshot_copy(sysinfo_snapshot *dst, const sysinfo_snapshot *src);

bool sysinfo_memory_push_slot(sysinfo_memory *mem, const sysinfo_ram_slot *slot);
bool sysinfo_snapshot_push_gpu(sysinfo_snapshot *snap, const sysinfo_gpu *gpu);
bool sysinfo_snapshot_push_display(sysinfo_snapshot *snap, const sysinfo_display *disp);
bool sysinfo_snapshot_push_disk(sysinfo_snapshot *snap, const sysinfo_disk *disk);
bool sysinfo_snapshot_push_volume(sysinfo_snapshot *snap, const sysinfo_volume *vol);
bool sysinfo_snapshot_push_adapter(sysinfo_snapshot *snap, const sysinfo_net_adapter *adapter);

/* String & placeholder helpers */
bool sysinfo_str_contains_ci(const char *haystack, const char *needle);
bool sysinfo_is_placeholder_string(const char *s);
void sysinfo_trim_spaces(char *s);
void sysinfo_normalize_windows_product_name(char *product_name, size_t cap, uint32_t build_major);

/* Formatting & temperature resolution helpers */
const char *sysinfo_secure_boot_text(int state);
void sysinfo_mask_product_key(const char *key, char *out, size_t cap);
void sysinfo_format_battery_chemistry(const char *raw_chem, char *out, size_t cap);
void sysinfo_compute_battery_health(sysinfo_power *pwr);
void sysinfo_format_battery_capacity_mwh(uint32_t mwh, char *out, size_t cap);
void sysinfo_format_battery_health_text(const sysinfo_power *pwr, char *out, size_t cap);
void sysinfo_format_bytes(uint64_t bytes, char *out, size_t cap);
void sysinfo_format_bytes_decimal(uint64_t bytes, char *out, size_t cap);
void sysinfo_format_freq_mhz(uint32_t mhz, char *out, size_t cap);
void sysinfo_format_link_speed(uint64_t bps, char *out, size_t cap);
void sysinfo_format_uptime(uint64_t seconds, char *out, size_t cap);
bool sysinfo_is_valid_temp_c(float temp_c);
bool sysinfo_resolve_cpu_temp(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel, float *temp_out);
bool sysinfo_resolve_gpu_temp(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel, size_t idx, float *temp_out);
bool sysinfo_resolve_disk_temp(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel, int disk_index, float *temp_out);
bool sysinfo_decode_smart_temp_c(const uint8_t *vendor_specific, size_t len, float *temp_c_out);
float sysinfo_kelvin_tenths_to_c(uint32_t tenths_kelvin);
float sysinfo_kelvin_to_c(uint32_t kelvin);
float sysinfo_deci_c_to_c(uint32_t deci_c);
void sysinfo_format_temp_c(float temp_c, bool valid, char *out, size_t cap);
const char *sysinfo_pci_vendor_name(uint32_t vendor_id);
const char *sysinfo_smbios_memory_type_name(uint8_t type_code);
const char *sysinfo_smbios_form_factor_name(uint8_t form_code);
const char *sysinfo_smbios_chassis_type_name(uint8_t chassis_code);

/* SMBIOS RawSMBIOSData parser (bounds-checked, OS-independent) */
bool sysinfo_parse_smbios_raw(const uint8_t *raw_data, size_t raw_size,
                              sysinfo_board *board_out, sysinfo_memory *mem_out);

/* Live history ring helper */
void sysinfo_telemetry_push_sample(sysinfo_telemetry *t, float cpu_pct);

/* Report formatters (caller frees returned heap string) */
char *sysinfo_format_summary_text(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel);
char *sysinfo_format_specs_markdown(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel);
char *sysinfo_format_full_report_text(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel);
char *sysinfo_format_full_report_markdown(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel);
char *sysinfo_format_full_report_json(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel);
char *sysinfo_format_full_report_html(const sysinfo_snapshot *snap, const sysinfo_telemetry *tel);

#endif
