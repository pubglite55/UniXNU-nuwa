#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host-only D93AP audio profile and D64AP AID8004 isolation regression.

python -B tests/test_nuwa_audio_profile.py --unixnu U --soc SOC --dtb T --nuwa-dtb R --donor-dt IM4P

Reads board.toml through the real four-layer UniXNU resolver, checks the
payload.runtime audio HAL selection, the build-boot-runtime.py audio guard,
the D64AP-only ShengAudioPlugIn.c identity, the reference nuwa DTB board
routing (CS35L41 / GENI I2C / WCD938x / power ownership), the D93AP donor
DeviceTree IM4P, and compiles the production sheng_audio_probe(),
nuwa_haptics_probe() and cs35_init_program() against substituted kernel
dependencies. The mirrored constants, Audio struct fields, boot argument
names and substituted symbols are anchored by read-only text checks, and the
compile/run subprocesses carry timeouts.

Host evidence only: no device, USB, fastboot, network, seed, mount or image
write, and no statement about speaker, microphone or haptic behaviour on a
phone. --dtb is the compiled nuwa *hardware* DTB, --nuwa-dtb the reference
nuwa board DTB, --donor-dt the D93AP DeviceTree IM4P from the restore set.
"""
import argparse
import ast
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import tomllib

ROOT = Path(__file__).resolve().parents[1]
D64 = 'ios-18.6.2-22G100'
D93 = D64 + '-d93ap'
AUDIO_KEYS = ('audio_tool', 'audio_target', 'audio_system_plugins')
HAPTICS = {'closed-loop': 1, 'supports-3rd-party-haptics': 1, 'power-control-features': 2}
AID_D64 = 8004
AID_D93 = 8016
D64_IDENTITY = {'chip_id': '8110', 'subtype': 2778, 'baseband': 'mav21'}
D93_IDENTITY = {'chip_id': '8140', 'subtype': 2622, 'baseband': 'mav24'}
# Reference nuwa board DTB (refs/nuwaPkg/sm8550-xiaomi-nuwa.dtb) board evidence.
CS35 = (
    {'reg': 0x40, 'prefix': 'B', 'reset': 183, 'irq': 99},
    {'reg': 0x42, 'prefix': 'T', 'reset': 182, 'irq': 98},
)
WCD_RESET_PIN = 108
WCD_MICBIAS1_UV = 2750000
GENI_I2C_BASE = 0x00880000
GENI_QUP_BASE = 0x008C0000
TLMM_BASE = 0x0F100000
TLMM_SIZE = 0x300000


def require(ok, message):
    if not ok:
        raise ValueError(message)


def read_toml(path):
    with path.open('rb') as stream:
        return tomllib.load(stream)


def compact(text):
    return ''.join(text.split())


def load_unixnu(unixnu):
    """Import the pinned UniXNU modules, and refuse any other tree."""
    scripts = (unixnu / 'scripts').resolve()
    require(scripts.is_dir(), f'--unixnu: no scripts directory: {scripts}')
    old = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(scripts))
    try:
        from unixnu import cli, config, devicetree
    finally:
        sys.path.pop(0)
        sys.dont_write_bytecode = old
    for module in (cli, config, devicetree):
        require(Path(module.__file__).resolve().parent == scripts / 'unixnu', 'unexpected UniXNU module location')
    return cli, config, devicetree


def resolve(unixnu, soc, device, name):
    cli, config, _ = load_unixnu(unixnu)
    options = ['status', '-D', str(device), '--local-module', f'soc:sm8550={soc}', '--os', name]
    try:
        return config.Context(cli.parser().parse_args(options))
    except Exception as exc:  # unixnu.util.Error and TOML/IO failures alike
        raise ValueError(f'{name}: cannot resolve board: {exc}') from exc


def check_overlay(board):
    """Raw board.toml separation: D64AP keeps its audio profile, D93AP carries none of it."""
    require(board['board']['os_profile'] == D93 and not board['board'].get('example'),
            'default profile or example flag changed')
    runtime = board['payload']['runtime']
    require(runtime['audio_tool'] == 'scripts/build-sheng-audio-hal.py', 'D64AP audio HAL tool changed')
    require(runtime['audio_target'] == 'arm64e-apple-ios18.0', 'D64AP audio HAL target changed')
    require(runtime['audio_system_plugins'] == ['BTAudioHALPlugin.driver'], 'D64AP audio system plug-in changed')
    args = board['payload']['kernel_args']
    require([arg for arg in args if arg.partition('=')[0] == 'audio'] == ['audio=5'],
            'D64AP audio boot argument is no longer audio=5')
    require(args.count('log-audio=1') == 1, 'D64AP log-audio argument changed')
    product = board['adt']['product']
    require(product['audio']['u32'] == {'acoustic-id': AID_D64}, 'D64AP acoustic-id is no longer 8004')
    require(product['haptics']['u32'] == HAPTICS, 'shared /product/haptics values changed')

    override = board['os_overrides'][D93]
    removed = set(override['remove'])
    require({f'payload.runtime.{key}' for key in AUDIO_KEYS} <= removed,
            'D93AP override must remove all three D64AP audio runtime keys')
    selected = override.get('payload', {}).get('runtime', {})
    require(not set(AUDIO_KEYS) & set(selected), 'D93AP override re-declares a D64AP audio runtime key')
    require('audio_tool' not in selected and 'audio_target' not in selected, 'D93AP selects the D64AP audio HAL')
    args = override['payload']['kernel_args']
    keys = [arg.partition('=')[0] for arg in args]
    require(len(keys) == len(set(keys)), 'duplicate D93AP kernel argument')
    require(not [key for key in keys if key == 'audio' or key.startswith('audio-') or key == 'log-audio'],
            'D93AP enables an audio boot argument')
    require(override['adt']['product']['audio']['u32'] == {'acoustic-id': AID_D93},
            'D93AP acoustic-id is no longer 8016')
    require('haptics' not in override['adt']['product'], 'D93AP must keep the shared /product/haptics table')
    require(all(not fx.startswith('VirtualAudio,') for fx in override['payload'].get('text_fixups', [])),
            'D93AP must not inherit the D64AP VirtualAudio fixups')
    return runtime


def check_resolved(args):
    """Resolve both profiles through UniXNU: the HAL and audio boot arg exist only on D64AP."""
    d64 = resolve(args.unixnu, args.soc, args.device, D64)
    d93 = resolve(args.unixnu, args.soc, args.device, D93)
    require(d64.example and d93.example, 'retired D64AP and unqualified D93AP must both block release')
    require(d64.board['board']['os_profile'] == D64 and d93.board['board']['os_profile'] == D93,
            'resolved profile selection changed')

    d64_runtime = d64.board['payload']['runtime']
    d93_runtime = d93.board['payload']['runtime']
    require(d64_runtime['tool'] == 'scripts/build-boot-runtime.py', 'payload runtime tool changed')
    require((args.unixnu / d64_runtime['tool']).is_file(), 'missing build-boot-runtime.py in --unixnu')
    require(d64_runtime['audio_tool'] == 'scripts/build-sheng-audio-hal.py'
            and d64_runtime['audio_target'] == 'arm64e-apple-ios18.0'
            and d64_runtime['audio_system_plugins'] == ['BTAudioHALPlugin.driver'],
            'resolved D64AP audio HAL selection changed')
    require(not set(AUDIO_KEYS) & set(d93_runtime), 'resolved D93AP still selects a D64AP audio runtime key')
    require([arg for arg in d64.board['payload']['kernel_args'] if arg.partition('=')[0] == 'audio'] == ['audio=5'],
            'resolved D64AP lost audio=5')
    require(not [arg for arg in d93.board['payload']['kernel_args'] if arg.partition('=')[0] == 'audio'],
            'resolved D93AP gained an audio boot argument')
    require(d64.board['adt']['product']['audio']['u32'] == {'acoustic-id': AID_D64}
            and d93.board['adt']['product']['audio']['u32'] == {'acoustic-id': AID_D93},
            'resolved acoustic-id split changed')
    require(d64.board['adt']['product']['haptics']['u32'] == d93.board['adt']['product']['haptics']['u32'] == HAPTICS,
            'resolved /product/haptics is no longer shared byte for byte')
    require(all(not fx.startswith('VirtualAudio,') for fx in d93.board['payload'].get('text_fixups', [])),
            'resolved D93AP carries D64AP VirtualAudio text fixups')
    for name, ctx, identity in ((D64, d64, D64_IDENTITY), (D93, d93, D93_IDENTITY)):
        board = ctx.board
        require(board['payload']['adt']['chip_id'] == identity['chip_id']
                and board['adt']['product']['u32']['artwork-device-subtype'] == identity['subtype']
                and board['adt']['product']['string']['baseband-chipset'] == identity['baseband'],
                f'{name}: board identity changed')

    # The shared kernel board driver is compiled into both profiles; D93AP keeps it inert.
    display = (args.device / 'scripts/build-nuwa-legacy-display-27.py').read_text(encoding='utf-8')
    require("('AudioProbe', ('-I', str(KITS), '-DNUWA_AUDIO_CS35L41=1'))" in display,
            'AudioProbe is no longer built with the nuwa CS35L41 board driver')
    for name, ctx in ((D64, d64), (D93, d93)):
        require('build-nuwa-legacy-display-27.py' in ctx.board['kernel']['archives'],
                f'{name}: shared board driver archive missing')
    return d64, d93


def check_boot_runtime_guard(unixnu):
    """build-boot-runtime.py must compile and pack the audio HAL only when audio_tool is requested."""
    source = unixnu / 'scripts/build-boot-runtime.py'
    require(source.is_file(), f'missing {source}')
    tree = ast.parse(source.read_text(encoding='utf-8'), filename=str(source))

    def request_get_key(node):
        """The key of a request.get('key', ...) call, or None."""
        if (isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == 'get'
                and isinstance(node.func.value, ast.Name) and node.func.value.id == 'request'
                and node.args and isinstance(node.args[0], ast.Constant) and isinstance(node.args[0].value, str)):
            return node.args[0].value
        return None

    guards = [node for node in ast.walk(tree)
              if isinstance(node, ast.If) and request_get_key(node.test) == 'audio_tool'
              and len(node.test.args) == 1 and not node.test.keywords]
    require(len(guards) == 1, 'expected exactly one if request.get(\'audio_tool\') guard')
    guard = guards[0]
    require(not guard.orelse, 'the audio_tool guard must not have an else branch')

    def strings_in(nodes):
        found = set()
        for node in nodes:
            for child in ast.walk(node):
                if isinstance(child, ast.Constant) and isinstance(child.value, str):
                    found.add(child.value)
        return found

    def request_keys_in(nodes):
        keys = set()
        for node in nodes:
            for child in ast.walk(node):
                if (isinstance(child, ast.Subscript) and isinstance(child.value, ast.Name)
                        and child.value.id == 'request' and isinstance(child.slice, ast.Constant)):
                    keys.add(child.slice.value)
                if isinstance(child, ast.Call) and isinstance(child.func, ast.Attribute) \
                        and child.func.attr == 'get' and isinstance(child.func.value, ast.Name) \
                        and child.func.value.id == 'request' and child.args \
                        and isinstance(child.args[0], ast.Constant):
                    keys.add(child.args[0].value)
        return keys

    inside = request_keys_in(guard.body)
    require({'audio_tool', 'audio_target'} <= inside, 'the audio_tool guard does not build the audio HAL')
    require('addon-add-dir.py' in strings_in(guard.body), 'the audio guard no longer packs the HAL bundles')

    def in_guard(node):
        return guard.lineno <= getattr(node, 'lineno', 0) <= guard.end_lineno

    outside = set()
    for node in ast.walk(tree):
        if in_guard(node):
            continue
        if (isinstance(node, ast.Subscript) and isinstance(node.value, ast.Name) and node.value.id == 'request'
                and isinstance(node.slice, ast.Constant)):
            outside.add(node.slice.value)
        if (isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == 'get'
                and isinstance(node.func.value, ast.Name) and node.func.value.id == 'request' and node.args
                and isinstance(node.args[0], ast.Constant)):
            outside.add(node.args[0].value)
    require('audio_tool' not in outside and 'audio_target' not in outside,
            'audio_tool/audio_target is read outside the guard')
    require(not {'audio_driver', 'audio_drivers'} & outside, 'audio driver selection is read outside the guard')
    # addon_hashes() takes the system plug-in names as a default; it only runs for an already built addon.
    for node in ast.walk(tree):
        if in_guard(node):
            continue
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id == 'addon_hashes':
            require(any(request_get_key(arg) == 'audio_system_plugins' for arg in node.args),
                    'addon_hashes lost its audio_system_plugins argument')
        if request_get_key(node) == 'audio_system_plugins':
            parents = [parent for parent in ast.walk(tree) if node in list(ast.iter_child_nodes(parent))]
            require(any(isinstance(parent, ast.Call) and isinstance(parent.func, ast.Name)
                        and parent.func.id == 'addon_hashes' for parent in parents),
                    'audio_system_plugins is read outside the audio guard')
    return source


def check_hal_identity(device):
    """The only shipped audio HAL is the D64AP AID8004 one; it must not claim D93AP."""
    source = device / 'hal/ShengAudioPlugIn.c'
    require(source.is_file() and (device / 'hal/Info.plist').is_file(), 'audio HAL sources missing')
    text = source.read_text(encoding='utf-8')
    require('AID8004' in text, 'the D64AP AID8004 identity disappeared from the audio HAL')
    require(re.search(r'(?<![0-9])8016(?![0-9])', text) is None,
            'the audio HAL must not name the D93AP acoustic-id')
    require('acoustic-id' not in text and 'MGCopyAnswer' not in text,
            'the audio HAL must not read the acoustic-id at runtime')
    for uid in ('kSpeakerUID "Speaker"', 'kMicUID "DigitalMic"', 'kActuatorUID "Actuator"'):
        require(uid in text, f'audio HAL lost the {uid} device')
    require('Device_Speaker_Aspen' in text and 'Actuator_Aspen' in text,
            'the D64AP VirtualAudio device match note is gone')
    builder = device / 'scripts/build-sheng-audio-hal.py'
    require(builder.is_file(), 'missing build-sheng-audio-hal.py')
    require("'ShengAudio.driver'" in builder.read_text(encoding='utf-8'), 'audio HAL bundle name changed')
    return source


def check_cs35_driver(device):
    """Board driver constants that the reference DTB backs; nothing else is asserted."""
    text = (device / 'package/NuwaCs35l41.c').read_text(encoding='utf-8')
    driver = compact(text)
    require('CS41_SP_HIZ_CTRL,0x00000003u,0x00000003u' in driver, 'CS35L41 ASP HIZ update changed')
    require('CS41_GPIO_PAD_CONTROL,0x07000000u,4u<<24' in driver, 'CS35L41 GPIO2 source update changed')
    require('CS41_BSTCVRT_PEAK_CUR,0x0000007fu,0x00000040u' in driver, 'CS35L41 boost peak update changed')
    # (4000 mA - 1600 mA) / 50 + 0x10 == 0x40, the value the DT boost-peak-milliamp asks for.
    require((4000 - 1600) // 50 + 0x10 == 0x40, 'boost peak encoding drifted from the documented DTS formula')
    require('CS41_BSTCVRT_COEFF,0x0000ffffu,0x00002424u' in driver, 'CS35L41 boost coefficient update changed')
    require('1000 nH, 15 uF, 4000 mA peak' in text, 'CS35L41 boost component note is gone')
    probe = compact((device / 'package/AudioProbe.cpp').read_text(encoding='utf-8'))
    require('kSe[kBusCount]={0x00880000ULL}' in probe, 'nuwa GENI I2C engine base changed')
    require('kAmpCount=2,kBusCount=1' in probe, 'nuwa amplifier/bus count changed')
    require('kI2cPins[]={0,1},kResetPins[]={183,182}' in probe, 'nuwa I2C or amplifier reset pins changed')
    require('kTlmm=0x0f100000ULL' in probe, 'TLMM window changed')
    require('(uint8_t)(amp==0?0x40:0x42)' in probe, 'CS35L41 I2C addresses changed')
    require('constunsignedslot=amp==0?1u:0u' in probe, 'CS35L41 I2S slot order changed')
    require('constexprunsignedkWcdResetPin=108' in probe, 'WCD938x reset pin changed')
    # TLMM drive-strength cell 7 is the 16 mA step the nuwa board DT selects for the amplifier resets.
    require((7 + 1) * 2 == 16 and '1u<<12|1u<<9|7u<<6' in probe,
            'nuwa amplifier reset drive configuration changed')
    return probe


def check_reference_dtb(unixnu, device, path):
    """Board routing and ownership, read from the compiled reference nuwa board DTB."""
    _, _, devicetree = load_unixnu(unixnu)
    require(path.is_file() and not path.is_symlink() and 40 <= path.stat().st_size < 4 << 20,
            f'--nuwa-dtb: invalid DTB file: {path}')
    root = devicetree.read_fdt(path.read_bytes())
    nodes = list(root.walk())
    by_phandle = {}
    for node in nodes:
        if 'phandle' in node.properties:
            by_phandle[node.cells('phandle')[0]] = node

    tlmm, = [node for node in nodes if 'qcom,sm8550-tlmm' in node.strings('compatible')]
    (tlmm_base, tlmm_size), = devicetree.registers(tlmm)
    require(tlmm_base == TLMM_BASE and tlmm_size == TLMM_SIZE, 'TLMM window changed')
    tlmm_phandle = tlmm.cells('phandle')[0]

    amps = sorted([node for node in nodes if 'cirrus,cs35l41' in node.strings('compatible')],
                  key=lambda node: node.cells('reg')[0])
    require(len(amps) == 2, 'expected two CS35L41 amplifiers on the nuwa board')
    i2c = amps[0].parent
    require(amps[1].parent is i2c, 'the two CS35L41 amplifiers are on different buses')
    require('qcom,geni-i2c' in i2c.strings('compatible') and i2c.enabled(), 'amplifier I2C engine is not enabled')
    (i2c_base, i2c_size), = devicetree.registers(i2c)
    require(i2c_base == GENI_I2C_BASE and i2c_size == 0x4000, 'GENI I2C engine window changed')
    qup = i2c.parent
    require(qup is not None and 'qcom,geni-se-qup' in qup.strings('compatible'), 'amplifier I2C engine lost its QUP')
    (qup_base, _), = devicetree.registers(qup)
    require(qup_base == GENI_QUP_BASE, 'QUP wrapper base changed')

    for node, want in zip(amps, CS35):
        name = f'CS35L41@{want["reg"]:#x}'
        require(node.cells('reg') == [want['reg']], f'{name}: address changed')
        require(node.strings('sound-name-prefix') == [want['prefix']], f'{name}: sound name prefix changed')
        reset = node.cells('reset-gpios')
        require(len(reset) == 3 and reset[0] == tlmm_phandle and reset[1] == want['reset'] and reset[2] == 0,
                f'{name}: reset GPIO changed')
        require(node.cells('interrupts')[0] == want['irq'], f'{name}: interrupt GPIO changed')
        require(node.scalar('cirrus,boost-peak-milliamp') == 4000, f'{name}: boost peak changed')
        require(node.scalar('cirrus,boost-ind-nanohenry') == 1000, f'{name}: boost inductance changed')
        require(node.scalar('cirrus,boost-cap-microfarad') == 15, f'{name}: boost capacitance changed')
        require(node.scalar('cirrus,asp-sdout-hiz') == 3, f'{name}: ASP HIZ changed')
        require(node.scalar('cirrus,gpio2-src-select') == 4 and 'cirrus,gpio2-output-enable' in node.properties,
                f'{name}: GPIO2 configuration changed')
        # Power ownership: the board DT declares no supply rail and no rail-enable GPIO for an amplifier,
        # so the driver must not vote one; its only power line is the reset GPIO checked above.
        owned = [key for key in node.properties
                 if key.endswith('-supply') or key.startswith('vdd') or key.endswith('-gpios') and key != 'reset-gpios']
        require(not owned, f'{name}: unexpected power property {owned}')

    codec, = [node for node in nodes if 'qcom,wcd9380-codec' in node.strings('compatible')]
    reset = codec.cells('reset-gpios')
    require(len(reset) == 3 and reset[0] == tlmm_phandle and reset[1] == WCD_RESET_PIN and reset[2] == 1,
            'WCD938x reset GPIO changed')
    require(codec.scalar('qcom,micbias1-microvolt') == WCD_MICBIAS1_UV, 'WCD938x MICBIAS1 voltage changed')
    supplies = sorted(key for key in codec.properties if key.endswith('-supply'))
    require(supplies == ['vdd-buck-supply', 'vdd-io-supply', 'vdd-mic-bias-supply', 'vdd-rxtx-supply'],
            'WCD938x supply ownership changed')
    for key in supplies:
        require(codec.cells(key)[0] in by_phandle, f'WCD938x {key}: unresolved phandle')
    reset_state = [by_phandle[handle] for handle in codec.cells('pinctrl-0')]
    require(len(reset_state) == 1 and reset_state[0].strings('pins') == ['gpio108']
            and 'output-low' in reset_state[0].properties and reset_state[0].scalar('drive-strength') == 16,
            'WCD938x reset pinctrl state changed')

    swr = {}
    for node in nodes:
        labels = node.strings('label')
        if len(labels) == 1 and 'qcom,soundwire' in ' '.join(node.strings('compatible')):
            swr[labels[0]] = node
    require({'WSA', 'WSA2', 'RX', 'TX'} <= set(swr), 'SoundWire controller set changed')
    require(swr['RX'].enabled() and swr['TX'].enabled(), 'WCD938x SoundWire RX/TX must stay enabled')
    require(not swr['WSA'].enabled() and not swr['WSA2'].enabled(), 'WSA SoundWire must stay disabled on nuwa')

    sound, = [node for node in nodes if 'qcom,sm8550-sndcard' in node.strings('compatible')]
    links = {child.name: child for child in sound.children}
    require({'secondary-i2s-dai-link', 'wcd-playback-dai-link', 'wcd-capture-dai-link'} <= set(links),
            'sound card DAI links changed')
    i2s_codec = [child for child in links['secondary-i2s-dai-link'].children if child.name == 'codec']
    require(len(i2s_codec) == 1, 'secondary MI2S DAI link has no codec entry')
    amp_handles = {node.cells('phandle')[0] for node in amps}
    bound = set(i2s_codec[0].cells('sound-dai')[0::2])
    require(bound == amp_handles, 'secondary MI2S must bind exactly the two CS35L41 amplifiers')
    codec_handle = codec.cells('phandle')[0]
    for name in ('wcd-playback-dai-link', 'wcd-capture-dai-link'):
        entry = [child for child in links[name].children if child.name == 'codec']
        require(len(entry) == 1 and codec_handle in entry[0].cells('sound-dai')[0::2],
                f'{name} must bind the WCD938x codec')
    require(not any('acoustic-id' in node.properties for node in nodes),
            'the board DTB must not carry the Apple acoustic-id')
    return {'amps': len(amps), 'swr': sorted(swr)}


def check_hardware_dtb(unixnu, path):
    """The compiled hardware tree is generic SM8550/nuwa: no board audio node, no acoustic-id."""
    _, _, devicetree = load_unixnu(unixnu)
    require(path.is_file() and not path.is_symlink() and 40 <= path.stat().st_size < 2 << 20,
            f'--dtb: invalid hardware DTB: {path}')
    root = devicetree.read_fdt(path.read_bytes())
    require('xiaomi,nuwa' in root.strings('compatible') and 'qcom,sm8550' in root.strings('compatible'),
            '--dtb is not the nuwa hardware tree')
    nodes = list(root.walk())
    require(not [node for node in nodes if 'cirrus,cs35l41' in node.strings('compatible')
                 or 'qcom,wcd9380-codec' in node.strings('compatible') or node.name in ('product', 'sound')],
            'the hardware tree must not carry board audio nodes')
    require(not any('acoustic-id' in node.properties for node in nodes),
            'the hardware tree must not carry the Apple acoustic-id')
    cpus, = [node for node in nodes if node.name == 'cpus']
    require(len([child for child in cpus.children if child.enabled()]) == 8, 'expected eight hardware CPUs')
    return root


def check_donor_im4p(args, d93_board):
    """The D93AP donor DeviceTree: acoustic-id 8016 and the shared /product/haptics values."""
    scripts = (args.unixnu / 'scripts').resolve()
    old = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(scripts))
    try:
        import lzfse
        from unixnu import ipsw
    except ImportError as exc:
        raise ValueError(f'missing lzfse or pinned UniXNU scripts: {exc}') from exc
    finally:
        sys.path.pop(0)
        sys.dont_write_bytecode = old
    require(Path(ipsw.__file__).resolve().parent == scripts / 'unixnu', 'unexpected UniXNU module location')
    path = args.donor_dt
    require(path.is_file() and not path.is_symlink() and path.stat().st_size > 4096,
            f'--donor-dt: invalid IM4P file: {path}')
    raw = path.read_bytes()
    require(raw[:1] == b'\x30', '--donor-dt is not a DER IM4P')
    try:
        data = lzfse.decompress(ipsw.im4p_payload(raw))
    except (ipsw.Error, lzfse.error) as exc:
        raise ValueError(f'--donor-dt: cannot decode IM4P: {exc}') from exc
    tools = runpy.run_path(str(args.device / 'scripts/extract-ios18-abi.py'))
    tree, end = tools['parse_adt'](data)
    require(end == len(data), '--donor-dt: trailing or truncated DeviceTree')
    audio = tools['adt_node_by_path'](tree, ['product', 'audio'])
    require(audio is not None, '--donor-dt: missing /product/audio')
    donor_aid = int.from_bytes(audio['props']['acoustic-id'], 'little')
    require(donor_aid == AID_D93, f'--donor-dt: expected acoustic-id {AID_D93}, found {donor_aid}')
    require(donor_aid != AID_D64, '--donor-dt: D64AP acoustic-id leaked into the D93AP donor')
    product = tools['adt_node_by_path'](tree, ['product'])['props']
    require(product['baseband-chipset'].rstrip(b'\0') == D93_IDENTITY['baseband'].encode(),
            '--donor-dt: baseband chipset changed')
    require(int.from_bytes(product['artwork-device-subtype'], 'little') == D93_IDENTITY['subtype'],
            '--donor-dt: artwork device subtype changed')
    _, _, devicetree = load_unixnu(args.unixnu)
    selected = {'product': {'string': 'baseband-chipset', 'u32': 'artwork-device-subtype'},
                'product/audio': {'u32': 'acoustic-id'},
                'product/haptics': {'u32': 'closed-loop supports-3rd-party-haptics power-control-features'}}
    checked = 0
    for where, groups in selected.items():
        node = tree if where == 'root' else tools['adt_node_by_path'](tree, where.split('/'))
        require(node is not None, f'--donor-dt: missing /{where}')
        table = d93_board['adt']
        for part in where.split('/'):
            table = table[part]
        chosen = {kind: {key: table[kind][key] for key in keys.split()} for kind, keys in groups.items()}
        for key, expected in devicetree.typed_properties(chosen):
            require(node['props'][key] == expected, f'--donor-dt: /{where}/{key} disagrees with the D93AP board')
            checked += 1
    return {'acoustic_id': donor_aid, 'properties': checked}


def check_adt_handoff(args, d64_board, d93_board, hw_dtb):
    """Generate the in-memory ADT from the hardware tree and read the audio/haptics nodes back."""
    _, _, devicetree = load_unixnu(args.unixnu)
    tools = runpy.run_path(str(args.device / 'scripts/extract-ios18-abi.py'))
    seen = {}
    for name, board, aid in ((D64, d64_board, AID_D64), (D93, d93_board, AID_D93)):
        # A nonzero test value exercises the serializer; no real chip identifier is read or emitted.
        blob = devicetree.generate(hw_dtb, board, unique_chip_id='1')
        tree, end = tools['parse_adt'](blob)
        require(end == len(blob), f'{name}: truncated generated ADT')
        audio = tools['adt_node_by_path'](tree, ['product', 'audio'])
        require(audio is not None and int.from_bytes(audio['props']['acoustic-id'], 'little') == aid,
                f'{name}: generated ADT acoustic-id is not {aid}')
        haptics = tools['adt_node_by_path'](tree, ['product', 'haptics'])
        require(haptics is not None, f'{name}: generated ADT has no /product/haptics')
        values = {key: int.from_bytes(haptics['props'][key], 'little') for key in HAPTICS}
        require(values == HAPTICS, f'{name}: generated ADT /product/haptics changed')
        seen[name] = {'bytes': len(blob), 'acoustic_id': aid, 'haptics': values}
    require(seen[D64]['acoustic_id'] != seen[D93]['acoustic_id'], 'both profiles share one acoustic-id')
    return seen


AUDIO_HARNESS_PREFIX = r'''// Generated by tests/test_nuwa_audio_profile.py: substitutes for the kernel, IOKit and
// audio dependencies of package/AudioProbe.cpp sheng_audio_probe(). No hardware access.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "NuwaMicRoute.h"

using wait_result_t = int;
using thread_t = void *;
using IOLock = int;
using IOSimpleLock = int;
static constexpr int KERN_SUCCESS = 0;
static constexpr uint32_t kPeriodFrames = 480;   /* SHENG_AUDIO_PERIOD_FRAMES */
static constexpr unsigned NUWA_DSP_MODES = 4u;

struct ShengAdspClient;
struct ShengAdspChannel;
using ChannelFn = ShengAdspChannel *(*)(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *);
using SendFn = int (*)(ShengAdspChannel *, const void *, uint32_t);
static ChannelFn sheng_adsp_channel;
static SendFn sheng_adsp_send;

struct Audio {
    IOLock *lock;
    IOSimpleLock *ringLock;
    uint32_t toneMs, atten, mode, effectsMode;
    /* Same defaults as the production Audio struct in package/AudioProbe.cpp. */
    uint32_t micMode = NUWA_MIC_MODE_DEFAULT, capChannels = 1u, capBytes = kPeriodFrames * 2;
};
static Audio gAudio;
static volatile int32_t native_audio_stats[16];
static int lockAllocs, simpleLockAllocs, threadStarts, threadDeallocs;
static bool lockAllocFails, simpleLockFails, threadStartFails;
static void audioThread(void *, wait_result_t) {}
static void fail(int step) { native_audio_stats[0] = -step; }
static IOLock *IOLockAlloc() { ++lockAllocs; return lockAllocFails ? nullptr : reinterpret_cast<IOLock *>(0x10); }
static IOSimpleLock *IOSimpleLockAlloc() {
    ++simpleLockAllocs;
    return simpleLockFails ? nullptr : reinterpret_cast<IOSimpleLock *>(0x20);
}
static int kernel_thread_start(void (*fn)(void *, wait_result_t), void *, thread_t *out) {
    (void)fn;
    ++threadStarts;
    if (threadStartFails) return 1;
    *out = reinterpret_cast<thread_t>(0x30);
    return KERN_SUCCESS;
}
static void thread_deallocate(thread_t) { ++threadDeallocs; }

struct BootArg { const char *name; uint32_t value; };
static const BootArg *bootArgs;
static int bootArgCount;
static int PE_parse_boot_argn(const char *name, void *value, size_t size) {
    for (int i = 0; i < bootArgCount; ++i) {
        if (std::strcmp(bootArgs[i].name, name)) continue;
        if (size != sizeof(uint32_t)) return 0;
        const uint32_t raw = bootArgs[i].value;
        std::memcpy(value, &raw, sizeof raw);
        return 1;
    }
    return 0;
}
static ShengAdspChannel *adspChannel(const char *, uint32_t, uint32_t, int, const ShengAdspClient *, void *) {
    return nullptr;
}
static int adspSend(ShengAdspChannel *, const void *, uint32_t) { return 0; }
'''

AUDIO_HARNESS_MAIN = r'''
static int failures;
static void expect(bool ok, const char *what) {
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}
static void reset() {
    gAudio = Audio{};
    for (auto &value : native_audio_stats) value = 0;
    lockAllocs = simpleLockAllocs = threadStarts = threadDeallocs = 0;
    lockAllocFails = simpleLockFails = threadStartFails = false;
    sheng_adsp_channel = adspChannel;
    sheng_adsp_send = adspSend;
    bootArgs = nullptr;
    bootArgCount = 0;
}
static void use(const BootArg *args, int count) { bootArgs = args; bootArgCount = count; }
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *name = argv[1];
    reset();
    if (!std::strcmp(name, "absent")) {
        sheng_audio_probe();
        expect(native_audio_stats[0] == 0 && gAudio.mode == 0 && gAudio.toneMs == 0 && gAudio.atten == 0 &&
               gAudio.micMode == 0 && gAudio.capChannels == 1 && gAudio.capBytes == 960 && gAudio.effectsMode == 0 &&
               lockAllocs == 0 && simpleLockAllocs == 0 && threadStarts == 0 && gAudio.lock == nullptr,
               "absent audio boot argument must leave the probe idle");
    } else if (!std::strcmp(name, "zero")) {
        const BootArg args[] = {{"audio", 0}};
        use(args, 1);
        sheng_audio_probe();
        expect(native_audio_stats[0] == 0 && lockAllocs == 0 && threadStarts == 0 && gAudio.mode == 0,
               "audio=0 must leave the probe idle");
    } else if (!std::strcmp(name, "limit")) {
        const BootArg args[] = {{"audio", 16}};
        use(args, 1);
        sheng_audio_probe();
        expect(native_audio_stats[0] == 0 && lockAllocs == 0 && threadStarts == 0 && gAudio.mode == 0,
               "audio=16 must be rejected");
    } else if (!std::strcmp(name, "five")) {
        const BootArg args[] = {{"audio", 5}};
        use(args, 1);
        sheng_audio_probe();
        expect(native_audio_stats[0] == 1 && gAudio.mode == 5 && gAudio.toneMs == 0 && gAudio.atten == 30 &&
               gAudio.micMode == 0 && gAudio.capChannels == 1 && gAudio.capBytes == 960 && gAudio.effectsMode == 0,
               "audio=5 must set the D64AP defaults");
        expect(lockAllocs == 1 && simpleLockAllocs == 1 && threadStarts == 1 && threadDeallocs == 1 &&
               gAudio.lock != nullptr && gAudio.ringLock != nullptr, "audio=5 must start one audio thread");
    } else if (!std::strcmp(name, "tone")) {
        const BootArg args[] = {{"audio", 7}};
        use(args, 1);
        sheng_audio_probe();
        expect(native_audio_stats[0] == 1 && gAudio.toneMs == 1500 && gAudio.atten == 30,
               "audio bit 2 must request the 1500 ms tone");
    } else if (!std::strcmp(name, "override")) {
        const BootArg args[] = {{"audio", 2}, {"audio-tone-ms", 250}, {"audio-atten", 12}};
        use(args, 3);
        sheng_audio_probe();
        expect(native_audio_stats[0] == 1 && gAudio.toneMs == 250 && gAudio.atten == 12,
               "audio-tone-ms/audio-atten overrides changed");
    } else if (!std::strcmp(name, "mic-dual")) {
        const BootArg args[] = {{"audio", 1}, {"audio-mic", 2}};
        use(args, 2);
        sheng_audio_probe();
        expect(native_audio_stats[0] == 1 && gAudio.micMode == 2 && gAudio.capChannels == 2 && gAudio.capBytes == 1920,
               "audio-mic=2 must keep the 2ch capture period");
    } else if (!std::strcmp(name, "mic-invalid")) {
        const BootArg args[] = {{"audio", 1}, {"audio-mic", 9}};
        use(args, 2);
        sheng_audio_probe();
        expect(native_audio_stats[0] == 1 && gAudio.micMode == 0 && gAudio.capChannels == 1 && gAudio.capBytes == 960,
               "an invalid audio-mic must fall back to AMIC1 mono");
    } else if (!std::strcmp(name, "eq")) {
        const BootArg args[] = {{"audio", 1}, {"audio-eq", 2}};
        use(args, 2);
        sheng_audio_probe();
        expect(native_audio_stats[0] == 1 && gAudio.effectsMode == 2, "audio-eq=2 must select the DSP mode");
    } else if (!std::strcmp(name, "eq-invalid")) {
        const BootArg args[] = {{"audio", 1}, {"audio-eq", 4}};
        use(args, 2);
        sheng_audio_probe();
        expect(native_audio_stats[0] == 1 && gAudio.effectsMode == 0, "audio-eq=4 must keep the bypass");
    } else if (!std::strcmp(name, "no-adsp")) {
        const BootArg args[] = {{"audio", 1}};
        use(args, 1);
        sheng_adsp_channel = nullptr;
        sheng_adsp_send = nullptr;
        sheng_audio_probe();
        expect(native_audio_stats[0] == -1 && lockAllocs == 0 && threadStarts == 0,
               "a missing adsp channel must fail before the locks");
    } else if (!std::strcmp(name, "lock-fail")) {
        const BootArg args[] = {{"audio", 1}};
        use(args, 1);
        lockAllocFails = true;
        sheng_audio_probe();
        expect(native_audio_stats[0] == -2 && threadStarts == 0, "a failed IOLockAlloc must report step 2");
    } else if (!std::strcmp(name, "ringlock-fail")) {
        const BootArg args[] = {{"audio", 1}};
        use(args, 1);
        simpleLockFails = true;
        sheng_audio_probe();
        expect(native_audio_stats[0] == -2 && threadStarts == 0, "a failed IOSimpleLockAlloc must report step 2");
    } else if (!std::strcmp(name, "thread-fail")) {
        const BootArg args[] = {{"audio", 1}};
        use(args, 1);
        threadStartFails = true;
        sheng_audio_probe();
        expect(native_audio_stats[0] == -3 && threadDeallocs == 0, "a failed thread start must report step 3");
    } else if (!std::strcmp(name, "already")) {
        const BootArg args[] = {{"audio", 1}};
        use(args, 1);
        native_audio_stats[0] = 7;
        sheng_audio_probe();
        expect(native_audio_stats[0] == 7 && lockAllocs == 0 && threadStarts == 0 && gAudio.mode == 0,
               "a started probe must not be started twice");
    } else {
        std::printf("unknown case %s\n", name);
        return 2;
    }
    if (failures) return 1;
    std::printf("PASS audio %s\n", name);
    return 0;
}
'''

HAPTICS_HARNESS_PREFIX = r'''// Generated by tests/test_nuwa_audio_profile.py: substitutes for the kernel and IOKit
// dependencies of package/NuwaHapticsProbe.cpp nuwa_haptics_probe(). No hardware access.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

using wait_result_t = int;
using thread_t = void *;
using IOLock = int;
static constexpr int KERN_SUCCESS = 0;
static IOLock *gSpmGate;
static IOLock *gLock;
static int gMode = 1;
static volatile int32_t native_haptics_stats[10];
static int lockAllocs, threadStarts, threadDeallocs, workerCalls;
static int lockFailFrom;
static bool threadStartFails;
static void workerThread(void *, wait_result_t) { ++workerCalls; }
static IOLock *IOLockAlloc() {
    ++lockAllocs;
    return lockFailFrom && lockAllocs >= lockFailFrom ? nullptr : reinterpret_cast<IOLock *>(0x10);
}
static int kernel_thread_start(void (*fn)(void *, wait_result_t), void *, thread_t *out) {
    (void)fn;
    ++threadStarts;
    if (threadStartFails) return 1;
    *out = reinterpret_cast<thread_t>(0x30);
    return KERN_SUCCESS;
}
static void thread_deallocate(thread_t) { ++threadDeallocs; }

struct BootArg { const char *name; uint32_t value; };
static const BootArg *bootArgs;
static int bootArgCount;
static int PE_parse_boot_argn(const char *name, void *value, size_t size) {
    for (int i = 0; i < bootArgCount; ++i) {
        if (std::strcmp(bootArgs[i].name, name)) continue;
        if (size != sizeof(uint32_t)) return 0;
        const uint32_t raw = bootArgs[i].value;
        std::memcpy(value, &raw, sizeof raw);
        return 1;
    }
    return 0;
}
'''

HAPTICS_HARNESS_MAIN = r'''
static int failures;
static void expect(bool ok, const char *what) {
    if (!ok) { std::printf("FAIL %s\n", what); ++failures; }
}
static void reset() {
    gSpmGate = nullptr;
    gLock = nullptr;
    gMode = 1;
    for (auto &value : native_haptics_stats) value = 0;
    lockAllocs = threadStarts = threadDeallocs = workerCalls = 0;
    lockFailFrom = 0;
    threadStartFails = false;
    bootArgs = nullptr;
    bootArgCount = 0;
}
static void use(const BootArg *args, int count) { bootArgs = args; bootArgCount = count; }
int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *name = argv[1];
    reset();
    if (!std::strcmp(name, "absent")) {
        nuwa_haptics_probe();
        expect(gMode == 1 && gLock != nullptr && gSpmGate != nullptr && lockAllocs == 2 &&
               threadStarts == 1 && threadDeallocs == 1 && native_haptics_stats[0] == 0 && workerCalls == 0,
               "a missing haptics boot argument must keep the mode 1 default");
    } else if (!std::strcmp(name, "zero")) {
        const BootArg args[] = {{"haptics", 0}};
        use(args, 1);
        nuwa_haptics_probe();
        expect(gMode == 1 && gLock == nullptr && lockAllocs == 1 && threadStarts == 0 &&
               native_haptics_stats[0] == 0, "haptics=0 must disable the probe");
    } else if (!std::strcmp(name, "two")) {
        const BootArg args[] = {{"haptics", 2}};
        use(args, 1);
        nuwa_haptics_probe();
        expect(gMode == 2 && threadStarts == 1 && gLock != nullptr && native_haptics_stats[0] == 0,
               "haptics=2 must select the boot test mode");
    } else if (!std::strcmp(name, "twice")) {
        const BootArg args[] = {{"haptics", 2}};
        use(args, 1);
        nuwa_haptics_probe();
        nuwa_haptics_probe();
        expect(gMode == 2 && threadStarts == 1 && lockAllocs == 2, "the probe must start only once");
    } else if (!std::strcmp(name, "lock-fail")) {
        const BootArg args[] = {{"haptics", 1}};
        use(args, 1);
        lockFailFrom = 2;
        nuwa_haptics_probe();
        expect(native_haptics_stats[0] == -1 && threadStarts == 0 && gMode == 1,
               "a failed gLock allocation must report -1");
    } else if (!std::strcmp(name, "thread-fail")) {
        const BootArg args[] = {{"haptics", 1}};
        use(args, 1);
        threadStartFails = true;
        nuwa_haptics_probe();
        expect(native_haptics_stats[0] == -2 && threadDeallocs == 0, "a failed thread start must report -2");
    } else {
        std::printf("unknown case %s\n", name);
        return 2;
    }
    if (failures) return 1;
    std::printf("PASS haptics %s\n", name);
    return 0;
}
'''

CS35_HARNESS = r'''/* Generated by tests/test_nuwa_audio_profile.py: runs the production
 * cs35_init_program() for both I2S slots against the nuwa board evidence. */
#include <stdbool.h>
#include <stdio.h>
#include "NuwaCs35l41.h"

static int failures;
static void expect(bool ok, const char *what) {
    if (!ok) { printf("FAIL %s\n", what); ++failures; }
}
int main(void) {
    for (unsigned slot = 0; slot <= 1; ++slot) {
        Cs35Step steps[CS35_MAX_STEPS];
        const unsigned count = cs35_init_program(steps, slot);
        expect(count > 2 && count <= CS35_MAX_STEPS, "unexpected step count");
        expect(steps[0].op == Cs35Read && steps[0].reg == 0x0u, "DEVID must be the first read");
        expect(steps[1].op == Cs35Read && steps[1].reg == 0x4u, "REVID must be the second read");
        unsigned found = 0, value = 0xffffffffu;
        for (unsigned i = 0; i < count; ++i) {
            if (steps[i].reg == 0x4820u && (steps[i].op == Cs35Update || steps[i].op == Cs35Write)) {
                ++found;
                value = steps[i].value;
                expect(steps[i].mask == 0x3fu, "I2S RX slot mask changed");
            }
        }
        expect(found == 1 && value == slot, "the program must select the requested I2S slot once");
        expect(steps[count - 1].reg == 0x6000u, "the digital volume step must stay last");
    }
    if (failures) return 1;
    printf("PASS cs35 slots\n");
    return 0;
}
'''


def extract_function(text, signature):
    require(text.count(signature) == 1, f'expected exactly one definition of {signature}')
    match = re.search(r'^' + re.escape(signature) + r' \{.*?\n\}', text, re.M | re.S)
    require(match is not None, f'missing production function: {signature}')
    return match.group(0)


def check_harness_anchors(device):
    """Anchor the extracted entry points and the constants the harness mirrors.

    The harness compiles a copy of the production functions with substituted kernel dependencies.
    These read-only text checks fail loudly if a mirrored constant, Audio struct field, boot argument
    name or dependency symbol drifts, instead of compiling a stale copy and still passing.
    """
    probe = (device / 'package/AudioProbe.cpp').read_text(encoding='utf-8')
    haptics = (device / 'package/NuwaHapticsProbe.cpp').read_text(encoding='utf-8')
    abi = (device / 'package/ShengAudioAbi.h').read_text(encoding='utf-8')
    dsp = (device / 'package/NuwaAudioDsp.h').read_text(encoding='utf-8')
    require(re.search(r'^#define SHENG_AUDIO_PERIOD_FRAMES 480u\b', abi, re.M) is not None,
            'SHENG_AUDIO_PERIOD_FRAMES is no longer 480u (harness kPeriodFrames)')
    require(re.search(r'^#define NUWA_DSP_MODES 4u\b', dsp, re.M) is not None,
            'NUWA_DSP_MODES is no longer 4u (harness NUWA_DSP_MODES)')
    packed = compact(probe)
    require('kRate=SHENG_AUDIO_RATE,kChannels=SHENG_AUDIO_OUT_CHANNELS,'
            'kPeriodFrames=SHENG_AUDIO_PERIOD_FRAMES' in packed, 'AudioProbe kPeriodFrames source changed')
    require('constexpruint32_tkCapBytes=kPeriodFrames*2,' in packed, 'AudioProbe kCapBytes source changed')
    for field in ('IOLock*lock;', 'IOSimpleLock*ringLock;', 'uint32_teffectsMode;',
                  'uint32_ttoneMs,atten,mode;',
                  'uint32_tmicMode=NUWA_MIC_MODE_DEFAULT,capChannels=1u,capBytes=kCapBytes;'):
        require(field in packed, f'AudioProbe Audio struct field changed: {field}')
    for symbol in ('PE_parse_boot_argn', 'IOLockAlloc', 'IOSimpleLockAlloc', 'kernel_thread_start',
                   'thread_deallocate', 'sheng_adsp_channel', 'sheng_adsp_send', 'audioThread'):
        require(symbol in probe, f'AudioProbe no longer uses the substituted dependency {symbol}')
    packed_haptics = compact(haptics)
    require('intgMode=1;' in packed_haptics, 'haptics gMode default changed')
    for symbol in ('PE_parse_boot_argn', 'IOLockAlloc', 'kernel_thread_start', 'thread_deallocate',
                   'workerThread'):
        require(symbol in haptics, f'NuwaHapticsProbe no longer uses the substituted dependency {symbol}')
    audio_fn = extract_function(probe, 'extern "C" void sheng_audio_probe(void)')
    haptics_fn = extract_function(haptics, 'extern "C" void nuwa_haptics_probe(void)')
    require('PE_parse_boot_argn("audio", &mode, sizeof mode)' in audio_fn and 'mode > 15' in audio_fn,
            'sheng_audio_probe boot argument name or mode limit changed')
    require('int mode = 1;' in haptics_fn
            and 'PE_parse_boot_argn("haptics", &mode, sizeof(mode))' in haptics_fn,
            'nuwa_haptics_probe boot argument name or default mode changed')
    return audio_fn, haptics_fn


def run_tool(command, what, timeout):
    try:
        return subprocess.run(command, capture_output=True, text=True, timeout=timeout)
    except subprocess.TimeoutExpired as exc:
        raise ValueError(f'{what}: timed out after {timeout}s') from exc


def build_and_run(cxx, cc, device, work):
    """Compile the production entry points against substitutes; both C++ dialects, -Werror."""
    audio_fn, haptics_fn = check_harness_anchors(device)
    audio_unit = (AUDIO_HARNESS_PREFIX + '\n#define NUWA_AUDIO_CS35L41 1\n' + audio_fn + AUDIO_HARNESS_MAIN)
    haptics_unit = HAPTICS_HARNESS_PREFIX + haptics_fn + HAPTICS_HARNESS_MAIN
    (work / 'audio_probe_harness.cpp').write_text(audio_unit, encoding='utf-8')
    (work / 'haptics_probe_harness.cpp').write_text(haptics_unit, encoding='utf-8')
    (work / 'cs35_slot_harness.c').write_text(CS35_HARNESS, encoding='utf-8')

    suffix = '.exe' if sys.platform == 'win32' else ''
    audio_cases = ('absent', 'zero', 'limit', 'five', 'tone', 'override', 'mic-dual', 'mic-invalid', 'eq',
                   'eq-invalid', 'no-adsp', 'lock-fail', 'ringlock-fail', 'thread-fail', 'already')
    haptics_cases = ('absent', 'zero', 'two', 'twice', 'lock-fail', 'thread-fail')
    passed = 0
    for standard in ('c++17', 'gnu++2b'):
        binaries = {}
        for name, source in (('audio', 'audio_probe_harness.cpp'), ('haptics', 'haptics_probe_harness.cpp')):
            exe = work / f'{name}-{standard}{suffix}'
            result = run_tool([cxx, '-std=' + standard, '-Wall', '-Wextra', '-Werror', '-I', str(device / 'package'),
                               str(work / source), '-o', str(exe)], f'{standard} {name} compile', 180)
            if result.returncode:
                raise ValueError(f'{standard} {name} compile failed: {result.stderr.strip()}')
            binaries[name] = exe
        for name, exe, cases in (('audio', binaries['audio'], audio_cases),
                                 ('haptics', binaries['haptics'], haptics_cases)):
            for case in cases:
                result = run_tool([str(exe.resolve()), case], f'{standard} {name} {case}', 60)
                if result.returncode:
                    raise ValueError(f'{standard} {name} {case}: {result.stdout.strip()} {result.stderr.strip()}'.strip())
                require(result.stdout.strip() == f'PASS {name} {case}', f'{standard} {name} {case}: {result.stdout!r}')
                passed += 1
    cs35 = work / f'cs35-slots{suffix}'
    result = run_tool([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(device / 'package'),
                       str(work / 'cs35_slot_harness.c'), str(device / 'package/NuwaCs35l41.c'), '-o', str(cs35)],
                      'C11 cs35 compile', 180)
    if result.returncode:
        raise ValueError(f'C11 cs35 compile failed: {result.stderr.strip()}')
    result = run_tool([str(cs35.resolve())], 'C11 cs35 slots', 60)
    if result.returncode or result.stdout.strip() != 'PASS cs35 slots':
        raise ValueError(f'C11 cs35 slots: {result.stdout.strip()} {result.stderr.strip()}'.strip())
    passed += 1
    return passed


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                     allow_abbrev=False)
    for name in ('unixnu', 'soc', 'dtb', 'nuwa_dtb', 'donor_dt'):
        parser.add_argument('--' + name.replace('_', '-'), type=Path, required=True,
                            dest=name)
    parser.add_argument('--device', type=Path, default=ROOT, help='nuwa board sources (default: this checkout)')
    parser.add_argument('--cc', default=os.environ.get('CC', 'gcc' if os.name == 'nt' else 'cc'))
    parser.add_argument('--cxx', default=os.environ.get('CXX', 'g++' if os.name == 'nt' else 'c++'))
    args = parser.parse_args()
    for name in ('unixnu', 'soc', 'dtb', 'nuwa_dtb', 'donor_dt', 'device'):
        args.__dict__[name] = args.__dict__[name].expanduser().resolve()
    for name, relative in (('device', 'board.toml'), ('unixnu', 'scripts/unixnu/devicetree.py'),
                           ('soc', 'soc.toml'), ('dtb', ''), ('nuwa_dtb', ''), ('donor_dt', '')):
        path = args.__dict__[name] / relative
        if not path.is_file() or not path.stat().st_size:
            parser.error(f'--{name}: missing or empty file: {path}')
    require(args.dtb != args.nuwa_dtb, '--dtb is the hardware tree, --nuwa-dtb the reference board DTB')
    for name in ('cc', 'cxx'):
        executable = shutil.which(args.__dict__[name])
        if not executable:
            parser.error(f'--{name}: executable not found: {args.__dict__[name]}')
        args.__dict__[name] = args.__dict__[name] if not os.path.dirname(args.__dict__[name]) else executable

    board = read_toml(args.device / 'board.toml')
    check_overlay(board)
    print('PASS board.toml: D64AP audio=5/AID8004/HAL, D93AP AID8016 and no audio runtime key', flush=True)
    d64, d93 = check_resolved(args)
    print('PASS resolver: D64AP audio profile, D93AP none, shared /product/haptics', flush=True)
    check_boot_runtime_guard(args.unixnu)
    print('PASS build-boot-runtime.py: audio HAL only under the audio_tool guard', flush=True)
    check_hal_identity(args.device)
    print('PASS ShengAudioPlugIn.c: D64AP AID8004 identity, no D93AP claim, no runtime AID lookup', flush=True)
    check_cs35_driver(args.device)
    board_dtb = check_reference_dtb(args.unixnu, args.device, args.nuwa_dtb)
    print(f'PASS reference DTB: {board_dtb["amps"]} CS35L41 on GENI I2C 0x00880000, WCD938x reset gpio108, '
          f'no amplifier supply, SoundWire {",".join(board_dtb["swr"])}', flush=True)
    check_hardware_dtb(args.unixnu, args.dtb)
    print('PASS hardware DTB: nuwa/SM8550 tree, no board audio node, no acoustic-id', flush=True)
    donor = check_donor_im4p(args, d93.board)
    print(f'PASS donor DeviceTree: acoustic-id {donor["acoustic_id"]}, {donor["properties"]} board properties', flush=True)
    handoff = check_adt_handoff(args, d64.board, d93.board, args.dtb)
    print(f'PASS ADT handoff: D64 {handoff[D64]["bytes"]} B acoustic-id {AID_D64}, '
          f'D93 {handoff[D93]["bytes"]} B acoustic-id {AID_D93}, shared haptics', flush=True)
    with tempfile.TemporaryDirectory(prefix='nuwa-audio-') as directory:
        cases = build_and_run(args.cxx, args.cc, args.device, Path(directory))
    print(f'PASS host harnesses: {cases} cases (C++17/gnu++2b -Werror, C11 cs35 slots; '
          f'constants, struct fields and boot arguments anchored); hardware substituted', flush=True)
    print('PASS: nuwa audio profile isolation; host-only, no device or boot qualification.', flush=True)


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, KeyError, TypeError, ImportError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f'AUDIO: {exc}') from None
