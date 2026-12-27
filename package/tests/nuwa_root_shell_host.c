// SPDX-License-Identifier: MIT
// Host C11 unit test for package/NuwaRootShellCore.h: line framing, put body reads,
// auth parsing, argument tokenization, and numeric parsers for unixnu-shd.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../NuwaRootShellCore.h"

static unsigned checks = 0u;

#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #x); \
        exit(1); \
    } \
    checks++; \
} while (0)

typedef struct fake_src {
    const unsigned char *data;
    size_t len;
    size_t pos;
    size_t chunk;
    bool fail;
} fake_src_t;

static int
fake_fill(void *ctx, unsigned char *buf, size_t cap)
{
    fake_src_t *s = ctx;
    if (s->fail) return -1;
    if (s->pos >= s->len) return 0;
    size_t n = s->len - s->pos;
    if (n > cap) n = cap;
    if (s->chunk > 0u && n > s->chunk) n = s->chunk;
    memcpy(buf, s->data + s->pos, n);
    s->pos += n;
    return (int)n;
}

typedef struct fake_sink {
    char buf[512];
    size_t len;
    bool fail;
} fake_sink_t;

static int
fake_write(void *ctx, const unsigned char *buf, size_t len)
{
    fake_sink_t *s = ctx;
    if (s->fail || len > sizeof s->buf - s->len) return -1;
    memcpy(s->buf + s->len, buf, len);
    s->len += len;
    s->buf[s->len] = '\0';
    return 0;
}

static void
expect_sink(fake_sink_t *s, const char *expected)
{
    CHECK(s->len == strlen(expected));
    CHECK(memcmp(s->buf, expected, s->len) == 0);
}

static void
load_line(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    CHECK(n < cap);
    memcpy(dst, src, n + 1u);
}

static void
test_read_line(void)
{
    static const unsigned char data[] = "id\nping\r\n\nlast";
    fake_src_t src = { data, sizeof data - 1u, 0u, 2u, false };
    nuwa_sh_reader_t r;
    nuwa_sh_reader_init(&r, fake_fill, &src);
    char line[64];
    size_t len = 99u;

    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 1);
    CHECK(len == 2u && strcmp(line, "id") == 0);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 1);
    CHECK(len == 4u && strcmp(line, "ping") == 0);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 1);
    CHECK(len == 0u && strcmp(line, "") == 0);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 1);
    CHECK(len == 4u && strcmp(line, "last") == 0);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 0 && len == 0u);

    // A single-byte fill splits CRLF across refills.
    static const unsigned char crlf[] = "a\r\nb";
    fake_src_t src2 = { crlf, sizeof crlf - 1u, 0u, 1u, false };
    nuwa_sh_reader_init(&r, fake_fill, &src2);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 1 && len == 1u && strcmp(line, "a") == 0);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 1 && len == 1u && strcmp(line, "b") == 0);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 0);

    // Failures and overlong lines.
    fake_src_t bad = { data, sizeof data - 1u, 0u, 2u, true };
    nuwa_sh_reader_init(&r, fake_fill, &bad);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == -2);
    fake_src_t shortbuf = { data, sizeof data - 1u, 0u, 8u, false };
    nuwa_sh_reader_init(&r, fake_fill, &shortbuf);
    CHECK(nuwa_sh_read_line(&r, line, 2u, &len) == -1);

    // Exact maximum line length fits; one byte over fails without consuming.
    const size_t maxlen = 32u;
    char big[34];
    memset(big, 'x', maxlen);
    big[maxlen] = '\n';
    fake_src_t exact = { (const unsigned char *)big, maxlen + 1u, 0u, 0u, false };
    nuwa_sh_reader_init(&r, fake_fill, &exact);
    char out[33];
    CHECK(nuwa_sh_read_line(&r, out, maxlen + 1u, &len) == 1 && len == maxlen && strcmp(out, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx") == 0);
    memset(big, 'y', maxlen + 1u);
    big[maxlen + 1u] = '\n';
    fake_src_t over = { (const unsigned char *)big, maxlen + 2u, 0u, 0u, false };
    nuwa_sh_reader_init(&r, fake_fill, &over);
    CHECK(nuwa_sh_read_line(&r, out, maxlen + 1u, &len) == -1);
}

static void
test_put_body_reads(void)
{
    static const unsigned char req[] = "put /private/var/jb/test 5\nhelloNEXT\n";
    fake_src_t src = { req, sizeof req - 1u, 0u, 1u, false };
    nuwa_sh_reader_t r;
    nuwa_sh_reader_init(&r, fake_fill, &src);

    char line[64];
    size_t len = 0u;
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 1);
    CHECK(strcmp(line, "put /private/var/jb/test 5") == 0);
    char *argv[NUWA_SH_MAX_ARGS + 1u];
    size_t argc = 0u;
    CHECK(nuwa_sh_split_args(line, argv, NUWA_SH_MAX_ARGS, &argc) == 0);
    CHECK(argc == 3u && strcmp(argv[0], "put") == 0 && strcmp(argv[1], "/private/var/jb/test") == 0);
    uint64_t size = 0u;
    CHECK(nuwa_sh_parse_u64_dec(argv[2], &size) && size == 5u && size <= NUWA_SH_MAX_PUT_BYTES);
    unsigned char body[5];
    CHECK(nuwa_sh_read_exact(&r, body, sizeof body) == 0);
    CHECK(memcmp(body, "hello", 5u) == 0);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 1 && strcmp(line, "NEXT") == 0);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 0);

    // Short body detects EOF cleanly.
    static const unsigned char shortreq[] = "put /tmp/x 8\nabc";
    fake_src_t s2 = { shortreq, sizeof shortreq - 1u, 0u, 2u, false };
    nuwa_sh_reader_init(&r, fake_fill, &s2);
    CHECK(nuwa_sh_read_line(&r, line, sizeof line, &len) == 1);
    unsigned char body2[8];
    CHECK(nuwa_sh_read_exact(&r, body2, sizeof body2) == -1);
}

static void
test_framing(void)
{
    fake_sink_t sink;
    memset(&sink, 0, sizeof sink);
    nuwa_sh_writer_t w;
    w.write = fake_write;
    w.ctx = &sink;

    CHECK(nuwa_sh_send_ready(&w, 0ul, 0ul, false));
    expect_sink(&sink, "__READY__ unixnu-shd/1 uid=0 gid=0 auth=0\n");
    sink.len = 0u;
    sink.buf[0] = '\0';

    CHECK(nuwa_sh_send_ready(&w, 501ul, 20ul, true));
    expect_sink(&sink, "__READY__ unixnu-shd/1 uid=501 gid=20 auth=1\n");
    sink.len = 0u;

    CHECK(nuwa_sh_send_auth(&w, true));
    expect_sink(&sink, NUWA_SH_AUTH_OK_LINE);
    sink.len = 0u;

    CHECK(nuwa_sh_send_auth(&w, false));
    expect_sink(&sink, NUWA_SH_AUTH_DENIED_LINE);
    sink.len = 0u;

    CHECK(nuwa_sh_send_done(&w, 0));
    expect_sink(&sink, "__DONE__ 0\n");
    sink.len = 0u;
    CHECK(nuwa_sh_send_done(&w, 255));
    expect_sink(&sink, "__DONE__ 255\n");

    sink.fail = true;
    CHECK(!nuwa_sh_send_done(&w, 0));
}

static void
test_auth(void)
{
    CHECK(nuwa_sh_auth_verify("AUTH s3cr3t", "s3cr3t") == NUWA_SH_AUTH_OK);
    CHECK(nuwa_sh_auth_verify("auth s3cr3t\r", "s3cr3t") == NUWA_SH_AUTH_OK);
    CHECK(nuwa_sh_auth_verify("  AUTH   s3cr3t  \t", "s3cr3t") == NUWA_SH_AUTH_OK);
    CHECK(nuwa_sh_auth_verify("AUTH wrong", "s3cr3t") == NUWA_SH_AUTH_DENIED);
    CHECK(nuwa_sh_auth_verify("AUTH s3cr3t extra", "s3cr3t") == NUWA_SH_AUTH_DENIED);
    CHECK(nuwa_sh_auth_verify("AUTH s3cr3", "s3cr3t") == NUWA_SH_AUTH_DENIED);
    CHECK(nuwa_sh_auth_verify("s3cr3t", "s3cr3t") == NUWA_SH_AUTH_BAD_FORMAT);
    CHECK(nuwa_sh_auth_verify("AUTH", "s3cr3t") == NUWA_SH_AUTH_BAD_FORMAT);
    CHECK(nuwa_sh_auth_verify("AUTH   ", "s3cr3t") == NUWA_SH_AUTH_BAD_FORMAT);
    CHECK(nuwa_sh_auth_verify("AUTHS3cr3t", "s3cr3t") == NUWA_SH_AUTH_BAD_FORMAT);
    CHECK(nuwa_sh_auth_verify("", "s3cr3t") == NUWA_SH_AUTH_BAD_FORMAT);
    CHECK(nuwa_sh_auth_verify("AUTH s3cr3t", "") == NUWA_SH_AUTH_DENIED);
    CHECK(nuwa_sh_auth_verify(NULL, "s3cr3t") == NUWA_SH_AUTH_DENIED);

    CHECK(nuwa_sh_secure_eq("token", "token"));
    CHECK(!nuwa_sh_secure_eq("token", "tokeN"));
    CHECK(!nuwa_sh_secure_eq("token", "toke"));
    CHECK(nuwa_sh_secure_eq("", ""));
    CHECK(!nuwa_sh_secure_eq("", "a"));

    CHECK(nuwa_sh_token_is_valid("abcDEF0123-_.~+/="));
    CHECK(nuwa_sh_token_is_valid(""));
    CHECK(nuwa_sh_token_is_valid(NULL));
    CHECK(!nuwa_sh_token_is_valid("has space"));
    CHECK(!nuwa_sh_token_is_valid("tab\there"));
    CHECK(!nuwa_sh_token_is_valid("ctl\x7f"));
    char tok[NUWA_SH_MAX_TOKEN_BYTES + 2u];
    memset(tok, 'a', sizeof tok);
    tok[NUWA_SH_MAX_TOKEN_BYTES] = '\0';
    CHECK(nuwa_sh_token_is_valid(tok));
    tok[NUWA_SH_MAX_TOKEN_BYTES] = 'b';
    tok[NUWA_SH_MAX_TOKEN_BYTES + 1u] = '\0';
    CHECK(!nuwa_sh_token_is_valid(tok));
}

static void
test_split_args(void)
{
    char buf[256];
    char *argv[NUWA_SH_MAX_ARGS + 1u];
    size_t argc = 0u;

    load_line(buf, sizeof buf, "ls -l /private/var/ngpu");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0);
    CHECK(argc == 3u);
    CHECK(strcmp(argv[0], "ls") == 0 && strcmp(argv[1], "-l") == 0 &&
          strcmp(argv[2], "/private/var/ngpu") == 0 && argv[3] == NULL);

    load_line(buf, sizeof buf, "echo \"hello world\" 'single  q' plain");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0);
    CHECK(argc == 4u);
    CHECK(strcmp(argv[0], "echo") == 0);
    CHECK(strcmp(argv[1], "hello world") == 0);
    CHECK(strcmp(argv[2], "single  q") == 0);
    CHECK(strcmp(argv[3], "plain") == 0);

    load_line(buf, sizeof buf, "put \"/tmp/a b\" 12");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0);
    CHECK(argc == 3u && strcmp(argv[0], "put") == 0 &&
          strcmp(argv[1], "/tmp/a b") == 0 && strcmp(argv[2], "12") == 0);

    load_line(buf, sizeof buf, "cmd a\\ b \"c\\\"d\" 'e\\f'");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0);
    CHECK(argc == 4u);
    CHECK(strcmp(argv[1], "a b") == 0);
    CHECK(strcmp(argv[2], "c\"d") == 0);
    CHECK(strcmp(argv[3], "e\\f") == 0);

    load_line(buf, sizeof buf, "  \"\"   ''  ");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0);
    CHECK(argc == 2u && strcmp(argv[0], "") == 0 && strcmp(argv[1], "") == 0);

    load_line(buf, sizeof buf, " \t\r\n ");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0 && argc == 0u && argv[0] == NULL);

    load_line(buf, sizeof buf, "echo 'unterminated");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == -2);
    load_line(buf, sizeof buf, "echo \"unterminated");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == -2);
    load_line(buf, sizeof buf, "echo trailing\\");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == -2);

    // 33 tokens exceed NUWA_SH_MAX_ARGS (32).
    char many[128];
    many[0] = '\0';
    for (size_t i = 0u; i < NUWA_SH_MAX_ARGS + 1u; i++) {
        size_t n = strlen(many);
        many[n] = 'a';
        many[n + 1u] = ' ';
        many[n + 2u] = '\0';
    }
    CHECK(nuwa_sh_split_args(many, argv, NUWA_SH_MAX_ARGS, &argc) == -1);
}

static void
test_parsers(void)
{
    uint64_t u = 1u;
    CHECK(nuwa_sh_parse_u64_dec("0", &u) && u == 0u);
    CHECK(nuwa_sh_parse_u64_dec("1234567890", &u) && u == 1234567890u);
    CHECK(nuwa_sh_parse_u64_dec("18446744073709551615", &u) && u == UINT64_MAX);
    CHECK(!nuwa_sh_parse_u64_dec("18446744073709551616", &u));
    CHECK(!nuwa_sh_parse_u64_dec("-1", &u));
    CHECK(!nuwa_sh_parse_u64_dec("12a", &u));
    CHECK(!nuwa_sh_parse_u64_dec("", &u));
    CHECK(!nuwa_sh_parse_u64_dec(NULL, &u));

    uint16_t port = 0u;
    CHECK(NUWA_SH_DEFAULT_PORT == 2223u);
    CHECK(NUWA_SH_DEFAULT_SESSION_TIMEOUT_SEC == 0u);
    CHECK(NUWA_SH_MAX_SESSION_TIMEOUT_SEC == 86400u);
    CHECK(nuwa_sh_parse_port("1", &port) && port == 1u);
    CHECK(nuwa_sh_parse_port("2222", &port) && port == 2222u);
    CHECK(nuwa_sh_parse_port("2223", &port) && port == 2223u);
    CHECK(nuwa_sh_parse_port("65535", &port) && port == 65535u);
    CHECK(!nuwa_sh_parse_port("0", &port));
    CHECK(!nuwa_sh_parse_port("65536", &port));
    CHECK(!nuwa_sh_parse_port("22x", &port));
    CHECK(!nuwa_sh_parse_port("", &port));

    uint32_t mode = 1u;
    CHECK(nuwa_sh_parse_octal_mode("755", &mode) && mode == 0755u);
    CHECK(nuwa_sh_parse_octal_mode("0o755", &mode) && mode == 0755u);
    CHECK(nuwa_sh_parse_octal_mode("0O4755", &mode) && mode == 04755u);
    CHECK(nuwa_sh_parse_octal_mode("0777", &mode) && mode == 0777u);
    CHECK(nuwa_sh_parse_octal_mode("0", &mode) && mode == 0u);
    CHECK(!nuwa_sh_parse_octal_mode("0o", &mode));
    CHECK(!nuwa_sh_parse_octal_mode("0o8", &mode));
    CHECK(!nuwa_sh_parse_octal_mode("888", &mode));
    CHECK(!nuwa_sh_parse_octal_mode("10000", &mode));
    CHECK(!nuwa_sh_parse_octal_mode("", &mode));

    // A put size larger than the protocol cap is still a valid u64 but rejected by the cap.
    CHECK(nuwa_sh_parse_u64_dec("67108865", &u) && u > NUWA_SH_MAX_PUT_BYTES);
    CHECK(nuwa_sh_parse_u64_dec("67108864", &u) && u == NUWA_SH_MAX_PUT_BYTES);
}

static void
test_owner_specs(void)
{
    int64_t uid = 9;
    int64_t gid = 9;
    CHECK(nuwa_sh_parse_owner_spec("0:0", &uid, &gid) && uid == 0 && gid == 0);
    CHECK(nuwa_sh_parse_owner_spec("501:501", &uid, &gid) && uid == 501 && gid == 501);
    CHECK(nuwa_sh_parse_owner_spec("root:root", &uid, &gid) && uid == 0 && gid == 0);
    CHECK(nuwa_sh_parse_owner_spec("root", &uid, &gid) && uid == 0 && gid == -1);
    CHECK(nuwa_sh_parse_owner_spec("mobile:mobile", &uid, &gid) && uid == 501 && gid == 501);
    CHECK(nuwa_sh_parse_owner_spec("_sshd:_sshd", &uid, &gid) && uid == 75 && gid == 75);
    CHECK(nuwa_sh_parse_owner_spec("wheel:staff", &uid, &gid) && uid == 0 && gid == 20);
    CHECK(nuwa_sh_parse_owner_spec("0:", &uid, &gid) && uid == 0 && gid == -1);
    CHECK(nuwa_sh_parse_owner_spec(":0", &uid, &gid) && uid == -1 && gid == 0);
    CHECK(nuwa_sh_parse_owner_spec("0.501", &uid, &gid) && uid == 0 && gid == 501);
    CHECK(nuwa_sh_parse_owner_spec("4294967295:4294967295", &uid, &gid) &&
          uid == 4294967295LL && gid == 4294967295LL);
    CHECK(!nuwa_sh_parse_owner_spec("", &uid, &gid));
    CHECK(!nuwa_sh_parse_owner_spec(NULL, &uid, &gid));
    CHECK(!nuwa_sh_parse_owner_spec(":", &uid, &gid));
    CHECK(!nuwa_sh_parse_owner_spec(".", &uid, &gid));
    CHECK(!nuwa_sh_parse_owner_spec("bogus", &uid, &gid));
    CHECK(!nuwa_sh_parse_owner_spec("0:bogus", &uid, &gid));
    CHECK(!nuwa_sh_parse_owner_spec("0:0:0", &uid, &gid));
    CHECK(!nuwa_sh_parse_owner_spec("4294967296:0", &uid, &gid));
    CHECK(!nuwa_sh_parse_owner_spec("0:-1", &uid, &gid));
}

static void
test_recursive_paths(void)
{
    CHECK(nuwa_sh_recursive_path_forbidden(""));
    CHECK(nuwa_sh_recursive_path_forbidden(NULL));
    CHECK(nuwa_sh_recursive_path_forbidden("/"));
    CHECK(nuwa_sh_recursive_path_forbidden("////"));
    CHECK(nuwa_sh_recursive_path_forbidden("."));
    CHECK(nuwa_sh_recursive_path_forbidden(".."));
    CHECK(nuwa_sh_recursive_path_forbidden("/."));
    CHECK(nuwa_sh_recursive_path_forbidden("/.."));
    CHECK(nuwa_sh_recursive_path_forbidden("/private/var/jb/.."));
    CHECK(nuwa_sh_recursive_path_forbidden("/private/var/../etc"));
    CHECK(nuwa_sh_recursive_path_forbidden("foo/../bar"));
    CHECK(nuwa_sh_recursive_path_forbidden("foo/./bar"));
    CHECK(nuwa_sh_recursive_path_forbidden("./foo"));
    CHECK(nuwa_sh_recursive_path_forbidden("../foo"));
    CHECK(!nuwa_sh_recursive_path_forbidden("/private/var/jb"));
    CHECK(!nuwa_sh_recursive_path_forbidden("/private/var/jb/"));
    CHECK(!nuwa_sh_recursive_path_forbidden("relative/path"));
    CHECK(!nuwa_sh_recursive_path_forbidden("/private/var/jb..name"));
    CHECK(!nuwa_sh_recursive_path_forbidden("/private/var/.hidden"));
}

static void
test_deploy_command_lines(void)
{
    char buf[256];
    char *argv[NUWA_SH_MAX_ARGS + 1u];
    size_t argc = 0u;

    load_line(buf, sizeof buf, "symlink /var/jb/usr/bin/bash bin/bash");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0 && argc == 3u);
    CHECK(strcmp(argv[0], "symlink") == 0 && strcmp(argv[1], "/var/jb/usr/bin/bash") == 0 &&
          strcmp(argv[2], "bin/bash") == 0);

    load_line(buf, sizeof buf, "ln -sf \"/var/jb/usr/bin/a b\" '/private/var/jb/bin/a b'");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0 && argc == 4u);
    CHECK(strcmp(argv[0], "ln") == 0 && strcmp(argv[1], "-sf") == 0 &&
          strcmp(argv[2], "/var/jb/usr/bin/a b") == 0 && strcmp(argv[3], "/private/var/jb/bin/a b") == 0);

    load_line(buf, sizeof buf, "chown -R 501:501 /private/var/jb/var/mobile");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0 && argc == 4u);
    int64_t uid = -1;
    int64_t gid = -1;
    CHECK(strcmp(argv[0], "chown") == 0 && strcmp(argv[1], "-R") == 0 &&
          nuwa_sh_parse_owner_spec(argv[2], &uid, &gid) && uid == 501 && gid == 501 &&
          strcmp(argv[3], "/private/var/jb/var/mobile") == 0);

    load_line(buf, sizeof buf, "mkdir -p /private/var/jb/etc/dropbear /private/var/jb/var/run");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0 && argc == 4u);

    load_line(buf, sizeof buf, "rm -rf /private/var/jb/tmp");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0 && argc == 3u);
    CHECK(strcmp(argv[0], "rm") == 0 && strcmp(argv[1], "-rf") == 0);

    load_line(buf, sizeof buf, "put /private/var/jb/usr/bin/dash 75656");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0 && argc == 3u);
    uint64_t size = 0u;
    CHECK(nuwa_sh_parse_u64_dec(argv[2], &size) && size == 75656u && size <= NUWA_SH_MAX_PUT_BYTES);

    load_line(buf, sizeof buf, "stat /private/var/jb");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0 && argc == 2u);

    load_line(buf, sizeof buf, "sysctl -b64 kern.unixnu_prev_log");
    CHECK(nuwa_sh_split_args(buf, argv, NUWA_SH_MAX_ARGS, &argc) == 0 && argc == 3u);
    CHECK(strcmp(argv[0], "sysctl") == 0 && strcmp(argv[1], "-b64") == 0 &&
          strcmp(argv[2], "kern.unixnu_prev_log") == 0);
}

static void
test_base64_encode(void)
{
    char out[32];
    CHECK(nuwa_sh_base64_encode((const unsigned char *)"", 0u, out, sizeof out) == 0u &&
          strcmp(out, "") == 0);
    CHECK(nuwa_sh_base64_encode((const unsigned char *)"f", 1u, out, sizeof out) == 4u &&
          strcmp(out, "Zg==") == 0);
    CHECK(nuwa_sh_base64_encode((const unsigned char *)"fo", 2u, out, sizeof out) == 4u &&
          strcmp(out, "Zm8=") == 0);
    CHECK(nuwa_sh_base64_encode((const unsigned char *)"foo", 3u, out, sizeof out) == 4u &&
          strcmp(out, "Zm9v") == 0);
    static const unsigned char bin[] = { 'S', 'H', 'L', 'O', 'G', 0x00, 0xff };
    CHECK(nuwa_sh_base64_encode(bin, sizeof bin, out, sizeof out) == 12u &&
          strcmp(out, "U0hMT0cA/w==") == 0);
    CHECK(nuwa_sh_base64_encode(bin, sizeof bin, out, 12u) == 0u);
}

int
main(void)
{
    test_read_line();
    test_put_body_reads();
    test_framing();
    test_auth();
    test_split_args();
    test_parsers();
    test_owner_specs();
    test_recursive_paths();
    test_deploy_command_lines();
    test_base64_encode();
    printf("PASS: nuwa_root_shell_host (%u checks)\n", checks);
    return 0;
}
