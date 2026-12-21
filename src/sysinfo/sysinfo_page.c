#include "sysinfo_page.h"
#include <cui/cui_app.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Helpers ---------------- */

static const char *or_dash(const char *s) {
    return (s && s[0]) ? s : "—";
}

static cui_tone load_tone(float pct) {
    if (pct >= 90.0f) return CUI_TONE_DANGER;
    if (pct >= 75.0f) return CUI_TONE_WARNING;
    return CUI_TONE_INFO;
}

static cui_tone storage_tone(float pct) {
    if (pct >= 90.0f) return CUI_TONE_DANGER;
    if (pct >= 75.0f) return CUI_TONE_WARNING;
    return CUI_TONE_ACCENT;
}

static cui_tone temp_tone(float temp_c, bool valid) {
    if (!valid || !sysinfo_is_valid_temp_c(temp_c)) return CUI_TONE_NEUTRAL;
    if (temp_c >= 85.0f) return CUI_TONE_DANGER;
    if (temp_c >= 70.0f) return CUI_TONE_WARNING;
    return CUI_TONE_SUCCESS;
}

static cui_tone disk_temp_tone(float temp_c, bool valid) {
    if (!valid || !sysinfo_is_valid_temp_c(temp_c)) return CUI_TONE_NEUTRAL;
    if (temp_c >= 55.0f) return CUI_TONE_DANGER;
    if (temp_c >= 45.0f) return CUI_TONE_WARNING;
    return CUI_TONE_SUCCESS;
}

static cui_tone battery_health_tone(float health_pct) {
    if (health_pct >= 80.0f) return CUI_TONE_SUCCESS;
    if (health_pct >= 60.0f) return CUI_TONE_WARNING;
    return CUI_TONE_DANGER;
}

static void format_gpu_meta(const sysinfo_gpu *g, char *out, size_t cap,
                            const char *empty_fallback, const char *vram_only_suffix) {
    snprintf(out, cap, "%s", empty_fallback);
    if (!g) return;
    if (g->dedicated_vram_bytes > 0) {
        char vram[32];
        sysinfo_format_bytes(g->dedicated_vram_bytes, vram, sizeof vram);
        if (g->driver_version[0]) {
            snprintf(out, cap, "%s VRAM · %s", vram, g->driver_version);
        } else {
            snprintf(out, cap, "%s %s", vram, vram_only_suffix);
        }
    } else if (g->driver_version[0]) {
        snprintf(out, cap, "Driver %s", g->driver_version);
    }
}

static bool has_ext_ci(const char *path, const char *ext) {
    if (!path || !ext) return false;
    size_t plen = strlen(path);
    size_t elen = strlen(ext);
    if (plen < elen) return false;
    const char *p = path + (plen - elen);
    for (size_t i = 0; i < elen; ++i) {
        if (tolower((unsigned char)p[i]) != tolower((unsigned char)ext[i])) return false;
    }
    return true;
}

static void notify_ui(app_chrome *chrome, cui_ctx *ui, const char *msg, cui_tone tone) {
    if (chrome && ui) {
        app_chrome_notify(chrome, ui, msg, tone);
    } else if (ui && msg) {
        cui_toast(ui, msg, .tone = tone);
    }
}

static void copy_with_toast(cui_ctx *ui, app_chrome *chrome, const char *text, const char *what) {
    if (!ui || !text || !text[0]) return;
    cui_clipboard_set(ui, text);
    char msg[128];
    snprintf(msg, sizeof msg, "Copied %s to clipboard.", what ? what : "value");
    notify_ui(chrome, ui, msg, CUI_TONE_SUCCESS);
}

static void trigger_copy_summary(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui || !page->status.loaded) return;
    char *summary = sysinfo_format_summary_text(&page->snapshot, &page->telemetry);
    if (summary) {
        copy_with_toast(ui, chrome, summary, "system summary");
        free(summary);
    } else {
        notify_ui(chrome, ui, "Could not format system summary.", CUI_TONE_DANGER);
    }
}

static void trigger_copy_markdown(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui || !page->status.loaded) return;
    char *md = sysinfo_format_specs_markdown(&page->snapshot, &page->telemetry);
    if (md) {
        copy_with_toast(ui, chrome, md, "Markdown specs");
        free(md);
    } else {
        notify_ui(chrome, ui, "Could not format Markdown specs.", CUI_TONE_DANGER);
    }
}

void sysinfo_page_trigger_export(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui) return;
    if (!page->status.loaded) {
        notify_ui(chrome, ui, "Wait for system scan to finish before exporting.", CUI_TONE_INFO);
        return;
    }

    char path[1024] = { 0 };
    if (!cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
            .kind = CUI_FILE_SAVE,
            .title = "Export System Information Report",
            .filter_name = "System Report (*.txt;*.md;*.json;*.html)",
            .filter = "txt;md;json;html",
            .default_name = "winkit-system-info.html",
        }, path, sizeof path)) {
        return;
    }

    char *content = NULL;
    if (has_ext_ci(path, ".html") || has_ext_ci(path, ".htm")) {
        content = sysinfo_format_full_report_html(&page->snapshot, &page->telemetry);
    } else if (has_ext_ci(path, ".json")) {
        content = sysinfo_format_full_report_json(&page->snapshot, &page->telemetry);
    } else if (has_ext_ci(path, ".md")) {
        content = sysinfo_format_full_report_markdown(&page->snapshot, &page->telemetry);
    } else {
        content = sysinfo_format_full_report_text(&page->snapshot, &page->telemetry);
    }

    if (!content) {
        notify_ui(chrome, ui, "Out of memory building report.", CUI_TONE_DANGER);
        return;
    }

    bool ok = sysinfo_write_utf8_file(path, content);
    free(content);

    if (ok) {
        notify_ui(chrome, ui, "System report exported.", CUI_TONE_SUCCESS);
    } else {
        notify_ui(chrome, ui, "Could not write report file.", CUI_TONE_DANGER);
    }
}

static float content_available_width(cui_ctx *ui, bool narrow) {
    float vp_w = cui_viewport_size(ui).x;
    float sidebar_w = narrow ? 0.0f : 220.0f;
    float pad = narrow ? 28.0f : 44.0f;
    float w = vp_w - sidebar_w - pad;
    return w > 240.0f ? w : 240.0f;
}

/* ---------------- Reusable UI Primitives ---------------- */

static void draw_card_header(cui_ctx *ui, const char *icon, const char *title,
                             const char *badge, cui_tone badge_tone, bool badge_dot) {
    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
        if (icon) cui_icon(ui, icon, 15, CUI_COLOR_TEXT_SECONDARY);
        cui_text(ui, title, .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
        cui_spacer(ui);
        if (badge && badge[0]) {
            cui_badge(ui, badge, .tone = badge_tone, .dot = badge_dot, .size = CUI_SIZE_SM);
        }
    }
}

static void draw_kv_row(cui_ctx *ui, app_chrome *chrome, const char *id_key,
                        const char *label, const char *value, bool mono, bool copyable) {
    const char *shown = or_dash(value);
    bool has_val = value && value[0] != '\0' && strcmp(value, "—") != 0;

    cui_push_id(ui, id_key ? id_key : label);
    cui_row(ui, .width = CUI_FILL, .min_height = 28.0f, .gap = 8, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                 .width = CUI_PX(126), .nowrap = true);
        cui_text(ui, shown,
                 .font = mono ? CUI_FONT_MONO : CUI_FONT_MEDIUM,
                 .size = mono ? 11.5f : 12.0f,
                 .color = has_val ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                 .tabular = true, .nowrap = true, .width = CUI_FILL);
        if (copyable && has_val) {
            char tip[96];
            snprintf(tip, sizeof tip, "Copy %s", label);
            if (cui_icon_button(ui, CUI_ICON_COPY, .size = CUI_SIZE_SM, .tooltip = tip)) {
                copy_with_toast(ui, chrome, value, label);
            }
        }
    }
    cui_pop_id(ui);
}

static void draw_ov_row(cui_ctx *ui, const char *label, const char *value, bool mono) {
    const char *shown = or_dash(value);
    bool has_val = value && value[0] != '\0' && strcmp(value, "—") != 0;
    cui_row(ui, .width = CUI_FILL, .min_height = 24.0f, .gap = 8, .align = CUI_ALIGN_CENTER) {
        cui_text(ui, label, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY,
                 .width = CUI_PX(76), .nowrap = true);
        cui_text(ui, shown,
                 .font = mono ? CUI_FONT_MONO : CUI_FONT_MEDIUM,
                 .size = mono ? 11.5f : 12.0f,
                 .color = has_val ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                 .tabular = true, .nowrap = true, .width = CUI_FILL);
    }
}

static void draw_hw_spec_row(cui_ctx *ui, const char *icon, const char *category,
                             const char *primary, const char *detail,
                             bool show_detail, bool first_row) {
    if (!first_row) cui_separator(ui);
    const char *shown = or_dash(primary);
    bool has_val = primary && primary[0] != '\0' && strcmp(primary, "—") != 0;

    cui_row(ui, .width = CUI_FILL, .min_height = 30.0f, .gap = 10, .align = CUI_ALIGN_CENTER) {
        cui_box(ui, .width = CUI_PX(26), .height = CUI_PX(26), .radius = 6,
                .bg = CUI_COLOR_SURFACE_MUTED,
                .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
            cui_icon(ui, icon, 14, CUI_COLOR_TEXT_SECONDARY);
        }
        cui_text(ui, category, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                 .width = CUI_PX(96), .nowrap = true);
        cui_text(ui, shown, .font = CUI_FONT_MEDIUM, .size = 12,
                 .color = has_val ? CUI_COLOR_FOREGROUND : CUI_COLOR_TEXT_MUTED,
                 .tabular = true, .nowrap = true, .width = CUI_FILL);
        if (show_detail && detail && detail[0]) {
            cui_text(ui, detail, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED,
                     .tabular = true, .nowrap = true);
        }
    }
}

static cui_tone secure_boot_tone(int state) {
    if (state == 1) return CUI_TONE_SUCCESS;
    if (state == 0) return CUI_TONE_WARNING;
    return CUI_TONE_NEUTRAL;
}

static void draw_pawnio_banner(cui_ctx *ui, bool wide, cui_color icon_color, const char *msg,
                               const char *primary_lbl, const char *primary_icon, bool primary_loading,
                               const char *secondary_lbl, const char *secondary_icon,
                               bool *primary_clicked, bool *secondary_clicked) {
    if (wide) {
        cui_row(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 10, .radius = 8,
                .bg = CUI_COLOR_SURFACE, .border = 1,
                .border_color = CUI_COLOR_BORDER_SUBTLE, .align = CUI_ALIGN_CENTER) {
            cui_icon(ui, CUI_ICON_SHIELD, 15, icon_color);
            cui_text(ui, msg, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
            if (cui_button(ui, primary_lbl, .icon = primary_icon,
                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                           .loading = primary_loading)) {
                if (primary_clicked) *primary_clicked = true;
            }
            if (secondary_lbl &&
                cui_button(ui, secondary_lbl, .icon = secondary_icon,
                           .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                if (secondary_clicked) *secondary_clicked = true;
            }
        }
    } else {
        cui_column(ui, .width = CUI_FILL, .pad_x = 12, .pad_y = 8, .gap = 8, .radius = 8,
                   .bg = CUI_COLOR_SURFACE, .border = 1,
                   .border_color = CUI_COLOR_BORDER_SUBTLE) {
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_SHIELD, 15, icon_color);
                cui_text(ui, msg, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
            }
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (cui_button(ui, primary_lbl, .icon = primary_icon,
                               .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                               .loading = primary_loading)) {
                    if (primary_clicked) *primary_clicked = true;
                }
                if (secondary_lbl &&
                    cui_button(ui, secondary_lbl, .icon = secondary_icon,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM)) {
                    if (secondary_clicked) *secondary_clicked = true;
                }
            }
        }
    }
}

static void format_cores_summary(const sysinfo_cpu *cpu, char *out, size_t cap) {
    if (cpu->p_cores > 0 && cpu->e_cores > 0) {
        snprintf(out, cap, "%u cores (%uP + %uE) / %u threads",
                 (unsigned)cpu->physical_cores, (unsigned)cpu->p_cores,
                 (unsigned)cpu->e_cores, (unsigned)cpu->logical_processors);
    } else {
        snprintf(out, cap, "%u physical / %u logical",
                 (unsigned)cpu->physical_cores, (unsigned)cpu->logical_processors);
    }
}

/* ---------------- Service Synchronization ---------------- */

bool sysinfo_should_auto_install_pawnio(bool active_view, bool screenshot_mode,
                                        bool loaded, bool busy, bool installing,
                                        sysinfo_pawnio_status status,
                                        bool already_attempted) {
    return active_view &&
           !screenshot_mode &&
           loaded &&
           !busy &&
           !installing &&
           status == SYSINFO_PAWNIO_NOT_INSTALLED &&
           !already_attempted;
}

static void sync_service_state(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool active_view) {
    if (!page || !page->service) return;

    if (active_view && !page->initial_scan_started) {
        page->initial_scan_started = true;
        if (page->screenshot_mode) {
            sysinfo_service_scan_sync(page->service);
            sysinfo_service_sample_telemetry(page->service, &page->telemetry);
        } else {
            sysinfo_service_request_scan(page->service);
            sysinfo_service_sample_telemetry(page->service, &page->telemetry);
            if (ui) page->last_sample_time = cui_time(ui);
        }
    }

    sysinfo_service_get_status(page->service, &page->status);

    if (page->status.generation != page->synced_generation) {
        page->synced_generation = page->status.generation;
        sysinfo_service_copy_snapshot(page->service, &page->snapshot);
    }

    bool already_attempted = page->pawnio_auto_install_triggered ||
        (chrome && chrome->settings.sysinfo.pawnio_auto_install_attempted);
    bool is_screenshot = page->screenshot_mode || (chrome && chrome->env_screenshot_mode);
    if (sysinfo_should_auto_install_pawnio(active_view, is_screenshot,
                                           page->status.loaded, page->status.busy,
                                           page->status.pawnio_installing,
                                           page->status.pawnio_status,
                                           already_attempted)) {
        page->pawnio_auto_install_triggered = true;
        if (chrome) {
            chrome->settings.sysinfo.pawnio_auto_install_attempted = true;
            chrome->settings_dirty = true;
        }
        sysinfo_service_request_install_pawnio(page->service);
        page->status.pawnio_installing = true;
        if (ui) {
            notify_ui(chrome, ui, "Installing PawnIO sensor driver via WinGet…", CUI_TONE_INFO);
        }
    }

    if (ui && (page->status.busy || page->status.pawnio_installing)) {
        cui_request_wakeup(ui, 0.08f);
    }

    bool pio_ok = false;
    char pio_err[160] = { 0 };
    if (sysinfo_service_pop_pawnio_result(page->service, &pio_ok, pio_err, sizeof pio_err)) {
        sysinfo_service_sample_telemetry(page->service, &page->telemetry);
        if (ui) {
            if (pio_ok) {
                notify_ui(chrome, ui,
                          page->status.pawnio_status == SYSINFO_PAWNIO_NEEDS_ADMIN
                              ? "PawnIO installed. Restart WinKit as Administrator to read hardware sensors."
                              : "PawnIO sensor driver installed.",
                          CUI_TONE_SUCCESS);
            } else {
                notify_ui(chrome, ui,
                          pio_err[0] ? pio_err : "Could not install PawnIO driver.",
                          CUI_TONE_DANGER);
            }
        }
    }

    if (active_view && ui && page->live_monitoring && !page->screenshot_mode) {
        double now = cui_time(ui);
        double elapsed = now - page->last_sample_time;
        if (!page->telemetry.valid || elapsed < 0.0 || elapsed >= 1.0) {
            sysinfo_service_sample_telemetry(page->service, &page->telemetry);
            sysinfo_service_request_temp_refresh(page->service);
            page->last_sample_time = now;
            elapsed = 0.0;
        }
        float wait = (float)(1.0 - elapsed) + 0.02f;
        if (wait < 0.05f) wait = 0.05f;
        if (wait > 1.05f) wait = 1.05f;
        cui_request_wakeup(ui, wait);
    }
}

/* ---------------- Lifecycle ---------------- */

void sysinfo_page_init(sysinfo_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    page->live_monitoring = true;
    sysinfo_snapshot_init(&page->snapshot);
    page->service = sysinfo_service_create();
    if (page->service) {
        sysinfo_service_get_status(page->service, &page->status);
    }
}

void sysinfo_page_shutdown(sysinfo_page_state *page) {
    if (!page) return;
    if (page->service) {
        sysinfo_service_destroy(page->service);
        page->service = NULL;
    }
    sysinfo_snapshot_free(&page->snapshot);
    memset(page, 0, sizeof *page);
}

void sysinfo_page_tick_background(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void sysinfo_page_focus_search(sysinfo_page_state *page) {
    if (page) page->focus_search_pending = true;
}

/* ---------------- Unified Search View ---------------- */

typedef struct {
    const char *section;
    const char *label;
    char value[192];
    bool mono;
} search_hit;

static void push_hit_if_match(search_hit *hits, size_t *count, size_t cap,
                              const char *query, const char *section,
                              const char *label, const char *value, bool mono) {
    if (*count >= cap || !value || !value[0]) return;
    if (sysinfo_str_contains_ci(section, query) ||
        sysinfo_str_contains_ci(label, query) ||
        sysinfo_str_contains_ci(value, query)) {
        search_hit *h = &hits[(*count)++];
        h->section = section;
        h->label = label;
        snprintf(h->value, sizeof h->value, "%s", value);
        h->mono = mono;
    }
}

static void draw_search_results(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    const sysinfo_snapshot *s = &page->snapshot;
    const sysinfo_telemetry *t = &page->telemetry;
    const char *q = page->filter;

    search_hit hits[128];
    size_t n = 0;
    const size_t cap = sizeof hits / sizeof hits[0];
    char b1[96], b2[96];

    /* OS */
    push_hit_if_match(hits, &n, cap, q, "Operating System", "Product", s->os.product_name, false);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "Version", s->os.display_version, false);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "Build", s->os.build_number, true);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "Architecture", s->os.arch, false);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "Computer Name", s->os.computer_name, true);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "User", s->os.user_name, false);
    push_hit_if_match(hits, &n, cap, q, "Operating System",
                      s->os.is_domain_joined ? "Domain" : "Workgroup",
                      s->os.domain_or_workgroup, false);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "Firmware", s->os.firmware_type, false);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "Secure Boot", sysinfo_secure_boot_text(s->os.secure_boot_state), false);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "TPM", s->os.tpm_version, false);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "Locale", s->os.locale, false);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "Timezone", s->os.timezone, false);
    push_hit_if_match(hits, &n, cap, q, "Operating System", "Install Date", s->os.install_date, true);
    if (s->os.has_oem_key && s->os.oem_product_key[0]) {
        char masked[36];
        sysinfo_mask_product_key(s->os.oem_product_key, masked, sizeof masked);
        push_hit_if_match(hits, &n, cap, q, "Operating System", "OEM Product Key (ACPI)", masked, true);
    }

    /* CPU */
    push_hit_if_match(hits, &n, cap, q, "Processor", "Model", s->cpu.name, false);
    push_hit_if_match(hits, &n, cap, q, "Processor", "Vendor", s->cpu.vendor_friendly[0] ? s->cpu.vendor_friendly : s->cpu.vendor, false);
    format_cores_summary(&s->cpu, b1, sizeof b1);
    push_hit_if_match(hits, &n, cap, q, "Processor", "Topology", b1, false);
    sysinfo_format_freq_mhz(s->cpu.max_mhz ? s->cpu.max_mhz : s->cpu.base_mhz, b1, sizeof b1);
    push_hit_if_match(hits, &n, cap, q, "Processor", "Max Clock", b1, true);
    {
        float ct = 0.0f;
        bool has_ct = sysinfo_resolve_cpu_temp(s, t, &ct);
        sysinfo_format_temp_c(ct, has_ct, b1, sizeof b1);
        push_hit_if_match(hits, &n, cap, q, "Processor", "Temperature (Celsius)", b1, true);
    }
    push_hit_if_match(hits, &n, cap, q, "Processor", "Features", s->cpu.features, true);
    push_hit_if_match(hits, &n, cap, q, "Processor", "Identifier", s->cpu.identifier, true);

    /* Memory */
    sysinfo_format_bytes(s->memory.installed_bytes ? s->memory.installed_bytes : s->memory.total_usable_bytes, b1, sizeof b1);
    push_hit_if_match(hits, &n, cap, q, "Memory", "Installed RAM", b1, false);
    if (s->memory.primary_type[0]) {
        snprintf(b1, sizeof b1, "%s · %u MT/s", s->memory.primary_type, (unsigned)s->memory.primary_speed_mts);
        push_hit_if_match(hits, &n, cap, q, "Memory", "Type & Speed", b1, false);
    }
    for (size_t i = 0; i < s->memory.slot_count; ++i) {
        const sysinfo_ram_slot *sl = &s->memory.slots[i];
        if (!sl->populated) continue;
        sysinfo_format_bytes(sl->size_bytes, b1, sizeof b1);
        snprintf(b2, sizeof b2, "%s %s %u MT/s (%s %s)",
                 b1, sl->memory_type,
                 (unsigned)(sl->configured_speed_mts ? sl->configured_speed_mts : sl->speed_mts),
                 or_dash(sl->manufacturer), sl->part_number);
        push_hit_if_match(hits, &n, cap, q, "Memory", sl->device_locator[0] ? sl->device_locator : "DIMM Slot", b2, false);
    }

    /* Motherboard & BIOS */
    push_hit_if_match(hits, &n, cap, q, "Motherboard & BIOS", "System Manufacturer", s->board.system_manufacturer, false);
    push_hit_if_match(hits, &n, cap, q, "Motherboard & BIOS", "System Product", s->board.system_product, false);
    push_hit_if_match(hits, &n, cap, q, "Motherboard & BIOS", "Chassis", s->board.chassis_type, false);
    push_hit_if_match(hits, &n, cap, q, "Motherboard & BIOS", "Motherboard", s->board.board_product, false);
    push_hit_if_match(hits, &n, cap, q, "Motherboard & BIOS", "Board Vendor", s->board.board_manufacturer, false);
    push_hit_if_match(hits, &n, cap, q, "Motherboard & BIOS", "BIOS Vendor", s->board.bios_vendor, false);
    push_hit_if_match(hits, &n, cap, q, "Motherboard & BIOS", "BIOS Version", s->board.bios_version, true);
    push_hit_if_match(hits, &n, cap, q, "Motherboard & BIOS", "BIOS Date", s->board.bios_date, true);

    /* GPUs & Displays */
    for (size_t i = 0; i < s->gpu_count; ++i) {
        const sysinfo_gpu *g = &s->gpus[i];
        sysinfo_format_bytes(g->dedicated_vram_bytes, b1, sizeof b1);
        float gt = 0.0f;
        bool has_gt = sysinfo_resolve_gpu_temp(s, t, i, &gt);
        char tbuf[24];
        sysinfo_format_temp_c(gt, has_gt, tbuf, sizeof tbuf);
        snprintf(b2, sizeof b2, "%s (VRAM %s, Temp %s, Driver %s)",
                 g->name, b1, tbuf, or_dash(g->driver_version));
        push_hit_if_match(hits, &n, cap, q, "Graphics", "GPU", b2, false);
    }
    for (size_t i = 0; i < s->display_count; ++i) {
        const sysinfo_display *d = &s->displays[i];
        snprintf(b1, sizeof b1, "%s · %ux%u @ %u Hz (%u%%)",
                 d->name, (unsigned)d->width, (unsigned)d->height,
                 (unsigned)d->refresh_hz, (unsigned)d->scale_percent);
        push_hit_if_match(hits, &n, cap, q, "Displays", "Monitor", b1, false);
    }

    /* Storage */
    for (size_t i = 0; i < s->disk_count; ++i) {
        const sysinfo_disk *d = &s->disks[i];
        sysinfo_format_bytes_decimal(d->size_bytes, b1, sizeof b1);
        snprintf(b2, sizeof b2, "%s [%s, %s, %s]", d->model, d->media_type, d->bus_type, b1);
        push_hit_if_match(hits, &n, cap, q, "Storage", "Physical Disk", b2, false);
    }
    for (size_t i = 0; i < s->volume_count; ++i) {
        const sysinfo_volume *v = &s->volumes[i];
        sysinfo_format_bytes(v->free_bytes, b1, sizeof b1);
        sysinfo_format_bytes(v->total_bytes, b2, sizeof b2);
        char line[160];
        snprintf(line, sizeof line, "%s %s [%s] %s free of %s",
                 v->root_path, v->label[0] ? v->label : "Local Disk", v->filesystem, b1, b2);
        push_hit_if_match(hits, &n, cap, q, "Storage", "Volume", line, false);
    }

    /* Network */
    for (size_t i = 0; i < s->adapter_count; ++i) {
        const sysinfo_net_adapter *a = &s->adapters[i];
        if (a->ipv4[0]) push_hit_if_match(hits, &n, cap, q, "Network", a->friendly_name, a->ipv4, true);
        if (a->mac_address[0]) push_hit_if_match(hits, &n, cap, q, "Network", a->friendly_name, a->mac_address, true);
        if (a->description[0]) push_hit_if_match(hits, &n, cap, q, "Network", a->friendly_name, a->description, false);
        if (a->dns_servers[0]) push_hit_if_match(hits, &n, cap, q, "Network", "DNS", a->dns_servers, true);
    }

    /* Power */
    push_hit_if_match(hits, &n, cap, q, "Power", "Power Plan", s->power.power_plan, false);
    if (s->power.has_battery_health) {
        if (s->power.battery_name[0]) {
            push_hit_if_match(hits, &n, cap, q, "Power", "Battery Name", s->power.battery_name, false);
        }
        if (s->power.battery_chemistry[0]) {
            push_hit_if_match(hits, &n, cap, q, "Power", "Battery Chemistry", s->power.battery_chemistry, false);
        }
        sysinfo_format_battery_capacity_mwh(s->power.design_capacity_mwh, b1, sizeof b1);
        push_hit_if_match(hits, &n, cap, q, "Power", "Design Capacity", b1, true);
        sysinfo_format_battery_capacity_mwh(s->power.full_charge_capacity_mwh, b1, sizeof b1);
        push_hit_if_match(hits, &n, cap, q, "Power", "Full Charge Capacity", b1, true);
        sysinfo_format_battery_health_text(&s->power, b1, sizeof b1);
        push_hit_if_match(hits, &n, cap, q, "Power", "Battery Health", b1, false);
        if (s->power.cycle_count > 0) {
            snprintf(b1, sizeof b1, "%u cycles", (unsigned)s->power.cycle_count);
            push_hit_if_match(hits, &n, cap, q, "Power", "Cycle Count", b1, true);
        }
    }
    if (t && t->valid) {
        sysinfo_format_uptime(t->uptime_seconds, b1, sizeof b1);
        push_hit_if_match(hits, &n, cap, q, "Operating System", "Uptime", b1, true);
    }

    if (n == 0) {
        cui_column(ui, .width = CUI_FILL, .pad_y = 40, .align = CUI_ALIGN_CENTER) {
            if (cui_empty_state(ui, "No matching system specs",
                                .icon = CUI_ICON_FILTER,
                                .description = "No hardware, storage, network, or OS properties match your search.",
                                .action = "Clear Search")) {
                page->filter[0] = '\0';
            }
        }
        return;
    }

    char count_badge[32];
    snprintf(count_badge, sizeof count_badge, "%zu match%s", n, n == 1 ? "" : "es");
    cui_card(ui, .pad = 14, .gap = 6) {
        draw_card_header(ui, CUI_ICON_SEARCH, "Matching Properties", count_badge, CUI_TONE_INFO, false);
        cui_separator(ui);
        const char *prev_sec = NULL;
        for (size_t i = 0; i < n; ++i) {
            if (!prev_sec || strcmp(prev_sec, hits[i].section) != 0) {
                if (prev_sec) cui_gap(ui, 4);
                cui_text(ui, hits[i].section, .font = CUI_FONT_MEDIUM, .size = 11,
                         .color = CUI_COLOR_TEXT_MUTED);
                prev_sec = hits[i].section;
            }
            cui_push_id_int(ui, (int)i);
            draw_kv_row(ui, chrome, "hit", hits[i].label, hits[i].value, hits[i].mono, true);
            cui_pop_id(ui);
        }
    }
}

/* ---------------- System Overview ---------------- */

static void draw_overview(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome,
                          float avail_w) {
    const sysinfo_snapshot *s = &page->snapshot;
    const sysinfo_telemetry *t = &page->telemetry;

    float cpu_pct = t->valid ? t->cpu_load_percent : 0.0f;
    float mem_pct = t->valid ? t->mem_load_percent : (float)s->memory.load_percent;
    uint64_t mem_used = t->valid ? t->mem_used_bytes : s->memory.used_bytes;
    uint64_t mem_total = t->valid ? t->mem_total_bytes : s->memory.total_usable_bytes;
    uint32_t cur_mhz = (t->valid && t->cpu_current_mhz > 0) ? t->cpu_current_mhz
                     : (s->cpu.current_mhz ? s->cpu.current_mhz : s->cpu.base_mhz);
    uint64_t uptime = t->valid ? t->uptime_seconds : s->os.uptime_seconds;

    /* 1. Top 2 Hero Cards: 2x1 (default/wide) or 1x2 (narrow) */
    int hero_cols = avail_w >= 460.0f ? 2 : 1;
    cui_box(ui, .dir = CUI_GRID, .columns = hero_cols, .gap = 10) {
        /* Card 1: CPU */
        cui_card(ui, .pad = 14, .gap = 6) {
            char pct_buf[24], temp_buf[24], sub[96], clk[32];
            float cpu_temp = 0.0f;
            bool has_cpu_temp = sysinfo_resolve_cpu_temp(s, t, &cpu_temp);
            snprintf(pct_buf, sizeof pct_buf, "%.0f%%", (double)cpu_pct);
            sysinfo_format_temp_c(cpu_temp, has_cpu_temp, temp_buf, sizeof temp_buf);

            cui_row(ui, .width = CUI_FILL, .gap = 5, .align = CUI_ALIGN_CENTER) {
                cui_icon(ui, CUI_ICON_CPU, 15, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "Processor", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                cui_spacer(ui);
                cui_badge(ui, temp_buf, .tone = temp_tone(cpu_temp, has_cpu_temp), .size = CUI_SIZE_SM);
                cui_badge(ui, pct_buf, .tone = load_tone(cpu_pct), .size = CUI_SIZE_SM);
            }
            cui_text(ui, or_dash(s->cpu.name), .font = CUI_FONT_MEDIUM, .size = 12,
                     .nowrap = true, .width = CUI_FILL);
            sysinfo_format_freq_mhz(cur_mhz, clk, sizeof clk);
            snprintf(sub, sizeof sub, "%uC / %uT · %s",
                     (unsigned)s->cpu.physical_cores, (unsigned)s->cpu.logical_processors, clk);
            cui_text(ui, sub, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                     .tabular = true, .nowrap = true, .width = CUI_FILL);
            if (t->history_count >= 2) {
                cui_sparkline(ui, t->cpu_history, t->history_count, CUI_FILL, 20.0f, CUI_COLOR_SERIES(0));
            } else {
                cui_progress(ui, cpu_pct / 100.0f, .tone = load_tone(cpu_pct), .height = 6.0f, .width = CUI_FILL);
            }
        }

        /* Card 2: Memory */
        cui_card(ui, .pad = 14, .gap = 6) {
            char pct_buf[24], used_s[32], tot_s[32], primary[72], sub[96];
            snprintf(pct_buf, sizeof pct_buf, "%.0f%%", (double)mem_pct);
            draw_card_header(ui, CUI_ICON_LAYERS, "Memory", pct_buf, load_tone(mem_pct), false);
            sysinfo_format_bytes(mem_used, used_s, sizeof used_s);
            sysinfo_format_bytes(mem_total, tot_s, sizeof tot_s);
            snprintf(primary, sizeof primary, "%s / %s", used_s, tot_s);
            cui_text(ui, primary, .font = CUI_FONT_MEDIUM, .size = 13,
                     .tabular = true, .nowrap = true, .width = CUI_FILL);

            if (s->memory.primary_type[0] && s->memory.primary_speed_mts > 0) {
                snprintf(sub, sizeof sub, "%s · %u MT/s · %u/%u slots",
                         s->memory.primary_type, (unsigned)s->memory.primary_speed_mts,
                         (unsigned)s->memory.used_slots, (unsigned)s->memory.total_slots);
            } else if (s->memory.installed_bytes > 0) {
                char inst_s[32];
                sysinfo_format_bytes(s->memory.installed_bytes, inst_s, sizeof inst_s);
                snprintf(sub, sizeof sub, "%s installed", inst_s);
            } else {
                snprintf(sub, sizeof sub, "Physical RAM");
            }
            cui_text(ui, sub, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                     .nowrap = true, .width = CUI_FILL);
            cui_spacer(ui);
            cui_progress(ui, mem_pct / 100.0f, .tone = load_tone(mem_pct), .height = 6.0f, .width = CUI_FILL);
        }
    }

    /* Optional compact PawnIO prompt only when sensors are missing and PawnIO needs install/admin */
    {
        size_t total_sensors = 1 + (s->gpu_count < SYSINFO_MAX_GPU_TEMPS ? s->gpu_count : SYSINFO_MAX_GPU_TEMPS);
        int active_sensors = 0;
        if (sysinfo_resolve_cpu_temp(s, t, NULL)) active_sensors++;
        for (size_t gi = 0; gi < s->gpu_count && gi < SYSINFO_MAX_GPU_TEMPS; ++gi) {
            if (sysinfo_resolve_gpu_temp(s, t, gi, NULL)) active_sensors++;
        }

        if (active_sensors < (int)total_sensors &&
            (page->status.pawnio_status == SYSINFO_PAWNIO_NOT_INSTALLED ||
             page->status.pawnio_status == SYSINFO_PAWNIO_NEEDS_ADMIN)) {
            bool wide_banner = avail_w >= 680.0f;
            if (page->status.pawnio_status == SYSINFO_PAWNIO_NOT_INSTALLED) {
                const char *inst_lbl = page->status.pawnio_installing ? "Installing…###si-pio-inst" : "Install PawnIO###si-pio-inst";
                bool do_install = false;
                bool do_open_web = false;
                draw_pawnio_banner(ui, wide_banner, CUI_COLOR_INFO,
                                   "Install the WHQL-signed PawnIO driver to read live CPU/GPU temperatures directly.",
                                   inst_lbl, CUI_ICON_DOWNLOAD, page->status.pawnio_installing,
                                   "pawnio.eu##si-pio-web", CUI_ICON_EXTERNAL_LINK,
                                   &do_install, &do_open_web);
                if (do_install) {
                    page->pawnio_auto_install_triggered = true;
                    if (chrome && !chrome->settings.sysinfo.pawnio_auto_install_attempted) {
                        chrome->settings.sysinfo.pawnio_auto_install_attempted = true;
                        chrome->settings_dirty = true;
                    }
                    sysinfo_service_request_install_pawnio(page->service);
                    notify_ui(chrome, ui, "Installing PawnIO driver via WinGet…", CUI_TONE_INFO);
                }
                if (do_open_web) {
                    cui_app_open_url("https://pawnio.eu/");
                }
            } else {
                bool do_elevate = false;
                draw_pawnio_banner(ui, wide_banner, CUI_COLOR_WARNING,
                                   "PawnIO is installed, but Administrator privileges are required to read hardware thermal sensors.",
                                   "Restart as Administrator##si-pio-elev", CUI_ICON_SHIELD, false,
                                   NULL, NULL, &do_elevate, NULL);
                if (do_elevate) {
                    app_chrome_relaunch_as_admin(chrome, ui, "system-info");
                }
            }
        }
    }

    /* 2. Bottom 2-Column Section: Graphics + Storage Volumes (left) + Platform & Network (right) */
    int mid_cols = avail_w >= 620.0f ? 2 : 1;
    cui_box(ui, .dir = CUI_GRID, .columns = mid_cols, .gap = 10) {
        /* Left: Graphics + Storage Volumes stacked (natural heights) */
        cui_column(ui, .width = CUI_FILL, .gap = 10) {
        cui_card(ui, .pad = 14, .gap = 6) {
            const sysinfo_display *disp = s->display_count > 0 ? &s->displays[0] : NULL;
            char disp_line[96] = "No active display";
            if (disp) {
                if (s->display_count > 1) {
                    snprintf(disp_line, sizeof disp_line, "%ux%u @ %u Hz (+%zu more)",
                             (unsigned)disp->width, (unsigned)disp->height,
                             (unsigned)disp->refresh_hz, s->display_count - 1);
                } else {
                    snprintf(disp_line, sizeof disp_line, "%ux%u @ %u Hz (%u%%)",
                             (unsigned)disp->width, (unsigned)disp->height,
                             (unsigned)disp->refresh_hz, (unsigned)disp->scale_percent);
                }
            }

            if (s->gpu_count <= 1) {
                const sysinfo_gpu *gpu = s->gpu_count > 0 ? &s->gpus[0] : NULL;
                float gpu0_temp = 0.0f;
                bool has_gpu0_temp = gpu && sysinfo_resolve_gpu_temp(s, t, 0, &gpu0_temp);
                char gtemp_buf[24], line2[96];
                sysinfo_format_temp_c(gpu0_temp, has_gpu0_temp, gtemp_buf, sizeof gtemp_buf);
                format_gpu_meta(gpu, line2, sizeof line2, "—", "dedicated VRAM");

                cui_row(ui, .width = CUI_FILL, .gap = 5, .align = CUI_ALIGN_CENTER) {
                    cui_icon(ui, CUI_ICON_MONITOR, 15, CUI_COLOR_TEXT_SECONDARY);
                    cui_text(ui, "Graphics", .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                    cui_spacer(ui);
                    if (gpu) {
                        cui_badge(ui, gtemp_buf, .tone = temp_tone(gpu0_temp, has_gpu0_temp), .size = CUI_SIZE_SM);
                        if (gpu->vendor[0]) {
                            cui_badge(ui, gpu->vendor, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                        }
                    }
                }
                cui_text(ui, gpu ? or_dash(gpu->name) : "No display adapter",
                         .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true, .width = CUI_FILL);
                cui_text(ui, line2, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                         .nowrap = true, .width = CUI_FILL);
                cui_text(ui, disp_line, .size = 11, .color = CUI_COLOR_TEXT_SECONDARY,
                         .tabular = true, .nowrap = true, .width = CUI_FILL);
            } else {
                char gpu_cnt[32];
                snprintf(gpu_cnt, sizeof gpu_cnt, "%zu GPUs", s->gpu_count);
                draw_card_header(ui, CUI_ICON_MONITOR, "Graphics", gpu_cnt, CUI_TONE_NEUTRAL, false);
                cui_separator(ui);

                size_t shown_gpus = s->gpu_count < SYSINFO_MAX_GPU_TEMPS ? s->gpu_count : SYSINFO_MAX_GPU_TEMPS;
                for (size_t gi = 0; gi < shown_gpus; ++gi) {
                    const sysinfo_gpu *g = &s->gpus[gi];
                    float gt = 0.0f;
                    bool has_gt = sysinfo_resolve_gpu_temp(s, t, gi, &gt);
                    char tb[24], meta[96];
                    sysinfo_format_temp_c(gt, has_gt, tb, sizeof tb);
                    format_gpu_meta(g, meta, sizeof meta, "—", "dedicated VRAM");

                    if (gi > 0) cui_separator(ui);
                    cui_push_id_int(ui, (int)gi);
                    cui_column(ui, .width = CUI_FILL, .gap = 3) {
                        cui_row(ui, .width = CUI_FILL, .gap = 5, .align = CUI_ALIGN_CENTER) {
                            cui_text(ui, or_dash(g->name), .font = CUI_FONT_MEDIUM, .size = 12,
                                     .nowrap = true, .width = CUI_FILL);
                            cui_badge(ui, tb, .tone = temp_tone(gt, has_gt), .size = CUI_SIZE_SM);
                            if (g->vendor[0]) {
                                cui_badge(ui, g->vendor, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            }
                        }
                        cui_text(ui, meta, .size = 11, .color = CUI_COLOR_TEXT_MUTED,
                                 .nowrap = true, .width = CUI_FILL);
                    }
                    cui_pop_id(ui);
                }

                cui_separator(ui);
                cui_text(ui, disp_line, .size = 11, .color = CUI_COLOR_TEXT_SECONDARY,
                         .tabular = true, .nowrap = true, .width = CUI_FILL);
            }
        }

        cui_card(ui, .pad = 14, .gap = 10) {
            char vol_cnt[32];
            snprintf(vol_cnt, sizeof vol_cnt, "%zu volume%s", s->volume_count, s->volume_count == 1 ? "" : "s");
            draw_card_header(ui, CUI_ICON_DATABASE, "Storage Volumes", vol_cnt, CUI_TONE_NEUTRAL, false);
            cui_separator(ui);

            if (s->volume_count == 0) {
                cui_muted(ui, "No mounted volumes detected.");
            } else {
                for (size_t i = 0; i < s->volume_count; ++i) {
                    const sysinfo_volume *v = &s->volumes[i];
                    char used_s[32], tot_s[32], free_s[32], cap_line[96], free_line[96];
                    sysinfo_format_bytes(v->used_bytes, used_s, sizeof used_s);
                    sysinfo_format_bytes(v->total_bytes, tot_s, sizeof tot_s);
                    sysinfo_format_bytes(v->free_bytes, free_s, sizeof free_s);
                    snprintf(cap_line, sizeof cap_line, "%s / %s", used_s, tot_s);
                    snprintf(free_line, sizeof free_line, "%s free (%.0f%% used)", free_s, (double)v->used_percent);

                    float dt = 0.0f;
                    bool has_dt = sysinfo_resolve_disk_temp(s, t, v->disk_index, &dt);

                    cui_push_id_int(ui, (int)i);
                    cui_column(ui, .width = CUI_FILL, .gap = 4) {
                        cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                            cui_badge(ui, v->root_path,
                                      .tone = v->is_system_drive ? CUI_TONE_ACCENT : CUI_TONE_NEUTRAL,
                                      .size = CUI_SIZE_SM);
                            cui_text(ui, v->label[0] ? v->label : "Local Disk",
                                     .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true, .width = CUI_FILL);
                            if (v->filesystem[0]) {
                                cui_text(ui, v->filesystem, .font = CUI_FONT_MONO, .size = 10.5f,
                                         .color = CUI_COLOR_TEXT_MUTED);
                            }
                            cui_text(ui, cap_line, .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY,
                                     .tabular = true, .nowrap = true);
                            if (has_dt) {
                                char dt_buf[24];
                                sysinfo_format_temp_c(dt, true, dt_buf, sizeof dt_buf);
                                cui_badge(ui, dt_buf, .tone = disk_temp_tone(dt, true), .size = CUI_SIZE_SM);
                            }
                        }
                        cui_progress(ui, v->used_percent / 100.0f,
                                     .tone = storage_tone(v->used_percent), .height = 6.0f, .width = CUI_FILL);
                        cui_text(ui, free_line, .size = 11, .color = CUI_COLOR_TEXT_MUTED, .tabular = true);
                    }
                    cui_pop_id(ui);
                }
            }
        }
        }

        /* Right: System & Network + Power & Battery stacked (balanced with left column) */
        cui_column(ui, .width = CUI_FILL, .gap = 10) {
        cui_card(ui, .pad = 14, .gap = 4) {
            draw_card_header(ui, CUI_ICON_SERVER, "System & Network",
                             s->os.is_admin ? "Admin" : "Standard",
                             s->os.is_admin ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                             s->os.is_admin);
            cui_separator(ui);

            char os_line[160];
            if (s->os.display_version[0]) {
                snprintf(os_line, sizeof os_line, "%s %s", or_dash(s->os.product_name), s->os.display_version);
            } else {
                snprintf(os_line, sizeof os_line, "%s", or_dash(s->os.product_name));
            }
            char build_line[96];
            snprintf(build_line, sizeof build_line, "%s · %s",
                     or_dash(s->os.build_number), s->cpu.architecture[0] ? s->cpu.architecture : "x64");
            draw_ov_row(ui, "OS", os_line, false);
            draw_ov_row(ui, "Build", build_line, true);
            if (s->os.install_date[0]) {
                draw_ov_row(ui, "Installed", s->os.install_date, true);
            }
            if (s->os.has_oem_key && s->os.oem_product_key[0]) {
                char masked[36];
                sysinfo_mask_product_key(s->os.oem_product_key, masked, sizeof masked);
                const char *shown_key = page->oem_key_revealed ? s->os.oem_product_key : masked;
                cui_push_id(ui, "sysinfo-oem-key");
                cui_row(ui, .width = CUI_FILL, .min_height = 24.0f, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    cui_text(ui, "OEM Key", .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY,
                             .width = CUI_PX(76), .nowrap = true);
                    cui_text(ui, shown_key, .font = CUI_FONT_MONO, .size = 11.0f,
                             .color = CUI_COLOR_FOREGROUND, .nowrap = true, .width = CUI_FILL);
                    if (cui_icon_button(ui, page->oem_key_revealed ? CUI_ICON_EYE_OFF : CUI_ICON_EYE,
                                        .size = CUI_SIZE_SM,
                                        .tooltip = page->oem_key_revealed
                                            ? "Hide OEM product key"
                                            : "Reveal OEM product key (ACPI MSDM)")) {
                        page->oem_key_revealed = !page->oem_key_revealed;
                    }
                    if (cui_icon_button(ui, CUI_ICON_COPY, .size = CUI_SIZE_SM,
                                        .tooltip = "Copy OEM product key")) {
                        copy_with_toast(ui, chrome, s->os.oem_product_key, "OEM product key");
                    }
                }
                cui_pop_id(ui);
            }
            {
                bool has_fw = s->os.firmware_type[0] != '\0';
                bool has_sb = s->os.secure_boot_state >= 0;
                bool has_tpm = s->os.tpm_version[0] && strcmp(s->os.tpm_version, "Not detected") != 0;
                bool has_hvci = s->os.hvci_enabled >= 0;
                bool has_virt = s->cpu.virtualization_supported;
                if (has_fw || has_sb || has_tpm || has_hvci || has_virt) {
                    cui_row(ui, .width = CUI_FILL, .min_height = 24.0f, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        cui_text(ui, "Security", .size = 11.5f, .color = CUI_COLOR_TEXT_SECONDARY,
                                 .width = CUI_PX(76), .nowrap = true);
                        cui_row(ui, .width = CUI_FILL, .gap = 5, .wrap = true, .align = CUI_ALIGN_CENTER) {
                            if (has_fw) {
                                cui_badge(ui, s->os.firmware_type,
                                          .tone = strcmp(s->os.firmware_type, "UEFI") == 0
                                              ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                                          .size = CUI_SIZE_SM);
                            }
                            if (has_sb) {
                                cui_badge(ui, s->os.secure_boot_state ? "Secure Boot" : "Secure Boot Off",
                                          .tone = secure_boot_tone(s->os.secure_boot_state),
                                          .dot = true, .size = CUI_SIZE_SM);
                            }
                            if (has_tpm) {
                                cui_badge(ui, s->os.tpm_version, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            }
                            if (has_hvci) {
                                cui_badge(ui, s->os.hvci_enabled ? "HVCI" : "HVCI Off",
                                          .tone = s->os.hvci_enabled ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                                          .size = CUI_SIZE_SM);
                            }
                            if (has_virt) {
                                const char *vlbl = sysinfo_str_contains_ci(s->cpu.vendor, "AMD")
                                    ? "AMD-V"
                                    : (sysinfo_str_contains_ci(s->cpu.vendor, "Intel") ? "VT-x" : "Virt");
                                cui_badge(ui, vlbl, .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
                            }
                        }
                    }
                }
            }

            char sys_str[192] = "";
            if (s->board.system_manufacturer[0] && s->board.system_product[0]) {
                snprintf(sys_str, sizeof sys_str, "%s %s", s->board.system_manufacturer, s->board.system_product);
            } else if (s->board.system_product[0]) {
                snprintf(sys_str, sizeof sys_str, "%s", s->board.system_product);
            } else if (s->board.system_manufacturer[0]) {
                snprintf(sys_str, sizeof sys_str, "%s", s->board.system_manufacturer);
            }
            draw_ov_row(ui, "Device", sys_str, false);
            {
                char up_s[48];
                sysinfo_format_uptime(uptime, up_s, sizeof up_s);
                draw_ov_row(ui, "Uptime", up_s, false);
            }

            cui_separator(ui);
            {
                char host_user[192];
                if (s->os.computer_name[0] && s->os.user_name[0]) {
                    snprintf(host_user, sizeof host_user, "%s · %s", s->os.computer_name, s->os.user_name);
                } else {
                    snprintf(host_user, sizeof host_user, "%s",
                             s->os.computer_name[0] ? s->os.computer_name : or_dash(s->os.user_name));
                }
                draw_ov_row(ui, "Host", host_user, false);
            }

            const sysinfo_net_adapter *primary_net = NULL;
            for (size_t i = 0; i < s->adapter_count; ++i) {
                if (s->adapters[i].is_up && !s->adapters[i].is_virtual && s->adapters[i].ipv4[0]) {
                    primary_net = &s->adapters[i];
                    break;
                }
            }
            if (!primary_net) {
                for (size_t i = 0; i < s->adapter_count; ++i) {
                    if (s->adapters[i].is_up && s->adapters[i].ipv4[0]) {
                        primary_net = &s->adapters[i];
                        break;
                    }
                }
            }

            if (primary_net) {
                char net_name[192], spd[32];
                sysinfo_format_link_speed(primary_net->link_speed_bps, spd, sizeof spd);
                if (sysinfo_str_contains_ci(primary_net->friendly_name, primary_net->adapter_type)) {
                    snprintf(net_name, sizeof net_name, "%s · %s", primary_net->friendly_name, spd);
                } else {
                    snprintf(net_name, sizeof net_name, "%s (%s · %s)",
                             primary_net->friendly_name, primary_net->adapter_type, spd);
                }
                draw_ov_row(ui, "Network", net_name, false);
                draw_ov_row(ui, "IPv4", primary_net->ipv4, true);
                if (primary_net->gateway[0]) {
                    draw_ov_row(ui, "Gateway", primary_net->gateway, true);
                }
                if (primary_net->dns_servers[0]) {
                    draw_ov_row(ui, "DNS", primary_net->dns_servers, true);
                }
                if (primary_net->mac_address[0]) {
                    draw_ov_row(ui, "MAC", primary_net->mac_address, true);
                }
            } else {
                draw_ov_row(ui, "Network", "Offline", false);
            }
        }

        /* Power & Battery Card */
        cui_card(ui, .pad = 14, .gap = 6) {
            int bp = (t->valid && t->battery_percent >= 0) ? t->battery_percent : s->power.battery_percent;
            char pwr_badge[40] = "AC Power";
            cui_tone pwr_tone = CUI_TONE_NEUTRAL;
            if (s->power.has_battery_health) {
                snprintf(pwr_badge, sizeof pwr_badge, "%.0f%% Health", (double)s->power.health_percent);
                pwr_tone = battery_health_tone(s->power.health_percent);
            } else if (s->power.has_battery && bp >= 0) {
                snprintf(pwr_badge, sizeof pwr_badge, "%d%%", bp);
                pwr_tone = s->power.is_charging ? CUI_TONE_SUCCESS : CUI_TONE_INFO;
            }
            draw_card_header(ui, s->power.has_battery ? CUI_ICON_BATTERY : CUI_ICON_ZAP,
                             "Power & Battery", pwr_badge, pwr_tone, s->power.has_battery_health);
            cui_separator(ui);

            draw_ov_row(ui, "Plan", s->power.power_plan, false);
            if (s->power.has_battery && bp >= 0) {
                char status_line[96];
                snprintf(status_line, sizeof status_line, "%d%% · %s", bp, or_dash(s->power.status_text));
                draw_ov_row(ui, "Charge", status_line, false);
                cui_progress(ui, (float)bp / 100.0f,
                             .tone = bp <= 15 ? CUI_TONE_DANGER
                                   : (bp <= 30 ? CUI_TONE_WARNING : CUI_TONE_SUCCESS),
                             .height = 5.0f, .width = CUI_FILL);
            } else {
                draw_ov_row(ui, "Source", s->power.status_text[0] ? s->power.status_text : "AC Power", false);
            }

            if (s->power.has_battery_health) {
                cui_separator(ui);
                if (s->power.battery_name[0] || s->power.battery_chemistry[0]) {
                    char binfo[140];
                    if (s->power.battery_name[0] && s->power.battery_chemistry[0]) {
                        snprintf(binfo, sizeof binfo, "%s · %s",
                                 s->power.battery_name, s->power.battery_chemistry);
                    } else if (s->power.battery_name[0]) {
                        snprintf(binfo, sizeof binfo, "%s", s->power.battery_name);
                    } else {
                        snprintf(binfo, sizeof binfo, "%s", s->power.battery_chemistry);
                    }
                    draw_ov_row(ui, "Battery", binfo, false);
                }

                char cap_design[48], cap_full[48], health_line[64], cycles_line[32];
                sysinfo_format_battery_capacity_mwh(s->power.design_capacity_mwh, cap_design, sizeof cap_design);
                sysinfo_format_battery_capacity_mwh(s->power.full_charge_capacity_mwh, cap_full, sizeof cap_full);
                sysinfo_format_battery_health_text(&s->power, health_line, sizeof health_line);
                if (s->power.cycle_count > 0) {
                    snprintf(cycles_line, sizeof cycles_line, "%u cycles", (unsigned)s->power.cycle_count);
                } else {
                    snprintf(cycles_line, sizeof cycles_line, "—");
                }

                draw_ov_row(ui, "Health", health_line, false);
                cui_progress(ui, s->power.health_percent / 100.0f,
                             .tone = battery_health_tone(s->power.health_percent),
                             .height = 5.0f, .width = CUI_FILL);
                draw_ov_row(ui, "Design", cap_design, true);
                draw_ov_row(ui, "Full Cap", cap_full, true);
                draw_ov_row(ui, "Cycles", cycles_line, true);
            } else if (s->power.has_battery) {
                cui_text(ui, "Detailed battery capacity & cycle telemetry unavailable from firmware.",
                         .size = 11, .color = CUI_COLOR_TEXT_MUTED);
            }
        }
        }
    }

    /* 3. Full-Width Hardware Specs List Card (with icons & RAM DIMM slots) */
    cui_card(ui, .pad = 14, .gap = 4) {
        bool show_detail = avail_w >= 540.0f;
        draw_card_header(ui, CUI_ICON_LIST, "Hardware Specs", NULL, CUI_TONE_NEUTRAL, false);
        cui_separator(ui);

        bool first_row = true;

        /* Processor */
        {
            char det[128], clk[32], l3[32];
            sysinfo_format_freq_mhz(s->cpu.max_mhz ? s->cpu.max_mhz : cur_mhz, clk, sizeof clk);
            if (s->cpu.l3_bytes > 0) {
                sysinfo_format_bytes(s->cpu.l3_bytes, l3, sizeof l3);
                snprintf(det, sizeof det, "%uC / %uT · %s · %s L3",
                         (unsigned)s->cpu.physical_cores, (unsigned)s->cpu.logical_processors, clk, l3);
            } else {
                snprintf(det, sizeof det, "%uC / %uT · %s",
                         (unsigned)s->cpu.physical_cores, (unsigned)s->cpu.logical_processors, clk);
            }
            draw_hw_spec_row(ui, CUI_ICON_CPU, "Processor", s->cpu.name, det, show_detail, first_row);
            first_row = false;
        }

        /* Memory */
        {
            char pri[128], det[128] = "", sz[32];
            uint64_t ram_bytes = s->memory.installed_bytes ? s->memory.installed_bytes : mem_total;
            sysinfo_format_bytes(ram_bytes, sz, sizeof sz);
            if (s->memory.primary_type[0] && s->memory.primary_speed_mts > 0) {
                snprintf(pri, sizeof pri, "%s %s @ %u MT/s",
                         sz, s->memory.primary_type, (unsigned)s->memory.primary_speed_mts);
            } else if (s->memory.primary_type[0]) {
                snprintf(pri, sizeof pri, "%s %s", sz, s->memory.primary_type);
            } else {
                snprintf(pri, sizeof pri, "%s RAM", sz);
            }
            const char *ff = NULL;
            const char *mfr = NULL;
            for (size_t i = 0; i < s->memory.slot_count; ++i) {
                if (s->memory.slots[i].populated) {
                    if (!ff && s->memory.slots[i].form_factor[0]) ff = s->memory.slots[i].form_factor;
                    if (!mfr && s->memory.slots[i].manufacturer[0]) mfr = s->memory.slots[i].manufacturer;
                }
            }
            if (s->memory.total_slots > 0) {
                if (ff && mfr) {
                    snprintf(det, sizeof det, "%u/%u slots · %s · %s",
                             (unsigned)s->memory.used_slots, (unsigned)s->memory.total_slots, ff, mfr);
                } else if (ff) {
                    snprintf(det, sizeof det, "%u/%u slots · %s",
                             (unsigned)s->memory.used_slots, (unsigned)s->memory.total_slots, ff);
                } else {
                    snprintf(det, sizeof det, "%u/%u slots",
                             (unsigned)s->memory.used_slots, (unsigned)s->memory.total_slots);
                }
            }
            draw_hw_spec_row(ui, CUI_ICON_LAYERS, "Memory", pri, det, show_detail, first_row);

            /* Per-slot DIMM breakdown (populated / empty + part number) */
            if (s->memory.slot_count > 0) {
                cui_column(ui, .width = CUI_FILL, .pad_left = 36, .pad_bottom = 4, .gap = 4) {
                    cui_column(ui, .width = CUI_FILL, .pad_x = 10, .pad_y = 6, .gap = 4, .radius = 6,
                               .bg = CUI_COLOR_SURFACE_MUTED, .border = 1,
                               .border_color = CUI_COLOR_BORDER_SUBTLE) {
                        for (size_t i = 0; i < s->memory.slot_count; ++i) {
                            const sysinfo_ram_slot *sl = &s->memory.slots[i];
                            cui_push_id_int(ui, (int)i);
                            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER) {
                                char slot_lbl[64];
                                if (sl->device_locator[0]) {
                                    snprintf(slot_lbl, sizeof slot_lbl, "%s", sl->device_locator);
                                } else {
                                    snprintf(slot_lbl, sizeof slot_lbl, "Slot %zu", i + 1);
                                }
                                cui_badge(ui, slot_lbl, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                                if (!sl->populated) {
                                    cui_text(ui, "Empty", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED,
                                             .nowrap = true, .width = CUI_FILL);
                                } else {
                                    char cap_s[32], info_s[128], part_s[128] = "";
                                    sysinfo_format_bytes(sl->size_bytes, cap_s, sizeof cap_s);
                                    uint32_t spd = sl->configured_speed_mts ? sl->configured_speed_mts : sl->speed_mts;
                                    if (sl->memory_type[0] && spd > 0 && sl->form_factor[0]) {
                                        snprintf(info_s, sizeof info_s, "%s %s · %u MT/s · %s",
                                                 cap_s, sl->memory_type, (unsigned)spd, sl->form_factor);
                                    } else if (sl->memory_type[0] && spd > 0) {
                                        snprintf(info_s, sizeof info_s, "%s %s · %u MT/s",
                                                 cap_s, sl->memory_type, (unsigned)spd);
                                    } else {
                                        snprintf(info_s, sizeof info_s, "%s %s",
                                                 cap_s, sl->memory_type[0] ? sl->memory_type : "RAM");
                                    }
                                    if (sl->manufacturer[0] && sl->part_number[0]) {
                                        snprintf(part_s, sizeof part_s, "%s · %s", sl->manufacturer, sl->part_number);
                                    } else if (sl->part_number[0]) {
                                        snprintf(part_s, sizeof part_s, "%s", sl->part_number);
                                    } else if (sl->manufacturer[0]) {
                                        snprintf(part_s, sizeof part_s, "%s", sl->manufacturer);
                                    }
                                    cui_text(ui, info_s, .size = 11.5f, .color = CUI_COLOR_FOREGROUND,
                                             .tabular = true, .nowrap = true, .width = CUI_FILL);
                                    if (show_detail && part_s[0]) {
                                        cui_text(ui, part_s, .font = CUI_FONT_MONO, .size = 11.0f,
                                                 .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                                    }
                                }
                            }
                            cui_pop_id(ui);
                        }
                    }
                }
            }
        }

        /* Graphics (each GPU) */
        for (size_t i = 0; i < s->gpu_count; ++i) {
            const sysinfo_gpu *g = &s->gpus[i];
            char cat[32], det[128];
            if (s->gpu_count > 1) snprintf(cat, sizeof cat, "GPU %zu", i + 1);
            else snprintf(cat, sizeof cat, "Graphics");
            format_gpu_meta(g, det, sizeof det, "", "VRAM");
            draw_hw_spec_row(ui, CUI_ICON_MONITOR, cat, g->name, det, show_detail, first_row);
        }

        /* Displays */
        for (size_t i = 0; i < s->display_count; ++i) {
            const sysinfo_display *d = &s->displays[i];
            char cat[32], det[128];
            if (s->display_count > 1) snprintf(cat, sizeof cat, "Display %zu", i + 1);
            else snprintf(cat, sizeof cat, "Display");
            snprintf(det, sizeof det, "%ux%u @ %u Hz · %u%% · %u-bit",
                     (unsigned)d->width, (unsigned)d->height,
                     (unsigned)d->refresh_hz, (unsigned)d->scale_percent, (unsigned)d->bpp);
            draw_hw_spec_row(ui, CUI_ICON_MAXIMIZE_2, cat,
                             d->name[0] ? d->name : d->device_name, det, show_detail, first_row);
        }

        /* Motherboard */
        {
            char mb[192] = "", det[96] = "";
            if (s->board.board_manufacturer[0] && s->board.board_product[0]) {
                snprintf(mb, sizeof mb, "%s %s", s->board.board_manufacturer, s->board.board_product);
            } else if (s->board.board_product[0]) {
                snprintf(mb, sizeof mb, "%s", s->board.board_product);
            } else if (s->board.system_manufacturer[0] && s->board.system_product[0]) {
                snprintf(mb, sizeof mb, "%s %s", s->board.system_manufacturer, s->board.system_product);
            }
            if (s->board.smbios_version[0]) {
                snprintf(det, sizeof det, "SMBIOS %s", s->board.smbios_version);
            } else if (s->board.board_version[0]) {
                snprintf(det, sizeof det, "Rev %s", s->board.board_version);
            }
            draw_hw_spec_row(ui, CUI_ICON_SERVER, "Motherboard", mb, det, show_detail, first_row);
        }

        /* BIOS / Firmware */
        {
            char bios[192] = "", det[96] = "";
            if (s->board.bios_vendor[0] && s->board.bios_version[0]) {
                snprintf(bios, sizeof bios, "%s · %s", s->board.bios_vendor, s->board.bios_version);
            } else if (s->board.bios_version[0]) {
                snprintf(bios, sizeof bios, "%s", s->board.bios_version);
            }
            if (s->os.firmware_type[0] && s->board.bios_date[0]) {
                snprintf(det, sizeof det, "%s · %s", s->os.firmware_type, s->board.bios_date);
            } else if (s->os.firmware_type[0]) {
                snprintf(det, sizeof det, "%s", s->os.firmware_type);
            } else if (s->board.bios_date[0]) {
                snprintf(det, sizeof det, "%s", s->board.bios_date);
            }
            draw_hw_spec_row(ui, CUI_ICON_SQUARE_TERMINAL, "BIOS", bios, det, show_detail, first_row);
        }

        /* Physical Storage Drives */
        for (size_t i = 0; i < s->disk_count; ++i) {
            const sysinfo_disk *d = &s->disks[i];
            char cat[32], cap[32], det[128] = "";
            if (s->disk_count > 1) snprintf(cat, sizeof cat, "Storage %zu", i + 1);
            else snprintf(cat, sizeof cat, "Storage");
            sysinfo_format_bytes_decimal(d->size_bytes, cap, sizeof cap);
            if (d->media_type[0] && d->bus_type[0] &&
                !sysinfo_str_contains_ci(d->media_type, d->bus_type)) {
                snprintf(det, sizeof det, "%s · %s · %s", cap, d->media_type, d->bus_type);
            } else if (d->media_type[0]) {
                snprintf(det, sizeof det, "%s · %s", cap, d->media_type);
            } else if (d->bus_type[0]) {
                snprintf(det, sizeof det, "%s · %s", cap, d->bus_type);
            } else {
                snprintf(det, sizeof det, "%s", cap);
            }
            draw_hw_spec_row(ui, CUI_ICON_DATABASE, cat, d->model, det, show_detail, first_row);
        }

        /* Physical Network Adapters */
        {
            size_t phys_count = 0;
            for (size_t i = 0; i < s->adapter_count; ++i) {
                if (!s->adapters[i].is_virtual) phys_count++;
            }
            size_t shown_net = 0;
            for (size_t i = 0; i < s->adapter_count && shown_net < 4; ++i) {
                const sysinfo_net_adapter *a = &s->adapters[i];
                if (a->is_virtual) continue;
                shown_net++;
                char cat[32], det[128] = "", spd[32];
                if (phys_count > 1) snprintf(cat, sizeof cat, "Network %zu", shown_net);
                else snprintf(cat, sizeof cat, "Network");
                bool is_wifi = sysinfo_str_contains_ci(a->adapter_type, "Wi-Fi") ||
                               sysinfo_str_contains_ci(a->adapter_type, "Wireless");
                if (a->is_up && a->link_speed_bps > 0) {
                    sysinfo_format_link_speed(a->link_speed_bps, spd, sizeof spd);
                    if (a->mac_address[0]) {
                        snprintf(det, sizeof det, "%s · %s · %s", a->adapter_type, spd, a->mac_address);
                    } else {
                        snprintf(det, sizeof det, "%s · %s · Up", a->adapter_type, spd);
                    }
                } else if (a->mac_address[0]) {
                    snprintf(det, sizeof det, "%s · %s · %s",
                             a->adapter_type, a->is_up ? "Up" : "Disconnected", a->mac_address);
                } else {
                    snprintf(det, sizeof det, "%s · %s", a->adapter_type, a->is_up ? "Up" : "Disconnected");
                }
                draw_hw_spec_row(ui, is_wifi ? CUI_ICON_WIFI : CUI_ICON_GLOBE, cat,
                                 a->description[0] ? a->description : a->friendly_name,
                                 det, show_detail, first_row);
            }
        }

        /* Power / Battery */
        if (s->power.has_battery && s->power.battery_percent >= 0) {
            char pri[128], det[128];
            int bp = (t->valid && t->battery_percent >= 0) ? t->battery_percent : s->power.battery_percent;
            snprintf(pri, sizeof pri, "%d%% · %s", bp, or_dash(s->power.status_text));
            if (s->power.has_battery_health) {
                snprintf(det, sizeof det, "%.1f%% health · %s",
                         (double)s->power.health_percent, or_dash(s->power.power_plan));
            } else {
                snprintf(det, sizeof det, "%s", s->power.power_plan);
            }
            draw_hw_spec_row(ui, CUI_ICON_BATTERY, "Battery", pri, det, show_detail, first_row);
        } else if (s->power.power_plan[0]) {
            draw_hw_spec_row(ui, CUI_ICON_ZAP, "Power", s->power.power_plan, "AC Power", show_detail, first_row);
        }
    }
}

/* ---------------- Main System Info Page Entry Point ---------------- */

void sysinfo_page_draw(sysinfo_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;
    float avail_w = content_available_width(ui, narrow);

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Single unified top toolbar: Search + Live toggle + Refresh + Copy + Export */
        bool compact_actions = narrow || avail_w < 680.0f;
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER) {
            cui_search(ui, "sysinfo-search", page->filter, sizeof page->filter,
                       .placeholder = "Search all system specs (e.g. CPU, DDR, NVMe, IP, BIOS, TPM)…",
                       .size = CUI_SIZE_SM, .width = CUI_FILL);
            if (page->focus_search_pending) {
                page->focus_search_pending = false;
                cui_set_focus(ui, cui_make_id(ui, "sysinfo-search"));
            }

            cui_row(ui, .gap = 4, .align = CUI_ALIGN_CENTER) {
                if (cui_icon_button(ui, page->live_monitoring ? CUI_ICON_PAUSE : CUI_ICON_PLAY,
                                    .size = CUI_SIZE_SM,
                                    .selected = page->live_monitoring,
                                    .tooltip = page->live_monitoring
                                        ? "Pause live telemetry updates"
                                        : "Resume live telemetry updates")) {
                    page->live_monitoring = !page->live_monitoring;
                    if (page->live_monitoring && page->service) {
                        sysinfo_service_sample_telemetry(page->service, &page->telemetry);
                        page->last_sample_time = cui_time(ui);
                    }
                }

                if (compact_actions) {
                    if (cui_icon_button(ui, CUI_ICON_REFRESH_CW, .size = CUI_SIZE_SM,
                                        .loading = page->status.busy,
                                        .tooltip = "Rescan hardware, storage, network, and OS")) {
                        sysinfo_service_request_scan(page->service);
                    }
                    if (cui_icon_button(ui, CUI_ICON_COPY, .size = CUI_SIZE_SM,
                                        .disabled = !page->status.loaded,
                                        .tooltip = "Copy system summary to clipboard")) {
                        trigger_copy_summary(page, ui, chrome);
                    }
                    if (cui_icon_button(ui, CUI_ICON_FILE_TEXT, .size = CUI_SIZE_SM,
                                        .disabled = !page->status.loaded,
                                        .tooltip = "Copy Markdown specs table (GitHub / Discord / Reddit)")) {
                        trigger_copy_markdown(page, ui, chrome);
                    }
                    if (cui_icon_button(ui, CUI_ICON_DOWNLOAD, .size = CUI_SIZE_SM,
                                        .disabled = !page->status.loaded,
                                        .tooltip = "Export full system report (TXT / MD / JSON / HTML)")) {
                        sysinfo_page_trigger_export(page, ui, chrome);
                    }
                } else {
                    if (cui_button(ui, "Refresh", .icon = CUI_ICON_REFRESH_CW,
                                   .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                                   .loading = page->status.busy,
                                   .tooltip = "Rescan hardware, storage, network, and OS")) {
                        sysinfo_service_request_scan(page->service);
                    }
                    if (cui_button(ui, "Copy", .icon = CUI_ICON_COPY,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = !page->status.loaded,
                                   .tooltip = "Copy concise hardware & OS summary")) {
                        trigger_copy_summary(page, ui, chrome);
                    }
                    if (cui_button(ui, avail_w >= 820.0f ? "Copy Markdown###si-copy-md" : "Copy MD###si-copy-md",
                                   .icon = CUI_ICON_FILE_TEXT,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = !page->status.loaded,
                                   .tooltip = "Copy Markdown specs table for GitHub, Discord, or Reddit")) {
                        trigger_copy_markdown(page, ui, chrome);
                    }
                    if (cui_button(ui, "Export", .icon = CUI_ICON_DOWNLOAD,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .disabled = !page->status.loaded,
                                   .tooltip = "Export full report as HTML, Text, Markdown, or JSON")) {
                        sysinfo_page_trigger_export(page, ui, chrome);
                    }
                }
            }
        }
        cui_separator(ui);

        /* Scrollable Body */
        if (!page->status.loaded) {
            cui_column(ui, .width = CUI_FILL, .height = CUI_FILL, .gap = 10,
                       .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_CENTER) {
                cui_spinner(ui, 24);
                cui_secondary(ui, "Inspecting system hardware and Windows environment…");
                cui_muted(ui, "Reading CPU topology, SMBIOS memory, GPUs, storage, and network adapters.");
            }
        } else {
            cui_scroll(ui, .id = "sysinfo-scroll", .width = CUI_FILL, .height = CUI_FILL,
                       .pad = narrow ? 14.0f : 20.0f, .gap = 12, .fade_edges = true) {
                if (page->filter[0]) {
                    draw_search_results(page, ui, chrome);
                } else {
                    draw_overview(page, ui, chrome, avail_w);
                }
            }
        }
    }
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_refresh_sysinfo(cui_ctx *ui, void *user) {
    (void)ui;
    sysinfo_page_state *page = user;
    if (page && page->service) {
        page->initial_scan_started = true;
        sysinfo_service_request_scan(page->service);
    }
}

static void ensure_palette_snapshot_loaded(sysinfo_page_state *page) {
    if (!page || page->status.loaded || !page->service) return;
    page->initial_scan_started = true;
    sysinfo_service_scan_sync(page->service);
    sysinfo_service_get_status(page->service, &page->status);
    sysinfo_service_copy_snapshot(page->service, &page->snapshot);
    page->synced_generation = page->status.generation;
}

static void cmd_copy_summary(cui_ctx *ui, void *user) {
    sysinfo_page_state *page = user;
    if (!page) return;
    ensure_palette_snapshot_loaded(page);
    if (page->status.loaded && ui) {
        trigger_copy_summary(page, ui, NULL);
    }
}

static void cmd_copy_markdown(cui_ctx *ui, void *user) {
    sysinfo_page_state *page = user;
    if (!page) return;
    ensure_palette_snapshot_loaded(page);
    if (page->status.loaded && ui) {
        trigger_copy_markdown(page, ui, NULL);
    }
}

static void cmd_export_report(cui_ctx *ui, void *user) {
    sysinfo_page_state *page = user;
    if (!page) return;
    ensure_palette_snapshot_loaded(page);
    if (page->status.loaded && ui) {
        sysinfo_page_trigger_export(page, ui, NULL);
    }
}

static void cmd_toggle_live(cui_ctx *ui, void *user) {
    (void)ui;
    sysinfo_page_state *page = user;
    if (page) page->live_monitoring = !page->live_monitoring;
}

void sysinfo_page_provide_palette_commands(sysinfo_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "System Info: Refresh Hardware & OS Scan",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "System Info",
        .on_trigger = cmd_refresh_sysinfo,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "System Info: Copy Summary to Clipboard",
        .icon = CUI_ICON_COPY,
        .group = "System Info",
        .on_trigger = cmd_copy_summary,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "System Info: Copy Markdown Specs Table",
        .icon = CUI_ICON_FILE_TEXT,
        .group = "System Info",
        .on_trigger = cmd_copy_markdown,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "System Info: Export Report…",
        .icon = CUI_ICON_DOWNLOAD,
        .group = "System Info",
        .on_trigger = cmd_export_report,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "System Info: Toggle Live Monitoring",
        .icon = CUI_ICON_ACTIVITY,
        .group = "System Info",
        .on_trigger = cmd_toggle_live,
        .user = page,
    });
}
