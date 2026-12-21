#include "activation_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Helpers ---------------- */

static cui_tone license_status_tone(activation_license_status st) {
    switch (st) {
    case ACTIVATION_LICENSE_LICENSED:       return CUI_TONE_SUCCESS;
    case ACTIVATION_LICENSE_UNLICENSED:
    case ACTIVATION_LICENSE_NON_GENUINE:    return CUI_TONE_DANGER;
    case ACTIVATION_LICENSE_OOB_GRACE:
    case ACTIVATION_LICENSE_OOT_GRACE:
    case ACTIVATION_LICENSE_NOTIFICATION:
    case ACTIVATION_LICENSE_EXTENDED_GRACE: return CUI_TONE_WARNING;
    default:                                return CUI_TONE_NEUTRAL;
    }
}

static bool is_mono_detail_key(const char *key) {
    if (!key || !key[0]) return false;
    return winkit_str_contains_ci(key, "ID") ||
           winkit_str_contains_ci(key, "PID") ||
           winkit_str_contains_ci(key, "Key") ||
           winkit_str_contains_ci(key, "URL") ||
           winkit_str_contains_ci(key, "version") ||
           winkit_str_contains_ci(key, "IP address");
}

static void open_details_sheet(activation_page_state *page) {
    if (!page) return;
    page->details_open = true;
    if (page->service && !page->status.status_loaded && !page->status.status_busy && !page->screenshot_mode) {
        page->initial_status_started = true;
        activation_service_request_status_scan(page->service);
    }
}

static void trigger_run_script(activation_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !page->service) return;
    page->script_error[0] = '\0';

    if (!page->script_path[0]) {
        /* Prompt to pick a script file if none is entered yet. */
        char chosen[1024] = { 0 };
        if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
                .kind = CUI_FILE_OPEN,
                .title = "Select Local Script",
                .filter_name = "Scripts (*.ps1, *.cmd, *.bat, *.vbs)",
                .filter = "ps1;cmd;bat;vbs",
            }, chosen, sizeof chosen)) {
            snprintf(page->script_path, sizeof page->script_path, "%s", chosen);
        } else {
            snprintf(page->script_error, sizeof page->script_error,
                     "Enter an HTTPS script URL or select a local .ps1, .cmd, .bat, or .vbs script file to run.");
            return;
        }
    }

    char err[160] = { 0 };
    if (!activation_service_run_script(page->service, page->script_path, err, sizeof err)) {
        snprintf(page->script_error, sizeof page->script_error, "%s",
                 err[0] ? err : "Could not start script.");
        if (chrome && ui) {
            app_chrome_notify(chrome, ui, page->script_error, CUI_TONE_DANGER);
        }
    }
}

static void trigger_run_slmgr(activation_page_state *page, const char *label,
                              const char *args, bool refresh_after,
                              cui_ctx *ui, app_chrome *chrome) {
    if (!page || !page->service) return;
    char err[160] = { 0 };
    if (!activation_service_run_slmgr(page->service, label, args, refresh_after, err, sizeof err)) {
        if (chrome && ui) {
            app_chrome_notify(chrome, ui, err[0] ? err : "Could not start command.", CUI_TONE_WARNING);
        }
    }
}

/* ---------------- Service sync ---------------- */

static void sync_service_state(activation_page_state *page, cui_ctx *ui, app_chrome *chrome,
                               bool start_status_if_needed) {
    if (!page || !page->service) return;

    if (start_status_if_needed && !page->initial_status_started && !page->screenshot_mode) {
        page->initial_status_started = true;
        activation_service_request_status_scan(page->service);
    }

    activation_service_get_status(page->service, &page->status);

    if (page->status.status_generation != page->cached_details_gen) {
        activation_service_copy_details(page->service, &page->details);
        page->cached_details_gen = page->status.status_generation;
    }

    /* Discard streaming output bytes so the service ring buffer stays drained. */
    char chunk[4096];
    for (int iter = 0; iter < 16; ++iter) {
        if (activation_service_drain_output(page->service, chunk, sizeof chunk) == 0) break;
    }

    activation_event ev;
    while (activation_service_pop_event(page->service, &ev)) {
        if (chrome && ui) {
            char msg[240];
            cui_tone tone = CUI_TONE_SUCCESS;
            if (ev.kind == ACTIVATION_EVENT_SUCCEEDED) {
                if (ev.detail[0]) {
                    snprintf(msg, sizeof msg, "%s: %s", ev.label, ev.detail);
                } else {
                    snprintf(msg, sizeof msg, "%s completed.", ev.label);
                }
            } else if (ev.kind == ACTIVATION_EVENT_CANCELLED) {
                snprintf(msg, sizeof msg, "%s stopped.", ev.label);
                tone = CUI_TONE_WARNING;
            } else {
                snprintf(msg, sizeof msg, "%s failed: %s",
                         ev.label, ev.error[0] ? ev.error : "Operation failed.");
                tone = CUI_TONE_DANGER;
            }
            app_chrome_notify(chrome, ui, msg, tone);
        }
    }

    if (ui && activation_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.06f);
    }
}

/* ---------------- Lifecycle ---------------- */

void activation_page_init(activation_page_state *page, bool screenshot_mode) {
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;
    snprintf(page->script_path, sizeof page->script_path, "%s", ACTIVATION_DEFAULT_SCRIPT_INPUT);

    page->service = activation_service_create();
    if (page->service) {
        activation_service_get_status(page->service, &page->status);
    }
}

void activation_page_shutdown(activation_page_state *page) {
    if (!page) return;
    if (page->service) {
        activation_service_destroy(page->service);
        page->service = NULL;
    }
}

void activation_page_tick_background(activation_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome, false);
}

void activation_page_focus_search(activation_page_state *page) {
    if (page) page->focus_script_pending = true;
}

const char *activation_page_sidebar_badge(activation_page_state *page) {
    if (!page) return NULL;
    if (page->status.script_running) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "Run");
        return page->badge_buf;
    }
    return NULL;
}

/* ---------------- Sub-sections ---------------- */

static void draw_license_card(activation_page_state *page, cui_ctx *ui,
                              app_chrome *chrome, bool narrow) {
    const activation_status_info *lic = &page->status.license;
    bool busy = page->status.script_running;

    cui_card(ui, .pad = 12, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_icon(ui, CUI_ICON_KEY_ROUND, 16, CUI_COLOR_ACCENT);
            cui_text(ui, "Windows License Status", .font = CUI_FONT_MEDIUM, .size = 13.5f);

            if (page->status.status_busy) {
                cui_spinner(ui, 13);
                cui_text(ui, "Checking…", .size = 12, .color = CUI_COLOR_TEXT_MUTED);
            } else if (lic->found) {
                const char *st_lbl = lic->status_text[0]
                    ? lic->status_text
                    : activation_license_status_label(lic->status);
                cui_badge(ui, st_lbl, .tone = license_status_tone(lic->status),
                          .dot = true, .size = CUI_SIZE_SM);
            } else if (page->status.status_loaded) {
                cui_badge(ui, "Unavailable", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
            }

            cui_spacer(ui);

            if (cui_button(ui, narrow ? "Details" : "Detailed Info",
                           .icon = CUI_ICON_INFO,
                           .variant = page->details_open ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                           .size = CUI_SIZE_SM, .selected = page->details_open,
                           .tooltip = "Inspect detailed Windows license information (slmgr /dlv)")) {
                if (page->details_open) {
                    page->details_open = false;
                } else {
                    open_details_sheet(page);
                }
            }

            if (cui_button(ui, "Activate",
                           .icon = CUI_ICON_BADGE_CHECK,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                           .disabled = busy,
                           .tooltip = "Attempt online activation with the installed product key (slmgr /ato)")) {
                trigger_run_slmgr(page, "Activate Windows (slmgr /ato)", "/ato", true, ui, chrome);
            }

            if (cui_button(ui, "Product Key",
                           .icon = CUI_ICON_KEY_ROUND,
                           .variant = page->key_panel_open ? CUI_BUTTON_SECONDARY : CUI_BUTTON_GHOST,
                           .size = CUI_SIZE_SM, .selected = page->key_panel_open,
                           .tooltip = "Install a genuine 25-character Windows product key")) {
                page->key_panel_open = !page->key_panel_open;
                page->product_key_error[0] = '\0';
            }
        }

        if (lic->found) {
            cui_row(ui, .width = CUI_FILL, .gap = 16, .wrap = true, .align = CUI_ALIGN_CENTER) {
                if (lic->product_name[0]) {
                    cui_row(ui, .gap = 5, .align = CUI_ALIGN_CENTER) {
                        cui_text(ui, "Edition:", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                        cui_text(ui, lic->product_name, .font = CUI_FONT_MEDIUM, .size = 12);
                    }
                }
                if (lic->channel[0]) {
                    cui_row(ui, .gap = 5, .align = CUI_ALIGN_CENTER) {
                        cui_text(ui, "Channel:", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                        cui_badge(ui, lic->channel, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                    }
                }
                if (lic->partial_key[0]) {
                    char key_mask[32];
                    snprintf(key_mask, sizeof key_mask, "XXXXX-%s", lic->partial_key);
                    cui_row(ui, .gap = 5, .align = CUI_ALIGN_CENTER) {
                        cui_text(ui, "Partial Key:", .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                        cui_text(ui, key_mask, .font = CUI_FONT_MONO, .size = 11.5f);
                    }
                }
            }
            if (lic->expiration_text[0]) {
                cui_text(ui, lic->expiration_text, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY);
            }
        } else if (page->status.status_loaded && lic->error[0]) {
            cui_text(ui, lic->error, .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        } else if (!page->status.status_busy) {
            cui_text(ui, "Click Refresh to inspect Windows Software Licensing status.",
                     .size = 12, .color = CUI_COLOR_TEXT_MUTED);
        }

        if (lic->has_oem_key && lic->oem_product_key[0]) {
            char masked[36];
            if (!activation_mask_product_key(lic->oem_product_key, masked, sizeof masked)) {
                snprintf(masked, sizeof masked, "XXXXX-XXXXX-XXXXX-XXXXX-XXXXX");
            }
            const char *shown_key = page->oem_key_revealed ? lic->oem_product_key : masked;
            bool is_unlicensed = page->status.status_loaded &&
                                 lic->status != ACTIVATION_LICENSE_LICENSED;

            cui_separator(ui);
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_icon(ui, CUI_ICON_CPU, 14, CUI_COLOR_TEXT_SECONDARY);
                cui_text(ui, "OEM Motherboard Key (ACPI MSDM):", .size = 11.5f,
                         .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                cui_text(ui, shown_key, .font = CUI_FONT_MONO, .size = 11.5f,
                         .selectable = page->oem_key_revealed, .nowrap = true);
                cui_spacer(ui);

                if (cui_button(ui, page->oem_key_revealed ? "Hide###act-oem-vis" : "Reveal###act-oem-vis",
                               .icon = page->oem_key_revealed ? CUI_ICON_EYE_OFF : CUI_ICON_EYE,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .tooltip = page->oem_key_revealed
                                   ? "Hide embedded OEM product key"
                                   : "Reveal embedded OEM product key")) {
                    page->oem_key_revealed = !page->oem_key_revealed;
                }

                if (cui_button(ui, "Copy Key###act-oem-copy",
                               .icon = CUI_ICON_COPY,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .tooltip = "Copy embedded OEM product key to clipboard")) {
                    cui_clipboard_set(ui, lic->oem_product_key);
                    if (chrome) {
                        app_chrome_notify(chrome, ui, "OEM product key copied to clipboard.",
                                          CUI_TONE_SUCCESS);
                    }
                }

                if (is_unlicensed) {
                    if (cui_button(ui, "Install This OEM Key###act-oem-install",
                                   .icon = CUI_ICON_CHECK,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .disabled = busy || !page->status.is_admin,
                                   .tooltip = page->status.is_admin
                                       ? "Install motherboard OEM key via slmgr /ipk"
                                       : "Restart WinKit as Administrator to install a product key")) {
                        char norm[32];
                        if (activation_validate_product_key(lic->oem_product_key, norm, sizeof norm)) {
                            char args[64];
                            snprintf(args, sizeof args, "/ipk %s", norm);
                            trigger_run_slmgr(page, "Install OEM Product Key (slmgr /ipk)",
                                              args, true, ui, chrome);
                        }
                    }
                }
            }
        }

        if (page->key_panel_open) {
            cui_separator(ui);
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 180.0f : 280.0f) {
                    int flags = cui_input(ui, "activation-product-key",
                                          page->product_key, sizeof page->product_key,
                                          .placeholder = "XXXXX-XXXXX-XXXXX-XXXXX-XXXXX",
                                          .icon = CUI_ICON_KEY_ROUND,
                                          .clearable = true,
                                          .error = page->product_key_error[0] ? page->product_key_error : NULL,
                                          .width = CUI_FILL);
                    if (flags & CUI_CHANGED) {
                        page->product_key_error[0] = '\0';
                    }
                    if ((flags & CUI_SUBMITTED) && !busy && page->status.is_admin) {
                        char norm[32];
                        if (activation_validate_product_key(page->product_key, norm, sizeof norm)) {
                            char args[64];
                            snprintf(args, sizeof args, "/ipk %s", norm);
                            trigger_run_slmgr(page, "Install Product Key (slmgr /ipk)", args, true, ui, chrome);
                        } else {
                            snprintf(page->product_key_error, sizeof page->product_key_error,
                                     "Enter a valid 25-character Windows product key.");
                        }
                    }
                }

                if (!page->status.is_admin) {
                    if (cui_button(ui, "Elevate to Install", .icon = CUI_ICON_SHIELD,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM)) {
                        app_chrome_relaunch_as_admin(chrome, ui, "activation");
                    }
                } else {
                    if (cui_button(ui, "Install Key", .icon = CUI_ICON_CHECK,
                                   .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_SM,
                                   .disabled = busy)) {
                        char norm[32];
                        if (activation_validate_product_key(page->product_key, norm, sizeof norm)) {
                            page->product_key_error[0] = '\0';
                            char args[64];
                            snprintf(args, sizeof args, "/ipk %s", norm);
                            trigger_run_slmgr(page, "Install Product Key (slmgr /ipk)", args, true, ui, chrome);
                        } else {
                            snprintf(page->product_key_error, sizeof page->product_key_error,
                                     "Enter a valid 25-character Windows product key.");
                        }
                    }
                }
            }
        }
    }
}

static void draw_script_runner_card(activation_page_state *page, cui_ctx *ui,
                                    app_chrome *chrome, bool narrow) {
    bool running = page->status.script_running;
    activation_script_kind kind = activation_detect_script_kind(page->script_path);

    cui_card(ui, .pad = 12, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_icon(ui, CUI_ICON_CODE, 16, CUI_COLOR_ACCENT);
            cui_text(ui, "Script Runner", .font = CUI_FONT_MEDIUM, .size = 13.5f);
            if (kind != ACTIVATION_SCRIPT_NONE) {
                cui_badge(ui, activation_script_kind_label(kind),
                          .tone = CUI_TONE_INFO, .size = CUI_SIZE_SM);
            }
            cui_spacer(ui);
            if (page->status.is_admin) {
                cui_badge(ui, "Admin", .icon = CUI_ICON_SHIELD,
                          .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
            } else {
                cui_badge(ui, "Standard", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                if (cui_button(ui, "Elevate", .icon = CUI_ICON_SHIELD,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .tooltip = "Restart WinKit as Administrator for elevated scripts")) {
                    app_chrome_relaunch_as_admin(chrome, ui, "activation");
                }
            }
        }

        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
            cui_box(ui, .width = CUI_FILL, .min_width = narrow ? 180.0f : 260.0f) {
                int flags = cui_input(ui, "activation-script-path",
                                      page->script_path, sizeof page->script_path,
                                      .placeholder = "HTTPS script URL or local script (.ps1, .cmd, .bat, .vbs)…",
                                      .icon = (kind == ACTIVATION_SCRIPT_URL) ? CUI_ICON_GLOBE : CUI_ICON_FILE_TEXT,
                                      .clearable = true,
                                      .disabled = running,
                                      .error = page->script_error[0] ? page->script_error : NULL,
                                      .width = CUI_FILL);
                if (page->focus_script_pending) {
                    cui_set_focus(ui, cui_last_id(ui));
                    page->focus_script_pending = false;
                }
                if (flags & CUI_CHANGED) {
                    page->script_error[0] = '\0';
                }
                if ((flags & CUI_SUBMITTED) && !running) {
                    trigger_run_script(page, ui, chrome);
                }
            }

            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (cui_button(ui, "Browse…", .icon = CUI_ICON_FOLDER_OPEN,
                               .variant = CUI_BUTTON_SECONDARY,
                               .disabled = running,
                               .tooltip = "Choose a local .ps1, .cmd, .bat, or .vbs script")) {
                    char chosen[1024] = { 0 };
                    if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
                            .kind = CUI_FILE_OPEN,
                            .title = "Select Local Script",
                            .filter_name = "Scripts (*.ps1, *.cmd, *.bat, *.vbs)",
                            .filter = "ps1;cmd;bat;vbs",
                        }, chosen, sizeof chosen)) {
                        snprintf(page->script_path, sizeof page->script_path, "%s", chosen);
                        page->script_error[0] = '\0';
                    }
                }

                if (running) {
                    if (cui_button(ui, "Stop", .icon = CUI_ICON_SQUARE,
                                   .variant = CUI_BUTTON_DANGER,
                                   .disabled = page->status.script_cancelling,
                                   .tooltip = "Stop the running script process")) {
                        activation_service_cancel(page->service);
                    }
                } else {
                    if (cui_button(ui, "Run Script", .icon = CUI_ICON_PLAY,
                                   .variant = CUI_BUTTON_PRIMARY,
                                   .tooltip = "Run the entered HTTPS script URL or local script in the background")) {
                        trigger_run_script(page, ui, chrome);
                    }
                }
            }
        }

        if (!running && page->status.has_exit_code) {
            cui_separator(ui);
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (page->status.last_cancelled) {
                    cui_badge(ui, "Stopped", .tone = CUI_TONE_WARNING, .size = CUI_SIZE_SM);
                } else if (page->status.last_exit_code == 0) {
                    cui_badge(ui, "Completed", .tone = CUI_TONE_SUCCESS, .size = CUI_SIZE_SM);
                } else {
                    char code_lbl[32];
                    snprintf(code_lbl, sizeof code_lbl, "Exit %d", page->status.last_exit_code);
                    cui_badge(ui, code_lbl, .tone = CUI_TONE_DANGER, .size = CUI_SIZE_SM);
                }

                char summary[340];
                if (page->status.last_label[0] && page->status.last_message[0]) {
                    snprintf(summary, sizeof summary, "%s — %s",
                             page->status.last_label, page->status.last_message);
                } else if (page->status.last_message[0]) {
                    snprintf(summary, sizeof summary, "%s", page->status.last_message);
                } else if (page->status.last_label[0]) {
                    snprintf(summary, sizeof summary, "%s", page->status.last_label);
                } else {
                    snprintf(summary, sizeof summary, "Last command finished.");
                }
                cui_text(ui, summary, .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);
            }
        }
    }
}

static void draw_activity_bar(activation_page_state *page, cui_ctx *ui, float pad_x, bool narrow) {
    if (!page->status.script_running) return;

    cui_separator(ui);
    cui_row(ui, .width = CUI_FILL, .bg = CUI_COLOR_SURFACE_MUTED,
            .pad_x = pad_x, .pad_y = 7, .gap = 10,
            .align = CUI_ALIGN_CENTER, .wrap = true) {
        cui_spinner(ui, 14);

        char summary[200];
        const char *label = page->status.active_label[0] ? page->status.active_label : "Script";
        if (page->status.script_cancelling) {
            snprintf(summary, sizeof summary, "Stopping %s…", label);
        } else {
            snprintf(summary, sizeof summary, "Running %s…", label);
        }
        cui_text(ui, summary, .font = CUI_FONT_MEDIUM, .size = 12, .nowrap = true);

        if (!narrow) {
            cui_progress(ui, 0.0f, .indeterminate = true, .width = CUI_PX(84), .height = 5);
        }

        cui_spacer(ui);

        if (cui_button(ui, "Stop###act-bar-stop", .icon = CUI_ICON_X,
                       .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                       .disabled = page->status.script_cancelling,
                       .tooltip = "Stop the running process")) {
            activation_service_cancel(page->service);
        }
    }
}

/* ---------------- Slide-over License Details Sheet ---------------- */

static void draw_details_sheet(activation_page_state *page, cui_ctx *ui,
                               app_chrome *chrome, bool narrow) {
    if (!page->details_open) return;

    const activation_status_info *lic = &page->status.license;
    float sheet_w = narrow ? 320.0f : 460.0f;

    cui_sheet(ui, "License Details", &page->details_open, .side = CUI_SIDE_RIGHT, .size = sheet_w,
              .description = "Windows Software Licensing details (slmgr /dlv).") {
        cui_id_scope(ui, "activation-details-sheet") {
            cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (lic->found) {
                    const char *st_lbl = lic->status_text[0]
                        ? lic->status_text
                        : activation_license_status_label(lic->status);
                    cui_badge(ui, st_lbl, .tone = license_status_tone(lic->status),
                              .dot = true, .size = CUI_SIZE_SM);
                }
                if (lic->channel[0]) {
                    cui_badge(ui, lic->channel, .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
                }

                cui_spacer(ui);

                if (cui_button(ui, "Refresh###act-det-ref", .icon = CUI_ICON_REFRESH_CW,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .loading = page->status.status_busy,
                               .tooltip = "Refresh slmgr /dlv license details")) {
                    activation_service_request_status_scan(page->service);
                }
                if (cui_button(ui, "Copy###act-det-copy", .icon = CUI_ICON_COPY,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .disabled = !page->details.raw_text[0],
                               .tooltip = "Copy detailed license information to clipboard")) {
                    cui_clipboard_set(ui, page->details.raw_text);
                    if (chrome) {
                        app_chrome_notify(chrome, ui, "License details copied to clipboard.", CUI_TONE_INFO);
                    }
                }
            }

            if (page->status.status_busy && page->details.count == 0 && !page->details.raw_text[0]) {
                cui_card(ui, .pad = 14, .gap = 8) {
                    cui_row(ui, .gap = 8, .align = CUI_ALIGN_CENTER) {
                        cui_spinner(ui, 14);
                        cui_text(ui, "Querying Windows Software Licensing details…",
                                 .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                    }
                }
            } else if (page->details.count > 0) {
                if (lic->expiration_text[0]) {
                    cui_alert(ui, lic->expiration_text, .tone = license_status_tone(lic->status));
                }

                cui_card(ui, .pad = 12, .gap = 8) {
                    for (size_t i = 0; i < page->details.count; ++i) {
                        const activation_detail_entry *e = &page->details.entries[i];
                        cui_push_id_int(ui, (int)i);
                        if (e->key[0] && !e->value[0]) {
                            if (i > 0) cui_separator(ui);
                            cui_label(ui, e->key);
                        } else if (!e->key[0] && e->value[0]) {
                            cui_text(ui, e->value, .size = 12,
                                     .color = CUI_COLOR_TEXT_SECONDARY,
                                     .selectable = true, .width = CUI_FILL);
                        } else if (e->key[0] && e->value[0]) {
                            bool mono = is_mono_detail_key(e->key);
                            cui_column(ui, .width = CUI_FILL, .gap = 2) {
                                cui_text(ui, e->key, .size = 11.5f, .color = CUI_COLOR_TEXT_MUTED);
                                cui_text(ui, e->value,
                                         .font = mono ? CUI_FONT_MONO : CUI_FONT_BODY,
                                         .size = mono ? 11.5f : 12.0f,
                                         .selectable = true, .width = CUI_FILL);
                            }
                        }
                        cui_pop_id(ui);
                    }
                }
            } else if (page->details.raw_text[0]) {
                cui_card(ui, .pad = 12, .gap = 8) {
                    cui_text(ui, page->details.raw_text, .font = CUI_FONT_MONO,
                             .size = 11.5f, .selectable = true, .width = CUI_FILL);
                }
            } else {
                cui_empty_state(ui, "No license details available",
                                .icon = CUI_ICON_KEY_ROUND,
                                .description = lic->error[0]
                                    ? lic->error
                                    : "Click Refresh to inspect Windows Software Licensing details.");
            }
        }
    }
}

/* ---------------- Main Activation Page Draw ---------------- */

void activation_page_draw(activation_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome, true);

    float pad_x = narrow ? 14.0f : 22.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
        /* Top toolbar */
        cui_row(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 8,
                .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
            cui_text(ui, "Inspect Windows activation status and run scripts.",
                     .size = 12, .color = CUI_COLOR_TEXT_SECONDARY,
                     .nowrap = !narrow, .width = CUI_FILL);
            cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                if (cui_button(ui, narrow ? "Refresh###act-ref" : "Refresh Status",
                               .icon = CUI_ICON_REFRESH_CW,
                               .variant = CUI_BUTTON_GHOST, .size = CUI_SIZE_SM,
                               .loading = page->status.status_busy,
                               .tooltip = "Query Windows activation status (slmgr /dlv & /xpr)")) {
                    activation_service_request_status_scan(page->service);
                }
                if (cui_button(ui, narrow ? "Settings###act-win" : "Windows Settings",
                               .icon = CUI_ICON_EXTERNAL_LINK,
                               .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                               .tooltip = "Open Windows Activation Settings (ms-settings:activation)")) {
                    if (!activation_service_open_windows_settings() && chrome) {
                        app_chrome_notify(chrome, ui,
                                          "Could not open Windows Activation Settings.",
                                          CUI_TONE_WARNING);
                    }
                }
            }
        }
        cui_separator(ui);

        cui_scroll(ui, .id = "activation-page-scroll",
                   .width = CUI_FILL, .height = CUI_FILL) {
            cui_column(ui, .width = CUI_FILL, .pad_x = pad_x, .pad_y = 14, .gap = 12) {
                draw_license_card(page, ui, chrome, narrow);
                draw_script_runner_card(page, ui, chrome, narrow);
            }
        }

        draw_activity_bar(page, ui, pad_x, narrow);
    }

    draw_details_sheet(page, ui, chrome, narrow);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_activation_refresh(cui_ctx *ui, void *user) {
    (void)ui;
    activation_page_state *page = user;
    if (page && page->service) {
        activation_service_request_status_scan(page->service);
    }
}

static void cmd_activation_dlv(cui_ctx *ui, void *user) {
    (void)ui;
    activation_page_state *page = user;
    if (page) {
        open_details_sheet(page);
    }
}

static void cmd_activation_open_settings(cui_ctx *ui, void *user) {
    (void)ui;
    (void)user;
    activation_service_open_windows_settings();
}

void activation_page_provide_palette_commands(activation_page_state *page,
                                            app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "Activation: Refresh Windows License Status",
        .icon = CUI_ICON_REFRESH_CW,
        .group = "Activation",
        .on_trigger = cmd_activation_refresh,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Activation: Show Detailed License Info (slmgr /dlv)",
        .icon = CUI_ICON_INFO,
        .group = "Activation",
        .on_trigger = cmd_activation_dlv,
        .user = page,
    });
    app_palette_add(builder, &(app_palette_command){
        .title = "Activation: Open Windows Activation Settings",
        .icon = CUI_ICON_EXTERNAL_LINK,
        .group = "Activation",
        .on_trigger = cmd_activation_open_settings,
        .user = page,
    });
}
