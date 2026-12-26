/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan+UBSan test for userspace/QcomBbfwStage.h (STORED + DEFLATE ZIP extraction,
 * path-traversal rejection, CRC-32 corruption detection, idempotent Boot #2 fast path,
 * and unsigned IM4M apticket staging). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>
#include "../userspace/QcomBbfwStage.h"

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static size_t append_zip_entry(uint8_t *buf, size_t at, const char *name,
                               const uint8_t *raw, size_t raw_len, uint16_t method,
                               uint32_t *out_lfh_off, uint32_t *out_comp_len, uint32_t *out_crc)
{
    uint8_t comp[4096];
    size_t comp_len = raw_len;
    if (method == 8u) {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        assert(deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
        zs.next_in = (Bytef *)raw;
        zs.avail_in = (uInt)raw_len;
        zs.next_out = comp;
        zs.avail_out = sizeof(comp);
        assert(deflate(&zs, Z_FINISH) == Z_STREAM_END);
        comp_len = sizeof(comp) - zs.avail_out;
        deflateEnd(&zs);
    } else {
        memcpy(comp, raw, raw_len);
    }
    const uint32_t crc = (uint32_t)crc32(0L, raw, (uInt)raw_len);
    const uint16_t fn_len = (uint16_t)strlen(name);
    *out_lfh_off = (uint32_t)at;
    *out_comp_len = (uint32_t)comp_len;
    *out_crc = crc;

    memset(buf + at, 0, 30);
    put32(buf + at + 0, 0x04034b50u);
    put16(buf + at + 4, 20u);
    put16(buf + at + 8, method);
    put32(buf + at + 14, crc);
    put32(buf + at + 18, (uint32_t)comp_len);
    put32(buf + at + 22, (uint32_t)raw_len);
    put16(buf + at + 26, fn_len);
    memcpy(buf + at + 30, name, fn_len);
    memcpy(buf + at + 30 + fn_len, comp, comp_len);
    return at + 30 + fn_len + comp_len;
}

static size_t build_test_zip(uint8_t *buf, int corrupt_crc)
{
    const char *names[3] = { "Info.plist", "sequencer_ram.elf", "../escape.bin" };
    const uint8_t d0[] = "<plist><dict><key>ChipId</key><string>0x001F30E1</string></dict></plist>";
    const uint8_t d1[] = "\x7f""ELF\x02\x01\x01\x00test-deflated-mav25-image-payload-repeat-repeat-repeat-repeat";
    const uint8_t d2[] = "should-be-rejected";
    const uint8_t *raws[3] = { d0, d1, d2 };
    const size_t lens[3] = { sizeof(d0) - 1, sizeof(d1) - 1, sizeof(d2) - 1 };
    const uint16_t methods[3] = { 0u, 8u, 0u };
    uint32_t offs[3], clens[3], crcs[3];

    size_t at = 0;
    for (unsigned i = 0; i < 3u; ++i) {
        at = append_zip_entry(buf, at, names[i], raws[i], lens[i], methods[i], &offs[i], &clens[i], &crcs[i]);
    }
    if (corrupt_crc) crcs[1] ^= 0x12345678u;

    const uint32_t cd_off = (uint32_t)at;
    for (unsigned i = 0; i < 3u; ++i) {
        const uint16_t fn_len = (uint16_t)strlen(names[i]);
        memset(buf + at, 0, 46);
        put32(buf + at + 0, 0x02014b50u);
        put16(buf + at + 4, 20u);
        put16(buf + at + 6, 20u);
        put16(buf + at + 10, methods[i]);
        put32(buf + at + 16, crcs[i]);
        put32(buf + at + 20, clens[i]);
        put32(buf + at + 24, (uint32_t)lens[i]);
        put16(buf + at + 28, fn_len);
        put32(buf + at + 42, offs[i]);
        memcpy(buf + at + 46, names[i], fn_len);
        at += 46 + fn_len;
    }
    const uint32_t cd_size = (uint32_t)at - cd_off;
    memset(buf + at, 0, 22);
    put32(buf + at + 0, 0x06054b50u);
    put16(buf + at + 8, 3u);
    put16(buf + at + 10, 3u);
    put32(buf + at + 12, cd_size);
    put32(buf + at + 16, cd_off);
    return at + 22;
}

static void write_file_bytes(const char *path, const void *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    assert(qcom_bbfw_write_exact(fd, data, len) == 0);
    close(fd);
}

int main(void)
{
    char tmpl[] = "/tmp/qcom_bbfw_test_XXXXXX";
    char *root = mkdtemp(tmpl);
    assert(root != NULL);

    char manifest_path[256], ticket_path[256], update_dir[256], preboot_root[256], zip_path[256];
    snprintf(manifest_path, sizeof(manifest_path), "%s/bbfw-manifest.hex", root);
    snprintf(ticket_path, sizeof(ticket_path), "%s/bbfw-apticket.der", root);
    snprintf(update_dir, sizeof(update_dir), "%s/update", root);
    snprintf(preboot_root, sizeof(preboot_root), "%s/preboot", root);
    assert(qcom_bbfw_mkdir_p(update_dir, 0755) == 0);
    assert(qcom_bbfw_mkdir_p(preboot_root, 0755) == 0);

    const char *hex_lower = "a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f90a1b2c3d4e5f60718293a4b5c6d7e8f90\n";
    const char *hex_upper = "A1B2C3D4E5F60718293A4B5C6D7E8F90A1B2C3D4E5F60718293A4B5C6D7E8F90A1B2C3D4E5F60718293A4B5C6D7E8F90";
    write_file_bytes(manifest_path, hex_lower, strlen(hex_lower));
    const uint8_t ticket_bytes[16] = { 0x30, 0x0e, 0x16, 0x04, 'I', 'M', '4', 'M', 0x02, 0x01, 0x00, 0x31, 0x00, 0x04, 0x00, 0x30 };
    write_file_bytes(ticket_path, ticket_bytes, sizeof(ticket_bytes));

    uint8_t zip_buf[16384];
    const size_t zip_len = build_test_zip(zip_buf, 0);
    snprintf(zip_path, sizeof(zip_path), "%s/Mav25.Release.bbfw", update_dir);
    write_file_bytes(zip_path, zip_buf, zip_len);

    /* Boot #1: extracts STORED + DEFLATE entries, skips ../escape.bin, copies apticket.der, writes active */
    struct qcom_bbfw_stage_result res;
    assert(qcom_bbfw_stage_preboot(manifest_path, ticket_path, update_dir, preboot_root, &res) == 0);
    assert(res.total_entries == 2u);
    assert(res.extracted == 2u);
    assert(res.already_present == 0u);
    assert(res.failed == 0u);
    assert(res.apticket_staged == 1);
    assert(res.apticket_written == 1);
    assert(res.active_staged == 1);
    assert(res.active_written == 1);

    char check_path[512];
    snprintf(check_path, sizeof(check_path), "%s/active", preboot_root);
    struct stat st;
    assert(stat(check_path, &st) == 0 && st.st_size == 96);
    {
        char active_buf[97];
        memset(active_buf, 0, sizeof(active_buf));
        int afd = open(check_path, O_RDONLY);
        assert(afd >= 0);
        assert(qcom_bbfw_pread_exact(afd, active_buf, 96u, 0) == 0);
        close(afd);
        assert(memcmp(active_buf, hex_upper, 96u) == 0);
    }
    snprintf(check_path, sizeof(check_path), "%s/active.partial", preboot_root);
    assert(stat(check_path, &st) != 0);

    snprintf(check_path, sizeof(check_path), "%s/%s/usr/local/standalone/firmware/Baseband/Mav25/sequencer_ram.elf",
             preboot_root, hex_upper);
    assert(stat(check_path, &st) == 0 && st.st_size > 10);
    snprintf(check_path, sizeof(check_path), "%s/%s/usr/local/standalone/firmware/Baseband/escape.bin",
             preboot_root, hex_upper);
    assert(stat(check_path, &st) != 0);
    snprintf(check_path, sizeof(check_path), "%s/%s/System/Library/Caches/apticket.der",
             preboot_root, hex_upper);
    assert(stat(check_path, &st) == 0 && st.st_size == (off_t)sizeof(ticket_bytes));

    /* Verify atomic staging directory was renamed and left no .Mav25.staging behind */
    snprintf(check_path, sizeof(check_path), "%s/%s/usr/local/standalone/firmware/Baseband/.Mav25.staging",
             preboot_root, hex_upper);
    assert(stat(check_path, &st) != 0);

    /* Boot #2: idempotent fast-path skips all already-present files and reports 0 new writes */
    assert(qcom_bbfw_stage_preboot(manifest_path, ticket_path, update_dir, preboot_root, &res) == 0);
    assert(res.total_entries == 2u);
    assert(res.extracted == 0u);
    assert(res.already_present == 2u);
    assert(res.failed == 0u);
    assert(res.apticket_staged == 1);
    assert(res.apticket_written == 0);
    assert(res.active_staged == 1);
    assert(res.active_written == 0);

    /* Unsigned IM4M DER synthesis: verify exact ASN.1 DER structure, MSB padding, and override path */
    uint8_t im4m_a[512], im4m_b[512];
    size_t im4m_a_len = 0, im4m_b_len = 0;
    assert(qcom_bbfw_build_im4m(0x08u, 0x8150u, 0x0000000000000001ULL, im4m_a, sizeof(im4m_a), &im4m_a_len) == 0);
    assert(im4m_a_len > 100u && im4m_a_len < 256u);
    assert(im4m_a[0] == 0x30u); /* SEQUENCE */
    /* Confirm IA5 "IM4M" + INTEGER 0 header right after SEQUENCE length */
    const size_t hdr_off = (im4m_a[1] < 0x80u) ? 2u : (2u + (im4m_a[1] & 0x7fu));
    assert(memcmp(im4m_a + hdr_off, "\x16\x04IM4M\x02\x01\x00", 9u) == 0);
    /* Confirm CHIP=0x8150 has positive DER leading 0x00 byte: 0x02 0x03 0x00 0x81 0x50 */
    int found_chip = 0;
    for (size_t i = 0; i + 5u <= im4m_a_len; ++i) {
        if (im4m_a[i] == 0x02u && im4m_a[i + 1u] == 0x03u &&
            im4m_a[i + 2u] == 0x00u && im4m_a[i + 3u] == 0x81u && im4m_a[i + 4u] == 0x50u) {
            found_chip = 1;
            break;
        }
    }
    assert(found_chip == 1);

    /* Live ECID high-bit test + manifest_hex_override + im4m_bytes staging */
    assert(qcom_bbfw_build_im4m(0x08u, 0x8150u, 0x8000000000000001ULL, im4m_b, sizeof(im4m_b), &im4m_b_len) == 0);
    assert(im4m_b_len >= im4m_a_len + 8u && im4m_b_len <= im4m_a_len + 12u); /* +8 value bytes + enclosing DER length bytes */
    assert(qcom_bbfw_stage_preboot_ex(hex_upper, "/nonexistent/manifest.hex",
                                      im4m_b, im4m_b_len, NULL,
                                      update_dir, preboot_root, &res) == 0);
    assert(res.already_present == 2u && res.extracted == 0u &&
           res.apticket_staged == 1 && res.apticket_written == 1 &&
           res.active_staged == 1 && res.active_written == 0);
    snprintf(check_path, sizeof(check_path), "%s/%s/System/Library/Caches/apticket.der",
             preboot_root, hex_upper);
    assert(stat(check_path, &st) == 0 && (size_t)st.st_size == im4m_b_len);

    /* New manifest hash updates <preboot_root>/active atomically with active_written == 1 */
    const char *hex_next = "F0E1D2C3B4A5968778695A4B3C2D1E0FF0E1D2C3B4A5968778695A4B3C2D1E0FF0E1D2C3B4A5968778695A4B3C2D1E0F";
    assert(qcom_bbfw_stage_preboot_ex(hex_next, "/nonexistent/manifest.hex",
                                      im4m_b, im4m_b_len, NULL,
                                      update_dir, preboot_root, &res) == 0);
    assert(res.extracted == 2u && res.apticket_staged == 1 && res.apticket_written == 1 &&
           res.active_staged == 1 && res.active_written == 1);
    snprintf(check_path, sizeof(check_path), "%s/active", preboot_root);
    {
        char active_buf[97];
        memset(active_buf, 0, sizeof(active_buf));
        int afd = open(check_path, O_RDONLY);
        assert(afd >= 0);
        assert(qcom_bbfw_pread_exact(afd, active_buf, 96u, 0) == 0);
        close(afd);
        assert(memcmp(active_buf, hex_next, 96u) == 0);
    }

    /* Corrupted CRC-32 must fail cleanly without leaving partial/corrupt target behind */
    char bad_dir[256];
    snprintf(bad_dir, sizeof(bad_dir), "%s/bad", root);
    const size_t bad_len = build_test_zip(zip_buf, 1);
    snprintf(zip_path, sizeof(zip_path), "%s/bad.zip", root);
    write_file_bytes(zip_path, zip_buf, bad_len);
    assert(qcom_bbfw_extract_zip(zip_path, bad_dir, &res) != 0);
    assert(res.failed == 1u);
    snprintf(check_path, sizeof(check_path), "%s/sequencer_ram.elf", bad_dir);
    assert(stat(check_path, &st) != 0);

    /* Existing read-only parent prefix test: chmod 0555 parent must NOT fail qcom_bbfw_mkdir_p
     * on a writable subdirectory (mirrors iOS RO APFS "/" -> RW "/private/var/ngpu/preboot"). */
    char ro_parent[256], rw_child[256], leaf_dir[256];
    snprintf(ro_parent, sizeof(ro_parent), "%s/ro_root", root);
    snprintf(rw_child, sizeof(rw_child), "%s/writable", ro_parent);
    snprintf(leaf_dir, sizeof(leaf_dir), "%s/a/b/c", rw_child);
    assert(qcom_bbfw_mkdir_p(rw_child, 0755) == 0);
    assert(chmod(ro_parent, 0555) == 0);
    assert(qcom_bbfw_mkdir_p(leaf_dir, 0755) == 0);
    assert(stat(leaf_dir, &st) == 0 && S_ISDIR(st.st_mode));
    assert(chmod(ro_parent, 0755) == 0);

    /* Incremental repair test: simulate upgrading from a 2-entry slim archive to a
     * 4-entry full archive (adding qdsp6sw.mbn + 0-byte Options.plist) on persistent userdata.
     * Existing 2 entries must be skipped via lstat fast path while the 2 missing entries extract. */
    {
        char full_dir[256], full_zip[256];
        snprintf(full_dir, sizeof(full_dir), "%s/full_update", root);
        assert(qcom_bbfw_mkdir_p(full_dir, 0755) == 0);
        const char *fnames[4] = { "Info.plist", "sequencer_ram.elf", "qdsp6sw.mbn", "Options.plist" };
        const uint8_t f0[] = "<plist><dict><key>ChipId</key><string>0x001F30E1</string></dict></plist>";
        const uint8_t f1[] = "\x7f""ELF\x02\x01\x01\x00test-deflated-mav25-image-payload-repeat-repeat-repeat-repeat";
        const uint8_t f2[] = "QDSP6SW-MAV25-MODEM-PAYLOAD-0123456789abcdef0123456789abcdef";
        const uint8_t f3[] = "";
        const uint8_t *fraws[4] = { f0, f1, f2, f3 };
        const size_t flens[4] = { sizeof(f0) - 1, sizeof(f1) - 1, sizeof(f2) - 1, 0u };
        const uint16_t fmethods[4] = { 0u, 8u, 8u, 0u };
        uint32_t foffs[4], fclens[4], fcrcs[4];
        size_t fat = 0;
        for (unsigned i = 0; i < 4u; ++i) {
            fat = append_zip_entry(zip_buf, fat, fnames[i], fraws[i], flens[i], fmethods[i],
                                   &foffs[i], &fclens[i], &fcrcs[i]);
        }
        const uint32_t fcd_off = (uint32_t)fat;
        for (unsigned i = 0; i < 4u; ++i) {
            const uint16_t fn_len = (uint16_t)strlen(fnames[i]);
            memset(zip_buf + fat, 0, 46);
            put32(zip_buf + fat + 0, 0x02014b50u);
            put16(zip_buf + fat + 4, 20u);
            put16(zip_buf + fat + 6, 20u);
            put16(zip_buf + fat + 10, fmethods[i]);
            put32(zip_buf + fat + 16, fcrcs[i]);
            put32(zip_buf + fat + 20, fclens[i]);
            put32(zip_buf + fat + 24, (uint32_t)flens[i]);
            put16(zip_buf + fat + 28, fn_len);
            put32(zip_buf + fat + 42, foffs[i]);
            memcpy(zip_buf + fat + 46, fnames[i], fn_len);
            fat += 46 + fn_len;
        }
        const uint32_t fcd_size = (uint32_t)fat - fcd_off;
        memset(zip_buf + fat, 0, 22);
        put32(zip_buf + fat + 0, 0x06054b50u);
        put16(zip_buf + fat + 8, 4u);
        put16(zip_buf + fat + 10, 4u);
        put32(zip_buf + fat + 12, fcd_size);
        put32(zip_buf + fat + 16, fcd_off);
        fat += 22;

        snprintf(full_zip, sizeof(full_zip), "%s/Mav25.Release.bbfw", full_dir);
        write_file_bytes(full_zip, zip_buf, fat);

        assert(qcom_bbfw_stage_preboot_ex(hex_upper, "/nonexistent/manifest.hex",
                                          im4m_b, im4m_b_len, NULL,
                                          full_dir, preboot_root, &res) == 0);
        assert(res.total_entries == 4u);
        assert(res.already_present == 2u);
        assert(res.extracted == 2u);
        assert(res.failed == 0u);
        snprintf(check_path, sizeof(check_path), "%s/%s/usr/local/standalone/firmware/Baseband/Mav25/qdsp6sw.mbn",
                 preboot_root, hex_upper);
        assert(stat(check_path, &st) == 0 && (size_t)st.st_size == flens[2]);
        snprintf(check_path, sizeof(check_path), "%s/%s/usr/local/standalone/firmware/Baseband/Mav25/Options.plist",
                 preboot_root, hex_upper);
        assert(stat(check_path, &st) == 0 && st.st_size == 0);
    }

    /* Non-directory prefix must still fail cleanly with -ENOTDIR */
    char file_prefix[256], bad_under_file[256];
    snprintf(file_prefix, sizeof(file_prefix), "%s/not_a_dir", root);
    snprintf(bad_under_file, sizeof(bad_under_file), "%s/sub", file_prefix);
    write_file_bytes(file_prefix, "x", 1u);
    assert(qcom_bbfw_mkdir_p(bad_under_file, 0755) == -ENOTDIR);

    printf("PASS QcomBbfwStage (STORED + DEFLATE + atomic rename + IM4M DER + RO-parent mkdir_p + traversal guard + CRC32 + incremental repair + 0-byte + Boot #2 fast-path)\n");
    return 0;
}
