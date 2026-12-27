// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 GIT-LINCC & contributors
#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "../NuwaFairPlayHooksCore.h"

static void test_variant_decision(void) {
    assert(nuwa_fp_should_rewrite_variant(1, 1, 1, 8u, 9u));
    assert(!nuwa_fp_should_rewrite_variant(0, 1, 1, 8u, 9u));
    assert(!nuwa_fp_should_rewrite_variant(1, 0, 1, 8u, 9u));
    assert(!nuwa_fp_should_rewrite_variant(1, 1, 0, 8u, 9u));
    assert(!nuwa_fp_should_rewrite_variant(1, 1, 1, 0u, 9u));
    assert(!nuwa_fp_should_rewrite_variant(1, 1, 1, 8u, 0u));
}

static void test_lru(void) {
    nuwa_fp_sinf_lru lru;
    uint8_t data[NUWA_FP_SINF_LRU_CAPACITY + 1u][16];
    nuwa_fp_sinf_lru_init(&lru);
    for (size_t i = 0u; i < NUWA_FP_SINF_LRU_CAPACITY; ++i) {
        memset(data[i], (int)(i + 1u), sizeof(data[i]));
        assert(nuwa_fp_sinf_lru_put(&lru, (uint64_t)i + 10u, data[i], sizeof(data[i])));
    }
    assert(nuwa_fp_sinf_lru_get(&lru, 10u) != NULL);
    memset(data[NUWA_FP_SINF_LRU_CAPACITY], 0x55, sizeof(data[0]));
    assert(nuwa_fp_sinf_lru_put(&lru, 99u, data[NUWA_FP_SINF_LRU_CAPACITY], sizeof(data[0])));
    assert(nuwa_fp_sinf_lru_get(&lru, 10u) != NULL);
    assert(nuwa_fp_sinf_lru_get(&lru, 11u) == NULL);
    assert(nuwa_fp_sinf_lru_get(&lru, 99u) != NULL);
    assert(!nuwa_fp_sinf_lru_put(&lru, 0u, data[0], sizeof(data[0])));
    assert(!nuwa_fp_sinf_lru_put(&lru, 1u, data[0], 0u));
    assert(!nuwa_fp_sinf_size_valid(NUWA_FP_SINF_MAX_BYTES + 1u));
}

static void test_paths(void) {
    char path[256];
    uint64_t item = 0u;
    assert(nuwa_fp_format_sinf_path(UINT64_C(123456789), path, sizeof(path)));
    assert(strcmp(path, "/private/var/tmp/rw_sinf_123456789.bin") == 0);
    assert(nuwa_fp_parse_sinf_path(path, &item) && item == UINT64_C(123456789));
    assert(!nuwa_fp_parse_sinf_path("/private/var/tmp/rw_sinf_0.bin", &item));
    assert(!nuwa_fp_parse_sinf_path("/private/var/tmp/rw_sinf_4.bin/../x", &item));
    assert(nuwa_fp_path_is_safe_bundle("/private/var/containers/Bundle/Application/ABC/Example.app"));
    assert(!nuwa_fp_path_is_safe_bundle("/private/var/containers/Bundle/Application/../Example.app"));
    assert(!nuwa_fp_path_is_safe_bundle("/private/var/containers/Bundle/Application/ABC/Example.app/"));
    assert(!nuwa_fp_path_is_safe_bundle("/var/containers/Bundle/Application/ABC/Example.app"));
    assert(nuwa_fp_format_marker_path(42u, 7u, path, sizeof(path)));
    assert(strcmp(path, "/private/var/containers/Bundle/Application/.rw_fpdec_req_42_7") == 0);
    assert(!nuwa_fp_format_marker_path(0u, 7u, path, sizeof(path)));
}

static void test_enroll_json(void) {
    char body[2048];
    assert(nuwa_fp_build_auto_enroll_json(1234u, "YWJjZA==", NULL, "001122aAbBcC", body, sizeof(body)));
    assert(strcmp(body, "{\"dsid\":\"1234\",\"keybag_b64\":\"YWJjZA==\",\"hw_hex\":\"001122aAbBcC\"}") == 0);
    assert(nuwa_fp_build_auto_enroll_json(1234u, NULL,
        "/private/var/tmp/rw_keybag_123_2.bin", NULL, body, sizeof(body)));
    assert(strcmp(body, "{\"dsid\":\"1234\",\"keybag_path\":\"/private/var/tmp/rw_keybag_123_2.bin\"}") == 0);
    assert(!nuwa_fp_build_auto_enroll_json(0u, "YWJjZA==", NULL, NULL, body, sizeof(body)));
    assert(!nuwa_fp_build_auto_enroll_json(1234u, "YWJjZA==", "/private/var/tmp/rw_keybag_1.bin", NULL, body, sizeof(body)));
    assert(!nuwa_fp_build_auto_enroll_json(1234u, NULL, "/tmp/other-keybag.bin", NULL, body, sizeof(body)));
    assert(!nuwa_fp_build_auto_enroll_json(1234u, "not-base64?", NULL, NULL, body, sizeof(body)));
    assert(!nuwa_fp_build_auto_enroll_json(1234u, "YWJjZA==", NULL, "bad", body, sizeof(body)));
    assert(!nuwa_fp_build_auto_enroll_json(1234u, "YWJjZA==", NULL, NULL, body, 8u));
}

static void test_policy(void) {
    assert(nuwa_fp_retry_backoff_ms(0u) == 1000u);
    assert(nuwa_fp_retry_backoff_ms(1u) == 2000u);
    assert(nuwa_fp_retry_backoff_ms(2u) == 4000u);
    assert(nuwa_fp_retry_backoff_ms(3u) == 8000u);
    assert(nuwa_fp_retry_backoff_ms(4u) == 16000u);
    assert(nuwa_fp_retry_backoff_ms(20u) == 16000u);
    assert(nuwa_fp_marker_wait_steps(0u) == 0u);
    assert(nuwa_fp_marker_wait_steps(1u) == 1u);
    assert(nuwa_fp_marker_wait_steps(50u) == 1u);
    assert(nuwa_fp_marker_wait_steps(51u) == 2u);
    assert(nuwa_fp_marker_wait_steps(45000u) == 900u);
    assert(nuwa_fp_marker_wait_steps(99999u) == 900u);
    assert(nuwa_fp_should_ignore_sinf_error(1, 1, 120));
    assert(nuwa_fp_should_ignore_sinf_error(1, 1, 174));
    assert(!nuwa_fp_should_ignore_sinf_error(0, 1, 120));
    assert(!nuwa_fp_should_ignore_sinf_error(1, 0, 120));
    assert(!nuwa_fp_should_ignore_sinf_error(1, 1, 119));
    assert(nuwa_fp_should_finalize(1, 0));
    assert(!nuwa_fp_should_finalize(1, 1));
    assert(!nuwa_fp_should_finalize(0, 0));
    assert(!nuwa_fp_store_compat_enabled(0));
    assert(nuwa_fp_store_compat_enabled(1));
    nuwa_fp_store_identity identity = nuwa_fp_store_compat_identity();
    assert(strcmp(identity.board_id, "D64AP") == 0);
    assert(strcmp(identity.model_identifier, "iPhone14,3") == 0);
    assert(strcmp(identity.soc_family, "T8110") == 0);
}

static void test_decrypt_json(void) {
    char body[2048];
    assert(nuwa_fp_build_decrypt_json("/private/var/containers/Bundle/Application/ABC/App.app", body, sizeof(body)));
    assert(strcmp(body, "{\"bundle\":\"/private/var/containers/Bundle/Application/ABC/App.app\"}") == 0);
    assert(!nuwa_fp_build_decrypt_json("/private/var/containers/Bundle/Application/../App.app", body, sizeof(body)));
}

int main(void) {
    test_variant_decision();
    test_lru();
    test_paths();
    test_enroll_json();
    test_policy();
    test_decrypt_json();
    puts("nuwa_fairplay_hooks_host: PASS");
    return 0;
}
