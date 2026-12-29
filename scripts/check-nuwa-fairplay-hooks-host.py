#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Host tests and hygiene checks for 22G100 FairPlay hook sources."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import sys

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "package" / "NuwaFairPlayHooksCore.h"
STORE = ROOT / "package" / "NuwaFairPlayStore.mm"
INSTALL = ROOT / "package" / "NuwaFairPlayInstall.m"
TEST = ROOT / "package" / "tests" / "nuwa_fairplay_hooks_host.c"


def check_lf_and_header(path: Path) -> None:
    raw = path.read_bytes()
    assert b"\r\n" not in raw and b"\r" not in raw, f"CRLF/CR found: {path}"
    text = raw.decode("utf-8")
    first = text.splitlines()[0]
    assert "SPDX-License-Identifier: GPL-3.0-or-later" in first, f"missing GPL header: {path}"


def check_no_poll(path: Path) -> None:
    text = path.read_text(encoding="utf-8")
    code = re.sub(r"//[^\r\n]*|/\*.*?\*/", "", text, flags=re.S)
    for token in ("poll(", "select(", "pselect(", "epoll_wait(", "pselect_nocancel("):
        assert token not in code, f"forbidden {token} in {path}"


def check_no_duplicates() -> None:
    store_text = STORE.read_text(encoding="utf-8")
    install_text = INSTALL.read_text(encoding="utf-8")
    fuxi = (ROOT / "package" / "FuxiAppleID.mm").read_text(encoding="utf-8")
    appsync = (ROOT / "package" / "NuwaAppSync.m").read_text(encoding="utf-8")
    for name in ("AMSMescal", "akd", "apsd", "passd", "accountsd", "AMSMescalFairPlay", "AMSURLRequestEncoder enableRemoteSecuritySigning"):
        assert name not in store_text, f"donor/Fuxi overlap in Store: {name}"
    assert "ClonedAppStoreBuy" not in store_text or "not installed" in store_text
    assert "MIExecutableBundle" in install_text
    assert "validateSinfWithError:" in install_text
    assert "MIInstallableBundle" in install_text
    assert "_validateSinfsWithError:" in install_text
    assert "com.apple.MobileInstallationHelperService" in install_text
    assert "finalizeInstallationWithError:" in install_text
    assert "MIInstallerErrorDomain" in install_text
    assert "NSFileProvider" not in install_text and "RBPersonaManager" not in install_text and "VoiceMemos" not in install_text
    # Existing hook targets are checked as selector strings, not comments.
    swizzle_calls = re.findall(r"fuxi_swizzle(?:_any)?\s*\([^;]+", fuxi, flags=re.S)
    fuxi_selectors = {selector for call in swizzle_calls for selector in re.findall(r'"([^"\n]+)"', call)}
    appsync_selectors = set(re.findall(r'sel_registerName\("([^"]+)"\)', appsync))
    new_selectors = {"main", "validateSinfWithError:", "_validateSinfsWithError:", "finalizeInstallationWithError:"}
    assert not (new_selectors & fuxi_selectors), f"Fuxi selector overlap: {new_selectors & fuxi_selectors}"
    assert not (new_selectors & appsync_selectors), f"AppSync selector overlap: {new_selectors & appsync_selectors}"
    # Selected 22G100 method tables are installed by exact selector + encoding.
    assert 'class_getInstanceMethod(cls, sel_registerName(name))' in store_text
    assert '"v16@0:8"' in store_text
    assert '"B24@0:8^@16"' in install_text
    header_text = HEADER.read_text(encoding="utf-8")
    assert '"/.rw_fpdec_armed"' in header_text
    assert '/private/var/db/fuxi-redwood-adi/fairplay' in header_text
    assert '"/v1/fairplay/auto_enroll"' in store_text
    assert '"/v1/fairplay/authorize_prepare"' in store_text
    assert '"/v1/fairplay/authorize_complete"' in store_text
    assert 'NSTemporaryDirectory()' in store_text
    assert '"/v1/fairplay/decrypt"' in install_text
    assert '"/.rw_fpdec_req_' in header_text
    assert '"/rw_sinf_%"' in header_text
    assert "AppInstallDownloadTask" in store_text and "AppInstallInstallTask" in store_text
    # Never trust 23G90 constants.
    assert "0x8150" not in store_text + install_text + header_text


def check_existing_files_unchanged() -> None:
    for rel in ("package/FuxiAppleID.mm", "package/NuwaAppSync.m"):
        path = ROOT / rel
        if path.exists():
            raw = path.read_bytes()
            assert b"\r\n" not in raw, f"CRLF in existing {rel}"


def main() -> int:
    for path in (HEADER, STORE, INSTALL, TEST):
        check_lf_and_header(path)
    for path in (HEADER, STORE, INSTALL):
        check_no_poll(path)
    check_no_duplicates()
    check_existing_files_unchanged()
    with tempfile.TemporaryDirectory() as td:
        exe = Path(td) / "nuwa_fairplay_hooks_host.exe"
        command = ["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2", str(TEST), "-o", str(exe)]
        if os.name == "nt":
            command.append("-lws2_32")
        subprocess.run(
            command,
            check=True,
        )
        subprocess.run([str(exe)], check=True)
    print("check-nuwa-fairplay-hooks-host: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
