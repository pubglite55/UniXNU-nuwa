// SPDX-License-Identifier: MIT
// Host ASan+UBSan unit test for package/fuxi-anisetted-http.h
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../fuxi-anisetted-http.h"

int main(void) {
    // 1. Header boundary search
    size_t hdr_end = 0;
    const char *req1 = "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    assert(fuxi_ani_find_hdr_end(req1, strlen(req1), &hdr_end));
    assert(hdr_end == strlen(req1));
    size_t dummy = 0;
    assert(!fuxi_ani_find_hdr_end("GET / HTTP/1.1\r\n", 16, &dummy));

    // 2. Content-Length parsing and abuse rejection
    size_t cl = 999;
    int err = 0;
    assert(fuxi_ani_parse_content_length(req1, hdr_end, &cl, &err));
    assert(cl == 0u && err == 200);

    const char *req2 = "POST /store/start HTTP/1.1\r\nContent-Length: 128\r\n\r\n";
    assert(fuxi_ani_find_hdr_end(req2, strlen(req2), &hdr_end));
    assert(fuxi_ani_parse_content_length(req2, hdr_end, &cl, &err));
    assert(cl == 128u && err == 200);

    const char *req_dup = "POST /store/start HTTP/1.1\r\nContent-Length: 10\r\ncontent-length: 10\r\n\r\n";
    assert(fuxi_ani_find_hdr_end(req_dup, strlen(req_dup), &hdr_end));
    assert(!fuxi_ani_parse_content_length(req_dup, hdr_end, &cl, &err));
    assert(err == 400);

    const char *req_99999 = "POST /store/start HTTP/1.1\r\nContent-Length: 99999\r\n\r\n";
    assert(fuxi_ani_find_hdr_end(req_99999, strlen(req_99999), &hdr_end));
    assert(fuxi_ani_parse_content_length(req_99999, hdr_end, &cl, &err));
    assert(cl == 99999u && err == 200);

    const char *req_256k = "POST /store/start HTTP/1.1\r\nContent-Length: 262144\r\n\r\n";
    assert(fuxi_ani_find_hdr_end(req_256k, strlen(req_256k), &hdr_end));
    assert(fuxi_ani_parse_content_length(req_256k, hdr_end, &cl, &err));
    assert(cl == 262144u && err == 200);

    const char *req_big = "POST /store/start HTTP/1.1\r\nContent-Length: 262145\r\n\r\n";
    assert(fuxi_ani_find_hdr_end(req_big, strlen(req_big), &hdr_end));
    assert(!fuxi_ani_parse_content_length(req_big, hdr_end, &cl, &err));
    assert(err == 413);

    const char *req_te = "POST /store/start HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n";
    assert(fuxi_ani_find_hdr_end(req_te, strlen(req_te), &hdr_end));
    assert(!fuxi_ani_parse_content_length(req_te, hdr_end, &cl, &err));
    assert(err == 400);

    // 3. Positive DSID / u32 / hw hex validation
    uint64_t dsid = 0;
    assert(fuxi_ani_parse_positive_dsid("1234567890", 10, &dsid) && dsid == 1234567890ULL);
    assert(!fuxi_ani_parse_positive_dsid("0", 1, &dsid));
    assert(!fuxi_ani_parse_positive_dsid("18446744073709551615", 20, &dsid));
    assert(!fuxi_ani_parse_positive_dsid("18446744073709551614", 20, &dsid));
    assert(!fuxi_ani_parse_positive_dsid("12a", 3, &dsid));

    uint32_t sid = 0;
    assert(fuxi_ani_parse_u32_nonzero("42", 2, &sid) && sid == 42u);
    assert(!fuxi_ani_parse_u32_nonzero("0", 1, &sid));
    assert(!fuxi_ani_parse_u32_nonzero("4294967296", 10, &sid));

    assert(fuxi_ani_is_valid_hw_hex("0123456789ab", 12));
    assert(fuxi_ani_is_valid_hw_hex("0123456789abcdef0123456789ABCDEF01234567", 40));
    assert(!fuxi_ani_is_valid_hw_hex("0123456789ag", 12));
    assert(!fuxi_ani_is_valid_hw_hex("012345", 6));

    // 4. Provisioning session table expiry and lookup
    fuxi_prov_slot_meta_t slots[FUXI_ANI_MAX_PROV_SESSIONS];
    memset(slots, 0, sizeof(slots));
    size_t s0 = fuxi_prov_pick_slot(slots, FUXI_ANI_MAX_PROV_SESSIONS, 1000);
    assert(s0 == 0u);
    slots[s0].active = true;
    slots[s0].session_id = 7u;
    slots[s0].dsid = 9999ULL;
    slots[s0].created_at = 1000;
    slots[s0].is_store_amd = false;
    assert(fuxi_prov_find_slot(slots, FUXI_ANI_MAX_PROV_SESSIONS, 7u, 9999ULL, false, 1050) == 0);
    assert(fuxi_prov_find_slot(slots, FUXI_ANI_MAX_PROV_SESSIONS, 7u, 9999ULL, true, 1050) == -1);
    assert(fuxi_prov_find_slot(slots, FUXI_ANI_MAX_PROV_SESSIONS, 7u, 9999ULL, false, 1200) == -1);

    // 5. Backoff progression
    fuxi_ani_backoff_t b = {0u, 0LL};
    assert(!fuxi_ani_backoff_is_open(&b, 1000));
    assert(fuxi_ani_backoff_on_failure(&b, 1000, 2000, 30000) == 2000);
    assert(fuxi_ani_backoff_is_open(&b, 2999));
    assert(!fuxi_ani_backoff_is_open(&b, 3000));
    assert(fuxi_ani_backoff_on_failure(&b, 3000, 2000, 30000) == 4000);
    fuxi_ani_backoff_on_success(&b);
    assert(!fuxi_ani_backoff_is_open(&b, 3001));

    // 6. Endpoint matching
    assert(fuxi_ani_path_is_endpoint("/store", "/store"));
    assert(fuxi_ani_path_is_endpoint("/store?reprovision=1", "/store"));
    assert(!fuxi_ani_path_is_endpoint("/store/start", "/store"));
    assert(fuxi_ani_path_is_endpoint("/anisette", "/anisette"));
    assert(fuxi_ani_path_is_endpoint("/absinthe-healthz", "/absinthe-healthz"));
    assert(fuxi_ani_path_is_endpoint("/absinthe-sign", "/absinthe-sign"));
    assert(!fuxi_ani_path_is_endpoint("/absinthe-sign/extra", "/absinthe-sign"));

    // 7. HTTP response status line & chunked decoding
    long code = 0;
    assert(fuxi_ani_parse_http_status_line("HTTP/1.1 200 OK\r\n", 17, &code) && code == 200);
    assert(fuxi_ani_parse_http_status_line("HTTP/1.0 503 Service Unavailable", 32, &code) && code == 503);
    assert(!fuxi_ani_parse_http_status_line("HTTP/2 200 OK", 13, &code));
    assert(!fuxi_ani_parse_http_status_line("HTTP/1.1 999 Bad", 16, &code));

    const char *chunked = "5;ext=1\r\nhello\r\n6\r\n world\r\n0\r\n\r\n";
    uint8_t out_buf[32];
    size_t out_len = 0;
    assert(fuxi_ani_decode_chunked_bounds((const uint8_t *)chunked, strlen(chunked),
                                          out_buf, sizeof(out_buf), &out_len));
    assert(out_len == 11u && memcmp(out_buf, "hello world", 11u) == 0);
    assert(!fuxi_ani_decode_chunked_bounds((const uint8_t *)"5\r\nabc", 6,
                                           out_buf, sizeof(out_buf), &out_len));

    // 8. DNS name skip (labels + compression pointer + bounds check)
    const uint8_t dns_labels[] = {3, 'g', 's', 'a', 5, 'a', 'p', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0, 0xaa};
    size_t next_off = 0;
    assert(fuxi_ani_skip_dns_name(dns_labels, sizeof(dns_labels), 0u, &next_off));
    assert(next_off == 15u);
    const uint8_t dns_ptr[] = {0xc0, 0x0c, 0x00};
    assert(fuxi_ani_skip_dns_name(dns_ptr, sizeof(dns_ptr), 0u, &next_off) && next_off == 2u);
    const uint8_t dns_trunc[] = {5, 'a', 'b'};
    assert(!fuxi_ani_skip_dns_name(dns_trunc, sizeof(dns_trunc), 0u, &next_off));

    // 9. Native iOS ADI platform selection, 22G100 client-info & synthetic serial validation
    assert(fuxi_ani_parse_platform_flag(NULL, 0u) == FUXI_ANI_PLAT_IPHONE);
    assert(fuxi_ani_parse_platform_flag("", 0u) == FUXI_ANI_PLAT_IPHONE);
    assert(fuxi_ani_parse_platform_flag("# comment\n", 10u) == FUXI_ANI_PLAT_IPHONE);
    assert(fuxi_ani_parse_platform_flag("iphone\n", 7u) == FUXI_ANI_PLAT_IPHONE);
    assert(fuxi_ani_parse_platform_flag("  iOS \n", 7u) == FUXI_ANI_PLAT_IPHONE);
    assert(fuxi_ani_parse_platform_flag("mac\n", 4u) == FUXI_ANI_PLAT_MAC);
    assert(fuxi_ani_parse_platform_flag("  macOS\r\n", 9u) == FUXI_ANI_PLAT_MAC);
    assert(strcmp(fuxi_ani_platform_name(FUXI_ANI_PLAT_IPHONE), "iphone") == 0);
    assert(strcmp(fuxi_ani_platform_name(FUXI_ANI_PLAT_MAC), "mac") == 0);
    const char *ios_ci = fuxi_ani_client_info_for_platform(FUXI_ANI_PLAT_IPHONE);
    assert(strstr(ios_ci, "<iPhone14,3>") != NULL);
    assert(strstr(ios_ci, "18.6.2;22G100") != NULL);
    assert(strstr(ios_ci, "23G90") == NULL);
    assert(fuxi_ani_serial_is_valid("C02ABCD123", 10u));
    assert(!fuxi_ani_serial_is_valid("0", 1u));
    assert(!fuxi_ani_serial_is_valid("BAD SERIAL!", 11u));
    assert(!fuxi_ani_serial_is_valid(NULL, 10u));

    // 10. Clean-room ADIGenerateOTPCode SHA-1(otp16 || mid60) % 1000000 golden vectors
    {
        static const uint8_t mid60[60] = {
            0xa9,0xc3,0x06,0x15,0x12,0x1f,0xfe,0xb6,0xa0,0x76,0xb9,0xd4,0x09,0x1e,0xdc,0x1c,
            0x0d,0xff,0xe2,0x10,0xc0,0xcc,0xf8,0x2f,0xa5,0x8c,0xfd,0x0c,0x75,0x1d,0xc3,0x4d,
            0xed,0x49,0x7f,0x5a,0x35,0x02,0x4e,0xf0,0x77,0xe1,0x13,0x0c,0x14,0x53,0xf9,0x44,
            0x75,0x55,0x83,0x0b,0x7b,0x01,0x78,0xbf,0x02,0x67,0x6d,0x27
        };
        static const struct { uint8_t otp[16]; uint32_t expected; } vecs[4] = {
            { {0xc3,0x69,0xb8,0x22,0x82,0x71,0xbb,0x28,0x39,0x5a,0x8b,0x7c,0xca,0x72,0xa7,0xad}, 948117u },
            { {0x38,0x8f,0xcd,0xba,0x7d,0x98,0x49,0xcf,0x5b,0xd5,0x8d,0xe9,0x41,0x80,0x20,0xb6}, 263118u },
            { {0x10,0x67,0x4f,0x93,0x4e,0x06,0xba,0xe6,0x16,0x1f,0x41,0x14,0xfe,0x95,0xdc,0xa7}, 684822u },
            { {0x94,0xd0,0xf6,0x56,0x75,0x7f,0x1d,0xc4,0x5e,0x9a,0x0f,0xee,0x60,0x85,0x2c,0xe6}, 857401u },
        };
        for (size_t i = 0u; i < 4u; i++) {
            uint32_t got = 0xffffffffu;
            assert(fuxi_ani_derive_login_code(vecs[i].otp, mid60, &got));
            assert(got == vecs[i].expected);
        }
        uint32_t dummy_code = 0u;
        assert(!fuxi_ani_derive_login_code(NULL, mid60, &dummy_code));
        assert(!fuxi_ani_derive_login_code(vecs[0].otp, NULL, &dummy_code));
        assert(!fuxi_ani_derive_login_code(vecs[0].otp, mid60, NULL));
        assert(fuxi_ani_login_code_ttl_sec(0LL) == 30u);
        assert(fuxi_ani_login_code_ttl_sec(29LL) == 1u);
        assert(fuxi_ani_login_code_ttl_sec(30LL) == 30u);
        assert(fuxi_ani_login_code_ttl_sec(1766900000LL) == 10u);
        assert(fuxi_ani_login_code_ttl_sec(-5LL) == 30u);
        assert(fuxi_ak_login_code_validate(0LL, &dummy_code) && dummy_code == 0u);
        assert(fuxi_ak_login_code_validate(4217LL, &dummy_code) && dummy_code == 4217u);
        assert(fuxi_ak_login_code_validate(999999LL, &dummy_code) && dummy_code == 999999u);
        assert(!fuxi_ak_login_code_validate(-1LL, &dummy_code) && dummy_code == 0u);
        assert(!fuxi_ak_login_code_validate(1000000LL, &dummy_code) && dummy_code == 0u);
        assert(!fuxi_ak_push_should_suppress_cmd(true, 100ULL));
        assert(fuxi_ak_push_should_suppress_cmd(false, 100ULL));
        assert(!fuxi_ak_push_should_suppress_cmd(false, 300ULL));
    }

    // 11. CoreDAV userinfo@*.icloud.com alignment & zero-PII URL stripping
    {
        assert(fuxi_proc_is_dav_daemon("dataaccessd"));
        assert(fuxi_proc_is_dav_daemon("calaccessd"));
        assert(!fuxi_proc_is_dav_daemon("accountsd"));
        assert(fuxi_url_is_icloud_dav_host("https://user%40example.com@p158-contacts.icloud.com:443/12345678/carddavhome/card/"));
        assert(fuxi_url_is_icloud_dav_host("https://user@p158-contacts.icloud.com.cn/.well-known/carddav"));
        assert(fuxi_url_is_icloud_dav_host("https://p158-contacts.icloud.com:443/12345678/principal/"));
        assert(!fuxi_url_is_icloud_dav_host("https://setup.icloud.com@evil.com/x"));
        assert(!fuxi_url_is_icloud_dav_host("https://user:secret@p158-contacts.icloud.com/x"));
        assert(!fuxi_url_is_icloud_dav_host("https://a@b@p158-contacts.icloud.com/x"));
        assert(!fuxi_url_is_icloud_dav_host("https://@p158-contacts.icloud.com/x"));
        assert(!fuxi_url_is_icloud_dav_host("http://user@p158-contacts.icloud.com/x"));
        assert(!fuxi_url_is_icloud_dav_host("https://user@p158-contacts.icloud.com:8443/x"));
        assert(fuxi_url_is_icloud_host_for_proc("dataaccessd", "https://user%40example.com@p158-contacts.icloud.com:443/12345678/carddavhome/"));
        assert(fuxi_url_is_icloud_host_for_proc("calaccessd", "https://user%40example.com@p158-caldav.icloud.com:443/12345678/principal/"));
        assert(!fuxi_url_is_icloud_host_for_proc("accountsd", "https://user%40example.com@p158-contacts.icloud.com:443/12345678/carddavhome/"));
        char safe_url[160];
        fuxi_strip_url_userinfo("https://secretuser%40example.com@p158-contacts.icloud.com:443/card/", safe_url, sizeof(safe_url));
        assert(strstr(safe_url, "secretuser") == NULL);
        assert(strchr(safe_url, '@') == NULL);
        assert(strcmp(safe_url, "https://p158-contacts.icloud.com:443/card/") == 0);
    }

    puts("PASS: anisetted_http_host");
    return 0;
}
