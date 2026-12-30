#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Negative tests for the read-only 22G100 site validator. Never writes an image."""
import argparse
import copy
import ctypes
import hashlib
import importlib.util
import json
from pathlib import Path

spec = importlib.util.spec_from_file_location('site_validator', Path(__file__).with_name('check-bluetooth-22G100-sites.py'))
v = importlib.util.module_from_spec(spec)
spec.loader.exec_module(v)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('--manifest', type=Path, default=Path(__file__).with_name('data') / 'bluetooth-22G100-sites.json')
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    original = args.image.read_bytes()
    manifest = json.loads(args.manifest.read_text(encoding='utf-8'))
    baseline = v.validate(original, manifest)
    cases = []

    def reject(label, mutate=None, data=None):
        candidate = copy.deepcopy(manifest)
        if mutate:
            mutate(candidate)
        try:
            v.validate(original if data is None else data, candidate)
        except ValueError as error:
            cases.append(dict(name=label, rejected=str(error)))
        else:
            raise AssertionError('Accepted invalid case: ' + label)

    bad = bytearray(original)
    block = next(b for b in manifest['site_blocks'] if b['name'] == 'broadcaster_start')
    bad[int(block['file_offset'], 16) + 4] ^= 1
    reject('single instruction changed', data=bytes(bad))
    reject('image truncated', data=original[:-1])
    reject('wrong UUID', lambda m: m['identity'].update(uuid='00000000-0000-0000-0000-000000000000'))
    reject('wrong original bytes', lambda m: m['site_blocks'][0].update(expected_hex='00' * m['site_blocks'][0]['size']))
    reject('wrong PAC metadata', lambda m: m['model_capabilities'][0].update(raw='0x8000000000000000'))
    reject('descriptor base shifted by three', lambda m: m['constants'].update(DESCRIPTORS='0x100a3c530'))
    reject('wrong command index', lambda m: m['descriptors'][0].update(index='0x0'))
    reject('cave overlaps live text', lambda m: m['constants'].update(CAVE='0x100007fd4'))
    reject('state overlaps a DATA section', lambda m: m['constants'].update(NATIVE_STATE='0x100a28000'))
    reject('six advertising records', lambda m: m['constants'].update(ADV_CAPACITY='0x6'))
    reject('configuration/model conflated', lambda m: m['constants'].update(MODEL_GETTER=m['constants']['CONFIG_GETTER']))
    reject('invented second feature callback', lambda m: m['callbacks'].append(dict(m['callbacks'][0], kind=1)))
    reject('wrong load command bounds', lambda m: m['guards'].update(first_text_section='0x2d10'))

    class State(ctypes.Structure):
        _fields_ = [('publish', ctypes.c_uint64), ('prepare', ctypes.c_uint64),
                    ('capabilities', ctypes.c_ubyte * 10), ('reserved', ctypes.c_ubyte * 2),
                    ('adv_sets', ctypes.c_uint32), ('tail', ctypes.c_ubyte * 32),
                    ('status', ctypes.c_uint32), ('kind', ctypes.c_uint32), ('parameters', ctypes.c_uint64)]

    v.require((State.capabilities.offset, State.adv_sets.offset, State.status.offset, State.kind.offset,
               State.parameters.offset, ctypes.sizeof(State)) == (16, 28, 64, 68, 72, 80), 'state ABI')
    # Arithmetic models derived from the original instructions, not AArch64 emulation.
    for chip, valid in [(0, False), (1, True), (1999, True), (2000, True),
                        (5999, True), (6000, True), (6001, False), (0xffffffff, False)]:
        v.require(((((chip - 1) & 0xffffffff) >> 4) <= 0x176) == valid, 'stock registration boundary')
    for mode, multiple in [(0, True), (1, False), (2, True), (3, False)]:
        v.require(((mode & 0xfffffffd) == 0) == multiple, 'advertising mode model')
    v.require(args.image.read_bytes() == original, 'source image changed')
    report = dict(passed=True, baseline=baseline, negative_cases=cases, ABI_offsets_passed=True,
                  registration_boundary_model_cases=8, mode_model_cases=4, source_unchanged=True,
                  source_sha256=hashlib.sha256(original).hexdigest(), instruction_emulation_executed=False,
                  patch_implemented=False, hardware_verified=False)
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(f'PASS: {len(cases)} rejected negative cases; state ABI; 8 registration + 4 mode arithmetic models; source unchanged')


if __name__ == '__main__':
    main()
