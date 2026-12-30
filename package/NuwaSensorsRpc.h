/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* FastRPC reverse-file-service scaffolding for the ADSP sensor protection domain (msm/adsp/sensor_pd). The sensor PD reads its
 * registry, configs, calibration and /sys/devices/soc0 from the AP through the "fastrpcglink-apps-dsp" GLINK channel (on
 * Android /vendor/bin/sensors.qti, the adsp_default_listener daemon). This header holds the portable wire helpers and policy:
 * the 40-byte invoke frame, the 12-byte reply prefix, the buffer metadata layout and the read-only path policy. SM8550
 * kalama.dtsi facts: fastrpcglink-apps-dsp intents <0x64 64>; ADSP compute CBs cb10..cb14 use streams 0x1003/0x1063,
 * 0x1004/0x1064, 0x1005/0x1065 (shared-cb 8), 0x1006/0x1066, 0x1007/0x1067; qcom,fastrpc-adsp-sensors-pdr is present and
 * QRTR qcom,no-wake-svc = <0x190>. The kernel glue (channel sharing with AudioProbe, SMMU pass-through streams, arena)
 * is intentionally not wired yet: see docs/nuwa-sensors-ssc.md for the device-only dependencies (sensor PD compute CB/streams,
 * arena below 4 GiB) and the suggested integration diff. Host-tested; no vendor blobs. */
#ifndef NUWA_SENSORS_RPC_H
#define NUWA_SENSORS_RPC_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define NSPR_CHANNEL "fastrpcglink-apps-dsp"
#define NSPR_PD_SENSORS 2u
#define NSPR_MESSAGE 40u
#define NSPR_REPLY 12u
#define NSPR_CONTEXT_BANK 4u      /* provisional (Pagani compute-cb@2); nuwa SM8550 sensor-PD bank is device-only */
#define NSPR_PAGE 0x1000u
#define NSPR_FD_BYTES 128u        /* 16 u64 */
#define NSPR_CRC_BYTES 256u       /* 64 u32 */
#define NSPR_MAX_BUFFERS 8u
#define NSPR_ARENA_META 0u        /* metadata at the start of the arena (device-only layout assumption) */
#define NSPR_ARENA_PRIM_IN 0x400u
#define NSPR_ARENA_PRIM_OUT 0x800u
#define NSPR_ARENA_IN_BLOB 0x1000u

/* AEEStdErr.h subset. */
enum {
    NSPR_OK = 0, NSPR_EFAILED = 1, NSPR_ENOMEMORY =2, NSPR_EBADPARM = 14, NSPR_EUNSUPPORTED = 20,
    NSPR_EBADSIZE = 0x4d, NSPR_EINTERRUPTED = 46,
};

typedef struct {
    uint32_t offset, length;   /* offset in the arena, bytes */
} NsprArg;

/* context = our id << 8 | PD (2: sensors); sc = method << 24 | in << 16 | out << 8 | in handles << 4 | out handles. */
uint32_t nspr_context(uint32_t id, uint32_t pd);
uint32_t nspr_sc(uint32_t method, uint32_t in_buffers, uint32_t out_buffers);
uint32_t nspr_attach_sc(void);

/* 40-byte invoke: s32 pid, s32 tid, u64 ctx, u32 handle, u32 sc, u64 addr, u64 size. kernel carries pid 0 during bring-up. */
void nspr_build_invoke(uint8_t out[NSPR_MESSAGE], int kernel, uint32_t pid, uint32_t tid, uint32_t context, uint32_t handle,
                       uint32_t sc, uint64_t addr, uint64_t size);
/* Reply prefix: { u64 ctx, s32 retval }. 0, or -1 when shorter than 12 bytes. */
int nspr_parse_reply(const uint8_t *data, uint32_t length, uint64_t *context, int32_t *retval);

/* Metadata for n buffers: n {u64 pv,u64 len}, n {u32 num,u32 pgidx}, n {u64 addr,u64 size}, 16 u64 fds, 64 u32 crcs.
 * Each buffer's pages are { pa & ~0xfff, whole 4 KiB pages } with the context bank in bits 39:32 of the page address.
 * Saturates at UINT32_MAX for counts whose 40*buffers+384 size would overflow. */
uint32_t nspr_metadata_size(unsigned buffers);
int nspr_build_metadata(uint8_t *out, uint32_t capacity, const NsprArg *args, unsigned count, uint32_t bank, uint64_t arena_pa,
                        uint32_t *used);

/* Read-only file policy for the reverse file service (canonical path, see NuwaSensorsPack.h). 1 when the sensor PD may read it:
 * the sensor configs/registry/calibration and SoC identity that stock nuwa keeps under /odm/etc/sensors, /vendor/etc/sensors,
 * /mnt/vendor/persist/sensors and /sys/devices/soc0, plus the ADSP library search paths. Writes are always refused. */
int nspr_path_allowed(const char *canonical_path);

#ifdef __cplusplus
}
#endif
#endif
