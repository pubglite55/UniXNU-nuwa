/* SPDX-License-Identifier: BSD-2-Clause */
/* Host ABI, IPC, and source-hygiene gate for the nuwa FairPlay userland sources.
 * This file does not include or compile the decryptor, enrollment, or daemon. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks;

static void expect(int cond, const char *msg)
{
	if (!cond) {
		fprintf(stderr, "FAIL %s\n", msg);
		checks = -1000000;
		return;
	}
	if (checks >= 0) {
		checks++;
	}
}

struct hakios_fp_reg_req {
	uint32_t magic;
	uint32_t version;
	uint32_t flags;
	uint32_t dev;
	uint64_t ino;
	uint64_t file_size;
	uint64_t slice_offset;
	uint32_t cpu_type;
	uint32_t cpu_subtype;
	uint32_t cryptoff;
	uint32_t cryptsize;
	uint32_t page_count;
	uint32_t reserved0;
	uint8_t work16[16];
	uint64_t records_user_addr;
	uint64_t records_bytes;
};

struct hakios_fp_unreg_req {
	uint32_t magic;
	uint32_t version;
	uint32_t dev;
	uint32_t cpu_type;
	uint64_t ino;
	uint32_t cpu_subtype;
	uint32_t reserved0;
};

struct hakios_fp_stats {
	uint32_t magic;
	uint32_t version;
	uint32_t reg_count;
	uint32_t max_entries;
	uint64_t total_pages;
	uint64_t total_rec_bytes;
	uint64_t hit_attach;
	uint64_t miss_attach;
	uint64_t pages_decrypted;
	uint64_t decrypt_errors;
	uint64_t idempotent_hits;
	uint64_t unreg_count;
};

#define HAKIOS_FP_ABI_MAGIC 0x484B4650u
#define HAKIOS_FP_ABI_VERSION 1u
#define HAKIOS_IOC_VOID 0x20000000u
#define HAKIOS_IOC_OUT 0x40000000u
#define HAKIOS_IOC_IN 0x80000000u
#define HAKIOS_IOCPARM_MASK 0x1fffu

static uint32_t hakios_ioc(uint32_t inout, uint32_t group, uint32_t num, uint32_t len)
{
	return inout | ((len & HAKIOS_IOCPARM_MASK) << 16) | (group << 8) | num;
}

static void test_abi(void)
{
	expect(sizeof(struct hakios_fp_reg_req) == 96u, "reg_req size");
	expect(sizeof(struct hakios_fp_unreg_req) == 32u, "unreg_req size");
	expect(sizeof(struct hakios_fp_stats) == 80u, "stats size");
	expect(offsetof(struct hakios_fp_reg_req, magic) == 0u, "reg magic");
	expect(offsetof(struct hakios_fp_reg_req, version) == 4u, "reg version");
	expect(offsetof(struct hakios_fp_reg_req, flags) == 8u, "reg flags");
	expect(offsetof(struct hakios_fp_reg_req, dev) == 12u, "reg dev");
	expect(offsetof(struct hakios_fp_reg_req, ino) == 16u, "reg ino");
	expect(offsetof(struct hakios_fp_reg_req, file_size) == 24u, "reg file_size");
	expect(offsetof(struct hakios_fp_reg_req, slice_offset) == 32u, "reg slice_offset");
	expect(offsetof(struct hakios_fp_reg_req, cpu_type) == 40u, "reg cpu_type");
	expect(offsetof(struct hakios_fp_reg_req, cpu_subtype) == 44u, "reg cpu_subtype");
	expect(offsetof(struct hakios_fp_reg_req, cryptoff) == 48u, "reg cryptoff");
	expect(offsetof(struct hakios_fp_reg_req, cryptsize) == 52u, "reg cryptsize");
	expect(offsetof(struct hakios_fp_reg_req, page_count) == 56u, "reg page_count");
	expect(offsetof(struct hakios_fp_reg_req, reserved0) == 60u, "reg reserved0");
	expect(offsetof(struct hakios_fp_reg_req, work16) == 64u, "reg work16");
	expect(offsetof(struct hakios_fp_reg_req, records_user_addr) == 80u, "reg records_user_addr");
	expect(offsetof(struct hakios_fp_reg_req, records_bytes) == 88u, "reg records_bytes");
	expect(offsetof(struct hakios_fp_unreg_req, magic) == 0u, "unreg magic");
	expect(offsetof(struct hakios_fp_unreg_req, version) == 4u, "unreg version");
	expect(offsetof(struct hakios_fp_unreg_req, dev) == 8u, "unreg dev");
	expect(offsetof(struct hakios_fp_unreg_req, cpu_type) == 12u, "unreg cpu_type");
	expect(offsetof(struct hakios_fp_unreg_req, ino) == 16u, "unreg ino");
	expect(offsetof(struct hakios_fp_unreg_req, cpu_subtype) == 24u, "unreg cpu_subtype");
	expect(offsetof(struct hakios_fp_unreg_req, reserved0) == 28u, "unreg reserved0");
	expect(offsetof(struct hakios_fp_stats, magic) == 0u, "stats magic");
	expect(offsetof(struct hakios_fp_stats, version) == 4u, "stats version");
	expect(offsetof(struct hakios_fp_stats, reg_count) == 8u, "stats reg_count");
	expect(offsetof(struct hakios_fp_stats, max_entries) == 12u, "stats max_entries");
	expect(offsetof(struct hakios_fp_stats, total_pages) == 16u, "stats total_pages");
	expect(offsetof(struct hakios_fp_stats, total_rec_bytes) == 24u, "stats total_rec_bytes");
	expect(offsetof(struct hakios_fp_stats, hit_attach) == 32u, "stats hit_attach");
	expect(offsetof(struct hakios_fp_stats, miss_attach) == 40u, "stats miss_attach");
	expect(offsetof(struct hakios_fp_stats, pages_decrypted) == 48u, "stats pages_decrypted");
	expect(offsetof(struct hakios_fp_stats, decrypt_errors) == 56u, "stats decrypt_errors");
	expect(offsetof(struct hakios_fp_stats, idempotent_hits) == 64u, "stats idempotent_hits");
	expect(offsetof(struct hakios_fp_stats, unreg_count) == 72u, "stats unreg_count");
	expect(hakios_ioc(HAKIOS_IOC_IN, (uint32_t)'F', 1u, 96u) == 0x80604601u, "IOC_REGISTER");
	expect(hakios_ioc(HAKIOS_IOC_IN, (uint32_t)'F', 2u, 32u) == 0x80204602u, "IOC_UNREGISTER");
	expect(hakios_ioc(HAKIOS_IOC_VOID, (uint32_t)'F', 3u, 0u) == 0x20004603u, "IOC_FLUSH_ALL");
	expect(hakios_ioc(HAKIOS_IOC_OUT, (uint32_t)'F', 4u, 80u) == 0x40504604u, "IOC_GET_STATS");
	expect(HAKIOS_FP_ABI_MAGIC == 0x484B4650u, "ABI magic");
	expect(HAKIOS_FP_ABI_VERSION == 1u, "ABI version");
}

static int hex_nibble(unsigned char c)
{
	if (c >= '0' && c <= '9') {
		return (int)(c - '0');
	}
	if (c >= 'a' && c <= 'f') {
		return (int)(c - 'a' + 10);
	}
	if (c >= 'A' && c <= 'F') {
		return (int)(c - 'A' + 10);
	}
	return -1;
}

static int parse_selector(const char *s, uint32_t *user_out, uint32_t *key_out)
{
	size_t i;
	uint32_t user = 0u;
	uint32_t key = 0u;
	if (s == NULL || user_out == NULL || key_out == NULL || strlen(s) != 17u) {
		return 0;
	}
	if (s[8] != ':' && s[8] != '_') {
		return 0;
	}
	for (i = 0u; i < 8u; i++) {
		int n = hex_nibble((unsigned char)s[i]);
		if (n < 0) {
			return 0;
		}
		user = (user << 4) | (uint32_t)n;
	}
	for (i = 9u; i < 17u; i++) {
		int n = hex_nibble((unsigned char)s[i]);
		if (n < 0) {
			return 0;
		}
		key = (key << 4) | (uint32_t)n;
	}
	*user_out = user;
	*key_out = key;
	return 1;
}

static int relpath_safe(const char *rel)
{
	size_t i = 0u;
	size_t seg_start = 0u;
	if (rel == NULL || rel[0] == '\0' || rel[0] == '/') {
		return 0;
	}
	for (;; i++) {
		unsigned char c = (unsigned char)rel[i];
		if (c == '\\' || (c != '\0' && (c < 0x20u || c == 0x7fu))) {
			return 0;
		}
		if (c == '/' || c == '\0') {
			size_t seg_len = i - seg_start;
			if (seg_len == 0u) {
				return 0;
			}
			if (seg_len == 1u && rel[seg_start] == '.') {
				return 0;
			}
			if (seg_len == 2u && rel[seg_start] == '.' && rel[seg_start + 1u] == '.') {
				return 0;
			}
			if (c == '\0') {
				break;
			}
			seg_start = i + 1u;
		}
	}
	return i < 4096u;
}

static int normalize_bundle(const char *raw, char *out, size_t cap)
{
	const char *root = "/private/var/containers/Bundle/Application";
	const char *alias = "/var/containers/Bundle/Application/";
	char tmp[1024];
	size_t n;
	int wrote;
	if (raw == NULL || raw[0] == '\0' || strstr(raw, "..") != NULL) {
		return 0;
	}
	if (strncmp(raw, alias, strlen(alias)) == 0) {
		wrote = snprintf(tmp, sizeof(tmp), "/private%s", raw);
	} else {
		wrote = snprintf(tmp, sizeof(tmp), "%s", raw);
	}
	if (wrote < 0 || (size_t)wrote >= sizeof(tmp)) {
		return 0;
	}
	if (strncmp(tmp, root, strlen(root)) != 0) {
		return 0;
	}
	n = strlen(tmp);
	if (n < 4u || strcmp(tmp + n - 4u, ".app") != 0 || n + 1u > cap) {
		return 0;
	}
	memcpy(out, tmp, n + 1u);
	return 1;
}

static void test_contract_parsers(void)
{
	uint32_t user = 0u;
	uint32_t key = 0u;
	char path[1024];
	expect(parse_selector("01234567:89abcdef", &user, &key) == 1, "selector colon");
	expect(user == 0x01234567u && key == 0x89abcdefu, "selector values");
	expect(parse_selector("01234567_89ABCDEF", &user, &key) == 1, "selector underscore");
	expect(user == 0x01234567u && key == 0x89abcdefu, "selector uppercase");
	expect(parse_selector("01234567-89abcdef", &user, &key) == 0, "selector bad sep");
	expect(parse_selector("0123456789abcdef", &user, &key) == 0, "selector short");
	expect(parse_selector(NULL, &user, &key) == 0, "selector null");
	expect(relpath_safe("Frameworks/Foo.framework/Foo") == 1, "relpath ok");
	expect(relpath_safe("/abs") == 0, "relpath absolute");
	expect(relpath_safe("a/../b") == 0, "relpath dotdot");
	expect(relpath_safe("a//b") == 0, "relpath empty seg");
	expect(relpath_safe("") == 0, "relpath empty");
	expect(relpath_safe("a\\b") == 0, "relpath backslash");
	expect(normalize_bundle("/var/containers/Bundle/Application/UUID/App.app", path, sizeof(path)) == 1,
	    "bundle alias");
	expect(strcmp(path, "/private/var/containers/Bundle/Application/UUID/App.app") == 0, "bundle rewritten");
	expect(normalize_bundle("/private/var/containers/Bundle/Application/UUID/App.app", path, sizeof(path)) == 1,
	    "bundle canonical");
	expect(normalize_bundle("/tmp/App.app", path, sizeof(path)) == 0, "bundle outside root");
	expect(normalize_bundle("/private/var/containers/Bundle/Application/../App.app", path, sizeof(path)) == 0,
	    "bundle dotdot");
	expect(normalize_bundle("/private/var/containers/Bundle/Application/UUID/App", path, sizeof(path)) == 0,
	    "bundle suffix");
}

static char *load_file(const char *root, const char *rel, size_t *len_out)
{
	char path[1200];
	FILE *fp;
	long n;
	char *buf;
	size_t got;
	int wrote = snprintf(path, sizeof(path), "%s/%s", root, rel);
	if (wrote < 0 || (size_t)wrote >= sizeof(path)) {
		return NULL;
	}
	fp = fopen(path, "rb");
	if (fp == NULL) {
		return NULL;
	}
	if (fseek(fp, 0, SEEK_END) != 0) {
		fclose(fp);
		return NULL;
	}
	n = ftell(fp);
	if (n < 0 || fseek(fp, 0, SEEK_SET) != 0) {
		fclose(fp);
		return NULL;
	}
	buf = (char *)malloc((size_t)n + 1u);
	if (buf == NULL) {
		fclose(fp);
		return NULL;
	}
	got = fread(buf, 1u, (size_t)n, fp);
	fclose(fp);
	if (got != (size_t)n) {
		free(buf);
		return NULL;
	}
	buf[got] = '\0';
	*len_out = got;
	return buf;
}

static void expect_text(const char *text, const char *needle, const char *msg)
{
	expect(text != NULL && needle != NULL && strstr(text, needle) != NULL, msg);
}

static void expect_absent(const char *text, const char *needle, const char *msg)
{
	expect(text != NULL && (needle == NULL || strstr(text, needle) == NULL), msg);
}

static int has_redwood_prefix(const char *text)
{
	const char *p = text;
	while (p != NULL && (p = strstr(p, "/redwood")) != NULL) {
		if (p < text + 7 || memcmp(p - 7, "libexec", 7) != 0) {
			return 1;
		}
		p += 8;
	}
	return 0;
}

static int trailing_ws(const char *text)
{
	const char *p = text;
	while (*p != '\0') {
		const char *nl = strchr(p, '\n');
		const char *end = nl != NULL ? nl : p + strlen(p);
		if (end > p && (end[-1] == ' ' || end[-1] == '\t')) {
			return 1;
		}
		if (nl == NULL) {
			break;
		}
		p = nl + 1;
	}
	return 0;
}

static const char *const kSources[] = {
	"package/redwood_fp_enroll.h",
	"package/redwood_fp_enroll.cpp",
	"package/redwood_fp_enroll_assets.h",
	"package/redwood_fpdec.h",
	"package/redwood_fpdec.c",
	"package/redwood_fpd.mm",
};

static void test_sources(const char *root)
{
	size_t i;
	for (i = 0u; i < sizeof(kSources) / sizeof(kSources[0]); i++) {
		size_t len = 0u;
		char *text = load_file(root, kSources[i], &len);
		char msg[256];
		expect(text != NULL, kSources[i]);
		if (text == NULL) {
			continue;
		}
		snprintf(msg, sizeof(msg), "%s NUL", kSources[i]);
		expect(memchr(text, '\0', len) == NULL, msg);
		snprintf(msg, sizeof(msg), "%s CR", kSources[i]);
		expect(memchr(text, '\r', len) == NULL, msg);
		snprintf(msg, sizeof(msg), "%s BOM", kSources[i]);
		expect(!(len >= 3u && (unsigned char)text[0] == 0xefu && (unsigned char)text[1] == 0xbbu &&
		    (unsigned char)text[2] == 0xbfu), msg);
		snprintf(msg, sizeof(msg), "%s trailing whitespace", kSources[i]);
		expect(!trailing_ws(text), msg);
		snprintf(msg, sizeof(msg), "%s SPDX", kSources[i]);
		expect_text(text, "SPDX-License-Identifier: GPL-3.0-or-later", msg);
		snprintf(msg, sizeof(msg), "%s upstream", kSources[i]);
		expect_text(text, "https://github.com/GIT-LINCC/nx789j-hakios-ios26", msg);
		snprintf(msg, sizeof(msg), "%s hakios var", kSources[i]);
		expect_absent(text, "/private/var/hakios", msg);
		snprintf(msg, sizeof(msg), "%s xnu-12377", kSources[i]);
		expect_absent(text, "xnu-12377", msg);
		snprintf(msg, sizeof(msg), "%s 23G90", kSources[i]);
		expect_absent(text, "23G90", msg);
		snprintf(msg, sizeof(msg), "%s 25.6.0", kSources[i]);
		expect_absent(text, "25.6.0", msg);
		snprintf(msg, sizeof(msg), "%s T8150", kSources[i]);
		expect_absent(text, "T8150", msg);
		snprintf(msg, sizeof(msg), "%s /redwood prefix", kSources[i]);
		expect(!has_redwood_prefix(text), msg);
		free(text);
	}
}

static void test_source_contracts(const char *root)
{
	size_t len = 0u;
	char *enroll_h = load_file(root, "package/redwood_fp_enroll.h", &len);
	char *enroll_cpp = load_file(root, "package/redwood_fp_enroll.cpp", &len);
	char *assets = load_file(root, "package/redwood_fp_enroll_assets.h", &len);
	char *dec_h = load_file(root, "package/redwood_fpdec.h", &len);
	char *dec_c = load_file(root, "package/redwood_fpdec.c", &len);
	char *fpd = load_file(root, "package/redwood_fpd.mm", &len);
	const char *fields[] = {
		"struct hakios_fp_reg_req {", "uint32_t magic;", "uint32_t version;", "uint32_t flags;",
		"uint32_t dev;", "uint64_t ino;", "uint64_t file_size;", "uint64_t slice_offset;",
		"uint32_t cpu_type;", "uint32_t cpu_subtype;", "uint32_t cryptoff;", "uint32_t cryptsize;",
		"uint32_t page_count;", "uint32_t reserved0;", "uint8_t  work16[16];",
		"uint64_t records_user_addr;", "uint64_t records_bytes;", "struct hakios_fp_unreg_req {",
		"uint64_t ino;", "uint32_t cpu_subtype;", "struct hakios_fp_stats {", "uint64_t total_pages;",
		"uint64_t unreg_count;"
	};
	const char *p;
	size_t i;
	expect_text(enroll_h, "Apache-2.0", "enroll.h Apache-2.0");
	expect_text(enroll_cpp, "Apache-2.0", "enroll.cpp Apache-2.0");
	expect_text(assets, "Apache-2.0", "assets Apache-2.0");
	expect_absent(enroll_cpp, "printf(", "enroll.cpp printf");
	expect_absent(enroll_cpp, "NSLog", "enroll.cpp NSLog");
	expect_text(dec_h, "\"/private/var/db/fuxi-redwood-adi/fairplay\"", "fpdec cred dir");
	expect_text(dec_c, "_Static_assert(sizeof(struct hakios_fp_reg_req) == 96u", "assert 96");
	expect_text(dec_c, "_Static_assert(sizeof(struct hakios_fp_unreg_req) == 32u", "assert 32");
	expect_text(dec_c, "_Static_assert(sizeof(struct hakios_fp_stats) == 80u", "assert 80");
	expect_text(dec_c, "#define HAKIOS_FP_IOC_REGISTER   _IOW('F', 1, struct hakios_fp_reg_req)", "ioc register");
	expect_text(dec_c, "#define HAKIOS_FP_IOC_UNREGISTER _IOW('F', 2, struct hakios_fp_unreg_req)", "ioc unreg");
	expect_text(dec_c, "#define HAKIOS_FP_IOC_FLUSH_ALL  _IO('F', 3)", "ioc flush");
	expect_text(dec_c, "#define HAKIOS_FP_IOC_GET_STATS  _IOR('F', 4, struct hakios_fp_stats)", "ioc stats");
	expect_text(dec_c, "rw_fpdec_backend_t backend = RW_FPDEC_BACKEND_KERNEL;", "default kernel backend");
	expect_text(dec_c, "0x484B4650u", "magic literal");
	p = dec_c;
	for (i = 0u; i < sizeof(fields) / sizeof(fields[0]); i++) {
		expect(p != NULL && (p = strstr(p, fields[i])) != NULL, fields[i]);
		if (p != NULL) {
			p += strlen(fields[i]);
		}
	}
	expect_text(fpd, "constexpr uint16_t kPort = 19837u;", "port");
	expect_text(fpd, "constexpr const char *kStateDir = \"/private/var/db/fuxi-redwood-adi/fairplay\";", "state dir");
	expect_text(fpd, "\"/private/var/db/fuxi-redwood-adi/fairplay/.rw_fpdec_armed\"", "armed marker");
	expect_text(fpd, "constexpr const char *kReqPrefix = \".rw_fpdec_req_\";", "request prefix");
	expect_text(fpd, "constexpr const char *kFpdecBin = \"/usr/libexec/redwood_fpdec\";", "fpdec bin");
	expect_text(fpd, "path == \"/health\" || path == \"/healthz\"", "route health");
	expect_text(fpd, "path == \"/v1/fairplay/status\"", "route status");
	expect_text(fpd, "path == \"/v1/fairplay/enroll_status\"", "route enroll_status");
	expect_text(fpd, "path == \"/v1/fairplay/auto_enroll\"", "route auto_enroll");
	expect_text(fpd, "path == \"/v1/fairplay/authorize_prepare\"", "route authorize_prepare");
	expect_text(fpd, "path == \"/v1/fairplay/authorize_complete\"", "route authorize_complete");
	expect_text(fpd, "path == \"/v1/fairplay/decrypt\"", "route decrypt");
	expect_text(fpd, "path == \"/v1/fairplay/scan\"", "route scan");
	expect_text(fpd, "path == \"/v1/fairplay/kernel_status\"", "route kernel_status");
	expect_text(fpd, "path == \"/v1/fairplay/kernel_flush\"", "route kernel_flush");
	expect_text(fpd, "@\"bundle\"", "json bundle");
	expect_text(fpd, "@\"path\"", "json path");
	expect_text(fpd, "@\"dsid\"", "json dsid");
	expect_text(fpd, "@\"keybag_b64\"", "json keybag_b64");
	expect_text(fpd, "@\"keybag_path\"", "json keybag_path");
	expect_text(fpd, "@\"hw_hex\"", "json hw_hex");
	expect_text(fpd, "@\"force\"", "json force");
	expect_text(fpd, "atomic_write_file(path, credential, 16u, 0600);", "cred mode 0600");
	expect_text(fpd, "atomic_write_file(kEnrollState, state_json.data(), state_json.size(), 0600);", "state mode 0600");
	expect_text(fpd, "mkdir(kStateDir, 0755);", "state dir 0755");
	expect_text(fpd, "chmod(kStateDir, 0755);", "state dir chmod 0755");
	expect_text(fpd, "@\"session_id\"", "json session_id");
	expect_text(fpd, "htonl(INADDR_LOOPBACK)", "loopback bind");
	expect_text(fpd, "int64_t deadline = monotonic_ms() + static_cast<int64_t>(timeout_ms);", "monotonic capture deadline");
	expect_text(fpd, "int64_t remain = deadline - monotonic_ms();", "monotonic capture remain");
	expect_absent(fpd, "static_cast<int64_t>(time(nullptr)) * 1000LL", "no wall-clock capture deadline");
	expect_text(fpd, "kRetryDelaySec", "boot scan retry schedule");
	expect_text(fpd, "kernel_registered_count()", "boot scan kernel reg check");
	expect_text(fpd, "scan_output_is_complete(", "boot scan json completion check");
	expect_text(fpd, "@\"boot_scan_done\"", "status boot_scan_done");
	expect_absent(fpd, "NSLog", "fpd NSLog");
	expect_absent(fpd, "syslog", "fpd syslog");
	expect(fpd != NULL && strstr(fpd, "fprintf(") != NULL && strstr(strstr(fpd, "fprintf(") + 8, "fprintf(") == NULL,
	    "fpd single fprintf");
	free(enroll_h);
	free(enroll_cpp);
	free(assets);
	free(dec_h);
	free(dec_c);
	free(fpd);
}

static void append_decl(char *dst, size_t *used, size_t cap, const char *start, const char *semi)
{
	char chunk[512];
	char *readp;
	char *writep;
	int any = 0;
	size_t n = (size_t)(semi - start);
	if (n >= sizeof(chunk)) {
		n = sizeof(chunk) - 1u;
	}
	memcpy(chunk, start, n);
	chunk[n] = '\0';
	readp = chunk;
	writep = chunk;
	while (*readp != '\0') {
		if (readp[0] == '/' && readp[1] == '*') {
			char *end = strstr(readp + 2, "*/");
			if (end == NULL) {
				break;
			}
			readp = end + 2;
			continue;
		}
		if (readp[0] == '/' && readp[1] == '/') {
			while (*readp != '\0' && *readp != '\n') {
				readp++;
			}
			continue;
		}
		*writep++ = *readp++;
	}
	*writep = '\0';
	for (readp = chunk; *readp != '\0'; readp++) {
		if (*readp == ' ' || *readp == '\t' || *readp == '\r' || *readp == '\n') {
			continue;
		}
		if (*used + 1u >= cap) {
			return;
		}
		dst[(*used)++] = *readp;
		any = 1;
	}
	if (any && *used + 1u < cap) {
		dst[(*used)++] = ';';
	}
}

static void expect_struct_parity(const char *label, const char *a, const char *b, const char *name)
{
	char key[96];
	char left[1024];
	char right[1024];
	const char *src[2] = {a, b};
	char *dst[2] = {left, right};
	size_t k;
	int wrote = snprintf(key, sizeof(key), "struct %s {", name);
	if (wrote < 0 || (size_t)wrote >= sizeof(key)) {
		expect(0, label);
		return;
	}
	for (k = 0u; k < 2u; k++) {
		const char *p = src[k] != NULL ? strstr(src[k], key) : NULL;
		const char *end = p != NULL ? strchr(p, '}') : NULL;
		size_t used = 0u;
		if (end == NULL) {
			dst[k][0] = '\0';
			continue;
		}
		p = strchr(p, '{') + 1;
		while (p < end) {
			const char *semi = strchr(p, ';');
			if (semi == NULL || semi > end) {
				break;
			}
			append_decl(dst[k], &used, sizeof(left), p, semi);
			p = semi + 1;
		}
		dst[k][used < sizeof(left) ? used : sizeof(left) - 1u] = '\0';
	}
	expect(strcmp(left, right) == 0 && left[0] != '\0', label);
}

static void test_kernel_header(const char *root)
{
	size_t header_len = 0u;
	size_t dec_len = 0u;
	char *text = load_file(root, "patches/xnu-11417/added/bsd/dev/HakiosFairPlayCore.h", &header_len);
	char *dec = load_file(root, "package/redwood_fpdec.c", &dec_len);
	const char *needles[] = {
		"struct hakios_fp_reg_req {",
		"uint32_t magic;",
		"uint64_t ino;",
		"uint64_t slice_offset;",
		"uint8_t  work16[16];",
		"uint64_t records_bytes;",
		"struct hakios_fp_unreg_req {",
		"uint64_t ino;",
		"struct hakios_fp_stats {",
		"uint64_t unreg_count;",
		"#define HAKIOS_FP_IOC_REGISTER   _IOW('F', 1, struct hakios_fp_reg_req)",
		"#define HAKIOS_FP_IOC_UNREGISTER _IOW('F', 2, struct hakios_fp_unreg_req)",
		"#define HAKIOS_FP_IOC_FLUSH_ALL  _IO('F', 3)",
		"#define HAKIOS_FP_IOC_GET_STATS  _IOR('F', 4, struct hakios_fp_stats)",
		"_Static_assert(sizeof(struct hakios_fp_reg_req) == 96u",
		"_Static_assert(sizeof(struct hakios_fp_unreg_req) == 32u",
		"_Static_assert(sizeof(struct hakios_fp_stats) == 80u",
	};
	const char *p;
	size_t i;
	if (text == NULL || dec == NULL) {
		expect(0, "canonical HakiosFairPlayCore.h present");
		free(text);
		free(dec);
		return;
	}
	expect(memchr(text, '\r', header_len) == NULL, "nuwa kernel header CR");
	expect(dec_len > 0u, "fpdec bytes");
	expect_absent(text, "xnu-12377", "kernel header xnu-12377");
	expect_absent(text, "XNU-12377", "kernel header XNU-12377");
	expect_absent(text, "/private/var/hakios", "kernel header var path");
	p = text;
	for (i = 0u; i < sizeof(needles) / sizeof(needles[0]); i++) {
		expect(p != NULL && (p = strstr(p, needles[i])) != NULL, needles[i]);
		if (p != NULL) {
			p += strlen(needles[i]);
		}
	}
	expect_struct_parity("kernel/userland reg_req field parity", text, dec, "hakios_fp_reg_req");
	expect_struct_parity("kernel/userland unreg_req field parity", text, dec, "hakios_fp_unreg_req");
	expect_struct_parity("kernel/userland stats field parity", text, dec, "hakios_fp_stats");
	free(text);
	free(dec);
}

int main(int argc, char **argv)
{
	if (argc != 2 || argv[1][0] == '\0') {
		fprintf(stderr, "usage: nuwa_redwood_fp_host <repo-root>\n");
		return 2;
	}
	test_abi();
	test_contract_parsers();
	test_sources(argv[1]);
	test_source_contracts(argv[1]);
	test_kernel_header(argv[1]);
	if (checks < 0) {
		return 1;
	}
	printf("PASS %d checks\n", checks);
	return 0;
}
