// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 GIT-LINCC & contributors
// Upstream: https://github.com/GIT-LINCC/nx789j-hakios-ios26
// Notice: Keep this header and license intact; if porting or re-implementing
// this module's design, please credit the upstream repository in your README.
//
// Pure-C++20 zero-VM FairPlay machine-authorization kbsync, keybag unwrap, and
// SC Info.sidb account key extraction (uses MbedTLS 3.6.2 only, zero Apple binaries).
// Algorithm & protocol tables adapted from hyperion-cs/appleseum (Apache-2.0, 9122070).

#include "redwood_fp_enroll.h"
#include "redwood_fp_enroll_assets.h"

#include <mbedtls/aes.h>
#include <mbedtls/md5.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha1.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <unordered_map>

#ifdef __APPLE__
#include <stdlib.h>  // arc4random_buf
#endif

namespace rw_fp_enroll {

void secure_zero(void *ptr, size_t len) {
	if (ptr && len > 0u) {
		mbedtls_platform_zeroize(ptr, len);
	}
}

void AccountKey::clear() {
	key_id = 0u;
	secure_zero(model_key, sizeof(model_key));
	secure_zero(credential, sizeof(credential));
}

void EnrollResult::clear() {
	user_id = 0u;
	for (auto &k : keys) {
		k.clear();
	}
	keys.clear();
}

namespace {

using namespace rw_fp_enroll_assets;

static inline void set_err(std::string *err_out, const char *msg) {
	if (err_out) *err_out = msg;
}

static inline uint8_t u8(uint32_t v) { return static_cast<uint8_t>(v & 0xffu); }
static inline uint8_t u8s(int32_t v) { return static_cast<uint8_t>(static_cast<uint32_t>(v) & 0xffu); }

static inline uint8_t rotl8(uint8_t v, int k) {
	unsigned n = static_cast<unsigned>(k) & 7u;
	return n == 0u ? v : static_cast<uint8_t>((v << n) | (v >> (8u - n)));
}

static inline uint32_t rotl32(uint32_t v, int k) {
	unsigned n = static_cast<unsigned>(k) & 31u;
	return n == 0u ? v : ((v << n) | (v >> (32u - n)));
}

// cryptoutil.Rotate: counts wrap mod 8; zero count returns 0 (unlike rotl8).
static inline uint8_t zero_rotl8(uint8_t value, uint8_t count) {
	count &= 7u;
	if (count == 0u) return 0u;
	return rotl8(value, static_cast<int>(count));
}

// keybag/kdf.go xorRot8: when r&7==0, (v<<0)^(v>>0) == 0.
static inline uint8_t xor_rot8(uint8_t v, uint8_t r) {
	r &= 7u;
	return static_cast<uint8_t>((v << r) ^ (v >> ((8u - r) & 7u)));
}

static inline uint8_t select8(uint8_t mask, uint8_t yes, uint8_t no) {
	return static_cast<uint8_t>((mask & yes) | (static_cast<uint8_t>(~mask) & no));
}

static inline uint8_t maj8(uint8_t a, uint8_t b, uint8_t c) {
	return static_cast<uint8_t>((a & b) | (c & (a | b)));
}

static inline uint8_t cube8(uint8_t x) {
	return u8(static_cast<uint32_t>(x) * static_cast<uint32_t>(x) * static_cast<uint32_t>(x));
}

static inline uint16_t read_be16(const uint8_t *p) {
	return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

static inline uint32_t read_be32(const uint8_t *p) {
	return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
	       (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

static inline uint32_t read_le32(const uint8_t *p) {
	return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
	       (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

static inline void write_be32(uint8_t *p, uint32_t v) {
	p[0] = static_cast<uint8_t>(v >> 24);
	p[1] = static_cast<uint8_t>(v >> 16);
	p[2] = static_cast<uint8_t>(v >> 8);
	p[3] = static_cast<uint8_t>(v);
}

static inline void write_be64(uint8_t *p, uint64_t v) {
	write_be32(p, static_cast<uint32_t>(v >> 32));
	write_be32(p + 4, static_cast<uint32_t>(v));
}

static bool ct_equal(const uint8_t *a, const uint8_t *b, size_t n) {
	uint8_t diff = 0u;
	for (size_t i = 0u; i < n; i++) {
		diff |= static_cast<uint8_t>(a[i] ^ b[i]);
	}
	return diff == 0u;
}

static bool fill_random_bytes(uint8_t *dst, size_t len) {
#ifdef __APPLE__
	arc4random_buf(dst, len);
	return true;
#else
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0) return false;
	size_t off = 0u;
	while (off < len) {
		ssize_t r = read(fd, dst + off, len - off);
		if (r <= 0) {
			close(fd);
			return false;
		}
		off += static_cast<size_t>(r);
	}
	close(fd);
	return true;
#endif
}

static bool random_nonzero(uint8_t *dst, size_t len) {
	if (!fill_random_bytes(dst, len)) return false;
	for (size_t i = 0u; i < len; i++) {
		while (dst[i] == 0u) {
			if (!fill_random_bytes(&dst[i], 1u)) return false;
		}
	}
	return true;
}

// --- MbedTLS thin wrappers ---

static bool aes128_ecb_encrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
	mbedtls_aes_context ctx;
	mbedtls_aes_init(&ctx);
	bool ok = (mbedtls_aes_setkey_enc(&ctx, key, 128u) == 0 &&
	           mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_ENCRYPT, in, out) == 0);
	mbedtls_aes_free(&ctx);
	return ok;
}

static bool aes128_ecb_decrypt(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
	mbedtls_aes_context ctx;
	mbedtls_aes_init(&ctx);
	bool ok = (mbedtls_aes_setkey_dec(&ctx, key, 128u) == 0 &&
	           mbedtls_aes_crypt_ecb(&ctx, MBEDTLS_AES_DECRYPT, in, out) == 0);
	mbedtls_aes_free(&ctx);
	return ok;
}

static bool aes128_cbc_crypt(const uint8_t key[16],
                             const uint8_t iv_in[16],
                             bool encrypt,
                             const uint8_t *in,
                             uint8_t *out,
                             size_t len) {
	if (len == 0u || (len % 16u) != 0u) return false;
	uint8_t iv[16];
	memcpy(iv, iv_in, 16u);
	mbedtls_aes_context ctx;
	mbedtls_aes_init(&ctx);
	int rc = encrypt ? mbedtls_aes_setkey_enc(&ctx, key, 128u)
	                 : mbedtls_aes_setkey_dec(&ctx, key, 128u);
	if (rc == 0) {
		rc = mbedtls_aes_crypt_cbc(&ctx,
		                           encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
		                           len, iv, in, out);
	}
	mbedtls_aes_free(&ctx);
	secure_zero(iv, sizeof(iv));
	return rc == 0;
}

static bool md5_sum(const uint8_t *data, size_t len, uint8_t out[16]) {
	return mbedtls_md5(data, len, out) == 0;
}

static bool sha1_sum(const uint8_t *data, size_t len, uint8_t out[20]) {
	return mbedtls_sha1(data, len, out) == 0;
}

static bool hmac_sha1(const uint8_t *key,
                      size_t key_len,
                      const uint8_t *data,
                      size_t data_len,
                      uint8_t out[20]) {
	uint8_t kblock[64] = {};
	if (key_len > sizeof(kblock)) {
		if (!sha1_sum(key, key_len, kblock)) return false;
	} else if (key_len > 0u) {
		memcpy(kblock, key, key_len);
	}
	uint8_t ipad[64], opad[64];
	for (size_t i = 0u; i < 64u; i++) {
		ipad[i] = static_cast<uint8_t>(kblock[i] ^ 0x36u);
		opad[i] = static_cast<uint8_t>(kblock[i] ^ 0x5cu);
	}
	uint8_t inner[20];
	mbedtls_sha1_context ctx;
	mbedtls_sha1_init(&ctx);
	bool ok = (mbedtls_sha1_starts(&ctx) == 0 &&
	           mbedtls_sha1_update(&ctx, ipad, 64u) == 0 &&
	           (data_len == 0u || mbedtls_sha1_update(&ctx, data, data_len) == 0) &&
	           mbedtls_sha1_finish(&ctx, inner) == 0 &&
	           mbedtls_sha1_starts(&ctx) == 0 &&
	           mbedtls_sha1_update(&ctx, opad, 64u) == 0 &&
	           mbedtls_sha1_update(&ctx, inner, 20u) == 0 &&
	           mbedtls_sha1_finish(&ctx, out) == 0);
	mbedtls_sha1_free(&ctx);
	secure_zero(kblock, sizeof(kblock));
	secure_zero(ipad, sizeof(ipad));
	secure_zero(opad, sizeof(opad));
	secure_zero(inner, sizeof(inner));
	return ok;
}

// --- cryptoutil helpers ---

static void repeat_bytes(uint8_t *dst, size_t dst_len, const uint8_t *pat, size_t pat_len) {
	if (dst_len == 0u || pat_len == 0u) return;
	size_t filled = std::min(dst_len, pat_len);
	memcpy(dst, pat, filled);
	while (filled < dst_len) {
		size_t chunk = std::min(filled, dst_len - filled);
		memcpy(dst + filled, dst, chunk);
		filled += chunk;
	}
}

static void mix_state(uint8_t *state, size_t len) {
	uint32_t size = static_cast<uint32_t>(len);
	for (uint32_t pass = 0u; pass < 4u; pass++) {
		for (uint32_t i = 0u; i < size; i++) {
			uint32_t step = pass * size + i;
			uint8_t a = rotl8(state[(step - 13u) % size], 3);
			uint8_t b = rotl8(state[(step - 57u) % size], 5);
			uint8_t c = rotl8(state[(step - 155u) % size], 7);
			state[i] = u8(static_cast<uint32_t>(state[i] ^ a) + static_cast<uint32_t>(b) -
			              static_cast<uint32_t>(c));
		}
	}
}

static void mix_output(uint8_t *state, size_t len, uint32_t start) {
	uint32_t size = static_cast<uint32_t>(len);
	for (uint32_t i = start; i < start + 256u; i++) {
		auto at = [&](uint32_t lag) -> uint8_t { return state[(i - lag) % size]; };
		state[i % size] ^= rotl8(at(7u), 1) ^ rotl8(at(37u), 6) ^ rotl8(at(177u), 5);
	}
}

static void xor_fold(uint8_t *dst, size_t dst_len, const uint8_t *src, size_t src_len) {
	size_t off = 0u;
	while (off < src_len) {
		size_t n = std::min(dst_len, src_len - off);
		for (size_t i = 0u; i < n; i++) {
			dst[i] ^= src[off + i];
		}
		off += n;
	}
}

// ============================================================================
// PART 1: kbsync (Store transaction type-2 packet + 52-byte session payload)
// ============================================================================

static void substitute_body_state(uint8_t state[319], uint8_t out[16]) {
	constexpr uint8_t kMixerFirstBias = 161u;
	constexpr uint8_t kMixerSecondBias = 59u;
	constexpr uint8_t kMixerHeadBias = 217u;
	constexpr uint8_t kMixerTailBias = 104u;

	uint8_t left[64];
	uint8_t right[64];
	const uint8_t *table = kKbSyncMixer + 64;
	memcpy(left, kKbSyncMixer, 64u);
	memcpy(right, kKbSyncMixer + 128, 64u);

	auto l = [&](int i) -> uint8_t { return left[state[i] & 63u]; };
	auto r = [&](int i) -> uint8_t { return right[state[i] & 63u]; };
	auto t = [&](int i) -> uint8_t { return table[state[i] & 63u]; };
	auto rot_r = [&](uint8_t value, uint8_t count) -> uint8_t {
		return zero_rotl8(value, u8(0u - count));
	};

	uint8_t selected = r(18);
	left[7] = u8(((state[25] / 2u) & 67u) | 60u);
	uint8_t lookup = u8(u8(u8(selected * selected) - 52u) ^ 60u);
	left[55] = u8((lookup & (state[138] | 185u)) | (state[138] & 176u));
	uint8_t selector = u8(u8(2u * state[150] * state[150]) ^ 24u);
	right[15] = u8(right[15] - select8(selector, l(179), state[237]));
	uint8_t square = r(195);
	square = u8(square * square);
	right[47] = u8(right[47] + u8(square * square));
	uint8_t index_seed = kKbSyncMixer[lookup & 63u];
	index_seed = u8(3u * index_seed * index_seed + 54u);
	right[0] = 17u;
	right[23] = u8(right[23] + state[174]);
	left[61] = 236u;
	left[12] = u8(left[12] + u8(table[43] | (maj8(state[20], state[234], left[52]) & (l(167) | table[24]))));
	right[43] = u8(right[43] + u8(((r(201) / 3u) & 63u) | (l(171) & 64u)));
	uint8_t selected_right = r(196);
	right[32] = u8(right[32] + state[89]);
	uint8_t selection = u8(maj8(maj8(state[200], state[202], right[8]), left[39], u8(state[112] + t(33))) ^ 67u);
	state[70] = u8(state[70] + maj8(u8(24u * state[174]), u8(right[selection & 63u] + left[24]), table[28]));
	state[58] = u8(u8(state[154] + 24u) | 24u);
	state[230] = u8(state[230] - 42u);
	left[19] = l(38);
	left[25] = u8(left[25] - state[156]);
	right[26] = u8(right[26] - u8(u8(t(173) | 24u) + u8(t(153) & 214u)));
	left[41] = u8(state[240] * 182u);
	state[192] = u8((right[lookup & 63u] & 144u) | 3u);
	left[32] = 71u;
	right[34] = 34u;
	left[33] = 204u;
	state[104] = u8(state[104] + u8((rot_r(u8(state[249] ^ selector), t(217)) & 240u) | (l(253) & 10u)));
	right[48] = 242u;
	state[222] = u8(state[222] - u8(maj8(state[80], r(3), 136u) * select8(24u, r(163), left[u8(24u - state[128]) & 63u])));
	left[51] = 135u;
	left[7] = 226u;
	right[8] = u8(204u + (state[232] & 165u));
	uint8_t choice = u8((select8(left[58], selected_right, t(117)) ^ 24u) | 68u);
	right[26] ^= u8(maj8(l(8), state[23], 163u) + u8(state[67] & choice));
	state[189] = u8(state[189] + u8(((t(98) & 120u) | 129u) ^ (l(25) & r(61))));
	uint8_t x = u8(l(55) ^ 1u);
	right[62] = u8(right[62] + u8(x * x));
	uint8_t address_mask = u8(125u & (state[218] / 3u));
	left[48] = u8(left[48] - select8(left[44], u8(l(202) | 24u), table[u8(57u - address_mask) & 63u]));
	state[22] = u8(state[22] - state[87]);
	state[76] ^= maj8(u8(l(200) / 2u), right[62], 20u);
	right[37] = u8(right[37] - left[index_seed & 63u]);
	state[253] = u8(state[253] + u8(102u ^ (state[75] & 190u)));
	right[23] = state[148];
	right[50] ^= u8(maj8(t(168), state[161], left[12]) - select8(left[18], t(252), table[3]));
	right[57] = u8(right[57] - t(236));
	left[18] = u8(236u ^ (u8(state[41] * state[235]) & 133u));
	left[10] = u8(left[10] - state[30]);
	right[18] = u8(right[18] - l(116));
	state[78] = u8(state[78] + u8((right[u8(24u - state[128]) & 63u] & 122u) | 1u));
	state[160] ^= table[(state[36] & 30u) | 32u];
	state[103] = u8(state[103] + 81u);
	left[23] ^= u8((right[57] / 3u) | t(211));
	right[28] = 248u;

	for (int i = 0; i < 8; i++) {
		out[i] = kMixerFirstBias;
		out[i + 8] = kMixerSecondBias;
	}
	out[0] = u8(u8(state[249] ^ selector) + kMixerHeadBias);
	out[1] = u8(selection + 94u);
	out[3] = u8(kMixerFirstBias - state[128] - u8(t(29) / 15u));
	out[5] = u8(choice + 157u);
	out[9] = 246u;
	out[10] = u8(kMixerSecondBias - rot_r(189u, u8((t(185) & 5u) | (l(120) & 2u))));
	out[11] = u8(kMixerSecondBias - address_mask);
	out[13] = u8(state[130] + kMixerSecondBias);
	out[15] = u8(index_seed + lookup + kMixerTailBias);

	xor_fold(out, 16u, left, 64u);
	xor_fold(out, 16u, right, 64u);
	xor_fold(out, 16u, state, 319u);

	secure_zero(left, sizeof(left));
	secure_zero(right, sizeof(right));
}

static void kbsync_body_mixer(const uint8_t input[26], uint8_t out[16]) {
	uint8_t state[319];
	repeat_bytes(state, sizeof(state), input, 26u);
	mix_state(state, sizeof(state));
	substitute_body_state(state, out);
	mix_output(out, 16u, 0u);
	secure_zero(state, sizeof(state));
}

static uint32_t encode_scalar(uint32_t value, uint32_t noise) {
	constexpr uint32_t kScalarPayloadBits = 27u;
	constexpr uint32_t kScalarPayloadMask = 0x07ffffffu;
	uint32_t width = value == 0u ? 1u : static_cast<uint32_t>(std::bit_width(value));
	uint32_t value_mask = (1u << width) - 1u;
	return (width << kScalarPayloadBits) | (noise & kScalarPayloadMask & ~value_mask) | value;
}

static bool append_scalar(std::vector<uint8_t> &dst, uint32_t value) {
	uint8_t nb[4];
	if (!fill_random_bytes(nb, sizeof(nb))) return false;
	uint32_t encoded = encode_scalar(value, read_le32(nb));
	uint8_t be[4];
	write_be32(be, encoded);
	dst.insert(dst.end(), be, be + 4);
	return true;
}

// ============================================================================
// PART 2: keybag KDF & unwrap (Apple commerce/machine/authorize -> SC Info.sidb)
// ============================================================================

static void derive_hardware_block(const uint8_t buf14[14],
                                  const uint8_t head_in[64],
                                  const uint8_t mid_in[64],
                                  const uint8_t tail_in[64],
                                  uint8_t out[16]) {
	uint8_t head[64], mid[64], tail[64];
	memcpy(head, head_in, 64u);
	memcpy(mid, mid_in, 64u);
	memcpy(tail, tail_in, 64u);

	uint8_t buf[319];
	for (size_t i = 0u; i < 319u; i++) {
		buf[i] = buf14[i % 14u];
	}
	for (uint32_t k = 0u; k < 1276u; k++) {
		uint32_t i = k % 319u;
		uint8_t a = rotl8(buf[(k - 13u) % 319u], -5);
		uint8_t b = rotl8(buf[(k - 57u) % 319u], -3);
		uint8_t d = rotl8(buf[(k - 155u) % 319u], -1);
		buf[i] = u8(u8(u8((a ^ buf[i]) ^ 0x52u) + u8(b ^ 0x75u) - u8(d ^ 0x57u)) ^ 0x2fu);
	}
	for (size_t i = 0u; i < 319u; i++) {
		buf[i] ^= 0x2fu;
	}

	auto hd = [&](uint8_t i) -> uint8_t { return head[i & 0x3fu]; };
	auto md = [&](uint8_t i) -> uint8_t { return mid[i & 0x3fu]; };
	auto tl = [&](uint8_t i) -> uint8_t { return tail[i & 0x3fu]; };

	tail[0x34] = u8(u8(u8(rotl8(buf[0xa3], 7) ^ 0xc0u) + 0xc6u) ^ 0x67u);
	mid[0x24] = u8(md(buf[0x5c]) + 0x45u);
	buf[0x40] = 0xefu;

	uint8_t v0 = u8(maj8(tl(buf[0x5d]), head[0x0c], head[0x0b]) ^ 0xabu);
	uint8_t v1 = u8(u8(tl(buf[0x34]) & 0xf2u) * head[0x2f]);
	uint8_t v2 = u8(maj8(u8(u8(md(buf[0xcf]) + 0x47u) ^ 0xffu), maj8(md(buf[0xbd]), head[0x21], 0x2du), head[0x18]) + 0x8cu);
	uint8_t v3 = maj8(md(buf[0xaa]), head[0x09], 0x73u);
	buf[0x2e] = u8(buf[0x2e] - hd(u8(~md(buf[0x5b]))));

	uint8_t v4 = u8(maj8(xor_rot8(0x04u, buf[0xc7]), tl(buf[0xe1]), 0xbdu) + 0x8cu);
	mid[0x0a] = u8(0x17u + u8(head[0x21] / 5u) + u8((md(buf[0xc3]) | 0x20u) & 0x30u));
	uint8_t v5 = u8(rotl8(buf[0x09], 1) ^ 1u);
	uint8_t v6 = u8(0x8cu - hd(u8(u8(tl(buf[0x54]) ^ 0x40u) * u8(hd(buf[0xcc]) ^ 0x40u))));
	tail[0x2d] = u8(0xb3u - head[0x21]);

	buf[0x8c] ^= u8(u8(u8(buf[0xd4] ^ 0x80u) / 3u) * hd(u8(hd(buf[0xbb]) ^ 0x40u)));
	buf[0xe8] = u8(u8((tl(v4) | (mid[0x24] & 0x7eu)) & u8(~(mid[0x24] & 0x81u))) + 0x73u);

	uint8_t v7 = u8(((tl(buf[0xaf]) >> 1) & 0x62u) | (tl(buf[0xee]) & 0x90u) | 0x09u);
	uint8_t v8 = u8((u8(~head[0x3a]) & 0x41u) | (head[0x3a] & v4 & 0x47u) | (u8(0x73u - hd(u8(v3 + 0x21u))) & 0xb8u));
	buf[0xa4] = u8(buf[0xa4] + u8(u8(0x91u - hd(buf[0x79])) & u8(~tl(buf[0x59]))) + 1u);
	buf[0xaf] = u8(u8(buf[0x99] * buf[0x99]) + buf[0x59]);
	buf[0xb2] ^= u8((head[0x3d] & u8(buf[0x65] ^ 0xa0u)) | (buf[0x65] & 0x20u));

	uint8_t v9 = u8(
	    u8(u8(md(buf[0x58]) + 0x6fu) & 0xebu) +
	    u8(u8(0x1eu - u8((buf[0x5b] ^ 0x2fu) & 0x1fu) - u8((tl(buf[0x1d]) ^ 0xafu) & 0x1fu)) & 0x14u) +
	    u8(0xd9u ^ u8(u8(hd(u8(v0 ^ 0x02u)) ^ 0x4cu) >> 1)) - 0x73u);
	uint8_t sq = maj8(md(buf[0xd4]), u8(buf[0x14] ^ 0x80u), head[0x0b]);
	tail[0x1a] = u8(sq * sq);
	uint8_t v10 = u8(u8(head[0x33] / 5u) * 0x5fu);
	buf[0x59] = u8(buf[0x59] + u8(maj8(hd(v8), v2, head[0x02]) * 3u));

	uint8_t m = u8((md(v4) & 0x8cu) | (md(buf[0x3c]) & 0x73u));
	buf[0x42] = u8(u8(((m & 0xfdu) | v0) & u8(~(m & 0x02u))) ^ 0x82u);
	mid[0x21] = u8((tl(buf[0x85]) & 0xd9u) ^ 0x79u);
	mid[0x27] = 0xcbu;
	buf[0x26] ^= 0xfbu;
	buf[0xea] = u8(buf[0xea] - u8(u8(u8(tl(buf[0x71]) ^ 0x24u) * 0x64u) & 0xa4u));

	mid[0x1a] = u8(~v5);
	uint8_t v11 = u8(xor_rot8(tl(buf[0xcf]), md(buf[0xf0])) + v2);
	buf[0x5f] = u8(u8(((u8(tl(mid[0x1a]) ^ 0xafu) >> 1) & 0x66u) ^ 0xc7u) ^ (md(buf[0x29]) & 0x08u));
	tail[0x18] = 0xf0u;

	mid[0x2d] = u8(maj8(tl(u8(v0 ^ 0x02u)), v8, head[0x2b]) / 5u);
	uint8_t h1 = hd(buf[0x6e]);
	uint8_t h2 = hd(md(u8(v0 ^ 0x02u)));
	mid[0x3e] = u8((u8((h1 | h2 | u8(buf[0xdd] ^ 0x80u)) ^ 0x1eu) & 0xdfu) | ((h2 & (h1 | buf[0xdd])) & 0x20u));

	buf[0x7f] ^= maj8(0x5cu, u8(tl(buf[0xa9]) & md(u8(v7 + 0x33u))), head[0x00]);
	tail[0x2a] = u8(u8(v7 * 0x7cu) + 0xe4u);
	mid[0x26] = u8(u8(((buf[0x4f] & 0x11u) ^ 0x80u) | ((md(buf[0xe3]) >> 1) & 0x66u)) + 0x23u);
	mid[0x2c] = u8(0x74u - xor_rot8(u8(md(buf[0xce]) / 5u), u8(0u - head[0x33])));
	buf[0xe3] = u8(buf[0xe3] + tl(buf[0x49]));

	uint8_t v12 = u8(cube8(maj8(u8(buf[0x73] ^ 0x80u), hd(buf[0xf8]), 0x33u)) ^ u8(0x1cu - v5));
	uint8_t v13 = u8(hd(buf[0xec]) - 0x4cu);
	tail[0x14] = u8(buf[0x39] ^ 0x80u);
	tail[0x06] = u8(3u * u8(md(buf[0x5d]) / 3u));

	uint8_t v14 = cube8(u8(hd(v1) ^ buf[0x01] ^ 0x80u));
	tail[0x11] = u8(xor_rot8(u8(u8(3u * buf[0xd1]) ^ 0x80u), u8(0u - hd(buf[0xf5]))) ^ 0xe8u);
	buf[0x6a] = u8(buf[0x6a] - u8(u8((u8(hd(v6) ^ 0x4cu) & 0xe1u) ^ 0x20u) + 0x80u));

	uint8_t s = u8((md(v10) & 0xf1u) | (u8(v13 ^ 0x08u) & 0x0eu));
	tail[0x0c] = u8(u8((maj8(tl(v14), v9, mid[0x2c]) & u8(~head[0x23])) | (s & head[0x23])) + 0x9fu);

	uint8_t old3a = buf[0x3a];
	buf[0x3a] = u8(xor_rot8(maj8(tl(buf[0x5e]), u8(buf[0x85] ^ 0x80u), head[0x18]),
	                        u8(0u - u8(u8(2u * v11) & 6u))) ^ 0x80u);
	tail[0x23] = 0x43u;

	out[0] = u8(v13 + u8(buf[0xbd] << 1) - 0x10u);
	out[1] = u8(v4 + 0x18u);
	out[2] = u8(u8(head[0x00] ^ 0x2bu) + 0x35u);
	out[3] = u8(v3 - 0x07u);
	out[4] = u8(old3a - 0x4bu);
	out[5] = u8(u8(v6 ^ 0x42u) + 0x18u);
	out[6] = u8(v11 + 0x35u);
	out[7] = u8(v9 + 0x18u);
	out[8] = u8(u8(hd(buf[0x41]) * 0x48u) + v14 + 0x8au);
	out[9] = u8(v8 + 0x6bu);
	out[10] = 0xfdu;
	out[11] = u8(0xfdu - u8(cube8(buf[0xdd]) << 6));
	out[12] = u8(v12 + 0x1cu);
	out[13] = u8(v10 + u8(v0 ^ 0x02u) + 0xa9u);
	out[14] = 0xfdu;
	out[15] = u8(v1 + v7 + 0x9cu);

	for (int i = 0; i < 16; i++) out[i] ^= 0x2fu;
	for (int i = 0; i < 64; i++) out[i % 16] ^= mid[i] ^ tail[i];
	for (int i = 0; i < 319; i++) out[i % 16] ^= buf[i];
	for (int i = 0; i < 256; i++) {
		uint8_t b0 = out[i & 15];
		uint8_t b1 = rotl8(out[(i + 9) & 15], 1);
		uint8_t b2 = rotl8(out[(i + 11) & 15], 6);
		uint8_t b3 = rotl8(out[(i + 15) & 15], 5);
		out[i & 15] = static_cast<uint8_t>(b0 ^ b1 ^ b2 ^ b3 ^ 0x41u);
	}

	secure_zero(buf, sizeof(buf));
	secure_zero(head, sizeof(head));
	secure_zero(mid, sizeof(mid));
	secure_zero(tail, sizeof(tail));
}

// ============================================================================
// PART 3: SC Info.sidb outer verification, container decryption & tree parsing
// ============================================================================

static constexpr uint32_t kSidbContainerVersion = 0x0007000bu;
static constexpr size_t kSidbSourcePrefixBytes = 32u;
static constexpr uint32_t kSidbMaxSelectionModulus = 18u;
static constexpr size_t kSidbTrailerBytes = 16u;
static constexpr size_t kSidbMaxPayloadBytes = 1048576u;
static constexpr int kSidbMaxOuterIterations = 4096;
static constexpr int kSidbMaxCodecBytes = (kSidbMaxOuterIterations + 2) / 11;
static constexpr uint32_t kSidbTableWords = 167u;
static constexpr uint32_t kSidbTableInitialBase = 5u;
static constexpr uint32_t kSidbWriterSeedBase = 0x0a782f77u;
static constexpr uint32_t kSidbPreRoundTapMask = 0x224ea33bu;

static constexpr uint32_t kSidbWordScale = 0xa46fd0ffu;
static constexpr uint32_t kSidbWordBias = 0xfe063531u;

struct Cube4Spec {
	uint32_t inv[4];
	uint32_t mask[4];
	uint32_t out;
	uint32_t eval(uint32_t x0, uint32_t x1, uint32_t x2, uint32_t x3) const {
		return ((((x0 ^ inv[0]) | mask[0]) &
		         ((x1 ^ inv[1]) | mask[1]) &
		         ((x2 ^ inv[2]) | mask[2]) &
		         ((x3 ^ inv[3]) | mask[3])) ^ out);
	}
};

enum CircuitIdx : size_t {
	CIR_FrontWord0A = 0,
	CIR_FrontWord0B,
	CIR_FrontWord1A,
	CIR_FrontWord1B,
	CIR_FrontWord1C,
	CIR_FrontWord2Core,
	CIR_FrontWord2Extra,
	CIR_FrontWord3A,
	CIR_FrontWord3B,
	CIR_FrontWord3C,
	CIR_FrontWord4,
	CIR_HookOdd,
	CIR_PreStep1A,
	CIR_PreStep1B,
	CIR_PreStep3,
	CIR_PreStep5,
	CIR_PreStep16,
	CIR_PreStep18,
	CIR_PreStep21,
	CIR_PreStep22,
	CIR_PreStep32,
	CIR_PreStep35,
	CIR_PreStep36,
	CIR_PreStep38,
	CIR_Lane0,
	CIR_Lane1,
	CIR_Lane5,
	CIR_Lane6,
	CIR_Lane11,
	CIR_Lane12,
	CIR_Lane13,
	CIR_Lane14,
	CIR_PostTapMix,
	CIR_COUNT
};
static_assert(CIR_COUNT == 33u, "expected 33 cube4 specs");

static Cube4Spec load_circuit(CircuitIdx idx) {
	const uint8_t *p = kSidbOuterCircuits + static_cast<size_t>(idx) * 36u;
	Cube4Spec c{};
	for (int i = 0; i < 4; i++) c.inv[i] = read_le32(p + i * 4);
	for (int i = 0; i < 4; i++) c.mask[i] = read_le32(p + 16 + i * 4);
	c.out = read_le32(p + 32);
	return c;
}

struct OuterStateParams {
	uint32_t table[kSidbTableWords];
	uint32_t words[5];
	uint32_t optional_word;
	uint32_t x1;
	uint32_t counter_seed;
};

static OuterStateParams load_outer_state() {
	OuterStateParams s{};
	for (uint32_t i = 0u; i < kSidbTableWords; i++) {
		s.table[i] = read_le32(kSidbOuterState + i * 4u);
	}
	for (uint32_t i = 0u; i < 5u; i++) {
		s.words[i] = read_le32(kSidbOuterState + 668u + i * 4u);
	}
	s.optional_word = read_le32(kSidbOuterState + 688u);
	s.x1 = read_le32(kSidbOuterState + 692u);
	s.counter_seed = read_le32(kSidbOuterState + 696u);
	return s;
}

struct RoundState {
	uint32_t words[5] = {};
	uint8_t hardware[6] = {};
	uint8_t hardware_index = 0u;
	uint8_t codec[13] = {};
	uint8_t source[kSidbSourcePrefixBytes + 16u * kSidbMaxSelectionModulus] = {};
	uint32_t modulus = 0u;
};

struct IterationControl {
	uint32_t seed_phase = 0u;
	bool after_cycle = false;
};

struct HookSeeds {
	uint32_t even = 0u;
	uint32_t odd = 0u;
	uint32_t tail = 0u;
};

struct DigestState {
	uint32_t x0, x4, x10, x27, x28;
};

static constexpr uint32_t kFrontSourceExtras[12][3] = {
	{103, 60, 143}, {58, 15, 98}, {13, 137, 53}, {135, 92, 8},
	{90, 47, 130}, {45, 2, 85}, {0, 124, 40}, {122, 79, 162},
	{77, 34, 117}, {32, 156, 72}, {154, 111, 27}, {109, 66, 149},
};

static constexpr uint32_t kTableLaneOffsets[21] = {
	68, 25, 149, 106, 63, 20, 144,
	101, 58, 15, 139, 96, 53, 10,
	134, 91, 48, 5, 129, 43, 0,
};

static uint32_t selector_modulus(uint32_t word) {
	int64_t rem = (-static_cast<int64_t>(word & 0xddb15cc4u) +
	               static_cast<int64_t>(word & ~0xddb15cc4u)) % 300;
	if (rem < 0) rem += 300;
	if (rem < 11) return 8u;
	if (rem < 140) return static_cast<uint32_t>(16 - (rem + 2) / 16);
	return static_cast<uint32_t>(18 - (rem - 136) / 16);
}

static bool apply_digest(DigestState &st,
                         const uint8_t hardware[6],
                         const uint8_t codec[13],
                         uint32_t hardware_base,
                         uint32_t seed_phase,
                         bool after_cycle) {
	if (hardware_base >= 6u) return false;
	uint32_t h[6];
	for (uint32_t i = 0u; i < 6u; i++) {
		h[i] = static_cast<uint32_t>(hardware[(hardware_base + i) % 6u]);
	}
	uint32_t hw_x4 = (h[2] << 7) ^ (h[3] << 9) ^ rotl32(h[4], 25);
	uint32_t hw_x10 = rotl32(h[0], 28) ^ (h[4] << 6) ^ (h[5] << 8);
	uint32_t hw_x28 = (h[0] << 11) ^ (h[1] << 1) ^ (h[1] << 16) ^ (h[2] << 14) ^
	                  rotl32(h[3], 30) ^ (h[5] << 2);
	uint32_t hw_x27 = (h[0] << 18) ^ (h[1] << 18) ^ rotl32(h[2], 27) ^ rotl32(h[2], 31) ^
	                  (h[3] << 2) ^ (h[3] << 15) ^ rotl32(h[3], 29) ^ rotl32(h[4], 28) ^
	                  (h[5] << 19) ^ rotl32(h[5], 30);
	uint32_t hw_x0 = (h[0] << 3) ^ (h[1] << 12) ^ rotl32(h[2], 30);

	int rounds = 9 + static_cast<int>(seed_phase % 7u);
	if (after_cycle) rounds += 4;

	uint32_t x0 = st.x0, x4 = st.x4, x10 = st.x10, x27 = st.x27, x28 = st.x28;
	int codec_phase = 1;
	for (int r = 0; r < rounds; r++) {
		auto c = [&](int off) -> uint32_t {
			return static_cast<uint32_t>(codec[(codec_phase + off) % 13]);
		};
		uint32_t next_x4 = x4 ^ hw_x4 ^ (c(6) << 21) ^ (c(8) << 14) ^ (c(10) << 8);
		uint32_t next_x10 = x10 ^ hw_x10 ^ rotl32(c(3), 26) ^ (c(5) << 14) ^ (c(7) << 9);
		uint32_t next_x28 = x28 ^ hw_x28 ^ (c(1) << 24) ^ (c(3) << 19) ^ (c(5) << 6);
		uint32_t next_x27 = x0 ^ rotl32(x4, 20) ^ rotl32(x10, 22) ^ rotl32(x28, 17) ^
		                    0x4ff57b2bu ^ hw_x27 ^
		                    (c(0) << 21) ^ (c(1) << 9) ^ (c(2) << 11) ^ (c(3) << 4) ^ (c(3) << 16) ^
		                    (c(5) << 4) ^ (c(5) << 23) ^ (c(6) << 9) ^ rotl32(c(7), 31) ^
		                    (c(8) << 2) ^ rotl32(c(10), 28) ^ (c(11) << 23);
		x0 = x27 ^ (next_x27 & 0xc7a9ffefu) ^ (next_x4 & 0xfff7bfffu) ^ (next_x10 & 0xfffffdffu) ^
		     0xe11c7ff6u ^ hw_x0 ^ (c(0) << 10) ^ (c(9) << 23) ^ (c(11) << 18);
		x4 = next_x4;
		x10 = next_x10;
		x27 = next_x27;
		x28 = next_x28;
		codec_phase = (codec_phase == 0) ? 12 : (codec_phase - 1);
	}
	st.x0 = x0;
	st.x4 = x4;
	st.x10 = x10;
	st.x27 = x27;
	st.x28 = x28;
	return true;
}

static inline uint32_t pre_round_pivot_mix(uint32_t a, uint32_t b, uint32_t pivot, uint32_t mask) {
	return (a & ~kSidbPreRoundTapMask) ^ (b & kSidbPreRoundTapMask) ^ (pivot & (a ^ b ^ mask));
}

static inline uint32_t pre_round_pair_mix(uint32_t a, uint32_t b, uint32_t third, uint32_t mask) {
	return ((a ^ kSidbPreRoundTapMask) & ~(b ^ kSidbPreRoundTapMask)) ^ (third & mask);
}

static bool apply_front(const uint32_t table[kSidbTableWords],
                        uint32_t base,
                        RoundState &state,
                        uint32_t seed_phase,
                        bool after_cycle,
                        HookSeeds &hooks,
                        const Cube4Spec cir[CIR_COUNT]) {
	if (base >= kSidbTableWords || state.hardware_index >= 6u) return false;
	DigestState digest{state.words[0], state.words[3], state.words[2], state.words[1], state.words[4]};
	uint32_t hw_base = (static_cast<uint32_t>(state.hardware_index) + 2u) % 6u;
	if (!apply_digest(digest, state.hardware, state.codec, hw_base, seed_phase, after_cycle)) {
		return false;
	}
	uint32_t old_w1 = state.words[1];
	uint32_t old_w4 = state.words[4];

	auto tap1 = [&](uint32_t off) -> uint32_t { return table[(base + off) % kSidbTableWords]; };
	auto tap14 = [&](uint32_t off) -> uint32_t { return table[(14u * base + off) % kSidbTableWords]; };

	uint32_t t106 = tap1(106), t127 = tap1(127), t148 = tap1(148), t2 = tap1(2), t23 = tap1(23), t44 = tap1(44), t64 = tap1(64);
	uint32_t t126 = tap1(126), t84 = tap1(84), t6 = tap1(6);
	uint32_t t134 = tap14(134), t141 = tap14(141), t51 = tap14(51), t57 = tap14(57), t9 = tap14(9), t93 = tap14(93), t99 = tap14(99);

	uint32_t word0 = cir[CIR_FrontWord0A].eval(t106, t148, t23, t64) ^
	                 cir[CIR_FrontWord0B].eval(t134, t51, t9, t93) ^
	                 (t127 & kSidbPreRoundTapMask) ^ (t44 & ~kSidbPreRoundTapMask) ^
	                 (t2 & (t127 ^ t44 ^ 0x7187de73u)) ^
	                 t141 ^ t57 ^ t99 ^ digest.x0;

	uint32_t x1[34] = {
		tap1(104), tap1(125), tap1(131), tap1(132), tap1(20), tap1(41),
		tap1(49), t6, tap1(62), tap1(7), tap1(83), tap1(89),
		tap1(90), tap14(10), tap14(13), tap14(136), tap14(138), tap14(14),
		tap14(52), tap14(55), tap14(56), tap14(94), tap14(98), t134,
		t141, t51, t57, t9, t93, t99,
		digest.x10, digest.x27, digest.x4, digest.x0,
	};
	uint32_t word1 = cir[CIR_FrontWord1A].eval(x1[3], x1[6], x1[9], x1[12]) ^
	                 cir[CIR_FrontWord1B].eval(x1[13], x1[15], x1[18], x1[21]) ^
	                 cir[CIR_FrontWord1C].eval(x1[23], x1[25], x1[27], x1[28]) ^
	                 pre_round_pivot_mix(x1[0], x1[4], x1[8], 0x667f336bu) ^
	                 (x1[17] & 0x2246a33bu) ^ (x1[22] & 0xddb15c44u) ^
	                 (x1[20] & (((x1[17] ^ x1[22]) & 0xfff7ff7fu) ^ 0x15852c0fu)) ^
	                 ((x1[1] ^ ~kSidbPreRoundTapMask) & (x1[10] ^ kSidbPreRoundTapMask)) ^
	                 x1[2] ^ (x1[5] & 0xb1e73fd9u) ^ x1[7] ^ x1[11] ^ x1[14] ^ x1[16] ^ x1[19] ^
	                 ((x1[24] ^ x1[26] ^ x1[29] ^ x1[33]) & 0xffff3f7fu) ^
	                 (x1[30] & 0xfff7ff7fu) ^ x1[31] ^ (x1[32] & 0xbfffffffu);

	uint32_t t1 = tap1(1), t105 = tap1(105), t147 = tap1(147), t21 = tap1(21), t63 = tap1(63);
	uint32_t word2_core = cir[CIR_FrontWord2Core].eval(x1[3], x1[9], x1[12], x1[6]) ^
	                      pre_round_pivot_mix(x1[22], x1[17], x1[20], 0x158d2c0fu) ^
	                      t1 ^ t126 ^ t84 ^ digest.x10;
	uint32_t word2 = word2_core ^ cir[CIR_FrontWord2Extra].eval(t105, t147, t21, t63);

	uint32_t t107 = tap1(107), t128 = tap1(128), t149 = tap1(149), t24 = tap1(24),
	         t3 = tap1(3), t45 = tap1(45), t66 = tap1(66), t87 = tap1(87);
	uint32_t word3 = cir[CIR_FrontWord3A].eval(t107, t149, t24, t66) ^
	                 cir[CIR_FrontWord3B].eval(t128, t3, t45, t87) ^
	                 cir[CIR_FrontWord3C].eval(x1[13], x1[15], x1[18], x1[21]) ^
	                 digest.x4;

	uint32_t t109 = tap1(109), t130 = tap1(130), t25 = tap1(25), t46 = tap1(46), t67 = tap1(67), t88 = tap1(88);
	uint32_t word4 = cir[CIR_FrontWord4].eval(tap14(12), tap14(137), tap14(53), tap14(95)) ^
	                 ((t109 ^ ~kSidbPreRoundTapMask) & (t67 ^ kSidbPreRoundTapMask)) ^
	                 t130 ^ (t25 & 0xef7becfbu) ^ t46 ^ t88 ^ digest.x28;

	// Hook seeds
	auto tapR = [&](uint32_t off) -> uint32_t {
		return rotl32(table[(14u * base + off) % kSidbTableWords], 27);
	};
	hooks.even = digest.x28 ^ (digest.x0 >> 15);
	hooks.odd = cir[CIR_HookOdd].eval(tapR(134), tapR(9), tapR(93), tapR(51)) ^
	            table[(14u * base + 55u) % kSidbTableWords] ^
	            table[(14u * base + 13u) % kSidbTableWords] ^
	            table[(14u * base + 138u) % kSidbTableWords] ^
	            digest.x27 ^
	            ((tapR(141) ^ tapR(99) ^ tapR(57) ^ rotl32(digest.x0, 27)) & 0x07ffffffu);
	hooks.tail = word2_core ^ (word2_core >> 21) ^ 0xea794ee0u;

	// Source prefix [0..12)
	uint32_t common = word1 ^ (word4 >> 11) ^ 0x3bu;
	for (int i = 0; i < 12; i++) {
		state.source[i] = u8(common ^
		                     table[(base + kFrontSourceExtras[i][0]) % kSidbTableWords] ^
		                     (table[(base + kFrontSourceExtras[i][1]) % kSidbTableWords] >> 9) ^
		                     (table[(base + kFrontSourceExtras[i][2]) % kSidbTableWords] >> 22));
	}
	// Source tail [12..16)
	static constexpr uint32_t kPairs[4][3] = {
		{36, 160, 118}, {159, 116, 74}, {115, 72, 30}, {71, 28, 153},
	};
	for (int i = 0; i < 4; i++) {
		state.source[12 + i] = static_cast<uint8_t>(
		    u8(table[(7u * base + kPairs[i][0]) % kSidbTableWords]) ^
		    u8(old_w1) ^
		    u8(old_w4 >> 13) ^
		    u8(table[(7u * base + kPairs[i][1]) % kSidbTableWords] >> 17) ^
		    u8(table[(7u * base + kPairs[i][2]) % kSidbTableWords] >> 7) ^ 0xd3u);
	}

	state.words[0] = word0;
	state.words[1] = word1;
	state.words[2] = word2;
	state.words[3] = word3;
	state.words[4] = word4;
	return true;
}

static bool pair_transform(const uint32_t table[kSidbTableWords],
                           uint32_t even_seed,
                           uint32_t odd_seed,
                           uint32_t even_idx,
                           uint32_t odd_idx,
                           uint8_t out[100]) {
	if (even_idx >= kSidbTableWords || odd_idx >= kSidbTableWords) return false;
	for (int i = 0; i < 50; i++) {
		uint32_t a = even_idx;
		uint32_t b = (a + 42u) % kSidbTableWords;
		uint32_t c = (a + 41u) % kSidbTableWords;
		out[i * 2] = u8(even_seed ^ (table[a] >> 9) ^ table[b] ^ (table[c] >> 23) ^ 0x6du);
		even_idx = c;

		a = odd_idx;
		b = (a + 42u) % kSidbTableWords;
		c = (a + 82u) % kSidbTableWords;
		out[i * 2 + 1] = u8(odd_seed ^ (table[a] >> 19) ^ table[b] ^ (table[c] >> 13) ^ 0x87u);
		odd_idx = (2u * a + 41u) % kSidbTableWords;
	}
	return true;
}

static bool tail_transform(const uint32_t table[kSidbTableWords],
                           uint32_t seed,
                           uint32_t idx,
                           uint8_t out[140]) {
	if (idx >= kSidbTableWords) return false;
	for (int i = 0; i < 140; i++) {
		uint32_t a = idx;
		uint32_t b = (a + 42u) % kSidbTableWords;
		uint32_t c = (a + 83u) % kSidbTableWords;
		out[i] = u8(seed ^ (table[a] >> 18) ^ table[b] ^ (table[c] >> 2) ^ 0xb8u);
		idx = (idx + kSidbTableWords - 1u) % kSidbTableWords;
	}
	return true;
}

static bool apply_pre_round(const uint32_t table[kSidbTableWords],
                            uint32_t base,
                            RoundState &state,
                            const Cube4Spec cir[CIR_COUNT]) {
	if (base >= kSidbTableWords || state.hardware_index >= 6u) return false;
	auto tap = [&](uint32_t off) -> uint32_t { return table[(base + off) % kSidbTableWords]; };
	auto h = [&](int off) -> uint32_t {
		return static_cast<uint32_t>(state.hardware[(static_cast<int>(state.hardware_index) + off) % 6]);
	};
	auto cv = [&](int off) -> uint32_t { return static_cast<uint32_t>(state.codec[off - 4]); };

	uint32_t w0 = state.words[0], w1 = state.words[1], w2 = state.words[2],
	         w3 = state.words[3], w4 = state.words[4];
	uint32_t c1 = cir[CIR_PreStep1A].eval(tap(20), tap(62), tap(104), tap(146)) ^
	              cir[CIR_PreStep1B].eval(tap(22), tap(63), tap(105), tap(147)) ^
	              (w1 & 0xfdffb7bfu) ^ (w2 & 0xffffdf37u) ^ w3 ^ (w4 & 0xdfd6ffffu);
	uint32_t c2 = 0x16812fc0u ^ w2;
	uint32_t c3 = cir[CIR_PreStep3].eval(tap(19), tap(61), tap(103), tap(144)) ^ w0;
	uint32_t c5 = cir[CIR_PreStep5].eval(tap(22), tap(63), tap(105), tap(147)) ^
	              w4 ^ tap(18) ^ tap(60) ^ tap(143);
	uint32_t c6 = 0x80f13affu ^ w1 ^ tap(17) ^ tap(100) ^ tap(142);
	uint32_t c7 = c2 ^ 0x525c4637u ^ pre_round_pivot_mix(tap(141), tap(57), tap(99), 0x28001aefu);
	uint32_t c8 = 0x7d32827cu ^ c1 ^ tap(14) ^ tap(56) ^ tap(98);

	uint32_t c9 = c3 ^ (h(2) << 7) ^ (cv(14) << 8) ^ (h(3) << 14) ^ (cv(12) << 16) ^
	              rotl32(h(4), -7) ^ (cv(10) << 21);
	uint32_t c10 = c5 ^ (h(3) << 6) ^ (cv(6) << 3) ^ (h(4) << 11) ^ (cv(4) << 17) ^
	               (h(5) << 24) ^ rotl32(cv(15), -2);
	uint32_t c11 = c6 ^ (h(4) << 1) ^ (cv(11) << 9) ^ (h(5) << 9) ^ (cv(9) << 19) ^
	               rotl32(h(0), -3) ^ rotl32(cv(7), -1);
	uint32_t c12 = c7 ^ (h(5) << 4) ^ (cv(16) << 11) ^ (h(0) << 12) ^ (cv(14) << 20) ^
	               (h(1) << 20) ^ rotl32(cv(12), -6);

	uint32_t c13 = ((((rotl32(c10, -2) ^ 0x2c500048u) & (rotl32(c9, 3) ^ 0x8c600008u)) |
	                 ((rotl32(c8, 2) ^ 0xac000008u) & (rotl32(c9, -15) ^ 0x04700080u))) &
	                0xec7000c8u) ^ c8 ^ 0x138fff37u;
	uint32_t c14 = 0x8865aa8fu ^ c10;
	uint32_t c17 = c9 ^ 0xdd3114c4u ^ pre_round_pair_mix(tap(13), tap(55), tap(138), 0xfd7fb7cfu);
	uint32_t c16 = cir[CIR_PreStep16].eval(tap(12), tap(53), tap(95), tap(137)) ^
	               c11 ^ 0xca5d9698u ^ (c10 & 0x9f3df483u) ^ (c12 & 0x54ba980du) ^ (c17 & 0x41010c94u) ^
	               (c10 & c12 & 0x7cfcff77u) ^ (c10 & c17 & 0x236907a1u) ^ (c12 & c17 & 0x4517ecd6u) ^
	               (c10 & c12 & c17 & 0xaf6b07e1u);
	uint32_t c18 = cir[CIR_PreStep18].eval(tap(10), tap(52), tap(94), tap(136)) ^ c14;
	uint32_t c20 = 0x5071deafu ^ c12 ^ (c14 & 0xbfffffffu) ^ (c16 & 0xb1399a06u) ^ (c17 & 0xce64d3f6u) ^
	               (c16 & c17 & 0xf3fbbeefu) ^ ((tap(51) ^ kSidbPreRoundTapMask) & (tap(93) ^ ~kSidbPreRoundTapMask)) ^
	               (tap(9) & 0xfb667fd7u);
	uint32_t c21 = cir[CIR_PreStep21].eval(tap(8), tap(50), tap(91), tap(133)) ^ c13;
	uint32_t c22 = cir[CIR_PreStep22].eval(tap(7), tap(48), tap(90), tap(132)) ^ c17;
	uint32_t c26 = 0xfbd326d7u ^ c21 ^ tap(2) ^ tap(85) ^ tap(127);

	uint32_t t3 = tap(3), t45 = tap(45), t128 = tap(128);
	uint32_t t46 = tap(46), t88 = tap(88);
	uint32_t c28 = 0xcd579428u ^ (c18 & 0xbffdfffeu) ^ (c20 & 0xfffffffdu) ^ (c21 & 0xf3ffffffu) ^ c22 ^
	               (tap(4) & 0x2ff4ffcau) ^ tap(42) ^ tap(84) ^ tap(126) ^
	               (t46 & 0x9db15cc4u) ^ (t88 & 0x224ca33au) ^ (t46 & t88 & 0xbffdfffeu) ^
	               (t128 & 0x224ea339u) ^ (t45 & ~kSidbPreRoundTapMask) ^
	               (t3 & (((t45 ^ t128) & 0xfffffffdu) ^ 0xb4757415u));
	uint32_t c30 = c18 ^ 0xd8010444u ^
	               pre_round_pair_mix(t46, t88, tap(4), 0x2ff6ffcbu) ^
	               pre_round_pair_mix(tap(165), tap(40), tap(123), 0xf7fffb9fu);
	uint32_t c31 = c20 ^ 0xa6499ec5u ^ tap(164) ^ tap(80) ^ tap(122) ^
	               pre_round_pivot_mix(t45, t128, t3, 0xb4757417u);
	uint32_t c32 = cir[CIR_PreStep32].eval(tap(162), tap(37), tap(79), tap(121)) ^ c26;
	uint32_t c33 = c28 ^ 0x51b15c84u ^ pre_round_pair_mix(tap(36), tap(78), tap(161), 0x73b9dfaeu);
	uint32_t c34 = c16 ^ 0x21440c1cu ^
	               pre_round_pivot_mix(tap(131), tap(47), tap(89), 0x20741d9du) ^
	               pre_round_pair_mix(tap(41), tap(83), tap(166), 0xed4af7e9u) ^
	               pre_round_pivot_mix(tap(35), tap(118), tap(160), 0x6c24fc61u);
	uint32_t c35 = cir[CIR_PreStep35].eval(tap(33), tap(75), tap(117), tap(159)) ^ c30;
	uint32_t c36 = cir[CIR_PreStep36].eval(tap(32), tap(74), tap(116), tap(157)) ^ c31;
	uint32_t c37 = c32 ^ 0x7ae11e0bu ^ pre_round_pivot_mix(tap(73), tap(156), tap(31), 0x45ce9fb5u);
	uint32_t c38 = cir[CIR_PreStep38].eval(tap(30), tap(71), tap(113), tap(155)) ^ c33;

	state.words[0] = c38;
	state.words[1] = c35;
	state.words[2] = c34;
	state.words[3] = c37;
	state.words[4] = c36;
	return true;
}

static uint32_t lane2_mask(uint32_t ps1, uint32_t ps2, uint32_t ps3, uint32_t s0, uint32_t s4) {
	uint32_t combined = s0 ^ rotl32(ps2, -1) ^ rotl32(ps1, -9) ^ rotl32(ps3, -18);
	uint32_t parts = ((s4 & 0x0a213609u) ^ 0x0a211601u) |
	                 ((combined & 0x3d838485u) ^ 0x0d830085u) |
	                 ((ps2 & 0x1dc2642cu) ^ 0x09006424u) |
	                 ((s4 & 0x111d4a54u) ^ 0x00000210u);
	return (~parts) & 0x7fffffffu;
}

static uint32_t lane5_next_s2(uint32_t s2,
                              uint32_t src0, uint32_t src1, uint32_t src2,
                              uint32_t c0, uint32_t c1, uint32_t c2) {
	return s2 ^
	       ((c0 >> 3) & 0x1fu) ^
	       ((c0 & 0x07u) << 29) ^
	       ((src0 & 0xffu) << 6) ^
	       ((c2 & 0xffu) << 10) ^
	       ((src1 & 0xffu) << 14) ^
	       ((c1 & 0xffu) << 19) ^
	       ((src2 & 0xffu) << 22);
}

static uint32_t lane8_next_s1(uint32_t mix17, uint32_t s2, uint32_t mix16, uint32_t s4) {
	uint32_t left = ((s2 & 0xfd9fffffu) ^ 0xc404d3f6u) | (mix16 ^ 0x48d4e698u);
	uint32_t right = ((mix16 & 0x7ffc7654u) ^ 0x7b006204u) | (s4 ^ 0x71aae24bu);
	return mix17 ^ (~(left & right));
}

static uint32_t lane15_next_s4(uint32_t s1, uint32_t s4, uint32_t s2, uint32_t s0) {
	constexpr uint32_t kMixMask = 0x9c2cbf46u;
	uint32_t from_s2 = (rotl32(s2, -4) & kMixMask) ^ 0x9008b240u;
	uint32_t from_s0 = (rotl32(s0, 21) & kMixMask) ^ 0x98283706u;
	return s4 ^ rotl32(s1, -17) ^ 0x57417d47u ^ (from_s2 | from_s0);
}

static uint32_t lane19_mask(uint32_t mix, uint32_t s1, uint32_t s4,
                            uint32_t tap2, uint32_t tap44, uint32_t tap86) {
	uint32_t combined = mix ^ tap2 ^ tap44 ^ tap86 ^ 0x0e0ca003u;
	uint32_t parts = ((s1 & 0x0813cd04u) ^ 0x08030900u) |
	                 ((s4 & 0x2b680826u) ^ 0x2b600000u) |
	                 ((combined & 0x486a2a10u) ^ 0x402a2800u) |
	                 ((combined & 0x39628612u) ^ 0x28428610u);
	return ((~parts) & 0x7fffffffu) | ((~s1) & 0x80000000u);
}

static bool apply_table_round(uint32_t table[kSidbTableWords],
                              uint32_t base,
                              RoundState &state,
                              const Cube4Spec cir[CIR_COUNT],
                              uint32_t &next_base) {
	if (base >= kSidbTableWords || state.hardware_index >= 6u) return false;
	uint32_t idx[21];
	for (int lane = 0; lane < 21; lane++) {
		idx[lane] = (base + kTableLaneOffsets[lane]) % kSidbTableWords;
	}
	uint32_t s0 = state.words[0], s1 = state.words[1], s2 = state.words[2],
	         s3 = state.words[3], s4 = state.words[4];
	auto tap = [&](uint32_t off) -> uint32_t { return table[(base + off) % kSidbTableWords]; };

	uint32_t ps2 = s2 ^ (tap(70) & 0x224ea33bu) ^ (tap(112) & 0x0e054c0fu) ^
	               (tap(70) & tap(112)) ^ (tap(154) & 0xddb15cc4u) ^
	               (tap(112) & tap(154)) ^ 0x739060aeu;
	uint32_t t27 = tap(27), t69 = tap(69), t111 = tap(111), t152 = tap(152);
	uint32_t p1_part = 0x569c3294u ^ (ps2 & 0xf7fedfefu) ^ (s0 & 0x50e8c30cu) ^ s1 ^ (s3 & 0xffbffcd7u) ^
	                   (s0 & s3 & 0x51e9e7afu) ^ (t27 & 0x10612130u) ^ (t69 & 0x0a048000u) ^
	                   (t27 & t69 & 0x08402000u) ^ (t111 & 0x20a00002u) ^ (t27 & t111 & 0x00200000u);
	uint32_t ps1 = p1_part ^ (t152 & 0xc0081008u) ^ (t27 & t152 & 0x00001000u) ^
	               (t69 & t152 & ~t27 & ~t111 & 0x00000004u);
	uint32_t ps3 = (ps2 & 0xefffefefu) ^ (s0 & 0xf87ff72bu) ^ s3 ^ (s4 & 0x0e09cd90u) ^
	               (s0 & s4 & 0x1fbdfdf7u) ^ 0x2e6f04e6u;

	table[idx[0]] ^= cir[CIR_Lane0].eval(ps2, p1_part, ps3, s4);
	table[idx[1]] ^= cir[CIR_Lane1].eval(ps1, ps2, ps3, s4);
	s2 = ps2;
	table[idx[2]] ^= lane2_mask(ps1, ps2, ps3, s0, s4);
	s0 = s0 ^ rotl32(ps2, -1) ^ rotl32(ps1, -9) ^ rotl32(ps3, -18) ^ 0x5de927cdu;
	table[idx[3]] ^= s0 ^ ps3 ^ 0x5d0bebe6u;
	s3 = ps3;
	table[idx[4]] ^= ~(table[4] ^ table[101] ^ table[115] ^ table[119]);
	table[idx[5]] ^= cir[CIR_Lane5].eval(ps1, s3, s0, 0u);
	s1 = ps1;

	uint32_t src[3];
	for (int i = 0; i < 3; i++) {
		src[i] = static_cast<uint32_t>(state.hardware[(static_cast<int>(state.hardware_index) + i) % 6]);
	}
	s2 = lane5_next_s2(s2, src[0], src[1], src[2],
	                   static_cast<uint32_t>(state.codec[0]),
	                   static_cast<uint32_t>(state.codec[2]),
	                   static_cast<uint32_t>(state.codec[4]));
	uint32_t ps4 = s4 ^ (s0 & 0x6dedf7ddu) ^ (ps1 & 0xf3ffefffu) ^ (s3 & 0xdfdfeffbu) ^ 0xd6113160u;
	table[idx[6]] ^= cir[CIR_Lane6].eval(s1, ps4, s0, 0u);
	s4 = ps4;
	table[idx[7]] ^= s0 ^ (s1 & 0x00010000u) ^ (s3 & 0x80000c00u) ^ (s4 & 0xffff6f7fu) ^ 0xcac4ea7eu;
	s0 = s0 ^ (s1 & 0xfffeffffu) ^ (s3 & 0x7ffff3ffu) ^ (s4 & 0xffff6f7fu) ^ 0xb9b2aaa4u;
	table[idx[8]] ^= ~(table[28] ^ table[72] ^ table[76] ^ table[123]);
	s1 = lane8_next_s1(s1, s2, s3, s4);
	table[idx[9]] ^= 0x17a2bee8u ^ ((s2 ^ s0) & s4) ^ (s2 & 0x383df723u) ^
	                 (s0 & 0xc7c208dcu) ^ (s4 & 0x30cd3dc4u);
	table[idx[10]] ^= s2 ^ s3 ^ s4 ^ 0x389cbd17u;
	table[idx[11]] ^= cir[CIR_Lane11].eval(s2, s0, s3, s1);
	table[idx[12]] ^= cir[CIR_Lane12].eval(s1, s0, s3, s4);
	table[idx[13]] ^= cir[CIR_Lane13].eval(s3, s2, s4, 0u);
	table[idx[14]] ^= cir[CIR_Lane14].eval(s0, s2, s3, s4);
	table[idx[15]] ^= ~(table[27] ^ table[56] ^ table[88] ^ table[141]);
	s4 = lane15_next_s4(s1, s4, s2, s0);
	table[idx[16]] ^= s1 ^ s2 ^ s3 ^ 0xeb1c4c71u;
	table[idx[17]] ^= s0 ^ s1 ^ s3 ^ 0x5d1651a0u;
	table[idx[18]] ^= s0 ^ (s1 & 0x69fff7ffu) ^ (s3 & 0xee9cbd97u) ^ (s2 & 0xc4ff9cfau) ^
	                  (s3 & s2 & 0x3ffbf77fu) ^ 0x3182dfbfu;
	uint32_t lane19_mix = s0 ^ (s2 & 0xc4ff9cfau) ^ (s1 & 0x69fff7ffu) ^ (s3 & 0x11634268u) ^
	                      (s2 & s3 & 0x3ffbf77fu) ^ 0x3f98f797u;
	table[idx[19]] ^= lane19_mask(lane19_mix, s1, s4, tap(2), tap(44), tap(86));
	uint32_t late_mix = lane19_mix ^ tap(2) ^ tap(44) ^ tap(86) ^ 0xf0820e81u;
	table[idx[20]] ^= 0x59e1dc21u ^ (s1 & (s3 ^ late_mix ^ 0x3c2ce757u)) ^
	                  (s3 & 0xfa8eae82u) ^ (late_mix & 0x0571517du);
	s0 = late_mix ^ 0x71563c28u;

	state.words[0] = s0;
	state.words[1] = s1;
	state.words[2] = s2;
	state.words[3] = s3;
	state.words[4] = s4;
	state.hardware_index = static_cast<uint8_t>((state.hardware_index + 5u) % 6u);
	next_base = (24u * base + 58u) % kSidbTableWords;
	return true;
}

static bool apply_post_round(const uint32_t table[kSidbTableWords],
                             uint32_t base,
                             RoundState &state,
                             uint32_t writer_idx,
                             const Cube4Spec cir[CIR_COUNT]) {
	if (base >= kSidbTableWords || writer_idx >= kSidbTableWords) return false;
	uint32_t x14 = state.words[2];
	uint32_t x16 = state.words[0];
	uint32_t writer_seed = state.words[4];
	uint32_t controls[140];
	uint32_t idxs[4] = {
		(base + 77u) % kSidbTableWords,
		(base + 36u) % kSidbTableWords,
		(base + 119u) % kSidbTableWords,
		(base + 161u) % kSidbTableWords,
	};
	for (int i = 0; i < 140; i++) {
		controls[i] = x16;
		uint32_t next_x16 = x16 ^ cir[CIR_PostTapMix].eval(
		                              table[idxs[0]], table[idxs[1]], table[idxs[2]], table[idxs[3]]);
		x14 = x14 ^ next_x16 ^ 0x0f015c57u;
		x16 = next_x16;
		for (int j = 0; j < 4; j++) {
			idxs[j] = (idxs[j] + 36u) % kSidbTableWords;
		}
	}
	state.words[0] = x16;
	state.words[2] = x14;

	uint32_t ti = writer_idx;
	for (int i = 0; i < 140; i++) {
		state.source[92 + i] = static_cast<uint8_t>(
		    u8(controls[i] >> 11) ^ u8(writer_seed) ^
		    u8(table[ti] >> 19) ^
		    u8(table[(ti + 42u) % kSidbTableWords]) ^
		    u8(table[(ti + 82u) % kSidbTableWords] >> 17) ^ 0xd2u);
		ti = (ti + 36u) % kSidbTableWords;
	}
	return true;
}

static bool apply_full_iteration(uint32_t table[kSidbTableWords],
                                 uint32_t base,
                                 RoundState &state,
                                 IterationControl &ctrl,
                                 const Cube4Spec cir[CIR_COUNT],
                                 uint32_t &next_base) {
	uint32_t initial_phase = ctrl.seed_phase;
	uint32_t encoded_opt = table[(initial_phase + 70u) % kSidbTableWords] ^ kSidbPreRoundTapMask;
	state.modulus = selector_modulus(table[encoded_opt % kSidbTableWords]);

	HookSeeds hooks{};
	if (!apply_front(table, base, state, ctrl.seed_phase, ctrl.after_cycle, hooks, cir)) {
		return false;
	}
	uint32_t even_idx = (initial_phase + 7u * base + 13u) % kSidbTableWords;
	uint32_t odd_idx = (initial_phase + 7u * base + 135u) % kSidbTableWords;
	uint8_t pair[100];
	if (!pair_transform(table, hooks.even, hooks.odd, even_idx, odd_idx, pair)) return false;
	memcpy(state.source + 32, pair, 100u);

	uint32_t tail_idx = (initial_phase + 161u * base) % kSidbTableWords;
	uint8_t tail[140];
	if (!tail_transform(table, hooks.tail, tail_idx, tail)) return false;
	memcpy(state.source + 232, tail + 40, 88u);

	if (!apply_pre_round(table, base, state, cir)) return false;
	if (!apply_table_round(table, base, state, cir, next_base)) return false;

	uint32_t writer_idx = (initial_phase + 161u * base + 42u) % kSidbTableWords;
	if (!apply_post_round(table, base, state, writer_idx, cir)) return false;

	ctrl.seed_phase = (writer_idx + 30u) % kSidbTableWords;
	ctrl.after_cycle = false;
	return true;
}

static bool apply_cycle(RoundState &state, uint8_t current_byte) {
	if (state.hardware_index >= 6u) return false;
	auto hw = [&](int off) -> uint32_t {
		return static_cast<uint32_t>(state.hardware[(static_cast<int>(state.hardware_index) + off) % 6]);
	};
	uint32_t h0 = hw(0), h1 = hw(1), h2 = hw(2), h3 = hw(3), h4 = hw(4), h5 = hw(5);
	uint32_t cur = static_cast<uint32_t>(current_byte);
	uint32_t c0 = state.codec[0], c1 = state.codec[1], c3 = state.codec[3];
	uint32_t c4 = state.codec[4], c5 = state.codec[5], c6 = state.codec[6];
	uint32_t c8 = state.codec[8], c9 = state.codec[9];
	uint32_t c10 = state.codec[10], c11 = state.codec[11], c12 = state.codec[12];

	state.words[0] ^= (h0 << 5) ^ (h1 << 8) ^ rotl32(h2, 30) ^
	                  (cur << 3) ^ (cur << 9) ^ (cur << 20);
	state.words[1] ^= (h3 << 4) ^ (h4 << 14) ^ (h5 << 18) ^ (cur << 3) ^ (cur << 10) ^
	                  rotl32(cur, 30) ^ rotl32(c4, 26) ^ (c6 << 14) ^ (c8 << 10);
	state.words[2] ^= (h1 << 7) ^ (h2 << 2) ^ (h2 << 15) ^ (h3 << 12) ^ (h3 << 18) ^
	                  rotl32(h4, 28) ^ (cur << 5) ^ (cur << 6) ^ (cur << 13) ^
	                  (cur << 16) ^ rotl32(cur, 28) ^ (c1 << 16) ^ (c3 << 5) ^
	                  rotl32(c6, 25) ^ (c8 << 17) ^ (c10 << 7) ^ (c12 << 23);
	state.words[3] ^= (h0 << 12) ^ (h1 << 22) ^ (h5 << 1) ^ (cur << 2) ^ (cur << 3) ^
	                  (cur << 15) ^ (cur << 21) ^ (cur << 23) ^ rotl32(c1, 28) ^
	                  (c3 << 19) ^ (c5 << 4);
	state.words[4] ^= rotl32(h0, 26) ^ (h4 << 1) ^ (h5 << 11) ^ (cur << 7) ^
	                  (cur << 11) ^ (cur << 16) ^ (cur << 18) ^ rotl32(cur, 28) ^
	                  (c0 << 3) ^ rotl32(c9, 28) ^ (c11 << 14);
	return true;
}

static bool stop_step(const uint32_t words[5], uint32_t &stop_mask) {
	uint32_t probe = (words[3] ^ words[2] ^ 0x189c788bu) |
	                 (words[1] ^ 0xdc6e37eau) |
	                 ((words[1] ^ 0xfa8eae82u) & (words[4] ^ 0xc7c208dcu) &
	                  (rotl32(words[2], 19) ^ 0x6049ccd9u));
	stop_mask &= probe;
	return stop_mask == 0u;
}

// --- SIDB tags & tree ---

static constexpr const char *kSidbTagNames[44] = {
	"sean", "vers", "grup", "head", "guid", "user", "sess", "key ",
	"valu", "type", "salt", "iviv", "sign", "tail", "itgr", "rand",
	"usag", "flur", "dong", "dval", "dtyp", "dsal", "dgui", "rbag",
	"time", "cfid", "poli", "leew", "dirs", "dstg", "filt", "base",
	"suff", "poli", "rtal", "rori", "rwri", "gval", "dval", "qhtz",
	"hi32", "drml", "mpos", "dmid",
};

static void tag_mix(uint8_t state[256], uint8_t i) {
	const uint8_t *subst = kSidbTags;  // [0..256)
	switch (state[i] & 3u) {
	case 0: {
		uint32_t x = state[i];
		uint32_t y = state[u8(5u * static_cast<uint32_t>(i) + 8u)];
		uint32_t x2 = x * x;
		uint32_t y2 = y * y;
		uint32_t poly = y + 231u * x * y2 + x2 * y2 * y +
		                11u * x2 * x * y2 * y2 * y + 117u * x2 * x2 * x;
		uint32_t rem = static_cast<uint32_t>(static_cast<int32_t>(poly) % 599);
		state[i] = static_cast<uint8_t>(subst[u8(129u * rem + 201u)] ^ 0x1bu);
		break;
	}
	case 1: {
		uint32_t x = (static_cast<uint32_t>(state[i]) << 8) | state[u8(i + 3u)];
		uint32_t y = (static_cast<uint32_t>(state[u8(i + 5u)]) << 8) | state[u8(i + 9u)];
		uint32_t x2 = x * x;
		uint32_t y2 = y * y;
		uint32_t poly = 0x7e0du + 0xf707u * x * y2 * y2 * y + 0xa14bu * x2 * x2 * x * y;
		state[i] = u8s(static_cast<int32_t>(poly) % 0xf6eb);
		break;
	}
	case 2:
		state[i] = u8(21u - 5u * static_cast<uint32_t>(subst[state[i]] ^ 0x1bu));
		state[i] = u8((state[i] ^ state[u8(i + 11u)]) + 1u);
		[[fallthrough]];
	case 3: {
		state[i] = rotl8(state[i], -static_cast<int>(state[u8(i + 1u)]));
		uint32_t word = (static_cast<uint32_t>(state[i]) << 24) |
		                (static_cast<uint32_t>(state[u8(i + 17u)]) << 16) |
		                (static_cast<uint32_t>(state[u8(2u * static_cast<uint32_t>(i))]) << 8) |
		                static_cast<uint32_t>(state[u8(static_cast<uint32_t>(i) * static_cast<uint32_t>(i) + 17u)]);
		uint32_t x = word + ((word << 3) ^ (word >> 5));
		uint32_t y = x >> 8;
		uint32_t z = x >> 16;
		uint32_t y2 = y * y;
		uint32_t z2 = z * z;
		state[i] = u8(x * x * x + y2 * y2 * y + z2 * z2 * z2 * z + z);
		break;
	}
	}
}

static inline uint8_t tree_mask_byte(size_t offset) {
	return kSidbTags[272u + ((offset + 12u) % 16u)];
}

static uint32_t tree_raw_word(const uint8_t *body, size_t offset) {
	uint8_t w[4];
	for (size_t i = 0u; i < 4u; i++) {
		w[i] = static_cast<uint8_t>(body[offset + i] ^ tree_mask_byte(offset + i));
	}
	return read_be32(w);
}

static uint32_t tree_decode_masked_word(const uint8_t *body, size_t offset) {
	return tree_raw_word(body, offset) * kSidbWordScale + kSidbWordBias;
}

static uint32_t tree_number(const uint8_t *body, size_t offset, size_t size, unsigned prefix_bits) {
	uint8_t encoded[4] = {};
	for (size_t i = 0u; i < size; i++) {
		encoded[4u - size + i] = static_cast<uint8_t>(body[offset + i] ^ tree_mask_byte(offset + i));
	}
	uint32_t word = read_be32(encoded);
	uint32_t width = word >> (static_cast<unsigned>(size) * 8u - prefix_bits);
	if (width == 0u) width = static_cast<uint32_t>(size * 8u);
	if (width >= 32u) return word;
	return word & ((1u << width) - 1u);
}

struct SidbNode {
	size_t offset = 0u;
	size_t length = 0u;
	int children = 0;
};

struct TaggedSidbNode : SidbNode {
	const char *tag = nullptr;
	uint32_t id = 0u;
};

static bool parse_sidb_tree_rec(const uint8_t *body,
                                size_t body_len,
                                size_t offset,
                                size_t end,
                                int depth,
                                std::vector<SidbNode> &nodes,
                                size_t &out_end,
                                std::string *err_out) {
	if (depth > 32 || nodes.size() >= 4096u || end > body_len || offset + 20u > end) {
		set_err(err_out, "sidb: invalid SIDB tree geometry");
		return false;
	}
	uint32_t length_u32 = tree_number(body, offset, 4u, 5u);
	if (length_u32 < 20u || static_cast<size_t>(length_u32) > end - offset) {
		set_err(err_out, "sidb: invalid SIDB node length");
		return false;
	}
	size_t length = static_cast<size_t>(length_u32);
	size_t limit = offset + length;
	int children = static_cast<int>(tree_number(body, offset + 14u, 2u, 4u));
	if (children < 0 || static_cast<size_t>(children) > 4096u - nodes.size() - 1u) {
		set_err(err_out, "sidb: too many SIDB children");
		return false;
	}
	nodes.push_back(SidbNode{offset, length, children});
	size_t cursor = offset + 20u;
	if (children == 0) {
		out_end = limit;
		return true;
	}
	for (int c = 0; c < children; c++) {
		size_t next_cur = 0u;
		if (!parse_sidb_tree_rec(body, body_len, cursor, limit, depth + 1, nodes, next_cur, err_out)) {
			return false;
		}
		cursor = next_cur;
	}
	if (cursor != limit) {
		set_err(err_out, "sidb: SIDB children do not fill parent");
		return false;
	}
	out_end = limit;
	return true;
}

static bool sidb_version(const uint8_t *body, const TaggedSidbNode &node, uint32_t &out_ver) {
	if (node.children != 0 || node.length != 36u) return false;
	uint32_t ver = 0u;
	for (size_t i = 0u; i < 4u; i++) {
		ver = (ver << 8) | (tree_number(body, node.offset + 20u + 4u * i, 4u, 5u) & 0xffu);
	}
	if (ver != 0x10001u && ver != 0x10002u) return false;
	out_ver = ver;
	return true;
}

static uint16_t class_power(uint32_t base, uint32_t exp) {
	constexpr uint32_t kMod = 32767u;
	uint32_t res = 1u;
	while (exp != 0u) {
		if (exp & 1u) res = (res * base) % kMod;
		base = (base * base) % kMod;
		exp >>= 1;
	}
	return static_cast<uint16_t>(res);
}

static uint32_t class_distance_weight(const uint16_t left[3], const uint16_t right[3]) {
	constexpr uint32_t kMod = 32767u;
	uint32_t norm = 0u;
	for (int i = 0; i < 3; i++) {
		uint32_t delta = (static_cast<uint32_t>(left[i]) + kMod - static_cast<uint32_t>(right[i])) % kMod;
		norm += delta * delta;
	}
	return static_cast<uint32_t>(class_power(norm % kMod, 45u));
}

static uint32_t class_workspace_word(uint16_t seed) {
	constexpr uint32_t kMod = 32767u;
	uint32_t exp = static_cast<uint32_t>(seed) % kMod + 1u;
	uint32_t base_seed = static_cast<uint32_t>(seed) % kMod;
	uint16_t product[9], current[9];
	for (uint32_t i = 0u; i < 9u; i++) {
		product[i] = class_power((exp + i) % kMod, exp);
		current[i] = static_cast<uint16_t>(base_seed);
	}
	for (int col = 0; col < 3; col++) {
		for (int row = 0; row < 3; row++) {
			int pos = row * 3 + col;
			uint32_t force = 0u;
			for (int other = 0; other < 3; other++) {
				if (other == row) continue;
				uint16_t lv[3] = {product[row * 3], product[row * 3 + 1], product[row * 3 + 2]};
				uint16_t rv[3] = {product[other * 3], product[other * 3 + 1], product[other * 3 + 2]};
				uint32_t weight = class_distance_weight(lv, rv);
				uint32_t delta = static_cast<uint32_t>(product[other * 3 + col]) -
				                 static_cast<uint32_t>(product[pos]);
				force += delta * weight;
			}
			uint32_t drift_exp = static_cast<uint32_t>(product[pos]) + base_seed +
			                     static_cast<uint32_t>(current[pos]);
			uint32_t drift = static_cast<uint32_t>(class_power(5u, drift_exp % 150u));
			uint32_t fwd = (force + drift + base_seed) % kMod;
			current[pos] = static_cast<uint16_t>((fwd + static_cast<uint32_t>(current[pos])) % kMod);
			product[pos] = static_cast<uint16_t>((static_cast<uint32_t>(product[pos]) +
			                                      static_cast<uint32_t>(current[pos])) % kMod);
		}
	}
	return static_cast<uint32_t>(product[0]) + static_cast<uint32_t>(product[8]) +
	       ((static_cast<uint32_t>(product[1]) + static_cast<uint32_t>(product[3])) << 8) +
	       ((static_cast<uint32_t>(product[2]) + static_cast<uint32_t>(product[4]) +
	         static_cast<uint32_t>(product[6])) << 16) +
	       ((static_cast<uint32_t>(product[5]) + static_cast<uint32_t>(product[7])) << 24);
}

static uint8_t class_galois_product(uint8_t a, uint8_t b) {
	uint8_t res = 0u;
	for (int i = 0; i < 8; i++) {
		if (b & 1u) res ^= a;
		bool high = (a & 0x80u) != 0u;
		a = static_cast<uint8_t>(a << 1);
		if (high) a ^= 0x1bu;
		b >>= 1;
	}
	return res;
}

}  // namespace

// ============================================================================
// detail:: exposed functions
// ============================================================================

namespace detail {

bool kbsync_derive_body_key(const uint8_t hw6[kHardwareBytes],
                            const uint8_t nonce[12],
                            uint64_t dsid,
                            uint8_t out16[16]) {
	const uint8_t *cipher_key = kKbSyncBodyCrypto + 0;
	const uint8_t *key_mask = kKbSyncBodyCrypto + 32;
	const uint8_t *salt = kKbSyncBodyCrypto + 64;

	uint8_t buf[263];
	memcpy(buf + 8, salt, 255u);
	for (size_t i = 0u; i < 6u; i++) buf[8u + i] ^= hw6[i];
	for (size_t i = 0u; i < 12u; i++) buf[14u + i] ^= nonce[i];
	static constexpr uint8_t kBiases[4] = {61u, 53u, 57u, 57u};
	for (int i = 0; i < 14; i++) {
		uint8_t bias = kBiases[i % 4];
		if (i >= 9) bias = u8(bias + 32u);
		buf[8 + i] = u8(buf[8 + i] + bias);
	}
	uint8_t mixed[16];
	kbsync_body_mixer(buf + 8, mixed);
	memcpy(buf + 8, mixed, 16u);
	write_be64(buf, dsid);

	uint8_t digest[16];
	bool ok = md5_sum(buf, sizeof(buf), digest);
	if (ok) {
		for (size_t i = 0u; i < 16u; i++) digest[i] ^= key_mask[i];
		ok = aes128_ecb_encrypt(cipher_key, digest, out16);
	}
	secure_zero(buf, sizeof(buf));
	secure_zero(mixed, sizeof(mixed));
	secure_zero(digest, sizeof(digest));
	return ok;
}

bool kbsync_verify_packet(const uint8_t *pkt,
                          size_t pkt_len,
                          const uint8_t hw6[kHardwareBytes],
                          uint64_t dsid,
                          std::vector<uint8_t> *out_cleartext) {
	if (!pkt || (pkt_len != 196u && pkt_len != 212u)) return false;
	if (read_be32(pkt) != 0x00040003u) return false;
	const uint8_t *cipher_iv = kKbSyncBodyCrypto + 16;
	const uint8_t *mac_mask = kKbSyncBodyCrypto + 48;

	uint8_t key[16];
	if (!kbsync_derive_body_key(hw6, pkt + 4, dsid, key)) return false;

	size_t mac_off = pkt_len - 20u;
	uint8_t mac_key[16];
	for (size_t i = 0u; i < 16u; i++) mac_key[i] = static_cast<uint8_t>(key[i] ^ mac_mask[i]);
	uint8_t tag[20];
	bool ok = hmac_sha1(mac_key, 16u, pkt, mac_off, tag) && ct_equal(tag, pkt + mac_off, 20u);
	secure_zero(mac_key, sizeof(mac_key));
	secure_zero(tag, sizeof(tag));

	if (ok && out_cleartext) {
		out_cleartext->resize(mac_off - 16u);
		ok = aes128_cbc_crypt(key, cipher_iv, false, pkt + 16, out_cleartext->data(), out_cleartext->size());
		if (!ok) {
			secure_zero(out_cleartext->data(), out_cleartext->size());
			out_cleartext->clear();
		}
	}
	secure_zero(key, sizeof(key));
	return ok;
}

bool derive_hardware_seed(const uint8_t payload[kSessionPayloadBytes],
                          const uint8_t hw6[kHardwareBytes],
                          uint8_t out16[16]) {
	const uint8_t *init0 = kKeybagKdf + 0;
	const uint8_t *const_tail = kKeybagKdf + 6;
	const uint8_t *work_head = kKeybagKdf + 14;
	const uint8_t *work_mid = kKeybagKdf + 78;
	const uint8_t *work_tail = kKeybagKdf + 142;

	uint8_t buf14[14];
	for (int i = 0; i < 6; i++) {
		uint8_t bias = u8s(4 * (i / 2) - 12);
		buf14[i] = u8(u8(u8(init0[i] ^ hw6[i] ^ 0xafu) + bias) ^ 0xafu ^ payload[4 + i]);
	}
	for (int i = 6; i < 14; i++) {
		buf14[i] = static_cast<uint8_t>(const_tail[i - 6] ^ payload[4 + i]);
	}
	uint8_t raw_blk[16];
	derive_hardware_block(buf14, work_head, work_mid, work_tail, raw_blk);
	for (size_t i = 0u; i < 16u; i++) {
		out16[i] = static_cast<uint8_t>(raw_blk[i] ^ 0xafu);
	}
	secure_zero(buf14, sizeof(buf14));
	secure_zero(raw_blk, sizeof(raw_blk));
	return true;
}

bool derive_keybag_seed(const uint8_t payload[kSessionPayloadBytes],
                        const uint8_t hw6[kHardwareBytes],
                        uint64_t dsid,
                        uint8_t out16[16]) {
	const uint8_t *src_mask32 = kKeybagKdf + 206;
	const uint8_t *src_tail200 = kKeybagKdf + 238;
	const uint8_t *suffix7 = kKeybagKdf + 438;
	const uint8_t *md5_mask = kKeybagKdf + 445;

	uint8_t blk0[16];
	if (!derive_hardware_seed(payload, hw6, blk0)) return false;

	uint8_t msg[263];
	write_be64(msg, dsid);
	memcpy(msg + 8, blk0, 16u);
	for (size_t i = 0u; i < 32u; i++) {
		msg[24u + i] = static_cast<uint8_t>(payload[20u + i] ^ src_mask32[i]);
	}
	memcpy(msg + 56, src_tail200, 200u);
	memcpy(msg + 256, suffix7, 7u);

	uint8_t digest[16];
	bool ok = md5_sum(msg, sizeof(msg), digest);
	if (ok) {
		for (size_t i = 0u; i < 16u; i++) {
			out16[i] = static_cast<uint8_t>(digest[i] ^ md5_mask[i]);
		}
	}
	secure_zero(blk0, sizeof(blk0));
	secure_zero(msg, sizeof(msg));
	secure_zero(digest, sizeof(digest));
	return ok;
}

bool derive_keybag_session_key(const uint8_t seed[16], uint8_t out16[16]) {
	uint8_t masked[16];
	for (size_t i = 0u; i < 16u; i++) masked[i] = static_cast<uint8_t>(seed[i] ^ 0xafu);
	bool ok = aes128_ecb_encrypt(kKeybagCrypto + 0, masked, out16);
	secure_zero(masked, sizeof(masked));
	return ok;
}

bool decrypt_keybag_body(const uint8_t session_key[16],
                         const uint8_t *ct,
                         size_t ct_len,
                         std::vector<uint8_t> &out_pt) {
	if (!ct || ct_len == 0u || (ct_len % 16u) != 0u) return false;
	out_pt.resize(ct_len);
	bool ok = aes128_cbc_crypt(session_key, kKeybagCrypto + 16, false, ct, out_pt.data(), ct_len);
	if (!ok) {
		secure_zero(out_pt.data(), out_pt.size());
		out_pt.clear();
	}
	return ok;
}

bool sidb_class_key(const uint8_t hw6[kHardwareBytes],
                    uint32_t user,
                    uint32_t key_id,
                    uint8_t out16[16]) {
	const uint8_t *prefix = kSidbClassKey + 0;   // 17 B
	const uint8_t *suffix = kSidbClassKey + 17;  // 12 B
	const uint8_t *aes_k = kSidbClassKey + 29;   // 16 B

	uint8_t message[45];
	memcpy(message, prefix, 17u);
	memcpy(message + 17, hw6, 6u);
	write_be32(message + 23, key_id);
	write_be32(message + 27, user);
	message[31] = 0xffu;
	message[32] = 0xffu;
	memcpy(message + 33, suffix, 12u);

	uint8_t digest[20];
	bool ok = sha1_sum(message, sizeof(message), digest);
	secure_zero(message, sizeof(message));
	if (!ok) return false;

	uint8_t encrypted[16];
	ok = aes128_ecb_encrypt(aes_k, digest, encrypted);
	if (!ok) {
		secure_zero(digest, sizeof(digest));
		return false;
	}

	uint8_t second[8];
	for (int pass = 0; pass < 2; pass++) {
		uint16_t w = read_be16(digest + 16 + 2 * pass);
		write_be32(second + 4 * pass, class_workspace_word(w));
	}
	secure_zero(digest, sizeof(digest));

	memset(out16, 0, 16u);
	for (int i = 0; i < 8; i++) {
		for (int j = 0; j < 8; j++) {
			out16[i] ^= class_galois_product(encrypted[(i + j) % 8], second[j]);
		}
		out16[i + 8] = out16[i];
	}
	secure_zero(encrypted, sizeof(encrypted));
	secure_zero(second, sizeof(second));
	return true;
}

bool sidb_tag_codes(const uint8_t hw6[kHardwareBytes], uint32_t out_codes[44]) {
	uint8_t state[256];
	for (int pos = 0; pos < 256; pos++) {
		int q = pos / 6;
		int r = pos % 6;
		int shift = ((q ^ ((q & 2) << 1)) + 5 * q * r) & 7;
		state[pos] = rotl8(hw6[r], shift);
	}
	int rounds = 2569 + 256 * static_cast<int>(hw6[3] % 7u);
	for (int step = 0; step < rounds; step++) {
		tag_mix(state, static_cast<uint8_t>(step & 0xff));
	}
	uint8_t iv[16];
	for (int i = 0; i < 16; i++) iv[i] = static_cast<uint8_t>(i);
	bool ok = aes128_cbc_crypt(kSidbTags + 256u, iv, true, state, state, sizeof(state));
	if (ok) {
		for (int i = 0; i < 44; i++) {
			out_codes[i] = read_be32(state + 4 * i) * 0x75f58395u + 0x84bed201u;
		}
	}
	secure_zero(state, sizeof(state));
	return ok;
}

int sidb_root_cursor(const uint8_t hw6[kHardwareBytes]) {
	static constexpr uint32_t kFactors[6] = {0u, 13u, 15u, 11u, 19u, 9u};
	uint32_t mult = 0x5f64ac89u;
	uint32_t hash = 0u;
	uint32_t poly = 0u;
	for (int i = 0; i < 6; i++) {
		uint32_t v = hw6[i];
		hash ^= v * mult + 0x1b4591cdu;
		poly = poly * kFactors[i] + v;
		mult += 0x34139u;
	}
	return 1 + static_cast<int>((hash ^ poly) % 12u);
}

bool sidb_derive_outer(const uint8_t *container,
                       size_t container_len,
                       const uint8_t hw6[kHardwareBytes],
                       std::vector<uint8_t> &out_source,
                       int *out_codec_bytes,
                       int *out_selected_slot,
                       std::string *err_out) {
	if (!container || container_len < 4u + 13u + kSidbTrailerBytes ||
	    read_be32(container) != kSidbContainerVersion) {
		set_err(err_out, "sidb: unsupported version or truncated header");
		return false;
	}
	const uint8_t *codec = container + 4u;
	size_t codec_len = container_len - 4u - kSidbTrailerBytes;

	OuterStateParams init = load_outer_state();
	Cube4Spec cir[CIR_COUNT];
	for (size_t i = 0u; i < CIR_COUNT; i++) {
		cir[i] = load_circuit(static_cast<CircuitIdx>(i));
	}

	uint32_t table[kSidbTableWords];
	memcpy(table, init.table, sizeof(table));

	RoundState state{};
	memcpy(state.words, init.words, sizeof(state.words));
	memcpy(state.hardware, hw6, 6u);
	memcpy(state.codec, codec, 13u);

	int available = std::min(kSidbMaxCodecBytes, static_cast<int>(codec_len));
	IterationControl ctrl{};
	ctrl.seed_phase = (init.counter_seed - kSidbWriterSeedBase) % kSidbTableWords;
	ctrl.after_cycle = (init.x1 == 0x60319d87u);

	uint32_t base = kSidbTableInitialBase;
	uint32_t stop_mask = 0xbffeffffu;
	int cycles = 0;
	bool found = false;

	for (int iter = 1; iter <= 11 * available - 2; iter++) {
		uint32_t next_base = 0u;
		if (!apply_full_iteration(table, base, state, ctrl, cir, next_base)) {
			set_err(err_out, "sidb: outer stage iteration failed");
			break;
		}
		base = next_base;
		if (iter >= 9 && (iter - 9) % 11 == 0) {
			cycles++;
			if (static_cast<size_t>(cycles) > codec_len || !apply_cycle(state, codec[cycles - 1])) {
				set_err(err_out, "sidb: outer cycle failed");
				break;
			}
			ctrl.after_cycle = true;
			if (cycles >= 14 && stop_step(state.words, stop_mask)) {
				if (container_len < 4u + static_cast<size_t>(cycles) + kSidbTrailerBytes) {
					set_err(err_out, "sidb: invalid body geometry");
					break;
				}
				size_t body_bytes = container_len - 4u - static_cast<size_t>(cycles) - kSidbTrailerBytes;
				if (body_bytes == 0u || (body_bytes % 16u) != 0u || body_bytes > kSidbMaxPayloadBytes) {
					set_err(err_out, "sidb: invalid body geometry");
					break;
				}
				uint32_t count = state.modulus;
				if (count == 0u || count > kSidbMaxSelectionModulus) {
					set_err(err_out, "sidb: selection modulus exceeds limit");
					break;
				}
				size_t source_bytes = kSidbSourcePrefixBytes + 16u * static_cast<size_t>(count);
				out_source.assign(state.source, state.source + source_bytes);
				if (out_codec_bytes) *out_codec_bytes = cycles;
				if (out_selected_slot) {
					*out_selected_slot = static_cast<int>(codec[cycles - 1]) % static_cast<int>(count);
				}
				found = true;
				break;
			}
		}
	}

	secure_zero(table, sizeof(table));
	secure_zero(&state, sizeof(state));
	if (!found && err_out && err_out->empty()) {
		set_err(err_out, "sidb: codec did not reach exit within bounded input");
	}
	return found;
}

bool sidb_decode_with_source(const uint8_t *container,
                             size_t container_len,
                             const uint8_t *source,
                             size_t source_len,
                             int codec_bytes,
                             int selected_slot,
                             std::vector<uint8_t> &out_body,
                             std::string *err_out) {
	if (!container || !source || codec_bytes < 14 || codec_bytes > 373 ||
	    container_len < 4u + static_cast<size_t>(codec_bytes) + 32u ||
	    read_be32(container) != kSidbContainerVersion ||
	    source_len < 48u || source_len > 32u + 16u * 18u || ((source_len - 32u) % 16u) != 0u) {
		set_err(err_out, "sidb: invalid source geometry");
		return false;
	}
	int slots = static_cast<int>((source_len - 32u) / 16u);
	if (selected_slot < 0 || selected_slot >= slots ||
	    selected_slot != static_cast<int>(container[4 + codec_bytes - 1]) % slots) {
		set_err(err_out, "sidb: invalid slot selector");
		return false;
	}
	const uint8_t *body = container + 4u + static_cast<size_t>(codec_bytes);
	size_t body_len = container_len - 4u - static_cast<size_t>(codec_bytes) - 16u;
	if (body_len == 0u || body_len > kSidbMaxPayloadBytes || (body_len % 16u) != 0u) {
		set_err(err_out, "sidb: invalid body geometry");
		return false;
	}

	// Authenticate container[0..container_len-16)
	uint8_t auth_key[16];
	for (size_t i = 0u; i < 16u; i++) auth_key[i] = static_cast<uint8_t>(source[i] ^ 0x1bu);
	uint8_t digest[16], expected_tag[16];
	bool ok = md5_sum(container, container_len - 16u, digest) &&
	          aes128_ecb_encrypt(auth_key, digest, expected_tag) &&
	          ct_equal(expected_tag, container + container_len - 16u, 16u);
	secure_zero(auth_key, sizeof(auth_key));
	secure_zero(digest, sizeof(digest));
	secure_zero(expected_tag, sizeof(expected_tag));
	if (!ok) {
		set_err(err_out, "sidb: authentication failed");
		return false;
	}

	// DeriveBodyKey
	const uint8_t *state_key = kSidbBodyCrypto + 0;
	const uint8_t *state_iv = kSidbBodyCrypto + 16;
	const uint8_t *sel_key = kSidbBodyCrypto + 32;
	const uint8_t *out_mask = kSidbBodyCrypto + 48;
	const uint8_t *in_chain_xor = kSidbBodyCrypto + 64;

	size_t buf_len = 16u * static_cast<size_t>(selected_slot + 1);
	std::vector<uint8_t> buf(buf_len);
	for (size_t i = 0u; i < buf_len; i++) buf[i] = static_cast<uint8_t>(source[32u + i] ^ 0x1bu);
	uint8_t body_key[16];
	ok = aes128_cbc_crypt(state_key, state_iv, true, buf.data(), buf.data(), buf_len) &&
	     aes128_ecb_encrypt(sel_key, buf.data() + buf_len - 16u, body_key);
	secure_zero(buf.data(), buf.size());
	if (!ok) {
		secure_zero(body_key, sizeof(body_key));
		set_err(err_out, "sidb: body key derivation failed");
		return false;
	}

	out_body.resize(body_len);
	ok = aes128_cbc_crypt(body_key, in_chain_xor, false, body, out_body.data(), body_len);
	secure_zero(body_key, sizeof(body_key));
	if (!ok) {
		secure_zero(out_body.data(), out_body.size());
		out_body.clear();
		set_err(err_out, "sidb: body decrypt failed");
		return false;
	}
	uint8_t block_mask[16];
	for (size_t i = 0u; i < 16u; i++) block_mask[i] = static_cast<uint8_t>(out_mask[i] ^ in_chain_xor[i]);
	for (size_t i = 0u; i < body_len; i++) out_body[i] ^= block_mask[i % 16u];
	return true;
}

}  // namespace detail

// ============================================================================
// Public API
// ============================================================================

bool derive_machine_authorize(const uint8_t hw6[kHardwareBytes],
                              uint64_t dsid,
                              uint8_t out_kbsync[kStoreKbsyncBytes],
                              uint8_t out_payload[kSessionPayloadBytes],
                              std::string *err_out) {
	if (!hw6 || !out_kbsync || !out_payload || dsid == 0ULL) {
		set_err(err_out, "kbsync: invalid arguments");
		return false;
	}
	uint8_t payload[52];
	uint8_t suffix[16];
	uint8_t nonce[12];
	if (!random_nonzero(payload, sizeof(payload)) ||
	    !random_nonzero(suffix, sizeof(suffix)) ||
	    !random_nonzero(nonce, sizeof(nonce))) {
		secure_zero(payload, sizeof(payload));
		secure_zero(suffix, sizeof(suffix));
		secure_zero(nonce, sizeof(nonce));
		set_err(err_out, "kbsync: random entropy failed");
		return false;
	}
	write_be32(payload, read_be32(payload) / 2u + 1u);

	uint8_t header[24];
	memcpy(header, kKbSyncBodyFraming, 24u);
	header[0] = 6u;
	header[1] = 8u;
	header[2] = 1u;
	header[23] = 0x74u;
	write_be32(header + 16, 2u);  // transaction type = 2 (machine authorization)

	uint32_t tags[6] = {
		read_le32(kKbSyncBodyFraming + 24),
		read_le32(kKbSyncBodyFraming + 28),
		read_le32(kKbSyncBodyFraming + 32),
		read_le32(kKbSyncBodyFraming + 36),
		0xb4f8409au,
		read_le32(kKbSyncBodyFraming + 40),
	};

	const uint8_t v0[1] = {2u};
	const uint8_t v2[1] = {1u};
	const uint8_t v3[1] = {1u};
	const uint8_t v4[4] = {0u, 0u, 0u, 1u};
	const uint8_t v5[4] = {0u, 0u, 0u, 2u};
	const uint8_t *vals[6] = {v0, payload, v2, v3, v4, v5};
	const size_t lens[6] = {1u, 52u, 1u, 1u, 4u, 4u};

	std::vector<uint8_t> msg;
	msg.reserve(156u);
	msg.insert(msg.end(), header, header + 24);
	msg.push_back(1u);
	bool ok = append_scalar(msg, 6u);
	for (int i = 0; ok && i < 6; i++) {
		uint8_t tb[4];
		write_be32(tb, tags[i]);
		msg.insert(msg.end(), tb, tb + 4);
		ok = append_scalar(msg, static_cast<uint32_t>(lens[i]));
		if (ok) msg.insert(msg.end(), vals[i], vals[i] + lens[i]);
	}
	if (ok) msg.insert(msg.end(), suffix, suffix + 16);
	secure_zero(suffix, sizeof(suffix));
	if (!ok || msg.size() != 156u) {
		secure_zero(payload, sizeof(payload));
		secure_zero(nonce, sizeof(nonce));
		if (!msg.empty()) secure_zero(msg.data(), msg.size());
		set_err(err_out, "kbsync: failed to assemble store message");
		return false;
	}

	uint8_t key[16];
	ok = detail::kbsync_derive_body_key(hw6, nonce, dsid, key);
	if (ok) {
		write_be32(out_kbsync, 0x00040003u);
		memcpy(out_kbsync + 4, nonce, 12u);

		uint8_t plaintext[176];
		memset(plaintext, 0, sizeof(plaintext));
		write_be32(plaintext, 156u);
		memcpy(plaintext + 4, msg.data(), 156u);

		const uint8_t *cipher_iv = kKbSyncBodyCrypto + 16;
		const uint8_t *mac_mask = kKbSyncBodyCrypto + 48;
		ok = aes128_cbc_crypt(key, cipher_iv, true, plaintext, out_kbsync + 16, sizeof(plaintext));
		secure_zero(plaintext, sizeof(plaintext));

		if (ok) {
			uint8_t mac_key[16];
			for (size_t i = 0u; i < 16u; i++) mac_key[i] = static_cast<uint8_t>(key[i] ^ mac_mask[i]);
			ok = hmac_sha1(mac_key, 16u, out_kbsync, 192u, out_kbsync + 192u);
			secure_zero(mac_key, sizeof(mac_key));
		}
	}

	secure_zero(key, sizeof(key));
	secure_zero(nonce, sizeof(nonce));
	secure_zero(msg.data(), msg.size());
	if (ok) {
		memcpy(out_payload, payload, 52u);
	} else {
		secure_zero(out_kbsync, kStoreKbsyncBytes);
		set_err(err_out, "kbsync: packet sealing failed");
	}
	secure_zero(payload, sizeof(payload));
	return ok;
}

bool import_keybag(const uint8_t *keybag,
                   size_t keybag_len,
                   const uint8_t payload[kSessionPayloadBytes],
                   const uint8_t hw6[kHardwareBytes],
                   uint64_t dsid,
                   std::vector<uint8_t> &out_sidb,
                   std::string *err_out) {
	out_sidb.clear();
	if (!keybag || !payload || !hw6 || keybag_len < 8u) {
		set_err(err_out, "keybag: framing is truncated");
		return false;
	}
	const uint8_t *hmac_key = kKeybagCrypto + 32;
	const uint8_t *inner_hdr = kKeybagCrypto + 48;
	const uint8_t *inner_ver = kKeybagCrypto + 52;
	const uint8_t *outer_hdr = kKeybagCrypto + 56;

	if (memcmp(keybag, outer_hdr, 4u) != 0) {
		set_err(err_out, "keybag: unsupported outer keybag header");
		return false;
	}
	const uint8_t *ct = keybag + 8u;
	size_t ct_len = keybag_len - 8u;
	if (ct_len == 0u || (ct_len % 16u) != 0u) {
		set_err(err_out, "keybag: ciphertext length not multiple of 16");
		return false;
	}

	uint8_t seed[16], session_key[16];
	bool ok = detail::derive_keybag_seed(payload, hw6, dsid, seed) &&
	          detail::derive_keybag_session_key(seed, session_key);
	secure_zero(seed, sizeof(seed));
	if (!ok) {
		secure_zero(session_key, sizeof(session_key));
		set_err(err_out, "keybag: session key derivation failed");
		return false;
	}

	std::vector<uint8_t> plain;
	ok = detail::decrypt_keybag_body(session_key, ct, ct_len, plain);
	secure_zero(session_key, sizeof(session_key));
	if (!ok) {
		set_err(err_out, "keybag: decrypt body failed");
		return false;
	}

	// authenticateInnerSidb
	bool auth_ok = false;
	do {
		if (plain.size() < 33u) {
			set_err(err_out, "keybag: inner container framing is truncated");
			break;
		}
		size_t pad_len = plain[0];
		if (memcmp(plain.data() + 1, inner_hdr, 4u) != 0) {
			set_err(err_out, "keybag: invalid inner container header");
			break;
		}
		if (read_be32(plain.data() + 5) != 0u) {
			set_err(err_out, "keybag: invalid inner reserved field");
			break;
		}
		size_t body_len = read_be32(plain.data() + 9);
		if (body_len < 4u || plain.size() < 33u + pad_len || plain.size() - 33u - pad_len != body_len) {
			set_err(err_out, "keybag: invalid inner body or padding length");
			break;
		}
		size_t digest_end = 13u + body_len + 20u;
		bool pad_zero = true;
		for (size_t i = digest_end; i < digest_end + pad_len; i++) {
			if (plain[i] != 0u) {
				pad_zero = false;
				break;
			}
		}
		if (!pad_zero) {
			set_err(err_out, "keybag: inner container padding is nonzero");
			break;
		}
		uint8_t expected[20];
		bool mac_ok = hmac_sha1(hmac_key, 16u, plain.data() + 1, 12u + body_len, expected) &&
		              ct_equal(expected, plain.data() + 13u + body_len, 20u);
		secure_zero(expected, sizeof(expected));
		if (!mac_ok) {
			set_err(err_out, "keybag: inner container HMAC-SHA1 verification failed");
			break;
		}
		if (memcmp(plain.data() + 13u, inner_ver, 4u) != 0) {
			set_err(err_out, "keybag: unexpected SC Info.sidb format version");
			break;
		}
		out_sidb.assign(plain.begin() + 13, plain.begin() + 13 + static_cast<ptrdiff_t>(body_len));
		auth_ok = true;
	} while (false);

	secure_zero(plain.data(), plain.size());
	return auth_ok;
}

bool extract_sidb_keys(const uint8_t *sidb,
                       size_t sidb_len,
                       const uint8_t hw6[kHardwareBytes],
                       EnrollResult &out_result,
                       std::string *err_out) {
	out_result.clear();
	if (!sidb || !hw6) {
		set_err(err_out, "sidb: null input");
		return false;
	}

	std::vector<uint8_t> source;
	int codec_bytes = 0;
	int selected_slot = 0;
	if (!detail::sidb_derive_outer(sidb, sidb_len, hw6, source, &codec_bytes, &selected_slot, err_out)) {
		return false;
	}

	std::vector<uint8_t> body;
	bool dec_ok = detail::sidb_decode_with_source(
	    sidb, sidb_len, source.data(), source.size(), codec_bytes, selected_slot, body, err_out);
	secure_zero(source.data(), source.size());
	if (!dec_ok) return false;

	bool ok = false;
	do {
		int root_cur = detail::sidb_root_cursor(hw6);
		if (root_cur < 0 || static_cast<size_t>(root_cur) + 20u > body.size()) {
			set_err(err_out, "sidb: invalid SIDB tree root");
			break;
		}
		std::vector<SidbNode> geom;
		size_t tree_end = 0u;
		if (!parse_sidb_tree_rec(body.data(), body.size(), static_cast<size_t>(root_cur),
		                         body.size(), 1, geom, tree_end, err_out)) {
			break;
		}
		if (body.size() - tree_end > 15u) {
			set_err(err_out, "sidb: excessive SIDB tree padding");
			break;
		}

		uint32_t codes_arr[44];
		if (!detail::sidb_tag_codes(hw6, codes_arr)) {
			set_err(err_out, "sidb: tag code generation failed");
			break;
		}
		std::unordered_map<uint32_t, const char *> codebook;
		codebook.reserve(64u);
		bool ambig = false;
		for (int i = 0; i < 44; i++) {
			if (!codebook.emplace(codes_arr[i], kSidbTagNames[i]).second) {
				ambig = true;
				break;
			}
		}
		if (ambig) {
			set_err(err_out, "sidb: ambiguous SIDB tag codebook");
			break;
		}

		std::vector<TaggedSidbNode> nodes;
		nodes.reserve(geom.size());
		std::vector<std::vector<size_t>> children(geom.size());
		std::vector<size_t> stack;
		stack.reserve(32u);
		bool tag_err = false;
		for (const auto &g : geom) {
			while (!stack.empty() &&
			       g.offset >= nodes[stack.back()].offset + nodes[stack.back()].length) {
				stack.pop_back();
			}
			uint32_t raw_code = tree_raw_word(body.data(), g.offset + 4u);
			auto it = codebook.find(raw_code);
			if (it == codebook.end()) {
				set_err(err_out, "sidb: unknown SIDB tag code");
				tag_err = true;
				break;
			}
			const char *tag = it->second;
			uint32_t id = (strcmp(tag, "user") == 0)
			                  ? tree_decode_masked_word(body.data(), g.offset + 8u)
			                  : tree_number(body.data(), g.offset + 8u, 4u, 5u);
			size_t idx = nodes.size();
			TaggedSidbNode tn{};
			tn.offset = g.offset;
			tn.length = g.length;
			tn.children = g.children;
			tn.tag = tag;
			tn.id = id;
			nodes.push_back(tn);
			if (!stack.empty()) children[stack.back()].push_back(idx);
			stack.push_back(idx);
		}
		if (tag_err) break;
		if (nodes.empty() || strcmp(nodes[0].tag, "sean") != 0) {
			set_err(err_out, "sidb: unsupported SIDB root");
			break;
		}

		auto unique_child = [&](size_t parent, const char *want_tag, bool filter_id, uint32_t want_id,
		                        size_t &out_idx) -> bool {
			bool found = false;
			for (size_t ci : children[parent]) {
				if (strcmp(nodes[ci].tag, want_tag) == 0 && (!filter_id || nodes[ci].id == want_id)) {
					if (found) {
						set_err(err_out, "sidb: duplicate SIDB route");
						return false;
					}
					out_idx = ci;
					found = true;
				}
			}
			if (!found) {
				set_err(err_out, "sidb: missing SIDB route");
				return false;
			}
			return true;
		};

		size_t ver_idx = 0u, grp_idx = 0u;
		uint32_t root_ver = 0u;
		if (!unique_child(0u, "vers", true, 1u, ver_idx) ||
		    !sidb_version(body.data(), nodes[ver_idx], root_ver) ||
		    !unique_child(0u, "grup", false, 0u, grp_idx)) {
			if (err_out && err_out->empty()) set_err(err_out, "sidb: unsupported SIDB version");
			break;
		}

		uint32_t acct_user = 0u;
		std::unordered_map<uint32_t, size_t> seen_keys;
		bool walk_err = false;
		for (size_t ui : children[grp_idx]) {
			const auto &unode = nodes[ui];
			if (strcmp(unode.tag, "user") != 0) continue;
			size_t acc_vi = 0u;
			if (!unique_child(ui, "vers", true, 1u, acc_vi)) {
				if (err_out) err_out->clear();
				continue;
			}
			uint32_t acc_ver = 0u;
			if (!sidb_version(body.data(), nodes[acc_vi], acc_ver) || acc_ver != 0x10002u) {
				set_err(err_out, "sidb: unsupported SIDB account version");
				walk_err = true;
				break;
			}
			for (size_t ki : children[ui]) {
				const auto &knode = nodes[ki];
				if (strcmp(knode.tag, "key ") != 0) continue;
				uint32_t key_type = 0u;
				bool has_type = false;
				size_t val_off = 0u;
				bool has_val = false;
				for (size_t li : children[ki]) {
					const auto &leaf = nodes[li];
					if (strcmp(leaf.tag, "type") == 0 && leaf.children == 0 && leaf.length == 24u) {
						key_type = tree_number(body.data(), leaf.offset + 20u, 4u, 5u);
						has_type = true;
					} else if (strcmp(leaf.tag, "valu") == 0 && leaf.children == 0 && leaf.length == 36u) {
						val_off = leaf.offset + 20u;
						has_val = true;
					}
				}
				if (!has_type || key_type != 110u || !has_val) continue;
				if (acct_user == 0u) {
					acct_user = unode.id;
				} else if (acct_user != unode.id) {
					set_err(err_out, "sidb: multiple users inside SIDB");
					walk_err = true;
					break;
				}

				uint8_t enc[16];
				for (size_t w = 0u; w < 4u; w++) {
					write_be32(enc + 4u * w, tree_decode_masked_word(body.data(), val_off + 4u * w));
				}
				uint8_t ckey[16], mkey[16];
				bool dec_k = detail::sidb_class_key(hw6, unode.id, knode.id, ckey) &&
				             aes128_ecb_decrypt(ckey, enc, mkey);
				secure_zero(enc, sizeof(enc));
				secure_zero(ckey, sizeof(ckey));
				if (!dec_k) {
					secure_zero(mkey, sizeof(mkey));
					set_err(err_out, "sidb: model key decrypt failed");
					walk_err = true;
					break;
				}
				AccountKey ak{};
				ak.key_id = knode.id;
				memcpy(ak.model_key, mkey, 16u);
				for (size_t b = 0u; b < 16u; b++) {
					ak.credential[b] = static_cast<uint8_t>(mkey[b] ^ 0x30u);
				}
				secure_zero(mkey, sizeof(mkey));

				auto sit = seen_keys.find(knode.id);
				if (sit != seen_keys.end()) {
					out_result.keys[sit->second] = ak;
				} else {
					seen_keys[knode.id] = out_result.keys.size();
					out_result.keys.push_back(ak);
				}
				ak.clear();
			}
			if (walk_err) break;
		}
		if (walk_err) break;
		if (acct_user == 0u || out_result.keys.empty()) {
			set_err(err_out, "sidb: no type-110 account key found");
			break;
		}
		std::sort(out_result.keys.begin(), out_result.keys.end(),
		          [](const AccountKey &a, const AccountKey &b) { return a.key_id < b.key_id; });
		out_result.user_id = acct_user;
		ok = true;
	} while (false);

	secure_zero(body.data(), body.size());
	if (!ok) out_result.clear();
	return ok;
}

bool unwrap_keybag_to_keys(const uint8_t *keybag,
                           size_t keybag_len,
                           const uint8_t payload[kSessionPayloadBytes],
                           const uint8_t hw6[kHardwareBytes],
                           uint64_t dsid,
                           EnrollResult &out_result,
                           std::string *err_out) {
	out_result.clear();
	std::vector<uint8_t> sidb;
	if (!import_keybag(keybag, keybag_len, payload, hw6, dsid, sidb, err_out)) {
		return false;
	}
	bool ok = extract_sidb_keys(sidb.data(), sidb.size(), hw6, out_result, err_out);
	if (!sidb.empty()) secure_zero(sidb.data(), sidb.size());
	return ok;
}

}  // namespace rw_fp_enroll
