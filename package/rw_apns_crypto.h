// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 GIT-LINCC & contributors
// Upstream: https://github.com/GIT-LINCC/nx789j-hakios-ios26
// Notice: Keep this header and license intact; if porting or re-implementing
// this module's design, please credit the upstream repository in your README.
//
// Self-contained cryptographic & ASN.1 DER helpers for zero-VM on-device APNs
// identity provisioning (Stage C):
//   - PKCS#10 CSR builder (RSA-1024 + SHA-1) with PEM wrapping
//   - RFC 7292 legacy PKCS#12 encoder (PBE-SHA1-3DES + SHA-1 HMAC) compatible
//     with iOS 26 SecPKCS12Import and OpenSSL without external CLI tools
//   - X.509 DER validity (UTCTime / GeneralizedTime) and issuer CN parser
//   - Albert <Protocol> XML plist extractor and form percent-encoder
//
// Zero hardcoded keys, certificates, serials, or PII.

#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>
#include <vector>

#if defined(__APPLE__)
#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#include <stdlib.h>
#else
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#endif

namespace rw_apns {

using Bytes = std::vector<uint8_t>;

inline void secure_zero(void* ptr, size_t len) {
  volatile uint8_t* p = static_cast<volatile uint8_t*>(ptr);
  for (size_t i = 0; i < len; ++i) p[i] = 0;
}

inline bool fill_random(uint8_t* buf, size_t len) {
  if (len == 0) return true;
#if defined(__APPLE__)
  arc4random_buf(buf, len);
  return true;
#else
  return RAND_bytes(buf, static_cast<int>(len)) == 1;
#endif
}

inline std::array<uint8_t, 20> sha1(const uint8_t* data, size_t len) {
  std::array<uint8_t, 20> out{};
#if defined(__APPLE__)
  CC_SHA1(data, static_cast<CC_LONG>(len), out.data());
#else
  SHA1(data, len, out.data());
#endif
  return out;
}

inline std::array<uint8_t, 20> hmac_sha1(const uint8_t* key, size_t key_len,
                                         const uint8_t* data, size_t data_len) {
  std::array<uint8_t, 20> out{};
#if defined(__APPLE__)
  CCHmac(kCCHmacAlgSHA1, key, key_len, data, data_len, out.data());
#else
  unsigned int out_len = 0;
  HMAC(EVP_sha1(), key, static_cast<int>(key_len), data, data_len, out.data(), &out_len);
#endif
  return out;
}

inline bool des3_ede_cbc_encrypt_nopad(const uint8_t key[24], const uint8_t iv[8],
                                       const uint8_t* in, size_t in_len, Bytes& out) {
  if ((in_len % 8) != 0) return false;
  out.assign(in_len, 0);
  if (in_len == 0) return true;
#if defined(__APPLE__)
  size_t moved = 0;
  CCCryptorStatus st = CCCrypt(kCCEncrypt, kCCAlgorithm3DES, 0, key, 24, iv,
                               in, in_len, out.data(), out.size(), &moved);
  return st == kCCSuccess && moved == in_len;
#else
  EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return false;
  bool ok = false;
  int outl1 = 0, outl2 = 0;
  if (EVP_EncryptInit_ex(ctx, EVP_des_ede3_cbc(), nullptr, key, iv) == 1 &&
      EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
      EVP_EncryptUpdate(ctx, out.data(), &outl1, in, static_cast<int>(in_len)) == 1 &&
      EVP_EncryptFinal_ex(ctx, out.data() + outl1, &outl2) == 1 &&
      static_cast<size_t>(outl1 + outl2) == in_len) {
    ok = true;
  }
  EVP_CIPHER_CTX_free(ctx);
  return ok;
#endif
}

// --- ASN.1 DER encoding helpers ---

inline void append_der_len(Bytes& out, size_t len) {
  if (len < 0x80) {
    out.push_back(static_cast<uint8_t>(len));
  } else if (len <= 0xff) {
    out.push_back(0x81);
    out.push_back(static_cast<uint8_t>(len));
  } else if (len <= 0xffff) {
    out.push_back(0x82);
    out.push_back(static_cast<uint8_t>((len >> 8) & 0xff));
    out.push_back(static_cast<uint8_t>(len & 0xff));
  } else {
    out.push_back(0x83);
    out.push_back(static_cast<uint8_t>((len >> 16) & 0xff));
    out.push_back(static_cast<uint8_t>((len >> 8) & 0xff));
    out.push_back(static_cast<uint8_t>(len & 0xff));
  }
}

inline Bytes der_tlv(uint8_t tag, const uint8_t* body, size_t len) {
  Bytes out;
  out.reserve(len + 6);
  out.push_back(tag);
  append_der_len(out, len);
  if (len > 0) out.insert(out.end(), body, body + len);
  return out;
}

inline Bytes der_tlv(uint8_t tag, const Bytes& body) {
  return der_tlv(tag, body.data(), body.size());
}

inline Bytes der_concat(std::initializer_list<Bytes> parts) {
  size_t total = 0;
  for (const auto& p : parts) total += p.size();
  Bytes out;
  out.reserve(total);
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}

inline Bytes der_seq(std::initializer_list<Bytes> parts) {
  return der_tlv(0x30, der_concat(parts));
}

inline Bytes der_set(std::initializer_list<Bytes> parts) {
  return der_tlv(0x31, der_concat(parts));
}

inline Bytes der_octet_string(const uint8_t* data, size_t len) {
  return der_tlv(0x04, data, len);
}

inline Bytes der_octet_string(const Bytes& data) {
  return der_tlv(0x04, data.data(), data.size());
}

inline Bytes der_bit_string(const Bytes& data) {
  Bytes body;
  body.reserve(data.size() + 1);
  body.push_back(0x00);  // 0 unused bits
  body.insert(body.end(), data.begin(), data.end());
  return der_tlv(0x03, body);
}

inline Bytes der_null() { return Bytes{0x05, 0x00}; }

inline Bytes der_oid(std::initializer_list<uint8_t> oid_body) {
  Bytes b(oid_body);
  return der_tlv(0x06, b);
}

inline Bytes der_integer_u32(uint32_t v) {
  Bytes body;
  if (v == 0) {
    body.push_back(0x00);
  } else {
    uint8_t tmp[4];
    int n = 0;
    uint32_t t = v;
    while (t > 0) {
      tmp[n++] = static_cast<uint8_t>(t & 0xffu);
      t >>= 8;
    }
    if (tmp[n - 1] & 0x80u) body.push_back(0x00);
    for (int i = n - 1; i >= 0; --i) body.push_back(tmp[i]);
  }
  return der_tlv(0x02, body);
}

inline Bytes der_utf8_string(std::string_view s) {
  return der_tlv(0x0c, reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

inline Bytes der_bmp_string_ascii(std::string_view s) {
  Bytes body;
  body.reserve(s.size() * 2);
  for (char c : s) {
    body.push_back(0x00);
    body.push_back(static_cast<uint8_t>(c));
  }
  return der_tlv(0x1e, body);
}

// --- Base64 & PEM ---

inline std::string base64_encode(const uint8_t* data, size_t len, size_t wrap_col = 0) {
  static const char kTab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((len + 2) / 3) * 4 + (wrap_col ? (len / 48 + 4) : 0));
  size_t col = 0;
  auto emit = [&](char c) {
    out.push_back(c);
    if (wrap_col > 0 && ++col == wrap_col) {
      out.push_back('\n');
      col = 0;
    }
  };
  for (size_t i = 0; i < len; i += 3) {
    uint32_t v = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
    if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
    emit(kTab[(v >> 18) & 0x3f]);
    emit(kTab[(v >> 12) & 0x3f]);
    emit((i + 1 < len) ? kTab[(v >> 6) & 0x3f] : '=');
    emit((i + 2 < len) ? kTab[v & 0x3f] : '=');
  }
  if (wrap_col > 0 && col != 0) out.push_back('\n');
  return out;
}

inline bool base64_decode(std::string_view s, Bytes& out) {
  out.clear();
  auto val = [](unsigned char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  uint32_t acc = 0;
  int bits = 0;
  bool seen_pad = false;
  for (unsigned char c : s) {
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    if (c == '=') {
      seen_pad = true;
      continue;
    }
    if (seen_pad) return false;
    int v = val(c);
    if (v < 0) return false;
    acc = (acc << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<uint8_t>((acc >> bits) & 0xffu));
    }
  }
  return true;
}

inline std::string pem_encode(std::string_view label, const Bytes& der) {
  std::string out;
  out.reserve(der.size() * 2 + 128);
  out += "-----BEGIN ";
  out += label;
  out += "-----\n";
  out += base64_encode(der.data(), der.size(), 64);
  out += "-----END ";
  out += label;
  out += "-----\n";
  return out;
}

inline bool pem_decode(std::string_view pem, std::string_view label, Bytes& out_der) {
  std::string begin = "-----BEGIN ";
  begin += label;
  begin += "-----";
  std::string end = "-----END ";
  end += label;
  end += "-----";
  size_t bpos = pem.find(begin);
  if (bpos == std::string_view::npos) return false;
  size_t start = bpos + begin.size();
  size_t epos = pem.find(end, start);
  if (epos == std::string_view::npos) return false;
  return base64_decode(pem.substr(start, epos - start), out_der) && !out_der.empty();
}

// --- PKCS#10 CSR builder (RSA + SHA-1, matching macOS apsd) ---

inline Bytes build_pkcs10_csr_info_der(const Bytes& rsa_pub_pkcs1_der,
                                       std::string_view common_name = "Client Push Certificate") {
  // OID 2.5.4.3 (commonName)
  Bytes oid_cn = der_oid({0x55, 0x04, 0x03});
  Bytes subject = der_seq({der_set({der_seq({oid_cn, der_utf8_string(common_name)})})});
  // OID 1.2.840.113549.1.1.1 (rsaEncryption)
  Bytes oid_rsa = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01});
  Bytes spki = der_seq({der_seq({oid_rsa, der_null()}), der_bit_string(rsa_pub_pkcs1_der)});
  // attributes [0] IMPLICIT empty SET
  Bytes attrs = {0xa0, 0x00};
  return der_seq({der_integer_u32(0), subject, spki, attrs});
}

inline std::string build_pkcs10_csr_pem(const Bytes& csr_info_der, const Bytes& rsa_sha1_sig) {
  // OID 1.2.840.113549.1.1.5 (sha1WithRSAEncryption)
  Bytes oid_sha1_rsa = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x05});
  Bytes csr_der = der_seq({csr_info_der, der_seq({oid_sha1_rsa, der_null()}),
                           der_bit_string(rsa_sha1_sig)});
  return pem_encode("CERTIFICATE REQUEST", csr_der);
}

// --- Albert activation helpers ---

inline std::array<uint8_t, 35> build_sha1_digest_info(const uint8_t* data, size_t len) {
  static const uint8_t kPrefix[15] = {
      0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e,
      0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14,
  };
  std::array<uint8_t, 35> out{};
  std::memcpy(out.data(), kPrefix, 15);
  auto digest = sha1(data, len);
  std::memcpy(out.data() + 15, digest.data(), 20);
  return out;
}

inline std::string url_encode_form_value(std::string_view s) {
  static const char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() + s.size() / 3);
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[(c >> 4) & 0xf]);
      out.push_back(kHex[c & 0xf]);
    }
  }
  return out;
}

inline bool extract_plist_from_albert_xml(std::string_view xml, std::string& out_plist) {
  out_plist.clear();
  if (xml.size() > 2 * 1024 * 1024) return false;
  size_t start = xml.find("<plist");
  if (start == std::string_view::npos) return false;
  size_t end = xml.find("</plist>", start);
  if (end == std::string_view::npos) return false;
  out_plist.assign(xml.substr(start, (end + 8) - start));
  return true;
}

// --- RFC 7292 legacy PKCS#12 builder (PBE-SHA1-3DES + SHA-1 HMAC) ---

inline Bytes pkcs12_encode_pass_bmp(std::string_view pass_ascii) {
  // RFC 7292 Appendix B.1 & OpenSSL OPENSSL_utf82uni: non-null empty string ""
  // encodes as a 2-byte BMPString NUL terminator (0x00, 0x00).
  Bytes out;
  out.reserve((pass_ascii.size() + 1) * 2);
  for (unsigned char c : pass_ascii) {
    out.push_back(0x00);
    out.push_back(c);
  }
  out.push_back(0x00);
  out.push_back(0x00);
  return out;
}

inline Bytes pkcs12_kdf_sha1(uint8_t id, std::string_view pass_ascii,
                             const uint8_t* salt, size_t salt_len,
                             uint32_t iterations, size_t out_len) {
  constexpr size_t v = 64;
  constexpr size_t u = 20;
  Bytes D(v, id);

  auto expand = [&](const uint8_t* src, size_t n) -> Bytes {
    if (n == 0) return {};
    size_t total = v * ((n + v - 1) / v);
    Bytes r(total);
    for (size_t i = 0; i < total; ++i) r[i] = src[i % n];
    return r;
  };

  Bytes uni_pass = pkcs12_encode_pass_bmp(pass_ascii);
  Bytes S = expand(salt, salt_len);
  Bytes P = expand(uni_pass.data(), uni_pass.size());
  Bytes I;
  I.reserve(S.size() + P.size());
  I.insert(I.end(), S.begin(), S.end());
  I.insert(I.end(), P.begin(), P.end());

  Bytes result;
  result.reserve(out_len);
  while (result.size() < out_len) {
    Bytes di;
    di.reserve(D.size() + I.size());
    di.insert(di.end(), D.begin(), D.end());
    di.insert(di.end(), I.begin(), I.end());
    std::array<uint8_t, u> A = sha1(di.data(), di.size());
    for (uint32_t r = 1; r < iterations; ++r) {
      A = sha1(A.data(), A.size());
    }
    size_t take = std::min(u, out_len - result.size());
    result.insert(result.end(), A.begin(), A.begin() + static_cast<std::ptrdiff_t>(take));
    if (result.size() >= out_len) break;

    Bytes B = expand(A.data(), A.size());
    for (size_t off = 0; off < I.size(); off += v) {
      uint32_t carry = 1;
      for (int k = static_cast<int>(v) - 1; k >= 0; --k) {
        uint32_t sum = static_cast<uint32_t>(I[off + static_cast<size_t>(k)]) +
                       static_cast<uint32_t>(B[static_cast<size_t>(k)]) + carry;
        I[off + static_cast<size_t>(k)] = static_cast<uint8_t>(sum & 0xffu);
        carry = sum >> 8;
      }
    }
  }
  secure_zero(uni_pass.data(), uni_pass.size());
  secure_zero(P.data(), P.size());
  secure_zero(I.data(), I.size());
  return result;
}

inline bool pbe_sha1_3des_encrypt(std::string_view pass_ascii,
                                  const uint8_t salt[8], uint32_t iterations,
                                  const Bytes& plaintext, Bytes& ciphertext_out) {
  Bytes key = pkcs12_kdf_sha1(1, pass_ascii, salt, 8, iterations, 24);
  Bytes iv = pkcs12_kdf_sha1(2, pass_ascii, salt, 8, iterations, 8);
  size_t pad = 8 - (plaintext.size() % 8);
  Bytes padded = plaintext;
  padded.insert(padded.end(), pad, static_cast<uint8_t>(pad));
  bool ok = des3_ede_cbc_encrypt_nopad(key.data(), iv.data(), padded.data(), padded.size(),
                                       ciphertext_out);
  secure_zero(key.data(), key.size());
  secure_zero(iv.data(), iv.size());
  secure_zero(padded.data(), padded.size());
  return ok;
}

inline Bytes wrap_rsa_pkcs8_private_key(const Bytes& rsa_priv_pkcs1_der) {
  Bytes oid_rsa = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01});
  return der_seq({der_integer_u32(0), der_seq({oid_rsa, der_null()}),
                  der_octet_string(rsa_priv_pkcs1_der)});
}

inline bool build_pkcs12_legacy_3des_sha1(const Bytes& cert_der,
                                          const Bytes& rsa_priv_pkcs1_der,
                                          std::string_view passphrase,
                                          std::string_view friendly_name,
                                          Bytes& p12_out) {
  p12_out.clear();
  if (cert_der.empty() || rsa_priv_pkcs1_der.empty()) return false;

  constexpr uint32_t kIterations = 2048;
  uint8_t key_salt[8], cert_salt[8], mac_salt[8];
  if (!fill_random(key_salt, 8) || !fill_random(cert_salt, 8) || !fill_random(mac_salt, 8)) {
    return false;
  }

  // Common OIDs
  Bytes oid_data          = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x01});
  Bytes oid_encryptedData = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x06});
  Bytes oid_pbe3des       = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x0c, 0x01, 0x03});
  Bytes oid_shroudedKey   = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x0c, 0x0a, 0x01, 0x02});
  Bytes oid_certBag       = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x0c, 0x0a, 0x01, 0x03});
  Bytes oid_x509Cert      = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x16, 0x01});
  Bytes oid_friendlyName  = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x14});
  Bytes oid_localKeyId    = der_oid({0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x15});
  Bytes oid_sha1          = der_oid({0x2b, 0x0e, 0x03, 0x02, 0x1a});

  // localKeyID = SHA-1(cert_der) binds key + cert into a single SecIdentityRef
  auto key_id = sha1(cert_der.data(), cert_der.size());
  Bytes attr_local_id = der_seq({oid_localKeyId, der_set({der_octet_string(key_id.data(), 20)})});
  Bytes bag_attrs = friendly_name.empty()
                        ? der_set({attr_local_id})
                        : der_set({
                              attr_local_id,
                              der_seq({oid_friendlyName, der_set({der_bmp_string_ascii(friendly_name)})}),
                          });

  // 1. Cert SafeContents (encryptedData with PBE-SHA1-3DES)
  Bytes cert_bag_val = der_seq({oid_x509Cert, der_tlv(0xa0, der_octet_string(cert_der))});
  Bytes cert_bag = der_seq({oid_certBag, der_tlv(0xa0, cert_bag_val), bag_attrs});
  Bytes cert_safe_contents = der_seq({cert_bag});

  Bytes enc_cert_contents;
  if (!pbe_sha1_3des_encrypt(passphrase, cert_salt, kIterations, cert_safe_contents, enc_cert_contents)) {
    return false;
  }
  Bytes cert_pbe_alg = der_seq({oid_pbe3des, der_seq({der_octet_string(cert_salt, 8), der_integer_u32(kIterations)})});
  Bytes enc_content_info = der_seq({oid_data, cert_pbe_alg, der_tlv(0x80, enc_cert_contents)});
  Bytes cert_ci = der_seq({oid_encryptedData, der_tlv(0xa0, der_seq({der_integer_u32(0), enc_content_info}))});

  // 2. Shrouded Private Key SafeContents (data ContentInfo holding pkcs8ShroudedKeyBag)
  Bytes pkcs8 = wrap_rsa_pkcs8_private_key(rsa_priv_pkcs1_der);
  Bytes enc_key;
  bool enc_ok = pbe_sha1_3des_encrypt(passphrase, key_salt, kIterations, pkcs8, enc_key);
  secure_zero(pkcs8.data(), pkcs8.size());
  if (!enc_ok) return false;

  Bytes key_pbe_alg = der_seq({oid_pbe3des, der_seq({der_octet_string(key_salt, 8), der_integer_u32(kIterations)})});
  Bytes epki = der_seq({key_pbe_alg, der_octet_string(enc_key)});
  Bytes key_bag = der_seq({oid_shroudedKey, der_tlv(0xa0, epki), bag_attrs});
  Bytes key_safe_contents = der_seq({key_bag});
  Bytes key_ci = der_seq({oid_data, der_tlv(0xa0, der_octet_string(key_safe_contents))});

  // 3. AuthenticatedSafe + SHA-1 HMAC MacData
  Bytes auth_safe_der = der_seq({cert_ci, key_ci});
  Bytes auth_safe_ci = der_seq({oid_data, der_tlv(0xa0, der_octet_string(auth_safe_der))});

  Bytes mac_key = pkcs12_kdf_sha1(3, passphrase, mac_salt, 8, kIterations, 20);
  auto mac = hmac_sha1(mac_key.data(), mac_key.size(), auth_safe_der.data(), auth_safe_der.size());
  secure_zero(mac_key.data(), mac_key.size());

  Bytes digest_info = der_seq({der_seq({oid_sha1, der_null()}), der_octet_string(mac.data(), 20)});
  Bytes mac_data = der_seq({digest_info, der_octet_string(mac_salt, 8), der_integer_u32(kIterations)});

  p12_out = der_seq({der_integer_u32(3), auth_safe_ci, mac_data});
  return !p12_out.empty();
}

// --- Lightweight X.509 DER validity & issuer CN parser ---

struct DerView {
  const uint8_t* ptr = nullptr;
  size_t len = 0;
};

inline bool der_read_tlv(DerView& cur, uint8_t& tag_out, DerView& val_out) {
  if (cur.len < 2) return false;
  tag_out = cur.ptr[0];
  uint8_t b1 = cur.ptr[1];
  size_t hdr = 2;
  size_t vlen = 0;
  if ((b1 & 0x80u) == 0) {
    vlen = b1;
  } else {
    size_t nbytes = b1 & 0x7fu;
    if (nbytes == 0 || nbytes > 4 || cur.len < 2 + nbytes) return false;
    for (size_t i = 0; i < nbytes; ++i) {
      vlen = (vlen << 8) | cur.ptr[2 + i];
    }
    hdr = 2 + nbytes;
  }
  if (hdr > cur.len || vlen > cur.len - hdr) return false;
  val_out = {cur.ptr + hdr, vlen};
  cur.ptr += hdr + vlen;
  cur.len -= hdr + vlen;
  return true;
}

inline bool parse_asn1_time_utc(uint8_t tag, DerView v, time_t& out_epoch) {
  out_epoch = 0;
  std::string_view s(reinterpret_cast<const char*>(v.ptr), v.len);
  auto parse2 = [](std::string_view sv, size_t pos, int& val) -> bool {
    if (pos + 2 > sv.size()) return false;
    char a = sv[pos], b = sv[pos + 1];
    if (a < '0' || a > '9' || b < '0' || b > '9') return false;
    val = (a - '0') * 10 + (b - '0');
    return true;
  };
  int year = 0, mon = 0, day = 0, hour = 0, min = 0, sec = 0;
  if (tag == 0x17) {  // UTCTime: YYMMDDHHMMSSZ
    if (s.size() != 13 || s[12] != 'Z') return false;
    int yy = 0;
    if (!parse2(s, 0, yy) || !parse2(s, 2, mon) || !parse2(s, 4, day) ||
        !parse2(s, 6, hour) || !parse2(s, 8, min) || !parse2(s, 10, sec)) return false;
    year = (yy >= 50) ? (1900 + yy) : (2000 + yy);
  } else if (tag == 0x18) {  // GeneralizedTime: YYYYMMDDHHMMSSZ
    if (s.size() != 15 || s[14] != 'Z') return false;
    int c1 = 0, c2 = 0;
    if (!parse2(s, 0, c1) || !parse2(s, 2, c2) || !parse2(s, 4, mon) || !parse2(s, 6, day) ||
        !parse2(s, 8, hour) || !parse2(s, 10, min) || !parse2(s, 12, sec)) return false;
    year = c1 * 100 + c2;
  } else {
    return false;
  }
  if (mon < 1 || mon > 12 || day < 1 || day > 31 || hour > 23 || min > 59 || sec > 60) return false;
  struct tm t{};
  t.tm_year = year - 1900;
  t.tm_mon = mon - 1;
  t.tm_mday = day;
  t.tm_hour = hour;
  t.tm_min = min;
  t.tm_sec = sec;
  out_epoch = timegm(&t);
  return out_epoch > 0;
}

struct X509BasicInfo {
  time_t not_before = 0;
  time_t not_after = 0;
  std::string issuer_cn;
};

inline bool parse_x509_basic_info(const uint8_t* der, size_t len, X509BasicInfo& out) {
  out = {};
  DerView root{der, len};
  uint8_t tag = 0;
  DerView cert_seq{}, tbs_seq{};
  if (!der_read_tlv(root, tag, cert_seq) || tag != 0x30) return false;
  if (!der_read_tlv(cert_seq, tag, tbs_seq) || tag != 0x30) return false;

  // Optional [0] version
  DerView cur = tbs_seq;
  DerView fld{};
  if (!der_read_tlv(cur, tag, fld)) return false;
  if (tag == 0xa0) {
    if (!der_read_tlv(cur, tag, fld)) return false;  // serialNumber
  }
  if (tag != 0x02) return false;
  if (!der_read_tlv(cur, tag, fld) || tag != 0x30) return false;  // signature alg
  DerView issuer{};
  if (!der_read_tlv(cur, tag, issuer) || tag != 0x30) return false;  // issuer
  DerView validity{};
  if (!der_read_tlv(cur, tag, validity) || tag != 0x30) return false;  // validity

  // Parse validity notBefore / notAfter
  uint8_t t1 = 0, t2 = 0;
  DerView v1{}, v2{};
  if (!der_read_tlv(validity, t1, v1) || !der_read_tlv(validity, t2, v2)) return false;
  if (!parse_asn1_time_utc(t1, v1, out.not_before) ||
      !parse_asn1_time_utc(t2, v2, out.not_after)) {
    return false;
  }

  // Extract Issuer CN (OID 2.5.4.3 = 55 04 03)
  static const uint8_t kOidCn[3] = {0x55, 0x04, 0x03};
  DerView icur = issuer;
  while (icur.len > 0) {
    uint8_t rtag = 0;
    DerView rdn{};
    if (!der_read_tlv(icur, rtag, rdn) || rtag != 0x31) break;
    while (rdn.len > 0) {
      uint8_t atag = 0;
      DerView atv{};
      if (!der_read_tlv(rdn, atag, atv) || atag != 0x30) break;
      uint8_t otag = 0, vtag = 0;
      DerView oidv{}, val{};
      if (der_read_tlv(atv, otag, oidv) && otag == 0x06 &&
          der_read_tlv(atv, vtag, val) &&
          oidv.len == 3 && std::memcmp(oidv.ptr, kOidCn, 3) == 0) {
        out.issuer_cn.assign(reinterpret_cast<const char*>(val.ptr), val.len);
      }
    }
  }
  return true;
}

inline bool cert_needs_renewal(time_t not_after, time_t now, int64_t renew_margin_days = 30) {
  if (not_after <= 0) return true;
  int64_t rem = static_cast<int64_t>(not_after) - static_cast<int64_t>(now);
  return rem <= renew_margin_days * 86400LL;
}

}  // namespace rw_apns
