/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCameraDarwin.h - XNU/IOKit kernel bridge ABI for SM8550 cameras (nuwa 4-stream / sheng 2-stream).
 */
#ifndef QCOM_CAMERA_DARWIN_H
#define QCOM_CAMERA_DARWIN_H

#include <stdint.h>
#include "QcomCamPipeline.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct QcomCameraInfo {
    uint32_t powered_up;
    uint32_t sensors_awake;
    uint32_t smmu_cb;
    uint32_t cci0_ver;
    uint32_t cci1_ver;
    uint32_t rear_probed;
    uint32_t rear_chip_id;
    uint32_t rear_probe_err;
    uint32_t front_probed;
    uint32_t front_chip_id;
    uint32_t front_probe_err;
    uint32_t depth_probed;
    uint32_t depth_chip_id;
    uint32_t rear_frames;
    uint32_t front_frames;
    uint32_t rear_isr_count;
    uint32_t front_isr_count;
    uint32_t rear_streaming;
    uint32_t front_streaming;
    int32_t  bringup_error;
    /* ---- nuwa multi-sensor / HAL adapter extension ---- */
    uint32_t board_id;
    uint32_t active_streams;
    uint32_t tele_probed;
    uint32_t tele_chip_id;
    uint32_t tele_probe_err;
    uint32_t tele_frames;
    uint32_t tele_isr_count;
    uint32_t tele_streaming;
    uint32_t ultra_probed;
    uint32_t ultra_chip_id;
    uint32_t ultra_probe_err;
    uint32_t ultra_frames;
    uint32_t ultra_isr_count;
    uint32_t ultra_streaming;
    uint32_t stream_port_type[QCOM_CAM_MAX_STREAMS];
    uint32_t stream_raw_width[QCOM_CAM_MAX_STREAMS];
    uint32_t stream_raw_height[QCOM_CAM_MAX_STREAMS];
    uint32_t stream_raw_stride[QCOM_CAM_MAX_STREAMS];
    uint32_t stream_raw_bytes[QCOM_CAM_MAX_STREAMS];
    uint32_t stream_csiphy_id[QCOM_CAM_MAX_STREAMS];
    uint32_t stream_csid_lite[QCOM_CAM_MAX_STREAMS];
} QcomCameraInfo;

/* Boot telemetry snapshot exported for kernel log/sysctl readers:
 *   [0] stage (0=idle, 1=powered, 2=probed+DMA ready, 3=probed but DMA prealloc
 *       failed (no leak; qcom_camera_start retries lazily), <0=err)
 *   [1] bringup rpmh_mask, [2] stream0 probed, [3] stream0 chip_id, [4] stream0 probe_err,
 *   [5] stream1 probed, [6] stream1 chip_id, [7] stream1 probe_err,
 *   [8] depth (sheng) / tele (nuwa) probed, [9] depth/tele chip_id,
 *   [10] stream0 frames, [11] stream1 frames, [12] stream0 isr, [13] stream1 isr,
 *   [14] smmu_cb, [15] cci0_ver,
 *   [16..18] tele probe_err/frames/isr (nuwa), [19..23] ultra probed/chip/err/frames/isr */
#define QCOM_CAMERA_STATS_COUNT 24U
extern volatile int32_t native_camera_stats[QCOM_CAMERA_STATS_COUNT];

/* Initialize hardware mappings, power up SM8550 CAMSS, attach IRQs (SPI 605 / 376),
 * probe active board sensors (nuwa: wide/front/tele/ultra; sheng: rear/front/depth),
 * and park sensors safely idle. */
int  qcom_camera_probe(void);
void qcom_camera_shutdown(void);

/* Camera control API (nuwa idx: 0=wide, 1=front, 2=tele, 3=ultra; sheng idx: 0=rear, 1=front).
 * qcom_camera_start() on an already-streaming idx is idempotent: returns 0 without
 * re-attaching/zeroing the live DMA buffers or resetting frame state. */
int  qcom_camera_start(uint32_t idx);
void qcom_camera_stop(uint32_t idx);
/* Phase-2 open used by AppleH16CamIn: probe once if needed, then start idx.
 * Returns 0 only when that stream is actually streaming. out_* may be NULL.
 * *out_sensor_err is the CCI/sensor code (CCI2_ERR_NO_TABLE when the init
 * table is missing). A missing table is not reported as success. */
int  qcom_camera_phase2_open(uint32_t idx, int32_t *out_probe, int32_t *out_start,
                            uint32_t *out_probe_err, uint32_t *out_sensor_err);
/* Copy one ready RAW10 frame. out_bayer is QcomCamBayerFmt. Returns 0 on a
 * real frame, negative if the stream has no hardware frame or the dst is short. */
int  qcom_camera_copy_raw(uint32_t idx, uint8_t *dst, uint32_t dst_cap,
                         uint32_t *out_width, uint32_t *out_height,
                         uint32_t *out_stride, uint32_t *out_bayer,
                         uint32_t *out_bytes);
/* seq is the last delivered hardware frame (zero at start); -2 if not fresh/stable. */
int  qcom_camera_copy_raw_new(uint32_t idx, uint8_t *dst, uint32_t dst_cap,
                              uint32_t *out_width, uint32_t *out_height, uint32_t *out_stride,
                              uint32_t *out_bayer, uint32_t *out_bytes, uint64_t *seq);
void qcom_camera_idle(void);
int  qcom_camera_copy_nv12(uint32_t idx, uint8_t *nv12_dst, uint32_t dst_w, uint32_t dst_h);
int  qcom_camera_copy_yuy2(uint32_t idx, uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h);
/* Wait up to timeout_ms for a new frame (frameSeq != *last_seq), then debayer directly to YUY2.
 * Returns 1 if a fresh frame was copied, 0 if an existing ready frame was copied after timeout,
 * or negative if no hardware frame is available or on error. */
int  qcom_camera_grab_yuy2(uint32_t idx, uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h,
                           uint32_t *last_seq, uint32_t timeout_ms);
int  qcom_camera_set_exposure(uint32_t idx, uint32_t lines);
int  qcom_camera_set_gain(uint32_t idx, uint16_t gain_reg);
void qcom_camera_get_info(QcomCameraInfo *out);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_CAMERA_DARWIN_H */
