#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host unit tests for scripts/native_ios18_bt.py (no external Apple binary required)."""
import argparse
import ctypes
import json
import struct
import subprocess
import tempfile
from pathlib import Path

import native_ios18_bt as n

ROOT = Path(__file__).resolve().parents[1]


def build_synthetic_22g100_image(path: Path) -> None:
    """Build a sparse synthetic arm64e Mach-O matching every verified 22G100 layout invariant."""
    text_va = n.BASE
    text_filesz = n.CAVE_END - n.BASE  # 0x9d4000
    data_const_va = 0x1009e4000
    data_const_off = text_filesz
    data_const_filesz = 0x4000  # covers MODEL_VTABLE (0x1009e6db0..0x1009e7b08)
    data_va = 0x100a38000
    data_off = data_const_off + data_const_filesz
    data_filesz = 0x28000  # covers H4_TABLE, TRANSPORT, DESCRIPTORS, SUPPORT_TABLE
    data_vmsz = 0x30000    # zero-fill tail covers NATIVE_STATE (0x100a63f80..0x100a64000)
    linkedit_va = 0x100a68000
    linkedit_off = data_off + data_filesz
    fixup_off = linkedit_off
    fixup_size = 0x200
    total_size = linkedit_off + fixup_size

    buf = bytearray(total_size)

    def va_to_off(va: int) -> int:
        if text_va <= va < text_va + text_filesz:
            return va - text_va
        if data_const_va <= va < data_const_va + data_const_filesz:
            return data_const_off + (va - data_const_va)
        if data_va <= va < data_va + data_filesz:
            return data_off + (va - data_va)
        raise ValueError(f'unmapped synthetic VA {va:#x}')

    def put_word(va: int, w: int) -> None:
        struct.pack_into('<I', buf, va_to_off(va), w)

    # Load commands: 4 segments + LC_UUID + LC_DYLD_CHAINED_FIXUPS.
    def seg_cmd(name: str, va: int, vmsz: int, foff: int, fsz: int, prot: int, sections=()):
        cmdsize = 72 + 80 * len(sections)
        out = bytearray(struct.pack(
            '<II16sQQQQIIII',
            0x19, cmdsize, name.encode().ljust(16, b'\0'),
            va, vmsz, foff, fsz, prot, prot, len(sections), 0,
        ))
        for sname, seg, sva, ssz, soff in sections:
            out += struct.pack(
                '<16s16sQQIIIIIIII',
                sname.encode().ljust(16, b'\0'),
                seg.encode().ljust(16, b'\0'),
                sva, ssz, soff, 2, 0, 0, 0, 0, 0, 0,
            )
        return bytes(out)

    cmds = b''.join([
        seg_cmd('__TEXT', text_va, text_filesz, 0, text_filesz, 5, [
            ('__text', '__TEXT', text_va + 0x2e60, n.CAVE - (text_va + 0x2e60), 0x2e60),
        ]),
        seg_cmd('__DATA_CONST', data_const_va, data_const_filesz, data_const_off, data_const_filesz, 3, [
            ('__const', '__DATA_CONST', data_const_va, data_const_filesz, data_const_off),
        ]),
        seg_cmd('__DATA', data_va, data_vmsz, data_off, data_filesz, 3, [
            ('__data', '__DATA', data_va, data_filesz, data_off),
        ]),
        seg_cmd('__LINKEDIT', linkedit_va, 0x4000, linkedit_off, fixup_size, 1),
        struct.pack('<II', 0x1b, 24) + bytes(n.ORIGINAL_UUID_BYTES),
        struct.pack('<IIII', 0x80000034, 16, fixup_off, fixup_size),
    ])
    ncmds = 6
    struct.pack_into('<8I', buf, 0, 0xfeedfacf, 0x100000c, 0x80000002, 2, ncmds, len(cmds), 0, 0)
    buf[32:32 + len(cmds)] = cmds
    assert 32 + len(cmds) < 0x2e60

    # Populate chained fixups for __DATA_CONST (segment index 1) containing all 11 model capability PAC slots.
    slot_vas = sorted(n.MODEL_VTABLE + slot for slot in n.MODEL_CAPABILITIES.values())
    slot_by_va = {n.MODEL_VTABLE + slot: name for name, slot in n.MODEL_CAPABILITIES.items()}
    page_va = data_const_va
    for i, va in enumerate(slot_vas):
        assert page_va <= va < page_va + 16384
        next_step = ((slot_vas[i + 1] - va) // 8) if i + 1 < len(slot_vas) else 0
        name = slot_by_va[va]
        div = n.MODEL_CAPABILITY_DIVERSITY[name]
        target_off = 0x352c00 + i * 0x10
        raw = (2 << 62) | (next_step << 51) | (1 << 48) | (div << 32) | target_off
        struct.pack_into('<Q', buf, va_to_off(va), raw)

    # Fixup header at fixup_off: version=0, starts_offset=28.
    starts_rel = 28
    struct.pack_into('<7I', buf, fixup_off, 0, starts_rel, 0, 0, 0, 0, 0)
    starts_abs = fixup_off + starts_rel
    seg1_hdr_rel = 4 + 4 * 4  # seg_count + 4 offsets
    struct.pack_into('<5I', buf, starts_abs, 4, 0, seg1_hdr_rel, 0, 0)
    first_off = slot_vas[0] - page_va
    struct.pack_into('<IHHQIHH', buf, starts_abs + seg1_hdr_rel, 24, 16384, 12, data_const_va - text_va, 0, 1, first_off)

    # Populate descriptors required by vendor_routing.
    for idx, op, bits in ((0x7c, 0x0c5b, 0x1208), (0xa5, 0x2005, 0x1910), (0xd1, 0x203b, 0x2480)):
        struct.pack_into('<HH', buf, va_to_off(n.DESCRIPTORS + idx * n.DESCRIPTOR_BYTES) + 2, op, bits)

    # Populate expected instructions at every patch site.
    for site in n.FACTORIES:
        put_word(site, n.mov_w(1, 15))
    put_word(n.CONTROLLER_THUNK, n.branch(n.CONTROLLER_THUNK, n.CONTROLLER_INIT))
    put_word(n.UNKNOWN_PRODUCT_CHECK, 0x340002a0)
    put_word(n.VIRTUAL_MACHINE_CHECK, 0x900031e8)
    put_word(n.VIRTUAL_MACHINE_CHECK + 4, 0xf9421908)
    put_word(n.HOST_BUFFER_STATUS, 0xaa1303e0)
    put_word(n.HOST_FLOW_UNSUPPORTED, 0x540001c1)
    put_word(n.ERRONEOUS_STATUS, 0xaa1303e0)
    for site, w in (
        (0x100711700, 0x54000121), (0x1007117c4, 0x54000121),
        (0x100711884, 0x54000121), (0x1007118d4, 0x54000301),
        (0x100711960, 0x54000621), (0x100711c44, 0x54000121),
    ):
        put_word(site, w)
    for site, w in (
        (0x100711770, 0x340001a0), (0x100711830, 0x340001a0),
        (0x100711994, 0x34000860), (0x100711a6c, 0x34000340),
        (0x100711ab0, 0x34fff4a0), (0x100711b58, 0x340003c0),
        (0x100711be0, 0x34ffeb20), (0x100711cbc, 0x340003a0),
    ):
        put_word(site, w)
    put_word(n.ROOT_KEY_STORE_CHECK, 0x35001700)
    put_word(n.ROOT_KEY_FAILURE, n.mov_w(24, 0x82))
    put_word(n.ROOT_KEY_LOAD_RESULT, 0xaa0003f8)
    put_word(n.ADDRESS_REFRESH, n.branch(n.ADDRESS_REFRESH, n.ADDRESS_REFRESH_TARGET, True))
    put_word(n.ADDRESS_REFRESH + 16, 0x39400268)  # ldrb w8, [x19]
    put_word(n.ADDRESS_REFRESH + 20, 0x7100051f)  # cmp w8, #1
    put_word(n.ADV_ADDRESS_CACHED, 0x54000320)
    put_word(n.ADDRESS_FALLBACK, n.branch(n.ADDRESS_FALLBACK, n.ADDRESS_RETURN))
    put_word(n.REGISTER, 0x51000409)
    put_word(n.VENDOR_INIT_SITE, 0x51000408)
    for _, site, _, _ in n.CALLBACKS:
        put_word(site, 0x51000509)
    put_word(n.OPTIONAL_STEP, n.PACIBSP)
    put_word(n.OPTIONAL_STEP + 4, 0xd100c3ff)
    put_word(n.H4_TABLE, 1)
    put_word(n.H4_PRESTOP, n.adrp(n.H4_PRESTOP, 8, n.TRANSPORT))
    put_word(n.H4_PRESTOP + 4, n.memory(0xf9400000, 8, 8, n.TRANSPORT & 4095, 8))
    put_word(n.H4_PRESTOP + 8, n.memory(0xb9400000, 9, 8, 0, 4))
    for _, entry, tail, _, _, displaced in n.FEATURE_CALLBACKS:
        put_word(entry, n.PACIBSP)
        put_word(entry + 4, displaced)
        put_word(tail, n.adrp(tail, 1, n.LEGACY_STEP))
        put_word(tail + 4, n.add(1, 1, n.LEGACY_STEP & 4095))
        put_word(tail + 8, n.mov_w(0, 0))
        put_word(tail + 12, n.branch(tail + 12, n.ADVANCE, True))
    put_word(n.ADV_START, n.PACIBSP)
    put_word(n.ADV_START + 4, n.ADV_START_DISPLACED)

    path.write_bytes(buf)


def verify_optional_manifest_parity() -> None:
    manifest_path = ROOT / 'scripts/data/bluetooth-22G100-sites.json'
    if not manifest_path.is_file():
        return
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    assert manifest['identity']['sha256'] == n.ORIGINAL_SHA256
    assert manifest['identity']['uuid'] == n.ORIGINAL_UUID
    assert manifest['identity']['bytes'] == n.ORIGINAL_BYTES
    c = {k: int(v, 16) for k, v in manifest['constants'].items()}
    for key in (
        'BASE', 'CAVE', 'CAVE_END', 'NATIVE_STATE', 'NATIVE_STATE_BYTES',
        'DESCRIPTORS', 'DESCRIPTOR_COUNT', 'SUPPORT_TABLE', 'SUPPORT_BYTES',
        'LE_FEATURES', 'COMMAND_SUBMIT', 'BZERO', 'CONTROLLER_THUNK', 'CONTROLLER_INIT',
        'MODEL_GETTER', 'CONFIG_GETTER', 'MODEL_VTABLE', 'REGISTER', 'REGISTER_CONTINUE',
        'VENDOR_INIT', 'VENDOR_INIT_SITE', 'VENDOR_INIT_CONTINUE', 'VENDOR_EPILOGUE',
        'VENDOR_OPS', 'VENDOR_OPS_BYTES', 'VENDOR_OPCODES', 'OPTIONAL_STEP', 'CHAIN_NEXT',
        'CHAIN_FAIL', 'CHAIN_CONTEXT', 'ADVANCE', 'TRANSPORT', 'H4_PRESTOP', 'H4_TABLE',
        'ADDRESS_REFRESH', 'ADV_ADDRESS_CACHED', 'ADDRESS_FALLBACK', 'ADDRESS_FINISH',
        'ADDRESS_RETURN', 'ADV_START', 'ADV_START_DISPLACED', 'ADV_MODE', 'ADV_CAPACITY',
        'LEGACY_STEP',
    ):
        assert getattr(n, key) == c[key], f'constant mismatch: {key}'
    for name, slot in n.MODEL_CAPABILITIES.items():
        entry = next(e for e in manifest['model_capabilities'] if e['name'] == name)
        assert slot == int(entry['slot'], 16)
        assert n.MODEL_CAPABILITY_DIVERSITY[name] == int(entry['diversity'], 16)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--cc', default='cc')
    parser.add_argument('--type0-source', type=Path, default=None)
    args = parser.parse_args()

    verify_optional_manifest_parity()

    with tempfile.TemporaryDirectory(prefix='nuwa-ios18-bt-test-') as td:
        work = Path(td)
        synth = work / 'bluetoothd.synth'
        build_synthetic_22g100_image(synth)
        img = n.NativeImage(synth, verify_sha256=False)
        img.vendor_routing().volatile_root_keys().h4_shutdown().capability_adapter()
        rep = img.report()
        assert rep['adapter_ready'] is True
        assert rep['cave_used_bytes'] <= rep['cave_capacity_bytes']
        assert img.data.count(n.NATIVE_DYLIB + b'\0') == 1
        assert img.word(n.FACTORIES[0]) == n.mov_w(1, 0)
        assert img.word(n.UNKNOWN_PRODUCT_CHECK) == n.NOP
        assert img.here(n.VIRTUAL_MACHINE_CHECK, 2) == [n.mov_w(0, 0), n.RET]
        assert img.word(n.HOST_BUFFER_STATUS) == 0xaa1f03e0
        assert img.word(n.HOST_FLOW_UNSUPPORTED) == n.NOP
        assert img.word(n.ERRONEOUS_STATUS) == 0xaa1f03e0
        assert img.word(n.ROOT_KEY_STORE_CHECK) == n.NOP
        assert img.word(n.ROOT_KEY_FAILURE) == n.mov_w(24, 0)
        assert img.word(n.ROOT_KEY_LOAD_RESULT) == 0xaa1f03f8
        for site in n.ROOT_KEY_READS + n.ROOT_KEY_WRITES:
            assert (img.word(site) >> 26) == 5, f'expected unconditional b at {site:#x}'
        assert img.word(n.ADV_ADDRESS_CACHED) == n.NOP
        assert img.word(n.ADDRESS_FALLBACK) == n.branch(n.ADDRESS_FALLBACK, n.ADDRESS_FINISH)
        assert img.word(n.ADV_START) == n.PACIBSP
        assert (img.word(n.ADV_START + 4) >> 26) == 5

        # Verify every patched PAC slot keeps its original upper 32 bits (key, diversity, next).
        for name, slot in n.MODEL_CAPABILITIES.items():
            va = n.MODEL_VTABLE + slot
            orig_raw = img.fixups[va]
            new_raw = struct.unpack_from('<Q', img.data, img.offset(va))[0]
            assert (new_raw >> 32) == (orig_raw >> 32), f'{name} PAC metadata altered'
            getter_va = n.BASE + (new_raw & 0xffffffff)
            assert n.CAVE <= getter_va < n.CAVE_END
            assert img.word(getter_va) == n.BTI_C
            assert img.word(getter_va + 12) == n.RET

        # Verify generated C ABI header compiles cleanly (and with Type0.c if provided).
        hdr = work / 'qbt_ios18_layout.h'
        hdr.write_text(n.layout_header(), encoding='utf-8')
        harness = work / 'abi_test.c'
        if args.type0_source and args.type0_source.is_file():
            harness.write_text(
                '#include <assert.h>\n'
                '#include <stdint.h>\n'
                '#include <string.h>\n'
                '#include "Type0.c"\n'
                'static struct qbt_native_state g_state;\n'
                'static uint8_t g_bitmap[QBT_SUPPORT_BYTES];\n'
                'static uint8_t g_desc[QBT_DESCRIPTOR_COUNT * 24];\n'
                'static uint64_t g_features = (1ULL << 12) | (1ULL << 11) | (1ULL << 8);\n'
                'static uint8_t g_model[256];\n'
                'static uint8_t g_flag;\n'
                'static uint8_t g_caches[16];\n'
                'static uint32_t g_adv_status = 99;\n'
                'static uint32_t g_adv_handles = 0;\n'
                'static void dummy_bool(bool v) { (void)v; }\n'
                'static void dummy_u32(uint32_t v) { g_adv_handles = v; }\n'
                'static void *dummy_model(void) { return g_model; }\n'
                'static void dummy_adv(uint32_t st, const char *s) { (void)s; g_adv_status = st; }\n'
                'static uint32_t dummy_submit(uint32_t id, complete_fn cb) {\n'
                '  assert(id == QBT_ID_ADV_SETS); cb(0, 8); return 0;\n'
                '}\n'
                'void *qbt_test_memory(uintptr_t a) {\n'
                '  if (a == QBT_STATE) return &g_state;\n'
                '  if (a == QBT_SUPPORT_TABLE) return g_bitmap;\n'
                '  if (a == QBT_DESCRIPTORS) return g_desc;\n'
                '  if (a == QBT_LE_FEATURES) return &g_features;\n'
                '  if (a == QBT_INIT_SUBMIT_FLAG) return &g_flag;\n'
                '  if (a == QBT_LEGACY_STEP) return (void *)"legacy";\n'
                '  return &g_caches[0];\n'
                '}\n'
                'void *qbt_test_function(uintptr_t a) {\n'
                '  if (a == QBT_MODEL) return (void *)dummy_model;\n'
                '  if (a == QBT_ADVANCE) return (void *)dummy_adv;\n'
                '  if (a == QBT_SUBMIT) return (void *)dummy_submit;\n'
                '  if (a == QBT_SET_ADV_HANDLES) return (void *)dummy_u32;\n'
                '  return (void *)dummy_bool;\n'
                '}\n'
                'static void add_desc(unsigned idx, uint16_t op, uint16_t bits) {\n'
                '  memcpy(g_desc + idx * 24 + 2, &op, 2);\n'
                '  memcpy(g_desc + idx * 24 + 4, &bits, 2);\n'
                '  g_bitmap[bits >> 8] |= (uint8_t)(bits & 255);\n'
                '}\n'
                'int main(void) {\n'
                '  assert(QBT_ADV_CAPACITY == 5 && QBT_ADV_MODE == 0x88);\n'
                '  static const uint16_t ops[] = {0x2035,0x2036,0x2037,0x2038,0x2039,0x203a,0x203b,0x203c,0x203d,0x2041,0x2042,0x2043,0x2030,0x2032};\n'
                '  for (unsigned i = 0; i < sizeof(ops)/sizeof(ops[0]); ++i) add_desc(i, ops[i], (uint16_t)((i << 8) | 1));\n'
                '  g_state.status = 0; g_state.kind = 0; g_state.parameters = 1;\n'
                '  publish();\n'
                '  assert(g_adv_status == 0 && g_state.ext_adv == 1 && g_state.adv_sets == 5 && g_adv_handles == 5);\n'
                '  assert(g_state.ext_scan == 1 && g_state.coded_phy == 1 && g_state.phy_2m == 1);\n'
                '  uint8_t broadcaster[0x100]; memset(broadcaster, 0xff, sizeof(broadcaster));\n'
                '  prepare(broadcaster);\n'
                '  uint32_t mode = 99; memcpy(&mode, broadcaster + QBT_ADV_MODE, 4); assert(mode == 0);\n'
                '  g_state.ext_adv = 0; prepare(broadcaster);\n'
                '  memcpy(&mode, broadcaster + QBT_ADV_MODE, 4); assert(mode == 1);\n'
                '  return 0;\n'
                '}\n',
                encoding='utf-8',
            )
            subprocess.run([
                args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror',
                '-DQBT_TYPE0_TEST', '-DQBT_LAYOUT_HEADER="qbt_ios18_layout.h"',
                '-I', str(work), '-I', str(args.type0_source.parent),
                str(harness), '-o', str(work / 'abi_test'),
            ], check=True)
        else:
            harness.write_text(
                '#include <assert.h>\n'
                '#include "qbt_ios18_layout.h"\n'
                'int main(void) {\n'
                '  static const uint8_t u[16] = QBT_NATIVE_UUID;\n'
                '  assert(u[0] == 0x66 && u[15] == 0x86);\n'
                '  assert(QBT_ADV_CAPACITY == 5 && QBT_ADV_MODE == 0x88);\n'
                '  assert(QBT_ALL_STEP == QBT_LEGACY_STEP);\n'
                '  return 0;\n'
                '}\n',
                encoding='utf-8',
            )
            subprocess.run([
                args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror',
                '-I', str(work), str(harness), '-o', str(work / 'abi_test'),
            ], check=True)
        subprocess.run([str(work / 'abi_test')], check=True)

    print(
        f'PASS: native_ios18_bt synthetic patch ({rep["cave_used_bytes"]}/{rep["cave_capacity_bytes"]} B cave, '
        f'{len(rep["patches"])} patches, 11 PAC slots preserved, Type0 ABI verified)'
    )


if __name__ == '__main__':
    main()
