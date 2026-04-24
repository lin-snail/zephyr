/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * UART poll + I3C temperature read sample for FRDM-MCXA156
 *
 * - UART:  uart_poll_in() 等待字符；uart_poll_out() 回显
 * - I3C:   通过 i3c_device_find() 取得 P3T1755 desc，
 *          收到非 '0' 字符时读一次温度并通过 LOG 输出
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/i3c.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(i3c_uart_sample, LOG_LEVEL_INF);

/* ---------- 设备 ---------- */
#define UART_NODE  DT_CHOSEN(zephyr_console)
#define UART_DEV   DEVICE_DT_GET(UART_NODE)

#define I3C_DEV    DEVICE_DT_GET(DT_NODELABEL(i3c0))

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

	if (!device_is_ready(uart)) {
		LOG_ERR("UART not ready");
		return -ENODEV;
	}
	if (!device_is_ready(i3c)) {
		LOG_ERR("I3C not ready");
		return -ENODEV;
	}

	struct i3c_device_desc *target = find_p3t1755(i3c);

	if (target == NULL) {
		LOG_ERR("P3T1755 not found on I3C bus");
		return -ENODEV;
	}

	LOG_INF("P3T1755 ready: dyn_addr=0x%02x", target->dynamic_addr);
	LOG_INF("Send any key (not '0') to read temperature. '0' to skip.");

	while (1) {
		/* 阻塞等待 UART 字符 */
		unsigned char ch = 0;

		while (uart_poll_in(uart, &ch) != 0) {
			k_msleep(10);
		}

		/* echo 回显 */
		uart_poll_out(uart, ch);

		/* '0' 跳过测温 */
		if (ch == '0') {
			LOG_INF("rx='0', skip");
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
