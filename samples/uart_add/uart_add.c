/*
 * Copyright (c) 2024 OpenTitan contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Zephyr interrupt-driven UART TX test.
 * Sends an endless stream of incrementing uint32 values (little-endian)
 * over UART at 230400 baud, using TX watermark interrupts.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/sys/printk.h>

#define UART_DEVICE_NODE DT_CHOSEN(zephyr_shell_uart)
#define CHUNK_SIZE 32

static const struct device *const uart_dev = DEVICE_DT_GET(UART_DEVICE_NODE);

/* Running 32-bit counter. Stream: 0,1,2,3,... (LE) */
static volatile uint32_t uart_tx_counter;

/* Signalled by ISR when TX FIFO wants more data */
static volatile bool tx_ready;

static void uart_isr(const struct device *dev, void *user_data)
{
    if (!uart_irq_update(dev)) {
        return;
    }

    if (uart_irq_tx_ready(dev)) {
        uart_irq_tx_disable(dev);
        tx_ready = true;
    }
}

int main(void)
{
    uint8_t chunk[CHUNK_SIZE];
    int ret;

    if (!device_is_ready(uart_dev)) {
        printk("UART device not found!\n");
        return 0;
    }

    ret = uart_irq_callback_user_data_set(uart_dev, uart_isr, NULL);
    if (ret < 0) {
        printk("Cannot set UART IRQ callback: %d\n", ret);
        return 0;
    }

    printk("UART continuous TX test started (baud=230400, IRQ)\n");

    while (1) {
        for (size_t i = 0; i < CHUNK_SIZE / 4; i++) {
            uint32_t v = uart_tx_counter++;

            chunk[i * 4 + 0] = (uint8_t)(v & 0xFF);
            chunk[i * 4 + 1] = (uint8_t)((v >> 8) & 0xFF);
            chunk[i * 4 + 2] = (uint8_t)((v >> 16) & 0xFF);
            chunk[i * 4 + 3] = (uint8_t)((v >> 24) & 0xFF);
        }

        int sent = uart_fifo_fill(uart_dev, chunk, CHUNK_SIZE);
        if (sent < CHUNK_SIZE) {
            printk("TX FIFO full, sent %d/%d\n", sent, CHUNK_SIZE);
        }

        uart_irq_tx_enable(uart_dev);

        while (!tx_ready) {
            k_yield();
        }
        tx_ready = false;
    }

    return 0;
}
