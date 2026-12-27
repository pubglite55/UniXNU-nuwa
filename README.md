# UniXNU nuwa

[![Host gates](https://github.com/pubglite55/UniXNU-nuwa/actions/workflows/host-gates.yml/badge.svg?branch=a-track-ios18)](https://github.com/pubglite55/UniXNU-nuwa/actions/workflows/host-gates.yml)
[![Porting record](https://github.com/pubglite55/UniXNU-nuwa/actions/workflows/porting-record.yml/badge.svg?branch=a-track-ios18)](https://github.com/pubglite55/UniXNU-nuwa/actions/workflows/porting-record.yml)
[![Package](https://github.com/pubglite55/UniXNU-nuwa/actions/workflows/package.yml/badge.svg?branch=a-track-ios18)](https://github.com/pubglite55/UniXNU-nuwa/actions/workflows/package.yml)
[![Wiki](https://img.shields.io/badge/docs-Wiki-2ea44f)](https://github.com/pubglite55/UniXNU-nuwa/wiki)

Board support for Xiaomi 13 Pro (`nuwa`, Qualcomm SM8550). This repository owns board configuration, peripherals, firmware selection, partition layout, and image packaging. Shared SM8550 support belongs to [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common); generic tools and OS profiles belong to [UniXNU](https://github.com/UniXNU/UniXNU).

## Project history and current target

The Format 2 work **started with iOS 27 and later moved to iOS 18**. Active iOS 18 maintenance now lives on **`a-track-ios18`**, branched from `ed7a6adc2172f10a172ea3fa51b7c0fb94305616` with the complete history and zero-stub kernel changes intact. `a-track-format2` remains the mixed-history checkpoint; it was not reset to iOS 27. The board defaults to iOS 18.6.2, and explicit iOS 27 overrides remain available.

| Target | Donor identity | XNU build source | Configuration | Status boundary |
| --- | --- | --- | --- | --- |
| iOS 18.6.2 / `22G100` | `iPhone14,3` / `D64AP`, arm64e | `xnu-11417.140.69` | `nuwa_ios18_defconfig` | Current bring-up target; display regression remains under investigation |
| iOS 27.0.1 / `24A446` | `iPhone17,2` / `D94AP`, arm64e | `xnu-12377.121.6` | `nuwa_ios27_defconfig` | Historical working UI evidence; preserved source tag and current OS override are distinct checkpoints |
| iOS 16.7.16 | Legacy B-track | See the B-track tree | See `main` | Separate working baseline; not the Format 2 build described here |

Milestones in the existing history:

- `7fc961c426ecf94d935e12bd2ebaa290f9fe9f4a`: annotated tag [`ios27-24A446-stable`](https://github.com/pubglite55/UniXNU-nuwa/tree/ios27-24A446-stable), preserving the source before iOS 18 work.
- `7b4d7d5`: first iOS 18 IPSW/ABI extraction workflow, without changing the iOS 27 target.
- `5dee1c99a5f31e1469edce615141c9e341faed7b`: introduced the iOS 18 target and changed the board/CI default while retaining iOS 27 overrides.
- `5ac4cc89a8346bc958163b8292cbc8df729f4c76`: kernel-change checkpoint; 97 reviewed function bindings and 106 ordered xnu-11417 patches. [CI run 47524691834](https://github.com/pubglite55/UniXNU-nuwa/actions/runs/47524691834) succeeded with 97 reviewed anchors, zero unresolved closure references and zero stubbed functions; runtime qualification is pending.
- `ed7a6adc2172f10a172ea3fa51b7c0fb94305616`: branch split base, adding only README/porting-record corrections above `5ac4cc8`. Its [package run 47529708078](https://github.com/pubglite55/UniXNU-nuwa/actions/runs/47529708078) also succeeded. Keep artifacts from different runs separate.

A source tag, a successful build, and a device-tested image are different forms of evidence. Historical iOS 27 results do not validate iOS 18, and a zero-stub prelink does not prove that the display stack works.

## Branch and tag inventory

The 2026-12-05 split adds `a-track-ios18` to the original inventory of eight remote branches, nine local branches and two tags. Existing branch tips and tags are preserved. Revisions below are audit checkpoints, not automatically updated branch heads.

| Branch | Audited revision | Location | Role and handling |
| --- | --- | --- | --- |
| `a-track-ios18` | Branched from `ed7a6ad` | Active maintenance branch | iOS 18.6.2 development, push packaging and iOS 18 ABI extraction; retains shared tools and explicit iOS 27 configuration |
| `a-track-format2` | `ed7a6ad` | Local + GitHub | Preserved mixed-history Format 2 checkpoint; new iOS 18 development goes to `a-track-ios18` |
| `a-track-userdata` | `5bbaada` | Local + GitHub | iOS 27 SHNGROOT v2 image-builder work; not a boot-only update path and not an iOS 18 root image |
| `main` | `6625ba8` | Local + GitHub; repository default | Preserved working iOS 16.7.16 B-track baseline; do not merge Format 2 changes here |
| `b-track-ios16` | `6625ba8` | Local only | Alias of the preserved `main` checkpoint; not yet published as a separate remote branch |
| `b-track` | `128ab75` | Local + GitHub | Earlier B-track lock-screen checkpoint, two commits behind `main`; preserve as history |
| `donor-iphone-x` | `0f80e8a` | Local + GitHub | Historical `iPhone10,3` / D22 donor-identity experiment; not a current Format 2 target |
| `probe-hdr-v3` | `90d517c` | Local + GitHub | Early Android boot-header v3 experiment |
| `probe-no-gic` | `3804b99` | Local + GitHub | Early GIC-patch isolation experiment |
| `probe-qrd8550` | `7192e5a` | Local + GitHub | Early Qualcomm package-path experiment |

| Tag | Resolved commit | Meaning |
| --- | --- | --- |
| `ios27-24A446-stable` | `7fc961c426ecf94d935e12bd2ebaa290f9fe9f4a` | Pre-iOS-18 source checkpoint; does not identify every previously tested iOS 27 binary |
| `b-track-lockscreen-2026-11-27` | `128ab75ad96b97b5c81043a68d2845a4462fce8e` | Earlier B-track lock-screen checkpoint, not the later `6625ba8` baseline |

Local `upstream-sheng/*` tracking refs belong to the upstream sheng repository. They are references, not additional nuwa maintenance branches, and must not be bulk-pushed to this repository.

### Maintenance boundaries

- Make new iOS 18 changes on `a-track-ios18`. Its package and ABI-extraction push triggers name this branch; the old branch is not rewritten or force-pushed.
- Keep `main`, B-track, the iOS 27 tag and all donor/probe branches as their documented historical checkpoints. The repository default remains `main`; it is not the iOS 18 build tree.
- Keep both versioned fixture sets and shared scripts. `build-nuwa-legacy-display-27.py` supports both OS versions despite its historical filename; versioned defconfigs, patch series, policies and output directories select the actual target.
- iOS 27 remains an explicit manual build option, not a new claim of build or hardware qualification. The inherited `usb-xdci-24A446.json` / `usb-xhci-24A446.json` fixtures name kernelcache SHA `38e6d9fa...`, unlike the D94AP profile's `fa07057b...`; these USB bindings need donor-specific review before treating a current iOS 27 build as validated. Its preserved tag and previously tested image pair are not interchangeable.
- Select the OS explicitly and preserve its installation seed. The split does not rebuild the root image, reset Data or perform device writes.

## Source layout and ownership

| Path | Responsibility |
| --- | --- |
| `board.toml` | Default iOS 18 configuration plus explicit iOS 18/iOS 27 overrides; shared firmware, device-tree and partition settings |
| `porting.toml` | Structured findings, completion criteria, and separately labelled host/device evidence; historical entries retain their original OS and revision |
| `feeds.toml` | SM8550 feed pinned to `69cbd21c3b1172c7f5263ac5720302331170791c`; do not upgrade without evidence |
| `configs/nuwa_ios18_defconfig`, `configs/nuwa_ios27_defconfig` | Version-specific kernel configuration |
| `dts/nuwa.dts` | Board memory, CPU topology, UFS, GPU and splash reservations |
| `patches/xnu-11417/series` | Ordered iOS 18 device patch series |
| `patches/xnu-12377/series` | iOS 27 device patches, combined with architecture/SoC/OS series |
| `unixnu-patches/` | OS profiles and shared-tool adaptations applied to the pinned UniXNU checkout |
| `scripts/*22G100*.json`, `scripts/data/*22G100*.json` | iOS 18 ABI and symbol fixtures |
| `scripts/*24A446*.json`, `scripts/data/*24A446*.json` | iOS 27 ABI and symbol fixtures |
| `scripts/policies/<os-profile>/` | OS-specific verified-root policies; not interchangeable across versions |
| `package/` | Board probes and source adaptations; shared code must be checked for both targets |
| `scripts/build-nuwa-legacy-display-27.py` | Shared iOS 18/iOS 27 display, KeyStore, HID and board archive generator; the filename is historical |
| `scripts/prepare-nuwa-firmware-dtb.py` | Stages the nuwa firmware DTB |
| `scripts/package.sh` | Device packaging entry point delegating to UniXNU |

Do not delete `0001` because its name says iOS 27, or retain only `0003` because its name says iOS 18: those patches also modify shared tooling. The packaging workflow currently applies the complete `unixnu-patches/*.patch` sequence for either target.

## Host validation

Use the CI-pinned UniXNU checkout (`6a8a3639b16b2bae452034e3701b03d8d9a4b111`) with this device's `unixnu-patches/*.patch` applied. From that checkout, with the device repository at `../UniXNU-nuwa`:

```sh
./unixnu defconfig nuwa_ios18_defconfig -D ../UniXNU-nuwa --os ios-18.6.2-22G100
./unixnu status --json -D ../UniXNU-nuwa --os ios-18.6.2-22G100

./unixnu defconfig nuwa_ios27_defconfig -D ../UniXNU-nuwa --os ios-27.0.1-24A446
./unixnu status --json -D ../UniXNU-nuwa --os ios-27.0.1-24A446

python3 scripts/porting-record.py check --device ../UniXNU-nuwa
```

Always specify `--os`: selecting `nuwa_ios27_defconfig` alone does not override the board's default iOS 18 profile. On Windows, use the working Python interpreter explicitly, for example `python -B unixnu ...`; do not treat the Windows `python3` application alias as proof that a check executed.

The 2026-12-05 host check resolved 106 ordered patches for iOS 18, 102 for iOS 27, and 13 structured record areas. These checks validate configuration and records, not compilation, runtime self-tests, or hardware behavior.

## Packaging and CI

Full packaging requires macOS and the matching Xcode toolchain. These are build commands, not flash commands:

Set `UNIXNU_UNIQUE_CHIP_ID` securely to the device's eight-hex-digit seed before running these commands; never commit its value.

```sh
# Existing iOS 18 installation: preserve its original Data seed.
scripts/package.sh --os ios-18.6.2-22G100 --uefi ../uefi-nuwa

# Explicit iOS 27 build; use only with its matching installation assets.
scripts/package.sh --os ios-27.0.1-24A446 --uefi ../uefi-nuwa
```

`--init-data` is for an intentionally new installation seed, not routine boot-image refreshes. Keep original `data.dbr` and `inputs.json` for an existing installation.

| Workflow | Purpose | Important boundary |
| --- | --- | --- |
| `.github/workflows/package.yml` | Full Format 2 image build; default iOS 18, explicit iOS 27 option | Push target is `a-track-ios18`; concurrency is isolated by branch + OS + runner |
| `.github/workflows/extract-ios18-abi.yml` | iOS 18 IPSW/ABI extraction | Extraction choices are not a declaration of additional working packaging targets |
| `.github/workflows/porting-record.yml` | Full record schema and changed-area validation | Uses the same pinned UniXNU revision as packaging; compares normal pushes/PRs with their actual base, and a branch-creation push with the `ed7a6ad` split point rather than unrelated B-track `main` |
| `.github/workflows/macos-lab.yml` | Inherited sheng/macOS lab workflow | Not the normal nuwa iOS build entry point |
| `.github/workflows/export-kernel-cache.yml` | Experimental cached build-input export | Not a device image or hardware qualification |

A push build **never implicitly creates a new installation seed**. GitHub Actions caches are branch-scoped, so the first iOS 18 build on this branch imports the original installation-seed artifact from run `47524691834` (artifact `15935826913`) if no branch cache exists. The imported `data.dbr` must match SHA-256 `f4ce1659726082b5b4a3efa6bfaa99cf3f9dddf32cb031ffaca4b2ebd39bc523`; its companion `inputs.json` is preserved. Subsequent builds reuse the branch cache under the unchanged OS/seed key.

If that backup expires and the cache is absent, the build stops: supply the original seed using `data_seed_url` and `data_seed_sha256`. Only an explicitly selected `init_data` with no existing seed permits a new installation. Do not select it for the current phone. The same fail-closed rule applies to manual iOS 27 builds without their own seed. Verify each artifact's seed identity before deployment; a successful CI run is not device qualification.

## Artifact and device safety

- Keep original CI images, `package.manifest.json`, build logs, seed backups, repaired-image state files, and corresponding device evidence together. Record the OS profile, full source commit, CI run, and hashes.
- For the `5ac4cc8` candidate, require `reviewed anchors: 97` and `unresolved closure references: 0; stubbed functions: 0` in that run's own `prelink.log`.
- Locate the two standing binary repairs by unique instruction patterns for each new kernel; obtain the FIPS HMAC window from its sidecar. After sealing, verify the exact byte delta, unchanged image lengths, kernel/sidecar hashes, and matching kernels in both boot images. Runtime POST self-tests remain required.
- `boot_a` holds the Android v3 boot image; `boot_b` holds the raw FAT payload. The deployed kernel has been observed to load from `boot_b`, so a kernel update needs a matched pair. Both partitions are 192 MiB.
- Do not infer FAT OEM bytes from a filename such as `payload-oem4043.img`. Inspect the actual primary and backup FAT boot sectors; do not copy a historical OEM edit blindly.
- For the current authorized test cycle, writes are limited to `boot_a`/`boot_b`. Do not flash, erase, format, mount, or directly access `userdata`; do not choose `Erase Data` or an install/reset menu entry.
- Normal OS boot with `data-persist=2` can itself write persistent data. A boot-only flashing procedure is not a claim that the running OS is read-only.
- iOS 18 and iOS 27 root images, policies and seeds are not interchangeable. Preserving an iOS 27 boot pair does not make it safe to boot against an iOS 18 root installation.
- nuwa has no wired UART: do not add `serial=3`. Screen evidence and logs must be scoped to the actual image and boot. Lack of USB enumeration alone is not proof of a kernel failure.

## Official references

Read [Porting](https://unixnu.com/porting/), [Device repositories](https://unixnu.com/porting/device-repository), [Components](https://unixnu.com/reference/components), [Device trees](https://unixnu.com/porting/device-tree), and [Records](https://unixnu.com/porting/records) before changing the integration. See [Bring-up](https://unixnu.com/porting/bring-up) and [Log capture](https://unixnu.com/porting/log-capture) for evidence boundaries.
