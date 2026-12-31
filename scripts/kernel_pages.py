# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Static page evidence for unstripped arm64 XnuPrelink 22G100 kernel collections.

Only the inner com.apple.kernel supplies symbols. Both it and the fileset must
map each observation to the same bytes. This is deliberately NOT a generic
Mach-O disassembler: reject unsupported layouts and instruction sequences.
"""
from __future__ import annotations

from dataclasses import dataclass
import struct


MH_EXECUTE, MH_FILESET = 2, 12
LC_SYMTAB, LC_SEGMENT_64, LC_UUID, LC_FUNCTION_STARTS = 2, 0x19, 0x1B, 0x26
LC_DYLD_CHAINED_FIXUPS, LC_FILESET_ENTRY = 0x80000034, 0x80000035
DYLD_CHAINED_PTR_64_KERNEL_CACHE = 8
SELECTORS = ('_native_pt_attr', '_native_user_pt_attr', '_kernel_pt_attr')
# Symbol names are cross-checks, not observations. Both 4K and 16K definitions
# are normally linked even in a 4K kernel.
ATTRS = {f'_pmap_pt_attr_{k}k{suffix}': k * 1024
         for k in (4, 16) for suffix in ('', '_user', '_kernel')}
ATTRS['_bcm2837_16k_kernel_pt_attr'] = 16384
LEVELS = ('_pmap_table_level_info_4k', '_pmap_table_level_info_16k', '_bcm2837_16k_kernel_levels')
WIDTH = {**dict.fromkeys(SELECTORS, 8), **dict.fromkeys(ATTRS, 112), **dict.fromkeys(LEVELS, 224),
         '_arm_init': 4, '_PAGE_SHIFT_CONST': 4, '_sysreg_restore': 8}
WANTED = {name.encode(): name for name in WIDTH}


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def one(items, what):
    values = list(items)
    require(len(values) == 1, f'expected exactly one {what}, found {len(values)}')
    return values[0]


def unpack(data, at, fmt):
    if at < 0 or at + struct.calcsize('<' + fmt) > len(data):
        raise ValueError(f'truncated Mach-O record at {at:#x}')
    return struct.unpack_from('<' + fmt, data, at)


def disjoint(spans, what):
    spans = sorted((at, at + size) for at, size in spans if size)
    require(all(a[1] <= b[0] for a, b in zip(spans, spans[1:])), f'overlapping {what}')


@dataclass(frozen=True)
class Region:
    name: str
    vm: int
    vmsize: int
    offset: int
    size: int

    def covers(self, va, size):
        return self.vm <= va and va + size <= self.vm + self.size


class Image:
    def __init__(self, data, start, kind):
        self.data = data
        magic, cpu, _, filetype, count, size = unpack(data, start, '6I')
        require((magic, cpu, filetype) == (0xFEEDFACF, 0x0100000C, kind),
                f'expected arm64 Mach-O filetype {kind} at {start:#x}')
        pos, end = start + 32, start + 32 + size
        require(end <= len(data) and 0 < count <= 8192 and count * 8 <= size, 'invalid load command extent')
        self.commands, self.segments, self.sections = {}, [], []
        for _ in range(count):
            cmd, length = unpack(data, pos, 'II')
            require(length >= 8 and length % 8 == 0 and pos + length <= end, 'invalid load command length')
            self.commands.setdefault(cmd, []).append((pos, length))
            if cmd == LC_SEGMENT_64:
                self.segment(pos, length)
            pos += length
        require(pos == end and 0 < len(self.segments) <= 256, 'inconsistent load command table')
        disjoint(((s.vm, s.vmsize) for s in self.segments), 'segment VAs')
        disjoint(((s.offset, s.size) for s in self.segments), 'segment file ranges')
        self.text = self.named('__TEXT')
        require(self.text.offset == start and self.text.size >= 32 + size, 'header outside __TEXT')
        self.linkedit = self.named('__LINKEDIT')

    def segment(self, pos, length):
        name, va, vs, off, size, _, _, count = unpack(self.data, pos + 8, '16s4Q3I')
        require(length == 72 + count * 80 and off + size <= len(self.data) and size <= vs
                and len(self.sections) + count <= 255 and va + vs <= 1 << 64, 'invalid segment bounds')
        seg = Region(name.rstrip(b'\0').decode('ascii'), va, vs, off, size)
        self.segments.append(seg)
        for i in range(count):
            sn, owner, addr, n, at, _, _, _, flags = unpack(self.data, pos + 72 + i * 80, '16s16s2Q5I')
            require(owner == name and (not n or va <= addr <= addr + n <= va + vs), 'invalid section range')
            if flags & 255 in (1, 12, 18):  # zerofill has no usable bytes
                n = 0
            require(not n or (seg.covers(addr, n) and at == off + addr - va), 'invalid section mapping')
            label = seg.name + ',' + sn.rstrip(b'\0').decode('ascii')
            self.sections.append(Region(label, addr, n, at, n))

    def named(self, name):
        return one((s for s in self.segments if s.name == name), name)

    def command(self, cmd, size):
        at, length = one(self.commands.get(cmd, ()), f'load command {cmd:#x}')
        require(length == size, f'wrong size for load command {cmd:#x}')
        return at + 8

    def offset(self, va, size):
        seg = one((s for s in self.segments if s.covers(va, size)), f'file mapping for {va:#x}+{size:#x}')
        return seg.offset + va - seg.vm

    def link_range(self, off, size):
        seg = self.linkedit
        require(size > 0 and seg.offset <= off < off + size <= seg.offset + seg.size,
                f'invalid __LINKEDIT range at {off:#x}')
        return off, size

    def link_data(self, cmd):
        return self.link_range(*unpack(self.data, self.command(cmd, 16), 'II'))

    def kernel(self):
        entries = {}
        for at, size in self.commands.get(LC_FILESET_ENTRY, ()):
            vm, off, index, reserved = unpack(self.data, at + 8, 'QQII')
            require(32 <= index < size and not reserved, 'invalid fileset entry header')
            name, nul, _ = bytes(self.data[at + index:at + size]).partition(b'\0')
            require(name and nul and name not in entries and off == self.offset(vm, 32)
                    and off >= self.text.size, 'ambiguous or malformed fileset entry')
            entries[name] = (vm, off)
        require(b'com.apple.kernel' in entries and len(set(entries.values())) == len(entries),
                'missing com.apple.kernel or aliased fileset entries')
        vm, off = entries[b'com.apple.kernel']
        inner = Image(self.data, off, MH_EXECUTE)
        require(inner.text.vm == vm, 'com.apple.kernel entry VA mismatch')
        for seg in inner.segments:
            if seg.size:
                require(self.offset(seg.vm, seg.size) == seg.offset, f'fileset/inner mapping mismatch: {seg.name}')
        return inner

    def symbols(self, links):
        off, count, strings, size = unpack(self.data, self.command(LC_SYMTAB, 24), '4I')
        disjoint([self.link_range(off, count * 16), self.link_range(strings, size), *links], '__LINKEDIT records')
        require(self.data[strings + size - 1] == 0, 'unterminated string table')
        result = {}
        records = memoryview(self.data)[off:off + count * 16]
        for si, kind, section, _, va in struct.iter_unpack('<IBBHQ', records):
            require(si < size, 'invalid symbol string index')
            if kind & 0xE0:  # N_STAB debug entries are not definitions
                continue
            raw = bytes(self.data[strings + si:strings + min(si + 64, size)]).split(b'\0', 1)[0]
            name = WANTED.get(raw)
            if not name:
                continue
            require(kind & 14 == 14 and 0 < section <= len(self.sections) and name not in result,
                    f'undefined or duplicate symbol {name}')
            sec = self.sections[section - 1]
            expected = '__TEXT_EXEC,__text' if name == '_arm_init' else '__DATA_CONST,__const'
            if name in LEVELS:
                expected = '__TEXT,__const'
            width = WIDTH[name]
            require(sec.name == expected and sec.covers(va, width) and va % min(width, 8) == 0,
                    f'{name} not backed by {expected}')
            result[name] = va
        for name in ('_native_pt_attr', '_PAGE_SHIFT_CONST', '_arm_init', '_sysreg_restore'):
            require(name in result, f'missing definition {name}')
        disjoint(((va, WIDTH[k]) for k, va in result.items()), 'page evidence symbols')
        return result


class Fixups:
    """PF8 values encode a target relative to the outer KC, not a raw pointer.

    Validate starts metadata and walk each *observed* chain to its terminator.
    The starts page controls traversal only; even the 4K control has 16K starts.
    """
    def __init__(self, outer, link):
        self.image = outer
        self.records = {}
        off, size = link
        version, starts, imports_at, symbols_at, imports, fmt, symbols_format = unpack(outer.data, off, '7I')
        require(not (version or imports or symbols_format) and fmt in (0, 1) and starts % 4 == 0
                and 28 <= starts <= size - 4 and max(imports_at, symbols_at) <= size,
                'invalid kernel fixups header')
        table = off + starts
        count, = unpack(outer.data, table, 'I')
        require(count == len(outer.segments) and starts + 4 + 4 * count <= size, 'bad fixup segment count')
        spans = [(table, 4 + count * 4)]
        for index, rel in enumerate(unpack(outer.data, table + 4, f'{count}I')):
            if not rel:
                continue
            at = table + rel
            length, page, fmt, delta, maxptr, pages = unpack(outer.data, at, 'IHHQIH')
            seg = outer.segments[index]
            require(at + length <= off + size and length == 22 + pages * 2 and pages
                    and page in (4096, 16384) and fmt == DYLD_CHAINED_PTR_64_KERNEL_CACHE and not maxptr
                    and outer.text.vm + delta == seg.vm and (pages - 1) * page < seg.size,
                    f'unsupported or malformed chained fixups for {seg.name}')
            spans.append((at, length))
            positions = unpack(outer.data, at + 22, f'{pages}H')
            require(all(p == 0xFFFF or (p < page and p % 4 == 0) for p in positions),
                    f'bad chain start in {seg.name}')
            self.records[seg] = (page, positions)
        disjoint(spans, 'fixup starts records')

    def pointer(self, slot):
        seg = one((s for s in self.records if s.covers(slot, 8)), f'fixup segment for {slot:#x}')
        page, starts = self.records[seg]
        index, inside = divmod(slot - seg.vm, page)
        require(index < len(starts), f'no fixup page for {slot:#x}')
        pos = starts[index]
        found = None
        while True:
            offset = index * page + pos
            require(pos % 4 == 0 and pos + 8 <= page and offset + 8 <= seg.size,
                    f'bad or absent chain containing {slot:#x}')
            word, = unpack(self.image.data, seg.offset + offset, 'Q')
            if pos == inside:
                require((word >> 30) & 3 == 0, f'unsupported fixup cache level at {slot:#x}')
                found = self.image.text.vm + (word & 0x3FFFFFFF)
            step = (word >> 51) & 0xFFF
            if not step:
                break
            require(step >= 2, 'overlapping chained pointers')
            pos += step * 4
        require(found is not None, f'{slot:#x} is not a member of its fixup chain')
        return found, page


def selector(image, fixups, symbols, name):
    slot = symbols[name]
    target, page = fixups.pointer(slot)
    label = one((k for k in ATTRS if symbols.get(k) == target), f'{name} pmap target at {target:#x}')
    if name == '_native_pt_attr':
        require(label in ('_pmap_pt_attr_4k', '_pmap_pt_attr_16k'), f'unexpected native selector -> {label}')
    if name == '_native_user_pt_attr':
        require(label.endswith('_user'), f'unexpected user selector -> {label}')
    if name == '_kernel_pt_attr':
        require(not label.endswith('_user'), f'unexpected kernel selector -> {label}')
    # XNU 11417 osfmk/arm/pmap/pmap_pt_geometry.h: page_table_attr, arm64 ABI.
    at = image.offset(target, 112)
    root, commpage, last = unpack(image.data, at + 64, '3I')
    tcr, size, zero, shift = unpack(image.data, at + 80, '4Q')
    require(shift in (12, 14) and size == zero == 1 << shift and size == ATTRS[label],
            f'{name} -> {label}: inconsistent pmap size={size}, pagezero={zero}, shift={shift}')
    # 11417 D64's 4K user selector alone starts at L0 (T0SZ_USER=17).
    require(root == (0 if label == '_pmap_pt_attr_4k_user' else 1)
            and commpage == (2 if shift == 14 else 1) and last == 3,
            f'{label}: unexpected root/commpage/last level {root}/{commpage}/{last}')
    # Check a second real reference: pta_level_info -> four 7x uint64 records.
    levels, _ = fixups.pointer(target)
    level_name = LEVELS[2] if label == '_bcm2837_16k_kernel_pt_attr' else LEVELS[int(shift == 14)]
    require(symbols.get(level_name) == levels, f'{label}: expected level_info reference to {level_name}')
    loc = image.offset(levels, 4 * 56)
    bits = shift - 3  # 8-byte descriptors
    for level in range(4):
        stride, mask, exponent, index, valid, kind, block = unpack(image.data, loc + level * 56, '7Q')
        expected = shift + (3 - level) * bits
        require((stride, mask, exponent) == (1 << expected, (1 << expected) - 1, expected)
                and (valid, kind, block) == ((3, 2, 2) if level == 3 else (1, 2, 0)),
                f'{label} disagrees with L{level} page geometry')
        if level == 1:
            l1_mask = index  # checked against the corresponding TnSZ below
        else:
            count_bits = 48 - expected if level == 0 else bits
            require(index == ((1 << count_bits) - 1) << expected, f'invalid L{level} index mask for {label}')
    if tcr:
        require(((tcr >> 14) & 3, (tcr >> 30) & 3) == ((2, 1) if shift == 14 else (0, 2)),
                f'{label} TCR granules disagree with pmap')
    return dict(selector=name, slot_va=hex(slot), symbol=label, target_va=hex(target),
                fixup_format=DYLD_CHAINED_PTR_64_KERNEL_CACHE, fixup_page=page,
                page_size=size, page_shift=shift, root_level=root, l1_index_mask=hex(l1_mask),
                commpage_level=commpage, levels_symbol=level_name, levels_va=hex(levels),
                leaf_shift=exponent, tcr_value=hex(tcr))


def function_size(image, starts, va):
    """LC_FUNCTION_STARTS uses ULEB deltas from the inner __TEXT vmaddr."""
    off, size = starts
    require(size <= 4 * 1024 * 1024, 'oversized function start table')
    pc = image.text.vm
    delta = shift = 0
    length = None
    for index, byte in enumerate(image.data[off:off + size]):
        delta |= (byte & 127) << shift
        if byte & 128:
            shift += 7
            require(shift < 64, 'invalid function start ULEB')
            continue
        if not delta:
            require(not shift and not any(image.data[off + index:off + size]), 'malformed function starts end')
            break
        require(delta % 4 == 0 and pc + delta < 1 << 64, 'invalid function start address')
        if pc == va:
            length = delta
        pc += delta
        shift = delta = 0
    else:
        raise ValueError('unterminated function starts')
    require(length and length <= 65536 and any(s.name == '__TEXT_EXEC,__text' and s.covers(va, length)
                                             for s in image.sections), 'unbounded _arm_init')
    return length


def reachable(words):
    """Direct in-function successors. Calls can return; no invented indirect edges."""
    seen, targets, pending = set(), set(), [0]
    while pending:
        pc = pending.pop()
        if not 0 <= pc < len(words) or pc in seen:
            continue
        seen.add(pc)
        ins = words[pc]
        if ins < 0x10000 or ins >> 24 == 0xD4:  # UDF, BRK, HLT, exception
            continue
        if ins & 0xFE000000 == 0xD6000000 and ins & 0x00600000 != 0x00200000:
            continue  # RET, RETAA/B, BR, BRAA/B, ERET, etc. (not BLR)
        width, field, fallthrough = 0, ins >> 5, True
        if ins >> 26 == 0b000101:  # B imm26
            width, field, fallthrough = 26, ins, False
        elif ins >> 24 == 0x54:  # B.cond
            width, fallthrough = 19, (ins & 15) < 14
        elif ins & 0x7E000000 in (0x34000000, 0x36000000):  # CB[N]Z / TB[N]Z
            width = 14 if ins & 0x02000000 else 19
            if ins & 31 == 31:  # WZR/XZR: the result is known
                fallthrough = bool(ins & 0x01000000)
                if fallthrough:
                    width = 0
        if width:
            sign = 1 << (width - 1)
            target = pc + ((field & (2 * sign - 1)) ^ sign) - sign
            targets.add(target)
            pending.append(target)
        if fallthrough:
            pending.append(pc + 1)
    return seen, targets


def startup_shift(image, starts, symbols):
    """Recognize local ADR[P]/ADD + MOVZ + STR W sequences, not stray 12/14 literals.

    Kill facts on any unrecognized instruction (including calls and branches).
    The architectural ADRP base is always 4 KiB, regardless of translation size.
    """
    va, dst = symbols['_arm_init'], symbols['_PAGE_SHIFT_CONST']
    length = function_size(image, starts, va)
    off = image.offset(va, length)
    words = unpack(image.data, off, f'{length // 4}I')
    live, targets = reachable(words)
    regs, stores = {}, []
    for index in sorted(live):
        if index in targets:
            regs.clear()  # never splice address/immediate facts across a join
        ins = words[index]
        rd, rn, imm = ins & 31, (ins >> 5) & 31, (ins >> 10) & 4095
        if ins & 0x1F000000 == 0x10000000:  # ADR / ADRP
            value = ((ins >> 5) & 0x7FFFF) * 4 + ((ins >> 29) & 3)
            value -= (value >> 20) << 21
            pc = va + index * 4
            regs[rd] = (pc & ~4095) + value * 4096 if ins >> 31 else pc + value
        elif ins & 0xFFC00000 == 0x91000000 and rn in regs:  # ADD Xd, Xn, #imm12
            regs[rd] = regs[rn] + imm
        elif ins & 0x7FE00000 == 0x52800000:  # MOVZ Wd/Xd, #imm16
            regs[rd] = (ins >> 5) & 0xFFFF
        elif ins & 0x3FC00000 == 0x39000000:  # STR unsigned offset
            if rn in regs:
                width = 1 << (ins >> 30)
                addr = regs[rn] + imm * width
                if addr < dst + 4 and addr + width > dst:
                    require(width == 4 and addr == dst and rd in regs,
                            'unresolved _arm_init store to _PAGE_SHIFT_CONST')
                    stores.append(regs[rd] & 0xFFFFFFFF)
        elif ins != 0xD503201F:  # NOP
            regs.clear()
        regs.pop(31, None)  # SP / ZR
    shift = one(stores, '_arm_init store to _PAGE_SHIFT_CONST')
    require(shift in (12, 14), f'invalid _arm_init PAGE_SHIFT_CONST={shift}')
    return shift


def inspect_kernel(data):
    """Derive observations without receiving the expected mode or build config."""
    outer = Image(data, 0, MH_FILESET)
    image = outer.kernel()
    uuid_at = image.command(LC_UUID, 24)
    uuid = data[uuid_at:uuid_at + 16]
    require(any(uuid), 'empty inner kernel UUID')
    fix = outer.link_data(LC_DYLD_CHAINED_FIXUPS)
    starts = image.link_data(LC_FUNCTION_STARTS)
    symbols = image.symbols([fix, starts])
    fixups = Fixups(outer, fix)
    for suffix, key in (('_user', '_native_user_pt_attr'), ('_kernel', '_kernel_pt_attr')):
        if any(name in symbols and name.endswith(suffix) for name in ATTRS):
            require(key in symbols, f'missing selector {key}')
    if '_bcm2837_16k_kernel_pt_attr' in symbols:
        require('_kernel_pt_attr' in symbols, 'missing selector _kernel_pt_attr')
    observed = {role: selector(image, fixups, symbols, name)
                for role, name in zip(('native', 'user', 'kernel'), SELECTORS) if name in symbols}
    # osfmk/arm64/{cpu.c,start.s}: sysreg_restore_t starts with the TCR_EL1_BOOT
    # loaded in common_start. This is an initializer, not a live register read.
    boot, = unpack(data, image.offset(symbols['_sysreg_restore'], 8), 'Q')
    tg0, tg1 = (boot >> 14) & 3, (boot >> 30) & 3
    t0sz, t1sz = boot & 63, (boot >> 16) & 63
    shift = startup_shift(image, starts, symbols)
    for role, item in observed.items():
        require(item['page_shift'] == shift,
                f"{role} {item['symbol']} shift={item['page_shift']} vs _arm_init PAGE_SHIFT_CONST={shift}")
    require((tg0, tg1) == ((2, 1) if shift == 14 else (0, 2)),
            f'_sysreg_restore TG0/TG1={tg0}/{tg1} disagree with pmap shift {shift}')
    sizes = (17, 25) if shift == 14 else (25, 26)
    require(t0sz in sizes and t1sz in sizes, f'unexpected _sysreg_restore T0SZ/T1SZ={t0sz}/{t1sz}')
    require(t0sz == t1sz or 'kernel' in observed, 'asymmetric boot TCR without independent kernel selector')
    for role, item in observed.items():
        # Both 4K pmaps use the same L1 array. The separate user L0 is
        # selected later, not by the initial TCR_EL1_BOOT.
        sz = t1sz if role == 'kernel' else t0sz
        l1_shift = shift + 2 * (shift - 3)
        expected = (1 << (64 - sz)) - (1 << l1_shift)
        require(item['l1_index_mask'] == hex(expected), f'{role} L1 selector mask disagrees with TCR')
    split = '_bcm2837_16k_kernel_pt_attr' in symbols
    if split:
        # BCM2837: distinct 16K L1 roots for 47-bit user and 39-bit kernel VAs.
        native, kernel = observed['native'], observed['kernel']
        require(kernel['symbol'] == '_bcm2837_16k_kernel_pt_attr' and 'user' not in observed,
                'incorrect kernel vs native 16K L1 selector')
        require(native['tcr_value'] == kernel['tcr_value'] == hex(boot) and (t0sz, t1sz) == (17, 25),
                'inconsistent or missing BCM2837 TCR_EL1 T0SZ/T1SZ')
    return dict(kernel_uuid=uuid.hex(), binary_cpu_page=observed['native']['page_size'],
                boot_tcr=dict(value=hex(boot), tg0=tg0, tg1=tg1, t0sz=t0sz, t1sz=t1sz),
                arm_init_page_shift=shift, split_16k=split, **observed)
