#ifndef WINKIT_SYSINFO_THERMAL_H
#define WINKIT_SYSINFO_THERMAL_H

#include "sysinfo_model.h"
#include "sysinfo_pawnio.h"
#include <stdbool.h>
#include <stddef.h>

typedef struct sysinfo_thermal_ctx sysinfo_thermal_ctx;

typedef struct {
    int count;
    int index[SYSINFO_MAX_DISK_TEMPS];
    bool has_temp[SYSINFO_MAX_DISK_TEMPS];
    float temp_c[SYSINFO_MAX_DISK_TEMPS];
    char source[SYSINFO_MAX_DISK_TEMPS][32];
} sysinfo_disk_temp_batch;

typedef struct {
    bool has_cpu_temp;
    float cpu_temp_c;
    char cpu_source[32];

    int gpu_count;
    bool gpu_has_temp[SYSINFO_MAX_GPU_TEMPS];
    float gpu_temp_c[SYSINFO_MAX_GPU_TEMPS];
    char gpu_source[SYSINFO_MAX_GPU_TEMPS][32];

    sysinfo_disk_temp_batch disks;

    sysinfo_pawnio_status pawnio_status;
} sysinfo_thermal_reading;

/* Must be created, sampled, and destroyed on the same thread (COM apartment affinity). */
sysinfo_thermal_ctx *sysinfo_thermal_create(void);
void sysinfo_thermal_destroy(sysinfo_thermal_ctx *ctx);

/* Reset cached negative WMI/DLL probes (e.g. on manual user Refresh). */
void sysinfo_thermal_reset_probes(sysinfo_thermal_ctx *ctx);

/* Sample live CPU, per-GPU, and (when sample_disks is true) per-disk temperatures in Celsius. */
void sysinfo_thermal_sample(sysinfo_thermal_ctx *ctx,
                            const sysinfo_gpu *gpus, size_t gpu_count,
                            const sysinfo_disk *disks, size_t disk_count,
                            bool sample_disks,
                            sysinfo_thermal_reading *out);

#endif
