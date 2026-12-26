/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Streaming ZIP extractor & Preboot baseband firmware stager for iOS 18/27.
 *
 * Extracts Apple's OS-resident Mav*.Release.bbfw archive into the persistent APFS
 * Preboot union backing directory:
 *   <preboot_root>/<MANIFEST_HEX>/usr/local/standalone/firmware/Baseband/<MavNN>/
 * and places the matching unsigned IM4M apticket at:
 *   <preboot_root>/<MANIFEST_HEX>/System/Library/Caches/apticket.der
 *
 * Idempotent & crash-safe: skips entries already present with matching size (fast
 * lstat on Boot #2+), inflates missing entries via streaming zlib into .partial,
 * verifies exact size and CRC-32, fsyncs, and atomically renames into place.
 */
#ifndef QCOM_BBFW_STAGE_H
#define QCOM_BBFW_STAGE_H

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#ifdef __cplusplus
extern "C" {
#endif

struct qcom_bbfw_stage_result {
    unsigned total_entries;
    unsigned already_present;
    unsigned extracted;
    unsigned failed;
    int apticket_staged;
    int apticket_written;
    int active_staged;
    int active_written;
};

static inline uint16_t qcom_bbfw_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t qcom_bbfw_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int qcom_bbfw_ensure_dir(const char *path, mode_t mode)
{
    struct stat st;
    if (stat(path, &st) == 0)
        return S_ISDIR(st.st_mode) ? 0 : -ENOTDIR;
    if (mkdir(path, mode) == 0)
        return 0;
    const int err = errno;
    if ((err == EEXIST || err == EROFS || err == EACCES) &&
        stat(path, &st) == 0 && S_ISDIR(st.st_mode))
        return 0;
    return -err;
}

static inline int qcom_bbfw_mkdir_p(const char *path, mode_t mode)
{
    char tmp[512];
    size_t len = strlen(path);
    if (!len || len >= sizeof(tmp)) return -ENAMETOOLONG;
    memcpy(tmp, path, len + 1u);
    while (len > 1u && tmp[len - 1u] == '/') tmp[--len] = '\0';
    for (size_t i = 1u; i < len; ++i) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            const int rc = qcom_bbfw_ensure_dir(tmp, mode);
            if (rc != 0) return rc;
            tmp[i] = '/';
        }
    }
    return qcom_bbfw_ensure_dir(tmp, mode);
}

static inline int qcom_bbfw_safe_entry_name(const char *name, size_t len)
{
    if (!name || !len || len >= 128u) return 0;
    if (name[0] == '/' || name[len - 1u] == '/') return 0;
    for (size_t i = 0; i < len; ++i) {
        if (name[i] == '\0' || name[i] == '\\' || name[i] == '/') return 0;
        if (name[i] == '.' && i + 1u < len && name[i + 1u] == '.') return 0;
    }
    return 1;
}

static inline int qcom_bbfw_pread_exact(int fd, void *buf, size_t n, off_t off)
{
    uint8_t *dst = (uint8_t *)buf;
    size_t done = 0;
    while (done < n) {
        ssize_t r = pread(fd, dst + done, n - done, off + (off_t)done);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        if (r == 0) return -EIO;
        done += (size_t)r;
    }
    return 0;
}

static inline int qcom_bbfw_write_exact(int fd, const void *buf, size_t n)
{
    const uint8_t *src = (const uint8_t *)buf;
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, src + done, n - done);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -errno;
        }
        done += (size_t)w;
    }
    return 0;
}

static inline int qcom_bbfw_write_bytes_atomic(const char *dst_path, const uint8_t *data, size_t len)
{
    if (!dst_path || !data || !len) return -EINVAL;
    struct stat dst_st;
    if (lstat(dst_path, &dst_st) == 0 && S_ISREG(dst_st.st_mode) && (uint64_t)dst_st.st_size == (uint64_t)len) {
        uint8_t *existing = (uint8_t *)malloc(len);
        if (existing) {
            int fd = open(dst_path, O_RDONLY);
            int same = 0;
            if (fd >= 0) {
                if (qcom_bbfw_pread_exact(fd, existing, len, 0) == 0 && memcmp(existing, data, len) == 0) {
                    same = 1;
                }
                close(fd);
            }
            free(existing);
            if (same) return 0;
        }
    }
    char partial[600];
    int pn = snprintf(partial, sizeof(partial), "%s.partial", dst_path);
    if (pn <= 0 || (size_t)pn >= sizeof(partial)) return -ENAMETOOLONG;

    int out_fd = open(partial, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) return -errno;
    int rc = qcom_bbfw_write_exact(out_fd, data, len);
    if (rc == 0) (void)fsync(out_fd);
    close(out_fd);
    if (rc != 0) {
        unlink(partial);
        return rc;
    }
    if (rename(partial, dst_path) != 0) {
        int e = -errno;
        unlink(partial);
        return e;
    }
    return 1;
}

static inline size_t qcom_bbfw_der_wrap(const uint8_t *tag, size_t tag_len,
                                        const uint8_t *body, size_t body_len,
                                        uint8_t *out, size_t cap)
{
    size_t len_bytes = 1u;
    if (body_len >= 0x80u) len_bytes = (body_len <= 0xffu) ? 2u : 3u;
    const size_t total = tag_len + len_bytes + body_len;
    if (total > cap) return 0u;
    memcpy(out, tag, tag_len);
    size_t pos = tag_len;
    if (body_len < 0x80u) {
        out[pos++] = (uint8_t)body_len;
    } else if (body_len <= 0xffu) {
        out[pos++] = 0x81u;
        out[pos++] = (uint8_t)body_len;
    } else {
        out[pos++] = 0x82u;
        out[pos++] = (uint8_t)(body_len >> 8);
        out[pos++] = (uint8_t)(body_len & 0xffu);
    }
    if (body_len) memcpy(out + pos, body, body_len);
    return total;
}

static inline size_t qcom_bbfw_der_u64(uint64_t val, uint8_t *out, size_t cap)
{
    uint8_t raw[9];
    size_t n = 0u;
    if (val == 0u) {
        raw[n++] = 0u;
    } else {
        uint8_t tmp[8];
        size_t k = 0u;
        while (val != 0u) {
            tmp[k++] = (uint8_t)(val & 0xffu);
            val >>= 8;
        }
        if (tmp[k - 1u] & 0x80u) raw[n++] = 0u;
        while (k > 0u) raw[n++] = tmp[--k];
    }
    const uint8_t tag = 0x02u;
    return qcom_bbfw_der_wrap(&tag, 1u, raw, n, out, cap);
}

static inline size_t qcom_bbfw_der_named(const char name[4], const uint8_t *val_der, size_t val_len,
                                         uint8_t *out, size_t cap)
{
    uint8_t inner[512];
    if (6u + val_len > sizeof(inner)) return 0u;
    inner[0] = 0x16u; /* IA5String */
    inner[1] = 0x04u;
    memcpy(inner + 2u, name, 4u);
    memcpy(inner + 6u, val_der, val_len);

    uint8_t seq[520];
    const uint8_t seq_tag = 0x30u;
    const size_t seq_len = qcom_bbfw_der_wrap(&seq_tag, 1u, inner, 6u + val_len, seq, sizeof(seq));
    if (!seq_len) return 0u;

    uint32_t num = ((uint32_t)(uint8_t)name[0] << 24) | ((uint32_t)(uint8_t)name[1] << 16) |
                   ((uint32_t)(uint8_t)name[2] << 8) | (uint32_t)(uint8_t)name[3];
    uint8_t digits[8];
    size_t d = 0u;
    do {
        digits[d++] = (uint8_t)(num & 0x7fu);
        num >>= 7;
    } while (num != 0u);

    uint8_t ptag[10];
    size_t pt = 0u;
    ptag[pt++] = 0xffu; /* Private, constructed, high-tag-number */
    for (size_t i = d; i > 0u; --i) {
        ptag[pt++] = (uint8_t)(digits[i - 1u] | (i > 1u ? 0x80u : 0x00u));
    }
    return qcom_bbfw_der_wrap(ptag, pt, seq, seq_len, out, cap);
}

/* Build an unsigned ASN.1 DER IM4M manifest naming the board/chip/ECID identity. */
static inline int qcom_bbfw_build_im4m(uint32_t board_id, uint32_t chip_id, uint64_t ecid,
                                       uint8_t *out, size_t cap, size_t *len_out)
{
    if (!out || !len_out) return -EINVAL;
    *len_out = 0u;

    const struct {
        const char *name;
        uint64_t val;
    } items[5] = {
        { "BORD", (uint64_t)board_id },
        { "CEPO", 0u },
        { "CHIP", (uint64_t)chip_id },
        { "ECID", ecid },
        { "SDOM", 1u },
    };

    uint8_t props[256];
    size_t plen = 0u;
    for (unsigned i = 0; i < 5u; ++i) {
        uint8_t ival[16];
        const size_t ilen = qcom_bbfw_der_u64(items[i].val, ival, sizeof(ival));
        if (!ilen) return -ENOMEM;
        const size_t n = qcom_bbfw_der_named(items[i].name, ival, ilen, props + plen, sizeof(props) - plen);
        if (!n) return -ENOMEM;
        plen += n;
    }

    const uint8_t set_tag = 0x31u;
    const uint8_t seq_tag = 0x30u;
    const uint8_t oct_tag = 0x04u;

    uint8_t props_set[280], manp[320], manp_set[340], manb[380], manb_set[400];
    const size_t props_set_len = qcom_bbfw_der_wrap(&set_tag, 1u, props, plen, props_set, sizeof(props_set));
    const size_t manp_len = props_set_len ? qcom_bbfw_der_named("MANP", props_set, props_set_len, manp, sizeof(manp)) : 0u;
    const size_t manp_set_len = manp_len ? qcom_bbfw_der_wrap(&set_tag, 1u, manp, manp_len, manp_set, sizeof(manp_set)) : 0u;
    const size_t manb_len = manp_set_len ? qcom_bbfw_der_named("MANB", manp_set, manp_set_len, manb, sizeof(manb)) : 0u;
    const size_t manb_set_len = manb_len ? qcom_bbfw_der_wrap(&set_tag, 1u, manb, manb_len, manb_set, sizeof(manb_set)) : 0u;
    if (!manb_set_len) return -ENOMEM;

    uint8_t body[460];
    size_t blen = 0u;
    const uint8_t im4m_hdr[9] = { 0x16u, 0x04u, 'I', 'M', '4', 'M', 0x02u, 0x01u, 0x00u };
    memcpy(body + blen, im4m_hdr, sizeof(im4m_hdr));
    blen += sizeof(im4m_hdr);
    if (blen + manb_set_len + 4u > sizeof(body)) return -ENOMEM;
    memcpy(body + blen, manb_set, manb_set_len);
    blen += manb_set_len;
    blen += qcom_bbfw_der_wrap(&oct_tag, 1u, NULL, 0u, body + blen, sizeof(body) - blen);
    blen += qcom_bbfw_der_wrap(&seq_tag, 1u, NULL, 0u, body + blen, sizeof(body) - blen);

    const size_t total = qcom_bbfw_der_wrap(&seq_tag, 1u, body, blen, out, cap);
    if (!total) return -ENOSPC;
    *len_out = total;
    return 0;
}

static inline int qcom_bbfw_copy_file_atomic(const char *src_path, const char *dst_path)
{
    struct stat sst, dst_st;
    if (stat(src_path, &sst) != 0 || !S_ISREG(sst.st_mode) || sst.st_size <= 0) return -ENOENT;
    if (lstat(dst_path, &dst_st) == 0 && S_ISREG(dst_st.st_mode) && dst_st.st_size == sst.st_size) {
        return 0;
    }
    char partial[600];
    int pn = snprintf(partial, sizeof(partial), "%s.partial", dst_path);
    if (pn <= 0 || (size_t)pn >= sizeof(partial)) return -ENAMETOOLONG;

    int in_fd = open(src_path, O_RDONLY);
    if (in_fd < 0) return -errno;
    int out_fd = open(partial, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) {
        int e = -errno;
        close(in_fd);
        return e;
    }
    uint8_t buf[16384];
    int rc = 0;
    for (;;) {
        ssize_t r = read(in_fd, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) continue;
            rc = -errno;
            break;
        }
        if (r == 0) break;
        rc = qcom_bbfw_write_exact(out_fd, buf, (size_t)r);
        if (rc != 0) break;
    }
    if (rc == 0) (void)fsync(out_fd);
    close(out_fd);
    close(in_fd);
    if (rc != 0) {
        unlink(partial);
        return rc;
    }
    if (rename(partial, dst_path) != 0) {
        int e = -errno;
        unlink(partial);
        return e;
    }
    return 1;
}

static inline int qcom_bbfw_extract_entry(int zip_fd, off_t zip_size,
                                          uint32_t lfh_off, uint16_t method,
                                          uint32_t comp_size, uint32_t uncomp_size,
                                          uint32_t expected_crc, const char *dst_path)
{
    uint8_t lfh[30];
    if ((off_t)lfh_off + 30 > zip_size) return -EIO;
    int rc = qcom_bbfw_pread_exact(zip_fd, lfh, sizeof(lfh), (off_t)lfh_off);
    if (rc != 0) return rc;
    if (qcom_bbfw_le32(lfh) != 0x04034b50u) return -EPROTO;
    const uint16_t fn_len = qcom_bbfw_le16(lfh + 26u);
    const uint16_t ex_len = qcom_bbfw_le16(lfh + 28u);
    const off_t data_off = (off_t)lfh_off + 30 + fn_len + ex_len;
    if (data_off + (off_t)comp_size > zip_size) return -EIO;
    if (method != 0u && method != 8u) return -ENOTSUP;
    if (method == 0u && comp_size != uncomp_size) return -EPROTO;

    char partial[600];
    int pn = snprintf(partial, sizeof(partial), "%s.partial", dst_path);
    if (pn <= 0 || (size_t)pn >= sizeof(partial)) return -ENAMETOOLONG;

    int out_fd = open(partial, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) return -errno;

    enum { kInBuf = 65536, kOutBuf = 131072 };
    uint8_t *in_buf = (uint8_t *)malloc(kInBuf);
    uint8_t *out_buf = (method == 8u) ? (uint8_t *)malloc(kOutBuf) : NULL;
    if (!in_buf || (method == 8u && !out_buf)) {
        free(in_buf);
        free(out_buf);
        close(out_fd);
        unlink(partial);
        return -ENOMEM;
    }

    uLong crc = crc32(0L, Z_NULL, 0);
    uint32_t total_out = 0;
    uint32_t rem_in = comp_size;
    off_t cur_off = data_off;

    if (method == 0u) {
        while (rem_in > 0u) {
            const size_t take = rem_in < kInBuf ? rem_in : kInBuf;
            rc = qcom_bbfw_pread_exact(zip_fd, in_buf, take, cur_off);
            if (rc != 0) break;
            crc = crc32(crc, in_buf, (uInt)take);
            rc = qcom_bbfw_write_exact(out_fd, in_buf, take);
            if (rc != 0) break;
            cur_off += (off_t)take;
            rem_in -= (uint32_t)take;
            total_out += (uint32_t)take;
        }
    } else {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
            rc = -EIO;
        } else {
            int zrc = Z_OK;
            while (zrc != Z_STREAM_END) {
                if (zs.avail_in == 0u) {
                    if (rem_in == 0u) { rc = -EIO; break; }
                    const size_t take = rem_in < kInBuf ? rem_in : kInBuf;
                    rc = qcom_bbfw_pread_exact(zip_fd, in_buf, take, cur_off);
                    if (rc != 0) break;
                    cur_off += (off_t)take;
                    rem_in -= (uint32_t)take;
                    zs.next_in = in_buf;
                    zs.avail_in = (uInt)take;
                }
                zs.next_out = out_buf;
                zs.avail_out = kOutBuf;
                zrc = inflate(&zs, Z_NO_FLUSH);
                if (zrc != Z_OK && zrc != Z_STREAM_END) {
                    rc = -EPROTO;
                    break;
                }
                const size_t produced = (size_t)kOutBuf - zs.avail_out;
                if (produced > 0u) {
                    crc = crc32(crc, out_buf, (uInt)produced);
                    rc = qcom_bbfw_write_exact(out_fd, out_buf, produced);
                    if (rc != 0) break;
                    total_out += (uint32_t)produced;
                }
            }
            inflateEnd(&zs);
        }
    }

    if (rc == 0 && (total_out != uncomp_size || (uint32_t)crc != expected_crc)) {
        rc = -EPROTO;
    }
    if (rc == 0) (void)fsync(out_fd);

    free(in_buf);
    free(out_buf);
    close(out_fd);

    if (rc != 0) {
        unlink(partial);
        return rc;
    }
    if (rename(partial, dst_path) != 0) {
        rc = -errno;
        unlink(partial);
        return rc;
    }
    return 0;
}

/* Extract all top-level files from zip_path into dst_dir (skipping unchanged files by size). */
static inline int qcom_bbfw_extract_zip(const char *zip_path, const char *dst_dir,
                                        struct qcom_bbfw_stage_result *res)
{
    if (!zip_path || !dst_dir) return -EINVAL;
    if (res) memset(res, 0, sizeof(*res));

    int rc = qcom_bbfw_mkdir_p(dst_dir, 0755);
    if (rc != 0) return rc;

    int fd = open(zip_path, O_RDONLY);
    if (fd < 0) return -errno;

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 22) {
        close(fd);
        return -EINVAL;
    }

    const size_t tail_len = (size_t)(st.st_size > (off_t)(65535 + 22) ? (65535 + 22) : st.st_size);
    const off_t tail_off = st.st_size - (off_t)tail_len;
    uint8_t *tail = (uint8_t *)malloc(tail_len);
    if (!tail) {
        close(fd);
        return -ENOMEM;
    }
    rc = qcom_bbfw_pread_exact(fd, tail, tail_len, tail_off);
    if (rc != 0) {
        free(tail);
        close(fd);
        return rc;
    }

    int eocd_at = -1;
    for (int i = (int)tail_len - 22; i >= 0; --i) {
        if (qcom_bbfw_le32(tail + i) == 0x06054b50u) {
            const uint16_t comment_len = qcom_bbfw_le16(tail + i + 20);
            if ((size_t)i + 22u + comment_len == tail_len) {
                eocd_at = i;
                break;
            }
        }
    }
    if (eocd_at < 0) {
        free(tail);
        close(fd);
        return -EPROTO;
    }

    const uint32_t cd_size = qcom_bbfw_le32(tail + eocd_at + 12);
    const uint32_t cd_off = qcom_bbfw_le32(tail + eocd_at + 16);
    free(tail);

    if (cd_size == 0u || (off_t)cd_off + (off_t)cd_size > st.st_size || cd_size > (8u << 20)) {
        close(fd);
        return -EPROTO;
    }
    uint8_t *cd = (uint8_t *)malloc(cd_size);
    if (!cd) {
        close(fd);
        return -ENOMEM;
    }
    rc = qcom_bbfw_pread_exact(fd, cd, cd_size, (off_t)cd_off);
    if (rc != 0) {
        free(cd);
        close(fd);
        return rc;
    }

    uint32_t pos = 0;
    while (pos + 46u <= cd_size) {
        if (qcom_bbfw_le32(cd + pos) != 0x02014b50u) break;
        const uint16_t method = qcom_bbfw_le16(cd + pos + 10u);
        const uint32_t crc = qcom_bbfw_le32(cd + pos + 16u);
        const uint32_t comp_size = qcom_bbfw_le32(cd + pos + 20u);
        const uint32_t uncomp_size = qcom_bbfw_le32(cd + pos + 24u);
        const uint16_t fn_len = qcom_bbfw_le16(cd + pos + 28u);
        const uint16_t ex_len = qcom_bbfw_le16(cd + pos + 30u);
        const uint16_t cm_len = qcom_bbfw_le16(cd + pos + 32u);
        const uint32_t lfh_off = qcom_bbfw_le32(cd + pos + 42u);
        const uint32_t rec_len = 46u + fn_len + ex_len + cm_len;
        if (pos + rec_len > cd_size) break;

        const char *name = (const char *)(cd + pos + 46u);
        if (qcom_bbfw_safe_entry_name(name, fn_len)) {
            if (res) res->total_entries++;
            char dst_path[512];
            int n = snprintf(dst_path, sizeof(dst_path), "%s/%.*s", dst_dir, (int)fn_len, name);
            if (n > 0 && (size_t)n < sizeof(dst_path)) {
                struct stat est;
                if (lstat(dst_path, &est) == 0 && S_ISREG(est.st_mode) &&
                    (uint64_t)est.st_size == (uint64_t)uncomp_size) {
                    if (res) res->already_present++;
                } else {
                    int erc = qcom_bbfw_extract_entry(fd, st.st_size, lfh_off, method,
                                                      comp_size, uncomp_size, crc, dst_path);
                    if (erc == 0) {
                        if (res) res->extracted++;
                    } else {
                        if (res) res->failed++;
                    }
                }
            } else {
                if (res) res->failed++;
            }
        }
        pos += rec_len;
    }

    free(cd);
    close(fd);
    return (res && res->failed > 0u) ? -EIO : 0;
}

/* Read 96 uppercase hex characters (48-byte SHA-384 boot-manifest-hash) from manifest_hex_path. */
static inline int qcom_bbfw_read_manifest_hex(const char *manifest_hex_path, char out_hex[97])
{
    if (!manifest_hex_path || !out_hex) return -EINVAL;
    int fd = open(manifest_hex_path, O_RDONLY);
    if (fd < 0) return -errno;
    char raw[128];
    ssize_t r = read(fd, raw, sizeof(raw) - 1u);
    close(fd);
    if (r < 96) return -EINVAL;
    raw[r] = '\0';
    unsigned n = 0;
    for (ssize_t i = 0; i < r && n < 96u; ++i) {
        char c = raw[i];
        if (c == '\n' || c == '\r' || c == ' ' || c == '\t') continue;
        if (c >= 'a' && c <= 'f') c = (char)(c - 'a' + 'A');
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) return -EINVAL;
        out_hex[n++] = c;
    }
    if (n != 96u) return -EINVAL;
    out_hex[96] = '\0';
    return 0;
}

/* Locate <model>.Release.bbfw or versioned <model>-*.Release.bbfw inside dir. */
static inline int qcom_bbfw_find_in_dir(const char *dir, const char *model,
                                        char *out_path, size_t out_cap)
{
    if (!dir || !dir[0] || !model || !out_path || out_cap < 32u) return 0;
    int n = snprintf(out_path, out_cap, "%s/%s.Release.bbfw", dir, model);
    if (n > 0 && (size_t)n < out_cap && access(out_path, R_OK) == 0) return 1;

    DIR *d = opendir(dir);
    if (!d) return 0;
    const size_t mlen = strlen(model);
    const char *suffix = ".Release.bbfw";
    const size_t slen = strlen(suffix);
    int found = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        const size_t nlen = strlen(name);
        if (nlen <= mlen + slen) continue;
        if (strncmp(name, model, mlen) != 0) continue;
        if (name[mlen] != '-' && name[mlen] != '.' && name[mlen] != '_') continue;
        if (strcmp(name + nlen - slen, suffix) != 0) continue;
        int pn = snprintf(out_path, out_cap, "%s/%s", dir, name);
        if (pn > 0 && (size_t)pn < out_cap && access(out_path, R_OK) == 0) {
            found = 1;
            break;
        }
    }
    closedir(d);
    return found;
}

/* Atomically write <preboot_root>/active containing the 96-byte uppercase hex boot-manifest-hash. */
static inline int qcom_bbfw_stage_active(const char *preboot_root, const char hash_hex[97],
                                         int *written_out)
{
    if (written_out) *written_out = 0;
    if (!preboot_root || !preboot_root[0] || !hash_hex) return -EINVAL;
    char active_path[540];
    int an = snprintf(active_path, sizeof(active_path), "%s/active", preboot_root);
    if (an <= 0 || (size_t)an >= sizeof(active_path)) return -ENAMETOOLONG;
    int rc = qcom_bbfw_mkdir_p(preboot_root, 0755);
    if (rc != 0) return rc;
    int wrc = qcom_bbfw_write_bytes_atomic(active_path, (const uint8_t *)hash_hex, 96u);
    if (wrc < 0) return wrc;
    if (written_out) *written_out = (wrc > 0) ? 1 : 0;
    return 0;
}

/* Stage <update_dir>/<MavNN>*.Release.bbfw, apticket, and active pointer into <preboot_root>/<MANIFEST_HEX>/...
 * Supports optional live manifest hex (96 uppercase hex chars from IODeviceTree:/chosen)
 * and optional synthesized IM4M bytes (falling back to manifest_hex_path / apticket_src).
 * Stages into .<model>.staging and atomically renames to <model> on first boot so
 * CommCenter never observes a half-populated Baseband/<model> directory. */
static inline int qcom_bbfw_stage_preboot_ex(const char *manifest_hex_override,
                                             const char *manifest_hex_path,
                                             const uint8_t *im4m_bytes,
                                             size_t im4m_len,
                                             const char *apticket_src,
                                             const char *update_dir,
                                             const char *preboot_root,
                                             struct qcom_bbfw_stage_result *res)
{
    if (res) memset(res, 0, sizeof(*res));
    char hash_hex[97];
    int rc = -EINVAL;
    if (manifest_hex_override && strlen(manifest_hex_override) == 96u) {
        rc = 0;
        for (unsigned i = 0; i < 96u; ++i) {
            char c = manifest_hex_override[i];
            if (c >= 'a' && c <= 'f') c = (char)(c - 'a' + 'A');
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) { rc = -EINVAL; break; }
            hash_hex[i] = c;
        }
        hash_hex[96] = '\0';
    }
    if (rc != 0) {
        rc = qcom_bbfw_read_manifest_hex(manifest_hex_path, hash_hex);
        if (rc != 0) return -ENODATA;
    }

    /* Stage apticket.der BEFORE publishing Baseband/<model> (and even if .bbfw is missing). */
    int ticket_ok = 0, ticket_written = 0;
    {
        char cache_dir[512], ticket_dst[540];
        int cn = snprintf(cache_dir, sizeof(cache_dir), "%s/%s/System/Library/Caches", preboot_root, hash_hex);
        int tn = snprintf(ticket_dst, sizeof(ticket_dst), "%s/apticket.der", cache_dir);
        if (cn > 0 && (size_t)cn < sizeof(cache_dir) && tn > 0 && (size_t)tn < sizeof(ticket_dst)) {
            if (qcom_bbfw_mkdir_p(cache_dir, 0755) == 0) {
                int trc = -ENOENT;
                if (im4m_bytes && im4m_len > 0u) {
                    trc = qcom_bbfw_write_bytes_atomic(ticket_dst, im4m_bytes, im4m_len);
                } else if (apticket_src && apticket_src[0]) {
                    trc = qcom_bbfw_copy_file_atomic(apticket_src, ticket_dst);
                }
                if (trc >= 0) {
                    ticket_ok = 1;
                    ticket_written = (trc > 0) ? 1 : 0;
                }
            }
        }
    }

    static const char *const kModels[3] = { "Mav25", "Mav24", "Mav23" };
    /* Prefer stock OS standalone baseband archives over /private/var/ngpu/bbfw so a
     * stale or slim staged zip never shadows the complete 27-entry OS Mav25.Release.bbfw
     * required by libBBUpdaterDynamic (BBUEUR25UpdateSource::checkImagesForBootup). */
    const char *dirs[5] = {
        update_dir,
        "/usr/standalone/update",
        "/usr/standalone/update/Baseband",
        "/usr/local/standalone/firmware/Baseband",
        "/private/var/ngpu/bbfw",
    };
    char zip_path[512];
    const char *model = NULL;
    for (unsigned d = 0; d < 5u && !model; ++d) {
        if (!dirs[d] || !dirs[d][0]) continue;
        int dup = 0;
        for (unsigned prev = 0; prev < d; ++prev) {
            if (dirs[prev] && strcmp(dirs[prev], dirs[d]) == 0) { dup = 1; break; }
        }
        if (dup) continue;
        for (unsigned i = 0; i < 3u; ++i) {
            if (qcom_bbfw_find_in_dir(dirs[d], kModels[i], zip_path, sizeof(zip_path))) {
                model = kModels[i];
                break;
            }
        }
    }
    if (!model) {
        int active_written = 0;
        const int active_ok = (qcom_bbfw_stage_active(preboot_root, hash_hex, &active_written) == 0) ? 1 : 0;
        if (res) {
            res->apticket_staged = ticket_ok;
            res->apticket_written = ticket_written;
            res->active_staged = active_ok;
            res->active_written = active_written;
        }
        return -ENOENT;
    }

    char base_dir[512], fw_dir[540], stage_dir[560];
    int bn = snprintf(base_dir, sizeof(base_dir), "%s/%s/usr/local/standalone/firmware/Baseband",
                      preboot_root, hash_hex);
    int fn = snprintf(fw_dir, sizeof(fw_dir), "%s/%s", base_dir, model);
    int sn = snprintf(stage_dir, sizeof(stage_dir), "%s/.%s.staging", base_dir, model);
    if (bn <= 0 || (size_t)bn >= sizeof(base_dir) ||
        fn <= 0 || (size_t)fn >= sizeof(fw_dir) ||
        sn <= 0 || (size_t)sn >= sizeof(stage_dir)) {
        if (res) {
            res->apticket_staged = ticket_ok;
            res->apticket_written = ticket_written;
        }
        return -ENAMETOOLONG;
    }

    struct stat fst;
    if (lstat(fw_dir, &fst) == 0 && S_ISDIR(fst.st_mode)) {
        /* Boot #2+ or incremental repair: verify in place (lstat fast path). */
        rc = qcom_bbfw_extract_zip(zip_path, fw_dir, res);
    } else {
        /* Boot #1: stage atomically into .<model>.staging, then rename -> <model>. */
        rc = qcom_bbfw_extract_zip(zip_path, stage_dir, res);
        if (rc == 0 && (!res || res->failed == 0u)) {
            if (rename(stage_dir, fw_dir) != 0) rc = -errno;
        }
    }

    /* Publish <preboot_root>/active atomically AFTER <model> is in place. */
    int active_written = 0;
    const int active_ok = (qcom_bbfw_stage_active(preboot_root, hash_hex, &active_written) == 0) ? 1 : 0;
    if (res) {
        res->apticket_staged = ticket_ok;
        res->apticket_written = ticket_written;
        res->active_staged = active_ok;
        res->active_written = active_written;
    }
    return rc;
}

/* Stage <update_dir>/<MavNN>.Release.bbfw and <apticket_src> into <preboot_root>/<MANIFEST_HEX>/... */
static inline int qcom_bbfw_stage_preboot(const char *manifest_hex_path,
                                          const char *apticket_src,
                                          const char *update_dir,
                                          const char *preboot_root,
                                          struct qcom_bbfw_stage_result *res)
{
    return qcom_bbfw_stage_preboot_ex(NULL, manifest_hex_path, NULL, 0u,
                                      apticket_src, update_dir, preboot_root, res);
}

#ifdef __cplusplus
}
#endif

#endif /* QCOM_BBFW_STAGE_H */
