#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Build and sign the iOS cellular configd publisher for nuwa."""
import argparse
import hashlib
import json
import plistlib
import re
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "drivers" / "QcomSdx70Baseband" / "userspace" / "QcomCellularAgent.mm"
TARGET = "arm64e-apple-ios18.0"
LABEL = "org.unixnu.qcom.cellular"
PROGRAM = "/usr/libexec/qcom-cellular"


def run(command: list[str], what: str) -> str:
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode:
        detail = (result.stderr or result.stdout).strip()
        raise SystemExit(f"{what} failed:\n{detail}")
    return result.stdout.strip()


def validate_plan() -> None:
    if not SOURCE.is_file():
        raise SystemExit(f"Missing cellular agent source: {SOURCE}")
    source = SOURCE.read_text(encoding="utf-8")
    for needle in ("SCDynamicStoreCreateWithOptions", "MARBLE_NET_CONFIG", "pdp_ip0",
                   "qcom_bbfw_stage_preboot_ex", "CoreTelephony", "--radio-status"):
        if needle not in source:
            raise SystemExit(f"Cellular agent source missing {needle}")
    if TARGET != "arm64e-apple-ios18.0" or PROGRAM != "/usr/libexec/qcom-cellular":
        raise SystemExit("Unexpected cellular agent target or install path")


def cdhash_of(binary: Path) -> str:
    result = subprocess.run(
        ["codesign", "--display", "--verbose=4", str(binary)],
        capture_output=True, text=True)
    if result.returncode:
        detail = (result.stderr or result.stdout).strip()
        raise SystemExit(f"codesign CDHash failed for {binary}:\n{detail}")
    detail = result.stderr + "\n" + result.stdout
    match = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M)
    if not match:
        raise SystemExit(f"Signed cellular agent has no CDHash: {binary}")
    return match.group(1)


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, default=ROOT / ".build" / "nuwa-cellular")
    parser.add_argument("--report", type=Path, default=None)
    parser.add_argument("--check-only", action="store_true")
    args = parser.parse_args()

    validate_plan()
    if args.check_only:
        print(f"build-nuwa-cellular-userspace: PASS plan ({TARGET})")
        return

    sdk = run(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], "find iPhoneOS SDK")
    if not Path(sdk).is_dir():
        raise SystemExit(f"Invalid iPhoneOS SDK path: {sdk!r}")

    out = args.output_dir.expanduser().resolve()
    out.mkdir(parents=True, exist_ok=True)
    binary = out / "qcom-cellular"
    entitlements = out / "cellular-entitlements.plist"
    job = out / "org.unixnu.qcom.cellular.plist"
    entitlements.write_bytes(plistlib.dumps({"com.apple.private.security.no-container": True}, sort_keys=True))

    run([
        "xcrun", "clang++", "-target", TARGET, "-isysroot", sdk,
        "-std=c++20", "-O2", "-g0", "-fobjc-arc", "-Wall", "-Wextra",
        str(SOURCE), "-framework", "Foundation", "-framework", "CoreTelephony",
        "-framework", "SystemConfiguration", "-lz", "-o", str(binary),
    ], "cellular agent compile")
    binary.chmod(0o755)
    run([
        "codesign", "--force", "--sign", "-", "--pagesize", "4096",
        "--identifier", LABEL, "--entitlements", str(entitlements), str(binary),
    ], "cellular agent codesign")
    run(["codesign", "--verify", "--strict", str(binary)], "cellular agent signature verify")

    job_data = {
        "Label": LABEL,
        "ProgramArguments": [PROGRAM],
        "RunAtLoad": True,
        "KeepAlive": True,
        "EnablePressuredExit": False,
        "ProcessType": "Adaptive",
        "ThrottleInterval": 3,
        "UserName": "root",
    }
    job.write_bytes(plistlib.dumps(job_data, sort_keys=True))
    report = {
        "tool": "build-nuwa-cellular-userspace",
        "target": TARGET,
        "hardware_verified": False,
        "launchd_label": LABEL,
        "program": PROGRAM,
        "cdhash": cdhash_of(binary),
        "files": {
            "bin/qcom-cellular": {"size": binary.stat().st_size, "sha256": sha256_file(binary)},
            "daemons/org.unixnu.qcom.cellular.plist": {"size": job.stat().st_size, "sha256": sha256_file(job)},
        },
    }
    report_path = args.report.expanduser().resolve() if args.report else out / "report.json"
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(f"Built signed cellular configd agent: {binary}; report: {report_path}")


if __name__ == "__main__":
    main()
