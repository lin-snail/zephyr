/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * UART loopback + I3C R/W sample for FRDM-MCXA156
 *
 * - UART:  中断驱动 echo —— 收到的字节通过 ringbuf 排队，再原样发回
 * - I3C:   通过 i3c_device_find() 取得控制器已注册的 P3T1755 desc，
 *          周期性写 CONF 寄存器 + 读 TEMP 寄存器并回写（loopback）
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/i3c.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(i3c_uart_sample, LOG_LEVEL_INF);

/* ---------- 设备 ---------- */
#define UART_NODE  DT_CHOSEN(zephyr_console)
#define UART_DEV   DEVICE_DT_GET(UART_NODE)

#define I3C_DEV    DEVICE_DT_GET(DT_NODELABEL(i3c0))

/* P3T1755 板载传感器 (DT 已声明，PID = 0x0236152a0090) */
#define P3T1755_NODE      DT_NODELABEL(p3t1755)
#define P3T1755_PID       0x0236152a0090ULL

#define P3T1755_REG_TEMP  0x00U
#define P3T1755_REG_CONF  0x01U

/* ---------- UART loopback (interrupt + ringbuf) ---------- */
#define UART_RING_SIZE 256
RING_BUF_DECLARE(uart_rb, UART_RING_SIZE);

static void uart_isr_cb(const struct device *uart, void *user_data)
{
	ARG_UNUSED(user_data);

	while (uart_irq_update(uart) && uart_irq_is_pending(uart)) {
		/* RX */
		if (uart_irq_rx_ready(uart)) {
			uint8_t buf[32];
			int n = uart_fifo_read(uart, buf, sizeof(buf));

			if (n > 0) {
				(void)ring_buf_put(&uart_rb, buf, n);
				uart_irq_tx_enable(uart);
			}
		}

		/* TX */
		if (uart_irq_tx_ready(uart)) {
			uint8_t b;
			uint32_t got = ring_buf_get(&uart_rb, &b, 1);

			if (got == 0) {
				uart_irq_tx_disable(uart);
			} else {
				(void)uart_fifo_fill(uart, &b, 1);
			}
		}
	}
}

static int uart_loopback_init(void)
{
	const struct device *uart = UART_DEV;

	if (!device_is_ready(uart)) {
		LOG_ERR("UART device not ready");
		return -ENODEV;
	}

	uart_irq_rx_disable(uart);
	uart_irq_tx_disable(uart);
	uart_irq_callback_user_data_set(uart, uart_isr_cb, NULL);
	uart_irq_rx_enable(uart);

	LOG_INF("UART echo enabled on %s", uart->name);
	return 0;
}

/* ---------- I3C 线程 ---------- */
#define I3C_STACK_SIZE 2048
#define I3C_PRIORITY   7

static struct i3c_device_desc *find_p3t1755(const struct device *i3c)
{
	const struct i3c_device_id id = { .pid = P3T1755_PID };

	return i3c_device_find(i3c, &id);
}

static void i3c_loopback_thread(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	const struct device *i3c = I3C_DEV;

	if (!device_is_ready(i3c)) {
		LOG_ERR("I3C device not ready");
		return;
	}

	/* 控制器初始化时已经做过 DAA 并注册 desc */
	struct i3c_device_desc *target = find_p3t1755(i3c);

	if (target == NULL) {
		LOG_ERR("P3T1755 not found on I3C bus");
		return;
	}

	LOG_INF("P3T1755 desc: dyn_addr=0x%02x static_addr=0x%02x",
		target->dynamic_addr, target->static_addr);

	while (1) {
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
			/* 12-bit 有符号温度位于 [15:4]，0.0625 °C/LSB */
			int16_t raw = (int16_t)(((uint16_t)rx[0] << 8) | rx[1]);

			raw >>= 4;
			int32_t temp_mdeg = (int32_t)raw * 625 / 10;

			LOG_INF("Temp = %d.%03d C  (raw bytes 0x%02x 0x%02x)",
				temp_mdeg / 1000,
				(temp_mdeg < 0 ? -temp_mdeg : temp_mdeg) % 1000,
				rx[0], rx[1]);

			/* loopback echo: 把读到的两个字节再写回设备 */
			ret = i3c_write(target, rx, sizeof(rx));
			if (ret < 0) {
				LOG_WRN("I3C echo write failed: %d", ret);
			}
		} else {
			LOG_ERR("I3C read TEMP failed: %d", ret);
		}

		k_sleep(K_SECONDS(1));
	}
}

K_THREAD_STACK_DEFINE(i3c_stack, I3C_STACK_SIZE);
static struct k_thread i3c_thread_data;

/* ---------- main ---------- */
int main(void)
{
	(void)uart_loopback_init();

	k_thread_create(&i3c_thread_data, i3c_stack,
			K_THREAD_STACK_SIZEOF(i3c_stack),
			i3c_loopback_thread, NULL, NULL, NULL,
			I3C_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&i3c_thread_data, "i3c_loop");

	return 0;
}
