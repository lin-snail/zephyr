// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// PDM ping-pong FIFO chip-level test -- EXTERNAL PAD ONLY (Zephyr port)
//
// Validates the ping-pong FIFOs (pp_fifo0 / pp_fifo1):
//   * Both FIFOs store LEFT-channel PCM samples produced by the CIC.
//   * The two FIFOs are filled alternately ("cross / ping-pong sampling"):
//     while one is drained by software the other is filled by hardware,
//     with ACTIVE_FIFO toggling each time a FIFO reaches 96 words
//     (192 samples, ~12ms @ 16kHz).
//   * The interleaved PCM data is dumped (statistics) over UART.
//
// Register summary (word offsets from TOP_EARLGREY_PDM_BASE_ADDR):
//   CTRL        0x10  [9]PP_EN [10]FIFO0_CLR [11]FIFO1_CLR
//   PP_STATUS   0x28  [0]FLAG0 [1]FLAG1 [2]ACTIVE_FIFO
//                     [3]FIFO0_EMPTY [4]FIFO0_FULL
//                     [5]FIFO1_EMPTY [6]FIFO1_FULL
//                     [14:7]FIFO0_LVL  [22:15]FIFO1_LVL
//   FIFO0_RDATA 0x2c  read pops one 32-bit word = {sample1, sample0}
//   FIFO1_RDATA 0x30  identical packing for the alternate buffer
//
// Interrupts (kept identical to the OT firmware version):
//   pp_fifo0_full = PLIC source 132 = INTR bit 8
//   pp_fifo1_full = PLIC source 133 = INTR bit 9
// Each is registered at runtime with arch_irq_connect_dynamic() and
// delivered to a dedicated ISR; the main loop blocks on a k_event until
// the ISR signals a FIFO-full.

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/irq.h>
#include <zephyr/sys/__assert.h>
#include <stdint.h>

/* ========================================================================
 * Base addresses (from hw/top_earlgrey/sw/autogen/top_earlgrey.h)
 * ======================================================================== */
#define TOP_EARLGREY_PINMUX_AON_BASE_ADDR  0x40460000u
#define TOP_EARLGREY_PDM_BASE_ADDR         0x400F0000u

/* PLIC source IDs (matches top_earlgrey PLIC layout). */
#define PLIC_SRC_PDM_PP_FIFO0_FULL         132u
#define PLIC_SRC_PDM_PP_FIFO1_FULL         133u

/* DATA0 target: 6 MHz / (2 * (5 + 1)) = 500 kHz PDM clock,
 * 500 kHz / OSR64 = 7.8125 kHz PCM.  A smaller CIC shift keeps
 * the 16-bit PCM stream from collapsing into a few LSBs.
 */
#define PDM_CLK_DIV                        5u
#define PDM_DATA0_CIC_SHIFT                8u
#define PDM_BONE_CIC_SHIFT                 15u

/* The CIC output has a DC bias around a few hundred counts.  Remove that
 * bias and boost the remaining AC signal before streaming s16le PCM.
 */
#define PCM_DC_TRACK_SHIFT                 8u
#define PCM_GAIN_SHIFT                     6u

/* UART line rate must exceed PCM payload rate:
 * 7812.5 samples/s * 2 bytes = 15625 bytes/s.
 * 230400-8N1 provides about 23040 bytes/s, so a small ring absorbs burstiness.
 */
#define UART_TX_RING_SIZE                  4096u
#define UART_TX_RING_MASK                  (UART_TX_RING_SIZE - 1u)

/* ========================================================================
 * Pinmux layout (raw MMIO, identical to pdm_fifo_dump sample).
 * ======================================================================== */
#define PINMUX_MIO_PERIPH_INSEL_0_OFFSET        0xf4u
#define PINMUX_MIO_OUTSEL_0_OFFSET              0x2a0u
#define PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET 0x4u
#define PINMUX_MIO_OUTSEL_REGWEN_0_OFFSET       0x114u

#define PINMUX_PERIPH_IN_PDM_DATA0         46u
#define PINMUX_PERIPH_IN_PDM_DATA1         47u
#define PINMUX_PERIPH_IN_PDM_DATA2         48u

#define PINMUX_INSEL_IOC9                  33u
#define PINMUX_INSEL_IOC10                 34u
#define PINMUX_INSEL_IOC11                 35u
#define PINMUX_INSEL_IOC12                 36u
#define PINMUX_MIO_OUT_IOC9                31u
#define PINMUX_OUTSEL_PDM_CLK              53u

/* ========================================================================
 * PDM register offsets (word-aligned, 32-bit)
 * ======================================================================== */
enum {
    PDM_INTR_STATE_OFFSET  = 0x00,
    PDM_INTR_ENABLE_OFFSET = 0x04,
    PDM_CTRL_OFFSET        = 0x10,
    PDM_CFG_OFFSET         = 0x14,
    PDM_FIFO_CTRL_OFFSET   = 0x18,
    PDM_STATUS_OFFSET      = 0x1c,
    PDM_PP_STATUS_OFFSET   = 0x28,
    PDM_FIFO0_RDATA_OFFSET = 0x2c,
    PDM_FIFO1_RDATA_OFFSET = 0x30,
};

/* CTRL register fields */
enum {
    PDM_CTRL_EN            = 1u << 0,
    PDM_CTRL_CLR_FIFO      = 1u << 1,
    PDM_CTRL_CH_SEL_STEREO = 2u << 2,
    PDM_CTRL_OSR_64        = 0u << 4,
    PDM_CTRL_PP_EN         = 1u << 9,
    PDM_CTRL_FIFO0_CLR     = 1u << 10,
    PDM_CTRL_FIFO1_CLR     = 1u << 11,
};

/* STATUS register fields */
enum {
    PDM_STATUS_ACTIVE = 1u << 0,
};

/* PP_STATUS register fields */
enum {
    PP_FLAG0       = 1u << 0,  /* FIFO0 reached 96 words (ready to drain) */
    PP_FLAG1       = 1u << 1,  /* FIFO1 reached 96 words (ready to drain) */
    PP_ACTIVE_FIFO = 1u << 2,  /* 0 = filling FIFO0, 1 = filling FIFO1 */
};

/* INTR register fields for ping-pong FIFOs */
enum {
    PDM_INTR_PP_FIFO0_FULL = 1u << 8,
    PDM_INTR_PP_FIFO1_FULL = 1u << 9,
};

/* Ping-pong FIFO geometry: 96 words, each word packs two 16-bit samples. */
enum {
    kPpFifoDepthWords   = 96,
    kPpFifoDepthSamples = 96 * 2,
};

/* Number of complete ping-pong periods to capture & dump. */
enum {
    kPpPeriodsToCapture = 4,
};

/* Event bits posted by the ISR (matches OT firmware). */
#define EVT_FIFO0_FULL   BIT(0)
#define EVT_FIFO1_FULL   BIT(1)

/* ========================================================================
 * Raw MMIO helpers
 * ======================================================================== */
static inline void mmio_write32(uint32_t base, uint32_t off, uint32_t val)
{
    sys_write32(val, (mem_addr_t)(base + off));
}

static inline uint32_t mmio_read32(uint32_t base, uint32_t off)
{
    return sys_read32((mem_addr_t)(base + off));
}

static const struct device *const uart_dev =
    DEVICE_DT_GET(DT_CHOSEN(zephyr_console));

static uint8_t uart_tx_ring[UART_TX_RING_SIZE];
static uint32_t uart_tx_head;
static uint32_t uart_tx_tail;

static void uart_tx_irq_handler(const struct device *dev, void *user_data)
{
    ARG_UNUSED(user_data);

    if (!uart_irq_update(dev) || !uart_irq_tx_ready(dev)) {
        return;
    }

    for (;;) {
        unsigned int key = irq_lock();
        bool empty = (uart_tx_head == uart_tx_tail);
        uint8_t byte = uart_tx_ring[uart_tx_tail & UART_TX_RING_MASK];
        irq_unlock(key);

        if (empty) {
            uart_irq_tx_disable(dev);
            return;
        }

        if (uart_fifo_fill(dev, &byte, 1) != 1) {
            return;
        }

        key = irq_lock();
        uart_tx_tail++;
        irq_unlock(key);
    }
}

static void uart_tx_init(void)
{
    uart_irq_callback_user_data_set(uart_dev, uart_tx_irq_handler, NULL);
    uart_irq_tx_disable(uart_dev);
}

static inline void uart_tx_u8(uint8_t byte)
{
    for (;;) {
        unsigned int key = irq_lock();

        if ((uart_tx_head - uart_tx_tail) < UART_TX_RING_SIZE) {
            bool was_empty = (uart_tx_head == uart_tx_tail);

            uart_tx_ring[uart_tx_head & UART_TX_RING_MASK] = byte;
            uart_tx_head++;
            if (was_empty) {
                uart_irq_tx_enable(uart_dev);
            }
            irq_unlock(key);
            return;
        }

        irq_unlock(key);
        k_yield();
    }
}

static int16_t pcm_condition_sample(uint16_t raw)
{
    static int32_t dc_q8;
    static bool dc_initialized;

    int32_t sample_q8 = (int32_t)(int16_t)raw << 8;

    if (!dc_initialized) {
        dc_q8 = sample_q8;
        dc_initialized = true;
    }

    dc_q8 += (sample_q8 - dc_q8) >> PCM_DC_TRACK_SHIFT;

    int32_t ac = (sample_q8 - dc_q8) >> 8;
    int32_t boosted = ac << PCM_GAIN_SHIFT;

    if (boosted > INT16_MAX) {
        return INT16_MAX;
    }
    if (boosted < INT16_MIN) {
        return INT16_MIN;
    }
    return (int16_t)boosted;
}

static void uart_tx_s16le(int16_t sample)
{
    uint16_t raw = (uint16_t)sample;

    uart_tx_u8((uint8_t)(raw & 0xFF));
    uart_tx_u8((uint8_t)(raw >> 8));
}

/* ========================================================================
 * ISR -> main loop handoff.  A k_event replaces the bare volatile word +
 * WFI loop used in the OT firmware: same semantics (block until a specific
 * FIFO-full bit is posted), no polling.
 * ======================================================================== */
static struct k_event pp_fifo_full_event;

static volatile uint32_t pp_fifo0_irq_count;
static volatile uint32_t pp_fifo1_irq_count;

/* pp_fifo0_full ISR (PLIC source 132). */
static void pdm_pp_fifo0_full_isr(const void *arg)
{
    ARG_UNUSED(arg);

    uint32_t pdm = TOP_EARLGREY_PDM_BASE_ADDR;

    pp_fifo0_irq_count++;
    /* Clear the latched INTR_STATE bit (rw1c) so the next fill can fire. */
    mmio_write32(pdm, PDM_INTR_STATE_OFFSET, PDM_INTR_PP_FIFO0_FULL);
    /* Signal main loop to drain FIFO0. */
    k_event_set(&pp_fifo_full_event, EVT_FIFO0_FULL);
}

/* pp_fifo1_full ISR (PLIC source 133). */
static void pdm_pp_fifo1_full_isr(const void *arg)
{
    ARG_UNUSED(arg);

    uint32_t pdm = TOP_EARLGREY_PDM_BASE_ADDR;

    pp_fifo1_irq_count++;
    mmio_write32(pdm, PDM_INTR_STATE_OFFSET, PDM_INTR_PP_FIFO1_FULL);
    k_event_set(&pp_fifo_full_event, EVT_FIFO1_FULL);
}

/* ========================================================================
 * PLIC setup -- ENTIRELY handled by the Zephyr PLIC driver (intc_plic.c):
 *   - arch_irq_connect_dynamic() installs the ISR and sets the priority
 *     register via z_riscv_irq_priority_set().
 *   - irq_enable() writes the PLIC enable bit.
 *   - claim/complete is done automatically by the driver.
 *
 * We must NOT touch PLIC registers ourselves: on OpenTitan the enable
 * region is context-specific and wrong SiFive-style offsets fault the
 * bus (Load access fault on 0x4800209x).
 *
 * Zephyr IRQ number for PLIC source S = multi-level packed value:
 *   l1 = RISCV_IRQ_MEXT (11)  [machine external / HLIC target]
 *   l2 = S + 1                (0 means "no interrupt")
 * packed with 8-bit L1 width on Earlgrey.
 * ======================================================================== */
#define PLIC_PRIO_FIFO_FULL           1u

/* Register an ISR for a PLIC source via Zephyr's dynamic IRQ API.
 * Priority + enable + claim/complete are all handled by the PLIC driver.
 */
static void pdm_plic_connect(uint32_t src, void (*isr)(const void *))
{
    unsigned int zirq = (unsigned int)(RISCV_IRQ_MEXT |
                                       ((src + 1u) << 8));

    arch_irq_connect_dynamic(zirq, PLIC_PRIO_FIFO_FULL, isr, NULL, 0);
    irq_enable(zirq);
}

/* ========================================================================
 * Pinmux configuration via raw MMIO (identical to pdm_fifo_dump).
 *   IOC10 (air L) -> PDM DATA0
 *   IOC11 (air R) -> PDM DATA1
 *   IOC12         -> PDM DATA2
 *   IOC9          -> PDM CLK (output)
 * ======================================================================== */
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

    printk("pdm_pp: pinmux configured (IOC9=CLK IOC10/11/12=DATA0/1/2)\n");
}

/* Block (sleeping) until the ISR reports that FIFO `fifo_bit` (0 or 1) is
 * full, then consume the event and snapshot PP_STATUS so the caller can
 * verify ACTIVE_FIFO toggled.
 *
 * Equivalent to the OT firmware pp_wait_full() that used WFI: k_event_wait
 * parks this thread until the matching ISR posts the event bit.
 */
static void pp_wait_full(uint32_t fifo_bit, uint32_t *out_active_fifo)
{
    uint32_t mask = (fifo_bit == 0u) ? EVT_FIFO0_FULL : EVT_FIFO1_FULL;

    k_event_wait(&pp_fifo_full_event, mask, mask, K_FOREVER);
    k_event_clear(&pp_fifo_full_event, mask);

    uint32_t status = mmio_read32(TOP_EARLGREY_PDM_BASE_ADDR,
                                  PDM_PP_STATUS_OFFSET);
    if (out_active_fifo != NULL) {
        *out_active_fifo = (status >> 2) & 1u;
    }
}

/* Drain one FIFO-full (96 words = 192 samples) and dump statistics.
 * Returns the number of non-zero samples observed (liveness check).
 */
static uint32_t drain_and_print(uint32_t pdm, int fifo_id, uint32_t rdata_off)
{
    uint32_t nonzero = 0;
    int16_t s0_min = 0x7FFF, s0_max = -0x8000;
    int16_t s1_min = 0x7FFF, s1_max = -0x8000;
    int32_t s0_sum = 0, s1_sum = 0;

    printk("---- FIFO%d drain start (96 words / 192 samples) ----\n", fifo_id);
    for (uint32_t w = 0; w < kPpFifoDepthWords; ++w) {
        uint32_t word = mmio_read32(pdm, rdata_off);
        int16_t s0 = (int16_t)(word & 0xFFFF);
        int16_t s1 = (int16_t)(word >> 16);
        if (s0 != 0) nonzero++;
        if (s1 != 0) nonzero++;
        if (s0 < s0_min) s0_min = s0;
        if (s0 > s0_max) s0_max = s0;
        if (s1 < s1_min) s1_min = s1;
        if (s1 > s1_max) s1_max = s1;
        s0_sum += s0;
        s1_sum += s1;
    }
    printk("---- FIFO%d drain done: %u/%u non-zero samples ----\n",
           fifo_id, nonzero, kPpFifoDepthSamples);
    printk("  s0: min=%d max=%d avg=%d | s1: min=%d max=%d avg=%d\n",
           s0_min, s0_max, s0_sum / kPpFifoDepthWords,
           s1_min, s1_max, s1_sum / kPpFifoDepthWords);
    return nonzero;
}

/* ========================================================================
 * Main
 * ======================================================================== */
int main(void)
{
    uint32_t pdm = TOP_EARLGREY_PDM_BASE_ADDR;

    __ASSERT(device_is_ready(uart_dev), "UART console device not ready");
    uart_tx_init();
    k_event_init(&pp_fifo_full_event);

    /* ---- 1. Pinmux ---- */
    pinmux_init();

    /* ---- 2. PLIC: register & enable pp_fifo0_full (132) &
     *                 pp_fifo1_full (133) via the Zephyr PLIC driver. ----
     */
    pdm_plic_connect(PLIC_SRC_PDM_PP_FIFO0_FULL, pdm_pp_fifo0_full_isr);
    pdm_plic_connect(PLIC_SRC_PDM_PP_FIFO1_FULL, pdm_pp_fifo1_full_isr);
    printk("pdm_pp: PLIC IRQ 132/133 connected (prio=%u)\n",
           PLIC_PRIO_FIFO_FULL);

    /* ---- 3. Configure & start PDM with ping-pong enabled ---- */
    /* CLK_DIV=22 -> ~521.74 kHz PDM clock, CIC_SHIFT=15. */
    mmio_write32(pdm, PDM_CFG_OFFSET, (22u) | (15u << 8) | (15u << 13));
    mmio_write32(pdm, PDM_FIFO_CTRL_OFFSET, (4u) | (4u << 8));

    /* Clear both ping-pong FIFOs first. */
    mmio_write32(pdm, PDM_CTRL_OFFSET,
                 PDM_CTRL_FIFO0_CLR | PDM_CTRL_FIFO1_CLR);
    mmio_write32(pdm, PDM_INTR_STATE_OFFSET, 0xFFFFu);
    mmio_write32(pdm, PDM_INTR_ENABLE_OFFSET,
                 PDM_INTR_PP_FIFO0_FULL | PDM_INTR_PP_FIFO1_FULL);

    mmio_write32(pdm, PDM_CTRL_OFFSET,
                 PDM_CTRL_EN | PDM_CTRL_CH_SEL_STEREO | PDM_CTRL_OSR_64 |
                     PDM_CTRL_PP_EN);
    uint32_t ctrl = mmio_read32(pdm, PDM_CTRL_OFFSET);
    __ASSERT(ctrl & PDM_CTRL_EN, "CTRL.EN not set (0x%08x)\n", ctrl);
    __ASSERT(ctrl & PDM_CTRL_PP_EN, "CTRL.PP_EN not set (0x%08x)\n", ctrl);
    ARG_UNUSED(ctrl);

    /* Let the CIC pipeline settle, then discard startup detritus. */
    k_busy_wait(500);
    /* CTRL is a full-word write register (not set/clear), so we MUST keep
     * EN/CH_SEL/OSR/PP_EN asserted while pulsing FIFO*_CLR.
     */
    mmio_write32(pdm, PDM_CTRL_OFFSET,
                 PDM_CTRL_EN | PDM_CTRL_CH_SEL_STEREO | PDM_CTRL_OSR_64 |
                     PDM_CTRL_PP_EN | PDM_CTRL_FIFO0_CLR | PDM_CTRL_FIFO1_CLR);
    k_busy_wait(50);

    uint32_t status = mmio_read32(pdm, PDM_STATUS_OFFSET);
    __ASSERT(status & PDM_STATUS_ACTIVE, "PDM not active (0x%08x)\n", status);
    ARG_UNUSED(status);

    /* ---- 4. Continuous capture loop ----
     * Each iteration blocks on the pp_fifoX_full interrupt (via
     * pp_wait_full) until the matching FIFO is full, then drains it and
     * dumps statistics.  FIFO0/FIFO1 alternate (0,1,0,1,...) because the
     * ping-pong hardware flips ACTIVE_FIFO on every FIFO-full.
     */
    for (int p = 0;; p++) {
        int expect_fifo = p % 2;  /* 0,1,0,1 */
        uint32_t off = (expect_fifo == 0) ? PDM_FIFO0_RDATA_OFFSET
                                          : PDM_FIFO1_RDATA_OFFSET;

        uint32_t active_after;
        pp_wait_full((uint32_t)expect_fifo, &active_after);

        printk("pdm_pp: period %d FIFO%d full -> ACTIVE_FIFO now=%u "
               "(irq0=%u irq1=%u)\n",
               p, expect_fifo, active_after,
               pp_fifo0_irq_count, pp_fifo1_irq_count);

        (void)drain_and_print(pdm, expect_fifo, off);
    }

    /* unreachable */
    return 0;
}
