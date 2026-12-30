// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define HAKIOS_FP_USERSPACE 1
#include "HakiosFairPlayCore.h"

static void
put_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static size_t
make_supf(uint8_t variant, uint8_t *out, size_t capacity)
{
    const uint32_t arch_bytes = (variant == 3u) ? 64u : 44u;
    const size_t total = 12u + 4u + (size_t)arch_bytes;
    assert(out != NULL && capacity >= total);
    memset(out, 0, total);
    out[0] = variant;
    put_be32(out + 4u, 8u + arch_bytes);
    put_be32(out + 8u, 1u);
    put_be32(out + 12u, arch_bytes);
    put_be32(out + 16u, HAKIOS_FP_CPU_TYPE_ARM64);
    put_be32(out + 20u, 0u);
    size_t cursor = 24u;
    if (variant == 3u) {
        for (size_t i = 0u; i < 20u; i++) {
            out[cursor + i] = (uint8_t)(0x80u + (uint8_t)i);
        }
        cursor += 20u;
    }
    put_be32(out + cursor, 1u);
    cursor += 4u;
    for (size_t i = 0u; i < HAKIOS_FP_RECORD_BYTES; i++) {
        out[cursor + i] = (uint8_t)i;
    }
    return total;
}

static void
test_crypto_and_abi(void)
{
    static const uint8_t aes_key[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f
    };
    static const uint8_t aes_plain[16] = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff
    };
    static const uint8_t aes_cipher[16] = {
        0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04, 0x30,
        0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4, 0xc5, 0x5a
    };
    static const uint8_t cbc_key[16] = {
        0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6,
        0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c
    };
    static const uint8_t cbc_iv[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f
    };
    static const uint8_t cbc_cipher[16] = {
        0x76, 0x49, 0xab, 0xac, 0x81, 0x19, 0xb2, 0x46,
        0xce, 0xe9, 0x8e, 0x9b, 0x12, 0xe9, 0x19, 0x7d
    };
    static const uint8_t cbc_plain[16] = {
        0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96,
        0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a
    };
    static const uint8_t md5_abc[16] = {
        0x90, 0x01, 0x50, 0x98, 0x3c, 0xd2, 0x4f, 0xb0,
        0xd6, 0x96, 0x3f, 0x7d, 0x28, 0xe1, 0x7f, 0x72
    };
    uint8_t output[32];
    uint8_t md5[16];

    assert(sizeof(struct hakios_fp_reg_req) == 96u);
    assert(sizeof(struct hakios_fp_unreg_req) == 32u);
    assert(sizeof(struct hakios_fp_stats) == 80u);
    assert(offsetof(struct hakios_fp_reg_req, dev) == 12u);
    assert(offsetof(struct hakios_fp_reg_req, work16) == 64u);
    assert(offsetof(struct hakios_fp_reg_req, records_user_addr) == 80u);
    assert(HAKIOS_FP_IOC_REGISTER == 0x80604601u);
    assert(HAKIOS_FP_IOC_UNREGISTER == 0x80204602u);
    assert(HAKIOS_FP_IOC_FLUSH_ALL == 0x20004603u);
    assert(HAKIOS_FP_IOC_GET_STATS == 0x40504604u);

    assert(hakios_fp_aes128_ecb_encrypt(aes_key, aes_plain, output) == HAKIOS_FP_OK);
    assert(memcmp(output, aes_cipher, sizeof(aes_cipher)) == 0);
    assert(hakios_fp_aes128_cbc_decrypt(cbc_key, cbc_iv, cbc_cipher,
        output, sizeof(cbc_cipher)) == HAKIOS_FP_OK);
    assert(memcmp(output, cbc_plain, sizeof(cbc_plain)) == 0);
    hakios_fp_md5((const uint8_t *)"abc", 3u, md5);
    assert(memcmp(md5, md5_abc, sizeof(md5_abc)) == 0);
    assert(hakios_fp_aes128_cbc_decrypt(cbc_key, cbc_iv, cbc_cipher,
        output, 15u) == HAKIOS_FP_ERR_INVAL);
}

static void
test_supf_v3_v5(void)
{
    uint8_t bytes[96];
    HakiosFpSupf parsed;
    const HakiosFpSupfArch *arch;
    size_t len = make_supf(3u, bytes, sizeof(bytes));
    assert(hakios_fp_parse_supf(bytes, len, &parsed) == HAKIOS_FP_OK);
    assert(parsed.variant == 3u && parsed.arch_count == 1u);
    arch = hakios_fp_supf_find_arch(&parsed, HAKIOS_FP_CPU_TYPE_ARM64, 0u);
    assert(arch != NULL && arch->page_count == 1u && arch->has_sig_sha1);
    assert(arch->records_offset + HAKIOS_FP_RECORD_BYTES <= len);

    len = make_supf(5u, bytes, sizeof(bytes));
    assert(hakios_fp_parse_supf(bytes, len, &parsed) == HAKIOS_FP_OK);
    assert(parsed.variant == 5u && parsed.arch_count == 1u);
    arch = hakios_fp_supf_find_arch(&parsed, HAKIOS_FP_CPU_TYPE_ARM64, 0u);
    assert(arch != NULL && arch->page_count == 1u && !arch->has_sig_sha1);

    bytes[0] = 4u;
    assert(hakios_fp_parse_supf(bytes, len, &parsed) == HAKIOS_FP_ERR_FORMAT);
    assert(hakios_fp_parse_supf(bytes, 11u, &parsed) == HAKIOS_FP_ERR_INVAL);
}

static void
test_registry_and_error_paths(void)
{
    HakiosFpRegistry registry;
    HakiosFpPageRecord record;
    struct hakios_fp_reg_req req;
    struct hakios_fp_stats stats;
    uint8_t src[HAKIOS_FP_PAGE_SIZE];
    uint8_t dst[HAKIOS_FP_PAGE_SIZE];
    uint64_t handle;

    memset(&record, 0x39, sizeof(record));
    memset(&req, 0, sizeof(req));
    req.magic = HAKIOS_FP_ABI_MAGIC;
    req.version = HAKIOS_FP_ABI_VERSION;
    req.dev = 7u;
    req.ino = 99u;
    req.file_size = 8192u;
    req.slice_offset = 0u;
    req.cpu_type = HAKIOS_FP_CPU_TYPE_ARM64;
    req.cryptoff = HAKIOS_FP_PAGE_SIZE;
    req.cryptsize = HAKIOS_FP_PAGE_SIZE;
    req.page_count = 1u;
    memset(req.work16, 0x17, sizeof(req.work16));
    req.records_user_addr = 1u;
    req.records_bytes = HAKIOS_FP_RECORD_BYTES;

    assert(hakios_fp_registry_init(&registry, NULL, NULL) == HAKIOS_FP_OK);
    assert(hakios_fp_validate_reg_req(&req) == HAKIOS_FP_OK);
    assert(hakios_fp_registry_register_req(&registry, &req, &record, &handle) == HAKIOS_FP_OK);
    assert(handle != 0u);
    assert(hakios_fp_registry_lookup_handle(&registry, (int32_t)req.dev, 0,
        req.ino, req.file_size, req.cpu_type, req.cpu_subtype) == handle);

    memset(src, 0x5a, sizeof(src));
    memset(dst, 0xa5, sizeof(dst));
    assert(hakios_fp_pager_decrypt_handle(&registry, handle, src, dst, 0u) == 0);
    assert(memcmp(src, dst, sizeof(src)) == 0);
    assert(hakios_fp_pager_decrypt_handle(&registry, handle, src, dst,
        2u * HAKIOS_FP_PAGE_SIZE) == HAKIOS_FP_ERR_BOUNDS);
    assert(hakios_fp_snapshot_page(&registry, handle, 1u, (HakiosFpPageSnapshot *)dst) ==
        HAKIOS_FP_ERR_INVAL);

    req.magic = 0u;
    assert(hakios_fp_validate_reg_req(&req) == HAKIOS_FP_ERR_FORMAT);
    req.magic = HAKIOS_FP_ABI_MAGIC;
    req.records_bytes = HAKIOS_FP_RECORD_BYTES - 1u;
    assert(hakios_fp_validate_reg_req(&req) == HAKIOS_FP_ERR_BOUNDS);
    req.records_bytes = HAKIOS_FP_RECORD_BYTES;
    req.reserved0 = 1u;
    assert(hakios_fp_validate_reg_req(&req) == HAKIOS_FP_ERR_INVAL);
    req.reserved0 = 0u;

    hakios_fp_export_uapi_stats(&registry, &stats);
    assert(stats.reg_count == 1u && stats.max_entries == HAKIOS_FP_MAX_ENTRIES);
    assert(stats.total_pages == 1u && stats.total_rec_bytes == HAKIOS_FP_RECORD_BYTES);
    assert(hakios_fp_registry_flush_all(&registry) == 1u);
    hakios_fp_export_uapi_stats(&registry, &stats);
    assert(stats.reg_count == 0u && stats.total_pages == 0u);
    hakios_fp_registry_destroy(&registry);
}

static void
test_registry_capacity(void)
{
    HakiosFpRegistry registry;
    HakiosFpPageRecord record;
    struct hakios_fp_reg_req req;

    memset(&record, 0x11, sizeof(record));
    memset(&req, 0, sizeof(req));
    req.magic = HAKIOS_FP_ABI_MAGIC;
    req.version = HAKIOS_FP_ABI_VERSION;
    req.dev = 1u;
    req.file_size = 8192u;
    req.cpu_type = HAKIOS_FP_CPU_TYPE_ARM64;
    req.cryptoff = HAKIOS_FP_PAGE_SIZE;
    req.cryptsize = HAKIOS_FP_PAGE_SIZE;
    req.page_count = 1u;
    req.records_user_addr = 1u;
    req.records_bytes = HAKIOS_FP_RECORD_BYTES;
    memset(req.work16, 0x22, sizeof(req.work16));

    assert(hakios_fp_registry_init(&registry, NULL, NULL) == HAKIOS_FP_OK);
    for (uint32_t i = 0u; i < HAKIOS_FP_MAX_ENTRIES; i++) {
        req.ino = 1000u + i;
        assert(hakios_fp_registry_register_req(&registry, &req, &record, NULL) == HAKIOS_FP_OK);
    }
    req.ino = 1000u + HAKIOS_FP_MAX_ENTRIES;
    assert(hakios_fp_registry_register_req(&registry, &req, &record, NULL) == HAKIOS_FP_ERR_FULL);
    assert(hakios_fp_registry_flush_all(&registry) == HAKIOS_FP_MAX_ENTRIES);
    hakios_fp_registry_destroy(&registry);
}

int
main(void)
{
    test_crypto_and_abi();
    test_supf_v3_v5();
    test_registry_and_error_paths();
    test_registry_capacity();
    puts("PASS: nuwa Hakios FairPlay kernel core host regression");
    return 0;
}
