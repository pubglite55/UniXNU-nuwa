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

    puts("PASS: anisetted_http_host");
    return 0;
}
