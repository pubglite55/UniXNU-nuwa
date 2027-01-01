# UniXNU nuwa

## ❤️ 感谢名单

> [!TIP]
> 特别感谢 [**huangjunsen0406**](https://github.com/huangjunsen0406) 赞助 **Codex Token**，支持本项目的开发与维护！

Format 2 device support for Xiaomi 13 Pro (`nuwa`, Qualcomm SM8550), targeting `ios-27.0.1-24A446` (`iPhone17,2` / `D94AP`, `xnu-12377`, `arm64e`) on branch `a-track-format2`. Working B-track iOS 16.7.16 remains on `main` / `b-track-ios16`.

## Structure

| Path | Contents |
| --- | --- |
| `porting.toml` | Subsystem inputs, findings, evidence and completion criteria |
| `board.toml` | Format 2 configuration and component selection |
| `feeds.toml` | Pinned `UniXNU-sm8550-common` SoC feed |
| `configs/nuwa_ios27_defconfig` | Device kernel config (`CONFIG_XNU_NATIVE_ADRENO` deferred in Stage 1) |
| `dts/nuwa.dts` | Board memory, CPU cluster map, UFS, GPU and splash reservations |
| `unixnu-patches/` | `ios-27.0.1-24A446` (`iPhone17,2`) profile patches applied to `UniXNU` |
| `patches/xnu-12377/series` | Ordered board patches |
| `package/` | Board probes and Stage 1 stubs (`NuwaStage1Stubs.cpp`, `ButtonProbe.cpp`, `LegacyDisplayProbe.cpp`) |
| `scripts/prepare-nuwa-firmware-dtb.py` | Stages `uefi-nuwa` ABL DTB (`sm8550-xiaomi-nuwa.dtb`) |
| `scripts/build-nuwa-legacy-display-27.py` | Builds Stage 1 GOP display + KeyStore + HID + button archive |

## Build

From `UniXNU` (local config validation, with `unixnu-patches/*.patch` applied):

```sh
./unixnu defconfig nuwa_ios27_defconfig -D ../UniXNU-nuwa
./unixnu status --json -D ../UniXNU-nuwa
python3 scripts/porting-record.py check --device ../UniXNU-nuwa
```

Full packaging on macOS (`--os ios-27.0.1-24A446`):

```sh
UNIXNU_UNIQUE_CHIP_ID=<8 hex digits> UNIXNU_SEED_FIRST_BOOT_MIGRATION=1 scripts/package.sh --os ios-27.0.1-24A446 --uefi ../uefi-nuwa --init-data
```
