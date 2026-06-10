// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU + OpenTitan Full CSR Register Dump (Zephyr Firmware)
// ============================================================
//
// Continuously reads ALL accessible CSR registers from both the
// CoralNPU address domain (0x4080_0000 - 0x40FF_FFFF) and
// all OpenTitan Earlgrey peripherals.
//
// Address Scheme:
//   CORALNPU_BASE_ADDR = 0x40800000
//   NPU Internal AXI map (low 22 bits passed through unchanged):
//     0x000000 - 0x0FFFFF : ITCM   (port 0,  1 MB)
//     0x100000 - 0x1FFFFF : DTCM   (port 1,  1 MB)
//     0x200000 - 0x200FFF : CoreCSR (port 2 / FabricMux, 4 KB)

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

/* ========================================================================
 * CoralNPU Base & CoreCSR Offsets
 * ======================================================================== */

#define CORALNPU_BASE_ADDR          0x40800000u

/* ---- Page 0x00: Status & Control ---- */
#define CORALNPU_REG_STATUS         0x00200000u
#define CORALNPU_REG_PC_START       0x00200004u
#define CORALNPU_REG_CORE_STATUS    0x00200008u

/* ---- Page 0x10: CSR mirror group A ---- */
#define CORALNPU_REG_CSR_VAL_0_A    0x00200104u
#define CORALNPU_REG_CSR_VAL_1_A    0x00200114u
#define CORALNPU_REG_CSR_VAL_2_A    0x0020010Cu
#define CORALNPU_REG_CSR_VAL_2_B    0x00200120u
#define CORALNPU_REG_CSR_VAL_3_A    0x00200100u

/* ---- Page 0x11-0x12: CSR mirror group B/C ---- */
#define CORALNPU_REG_CSR_VAL_0_B    0x00200118u
#define CORALNPU_REG_CSR_VAL_1_B    0x00200110u
#define CORALNPU_REG_CSR_VAL_0_C    0x00200120u

/* ---- Page 0x80-0x81: High CSR mirror group ---- */
#define CORALNPU_REG_CSR_VAL_4      0x00200814u
#define CORALNPU_REG_CSR_VAL_5      0x00200810u
#define CORALNPU_REG_CSR_VAL_6_A    0x00200804u
#define CORALNPU_REG_CSR_VAL_6_B    0x0020080Cu
#define CORALNPU_REG_CSR_VAL_7_A    0x00200808u
#define CORALNPU_REG_CSR_VAL_7_B    0x00200800u
#define CORALNPU_REG_CSR_VAL_8      0x00200800u

/* ========================================================================
 * OpenTitan Peripheral Base Addresses (Top Earlgrey)
 * ======================================================================== */
#define OT_UART0_BASE               0x40000000u
#define OT_UART1_BASE               0x40010000u
#define OT_UART2_BASE               0x40020000u
#define OT_GPIO_BASE                0x40040000u
#define OT_SPI_DEVICE_BASE          0x40050000u
#define OT_I2C0_BASE                0x40080000u
#define OT_I2C1_BASE                0x40090000u
#define OT_I2C2_BASE                0x400A0000u
#define OT_PATTGEN_BASE             0x400E0000u
#define OT_RV_TIMER_BASE            0x40100000u
#define OT_OTP_CTRL_CORE_BASE       0x40130000u
#define OT_LC_CTRL_REGS_BASE        0x40140000u
#define OT_ALERT_HANDLER_BASE       0x40150000u
#define OT_SPI_HOST0_BASE           0x40300000u
#define OT_SPI_HOST1_BASE           0x40310000u
#define OT_USBDEV_BASE              0x40320000u
#define OT_PWRMGR_AON_BASE          0x40400000u
#define OT_RSTMGR_AON_BASE          0x40410000u
#define OT_CLKMGR_AON_BASE          0x40420000u
#define OT_SYSRST_CTRL_AON_BASE     0x40430000u
#define OT_ADC_CTRL_AON_BASE        0x40440000u
#define OT_PWM_AON_BASE             0x40450000u
#define OT_PINMUX_AON_BASE          0x40460000u
#define OT_AST_BASE                 0x40480000u
#define OT_SENSOR_CTRL_AON_BASE     0x40490000u
#define OT_SRAM_CTRL_RET_AON_BASE   0x40500000u
#define OT_PDM_BASE                 0x40510000u
#define OT_FLASH_CTRL_CORE_BASE     0x41000000u
#define OT_AES_BASE                 0x41100000u
#define OT_HMAC_BASE                0x41110000u
#define OT_KMAC_BASE                0x41120000u
#define OT_OTBN_BASE                0x41130000u
#define OT_KEYMGR_BASE              0x41140000u
#define OT_CSRNG_BASE               0x41150000u
#define OT_ENTROPY_SRC_BASE         0x41160000u
#define OT_EDN0_BASE                0x41170000u
#define OT_EDN1_BASE                0x41180000u
#define OT_SRAM_CTRL_MAIN_REGS_BASE 0x411C0000u
#define OT_ROM_CTRL_REGS_BASE       0x411E0000u
#define OT_RV_DM_REGS_BASE          0x41200000u
#define OT_RV_PLIC_BASE             0x48000000u
#define OT_SRAM_MAIN_RAM_BASE       0x10000000u

/* ========================================================================
 * MMIO helpers (Zephyr-style)
 * ======================================================================== */

static inline void npu_write32(uint32_t offset, uint32_t value)
{
        sys_write32(value, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t npu_read32(uint32_t offset)
{
        return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t ot_read32(uint32_t base, uint32_t offset)
{
        return sys_read32((mem_addr_t)(base + offset));
}

/* ========================================================================
 * Dump helpers
 * ======================================================================== */

static void dump_npu_reg(uint32_t offset, const char *name)
{
        uint32_t val = npu_read32(offset);
        printk("  [0x%08X] %-30s = 0x%08X\n",
               CORALNPU_BASE_ADDR + offset, name, val);
}

static void dump_ot_reg(uint32_t base, uint32_t offset, const char *name)
{
        uint32_t val = ot_read32(base, offset);
        printk("  [0x%08X] %-35s = 0x%08X\n",
               base + offset, name, val);
}

/* ========================================================================
 * CoralNPU CoreCSR dump
 * ======================================================================== */

static void coralnpu_dump_all_csr(int round)
{
        printk("===== Round %d: CoralNPU CoreCSR =====\n", round);

        /* Status & Control */
        printk("--- Status / Control ---\n");
        dump_npu_reg(CORALNPU_REG_STATUS,      "STATUS (statusReg)");
        dump_npu_reg(CORALNPU_REG_PC_START,    "PC_START (pcStartReg)");
        dump_npu_reg(CORALNPU_REG_CORE_STATUS, "CORE_STATUS");

        /* CSR Value Group A (page 0x10) */
        printk("--- CSR Values (page 0x10) ---\n");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_0_A, "CSR_VALUE_0 (A)");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_1_A, "CSR_VALUE_1 (A)");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_2_A, "CSR_VALUE_2 (A)");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_2_B, "CSR_VALUE_2 (B)");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_3_A, "CSR_VALUE_3 (A)");

        /* CSR Value Group B/C (page 0x11-0x12) */
        printk("--- CSR Values (page 0x11-0x12) ---\n");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_0_B, "CSR_VALUE_0 (B)");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_1_B, "CSR_VALUE_1 (B)");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_0_C, "CSR_VALUE_0 (C)");

        /* High CSR Values (page 0x80-0x81) */
        printk("--- CSR Values (page 0x80-0x81) ---\n");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_4,   "CSR_VALUE_4/5");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_5,   "CSR_VALUE_6");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_6_A, "CSR_VALUE_7 (A)");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_6_B, "CSR_VALUE_6/7 (B)");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_7_A, "CSR_VALUE_7 (W)");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_7_B, "CSR_VALUE_8 (A)");
        dump_npu_reg(CORALNPU_REG_CSR_VAL_8,   "CSR_VALUE_8 (B)");

        /* DTCM status snapshot */
        printk("--- DTCM Status ---\n");
        dump_npu_reg(0x00110040u, "DTCM OUTPUT[0]    ");
        dump_npu_reg(0x00110044u, "DTCM OUTPUT[1]    ");
        dump_npu_reg(0x00110048u, "DTCM OUTPUT[2]    ");
        dump_npu_reg(0x0011004Cu, "DTCM OUTPUT[3]    ");
        dump_npu_reg(0x00110050u, "DTCM OUTPUT[4]    ");
        dump_npu_reg(0x00110060u, "DTCM STATUS       ");
        dump_npu_reg(0x00114000u, "DTCM SHARED_CTR   ");

        /* ITCM firmware header */
        printk("--- ITCM Firmware Header ---\n");
        dump_npu_reg(0x00000000u, "ITCM[0x000]       ");
        dump_npu_reg(0x00000004u, "ITCM[0x004]       ");
        dump_npu_reg(0x00000008u, "ITCM[0x008]       ");
        dump_npu_reg(0x0000000Cu, "ITCM[0x00C]       ");

        printk("\n");
}

/* ========================================================================
 * OpenTitan Peripheral CSR dump
 * ======================================================================== */

static void ot_dump_uart(const char *name, uint32_t base)
{
        printk("--- %s (base 0x%08X) ---\n", name, base);
        dump_ot_reg(base, 0x00, "INTR_STATE");
        dump_ot_reg(base, 0x04, "INTR_ENABLE");
        dump_ot_reg(base, 0x08, "INTR_TEST");
        dump_ot_reg(base, 0x0C, "ALERT_TEST");
        dump_ot_reg(base, 0x10, "CTRL");
        dump_ot_reg(base, 0x14, "STATUS");
        dump_ot_reg(base, 0x18, "RDATA");
        dump_ot_reg(base, 0x1C, "WDATA");
        dump_ot_reg(base, 0x20, "FIFO_CTRL");
        dump_ot_reg(base, 0x24, "FIFO_STATUS");
        dump_ot_reg(base, 0x28, "OVRD");
        dump_ot_reg(base, 0x2C, "VAL");
        dump_ot_reg(base, 0x30, "TIMEOUT_CTRL");
}

static void opentitan_dump_all_csr(int round)
{
        printk("===== Round %d: OpenTitan Peripherals =====\n", round);

        ot_dump_uart("UART0", OT_UART0_BASE);

        printk("--- UART1 (0x40010000) ---\n");
        dump_ot_reg(OT_UART1_BASE, 0x00, "UART1 INTR_STATE");
        dump_ot_reg(OT_UART1_BASE, 0x10, "UART1 CTRL");
        dump_ot_reg(OT_UART1_BASE, 0x14, "UART1 STATUS");

        printk("--- UART2 (0x40020000) ---\n");
        dump_ot_reg(OT_UART2_BASE, 0x00, "UART2 INTR_STATE");
        dump_ot_reg(OT_UART2_BASE, 0x10, "UART2 CTRL");
        dump_ot_reg(OT_UART2_BASE, 0x14, "UART2 STATUS");

        printk("--- GPIO (0x40040000) ---\n");
        dump_ot_reg(OT_GPIO_BASE, 0x00, "GPIO INTR_STATE");
        dump_ot_reg(OT_GPIO_BASE, 0x04, "GPIO INTR_ENABLE");
        dump_ot_reg(OT_GPIO_BASE, 0x10, "GPIO DATA_IN");
        dump_ot_reg(OT_GPIO_BASE, 0x14, "GPIO DATA_OUT");

        printk("--- SPI_DEVICE (0x40050000) ---\n");
        dump_ot_reg(OT_SPI_DEVICE_BASE, 0x00, "SPI_DEV INTR_STATE");
        dump_ot_reg(OT_SPI_DEVICE_BASE, 0x10, "SPI_DEV CTRL");
        dump_ot_reg(OT_SPI_DEVICE_BASE, 0x14, "SPI_DEV STATUS");

        printk("--- I2C0 (0x40080000) ---\n");
        dump_ot_reg(OT_I2C0_BASE, 0x00, "I2C0 INTR_STATE");
        dump_ot_reg(OT_I2C0_BASE, 0x10, "I2C0 CTRL");
        dump_ot_reg(OT_I2C0_BASE, 0x14, "I2C0 STATUS");

        printk("--- RV_TIMER (0x40100000) ---\n");
        dump_ot_reg(OT_RV_TIMER_BASE, 0x00, "TIMER INTR_STATE0");
        dump_ot_reg(OT_RV_TIMER_BASE, 0x10, "TIMER CTRL");
        dump_ot_reg(OT_RV_TIMER_BASE, 0x18, "TIMER VALUE_LOW0");
        dump_ot_reg(OT_RV_TIMER_BASE, 0x1C, "TIMER VALUE_HIGH0");

        printk("--- OTP_CTRL (0x40130000) ---\n");
        dump_ot_reg(OT_OTP_CTRL_CORE_BASE, 0x00, "OTP INTR_STATE");
        dump_ot_reg(OT_OTP_CTRL_CORE_BASE, 0x10, "OTP STATUS");

        printk("--- LC_CTRL (0x40140000) ---\n");
        dump_ot_reg(OT_LC_CTRL_REGS_BASE, 0x00, "LC INTR_STATE");
        dump_ot_reg(OT_LC_CTRL_REGS_BASE, 0x10, "LC STATUS");
        dump_ot_reg(OT_LC_CTRL_REGS_BASE, 0x14, "LC ID_STATE");

        printk("--- ALERT_HANDLER (0x40150000) ---\n");
        dump_ot_reg(OT_ALERT_HANDLER_BASE, 0x00, "ALERT INTR_STATE");
        dump_ot_reg(OT_ALERT_HANDLER_BASE, 0x10, "ALERT CTRL");
        dump_ot_reg(OT_ALERT_HANDLER_BASE, 0x14, "ALERT STATUS");

        printk("--- SPI_HOST0 (0x40300000) ---\n");
        dump_ot_reg(OT_SPI_HOST0_BASE, 0x00, "SPI_HOST0 INTR_STATE");
        dump_ot_reg(OT_SPI_HOST0_BASE, 0x10, "SPI_HOST0 CTRL");

        printk("--- USBDEV (0x40320000) ---\n");
        dump_ot_reg(OT_USBDEV_BASE, 0x00, "USBDEV INTR_STATE");
        dump_ot_reg(OT_USBDEV_BASE, 0x10, "USBDEV USBCFG");

        /* AON peripherals */
        printk("--- PWRMGR_AON (0x40400000) ---\n");
        dump_ot_reg(OT_PWRMGR_AON_BASE, 0x00, "PWRMGR INTR_STATE");
        dump_ot_reg(OT_PWRMGR_AON_BASE, 0x10, "PWRMGR CTRL");
        dump_ot_reg(OT_PWRMGR_AON_BASE, 0x14, "PWRMGR RESET_STATUS");

        printk("--- RSTMGR_AON (0x40410000) ---\n");
        dump_ot_reg(OT_RSTMGR_AON_BASE, 0x00, "RSTMGR ALERT_TEST");
        dump_ot_reg(OT_RSTMGR_AON_BASE, 0x04, "RSTMGR RESET_INFO");
        dump_ot_reg(OT_RSTMGR_AON_BASE, 0x08, "RSTMGR RESET_STATUS");

        printk("--- CLKMGR_AON (0x40420000) ---\n");
        dump_ot_reg(OT_CLKMGR_AON_BASE, 0x00, "CLKMGR ALERT_TEST");
        dump_ot_reg(OT_CLKMGR_AON_BASE, 0x04, "CLKMGR EXTCLK_CTRL");

        printk("--- ADC_CTRL_AON (0x40440000) ---\n");
        dump_ot_reg(OT_ADC_CTRL_AON_BASE, 0x00, "ADC INTR_STATE");
        dump_ot_reg(OT_ADC_CTRL_AON_BASE, 0x10, "ADC CTRL");

        printk("--- PINMUX_AON (0x40460000) ---\n");
        dump_ot_reg(OT_PINMUX_AON_BASE, 0x00, "PINMUX ALERT_TEST");

        printk("--- AST (0x40480000) ---\n");
        dump_ot_reg(OT_AST_BASE, 0x00, "AST ALERT_TEST");
        dump_ot_reg(OT_AST_BASE, 0x10, "AST CTRL");

        /* Main bus peripherals */
        printk("--- FLASH_CTRL (0x41000000) ---\n");
        dump_ot_reg(OT_FLASH_CTRL_CORE_BASE, 0x00, "FLASH INTR_STATE");
        dump_ot_reg(OT_FLASH_CTRL_CORE_BASE, 0x10, "FLASH CTRL");
        dump_ot_reg(OT_FLASH_CTRL_CORE_BASE, 0x14, "FLASH STATUS");

        printk("--- AES (0x41100000) ---\n");
        dump_ot_reg(OT_AES_BASE, 0x00, "AES INTR_STATE");
        dump_ot_reg(OT_AES_BASE, 0x10, "AES CTRL_SHADOWED");

        printk("--- HMAC (0x41110000) ---\n");
        dump_ot_reg(OT_HMAC_BASE, 0x00, "HMAC INTR_STATE");

        printk("--- KMAC (0x41120000) ---\n");
        dump_ot_reg(OT_KMAC_BASE, 0x00, "KMAC INTR_STATE");
        dump_ot_reg(OT_KMAC_BASE, 0x14, "KMAC STATUS");

        printk("--- OTBN (0x41130000) ---\n");
        dump_ot_reg(OT_OTBN_BASE, 0x00, "OTBN INTR_STATE");
        dump_ot_reg(OT_OTBN_BASE, 0x14, "OTBN STATUS");

        printk("--- KEYMGR (0x41140000) ---\n");
        dump_ot_reg(OT_KEYMGR_BASE, 0x00, "KEYMGR INTR_STATE");

        printk("--- CSRNG (0x41150000) ---\n");
        dump_ot_reg(OT_CSRNG_BASE, 0x00, "CSRNG INTR_STATE");

        printk("--- ENTROPY_SRC (0x41160000) ---\n");
        dump_ot_reg(OT_ENTROPY_SRC_BASE, 0x00, "ENTROPY INTR_STATE");

        printk("--- EDN0 (0x41170000) ---\n");
        dump_ot_reg(OT_EDN0_BASE, 0x00, "EDN0 INTR_STATE");

        printk("--- EDN1 (0x41180000) ---\n");
        dump_ot_reg(OT_EDN1_BASE, 0x00, "EDN1 INTR_STATE");

        printk("--- SRAM_CTRL_MAIN (0x411C0000) ---\n");
        dump_ot_reg(OT_SRAM_CTRL_MAIN_REGS_BASE, 0x00, "SRAM_MAIN INTR_STATE");

        printk("--- ROM_CTRL (0x411E0000) ---\n");
        dump_ot_reg(OT_ROM_CTRL_REGS_BASE, 0x00, "ROM_CTRL ALERT_TEST");

        printk("--- RV_DM REGS (0x41200000) ---\n");
        dump_ot_reg(OT_RV_DM_REGS_BASE, 0x00, "RV_DM REGS[0]");
        dump_ot_reg(OT_RV_DM_REGS_BASE, 0x04, "RV_DM REGS[1]");

        printk("--- RV_PLIC (0x48000000) ---\n");
        dump_ot_reg(OT_RV_PLIC_BASE, 0x00, "PLIC PRIO0");
        dump_ot_reg(OT_RV_PLIC_BASE, 0x1000, "PLIC EN0");
        dump_ot_reg(OT_RV_PLIC_BASE, 0x2000, "PLIC THRESHOLD0");
        dump_ot_reg(OT_RV_PLIC_BASE, 0x2004, "PLIC CLAIM0");

        /* SRAM snapshot */
        printk("--- SRAM_MAIN RAM (0x10000000) ---\n");
        dump_ot_reg(OT_SRAM_MAIN_RAM_BASE, 0x00, "SRAM[0x000000]");
        dump_ot_reg(OT_SRAM_MAIN_RAM_BASE, 0x04, "SRAM[0x000004]");

        printk("\n");
}

/* ========================================================================
 * Main: periodic CSR dump
 * ======================================================================== */

#define DUMP_INTERVAL_MS  2000u    /* dump every 2 seconds */

int main(void)
{
        int round = 0;

        printk("=======================================================\n");
        printk(" OpenTitan + CoralNPU CSR Dump (Zephyr)\n");
        printk(" CORALNPU_BASE = 0x%08X\n", CORALNPU_BASE_ADDR);
        printk(" Dump interval = %u ms\n", DUMP_INTERVAL_MS);
        printk("=======================================================\n\n");

        while (1) {
                ++round;

                /* ---- OpenTitan Peripheral Registers ---- */
                opentitan_dump_all_csr(round);

                /* ---- CoralNPU CoreCSR Registers ---- */
                coralnpu_dump_all_csr(round);

                printk("===== Round %d complete, sleeping %u ms =====\n\n",
                       round, DUMP_INTERVAL_MS);

                k_msleep(DUMP_INTERVAL_MS);
        }

        return 0;
}
