#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
# Copyright (c) 2026 pubglite55
"""Host regression and patch-integrity gate for nuwa's FairPlay kernel pager."""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

BANNED = (b"XNU-12377", b"23G90", b"25.6.0", b"T8150", b"0x8150")
PATCH_NAMES = (
    "nuwa-vm-apple-protect-decrypt-err.patch",
    "nuwa-hakios-fairplay-pager.patch",
)
NEW_FILES = (
    "bsd/dev/HakiosFairPlayCore.h",
    "bsd/dev/hakios_fairplay.c",
)
PATCH_CHECK_FILES = (
    "bsd/conf/files",
    "bsd/kern/bsd_init.c",
    "osfmk/vm/vm_apple_protect.c",
    "bsd/dev/HakiosFairPlayCore.h",
    "bsd/dev/hakios_fairplay.c",
)
IOCTL_SHIM = r'''#ifndef NUWA_FP_TEST_SYS_IOCTL_H
#define NUWA_FP_TEST_SYS_IOCTL_H
#define _IOC_VOID 0x20000000U
#define _IOC_OUT  0x40000000U
#define _IOC_IN   0x80000000U
#define _IOC(inout, group, num, len) ((unsigned int)(inout) | (((unsigned int)(len) & 0x1fffU) << 16) | ((unsigned int)(group) << 8) | (unsigned int)(num))
#define _IO(g, n) _IOC(_IOC_VOID, (g), (n), 0U)
#define _IOW(g, n, t) _IOC(_IOC_IN, (g), (n), sizeof(t))
#define _IOR(g, n, t) _IOC(_IOC_OUT, (g), (n), sizeof(t))
#endif
'''


def fail(message: str) -> None:
    raise RuntimeError(message)


def run(command: list[str], cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    result = subprocess.run(command, cwd=cwd, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, check=False)
    if result.returncode:
        fail(f"command failed ({result.returncode}): {' '.join(command)}\n{result.stdout}")
    return result


def check_text_file(path: Path, *, unified_diff: bool = False) -> bytes:
    data = path.read_bytes()
    if b"\r" in data:
        fail(f"CR byte in {path}")
    if data and not data.endswith(b"\n"):
        fail(f"missing final LF in {path}")
    for line in data.splitlines():
        # Unified-diff context lines carry a mandatory leading marker. Check
        # the actual source text in context/addition/deletion, not that marker.
        content = line[1:] if unified_diff and line[:1] in (b" ", b"+", b"-") else line
        if content.endswith((b" ", b"\t")):
            fail(f"trailing whitespace in {path}")
    return data


def patch_new_file_payload(patch: bytes, relative_path: str) -> bytes:
    marker = f"diff --git a/{relative_path} b/{relative_path}\n".encode()
    start = patch.find(marker)
    if start < 0:
        fail(f"patch lacks new file {relative_path}")
    end = patch.find(b"\ndiff --git ", start + len(marker))
    section = patch[start:] if end < 0 else patch[start:end + 1]
    if b"new file mode 100644\n" not in section:
        fail(f"patch does not add {relative_path} as a new file")
    hunk = section.find(b"@@ -0,0 +1,")
    if hunk < 0:
        fail(f"missing new-file hunk for {relative_path}")
    hunk_end = section.find(b"\n", hunk)
    body = section[hunk_end + 1:]
    lines = body.splitlines(keepends=True)
    payload = bytearray()
    for line in lines:
        if not line.startswith(b"+"):
            break
        payload.extend(line[1:])
    return bytes(payload)


def check_patch_payloads(repo: Path, pager_patch: bytes) -> None:
    for rel in NEW_FILES:
        standalone = check_text_file(repo / "patches" / "xnu-11417" / "added" / Path(rel))
        embedded = patch_new_file_payload(pager_patch, rel)
        if standalone != embedded:
            fail(f"standalone file differs from patch payload: {rel}")
        for needle in BANNED:
            if needle in standalone:
                fail(f"forbidden string {needle.decode(errors='replace')} in {rel}")
    if b"SPDX-License-Identifier: MIT" not in (repo / "patches/xnu-11417/added/bsd/dev/HakiosFairPlayCore.h").read_bytes():
        fail("MIT SPDX header missing from HakiosFairPlayCore.h")
    if b"SPDX-License-Identifier: MIT" not in (repo / "patches/xnu-11417/added/bsd/dev/hakios_fairplay.c").read_bytes():
        fail("MIT SPDX header missing from hakios_fairplay.c")
    decrypt = check_text_file(repo / "patches/xnu-11417" / PATCH_NAMES[0], unified_diff=True)
    if b"KERN_MEMORY_ERROR" not in decrypt or b"KERN_ABORTED" not in decrypt:
        fail("decrypt patch lost fatal-memory-error / transient-abort mapping")
    for needle in BANNED:
        if needle in pager_patch or needle in decrypt:
            fail(f"forbidden string {needle.decode(errors='replace')} in patch")


def verify_ordered_patch_application(repo: Path, xnu_stack: Path, patch_paths: list[Path], temp_root: Path) -> None:
    tree = temp_root / "xnu-apply-check"
    for rel in PATCH_CHECK_FILES:
        source = xnu_stack / Path(rel)
        if not source.is_file():
            fail(f"XNU verification source missing: {source}")
        target = tree / Path(rel)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
    # The shared stack may already have the pager patch applied. Revert it only
    # in this isolated, minimal verification tree, then replay both in order.
    pager = patch_paths[1]
    run(["git", "apply", "--reverse", "--check", "--whitespace=error", str(pager)], cwd=tree)
    run(["git", "apply", "--reverse", "--whitespace=error", str(pager)], cwd=tree)
    run(["git", "apply", "--check", "--whitespace=error", str(patch_paths[0])], cwd=tree)
    run(["git", "apply", "--whitespace=error", str(patch_paths[0])], cwd=tree)
    run(["git", "apply", "--check", "--whitespace=error", str(pager)], cwd=tree)
    run(["git", "apply", "--whitespace=error", str(pager)], cwd=tree)
    print("PASS ordered XNU patch apply (decrypt-error, then pager)")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--xnu-stack", type=Path,
                        help="XNU source stack containing the currently applied pager patch")
    args = parser.parse_args()
    repo = Path(__file__).resolve().parents[1]
    workspace = repo.parent.parent
    xnu_stack = (args.xnu_stack or workspace / ".tmp" / "xnu-11417-fp-stack").resolve()
    patch_dir = repo / "patches" / "xnu-11417"
    patch_paths = [patch_dir / name for name in PATCH_NAMES]
    patches = [check_text_file(path, unified_diff=True) for path in patch_paths]
    check_patch_payloads(repo, patches[1])

    test_source = repo / "package/tests/nuwa_hakios_fairplay_host.c"
    test_bytes = check_text_file(test_source)
    for required in (b"sizeof(struct hakios_fp_reg_req) == 96u",
                     b"sizeof(struct hakios_fp_unreg_req) == 32u",
                     b"sizeof(struct hakios_fp_stats) == 80u"):
        if required not in test_bytes:
            fail(f"host test missing ABI size assertion: {required.decode()}")

    temp_parent = workspace / ".tmp"
    temp_kwargs = {"prefix": "nuwa-fp-host-"}
    if temp_parent.is_dir():
        temp_kwargs["dir"] = temp_parent
    with tempfile.TemporaryDirectory(**temp_kwargs) as temp_name:
        temp_root = Path(temp_name)
        shim = temp_root / "shim" / "sys" / "ioctl.h"
        shim.parent.mkdir(parents=True, exist_ok=True)
        shim.write_text(IOCTL_SHIM, encoding="ascii", newline="\n")
        executable = temp_root / "nuwa_hakios_fairplay_host.exe"
        compiler = os.environ.get("CC", "gcc")
        run([compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
             "-I", str(shim.parent.parent),
             "-I", str(repo / "patches/xnu-11417/added/bsd/dev"),
             str(test_source), "-o", str(executable)], cwd=repo)
        test_result = run([str(executable)], cwd=repo)
        if "PASS: nuwa Hakios FairPlay kernel core host regression" not in test_result.stdout:
            fail(f"host regression did not print PASS\n{test_result.stdout}")
        print(test_result.stdout.strip())
        if xnu_stack.is_dir() and all((xnu_stack / Path(rel)).is_file() for rel in PATCH_CHECK_FILES):
            verify_ordered_patch_application(repo, xnu_stack, patch_paths, temp_root)
        else:
            print(f"WARN: XNU verification stack unavailable; skipped ordered apply ({xnu_stack})")

    print("PASS patch payload parity, LF/whitespace, MIT, ABI 96/32/80, leak scan")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (RuntimeError, OSError) as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        raise SystemExit(1)
