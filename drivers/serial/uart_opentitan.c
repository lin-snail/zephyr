/*
 * Copyright (c) 2023 by Rivos Inc.
 * Copyright (c) 2024 OpenTitan contributors.
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * OpenTitan UART driver with interrupt support.
 */

#include <zephyr/kernel.h>
#include <zephyr/arch/cpu.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/irq.h>
#include <zephyr/sys/sys_io.h>

/* Register offsets */
#define UART_INTR_STATE_REG_OFFSET      0x00
#define UART_INTR_ENABLE_REG_OFFSET     0x04
#define UART_CTRL_REG_OFFSET            0x10
#define UART_STATUS_REG_OFFSET          0x14
#define UART_RDATA_REG_OFFSET           0x18
#define UART_WDATA_REG_OFFSET           0x1c
#define UART_FIFO_CTRL_REG_OFFSET       0x20
#define UART_FIFO_STATUS_REG_OFFSET     0x24
#define UART_OVRD_REG_OFFSET            0x28
#define UART_TIMEOUT_CTRL_REG_OFFSET    0x30

/* Interrupt register bits */
#define UART_INTR_TX_WATERMARK          BIT(0)
#define UART_INTR_RX_WATERMARK          BIT(1)
#define UART_INTR_TX_DONE               BIT(2)
#define UART_INTR_RX_OVERFLOW           BIT(3)
#define UART_INTR_RX_FRAME_ERR          BIT(4)
#define UART_INTR_RX_BREAK_ERR          BIT(5)
#define UART_INTR_RX_TIMEOUT            BIT(6)
#define UART_INTR_RX_PARITY_ERR         BIT(7)
#define UART_INTR_TX_EMPTY              BIT(8)

#define UART_INTR_TX_MASK ( \
    UART_INTR_TX_WATERMARK | \
    UART_INTR_TX_DONE      | \
    UART_INTR_TX_EMPTY)

#define UART_INTR_RX_MASK ( \
    UART_INTR_RX_WATERMARK  | \
    UART_INTR_RX_OVERFLOW   | \
    UART_INTR_RX_FRAME_ERR  | \
    UART_INTR_RX_BREAK_ERR  | \
    UART_INTR_RX_TIMEOUT    | \
    UART_INTR_RX_PARITY_ERR)

#define UART_INTR_ERR_MASK ( \
    UART_INTR_RX_OVERFLOW   | \
    UART_INTR_RX_FRAME_ERR  | \
    UART_INTR_RX_BREAK_ERR  | \
    UART_INTR_RX_PARITY_ERR)

/* Control register bits */
#define UART_CTRL_TX_BIT                BIT(0)
#define UART_CTRL_RX_BIT                BIT(1)
#define UART_CTRL_NCO_OFFSET            16

/* FIFO control register bits */
#define UART_FIFO_CTRL_RXRST_BIT        BIT(0)
#define UART_FIFO_CTRL_TXRST_BIT        BIT(1)

/* Status register bits */
#define UART_STATUS_TXFULL_BIT          BIT(0)
#define UART_STATUS_RXEMPTY_BIT         BIT(5)

#define DT_DRV_COMPAT lowrisc_opentitan_uart

struct uart_opentitan_config {
    mm_reg_t base;
    uint32_t nco_reg;
    void (*irq_connect)(void);
};

struct uart_opentitan_data {
    uart_irq_callback_user_data_t callback;
    void *user_data;
    uint32_t intr_enable_mask;
    uint32_t pending;
};

static inline uint32_t uart_read(const struct device *dev, uint32_t offset)
{
    const struct uart_opentitan_config *cfg = dev->config;
    return sys_read32(cfg->base + offset);
}

static inline void uart_write(const struct device *dev, uint32_t offset, uint32_t val)
{
    const struct uart_opentitan_config *cfg = dev->config;
    sys_write32(val, cfg->base + offset);
}

static int uart_opentitan_init(const struct device *dev)
{
    const struct uart_opentitan_config *cfg = dev->config;

    uart_write(dev, UART_CTRL_REG_OFFSET, 0u);
    uart_write(dev, UART_FIFO_CTRL_REG_OFFSET,
               UART_FIFO_CTRL_RXRST_BIT | UART_FIFO_CTRL_TXRST_BIT);
    uart_write(dev, UART_OVRD_REG_OFFSET, 0u);
    uart_write(dev, UART_TIMEOUT_CTRL_REG_OFFSET, 0u);
    uart_write(dev, UART_INTR_ENABLE_REG_OFFSET, 0u);
    uart_write(dev, UART_INTR_STATE_REG_OFFSET, 0xffffffffu);

    uart_write(dev, UART_CTRL_REG_OFFSET,
               UART_CTRL_TX_BIT | UART_CTRL_RX_BIT |
               (cfg->nco_reg << UART_CTRL_NCO_OFFSET));

    cfg->irq_connect();
    return 0;
}

static int uart_opentitan_poll_in(const struct device *dev, unsigned char *c)
{
    if (uart_read(dev, UART_STATUS_REG_OFFSET) & UART_STATUS_RXEMPTY_BIT) {
        return -1;
    }
    *c = (unsigned char)uart_read(dev, UART_RDATA_REG_OFFSET);
    return 0;
}

static void uart_opentitan_poll_out(const struct device *dev, unsigned char c)
{
    while (uart_read(dev, UART_STATUS_REG_OFFSET) & UART_STATUS_TXFULL_BIT) {
        ;
    }
    uart_write(dev, UART_WDATA_REG_OFFSET, c);
}

static void uart_opentitan_irq_callback_set(const struct device *dev,
                                            uart_irq_callback_user_data_t cb,
                                            void *user_data)
{
    struct uart_opentitan_data *data = dev->data;
    data->callback = cb;
    data->user_data = user_data;
}

static void uart_opentitan_isr(const struct device *dev)
{
    struct uart_opentitan_data *data = dev->data;
    uint32_t intr_state;

    intr_state = uart_read(dev, UART_INTR_STATE_REG_OFFSET);
    intr_state &= data->intr_enable_mask;

    if (intr_state == 0) {
        return;
    }

    uart_write(dev, UART_INTR_STATE_REG_OFFSET, intr_state);
    data->pending |= intr_state;

    if (data->callback) {
        data->callback(dev, data->user_data);
    }
}

static int uart_opentitan_irq_update(const struct device *dev)
{
    return 1;
}

static int uart_opentitan_irq_tx_ready(const struct device *dev)
{
    struct uart_opentitan_data *data = dev->data;
    return (data->pending & UART_INTR_TX_MASK) ? 1 : 0;
}

static int uart_opentitan_irq_rx_ready(const struct device *dev)
{
    struct uart_opentitan_data *data = dev->data;
    return (data->pending & UART_INTR_RX_MASK) ? 1 : 0;
}

static int uart_opentitan_irq_is_pending(const struct device *dev)
{
    struct uart_opentitan_data *data = dev->data;
    return data->pending ? 1 : 0;
}

static void uart_opentitan_irq_tx_enable(const struct device *dev)
{
    struct uart_opentitan_data *data = dev->data;
    data->pending &= ~UART_INTR_TX_MASK;
    data->intr_enable_mask |= UART_INTR_TX_MASK;
    uart_write(dev, UART_INTR_ENABLE_REG_OFFSET, data->intr_enable_mask);
}

static void uart_opentitan_irq_tx_disable(const struct device *dev)
{
    struct uart_opentitan_data *data = dev->data;
    data->pending &= ~UART_INTR_TX_MASK;
    data->intr_enable_mask &= ~UART_INTR_TX_MASK;
    uart_write(dev, UART_INTR_ENABLE_REG_OFFSET, data->intr_enable_mask);
}

static void uart_opentitan_irq_rx_enable(const struct device *dev)
{
    struct uart_opentitan_data *data = dev->data;
    data->pending &= ~UART_INTR_RX_MASK;
    data->intr_enable_mask |= UART_INTR_RX_MASK;
    uart_write(dev, UART_INTR_ENABLE_REG_OFFSET, data->intr_enable_mask);
}

static void uart_opentitan_irq_rx_disable(const struct device *dev)
{
    struct uart_opentitan_data *data = dev->data;
    data->pending &= ~UART_INTR_RX_MASK;
    data->intr_enable_mask &= ~UART_INTR_RX_MASK;
    uart_write(dev, UART_INTR_ENABLE_REG_OFFSET, data->intr_enable_mask);
}

static void uart_opentitan_irq_err_enable(const struct device *dev)
{
    struct uart_opentitan_data *data = dev->data;
    data->pending &= ~UART_INTR_ERR_MASK;
    data->intr_enable_mask |= UART_INTR_ERR_MASK;
    uart_write(dev, UART_INTR_ENABLE_REG_OFFSET, data->intr_enable_mask);
}

static void uart_opentitan_irq_err_disable(const struct device *dev)
{
    struct uart_opentitan_data *data = dev->data;
    data->pending &= ~UART_INTR_ERR_MASK;
    data->intr_enable_mask &= ~UART_INTR_ERR_MASK;
    uart_write(dev, UART_INTR_ENABLE_REG_OFFSET, data->intr_enable_mask);
}

static int uart_opentitan_fifo_fill(const struct device *dev,
                                    const uint8_t *tx_data, int size)
{
    int i;
    for (i = 0; i < size; i++) {
        if (uart_read(dev, UART_STATUS_REG_OFFSET) & UART_STATUS_TXFULL_BIT) {
            break;
        }
        uart_write(dev, UART_WDATA_REG_OFFSET, tx_data[i]);
    }
    return i;
}

static int uart_opentitan_fifo_read(const struct device *dev,
                                    uint8_t *rx_data, int size)
{
    int i;
    for (i = 0; i < size; i++) {
        if (uart_read(dev, UART_STATUS_REG_OFFSET) & UART_STATUS_RXEMPTY_BIT) {
            break;
        }
        rx_data[i] = (uint8_t)uart_read(dev, UART_RDATA_REG_OFFSET);
    }
    return i;
}

static const struct uart_driver_api uart_opentitan_driver_api = {
    .poll_in          = uart_opentitan_poll_in,
    .poll_out         = uart_opentitan_poll_out,
#ifdef CONFIG_UART_INTERRUPT_DRIVEN
    .irq_callback_set = uart_opentitan_irq_callback_set,
    .irq_tx_enable    = uart_opentitan_irq_tx_enable,
    .irq_tx_disable   = uart_opentitan_irq_tx_disable,
    .irq_rx_enable    = uart_opentitan_irq_rx_enable,
    .irq_rx_disable   = uart_opentitan_irq_rx_disable,
    .irq_err_enable   = uart_opentitan_irq_err_enable,
    .irq_err_disable  = uart_opentitan_irq_err_disable,
    .irq_update       = uart_opentitan_irq_update,
    .irq_tx_ready     = uart_opentitan_irq_tx_ready,
    .irq_rx_ready     = uart_opentitan_irq_rx_ready,
    .irq_tx_complete  = uart_opentitan_irq_tx_ready,
    .irq_is_pending   = uart_opentitan_irq_is_pending,
    .fifo_fill        = uart_opentitan_fifo_fill,
    .fifo_read        = uart_opentitan_fifo_read,
#endif
};

#define NCO_REG(baud, clk) (BIT64(20) * (baud) / (clk))

#define UART_OPENTITAN_IRQ_CONNECT_DECL(n) \
    static void uart_opentitan_irq_connect_##n(void);

#define UART_OPENTITAN_IRQ_CONNECT_FUNC(n) \
    static void uart_opentitan_irq_connect_##n(void) \
    { \
        IRQ_CONNECT(DT_INST_IRQN(n), \
                    DT_INST_IRQ(n, priority), \
                    uart_opentitan_isr, \
                    DEVICE_DT_INST_GET(n), \
                    0); \
        irq_enable(DT_INST_IRQN(n)); \
    }

#define UART_OPENTITAN_INIT(n) \
    UART_OPENTITAN_IRQ_CONNECT_DECL(n) \
    UART_OPENTITAN_IRQ_CONNECT_FUNC(n) \
    \
    static struct uart_opentitan_config uart_opentitan_config_##n = { \
        .base = DT_INST_REG_ADDR(n), \
        .nco_reg = NCO_REG(DT_INST_PROP(n, current_speed), \
                   DT_INST_PROP(n, clock_frequency)), \
        .irq_connect = uart_opentitan_irq_connect_##n, \
    }; \
    \
    static struct uart_opentitan_data uart_opentitan_data_##n; \
    \
    DEVICE_DT_INST_DEFINE(n, \
                uart_opentitan_init, \
                NULL, \
                &uart_opentitan_data_##n, \
                &uart_opentitan_config_##n, \
                PRE_KERNEL_1, \
                CONFIG_SERIAL_INIT_PRIORITY, \
                &uart_opentitan_driver_api);

DT_INST_FOREACH_STATUS_OKAY(UART_OPENTITAN_INIT)
