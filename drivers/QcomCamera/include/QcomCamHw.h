/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamHw.h - Qualcomm SM8550 (Kailua) Camera Subsystem hardware bring-up.
 *
 * Aligns 1:1 with upstream Linux:
 *   - arch/arm64/boot/dts/qcom/sm8550.dtsi
 *   - drivers/clk/qcom/gcc-sm8550.c
 *   - drivers/clk/qcom/camcc-sm8550.c
 *   - drivers/clk/qcom/clk-alpha-pll.c (Lucid OLE PLL0, Rivian EVO PLL2)
 *   - drivers/pinctrl/qcom/pinctrl-msm.c / pinctrl-sm8550.c
 *   - drivers/soc/qcom/rpmh-rsc.c & cmd-db.c
 */
#ifndef QCOM_CAM_HW_H
#define QCOM_CAM_HW_H

#include <stdint.h>
#include <stddef.h>
#include "QcomCamBoard.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Section placement for large read-only tables (0 B in __PRELINK_TEXT on Darwin) ---- */
#if defined(__APPLE__) && defined(XNU_TARGET_OS_OSX)
#define QCOM_CAM_RO_DATA __attribute__((section("__DATA,__firmware")))
#elif defined(__APPLE__)
#define QCOM_CAM_RO_DATA __attribute__((section("__DATA_CONST,__const")))
#else
#define QCOM_CAM_RO_DATA
#endif

/* ---- Physical base addresses and sizes (sm8550.dtsi) ---- */
#define SM8550_CAM_PA_CMD_DB         0x81C60000ULL
#define SM8550_CAM_SZ_CMD_DB         0x00020000U
#define SM8550_CAM_PA_APPS_RSC       0x17A20000ULL
#define SM8550_CAM_SZ_APPS_RSC       0x00010000U
#define SM8550_CAM_PA_APPS_SMMU      0x15000000ULL
#define SM8550_CAM_SZ_APPS_SMMU      0x00100000U
#define SM8550_CAM_PA_GCC            0x00100000ULL
#define SM8550_CAM_SZ_GCC            0x00040000U
#define SM8550_CAM_PA_TLMM           0x0F100000ULL
#define SM8550_CAM_SZ_TLMM           0x00300000U
#define SM8550_CAM_PA_CAMCC          0x0ADE0000ULL
#define SM8550_CAM_SZ_CAMCC          0x00020000U

#define SM8550_CAM_PA_CCI0           0x0AC15000ULL
#define SM8550_CAM_PA_CCI1           0x0AC16000ULL
#define SM8550_CAM_SZ_CCI            0x00001000U

#define SM8550_CAM_PA_CSID_WRAPPER   0x0ACB6000ULL
#define SM8550_CAM_SZ_CSID_WRAPPER   0x00001000U
#define SM8550_CAM_PA_CSID_LITE0     0x0ACCA000ULL
#define SM8550_CAM_PA_CSID_LITE1     0x0ACCE000ULL
#define SM8550_CAM_SZ_CSID_LITE      0x00000A00U

#define SM8550_CAM_PA_VFE_LITE0      0x0ACCB000ULL
#define SM8550_CAM_PA_VFE_LITE1      0x0ACCF000ULL
#define SM8550_CAM_SZ_VFE_LITE       0x00001800U

#define SM8550_CAM_PA_CSIPHY1        0x0ACE6000ULL
#define SM8550_CAM_PA_CSIPHY2        0x0ACE8000ULL /* nuwa Wide IMX989 */
#define SM8550_CAM_PA_CSIPHY3        0x0ACEA000ULL /* nuwa Tele S5KJN1 */
#define SM8550_CAM_PA_CSIPHY4        0x0ACEC000ULL /* nuwa Front OV32C */
#define SM8550_CAM_PA_CSIPHY5        0x0ACEE000ULL /* nuwa Ultra S5KJN1 */
#define SM8550_CAM_SZ_CSIPHY         0x00002000U

/* ---- GIC SPI numbers (sm8550.dtsi; Windows GSIV = SPI + 32) ---- */
#define SM8550_CAM_SPI_CCI0          426U
#define SM8550_CAM_SPI_CCI1          427U
#define SM8550_CAM_SPI_CSID_LITE0    605U
#define SM8550_CAM_SPI_CSID_LITE1    376U
#define SM8550_CAM_SPI_VFE_LITE0     606U
#define SM8550_CAM_SPI_VFE_LITE1     377U
#define SM8550_CAM_SPI_CSIPHY1       478U
#define SM8550_CAM_SPI_CSIPHY2       479U /* Kalama downstream DT: GIC_SPI 479 */
#define SM8550_CAM_SPI_CSIPHY3       448U
#define SM8550_CAM_SPI_CSIPHY4       122U
#define SM8550_CAM_SPI_CSIPHY5       89U  /* Kalama downstream DT: GIC_SPI 89 */

/* ---- APPS SMMU stream ID & mask (sm8550.dtsi: iommus = <&apps_smmu 0x800 0x20>) ---- */
#define SM8550_CAM_SMMU_SID          0x0800U
#define SM8550_CAM_SMMU_MASK         0x0020U

/* ---- GCC Camera clock/reset offsets (gcc-sm8550.c) ---- */
#define SM8550_GCC_CAM_BCR           0x26000U
#define SM8550_GCC_CAM_AHB_CBCR      0x26004U
#define SM8550_GCC_CAM_NRT_AHB_CBCR  0x26008U
#define SM8550_GCC_CAM_RT_AHB_CBCR   0x2600CU
#define SM8550_GCC_CAM_HF_AXI_CBCR   0x26010U
#define SM8550_GCC_CAM_SF_AXI_CBCR   0x2601CU
#define SM8550_GCC_CAM_XO_CBCR       0x26028U

/* ---- CAM_CC register offsets (camcc-sm8550.c) ---- */
#define CAMCC_PLL0_BASE              0x00000U  /* Lucid OLE (1200 / 600 / 400 MHz) */
#define CAMCC_PLL2_BASE              0x02000U  /* Rivian EVO (960 MHz for 24 MHz MCLK) */
#define CAMCC_FAST_AHB_RCGR          0x10018U
#define CAMCC_SLOW_AHB_RCGR          0x10148U
#define CAMCC_CPHY_RX_RCGR           0x11290U
#define CAMCC_IFE_LITE_RCGR          0x13000U
#define CAMCC_IFE_LITE_CBCR          0x1312CU
#define CAMCC_CPAS_IFE_LITE_CBCR     0x13138U
#define CAMCC_IFE_LITE_CSID_RCGR     0x1313CU
#define CAMCC_IFE_LITE_CSID_CBCR     0x13268U
#define CAMCC_IFE_LITE_CPHY_RX_CBCR  0x13274U
#define CAMCC_IFE_LITE_AHB_CBCR      0x13278U
#define CAMCC_CCI0_RCGR              0x13900U
#define CAMCC_CCI0_CBCR              0x13A2CU
#define CAMCC_CCI1_RCGR              0x13A30U
#define CAMCC_CCI1_CBCR              0x13B5CU
#define CAMCC_CPAS_AHB_CBCR          0x13C90U
#define CAMCC_CPAS_FAST_AHB_CBCR     0x13C9CU
#define CAMCC_CSID_RCGR              0x13CA8U
#define CAMCC_CSID_CBCR              0x13DD4U
#define CAMCC_CAMNOC_AXI_RCGR        0x13DE0U
#define CAMCC_CAMNOC_AXI_CBCR        0x13F0CU
#define CAMCC_CAMNOC_DCD_XO_CBCR     0x13F18U
#define CAMCC_CAMNOC_XO_CBCR         0x13F1CU
#define CAMCC_TITAN_TOP_GDSCR        0x14058U
#define CAMCC_CORE_AHB_CBCR          0x1406CU
#define CAMCC_XO_RCGR                0x14070U
#define CAMCC_GDSC_CLK_CBCR          0x1419CU
#define CAMCC_SLEEP_CLK_CBCR         0x142CCU
#define CAMCC_MCLK1_RCGR             0x15130U
#define CAMCC_MCLK1_CBCR             0x1525CU
#define CAMCC_MCLK2_RCGR             0x15260U
#define CAMCC_MCLK2_CBCR             0x1538CU
#define CAMCC_MCLK3_RCGR             0x15390U
#define CAMCC_MCLK3_CBCR             0x154BCU
#define CAMCC_MCLK4_RCGR             0x154C0U
#define CAMCC_MCLK4_CBCR             0x155ECU
#define CAMCC_CSID_CSIPHY_RX_CBCR    0x15AB4U
#define CAMCC_CSI1PHYTIMER_RCGR      0x15AB8U
#define CAMCC_CSI1PHYTIMER_CBCR      0x15BE4U
#define CAMCC_CSIPHY1_CBCR           0x15BE8U
#define CAMCC_CSI2PHYTIMER_RCGR      0x15BECU /* camcc-sm8550.c: csi2phytimer_clk_src */
#define CAMCC_CSI2PHYTIMER_CBCR      0x15D18U
#define CAMCC_CSIPHY2_CBCR           0x15D1CU
#define CAMCC_CSI3PHYTIMER_RCGR      0x15D20U
#define CAMCC_CSI3PHYTIMER_CBCR      0x15E4CU
#define CAMCC_CSIPHY3_CBCR           0x15E50U
#define CAMCC_CSI4PHYTIMER_RCGR      0x15E54U
#define CAMCC_CSI4PHYTIMER_CBCR      0x15F80U
#define CAMCC_CSIPHY4_CBCR           0x15F84U
#define CAMCC_CSI5PHYTIMER_RCGR      0x15F88U /* camcc-sm8550.c: csi5phytimer_clk_src */
#define CAMCC_CSI5PHYTIMER_CBCR      0x160B4U
#define CAMCC_CSIPHY5_CBCR           0x160B8U

/* ---- Lucid OLE PLL0 register offsets ---- */
#define CAMCC_PLL_MODE               0x00U
#define CAMCC_PLL_OPMODE             0x04U
#define CAMCC_PLL_L_VAL              0x10U
#define CAMCC_PLL_ALPHA_VAL          0x14U
#define CAMCC_PLL_USER_CTL           0x18U
#define CAMCC_PLL_USER_CTL_U         0x1CU
#define CAMCC_PLL_CONFIG_CTL         0x20U
#define CAMCC_PLL_CONFIG_CTL_U       0x24U
#define CAMCC_PLL_CONFIG_CTL_U1      0x28U
#define CAMCC_PLL_TEST_CTL_U         0x30U
#define CAMCC_PLL_TEST_CTL_U1        0x34U
#define CAMCC_PLL_TEST_CTL_U2        0x38U

/* ---- Rivian EVO PLL2 register offsets ---- */
#define CAMCC_RIV_USER_CTL           0x14U
#define CAMCC_RIV_USER_CTL_U         0x18U
#define CAMCC_RIV_CONFIG_CTL         0x1CU
#define CAMCC_RIV_CONFIG_CTL_U       0x20U
#define CAMCC_RIV_CONFIG_CTL_U1      0x24U

/* ---- TLMM GPIO assignments for Xiaomi Pad 6S Pro (sheng) ---- */
#define SHENG_CAM_GPIO_MCLK2         102U  /* Rear S5KJN1 MCLK (func 1, 4mA) */
#define SHENG_CAM_GPIO_MCLK4         104U  /* Front OV32D40 AON MCLK4 (func 1, egpio!) */
#define SHENG_CAM_GPIO_CCI0_1_SDA    112U  /* CCI0 bus 1 SDA (func 1, I2C pull-up) */
#define SHENG_CAM_GPIO_CCI0_1_SCL    113U  /* CCI0 bus 1 SCL (func 1, I2C pull-up) */
#define SHENG_CAM_GPIO_RST_DEPTH     117U  /* Rear OV02B1B RESET_N (active-low) */
#define SHENG_CAM_GPIO_RST_REAR      118U  /* Rear S5KJN1 RESET_N (active-low) */
#define SHENG_CAM_GPIO_RST_FRONT     120U  /* Front OV32D40 RESET_N (active-low) */
#define SHENG_CAM_GPIO_CCI1_1_SDA    208U  /* CCI1 bus 1 AON SDA (func 1, egpio!) */
#define SHENG_CAM_GPIO_CCI1_1_SCL    209U  /* CCI1 bus 1 AON SCL (func 1, egpio!) */

/* ---- Platform abstraction for MMIO, delays, RPMh, and SMMU ---- */
typedef struct QcomCamOps {
    void     *ctx;
    uint32_t (*rd32)(void *ctx, uint32_t region, uint32_t off);
    void     (*wr32)(void *ctx, uint32_t region, uint32_t off, uint32_t val);
    void     (*udelay)(void *ctx, uint32_t us);
    void     (*msleep)(void *ctx, uint32_t ms);
    int      (*cmd_db_read)(void *ctx, uint8_t *buf, uint32_t len);
    int      (*rpmh_send)(void *ctx, uint32_t addr, uint32_t data); /* optional override */
    int      (*smmu_lock)(void *ctx);   /* optional AppsSmmuLock acquire */
    void     (*smmu_unlock)(void *ctx); /* optional AppsSmmuLock release */
} QcomCamOps;

enum QcomCamRegion {
    QCOM_CAM_REG_APPS_RSC     = 0,
    QCOM_CAM_REG_GCC          = 1,
    QCOM_CAM_REG_TLMM         = 2,
    QCOM_CAM_REG_CAMCC        = 3,
    QCOM_CAM_REG_CCI0         = 4,
    QCOM_CAM_REG_CCI1         = 5,
    QCOM_CAM_REG_CSIPHY3      = 6,
    QCOM_CAM_REG_CSIPHY4      = 7,
    QCOM_CAM_REG_CSID_LITE0   = 8,
    QCOM_CAM_REG_CSID_LITE1   = 9,
    QCOM_CAM_REG_VFE_LITE0    = 10,
    QCOM_CAM_REG_VFE_LITE1    = 11,
    QCOM_CAM_REG_APPS_SMMU    = 12,
    QCOM_CAM_REG_CSID_WRAPPER = 13,
    QCOM_CAM_REG_CSIPHY2      = 14,
    QCOM_CAM_REG_CSIPHY5      = 15,
    QCOM_CAM_REG_COUNT        = 16
};

/* ---- CMD-DB lookup result ---- */
typedef struct QcomCamRpmhRes {
    uint32_t addr;
    uint16_t levels[16];
    uint32_t level_cnt;
} QcomCamRpmhRes;

/* ---- Hardware bring-up status snapshot ---- */
typedef struct QcomCamBringupState {
    uint32_t rpmh_mask;
    uint32_t mmcx_vlvl;
    uint32_t mxc_vlvl;
    uint32_t gcc_bcr;
    uint32_t gcc_ahb;
    uint32_t gcc_xo;
    uint32_t gcc_hf_axi;
    uint32_t titan_gdscr;
    uint32_t titan_cfg;
    uint32_t pll0_mode;
    uint32_t pll2_mode;
    uint32_t cpas_ahb;
    uint32_t camnoc_axi;
    uint32_t cci0_cbcr;
    uint32_t cci1_cbcr;
    uint32_t mclk1_cbcr;
    uint32_t mclk2_cbcr;
    uint32_t mclk3_cbcr;
    uint32_t mclk4_cbcr;
    uint32_t csid_cbcr;
    uint32_t ife_lite_cbcr;
    uint32_t csiphy2_cbcr;
    uint32_t csiphy3_cbcr;
    uint32_t csiphy4_cbcr;
    uint32_t csiphy5_cbcr;
    uint32_t cci_clk_37m5;
    uint32_t gpio208_ctl;
    uint32_t gpio209_ctl;
    uint32_t smmu_cb;
    int32_t  error;
} QcomCamBringupState;

/* ---- Pure CMD-DB & RPMh helpers ---- */
int      qcom_cam_cmd_db_find(const uint8_t *db, uint32_t sz, const char *name, QcomCamRpmhRes *out);
uint32_t qcom_cam_arc_hlvl(const QcomCamRpmhRes *res, uint16_t min_vlvl);
int      qcom_cam_rpmh_send_tcs(const QcomCamOps *ops, uint32_t tcs_idx, uint32_t addr, uint32_t data);

/* ---- Power, clock, GDSC, PLL, TLMM helpers ---- */
int      qcom_cam_vote_rails(const QcomCamOps *ops, const uint8_t *cmd_db, uint32_t db_sz,
                             uint32_t tcs_idx, QcomCamBringupState *st);
uint32_t qcom_cam_enable_cbcr_hwcg(const QcomCamOps *ops, uint32_t region, uint32_t off);
uint32_t qcom_cam_enable_cbcr(const QcomCamOps *ops, uint32_t region, uint32_t off);
void     qcom_cam_disable_cbcr(const QcomCamOps *ops, uint32_t region, uint32_t off);
void     qcom_cam_rcg2_set(const QcomCamOps *ops, uint32_t cmd_off, uint32_t src,
                           uint32_t hid, uint32_t m, uint32_t n);
uint32_t qcom_cam_enable_pll0_lucid_ole(const QcomCamOps *ops);
uint32_t qcom_cam_enable_pll2_rivian_evo(const QcomCamOps *ops);
void     qcom_cam_tlmm_cfg(const QcomCamOps *ops, uint32_t gpio, uint32_t func, uint32_t drv_ma,
                           uint32_t pull, int is_out, int out_val, int i2c_pull);
uint32_t qcom_cam_mclk_rcgr_reg(uint8_t mclk_id);
uint32_t qcom_cam_mclk_cbcr_reg(uint8_t mclk_id);

/* ---- Full subsystem bring-up, safe idle power-down, and sensor wake ---- */
int      qcom_cam_hw_power_up(const QcomCamOps *ops, const uint8_t *cmd_db, uint32_t db_sz,
                              uint32_t tcs_idx, QcomCamBringupState *st);
void     qcom_cam_hw_power_down_safe(const QcomCamOps *ops);
void     qcom_cam_hw_wake_sensors(const QcomCamOps *ops);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_CAM_HW_H */
