# Agent instructions

This repository (`16k` branch) owns Xiaomi 13 Pro (`nuwa`, SM8550, 16 KiB CPU pages) board configuration, peripherals, firmware selection, partition layout, and packaging for Format 2. The default is `ios-18.6.2-22G100-d93ap` (iPhone 16 Pro, `iPhone17,1` / `D93AP`, defconfig `nuwa_ios18_defconfig`), host preflight only. The explicit `ios-18.6.2-22G100` (`D64AP`) is reference-only. Neither is a package target; `ios-27.0.1-24A446` (`iPhone17,2` / `D94AP`, defconfig `nuwa_ios27_defconfig`) stays available through `[os_overrides."ios-27.0.1-24A446"]`. Shared SM8550 resources belong to `UniXNU-sm8550-common`. Common tools and OS profiles belong to `UniXNU`.

`board.toml` sets `[arch] page_size = 16384` with `CONFIG_XNU_ARM64_16K_PAGES=y` and `CONFIG_XNU_NATIVE_CS_HASH_CACHE=n` (16 KiB CPU + 4 KiB GPU/peripheral SMMU hybrid, same as sheng). The 4 KiB CPU baseline stays on `a-track-ios18`.

Read before editing:
- [Porting](https://unixnu.com/porting/), [Device repositories](https://unixnu.com/porting/device-repository), [Components](https://unixnu.com/reference/components)
- [Device trees](https://unixnu.com/porting/device-tree), [Records](https://unixnu.com/porting/records)

Run validation from the `UniXNU` checkout (with `unixnu-patches/*.patch` applied):

```sh
./unixnu defconfig nuwa_ios18_defconfig -D ../UniXNU-nuwa
./unixnu status --json -D ../UniXNU-nuwa
python3 scripts/porting-record.py check --device ../UniXNU-nuwa
```

The 12 `offline-*` boot switches live in `PE_builtin_boot_args` (`package/BootWatchdogPolicy.c`), not on the `board.toml` command line, so the 1000 B command-line budget stays clear. `gpu-dcvs-display-wake=2` is the built-in iOS default. Copy `local.toml.example` to the ignored `local.toml` for machine-specific source overrides.

Preserve `main` / `b-track-ios16` (`6625ba8`) untouched on B-track. Update `porting.toml` with every subsystem change and keep hardware observations separate from host checks.
