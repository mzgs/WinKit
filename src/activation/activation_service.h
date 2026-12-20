#ifndef WINKIT_ACTIVATION_SERVICE_H
#define WINKIT_ACTIVATION_SERVICE_H

#include "activation_model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct activation_service activation_service;

typedef enum {
    ACTIVATION_EVENT_SUCCEEDED = 0,
    ACTIVATION_EVENT_FAILED,
    ACTIVATION_EVENT_CANCELLED,
} activation_event_kind;

typedef struct {
    activation_event_kind kind;
    char label[160];
    int exit_code;
    char error[160];
    char detail[160];
} activation_event;

typedef struct {
    bool is_admin;

    bool status_busy;
    bool status_loaded;
    bool details_loaded;
    uint64_t status_generation;
    activation_status_info license;

    bool script_running;
    bool script_cancelling;
    char active_label[160];
    char active_command[512];
    bool has_exit_code;
    int last_exit_code;
    bool last_cancelled;
    char last_label[160];
    char last_message[160];
    uint64_t run_generation;
} activation_service_status;

activation_service *activation_service_create(void);
void activation_service_destroy(activation_service *svc);

void activation_service_get_status(activation_service *svc, activation_service_status *out);
bool activation_service_copy_details(activation_service *svc, activation_details_info *out);
bool activation_service_is_busy(activation_service *svc);

/* Trigger an async refresh of Windows activation status and details via slmgr.vbs /dlv and /xpr. */
void activation_service_request_status_scan(activation_service *svc);

/* Run an HTTPS script URL or local script file (.ps1, .cmd, .bat, .vbs)
 * asynchronously and stream its output. */
bool activation_service_run_script(activation_service *svc, const char *script_path,
                                   char *err_out, size_t err_cap);

/* Run an official slmgr.vbs command (e.g. "/dlv", "/ato", "/ipk XXXXX-...") asynchronously. */
bool activation_service_run_slmgr(activation_service *svc, const char *label,
                                  const char *slmgr_args, bool refresh_after,
                                  char *err_out, size_t err_cap);

/* Send a line of input (CRLF appended) to the active script process's stdin pipe. */
bool activation_service_send_input(activation_service *svc, const char *line);

/* Stop the currently running script process tree. */
void activation_service_cancel(activation_service *svc);

/* Drain streamed process output (UTF-8) into `out`. */
size_t activation_service_drain_output(activation_service *svc, char *out, size_t cap);

/* Pop the next completion event for UI notifications. */
bool activation_service_pop_event(activation_service *svc, activation_event *ev_out);

/* Open the official Windows Activation Settings page (ms-settings:activation). */
bool activation_service_open_windows_settings(void);

#endif
