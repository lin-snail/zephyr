/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Minimal LE peripheral example for the CEVA BTDM HCI bridge.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/hci.h>

static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA(BT_DATA_NAME_COMPLETE,
		CONFIG_BT_DEVICE_NAME, sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

static void bt_ready(int err)
{
	if (err) {
		printk("bt_enable failed: %d\n", err);
		return;
	}

	printk("Bluetooth initialized -- starting advertising\n");

	err = bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, ad, ARRAY_SIZE(ad), NULL, 0);
	if (err) {
		printk("bt_le_adv_start failed: %d\n", err);
		return;
	}
	printk("Advertising as \"%s\"\n", CONFIG_BT_DEVICE_NAME);
}

int main(void)
{
	int err;

	printk("CEVA BTDM HCI bridge sample (board=%s)\n", CONFIG_BOARD);

	err = bt_enable(bt_ready);
	if (err) {
		printk("bt_enable failed (sync): %d\n", err);
		return 0;
	}

	while (1) {
		k_sleep(K_SECONDS(60));
	}
	return 0;
}
