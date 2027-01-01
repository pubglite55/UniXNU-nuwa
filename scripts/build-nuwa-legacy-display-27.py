#!/usr/bin/env python3
"""Build the nuwa display and peripheral archive for 22G100/D64AP or 24A446/D94AP."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tomllib
from kernel_target import ARCH, IOS_VERSION, TRIPLE

BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
_SUPPORTED_TARGETS = {
    ('27', '24A446'): ('d94ap', 'ios-27.0.1-24A446'),
    ('18', '22G100'): ('d64ap', 'ios-18.6.2-22G100'),
}
_TARGET_KEY = (IOS_VERSION.split('.')[0], BUILD)
if ARCH != 'arm64e' or _TARGET_KEY not in _SUPPORTED_TARGETS:
    raise SystemExit(f'build-nuwa-legacy-display-27.py supports arm64e iOS 27 (24A446) or iOS 18 (22G100), got {ARCH} {IOS_VERSION} {BUILD}.')
_DEVICE_CLASS, _DEFAULT_PROFILE = _SUPPORTED_TARGETS[_TARGET_KEY]

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/native-legacy-display'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
sys.path.insert(0, str(ROOT / 'scripts'))
_spec = importlib.util.spec_from_file_location('prepare_storage_headers', ROOT / 'scripts/prepare-storage-headers.py')
prepare_storage_headers = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(prepare_storage_headers)


def abi_fixture(stem):
    cls = Path(__file__).resolve().with_name(f'{stem}-{BUILD}-{_DEVICE_CLASS}.json')
    return cls if cls.is_file() else Path(__file__).resolve().with_name(f'{stem}-{BUILD}.json')


ABI_PATH = abi_fixture('legacy-display')
abi = json.loads(ABI_PATH.read_text())
BASE = abi.get('base_slots', 168)
slide = int(abi['collection_slide'], 16)
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R = abi['display'], abi['request']


def run(cmd, **kw):
    kw.setdefault('timeout', 300)
    return subprocess.check_output([str(x) for x in cmd], **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def formatted_rows(values, template, per=8):
    return '\n'.join('    ' + ', '.join(template.format(v) for v in values[i:i + per]) + ','
                     for i in range(0, len(values), per))


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)

    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1

PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    'create_default_fb_surface': 'void create_default_fb_surface()',
    'setDisplayDevice': 'IOReturn setDisplayDevice(uint32_t)',
    'setDigitalOutMode': 'IOReturn setDigitalOutMode(uint32_t,uint32_t)',
    'setColorRemapMode': 'IOReturn setColorRemapMode(uint32_t)',
    'getColorRemapMode': 'IOReturn getColorRemapMode(uint32_t *)',
    'protectionBits': 'uint64_t protectionBits()'
}
PROTOTYPES = {**PROTOTYPES, **abi.get('prototypes', {})}
by_slot = {slot: name for name, slot in abi['methods'].items()}
PURE_TARGET = int(abi['pure_target'], 16) if 'pure_target' in abi else slots[214][0]
pure = {i for i, (t, _) in enumerate(slots) if t == PURE_TARGET}
renames = []
for base, (name, suffix) in abi['names'].items():
    mangled = f'_ZN25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
    slot = abi['methods'].get(base) or int(base[len('opaque'):])
    require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} has the diversity of slot {slot}')
    renames.append(f'#define {base} {name}\n')
leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
HAS_DEFAULT_SURFACE = 'default_surface' in D and 'surface_root' in D
PROTECTION_BITS = '#define NATIVE_LEGACY_PROTECTION_BITS 1\n' if 'protectionBits' in abi['methods'] else ''
HAS_ALLOCATION_BINDING = '_native_legacy_surface_allocation' in abi['bindings']
default_surface_decl = ('extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);\n'
                        if HAS_DEFAULT_SURFACE else '')
default_surface_consts = (
    '#define NATIVE_LEGACY_DEFAULT_SURFACE 1\n'
    f"static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};\n"
    if HAS_DEFAULT_SURFACE else '#define NATIVE_LEGACY_DEFAULT_SURFACE 0\n'
)
install_default_surface_method = (
    f''' bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  IOLog("NativeLegacyDisplay: installDefaultSurface surface=%p %ux%u\\n",(void *)surface,width,height);
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  IOLog("NativeLegacyDisplay: installDefaultSurface root=%p\\n",(void *)root);
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  IOLog("NativeLegacyDisplay: installDefaultSurface created=%p\\n",(void *)surface);
  if(!surface)return false;
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
''' if HAS_DEFAULT_SURFACE else ''
)

header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
{default_surface_decl}struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
{default_surface_consts}{PROTECTION_BITS}#define NATIVE_LEGACY_CANCEL_SWAPS 1
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
{install_default_surface_method} void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
for i in range(BASE, len(slots)):
    if i in by_slot:
        header += f' virtual {PROTOTYPES[by_slot[i]]};\n'
    elif i in pure:
        header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
    else:
        header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeLegacyDisplay'], text=True), end='')


def macho(data):
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', raw if False else data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


obj = OUT / 'NativeLegacyDisplay.o'
raw = obj.read_bytes()
symbols = object_symbols(raw)
compiled = object_vtable(raw, symbols, '__ZTV19NativeLegacyDisplay', len(slots))
require(all(compiled), f'Exact owned {len(slots)}-entry vtable')
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) signed with IA, address diversity and original diversity {slots[i][1]:#x}')
family = range(*(int(x, 16) for x in abi['family_text'])) if 'family_text' in abi else range(0xfffffe000a27c000, 0xfffffe000a29a000)
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'No unresolved original abstract target at slot {i}')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < BASE and slots[i][0] not in family, f'Slot {i} ({name}) inherited from kernel')
        native.append(i)
require(pure <= set(owned), 'Every original abstract slot is implemented')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Every original-class import is bound: ' + ', '.join(sorted(undefined - set(bindings))))

DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    if name in DATA:
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'original-bindings.S').write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
for stem in ('original-bindings', 'original-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / f'{stem}.S', '-o', OUT / f'{stem}.o'])
llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
late = OUT / 'NativeLegacyDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp', obj, late])

r = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
KITS = ROOT / 'kits/sheng'


def compile_cpp(src, dst, extra=(), includes=()):
    cmd, args, i = [args0 for args0 in ([r['arguments'][0]] + list(includes))], r['arguments'], 1
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unknown-warning-option', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-mgeneral-regs-only',
            '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    run(cmd, cwd=r['directory'])


legacy_display_extra = ()
if (ROOT / 'build/qcom-usb-debug/libQcomXnuUsbDebug.a').is_file() and (ROOT / 'refer/QcomXnuUsbDebug/include/QcomUsbScreenshot.h').is_file():
    legacy_display_extra = ('-I', str(ROOT / 'refer/QcomXnuUsbDebug/include'), '-DXNU_QCOM_USB_DEBUG=1')
compile_cpp(KITS / 'LegacyDisplayProbe.cpp', OUT / 'LegacyDisplayProbe.o', legacy_display_extra)
support = OUT / 'LegacyDisplaySupport27.cpp'
support_parts = ['// SPDX-License-Identifier: BSD-2-Clause-Patent\n#include <stdint.h>\n']
if HAS_DEFAULT_SURFACE or not HAS_ALLOCATION_BINDING:
    support_parts.append(
        '#include <IOKit/IOMemoryDescriptor.h>\n'
        'extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);\n'
    )
if HAS_DEFAULT_SURFACE:
    support_parts.append(f'''#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {{
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);
    const uint64_t bytes=(stride*height+4095)&~uint64_t(4095);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={{"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"}};
    const uint64_t values[]={{width,height,stride,4,0x42475241,bytes}};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {{
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }}
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface)return nullptr;
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==0x42475241 &&
          native_legacy_surface_planes(surface)==0;
    if(!valid){{surface->release();return nullptr;}}
    return surface;
}}
''')
if not HAS_ALLOCATION_BINDING:
    support_parts.append('''extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);return memory?memory->getLength():0;
}
''')
support_parts.append(
    f"extern \"C\" const unsigned native_legacy_request_layout[6]={{{R['rect0']},{R['rect1']},{R['masks']},{R['options']},{R['dims']},{R['surfaces']}}};\n"
    '''extern "C" {char boot_progress_ext[8][48];}
extern "C" int boot_progress_prepare_scanout(void) {return 1;}
extern "C" void boot_progress_cancel_scanout(void) {}
extern "C" void boot_progress_stage(const char *) {}
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) {return 0;}
''')
support.write_text(''.join(support_parts))
compile_cpp(support, OUT / 'LegacyDisplaySupport27.o')

compile_cpp(KITS / 'KeyStoreProbe.cpp', OUT / 'KeyStoreProbe.o')
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeKeyStoreEvents'], text=True), end='')
keyevents_late = ROOT / 'build/apple-key-store-state/NativeKeyStoreEvents.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     ROOT / 'build/apple-key-store-state/NativeKeyStoreEvents.o', keyevents_late])
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
gop_late = ROOT / 'build/native-gop-presenter/NativeGOPPresenter.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     ROOT / 'build/native-gop-presenter/NativeGOPPresenter.o', gop_late])

# Compile NativeHidInput against pinned IOHIDFamily headers without triggering ShengNovatekTouch.
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or KITS.resolve().parents[1])
profile_path = Path(os.environ['UNIXNU_OS_PROFILE']) if os.environ.get('UNIXNU_OS_PROFILE') else ROOT / f'profiles/os/{_DEFAULT_PROFILE}/profile.toml'
profile = tomllib.loads(profile_path.read_text())
pins = {e['name']: e for e in profile.get('source', [])}
hid_src = (ROOT / 'refer/IOHIDFamily').resolve()
storage_src = (ROOT / 'refer/IOStorageFamily').resolve()
prepare_storage_headers.pinned_source(hid_src, pins['IOHIDFamily']['commit'])
HID_HDR_OUT = OUT / 'hid-headers'
hdr_report = prepare_storage_headers.prepare(storage_src, pins['IOStorageFamily']['commit'], HID_HDR_OUT)
hid_inc = HID_HDR_OUT / 'include'
for sdir, rel in ((hid_src / 'IOHIDFamily', 'IOKit/hid'), (hid_src / 'IOHIDSystem/IOKit/hidsystem', 'IOKit/hidsystem')):
    dst = hid_inc / rel
    dst.mkdir(parents=True, exist_ok=True)
    for p in sorted(sdir.glob('*.h')):
        shutil.copyfile(p, dst / p.name)
mac_kernel_hdrs = Path(hdr_report['sdk']) / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers'

# 22G100 IOHIDEventDriver table and event constructors (only when a qualified fixture exists for this build).
hid_abi = json.loads(abi_fixture('hid-device').read_text())
hid_event_path = abi_fixture('hid-event')
hid_event = json.loads(hid_event_path.read_text()) if hid_event_path.is_file() else None
HID_EVENT_HEADER = OUT / 'NuwaSensorEventAbi.h'
if hid_event:
    require(hid_event.get('kernelcache_sha256') == hid_abi.get('kernelcache_sha256'),
            'hid-event kernelcache pin matches hid-device')
    ev_slide = int(hid_event.get('collection_slide', '0x0'), 16)
    ev_driver_slots = [(int(t, 16) + ev_slide, int(d, 16)) for t, d in hid_event['driver_slots']]
    ev_slot_count = int(hid_event['driver_slot_count'])
    require(ev_slot_count == len(ev_driver_slots) == 220, 'hid-event driver slots')
    require(all(d <= 0xffff for _, d in ev_driver_slots), 'hid-event slot diversity is 16-bit')
    ev_methods = {k: int(v) for k, v in hid_event['driver_methods'].items()}
    require(ev_methods == {'setProperties': 44, 'dispatchEvent': 198, 'copyEvent': 201},
            'hid-event driver method slots')
    ev_bindings = {n: int(v, 16) + ev_slide for n, v in hid_event['bindings'].items()}
    for slot, name in ((44, '_nuwa_hid_driver_set_properties'), (198, '_nuwa_hid_driver_dispatch_event'),
                       (201, '_nuwa_hid_driver_copy_event')):
        require(ev_bindings.get(name) == ev_driver_slots[slot][0],
                f'hid-event {name} matches driver slot {slot}')
    HID_EVENT_HEADER.write_text(
        '// SPDX-License-Identifier: BSD-2-Clause-Patent\n#pragma once\n#include <stdint.h>\n'
        '#define NUWA_HID_EVENT_ABI 1\n'
        f'static constexpr unsigned kNuwaDriverSlotCount = {ev_slot_count}u;\n'
        f'static constexpr unsigned kNuwaDriverSetPropertiesSlot = {ev_methods["setProperties"]}u;\n'
        f'static constexpr unsigned kNuwaDriverDispatchSlot = {ev_methods["dispatchEvent"]}u;\n'
        f'static constexpr unsigned kNuwaDriverCopyEventSlot = {ev_methods["copyEvent"]}u;\n'
        f'static constexpr uintptr_t kNuwaOriginalHidDriverVtable = {int(hid_event["driver_vtable"], 16) + ev_slide:#x}ULL;\n'
        'static constexpr uintptr_t kNuwaDriverSlotTargets[kNuwaDriverSlotCount] = {\n'
        + formatted_rows([t for t, _ in ev_driver_slots], '{:#x}ULL') + '\n};\n'
        'static constexpr uint16_t kNuwaDriverSlotDiversities[kNuwaDriverSlotCount] = {\n'
        + formatted_rows([d for _, d in ev_driver_slots], '{:#x}u') + '\n};\n')
else:
    HID_EVENT_HEADER.write_text('// SPDX-License-Identifier: BSD-2-Clause-Patent\n#pragma once\n#define NUWA_HID_EVENT_ABI 0\n')

compile_cpp(DEVICE / 'drivers/ShengHidInput/NativeHidInput.cpp', OUT / 'NativeHidInput.o',
            extra=('-DNATIVE_HID_SOURCE_API=1',),
            includes=('-I', str(hid_inc), '-idirafter', str(mac_kernel_hdrs)))
compile_cpp(KITS / 'HidInputProbe.cpp', OUT / 'HidInputProbe.o')
compile_cpp(KITS / 'NuwaSensorHid.cpp', OUT / 'NuwaSensorHid.o',
            extra=('-DNATIVE_HID_SOURCE_API=1', '-I', str(OUT)),
            includes=('-I', str(hid_inc), '-idirafter', str(mac_kernel_hdrs)))
compile_cpp(KITS / 'NuwaSensorsProbe.cpp', OUT / 'NuwaSensorsProbe.o', ('-I', str(KITS)))
compile_cpp(KITS / 'ButtonProbe.cpp', OUT / 'ButtonProbe.o', ('-I', str(KITS)))
compile_cpp(KITS / 'NuwaFtm5Touch.cpp', OUT / 'NuwaFtm5Touch.o', ('-I', str(KITS)))
compile_cpp(KITS / 'CpuFreqProbe.cpp', OUT / 'CpuFreqProbe.o', ('-I', str(KITS)))
compile_cpp(KITS / 'ThermalProbe.cpp', OUT / 'ThermalProbe.o', ('-I', str(KITS)))
compile_cpp(KITS / 'NuwaPanelProbe.cpp', OUT / 'NuwaPanelProbe.o', ('-I', str(KITS)))
compile_cpp(KITS / 'NuwaHapticsProbe.cpp', OUT / 'NuwaHapticsProbe.o', ('-I', str(KITS)))
compile_cpp(KITS / 'NuwaFlashProbe.cpp', OUT / 'NuwaFlashProbe.o', ('-I', str(KITS)))
compile_cpp(KITS / 'NuwaNfcProbe.cpp', OUT / 'NuwaNfcProbe.o', ('-I', str(KITS)))
gpu_includes = tuple(
    x for d in (
        'kits/sheng',
        'drivers/Adreno740',
        'kits/ArmSmmu4K',
        'kits/AdrenoFirmware',
        'kits/AdrenoPM4',
        'kits/Sm8550Platform',
    ) for x in ('-I', str(ROOT / d))
)
compile_cpp(KITS / 'GpuPowerProbe.cpp', OUT / 'GpuPowerProbe.o', gpu_includes)


def compile_c(src, dst, recipe='osfmk/DEVELOPMENT/startup.o.json', extra=()):
    """A C board core with the flags of one kernel C file (osfmk for the cores, bsd for the VFS readers)."""
    rc = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837' / recipe).read_text().strip().rstrip(','))
    cmd, args, i = [], rc['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rc['file']:
            cmd.append(str(src))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            if value == '-o':
                cmd += ['-o', str(dst)]
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unknown-warning-option', '-mgeneral-regs-only',
            '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(KITS), *extra]
    run(cmd, cwd=rc['directory'])


# The audio DSP and the battery manager on it: the sources the sheng port runs. AdspProbe boots the DSP
# (PAS authentication, QMP load_state, RPMh rails) and serves GLINK; ShengBattery publishes the
# IOPMPowerSource from the battery manager's properties; ShengBattmgr codes the messages and
# ShengChargeAuth the charger handshake. BatteryProbe starts the battery when the DSP runs (adsp=2).
QSH_SENSORS = DEVICE / 'drivers/QcomQshSensors'
require((QSH_SENSORS / 'SensorsPack.c').is_file() and (QSH_SENSORS / 'SensorsRpc.c').is_file(),
        'QcomQshSensors sources (drivers/QcomQshSensors)')
adsp_cpp = ('AdspProbe', 'BatteryProbe', 'ShengBattery', 'NuwaSensorsFastRpc')
adsp_c = ('AdspFirmware', 'FatVolume', 'QcomMdt', 'QcomQrtr', 'ShengQrtr', 'QcomSmem', 'QcomSmp2p',
          'QcomGlink', 'QcomQmp', 'QcomRpmh', 'ShengBattmgr', 'ShengChargeAuth',
          'NuwaSensorsProto', 'NuwaSensorsCore', 'NuwaSensorsCompass', 'NuwaSensorsHid', 'NuwaSensorsPack',
          'NuwaSensorsRpc')
for stem in adsp_cpp:
    # NuwaSensorsFastRpc.cpp (S1.2, default off): FastRPC file-service glue over the shared fastrpcglink-apps-dsp
    # channel; it includes the vendored drivers/QcomQshSensors headers.
    extra = ('-I', str(QSH_SENSORS)) if stem == 'NuwaSensorsFastRpc' else ()
    compile_cpp(KITS / (stem + '.cpp'), OUT / (stem + '.o'), extra)
for stem in adsp_c:
    compile_c(KITS / (stem + '.c'), OUT / (stem + '.o'),
              'bsd/DEVELOPMENT/kern_exec.o.json' if stem == 'AdspFirmware' else 'osfmk/DEVELOPMENT/startup.o.json')
# UniXNU/QcomQshSensors @ c6d6e7a: portable SSCPACK1 pack parser + FastRPC reverse file service (S1.1/S1.2).
for stem in ('SensorsPack', 'SensorsRpc'):
    compile_c(QSH_SENSORS / (stem + '.c'), OUT / (stem + '.o'), extra=('-I', str(QSH_SENSORS)))
adsp_objects = [OUT / (stem + '.o') for stem in adsp_cpp + adsp_c] + [OUT / 'SensorsPack.o', OUT / 'SensorsRpc.o']
# ShengBattery's class is registered by BatteryProbe once the classes this file defines can be loaded:
# the initializer leaves __mod_init_func and is called by name (as the sheng build does).
battery_late = OUT / 'ShengBattery.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_ShengBattery.cpp',
     OUT / 'ShengBattery.o', battery_late])
adsp_objects[adsp_cpp.index('ShengBattery')] = battery_late

# SM8550 X70 baseband (opt-in baseband=1; absent or 0 is a no-op): X70 transport + IPA SMMU + CommCenter
# bridge, linked behind -DNUWA_BASEBAND=1. Deduplicated against the copies already in the link:
# QcomSmem/QcomMdt/QcomSmp2p/QcomQmp/QcomRpmh (package/) and ArmSmmu4K* (kits/ArmSmmu4K) are not compiled
# again; the driver's GLINK symbols are sdx70_glink_* so they cannot collide with package/QcomGlink.c.
# NuwaBasebandProbe.cpp is the board adapter (UFS FAT firmware, RMTFS RAM overlay, APPS SMMU lock).
# QcomSdx70Mpss.o defines nuwa_baseband_ipcc_armed / nuwa_modem_ipcc_irq, so the NuwaStage1Stubs.cpp
# defaults are compiled out with -DNUWA_BASEBAND=1 (see stub_flags). -Wno-error: the ported driver is
# built with warnings visible but not fatal (same as the fuxi baseband build).
baseband_objects = []
if BUILD == '22G100':
    BASEBAND = DEVICE / 'drivers/QcomSdx70Baseband'
    baseband_flags = ('-I', str(BASEBAND / 'include'), '-I', str(BASEBAND / 'transport'),
                      '-I', str(BASEBAND / 'ipa'), '-I', str(BASEBAND / 'commcenter'),
                      '-I', str(BASEBAND / 'ims'), '-DKERNEL=1', '-DNUWA_BASEBAND_RUNTIME_CHIP', '-Wno-error')
    for stem in ('QcomGlink', 'QcomQrtr', 'QcomRmtfs', 'QcomTftp'):
        compile_c(BASEBAND / 'transport' / (stem + '.c'), OUT / (stem + '.bb.o'), extra=baseband_flags)
        baseband_objects.append(OUT / (stem + '.bb.o'))
    compile_c(BASEBAND / 'ipa' / 'QcomIpaSmmu.c', OUT / 'QcomIpaSmmu.bb.o', extra=baseband_flags)
    baseband_objects.append(OUT / 'QcomIpaSmmu.bb.o')
    compile_cpp(BASEBAND / 'transport' / 'QcomSdx70Mpss.cpp', OUT / 'QcomSdx70Mpss.o', baseband_flags)
    compile_cpp(BASEBAND / 'commcenter' / 'coachz_baseband.cpp', OUT / 'coachz_baseband.o', baseband_flags)
    compile_c(KITS / 'NuwaVoiceCall.c', OUT / 'NuwaVoiceCall.o', extra=('-I', str(BASEBAND / 'include')))
    baseband_late = OUT / 'coachz_baseband.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_coachz_baseband.cpp',
         OUT / 'coachz_baseband.o', baseband_late])
    compile_c(KITS / 'NuwaBasebandGate.c', OUT / 'NuwaBasebandGate.o')
    compile_cpp(KITS / 'NuwaBasebandProbe.cpp', OUT / 'NuwaBasebandProbe.o',
                ('-I', str(BASEBAND / 'include'), '-I', str(BASEBAND / 'transport'),
                 '-I', str(BASEBAND / 'ipa'), '-I', str(BASEBAND / 'commcenter'),
                 '-I', str(BASEBAND / 'ims'), '-DKERNEL=1', '-DNUWA_BASEBAND_RUNTIME_CHIP', '-Wno-error'))
    baseband_objects = [OUT / 'QcomSdx70Mpss.o', baseband_late, *baseband_objects,
                        OUT / 'NuwaBasebandGate.o', OUT / 'NuwaVoiceCall.o', OUT / 'NuwaBasebandProbe.o']

WIFI = Path(os.environ.get('ATH12K_WIFI_DIR') or DEVICE / 'drivers/Ath12kWifi')
require((WIFI / 'include/nw_abi.h').exists(), 'Ath12kWifi module directory')
hw_objects = []
for stem, extra in (
    ('BacklightProbe', ('-I', str(KITS))),
    ('ShengSleep', ('-I', str(KITS))),
    ('WifiProbe', ('-I', str(KITS), '-I', str(WIFI / 'include'))),
    ('WifiAwdl', ('-I', str(KITS), '-I', str(WIFI / 'include'))),
    ('AudioProbe', ('-I', str(KITS), '-DNUWA_AUDIO_CS35L41=1')),
):
    compile_cpp(KITS / (stem + '.cpp'), OUT / (stem + '.o'), extra)
    hw_objects.append(OUT / (stem + '.o'))
for stem, extra in (
    ('AppleARMBacklight', ('-I', str(KITS))),
    ('ThermalLevel', ('-I', str(KITS))),
    ('WifiNet', ('-I', str(KITS), '-I', str(WIFI / 'include'))),
    ('ShengAudioService', ('-I', str(KITS))),
):
    compile_cpp(KITS / (stem + '.cpp'), OUT / (stem + '.o'), extra)
    late_obj = OUT / (stem + '.late.o')
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', f'--globalize-symbol=__GLOBAL__sub_I_{stem}.cpp',
         OUT / (stem + '.o'), late_obj])
    hw_objects.append(late_obj)
for stem in ('GeniI2c', 'MhiBoot', 'ShengGpr', 'ShengAudioReach', 'NuwaCs35l41', 'ShengScm'):
    # ShengScm.c: the board's yielding-SCM lock shared by AdspProbe/GpuPowerProbe/VideoProbe (ShengScm.h).
    compile_c(KITS / (stem + '.c'), OUT / (stem + '.o'))
    hw_objects.append(OUT / (stem + '.o'))
# IR blaster: the ported GENI SPI master (drivers/QcomGeniSpi, UniXNU/QcomGeniSpi eac47ba) and the nuwa board probe.
GENI_SPI = DEVICE / 'drivers/QcomGeniSpi'
require((GENI_SPI / 'GeniSpi.c').is_file(), 'QcomGeniSpi module directory (drivers/QcomGeniSpi)')
compile_c(GENI_SPI / 'GeniSpi.c', OUT / 'GeniSpi.o', extra=('-I', str(GENI_SPI)))
compile_cpp(KITS / 'NuwaIrProbe.cpp', OUT / 'NuwaIrProbe.o',
            ('-I', str(KITS), '-I', str(GENI_SPI)))
hw_objects += [OUT / 'GeniSpi.o', OUT / 'NuwaIrProbe.o']
wifi_objects = [
    Path(line.split(' ', 1)[1])
    for line in run(['python3', ROOT / 'scripts/build-ath12k-wifi.py', WIFI, OUT / 'ath12k-wifi'], text=True).splitlines()
    if line.startswith('OBJ ')
]
hw_objects += wifi_objects
run([llvm / 'llvm-objcopy', '--redefine-syms=' + str(OUT / 'ath12k-wifi/wifi-abi-rename.txt'), OUT / 'WifiAwdl.o'])

# QcaBluetooth is an embedded component in the assembled 22G100 tree.
# USB builds the shared clock/lock provider, storage builds BluetoothFirmware.c.
bt_sources = []
video_objects = []
video_sources = []
stub_flags = ()
rtc_objects = []
rtc_sources = []
if BUILD == '22G100':
    qca = ROOT / 'drivers/QcaBluetooth'
    soc = ROOT / 'kits/Sm8550Platform'
    bt_out = OUT / 'qca-bluetooth'
    builder = ROOT / 'scripts/build-qca-bluetooth.py'
    require((qca / 'include/qbt.h').is_file(), 'missing resolved QcaBluetooth component')
    # Linux sources may need fetching on the first build. Preserve diagnostics in the archive log.
    subprocess.run([sys.executable, builder, qca, bt_out, '--tree', ROOT, '--external-gcc'],
                   check=True, timeout=600)
    report = json.loads((bt_out / 'report.json').read_text())
    required = {'qbt_core.o', 'qbt_linux.o', 'qbt_geni.o', 'qbt_transport.o', 'btqca.o',
                'Sm8550GeniUart.o', 'Sm8550QupDma.o'}
    require(report['built'] and set(report['objects']) == required, 'incomplete Bluetooth controller object set')
    for name, digest in report['objects'].items():
        require(sha(bt_out / name) == digest, f'Bluetooth object mismatch: {name}')
        hw_objects.append(bt_out / name)
    compile_cpp(KITS / 'BluetoothProbe.cpp', OUT / 'BluetoothProbe.o',
                ('-I', str(KITS), '-I', str(qca / 'include'), '-I', str(soc)))
    hw_objects.append(OUT / 'BluetoothProbe.o')
    compile_cpp(KITS / 'NuwaRtcPersist.cpp', OUT / 'NuwaRtcPersist.o', ('-I', str(KITS)))
    rtc_objects = [OUT / 'NuwaRtcPersist.o']
    rtc_sources = [KITS / 'NuwaRtcPersist.cpp', KITS / 'NuwaRtcOffsetCore.h', KITS / 'BoardClock.h']
    stub_flags = ('-DNUWA_QCA_BLUETOOTH=1', '-DNUWA_VIDEO=1', '-DNUWA_RTC_PERSIST=1', '-DNUWA_BASEBAND=1')
    bt_sources = [builder, qca / 'tools/source-lock.json', qca / 'tools/prepare-linux.py',
                  KITS / 'BluetoothProbe.cpp', KITS / 'BluetoothFirmware.h', KITS / 'BluetoothHciTrace.h',
                  KITS / 'SmmuBypass.h',
                  soc / 'Sm8550GeniUart.h', soc / 'Sm8550QupDma.h']
    bt_sources += [Path(path) for path in report['source']]
    for directory in ('include', 'src', 'shim', 'out/linux'):
        bt_sources += sorted((qca / directory).rglob('*.h'))

    # Video: SM8550 iris VPU (QcomIris), its clock/SMMU helpers, and VideoToolbox paravirtualized codecs.
    # Firmware vpu30_4v.mbn comes from the Data addon (firmware_tools = scripts/stage-video-firmware.py).
    iris = DEVICE / 'drivers/QcomIris'
    iris_out = OUT / 'qcom-iris'
    video_objects = [Path(line.split(' ', 1)[1]) for line in run([sys.executable, ROOT / 'scripts/build-qcom-iris.py',
        iris, iris_out, '--tree', ROOT], text=True, timeout=3600).splitlines() if line.startswith('OBJ ')]
    plat = ROOT / 'kits/Sm8550Platform'
    for stem in ('Sm8550VideoCc', 'Sm8550AppsSmmu'):
        compile_c(plat / (stem + '.c'), OUT / (stem + '.o'), extra=('-I', str(plat), '-I', str(ROOT / 'kits/ArmSmmu4K'), '-Os'))
        video_objects.append(OUT / (stem + '.o'))
    iris_flags = ('-Os', '-I', str(KITS), '-I', str(iris / 'include'), '-I', str(iris / 'kernel'),
                  '-I', str(iris / 'shim'), '-I', str(iris / 'deps/linux/drivers/media/platform/qcom/iris'),
                  '-I', str(plat), '-I', str(ROOT / 'kits/ArmSmmu4K'),
                  '-DQCOM_IRIS_ENABLE_ENCODER=1', '-DQCOM_IRIS_HEAP_TABLES=1')
    for src in (KITS / 'VideoProbe.cpp', KITS / 'VideoToolboxProbe.cpp', iris / 'kernel/IrisMedia.cpp',
                iris / 'kernel/VtHost.cpp', iris / 'kernel/VtParavirt.cpp'):
        compile_cpp(src, OUT / (src.stem + '.o'), iris_flags)
    vp_late = OUT / 'VtParavirt.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_VtParavirt.cpp', OUT / 'VtParavirt.o', vp_late])
    video_objects += [OUT / 'VideoProbe.o', OUT / 'VideoToolboxProbe.o', OUT / 'IrisMedia.o', OUT / 'VtHost.o', vp_late]
    video_sources = [ROOT / 'scripts/build-qcom-iris.py', iris / 'tools/source-lock.json',
                     KITS / 'VideoProbe.cpp', KITS / 'VideoToolboxProbe.cpp',
                     iris / 'kernel/IrisMedia.cpp', iris / 'kernel/VtHost.cpp', iris / 'kernel/VtParavirt.cpp',
                     plat / 'Sm8550VideoCc.c', plat / 'Sm8550AppsSmmu.c']
    for directory in ('include', 'kernel', 'shim', 'src'):
        video_sources += sorted((iris / directory).glob('*.h'))

    # Camera Phase 1 (iOS 18.6.2 22G100 / D64AP): AppleH16CamIn IOKit service for H16ISP.mediacapture.
    compile_cpp(KITS / 'NuwaCameraProbe.cpp', OUT / 'NuwaCameraProbe.o', ('-I', str(KITS)))
    compile_cpp(KITS / 'NuwaCameraService.cpp', OUT / 'NuwaCameraService.o', ('-I', str(KITS)))
    camera_late = OUT / 'NuwaCameraService.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_NuwaCameraService.cpp', OUT / 'NuwaCameraService.o', camera_late])
    video_objects += [OUT / 'NuwaCameraProbe.o', camera_late]
    video_sources += [KITS / 'NuwaCameraProbe.cpp', KITS / 'NuwaCameraService.cpp',
                      ROOT / 'scripts/build-camera-hal.py', ROOT / 'scripts/sanitize-camera-d64.py',
                      DEVICE / 'camera/NuwaIspCapture.m', DEVICE / 'camera/NuwaCameraFill.h',
                      DEVICE / 'camera/NuwaCameraPattern.h', DEVICE / 'camera/NuwaCameraTiming.h',
                      DEVICE / 'camera/NuwaCameraLive.h',
                      DEVICE / 'package/NuwaVcpCfgReady.h',
                      DEVICE / 'camera/vcp_hevc.cfg']

    # Camera Phase 2B (iOS 18.6.2 22G100 / D64AP): SM8550 QcomCamera pure-kernel
    # CAMSS core (nuwa default 4-stream / sheng reference) + Darwin IOKit bridge.
    qcam = DEVICE / 'drivers/QcomCamera'
    qcam_out = OUT / 'qcom-camera'
    qcam_objects = [Path(line.split(' ', 1)[1]) for line in run([
        sys.executable, ROOT / 'scripts/build-qcom-camera.py', qcam, qcam_out, '--tree', ROOT],
        text=True, timeout=3600).splitlines() if line.startswith('OBJ ')]
    require(len(qcam_objects) >= 10, 'QcomCamera core object set')
    compile_cpp(qcam / 'kernel/QcomCameraDarwin.cpp', OUT / 'QcomCameraDarwin.o',
                ('-Os', '-I', str(qcam / 'include'), '-I', str(qcam / 'kernel')))
    video_objects += qcam_objects + [OUT / 'QcomCameraDarwin.o']
    video_sources += [ROOT / 'scripts/build-qcom-camera.py',
                      qcam / 'kernel/QcomCameraDarwin.cpp', qcam / 'kernel/QcomCameraDarwin.h']
    for qdir in ('include', 'src'):
        video_sources += sorted((qcam / qdir).glob('*.h'))
    video_sources += sorted((qcam / 'src').glob('*.c'))

compile_cpp(KITS / 'NuwaStage1Stubs.cpp', OUT / 'NuwaStage1Stubs.o', stub_flags)

hid_slots = [(int(t, 16), int(d, 16)) for t, d in hid_abi['slots']]
hid_pure = {i for i, (t, _) in enumerate(hid_slots) if t == PURE_TARGET}
hid_raw = (OUT / 'NativeHidInput.o').read_bytes()
hid_found = object_symbols(hid_raw)
hid_bindings = {n: int(v, 16) + slide for n, v in hid_abi['bindings'].items()}
by_diversity = {}
for i, (_, d) in enumerate(hid_slots):
    by_diversity.setdefault(d, []).append(i)
vtables = [n for n, _, k in hid_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
slot_of = {}
for vt_name in vtables:
    for i, entry in enumerate(object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))):
        if entry and '11IOHIDDevice' in entry[0]:
            require(slot_of.setdefault(entry[0], i) == i, f'{entry[0]}: consistent slot')
for name in sorted({n for n, _, k in hid_found if k == 1 and '11IOHIDDevice' in n} - set(hid_bindings)):
    if name in slot_of:
        slot = slot_of[name]
    else:
        matches = by_diversity.get(discriminator(name[1:]), [])
        require(len(matches) == 1, f'{name}: unique IOHIDDevice slot for discriminator')
        slot = matches[0]
    require(slot not in hid_pure, f'{name}: concrete original slot')
    hid_bindings[name] = hid_slots[slot][0] + slide

# NuwaSensorHid overrides newUserClient (the orientation 'ashd' user client) and may reference IOHIDDevice
# methods NativeHidInput does not; bind any additional concrete slots before the archive symbol check.
nuwa_hid_found = object_symbols((OUT / 'NuwaSensorHid.o').read_bytes())
for name in sorted({n for n, _, k in nuwa_hid_found if k == 1 and '11IOHIDDevice' in n} - set(hid_bindings)):
    if name in slot_of:
        slot = slot_of[name]
    else:
        matches = by_diversity.get(discriminator(name[1:]), [])
        require(len(matches) == 1, f'{name}: unique IOHIDDevice slot for discriminator')
        slot = matches[0]
    require(slot not in hid_pure, f'{name}: concrete original slot')
    hid_bindings[name] = hid_slots[slot][0] + slide
for vt_name in vtables:
    entries = object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))
    require(all(entries), f'{vt_name}: complete IOHIDDevice vtable')
    for i, (name, word) in enumerate(entries):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == hid_slots[i][1],
                f'{vt_name} slot {i} ({name}) diversity mismatch')
        if '11IOHIDDevice' in name:
            require(hid_bindings.get(name) == hid_slots[i][0] + slide, f'{vt_name} slot {i} binding mismatch')

HID_DATA = {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}
hid_text, hid_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(hid_bindings.items()):
    if name in HID_DATA:
        hid_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        hid_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        hid_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'hid-bindings.S').write_text(hid_text)
(OUT / 'hid-addresses.S').write_text(hid_addresses)
for stem in ('hid-bindings', 'hid-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / f'{stem}.S', '-o', OUT / f'{stem}.o'])
hid_event_objects = []
if hid_event:
    ev_text, ev_addresses = '.text\n.p2align 2\n', ''
    for name, va in sorted(ev_bindings.items()):
        ev_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        ev_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (OUT / 'hid-event-bindings.S').write_text(ev_text)
    (OUT / 'hid-event-addresses.S').write_text(ev_addresses)
    for stem in ('hid-event-bindings', 'hid-event-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / f'{stem}.S', '-o', OUT / f'{stem}.o'])
    ev_defined = {n for n, _, k in object_symbols((OUT / 'hid-event-bindings.o').read_bytes()) if k == 0xf}
    require(set(ev_bindings) <= ev_defined,
            'hid-event trampolines define Mach-O symbols: ' + ', '.join(sorted(set(ev_bindings) - ev_defined)))
    hid_event_objects = [OUT / 'hid-event-bindings.o', OUT / 'hid-event-addresses.o']
hid_late = OUT / 'NativeHidInput.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeHidInput.cpp',
     OUT / 'NativeHidInput.o', hid_late])
nuwa_sensor_hid_late = OUT / 'NuwaSensorHid.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NuwaSensorHid.cpp',
     OUT / 'NuwaSensorHid.o', nuwa_sensor_hid_late])

# USB device & host mode: native SM8550 subclasses of AppleUSBXDCI & AppleUSBXHCI (USB 2.0 high-speed on nuwa).
compile_c(ROOT / 'kits/Sm8550Platform/Sm8550Gcc.c', OUT / 'Sm8550Gcc.o',
          extra=('-I', str(ROOT / 'kits/Sm8550Platform')))
usb_abi = json.loads(Path(__file__).resolve().with_name(f'usb-xdci-{BUILD}.json').read_text())
xhci_abi_early = json.loads(Path(__file__).resolve().with_name(f'usb-xhci-{BUILD}.json').read_text())
usb_kernel_text = (
    range(*(int(x, 16) for x in xhci_abi_early['kernel_text']))
    if 'kernel_text' in xhci_abi_early
    else range(0xfffffe000b000000, 1 << 64)
)
usb_slide = int(usb_abi['collection_slide'], 16)
usb_slots = [(int(t, 16), int(d, 16)) for t, d in usb_abi['slots']]
usb_methods = {int(k): v for k, v in usb_abi['methods'].items()}
usb_pure_target = int(usb_abi['pure_virtual_target'], 16) if 'pure_virtual_target' in usb_abi else PURE_TARGET
usb_pure = {i for i, (t, _) in enumerate(usb_slots) if t == usb_pure_target}
usb_base_slots = usb_abi.get('base_slots', 168)
usb_slot_by_div = {d: t for t, d in usb_slots[:usb_base_slots]}
USB = DEVICE / 'drivers/QcomDwc3'
require((USB / 'QcomDwc3.cpp').exists(), 'QcomDwc3 module directory')
USB_OUT = OUT / 'qcom-dwc3'
USB_OUT.mkdir(parents=True, exist_ok=True)
usb_names = ({int(k): v for k, v in usb_abi['macros'].items()} if 'macros' in usb_abi else
             {179: 'XDCI_KEEP_CONFIGURATIONS', 227: 'XDCI_DESIRED_POWER', 267: 'XDCI_TRANSPORT_ACTIVE', 268: 'XDCI_POWER_ON',
              269: 'XDCI_POWER_OFF', 270: 'XDCI_PARAMETERS', 275: 'XDCI_CONTROLLER_RESET', 277: 'XDCI_PERIODIC_USAGE',
              278: 'XDCI_PERIODIC_SET'})
usb_header = '''// Generated from the reviewed AppleUSBXDCI fixture; opaque private storage only.
#pragma once
#include <IOKit/IOService.h>
'''
for off_key, macro_name in (('map', 'XDCI_OFF_MAP'), ('va', 'XDCI_OFF_VA'), ('periodic', 'XDCI_OFF_PERIODIC'), ('params', 'XDCI_OFF_PARAMS')):
    if off_key in usb_abi.get('private_offsets', {}):
        usb_header += f'#define {macro_name} {usb_abi["private_offsets"][off_key]}\n'
for slot, macro in usb_names.items():
    usb_header += f'#define {macro} {usb_methods[slot]["name"]}\n'
xdci_base_overrides = [
    (None, ' void free() override;'),
    (None, ' bool init(OSDictionary *properties=nullptr) override;'),
    (None, ' IOReturn setProperties(OSObject *) override;'),
    (None, ' bool willTerminate(IOService *,IOOptionBits) override;'),
    (None, ' bool start(IOService *) override;'),
    (None, ' void stop(IOService *) override;'),
    (0x5ec5, ' bool terminate(IOOptionBits options=0) override;'),
    (None, ' IOWorkLoop *getWorkLoop() const override;'),
    (None, ' IOReturn callPlatformFunction(const OSSymbol *,bool,void *,void *,void *,void *) override;'),
    (0x699e, ' IOReturn setPowerState(unsigned long,IOService *) override;'),
    (0x2b52, ' unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;'),
    (0xf40e, ' unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;'),
    (0x0f88, ' IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;'),
    (0x8700, ' IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;'),
]
usb_header += f'''class AppleUSBXDCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXDCI)
 unsigned char originalPrivate[{usb_abi['instance_size']}-sizeof(IOService)];
public:
'''
for div, decl in xdci_base_overrides:
    if div is not None and usb_slot_by_div.get(div) in usb_kernel_text:
        continue
    usb_header += decl + '\n'
for i in range(usb_abi.get('base_slots', 168), len(usb_slots)):
    m = usb_methods[i]
    suffix = '=0' if i in usb_pure else ''
    usb_header += f' virtual {m["returns"]} {m["name"]}({m["parameters"]}){suffix};\n'
usb_header += f'}};\nstatic_assert(sizeof(AppleUSBXDCI)=={usb_abi["instance_size"]},"Original controller instance size");\n'
(USB_OUT / 'OriginalUsbXdciABI.h').write_text(usb_header)

xhci_abi = json.loads(Path(__file__).resolve().with_name(f'usb-xhci-{BUILD}.json').read_text())
xhci_slide = int(xhci_abi['collection_slide'], 16)
xhci_slots = [(int(t, 16), int(d, 16)) for t, d in xhci_abi['slots']]
xhci_methods = {int(k): v for k, v in xhci_abi['methods'].items()}
xhci_names = ({int(k): v for k, v in xhci_abi['macros'].items()} if 'macros' in xhci_abi else
              {188: 'XHCI_DESIRED_POWER', 315: 'XHCI_READ64', 317: 'XHCI_WRITE64'})
xhci_header = '''// Generated from the reviewed AppleUSBXHCI fixture; opaque private storage only.
#pragma once
#include <IOKit/IOService.h>
'''
for slot, macro in xhci_names.items():
    xhci_header += f'#define {macro} {xhci_methods[slot]["name"]}\n'
xhci_header += f'''class AppleUSBXHCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXHCI)
 unsigned char originalPrivate[{xhci_abi['instance_size']}-sizeof(IOService)];
public:
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 bool didTerminate(IOService *,IOOptionBits,bool *) override;
 void systemWillShutdown(IOOptionBits) override;
 void registerService(IOOptionBits options=0) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 bool open(IOService *,IOOptionBits options=0,void *arg=nullptr) override;
 void close(IOService *,IOOptionBits options=0) override;
 bool handleOpen(IOService *,IOOptionBits,void *) override;
 void handleClose(IOService *,IOOptionBits) override;
 bool handleIsOpen(const IOService *) const override;
 bool terminate(IOOptionBits options=0) override;
 bool matchPropertyTable(OSDictionary *,SInt32 *) override;
'''
xhci_attach_target = next((int(t, 16) for t, d in xhci_abi_early['slots'][:xhci_abi_early.get('base_slots', 168)] if int(d, 16) == 0x9be9), None)
if xhci_attach_target not in usb_kernel_text:
    xhci_header += ' bool attach(IOService *) override;\n'
xhci_header += f''' IOWorkLoop *getWorkLoop() const override;
 IOReturn message(UInt32,IOService *,void *arg=nullptr) override;
 IOReturn messageClients(UInt32,void * =nullptr,vm_size_t=0) override;
 void PMstop() override;
 IOReturn setPowerState(unsigned long,IOService *) override;
 unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;
 unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;
 IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
 IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
'''
for i in range(xhci_abi.get('base_slots', 168), len(xhci_slots)):
    m = xhci_methods[i]
    xhci_header += f' virtual {m["returns"]} {m["name"]}({m["parameters"]});\n'
xhci_header += f'}};\nstatic_assert(sizeof(AppleUSBXHCI)=={xhci_abi["instance_size"]},"Original controller instance size");\n'
(USB_OUT / 'OriginalUsbXhciABI.h').write_text(xhci_header)

usb_flags = ('-I', str(USB_OUT), '-I', str(USB), '-I', str(KITS), '-DNUWA_USB2_ONLY=1')
compile_cpp(USB / 'QcomDwc3.cpp', USB_OUT / 'QcomDwc3.o', usb_flags)
compile_cpp(KITS / 'UsbProbe.cpp', USB_OUT / 'UsbProbe.o', usb_flags)
usb_raw = (USB_OUT / 'QcomDwc3.o').read_bytes()
usb_found = object_symbols(usb_raw)
usb_bindings = {n: int(v, 16) + usb_slide for n, v in usb_abi['bindings'].items()}
usb_vt = '__ZTV12QcomDwc3Xdci'
usb_entries = object_vtable(usb_raw, usb_found, usb_vt, len(usb_slots))
require(all(usb_entries), f'{usb_vt}: at least the {len(usb_slots)} AppleUSBXDCI entries')
for i, (name, word) in enumerate(usb_entries):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == usb_slots[i][1],
            f'{usb_vt} slot {i} ({name}) signed with the original diversity {usb_slots[i][1]:#x}')
    if '12AppleUSBXDCI' in name:
        require(i not in usb_pure, f'{usb_vt} slot {i} ({name}) implements an abstract original slot')
        require(usb_bindings.setdefault(name, usb_slots[i][0] + usb_slide) == usb_slots[i][0] + usb_slide, f'{name}: one original address')
    elif not name.startswith(('__ZN12QcomDwc3Xdci', '__ZNK12QcomDwc3Xdci')):
        require(i < usb_abi.get('base_slots', 168), f'{usb_vt} slot {i} ({name}) is inherited from IOService')
usb_slot_by_diversity = {d: i for i, (_, d) in enumerate(usb_slots)}
for name in sorted({n for n, _, k in usb_found if k == 1 and '12AppleUSBXDCI' in n} - set(usb_bindings)):
    slot = usb_slot_by_diversity.get(discriminator(name[1:]))
    require(slot is not None and slot not in usb_pure, f'{name}: an original concrete AppleUSBXDCI slot')
    usb_bindings[name] = usb_slots[slot][0] + usb_slide

xhci_bindings = {n: int(v, 16) + xhci_slide for n, v in xhci_abi['bindings'].items()}
xhci_vt = '__ZTV12QcomDwc3Xhci'
xhci_entries = object_vtable(usb_raw, usb_found, xhci_vt, len(xhci_slots))
require(all(xhci_entries), f'{xhci_vt}: at least the {len(xhci_slots)} AppleUSBXHCI entries')
for i, (name, word) in enumerate(xhci_entries):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == xhci_slots[i][1],
            f'{xhci_vt} slot {i} ({name}) signed with the original diversity {xhci_slots[i][1]:#x}')
    if '12AppleUSBXHCI' in name:
        require(xhci_bindings.setdefault(name, xhci_slots[i][0] + xhci_slide) == xhci_slots[i][0] + xhci_slide, f'{name}: one original address')
    elif not name.startswith(('__ZN12QcomDwc3Xhci', '__ZNK12QcomDwc3Xhci')):
        require(i < xhci_abi.get('base_slots', 168), f'{xhci_vt} slot {i} ({name}) is inherited from IOService')
XHCI_BASE = xhci_abi.get('base_slots', 168)
kernel_text = usb_kernel_text
xdci_io = {i for i, (t, _) in enumerate(usb_slots[:usb_base_slots]) if t not in kernel_text and i not in (0, 1, 7)}
for i in sorted(xdci_io):
    require('12AppleUSBXDCI' in usb_entries[i][0] or 'QcomDwc3Xdci' in usb_entries[i][0], f'{usb_vt} slot {i} ({usb_entries[i][0]}) reaches the original override')
xhci_io = {i for i, (t, _) in enumerate(xhci_slots[:XHCI_BASE]) if t not in kernel_text and i not in (0, 1, 7)}
for i in sorted(xhci_io):
    require('12AppleUSBXHCI' in xhci_entries[i][0] or 'QcomDwc3Xhci' in xhci_entries[i][0], f'{xhci_vt} slot {i} ({xhci_entries[i][0]}) reaches the original override')
xhci_slot_by_diversity = {d: i for i, (_, d) in enumerate(xhci_slots)}
for name in sorted({n for n, _, k in usb_found if k == 1 and '12AppleUSBXHCI' in n} - set(xhci_bindings)):
    slot = xhci_slot_by_diversity.get(discriminator(name[1:]))
    require(slot is not None, f'{name}: an original concrete AppleUSBXHCI slot')
    xhci_bindings[name] = xhci_slots[slot][0] + xhci_slide
usb_bindings.update(xhci_bindings)
USB_DATA = {'__ZN12AppleUSBXDCI10gMetaClassE', '__ZTV12AppleUSBXDCI', '__ZN12AppleUSBXHCI10gMetaClassE', '__ZTV12AppleUSBXHCI'}
for name, va in sorted(usb_bindings.items()):
    if name not in USB_DATA:
        unslid = va - (xhci_slide if '12AppleUSBXHCI' in name else usb_slide)
        require(unslid not in usb_kernel_text, f'{name} targets com.apple.kernel ({unslid:#x})')
usb_text, usb_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(usb_bindings.items()):
    if name in USB_DATA:
        usb_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        usb_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        usb_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(USB_OUT / 'usb-bindings.S').write_text(usb_text)
(USB_OUT / 'usb-addresses.S').write_text(usb_addresses)
for stem in ('usb-bindings', 'usb-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', USB_OUT / f'{stem}.S', '-o', USB_OUT / f'{stem}.o'])
usb_late = USB_OUT / 'QcomDwc3.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_QcomDwc3.cpp',
     USB_OUT / 'QcomDwc3.o', usb_late])
usb_objects = [usb_late, USB_OUT / 'usb-bindings.o', USB_OUT / 'usb-addresses.o', USB_OUT / 'UsbProbe.o', OUT / 'Sm8550Gcc.o']

archive = OUT / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
run(['xcrun', 'ar', 'rcs', archive, late, OUT / 'original-bindings.o', OUT / 'original-addresses.o',
     OUT / 'LegacyDisplayProbe.o', OUT / 'LegacyDisplaySupport27.o', gop_late,
     OUT / 'KeyStoreProbe.o', keyevents_late,
     hid_late, OUT / 'hid-bindings.o', OUT / 'hid-addresses.o', *hid_event_objects, OUT / 'HidInputProbe.o',
     nuwa_sensor_hid_late, OUT / 'NuwaSensorsProbe.o',
     OUT / 'ButtonProbe.o', OUT / 'NuwaFtm5Touch.o', OUT / 'CpuFreqProbe.o',
     OUT / 'ThermalProbe.o', OUT / 'NuwaPanelProbe.o', OUT / 'NuwaHapticsProbe.o', OUT / 'NuwaFlashProbe.o', OUT / 'NuwaNfcProbe.o', *rtc_objects, OUT / 'GpuPowerProbe.o', OUT / 'NuwaStage1Stubs.o', *adsp_objects, *hw_objects, *video_objects, *usb_objects, *baseband_objects])

if BUILD == '22G100':
    symbols = run(['xcrun', 'nm', '-gU', archive], text=True).splitlines()
    required = ['_sheng_bluetooth_probe', '_qbt_boot', '_qbt_transport_init', '_qbt_geni_prepare',
                '_sm8550_geni_uart14_source', '_sm8550_gcc_update32', '_sm8550_qup_dma_attach',
                '_sheng_video_probe', '_qcom_iris_video_publish', '_vt_paravirt_attach',
                '_nuwa_camera_probe', '_nuwa_camera_service_start', '_nuwa_flash_probe', '_nuwa_ir_probe', '_nuwa_nfc_probe',
                '_nuwa_sensors_rpc_start', '_nuwa_fastrpc_channel', '_nuwa_fastrpc_send', '_nuwa_fastrpc_set_rx',
                '_nuwa_fastrpc_set_state', '_nuwa_fastrpc_up']
    if hid_event:
        required += ['_nuwa_event_ambient_light', '_nuwa_event_proximity', '_nuwa_hid_driver_set_properties',
                     '_nuwa_hid_driver_dispatch_event', '_nuwa_hid_driver_copy_event']
    for symbol in required:
        require(sum(line.split()[-2:] == ['T', symbol] for line in symbols) == 1,
                f'missing or duplicate archive definition: {symbol}')

sources = [
    *bt_sources,
    *video_sources,
    ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
    ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeGOPWire.h',
    ROOT / 'drivers/GopFramebuffer/NativeHalfCodes.h',
    ROOT / 'drivers/GopFramebuffer/NativeLatchSchedule.h',
    ROOT / 'drivers/GopFramebuffer/NativeScanReturn.h',
    ROOT / 'drivers/GopFramebuffer/NativeSnapshotPin.h',
    ROOT / 'drivers/GopFramebuffer/NativeTimedPresent.h',
    ROOT / 'drivers/GopFramebuffer/NativeDpuBackend.h',
    ROOT / 'drivers/GopFramebuffer/NativeDpuGeometry.h',
    KITS / 'LegacyDisplayProbe.cpp',
    ABI_PATH,
    KITS / 'KeyStoreProbe.cpp',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp',
    abi_fixture('hid-device'),
    DEVICE / 'drivers/ShengHidInput/NativeHidInput.cpp',
    KITS / 'HidInputProbe.cpp',
    KITS / 'NuwaSensorHid.cpp',
    KITS / 'NuwaSensorHid.h',
    KITS / 'NuwaSensorsProbe.cpp',
    KITS / 'NuwaSensorsProbe.h',
    KITS / 'NuwaSensorsRing.h',
    KITS / 'NuwaSensorsProto.c',
    KITS / 'NuwaSensorsProto.h',
    KITS / 'NuwaSensorsCore.c',
    KITS / 'NuwaSensorsCore.h',
    KITS / 'NuwaSensorSleepPolicy.h',
    KITS / 'NuwaSensorsCompass.c',
    KITS / 'NuwaSensorsCompass.h',
    KITS / 'NuwaSensorsHid.c',
    KITS / 'NuwaSensorsHid.h',
    KITS / 'NuwaSensorsPack.c',
    KITS / 'NuwaSensorsPack.h',
    KITS / 'NuwaSensorsRpc.c',
    KITS / 'NuwaSensorsRpc.h',
    KITS / 'NuwaSensorsFastRpc.cpp',
    QSH_SENSORS / 'SensorsPack.c',
    QSH_SENSORS / 'SensorsPack.h',
    QSH_SENSORS / 'SensorsRpc.c',
    QSH_SENSORS / 'SensorsRpc.h',
    QSH_SENSORS / 'SensorsText.h',
    QSH_SENSORS / 'LICENSE',
    QSH_SENSORS / 'README.md',
    KITS / 'ButtonProbe.cpp',
    KITS / 'NuwaFtm5Touch.cpp',
    KITS / 'NuwaFtm5Core.h',
    KITS / 'NuwaTapToWakeCore.h',
    KITS / 'AppsSmmuLock.h',
    KITS / 'CpuFreqProbe.cpp',
    KITS / 'CpuFreqSnapshot.h',
    KITS / 'NuwaAdaptiveFrame.h',
    KITS / 'ThermalPolicy.h',
    KITS / 'ThermalProbe.cpp',
    KITS / 'ThermalProbe.h',
    KITS / 'ThermalLevel.cpp',
    KITS / 'ThermalLevel.h',
    KITS / 'NuwaPanelProbe.cpp',
    KITS / 'NuwaPanelCore.h',
    KITS / 'NuwaHapticsProbe.cpp',
    KITS / 'NuwaHapticsCore.h',
    KITS / 'NuwaFlashProbe.cpp',
    KITS / 'NuwaFlashCore.h',
    KITS / 'NuwaNfcProbe.cpp',
    KITS / 'NuwaNfcCore.h',
    *rtc_sources,
    KITS / 'GpuPowerProbe.cpp',
    KITS / 'GpuDcvsPolicy.h',
    KITS / 'GpuPowerBoard.h',
    KITS / 'NuwaGlesDiscovery.h',
    KITS / 'NuwaBasebandGate.h',
    KITS / 'NuwaBasebandGate.c',
    KITS / 'NuwaVoiceCall.c',
    KITS / 'NuwaVoiceCall.h',
    KITS / 'NuwaBasebandProbe.cpp',
    DEVICE / 'drivers/QcomSdx70Baseband/transport/QcomGlink.c',
    DEVICE / 'drivers/QcomSdx70Baseband/transport/QcomQrtr.c',
    DEVICE / 'drivers/QcomSdx70Baseband/transport/QcomRmtfs.c',
    DEVICE / 'drivers/QcomSdx70Baseband/transport/QcomTftp.c',
    DEVICE / 'drivers/QcomSdx70Baseband/transport/QcomSdx70Mpss.cpp',
    DEVICE / 'drivers/QcomSdx70Baseband/commcenter/coachz_baseband.cpp',
    KITS / 'NuwaModemReserved.h',
    KITS / 'NuwaStage1Stubs.cpp',
    KITS / 'AdspProbe.cpp',
    KITS / 'AdspFirmware.c',
    KITS / 'BatteryProbe.cpp',
    KITS / 'ShengBattery.cpp',
    KITS / 'ShengBattmgr.c',
    KITS / 'ShengBattmgr.h',
    KITS / 'ShengChargeThermal.h',
    KITS / 'ShengAdc5Gen3.h',
    KITS / 'ShengChargeAuth.c',
    KITS / 'ShengChargeAuth.h',
    KITS / 'NuwaUsbHotplugCore.h',
    KITS / 'NuwaUsbRetimerCore.h',
    KITS / 'FatVolume.c',
    KITS / 'QcomMdt.c',
    KITS / 'QcomQrtr.c',
    KITS / 'ShengQrtr.c',
    KITS / 'QcomSmem.c',
    KITS / 'QcomSmp2p.c',
    KITS / 'QcomGlink.c',
    KITS / 'QcomQmp.c',
    KITS / 'QcomRpmh.c',
    KITS / 'BootResetCore.h',
    KITS / 'ShengScm.c',
    KITS / 'ShengScm.h',
    KITS / 'ShengSleep.cpp',
    KITS / 'ShengSleep.h',
    KITS / 'BacklightProbe.cpp',
    KITS / 'AppleARMBacklight.cpp',
    KITS / 'NuwaBacklightMath.h',
    KITS / 'NuwaBacklightCurve.h',
    KITS / 'LidClamshell.h',
    KITS / 'WifiProbe.cpp',
    KITS / 'WifiAwdl.cpp',
    KITS / 'WifiAwdl.h',
    KITS / 'WifiAwdlCore.h',
    KITS / 'WifiAwdlIoucRing.h',
    KITS / 'WifiNet.cpp',
    KITS / 'WifiPcieTables.h',
    KITS / 'WifiScan.h',
    KITS / 'WifiScanResult.h',
    KITS / 'WifiScanPolicy.h',
    KITS / 'WifiProtocol.h',
    KITS / 'WcnPower.h',
    KITS / 'MhiBoot.c',
    KITS / 'MhiBoot.h',
    KITS / 'AudioProbe.cpp',
    KITS / 'NuwaAudioDsp.h',
    KITS / 'NuwaCs35l41.h',
    KITS / 'NuwaMicRoute.h',
    KITS / 'NuwaWcd938xMic.h',
    KITS / 'NuwaAmpRoute.h',
    KITS / 'NuwaHeadsetCore.h',
    KITS / 'tests/nuwa_mic_route_host.c',
    KITS / 'tests/nuwa_amp_route_host.c',
    KITS / 'tests/nuwa_headset_host.c',
    KITS / 'AudioI2cDiag.h',
    KITS / 'NuwaAudioI2cClock.h',
    KITS / 'NuwaAudioRetry.h',
    KITS / 'NuwaAudioPd.h',
    KITS / 'ShengAudioService.cpp',
    KITS / 'ShengAudioAbi.h',
    KITS / 'ShengGpr.c',
    KITS / 'ShengGpr.h',
    KITS / 'ShengAudioReach.c',
    KITS / 'ShengAudioReach.h',
    KITS / 'ShengCs35l43.h',
    KITS / 'NuwaCs35l41.c',
    KITS / 'GeniI2c.c',
    KITS / 'GeniI2c.h',
    KITS / 'NuwaIrProbe.cpp',
    KITS / 'NuwaIrCore.h',
    DEVICE / 'drivers/QcomGeniSpi/GeniSpi.c',
    DEVICE / 'drivers/QcomGeniSpi/GeniSpi.h',
    USB / 'QcomDwc3.cpp',
    USB / 'QcomDwc3Pm.h',
    USB / 'QcomEusb2Phy.h',
    USB / 'QcomUcsi.h',
    USB / 'QcomUsbRole.h',
    KITS / 'UsbProbe.cpp',
    ROOT / 'kits/Sm8550Platform/Sm8550Gcc.c',
]
if hid_event:
    sources.append(hid_event_path)


def source_name(path):
    try:
        return str(path.relative_to(ROOT))
    except ValueError:
        return str(path)


report = dict(
    source_sha256={source_name(p): sha(p) for p in sources},
    generated_abi_sha256=sha(OUT / 'OriginalLegacyFramebufferABI.h'),
    kernelcache_sha256=abi['kernelcache_sha256'],
    compiled_object_sha256=sha(obj),
    archive_sha256=sha(archive),
    bindings={n: hex(v) for n, v in bindings.items()},
    virtual_entries=len(slots),
    owned_entries=owned,
    inherited_native_entries=native,
    original_bindings='fixed-collection-addresses',
    original_instructions_modified=False,
)
if hid_event:
    report['hid_event_bindings'] = {n: hex(v) for n, v in sorted(ev_bindings.items())}
    report['hid_event_driver_slots'] = ev_slot_count
(OUT / 'build-report.json').write_text(json.dumps(report, indent=2) + '\n')
print(f'Built Stage 1 nuwa legacy display + HID archive: {archive} ({len(owned)} owned, {len(native)} native, {len(bindings)} bindings)')
