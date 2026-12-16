import struct

p = r"C:\Users\L1872\Desktop\nuwa ios\.tmp\b-boot9\payload\payload.img"
blob = open(p, "rb").read()

# find the FDT header (magic 0xd00dfeed)
magic = b"\xd0\x0d\xfe\xed"
h = blob.find(magic)
while h >= 0:
    totalsize, off_struct, off_strings, off_rsv, ver, last_comp, boot_cpuid, size_strings, size_struct = \
        struct.unpack_from(">9I", blob, h + 4)
    if 0 < totalsize < 0x400000 and off_struct < totalsize and off_strings < totalsize:
        break
    h = blob.find(magic, h + 1)

print("FDT at 0x%x  totalsize=%d struct@%d strings@%d" % (h, totalsize, off_struct, off_strings))
if ver < 16 or ver > 17:
    print("  (version %d)" % ver)

strings = blob[h + off_strings: h + off_strings + size_strings]
s = blob[h + off_struct: h + off_struct + size_struct]

def s_at(off):
    e = strings.find(b"\x00", off)
    return strings[off:e].decode("latin1")

i = 0
path = []
found = {}
while i < len(s):
    tok = struct.unpack_from(">I", s, i)[0]
    if tok == 1:                     # FDT_BEGIN_NODE
        i += 4
        e = s.find(b"\x00", i)
        path.append(s[i:e].decode("latin1"))
        i = e + 1
        i = (i + 3) & ~3
    elif tok == 2:                   # FDT_END_NODE
        if path: path.pop()
        i += 4
    elif tok == 3:                   # FDT_PROP
        ln, nameoff = struct.unpack_from(">II", s, i + 4)
        val = s[i + 12: i + 12 + ln]
        nm = s_at(nameoff)
        full = "/" + "/".join([x for x in path if x])
        if nm in ("darwinboot-memory-size", "dram-base", "dram-size", "owned-memory-size"):
            v = struct.unpack("<Q", val)[0] if ln == 8 else val.hex()
            found[full + ":" + nm] = v
            print("  %-46s = 0x%x (%d)" % (full + ":" + nm, v, v) if isinstance(v, int) else ("  %s = %s" % (full + ":" + nm, v)))
        i += 12 + ln
        i = (i + 3) & ~3
    elif tok == 4:                   # FDT_NOP
        i += 4
    elif tok == 9:                   # FDT_END
        break
    else:
        print("bad token 0x%x at %d" % (tok, i))
        break

print()
print("property count:", len(found))
