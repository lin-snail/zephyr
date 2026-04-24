/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * UART poll + I3C temperature read + SPI loopback sample for FRDM-MCXA156
 *
 * - UART:  uart_poll_in() 等待字符；uart_poll_out() 回显
 * - I3C:   收到非 '0'/'a' 字符时读一次 P3T1755 温度并通过 LOG 输出
 * - SPI:   收到 'a' 时通过 lpspi0 发送字节 0x61 ('a') 并打印收到的字节
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/i3c.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(i3c_uart_sample, LOG_LEVEL_INF);

/* ---------- 设备 ---------- */
#define UART_NODE  DT_CHOSEN(zephyr_console)
#define UART_DEV   DEVICE_DT_GET(UART_NODE)

#define I3C_DEV    DEVICE_DT_GET(DT_NODELABEL(i3c0))

/* SPI: lpspi0, 硬件 PCS0, mode 0, 1 MHz */
#define SPI_DEV    DEVICE_DT_GET(DT_NODELABEL(lpspi0))
static const struct spi_config spi_cfg = {
	.frequency = 1000000U,
	.operation = SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_OP_MODE_MASTER,
	.slave     = 0,
	.cs        = { .gpio = { .port = NULL }, .delay = 0 },
};

/* P3T1755 板载传感器 PID = 0x0236152a0090 */
#define P3T1755_PID      0x0236152a0090ULL
#define P3T1755_REG_TEMP 0x00U
#define P3T1755_REG_CONF 0x01U

/* ---------- I3C ---------- */

static struct i3c_device_desc *find_p3t1755(const struct device *i3c)
{
	const struct i3c_device_id id = { .pid = P3T1755_PID };

	return i3c_device_find(i3c, &id);
}

/* ---------- main ---------- */
int main(void)
{
	const struct device *uart = UART_DEV;
	const struct device *i3c  = I3C_DEV;
	const struct device *spi  = SPI_DEV;

	if (!device_is_ready(uart)) {
		LOG_ERR("UART not ready");
		return -ENODEV;
	}
	if (!device_is_ready(i3c)) {
		LOG_ERR("I3C not ready");
		return -ENODEV;
	}
	if (!device_is_ready(spi)) {
		LOG_ERR("SPI not ready");
		return -ENODEV;
	}

	struct i3c_device_desc *target = find_p3t1755(i3c);

	if (target == NULL) {
		LOG_ERR("P3T1755 not found on I3C bus");
		return -ENODEV;
	}

	LOG_INF("P3T1755 ready: dyn_addr=0x%02x", target->dynamic_addr);
	LOG_INF("Keys: any=read temp | 'a'=SPI send | '0'=skip");

	while (1) {
		/* 阻塞等待 UART 字符 */
		unsigned char ch = 0;

		while (uart_poll_in(uart, &ch) != 0) {
			k_msleep(10);
		}

		/* echo 回显 */
		uart_poll_out(uart, ch);

		/* '0' 跳过 */
		if (ch == '0') {
			LOG_INF("rx='0', skip");
			continue;
		}

		/* 'a' → SPI 发送 */
		if (ch == 'a') {
			uint8_t tx_buf[1] = { 'a' };
			uint8_t rx_buf[1] = { 0 };
			struct spi_buf tx_spi = { .buf = tx_buf, .len = 1 };
			struct spi_buf rx_spi = { .buf = rx_buf, .len = 1 };
			struct spi_buf_set tx_set = { .buffers = &tx_spi, .count = 1 };
			struct spi_buf_set rx_set = { .buffers = &rx_spi, .count = 1 };

			int ret = spi_transceive(spi, &spi_cfg, &tx_set, &rx_set);

			if (ret == 0) {
				LOG_INF("SPI tx=0x%02x rx=0x%02x", tx_buf[0], rx_buf[0]);
			} else {
				LOG_ERR("SPI transceive failed: %d", ret);
			}
			continue;
		}

		/* 读温度 */
		uint8_t conf[2] = { P3T1755_REG_CONF, 0x00U };
		uint8_t reg     = P3T1755_REG_TEMP;
		uint8_t rx[2]   = { 0 };
		int ret;

		ret = i3c_write(target, conf, sizeof(conf));
		if (ret < 0) {
			LOG_ERR("I3C write CONF failed: %d", ret);
		}

		ret = i3c_write_read(target, &reg, 1, rx, sizeof(rx));
		if (ret == 0) {
			int16_t raw = (int16_t)(((uint16_t)rx[0] << 8) | rx[1]);

			raw >>= 4;
			int32_t temp_mdeg = (int32_t)raw * 625 / 10;

			LOG_INF("rx='%c' -> Temp = %d.%03d C  (raw 0x%02x 0x%02x)",
				ch,
				temp_mdeg / 1000,
				(temp_mdeg < 0 ? -temp_mdeg : temp_mdeg) % 1000,
				rx[0], rx[1]);
		} else {
			LOG_ERR("I3C read TEMP failed: %d", ret);
		}
	}

	return 0;
}
