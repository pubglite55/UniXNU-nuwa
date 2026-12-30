// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Pure-C timing, deterministic mock-3A metadata and lens descriptor helpers for
// camera/NuwaIspCapture.m and host tests (no CoreMedia/libm dependency).
#ifndef NUWA_CAMERA_TIMING_H
#define NUWA_CAMERA_TIMING_H

#include <stddef.h>
#include <stdint.h>

#include "NuwaCameraFill.h"
#include "NuwaCameraPattern.h"

#define NUWA_CAMERA_FPS_MIN 1.0
#define NUWA_CAMERA_FPS_MAX 240.0

/* Effective stream frame rate:
 *   requested_max_fps (st->maxFps, default 30) capped by:
 *   - MaximumAllowedFrameRate (st->maxAllowedFps),
 *   - selected format's VideoMaxFrameRate (format_max_fps),
 *   then floored by MinimumFrameRate and clamped to [1, 240]. */
static inline double nuwa_camera_effective_fps(double requested_max_fps,
                                               double max_allowed_fps,
                                               double format_max_fps,
                                               double min_fps) {
    double fps = (requested_max_fps > 0.0) ? requested_max_fps : 30.0;
    if (max_allowed_fps > 0.0 && max_allowed_fps < fps) fps = max_allowed_fps;
    if (format_max_fps > 0.0 && format_max_fps < fps) fps = format_max_fps;
    if (fps < NUWA_CAMERA_FPS_MIN) fps = NUWA_CAMERA_FPS_MIN;
    if (fps > NUWA_CAMERA_FPS_MAX) fps = NUWA_CAMERA_FPS_MAX;
    if (min_fps > 0.0) {
        double upper = NUWA_CAMERA_FPS_MAX;
        if (format_max_fps > 0.0 && format_max_fps < upper) upper = format_max_fps;
        if (min_fps > upper) min_fps = upper;
        if (fps < min_fps) fps = min_fps;
    }
    return fps;
}

static inline uint64_t nuwa_camera_interval_ns(double fps) {
    if (!(fps >= NUWA_CAMERA_FPS_MIN)) fps = 30.0;
    if (fps > NUWA_CAMERA_FPS_MAX) fps = NUWA_CAMERA_FPS_MAX;
    uint64_t ns = (uint64_t)(1000000000.0 / fps + 0.5);
    if (ns < 1u) ns = 1u;
    return ns;
}

/* CMTimeMake(num, den) duration for one frame at fps. Integer rates emit
 * exact 1/fps; fractional rates (e.g. 29.97) emit 1000/floor(fps*1000+0.5). */
static inline void nuwa_camera_cmtime_duration(double fps, int32_t *num, int32_t *den) {
    if (!num || !den) return;
    if (!(fps >= NUWA_CAMERA_FPS_MIN)) fps = 30.0;
    if (fps > NUWA_CAMERA_FPS_MAX) fps = NUWA_CAMERA_FPS_MAX;
    const int32_t fps_int = (int32_t)(fps + 0.5);
    double diff = fps - (double)fps_int;
    if (diff < 0.0) diff = -diff;
    if (diff < 0.01 && fps_int >= 1) {
        *num = 1;
        *den = fps_int;
        return;
    }
    int32_t rate_milli = (int32_t)(fps * 1000.0 + 0.5);
    if (rate_milli < 1) rate_milli = 1;
    *num = 1000;
    *den = rate_milli;
}

static inline double nuwa_camera_clamp_double(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Deterministic triangle wave in [-1, 1] with the given period and phase. */
static inline double nuwa_camera_tri_wave(uint64_t x, uint64_t period, uint64_t phase) {
    if (period < 2u) period = 2u;
    const uint64_t p = (x + phase) % period;
    const uint64_t half = period / 2u;
    if (p < half) {
        return -1.0 + 2.0 * (double)p / (double)half;
    }
    return 1.0 - 2.0 * (double)(p - half) / (double)(period - half);
}

/* ============================================================================
 * Lens descriptors (D64 sensor IDs / port types / focal lengths / EXIF roll)
 * ============================================================================ */

static inline int nuwa_lens_is_front(int role) {
    return role == NUWA_LENS_FRONT ? 1 : 0;
}

static inline uint32_t nuwa_lens_sensor_id(int role) {
    switch (role) {
        case NUWA_LENS_FRONT:
            return 0x0514u;
        case NUWA_LENS_BACK_TELE:
            return 0x0713u;
        case NUWA_LENS_BACK_ULTRA:
            return 0x0772u;
        case NUWA_LENS_BACK_WIDE:
        default:
            return 0x0703u;
    }
}

static inline const char *nuwa_lens_port_type(int role) {
    switch (role) {
        case NUWA_LENS_FRONT:
            return "PortTypeFront";
        case NUWA_LENS_BACK_TELE:
            return "PortTypeBackTelephoto";
        case NUWA_LENS_BACK_ULTRA:
            return "PortTypeBackSuperWide";
        case NUWA_LENS_BACK_WIDE:
        default:
            return "PortTypeBack";
    }
}

static inline double nuwa_lens_focal_len_35mm(int role) {
    switch (role) {
        case NUWA_LENS_FRONT:
            return 23.0;
        case NUWA_LENS_BACK_TELE:
            return 77.0;
        case NUWA_LENS_BACK_ULTRA:
            return 14.0;
        case NUWA_LENS_BACK_WIDE:
        default:
            return 26.0;
    }
}

static inline double nuwa_lens_focal_length_mm(int role) {
    switch (role) {
        case NUWA_LENS_FRONT:
            return 2.22;
        case NUWA_LENS_BACK_TELE:
            return 13.5;
        case NUWA_LENS_BACK_ULTRA:
            return 2.3;
        case NUWA_LENS_BACK_WIDE:
        default:
            return 4.25;
    }
}

static inline double nuwa_lens_fnumber(int role) {
    switch (role) {
        case NUWA_LENS_FRONT:
            return 1.9;
        case NUWA_LENS_BACK_TELE:
            return 2.0;
        case NUWA_LENS_BACK_ULTRA:
            return 2.2;
        case NUWA_LENS_BACK_WIDE:
        default:
            return 1.6;
    }
}

static inline double nuwa_lens_pixel_size(int role) {
    switch (role) {
        case NUWA_LENS_FRONT:
            return 1.0;
        case NUWA_LENS_BACK_TELE:
        case NUWA_LENS_BACK_ULTRA:
            return 0.64;
        case NUWA_LENS_BACK_WIDE:
        default:
            return 1.22;
    }
}

static inline double nuwa_lens_fov_degrees(int role) {
    switch (role) {
        case NUWA_LENS_FRONT:
            return 112.0;
        case NUWA_LENS_BACK_TELE:
            return 28.0;
        case NUWA_LENS_BACK_ULTRA:
            return 120.0;
        case NUWA_LENS_BACK_WIDE:
        default:
            return 77.0;
    }
}

/* EXIF orientation: Back/Tele/Ultra sensor roll 90 -> 6 (rotate 90 CW);
 * Front sensor roll 270 -> 8 (rotate 270 CW / 90 CCW). */
static inline int nuwa_lens_roll_degrees(int role) {
    return nuwa_lens_is_front(role) ? 270 : 90;
}

static inline int nuwa_lens_exif_orientation(int role) {
    return nuwa_lens_is_front(role) ? 8 : 6;
}

/* ============================================================================
 * Deterministic simulated 3A / EXIF metadata sample
 * ============================================================================ */

typedef struct {
    int role;
    int32_t format_index;
    double requested_max_fps;
    double max_allowed_fps;
    double format_max_fps;
    double min_fps;
    double exposure_bias;    /* EV stops requested via ExposureBias */
    int32_t focus_mode;      /* 0 = locked, otherwise simulated AF */
    int has_focus_position;  /* 1 = use focus_position (0..255) */
    double focus_position;
    double zoom_factor;
    uint64_t frame_num;
    int64_t timestamp_ns;
    int is_still;
} NuwaCameraMetaInput;

typedef struct {
    double exposure_time;
    double current_fps;
    double gain;
    double iso;
    double fnumber;
    double normalized_snr;
    double lux_level;
    double focal_len_35mm;
    double focus_position;
    double wb_red;
    double wb_green;
    double wb_blue;
    int64_t timestamp_ns;
    uint64_t frame_count;
    int ae_stable;
    int af_stable;
    int awb_stable;
    int exif_orientation;
    int roll_degrees;
    double zoom_factor;
} NuwaCameraMetaSample;

static inline void nuwa_camera_compute_metadata(const NuwaCameraMetaInput *in,
                                                NuwaCameraMetaSample *out) {
    if (!in || !out) return;
    const uint64_t frame = in->frame_num;
    const double fps = nuwa_camera_effective_fps(in->requested_max_fps,
                                                 in->max_allowed_fps,
                                                 in->format_max_fps,
                                                 in->min_fps);
    const double expo_wave = 1.0 + 0.25 * nuwa_camera_tri_wave(frame, 240u, 0u);
    const double bias = nuwa_camera_clamp_double(in->exposure_bias, -3.0, 3.0);
    const double bias_scale = nuwa_camera_clamp_double(1.0 + 0.25 * bias, 0.25, 1.75);
    const double exposure = nuwa_camera_clamp_double((1.0 / fps) * expo_wave * bias_scale,
                                                     0.00002, 1.0);
    const double gain_wave = 1.0 + 0.5 * (1.0 - nuwa_camera_tri_wave(frame, 180u, 30u));
    const double gain = nuwa_camera_clamp_double(gain_wave / bias_scale, 1.0, 16.0);
    const double snr = nuwa_camera_clamp_double(25.0 + 2.0 * nuwa_camera_tri_wave(frame, 200u, 10u),
                                                5.0, 60.0);
    const double lux = nuwa_camera_clamp_double(500.0 * (1.0 + 0.2 * nuwa_camera_tri_wave(frame, 300u, 75u)),
                                                50.0, 100000.0);
    double focus;
    if (in->has_focus_position) {
        focus = nuwa_camera_clamp_double(in->focus_position, 0.0, 255.0);
    } else {
        focus = nuwa_camera_clamp_double(128.0 + 32.0 * nuwa_camera_tri_wave(frame, 160u, 40u),
                                         0.0, 255.0);
    }
    const double wb_r = nuwa_camera_clamp_double(1.0 + 0.05 * nuwa_camera_tri_wave(frame, 220u, 20u),
                                                 0.5, 2.0);
    const double wb_b = nuwa_camera_clamp_double(1.0 + 0.05 * nuwa_camera_tri_wave(frame, 220u, 130u),
                                                 0.5, 2.0);

    out->current_fps = fps;
    out->exposure_time = exposure;
    out->gain = gain;
    out->iso = 50.0 * gain;
    out->fnumber = nuwa_lens_fnumber(in->role);
    out->normalized_snr = snr;
    out->lux_level = lux;
    out->focal_len_35mm = nuwa_lens_focal_len_35mm(in->role);
    out->focus_position = focus;
    out->wb_red = wb_r;
    out->wb_green = 1.0;
    out->wb_blue = wb_b;
    out->timestamp_ns = in->timestamp_ns;
    out->frame_count = frame;
    /* Phase 1 device-verified metadata always reported stable=YES; keep that
     * behavior to avoid changing CMCapture capture gating. */
    out->ae_stable = 1;
    out->af_stable = 1;
    out->awb_stable = 1;
    out->exif_orientation = nuwa_lens_exif_orientation(in->role);
    out->roll_degrees = nuwa_lens_roll_degrees(in->role);
    out->zoom_factor = (in->zoom_factor > 0.0)
                           ? nuwa_camera_clamp_double(in->zoom_factor, 0.0625, 16.0)
                           : 1.0;
}

#endif /* NUWA_CAMERA_TIMING_H */
