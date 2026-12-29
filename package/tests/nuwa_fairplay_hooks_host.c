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
    assert(nuwa_fp_format_sinf_path_in_dir("/private/var/mobile/Containers/Data/tmp/", UINT64_C(42), path, sizeof(path)));
    assert(strcmp(path, "/private/var/mobile/Containers/Data/tmp/rw_sinf_42.bin") == 0);
    assert(!nuwa_fp_format_sinf_path_in_dir("/private/var/../tmp", UINT64_C(42), path, sizeof(path)));
    assert(nuwa_fp_format_sinf_path_in_dir(NULL, UINT64_C(7), path, sizeof(path)));
    assert(strcmp(path, "/private/var/tmp/rw_sinf_7.bin") == 0);
    assert(nuwa_fp_path_is_safe_bundle("/private/var/containers/Bundle/Application/ABC/Example.app"));
    assert(!nuwa_fp_path_is_safe_bundle("/private/var/containers/Bundle/Application/../Example.app"));
    assert(!nuwa_fp_path_is_safe_bundle("/private/var/containers/Bundle/Application/ABC/Example.app/"));
    assert(!nuwa_fp_path_is_safe_bundle("/var/containers/Bundle/Application/ABC/Example.app"));
    assert(nuwa_fp_format_marker_path(42u, 7u, path, sizeof(path)));
    assert(strcmp(path, "/private/var/containers/Bundle/Application/.rw_fpdec_req_42_7") == 0);
    assert(!nuwa_fp_format_marker_path(0u, 7u, path, sizeof(path)));
    assert(NUWA_FP_DECRYPT_TIMEOUT_MS == 45000u);
    assert(nuwa_fp_has_app_suffix("Example.app", 11u));
    assert(!nuwa_fp_has_app_suffix(".app", 4u));
    assert(!nuwa_fp_has_app_suffix(".hidden.app", 11u));
    assert(!nuwa_fp_has_app_suffix("Example.ipa", 11u));
    assert(!nuwa_fp_has_app_suffix(NULL, 0u));
    assert(nuwa_fp_normalize_bundle_path("/var/containers/Bundle/Application/UUID/App.app/", path, sizeof(path)));
    assert(strcmp(path, "/private/var/containers/Bundle/Application/UUID/App.app") == 0);
    assert(nuwa_fp_normalize_bundle_path("/private/var/containers/Bundle/Application/UUID/App.app", path, sizeof(path)));
    assert(strcmp(path, "/private/var/containers/Bundle/Application/UUID/App.app") == 0);
    assert(!nuwa_fp_normalize_bundle_path("/private/var/containers/Bundle/Application/../App.app", path, sizeof(path)));
    assert(!nuwa_fp_normalize_bundle_path("/tmp/App.app", path, sizeof(path)));
    assert(!nuwa_fp_normalize_bundle_path("/var/containers/Bundle/Application/UUID/NotAnApp", path, sizeof(path)));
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

static void test_download_dispatch_helpers(void) {
    char host[64];
    char pod[16];
    uint8_t tail4[4];
    char clean[41];
    size_t hex_len = 0u;
    uint8_t serial9[9];
    uint8_t digest[20];
    static const uint8_t k_sha1_abc[20] = {
        0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e,
        0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d
    };

    assert(nuwa_dd_is_buy_host("buy.itunes.apple.com"));
    assert(nuwa_dd_is_buy_host("p47-buy.itunes.apple.com"));
    assert(!nuwa_dd_is_buy_host("evil-buy.itunes.apple.com.bad"));
    assert(nuwa_dd_is_download_capture_path("/WebObjects/MZBuy.woa/wa/buyProduct"));
    assert(nuwa_dd_is_download_capture_path("/WebObjects/DownloadDispatch.woa/wa/ent/download"));
    assert(nuwa_dd_is_thinning_header("X-Apple-TA-Device"));
    assert(nuwa_dd_is_thinning_header("x-apple-thinning-variant"));
    assert(!nuwa_dd_is_thinning_header("X-Token"));
    assert(nuwa_dd_is_thinning_param_key("variantId"));
    assert(!nuwa_dd_is_thinning_param_key("salableAdamId"));
    assert(nuwa_dd_validate_asset("https://iosapps.itunes.apple.com/itunes-assets/Purple/app.ipa", 0u, 1024u));
    assert(!nuwa_dd_validate_asset("https://iosapps.itunes.apple.com/itunes-assets/Purple/app.ipa", 16u, 1024u));
    assert(!nuwa_dd_validate_asset("http://iosapps.itunes.apple.com/app.ipa", 0u, 1024u));
    assert(!nuwa_dd_validate_asset("https://evil.example.com/app.ipa", 0u, 1024u));
    assert(nuwa_dd_build_pod_buy_host("p47", host, sizeof(host)));
    assert(strcmp(host, "p47-buy.itunes.apple.com") == 0);
    nuwa_dd_extract_pod_tag(host, pod, sizeof(pod));
    assert(strcmp(pod, "p47") == 0);
    assert(nuwa_dd_parse_hw_tail4_hex("aa:bb:cc:dd:ee:ff", tail4, clean, &hex_len));
    assert(hex_len == 12u && strcmp(clean, "AABBCCDDEEFF") == 0);
    assert(tail4[0] == 0xcc && tail4[1] == 0xdd && tail4[2] == 0xee && tail4[3] == 0xff);
    nuwa_dd_build_serial_bytes_tail4(tail4, serial9);
    assert(serial9[0] == 0x54 && serial9[5] == 0xcc && serial9[8] == 0xff);
    nuwa_dd_sha1((const uint8_t *)"abc", 3u, digest);
    assert(memcmp(digest, k_sha1_abc, 20u) == 0);
    assert(nuwa_fp_should_auto_enroll_online(1, 0, 12345ULL, 1, 0ULL, 0ULL, 1000LL, 0LL));
    assert(!nuwa_fp_should_auto_enroll_online(1, 1, 12345ULL, 1, 0ULL, 0ULL, 1000LL, 0LL));
    assert(!nuwa_fp_should_auto_enroll_online(1, 0, 12345ULL, 1, 12345ULL, 0ULL, 1000LL, 0LL));
    assert(!nuwa_fp_should_auto_enroll_online(1, 0, 12345ULL, 1, 0ULL, 12345ULL, 50000LL, 1000LL));
    assert(nuwa_fp_should_auto_enroll_online(1, 0, 12345ULL, 1, 0ULL, 12345ULL, 130000LL, 1000LL));
    assert(nuwa_fp_should_auto_enroll_twostep(1, 0, 12345ULL, 0ULL, 0ULL, 1000LL, 0LL));
    assert(!nuwa_fp_should_auto_enroll_twostep(0, 0, 12345ULL, 0ULL, 0ULL, 1000LL, 0LL));
    assert(!nuwa_fp_should_auto_enroll_twostep(1, 1, 12345ULL, 0ULL, 0ULL, 1000LL, 0LL));
    assert(!nuwa_fp_should_auto_enroll_twostep(1, 0, 0ULL, 0ULL, 0ULL, 1000LL, 0LL));
    assert(!nuwa_fp_should_auto_enroll_twostep(1, 0, 12345ULL, 12345ULL, 0ULL, 1000LL, 0LL));
    assert(!nuwa_fp_should_auto_enroll_twostep(1, 0, 12345ULL, 0ULL, 12345ULL, 30000LL, 1000LL));
    assert(nuwa_fp_should_auto_enroll_twostep(1, 0, 12345ULL, 0ULL, 12345ULL, 65000LL, 1000LL));
}

static void test_cred_count_parse(void) {
    assert(nuwa_fp_parse_cred_count_json("{\"status\":\"ok\",\"cred_count\":2}") == 2);
    assert(nuwa_fp_parse_cred_count_json("{\"cred_count\": 0}") == 0);
    assert(nuwa_fp_parse_cred_count_json("{\"cred_count\":12}") == 12);
    assert(nuwa_fp_parse_cred_count_json("{\"cred_count\":-1}") == -1);
    assert(nuwa_fp_parse_cred_count_json("{\"status\":\"ok\"}") == -1);
    assert(nuwa_fp_parse_cred_count_json(NULL) == -1);
}

int main(void) {
    test_variant_decision();
    test_lru();
    test_paths();
    test_enroll_json();
    test_policy();
    test_decrypt_json();
    test_download_dispatch_helpers();
    test_cred_count_parse();
    puts("nuwa_fairplay_hooks_host: PASS");
    return 0;
}
