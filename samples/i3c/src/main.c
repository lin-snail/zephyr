/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * MCXA156 + top_fpga 验证测试 (mirror of i3c-slave-design DV UVM testbench)
 *
 * 验证环境：
 *   DUT  = top_fpga (SPI register slave + I2C/I3C slave)
 *   Host = MCXA156
 *     - lpspi0  --> top_fpga SPI slave    (寄存器侧带，CMD: 0x01 写 / 0x02 读 / 0xA5 ID)
 *     - i3c0    --> top_fpga I2C slave    (legacy I2C @ 0x50；mcux_i3c 暴露 i2c_api，
 *                                          所以 app 可以直接用 i2c_write/read 在 i3c0 上)
 *     - i3c0    --> on-board P3T1755      (温度传感器，原 sample 功能保留)
 *     - UART    --> 命令行
 *
 * 测试用例 (与 dv/tests/top_fpga_test_pkg.sv 一一对应)：
 *   '1'  T1: SPI ID 回读       expect {0xA5, 0x3C}
 *   '2'  T2: SPI RO_REGS 环回   write/read RO_BASE+0..3
 *   '3'  T3: I2C 写 -> WO_REGS  写 [regidx=0, data=0x11]，再 SPI 读 WO_BASE+0 应 = 0x11
 *                              另外读 STATUS 检查 osync_done 粘滞位 (bit3) = 1
 *   '4'  T4: I2C 读 -> RO_REGS  先 SPI 写 RO_BASE+0=0xDE，再 I2C 单字节读应 = 0xDE
 *   '5'  T5: smoke 把 T1..T4 串起来跑一遍
 *
 * 其它键：
 *   't'  读 P3T1755 温度
 *   'a'  对 lpspi0 发 0x61 (兼容旧 sample 行为)
 *   '0'  跳过
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/drivers/i3c.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/printk.h>

LOG_MODULE_REGISTER(top_fpga_dv, LOG_LEVEL_INF);

/* ---------------- 设备 ---------------- */
#define UART_NODE  DT_CHOSEN(zephyr_console)
#define UART_DEV   DEVICE_DT_GET(UART_NODE)
#define I3C_DEV    DEVICE_DT_GET(DT_NODELABEL(i3c0))
#define SPI_DEV    DEVICE_DT_GET(DT_NODELABEL(lpspi0))

/* ---- SPI: top_fpga 寄存器侧带 ----
 * DV BFM: CPOL=0, CPHA=0, MSB first, 5MHz。这里用 1MHz 保守一点。
 * top_fpga 一次事务  =  CMD + ADDR_H + ADDR_L + (DATA / pre-fetch + DATA)
 */
static const struct spi_config spi_cfg = {
	.frequency = 1000000U,
	.operation = SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_OP_MODE_MASTER,
	.slave     = 0,
	.cs        = { .gpio = { .port = NULL }, .delay = 0 },
};

/* ---- top_fpga 寄存器映射 (与 dv/tests/top_fpga_test_pkg.sv 保持一致) ---- */
#define ADDR_ID_HI       0x0000U
#define ADDR_ID_LO       0x0001U
#define ADDR_SOFT_RST    0x0002U
#define ADDR_CTRL        0x0010U
#define ADDR_SLV_SA      0x0011U
#define ADDR_STATUS      0x0020U
#define ADDR_STATUS_CLR  0x0021U
#define ADDR_RO_BASE     0x0100U
#define ADDR_WO_BASE     0x0200U
#define ADDR_TOUCH_BASE  0x0300U

#define EXP_ID_HI        0xA5U
#define EXP_ID_LO        0x3CU

#define SPI_CMD_WRITE    0x01U
#define SPI_CMD_READ     0x02U
#define SPI_CMD_ID       0xA5U

/* top_fpga 上的 I2C slave 静态地址 */
#define TOP_FPGA_I2C_ADDR 0x50U

/* P3T1755 (板载) */
#define P3T1755_PID      0x0236152a0090ULL
#define P3T1755_REG_TEMP 0x00U
#define P3T1755_REG_CONF 0x01U

/* ---------------- 设备句柄 (run-time 缓存) ---------------- */
static const struct device *g_uart;
static const struct device *g_spi;
static const struct device *g_i3c;     /* 同时承担 i2c_api 用于驱动 top_fpga I2C 从机 */
static struct i3c_device_desc *g_p3t1755;

/* ---------------- 简易计数 ---------------- */
struct tc_result {
	uint32_t checks;
	uint32_t errors;
};

#define CHECK_EQ(R, NAME, GOT, EXP) do {                                       \
	(R)->checks++;                                                         \
	if ((uint32_t)(GOT) != (uint32_t)(EXP)) {                              \
		(R)->errors++;                                                 \
		LOG_ERR("CHK FAIL %s: got=0x%x exp=0x%x",                      \
			(NAME), (uint32_t)(GOT), (uint32_t)(EXP));             \
	} else {                                                               \
		LOG_INF("CHK OK   %s: 0x%x", (NAME), (uint32_t)(GOT));         \
	}                                                                      \
} while (0)

/* ---------------- SPI BFM (host 侧) ---------------- */
static int spi_xfer(const uint8_t *tx, uint8_t *rx, size_t len)
{
	struct spi_buf tx_b = { .buf = (void *)tx, .len = len };
	struct spi_buf rx_b = { .buf = rx,         .len = len };
	struct spi_buf_set tx_s = { .buffers = &tx_b, .count = 1 };
	struct spi_buf_set rx_s = { .buffers = &rx_b, .count = 1 };

	return spi_transceive(g_spi, &spi_cfg, &tx_s, &rx_s);
}

static int spi_write_reg8(uint16_t addr, uint8_t data)
{
	uint8_t tx[4] = { SPI_CMD_WRITE, (uint8_t)(addr >> 8), (uint8_t)addr, data };
	uint8_t rx[4] = { 0 };

	return spi_xfer(tx, rx, sizeof(tx));
}

static int spi_read_reg8(uint16_t addr, uint8_t *data)
{
	/* CMD READ + ADDR_H + ADDR_L + dummy (pre-fetch) + dummy (取数据) */
	uint8_t tx[5] = { SPI_CMD_READ, (uint8_t)(addr >> 8), (uint8_t)addr, 0x00U, 0x00U };
	uint8_t rx[5] = { 0 };
	int ret = spi_xfer(tx, rx, sizeof(tx));

	if (ret == 0 && data) {
		*data = rx[4];
	}
	return ret;
}

static int spi_read_id(uint8_t *hi, uint8_t *lo)
{
	uint8_t tx[3] = { SPI_CMD_ID, 0x00, 0x00 };
	uint8_t rx[3] = { 0 };
	int ret = spi_xfer(tx, rx, sizeof(tx));

	if (ret == 0) {
		if (hi) { *hi = rx[1]; }
		if (lo) { *lo = rx[2]; }
	}
	return ret;
}

/* ---------------- I2C BFM (host 侧, 走 i3c0 的 i2c_api) ---------------- */
/* DV T3:  START - ADDR+W - REGIDX - DATA - STOP */
static int i2c_fpga_write_regidx(uint8_t regidx, uint8_t data)
{
	uint8_t buf[2] = { regidx, data };

	return i2c_write(g_i3c, buf, sizeof(buf), TOP_FPGA_I2C_ADDR);
}

/* DV T4:  START - ADDR+R - DATA(NACK) - STOP  (slave 返回当前 regidx 指向的 RO[..]) */
static int i2c_fpga_read_byte(uint8_t *data)
{
	return i2c_read(g_i3c, data, 1, TOP_FPGA_I2C_ADDR);
}

/* ---------------- 测试用例 ---------------- */

/* T1: SPI ID readback  (mirrors top_fpga_id_test) */
static int tc_t1_spi_id(struct tc_result *r)
{
	uint8_t hi = 0, lo = 0;
	int ret;

	LOG_INF("--- T1: SPI ID readback ---");
	ret = spi_read_id(&hi, &lo);
	if (ret) {
		LOG_ERR("spi_read_id ret=%d", ret);
		r->errors++;
		return ret;
	}

	CHECK_EQ(r, "ID_HI", hi, EXP_ID_HI);
	CHECK_EQ(r, "ID_LO", lo, EXP_ID_LO);
	return 0;
}

/* T2: SPI RO_REGS loopback  (mirrors top_fpga_spi_loopback_test) */
static int tc_t2_spi_loopback(struct tc_result *r)
{
	const uint8_t pat[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
	uint8_t rd = 0;
	int ret;

	LOG_INF("--- T2: SPI RO_REGS loopback ---");
	ret = spi_write_reg8(ADDR_CTRL, 0x01);
	for (int i = 0; i < 4; i++) {
		ret |= spi_write_reg8(ADDR_RO_BASE + i, pat[i]);
	}
	if (ret) {
		LOG_ERR("spi_write ret=%d", ret);
		r->errors++;
		return ret;
	}

	for (int i = 0; i < 4; i++) {
		char name[8];

		ret = spi_read_reg8(ADDR_RO_BASE + i, &rd);
		if (ret) {
			LOG_ERR("spi_read ret=%d", ret);
			r->errors++;
			return ret;
		}
		(void)snprintk(name, sizeof(name), "RO[%d]", i);
		CHECK_EQ(r, name, rd, pat[i]);
	}
	return 0;
}

/* T3: I2C write -> WO_REGS verified via SPI  (mirrors top_fpga_i2c_write_test) */
static int tc_t3_i2c_write(struct tc_result *r)
{
	uint8_t rd = 0;
	int ret;

	LOG_INF("--- T3: I2C write -> WO_REGS ---");
	ret  = spi_write_reg8(ADDR_CTRL,       0x01);
	ret |= spi_write_reg8(ADDR_STATUS_CLR, 0x1F);
	if (ret) {
		LOG_ERR("spi setup ret=%d", ret);
		r->errors++;
		return ret;
	}

	/* I2C: regidx=0x00, data=0x11 */
	ret = i2c_fpga_write_regidx(0x00U, 0x11U);
	if (ret) {
		LOG_ERR("i2c_write ret=%d (slave 0x%02x 是否在 bus 上?)",
			ret, TOP_FPGA_I2C_ADDR);
		r->errors++;
		return ret;
	}

	/* 等 osync_done 粘滞位上来 (DV: repeat 1000 cycles) */
	k_msleep(2);

	ret = spi_read_reg8(ADDR_STATUS, &rd);
	if (ret == 0) {
		LOG_INF("STATUS = 0x%02x (bit3=osync_done)", rd);
		r->checks++;
		if ((rd & 0x08U) == 0U) {
			r->errors++;
			LOG_ERR("CHK FAIL osync_done sticky=0 (status=0x%02x)", rd);
		}
	}

	ret = spi_read_reg8(ADDR_WO_BASE + 0, &rd);
	if (ret) {
		LOG_ERR("spi_read WO[0] ret=%d", ret);
		r->errors++;
		return ret;
	}
	CHECK_EQ(r, "WO[0]", rd, 0x11U);
	return 0;
}

/* T4: I2C read -> returns RO[0]  (mirrors top_fpga_i2c_read_test) */
static int tc_t4_i2c_read(struct tc_result *r)
{
	uint8_t rd = 0;
	int ret;

	LOG_INF("--- T4: I2C read -> RO_REGS ---");
	ret  = spi_write_reg8(ADDR_CTRL,        0x01);
	ret |= spi_write_reg8(ADDR_RO_BASE + 0, 0xDE);
	ret |= spi_write_reg8(ADDR_STATUS_CLR,  0x1F);
	if (ret) {
		LOG_ERR("spi setup ret=%d", ret);
		r->errors++;
		return ret;
	}

	ret = i2c_fpga_read_byte(&rd);
	if (ret) {
		LOG_ERR("i2c_read ret=%d", ret);
		r->errors++;
		return ret;
	}

	CHECK_EQ(r, "I2C_RD_BYTE", rd, 0xDEU);
	return 0;
}

/* T5: smoke = T1..T4 */
static int tc_t5_smoke(struct tc_result *r)
{
	LOG_INF("=== T5: SMOKE (T1..T4) ===");
	tc_t1_spi_id(r);
	tc_t2_spi_loopback(r);
	tc_t3_i2c_write(r);
	tc_t4_i2c_read(r);
	return 0;
}

/* ---------------- P3T1755 温度 (旧 sample 功能保留) ---------------- */
static void read_p3t1755_temp(void)
{
	uint8_t conf[2] = { P3T1755_REG_CONF, 0x00U };
	uint8_t reg     = P3T1755_REG_TEMP;
	uint8_t rx[2]   = { 0 };
	int ret;
	int16_t raw;
	int32_t temp_mdeg;

	if (!g_p3t1755) {
		LOG_WRN("P3T1755 not present, skip");
		return;
	}

	ret = i3c_write(g_p3t1755, conf, sizeof(conf));
	if (ret < 0) {
		LOG_ERR("I3C write CONF failed: %d", ret);
		return;
	}

	ret = i3c_write_read(g_p3t1755, &reg, 1, rx, sizeof(rx));
	if (ret) {
		LOG_ERR("I3C read TEMP failed: %d", ret);
		return;
	}

	raw = (int16_t)(((uint16_t)rx[0] << 8) | rx[1]);
	raw >>= 4;
	temp_mdeg = (int32_t)raw * 625 / 10;

	LOG_INF("Temp = %d.%03d C  (raw 0x%02x 0x%02x)",
		temp_mdeg / 1000,
		(temp_mdeg < 0 ? -temp_mdeg : temp_mdeg) % 1000,
		rx[0], rx[1]);
}

/* ---------------- 旧 'a' SPI 单字节发送 ---------------- */
static void spi_send_a(void)
{
	uint8_t tx[1] = { 'a' };
	uint8_t rx[1] = { 0 };
	int ret = spi_xfer(tx, rx, 1);

	if (ret) {
		LOG_ERR("SPI 'a' transceive failed: %d", ret);
	} else {
		LOG_INF("SPI tx=0x%02x rx=0x%02x", tx[0], rx[0]);
	}
}

/* ---------------- 报告 ---------------- */
static void report(const char *name, const struct tc_result *r)
{
	if (r->errors == 0) {
		LOG_INF(">>> %s PASSED  (checks=%u)", name, r->checks);
	} else {
		LOG_ERR(">>> %s FAILED  (checks=%u errors=%u)",
			name, r->checks, r->errors);
	}
}

static void print_menu(void)
{
	LOG_INF("=================================================");
	LOG_INF(" MCXA156 + top_fpga DV mirror");
	LOG_INF("   1: T1 SPI ID readback");
	LOG_INF("   2: T2 SPI RO_REGS loopback");
	LOG_INF("   3: T3 I2C write -> WO_REGS");
	LOG_INF("   4: T4 I2C read  -> RO_REGS");
	LOG_INF("   5: T5 smoke (T1..T4)");
	LOG_INF("   t: read P3T1755 temperature");
	LOG_INF("   a: SPI send 'a' (legacy)");
	LOG_INF("   0/h: skip / show this menu");
	LOG_INF("=================================================");
}

/* ---------------- main ---------------- */
int main(void)
{
	const struct i3c_device_id pid = { .pid = P3T1755_PID };

	g_uart = UART_DEV;
	g_spi  = SPI_DEV;
	g_i3c  = I3C_DEV;

	if (!device_is_ready(g_uart)) {
		LOG_ERR("UART not ready");
		return -ENODEV;
	}
	if (!device_is_ready(g_spi)) {
		LOG_ERR("SPI not ready");
		return -ENODEV;
	}
	if (!device_is_ready(g_i3c)) {
		LOG_ERR("I3C not ready");
		return -ENODEV;
	}

	g_p3t1755 = i3c_device_find(g_i3c, &pid);
	if (g_p3t1755) {
		LOG_INF("P3T1755 ready: dyn_addr=0x%02x", g_p3t1755->dynamic_addr);
	} else {
		LOG_WRN("P3T1755 not found (温度测试不可用; FPGA DV 测试不受影响)");
	}

	print_menu();

	while (1) {
		unsigned char ch = 0;
		struct tc_result r;

		while (uart_poll_in(g_uart, &ch) != 0) {
			k_msleep(10);
		}
		uart_poll_out(g_uart, ch);

		memset(&r, 0, sizeof(r));

		switch (ch) {
		case '1':
			tc_t1_spi_id(&r);
			report("T1", &r);
			break;
		case '2':
			tc_t2_spi_loopback(&r);
			report("T2", &r);
			break;
		case '3':
			tc_t3_i2c_write(&r);
			report("T3", &r);
			break;
		case '4':
			tc_t4_i2c_read(&r);
			report("T4", &r);
			break;
		case '5':
			tc_t5_smoke(&r);
			report("T5/SMOKE", &r);
			break;
		case 't':
		case 'T':
			read_p3t1755_temp();
			break;
		case 'a':
			spi_send_a();
			break;
		case 'h':
		case 'H':
		case '?':
			print_menu();
			break;
		case '0':
		case '\r':
		case '\n':
			break;
		default:
			LOG_INF("unknown key '%c' (0x%02x); press 'h' for menu", ch, ch);
			break;
		}
	}

	return 0;
}
