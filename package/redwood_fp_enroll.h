// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 GIT-LINCC & contributors
// Upstream: https://github.com/GIT-LINCC/nx789j-hakios-ios26
// Notice: Keep this header and license intact; if porting or re-implementing
// this module's design, please credit the upstream repository in your README.
//
// Pure-C++20 zero-VM FairPlay machine-authorization kbsync, keybag unwrap, and
// SC Info.sidb account key extraction. Algorithm & protocol tables adapted from
// hyperion-cs/appleseum (Apache-2.0, commit 9122070).

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rw_fp_enroll {

static constexpr size_t kStoreKbsyncBytes = 212u;
static constexpr size_t kSessionPayloadBytes = 52u;
static constexpr size_t kHardwareBytes = 6u;
static constexpr size_t kModelKeyBytes = 16u;

struct AccountKey {
	uint32_t key_id = 0u;
	uint8_t model_key[kModelKeyBytes] = {};   // Raw AES-128 FairPlay model key
	uint8_t credential[kModelKeyBytes] = {};  // model_key ^ 0x30 (NX789J .cred format)
	void clear();
};

struct EnrollResult {
	uint32_t user_id = 0u;
	std::vector<AccountKey> keys;
	void clear();
};

// Securely zero memory (cannot be optimized away).
void secure_zero(void *ptr, size_t len);

// 1. Derive type-2 Store machine-authorization kbsync (212 bytes) and its paired
//    52-byte random session payload bound to (hw6, dsid).
bool derive_machine_authorize(const uint8_t hw6[kHardwareBytes],
                              uint64_t dsid,
                              uint8_t out_kbsync[kStoreKbsyncBytes],
                              uint8_t out_payload[kSessionPayloadBytes],
                              std::string *err_out = nullptr);

// 2. Decrypt and HMAC-SHA1 authenticate Apple's Store keybag response into a raw
//    0x0007000b SC Info.sidb container.
bool import_keybag(const uint8_t *keybag,
                   size_t keybag_len,
                   const uint8_t payload[kSessionPayloadBytes],
                   const uint8_t hw6[kHardwareBytes],
                   uint64_t dsid,
                   std::vector<uint8_t> &out_sidb,
                   std::string *err_out = nullptr);

// 3. Authenticate and decode a raw 0x0007000b SC Info.sidb container and recover
//    all type-110 (key_id, model_key, credential) entries sorted by key_id.
bool extract_sidb_keys(const uint8_t *sidb,
                       size_t sidb_len,
                       const uint8_t hw6[kHardwareBytes],
                       EnrollResult &out_result,
                       std::string *err_out = nullptr);

// 4. End-to-end helper: unwrap keybag -> authenticate SIDB -> recover account keys.
//    All intermediate plaintext / SIDB buffers are securely zeroed before return.
bool unwrap_keybag_to_keys(const uint8_t *keybag,
                           size_t keybag_len,
                           const uint8_t payload[kSessionPayloadBytes],
                           const uint8_t hw6[kHardwareBytes],
                           uint64_t dsid,
                           EnrollResult &out_result,
                           std::string *err_out = nullptr);

// Internal primitives exposed for golden-vector host regression tests.
namespace detail {

bool derive_hardware_seed(const uint8_t payload[kSessionPayloadBytes],
                          const uint8_t hw6[kHardwareBytes],
                          uint8_t out16[16]);

bool derive_keybag_seed(const uint8_t payload[kSessionPayloadBytes],
                        const uint8_t hw6[kHardwareBytes],
                        uint64_t dsid,
                        uint8_t out16[16]);

bool derive_keybag_session_key(const uint8_t seed[16], uint8_t out16[16]);

bool decrypt_keybag_body(const uint8_t session_key[16],
                         const uint8_t *ct,
                         size_t ct_len,
                         std::vector<uint8_t> &out_pt);

bool kbsync_derive_body_key(const uint8_t hw6[kHardwareBytes],
                            const uint8_t nonce[12],
                            uint64_t dsid,
                            uint8_t out16[16]);

bool kbsync_verify_packet(const uint8_t *pkt,
                          size_t pkt_len,
                          const uint8_t hw6[kHardwareBytes],
                          uint64_t dsid,
                          std::vector<uint8_t> *out_cleartext = nullptr);

bool sidb_class_key(const uint8_t hw6[kHardwareBytes],
                    uint32_t user,
                    uint32_t key_id,
                    uint8_t out16[16]);

bool sidb_tag_codes(const uint8_t hw6[kHardwareBytes], uint32_t out_codes[44]);

int sidb_root_cursor(const uint8_t hw6[kHardwareBytes]);

bool sidb_derive_outer(const uint8_t *container,
                       size_t container_len,
                       const uint8_t hw6[kHardwareBytes],
                       std::vector<uint8_t> &out_source,
                       int *out_codec_bytes,
                       int *out_selected_slot,
                       std::string *err_out = nullptr);

bool sidb_decode_with_source(const uint8_t *container,
                             size_t container_len,
                             const uint8_t *source,
                             size_t source_len,
                             int codec_bytes,
                             int selected_slot,
                             std::vector<uint8_t> &out_body,
                             std::string *err_out = nullptr);

}  // namespace detail

}  // namespace rw_fp_enroll
