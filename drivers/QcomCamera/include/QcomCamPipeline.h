/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamPipeline.h - Multi-camera (nuwa 4-stream / sheng 2-stream) controller state machine.
 *
 * Manages subsystem power-up, sensor probing, shared ping-pong DMA reservation,
 * CSIPHY/CSID_LITE/VFE_LITE streaming, hardware-interrupt-driven buffer swapping,
 * safe sensor idling, and camera switching. On nuwa, wide/front/tele/ultra map
 * to stream indices 0/1/2/3; wide+tele share CSID_LITE0 and front+ultra share
 * CSID_LITE1 (one streaming sensor at a time via the shared DMA pool).
 */
#ifndef QCOM_CAM_PIPELINE_H
#define QCOM_CAM_PIPELINE_H

#include "QcomCamHw.h"
#include "QcomCamCci.h"
#include "QcomCamCsiphy.h"
#include "QcomCamCsid.h"
#include "QcomCamVfe.h"
#include "QcomCamSensor.h"
#include "QcomCamIsp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_CAM_MAX_STREAMS 4U
#define QCOM_CAM_ACTIVE_STREAMS QCOM_CAM_MAX_STREAMS /* array bound; runtime count is QcomCamPipeline.active_streams */

typedef struct QcomCamStreamState {
    QcomCamSensorId  sensor_id;
    uint8_t         *dma_va[2];
    uint64_t         dma_pa[2];
    uint32_t         dma_bytes;
    uint32_t         dma_shared;

    volatile int32_t streaming;
    volatile int32_t rst_done;
    uint32_t         active_buf;
    uint32_t         ready_buf;
    uint32_t         hw_frames;
    uint32_t         isr_count;
    uint32_t         rx_irq_last;
    uint32_t         rdi_irq_last;
    uint32_t         csid_ver;
    uint32_t         sensor_wr_ok;
    uint32_t         sensor_wr_err;
    uint32_t         probed;
    uint32_t         chip_id;
    uint32_t         probe_err;
} QcomCamStreamState;

typedef struct QcomCamPipeline {
    QcomCamOps          ops;
    QcomCamBringupState bringup;
    uint32_t            powered_up;
    uint32_t            sensors_awake;
    uint32_t            active_streams; /* nuwa 4 (wide/front/tele/ultra), sheng 2 (rear/front) */
    uint32_t            smmu_cb;
    uint32_t            cci0_ver;
    uint32_t            cci1_ver;
    uint32_t            cci0_rst_ok;
    uint32_t            cci1_rst_ok;
    uint32_t            depth_probed;
    uint32_t            depth_chip_id;
    uint32_t            depth_err;
    uint32_t            shared_dma_owner; /* 0 = free, 1 = rear, 2 = front */
    QcomCamStreamState  streams[QCOM_CAM_ACTIVE_STREAMS];
} QcomCamPipeline;

void qcom_cam_pipeline_init(QcomCamPipeline *p, const QcomCamOps *ops);

/* Power up RPMh/GCC/CAMCC/PLL0/PLL2/TLMM and probe rear S5KJN1, front OV32D40, and optional depth OV02B1B */
int  qcom_cam_pipeline_bringup(QcomCamPipeline *p, const uint8_t *cmd_db, uint32_t db_sz, uint32_t tcs_idx);

/* Attach ping-pong DMA buffers (256B-aligned, <=40-bit PA) for stream idx
 * (nuwa: 0=wide, 1=front, 2=tele, 3=ultra; sheng: 0=rear, 1=front). */
int  qcom_cam_pipeline_attach_dma(QcomCamPipeline *p, uint32_t idx,
                                  uint8_t *va0, uint64_t pa0,
                                  uint8_t *va1, uint64_t pa1,
                                  uint32_t bytes, int shared);

/* Start/stop hardware capture on stream idx (see stream mapping above). */
int  qcom_cam_pipeline_start(QcomCamPipeline *p, uint32_t idx);
void qcom_cam_pipeline_stop(QcomCamPipeline *p, uint32_t idx);

/* Safe idle power-down (RESET_N low + MCLK2/4 gated only) & wake before next stream */
void qcom_cam_pipeline_idle(QcomCamPipeline *p);
void qcom_cam_pipeline_wake(QcomCamPipeline *p);

/* Interrupt service routine called by GIC SPI 605 (idx=0) or SPI 376 (idx=1).
 * Returns 1 if a new frame completed (buf_done), 0 if other/spurious. */
int  qcom_cam_pipeline_isr(QcomCamPipeline *p, uint32_t idx, int *out_frame_ready);

/* Debayer the last completed RAW10 frame into caller-provided NV12 buffer */
int  qcom_cam_pipeline_copy_nv12(const QcomCamPipeline *p, uint32_t idx,
                                 uint8_t *nv12_dst, uint32_t dst_w, uint32_t dst_h);

/* Debayer the last completed RAW10 frame directly into caller-provided YUY2 buffer */
int  qcom_cam_pipeline_copy_yuy2(const QcomCamPipeline *p, uint32_t idx,
                                 uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_CAM_PIPELINE_H */
