#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Static checks for board.toml boot-argument budgets, the 16 KiB CPU page guard and iOS 27 override alignment.

D93AP is the default (692 B, 705 B with confirmation). Keep the raw D64AP reference table separate.
The 12 offline-* switches (290 B) moved into PE_builtin_boot_args, so the reference is 712 B and
725 B with confirmation (the base carries sensors=1011, 0x3f3: 0x73 streams + orientation + light +
proximity, 0x80 sensor-only descriptor, 0x100 sensor-PD FastRPC reverse file service and 0x200 compass/device
motion, plus sensors-prox-on=1). The iOS 27 24A446 override
aligns GPU scheduling with the GpuPowerProbe defaults (gpu-preempt=2, gpu-dcvs-min=1) while retaining its
donor-profile logical geometry, and its USB debug entry drops log-gpu/wallpaper-freeze and stays within the
budget. The usb_debug workflow rewrite (usb=2 -> qcom-usb-debug=1 + qcom-usb-ctl=1) is rendered here and
must also stay under 1000 B.
"""
from pathlib import Path
import tomllib

ROOT = Path(__file__).resolve().parents[1]


def require(condition, message):
    if not condition:
        raise SystemExit(f'check-board-overrides: FAILED: {message}')


def merged_cmdline(kernel_args, extra):
    add_list = list(extra.get('add_args', extra.get('args', [])))
    drop = set(extra.get('drop_args', [])) | {a.split('=', 1)[0] for a in add_list}
    kept = [a for a in kernel_args if a not in drop and a.split('=', 1)[0] not in drop]
    return ' '.join(kept + add_list)


def main():
    text = (ROOT / 'board.toml').read_text(encoding='utf-8')
    board = tomllib.loads(text)
    arch_page = board.get('arch', {}).get('page_size')
    require(arch_page == 16384, f'[arch] page_size must be the native 16 KiB CPU page size, got {arch_page!r}')
    base_args = board['payload']['kernel_args']
    base_cmdline = ' '.join(base_args)
    require(len(base_cmdline) == 712, f'D64AP base kernel_args changed: {len(base_cmdline)} != 712 B')
    confirm_args = board['payload'].get('install', {}).get('confirm_args', [])
    confirm_cmdline = ' '.join(base_args + confirm_args)
    require(len(confirm_cmdline) == 725,
            f'D64AP base+confirm kernel_args changed: {len(confirm_cmdline)} != 725 B')
    require(not any(arg.startswith('offline-') for arg in base_args),
            'D64AP base must not carry offline-* args; they live in PE_builtin_boot_args')
    require('sensors=1011' in base_args and 'sensors=371' not in base_args and 'sensors=115' not in base_args,
            'D64AP base must enable sensors=1011 (0x3f3: streams + orientation + ALS + proximity + 0x80 '
            'sensor-only + 0x100 FastRPC reverse file service + 0x200 compass; rollback to sensors=115)')
    require('sensors-prox-on=1' in base_args,
            'D64AP base must keep proximity streaming on with sensors-prox-on=1')
    require('gpu-preempt=1' not in base_args, 'D64AP base must not pin gpu-preempt=1')
    require({'usb=2', 'aks-sls=3', 'log-sys=1', 'log-audio=1', 'charge-auth=0', 'cpufreq-boost-ms=350', 'cpufreq-frame-ms=180'} <= set(base_args),
            'D64AP base is missing required USB/audio baseline args')
    require('wallpaper-freeze=1' not in base_args,
            'D64AP base must allow live dynamic wallpapers (wallpaper-freeze=1 stays opt-in)')
    require('ca-free-wakeup=1' in base_args,
            'D64AP base must enable ca-free-wakeup=1 for 120fps CADisplayLink pacing')
    require('fb-logical-w=1284' in base_args and 'fb-logical-h=2778' in base_args,
            'D64AP base fb-logical must stay 1284x2778')

    base_extras = {entry['id']: entry for entry in board['payload'].get('extra_entries', [])}
    require('xnu-usb-debug' in base_extras and 'xnu-ids' in base_extras, '22G100 extra_entries missing')
    require('log-gpu' in base_extras['xnu-usb-debug'].get('drop_args', []) and
            'wallpaper-freeze' in base_extras['xnu-usb-debug'].get('drop_args', []),
            '22G100 xnu-usb-debug must drop log-gpu and wallpaper-freeze')
    sizes = {'default': len(base_cmdline), 'default+confirm': len(confirm_cmdline)}
    for name, entry in base_extras.items():
        size = len(merged_cmdline(base_args, entry))
        sizes[name] = size
        require(size < 1000, f'22G100 extra_entry {name} cmdline {size} B >= 1000 B')
    require(sizes['xnu-usb-debug'] == 728, f'22G100 xnu-usb-debug changed: {sizes["xnu-usb-debug"]} != 728 B')
    require(sizes['xnu-ids'] == 723, f'22G100 xnu-ids changed: {sizes["xnu-ids"]} != 723 B')
    require('xnu-daily' in base_extras and 'log' in base_extras['xnu-daily'].get('drop_args', []) and
            {'log=1', 'log-period-ms=10000'} <= set(base_extras['xnu-daily'].get('add_args', [])),
            '22G100 xnu-daily must drop log and add log=1 + log-period-ms=10000')
    require(sizes['xnu-daily'] == 732, f'22G100 xnu-daily changed: {sizes["xnu-daily"]} != 732 B')

    # The package.yml usb_debug rewrite swaps the default entry's usb=2 for the two qcom-usb args.
    require(base_args.count('usb=2') == 1, 'D64AP base must carry exactly one usb=2 entry')
    require(text.count('  "usb=2",\n') == 1, 'board.toml must have exactly one "usb=2" line for package.yml usb_debug rewrite')
    require(text.count('  "sensors=1011",\n') == 1, 'CI baseband rewrite needs one unambiguous default anchor')
    usb_debug_args = []
    for arg in base_args:
        if arg == 'usb=2':
            usb_debug_args += ['qcom-usb-debug=1', 'qcom-usb-ctl=1']
        else:
            usb_debug_args.append(arg)
    usb_debug_cmdline = ' '.join(usb_debug_args)
    sizes['usb_debug'] = len(usb_debug_cmdline)
    require(len(usb_debug_cmdline) == 738,
            f'22G100 usb_debug rewrite changed: {len(usb_debug_cmdline)} != 738 B')
    require(len(usb_debug_cmdline) < 1000, '22G100 usb_debug rewrite reaches the 1000 B command-line limit')
    usb_debug_confirm_cmdline = ' '.join(usb_debug_args + confirm_args)
    sizes['usb_debug+confirm'] = len(usb_debug_confirm_cmdline)
    require(len(usb_debug_confirm_cmdline) == 751,
            f'22G100 usb_debug+confirm rewrite changed: {len(usb_debug_confirm_cmdline)} != 751 B')
    require(len(usb_debug_confirm_cmdline) < 1000, '22G100 usb_debug+confirm reaches 1000 B limit')
    require('usb=2' not in usb_debug_args and {'qcom-usb-debug=1', 'qcom-usb-ctl=1'} <= set(usb_debug_args),
            '22G100 usb_debug rewrite must replace usb=2 with qcom-usb-debug=1 and qcom-usb-ctl=1')

    # Everything above describes the unmerged table, not the selected OS.
    sizes = {f'D64AP-reference/{key}': size for key, size in sizes.items()}
    overrides = board.get('os_overrides', {})
    for name, override in overrides.items():
        payload = override.get('payload', {})
        args = payload.get('kernel_args')
        if args is None:
            continue
        cmdline = ' '.join(args)
        sizes[name] = len(cmdline.encode('utf-8'))
        require(sizes[name] < 1000, f'{name} override kernel_args {sizes[name]} B >= 1000 B')
        override_confirm = payload.get('install', {}).get('confirm_args', confirm_args)
        override_confirm_cmdline = ' '.join(args + override_confirm)
        confirm_bytes = len(override_confirm_cmdline.encode('utf-8'))
        require(confirm_bytes < 1000, f'{name} override+confirm kernel_args {confirm_bytes} B >= 1000 B')
        sizes[f'{name}+confirm'] = confirm_bytes
        # UniXNU replaces arrays, but an absent menu inherits every base entry.
        menu = payload.get('extra_entries', board['payload'].get('extra_entries', []))
        for extra in menu:
            merged = merged_cmdline(args, extra)
            size = len(merged.encode('utf-8'))
            require(size < 1000, f'{name} extra_entry {extra["id"]} cmdline {size} B >= 1000 B')
            sizes[f'{name}/{extra["id"]}'] = size

    from d93_profile import check_overlay
    check_overlay(board)
    pro = 'ios-18.6.2-22G100-d93ap'
    for suffix, size in {'': 712, '+confirm': 725, '/xnu-usb-debug': 728,
                         '/xnu-ids': 723, '/xnu-daily': 732}.items():
        require(sizes.get(pro + suffix) == size, f'{pro}{suffix} budget/entry changed: got {sizes.get(pro + suffix)} != {size}')

    ios27 = overrides.get('ios-27.0.1-24A446', {}).get('payload', {})
    args27 = ios27.get('kernel_args', [])
    require(args27, 'ios-27.0.1-24A446 kernel_args missing')
    require('gpu-preempt=2' in args27 and 'gpu-preempt=1' not in args27,
            'ios-27.0.1-24A446 must use gpu-preempt=2 (no gpu-preempt=1)')
    require('gpu-dcvs-min=1' in args27 and 'gpu-dcvs-min=8' not in args27,
            'ios-27.0.1-24A446 must use gpu-dcvs-min=1 (no gpu-dcvs-min=8)')
    require('sensors=115' in args27, 'ios-27.0.1-24A446 must enable sensors=115')
    require('fb-logical-w=1320' in args27 and 'fb-logical-h=2868' in args27,
            'ios-27.0.1-24A446 donor-profile fb-logical 1320x2868 must be retained or changed with display rects')
    require('donor-profile 1320x2868' in text,
            'ios-27.0.1-24A446 fb-logical 1320x2868 divergence must stay documented in board.toml')
    extra27 = {entry['id']: entry for entry in ios27.get('extra_entries', [])}
    require('xnu-usb-debug' in extra27, 'ios-27.0.1-24A446 xnu-usb-debug missing')
    drop27 = extra27['xnu-usb-debug'].get('drop_args', [])
    for arg in ('usb', 'log-gpu', 'wallpaper-freeze'):
        require(arg in drop27, f'ios-27.0.1-24A446 xnu-usb-debug must drop {arg}')
    merged27 = merged_cmdline(args27, extra27['xnu-usb-debug'])
    require(len(merged27) == 693, f'ios-27.0.1-24A446 xnu-usb-debug changed: {len(merged27)} != 693 B')
    require(sizes['ios-27.0.1-24A446'] == 690,
            f'ios-27.0.1-24A446 kernel_args changed: {sizes["ios-27.0.1-24A446"]} != 690 B')
    require([arg for arg in args27 if arg.startswith('offline-')] == ['offline-mobile-graphics-client=1'],
            'ios-27.0.1-24A446 must keep only offline-mobile-graphics-client=1 on the command line')

    sizes = {'default': sizes[pro], 'default+confirm': sizes[pro + '+confirm'], **sizes}
    summary = ', '.join(f'{k}={v}' for k, v in sizes.items())
    print(f'PASS: board.toml boot-arg budgets, D93AP isolation and iOS 27 override alignment ({summary} B)')


if __name__ == '__main__':
    main()
