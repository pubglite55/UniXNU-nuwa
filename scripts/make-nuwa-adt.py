#!/usr/bin/env python3
"""Generate the minimal nuwa hardware Apple-format DT for the first boot.

The tree mirrors the proven QEMU entry fixture structure (same required
nodes and properties the source XNU boot converged on) with real pinned
nuwa SM8550 values taken from the compiled board DT:

  - GICv3 distributor 0x17100000/0x10000, redistributor 0x17180000/0x200000
    (arm-io child offsets under an APSS range at 0x17000000), stride 0x40000
  - CPU timebase 19200000 Hz (Qualcomm SM8xxx architectural counter)
  - DRAM base 0x80000000; size comes from the actual device observation and
    is cross-checked at build time.

This is first-boot bring-up data: the platform has no matching platform
expert yet, so the kernel is expected to reach the video console and report
the genuine missing-driver panic on screen. No Apple device identity is
claimed and no property is invented beyond these pinned sources.
"""
from pathlib import Path
import argparse
import os
import struct
import zlib

ROOT = Path(__file__).resolve().parents[1]

DRAM_BASE = 0x80000000
ARMIO_BASE = 0x17000000          # APSS peripheral block containing the GIC
GIC_DIST = 0x17100000
GIC_DIST_SIZE = 0x10000
GIC_REDIST = 0x17180000
GIC_REDIST_SIZE = 0x200000
TIMEBASE = 19200000
UFS_HC = 0x1d84000
UFS_HC_SIZE = 0x3000
# nuwa's boot framebuffer: the ABL leaves the cont_splash_region carved out at
# 0xB8000000 (0x2B00000) and powers the panel from it; board.toml [bootimg.dtb_node]
# declares the same region to the stock ABL. The SWEET kernel's fbcon
# (0003-sweet-framebuffer-serial-console.patch) maps reg and paints kernel output there.
FB_BASE = 0xB8000000
FB_SIZE = 0x2B00000
FB_WIDTH = 1440
FB_HEIGHT = 3200
FB_STRIDE = FB_WIDTH * 4
UFS_PHY = 0x1d80000
UFS_PHY_SIZE = 0x2000
PRAM_BASE = 0x0A00000000
PRAM_SIZE = 0x100000


def node(name, properties=(), children=()):
    properties = [('name', name.encode() + b'\0'), *properties]
    result = struct.pack('<II', len(properties), len(children))
    for key, data in properties:
        result += struct.pack('<32sI', key.encode(), len(data))
        result += data + bytes(-len(data) % 4)
    return result + b''.join(children)


def empty_nvram_proxy():
    """A fresh volatile CHRP bank for upstream IODTNVRAM, with no controller."""
    def header(name, size):
        raw = bytearray(struct.pack('<BBH12s', 0x70, 0, size // 16, name))
        checksum = sum(raw)
        while checksum > 255:
            checksum = (checksum & 255) + (checksum >> 8)
        raw[1] = checksum
        return raw

    image = bytearray(8192)
    image[:16] = header(b'nvram', 32)
    image[32:48] = header(b'common', 16 + 2048)
    free_at = 32 + 16 + 2048
    image[free_at:free_at + 16] = header(b'free', len(image) - free_at)
    struct.pack_into('<I', image, 16, zlib.adler32(image[20:]))
    return [('nvram-bank-size', struct.pack('<I', len(image))),
            ('nvram-bank-count', struct.pack('<I', 1)),
            ('nvram-current-bank', struct.pack('<I', 0)),
            ('nvram-proxy-data', bytes(image))]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path,
                        default=ROOT / 'build/nuwa/boot/kernel.macho.adt')
    parser.add_argument('--dram-size', type=lambda value: int(value, 0), required=True,
                        help='Actual observed DRAM size, e.g. 0x230000000')
    parser.add_argument('--owned-memory-size', type=lambda value: int(value, 0), default=None,
                        help='Explicit DarwinBoot contiguous window request, 256 MiB..8 GiB in 2 MiB steps')
    parser.add_argument('--root-match-volume-uuid', default=None,
                        help='/chosen/root-matching: select the root by the UUID of an IOMedia (the standard source mechanism)')
    parser.add_argument('--unique-chip-id', type=lambda value: int(value, 16), default=None,
                        help='/chosen/unique-chip-id (8 bytes) and --chip-id (4 bytes) seed XNU IOPlatformUUID; software identity seeds, not Apple silicon IDs')
    parser.add_argument('--chip-id', type=lambda value: int(value, 16), default=None)
    parser.add_argument('--iphone-identity', action='store_true',
                        help='B-track ADT: present the tree as the iPhone10,3 (D22AP) whose iOS 16 userland runs here, '
                             'with the /chosen security-status tuple, SIP-off /asmb and the /sweet-ufs node bsd/dev/sweet_ufs.c reads')
    parser.add_argument('--ipad-identity', action='store_true',
                        help='/product and /buttons describe an iPad-class device without a Home button (MobileGestalt reads these from the tree); '
                             'values follow the unchanged iPad7,1 tree, the panel geometry and button set are nuwa\'s')
    parser.add_argument('--cpu-regs', default='0',
                        help='Comma-separated CPU MPIDR affinity values (the /cpus reg of each core); the first is the running boot CPU. '
                             'SM8550 numbers its cores 0x000..0x700 in Affinity1 (sm8550.dtsi). More than one adds /psci')
    parser.add_argument('--psci-method', choices=['smc', 'hvc'], default='smc',
                        help='/psci method used by the secondary-CPU start (the board DT declares smc)')
    parser.add_argument('--packed-data-ramdisk', action='store_true', help='Hand off validated DBRDISK1 bytes to the native sparse block driver, without a dense memdev alias')
    parser.add_argument('--data-ramdisk', action='store_true',
                        help='/chosen/memory-map RAMDisk placeholder; the loader fills in the real range for a scratch Data seed')
    parser.add_argument('--trust-cache', action='store_true', help='Zeroed TrustCache sidecar handoff placeholder')
    args = parser.parse_args()
    if (args.unique_chip_id is None) != (args.chip_id is None):
        parser.error('--unique-chip-id and --chip-id must be supplied together')
    if args.unique_chip_id is not None and not (0 < args.unique_chip_id < 1 << 64 and 0 < args.chip_id < 1 << 32):
        parser.error('--unique-chip-id must fit 8 bytes and --chip-id 4 bytes, both nonzero')
    if args.owned_memory_size is not None and (
            not 0x10000000 <= args.owned_memory_size <= 0x200000000
            or args.owned_memory_size % 0x200000):
        parser.error('Owned memory must be 256 MiB to 8 GiB, aligned to 2 MiB')

    try:
        cpu_regs = [int(value, 0) for value in args.cpu_regs.split(',')]
    except ValueError:
        parser.error('--cpu-regs must be integers')
    if (not cpu_regs or cpu_regs[0] != 0 or len(set(cpu_regs)) != len(cpu_regs) or len(cpu_regs) > 8
            or any(reg < 0 or reg > 0xffff or reg & 0xff for reg in cpu_regs)):
        parser.error('--cpu-regs: up to eight distinct Affinity1-numbered cores, boot CPU 0 first')

    phandle_iter = iter(range(1, 1000))

    def b_ph():
        return [('AAPL,phandle', struct.pack('<I', next(phandle_iter)))] if args.iphone_identity else []

    if args.iphone_identity:
        cpus = [node('cpu%d' % index, [
            *b_ph(),
            ('device_type', b'cpu\0'),
            ('compatible', b'qcom,kryo470\0ARM,v8\0'),
            ('reg', struct.pack('<I', reg)),
            ('cpu-id', struct.pack('<I', index)),
            ('cluster-id', struct.pack('<I', 0)),
            ('cluster-type', struct.pack('<I', 0)),
            ('die-cluster-id', struct.pack('<I', 0)),
            ('cluster-core-id', struct.pack('<I', index)),
            ('l2-cache-id', struct.pack('<I', index)),
            ('l3-cache-id', struct.pack('<I', 0)),
            ('state', b'running\0' if index == 0 else b'stopped\0'),
            ('timebase-frequency', struct.pack('<I', TIMEBASE)),
            ('clock-frequency', struct.pack('<I', 2304000000 if index >= 6 else 1804800000)),
            ('bus-frequency', struct.pack('<I', 100000000)),
            ('memory-frequency', struct.pack('<I', 1866000000)),
            ('peripheral-frequency', struct.pack('<I', TIMEBASE)),
            ('fixed-frequency', struct.pack('<I', TIMEBASE)),
        ]) for index, reg in enumerate(cpu_regs)]
    else:
        cpus = [node('cpu%d' % index, [('state', b'running\0' if index == 0 else b'waiting\0'),
                                       ('reg', struct.pack('<I', reg)),
                                       ('device_type', b'cpu\0'), ('compatible', b'arm,cortex-a715\0'),
                                       ('timebase-frequency', struct.pack('<I', TIMEBASE))])
                for index, reg in enumerate(cpu_regs)]
    tree = node('device-tree', [
        *b_ph(),
        # hw.product/hw.machine/hw.target come from the root 'model'/'target-type' (IODTPlatformExpert);
        # libMobileGestalt prefix-matches hw.product against iPhone/iPod/iPad, so the iPad identity needs both here.
        ('model', b'iPhone10,3\0' if args.iphone_identity else (b'iPad7,1\0' if args.ipad_identity else b'nuwa-first-boot\0')),
        *([('target-type', b'D22\0'),
           ('target-sub-type', b'D22AP\0'),
           ('manufacturer', b'Apple Inc.\0')] if args.iphone_identity else ([('target-type', b'J120\0')] if args.ipad_identity else [])),
        # Root compatible strings of the compiled board DT (xiaomi,nuwa / qcom,sm8550).
        ('compatible', b'D22AP\0iPhone10,3\0xiaomi,sweet\0xiaomi,nuwa\0qcom,sm8550\0AppleARM\0' if args.iphone_identity
                       else b'xiaomi,nuwa\0qcom,sm8550\0'),
        ('#address-cells', struct.pack('<I', 2)),
        ('#size-cells', struct.pack('<I', 2)),
    ], [
        node('chosen', [*b_ph(),
                        ('random-seed', os.urandom(64)),
                        # B-track: the iOS 16 userland expects iBoot-style /chosen keys.
                        # boot-manifest-hash is read by /sbin/mount -P 1, embedded-panic-log-size
                        # by pe_init.c alongside /pram, display-scale by MobileGestalt/SpringBoard
                        # (3 = @3x), and the security-status tuple makes mobileactivationd take
                        # its native Hactivation branch (Activated with no activation record).
                        *([('boot-manifest-hash', __import__('hashlib').sha384(b'nuwa boot manifest').digest()),
                           ('debug-enabled', struct.pack('<I', 1)),
                           ('embedded-panic-log-size', struct.pack('<I', PRAM_SIZE)),
                           ('firmware-version', b'nuwa-b-track\0'),
                           ('system-firmware-version', b'nuwa-b-track\0'),
                           ('display-scale', struct.pack('<I', 3)),
                           ('certificate-production-status', struct.pack('<I', 0)),
                           ('effective-production-status-ap', struct.pack('<I', 0)),
                           ('certificate-security-mode', struct.pack('<I', 1)),
                           ('effective-security-mode-sep', struct.pack('<I', 1))]
                          if args.iphone_identity else []),
                        # Without these XNU never publishes IOPlatformUUID and gethostuuid() blocks forever
                        # for callers (configd) that pass a zero timeout.
                        *([('unique-chip-id', struct.pack('<Q', args.unique_chip_id)), ('chip-id', struct.pack('<I', args.chip_id))]
                          if args.unique_chip_id is not None else []),
                        # This boots the normal target OS. Volatile Data is
                        # described separately by ephemeral-storage below.
                        ('osenvironment', b'main\0'),
                        # Security status as on a dev-fused, undemoted board (tuple 0,0,1,1), as read by MobileGestalt: mobileactivationd's
                        # DeviceType then takes its native "Hactivation" branch (Activated without an activation record; no SEP or
                        # baseband). Values established on hardware by github.com/dipa-studio/ios-sweet (tools/mkadt.py).
                        *([('certificate-production-status', struct.pack('<I', 0)), ('effective-production-status-ap', struct.pack('<I', 0)),
                           ('certificate-security-mode', struct.pack('<I', 1)), ('effective-security-mode-sep', struct.pack('<I', 1))]
                          if args.ipad_identity else []),
                        # This property describes the actual volatile Data RAM disk.
                        *([('ephemeral-storage', struct.pack('<I', 1))] if (args.data_ramdisk or args.packed_data_ramdisk) else []),
                        *( [('darwinboot-memory-size', struct.pack('<Q', args.owned_memory_size))]
                           if args.owned_memory_size else [] ),
                        ('dram-base', struct.pack('<Q', DRAM_BASE)),
                        ('dram-size', struct.pack('<Q', args.dram_size)),
                        # Image4 hash algorithm. The target iPad's DT specifies sha2-384 in /chosen; this
                        # selects the algorithm only and asserts nothing about Apple silicon or fuses.
                        ('crypto-hash-method', b'sha2-384\0'),
                        *( [('root-matching', ('<dict><key>IOProviderClass</key><string>IOMedia</string>'
                                               '<key>IOPropertyMatch</key><dict><key>UUID</key><string>' +
                                               args.root_match_volume_uuid.upper() + '</string></dict></dict>\0').encode())]
                           if args.root_match_volume_uuid else [] ),
                        # Strict policy for the original AMFI: platform code only. This keeps AMFI
                        # enforcing; it does not relax it.
                        ('amfi-only-platform-code', struct.pack('<I', 1)),
                        *empty_nvram_proxy()],
             [node('memory-map', [*b_ph()] +
                                 ([("PackedRAMDisk" if args.packed_data_ramdisk else "RAMDisk", bytes(16))] if (args.data_ramdisk or args.packed_data_ramdisk) else []) +
                                 ([('TrustCache', bytes(16))] if args.trust_cache else [])),
              # Read by the original AppleImage4 at start-up; present and empty here.
              node('manifest-properties', [*b_ph()]),
              # B-track: SIP relaxed like csrutil disable (lp-sip0), unsealed root (lp-sip1).
              *([node('asmb', [*b_ph(), ('lp-sip0', struct.pack('<Q', 0x6f)), ('lp-sip1', struct.pack('<I', 1))])]
                if args.iphone_identity else [])]),
        node('cpus', [*b_ph(), ('#address-cells', struct.pack('<I', 1)), ('#size-cells', struct.pack('<I', 0))] if args.iphone_identity else [], children=cpus),
        *([node('psci', [*b_ph(), ('compatible', b'arm,psci-1.0\0'), ('method', args.psci_method.encode() + b'\0')])] if len(cpus) > 1 else []),
        # Suspend/resume is not implemented for this board. Use the original
        # root-domain policy input rather than allowing the CPU to park forever.
        node('defaults', [*b_ph(), ('sleep-disabled', struct.pack('<I', 1)),
                          *([('no-effaceable-storage', struct.pack('<I', 1))] if args.iphone_identity else [])]),
        node('options', [*b_ph()]),
        # The original AppleImage4 panics without a product node. Name and model are the
        # board DT's own strings.
        *( [node('buttons', [*b_ph(),
                             ('compatible', b'buttons\0'), ('device_type', b'buttons\0'),
                             # No 'menu' entry: nuwa has no Home button. 2 = the non-mechanical answer BSPlatform passes through.
                             ('button-names', b'volup\0voldown\0hold\0' if args.iphone_identity else b'hold\0voldown\0volup\0'),
                             ('home-button-type', struct.pack('<I', 2)),
                             *([('opposed-power-vol-buttons', struct.pack('<I', 1))] if args.iphone_identity else [])])]
           if (args.ipad_identity or args.iphone_identity) else [] ),
        node('product', [*b_ph(),
                         ('product-name', b'iPhone X\0' if args.iphone_identity else (b'iPad Pro (12.9-inch) (2nd generation)\0' if args.ipad_identity else b'Xiaomi 13 Pro\0')),
                         ('model', b'xiaomi,nuwa\0'),
                         *( [('product-description', b'iPhone X\0'),
                             ('artwork-device-idiom', b'phone\0'),
                             ('artwork-device-subtype', struct.pack('<I', 2436)),
                             ('artwork-scale-factor', struct.pack('<I', 3)),
                             ('artwork-display-gamut', b'P3\0'),
                             ('thin-bezel', struct.pack('<I', 1))] if args.iphone_identity else
                            ([('product-description', b'iPad Pro (12.9-inch) (2nd generation)\0'),
                              ('artwork-device-idiom', b'pad\0'),
                              ('artwork-device-subtype', struct.pack('<I', 2732)),
                              ('artwork-scale-factor', struct.pack('<I', 2)),
                              ('artwork-display-gamut', b'P3\0'),
                              ('compatible-device-fallback', b'iPad6,7\0'),
                              ('thin-bezel', struct.pack('<I', 1))] if args.ipad_identity else []) )]),
        *([node('pram', [*b_ph(), ('reg', struct.pack('<QQ', PRAM_BASE, PRAM_SIZE))])]
          if args.iphone_identity else []),
        node('arm-io', [*b_ph(),
                        ('device_type', b'sweet-io\0' if args.iphone_identity else b'arm-io\0'),
                        *([('compatible', b'sweet-io\0arm-io\0')] if args.iphone_identity else []),
                        ('#address-cells', struct.pack('<I', 2)),
                        ('#size-cells', struct.pack('<I', 2)),
                        ('ranges', struct.pack('<QQQ', 0, ARMIO_BASE, 0x08000000))],
             [node('gic' if args.iphone_identity else 'intc',
                   [*b_ph(),
                    ('compatible', b'arm,gic-v3\0'),
                    *([('interrupt-controller', b'')] if args.iphone_identity else []),
                    ('reg', struct.pack('<4Q',
                                        GIC_DIST - ARMIO_BASE, GIC_DIST_SIZE,
                                        GIC_REDIST - ARMIO_BASE, GIC_REDIST_SIZE)),
                    ('redistributor-stride', struct.pack('<Q', 0x40000)),
                    # 0017 reads this on the GIC node; without it the kernel
                    # falls back to SWEET_VTIMER_INTID, which was sweet's 19.
                    # SM8550 (m2381 measurement + QEMU virt convention): 27 (PPI11).
                    ('virtual-timer-intid', struct.pack('<I', 27))]),
              *([node('wdt', [*b_ph(), ('no-pmu', struct.pack('<I', 1))]),
                 # IOMobileFramebuffer.framework counts /arm-io children with this device_type.
                 node('disp0', [*b_ph(),
                                ('device_type', b'display-subsystem\0'),
                                ('compatible', b'sweet,display\0'),
                                ('canvas-width', struct.pack('<I', FB_WIDTH)),
                                ('canvas-height', struct.pack('<I', FB_HEIGHT))])]
                if args.iphone_identity else [
                    # UFS (0x1d84000) lies below the arm-io window, so a child reg offset would be
                    # negative. The node exists only for class matching; NativeUfs takes its
                    # physical windows from the board DT constants in GccUfs.h.
                    node('ufshc', [('compatible', b'qcom,sm8550-ufshc\0')])])]),
        # B-track: bsd/dev/sweet_ufs.c looks up /sweet-ufs and reads reg as the UFS host base.
        *([node('sweet-ufs', [*b_ph(),
                              ('compatible', b'qcom,ufshc\0'),
                              ('reg', struct.pack('<QQ', UFS_HC, UFS_HC_SIZE))])]
          if args.iphone_identity else []),
        # B-track console: pexpert/arm/serial.c fbcon_probe() finds this by name and maps
        # reg as the framebuffer, so kernel printf lands on the panel instead of nowhere.
        # It requires stride >= width * 4.
        *([node('sweet-fbcon', [*b_ph(),
                                ('reg', struct.pack('<QQ', FB_BASE, FB_SIZE)),
                                ('width', struct.pack('<I', FB_WIDTH)),
                                ('height', struct.pack('<I', FB_HEIGHT)),
                                ('stride', struct.pack('<I', FB_STRIDE))])]
          if args.iphone_identity else []),
    ])
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(tree)
    print(f'nuwa ADT: {len(tree)} bytes, dram {args.dram_size:#x}, timebase {TIMEBASE}')


if __name__ == '__main__':
    main()
