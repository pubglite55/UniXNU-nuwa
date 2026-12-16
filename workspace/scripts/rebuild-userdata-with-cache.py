# -*- coding: utf-8 -*-
"""Replace the OS window of the SHNGROOT userdata image with one that already carries the
dyld shared cache. The layout is reused from the currently flashed image, so only the OS bytes
and its manifest entry change."""
import hashlib, struct, sys, shutil

SRC = r"C:\Users\L1872\Desktop\nuwa ios\.tmp\userdata-root.img"
NEW_OS = r"C:\Users\L1872\Desktop\nuwa ios\.tmp\os-cache-raw.img"
OUT = r"C:\Users\L1872\Desktop\nuwa ios\.tmp\userdata-root-with-cache.img"
CHUNK = 8 << 20


def sha256_bytes(data):
    return hashlib.sha256(data).digest()


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(CHUNK), b""):
            digest.update(block)
    return digest.digest()


head = bytearray(open(SRC, "rb").read(4096))
assert head[:8] == b"SHNGROOT", "not a SHNGROOT image"
version, count = struct.unpack_from("<II", head, 8)
image_bytes = struct.unpack_from("<Q", head, 16)[0]
print(f"version={version} count={count} image_bytes={image_bytes}")

entries = []
for index in range(count):
    base = 0x18 + index * 128
    name = head[base:base + 32].split(b"\0")[0].decode()
    offset, size, block_size, flags = struct.unpack_from("<QQII", head, base + 32)
    digest = head[base + 32 + 8 + 8 + 4 + 4: base + 32 + 8 + 8 + 4 + 4 + 32]
    entries.append((name, base, offset, size, block_size, flags, digest))
    print(f"  {name}: offset={offset} size={size} block_size={block_size} flags={flags}")

os_entry = next((e for e in entries if e[0] == "OS"), None)
if os_entry is None:
    raise SystemExit("no OS window in the manifest")
_, os_base, os_offset, os_size, _, _, _ = os_entry
new_size = __import__("os").path.getsize(NEW_OS)
print(f"new OS image: {new_size} bytes (window holds {os_size})")
if new_size != os_size:
    raise SystemExit("the new OS image must be exactly the same size as the current window")

print("copying the current image ...")
shutil.copyfile(SRC, OUT)

new_digest = sha256_file(NEW_OS)
print("new OS sha256:", new_digest.hex())
with open(OUT, "r+b") as out:
    with open(NEW_OS, "rb") as src:
        out.seek(os_offset)
        while True:
            block = src.read(CHUNK)
            if not block:
                break
            out.write(block)
    out.seek(os_base + 32 + 8 + 8 + 4 + 4)
    out.write(new_digest)
    # manifest trailer: sha256 over the first 4064 bytes
    out.seek(0)
    head_block = bytearray(out.read(4096))
    head_block[4064:4096] = sha256_bytes(head_block[:4064])
    out.seek(0)
    out.write(head_block)
print("wrote", OUT)
