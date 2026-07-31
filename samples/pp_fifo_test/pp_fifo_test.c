// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// PDM Ping-Pong FIFO -- continuous raw hex dump via UART.

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <stdint.h>

/* Base Addresses */
#define TOP_EARLGREY_PINMUX_AON_BASE_ADDR  0x40460000u
#define TOP_EARLGREY_PDM_BASE_ADDR         0x400F0000u

/* Pinmux register offsets */
#define PINMUX_MIO_PERIPH_INSEL_0_OFFSET   0xf4u
#define PINMUX_MIO_OUTSEL_0_OFFSET         0x2a0u
#define PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET 0x4u
#define PINMUX_MIO_OUTSEL_REGWEN_0_OFFSET  0x114u

#define PINMUX_PERIPH_IN_PDM_DATA0         46u
#define PINMUX_PERIPH_IN_PDM_DATA1         47u
#define PINMUX_PERIPH_IN_PDM_DATA2         48u
#define PINMUX_INSEL_IOC9                  33u
#define PINMUX_INSEL_IOC10                 34u
#define PINMUX_INSEL_IOC11                 35u
#define PINMUX_INSEL_IOC12                 36u
#define PINMUX_MIO_OUT_IOC9                31u
#define PINMUX_OUTSEL_PDM_CLK              53u

/* PDM register offsets */
enum {
    PDM_CTRL_OFFSET        = 0x10,
    PDM_CFG_OFFSET         = 0x14,
    PDM_FIFO_CTRL_OFFSET   = 0x18,
    PDM_STATUS_OFFSET      = 0x1c,
    PDM_PP_STATUS_OFFSET   = 0x28,
    PDM_FIFO0_RDATA_OFFSET = 0x2c,
    PDM_FIFO1_RDATA_OFFSET = 0x30,
};

/* CTRL fields */
enum {
    PDM_CTRL_EN            = 1u << 0,
    PDM_CTRL_CH_SEL_STEREO = 2u << 2,
    PDM_CTRL_OSR_64        = 0u << 4,
    PDM_CTRL_PP_EN         = 1u << 9,
    PDM_CTRL_FIFO0_CLR     = 1u << 10,
    PDM_CTRL_FIFO1_CLR     = 1u << 11,
};

/* PP_STATUS fields */
enum {
    PP_FLAG0 = 1u << 0,
    PP_FLAG1 = 1u << 1,
};

#define PP_FIFO_DEPTH  96

/* MMIO helpers */
static inline void mmio_write32(uint32_t base, uint32_t offset, uint32_t val)
{
    sys_write32(val, (mem_addr_t)(base + offset));
}

static inline uint32_t mmio_read32(uint32_t base, uint32_t offset)
{
    return sys_read32((mem_addr_t)(base + offset));
}

static void pinmux_init(void)
{
    uint32_t base = TOP_EARLGREY_PINMUX_AON_BASE_ADDR;

    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA0 * 4u, 1u);
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA1 * 4u, 1u);
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA2 * 4u, 1u);
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA0 * 4u, PINMUX_INSEL_IOC10);
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA1 * 4u, PINMUX_INSEL_IOC11);
    mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_0_OFFSET
                 + PINMUX_PERIPH_IN_PDM_DATA2 * 4u, PINMUX_INSEL_IOC12);
    mmio_write32(base, PINMUX_MIO_OUTSEL_REGWEN_0_OFFSET
                 + PINMUX_MIO_OUT_IOC9 * 4u, 1u);
    mmio_write32(base, PINMUX_MIO_OUTSEL_0_OFFSET
                 + PINMUX_MIO_OUT_IOC9 * 4u, PINMUX_OUTSEL_PDM_CLK);
}

int main(void)
{
    uint32_t pdm = TOP_EARLGREY_PDM_BASE_ADDR;

    pinmux_init();

    /* Configure PDM: CLK_DIV=7, CIC_SHIFT=16 */
    mmio_write32(pdm, PDM_CFG_OFFSET, (7u) | (16u << 8) | (16u << 13));
    mmio_write32(pdm, PDM_FIFO_CTRL_OFFSET, (4u) | (4u << 8));

    /* Enable ping-pong mode */
    mmio_write32(pdm, PDM_CTRL_OFFSET,
                 PDM_CTRL_FIFO0_CLR | PDM_CTRL_FIFO1_CLR);
    mmio_write32(pdm, PDM_CTRL_OFFSET,
                 PDM_CTRL_EN | PDM_CTRL_CH_SEL_STEREO |
                 PDM_CTRL_OSR_64 | PDM_CTRL_PP_EN |
                 PDM_CTRL_FIFO0_CLR | PDM_CTRL_FIFO1_CLR);

    /* Continuous dump loop */
    while (1) {
        uint32_t status = mmio_read32(pdm, PDM_PP_STATUS_OFFSET);

        /* FIFO0 full -> drain and print */
        if (status & PP_FLAG0) {
            for (uint32_t i = 0; i < PP_FIFO_DEPTH; i++) {
                uint32_t word = mmio_read32(pdm, PDM_FIFO0_RDATA_OFFSET);
                printk("0x%08x\n", word);
            }
        }

        /* FIFO1 full -> drain and print */
        if (status & PP_FLAG1) {
            for (uint32_t i = 0; i < PP_FIFO_DEPTH; i++) {
                uint32_t word = mmio_read32(pdm, PDM_FIFO1_RDATA_OFFSET);
                printk("0x%08x\n", word);
            }
        }

        k_busy_wait(100);
    }

    return 0;
}
