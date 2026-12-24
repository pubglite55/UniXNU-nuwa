#!/usr/bin/env python3
"""Static checks for board.toml boot-argument budgets and iOS 27 override alignment.

Verifies the 22G100 default kernel_args/extra_entries stay within the 1000 B command-line budget
(the boot arg -v was dropped to make room for sensors=115, 12 B including the separator; default is
985 B and default+confirm_args is 998 B). The default now carries sensors=371 (0x173: 0x73 streams +
orientation + light + proximity plus 0x100 for the sensor-PD FastRPC reverse file service; still 11
characters, so the budgets are unchanged). The iOS 27 24A446 override aligns GPU scheduling with the
GpuPowerProbe defaults (gpu-preempt=2, gpu-dcvs-min=1) while retaining its donor-profile logical
geometry, and its USB debug entry drops log-gpu/wallpaper-freeze and stays within the budget.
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
    base_args = board['payload']['kernel_args']
    base_cmdline = ' '.join(base_args)
    require(len(base_cmdline) == 985, f'22G100 default kernel_args changed: {len(base_cmdline)} != 985 B')
    confirm_args = board['payload'].get('install', {}).get('confirm_args', [])
    confirm_cmdline = ' '.join(base_args + confirm_args)
    require(len(confirm_cmdline) < 1000,
            f'22G100 default+confirm kernel_args {len(confirm_cmdline)} B >= 1000 B')
    require('sensors=371' in base_args and 'sensors=115' not in base_args,
            '22G100 default must enable sensors=371 (0x173: streams + orientation + ALS + proximity + 0x100 FastRPC '
            'reverse file service; rollback to sensors=115)')
    require('gpu-preempt=1' not in base_args, '22G100 default must not pin gpu-preempt=1')
    require({'usb=2', 'aks-sls=3', 'log-sys=1', 'log-audio=1', 'charge-auth=0', 'cpufreq-boost-ms=350', 'cpufreq-frame-ms=180'} <= set(base_args),
            '22G100 default is missing required USB/audio baseline args')
    require('wallpaper-freeze=1' in base_args, '22G100 default must keep wallpaper-freeze=1')
    require('fb-logical-w=1284' in base_args and 'fb-logical-h=2778' in base_args,
            '22G100 default fb-logical must stay 1284x2778')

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
    require(sizes['xnu-usb-debug'] == 982, f'22G100 xnu-usb-debug changed: {sizes["xnu-usb-debug"]} != 982 B')
    require(sizes['xnu-ids'] == 996, f'22G100 xnu-ids changed: {sizes["xnu-ids"]} != 996 B')

    overrides = board.get('os_overrides', {})
    for name, override in overrides.items():
        payload = override.get('payload', {})
        args = payload.get('kernel_args')
        if args is None:
            continue
        cmdline = ' '.join(args)
        require(len(cmdline) < 1000, f'{name} override kernel_args {len(cmdline)} B >= 1000 B')
        sizes[name] = len(cmdline)
        override_confirm = payload.get('install', {}).get('confirm_args', confirm_args)
        override_confirm_cmdline = ' '.join(args + override_confirm)
        require(len(override_confirm_cmdline) < 1000,
                f'{name} override+confirm kernel_args {len(override_confirm_cmdline)} B >= 1000 B')
        sizes[f'{name}+confirm'] = len(override_confirm_cmdline)
        for extra in payload.get('extra_entries', []):
            merged = merged_cmdline(args, extra)
            require(len(merged) < 1000,
                    f'{name} extra_entry {extra.get("id")} cmdline {len(merged)} B >= 1000 B')
            sizes[f'{name}/{extra.get("id")}'] = len(merged)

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
    require(len(merged27) == 983, f'ios-27.0.1-24A446 xnu-usb-debug changed: {len(merged27)} != 983 B')

    summary = ', '.join(f'{k}={v}' for k, v in sizes.items())
    print(f'PASS: board.toml boot-arg budgets and iOS 27 override alignment ({summary} B)')


if __name__ == '__main__':
    main()
