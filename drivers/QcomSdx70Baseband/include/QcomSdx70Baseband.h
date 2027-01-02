/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Public API for Qualcomm Snapdragon X70 (SM8550 integrated MPSS) baseband,
 * IPA v5.5 / GSI 3.0 data path, dual-SIM VoLTE / IMS DCM, native voice call
 * lease callbacks, unified GNSS LOC (0x10) hook, and iOS 18/27 CommCenter bridge.
 */
#ifndef QCOM_SDX70_BASEBAND_H
#define QCOM_SDX70_BASEBAND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* AudioReach VCPM Voice Session IDs (SM8550 DSDS) */
#define QCOM_SDX70_VSID_SIM1           0x11c05000u /* VOICEMMODE1 (sub 0 / SIM 1) */
#define QCOM_SDX70_VSID_SIM2           0x11dc5000u /* VOICEMMODE2 (sub 1 / SIM 2) */

/* Default Mav23 ChipId (override with -DCBS_CHIP_ID=0x001F30E1u for Mav25 / V57AP) */
#ifndef QCOM_SDX70_DEFAULT_CHIP_ID
#define QCOM_SDX70_DEFAULT_CHIP_ID     0x001FE0E1u
#endif
#define QCOM_SDX70_MAV25_CHIP_ID       0x001F30E1u

/* Unified QRTR service & port assignments on SM8550 MPSS worker */
#define QCOM_SDX70_QRTR_LOCAL_NODE     1u
#define QCOM_SDX70_SVC_LOC             0x10u       /* QMI LOC (GNSS) */
#define QCOM_SDX70_SVC_IPA             0x31u       /* QMI IPA */
#define QCOM_SDX70_SVC_SERVLOC         0x40u       /* ServReg Locator */
#define QCOM_SDX70_SVC_RMTFS           0x0eu       /* RMTFS (14) */
#define QCOM_SDX70_SVC_IMS_DCM         0x302u      /* IMS DCM (770) */
#define QCOM_SDX70_SVC_TFTP            0x1000u     /* TFTP (4096) */

#define QCOM_SDX70_PORT_SERVLOC        0x4001u
#define QCOM_SDX70_PORT_RMTFS          0x4002u
#define QCOM_SDX70_PORT_TFTP           0x4003u
#define QCOM_SDX70_PORT_TFTP_ALT       0x4004u
#define QCOM_SDX70_PORT_IPA_HOST       0x4005u
#define QCOM_SDX70_PORT_IMS_DCM        0x4006u
#define QCOM_SDX70_PORT_IPA_CLIENT     0x4007u
#define QCOM_SDX70_PORT_GNSS_LOC       0x4008u

/* Board-provided RMTFS storage operations (preloaded GPT modemst1/2/fsc/fsg).
 * Writes stay in RAM by default so flash IMEI/EFS partitions are never corrupted. */
struct qcom_sdx70_rmtfs_ops {
    void *context;
    uint64_t shared_phys;              /* e.g. 0x9c900000 (cdsp_region) */
    uint32_t shared_size;              /* e.g. 0x00280000 (2.5 MiB) */
    void *shared_virt;                 /* write-combine mapped host pointer */
    int (*open_file)(void *ctx, const char *path, uint32_t *file_id, uint32_t *sectors);
    int (*read_sectors)(void *ctx, uint32_t file_id, uint32_t sector, uint32_t count,
                        uint64_t dst_phys, void *dst_virt);
    int (*write_sectors)(void *ctx, uint32_t file_id, uint32_t sector, uint32_t count,
                         uint64_t src_phys, const void *src_virt);
    void (*close_file)(void *ctx, uint32_t file_id);
};

/* Board-provided TFTP carrier firmware operations (UFS FAT modem_a/b + RAM overlay). */
struct qcom_sdx70_tftp_ops {
    void *context;
    int (*stat_file)(void *ctx, const char *rel_path, uint32_t *size_out);
    int (*read_file)(void *ctx, const char *rel_path, uint32_t offset,
                     void *dst, uint32_t length, uint32_t *read_out);
    int (*write_file)(void *ctx, const char *rel_path, uint32_t offset,
                      const void *src, uint32_t length);
    int (*unlink_file)(void *ctx, const char *rel_path);
};

/* Board-provided firmware image reader for PAS 0x26 (modem_dtb.mdt),
 * PAS 4 (modem.mdt), and PAS 0x0f (ipa_fws.mdt) + split .bXX segments.
 * stat_file / read_range are optional streaming hooks (used for large modem
 * segments such as modem.b23/b24 without multi-tens-of-MB heap allocations). */
struct qcom_sdx70_fw_ops {
    void *context;
    int (*read_file)(void *ctx, const char *name, void *dst, size_t max_bytes, size_t *out_bytes);
    int (*stat_file)(void *ctx, const char *name, uint64_t *size_out);
    int (*read_range)(void *ctx, const char *name, uint64_t offset, void *dst, size_t length);
};

/* Serialization callbacks around APPS SMMU (0x15000000) shared with GPU/Audio/Camera. */
struct qcom_sdx70_smmu_ops {
    void *context;
    bool (*lock)(void *ctx);
    void (*unlock)(void *ctx);
};

/* Voice audio callbacks dispatched to the board audio driver (e.g. QcomCs35l41Audio).
 * packed_call is a 64-bit XiguaVoiceCall token; vsid is 0x11c05000 (SIM 1) or 0x11dc5000 (SIM 2). */
struct qcom_sdx70_voice_callbacks {
    void *context;
    void (*on_local_ringback)(void *ctx, uint64_t packed_call, unsigned sub, bool active);
    void (*on_early_media)(void *ctx, uint64_t packed_call, unsigned sub, uint32_t vsid, bool active);
    void (*on_call_grant)(void *ctx, uint64_t packed_call, unsigned sub, uint32_t vsid);
    void (*on_call_end)(void *ctx);
};

/* Unified GNSS LOC (QMI service 0x10) callbacks sharing the modem QRTR worker thread. */
struct qcom_sdx70_gnss_callbacks {
    void *context;
    void (*on_loc_server)(void *ctx, uint32_t instance, uint32_t node, uint32_t port, bool present);
    void (*on_loc_data)(void *ctx, uint32_t src_node, uint32_t src_port,
                        const uint8_t *body, uint32_t length);
};

struct qcom_sdx70_config {
    struct qcom_sdx70_rmtfs_ops rmtfs;
    struct qcom_sdx70_tftp_ops tftp;
    struct qcom_sdx70_fw_ops fw;
    struct qcom_sdx70_smmu_ops smmu;
    struct qcom_sdx70_voice_callbacks voice;
    struct qcom_sdx70_gnss_callbacks gnss;
    uint32_t smmu_output_bits;         /* 0 = auto from SMMU_IDR2 (36 or 40 on SM8550) */
    uint32_t cbs_chip_id;              /* 0 = QCOM_SDX70_DEFAULT_CHIP_ID (0x001FE0E1u) */
    bool enable_ims;                   /* true = enable IMS DCM and SIM 1 IMS control */
    bool enable_ims_sim2;              /* true = enable DSDS IMS DCM on mux 6 (SIM 2) */
    bool enable_wan;                   /* true = bring up IPA v5.5 WAN QMAPv5 rings */
};

/* Late OSMetaClass registration hook for iOS 27 (stripped __DATA,__mod_init_func). */
void qcom_sdx70_baseband_static_init(void);

/* MPSS cold-boot telemetry: [0] stage, [1] err, [2] dsm_x0, [3] rmtfs_x0,
 * [4] dtb_init_x0, [5] dtb_auth_x0, [6] modem_init_x0, [7] modem_auth_x0,
 * [8] ipa_auth_x0, [9] qmp_state, [10] smp2p_ready, [11] glink_up,
 * [12] qrtr_servers, [13] ipa_init, [14] gsi_status, [15] bb_published. */
extern volatile int32_t native_sdx70_boot_stats[16];

/* MPSS power/proxy-vote & interrupt-driven worker telemetry:
 * [0] proxy_votes_held, [1] proxy_handover_released (cx_unvoted),
 * [2] proxy_assert_count, [3] proxy_release_count,
 * [4] worker_irq_wakes, [5] worker_timeout_wakes,
 * [6] worker_last_timeout_ms, [7] proxy_last_rsc_ok. */
extern volatile int32_t native_sdx70_power_stats[8];

/* Preboot BBFW staging telemetry reported by userspace cellular agent:
 * [0] reported, [1] rc, [2] total, [3] present, [4] extracted,
 * [5] ticket, [6] chosen, [7] active_written. */
extern volatile int32_t native_xigua_bbfw[8];

/* Register/update voice & GNSS callbacks before or after qcom_sdx70_start(). */
void qcom_sdx70_set_voice_callbacks(const struct qcom_sdx70_voice_callbacks *cb);
void qcom_sdx70_set_gnss_callbacks(const struct qcom_sdx70_gnss_callbacks *cb);

/* Queue a QMI LOC (0x10) packet onto the unified modem QRTR worker thread. */
int qcom_sdx70_gnss_send_loc(uint32_t dst_node, uint32_t dst_port,
                             const uint8_t *body, uint32_t length);

/* Start SM8550 MPSS cold boot + IPA v5.5 + unified QRTR / CommCenter / GNSS worker. */
int qcom_sdx70_start(const struct qcom_sdx70_config *cfg);

/* Query active voice call lease state from the board audio worker. */
bool qcom_sdx70_voice_local_active(uint64_t packed_call);
bool qcom_sdx70_voice_early_active(uint64_t packed_call);
bool qcom_sdx70_voice_native_active(uint64_t packed_call);

static inline uint32_t qcom_sdx70_vsid_for_sub(unsigned sub)
{
    return sub == 1u ? QCOM_SDX70_VSID_SIM2 : QCOM_SDX70_VSID_SIM1;
}

#ifdef __cplusplus
}
#endif

/* Portable protocol headers available directly via the umbrella header */
#include "../commcenter/MarbleDataPort.h"
#include "../commcenter/XiguaBasebandControlContext.h"
#include "../commcenter/XiguaBasebandQueueBounds.h"
#include "../commcenter/XiguaNasControlLifetime.h"
#include "../commcenter/XiguaNasPlmnName.h"
#include "../commcenter/XiguaNasImsPref.h"
#include "../ipa/QcomIpaV55.h"
#include "../ipa/QcomIpaSmmu.h"
#include "../ipa/QcomIpaQmi.h"
#include "../transport/QcomSdx70Power.h"

#endif /* QCOM_SDX70_BASEBAND_H */
