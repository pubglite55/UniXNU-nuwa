#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host checks for Prime BG isolation, GPU thermal slew, and jetsam anti-respring.

Compiles package/tests/nuwa_hakios_perf_host.c, then checks the xnu-11417
patches apply onto apple-oss xnu-11417.140.69 (LF, git apply --check/--stat).
Nothing here flashes or touches a device.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PATCH_DIR = ROOT / "patches" / "xnu-11417"
SERIES = PATCH_DIR / "series"
PRIME = PATCH_DIR / "sheng-edge-prime-cpu.patch"
JETSAM = PATCH_DIR / "nuwa-jetsam-anti-respring.patch"
HEADER = ROOT / "package" / "GpuDcvsPolicy.h"
PROBE = ROOT / "package" / "GpuPowerProbe.cpp"
HOST = ROOT / "package" / "tests" / "nuwa_hakios_perf_host.c"
REF = ROOT / ".tmp" / "xnu-11417-ref"

REF_FILES = (
    "osfmk/kern/sched_prim.c",
    "osfmk/kern/task.c",
    "bsd/kern/kern_memorystatus.c",
    "bsd/kern/kern_memorystatus_policy.c",
)


def pick_compiler(explicit):
    if explicit:
        return explicit
    for name in ("gcc", "clang", "cc"):
        found = shutil.which(name)
        if found:
            return found
    return None


def run(argv, cwd):
    proc = subprocess.run(argv, cwd=cwd, capture_output=True, text=True)
    if proc.returncode != 0:
        sys.stderr.write("FAIL: " + " ".join(argv) + "\n")
        if proc.stdout:
            sys.stderr.write(proc.stdout)
        if proc.stderr:
            sys.stderr.write(proc.stderr)
        raise SystemExit(proc.returncode or 1)
    return proc.stdout


def require(cond, msg):
    if not cond:
        raise SystemExit("FAIL: " + msg)


def lf_clean(path: Path):
    data = path.read_bytes()
    require(b"\r" not in data, f"{path.name} contains CR")
    text = data.decode("utf-8")
    patch = path.suffix == ".patch"
    for i, line in enumerate(text.split("\n"), 1):
        payload = line[1:] if patch and line[:1] in "+- " else line
        require(not payload.endswith(" ") and not payload.endswith("\t"), f"{path.name}:{i} trailing whitespace")
    return text


def series_names():
    names = []
    for raw in SERIES.read_text(encoding="utf-8").splitlines():
        name = raw.split("#", 1)[0].strip()
        if name:
            names.append(name)
    return names


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=None)
    parser.add_argument("--no-sanitize", action="store_true")
    args = parser.parse_args()

    cc = pick_compiler(args.cc)
    require(cc, "no C compiler found (pass --cc)")
    checks = 0

    for path in (PRIME, JETSAM, HEADER, PROBE, HOST, SERIES):
        require(path.is_file(), f"missing {path}")
        checks += 1

    prime = lf_clean(PRIME)
    jetsam = lf_clean(JETSAM)
    header = lf_clean(HEADER)
    probe = lf_clean(PROBE)
    lf_clean(HOST)
    lf_clean(SERIES)
    checks += 6

    names = series_names()
    require("nuwa-jetsam-anti-respring.patch" in names, "jetsam patch missing from series")
    require(
        names.index("nuwa-jetsam-anti-respring.patch") == names.index("arm64-memorystatus-idle-warn.patch") + 1,
        "nuwa-jetsam-anti-respring.patch must follow arm64-memorystatus-idle-warn.patch",
    )
    checks += 2

    for needle in (
        'TUNABLE(int, sheng_edge_bg_iso, "edge-bg-prime-iso", 1);',
        "sheng_edge_bg_iso_max_pri(void)",
        "sheng_sched_has_active_gpu_render() ? 10 : 20",
        "role < 3u && thread != THREAD_NULL",
        "map &= ~prime_bit",
        "processor = PROCESSOR_NULL;",
    ):
        require(needle in prime, f"prime patch missing {needle!r}")
        checks += 1
    require("sched_clutch" not in prime.split("diff --git", 1)[-1] or "without" in prime[:400],
            "prime patch must not grow a sched_clutch ABI")
    checks += 1

    for needle in (
        "proc_memstat_skip(proc_t p, boolean_t set)",
        "(void)p;",
        "(void)set;",
        'TUNABLE(int, jetsam_corpse_min_mb, "jetsam-corpse-min-mb", 1024);',
        "corpse fork suppressed",
        'TUNABLE(int, jetsam_settle_enable, "jetsam-settle-enable", 1);',
        'TUNABLE(int, jetsam_settle_max_pri, "jetsam-settle-max-pri", 140);',
        'TUNABLE(int, jetsam_settle_max_ms, "jetsam-settle-max-ms", 250);',
        'TUNABLE(int, jetsam_settle_step_ms, "jetsam-settle-step-ms", 25);',
        "delay_for_interval(25u, (uint32_t)NSEC_PER_MSEC)",
        "bool nuwa_memorystatus_is_healthy(void);",
        "nuwa_memorystatus_is_healthy",
        "memorystatus_health_check(&status)",
        "JETSAM_PRIORITY_FOREGROUND",
        "nuwa_jetsam_settle_after_fg_kill",
    ):
        require(needle in jetsam, f"jetsam patch missing {needle!r}")
        checks += 1
    require("2800" not in jetsam, "jetsam patch must not carry the 2800 MB reaper")
    checks += 1

    sig = (
        "static inline ShengGpuDcvsConfig sheng_gpu_dcvs_effective_config_ex(\n"
        "    const ShengGpuDcvsConfig *base,\n"
        "    uint32_t power_mode,\n"
        "    bool panel_off,\n"
        "    uint32_t thermal_level,\n"
        "    bool active_gpu_render)"
    )
    require(sig in header, "sheng_gpu_dcvs_effective_config_ex signature changed")
    require("struct sheng_gpu_thermal_slew" in header, "slew struct missing")
    require("SHENG_GPU_THERMAL_SLEW_STEP_NS 500000000ull" in header, "500 ms slew constant missing")
    require("sheng_gpu_thermal_slew_step(" in probe, "GpuPowerProbe does not call the slew step")
    require("sheng_thermal_pressure_level" in probe, "thermal level read removed")
    require("(uint32_t)thermSlewed" in probe, "slewed level is not what DCVS sees")
    checks += 6

    san = [] if (args.no_sanitize or os.name == "nt") else ["-fsanitize=address,undefined"]
    ext = ".exe" if os.name == "nt" else ""
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / ("nuwa-hakios-perf-host" + ext)
        run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", *san,
             "-I", str(ROOT / "package"), str(HOST), "-o", str(exe)], ROOT)
        out = run([str(exe)], ROOT).strip()
        require(out.startswith("PASS:"), out or "host test produced no PASS line")
        print(out)
        checks += 1

        have_ref = all((REF / rel).is_file() for rel in REF_FILES)
        if have_ref:
            for rel in REF_FILES:
                src = REF / rel
                require(b"\r" not in src.read_bytes(), f"CR in ref {rel}")
            work = Path(tmp) / "xnu"
            for rel in REF_FILES:
                dest = work / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes((REF / rel).read_bytes())
            notify = REF / "bsd/kern/kern_memorystatus_notify.c"
            if notify.is_file():
                dest = work / "bsd/kern/kern_memorystatus_notify.c"
                dest.write_bytes(notify.read_bytes())

            plan = (
                ("public-missing-definitions.patch", "osfmk/kern/task.c"),
                ("nuwa-jetsam-min-memlimit.patch", "bsd/kern/kern_memorystatus.c"),
                ("sheng-edge-prime-cpu.patch", "osfmk/kern/sched_prim.c"),
                ("arm64-memorystatus-idle-warn.patch", "bsd/kern/kern_memorystatus.c"),
                ("nuwa-jetsam-anti-respring.patch", None),
            )
            for name, include in plan:
                cmd = ["git", "-c", "core.autocrlf=false", "apply", "--check", "--whitespace=error"]
                if include:
                    cmd.append(f"--include={include}")
                cmd.append(str(PATCH_DIR / name))
                run(cmd, work)
                apply_cmd = ["git", "-c", "core.autocrlf=false", "apply", "--whitespace=nowarn"]
                if include:
                    apply_cmd.append(f"--include={include}")
                apply_cmd.append(str(PATCH_DIR / name))
                run(apply_cmd, work)
                checks += 1
                print(f"git apply --check OK {name}")

            applied = (work / "bsd/kern/kern_memorystatus.c").read_text(encoding="utf-8")
            fn = applied.split("proc_memstat_skip(proc_t p, boolean_t set)", 1)[1]
            fn = fn.split("return;", 1)[0]
            require("P_MEMSTAT_SKIP" not in fn and "|=" not in fn, "applied proc_memstat_skip still mutates state")
            require("(void)p;" in fn and "(void)set;" in fn, "applied proc_memstat_skip is not a no-op")
            checks += 2

            stat = run(["git", "-c", "core.autocrlf=false", "apply", "--stat", str(JETSAM)], work)
            for rel in (
                "bsd/kern/kern_memorystatus.c",
                "osfmk/kern/task.c",
                "bsd/kern/kern_memorystatus_policy.c",
            ):
                require(rel in stat, f"git apply --stat missing {rel}\n{stat}")
                checks += 1
            print(stat.strip())
        else:
            print("SKIP: .tmp/xnu-11417-ref not present; running patch --stat syntax check only")
            stat = run(["git", "-c", "core.autocrlf=false", "apply", "--stat", str(JETSAM)], ROOT)
            for rel in (
                "bsd/kern/kern_memorystatus.c",
                "osfmk/kern/task.c",
                "bsd/kern/kern_memorystatus_policy.c",
            ):
                require(rel in stat, f"git apply --stat missing {rel}\n{stat}")
                checks += 1

    diff_check = subprocess.run(
        ["git", "diff", "--check", "--",
         "patches/xnu-11417/sheng-edge-prime-cpu.patch",
         "patches/xnu-11417/series",
         "package/GpuDcvsPolicy.h",
         "package/GpuPowerProbe.cpp"],
        cwd=ROOT, capture_output=True, text=True)
    if diff_check.returncode != 0:
        sys.stderr.write(diff_check.stdout)
        sys.stderr.write(diff_check.stderr)
        raise SystemExit("FAIL: git diff --check")
    checks += 1

    print(f"PASS: check-nuwa-hakios-perf-host checks={checks}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
