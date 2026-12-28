#!/usr/bin/env python3
"""Rebuild nuwa's mode-2 register data from the four local ODM sensor modules.

Input: a directory containing the original odm/lib64/camera/*.bin files.
No vendor libraries are executed. Only the selected RAW10 register writes and
post-write delays are emitted (not EEPROM, calibration, PDAF or OIS data).
"""
import argparse
import hashlib
from pathlib import Path
import struct

# name, pinned SHA-256, probe slave (8 bit), id register/value, dimensions, lanes
MODULES = {
    'Wide': ('semco_imx989_wide', 'cfebc516a37efa7b6620618c6558875be4f606cd9cb235ec00ebf88254e6512c',
             0x20, 0x16, 0x989, 4096, 2304, 3),
    'Front': ('sunny_ov32c_front', '1cf87edb7e5fdd40a4ad9ae13d7407cfaca465162253b39e6849f6248f90b555',
              0x30, 0x300b, 0, 3264, 1836, 4),
    'Tele': ('ofilm_s5kjn1_tele', '48002799443ec7d7844a252b482dabd907c356ae9751cfcc6f7dbccf99d7b991',
             0x5a, 0, 0x38e1, 4080, 2296, 4),
    'Ultra': ('ofilm_s5kjn1_ultra', 'd28f0705f521a39226e22ddf355bc64e9ac27547750eb9f1d497eedb36958359',
              0x7a, 0, 0x38e1, 4080, 2296, 4),
}


def require(ok, what):
    if not ok:
        raise ValueError(what)


class Module:
    def __init__(self, raw):
        require(raw.startswith(b'QTI Chromatix Header') and raw[32:36] == b'\x03\0\x05\0', 'not QTI 3.5')
        start, n, section, base, size = struct.unpack_from('<5I', raw, 172)
        require(section == 1 and start + n == base and base + size <= len(raw), 'bad sections')
        self.symbols = {}
        for rec in struct.iter_unpack('<I32s6I', raw[start:base]):
            key, name, _, _, _, offset, length, _ = rec
            require(offset + length <= size and key not in self.symbols, 'bad symbol range')
            self.symbols[key] = name.rstrip(b'\0').decode(), raw[base + offset:base + offset + length]

    def get(self, key, expected):
        name, data = self.symbols[key]
        require(name == expected, f'{key}: {name} != {expected}')
        return data

    def writes(self, count, key, slave):
        raw = self.get(key, 'regSetting')
        require(len(raw) == count * 40 and count > 0, 'register count')
        result = []
        for has_sid, sid, addr, num, ref, aw, width, op, has_wait, wait in struct.iter_unpack('<10I', raw):
            target = struct.unpack('<H', self.get(sid, 'slaveAddr'))[0] if has_sid else slave
            require(target == slave and aw == 2 and num == 1 and op == 0, 'unsupported CCI operation')
            value, = struct.unpack('<I', self.get(ref, 'registerData'))
            delay = struct.unpack('<I', self.get(wait, 'delayUs'))[0] if has_wait else 0
            require(addr <= 65535 and width in (1, 2) and value < 256**width and delay <= 65535, 'range')
            result.append((addr, value, width, delay))
        return result

    def mode(self, role, meta):
        slave, reg, value, w, h, lanes = meta
        driver = struct.unpack('<173I', self.get(1, 'sensorDriverData'))
        require(driver[11:14] == (slave, 2, 2), 'probe bus changed')
        # Both JN1 modules use register 0. The OV32C proxy ID is 0.
        require(driver[14:16] == (reg, value), 'probe changed')
        require(driver[16] == (0xffff if role == 'Wide' else 0xffffffff), 'ID mask changed')
        require((driver[33], driver[38]) == ((0x3500, 0x3508) if role == 'Front' else (0x202, 0x204)),
                'integration/gain registers changed')
        _, _, count, ref = struct.unpack('<4I', self.get(driver[68], 'resolutionInfo'))
        modes = self.get(ref, 'resolutionData')
        require(count >= 3 and len(modes) == 280 * count, 'mode layout')
        mode = struct.unpack_from('<70I', modes, 2 * 280)
        stream = self.get(mode[9], 'streamConfiguration')
        dt, _, _, width, height, bits = struct.unpack_from('<6I', stream, 8)
        require((dt, width, height, bits, mode[23]) == (43, w, h, 10, lanes), 'not RAW10 mode 2')
        settle = {'Wide': 30, 'Front': 28, 'Tele': 38, 'Ultra': 38}[role]
        require(mode[26:28] == (settle, int(role == 'Wide')), 'unexpected PHY timing')
        require(struct.unpack('<I', self.get(struct.unpack_from('<I', stream, 4)[0], 'vc')) == (0,),
                'not VC0')
        init = struct.unpack('<7I', self.get(driver[125], 'initSettings'))
        if role == 'Front':
            pre = struct.unpack('<II', self.get(init[6], 'preInitSetting'))
            gateway = self.writes(*pre, slave)
            require(gateway == [(0x1000, 0, 1, 0), (0x1001, 4, 1, 0)], 'front gateway changed')
            yield 'Pre', gateway
            slave = 0x20  # per-record destination after front AON switch
        yield 'Init', self.writes(*init[1:3], slave)
        writes = self.writes(*mode[30:32], slave)
        regs = {addr: val for addr, val, _, _ in writes}
        def dimension(a):
            return (regs[a] << 8 | regs[a + 1]) if role in ('Wide', 'Front') else regs[a]
        x = 0x3808 if role == 'Front' else 0x034c
        require((dimension(x), dimension(x + 2)) == (w, h), 'sensor/DMA size mismatch')
        yield 'Mode', writes
        yield 'On', self.writes(*driver[104:106], slave)
        yield 'Off', self.writes(*driver[106:108], slave)


def render(directory):
    lines = ['/* Generated by tools/nuwa-modes.py from the local nuwa ODM. Do not reorder writes. */']
    for role, (suffix, digest, *meta) in MODULES.items():
        path = directory / f'com.qti.sensormodule.nuwa_{suffix}.bin'
        raw = path.read_bytes()
        require(hashlib.sha256(raw).hexdigest() == digest, f'unrecognized module: {path.name}')
        for phase, writes in Module(raw).mode(role, meta):
            print(role, phase, len(writes))
            name = 'kNuwa' + role + phase
            lines.append(f'static const QcomCamSensorReg {name}[] QCOM_CAM_RO_DATA = {{')
            for addr, val, width, _ in writes:
                lines.append(f'    {{ 0x{addr:04X}U, 0x{val:04X}U, {width}U }},')
            lines.append('};')
            delays = [(i, r[3]) for i, r in enumerate(writes) if r[3]]
            if delays:
                lines.append(f'static const NuwaDelay {name}Delays[] = {{')
                lines.extend(f'    {{ {i}, {us} }},' for i, us in delays)
                lines.append('};')
    return '\n'.join(lines) + '\n'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    header = Path(__file__).resolve().parents[1] / 'src/QcomCamNuwaModes.h'
    result = render(args.directory)
    if args.check:
        require(header.read_text() == result, 'stale camera data')
    else:
        header.write_bytes(result.encode('ascii'))
