---
name: nuwa-ci-verify-flash
description: >-
  Run, cache safely, offline-verify, package with the 1-byte APFS fix, and dual-slot flash
  Xiaomi 13 Pro (nuwa) iOS 18.6.2 builds. Use when dispatching package.yml CI runs, checking
  prelink/payload.img/kernel.macho artifacts, preparing flashable images, or flashing/collecting
  SHLOG from device 3705933.
---

# Nuwa CI, Verification, Packaging & Flash Runbook

Follow this runbook strictly when operating `work/UniXNU-nuwa` (`a-track-ios18`) builds and device `3705933`.

## 1. Commit & CI Dispatch Hygiene
1. Include `[skip ci]` in commit messages on `a-track-ios18` so pushes do not trigger contended default `macos-15` ARM64 runs.
2. Trigger a single build explicitly via `workflow_dispatch` with `-f os=ios-18.6.2-22G100 -f init_data=false`; switch to `-f runner=macos-15-intel` whenever `macos-15` (ARM64) cancels with `steps=[]` / `runner_name=""`.
3. Spawn **at most one** `gh run watch <RUN_ID> --repo pubglite55/UniXNU-nuwa --exit-status` background watcher (`NotificationTimeoutSeconds: 7200`), then stop tool calls until notified.
4. Keep Actions caches safe (< 10 GB quota so `nuwa-ios18-data-seed-v1-*` `data.dbr` is never evicted by LRU):
   - Only cache `fileset-reference` final outputs (`mach.release.bcm2837.unstripped.noctf` + sibling `.json` + `source-sha256.json`) keyed by `os_profile`, `runner.os`, `runner.arch`, Xcode version ID, and hashes of `patches/xnu-11417/**`, `unixnu-patches/**`, `configs/*_defconfig`, `feeds.toml`.
   - Only cache `~/.rustup` toolchain `1.98.0` keyed by `runner.os` and `runner.arch`.
   - Never cache IPSW downloads, full Homebrew directories, or `.cache/xnu-work`.
5. On `macos-15-intel`, set `HOMEBREW_NO_AUTO_UPDATE=1 HOMEBREW_NO_INSTALL_UPGRADE=1` and install ONLY `mtools` via `brew` (never `cmake`, `shaderc`, `spirv-tools`, or `bison`, which lack Sequoia bottles and compile from source). Install LLVM 21.1.8 (`llvm-tools=21.1.8 lld=21.1.8 clang=21.1.8`) into `$RUNNER_TEMP/x64-llvm` and `shaderc spirv-tools bison` into a **separate** `$RUNNER_TEMP/x64-tools` prefix via `micromamba` + `conda-forge`, exposing only non-compiler tool symlinks (`x64-llvm-wrap` / `x64-tools-wrap` with `share` and `lib` linked for Bison skeletons & `@rpath`) alongside prebuilt `glslang-16.7.0`, `ipsw`, and `dtc-1.7.2` (bundling `libfdt.dylib.1` with `install_name_tool` + `codesign`).

## 2. Mandatory Offline Verification (Before Any Flash Prep)
Download `images-ios-18.6.2-22G100` and `logs-ios-18.6.2-22G100` into a **new** `downloads/ios-18.6.2-22G100-<sha7>/ci-<run_id>/` directory and verify:
1. **`prelink.log`**: Must report `unresolved closure references: 0; stubbed functions: 0`. Any non-zero stubbed count is **flash-blocking** (scan kext `__TEXT_EXEC` `B`/`BL` and `__DATA_CONST` chained pointers to `_unixnu_fileset_unmapped` against a 0-stub reference `kernel.macho` to isolate the unmapped symbol).
2. **`payload.img` -> `/EFI/UniXNU/unixnu.toml`**: Verify every `type = "xnu"` entry (`xnu`, `xnu-usb-debug`, `install`) has `args` `< 1000` bytes and matches `board.toml` (`xnu` has `usb=2`, `xnu-usb-debug` drops `usb=2` and adds `qcom-usb-debug=1 qcom-usb-ctl=1`).
3. **`payload.img` -> `/EFI/UniXNU/Payloads/kernel.macho.adt`**: Verify synthetic `serial-number` / `mlb-serial-number`.
4. **Linkage & Binary Symbols**: Confirm `archive-17-build-nuwa-usb-debug.log`, `archive-19-build-nuwa-legacy-display-27.log`, and `kernel.macho` Mach-O symbols/strings directly (`kernel.log` omits `ld` command lines unless `VERBOSE=1`).

## 3. Mandatory 1-Byte APFS Patch & Flash Safety
1. **Never** flash raw CI `boot.img` / `payload.img`. Export `<rev>:board.toml` and run `python -B scripts/prepare-usb-flash.py` into a new `usb-audio-smmu-flash` directory; confirm `_verification.json` reports `verified_offline=true`, exact 1-byte `0x32189c4` (`0x54000483 -> 0x5400048b`) outside FIPS `[__text]`, identical FIPS HMAC, 7z pass, and paired FAT match.
2. **Never** mount, format, erase, or write `userdata`, and never touch `downloads/ios18-22G100-5ac4cc8/zero-stub-repair`.
3. Only flash after explicit user approval (e.g. `"刷"` / `"刷机"`):
   - From TWRP, verify `adb -s 3705933 shell cat /proc/mounts` has no `/data` mount before `adb -s 3705933 reboot bootloader`.
   - In fastboot, confirm `serialno=3705933`, `product=nuwa`, `unlocked=yes`, `is-userspace=no`, `current-slot=a`, `partition-size:boot_a=0xC000000`, `partition-size:boot_b=0xC000000`, and re-verify output SHA-256s.
   - Flash `boot_a=boot.img` and `boot_b=payload.img`; **only after both return `OKAY` (exit 0)** run `set_active a`, verify `current-slot=a`, and `reboot`.
4. On Windows PowerShell 5.1, chain commands with `;` and check `$LASTEXITCODE`; use `schedule` instead of shell `sleep` when waiting for boot before checking PnP/USB.
