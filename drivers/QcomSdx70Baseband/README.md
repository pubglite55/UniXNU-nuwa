# QcomSdx70Baseband

Self-contained Qualcomm Snapdragon X70 (SM8550 integrated MPSS) baseband, IPA v5.5 / GSI 3.0 data plane, dual-SIM VoLTE / IMS DCM, native voice call lease, unified GNSS LOC (`0x10`), and iOS 18/27 CommCenter bridge component.

## Layout

- `include/QcomSdx70Baseband.h`: Public C/C++ API (board storage ops, SMMU lock callbacks, voice audio callbacks, GNSS LOC callbacks, late `OSMetaClass` init, startup entry).
- `transport/`: SM8550 MPSS cold boot (PAS `0x26` DTB, PAS `4` MPSS, PAS `0x0f` IPA fw, `MP_ASSIGN`, low-meta `0x81480000`, AOP QMP, SMP2P, RPMh RSC v3.0), GLINK `IPCRTR` (17408 B × 10 intents, 64-slot TX queue), QRTR (`RESUME_TX` + GNSS LOC `0x10`), ServReg (`0x40`), RMTFS (`14`), TFTP (`4096`), and unified worker (`QcomSdx70Mpss.cpp`).
- `ipa/`: SM8550 IPA v5.5 + GSI 3.0 + APPS SMMU 4 KiB (`SID 0x4a0`, `ArmSmmu4K`, 36/40-bit PA output), resource groups, SRAM guards, QMI `0x31` handshake/filter/table/publish/notify, and QMAPv5 WAN TX/RX (`mux 1..4` PDP, `mux 5..6` DSDS IMS).
- `ims/`: Dual-SIM VoLTE IMS DCM (`mux 5` SIM 1, `mux 6` SIM 2, `QmWdsSessionVerifyStop`) and native voice call dual-confirmation lease (`VSID 0x11c05000`/`0x11dc5000`, local ringback, early media, duplex audio callbacks).
- `commcenter/`: Self-contained iOS 18/27 CommCenter bridge (ACIPC/ABP/QMUX/Sahara/PDP `pdp_ip0..3`, `CBS_CHIP_ID=0x001FE0E1u`, DSDS slots & hotplug recovery, DDS switching, PDC guard, NAS `0x00a1`, 64-bit monotonic ms deadlines).
- `userspace/QcomCellularAgent.mm`: `pdp_ip0` `SCDynamicStore` session-key daemon (`PrimaryRank=Last`).
- `tests/test_sdx70_baseband.c`: C11 and C++17 ASan/UBSan host test suite.

## Host Verification

```sh
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Iinclude -Iipa -Itransport -Iims -Icommcenter \
  tests/test_sdx70_baseband.c ipa/QcomIpaSmmu.c ipa/ArmSmmu4K.c ipa/ArmSmmu4KContext.c \
  transport/QcomGlink.c transport/QcomQrtr.c transport/QcomRmtfs.c transport/QcomTftp.c \
  -o /tmp/test_sdx70_c && /tmp/test_sdx70_c

for f in ipa/QcomIpaSmmu.c ipa/ArmSmmu4K.c ipa/ArmSmmu4KContext.c \
         transport/QcomGlink.c transport/QcomQrtr.c transport/QcomRmtfs.c transport/QcomTftp.c; do
  clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -Iinclude -Iipa -Itransport -Iims -Icommcenter -c "$f" -o "/tmp/$(basename "$f").o"
done
clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined \
  -Iinclude -Iipa -Itransport -Iims -Icommcenter \
  -x c++ tests/test_sdx70_baseband.c -x none /tmp/Qcom*.o /tmp/ArmSmmu4K*.o \
  -o /tmp/test_sdx70_cpp && /tmp/test_sdx70_cpp
```
