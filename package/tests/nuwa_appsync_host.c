// SPDX-License-Identifier: GPL-3.0-or-later
// Host policy checks for the nuwa AppSync path and Mach-O safety rules.
//
// NuwaAppSync.m / UniXNU Signing.m classify user bundles and preflight code
// before repairing signatures. This host test mirrors those pure path rules
// and exercises generated jbprobe-style Mach-O layouts so CI can catch
// accidental widening to system paths or FairPlay acceptance.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MH_MAGIC 0xfeedfaceu
#define MH_MAGIC_64 0xfeedfacfu
#define FAT_CIGAM 0xbebafecau
#define FAT_CIGAM_64 0xbfbafecau
#define LC_ENCRYPTION_INFO 0x21u
#define LC_ENCRYPTION_INFO_64 0x2cu
#define LC_CODE_SIGNATURE 0x1du
#define LC_MAIN 0x80000028u
#define LC_SEGMENT_64 0x19u

static int failures = 0;
static int checks = 0;

#define CHECK(expr) do { \
    ++checks; \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        ++failures; \
    } \
} while (0)

static int starts_with(const char *s, const char *prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

// Mirrors -[NSString pathComponents] plus standardizing dot components.
static int has_app_component(const char *path) {
    const char *p = path;
    int found = 0;
    while (*p) {
        while (*p == '/') ++p;
        const char *start = p;
        while (*p && *p != '/') ++p;
        size_t len = (size_t)(p - start);
        if (len == 1 && start[0] == '.') continue;
        if (len == 2 && start[0] == '.' && start[1] == '.') return -1; // unresolved .. is rejected
        if (len > 4 && memcmp(start + len - 4, ".app", 4) == 0) found = 1;
    }
    return found;
}

static int user_bundle_path(const char *path) {
    if (!path || path[0] != '/') return 0;
    if (!starts_with(path, "/private/var/") && !starts_with(path, "/var/")) return 0;
    // Match NSString.URLByStandardizingPath: /var/... may resolve to /private/var/...
    // but a literal '..' component must not escape or widen the classification.
    return has_app_component(path) == 1;
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t swap32(uint32_t v) {
    return (v >> 24) | ((v >> 8) & 0xff00u) | ((v << 8) & 0xff0000u) | (v << 24);
}

// Mirrors Signing.m thinCode(): validate header/load-command bounds and reject
// any LC_ENCRYPTION_INFO(_64) with cryptid != 0 (FairPlay).
static int thin_code(const uint8_t *buf, size_t size) {
    if (size < 28) return 0;
    uint32_t magic = read_le32(buf);
    if (magic != MH_MAGIC && magic != MH_MAGIC_64) return 0;
    size_t head = magic == MH_MAGIC_64 ? 32 : 28;
    if (size < head) return 0;
    uint32_t ncmds = read_le32(buf + 16);
    uint32_t sizeofcmds = read_le32(buf + 20);
    if (ncmds > 16384 || sizeofcmds > size - head) return 0;
    size_t cursor = head, limit = head + sizeofcmds;
    for (uint32_t i = 0; i < ncmds; ++i) {
        if (limit - cursor < 8) return 0;
        uint32_t cmd = read_le32(buf + cursor);
        uint32_t cmdsize = read_le32(buf + cursor + 4);
        if (cmdsize < 8 || cmdsize > limit - cursor) return 0;
        if (cmd == LC_ENCRYPTION_INFO || cmd == LC_ENCRYPTION_INFO_64) {
            if (cmdsize < 20) return 0;
            uint32_t cryptid = read_le32(buf + cursor + 16);
            if (cryptid != 0) return 0;
        }
        cursor += cmdsize;
    }
    return cursor == limit;
}

static int fat_code(const uint8_t *buf, size_t size) {
    if (size < 8) return 0;
    uint32_t magic = read_le32(buf);
    if (magic != FAT_CIGAM && magic != FAT_CIGAM_64) return 0;
    uint32_t count = swap32(read_le32(buf + 4));
    if (count == 0 || count > 32) return 0;
    size_t stride = magic == FAT_CIGAM_64 ? 32 : 20;
    if ((size - 8) / stride < count) return 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t *arch = buf + 8 + (size_t)i * stride;
        uint64_t offset, length;
        if (magic == FAT_CIGAM_64) {
            offset = ((uint64_t)swap32(read_le32(arch + 8)) << 32) | swap32(read_le32(arch + 12));
            length = ((uint64_t)swap32(read_le32(arch + 16)) << 32) | swap32(read_le32(arch + 20));
        } else {
            offset = swap32(read_le32(arch + 8));
            length = swap32(read_le32(arch + 12));
        }
        if (offset > size || length > size - offset) return 0;
        if (!thin_code(buf + offset, (size_t)length)) return 0;
    }
    return 1;
}

static size_t put_seg64(uint8_t *p, const char *name, uint64_t vmaddr, uint64_t vmsize,
                        uint64_t fileoff, uint64_t filesize) {
    memset(p, 0, 72);
    uint32_t *w = (uint32_t *)p;
    w[0] = LC_SEGMENT_64; w[1] = 72;
    strncpy((char *)p + 8, name, 15);
    uint64_t *q = (uint64_t *)(p + 24);
    q[0] = vmaddr; q[1] = vmsize; q[2] = fileoff; q[3] = filesize;
    return 72;
}

static size_t build_probe_macho(uint8_t *buf, size_t capacity, uint32_t cryptid, int include_encryption) {
    memset(buf, 0, capacity);
    size_t pos = 32;
    pos += put_seg64(buf + pos, "__PAGEZERO", 0, 0x100000000ull, 0, 0);
    pos += put_seg64(buf + pos, "__TEXT", 0x100000000ull, 0x4000, 0, 0x4000);
    pos += put_seg64(buf + pos, "__LINKEDIT", 0x100004000ull, 0x1000, 0x4000, 0);
    // LC_MAIN
    uint32_t *maincmd = (uint32_t *)(buf + pos);
    maincmd[0] = LC_MAIN; maincmd[1] = 24;
    *(uint64_t *)(buf + pos + 8) = 0x1000;
    *(uint64_t *)(buf + pos + 16) = 0;
    pos += 24;
    if (include_encryption) {
        uint32_t *enc = (uint32_t *)(buf + pos);
        enc[0] = LC_ENCRYPTION_INFO_64; enc[1] = 24;
        enc[2] = 0x1000; enc[3] = 0x1000;
        memcpy(buf + pos + 16, &cryptid, 4);
        enc[5] = 0;
        pos += 24;
    } else {
        uint32_t *cs = (uint32_t *)(buf + pos);
        cs[0] = LC_CODE_SIGNATURE; cs[1] = 16; cs[2] = 0x4000; cs[3] = 0;
        pos += 16;
    }
    uint32_t *hdr = (uint32_t *)buf;
    hdr[0] = MH_MAGIC_64; hdr[1] = 0x0100000cu; hdr[2] = 0; hdr[3] = 2;
    // 3 segments + LC_MAIN + encryption/cs command
    hdr[4] = 5;
    hdr[5] = (uint32_t)(pos - 32);
    return pos;
}

static void test_paths(void) {
    CHECK(user_bundle_path("/private/var/containers/Bundle/Application/UUID/Demo.app"));
    CHECK(user_bundle_path("/var/installd/Library/Caches/com.apple.mobile.installd.staging/temp.6X5N05/extracted/Payload/JBProbeTest.app"));
    CHECK(user_bundle_path("/private/var/containers/Bundle/Application/UUID/Demo.app/PlugIns/Ext.appex"));
    CHECK(user_bundle_path("/var/installd/temp/app/Frameworks/Nested.app/Frameworks/X.framework"));
    CHECK(!user_bundle_path("/Applications/Demo.app"));
    CHECK(!user_bundle_path("/System/Library/CoreServices/SpringBoard.app"));
    CHECK(!user_bundle_path("/private/var/mobile"));
    CHECK(!user_bundle_path("/private/var/foo/.app"));
    CHECK(!user_bundle_path("/private/var/foo/App.app/../../System/SpringBoard.app")); // rejected: .. component
    CHECK(!user_bundle_path("/private/var/foo/../System/SpringBoard.app"));
    CHECK(!user_bundle_path("/private/var/foo/../Applications/Demo.app"));
    CHECK(!user_bundle_path("relative/Demo.app"));
    CHECK(!user_bundle_path(""));
}

static void test_macho(void) {
    uint8_t buf[0x2000];
    size_t used = build_probe_macho(buf, sizeof(buf), 0, 0);
    CHECK(used == 288); // 32-byte header + 256 bytes of load commands
    CHECK(thin_code(buf, 0x4000));
    CHECK(thin_code(buf, used));

    // FairPlay / encrypted slices must never be accepted for repair.
    build_probe_macho(buf, sizeof(buf), 1, 1);
    CHECK(!thin_code(buf, 0x4000));
    build_probe_macho(buf, sizeof(buf), 0, 1);
    CHECK(thin_code(buf, 0x4000));

    // Truncated command table / bad load command size.
    build_probe_macho(buf, sizeof(buf), 0, 0);
    CHECK(!thin_code(buf, 200));
    build_probe_macho(buf, sizeof(buf), 0, 0);
    uint32_t *first = (uint32_t *)(buf + 32);
    first[1] = 4; // < 8
    CHECK(!thin_code(buf, 0x4000));
    build_probe_macho(buf, sizeof(buf), 0, 0);
    first[1] = 0x1000; // > remaining
    CHECK(!thin_code(buf, 0x4000));

    // Fat container: big-endian header, one valid slice.
    uint8_t fat[0x5000];
    memset(fat, 0, sizeof(fat));
    build_probe_macho(fat + 0x100, 0x4000, 0, 0);
    fat[0] = 0xca; fat[1] = 0xfe; fat[2] = 0xba; fat[3] = 0xbe;
    fat[4] = 0; fat[5] = 0; fat[6] = 0; fat[7] = 1;
    fat[8] = 0x01; fat[9] = 0x00; fat[10] = 0x00; fat[11] = 0x0c;
    fat[12] = 0; fat[13] = 0; fat[14] = 0; fat[15] = 0;
    fat[16] = 0; fat[17] = 0; fat[18] = 0x01; fat[19] = 0x00; // offset 0x100
    fat[20] = 0; fat[21] = 0; fat[22] = 0x40; fat[23] = 0;    // size 0x4000
    fat[24] = 0; fat[25] = 0; fat[26] = 0; fat[27] = 12;
    CHECK(fat_code(fat, 0x4100));
    CHECK(!fat_code(fat, 0x1000)); // slice outside file
    build_probe_macho(fat + 0x100, 0x4000, 1, 1);
    CHECK(!fat_code(fat, 0x4100)); // encrypted slice rejected
}

// Mirrors signingInfoWithApplicationIdentifier() in NuwaAppSync.m: a repaired
// ad-hoc signature has no provisioning identity, so the in-memory signing info
// handed to installd gets an application-identifier from the bundle Info.plist
// (team-qualified when a team identifier entitlement exists). Existing values
// are preserved unchanged. NOTE: this is a C-only mirror of the derivation;
// the ObjC implementation (bundleIdentifierForURL .app root walk, SigningID
// fallback, nil Entitlements creation, non-NSDictionary passthrough) is pinned
// by static needles in scripts/check-appsync-host.py and compiled in ARM CI.
static int fill_application_identifier(const char *existing, const char *team,
                                       const char *bundle_id, char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    if (existing && existing[0]) {
        snprintf(out, cap, "%s", existing);
        return 0; // already present
    }
    if (!bundle_id || !bundle_id[0]) return -1; // cannot synthesize
    if (team && team[0]) snprintf(out, cap, "%s.%s", team, bundle_id);
    else snprintf(out, cap, "%s", bundle_id);
    return 1; // synthesized
}

static void test_application_identifier(void) {
    char out[128];
    CHECK(fill_application_identifier(NULL, NULL, "com.jbprobe.minitest", out, sizeof(out)) == 1);
    CHECK(strcmp(out, "com.jbprobe.minitest") == 0);
    CHECK(fill_application_identifier(NULL, "TEAM123456", "com.example.app", out, sizeof(out)) == 1);
    CHECK(strcmp(out, "TEAM123456.com.example.app") == 0);
    CHECK(fill_application_identifier("TEAM.org.existing", NULL, "com.example.app", out, sizeof(out)) == 0);
    CHECK(strcmp(out, "TEAM.org.existing") == 0);
    CHECK(fill_application_identifier("", NULL, "com.example.app", out, sizeof(out)) == 1);
    CHECK(strcmp(out, "com.example.app") == 0);
    CHECK(fill_application_identifier(NULL, NULL, "", out, sizeof(out)) == -1);
    CHECK(fill_application_identifier(NULL, "TEAM", NULL, out, sizeof(out)) == -1);
}

int main(void) {
    test_paths();
    test_macho();
    test_application_identifier();
    if (failures) {
        fprintf(stderr, "FAIL: nuwa_appsync_host (%d/%d checks failed)\n", failures, checks);
        return 1;
    }
    printf("PASS: nuwa_appsync_host (%d checks)\n", checks);
    return 0;
}
