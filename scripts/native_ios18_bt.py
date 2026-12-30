#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Version-locked native iOS 18.6.2 (22G100, D64AP) Bluetooth routing and capability adapter.

Targets the original arm64e bluetoothd from iPhone14,3 22G100 without touching
any Apple binaries in source control. All addresses, USERLAND24 PAC slots, and
expected instruction bytes match the verified 22G100 layout.
"""
import hashlib
import struct
import uuid
from pathlib import Path

ORIGINAL_SHA256 = '646fb2538d86acbf8cf00e97e5093ecf39a55443d2984934a851edfcd675cc55'
ORIGINAL_UUID = '66A04CDE-599C-318C-AE20-804E2538F386'
ORIGINAL_UUID_BYTES = (
    0x66, 0xa0, 0x4c, 0xde, 0x59, 0x9c, 0x31, 0x8c,
    0xae, 0x20, 0x80, 0x4e, 0x25, 0x38, 0xf3, 0x86,
)
ORIGINAL_BYTES = 11052448
BASE = 0x100000000
CAVE = 0x1009d3840
CAVE_END = 0x1009d4000
DESCRIPTORS = 0x100a3c578
DESCRIPTOR_COUNT = 0x111
DESCRIPTOR_BYTES = 24
SUPPORT_TABLE = 0x100a5f498
SUPPORT_BYTES = 64
LE_FEATURES = 0x100a5f424
FACTORIES = (0x1003aa0a8, 0x1003ab584, 0x1003ab5cc)
CONTROLLER_THUNK = 0x100352210
CONTROLLER_INIT = 0x1003515dc
VIRTUAL_MACHINE_CHECK = 0x10041ba5c
UNKNOWN_PRODUCT_CHECK = 0x1003ab840
HOST_BUFFER_STATUS = 0x1001d9630
HOST_FLOW_UNSUPPORTED = 0x1001d9668
ERRONEOUS_STATUS = 0x1001d9724
ADDRESS_REFRESH = 0x100268058
ADDRESS_REFRESH_TARGET = 0x1002670d4
ADV_ADDRESS_CACHED = 0x10024d688
ADDRESS_FALLBACK = 0x1002683d4
ADDRESS_FINISH = 0x10026825c
ADDRESS_RETURN = 0x100268270
COMMAND_SUBMIT = 0x100031fb8
SET_RANDOM_ADDRESS = 0xa5
REGISTER = 0x100239610
REGISTER_CONTINUE = 0x100239620
REGISTERED_CHIP = 0x100a3dfdc
REGISTERED_CONTEXT = 0x100a4a7c0
VENDOR_INIT = 0x1002394b8
VENDOR_INIT_SITE = 0x1002394d8
VENDOR_INIT_CONTINUE = 0x1002394dc
VENDOR_EPILOGUE = 0x1002395e8
VENDOR_CHIP = 0x100a49d60
VENDOR_OPS = 0x100a49e70
VENDOR_OPS_BYTES = 0x948
VENDOR_HOOKS = (0x100a49690, 0x100a496b8, 0x100a49340, 0x100a4a7b8)
VENDOR_OPCODES = 0x100a49e68
CALLBACKS = (
    (0x10023980c, 0x100239830, 0x100239918, 0x100a4a7e8),
    (0x100239934, 0x100239958, 0x1002399fc, 0x100a4a960),
)
OPTIONAL_STEP = 0x1001d89d4
CHAIN_NEXT = 0x1002997d0
CHAIN_FAIL = 0x100299854
CHAIN_CONTEXT = 0x100a492d8
MODEL_GETTER = 0x100007fd4
CONFIG_GETTER = 0x100007f9c
MODEL_VTABLE = 0x1009e6db0
MODEL_CAPABILITIES = {
    'ext_adv': 0x7c0,
    'periodic_adv': 0x7c8,
    'periodic_sync': 0x7d0,
    'past_sender': 0x7d8,
    'past_recipient': 0x7e0,
    'ext_scan': 0x848,
    'enhanced_connection': 0x850,
    'spec_adv': 0x860,
    'coded_phy': 0x900,
    'phy_2m': 0x910,
    'adv_sets': 0xd50,
}
MODEL_CAPABILITY_DIVERSITY = {
    'ext_adv': 0x72f9,
    'periodic_adv': 0xe7eb,
    'periodic_sync': 0xf53c,
    'past_sender': 0xc042,
    'past_recipient': 0x0fd9,
    'ext_scan': 0x5842,
    'enhanced_connection': 0x8b17,
    'spec_adv': 0x84f5,
    'coded_phy': 0x8393,
    'phy_2m': 0x163c,
    'adv_sets': 0x74ff,
}
H4_PRESTOP = 0x1001b29f4
ROOT_KEY_STORE_CHECK = 0x100711c10
ROOT_KEY_FAILURE = 0x100711cec
ROOT_KEY_LOAD_RESULT = 0x100711da4
ROOT_KEY_READS = (
    0x100711700, 0x1007117c4, 0x100711884, 0x1007118d4, 0x100711960, 0x100711c44,
)
ROOT_KEY_WRITES = (
    0x100711770, 0x100711830, 0x100711994, 0x100711a6c,
    0x100711ab0, 0x100711b58, 0x100711be0, 0x100711cbc,
)
TRANSPORT = 0x100a3c4e8
H4_TABLE = 0x100a3bd40
NATIVE_STATE = 0x100a63f80
NATIVE_STATE_BYTES = 128
NATIVE_DYLIB = b'/usr/lib/QcaBTType0.dylib'
FEATURE_CALLBACKS = (
    # Single legacy LE feature callback on 22G100 (no kind=1 callback exists).
    (0, 0x1001d8f44, 0x1001d9040, 0x1001d9050, 1, 0xd10143ff),
)
ADV_START = 0x10067e260
ADV_START_DISPLACED = 0xd101c3ff  # sub sp, sp, #0x70
ADV_MODE = 0x88
ADV_CAPACITY = 5  # 0x100a4eb8d..0x100a4ebb0: five 7-byte records (35 bytes)
CAP_OFFSETS = {
    name: 16 + index
    for index, name in enumerate(MODEL_CAPABILITIES)
    if name != 'adv_sets'
}
CAP_OFFSETS['adv_sets'] = 28
ADVANCE = 0x1001d607c
LEGACY_STEP = 0x10088e496
NATIVE_BINDINGS = {
    'STATE': NATIVE_STATE,
    'STATE_BYTES': NATIVE_STATE_BYTES,
    'DESCRIPTORS': DESCRIPTORS,
    'DESCRIPTOR_COUNT': DESCRIPTOR_COUNT,
    'SUPPORT_TABLE': SUPPORT_TABLE,
    'SUPPORT_BYTES': SUPPORT_BYTES,
    'LE_FEATURES': LE_FEATURES,
    'SUBMIT': COMMAND_SUBMIT,
    'ADVANCE': ADVANCE,
    'CHAIN_FAIL': CHAIN_FAIL,
    'CHAIN_CONTEXT': CHAIN_CONTEXT,
    'INIT_SUBMIT_FLAG': 0x100a5f47c,
    'MODEL': MODEL_GETTER,
    'SET_EXT_ADV': 0x10024b7f8,
    'SET_SPEC_ADV': 0x10024b7ec,
    'SET_ADV_HANDLES': 0x10024b814,
    'SET_ENH_CONNECTION': 0x10025c8cc,
    'SET_EXT_SCAN': 0x1002706f0,
    'SET_EXT_SCAN_HCI': 0x10027068c,
    'SET_CODED_SCAN': 0x1002707cc,
    'SET_PERIODIC_ADV': 0x10024ce04,
    'SET_PERIODIC_SYNC': 0x100150ac8,
    'CACHE_EXT_ADV': 0x100a57068,
    'CACHE_EXT_SCAN': 0x100a57058,
    'CACHE_SPEC_ADV': 0x100a571d0,
    'CACHE_ENH_CONNECTION': 0x100a571e0,
    'CACHE_PERIODIC_ADV': 0x100a57078,
    'CACHE_PERIODIC_SYNC': 0x100a57088,
    'CACHE_PAST_SEND': 0x100a57098,
    'CACHE_PAST_RECV': 0x100a570a8,
    'CACHE_CODED_PHY': 0x100a57188,
    'CACHE_PHY_2M': 0x100a3e518,
    'LEGACY_STEP': LEGACY_STEP,
    'ALL_STEP': LEGACY_STEP,
    'MODEL_MULTIPLE_ADV': 0xa0,
    'ADV_MODE': ADV_MODE,
    'ADV_CAPACITY': ADV_CAPACITY,
    'ID_ADV_SETS': 0xd1,
}
BZERO = 0x1007cc360
PACIBSP = 0xd503237f
AUTIBSP = 0xd50323ff
BTI_C = 0xd503245f
NOP = 0xd503201f
RET = 0xd65f03c0
RETAB = 0xd65f0fff


def relative(pc, target, bits):
    delta = target - pc
    if delta % 4 or not -(1 << (bits + 1)) <= delta < (1 << (bits + 1)):
        raise ValueError(f'branch outside aligned range: {pc:#x} -> {target:#x}')
    return (delta // 4) & ((1 << bits) - 1)


def branch(pc, target, link=False):
    return (0x94000000 if link else 0x14000000) | relative(pc, target, 26)


def cbnz(pc, reg, target):
    return 0x35000000 | (relative(pc, target, 19) << 5) | reg


def cbz(pc, reg, target):
    return 0x34000000 | (relative(pc, target, 19) << 5) | reg


def adrp(pc, reg, target):
    pages = ((target & ~4095) - (pc & ~4095)) >> 12
    if not -(1 << 20) <= pages < (1 << 20):
        raise ValueError('ADRP outside range')
    pages &= (1 << 21) - 1
    return 0x90000000 | ((pages & 3) << 29) | ((pages >> 2) << 5) | reg


def add(reg, source, value):
    if not 0 <= value < 4096:
        raise ValueError('ADD immediate outside range')
    return 0x91000000 | (value << 10) | (source << 5) | reg


def memory(op, reg, base, offset, scale):
    if offset % scale or not 0 <= offset // scale < 4096:
        raise ValueError('load/store offset outside range')
    return op | ((offset // scale) << 10) | (base << 5) | reg


def mov_w(reg, value):
    if not 0 <= value <= 65535:
        raise ValueError('MOV immediate outside range')
    return 0x52800000 | (value << 5) | reg


class MachOImage:
    """Minimal thin 64-bit Mach-O parser matching QcaBluetooth's inspect-ios.py."""

    def __init__(self, path):
        self.data = Path(path).read_bytes()
        d = self.data
        if len(d) < 32 or d[:4] != b'\xcf\xfa\xed\xfe':
            raise ValueError('requires a thin 64-bit Mach-O')
        _, self.cpu, self.subtype, kind, count, size, _, _ = struct.unpack_from('<8I', d)
        if kind != 2:
            raise ValueError('requires an MH_EXECUTE image')
        self.load_commands_end = 32 + size
        if self.load_commands_end > len(d):
            raise ValueError('load commands extend beyond image')
        self.segments = []
        self.sections = []
        self.uuid = None
        self.stubs = {}
        at = 32
        symtab = None
        indirect = None
        for _ in range(count):
            if at + 8 > self.load_commands_end:
                raise ValueError('truncated load command')
            cmd, cmdsize = struct.unpack_from('<II', d, at)
            if cmdsize < 8 or at + cmdsize > self.load_commands_end:
                raise ValueError('invalid load command size')
            if cmd == 0x19:
                name, va, vs, off, fs, _, _, nsects, _ = struct.unpack_from('<16sQQQQIIII', d, at + 8)
                self.segments.append((name.rstrip(b'\0').decode(), va, vs, off, fs))
                for i in range(nsects):
                    sname, seg, addr, nbytes, offset = struct.unpack_from('<16s16sQQI', d, at + 72 + i * 80)
                    flags, r1, r2 = struct.unpack_from('<III', d, at + 72 + i * 80 + 64)
                    self.sections.append(dict(
                        name=sname.rstrip(b'\0').decode(),
                        segment=seg.rstrip(b'\0').decode(),
                        address=addr,
                        size=nbytes,
                        offset=offset,
                        flags=flags,
                        reserved1=r1,
                        reserved2=r2,
                    ))
            elif cmd == 0x1b:
                if cmdsize != 24 or self.uuid is not None:
                    raise ValueError('invalid or duplicate LC_UUID')
                self.uuid = str(uuid.UUID(bytes=d[at + 8:at + 24])).upper()
            elif cmd == 2:
                symtab = struct.unpack_from('<4I', d, at + 8)
            elif cmd == 0xb:
                indirect = struct.unpack_from('<II', d, at + 56)
            at += cmdsize
        if at != self.load_commands_end:
            raise ValueError('load command count/size mismatch')
        self.base = next(v for name, v, _, _, _ in self.segments if name == '__TEXT')
        if symtab and indirect:
            symoff, nsyms, stroff, strsize = symtab
            inoff, incount = indirect
            for s in self.sections:
                if (s['flags'] & 255) != 8 or not s['reserved2']:
                    continue
                for i in range(s['size'] // s['reserved2']):
                    index = s['reserved1'] + i
                    if index >= incount:
                        raise ValueError('indirect symbol index outside table')
                    n = struct.unpack_from('<I', d, inoff + index * 4)[0]
                    if n & 0xc0000000:
                        continue
                    if n >= nsyms:
                        raise ValueError('symbol index outside table')
                    name_off = struct.unpack_from('<I', d, symoff + n * 16)[0]
                    if name_off >= strsize:
                        raise ValueError('symbol string outside table')
                    end = d.index(0, stroff + name_off, stroff + strsize)
                    self.stubs[d[stroff + name_off:end].decode()] = s['address'] + i * s['reserved2']

    def offset(self, address):
        for _, va, _, off, size in self.segments:
            if va <= address < va + size:
                return off + address - va
        raise ValueError(f'unbacked virtual address: {address:#x}')

    def word(self, address):
        return struct.unpack_from('<I', self.data, self.offset(address))[0]


class NativeImage(MachOImage):
    """Version-locked 22G100 bluetoothd patcher for QcaBluetooth Type0."""

    def __init__(self, path, verify_sha256=True):
        super().__init__(path)
        self.input_sha256 = hashlib.sha256(self.data).hexdigest()
        if verify_sha256:
            if len(self.data) != ORIGINAL_BYTES or self.input_sha256 != ORIGINAL_SHA256:
                raise ValueError('bluetoothd must match the locked iOS 18.6.2 (22G100) original SHA-256')
        if self.uuid != ORIGINAL_UUID or self.cpu != 0x100000c or self.subtype != 0x80000002:
            raise ValueError('bluetoothd UUID or arm64e subtype differs')
        if self.base != BASE:
            raise ValueError(f'unexpected __TEXT base: {self.base:#x}')
        self.original = self.data
        self.data = bytearray(self.data)
        self.cursor = CAVE
        self.patches = []
        self.entries = {}
        self.diagnostics = {}
        self.fixups = self.chained_fixups()
        start, end = self.offset(CAVE), self.offset(CAVE_END - 1) + 1
        if any(self.data[start:end]):
            raise ValueError('executable tail is occupied')
        for section in self.sections:
            if max(CAVE, section['address']) < min(CAVE_END, section['address'] + section['size']):
                raise ValueError('executable tail overlaps a section')
        text = next(s for s in self.segments if s[0] == '__TEXT')
        if CAVE_END > text[1] + text[4]:
            raise ValueError('executable tail is not file-backed __TEXT')
        if self.stubs and self.stubs.get('_bzero') != BZERO:
            raise ValueError(f'bzero import differs: {self.stubs.get("_bzero")}')

    def chained_fixups(self):
        at = 32
        payload = None
        count = struct.unpack_from('<I', self.data, 16)[0]
        for _ in range(count):
            command, size = struct.unpack_from('<II', self.data, at)
            if command == 0x80000034:
                payload, length = struct.unpack_from('<II', self.data, at + 8)
                if payload + length > len(self.data):
                    raise ValueError('chained fixups extend beyond image')
            at += size
        if payload is None:
            raise ValueError('native image has no chained fixups')
        version, starts = struct.unpack_from('<II', self.data, payload)
        if version != 0:
            raise ValueError('unknown chained fixup version')
        starts += payload
        seg_count = struct.unpack_from('<I', self.data, starts)[0]
        if seg_count != len(self.segments):
            raise ValueError('chained fixup segment count differs')
        result = {}
        for index, segment in enumerate(self.segments):
            delta = struct.unpack_from('<I', self.data, starts + 4 + index * 4)[0]
            if not delta:
                continue
            header = starts + delta
            size, page_size, form, offset, _, pages = struct.unpack_from('<IHHQIH', self.data, header)
            if form != 12 or page_size != 16384 or size < 22 + pages * 2:
                raise ValueError('native USERLAND24 page format differs')
            if self.base + offset != segment[1]:
                raise ValueError('chained fixup segment address differs')
            for page in range(pages):
                first = struct.unpack_from('<H', self.data, header + 22 + page * 2)[0]
                if first == 0xffff:
                    continue
                if first & 0x8000 or first >= page_size:
                    raise ValueError('unsupported multi-start native fixup page')
                page_va = self.base + offset + page * page_size
                va = page_va + first
                while True:
                    if va in result or va + 8 > page_va + page_size:
                        raise ValueError('native fixup chain crosses its page')
                    raw = struct.unpack_from('<Q', self.data, self.offset(va))[0]
                    result[va] = raw
                    step = (raw >> 51) & 0x7ff
                    if not step:
                        break
                    va += step * 8
        return result

    def capability_slots(self):
        result = {}
        for name, slot in MODEL_CAPABILITIES.items():
            address = MODEL_VTABLE + slot
            raw = self.fixups.get(address)
            if raw is None or (raw >> 62) != 2 or ((raw >> 49) & 3) != 0:
                raise ValueError(f'{name} is not an authenticated IA rebase')
            diversity = (raw >> 32) & 65535
            if diversity != MODEL_CAPABILITY_DIVERSITY[name]:
                raise ValueError(f'{name} PAC diversity differs: {diversity:#x}')
            result[name] = dict(
                slot=hex(slot),
                address=hex(address),
                target=hex(self.base + (raw & 0xffffffff)),
                diversity=hex(diversity),
                address_diversity=bool((raw >> 48) & 1),
            )
        return result

    def here(self, va, count=1):
        return [self.word(va + 4 * n) for n in range(count)]

    def put(self, va, words, expected=None):
        if expected is not None:
            actual = [self.word(va + 4 * n) for n in range(len(expected))]
            if actual != expected:
                raise ValueError(
                    f'instruction mismatch at {va:#x}: got {[hex(w) for w in actual]}, '
                    f'expected {[hex(w) for w in expected]}'
                )
        for n, word in enumerate(words):
            struct.pack_into('<I', self.data, self.offset(va + 4 * n), word)
        if expected is not None:
            self.patches.append(dict(
                address=hex(va),
                original=[hex(w) for w in expected],
                patched=[hex(w) for w in words],
            ))

    def emit(self, name, words):
        start = self.cursor
        if start + 4 * len(words) > CAVE_END:
            raise ValueError('native trampoline tail exhausted')
        self.put(start, [word(start + n * 4) if callable(word) else word for n, word in enumerate(words)])
        self.cursor += 4 * len(words)
        self.entries[name] = hex(start)
        return start

    def address_words(self, reg, address):
        return [lambda pc: adrp(pc, reg, address), add(reg, reg, address & 4095)]

    def descriptor(self, opcode):
        matches = []
        for index in range(DESCRIPTOR_COUNT):
            va = DESCRIPTORS + index * DESCRIPTOR_BYTES
            op, bits = struct.unpack_from('<HH', self.data, self.offset(va) + 2)
            if op == opcode:
                matches.append((index, bits))
        if len(matches) != 1:
            raise ValueError(f'opcode {opcode:#x} has no unique native descriptor')
        return matches[0]

    def _detect_address_record_reg(self):
        """Confirm the callee-saved register holding the random address record near ADDRESS_REFRESH."""
        window = self.here(ADDRESS_REFRESH + 4, 16)
        for i in range(len(window) - 1):
            w0, w1 = window[i], window[i + 1]
            # ldrb w8, [xN] (0x39400008 | rn<<5) followed by cmp w8, #1 (0x7100051f)
            if (w0 & 0xfffffc1f) == 0x39400008 and w1 == 0x7100051f:
                rn = (w0 >> 5) & 31
                if 19 <= rn <= 28:
                    return rn
        return None

    def _scan_vm_strings(self):
        hits = {}
        for needle in (b'kern.hv_vmm_present\0', b'vmm-present\0', b'IsVirtualDevice\0'):
            pos = self.original.find(needle)
            if pos >= 0:
                hits[needle[:-1].decode()] = hex(pos)
        self.diagnostics['vm_strings'] = hits

    def vendor_routing(self):
        self._scan_vm_strings()
        if self.descriptor(0x2005) != (SET_RANDOM_ADDRESS, 0x1910):
            raise ValueError('0x2005 descriptor differs')
        if self.descriptor(0x203b)[0] != NATIVE_BINDINGS['ID_ADV_SETS']:
            raise ValueError('0x203b descriptor differs')

        for site in FACTORIES:
            self.put(site, [mov_w(1, 0)], [mov_w(1, 15)])

        # Route every product factory branch through controller type zero (standard H4).
        entry = self.emit('controller_type', [
            mov_w(1, 0),
            lambda pc: branch(pc, CONTROLLER_INIT),
        ])
        self.put(CONTROLLER_THUNK, [branch(CONTROLLER_THUNK, entry)],
                 [branch(CONTROLLER_THUNK, CONTROLLER_INIT)])

        # Fall through into the last constructor call when the board's product is unlisted.
        self.put(UNKNOWN_PRODUCT_CHECK, [NOP], [0x340002a0])

        # Never treat board ADT vmm-present as "skip chip initialization".
        self.put(VIRTUAL_MACHINE_CHECK, [mov_w(0, 0), RET], [0x900031e8, 0xf9421908])

        # Host flow control and erroneous data reporting are optional on QCA WCN7850;
        # continue HCI initialization cleanly when the controller rejects them.
        self.put(HOST_BUFFER_STATUS, [0xaa1f03e0], [0xaa1303e0])
        self.put(HOST_FLOW_UNSUPPORTED, [NOP], [0x540001c1])
        self.put(ERRONEOUS_STATUS, [0xaa1f03e0], [0xaa1303e0])

        # Queue 0x2005 random address before scan enable; match the live callee-saved register.
        addr_reg = self._detect_address_record_reg()
        self.diagnostics['address_record_reg'] = f'x{addr_reg}' if addr_reg is not None else 'unmatched'
        if addr_reg is not None:
            start = self.cursor
            skip = start + 8 * 4
            entry = self.emit('address_first', [
                lambda pc: branch(pc, ADDRESS_REFRESH_TARGET, True),
                0x39400008 | (addr_reg << 5),                # ldrb w8, [xN]
                lambda pc: cbz(pc, 8, skip),                 # cbz w8, skip
                0x91000408 | (addr_reg << 5),                # add x8, xN, #1
                0xf90003e8,                                  # str x8, [sp]
                0xaa1f03e1,                                  # mov x1, xzr
                mov_w(0, SET_RANDOM_ADDRESS),                # mov w0, #0xa5
                lambda pc: branch(pc, COMMAND_SUBMIT, True), # bl COMMAND_SUBMIT
                lambda pc: branch(pc, ADDRESS_REFRESH + 4),
            ])
            self.put(ADDRESS_REFRESH, [branch(ADDRESS_REFRESH, entry)],
                     [branch(ADDRESS_REFRESH, ADDRESS_REFRESH_TARGET, True)])
        else:
            # Verify site bytes even if register convention differed (fail loudly so CI inspects it).
            raise ValueError(
                'address refresh register convention differs at '
                f'{ADDRESS_REFRESH:#x}: {[hex(w) for w in self.here(ADDRESS_REFRESH, 12)]}'
            )

        # Always send per-set advertising address (0x2035) even after an earlier 0x42 rejection.
        self.put(ADV_ADDRESS_CACHED, [NOP], [0x54000320])

        # Clear refresh busy flag through native finish when no resolvable address exists.
        self.put(ADDRESS_FALLBACK, [branch(ADDRESS_FALLBACK, ADDRESS_FINISH)],
                 [branch(ADDRESS_FALLBACK, ADDRESS_RETURN)])

        # Preserve native chip-type registration bound (1..6000) while adding exactly type zero.
        start = self.cursor
        entry = self.emit('registration', [
            lambda pc: cbnz(pc, 0, start + 8),
            lambda pc: branch(pc, REGISTER_CONTINUE),
            0x51000409,
            lambda pc: branch(pc, REGISTER + 4),
        ])
        self.put(REGISTER, [branch(REGISTER, entry)], [0x51000409])

        # Skip Apple vendor backend setup for type zero only; zero vendor ops/hooks/opcodes.
        start = self.cursor
        words = [None] + self.address_words(0, VENDOR_OPS) + [
            mov_w(1, VENDOR_OPS_BYTES),
            lambda pc: branch(pc, BZERO, True),
        ]
        for address in VENDOR_HOOKS:
            words.extend([
                lambda pc, a=address: adrp(pc, 8, a),
                memory(0xf9000000, 31, 8, address & 4095, 8),
            ])
        words.extend([
            lambda pc: adrp(pc, 8, VENDOR_OPCODES),
            memory(0xb9000000, 31, 8, VENDOR_OPCODES & 4095, 4),
            mov_w(0, 0),
            lambda pc: branch(pc, VENDOR_EPILOGUE),
        ])
        original = start + 4 * len(words)
        words[0] = lambda pc: cbnz(pc, 0, original)
        words.extend([0x51000408, lambda pc: branch(pc, VENDOR_INIT_CONTINUE)])
        entry = self.emit('vendor_init', words)
        self.put(VENDOR_INIT_SITE, [branch(VENDOR_INIT_SITE, entry)], [0x51000408])

        # Keep generic callbacks for type zero on both vendor callback registration sites.
        for n, (_, site, epilogue, _) in enumerate(CALLBACKS):
            start = self.cursor
            entry = self.emit(f'callbacks_{n}', [
                lambda pc, t=start + 8: cbnz(pc, 8, t),
                lambda pc, t=epilogue: branch(pc, t),
                0x51000509,
                lambda pc, t=site + 4: branch(pc, t),
            ])
            self.put(site, [branch(site, entry)], [0x51000509])

        # Skip optional HCI 0x0c5b when controller's Supported Commands bitmap lacks bit 0x1208.
        index, bits = self.descriptor(0x0c5b)
        if (index, bits) != (0x7c, 0x1208):
            raise ValueError('optional command 0x0c5b descriptor differs')
        byte, mask = bits >> 8, bits & 255
        if byte >= SUPPORT_BYTES or mask != 8:
            raise ValueError('optional command support bit differs')
        address = SUPPORT_TABLE + byte
        start = self.cursor
        entry = self.emit('optional_0c5b', [
            lambda pc: adrp(pc, 16, address),
            memory(0x39400000, 16, 16, address & 4095, 1),
            lambda pc: 0x36180010 | (relative(pc, start + 20, 14) << 5),  # tbz w16, #3, skip
            0xd100c3ff,                                                   # sub sp, sp, #0x30
            lambda pc: branch(pc, OPTIONAL_STEP + 8),
            lambda pc: adrp(pc, 8, CHAIN_CONTEXT),
            memory(0xf9400000, 0, 8, CHAIN_CONTEXT & 4095, 8),
            AUTIBSP,
            lambda pc: branch(pc, CHAIN_NEXT),
        ])
        if self.word(OPTIONAL_STEP) != PACIBSP:
            raise ValueError('optional 0x0c5b prologue differs')
        self.put(OPTIONAL_STEP + 4, [branch(OPTIONAL_STEP + 4, entry)], [0xd100c3ff])
        return self

    def volatile_root_keys(self):
        # readRootKeys restarts bluetoothd when the SEP keychain is unavailable.
        # Continue with generated volatile keys whenever keychain storage fails.
        for site in ROOT_KEY_READS:
            word = self.word(site)
            if (word & 0xff00001f) != 0x54000001:
                raise ValueError(f'root key read branch differs at {site:#x}: {word:#x}')
            target = site + (((word >> 5) & 0x7ffff) << 2)
            self.put(site, [branch(site, target)], [word])
        for site in ROOT_KEY_WRITES:
            word = self.word(site)
            if (word & 0xff00001f) != 0x34000000:
                raise ValueError(f'root key write branch differs at {site:#x}: {word:#x}')
            offset = (word >> 5) & 0x7ffff
            offset = offset - (1 << 19) if (offset >> 18) else offset
            self.put(site, [branch(site, site + (offset << 2))], [word])
        self.put(ROOT_KEY_STORE_CHECK, [NOP], [0x35001700])
        self.put(ROOT_KEY_FAILURE, [mov_w(24, 0)], [mov_w(24, 0x82)])
        self.put(ROOT_KEY_LOAD_RESULT, [0xaa1f03f8], [0xaa0003f8])
        return self

    def h4_shutdown(self):
        if self.word(H4_TABLE) != 1 or struct.unpack_from('<Q', self.data, self.offset(H4_TABLE) + 0x60)[0]:
            raise ValueError('native H4 table or empty pre-stop extension differs')
        expected = [
            adrp(H4_PRESTOP, 8, TRANSPORT),
            memory(0xf9400000, 8, 8, TRANSPORT & 4095, 8),
            memory(0xb9400000, 9, 8, 0, 4),
        ]
        if self.here(H4_PRESTOP, 3) != expected:
            raise ValueError('native pre-stop transport lookup differs')
        start = self.cursor
        entry = self.emit('h4_prestop', [
            lambda pc: adrp(pc, 8, TRANSPORT),
            expected[1],
            expected[2],
            0x7100053f,  # cmp w9, #1
            lambda pc: 0x54000001 | (relative(pc, start + 24, 19) << 5),  # b.ne continue
            RET,
            lambda pc: branch(pc, H4_PRESTOP + 12),
        ])
        self.put(H4_PRESTOP, [branch(H4_PRESTOP, entry)], expected[:1])
        return self

    def capability_adapter(self):
        segment = next(s for s in self.segments if s[0] == '__DATA')
        if not segment[1] <= NATIVE_STATE or NATIVE_STATE + NATIVE_STATE_BYTES > segment[1] + segment[2]:
            raise ValueError('native capability storage is outside writable data')
        for section in self.sections:
            if max(NATIVE_STATE, section['address']) < min(
                NATIVE_STATE + NATIVE_STATE_BYTES, section['address'] + section['size']
            ):
                raise ValueError('native capability storage overlaps a section')
        if any(NATIVE_STATE <= va < NATIVE_STATE + NATIVE_STATE_BYTES for va in self.fixups):
            raise ValueError('native capability storage overlaps a chained fixup')
        self.capability_slots()

        for name, slot in MODEL_CAPABILITIES.items():
            address = NATIVE_STATE + CAP_OFFSETS[name]
            op, scale = (0xb9400000, 4) if name == 'adv_sets' else (0x39400000, 1)
            getter = self.emit('get_' + name, [
                BTI_C,
                lambda pc, a=address: adrp(pc, 8, a),
                memory(op, 0, 8, address & 4095, scale),
                RET,
            ])
            raw = self.fixups[MODEL_VTABLE + slot]
            new = (raw & 0xffffffff00000000) | (getter - self.base)
            self.put(
                MODEL_VTABLE + slot,
                [new & 0xffffffff, new >> 32],
                [raw & 0xffffffff, raw >> 32],
            )

        publisher = self.emit('publish', [
            PACIBSP,
            0xa9bf7bfd,  # stp x29, x30, [sp, #-16]!
            0x910003fd,  # mov x29, sp
            lambda pc: adrp(pc, 16, NATIVE_STATE),
            memory(0xf9400000, 16, 16, NATIVE_STATE & 4095, 8),
            0xd63f0a1f,  # blraaz x16
            0xa8c17bfd,  # ldp x29, x30, [sp], #16
            RETAB,
        ])
        for kind, entry, tail, epilogue, parameter, expected_displaced in FEATURE_CALLBACKS:
            displaced = self.word(entry + 4)
            if self.word(entry) != PACIBSP or displaced != expected_displaced:
                raise ValueError(f'native feature callback prologue differs at {entry:#x}')
            capture = self.emit(f'features_{kind}', [
                lambda pc: adrp(pc, 8, NATIVE_STATE),
                memory(0xb9000000, 0, 8, (NATIVE_STATE & 4095) + 64, 4),
                mov_w(9, kind),
                memory(0xb9000000, 9, 8, (NATIVE_STATE & 4095) + 68, 4),
                memory(0xf9000000, parameter, 8, (NATIVE_STATE & 4095) + 72, 8),
                displaced,
                lambda pc, e=entry: branch(pc, e + 8),
            ])
            self.put(entry + 4, [branch(entry + 4, capture)], [displaced])
            step_name = NATIVE_BINDINGS['LEGACY_STEP']
            expected_tail = [
                adrp(tail, 1, step_name),
                add(1, 1, step_name & 4095),
                mov_w(0, 0),
                branch(tail + 12, NATIVE_BINDINGS['ADVANCE'], True),
            ]
            self.put(tail, [branch(tail, publisher, True), branch(tail + 4, epilogue), NOP, NOP], expected_tail)

        prepare = self.emit('prepare_advertising', [
            0xa9bf7be0,  # stp x0, x30, [sp, #-16]!
            lambda pc: adrp(pc, 16, NATIVE_STATE),
            memory(0xf9400000, 16, 16, (NATIVE_STATE & 4095) + 8, 8),
            0xd63f0a1f,  # blraaz x16
            0xa8c17be0,  # ldp x0, x30, [sp], #16
            ADV_START_DISPLACED,
            lambda pc: branch(pc, ADV_START + 8),
        ])
        if self.word(ADV_START) != PACIBSP:
            raise ValueError('native broadcaster entry differs')
        self.put(ADV_START + 4, [branch(ADV_START + 4, prepare)], [ADV_START_DISPLACED])

        at = self.load_commands_end
        size = (24 + len(NATIVE_DYLIB) + 1 + 7) & ~7
        first_section = min(s['offset'] for s in self.sections if s['segment'] == '__TEXT')
        if at + size > first_section or any(self.data[at:at + size]):
            raise ValueError('no empty load-command room for native library')
        command = struct.pack('<6I', 0xc, size, 24, 2, 0x10000, 0x10000) + NATIVE_DYLIB
        words = struct.unpack('<' + 'I' * (size // 4), command.ljust(size, b'\0'))
        self.put(self.base + at, words, [0] * len(words))
        count, total = struct.unpack_from('<II', self.data, 16)
        self.put(self.base + 16, [count + 1, total + size], [count, total])
        self.entries['capability_state'] = hex(NATIVE_STATE)
        self.entries['library'] = NATIVE_DYLIB.decode()
        return self

    def report(self):
        return dict(
            input_sha256=self.input_sha256,
            input_uuid=self.uuid,
            output_sha256=hashlib.sha256(self.data).hexdigest(),
            stage='native-capability-adapter' if 'library' in self.entries else 'vendor-routing-and-h4-shutdown',
            adapter_ready='library' in self.entries,
            hardware_verified=False,
            cave_start=hex(CAVE),
            cave_end=hex(self.cursor),
            cave_used_bytes=self.cursor - CAVE,
            cave_capacity_bytes=CAVE_END - CAVE,
            entries=self.entries,
            diagnostics=self.diagnostics,
            patches=self.patches,
            capability_slots=self.capability_slots(),
        )


def layout_header():
    """Generate the shared private ABI header for QcaBTType0.dylib on iOS 18.6.2 (22G100)."""
    uuid_init = ','.join(f'0x{b:02x}' for b in ORIGINAL_UUID_BYTES)
    lines = [
        '/* Generated by native_ios18_bt.py; external Apple image stays local. */',
        '#ifndef QBT_IOS18_LAYOUT_H',
        '#define QBT_IOS18_LAYOUT_H',
        '#include <stdint.h>',
        '#include <stddef.h>',
        f'#define QBT_NATIVE_UUID {{{uuid_init}}}',
    ]
    lines += [f'#define QBT_{name} 0x{address:x}ULL' for name, address in NATIVE_BINDINGS.items()]
    lines += [
        'struct qbt_native_state {',
        '    void (*publish)(void);',
        '    void (*prepare)(void *);',
    ]
    lines += [f'    uint8_t {name};' for name in MODEL_CAPABILITIES if name != 'adv_sets']
    lines += [
        '    uint8_t reserved[2];',
        '    uint32_t adv_sets;',
        '    uint8_t reserved_tail[32];',
        '    uint32_t status, kind;',
        '    uintptr_t parameters;',
        '};',
    ]
    for name, offset in CAP_OFFSETS.items():
        lines += [f'_Static_assert(offsetof(struct qbt_native_state, {name}) == {offset}, "{name} ABI");']
    lines += [
        '_Static_assert(offsetof(struct qbt_native_state, status) == 64, "status ABI");',
        '_Static_assert(offsetof(struct qbt_native_state, kind) == 68, "kind ABI");',
        '_Static_assert(offsetof(struct qbt_native_state, parameters) == 72, "parameters ABI");',
        '_Static_assert(sizeof(struct qbt_native_state) == 80, "state size ABI");',
        '#endif',
        '',
    ]
    return '\n'.join(lines)
