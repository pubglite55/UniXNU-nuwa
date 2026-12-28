#!/usr/bin/env python3
"""Verify SM8550 CAMSS register offsets, addresses, IRQs, clocks, and table sizes.

If a local Linux reference checkout directory is supplied as argv[1] (or exists
at ../linux-cam-ref), this script also cross-checks key values directly against
upstream sm8550.dtsi, camcc-sm8550.c, gcc-sm8550.c, i2c-qcom-cci.c, and camss-*.c.
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def read_text(path):
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def parse_defines(text):
    out = {}
    for m in re.finditer(r"^\s*#define\s+(\w+)\s+(0x[0-9A-Fa-f]+|[0-9]+)[uUlL]*\b", text, re.M):
        out[m.group(1)] = int(m.group(2), 0)
    return out


def check_expected(defs, expected, label):
    errs = 0
    for k, v in expected.items():
        if k not in defs:
            print(f"FAIL [{label}]: missing define {k}")
            errs += 1
        elif defs[k] != v:
            print(f"FAIL [{label}]: {k} = 0x{defs[k]:X}, expected 0x{v:X}")
            errs += 1
    return errs


def main():
    errs = 0
    hw = parse_defines(read_text(os.path.join(ROOT, "include/QcomCamHw.h")))
    cci = parse_defines(read_text(os.path.join(ROOT, "include/QcomCamCci.h")))
    csid = parse_defines(read_text(os.path.join(ROOT, "include/QcomCamCsid.h")))
    vfe = parse_defines(read_text(os.path.join(ROOT, "include/QcomCamVfe.h")))
    sensor_h = parse_defines(read_text(os.path.join(ROOT, "include/QcomCamSensor.h")))
    board_h = parse_defines(read_text(os.path.join(ROOT, "include/QcomCamBoard.h")))

    # SM8550 physical bases, sizes, GIC SPIs, SMMU SID/mask (sm8550.dtsi)
    errs += check_expected(hw, {
        "SM8550_CAM_PA_APPS_RSC":     0x17A20000,
        "SM8550_CAM_PA_APPS_SMMU":    0x15000000,
        "SM8550_CAM_PA_GCC":          0x00100000,
        "SM8550_CAM_PA_TLMM":         0x0F100000,
        "SM8550_CAM_PA_CAMCC":        0x0ADE0000,
        "SM8550_CAM_PA_CCI0":         0x0AC15000,
        "SM8550_CAM_PA_CCI1":         0x0AC16000,
        "SM8550_CAM_SZ_CCI":          0x00001000,
        "SM8550_CAM_PA_CSID_LITE0":   0x0ACCA000,
        "SM8550_CAM_PA_CSID_LITE1":   0x0ACCE000,
        "SM8550_CAM_SZ_CSID_LITE":    0x00000A00,
        "SM8550_CAM_PA_VFE_LITE0":    0x0ACCB000,
        "SM8550_CAM_PA_VFE_LITE1":    0x0ACCF000,
        "SM8550_CAM_SZ_VFE_LITE":     0x00001800,
        "SM8550_CAM_PA_CSIPHY1":      0x0ACE6000,
        "SM8550_CAM_PA_CSIPHY3":      0x0ACEA000,
        "SM8550_CAM_PA_CSIPHY4":      0x0ACEC000,
        "SM8550_CAM_SZ_CSIPHY":       0x00002000,
        "SM8550_CAM_SPI_CCI0":        426,
        "SM8550_CAM_SPI_CCI1":        427,
        "SM8550_CAM_SPI_CSID_LITE0":  605,
        "SM8550_CAM_SPI_CSID_LITE1":  376,
        "SM8550_CAM_SPI_VFE_LITE0":   606,
        "SM8550_CAM_SPI_VFE_LITE1":   377,
        "SM8550_CAM_SPI_CSIPHY1":     478,
        "SM8550_CAM_SPI_CSIPHY3":     448,
        "SM8550_CAM_SPI_CSIPHY4":     122,
        "SM8550_CAM_SMMU_SID":        0x0800,
        "SM8550_CAM_SMMU_MASK":       0x0020,
    }, "sm8550.dtsi")

    # nuwa (Xiaomi 13 Pro) camera additions: CSIPHY2/CSIPHY5 bases + SPIs and GPIO map
    errs += check_expected(hw, {
        "SM8550_CAM_PA_CSIPHY2":      0x0ACE8000,
        "SM8550_CAM_PA_CSIPHY5":      0x0ACEE000,
        "SM8550_CAM_SPI_CSIPHY2":     479,
        "SM8550_CAM_SPI_CSIPHY5":     89,
    }, "nuwa csiphy")
    errs += check_expected(board_h, {
        "NUWA_CAM_GPIO_MCLK1":        101,
        "NUWA_CAM_GPIO_MCLK2":        102,
        "NUWA_CAM_GPIO_MCLK3":        103,
        "NUWA_CAM_GPIO_MCLK4":        104,
        "NUWA_CAM_GPIO_RST_ULTRA":    117,
        "NUWA_CAM_GPIO_RST_WIDE":     118,
        "NUWA_CAM_GPIO_RST_TELE":     119,
        "NUWA_CAM_GPIO_RST_FRONT":    120,
        "NUWA_CAM_GPIO_AVDD_WIDE1":   69,
        "NUWA_CAM_GPIO_AVDD_WIDE2":   66,
        "NUWA_CAM_GPIO_VAF_WIDE":     6,
        "NUWA_CAM_GPIO_AVDD_TELE":    57,
        "NUWA_CAM_GPIO_AVDD_ULTRA":   91,
        "NUWA_CAM_GPIO_CCI0_0_SDA":   110,
        "NUWA_CAM_GPIO_CCI0_0_SCL":   111,
        "NUWA_CAM_GPIO_CCI0_1_SDA":   112,
        "NUWA_CAM_GPIO_CCI0_1_SCL":   113,
        "NUWA_CAM_GPIO_CCI1_0_SDA":   114,
        "NUWA_CAM_GPIO_CCI1_0_SCL":   115,
        "NUWA_CAM_GPIO_CCI1_1_SDA":   208,
        "NUWA_CAM_GPIO_CCI1_1_SCL":   209,
    }, "nuwa gpio")
    errs += check_expected(sensor_h, {
        "NUWA_PORT_BACK_WIDE":        0x0703,
        "NUWA_PORT_FRONT":            0x0514,
        "NUWA_PORT_BACK_TELE":        0x0713,
        "NUWA_PORT_BACK_ULTRA":       0x0772,
    }, "nuwa logical ports")

    # GCC & CAM_CC (gcc-sm8550.c / camcc-sm8550.c)
    errs += check_expected(hw, {
        "SM8550_GCC_CAM_BCR":         0x26000,
        "SM8550_GCC_CAM_AHB_CBCR":    0x26004,
        "SM8550_GCC_CAM_HF_AXI_CBCR": 0x26010,
        "SM8550_GCC_CAM_XO_CBCR":     0x26028,
        "CAMCC_PLL0_BASE":            0x00000,
        "CAMCC_PLL2_BASE":            0x02000,
        "CAMCC_CCI0_RCGR":            0x13900,
        "CAMCC_CCI0_CBCR":            0x13A2C,
        "CAMCC_CCI1_RCGR":            0x13A30,
        "CAMCC_CCI1_CBCR":            0x13B5C,
        "CAMCC_TITAN_TOP_GDSCR":      0x14058,
        "CAMCC_CORE_AHB_CBCR":        0x1406C,
        "CAMCC_MCLK2_RCGR":           0x15260,
        "CAMCC_MCLK2_CBCR":           0x1538C,
        "CAMCC_MCLK3_RCGR":           0x15390,
        "CAMCC_MCLK3_CBCR":           0x154BC,
        "CAMCC_MCLK4_RCGR":           0x154C0,
        "CAMCC_MCLK4_CBCR":           0x155EC,
        "CAMCC_MCLK1_RCGR":           0x15130,
        "CAMCC_MCLK1_CBCR":           0x1525C,
        "CAMCC_CSI2PHYTIMER_RCGR":    0x15BEC,
        "CAMCC_CSI2PHYTIMER_CBCR":    0x15D18,
        "CAMCC_CSIPHY2_CBCR":         0x15D1C,
        "CAMCC_CSI3PHYTIMER_RCGR":    0x15D20,
        "CAMCC_CSI3PHYTIMER_CBCR":    0x15E4C,
        "CAMCC_CSIPHY3_CBCR":         0x15E50,
        "CAMCC_CSI4PHYTIMER_RCGR":    0x15E54,
        "CAMCC_CSI4PHYTIMER_CBCR":    0x15F80,
        "CAMCC_CSIPHY4_CBCR":         0x15F84,
        "CAMCC_CSI5PHYTIMER_RCGR":    0x15F88,
        "CAMCC_CSI5PHYTIMER_CBCR":    0x160B4,
        "CAMCC_CSIPHY5_CBCR":         0x160B8,
    }, "camcc/gcc")

    # CCI v2 opcodes (i2c-qcom-cci.c)
    errs += check_expected(cci, {
        "CCI2_OP_SET_PARAM": 1,
        "CCI2_OP_REPORT":    8,
        "CCI2_OP_WRITE":     9,
        "CCI2_OP_READ":      10,
        "CCI2_ERR_NO_TABLE": 0xDEAD0005,
    }, "i2c-qcom-cci")

    # Sensor frame geometry (must be 16B-aligned stride and 256B-aligned frame size for VFE780)
    for prefix, w, h, s in [
        ("S5KJN1",  4080, 2296, 5104),
        ("OV32D40", 3264, 1836, 4080),
        ("OV02B1B", 1600, 1200, 2000),
        ("IMX989",  4096, 2304, 5120),
        ("OV32C",   3264, 1836, 4080),
    ]:
        errs += check_expected(sensor_h, {
            f"{prefix}_RAW_WIDTH": w,
            f"{prefix}_RAW_HEIGHT": h,
            f"{prefix}_RAW_STRIDE": s,
        }, prefix)
        if s % 16 != 0:
            print(f"FAIL [{prefix}]: stride {s} not 16B aligned")
            errs += 1

    # Verify CSI3PHYTIMER parent clock src=2 (PLL0_OUT_EVEN), hid=2 (div 1.5) in src/QcomCamHw.c
    hw_c = read_text(os.path.join(ROOT, "src/QcomCamHw.c"))
    if not re.search(r"CAMCC_CSI3PHYTIMER_RCGR,\s*2U,\s*2U,\s*0U,\s*0U", hw_c):
        print("FAIL [QcomCamHw.c]: CSI3PHYTIMER must use PLL0_OUT_EVEN (src=2) div 1.5 (hid=2)")
        errs += 1
    if not re.search(r"CAMCC_CSI4PHYTIMER_RCGR,\s*3U,\s*1U,\s*0U,\s*0U", hw_c):
        print("FAIL [QcomCamHw.c]: CSI4PHYTIMER must use PLL0_OUT_ODD (src=3) div 1 (hid=1)")
        errs += 1
    # nuwa CSI2/CSI5 timers use the same PLL0_EVEN/ODD parent tables; MCLK1..4 = 19.2 MHz TCXO
    for mclk in ("CAMCC_MCLK1_RCGR", "CAMCC_MCLK2_RCGR", "CAMCC_MCLK3_RCGR", "CAMCC_MCLK4_RCGR"):
        if not re.search(rf"{mclk},\s*0U,\s*1U,\s*0U,\s*0U", hw_c):
            print(f"FAIL [QcomCamHw.c]: {mclk} must select BI_TCXO src=0 hid=1 (19.2 MHz nuwa MCLK)")
            errs += 1
    if not re.search(r"CAMCC_CSI2PHYTIMER_RCGR,\s*2U,\s*2U,\s*0U,\s*0U", hw_c):
        print("FAIL [QcomCamHw.c]: CSI2PHYTIMER must use PLL0_OUT_EVEN (src=2) div 1.5 (hid=2)")
        errs += 1
    if not re.search(r"CAMCC_CSI5PHYTIMER_RCGR,\s*3U,\s*1U,\s*0U,\s*0U", hw_c):
        print("FAIL [QcomCamHw.c]: CSI5PHYTIMER must use PLL0_OUT_ODD (src=3) div 1 (hid=1)")
        errs += 1

    # nuwa regulator rail votes (14 rails; overlay L1M 1.104 V, L14B/L16B/BOB2 3.104 V)
    m = re.search(r"kNuwaRails\[\]\s+QCOM_CAM_RO_DATA\s*=\s*\{(.*?)\n\s*\};", hw_c, re.S)
    if not m:
        print("FAIL [QcomCamHw.c]: kNuwaRails missing or not marked QCOM_CAM_RO_DATA")
        errs += 1
    else:
        nuwa_rails = {name: int(mv) for name, mv in re.findall(r'\{\s*"([a-z0-9]+)"\s*,\s*(\d+)U\s*\}', m.group(1))}
        expected_rails = {
            "bobb2": 3104, "smpg4": 1350, "smpg6": 1900, "ldoe1": 880, "ldoe3": 1200,
            "ldom5": 1800, "ldom2": 1056, "ldom1": 1104, "ldom3": 2800, "ldom4": 2800,
            "ldoc1": 1056, "ldoc2": 1056, "ldob14": 3104, "ldob16": 3104,
        }
        if nuwa_rails != expected_rails:
            print(f"FAIL [QcomCamHw.c]: kNuwaRails mismatch: got {nuwa_rails}, expected {expected_rails}")
            errs += 1

    # Four nuwa mode-2 profiles; physical IDs are not D64 logical port IDs.
    nuwa_c = read_text(os.path.join(ROOT, "src/QcomCamNuwa.c"))
    for needle in [
        "kNuwaSensors[QCOM_CAM_SENSOR_COUNT]",
        "[QCOM_CAM_REAR_MAIN]", "[QCOM_CAM_FRONT]", "[QCOM_CAM_REAR_TELE]", "[QCOM_CAM_REAR_ULTRA]",
        "NUWA_PORT_BACK_WIDE", "NUWA_PORT_FRONT", "NUWA_PORT_BACK_TELE", "NUWA_PORT_BACK_ULTRA",
        "QCOM_CAM_TABLE_NUWA", "QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED",
        "NUWA_CAM_GPIO_RST_WIDE", "NUWA_CAM_GPIO_RST_TELE", "NUWA_CAM_GPIO_RST_ULTRA", "NUWA_CAM_GPIO_RST_FRONT",
        "NUWA_CAM_GPIO_AVDD_WIDE1", "NUWA_CAM_GPIO_AVDD_WIDE2", "NUWA_CAM_GPIO_VAF_WIDE",
        "NUWA_CAM_GPIO_AVDD_TELE", "NUWA_CAM_GPIO_AVDD_ULTRA",
    ]:
        if needle not in nuwa_c:
            print(f"FAIL [QcomCamNuwa.c]: missing '{needle}'")
            errs += 1
    if len(re.findall(r"\.id\s*=\s*QCOM_CAM_", nuwa_c)) != 4:
        print("FAIL [QcomCamNuwa.c]: expected exactly 4 nuwa sensor descriptors")
        errs += 1

    # Verify sensor table counts and RO section annotation
    tbl_h = read_text(os.path.join(ROOT, "src/QcomCamSensorTables.h"))
    expected_tables = {
        "kS5kjn1InitRegs": 37,
        "kS5kjn1Mode4080x2296Regs": 277,
        "kOv32d40InitRegs": 811,
        "kOv32d40Mode3264x1836Regs": 54,
    }
    tbl_h += read_text(os.path.join(ROOT, 'src/QcomCamNuwaModes.h'))
    for lens, lengths in {'Wide': (297, 160, 1), 'Front': (1614, 71, 1),
                          'Tele': (39, 279, 2), 'Ultra': (39, 277, 3)}.items():
        for phase, count in zip(('Init', 'Mode', 'On', 'Off'), (*lengths, 1)):
            expected_tables['kNuwa' + lens + phase] = count
    expected_tables['kNuwaFrontPre'] = 2
    for name, count in expected_tables.items():
        m = re.search(rf"{name}\[\d*\]\s+QCOM_CAM_RO_DATA\s*=\s*\{{(.*?)\}};", tbl_h, re.S)
        if not m:
            print(f"FAIL [tables]: {name} missing or not marked QCOM_CAM_RO_DATA")
            errs += 1
            continue
        actual = len(re.findall(r"\{\s*0x[0-9A-Fa-f]+U", m.group(1)))
        if actual != count:
            print(f"FAIL [tables]: {name} has {actual} entries, expected {count}")
            errs += 1

    # Verify CSIPHY SM8550 lane register table count (100 entries)
    csiphy_c = read_text(os.path.join(ROOT, "src/QcomCamCsiphy.c"))
    m = re.search(r"kCsiphySm8550Regs\[\d*\]\s+QCOM_CAM_RO_DATA\s*=\s*\{(.*?)\};", csiphy_c, re.S)
    if not m:
        print("FAIL [csiphy]: kCsiphySm8550Regs missing or not marked QCOM_CAM_RO_DATA")
        errs += 1
    else:
        n_regs = len(re.findall(r"\{\s*0x[0-9A-Fa-f]+U", m.group(1)))
        if n_regs != 100:
            print(f"FAIL [csiphy]: kCsiphySm8550Regs has {n_regs} entries, expected 100")
            errs += 1

    # Optional cross-check against local upstream Linux reference directory
    ref_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(ROOT), "linux-cam-ref")
    if os.path.isdir(ref_dir):
        dtsi_path = os.path.join(ref_dir, "sm8550.dtsi")
        camcc_path = os.path.join(ref_dir, "camcc-sm8550.c")
        gcc_path = os.path.join(ref_dir, "gcc-sm8550.c")
        cci_path = os.path.join(ref_dir, "i2c-qcom-cci.c")
        if os.path.isfile(dtsi_path):
            dtsi = read_text(dtsi_path)
            for pattern in [
                r"0x0ac15000\s+(?:0x)?0\s+0x1000",
                r"0x0ac16000\s+(?:0x)?0\s+0x1000",
                r"0x0acca000\s+(?:0x)?0\s+0x0a00",
                r"0x0acce000\s+(?:0x)?0\s+0x0a00",
                r"0x0accb000\s+(?:0x)?0\s+0x1800",
                r"0x0accf000\s+(?:0x)?0\s+0x1800",
                r"0x0acea000\s+(?:0x)?0\s+0x2000",
                r"0x0acec000\s+(?:0x)?0\s+0x2000",
            ]:
                if not re.search(pattern, dtsi, re.I):
                    print(f"FAIL [linux sm8550.dtsi]: missing pattern '{pattern}'")
                    errs += 1
            for needle in [
                "GIC_SPI 605", "GIC_SPI 376", "GIC_SPI 606", "GIC_SPI 377",
                "GIC_SPI 426", "GIC_SPI 427", "GIC_SPI 448", "GIC_SPI 122",
                "iommus = <&apps_smmu 0x800 0x20>",
            ]:
                if needle.lower() not in dtsi.lower():
                    print(f"FAIL [linux sm8550.dtsi]: missing '{needle}'")
                    errs += 1
        if os.path.isfile(camcc_path):
            camcc = read_text(camcc_path)
            for needle in ["0x14058", "0x13a2c", "0x13b5c", "0x15d20", "0x15e54", "0x15260", "0x154c0",
                           "0x15130", "0x1525c", "0x15390", "0x154bc", "0x15bec", "0x15d18", "0x15d1c",
                           "0x15f88", "0x160b4", "0x160b8"]:
                if needle.lower() not in camcc.lower():
                    print(f"FAIL [linux camcc-sm8550.c]: missing '{needle}'")
                    errs += 1
            if "ftbl_cam_cc_csi0phytimer_clk_src" not in camcc:
                print("FAIL [linux camcc-sm8550.c]: missing ftbl_cam_cc_csi0phytimer_clk_src")
                errs += 1
        if os.path.isfile(gcc_path):
            gcc = read_text(gcc_path)
            for needle in ["0x26000", "0x26004", "0x26010", "0x26028"]:
                if needle.lower() not in gcc.lower():
                    print(f"FAIL [linux gcc-sm8550.c]: missing '{needle}'")
                    errs += 1
        if os.path.isfile(cci_path):
            cci_ref = read_text(cci_path)
            for needle in ["CCI_I2C_SET_PARAM\t1", "CCI_I2C_REPORT\t\t8", "CCI_I2C_WRITE\t\t9", "CCI_I2C_READ\t\t10"]:
                if needle not in cci_ref:
                    print(f"FAIL [linux i2c-qcom-cci.c]: missing '{needle.strip()}'")
                    errs += 1
        print(f"Cross-checked against upstream Linux reference: {ref_dir}")

    # Sanity-check CSID/VFE definitions exist
    if "CSID780_DT_RAW10" not in csid or csid["CSID780_DT_RAW10"] != 0x2B:
        print("FAIL [csid]: CSID780_DT_RAW10 != 0x2B")
        errs += 1
    vfe_h = read_text(os.path.join(ROOT, "include/QcomCamVfe.h"))
    if "#define VFE780_WM_CFG_EN" not in vfe_h:
        print("FAIL [vfe]: missing VFE780_WM_CFG_EN")
        errs += 1

    if errs:
        print(f"VERIFY FAILED with {errs} error(s)")
        return 1
    print("PASS verify-mainline")
    return 0


if __name__ == "__main__":
    sys.exit(main())
