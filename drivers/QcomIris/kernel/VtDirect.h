// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// The layout arithmetic of the VideoToolbox host's direct (zero-copy) CAPTURE path (VtHost.cpp), shared with the host test
// (tests/vt_direct_host.cpp). The device writes the CAPTURE buffer as one plane: luma rows of captureStride bytes for
// captureHeight rows, then chroma rows of captureStride bytes for (captureHeight + 1) / 2 rows. The device's buffer length
// (IrisMedia's outputBytes: iris_yuv_buffer_size_nv12 / _p010) rounds that up to 4096 bytes, so a pool surface can have room
// for the plane data without room for the rounded buffer length.
#pragma once
#include <stdint.h>

namespace vtdirect {

constexpr uint32_t Format420v = 875704438u;   // '420v'
constexpr uint32_t Format420f = 875704422u;   // '420f'
constexpr uint32_t FormatX420 = 0x78343230u;  // 'x420'
constexpr uint32_t FormatXf20 = 0x78663230u;  // 'xf20'

struct Plane {
    uint64_t width = 0, height = 0, offset = 0, bytesPerRow = 0;
};
struct Surface {
    uint64_t base = 0, size = 0;
    uint32_t id = 0, format = 0, planes = 0;
    Plane plane[2];
};

// The bytes the device writes into a CAPTURE buffer: luma and chroma rows, without the 4 KiB rounding of its buffer length.
inline uint64_t planeBytes(uint32_t stride, uint32_t height) {
    return uint64_t(stride) * height + uint64_t(stride) * ((height + 1) / 2);
}
inline uint64_t pageBytes(uint64_t bytes) { return (bytes + 4095) & ~uint64_t(4095); }

// Whether a pool surface lies as the device's CAPTURE layout does and has room for the plane data: two planes in the device's
// format and row stride, the chroma plane right after the luma rows, the luma's first byte page aligned, the plane data ending
// within the surface, and the device's buffer length within the page-rounded mapping of the plane data (the descriptor maps
// `planeBytes` from the page-aligned luma start, and QcomIrisDeviceMap rounds that to pages). Anything else is left to the
// copy path; the device never touches bytes past `size`.
inline bool surfaceFits(const Surface &v, bool p010, uint32_t stride, uint32_t height, uint64_t length) {
    const bool format = p010 ? (v.format == FormatX420 || v.format == FormatXf20)
                             : (v.format == Format420v || v.format == Format420f);
    if (!format || v.planes != 2 || !stride || !height || (height & 31)) return false;
    const uint64_t luma = uint64_t(stride) * height;
    const uint64_t data = planeBytes(stride, height);
    const uint64_t mapped = pageBytes(data);
    if (v.plane[0].bytesPerRow != stride || v.plane[1].bytesPerRow != stride) return false;
    if (v.plane[1].offset != v.plane[0].offset + luma) return false;
    if (v.plane[0].offset > v.size || data > v.size - v.plane[0].offset) return false;
    if ((v.base + v.plane[0].offset) & 4095) return false;
    if (length < data || length > mapped) return false;
    const uint64_t sizePages = pageBytes(v.size);
    if (v.plane[0].offset > sizePages || mapped > sizePages - v.plane[0].offset) return false;
    return true;
}

}  // namespace vtdirect
