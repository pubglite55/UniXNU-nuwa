#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Cross-platform host, static, and mainline register checks for drivers/QcomCamera.

Runs every C host test (sheng reference + nuwa board profile), the Darwin IOKit
bridge test for both board profiles, a freestanding -Os syntax check of all
C/C++ sources, the register/section verifier, and source hygiene checks.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CAM = ROOT / "drivers" / "QcomCamera"

CORE_SRCS = [
    "QcomCamBoard.c",
    "QcomCamNuwa.c",
    "QcomCamHw.c",
    "QcomCamCci.c",
    "QcomCamCsiphy.c",
    "QcomCamCsid.c",
    "QcomCamVfe.c",
    "QcomCamSensor.c",
    "QcomCamIsp.c",
    "QcomCamPipeline.c",
]

C_TESTS = [
    "cam_hw_host",
    "cam_cci_host",
    "cam_csiphy_host",
    "cam_csid_vfe_host",
    "cam_sensor_host",
    "cam_isp_host",
    "cam_pipeline_host",
    "cam_nuwa_board_host",
]

FORBIDDEN_SUFFIXES = {
    ".so", ".bin", ".mbn", ".mdt", ".b00", ".b01", ".b02", ".b03", ".b04",
    ".b05", ".b06", ".b07", ".b08", ".b09", ".b10", ".b11", ".b12", ".b13",
    ".b14", ".b15", ".b16", ".b17", ".b18", ".b19", ".b20", ".elf", ".o", ".obj",
}


def exe_name(stem):
    return stem + (".exe" if os.name == "nt" else "")


def run(cmd, cwd=None):
    if os.environ.get("QCOMCAM_VERBOSE"):
        print("+ " + " ".join(str(c) for c in cmd))
    subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None, check=True)


def which_compiler(name, fallback):
    path = shutil.which(name)
    if path:
        return path
    path = shutil.which(fallback)
    if path:
        return path
    raise SystemExit(f"compiler not found: {name}/{fallback}")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default=os.environ.get("CC") or "gcc")
    ap.add_argument("--cxx", default=os.environ.get("CXX") or "g++")
    ap.add_argument("--work-dir", type=Path, default=None)
    ap.add_argument("--keep", action="store_true", help="keep temporary build directory")
    ap.add_argument("--no-sanitize", action="store_true")
    ap.add_argument("--linux-ref", type=Path, default=None,
                    help="optional Linux reference dir (sm8550.dtsi/camcc-sm8550.c/...)")
    ap.add_argument("--skip-freestanding", action="store_true")
    args = ap.parse_args()

    cc = which_compiler(args.cc, "gcc" if os.name == "nt" else "cc")
    cxx = which_compiler(args.cxx, "g++" if os.name == "nt" else "c++")

    if args.work_dir:
        work = args.work_dir.resolve()
        work.mkdir(parents=True, exist_ok=True)
        cleanup = False
    else:
        work = Path(tempfile.mkdtemp(prefix="qcomcamera-check-"))
        cleanup = not args.keep

    include = CAM / "include"
    src = CAM / "src"
    tests = CAM / "tests"
    core_paths = [src / name for name in CORE_SRCS]

    san = []
    if not args.no_sanitize and os.name != "nt":
        san = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]

    cflags = [
        "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-Wshadow", "-Wconversion", "-Wsign-conversion",
        "-I", str(include), "-I", str(src),
    ] + san
    cxxflags = [
        "-std=gnu++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-function", "-Wno-attributes", "-Wno-address",
        "-DQCOM_CAM_HOST_STUB",
        "-I", str(include), "-I", str(CAM / "kernel"),
        "-I", str(tests / "kernel-stub"),
    ] + san

    try:
        print(f"[1/5] C host tests ({len(C_TESTS)} suites)...")
        for name in C_TESTS:
            out = work / exe_name(name)
            run([cc] + cflags + [str(p) for p in core_paths] + [str(tests / (name + ".c"))] + ["-o", str(out)])
            run([out])

        print("[2/5] Darwin IOKit bridge host test (sheng + nuwa profiles)...")
        core_objs = []
        for path in core_paths:
            obj = work / (path.stem + ".o")
            run([cc] + cflags + ["-c", str(path), "-o", str(obj)])
            core_objs.append(obj)
        bridge_obj = work / "QcomCameraDarwin.o"
        run([cxx] + cxxflags + ["-c", str(CAM / "kernel" / "QcomCameraDarwin.cpp"), "-o", str(bridge_obj)])
        darwin_exe = work / exe_name("cam_darwin_host")
        run([cxx] + cxxflags + [str(tests / "cam_darwin_host.cpp"), str(bridge_obj)] +
            [str(o) for o in core_objs] + ["-o", str(darwin_exe)])
        run([darwin_exe, "sheng"])
        run([darwin_exe, "nuwa"])

        if not args.skip_freestanding:
            print("[3/5] Freestanding -Os syntax check (host x86-64; ARM CI adds -mgeneral-regs-only)...")
            fs_dir = work / "freestanding"
            fs_dir.mkdir(exist_ok=True)
            fs_cflags = [
                "-std=c11", "-Os", "-Wall", "-Wextra", "-Werror",
                "-fno-builtin", "-fno-common", "-I", str(include), "-I", str(src),
            ]
            fs_objs = []
            for path in core_paths:
                obj = fs_dir / (path.stem + ".o")
                run([cc] + fs_cflags + ["-c", str(path), "-o", str(obj)])
                fs_objs.append(obj)
            fs_cxxflags = [
                "-std=gnu++20", "-Os", "-Wall", "-Wextra", "-Werror",
                "-fno-builtin", "-fno-common", "-fno-exceptions",
                "-Wno-attributes", "-Wno-address",
                "-DQCOM_CAM_HOST_STUB",
                "-I", str(include), "-I", str(CAM / "kernel"),
                "-I", str(tests / "kernel-stub"),
            ]
            bridge_fs = fs_dir / "QcomCameraDarwin.o"
            run([cxx] + fs_cxxflags + ["-c", str(CAM / "kernel" / "QcomCameraDarwin.cpp"), "-o", str(bridge_fs)])
            fs_objs.append(bridge_fs)
            size_tool = shutil.which("size")
            if size_tool:
                total = 0
                for obj in fs_objs:
                    r = subprocess.run([size_tool, str(obj)], text=True, capture_output=True)
                    if r.returncode == 0:
                        parts = r.stdout.strip().splitlines()[-1].split()
                        if len(parts) >= 4 and parts[0].isdigit():
                            total += sum(int(x) for x in parts[:3])
                print(f"    host x86-64 -Os object text+data+bss^: {total} B (estimate only; measure ARM64 prelink in CI)")

        print("[4/5] Mainline register & section verification...")
        verify_cmd = [sys.executable, str(CAM / "tools" / "verify-mainline.py")]
        if args.linux_ref:
            if not args.linux_ref.is_dir():
                raise SystemExit(f"linux-ref not found: {args.linux_ref}")
            verify_cmd.append(str(args.linux_ref.resolve()))
        run(verify_cmd)

        print("[5/5] Source hygiene checks...")
        errs = 0
        text_exts = {".c", ".h", ".cpp", ".hpp", ".py", ".sh", ".md"}
        total_bytes = 0
        for p in sorted(CAM.rglob("*")):
            if not p.is_file():
                continue
            rel = p.relative_to(CAM)
            if rel.parts and rel.parts[0] == "out":
                continue
            if p.suffix.lower() in FORBIDDEN_SUFFIXES:
                print(f"FAIL [hygiene]: forbidden binary blob in tree: {rel}")
                errs += 1
            if p.suffix.lower() in text_exts:
                total_bytes += p.stat().st_size
                data = p.read_bytes()
                try:
                    data.decode("ascii")
                except UnicodeDecodeError as e:
                    print(f"FAIL [hygiene]: non-ASCII byte in {rel}: {e}")
                    errs += 1
        build_script = ROOT / "scripts" / "build-qcom-camera.py"
        if not build_script.is_file():
            print("FAIL [hygiene]: missing scripts/build-qcom-camera.py")
            errs += 1
        if errs:
            print(f"FAIL check-qcomcamera with {errs} hygiene error(s)")
            return 1
        print(f"    ASCII-clean text size: {total_bytes} B across drivers/QcomCamera")
        print("PASS check-qcomcamera")
        return 0
    finally:
        if cleanup:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
