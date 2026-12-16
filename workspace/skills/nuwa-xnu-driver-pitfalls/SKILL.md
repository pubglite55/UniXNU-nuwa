---
name: nuwa-xnu-driver-pitfalls
description: >-
  SM8550 (nuwa) XNU, XnuPrelink, QcomDwc3 USB, CS35L41/GENI I2C audio, and FTM5 touch/power
  domain pitfalls and local validation gates. Use when editing patches/xnu-11417, patches/qcomdwc3,
  unixnu-patches, package/*.c(pp), or diagnosing regressions in prelink, USB lockdownd, audio I2C,
  or keyboard lag.
---

# Nuwa XNU & Driver Pitfalls

Checklist of hard-won SM8550 / `ios-18.6.2-22G100` invariants. Verify relevant sections before editing patches or `package/` sources.

## 1. XnuPrelink & Kernel Symbols (`patches/xnu-11417/`)
- **Pin fragile kernel symbols in `scripts/fileset-22G100-d64ap-symbols.json`**: `XnuPrelink`'s `pair_data` / `pair_data_users` relies on unmodified stock functions (e.g., `consdebug_putc`, `check_and_handle_nested_panic`) keeping exact digest parity with the RELEASE reference to vote globals like `_PE_kputc` and `_disable_serial_output`. Even an unrelated edit like adding a helper in `panic_spin_forever()` changed `_check_and_handle_nested_panic` (`396 B -> 388 B`) and unmapped `_kprintf` (`stubbed functions: 13`, 722 B/BL calls across 13 core kexts -> `_unixnu_fileset_unmapped`). Always verify the donor `56e7a922...` VA/size/SHA-256 and pin fragile exported symbols in `fileset-22G100-d64ap-symbols.json` (which also avoids busting the `fileset-reference` cache key).
- **`CONFIG_XNU_EXTRA_CFLAGS` override**: `scripts/build-xnu-4k-baseline.sh` uses `${XNU_EXTRA_CFLAGS:-<7 defaults>}`. Setting `CONFIG_XNU_EXTRA_CFLAGS` in `configs/*_defconfig` drops all 7 defaults unless you keep `-Wno-incomplete-setjmp-declaration -Wno-ignored-attributes -Wno-gnu-variable-sized-type-not-at-end -Wno-uninitialized-const-pointer -Wno-vla-cxx-extension -Wno-nontrivial-memcall -Wno-default-const-init-field-unsafe -Wno-unknown-warning-option`.
- **No accidental `no-unmapped` regressions**: If `prelink.log` shows `stubbed functions > 0`, diff `com.apple.kernel` kext `B`/`BL` and `__DATA_CONST` chained pointers to `_unixnu_fileset_unmapped` against a 0-stub baseline `kernel.macho` before changing anything else.

## 2. C/C++ Host Gates & `-std=gnu++2b`
- Formal kernel builds compile C++ kits under `-std=gnu++2b -Werror` (`NuwaCs35l41` / `AudioProbe` / `TouchBoard`). Never pass `volatile` array parameters (triggers `-Wdeprecated-volatile`); pass `volatile uint32_t *` or pointer-to-array.
- Always compile extracted `AudioProbe` / driver checks under **both** `-std=c++17` and `-std=gnu++2b` with `-Werror` locally.

## 3. QcomDwc3 / USB / `lockdownd` (`patches/qcomdwc3/`)
- **ABI / Private-slot discriminators**: Never modify `scripts/data/` or `patches/qcomdwc3/*.json` without verifying all 105 private-slot PAC discriminators match `22G100`.
- **Keep `XDCI_OFF_VA` macro**: Never revert `read()`/`write()` slot accesses to hardcoded offsets like `0x450` (`22G100` uses `map=0x238 va=0x240 periodic=0x37c params=0x2418`).
- **USB configuration & role switching**:
  - Use `standardMuxOnly` (not `standardBringup`) for `AppleUSBDeviceMux` bringup unless real `lockdownd` evidence proves otherwise.
  - Keep `if (!gSuperSpeed) return;` in `followOrientation()` + SM8550 PM8550B eUSB2 repeater tuning (`0x50..0x5b`) and `3x / 100ms / 200ms` UCSI role debounce.
  - Keep `qcom-usb-debug=1` (CDC-ACM serial) and `usb=2` (Apple USB Device) mutually exclusive in `unixnu.toml` (`extra_entries` drops `usb`) and in `UsbProbe.cpp`.

## 4. CS35L41 Audio & GENI I2C (`package/`)
- **TLMM LPASS eGPIO ownership**: On SM8550 `gpio182/183` (amp reset pins), `0xbc0` only sets `EGPIO_PRESENT` (bit 11). Always set `EGPIO_ENABLE` (`1u << 12`) to move ownership out of the LPASS island before releasing reset.
- **GENI I2C error state machine**: `0x40000400` (`TX_WATERMARK | NACK`) has **no** `CMD_DONE` (bit 0); `0x40000409` does. Do not transition GENI to `Idle` until cancel/abort completion or timeout, or the next transfer races hardware.
- **Clocks & rails**: Keep `19.2 MHz` `CLK_SEL`/DFS validation for `400 kHz` I2C (`0x21`/`0x503018`), preserve step 0/1 `DEVID`/`REVID` reads before `SFT_RESET` with retry on first read, and never guess unverified RPMh power rails without DTB/hardware evidence.

## 5. Touch & Power Responsiveness
- Keep instant governor wake hooks (`nuwa_cpufreq_wake`, `nuwa_gpu_dcvs_wake`) and stationary `±1` HID-unit X-dither keepalive + `AppsSmmuLock` RPMh guard aligned with host `TouchBoardTests.c` and `check-usb-audio-0004.py`.
