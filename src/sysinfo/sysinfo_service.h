#ifndef WINKIT_SYSINFO_SERVICE_H
#define WINKIT_SYSINFO_SERVICE_H

#include "sysinfo_model.h"
#include "sysinfo_pawnio.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool busy;
    bool loaded;
    uint64_t generation;
    sysinfo_pawnio_status pawnio_status;
    bool pawnio_installing;
} sysinfo_service_status;

typedef struct sysinfo_service sysinfo_service;

sysinfo_service *sysinfo_service_create(void);
void sysinfo_service_destroy(sysinfo_service *svc);

/* Trigger a full asynchronous hardware/OS/storage/network collection. */
void sysinfo_service_request_scan(sysinfo_service *svc);

/* Synchronous collection (used in screenshot capture mode and tests). */
void sysinfo_service_scan_sync(sysinfo_service *svc);

/* Thread-safe status and snapshot queries for the UI thread. */
void sysinfo_service_get_status(sysinfo_service *svc, sysinfo_service_status *out);
bool sysinfo_service_copy_snapshot(sysinfo_service *svc, sysinfo_snapshot *dst);

/* Lightweight live telemetry sampler (fast, non-blocking; call ~1/sec when visible). */
void sysinfo_service_sample_telemetry(sysinfo_service *svc, sysinfo_telemetry *out);

/* Trigger an asynchronous live temperature refresh on the worker thread. */
void sysinfo_service_request_temp_refresh(sysinfo_service *svc);

/* Asynchronously install the signed PawnIO sensor driver via WinGet. */
void sysinfo_service_request_install_pawnio(sysinfo_service *svc);
bool sysinfo_service_pop_pawnio_result(sysinfo_service *svc, bool *ok_out,
                                       char *err_out, size_t err_cap);

/* Write UTF-8 text report to a UTF-8 file path on Windows. */
bool sysinfo_write_utf8_file(const char *utf8_path, const char *content);

#endif
