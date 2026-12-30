#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Stage the opt-in SM8550 X70 baseband host archive and Stage-1B source list.

Host mode (default) builds the portable archive used by the unit tests.
--kernel lists the Stage 1B candidate sources. It does not pass baseband=1 and
it does not edit board.toml, porting.toml, or build-nuwa-legacy-display-27.py.

Stage 1B kernel-link prerequisites (wired in build-nuwa-legacy-display-27.py, BUILD=22G100):
  1. sm8550_apps_smmu_lock/unlock are already provided by kits/Sm8550Platform/Sm8550Gcc.c
     (do NOT add a second definition).
  2. QcomSmem/QcomMdt/QcomSmp2p/QcomQmp/QcomRpmh and ArmSmmu4K* are deduplicated against
     package/Qcom*.c and kits/ArmSmmu4K/ (not compiled again); the driver QcomGlink.c symbols are
     renamed sdx70_glink_* so package/QcomGlink.c (ADSP) stays intact.
  3. coachz_baseband.cpp __DATA,__mod_init_func is stripped into coachz_baseband.late.o
     (MarblePdp.cpp is included by coachz_baseband.cpp, not compiled separately).
  4. -DNUWA_BASEBAND=1 makes package/NuwaStage1Stubs.cpp yield nuwa_baseband_ipcc_armed and
     nuwa_modem_ipcc_irq to QcomSdx70Mpss.o; NuwaBasebandProbe.cpp is the board adapter.
  5. -DNUWA_BASEBAND_RUNTIME_CHIP makes coachz_bb_sahara.h resolve cbs_effective_chip_id() through
     nuwa_baseband_active_chip_id() (baseband-chip-id= boot arg, else QCOM_SDX70_DEFAULT_CHIP_ID).
"""
import argparse
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRV = ROOT / "drivers" / "QcomSdx70Baseband"
PKG = ROOT / "package"
OUT = ROOT / "build" / "nuwa-baseband"

KERNEL_C = [
    DRV / "ipa" / "QcomIpaSmmu.c",
    DRV / "transport" / "QcomGlink.c",
    DRV / "transport" / "QcomQrtr.c",
    DRV / "transport" / "QcomRmtfs.c",
    DRV / "transport" / "QcomTftp.c",
    PKG / "NuwaBasebandGate.c",
]
KERNEL_CPP = [
    DRV / "transport" / "QcomSdx70Mpss.cpp",
    DRV / "commcenter" / "coachz_baseband.cpp",
    PKG / "NuwaBasebandProbe.cpp",
]
# Not compiled again (identical copies already linked by the kernel build):
#   drivers/QcomSdx70Baseband/transport/{QcomSmem,QcomMdt,QcomSmp2p,QcomQmp,QcomRpmh}.c  -> package/Qcom*.c
#   drivers/QcomSdx70Baseband/ipa/ArmSmmu4K*.c                                        -> kits/ArmSmmu4K/
# The driver QcomGlink.c exports sdx70_glink_* (renamed from qcom_glink_*) so it can coexist with
# package/QcomGlink.c (the ADSP copy, which has qcom_glink_poll_limit and a different channel layout).


def kernel_list():
    for src in KERNEL_C + KERNEL_CPP:
        if not src.is_file():
            raise SystemExit(f"missing {src}")
        print(f"OBJ {src}")


def host_archive():
    OUT.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get("CC", "gcc")
    flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-DNUWA_BASEBAND_RUNTIME_CHIP",
             "-I", str(PKG), "-I", str(DRV / "include"), "-I", str(DRV / "ipa"),
             "-I", str(DRV / "commcenter"), "-I", str(DRV / "transport")]
    objs = []
    for src in (DRV / "ipa" / "QcomIpaSmmu.c", DRV / "ipa" / "ArmSmmu4K.c", PKG / "NuwaBasebandGate.c"):
        dst = OUT / (src.stem + ".o")
        subprocess.run([cc, *flags, "-c", str(src), "-o", str(dst)], check=True)
        objs.append(dst)
        print(f"OBJ {dst}")
    lib = OUT / "libnuwa-baseband-host.a"
    subprocess.run(["ar", "rcs", str(lib), *[str(o) for o in objs]], check=True)
    print(f"LIB {lib}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--kernel", action="store_true")
    args = parser.parse_args()
    if args.kernel:
        kernel_list()
        return
    host_archive()


if __name__ == "__main__":
    try:
        main()
    except subprocess.CalledProcessError as exc:
        sys.exit(exc.returncode or 1)
