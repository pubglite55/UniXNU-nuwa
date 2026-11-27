# Agent instructions

This repository (`a-track-format2` branch) owns Xiaomi 13 Pro (`nuwa`, SM8550) board configuration, peripherals, firmware selection, partition layout, and packaging for Format 2 (`ios-27.0.1-24A446`, `iPhone17,2` / `D94AP`). Shared SM8550 resources belong to `UniXNU-sm8550-common`. Common tools and OS profiles belong to `UniXNU`.

Read before editing:
- [Porting](https://unixnu.com/porting/), [Device repositories](https://unixnu.com/porting/device-repository), [Components](https://unixnu.com/reference/components)
- [Device trees](https://unixnu.com/porting/device-tree), [Records](https://unixnu.com/porting/records)

Run validation from the `UniXNU` checkout (with `unixnu-patches/*.patch` applied):

```sh
./unixnu defconfig nuwa_ios27_defconfig -D ../UniXNU-nuwa
./unixnu status --json -D ../UniXNU-nuwa
python3 scripts/porting-record.py check --device ../UniXNU-nuwa
```

Preserve `main` / `b-track-ios16` (`6625ba8`) untouched on B-track. Update `porting.toml` with every subsystem change and keep hardware observations separate from host checks.
