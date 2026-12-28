/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamPipeline.c - Multi-camera (nuwa 4-stream / sheng 2-stream) controller state machine.
 */
#include "QcomCamPipeline.h"

void qcom_cam_pipeline_init(QcomCamPipeline *p, const QcomCamOps *ops)
{
    if (!p || !ops) return;
    for (size_t i = 0; i < sizeof(*p); i++) ((uint8_t *)p)[i] = 0;
    p->ops = *ops;
    p->smmu_cb = 0xFFFFFFFFU;
    p->active_streams = qcom_cam_board_active_streams();
    p->streams[0].sensor_id = QCOM_CAM_REAR_MAIN;
    p->streams[1].sensor_id = QCOM_CAM_FRONT;
    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
        p->streams[2].sensor_id = QCOM_CAM_REAR_TELE;
        p->streams[3].sensor_id = QCOM_CAM_REAR_ULTRA;
    }
}

int qcom_cam_pipeline_bringup(QcomCamPipeline *p, const uint8_t *cmd_db, uint32_t db_sz, uint32_t tcs_idx)
{
    if (!p || !cmd_db) return -1;
    if (qcom_cam_hw_power_up(&p->ops, cmd_db, db_sz, tcs_idx, &p->bringup) != 0) {
        return p->bringup.error ? p->bringup.error : -1;
    }
    p->powered_up    = 1U;
    p->sensors_awake = qcom_cam_board_is(QCOM_CAM_BOARD_NUWA) ? 0U : 1U;

    const int cci_bus_on = (((p->bringup.camnoc_axi & 0x80000001U) == 1U) &&
                            ((p->bringup.cpas_ahb   & 0x80000001U) == 1U));
    const int is_37m5    = (int)p->bringup.cci_clk_37m5;

    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
        if (cci_bus_on && (p->bringup.cci0_cbcr & 0x80000001U) == 1U) {
            p->cci0_ver    = p->ops.rd32(p->ops.ctx, QCOM_CAM_REG_CCI0, CCI2_HW_VERSION);
            p->cci0_rst_ok = (uint32_t)qcom_cam_cci_reset_init(&p->ops, QCOM_CAM_REG_CCI0, is_37m5, QCOM_CAM_CCI_FAST);
        }
        if (cci_bus_on && (p->bringup.cci1_cbcr & 0x80000001U) == 1U) {
            p->cci1_ver    = p->ops.rd32(p->ops.ctx, QCOM_CAM_REG_CCI1, CCI2_HW_VERSION);
            p->cci1_rst_ok = (uint32_t)qcom_cam_cci_reset_init(&p->ops, QCOM_CAM_REG_CCI1, is_37m5, QCOM_CAM_CCI_FAST);
        }
        for (uint32_t i = 0U; i < p->active_streams; i++) {
            const QcomCamSensorDesc *d = qcom_cam_sensor_desc(p->streams[i].sensor_id);
            if (!d) continue;
            const uint32_t cci_cbcr = (d->cci_region == QCOM_CAM_REG_CCI0) ? p->bringup.cci0_cbcr : p->bringup.cci1_cbcr;
            const uint32_t cci_rst  = (d->cci_region == QCOM_CAM_REG_CCI0) ? p->cci0_rst_ok : p->cci1_rst_ok;
            if (!(cci_bus_on && (cci_cbcr & 0x80000001U) == 1U && cci_rst != 0U)) continue;
            (void)qcom_cam_sensor_power(&p->ops, d->id, 1);
            p->streams[i].probe_err = qcom_cam_sensor_probe(&p->ops, d->id, &p->streams[i].chip_id);
            p->streams[i].probed    = (p->streams[i].probe_err == 0U) ? 1U : 0U;
            (void)qcom_cam_sensor_power(&p->ops, d->id, 0);
        }
        return 0;
    }

    if (cci_bus_on && (p->bringup.cci0_cbcr & 0x80000001U) == 1U) {
        p->cci0_ver    = p->ops.rd32(p->ops.ctx, QCOM_CAM_REG_CCI0, CCI2_HW_VERSION);
        p->cci0_rst_ok = (uint32_t)qcom_cam_cci_reset_init(&p->ops, QCOM_CAM_REG_CCI0, is_37m5, QCOM_CAM_CCI_FAST);
        p->streams[0].probe_err = qcom_cam_sensor_probe(&p->ops, QCOM_CAM_REAR_MAIN, &p->streams[0].chip_id);
        p->streams[0].probed    = (p->streams[0].probe_err == 0U) ? 1U : 0U;
    }

    if (cci_bus_on && (p->bringup.cci1_cbcr & 0x80000001U) == 1U) {
        p->cci1_ver    = p->ops.rd32(p->ops.ctx, QCOM_CAM_REG_CCI1, CCI2_HW_VERSION);
        p->cci1_rst_ok = (uint32_t)qcom_cam_cci_reset_init(&p->ops, QCOM_CAM_REG_CCI1, is_37m5, QCOM_CAM_CCI_FAST);
        p->streams[1].probe_err = qcom_cam_sensor_probe(&p->ops, QCOM_CAM_FRONT, &p->streams[1].chip_id);
        p->streams[1].probed    = (p->streams[1].probe_err == 0U) ? 1U : 0U;

        /* Optional rear depth probe (non-fatal if absent or unpowered) */
        p->depth_err    = qcom_cam_sensor_probe(&p->ops, QCOM_CAM_REAR_DEPTH, &p->depth_chip_id);
        p->depth_probed = (p->depth_err == 0U) ? 1U : 0U;
    }
    return 0;
}

int qcom_cam_pipeline_attach_dma(QcomCamPipeline *p, uint32_t idx,
                                 uint8_t *va0, uint64_t pa0,
                                 uint8_t *va1, uint64_t pa1,
                                 uint32_t bytes, int shared)
{
    if (!p || idx >= p->active_streams || !va0 || !va1) return -1;
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(p->streams[idx].sensor_id);
    if (!d || bytes < d->raw_bytes) return -2;
    if (!pa0 || !pa1 || (pa0 & 0xFFULL) || (pa1 & 0xFFULL) ||
        pa0 + d->raw_bytes > VFE780_MAX_PA || pa1 + d->raw_bytes > VFE780_MAX_PA) {
        return -3;
    }
    if (shared && p->shared_dma_owner != 0U && p->shared_dma_owner != (idx + 1U)) {
        return -4; /* shared ping-pong pool currently held by the other camera */
    }
    p->streams[idx].dma_va[0]  = va0;
    p->streams[idx].dma_pa[0]  = pa0;
    p->streams[idx].dma_va[1]  = va1;
    p->streams[idx].dma_pa[1]  = pa1;
    p->streams[idx].dma_bytes  = bytes;
    p->streams[idx].dma_shared = shared ? 1U : 0U;
    if (shared) p->shared_dma_owner = idx + 1U;
    return 0;
}

static void release_shared_dma(QcomCamPipeline *p, uint32_t idx)
{
    QcomCamStreamState *s = &p->streams[idx];
    if (!s->dma_shared) return;
    if (p->ops.udelay) p->ops.udelay(p->ops.ctx, 200U); /* drain in-flight burst */
    s->dma_va[0] = s->dma_va[1] = NULL;
    s->dma_pa[0] = s->dma_pa[1] = 0ULL;
    s->dma_bytes  = 0U;
    s->dma_shared = 0U;
    if (p->shared_dma_owner == idx + 1U) p->shared_dma_owner = 0U;
}

/* Unified rollback for every qcom_cam_pipeline_start() failure path.
 * csiphy_on means CSIPHY was enabled (and CSID may have been touched/reset);
 * vfe_on means VFE_LITE WM0 was started.  Stops only blocks that were started,
 * then powers the nuwa sensor off, releases shared DMA and clears streaming so
 * the next start/stream can proceed without a stale owner. */
static void start_fail_cleanup(QcomCamPipeline *p, uint32_t idx, int is_nuwa,
                               int csiphy_on, int vfe_on)
{
    QcomCamStreamState *s = &p->streams[idx];
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s->sensor_id);
    /* Clear streaming first (ACQ_REL exchange, same as qcom_cam_pipeline_stop)
     * so an in-flight ISR that has not yet passed its streaming acquire-load
     * bails out before we tear down hardware or clear dma_pa/va in
     * release_shared_dma(). */
    (void)__atomic_exchange_n(&s->streaming, 0, __ATOMIC_ACQ_REL);
    __atomic_store_n(&s->capture_armed, 0, __ATOMIC_RELEASE);
    if (vfe_on && d) qcom_cam_vfe_wm_stop(&p->ops, d->vfe_region, 0U);
    if (csiphy_on && d) {
        qcom_cam_csid_stop(&p->ops, d->csid_region, 0U);
        qcom_cam_csiphy_disable(&p->ops, d->csiphy_region);
    }
    if (is_nuwa) {
        (void)qcom_cam_sensor_power(&p->ops, s->sensor_id, 0);
        p->sensors_awake = 0U;
    }
    release_shared_dma(p, idx);
}

int qcom_cam_pipeline_start(QcomCamPipeline *p, uint32_t idx)
{
    if (!p || idx >= p->active_streams) return QCOM_CAM_START_ERR_ARGS;
    QcomCamStreamState *s = &p->streams[idx];
    if (!p->powered_up) {
        /* Early illegal-state failure must not leave a shared DMA owner held. */
        release_shared_dma(p, idx);
        return QCOM_CAM_START_ERR_ARGS;
    }
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s->sensor_id);
    if (!d) {
        release_shared_dma(p, idx);
        return QCOM_CAM_START_ERR_NO_DESC;
    }
    if (!s->dma_pa[0] || !s->dma_pa[1] || s->dma_bytes < d->raw_bytes) {
        release_shared_dma(p, idx);
        return QCOM_CAM_START_ERR_DMA;
    }
    if (__atomic_exchange_n(&s->streaming, 1, __ATOMIC_ACQ_REL) != 0) return 0;

    const int is_nuwa = qcom_cam_board_is(QCOM_CAM_BOARD_NUWA);
    if (is_nuwa) {
        if (qcom_cam_sensor_power(&p->ops, s->sensor_id, 1) != 0U) {
            start_fail_cleanup(p, idx, is_nuwa, 0, 0);
            return QCOM_CAM_START_ERR_SENSOR;
        }
        p->sensors_awake = 1U;
    } else if (!p->sensors_awake) {
        qcom_cam_pipeline_wake(p);
    }

    if (p->smmu_cb == 0xFFFFFFFFU) {
        uint32_t cb = 0xFFFFFFFFU;
        if (qcom_cam_smmu_ensure_bypass_range(&p->ops, s->dma_pa[0], s->dma_bytes, &cb) != 0 ||
            qcom_cam_smmu_ensure_bypass_range(&p->ops, s->dma_pa[1], s->dma_bytes, NULL) != 0) {
            start_fail_cleanup(p, idx, is_nuwa, 0, 0);
            return QCOM_CAM_START_ERR_SMMU;
        }
        p->smmu_cb = cb;
        p->bringup.smmu_cb = cb;
    }

    __atomic_store_n(&s->active_buf, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&s->ready_buf, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&s->ready_token, 0ULL, __ATOMIC_RELEASE);
    __atomic_store_n(&s->hw_frames, 0U, __ATOMIC_RELEASE);
    s->sensor_wr_ok  = 0U;
    s->sensor_wr_err = 0U;
    __atomic_store_n(&s->rst_done, 0, __ATOMIC_RELEASE);

    /* 1. CSIPHY */
    if (is_nuwa) {
        if (qcom_cam_csiphy_enable_nuwa(&p->ops, d->csiphy_region, d->csi_lanes,
                                       d->lane_pos, d->cphy, d->link_freq_hz, d->settle_count)) {
            start_fail_cleanup(p, idx, is_nuwa, 0, 0);
            return QCOM_CAM_START_ERR_PHY;
        }
    } else {
        qcom_cam_csiphy_enable(&p->ops, d->csiphy_region, d->csi_lanes, d->lane_pos,
                               d->link_freq_hz, CSIPHY_SM8550_DEFAULT_TIMER);
    }

    /* 2. CSID_LITE reset must acknowledge before stream configuration; a timeout
     * (-1) aborts and rolls back instead of programming a dead CSID. */
    if (qcom_cam_csid_reset(&p->ops, d->csid_region, 0U, &s->rst_done, &s->csid_ver) != 0) {
        start_fail_cleanup(p, idx, is_nuwa, 1, 0);
        return QCOM_CAM_START_ERR_CSID_RESET;
    }
    const QcomCamCsidConfig ccfg = {
        .csiphy_id   = d->csiphy_id,
        .lane_cnt    = d->csi_lanes,
        .phy_type    = d->cphy ? 1U : 0U,
        .lane_assign = d->lane_assign,
        .rdi         = 0U,
        .vc          = 0U,
        .data_type   = CSID780_DT_RAW10,
    };
    qcom_cam_csid_configure_stream(&p->ops, d->csid_region, &ccfg, 1);

    /* 3. VFE_LITE RDI0 WM0 DMA start & latch buffer 0 */
    if (qcom_cam_vfe_wm_start(&p->ops, d->vfe_region, 0U, s->dma_pa[0],
                              d->raw_stride, d->raw_height) != 0) {
        /* Pass vfe_on=1 so cleanup stops any partially programmed VFE WM regs. */
        start_fail_cleanup(p, idx, is_nuwa, 1, 1);
        return QCOM_CAM_START_ERR_VFE;
    }
    qcom_cam_csid_rup_aup(&p->ops, d->csid_region, 0U);

    /* 4. Re-init CCI master & program sensor init/mode/exposure/gain/stream-on.
     * Any nonzero CCI/sensor error (reset ack timeout, NACK, transfer timeout,
     * missing table) is a hard start failure: clean up and return an error rather
     * than leaving streaming=1 with no sensor frames ("fake streaming"). */
    const int cci_ok = qcom_cam_cci_reset_init(&p->ops, d->cci_region,
                                               (int)p->bringup.cci_clk_37m5, QCOM_CAM_CCI_FAST);
    uint32_t s_err = 0U;
    if (!cci_ok) {
        s_err = CCI2_ERR_TIMEOUT; /* CCI reset wasn't acknowledged */
        if (is_nuwa) {
            s->chip_id = 0U;
            s->probed = 0U;
            s->probe_err = s_err;
        }
        s->sensor_wr_err = s_err;
    } else {
        if (is_nuwa) {
            /* Power was removed after enumeration. Re-select the front gateway
             * and reject a stale or mismatched module before any table writes. */
            s_err = qcom_cam_sensor_probe(&p->ops, s->sensor_id, &s->chip_id);
            s->probe_err = s_err;
            s->probed = (s_err == 0U);
            s->sensor_wr_err = s_err;
        }
        if (!s_err) {
            s_err = qcom_cam_sensor_start_stream(&p->ops, s->sensor_id,
                                                 &s->sensor_wr_ok, &s->sensor_wr_err);
        }
    }
    if (s_err != 0U) {
        start_fail_cleanup(p, idx, is_nuwa, 1, 1);
        return QCOM_CAM_START_ERR_SENSOR;
    }
    __atomic_store_n(&s->capture_armed, 1, __ATOMIC_RELEASE);
    return 0;
}

void qcom_cam_pipeline_stop(QcomCamPipeline *p, uint32_t idx)
{
    if (!p || idx >= p->active_streams) return;
    QcomCamStreamState *s = &p->streams[idx];
    if (__atomic_exchange_n(&s->streaming, 0, __ATOMIC_ACQ_REL) == 0) return;

    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s->sensor_id);
    if (!d) return;
    __atomic_store_n(&s->capture_armed, 0, __ATOMIC_RELEASE);
    qcom_cam_sensor_stop_stream(&p->ops, s->sensor_id);
    qcom_cam_vfe_wm_stop(&p->ops, d->vfe_region, 0U);
    qcom_cam_csid_stop(&p->ops, d->csid_region, 0U);
    qcom_cam_csiphy_disable(&p->ops, d->csiphy_region);

    if (s->dma_shared) release_shared_dma(p, idx);

    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
        (void)qcom_cam_sensor_power(&p->ops, s->sensor_id, 0);
        p->sensors_awake = 0U;
    }
}

void qcom_cam_pipeline_idle(QcomCamPipeline *p)
{
    if (!p || !p->powered_up) return;
    for (uint32_t i = 0U; i < p->active_streams; i++) qcom_cam_pipeline_stop(p, i);
    qcom_cam_hw_power_down_safe(&p->ops);
    p->sensors_awake = 0U;
}

void qcom_cam_pipeline_wake(QcomCamPipeline *p)
{
    if (!p || !p->powered_up || p->sensors_awake) return;
    qcom_cam_hw_wake_sensors(&p->ops);
    p->sensors_awake = 1U;
}

int qcom_cam_pipeline_isr(QcomCamPipeline *p, uint32_t idx, int *out_frame_ready)
{
    if (out_frame_ready) *out_frame_ready = 0;
    if (!p || idx >= p->active_streams) return 0;
    QcomCamStreamState *s = &p->streams[idx];
    if (!__atomic_load_n(&s->streaming, __ATOMIC_ACQUIRE)) return 0;

    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s->sensor_id);
    if (!d) return 0;

    QcomCamCsidIrqEvent ev;
    if (!qcom_cam_csid_handle_irq(&p->ops, d->csid_region, 0U, &ev)) return 0;

    __atomic_add_fetch(&s->isr_count, 1U, __ATOMIC_RELAXED);
    if (ev.rx_status)  __atomic_store_n(&s->rx_irq_last, ev.rx_status, __ATOMIC_RELAXED);
    if (ev.rdi_status) __atomic_store_n(&s->rdi_irq_last, ev.rdi_status, __ATOMIC_RELAXED);
    if (ev.reset_done) __atomic_store_n(&s->rst_done, 1, __ATOMIC_RELEASE);

    if (ev.buf_done && __atomic_load_n(&s->capture_armed, __ATOMIC_ACQUIRE)) {
        /* Invalidate a reader before rearming DMA on the previous buffer. */
        const uint64_t next_seq = (__atomic_exchange_n(&s->ready_token, 0ULL, __ATOMIC_ACQ_REL) >> 1) + 1ULL;
        const uint32_t done_idx = __atomic_load_n(&s->active_buf, __ATOMIC_RELAXED) & 1U;
        const uint32_t next_idx = done_idx ^ 1U;
        __atomic_store_n(&s->active_buf, next_idx, __ATOMIC_RELAXED);
        if (s->dma_pa[next_idx]) {
            (void)qcom_cam_vfe_wm_update(&p->ops, d->vfe_region, 0U, s->dma_pa[next_idx]);
            qcom_cam_csid_rup_aup(&p->ops, d->csid_region, 0U);
        }
        /* Publish done_idx only after VFE/CSID have been retargeted to next_idx.
         * Release ready_buf store + release hw_frames RMW pair with acquire loads in
         * qcom_cam_pipeline_ready_buf(); this ISR path stays lock-free (no sleeping
         * lock in interrupt context). */
        __atomic_store_n(&s->ready_buf, done_idx, __ATOMIC_RELEASE);
        __atomic_add_fetch(&s->hw_frames, 1U, __ATOMIC_RELEASE);
        __atomic_store_n(&s->ready_token, (next_seq << 1) | done_idx, __ATOMIC_RELEASE);
        if (out_frame_ready) *out_frame_ready = 1;
    }
    return 1;
}

int qcom_cam_pipeline_ready_buf(const QcomCamPipeline *p, uint32_t idx, uint32_t *out_buf_idx)
{
    if (!p || idx >= p->active_streams || !out_buf_idx) return -1;
    const QcomCamStreamState *s = &p->streams[idx];
    const QcomCamSensorDesc *d  = qcom_cam_sensor_desc(s->sensor_id);
    if (!d) return -2;
    if (!__atomic_load_n(&s->streaming, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&s->capture_armed, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&s->hw_frames, __ATOMIC_ACQUIRE) == 0U) return -2;
    *out_buf_idx = __atomic_load_n(&s->ready_buf, __ATOMIC_ACQUIRE) & 1U;
    return 0;
}

int qcom_cam_pipeline_copy_nv12_idx(const QcomCamPipeline *p, uint32_t idx, uint32_t buf_idx,
                                    uint8_t *nv12_dst, uint32_t dst_w, uint32_t dst_h)
{
    if (!p || idx >= p->active_streams || !nv12_dst || buf_idx > 1U) return -1;
    const QcomCamStreamState *s = &p->streams[idx];
    const QcomCamSensorDesc *d  = qcom_cam_sensor_desc(s->sensor_id);
    if (!d) return -2;
    const uint8_t *raw = s->dma_va[buf_idx];
    if (!raw || s->dma_bytes < d->raw_bytes) return -3;
    return qcom_cam_debayer_raw10_to_nv12(raw, d->raw_width, d->raw_height, d->raw_stride,
                                          d->bayer_fmt, nv12_dst, dst_w, dst_h);
}

int qcom_cam_pipeline_copy_nv12(const QcomCamPipeline *p, uint32_t idx,
                                uint8_t *nv12_dst, uint32_t dst_w, uint32_t dst_h)
{
    if (!p || idx >= p->active_streams || !nv12_dst) return -1;
    uint32_t buf_idx = 0U;
    const int rc = qcom_cam_pipeline_ready_buf(p, idx, &buf_idx);
    if (rc != 0) return rc;
    return qcom_cam_pipeline_copy_nv12_idx(p, idx, buf_idx, nv12_dst, dst_w, dst_h);
}

int qcom_cam_pipeline_copy_yuy2_idx(const QcomCamPipeline *p, uint32_t idx, uint32_t buf_idx,
                                    uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h)
{
    if (!p || idx >= p->active_streams || !yuy2_dst || buf_idx > 1U) return -1;
    const QcomCamStreamState *s = &p->streams[idx];
    const QcomCamSensorDesc *d  = qcom_cam_sensor_desc(s->sensor_id);
    if (!d) return -2;
    const uint8_t *raw = s->dma_va[buf_idx];
    if (!raw || s->dma_bytes < d->raw_bytes) return -3;
    return qcom_cam_debayer_raw10_to_yuy2(raw, d->raw_width, d->raw_height, d->raw_stride,
                                          d->bayer_fmt, yuy2_dst, dst_w, dst_h);
}

int qcom_cam_pipeline_copy_yuy2(const QcomCamPipeline *p, uint32_t idx,
                                uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h)
{
    if (!p || idx >= p->active_streams || !yuy2_dst) return -1;
    uint32_t buf_idx = 0U;
    const int rc = qcom_cam_pipeline_ready_buf(p, idx, &buf_idx);
    if (rc != 0) return rc;
    return qcom_cam_pipeline_copy_yuy2_idx(p, idx, buf_idx, yuy2_dst, dst_w, dst_h);
}
