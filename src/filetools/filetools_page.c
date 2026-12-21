#include "filetools_page.h"
#include "winkit_common.h"
#include <cui/cui_app.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- Small Helpers ---------------- */

static cui_tone proc_type_tone(filetools_proc_type t) {
    switch (t) {
    case FILETOOLS_PROC_APPLICATION: return CUI_TONE_INFO;
    case FILETOOLS_PROC_SERVICE:     return CUI_TONE_VIOLET;
    case FILETOOLS_PROC_EXPLORER:    return CUI_TONE_WARNING;
    case FILETOOLS_PROC_CRITICAL:    return CUI_TONE_DANGER;
    default:                         return CUI_TONE_NEUTRAL;
    }
}

static void copy_with_toast(cui_ctx *ui, app_chrome *chrome, const char *text, const char *what) {
    if (!ui || !text || !text[0]) return;
    cui_clipboard_set(ui, text);
    if (chrome) {
        char msg[128];
        snprintf(msg, sizeof msg, "Copied %s to clipboard.", what ? what : "text");
        app_chrome_notify(chrome, ui, msg, CUI_TONE_SUCCESS);
    }
}

static void trigger_lock_scan(filetools_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !page->service || !page->lock_path[0]) return;
    if (!filetools_service_scan_locks(page->service, page->lock_path)) {
        if (chrome && ui) {
            app_chrome_notify(chrome, ui, "Another File Tools operation is currently running.", CUI_TONE_WARNING);
        }
    }
}

/* ---------------- Service Synchronization ---------------- */

static void sync_service_state(filetools_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !page->service) return;

    filetools_service_get_status(page->service, &page->status);

    if (page->status.lock_gen != page->synced_lock_gen) {
        page->synced_lock_gen = page->status.lock_gen;
        filetools_service_copy_locks(page->service, &page->locks);
    }

    filetools_event ev;
    while (filetools_service_pop_event(page->service, &ev)) {
        if (chrome && ui) {
            cui_tone tone = (ev.level == FILETOOLS_EVENT_OK)   ? CUI_TONE_SUCCESS
                          : (ev.level == FILETOOLS_EVENT_WARN) ? CUI_TONE_WARNING
                                                               : CUI_TONE_DANGER;
            app_chrome_notify(chrome, ui, ev.message, tone);
        }
    }

    if (ui && filetools_service_is_busy(page->service)) {
        cui_request_wakeup(ui, 0.06f);
    }
}

/* ---------------- Lifecycle ---------------- */

void filetools_page_init(filetools_page_state *page, bool screenshot_mode, const char *settings_dir) {
    (void)settings_dir;
    if (!page) return;
    memset(page, 0, sizeof *page);
    page->screenshot_mode = screenshot_mode;

    filetools_lock_list_init(&page->locks);

    page->service = filetools_service_create();
    if (page->service) {
        filetools_service_get_status(page->service, &page->status);
    }
}

void filetools_page_shutdown(filetools_page_state *page) {
    if (!page) return;
    if (page->service) {
        filetools_service_destroy(page->service);
        page->service = NULL;
    }
    filetools_lock_list_free(&page->locks);
    memset(page, 0, sizeof *page);
}

void filetools_page_tick_background(filetools_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    sync_service_state(page, ui, chrome);
}

void filetools_page_focus_search(filetools_page_state *page) {
    if (page) page->focus_search_pending = true;
}

const char *filetools_page_sidebar_badge(filetools_page_state *page) {
    if (!page) return NULL;
    if (page->status.lock_busy || page->status.action_busy) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "Busy");
        return page->badge_buf;
    }
    if (page->status.lock_scanned && page->locks.count > 0) {
        snprintf(page->badge_buf, sizeof page->badge_buf, "%zu", page->locks.count);
        return page->badge_buf;
    }
    return NULL;
}

/* ---------------- File Lock Finder View ---------------- */

static void draw_locks_view(filetools_page_state *page, cui_ctx *ui,
                            app_chrome *chrome, bool narrow) {
    bool busy = page->service && filetools_service_is_busy(page->service);

    cui_card(ui, .width = CUI_FILL, .pad = 14, .gap = 10) {
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
            cui_icon(ui, CUI_ICON_LOCK, 16, CUI_COLOR_ACCENT);
            cui_text(ui, "What's Locking This File?", .font = CUI_FONT_MEDIUM, .size = 14);
            cui_spacer(ui);
            if (page->status.action_busy) {
                cui_row(ui, .gap = 6, .align = CUI_ALIGN_CENTER) {
                    cui_spinner(ui, 13);
                    cui_text(ui, page->status.active_action_label[0]
                                 ? page->status.active_action_label : "Working…",
                             .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .nowrap = true);
                }
            }
            cui_badge(ui, "Windows Restart Manager", .tone = CUI_TONE_NEUTRAL, .size = CUI_SIZE_SM);
        }
        cui_text(ui,
                 "Pick or drop any locked file or folder to discover which applications or Windows services "
                 "hold open handles — without installing any kernel driver.",
                 .size = 12, .color = CUI_COLOR_TEXT_SECONDARY, .width = CUI_FILL);

        bool do_scan = false;
        cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = narrow) {
            int flags = cui_input(ui, "ft-lock-path", page->lock_path, sizeof page->lock_path,
                                  .placeholder = "C:\\Path\\To\\LockedFile.dll or Folder…",
                                  .icon = CUI_ICON_FILE,
                                  .clearable = true,
                                  .width = CUI_FILL);
            if (page->focus_search_pending) {
                page->focus_search_pending = false;
                cui_set_focus(ui, cui_make_id(ui, "ft-lock-path"));
            }
            if ((flags & CUI_SUBMITTED) && page->lock_path[0] && !busy) {
                do_scan = true;
            }

            if (cui_button(ui, "Browse File", .icon = CUI_ICON_FILE,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_MD,
                           .disabled = busy)) {
                char chosen[FILETOOLS_PATH_MAX] = { 0 };
                if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_OPEN,
                        .title = "Select Locked File",
                    }, chosen, sizeof chosen)) {
                    snprintf(page->lock_path, sizeof page->lock_path, "%s", chosen);
                    do_scan = true;
                }
            }

            if (cui_button(ui, "Browse Folder", .icon = CUI_ICON_FOLDER_OPEN,
                           .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_MD,
                           .disabled = busy)) {
                char chosen[FILETOOLS_PATH_MAX] = { 0 };
                if (cui_app_file_dialog(NULL, &(cui_file_dialog_opts){
                        .kind = CUI_FILE_FOLDER,
                        .title = "Select Locked Folder",
                    }, chosen, sizeof chosen)) {
                    snprintf(page->lock_path, sizeof page->lock_path, "%s", chosen);
                    do_scan = true;
                }
            }

            if (cui_button(ui, "Scan Locks", .icon = CUI_ICON_SEARCH,
                           .variant = CUI_BUTTON_PRIMARY, .size = CUI_SIZE_MD,
                           .loading = page->status.lock_busy,
                           .disabled = (!page->lock_path[0] || (busy && !page->status.lock_busy)))) {
                do_scan = true;
            }
        }
        if (do_scan) {
            trigger_lock_scan(page, ui, chrome);
        }

        if (page->lock_path[0]) {
            char prot_reason[192] = { 0 };
            bool is_protected = filetools_is_protected_path(page->lock_path, prot_reason, sizeof prot_reason);
            bool del_disabled = busy || is_protected || !page->status.is_admin;
            const char *del_tip = is_protected
                ? prot_reason
                : (!page->status.is_admin
                   ? "Administrator privileges are required to schedule deletion on reboot"
                   : "Uses MoveFileExW(MOVEFILE_DELAY_UNTIL_REBOOT) to remove a stubborn file or empty folder at next boot");

            cui_separator(ui);
            cui_row(ui, .width = CUI_FILL, .gap = 8, .align = CUI_ALIGN_CENTER, .wrap = true) {
                if (page->status.lock_scanned) {
                    char summary[128];
                    snprintf(summary, sizeof summary, "%zu locking %s",
                             page->locks.count, page->locks.count == 1 ? "process" : "processes");
                    cui_badge(ui, summary,
                              .tone = page->locks.count > 0 ? CUI_TONE_DANGER : CUI_TONE_SUCCESS,
                              .dot = true, .size = CUI_SIZE_SM);

                    char files_lbl[96];
                    snprintf(files_lbl, sizeof files_lbl, "Scanned %zu %s%s",
                             page->status.lock_files_scanned,
                             page->status.lock_files_scanned == 1 ? "file" : "files",
                             page->status.lock_truncated ? " (capped at 512)" : "");
                    cui_text(ui, files_lbl, .size = 12, .color = CUI_COLOR_TEXT_MUTED);
                }

                cui_spacer(ui);

                if (!page->status.is_admin) {
                    if (cui_button(ui, "Restart as Admin", .icon = CUI_ICON_SHIELD,
                                   .variant = CUI_BUTTON_SECONDARY, .size = CUI_SIZE_SM,
                                   .tooltip = "Elevate WinKit to terminate admin processes or schedule delete on reboot")) {
                        if (chrome) app_chrome_relaunch_as_admin(chrome, ui, "file-tools");
                    }
                }

                if (cui_button(ui, "Schedule Delete on Reboot", .icon = CUI_ICON_TRASH_2,
                               .variant = CUI_BUTTON_OUTLINE, .size = CUI_SIZE_SM,
                               .disabled = del_disabled,
                               .tooltip = del_tip)) {
                    snprintf(page->confirm_delete_reboot_path, sizeof page->confirm_delete_reboot_path,
                             "%s", page->lock_path);
                    page->confirm_delete_reboot_open = true;
                }
            }
        }
    }

    if (page->status.lock_busy) {
        cui_card(ui, .width = CUI_FILL, .pad = 24, .gap = 10, .align = CUI_ALIGN_CENTER) {
            cui_spinner(ui, 22);
            cui_text(ui, "Querying Windows Restart Manager for open handles…",
                     .size = 13, .color = CUI_COLOR_TEXT_SECONDARY);
        }
    } else if (page->status.lock_error[0]) {
        cui_alert(ui, "Lock Scan Failed",
                  .description = page->status.lock_error,
                  .tone = CUI_TONE_DANGER);
    } else if (!page->status.lock_scanned) {
        cui_card(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 24) {
            cui_empty_state(ui, "No Target Scanned Yet",
                            .icon = CUI_ICON_LOCK,
                            .description = "Browse for a file or folder above — or drag and drop it onto this window — to see every process keeping it locked.");
        }
    } else if (page->locks.count == 0) {
        cui_card(ui, .width = CUI_FILL, .height = CUI_FILL, .pad = 24) {
            cui_empty_state(ui, "No Locking Processes Found",
                            .icon = CUI_ICON_UNLOCK,
                            .description = "Restart Manager reported zero open file handles for this target. If deletion still fails, check folder permissions or use Schedule Delete on Reboot.");
        }
    } else {
        int kill_click_idx = -1;
        int reveal_click_idx = -1;
        int copy_click_idx = -1;

        const cui_table_column cols[5] = {
            { "Process / Image Path", CUI_GROW(3), CUI_TEXT_START, false },
            { "PID",                  CUI_PX(74),  CUI_TEXT_RIGHT, false },
            { "Type",                 CUI_PX(110), CUI_TEXT_START, false },
            { "Restartable",          CUI_PX(96),  CUI_TEXT_START, false },
            { "Actions",              CUI_PX(190), CUI_TEXT_RIGHT, false },
        };

        cui_table(ui, "ft-locks-table", cols, 5, .height = CUI_FILL, .striped = true) {
            for (size_t i = 0; i < page->locks.count; ++i) {
                const filetools_lock_entry *e = &page->locks.items[i];
                cui_push_id_int(ui, (int)i);
                cui_table_row(ui, false);

                cui_table_cell(ui);
                cui_column(ui, .width = CUI_FILL, .gap = 2) {
                    cui_row(ui, .width = CUI_FILL, .gap = 6, .align = CUI_ALIGN_CENTER) {
                        cui_text(ui, e->app_name, .font = CUI_FONT_MEDIUM, .size = 13, .nowrap = true);
                        if (e->service_short_name[0]) {
                            cui_badge(ui, e->service_short_name, .tone = CUI_TONE_VIOLET, .size = CUI_SIZE_SM);
                        }
                    }
                    if (e->image_path[0]) {
                        cui_text(ui, e->image_path, .font = CUI_FONT_MONO, .size = 11,
                                 .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                        if (cui_last_hovered(ui)) cui_tooltip(ui, e->image_path);
                    } else {
                        cui_text(ui, "Executable path unavailable (protected or elevated process)",
                                 .size = 11, .color = CUI_COLOR_TEXT_MUTED, .nowrap = true);
                    }
                }

                cui_table_cell(ui);
                char pid_buf[24];
                snprintf(pid_buf, sizeof pid_buf, "%u", (unsigned)e->pid);
                cui_text(ui, pid_buf, .font = CUI_FONT_MONO, .size = 12, .tabular = true);

                cui_table_cell(ui);
                cui_badge(ui, filetools_proc_type_label(e->proc_type),
                          .tone = proc_type_tone(e->proc_type), .dot = true, .size = CUI_SIZE_SM);

                cui_table_cell(ui);
                cui_badge(ui, e->restartable ? "Yes" : "No",
                          .tone = e->restartable ? CUI_TONE_SUCCESS : CUI_TONE_NEUTRAL,
                          .size = CUI_SIZE_SM);

                cui_table_cell(ui);
                cui_row(ui, .gap = 4, .align = CUI_ALIGN_CENTER, .justify = CUI_JUSTIFY_END) {
                    if (cui_icon_button(ui, CUI_ICON_FOLDER_OPEN, .size = CUI_SIZE_SM,
                                        .disabled = !e->image_path[0],
                                        .tooltip = "Reveal executable in Explorer")) {
                        reveal_click_idx = (int)i;
                    }
                    if (cui_icon_button(ui, CUI_ICON_COPY, .size = CUI_SIZE_SM,
                                        .disabled = !e->image_path[0],
                                        .tooltip = "Copy executable path")) {
                        copy_click_idx = (int)i;
                    }
                    if (cui_button(ui, "End Process", .icon = CUI_ICON_X,
                                   .variant = CUI_BUTTON_DANGER, .size = CUI_SIZE_SM,
                                   .disabled = (e->is_critical_blocked || busy),
                                   .tooltip = e->is_critical_blocked
                                       ? "Critical Windows OS process or WinKit itself — termination is blocked"
                                       : "Terminate this process to release its file locks")) {
                        kill_click_idx = (int)i;
                    }
                }

                cui_pop_id(ui);
            }
        }

        if (reveal_click_idx >= 0 && (size_t)reveal_click_idx < page->locks.count) {
            filetools_service_reveal_in_explorer(page->locks.items[reveal_click_idx].image_path);
        }
        if (copy_click_idx >= 0 && (size_t)copy_click_idx < page->locks.count) {
            copy_with_toast(ui, chrome, page->locks.items[copy_click_idx].image_path, "process path");
        }
        if (kill_click_idx >= 0 && (size_t)kill_click_idx < page->locks.count) {
            page->confirm_kill_target = page->locks.items[kill_click_idx];
            page->confirm_kill_open = true;
        }
    }
}

/* ---------------- Confirmation Dialogs ---------------- */

static void draw_confirm_dialogs(filetools_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (page->confirm_kill_open) {
        cui_dialog(ui, "End Locking Process?", &page->confirm_kill_open, .width = 460) {
            cui_column(ui, .width = CUI_FILL, .gap = 10) {
                char msg[320];
                snprintf(msg, sizeof msg,
                         "Terminate %s (PID %u) to release its file locks? Unsaved work inside that process will be lost.",
                         page->confirm_kill_target.app_name,
                         (unsigned)page->confirm_kill_target.pid);
                cui_text(ui, msg, .size = 13, .width = CUI_FILL);

                if (page->confirm_kill_target.image_path[0]) {
                    cui_text(ui, page->confirm_kill_target.image_path,
                             .font = CUI_FONT_MONO, .size = 11.5f,
                             .color = CUI_COLOR_TEXT_MUTED, .selectable = true, .width = CUI_FILL);
                }

                if (page->confirm_kill_target.proc_type == FILETOOLS_PROC_EXPLORER) {
                    cui_alert(ui, "Windows Explorer Process",
                              .description = "Ending Explorer temporarily hides the taskbar and desktop icons until Windows restarts it.",
                              .tone = CUI_TONE_WARNING);
                } else if (page->confirm_kill_target.proc_type == FILETOOLS_PROC_SERVICE) {
                    cui_alert(ui, "Windows Background Service",
                              .description = "Force-stopping a Windows service may interrupt features relying on it until restarted.",
                              .tone = CUI_TONE_WARNING);
                }
            }
            cui_dialog_footer(ui) {
                if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                    page->confirm_kill_open = false;
                }
                if (cui_button(ui, "End Process", .icon = CUI_ICON_X,
                               .variant = CUI_BUTTON_DANGER)) {
                    filetools_service_kill_process(page->service,
                                                   page->confirm_kill_target.pid,
                                                   page->confirm_kill_target.app_name,
                                                   page->confirm_kill_target.image_path,
                                                   page->confirm_kill_target.proc_type);
                    page->confirm_kill_open = false;
                }
            }
        }
    }

    if (page->confirm_delete_reboot_open) {
        cui_dialog(ui, "Schedule Delete on Reboot?", &page->confirm_delete_reboot_open, .width = 480) {
            cui_column(ui, .width = CUI_FILL, .gap = 10) {
                cui_text(ui,
                         "Windows will permanently delete the following path during the next system restart "
                         "(before user applications lock it):",
                         .size = 13, .width = CUI_FILL);
                cui_text(ui, page->confirm_delete_reboot_path,
                         .font = CUI_FONT_MONO, .size = 11.5f,
                         .color = CUI_COLOR_DANGER, .selectable = true, .width = CUI_FILL);
                cui_alert(ui, "Permanent Deletion",
                          .description = "Files deleted on reboot bypass the Recycle Bin and cannot be recovered.",
                          .tone = CUI_TONE_WARNING);
            }
            cui_dialog_footer(ui) {
                if (cui_button(ui, "Cancel", .variant = CUI_BUTTON_SECONDARY)) {
                    page->confirm_delete_reboot_open = false;
                }
                if (cui_button(ui, "Schedule Delete", .icon = CUI_ICON_TRASH_2,
                               .variant = CUI_BUTTON_DANGER)) {
                    if (!filetools_service_schedule_delete_reboot(page->service,
                                                                  page->confirm_delete_reboot_path)) {
                        if (chrome && ui) {
                            app_chrome_notify(chrome, ui, "Another operation is currently running.",
                                              CUI_TONE_WARNING);
                        }
                    }
                    page->confirm_delete_reboot_open = false;
                }
            }
        }
    }
}

/* ---------------- Drag & Drop Support ---------------- */

static void handle_dropped_files(filetools_page_state *page, cui_ctx *ui, app_chrome *chrome) {
    if (!page || !ui || cui_dropped_file_count(ui) <= 0) return;
    const char *dropped = cui_dropped_file(ui, 0);
    if (!dropped || !dropped[0]) return;
    cui_dropped_files_claim(ui);

    bool busy = page->service && filetools_service_is_busy(page->service);
    snprintf(page->lock_path, sizeof page->lock_path, "%s", dropped);
    if (!busy) trigger_lock_scan(page, ui, chrome);
}

/* ---------------- Main Page Draw ---------------- */

void filetools_page_draw(filetools_page_state *page, cui_ctx *ui, app_chrome *chrome, bool narrow) {
    if (!page || !ui) return;
    sync_service_state(page, ui, chrome);
    handle_dropped_files(page, ui, chrome);

    float pad_x = narrow ? 14.0f : 22.0f;

    cui_column(ui, .width = CUI_FILL, .height = CUI_FILL,
               .pad_x = pad_x, .pad_top = 12, .pad_bottom = 12, .gap = 10) {
        draw_locks_view(page, ui, chrome, narrow);
    }

    draw_confirm_dialogs(page, ui, chrome);
}

/* ---------------- Command Palette Integration ---------------- */

static void cmd_open_locks(cui_ctx *ui, void *user) {
    (void)ui;
    filetools_page_state *page = user;
    if (page) {
        page->focus_search_pending = true;
    }
}

void filetools_page_provide_palette_commands(filetools_page_state *page, app_palette_builder *builder) {
    if (!page || !builder) return;
    app_palette_add(builder, &(app_palette_command){
        .title = "File Tools: File Lock Finder (What's Locking This File?)",
        .icon = CUI_ICON_LOCK,
        .group = "File Tools",
        .on_trigger = cmd_open_locks,
        .user = page,
    });
}
