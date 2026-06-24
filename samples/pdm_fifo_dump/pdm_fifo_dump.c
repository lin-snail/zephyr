// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// PDM FIFO Dump -- Zephyr port for opentitan_earlgrey (FPGA).
//
// Continuously reads bone-mic + air-mic (L/R) FIFO values every 0.5s
// and prints them on a single line via UART.

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <stdint.h>

/* ========================================================================
 * Base Addresses (from hw/top_earlgrey/sw/autogen/top_earlgrey.h)
 * ======================================================================== */
#define TOP_EARLGREY_PINMUX_AON_BASE_ADDR  0x40460000u
#define TOP_EARLGREY_PDM_BASE_ADDR         0x400F0000u

/* ========================================================================
 * Pinmux register offsets (Earlgrey pinmux)
 * ======================================================================== */
#define PINMUX_MIO_PERIPH_INSEL_0_OFFSET   0xf4u
#define PINMUX_MIO_OUTSEL_0_OFFSET         0x2a0u
#define PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET 0x4u
#define PINMUX_MIO_OUTSEL_REGWEN_0_OFFSET  0x114u

/* ========================================================================
 * Pinmux selection constants
 * ======================================================================== */
#define PINMUX_PERIPH_IN_PDM_DATA0         46u
#define PINMUX_PERIPH_IN_PDM_DATA1         47u
#define PINMUX_PERIPH_IN_PDM_DATA2         48u

/* IOC pins (FPGA: IOC10=BC11, IOC11=BB11, IOC12=BD9=骨麦) */
#define PINMUX_INSEL_IOC9                  33u
#define PINMUX_INSEL_IOC10                 34u
#define PINMUX_INSEL_IOC11                 35u
#define PINMUX_INSEL_IOC12                 36u
#define PINMUX_MIO_OUT_IOC9                31u
#define PINMUX_MIO_OUT_IOC10               32u
#define PINMUX_MIO_OUT_IOC11               33u
#define PINMUX_MIO_OUT_IOC12               34u

#define PINMUX_OUTSEL_PDM_CLK              53u

/* ========================================================================
 * PDM register offsets (word-aligned, 32-bit)
 * ======================================================================== */
enum {
    PDM_CTRL_OFFSET        = 0x10,
    PDM_CFG_OFFSET         = 0x14,
    PDM_FIFO_CTRL_OFFSET   = 0x18,
    PDM_STATUS_OFFSET      = 0x1c,
    PDM_RDATA_OFFSET       = 0x20,
    PDM_BONE_RDATA_OFFSET  = 0x24,
};

/* CTRL register fields */
enum {
    PDM_CTRL_EN              = 1u << 0,
    PDM_CTRL_CLR_FIFO        = 1u << 1,
    PDM_CTRL_CH_SEL_STEREO   = 2u << 2,
    PDM_CTRL_OSR_64          = 0u << 4,
    PDM_CTRL_BONE_EN         = 1u << 6,
    PDM_CTRL_BONE_CLR_FIFO   = 1u << 7,
};

/* STATUS register fields */
enum {
    PDM_STATUS_ACTIVE      = 1u << 0,
    PDM_STATUS_BONE_ACTIVE = 1u << 13,
};

static inline uint32_t air_fifo_level(uint32_t status) {
    return (status >> 4) & 0x1FF;
}
static inline uint32_t bone_fifo_level(uint32_t status) {
    return (status >> 16) & 0x1FF;
}

/* ========================================================================
 * Raw MMIO helpers
 * ======================================================================== */
static inline void mmio_write32(uint32_t base, uint32_t offset, uint32_t val)
{
    sys_write32(val, (mem_addr_t)(base + offset));
}

static inline uint32_t mmio_read32(uint32_t base, uint32_t offset)
{
    return sys_read32((mem_addr_t)(base + offset));
}

/* ========================================================================
 * Pinmux configuration via raw MMIO
 *   IOC10 (BC11) -> PDM DATA0 (气麦)
 *   IOC12 (BD9)  -> PDM DATA2 (骨麦)
 *   IOC11 (BB11) -> PDM DATA1 (气麦)
 *   IOC9         -> PDM CLK
 * ======================================================================== */
static void pinmux_init(void)
{
    uint32_t base = TOP_EARLGREY_PINMUX_AON_BASE_ADDR;

    /* Unlock INSEL registers for PDM inputs */
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA0 * 4u, 1u);
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA1 * 4u, 1u);
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA2 * 4u, 1u);

    /* PDM DATA0 (气麦) <- IOC10, PDM DATA1 (气麦) <- IOC11, PDM DATA2 (骨麦) <- IOC12 */
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA0 * 4u, PINMUX_INSEL_IOC10);
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA1 * 4u, PINMUX_INSEL_IOC11);
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA2 * 4u, PINMUX_INSEL_IOC12);

    /* Unlock OUTSEL register for IOC9 (PDM CLK output) */
    mmio_write32(base, PINMUX_MIO_OUTSEL_REGWEN_0_OFFSET
                 + PINMUX_MIO_OUT_IOC9 * 4u, 1u);

    /* Route PDM CLK -> IOC9 */
    mmio_write32(base, PINMUX_MIO_OUTSEL_0_OFFSET
                 + PINMUX_MIO_OUT_IOC9 * 4u, PINMUX_OUTSEL_PDM_CLK);

    printk("PDM pinmux: IOC9=CLK IOC10=air IOC11=air IOC12=bone\n");
}

/* Short NOP spin (~few hundred cycles at most) */
static void spin_cycles(volatile uint32_t n)
{
    for (volatile uint32_t i = 0; i < n; i++) {
        __asm__ volatile("" ::: "memory");
    }
}

int main(void)
{
    uint32_t pdm = TOP_EARLGREY_PDM_BASE_ADDR;

    /* ---- 1. Configure pinmux ---- */
    pinmux_init();

    /* ---- 2. Init PDM ---- */
    const uint32_t kCfgVal = (7u) | (16u << 8) | (16u << 13);
    mmio_write32(pdm, PDM_CFG_OFFSET, kCfgVal);
    printk("  CFG = 0x%08x (CLK_DIV=7, CIC_SHIFT=16)\n", kCfgVal);

    mmio_write32(pdm, PDM_FIFO_CTRL_OFFSET, (4u) | (4u << 8));

    /* ---- 3. Enable PDM ---- */
    uint32_t ctrl_val = PDM_CTRL_EN | PDM_CTRL_CH_SEL_STEREO |
                        PDM_CTRL_OSR_64 | PDM_CTRL_BONE_EN;
    mmio_write32(pdm, PDM_CTRL_OFFSET, ctrl_val);

    uint32_t ctrl = mmio_read32(pdm, PDM_CTRL_OFFSET);
    if (!(ctrl & PDM_CTRL_EN)) {
        printk("ERROR: CTRL.EN not set\n");
    }
    if (!(ctrl & PDM_CTRL_BONE_EN)) {
        printk("ERROR: CTRL.BONE_EN not set\n");
    }
    printk("  PDM enabled (CTRL=0x%08x)\n", ctrl);

    /* ---- 4. Clear FIFOs ---- */
    spin_cycles(10000);
    mmio_write32(pdm, PDM_CTRL_OFFSET,
                 PDM_CTRL_CLR_FIFO | PDM_CTRL_BONE_CLR_FIFO |
                 PDM_CTRL_EN | PDM_CTRL_CH_SEL_STEREO |
                 PDM_CTRL_OSR_64 | PDM_CTRL_BONE_EN);
    printk("  FIFOs cleared, starting continuous capture (0.5s interval)...\n");

    /* ---- 5. Continuous loop: drain FIFOs and print the NEWEST sample ----
     * PDM audio sample rate is in the kHz range, so in 0.5s the FIFOs fill
     * up many times over. A single RDATA read returns the OLDEST sample.
     * To print the NEWEST one we drain the FIFO down to <= 1 entry, then
     * read the last remaining word.
     */
    while (1) {
        k_msleep(500);

        int16_t air_l = 0, air_r = 0, bone = 0;
        uint32_t rdata = 0, brdata = 0;

        /* Drain air-mic FIFO (L/R packed in one 32-bit word) */
        uint32_t status = mmio_read32(pdm, PDM_STATUS_OFFSET);
        while (air_fifo_level(status) > 1) {
            rdata = mmio_read32(pdm, PDM_RDATA_OFFSET);
            status = mmio_read32(pdm, PDM_STATUS_OFFSET);
        }
        if (air_fifo_level(status) == 1) {
            rdata = mmio_read32(pdm, PDM_RDATA_OFFSET);
        }
        air_l = (int16_t)(rdata & 0xFFFF);
        air_r = (int16_t)(rdata >> 16);

        /* Drain bone-mic FIFO (single 16-bit sample per word) */
        status = mmio_read32(pdm, PDM_STATUS_OFFSET);
        while (bone_fifo_level(status) > 1) {
            brdata = mmio_read32(pdm, PDM_BONE_RDATA_OFFSET);
            status = mmio_read32(pdm, PDM_STATUS_OFFSET);
        }
        if (bone_fifo_level(status) == 1) {
            brdata = mmio_read32(pdm, PDM_BONE_RDATA_OFFSET);
        }
        bone = (int16_t)(brdata & 0xFFFF);

        printk("气脉L=%d 气脉R=%d 骨麦=%d (air_raw=0x%08X bone_raw=0x%08X)\n",
               air_l, air_r, bone, rdata, brdata);
    }

    /* unreachable */
    return 0;
}
