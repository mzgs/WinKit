#ifndef WINKIT_SYSINFO_PAWNIO_H
#define WINKIT_SYSINFO_PAWNIO_H

#include "sysinfo_model.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    SYSINFO_PAWNIO_NOT_INSTALLED = 0,
    SYSINFO_PAWNIO_NEEDS_ADMIN,
    SYSINFO_PAWNIO_READY,
    SYSINFO_PAWNIO_UNAVAILABLE,
} sysinfo_pawnio_status;

typedef struct sysinfo_pawnio_ctx sysinfo_pawnio_ctx;

sysinfo_pawnio_ctx *sysinfo_pawnio_create(void);
void sysinfo_pawnio_destroy(sysinfo_pawnio_ctx *ctx);
void sysinfo_pawnio_reset(sysinfo_pawnio_ctx *ctx);

sysinfo_pawnio_status sysinfo_pawnio_get_status(sysinfo_pawnio_ctx *ctx);

/* Read CPU and optional GPU temperatures via PawnIO (IntelMSR, AMDFamily17, AppleT2Smc). */
void sysinfo_pawnio_sample(sysinfo_pawnio_ctx *ctx,
                           bool *has_cpu_temp, float *cpu_temp_c, char *cpu_src, size_t cpu_src_cap,
                           bool *has_igpu_temp, float *igpu_temp_c, char *igpu_src, size_t igpu_src_cap);

/* Pure temperature register decoders (OS-independent, unit-tested). */
uint32_t sysinfo_decode_intel_tjmax(uint64_t temp_target_msr);
bool sysinfo_decode_intel_msr_temp(uint64_t therm_status_msr, uint32_t tjmax,
                                   bool require_valid_bit, float *temp_c_out);
bool sysinfo_decode_amd_smn_temp(uint32_t smn_val, float tdie_offset_c, float *temp_c_out);
bool sysinfo_decode_apple_smc_temp(const char type_code[4], const uint8_t *bytes,
                                   size_t len, float *temp_c_out);

/* Install PawnIO driver via WinGet (blocking; call on worker thread). */
bool sysinfo_pawnio_install_blocking(char *err_out, size_t err_cap);

/* Relaunch WinKit elevated directly to System Info page. */
bool sysinfo_relaunch_as_admin(const char *settings_path, bool software_renderer,
                               bool *user_cancelled_out);

#endif
