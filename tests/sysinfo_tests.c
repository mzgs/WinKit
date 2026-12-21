#include "sysinfo_model.h"
#include "sysinfo_page.h"
#include "sysinfo_pawnio.h"
#include "sysinfo_service.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static int failures = 0;

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static void test_formatting_and_strings(void) {
    char buf[128];

    sysinfo_format_bytes(0, buf, sizeof buf);
    CHECK(strcmp(buf, "0 B") == 0);
    sysinfo_format_bytes(512 * 1024, buf, sizeof buf);
    CHECK(strcmp(buf, "512 KB") == 0);
    sysinfo_format_bytes(32ULL * 1024 * 1024, buf, sizeof buf);
    CHECK(strcmp(buf, "32 MB") == 0);
    sysinfo_format_bytes(16ULL * 1024 * 1024 * 1024, buf, sizeof buf);
    CHECK(strcmp(buf, "16.0 GB") == 0);
    sysinfo_format_bytes(2ULL * 1024 * 1024 * 1024 * 1024, buf, sizeof buf);
    CHECK(strcmp(buf, "2.00 TB") == 0);

    sysinfo_format_bytes_decimal(1000000000000ULL, buf, sizeof buf);
    CHECK(strcmp(buf, "1.00 TB") == 0);
    sysinfo_format_bytes_decimal(512000000000ULL, buf, sizeof buf);
    CHECK(strcmp(buf, "512 GB") == 0);

    sysinfo_format_freq_mhz(0, buf, sizeof buf);
    CHECK(strcmp(buf, "—") == 0);
    sysinfo_format_freq_mhz(800, buf, sizeof buf);
    CHECK(strcmp(buf, "800 MHz") == 0);
    sysinfo_format_freq_mhz(3650, buf, sizeof buf);
    CHECK(strcmp(buf, "3.65 GHz") == 0);

    sysinfo_format_link_speed(1000000000ULL, buf, sizeof buf);
    CHECK(strcmp(buf, "1 Gbps") == 0);
    sysinfo_format_link_speed(2500000000ULL, buf, sizeof buf);
    CHECK(strcmp(buf, "2.5 Gbps") == 0);
    sysinfo_format_link_speed(866000000ULL, buf, sizeof buf);
    CHECK(strcmp(buf, "866 Mbps") == 0);

    sysinfo_format_uptime(90061, buf, sizeof buf);
    CHECK(strcmp(buf, "1d 01h 01m 01s") == 0);
    sysinfo_format_uptime(3665, buf, sizeof buf);
    CHECK(strcmp(buf, "1h 01m 05s") == 0);
    sysinfo_format_uptime(125, buf, sizeof buf);
    CHECK(strcmp(buf, "2m 05s") == 0);

    snprintf(buf, sizeof buf, "  Intel(R)   Core(TM)   i7-13700K  ");
    sysinfo_trim_spaces(buf);
    CHECK(strcmp(buf, "Intel(R) Core(TM) i7-13700K") == 0);

    CHECK(sysinfo_is_placeholder_string("To Be Filled By O.E.M."));
    CHECK(sysinfo_is_placeholder_string("  Default string "));
    CHECK(sysinfo_is_placeholder_string(""));
    CHECK(!sysinfo_is_placeholder_string("ASUSTeK COMPUTER INC."));

    snprintf(buf, sizeof buf, "Windows 10 Pro");
    sysinfo_normalize_windows_product_name(buf, sizeof buf, 22631);
    CHECK(strcmp(buf, "Windows 11 Pro") == 0);

    snprintf(buf, sizeof buf, "Windows 10 Pro");
    sysinfo_normalize_windows_product_name(buf, sizeof buf, 19045);
    CHECK(strcmp(buf, "Windows 10 Pro") == 0);

    CHECK(strcmp(sysinfo_pci_vendor_name(0x10DE), "NVIDIA") == 0);
    CHECK(strcmp(sysinfo_pci_vendor_name(0x1002), "AMD") == 0);
    CHECK(strcmp(sysinfo_pci_vendor_name(0x8086), "Intel") == 0);
    CHECK(strcmp(sysinfo_smbios_memory_type_name(0x22), "DDR5") == 0);
    CHECK(strcmp(sysinfo_smbios_memory_type_name(0x1A), "DDR4") == 0);
    CHECK(strcmp(sysinfo_smbios_chassis_type_name(0x0A), "Notebook") == 0);

    /* Temperature helpers */
    CHECK(sysinfo_is_valid_temp_c(45.0f));
    CHECK(sysinfo_is_valid_temp_c(99.5f));
    CHECK(!sysinfo_is_valid_temp_c(0.0f));
    CHECK(!sysinfo_is_valid_temp_c(-20.0f));
    CHECK(!sysinfo_is_valid_temp_c(200.0f));

    float acpi_c = sysinfo_kelvin_tenths_to_c(3252); /* 325.2 K -> 52.05 C */
    CHECK(acpi_c > 51.9f && acpi_c < 52.2f);
    float k_c = sysinfo_kelvin_to_c(318); /* 318 K -> 44.85 C */
    CHECK(k_c > 44.7f && k_c < 45.0f);
    float d3d_c = sysinfo_deci_c_to_c(635); /* 63.5 C */
    CHECK(d3d_c > 63.4f && d3d_c < 63.6f);

    sysinfo_format_temp_c(53.6f, true, buf, sizeof buf);
    CHECK(strcmp(buf, "54 °C") == 0);
    sysinfo_format_temp_c(0.0f, false, buf, sizeof buf);
    CHECK(strcmp(buf, "— °C") == 0);

    /* PawnIO register decoders: Intel MSR, AMD SMN, Apple T2 SMC */
    CHECK(sysinfo_decode_intel_tjmax(100ULL << 16) == 100u);
    CHECK(sysinfo_decode_intel_tjmax(105ULL << 16) == 105u);
    CHECK(sysinfo_decode_intel_tjmax(0ULL) == 100u);

    float decoded = 0.0f;
    /* Intel Package Thermal Status (0x1B1): TjMax=100, readout=42 -> 58 C (no valid bit required) */
    CHECK(sysinfo_decode_intel_msr_temp(42ULL << 16, 100u, false, &decoded));
    CHECK(decoded > 57.9f && decoded < 58.1f);
    /* Intel Core Thermal Status (0x19C): requires bit 31 set */
    CHECK(!sysinfo_decode_intel_msr_temp(42ULL << 16, 100u, true, &decoded));
    CHECK(sysinfo_decode_intel_msr_temp((1ULL << 31) | (35ULL << 16), 100u, true, &decoded));
    CHECK(decoded > 64.9f && decoded < 65.1f);

    /* AMD Ryzen SMN 0x00059800: (raw >> 21) * 0.125; range_sel bit 19 subtracts 49 C */
    uint32_t amd_raw = (480u << 21); /* 60.0 C */
    CHECK(sysinfo_decode_amd_smn_temp(amd_raw, 0.0f, &decoded));
    CHECK(decoded > 59.9f && decoded < 60.1f);
    uint32_t amd_range = (800u << 21) | (1u << 19); /* 100.0 - 49.0 = 51.0 C */
    CHECK(sysinfo_decode_amd_smn_temp(amd_range, 0.0f, &decoded));
    CHECK(decoded > 50.9f && decoded < 51.1f);
    /* Ryzen 1800X offset -20 C */
    CHECK(sysinfo_decode_amd_smn_temp(amd_raw, 20.0f, &decoded));
    CHECK(decoded > 39.9f && decoded < 40.1f);

    /* Apple T2 SMC decoders: sp78 (signed 8.8 BE) and flt (IEEE-754 LE) */
    uint8_t sp78[2] = { 54, 128 }; /* 54.5 C */
    CHECK(sysinfo_decode_apple_smc_temp("sp78", sp78, sizeof sp78, &decoded));
    CHECK(decoded > 54.4f && decoded < 54.6f);
    CHECK(sysinfo_decode_apple_smc_temp("87ps", sp78, sizeof sp78, &decoded));
    CHECK(decoded > 54.4f && decoded < 54.6f);

    float sample_f = 62.25f;
    uint8_t flt_le[4];
    memcpy(flt_le, &sample_f, 4);
    CHECK(sysinfo_decode_apple_smc_temp("flt ", flt_le, sizeof flt_le, &decoded));
    CHECK(decoded > 62.2f && decoded < 62.3f);
    CHECK(sysinfo_decode_apple_smc_temp(" tlf", flt_le, sizeof flt_le, &decoded));
    CHECK(decoded > 62.2f && decoded < 62.3f);

    /* ATA SMART attribute temperature decoder (0xC2 preferred over 0xBE) */
    uint8_t smart_buf[64];
    memset(smart_buf, 0, sizeof smart_buf);
    smart_buf[2 + 0] = 0xBEu; /* Airflow = 34 C */
    smart_buf[2 + 5] = 34u;
    CHECK(sysinfo_decode_smart_temp_c(smart_buf, sizeof smart_buf, &decoded));
    CHECK(decoded > 33.9f && decoded < 34.1f);
    smart_buf[2 + 12 + 0] = 0xC2u; /* Temp Celsius = 37 C (overrides 0xBE) */
    smart_buf[2 + 12 + 5] = 37u;
    CHECK(sysinfo_decode_smart_temp_c(smart_buf, sizeof smart_buf, &decoded));
    CHECK(decoded > 36.9f && decoded < 37.1f);
    uint8_t smart_empty[32] = { 0 };
    CHECK(!sysinfo_decode_smart_temp_c(smart_empty, sizeof smart_empty, &decoded));
    CHECK(!sysinfo_decode_smart_temp_c(NULL, 0, &decoded));
}

static size_t append_bytes(uint8_t *dst, size_t off, const void *src, size_t n) {
    memcpy(dst + off, src, n);
    return off + n;
}

static size_t append_str(uint8_t *dst, size_t off, const char *s) {
    size_t n = strlen(s) + 1;
    memcpy(dst + off, s, n);
    return off + n;
}

static void test_smbios_parser(void) {
    uint8_t raw[1024];
    memset(raw, 0, sizeof raw);

    /* RawSMBIOSData 8-byte header: SMBIOS 3.5 */
    raw[0] = 0;
    raw[1] = 3;
    raw[2] = 5;
    raw[3] = 0;
    size_t pos = 8;

    /* Type 0: BIOS Information (len 0x12) */
    uint8_t t0[0x12] = { 0 };
    t0[0] = 0; t0[1] = sizeof t0;
    t0[0x04] = 1; /* Vendor */
    t0[0x05] = 2; /* Version */
    t0[0x08] = 3; /* Release Date */
    pos = append_bytes(raw, pos, t0, sizeof t0);
    pos = append_str(raw, pos, "American Megatrends Inc.");
    pos = append_str(raw, pos, "2801");
    pos = append_str(raw, pos, "10/14/2025");
    raw[pos++] = 0;

    /* Type 1: System Info (len 0x1B) */
    uint8_t t1[0x1B] = { 0 };
    t1[0] = 1; t1[1] = sizeof t1;
    t1[0x04] = 1; /* Mfr */
    t1[0x05] = 2; /* Product */
    t1[0x19] = 3; /* SKU */
    pos = append_bytes(raw, pos, t1, sizeof t1);
    pos = append_str(raw, pos, "ASUS");
    pos = append_str(raw, pos, "ROG Strix G16");
    pos = append_str(raw, pos, "G614JV");
    raw[pos++] = 0;

    /* Type 2: Baseboard Info (len 0x08) */
    uint8_t t2[0x08] = { 0 };
    t2[0] = 2; t2[1] = sizeof t2;
    t2[0x04] = 1;
    t2[0x05] = 2;
    pos = append_bytes(raw, pos, t2, sizeof t2);
    pos = append_str(raw, pos, "ASUSTeK COMPUTER INC.");
    pos = append_str(raw, pos, "ROG STRIX Z790-E GAMING WIFI");
    raw[pos++] = 0;

    /* Type 3: Chassis Info (len 0x09) -> Desktop (0x03) */
    uint8_t t3[0x09] = { 0 };
    t3[0] = 3; t3[1] = sizeof t3;
    t3[0x05] = 0x03;
    pos = append_bytes(raw, pos, t3, sizeof t3);
    raw[pos++] = 0; raw[pos++] = 0;

    /* Type 16: Physical Memory Array (len 0x17) -> 128 GB max, 4 slots */
    uint8_t t16[0x17] = { 0 };
    t16[0] = 16; t16[1] = sizeof t16;
    t16[0x05] = 0x03; /* System Memory */
    uint32_t max_kb = 128U * 1024U * 1024U;
    memcpy(t16 + 0x07, &max_kb, 4);
    uint16_t num_slots = 4;
    memcpy(t16 + 0x0D, &num_slots, 2);
    pos = append_bytes(raw, pos, t16, sizeof t16);
    raw[pos++] = 0; raw[pos++] = 0;

    /* Type 17 #1: 16 GB DDR5 @ 6000 MT/s in DIMM_A2 */
    uint8_t t17a[0x28] = { 0 };
    t17a[0] = 17; t17a[1] = sizeof t17a;
    uint16_t sz16gb_mb = 16384;
    memcpy(t17a + 0x0C, &sz16gb_mb, 2);
    t17a[0x0E] = 0x09; /* DIMM */
    t17a[0x10] = 1;    /* Device Locator */
    t17a[0x12] = 0x22; /* DDR5 */
    uint16_t rated_spd = 4800;
    memcpy(t17a + 0x15, &rated_spd, 2);
    t17a[0x17] = 2;    /* Manufacturer */
    t17a[0x1A] = 3;    /* Part Number */
    uint16_t cfg_spd = 6000;
    memcpy(t17a + 0x20, &cfg_spd, 2);
    uint16_t mv = 1100;
    memcpy(t17a + 0x26, &mv, 2);
    pos = append_bytes(raw, pos, t17a, sizeof t17a);
    pos = append_str(raw, pos, "DIMM_A2");
    pos = append_str(raw, pos, "G.Skill");
    pos = append_str(raw, pos, "F5-6000J3038F16G");
    raw[pos++] = 0;

    /* Type 17 #2: Empty slot DIMM_B1 */
    uint8_t t17b[0x28] = { 0 };
    t17b[0] = 17; t17b[1] = sizeof t17b;
    t17b[0x0E] = 0x09;
    t17b[0x10] = 1;
    t17b[0x12] = 0x22;
    pos = append_bytes(raw, pos, t17b, sizeof t17b);
    pos = append_str(raw, pos, "DIMM_B1");
    raw[pos++] = 0;

    /* Type 17 #3: 64 GB ExtendedSize (0x7FFF) DDR5 in DIMM_B2 */
    uint8_t t17c[0x28] = { 0 };
    t17c[0] = 17; t17c[1] = sizeof t17c;
    uint16_t ext_marker = 0x7FFFu;
    memcpy(t17c + 0x0C, &ext_marker, 2);
    t17c[0x0E] = 0x09;
    t17c[0x10] = 1;
    t17c[0x12] = 0x22;
    uint32_t ext_mb = 65536u;
    memcpy(t17c + 0x1C, &ext_mb, 4);
    pos = append_bytes(raw, pos, t17c, sizeof t17c);
    pos = append_str(raw, pos, "DIMM_B2");
    raw[pos++] = 0;

    /* Type 127: End of Table */
    uint8_t t127[4] = { 127, 4, 0, 0 };
    pos = append_bytes(raw, pos, t127, sizeof t127);
    raw[pos++] = 0; raw[pos++] = 0;

    uint32_t table_len = (uint32_t)(pos - 8);
    memcpy(raw + 4, &table_len, 4);

    sysinfo_board board;
    sysinfo_memory mem;
    memset(&board, 0, sizeof board);
    memset(&mem, 0, sizeof mem);

    CHECK(sysinfo_parse_smbios_raw(raw, pos, &board, &mem));
    CHECK(strcmp(board.smbios_version, "3.5") == 0);
    CHECK(strcmp(board.bios_vendor, "American Megatrends Inc.") == 0);
    CHECK(strcmp(board.bios_version, "2801") == 0);
    CHECK(strcmp(board.bios_date, "10/14/2025") == 0);
    CHECK(strcmp(board.system_manufacturer, "ASUS") == 0);
    CHECK(strcmp(board.system_product, "ROG Strix G16") == 0);
    CHECK(strcmp(board.board_manufacturer, "ASUSTeK COMPUTER INC.") == 0);
    CHECK(strcmp(board.board_product, "ROG STRIX Z790-E GAMING WIFI") == 0);
    CHECK(strcmp(board.chassis_type, "Desktop") == 0);

    CHECK(mem.total_slots == 4);
    CHECK(mem.used_slots == 2);
    CHECK(mem.slot_count == 3);
    CHECK(strcmp(mem.primary_type, "DDR5") == 0);
    CHECK(mem.primary_speed_mts == 6000);
    if (mem.slot_count == 3) {
        CHECK(mem.slots[0].populated);
        CHECK(mem.slots[0].size_bytes == 16ULL * 1024 * 1024 * 1024);
        CHECK(strcmp(mem.slots[0].device_locator, "DIMM_A2") == 0);
        CHECK(strcmp(mem.slots[0].manufacturer, "G.Skill") == 0);
        CHECK(strcmp(mem.slots[0].part_number, "F5-6000J3038F16G") == 0);
        CHECK(mem.slots[0].configured_speed_mts == 6000);

        CHECK(!mem.slots[1].populated);
        CHECK(mem.slots[1].size_bytes == 0);

        CHECK(mem.slots[2].populated);
        CHECK(mem.slots[2].size_bytes == 64ULL * 1024 * 1024 * 1024);
    }
    free(mem.slots);

    /* Bounds safety on truncated / empty inputs */
    uint8_t tiny[4] = { 0 };
    memset(&board, 0, sizeof board);
    memset(&mem, 0, sizeof mem);
    CHECK(!sysinfo_parse_smbios_raw(tiny, sizeof tiny, &board, &mem));
    CHECK(!sysinfo_parse_smbios_raw(NULL, 100, &board, &mem));
}

static void test_telemetry_ring_and_reports(void) {
    sysinfo_telemetry tel;
    memset(&tel, 0, sizeof tel);
    for (int i = 0; i < SYSINFO_HISTORY_CAP + 15; ++i) {
        sysinfo_telemetry_push_sample(&tel, (float)i);
    }
    CHECK(tel.history_count == SYSINFO_HISTORY_CAP);
    CHECK(tel.cpu_history[0] == 15.0f);
    CHECK(tel.cpu_history[SYSINFO_HISTORY_CAP - 1] == (float)(SYSINFO_HISTORY_CAP + 14));

    /* Clamp out-of-range values */
    sysinfo_telemetry_push_sample(&tel, -10.0f);
    CHECK(tel.cpu_history[SYSINFO_HISTORY_CAP - 1] == 0.0f);
    sysinfo_telemetry_push_sample(&tel, 150.0f);
    CHECK(tel.cpu_history[SYSINFO_HISTORY_CAP - 1] == 100.0f);

    /* Snapshot copy + report generation */
    sysinfo_snapshot snap;
    sysinfo_snapshot_init(&snap);
    snprintf(snap.os.product_name, sizeof snap.os.product_name, "Windows 11 Pro");
    snprintf(snap.os.display_version, sizeof snap.os.display_version, "24H2");
    snprintf(snap.os.build_number, sizeof snap.os.build_number, "26100.1");
    snprintf(snap.os.firmware_type, sizeof snap.os.firmware_type, "UEFI");
    snprintf(snap.os.tpm_version, sizeof snap.os.tpm_version, "TPM 2.0");
    snap.os.secure_boot_state = 1;
    snprintf(snap.cpu.name, sizeof snap.cpu.name, "AMD Ryzen 7 7800X3D");
    snap.cpu.physical_cores = 8;
    snap.cpu.logical_processors = 16;
    snap.cpu.max_mhz = 4200;
    snap.cpu.has_temp = true;
    snap.cpu.temp_c = 58.2f;
    snap.memory.installed_bytes = 32ULL * 1024 * 1024 * 1024;
    snap.memory.total_usable_bytes = 32ULL * 1024 * 1024 * 1024;
    snprintf(snap.memory.primary_type, sizeof snap.memory.primary_type, "DDR5");
    snap.memory.primary_speed_mts = 6000;

    sysinfo_gpu gpu;
    memset(&gpu, 0, sizeof gpu);
    snprintf(gpu.name, sizeof gpu.name, "NVIDIA GeForce RTX 4080");
    snprintf(gpu.vendor, sizeof gpu.vendor, "NVIDIA");
    gpu.dedicated_vram_bytes = 16ULL * 1024 * 1024 * 1024;
    gpu.has_temp = true;
    gpu.temp_c = 47.0f;
    CHECK(sysinfo_snapshot_push_gpu(&snap, &gpu));

    sysinfo_snapshot copy;
    sysinfo_snapshot_init(&copy);
    CHECK(sysinfo_snapshot_copy(&copy, &snap));
    CHECK(copy.gpu_count == 1);
    CHECK(strcmp(copy.gpus[0].name, "NVIDIA GeForce RTX 4080") == 0);

    char *summary = sysinfo_format_summary_text(&copy, &tel);
    CHECK(summary != NULL);
    if (summary) {
        CHECK(strstr(summary, "Windows 11 Pro 24H2") != NULL);
        CHECK(strstr(summary, "AMD Ryzen 7 7800X3D") != NULL);
        CHECK(strstr(summary, "58 °C") != NULL);
        CHECK(strstr(summary, "NVIDIA GeForce RTX 4080") != NULL);
        CHECK(strstr(summary, "47 °C") != NULL);
        free(summary);
    }

    char *txt = sysinfo_format_full_report_text(&copy, &tel);
    CHECK(txt != NULL && strstr(txt, "[Processor]") != NULL && strstr(txt, "58 °C") != NULL);
    free(txt);

    char *md = sysinfo_format_full_report_markdown(&copy, &tel);
    CHECK(md != NULL && strstr(md, "# System Information Report") != NULL);
    free(md);

    char *json = sysinfo_format_full_report_json(&copy, &tel);
    CHECK(json != NULL && strstr(json, "\"AMD Ryzen 7 7800X3D\"") != NULL && strstr(json, "\"temperature_c\"") != NULL);
    free(json);

    sysinfo_snapshot_free(&copy);
    sysinfo_snapshot_free(&snap);
}

static void test_battery_health_oem_key_markdown_and_html(void) {
    char buf[128];

    /* Battery chemistry formatting */
    sysinfo_format_battery_chemistry("LION", buf, sizeof buf);
    CHECK(strcmp(buf, "Li-Ion") == 0);
    sysinfo_format_battery_chemistry("LIPO", buf, sizeof buf);
    CHECK(strcmp(buf, "Li-Po") == 0);
    sysinfo_format_battery_chemistry("NiMH", buf, sizeof buf);
    CHECK(strcmp(buf, "NiMH") == 0);
    sysinfo_format_battery_chemistry("PbAc", buf, sizeof buf);
    CHECK(strcmp(buf, "Lead-Acid") == 0);

    /* Battery capacity & health math */
    sysinfo_format_battery_capacity_mwh(0, buf, sizeof buf);
    CHECK(strcmp(buf, "—") == 0);
    sysinfo_format_battery_capacity_mwh(60000, buf, sizeof buf);
    CHECK(strcmp(buf, "60.0 Wh (60,000 mWh)") == 0);
    sysinfo_format_battery_capacity_mwh(850, buf, sizeof buf);
    CHECK(strcmp(buf, "850 mWh") == 0);

    sysinfo_power pwr;
    memset(&pwr, 0, sizeof pwr);
    pwr.design_capacity_mwh = 60000;
    pwr.full_charge_capacity_mwh = 51000;
    pwr.cycle_count = 142;
    sysinfo_compute_battery_health(&pwr);
    CHECK(pwr.has_battery_health);
    CHECK(pwr.health_percent > 84.9f && pwr.health_percent < 85.1f);
    CHECK(pwr.wear_percent > 14.9f && pwr.wear_percent < 15.1f);
    sysinfo_format_battery_health_text(&pwr, buf, sizeof buf);
    CHECK(strcmp(buf, "85.0% health (15.0% wear)") == 0);

    /* Clamping when full > design */
    pwr.full_charge_capacity_mwh = 62000;
    sysinfo_compute_battery_health(&pwr);
    CHECK(pwr.has_battery_health);
    CHECK(pwr.health_percent == 100.0f);
    CHECK(pwr.wear_percent == 0.0f);

    /* Missing design capacity -> no health */
    pwr.design_capacity_mwh = 0;
    sysinfo_compute_battery_health(&pwr);
    CHECK(!pwr.has_battery_health);

    /* OEM key masking */
    sysinfo_mask_product_key("ABCDE-FGHIJ-KLMNO-PQRST-UVWXY", buf, sizeof buf);
    CHECK(strcmp(buf, "XXXXX-XXXXX-XXXXX-XXXXX-UVWXY") == 0);
    sysinfo_mask_product_key("", buf, sizeof buf);
    CHECK(buf[0] == '\0');

    /* Build snapshot with battery health, OEM key, and special HTML/Markdown chars */
    sysinfo_snapshot snap;
    sysinfo_snapshot_init(&snap);
    snprintf(snap.collected_at, sizeof snap.collected_at, "2026-12-20 18:00");
    snprintf(snap.os.product_name, sizeof snap.os.product_name, "Windows 11 Pro");
    snprintf(snap.os.display_version, sizeof snap.os.display_version, "24H2");
    snprintf(snap.os.build_number, sizeof snap.os.build_number, "26100.1");
    snprintf(snap.os.arch, sizeof snap.os.arch, "64-bit (x64)");
    snprintf(snap.os.computer_name, sizeof snap.os.computer_name, "DEV<PC>&\"1\"'s");
    snprintf(snap.os.user_name, sizeof snap.os.user_name, "alice");
    snap.os.has_oem_key = true;
    snprintf(snap.os.oem_product_key, sizeof snap.os.oem_product_key, "SECRET-12345-ABCDE-FGHIJ-99999");

    snprintf(snap.cpu.name, sizeof snap.cpu.name, "Intel Core | Ultra 7 <script>");
    snap.cpu.physical_cores = 16;
    snap.cpu.logical_processors = 22;
    snap.cpu.max_mhz = 4800;

    snap.memory.installed_bytes = 32ULL * 1024 * 1024 * 1024;
    snap.memory.total_usable_bytes = 32ULL * 1024 * 1024 * 1024;
    snprintf(snap.memory.primary_type, sizeof snap.memory.primary_type, "LPDDR5X");
    snap.memory.primary_speed_mts = 7467;
    snap.memory.used_slots = 2;
    snap.memory.total_slots = 2;

    snprintf(snap.board.board_manufacturer, sizeof snap.board.board_manufacturer, "Lenovo");
    snprintf(snap.board.board_product, sizeof snap.board.board_product, "ThinkPad X1");
    snprintf(snap.board.bios_version, sizeof snap.board.bios_version, "N40ET44W");

    sysinfo_gpu gpu;
    memset(&gpu, 0, sizeof gpu);
    snprintf(gpu.name, sizeof gpu.name, "Intel Arc Graphics");
    snprintf(gpu.vendor, sizeof gpu.vendor, "Intel");
    gpu.dedicated_vram_bytes = 4ULL * 1024 * 1024 * 1024;
    CHECK(sysinfo_snapshot_push_gpu(&snap, &gpu));

    sysinfo_display disp;
    memset(&disp, 0, sizeof disp);
    snprintf(disp.name, sizeof disp.name, "Built-in OLED");
    disp.width = 2880;
    disp.height = 1800;
    disp.refresh_hz = 120;
    disp.scale_percent = 200;
    disp.is_primary = true;
    CHECK(sysinfo_snapshot_push_display(&snap, &disp));

    sysinfo_disk dk;
    memset(&dk, 0, sizeof dk);
    dk.disk_index = 0;
    snprintf(dk.model, sizeof dk.model, "Samsung PM9A1");
    snprintf(dk.media_type, sizeof dk.media_type, "NVMe SSD");
    snprintf(dk.bus_type, sizeof dk.bus_type, "NVMe");
    dk.size_bytes = 1000000000000ULL;
    CHECK(sysinfo_snapshot_push_disk(&snap, &dk));

    snprintf(snap.power.power_plan, sizeof snap.power.power_plan, "Balanced");
    snap.power.has_battery = true;
    snap.power.on_ac_power = true;
    snap.power.is_charging = true;
    snap.power.battery_percent = 84;
    snprintf(snap.power.status_text, sizeof snap.power.status_text, "Charging");
    snap.power.design_capacity_mwh = 57000;
    snap.power.full_charge_capacity_mwh = 51300;
    snap.power.cycle_count = 88;
    snprintf(snap.power.battery_chemistry, sizeof snap.power.battery_chemistry, "Li-Po");
    snprintf(snap.power.battery_name, sizeof snap.power.battery_name, "L23M3P71");
    sysinfo_compute_battery_health(&snap.power);

    /* Concise Markdown Specs snippet */
    char *specs_md = sysinfo_format_specs_markdown(&snap, NULL);
    CHECK(specs_md != NULL);
    if (specs_md) {
        CHECK(strstr(specs_md, "| Component | Specification |") != NULL);
        CHECK(strstr(specs_md, "| **OS** |") != NULL);
        CHECK(strstr(specs_md, "| **CPU** |") != NULL);
        CHECK(strstr(specs_md, "Intel Core \\| Ultra 7") != NULL); /* pipe escaped */
        CHECK(strstr(specs_md, "| **RAM** |") != NULL);
        CHECK(strstr(specs_md, "| **Motherboard** |") != NULL);
        CHECK(strstr(specs_md, "| **GPU** |") != NULL);
        CHECK(strstr(specs_md, "| **Displays** |") != NULL);
        CHECK(strstr(specs_md, "| **Storage** |") != NULL);
        CHECK(strstr(specs_md, "| **Battery** |") != NULL);
        CHECK(strstr(specs_md, "90.0% Health") != NULL);
        CHECK(strstr(specs_md, "88 cycles") != NULL);
        CHECK(strstr(specs_md, "SECRET-12345") == NULL); /* NEVER leak raw OEM key */
        free(specs_md);
    }

    /* Full HTML Report & escaping + privacy checks */
    char *html = sysinfo_format_full_report_html(&snap, NULL);
    CHECK(html != NULL);
    if (html) {
        CHECK(strstr(html, "<!DOCTYPE html>") != NULL);
        CHECK(strstr(html, "prefers-color-scheme:dark") != NULL);
        CHECK(strstr(html, "DEV&lt;PC&gt;&amp;&quot;1&quot;&#39;s") != NULL);
        CHECK(strstr(html, "&lt;script&gt;") != NULL);
        CHECK(strstr(html, "<script>") == NULL); /* raw script tag MUST NOT exist */
        CHECK(strstr(html, "57.0 Wh (57,000 mWh)") != NULL);
        CHECK(strstr(html, "51.3 Wh (51,300 mWh)") != NULL);
        CHECK(strstr(html, "90.0% (10.0% wear)") != NULL);
        CHECK(strstr(html, "XXXXX-XXXXX-XXXXX-XXXXX-99999") != NULL);
        CHECK(strstr(html, "SECRET-12345") == NULL); /* NEVER leak raw OEM key */
        free(html);
    }

    /* Verify TXT, Full MD, and JSON also include battery health & keep OEM key masked */
    char *txt = sysinfo_format_full_report_text(&snap, NULL);
    CHECK(txt != NULL);
    if (txt) {
        CHECK(strstr(txt, "90.0% (10.0% wear)") != NULL);
        CHECK(strstr(txt, "XXXXX-XXXXX-XXXXX-XXXXX-99999") != NULL);
        CHECK(strstr(txt, "SECRET-12345") == NULL);
        free(txt);
    }

    char *full_md = sysinfo_format_full_report_markdown(&snap, NULL);
    CHECK(full_md != NULL);
    if (full_md) {
        CHECK(strstr(full_md, "## Power & Battery") != NULL);
        CHECK(strstr(full_md, "XXXXX-XXXXX-XXXXX-XXXXX-99999") != NULL);
        CHECK(strstr(full_md, "SECRET-12345") == NULL);
        free(full_md);
    }

    char *json = sysinfo_format_full_report_json(&snap, NULL);
    CHECK(json != NULL);
    if (json) {
        CHECK(strstr(json, "\"design_capacity_mwh\": 57000") != NULL);
        CHECK(strstr(json, "\"full_charge_capacity_mwh\": 51300") != NULL);
        CHECK(strstr(json, "\"cycle_count\": 88") != NULL);
        CHECK(strstr(json, "XXXXX-XXXXX-XXXXX-XXXXX-99999") != NULL);
        CHECK(strstr(json, "SECRET-12345") == NULL);
        free(json);
    }

    /* Headless UI render coverage for Power card & OEM key row */
    sysinfo_page_state page;
    sysinfo_page_init(&page, true);
    sysinfo_service_destroy(page.service);
    page.service = NULL;
    page.status.loaded = true;
    CHECK(sysinfo_snapshot_copy(&page.snapshot, &snap));

    cui_ctx *ui = cui_create(NULL);
    CHECK(ui != NULL);
    if (ui) {
        cui_set_reduced_motion(ui, true);
        static const float widths[] = { 1080.0f, 520.0f };
        static const cui_theme_mode themes[] = { CUI_THEME_LIGHT, CUI_THEME_DARK };
        for (int t = 0; t < 2; ++t) {
            cui_set_theme(ui, themes[t]);
            for (int w = 0; w < 2; ++w) {
                page.oem_key_revealed = (w == 1);
                cui_set_viewport(ui, widths[w], 720.0f, 1.0f);
                cui_begin_frame(ui, 1.0f / 60.0f);
                sysinfo_page_draw(&page, ui, NULL, widths[w] < 640.0f);
                cui_end_frame(ui);
            }
        }
        cui_destroy(ui);
    }
    sysinfo_page_shutdown(&page);
    sysinfo_snapshot_free(&snap);
}

static void test_live_service_and_page_lifecycle(void) {
    sysinfo_service *svc = sysinfo_service_create();
    CHECK(svc != NULL);
    if (svc) {
        sysinfo_service_request_scan(svc);
        sysinfo_service_status st;
        bool loaded = false;
        for (int i = 0; i < 100; ++i) {
            Sleep(50);
            sysinfo_service_get_status(svc, &st);
            if (st.loaded && !st.busy) {
                loaded = true;
                break;
            }
        }
        CHECK(loaded);
        CHECK(st.generation >= 1);

        sysinfo_snapshot snap;
        sysinfo_snapshot_init(&snap);
        CHECK(sysinfo_service_copy_snapshot(svc, &snap));
        CHECK(snap.os.product_name[0] != '\0');
        CHECK(snap.os.computer_name[0] != '\0');
        CHECK(snap.cpu.physical_cores >= 1);
        CHECK(snap.cpu.logical_processors >= snap.cpu.physical_cores);
        CHECK(snap.memory.total_usable_bytes > 0);
        CHECK(snap.volume_count >= 1);

        sysinfo_telemetry tel;
        memset(&tel, 0, sizeof tel);
        sysinfo_service_sample_telemetry(svc, &tel);
        CHECK(tel.valid);
        CHECK(tel.mem_total_bytes > 0);
        CHECK(tel.history_count >= 2);

        for (size_t di = 0; di < snap.disk_count; ++di) {
            const sysinfo_disk *d = &snap.disks[di];
            printf("  [live] Disk %d (%s): temp=%s%.0f C (%s)\n",
                   d->disk_index, d->model,
                   d->has_temp ? "" : "N/A ",
                   (double)d->temp_c, d->temp_source);
        }

        sysinfo_snapshot_free(&snap);
        sysinfo_service_destroy(svc);
    }

    sysinfo_page_state page;
    sysinfo_page_init(&page, true);
    CHECK(page.service != NULL);
    CHECK(page.live_monitoring);
    sysinfo_page_shutdown(&page);
}

static void test_pawnio_auto_install_gate_and_persistence(void) {
    /* Triggers once when active, loaded, idle, not screenshot, not installed, not yet attempted. */
    CHECK(sysinfo_should_auto_install_pawnio(true, false, true, false, false,
                                             SYSINFO_PAWNIO_NOT_INSTALLED, false));

    /* Blocks on any negative guard. */
    CHECK(!sysinfo_should_auto_install_pawnio(false, false, true, false, false,
                                              SYSINFO_PAWNIO_NOT_INSTALLED, false));
    CHECK(!sysinfo_should_auto_install_pawnio(true, true, true, false, false,
                                              SYSINFO_PAWNIO_NOT_INSTALLED, false));
    CHECK(!sysinfo_should_auto_install_pawnio(true, false, false, false, false,
                                              SYSINFO_PAWNIO_NOT_INSTALLED, false));
    CHECK(!sysinfo_should_auto_install_pawnio(true, false, true, true, false,
                                              SYSINFO_PAWNIO_NOT_INSTALLED, false));
    CHECK(!sysinfo_should_auto_install_pawnio(true, false, true, false, true,
                                              SYSINFO_PAWNIO_NOT_INSTALLED, false));
    CHECK(!sysinfo_should_auto_install_pawnio(true, false, true, false, false,
                                              SYSINFO_PAWNIO_NOT_INSTALLED, true));
    CHECK(!sysinfo_should_auto_install_pawnio(true, false, true, false, false,
                                              SYSINFO_PAWNIO_READY, false));
    CHECK(!sysinfo_should_auto_install_pawnio(true, false, true, false, false,
                                              SYSINFO_PAWNIO_NEEDS_ADMIN, false));
    CHECK(!sysinfo_should_auto_install_pawnio(true, false, true, false, false,
                                              SYSINFO_PAWNIO_UNAVAILABLE, false));

    /* Persists pawnio_auto_install_attempted cleanly through settings.json. */
    char tmp_dir[MAX_PATH] = { 0 };
    DWORD n = GetTempPathA((DWORD)sizeof tmp_dir, tmp_dir);
    CHECK(n > 0 && n < sizeof tmp_dir);
    if (n > 0 && n < sizeof tmp_dir) {
        char path[MAX_PATH + 64];
        snprintf(path, sizeof path, "%swinkit-sysinfo-test-%lu.json",
                 tmp_dir, (unsigned long)GetCurrentProcessId());
        DeleteFileA(path);

        app_settings s;
        memset(&s, 0, sizeof s);
        s.appearance.font_scale = 1.0f;
        s.window.width = 900;
        s.window.height = 600;
        s.sysinfo.pawnio_auto_install_attempted = true;
        CHECK(app_settings_save(&s, path));

        app_settings reloaded;
        memset(&reloaded, 0, sizeof reloaded);
        reloaded.appearance.font_scale = 1.0f;
        reloaded.window.width = 900;
        reloaded.window.height = 600;
        CHECK(app_settings_load(&reloaded, path));
        CHECK(reloaded.sysinfo.pawnio_auto_install_attempted == true);

        DeleteFileA(path);
    }
}

int main(void) {
    test_formatting_and_strings();
    test_smbios_parser();
    test_telemetry_ring_and_reports();
    test_battery_health_oem_key_markdown_and_html();
    test_live_service_and_page_lifecycle();
    test_pawnio_auto_install_gate_and_persistence();

    if (failures > 0) {
        fprintf(stderr, "sysinfo_tests: %d failure(s)\n", failures);
        return 1;
    }
    printf("sysinfo_tests: all tests passed\n");
    return 0;
}
