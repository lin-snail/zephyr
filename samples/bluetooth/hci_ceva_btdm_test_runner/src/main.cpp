/* SPDX-License-Identifier: Apache-2.0 */

#include <zephyr/arch/cpu.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/util.h>

#include "ceva_test_runner.hpp"

namespace {

constexpr uintptr_t kPinmuxBase = 0x40460000U;
constexpr uintptr_t kUart1RxInselOffset = 0x198U;
constexpr uintptr_t kIoc6OutselOffset = 0x300U;
constexpr uint32_t kInselIoc9 = 33U;
constexpr uint32_t kOutselUart1Tx = 46U;
constexpr bool kProtocolLeader = IS_ENABLED(CONFIG_CEVA_TC_PROTOCOL_LEADER);

void configure_uart1_pinmux()
{
	sys_write32(kInselIoc9, kPinmuxBase + kUart1RxInselOffset);
	sys_write32(kOutselUart1Tx, kPinmuxBase + kIoc6OutselOffset);
}

void configure_master_test_identity()
{
	if (kProtocolLeader) {
		return;
	}
	if (!IS_ENABLED(CONFIG_CEVA_TC_RUN_ALL) ||
	    (CONFIG_CEVA_TC_RUN_GROUP != 2 && CONFIG_CEVA_TC_RUN_GROUP != 3)) {
		return;
	}

	bt_addr_le_t addr = kCevaMasterDirectedAddr;
	int id = bt_id_create(&addr, NULL);

	printk("G%d master static-random identity setup id=%d addr=%s\n",
	       CONFIG_CEVA_TC_RUN_GROUP, id,
	       bt_addr_le_str(&addr));
}

} // namespace

extern "C" int main(void)
{
	const device *uart1 = DEVICE_DT_GET(DT_NODELABEL(uart1));

	configure_uart1_pinmux();
	configure_master_test_identity();
	printk("CEVA dual-role runner starting (%s)\n", kProtocolLeader ? "leader" : "follower");

	int err = bt_enable(NULL);

	if (err) {
		printk("Bluetooth init failed (err %d)\n", err);
		return 0;
	}
	printk("Bluetooth initialized; CEVA dual-role runner\n");

	CevaTestRunner runner(uart1, kProtocolLeader);
	return runner.start();
}
