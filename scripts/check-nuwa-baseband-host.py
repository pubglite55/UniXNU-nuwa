#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host checks for the opt-in SM8550 X70 baseband stage 1.

Compiles with clang/gcc -Wall -Wextra -Werror and runs the stage-1 suite plus
the imported fuxi protocol suite in a temporary directory. Does not flash,
commit, or enable baseband.
"""
import argparse
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import tomllib
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
DRV = ROOT / "drivers" / "QcomSdx70Baseband"
PKG = ROOT / "package"


def pick_tool(explicit, env_key, candidates):
    if explicit:
        return explicit
    env = os.environ.get(env_key, "").strip()
    if env:
        return env
    for name in candidates:
        found = shutil.which(name)
        if found:
            return found
    return candidates[0]


def run(cmd):
    print("+", " ".join(str(c) for c in cmd))
    subprocess.run([str(c) for c in cmd], check=True)


def check_mpss_start(out, cc, cxx, flags, gate_obj, ext):
    """Compile the actual MPSS start and policy functions, not the MMIO worker."""
    mpss = (DRV / 'transport/QcomSdx70Mpss.cpp').read_text(encoding='utf-8')
    voice = (DRV / 'ims/QcomSystemCall.inc').read_text(encoding='utf-8')
    ims = (DRV / 'ims/QcomImsBearer.inc').read_text(encoding='utf-8')

    def function(source, signature):
        pos = source.index(signature)
        return source[pos:source.index('\n}', pos) + 2] + '\n'

    # Use the driver's real telemetry extents and board structs. Simulate only
    # kernel boundary calls (no modem, physical memory or worker is accessed).
    prefix = r'''
#include <cassert>
#include <cerrno>
#include <cstring>
#include "QcomSdx70Baseband.h"
#include "NuwaBasebandGate.h"
#include "NuwaVoiceCall.h"
static int master = -1;
static const char *disabled;
static bool PE_parse_boot_argn(const char *key, void *dst, size_t n) {
    assert(n == sizeof(unsigned));
    unsigned value;
    if (!strcmp(key, "baseband") && master >= 0) value = (unsigned)master;
    else if (disabled && !strcmp(key, disabled)) value = 0;
    else return false;
    memcpy(dst, &value, n);
    return true;
}
static unsigned services, liveLocks, spawned, released;
static bool failLock, failThread;
static void startMarbleCell() { ++services; }
struct IOLock {};
static IOLock lock;
static IOLock *IOLockAlloc() {
    if (failLock) return nullptr;
    assert(!liveLocks); ++liveLocks; return &lock;
}
static void IOLockFree(IOLock *p) { assert(p == &lock && liveLocks == 1); --liveLocks; }
using thread_t = void *;
constexpr int KERN_SUCCESS = 0;
static void mpssWorkerMain(void *, int) { assert(false); }
static int kernel_thread_start(void (*fn)(void *, int), void *ctx, thread_t *th) {
    assert(fn == mpssWorkerMain && !ctx && liveLocks == 1);
    if (failThread) return 1;
    *th = &spawned; ++spawned; return KERN_SUCCESS;
}
static void thread_deallocate(thread_t th) { assert(th == &spawned); ++released; }
static bool gStarted;
static volatile int nuwa_baseband_ipcc_armed;
'''
    declarations = mpss[mpss.index('volatile uint32_t native_xigua_abp['):
                        mpss.index('\n}', mpss.index('volatile int32_t native_ipa_notify['))]
    declarations += '\n' + mpss[mpss.index('static qcom_sdx70_config gCfg;'):mpss.index('static bool gStarted,')]
    for src, symbol in ((ims, 'volatile int32_t native_xigua_ims2['),
                        (voice, 'static struct qcom_sdx70_voice_callbacks gVoiceCallbacks =')):
        pos = src.index(symbol)
        declarations += src[pos:src.index('\n', pos)] + '\n'
    body = (function(voice, 'extern "C" void qcom_sdx70_set_voice_callbacks(') +
            function(mpss, 'static bool sdx70BoolFlag(') + function(mpss, 'static void initRuntimeFlags()') +
            function(mpss, 'extern "C" void qcom_sdx70_set_gnss_callbacks(') +
            function(mpss, 'extern "C" int qcom_sdx70_start('))
    tests = r'''
int main() {
    qcom_sdx70_config cfg = {};
    assert(qcom_sdx70_start(nullptr) == 0);
    master = 0; assert(qcom_sdx70_start(&cfg) == 0 && !liveLocks && !spawned);
    master = 1; assert(qcom_sdx70_start(nullptr) == EINVAL);
    assert(qcom_sdx70_start(&cfg) == EBUSY);
    cfg.smmu.lock = [](void *) { return true; };
    assert(qcom_sdx70_start(&cfg) == EBUSY && !liveLocks);
    cfg.smmu.unlock = [](void *) {};
    cfg.voice = *nuwa_voice_callbacks(); cfg.gnss.context = &cfg;
    failLock = true; assert(qcom_sdx70_start(&cfg) == ENOMEM && !gStarted && !gTxLock);
    failLock = false; failThread = true;
    assert(qcom_sdx70_start(&cfg) == EIO && !gStarted && !nuwa_baseband_ipcc_armed);
    assert(!liveLocks && !gTxLock && !released);
    failThread = false; assert(qcom_sdx70_start(&cfg) == 0);
    assert(gStarted && nuwa_baseband_ipcc_armed && liveLocks == 1 && spawned == 1 && released == 1);
    assert(qcom_sdx70_start(&cfg) == EALREADY && spawned == 1);
    assert(gGnssCb.context == &cfg && gCfg.cbs_chip_id == QCOM_SDX70_DEFAULT_CHIP_ID);
    assert(gVoiceCallbacks.on_local_ringback && gVoiceCallbacks.on_call_end);
    int16_t pcm[64] = {};
    gVoiceCallbacks.on_local_ringback(nullptr, 0x100000001ull, 0, true);
    assert(nuwa_voice_mix_ringback(pcm, 32) == 32);
    gVoiceCallbacks.on_call_end(nullptr); assert(!nuwa_voice_mix_ringback(pcm, 32));
    for (unsigned mask = 0; mask < 8; ++mask) {
        gCfg.enable_wan = mask & 1; gCfg.enable_ims = mask & 2; gCfg.enable_ims_sim2 = mask & 4;
        initRuntimeFlags();
        assert(!!native_xigua_wan[0] == gCfg.enable_wan);
        assert(!!native_xigua_dcm[0] == gCfg.enable_ims && !!native_xigua_ims[0] == gCfg.enable_ims);
        assert(!!native_xigua_ims2[0] == (gCfg.enable_ims && gCfg.enable_ims_sim2));
        assert(native_xigua_voice[37] == -1 && native_xigua_voice2[37] == -1);
    }
    disabled = "sdx70-service"; initRuntimeFlags(); assert(services == 8);
    disabled = "sdx70-ipa"; initRuntimeFlags(); assert(!native_xigua_wan[0] && !native_ipa_complete[0]);
    disabled = "sdx70-wan"; initRuntimeFlags(); assert(!native_xigua_wan[0] && native_ipa_complete[0]);
    disabled = "sdx70-dcm"; initRuntimeFlags(); assert(!native_xigua_ims[0] && !native_xigua_ims2[0]);
    disabled = "sdx70-ims2"; initRuntimeFlags(); assert(native_xigua_ims[0] && !native_xigua_ims2[0]);
    disabled = "sdx70-voice"; initRuntimeFlags(); assert(!native_xigua_voice[0] && !native_xigua_voice2[0]);
}
'''
    src = out / 'mpss-start.cpp'
    src.write_text(prefix + declarations + body + tests, encoding='utf-8')
    obj = out / 'voice.o'
    run([cc, *flags, '-c', PKG / 'NuwaVoiceCall.c', '-o', obj])
    for std in ('c++17', 'gnu++2b'):
        exe = out / ('mpss-' + std + ext)
        run([cxx, '-std=' + std, *flags[1:], src, gate_obj, obj, '-o', exe])
        run([exe])
        print('PASS MPSS extracted start/retry, WAN/IMS gates and real voice callbacks:', std)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=None)
    parser.add_argument("--cxx", default=None)
    args = parser.parse_args()

    cc = pick_tool(args.cc, "CC", ("clang", "gcc"))
    cxx = pick_tool(args.cxx, "CXX", ("clang++", "g++"))
    ext = ".exe" if os.name == "nt" else ""

    with tempfile.TemporaryDirectory(prefix="nuwa-baseband-host-") as td:
        out = Path(td)
        cflags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unknown-warning-option",
                  "-DNUWA_BASEBAND_RUNTIME_CHIP",
                  "-I", str(PKG), "-I", str(DRV / "include"), "-I", str(DRV / "ipa"),
                  "-I", str(DRV / "commcenter"), "-I", str(DRV / "transport")]
        objs = []
        for name in ("QcomIpaSmmu.c", "ArmSmmu4K.c", "NuwaBasebandGate.c"):
            src = (DRV / "ipa" / name) if name != "NuwaBasebandGate.c" else (PKG / name)
            dst = out / (Path(name).stem + ".o")
            run([cc, *cflags, "-c", src, "-o", dst])
            objs.append(dst)
        stage = out / ("test_nuwa_stage1" + ext)
        run([cc, *cflags, DRV / "tests" / "test_nuwa_stage1.c", *objs, "-o", stage])
        run([stage])
        check_mpss_start(out, cc, cxx, cflags, out / 'NuwaBasebandGate.o', ext)

        # Imported protocol suite. gcc -Wextra rejects two pre-existing header patterns
        # (misleading-indentation, unsigned type-limits) that clang accepts.
        base_flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unknown-warning-option",
                      "-Wno-misleading-indentation", "-Wno-type-limits",
                      "-I", str(DRV / "include"), "-I", str(DRV / "ipa"),
                      "-I", str(DRV / "commcenter"), "-I", str(DRV / "transport"),
                      "-I", str(DRV / "ims")]
        suite_srcs = [
            DRV / "ipa" / "QcomIpaSmmu.c",
            DRV / "ipa" / "ArmSmmu4K.c",
            DRV / "ipa" / "ArmSmmu4KContext.c",
            DRV / "ipa" / "ArmSmmu4KProgram.c",
            DRV / "transport" / "QcomGlink.c",
            DRV / "transport" / "QcomQrtr.c",
            DRV / "transport" / "QcomRmtfs.c",
            DRV / "transport" / "QcomTftp.c",
            DRV / "transport" / "QcomSmem.c",
        ]
        suite = out / ("test_sdx70" + ext)
        run([cc, *base_flags, DRV / "tests" / "test_sdx70_baseband.c", *suite_srcs, "-o", suite])
        run([suite])
        cpp_suite = out / ("test_sdx70_cpp" + ext)
        cpp_objs = []
        for src in suite_srcs:
            dst = out / ("cpp-" + src.name + ".o")
            run([cc, *base_flags, "-c", src, "-o", dst])
            cpp_objs.append(dst)
        run([cxx, "-std=gnu++17", *base_flags[1:], "-Wno-error=extra",
             "-x", "c++", DRV / "tests" / "test_sdx70_baseband.c", "-x", "none", *cpp_objs, "-o", cpp_suite])
        run([cpp_suite])

    # sm8550_apps_smmu_lock/unlock are owned by UniXNU-sm8550-common kits/Sm8550Platform/Sm8550Gcc.c;
    # package/ and drivers/QcomSdx70Baseband/ must not add a duplicate strong definition.
    defs = []
    for folder in (PKG, DRV):
        for path in folder.rglob("*"):
            if path.suffix not in {".c", ".cpp", ".h"} or "tests" in path.parts:
                continue
            for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
                if "bool sm8550_apps_smmu_lock(void)" in line and "weak_import" not in line and not line.strip().endswith(";"):
                    defs.append(path.relative_to(ROOT).as_posix())
    if defs:
        raise SystemExit("duplicate sm8550_apps_smmu_lock (already in Sm8550Gcc.c): " + ", ".join(defs))
    gcc_c = ROOT.parent / "UniXNU-sm8550-common/kits/Sm8550Platform/Sm8550Gcc.c"
    if gcc_c.is_file():
        gcc_text = gcc_c.read_text(encoding="utf-8", errors="replace")
        if "bool sm8550_apps_smmu_lock(void)" not in gcc_text or "void sm8550_apps_smmu_unlock(void)" not in gcc_text:
            raise SystemExit("Sm8550Gcc.c missing sm8550_apps_smmu_lock/unlock")

    stubs = (PKG / "NuwaStage1Stubs.cpp").read_text(encoding="utf-8")
    if "volatile int nuwa_baseband_ipcc_armed = 0;" not in stubs or "void nuwa_modem_ipcc_irq(uint32_t)" not in stubs:
        raise SystemExit("NuwaStage1Stubs.cpp missing strong default nuwa_baseband_ipcc_armed/nuwa_modem_ipcc_irq")
    mpss = (DRV / "transport" / "QcomSdx70Mpss.cpp").read_text(encoding="utf-8")
    if 'extern "C" volatile int nuwa_baseband_ipcc_armed = 0;' not in mpss:
        raise SystemExit("QcomSdx70Mpss.cpp missing nuwa_baseband_ipcc_armed definition")

    # ---- Stage 1B kernel-link wiring: symbol dedup + board probe ----
    build = (ROOT / "scripts" / "build-nuwa-legacy-display-27.py").read_text(encoding="utf-8")
    for needle in ("drivers/QcomSdx70Baseband", "NuwaBasebandProbe.cpp", "NuwaBasebandGate.c",
                   "QcomSdx70Mpss.cpp", "coachz_baseband.cpp", "-DNUWA_BASEBAND=1",
                   "-DNUWA_BASEBAND_RUNTIME_CHIP", "baseband_objects"):
        if needle not in build:
            raise SystemExit(f"build-nuwa-legacy-display-27.py missing Stage 1B wiring: {needle}")
    start = build.find("SM8550 X70 baseband (opt-in")
    end = build.find("WIFI = Path(", start)
    block = build[start:end] if start >= 0 and end > start else ""
    if not block:
        raise SystemExit("build-nuwa-legacy-display-27.py missing the Stage 1B baseband block")
    for dup in ("QcomSmem.c", "QcomMdt.c", "QcomSmp2p.c", "QcomQmp.c", "QcomRpmh.c",
                "ArmSmmu4K.c", "ArmSmmu4KContext.c", "ArmSmmu4KProgram.c"):
        if dup in block:
            raise SystemExit(f"Stage 1B baseband block compiles a duplicated source: {dup}")
    for needed in ("QcomGlink", "QcomQrtr", "QcomRmtfs", "QcomTftp", "QcomIpaSmmu.c", "NuwaVoiceCall.c", "NuwaVoiceCall.o"):
        if needed not in block:
            raise SystemExit(f"Stage 1B baseband block missing source: {needed}")
    glink_h = (DRV / "transport" / "QcomGlink.h").read_text(encoding="utf-8")
    if "qcom_glink_" in glink_h:
        raise SystemExit("QcomGlink.h still declares qcom_glink_* (must be sdx70_glink_*)")
    if "sdx70_glink_init" not in glink_h or "sdx70_glink_init" not in mpss:
        raise SystemExit("sdx70_glink_init missing from QcomGlink.h or QcomSdx70Mpss.cpp")
    probe = (PKG / "NuwaBasebandProbe.cpp").read_text(encoding="utf-8")
    for needle in ("void nuwa_baseband_probe(void)", "qcom_sdx70_start", "nuwa_baseband_enabled_value",
                   "native_ufs_part_find", "native_ufs_part_read", "sm8550_apps_smmu_lock",
                   "0x9c900000ULL", "0x00280000u", "image/modem.mdt"):
        if needle not in probe:
            raise SystemExit(f"NuwaBasebandProbe.cpp missing {needle}")
    if 'PE_parse_boot_argn("baseband"' not in probe:
        raise SystemExit("NuwaBasebandProbe.cpp does not gate on the baseband= boot argument")
    for needle in ('baseband-data', 'baseband-ims', 'baseband-ims-sim2',
                   'nuwa_baseband_stage_enabled', 'cfg.enable_wan = nuwa_baseband_stage_enabled',
                   'cfg.enable_ims = nuwa_baseband_stage_enabled'):
        if needle not in probe:
            raise SystemExit(f"NuwaBasebandProbe.cpp missing explicit Stage 3/4 gate: {needle}")
    if 'gCfg.enable_ims && sdx70BoolFlag("sdx70-dcm", true)' not in mpss:
        raise SystemExit("QcomSdx70Mpss.cpp must keep IMS DCM behind the board's explicit enable_ims gate")
    if 'smmuUnlockBridge, nullptr, 0u, 1' not in mpss:
        raise SystemExit("QcomSdx70Mpss.cpp must require SMMU lock before IPA context-bank selection")

    cellular_build = (ROOT / "scripts" / "build-nuwa-cellular-userspace.py").read_text(encoding="utf-8")
    cellular_source = (DRV / "userspace" / "QcomCellularAgent.mm").read_text(encoding="utf-8")
    appleid_build = (ROOT / "scripts" / "build-appleid-userspace.py").read_text(encoding="utf-8")
    runtime_patch = (ROOT / "unixnu-patches" / "0007-nuwa-ios18-appsync-appleid-runtime.patch").read_text(encoding="utf-8")
    workflow = (ROOT / ".github" / "workflows" / "package.yml").read_text(encoding="utf-8")
    for needle in ("arm64e-apple-ios18.0", "CoreTelephony", "SystemConfiguration", "-lz",
                   "org.unixnu.qcom.cellular", "/usr/libexec/qcom-cellular", "--check-only"):
        if needle not in cellular_build:
            raise SystemExit(f"cellular userland builder missing {needle}")
    cellular_service = (DRV / "commcenter" / "MarbleCellularService.h").read_text(encoding="utf-8")
    for needle in ("pdp_ip0", "SCDynamicStoreSetMultiple", "qcom_bbfw_stage_preboot_ex", "MARBLE_NET_REPORT"):
        if needle not in cellular_source:
            raise SystemExit(f"QcomCellularAgent.mm missing network/configd integration {needle}")
    if '"kern.marble_cellular"' not in cellular_service:
        raise SystemExit("MarbleCellularService.h missing kern.marble_cellular config handoff")
    for needle in ("--cellular-agent-bin", "bin/qcom-cellular", "daemons/org.unixnu.qcom.cellular.plist",
                   "'cellular_agent': args.cellular_agent_bin is not None"):
        if needle not in appleid_build:
            raise SystemExit(f"build-appleid-userspace.py missing cellular staging {needle}")
    for needle in ("NUWA_CELLULAR_AGENT_BIN", "--cellular-agent-bin"):
        if needle not in runtime_patch:
            raise SystemExit(f"runtime patch missing cellular handoff {needle}")
    for needle in ("build nuwa cellular configd agent", "build-nuwa-cellular-userspace.py",
                   "NUWA_CELLULAR_AGENT_BIN:", "inputs.baseband == true"):
        if needle not in workflow:
            raise SystemExit(f"package.yml missing cellular CI integration or Stage 1B gate {needle}")
    bitrise = (ROOT / "bitrise.yml").read_text(encoding="utf-8")
    for needle in ("NUWA_BASEBAND_DATA", "baseband-data=1"):
        if needle not in bitrise:
            raise SystemExit(f"bitrise.yml missing baseband-data opt-in wiring: {needle}")
    board = tomllib.loads((ROOT / "board.toml").read_text(encoding="utf-8"))
    adt = board.get("adt", {})
    bb = adt.get("baseband", {})
    if (bb.get("string", {}).get("device_type") != "baseband"
            or bb.get("string", {}).get("compatible") != "baseband,n41"
            or bb.get("u32", {}).get("class") != 3
            or bb.get("u32", {}).get("default-options") != 4
            or bb.get("bytes", {}).get("config")
            != "fa000000f401000000000000e8030000640000006400000000000000000000000000000064000000"):
        raise SystemExit("board.toml must publish the 22G100 D64AP /baseband ADT node")
    if adt.get("product", {}).get("string", {}).get("baseband-chipset") != "mav21":
        raise SystemExit("board.toml [adt.product.string] baseband-chipset must be mav21 for D64AP")
    vmm = (ROOT / "patches" / "xnu-11417" / "nuwa-vmm-present-proc-filter.patch").read_text(encoding="utf-8")
    for name in ("CommCenter", "abm-helper", "CommCenterRootHelper", "BasebandUpdater", "MobileGestaltHelper", "fuxi-logdump"):
        if f",{name}," not in vmm and f',{name}"' not in vmm:
            raise SystemExit(f"nuwa-vmm-present-proc-filter.patch default hide list missing {name}")
    print("PASS baseband /baseband ADT node and vmm hide list")
    legacy = (PKG / "LegacyDisplayProbe.cpp").read_text(encoding="utf-8")
    if "nuwa_baseband_probe" not in legacy or "if (nuwa_baseband_probe) nuwa_baseband_probe();" not in legacy:
        raise SystemExit("LegacyDisplayProbe.cpp does not call the weak nuwa_baseband_probe hook")
    if "#ifndef NUWA_BASEBAND" not in stubs:
        raise SystemExit("NuwaStage1Stubs.cpp must keep the NUWA_BASEBAND=0 strong defaults")
    # The two gate functions are defined in C (NuwaBasebandGate.c) but called from C++ (QcomSdx70Mpss.cpp and
    # coachz_baseband.cpp via coachz_bb_sahara.h): both headers must declare them with C linkage.
    gate_h = (PKG / "NuwaBasebandGate.h").read_text(encoding="utf-8")
    if "extern \"C\"" not in gate_h:
        raise SystemExit("NuwaBasebandGate.h must wrap nuwa_baseband_active_chip_id/install_chip_id in extern \"C\"")
    sahara = (DRV / "commcenter" / "coachz_bb_sahara.h").read_text(encoding="utf-8")
    if "extern \"C\"" not in sahara:
        raise SystemExit("coachz_bb_sahara.h must wrap nuwa_baseband_active_chip_id in extern \"C\"")
    wds_h = (DRV / "ims" / "QcomModemWdsSession.h").read_text(encoding="utf-8")
    if "#ifdef KERNEL" not in wds_h or "<sys/errno.h>" not in wds_h:
        raise SystemExit("QcomModemWdsSession.h must guard <sys/errno.h> under #ifdef KERNEL for XNU kernel builds")
    if "volatile int32_t native_nuwa_baseband_stats[8] = {" not in probe:
        raise SystemExit("NuwaBasebandProbe.cpp must define (not just extern-declare) native_nuwa_baseband_stats[8]")
    if "sheng_scm_yielding(" in mpss and "static inline int sheng_scm_yielding(" not in mpss and "ShengScm.h" not in mpss:
        raise SystemExit("QcomSdx70Mpss.cpp calls sheng_scm_yielding without defining it or including ShengScm.h")
    print("PASS Stage 1B wiring (dedup + NuwaBasebandProbe + NUWA_BASEBAND=1)")

    cellular_plan = subprocess.run(
        [sys.executable, str(ROOT / "scripts" / "build-nuwa-cellular-userspace.py"), "--check-only"],
        check=True, capture_output=True, text=True)
    print(cellular_plan.stdout.strip())
    builder_path = ROOT / "scripts" / "build-nuwa-cellular-userspace.py"
    builder_spec = importlib.util.spec_from_file_location("nuwa_cellular_builder_host_test", builder_path)
    if builder_spec is None or builder_spec.loader is None:
        raise SystemExit("could not load cellular userspace builder for CDHash regression test")
    builder = importlib.util.module_from_spec(builder_spec)
    builder_spec.loader.exec_module(builder)
    expected_cdhash = "a" * 40
    fake_codesign = SimpleNamespace(
        returncode=0,
        stdout="",
        stderr=("Executable=qcom-cellular\n" f"CDHash={expected_cdhash}\n"),
    )
    with patch.object(builder.subprocess, "run", return_value=fake_codesign):
        observed_cdhash = builder.cdhash_of(Path("qcom-cellular"))
    if observed_cdhash != expected_cdhash:
        raise SystemExit("cellular CDHash parser did not read codesign stderr")
    print("PASS cellular CDHash parser reads codesign stderr")
    print("PASS cellular userspace build/addon/launchd wiring (target binary awaits macOS CI)")
    print("PASS duplicate-symbol and strong-stub check (Sm8550Gcc.c sole lock owner)")

    print("PASS nuwa baseband host")


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as exc:
        sys.exit(exc.returncode or 1)
