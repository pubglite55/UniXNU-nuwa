#!/usr/bin/env python3
"""Host checks for the opt-in SM8550 X70 baseband stage 1.

Compiles with clang/gcc -Wall -Wextra -Werror and runs the stage-1 suite plus
the imported fuxi protocol suite in a temporary directory. Does not flash,
commit, or enable baseband.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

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

    print("PASS duplicate-symbol and strong-stub check (Sm8550Gcc.c sole lock owner)")
    print("PASS nuwa baseband host")


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as exc:
        sys.exit(exc.returncode or 1)
