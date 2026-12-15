#!/usr/bin/env python3
"""Stage signed Bluetooth services and pinned firmware for the existing Data addon."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

root=Path(__file__).resolve().parents[1]
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('output',type=Path)
parser.add_argument('target',choices=('ios18','ios27','macos27'))
parser.add_argument('--os-root',type=Path,required=True)
parser.add_argument('--component',type=Path,help='resolved QcaBluetooth checkout')
parser.add_argument('--firmware-source',type=Path,default=root/'.cache/firmware/qca')
args=parser.parse_args()
out=args.output.resolve();out.mkdir(parents=True,exist_ok=True)
(out/'report.json').unlink(missing_ok=True)
component=(args.component or Path(os.environ.get('QCA_BLUETOOTH_DIR',root/'drivers/QcaBluetooth'))).resolve()
if not (component/'include/qbt.h').is_file():
    parser.error('QcaBluetooth module directory missing: '+str(component))
userland=out/'userland'
if args.target=='ios18':
    import plistlib,re,shutil
    sys.path.insert(0,str(root/'scripts'))
    import native_ios18_bt as native18
    def _sig(path):
        subprocess.run(['codesign','--verify','--strict',str(path)],check=True)
        detail=subprocess.run(['codesign','--display','--verbose=4',str(path)],check=True,capture_output=True,text=True).stderr
        cdhash=re.search(r'^CDHash=([0-9a-f]{40})$',detail,re.M)
        ident=re.search(r'^Identifier=(.+)$',detail,re.M)
        if not cdhash or not ident:
            raise ValueError('Missing code signature identity: '+path.name)
        return dict(cdhash=cdhash[1],identifier=ident[1])
    def _ents(path):
        return plistlib.loads(subprocess.run(['codesign','--display','--entitlements',':-',str(path)],check=True,capture_output=True).stdout)
    bluetoothd_src=args.os_root/'usr/sbin/bluetoothd'
    image=native18.NativeImage(bluetoothd_src)
    orig_ents=_ents(bluetoothd_src)
    orig_sig=_sig(bluetoothd_src)
    sdk=subprocess.check_output(['xcrun','--sdk','iphoneos','--show-sdk-path'],text=True).strip()
    build=userland/'build';build.mkdir(parents=True,exist_ok=True)
    for d in ('bin','lib','config'):(userland/d).mkdir(parents=True,exist_ok=True)
    # 1. Build signed BlueTool XPC bootstrapper for arm64e iOS 18.0.
    bluetool=userland/'bin/BlueTool'
    subprocess.run(['xcrun','--sdk','iphoneos','clang','-target','arm64e-apple-ios18.0','-isysroot',sdk,
                    '-O2','-Wall','-Wextra','-Werror','-fblocks','-fstack-protector-strong',
                    str(component/'userland/BlueTool.c'),'-o',str(bluetool)],check=True)
    bt_ent=build/'BlueTool.entitlements.plist'
    bt_ent.write_bytes(plistlib.dumps({'com.apple.private.security.no-container':True}))
    subprocess.run(['codesign','--force','--sign','-','--pagesize','4096','--identifier',
                    'org.unixnu.bluetooth.BlueTool','--entitlements',str(bt_ent),str(bluetool)],check=True)
    bluetool.chmod(0o755)
    job={'Label':'com.apple.BlueTool','ProgramArguments':['/usr/sbin/BlueTool','-R'],
         'MachServices':{'com.apple.BlueTool':True},'UserName':'root',
         'POSIXSpawnType':'Interactive','EnableTransactions':True,'EnablePressuredExit':False,'ThrottleInterval':3}
    (userland/'config/com.apple.BlueTool.plist').write_bytes(plistlib.dumps(job))
    # 2. Build signed QcaBTType0.dylib with the 22G100 layout header.
    (build/'qbt_ios18_layout.h').write_text(native18.layout_header())
    type0=userland/'lib/QcaBTType0.dylib'
    subprocess.run(['xcrun','--sdk','iphoneos','clang','-target','arm64e-apple-ios18.0','-isysroot',sdk,
                    '-dynamiclib','-install_name','/usr/lib/QcaBTType0.dylib','-O2','-Wall','-Wextra','-Werror',
                    '-fvisibility=hidden','-fstack-protector-strong','-I',str(build),
                    '-DQBT_LAYOUT_HEADER="qbt_ios18_layout.h"',
                    str(component/'userland/Type0.c'),'-o',str(type0)],check=True)
    subprocess.run(['codesign','--force','--sign','-','--pagesize','4096','--identifier',
                    'org.unixnu.bluetooth.Type0',str(type0)],check=True)
    type0.chmod(0o755)
    # 3. Patch and re-sign 22G100 bluetoothd preserving entitlements and identifier.
    patched=image.vendor_routing().volatile_root_keys().h4_shutdown().capability_adapter()
    daemon=userland/'bin/bluetoothd';daemon.write_bytes(patched.data);daemon.chmod(0o755)
    subprocess.run(['codesign','--force','--sign','-','--pagesize','4096',
                    '--preserve-metadata=identifier,entitlements,flags',str(daemon)],check=True)
    cur_ents=_ents(daemon);signed=_sig(daemon)
    if cur_ents!=orig_ents or signed['identifier']!=orig_sig['identifier']:
        raise ValueError('Native 22G100 bluetoothd entitlements or identifier changed')
    final=native18.MachOImage(daemon)
    if final.uuid!=native18.ORIGINAL_UUID or final.subtype!=0x80000002:
        raise ValueError('Signed native 22G100 image UUID or arm64e ABI changed')
    if final.data.count(native18.NATIVE_DYLIB+b'\0')!=1:
        raise ValueError('Native capability library load command differs')
    files={}
    for rel in ('bin/BlueTool','bin/bluetoothd','lib/QcaBTType0.dylib'):
        p=userland/rel
        files[rel]=dict(signed if rel=='bin/bluetoothd' else _sig(p),
                        sha256=hashlib.sha256(p.read_bytes()).hexdigest(),bytes=p.stat().st_size)
    report=dict(built=True,target='arm64e-apple-ios18.0',hardware_verified=False,
                native_input_sha256=native18.ORIGINAL_SHA256,native_uuid=native18.ORIGINAL_UUID,
                native_entitlements_preserved=True,native_entitlement_count=len(orig_ents),
                files=files,launchd_job_overrides={'com.apple.BlueTool':{
                    k:job[k] for k in ('UserName','EnableTransactions','EnablePressuredExit','ThrottleInterval')}},
                patch=patched.report())
    (userland/'report.json').write_text(json.dumps(report,indent=2)+'\n')
else:
    subprocess.run([sys.executable,component/'tools/build-userland.py',userland,
                    '--bluetoothd',args.os_root/'usr/sbin/bluetoothd','--os',args.target],check=True)
    report=json.loads((userland/'report.json').read_text())
subprocess.run([sys.executable,root/'scripts/stage-bluetooth-firmware.py',out,
                '--source',args.firmware_source,'--fetch'],check=True)
firmware=json.loads((out/'bluetooth-firmware.json').read_text())
# The kernel shows the two directories over /usr/sbin and /usr/lib: the system's own launchd jobs start the daemon and BlueTool
# there, and the daemon loads the library from a place its sandbox lets it map code from.
names=('sbin','lib') if args.target=='macos27' else ('bluetooth-bin','bluetooth-lib')
report['directories']={names[0]:'userland/bin',names[1]:'userland/lib',
                       firmware['firmware_prefix']:firmware['firmware_prefix']}
report['firmware']=firmware
# A unique upper entry lets the kernel verify the executable union mount.
marker=dict(native_input_sha256=report['native_input_sha256'],
            files={name:item['sha256'] for name,item in report['files'].items()})
(userland/'bin/QcaBluetooth.runtime').write_text(json.dumps(marker,sort_keys=True)+'\n')
report['runtime_marker_sha256']=hashlib.sha256((userland/'bin/QcaBluetooth.runtime').read_bytes()).hexdigest()
(out/'report.json').write_text(json.dumps(report,indent=2)+'\n')
print('Staged Bluetooth runtime: '+str(out))
