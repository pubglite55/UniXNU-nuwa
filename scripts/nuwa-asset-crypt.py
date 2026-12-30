#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Authenticated symmetric encryption/decryption for release asset archives using Python stdlib only."""
import argparse
import hashlib
import hmac
import os
import secrets
import struct
import sys
from pathlib import Path

MAGIC = b'NUWAENC1'
SALT_LEN = 16
NONCE_LEN = 16
TAG_LEN = 32
PBKDF2_ITERS = 200_000
CHUNK_SIZE = 65536


def derive_keys(passphrase: str, salt: bytes) -> tuple[bytes, bytes]:
    material = hashlib.pbkdf2_hmac('sha256', passphrase.encode('utf-8'), salt, PBKDF2_ITERS, dklen=64)
    return material[:32], material[32:]


def xor_stream(enc_key: bytes, nonce: bytes, data: bytes) -> bytes:
    out = bytearray(len(data))
    counter = 0
    pos = 0
    total = len(data)
    while pos < total:
        end = min(pos + CHUNK_SIZE, total)
        need = end - pos
        blocks = (need + 31) // 32
        ks = bytearray(blocks * 32)
        for i in range(blocks):
            ks[i * 32:(i + 1) * 32] = hashlib.sha256(enc_key + nonce + struct.pack('>Q', counter)).digest()
            counter += 1
        chunk = data[pos:end]
        key_slice = bytes(ks[:need])
        xored = int.from_bytes(chunk, 'big') ^ int.from_bytes(key_slice, 'big')
        out[pos:end] = xored.to_bytes(need, 'big')
        pos = end
    return bytes(out)


def encrypt_file(src: Path, dst: Path, passphrase: str) -> None:
    plaintext = src.read_bytes()
    salt = secrets.token_bytes(SALT_LEN)
    nonce = secrets.token_bytes(NONCE_LEN)
    enc_key, mac_key = derive_keys(passphrase, salt)
    ciphertext = xor_stream(enc_key, nonce, plaintext)
    header = MAGIC + salt + nonce
    tag = hmac.new(mac_key, header + ciphertext, hashlib.sha256).digest()
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(header + ciphertext + tag)


def decrypt_file(src: Path, dst: Path, passphrase: str) -> None:
    blob = src.read_bytes()
    min_len = len(MAGIC) + SALT_LEN + NONCE_LEN + TAG_LEN
    if len(blob) < min_len or blob[:len(MAGIC)] != MAGIC:
        raise SystemExit(f'Invalid encrypted asset format: {src}')
    salt_start = len(MAGIC)
    nonce_start = salt_start + SALT_LEN
    body_start = nonce_start + NONCE_LEN
    salt = blob[salt_start:nonce_start]
    nonce = blob[nonce_start:body_start]
    ciphertext = blob[body_start:-TAG_LEN]
    expected_tag = blob[-TAG_LEN:]
    enc_key, mac_key = derive_keys(passphrase, salt)
    actual_tag = hmac.new(mac_key, blob[:-TAG_LEN], hashlib.sha256).digest()
    if not hmac.compare_digest(actual_tag, expected_tag):
        raise SystemExit('Encrypted asset authentication failed (wrong key or corrupted file)')
    plaintext = xor_stream(enc_key, nonce, ciphertext)
    dst.parent.mkdir(parents=True, exist_ok=True)
    dst.write_bytes(plaintext)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode', choices=('encrypt', 'decrypt'))
    parser.add_argument('--input', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--key-env', default='FP_ENGINES_KEY')
    args = parser.parse_args()

    passphrase = os.environ.get(args.key_env, '').strip()
    if not passphrase:
        raise SystemExit(f'Missing passphrase in environment variable {args.key_env}')
    if args.mode == 'encrypt':
        encrypt_file(args.input, args.output, passphrase)
    else:
        decrypt_file(args.input, args.output, passphrase)
    return 0


if __name__ == '__main__':
    sys.exit(main())
