/*
 * Copyright (c) 2024 OpenTitan contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Zephyr version: UART continuous TX test (interrupt-driven).
 * Sends an endless stream of incrementing int8 values (raw bytes, no text)
 * over UART at 230400 baud, using TX watermark + TX-empty interrupts.
 *
 * Two TX interrupt sources, both handled inside the ISR:
 *   - TX_WATERMARK (FIFO <= 16 bytes left)  -> push 16 bytes (original logic)
 *   - TX_EMPTY     (FIFO completely empty)  -> fill FIFO full (32 bytes)
 * Both are part of UART_INTR_TX_MASK in the OpenTitan UART driver, so a single
 * uart_irq_tx_enable() arms them; the ISR distinguishes them by reading the
 * raw INTR_STATE register.
 *
 * Original OpenTitan functionality preserved:
 *   - CHUNK_SIZE = 16 bytes per TX round (watermark path)
 *   - TX watermark = 16 bytes (FIFO depth 32, so 16 free bytes available)
 *   - Baud rate 230400, 8N1, no flow control
 *   - int8 counter endless 0,1,2,... (wraps -128..127)
 *   - Uses cpu idle (WFI) between rounds
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/irq.h>

/* ── UART selection ──────────────────────────────────────────── */
#define UART_DEVICE_NODE DT_CHOSEN(zephyr_shell_uart)

/* ── Constants ────────────────────────────────────────────────── */
#define CHUNK_SIZE      16   /* 16 x int8 per TX_WATERMARK round */
#define FIFO_DEPTH      32   /* OpenTitan UART TX FIFO depth */
#define TX_WATERMARK    16   /* TX FIFO watermark in bytes */

/* ── UART registers (from OpenTitan IP spec / driver) ────────── */
#define UART_INTR_STATE_REG_OFFSET       0x00
#define UART_FIFO_CTRL_REG_OFFSET        0x20
#define UART_FIFO_CTRL_TXILVL_OFFSET     5

#define UART_INTR_TX_WATERMARK           BIT(0)
#define UART_INTR_TX_EMPTY               BIT(8)

/* TXILVL encodings: 0=1B, 1=2B, 2=4B, 3=8B, 4=16B, 5=32B, 6=63B, 7=64B */
#define TXILVL_16_BYTES  4

static const struct device *const uart_dev = DEVICE_DT_GET(UART_DEVICE_NODE);

/* ── Global state ────────────────────────────────────────────── */
static volatile int8_t uart_tx_counter;   /* endless int8 counter (wraps -128..127) */

/* ── Helper: TX FIFO free bytes from FIFO_STATUS register ───── */
static inline mm_reg_t uart_base(void)
{
    return DT_REG_ADDR(DT_CHOSEN(zephyr_shell_uart));
}

/* ── Helper: fill N counter bytes into TX FIFO ──────────────── */
static inline void push_chunk(const struct device *dev, size_t n)
{
    uint8_t buf[FIFO_DEPTH];

    for (size_t i = 0; i < n; i++) {
        buf[i] = (uint8_t)uart_tx_counter++;
    }
    (void)uart_fifo_fill(dev, buf, (int)n);
}

/* ── ISR callback ────────────────────────────────────────────── */
static void uart_isr(const struct device *dev, void *user_data)
{
    uint32_t intr_state;

    if (!uart_irq_update(dev)) {
        return;
    }

    /* Read raw interrupt state to distinguish TX_EMPTY from TX_WATERMARK
     * (the Zephyr API lumps both into uart_irq_tx_ready()).
     */
    intr_state = sys_read32(uart_base() + UART_INTR_STATE_REG_OFFSET);
    intr_state &= (UART_INTR_TX_WATERMARK | UART_INTR_TX_EMPTY);
    if (intr_state == 0) {
        return;
    }

    if (intr_state & UART_INTR_TX_EMPTY) {
        /* FIFO completely empty -> fill it full (32 bytes). */
        push_chunk(dev, FIFO_DEPTH);
    } else {
        /* TX_WATERMARK -> top up with one 16-byte chunk (original behaviour). */
        push_chunk(dev, CHUNK_SIZE);
    }
}

/* ── Helper: set TX watermark level via raw register ────────── */
static void uart_set_tx_watermark(const struct device *dev, int level)
{
    uint32_t val = sys_read32(uart_base() + UART_FIFO_CTRL_REG_OFFSET);

    val &= ~(0x7 << UART_FIFO_CTRL_TXILVL_OFFSET);
    val |= (level << UART_FIFO_CTRL_TXILVL_OFFSET);
    sys_write32(val, uart_base() + UART_FIFO_CTRL_REG_OFFSET);
}

/* ── Main ────────────────────────────────────────────────────── */
int main(void)
{
    int ret;

    if (!device_is_ready(uart_dev)) {
        printk("UART device not found!\n");
        return 0;
    }

    /* Set TX watermark to 16 bytes (hardware register) */
    uart_set_tx_watermark(uart_dev, TXILVL_16_BYTES);

    /* Register ISR callback */
    ret = uart_irq_callback_user_data_set(uart_dev, uart_isr, NULL);
    if (ret < 0) {
        printk("Cannot set UART IRQ callback: %d\n", ret);
        return 0;
    }

    printk("UART TX test started (baud=230400, int8, IRQ-driven, "
           "TX_WATERMARK+TX_EMPTY)\n");

    /* Enable TX interrupt: arms both TX_WATERMARK and TX_EMPTY (driver groups
     * them under UART_INTR_TX_MASK). Everything is handled in the ISR.
     */
    uart_irq_tx_enable(uart_dev);

    while (1) {
        k_cpu_idle();   /* WFI, woken by each TX watermark / empty IRQ */
    }

    return 0;
}
