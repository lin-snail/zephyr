/* SPDX-License-Identifier: Apache-2.0 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/printk.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/addr.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/uuid.h>

#define BT_UUID_CEVA_AUDIO_DATA_VAL \
	BT_UUID_128_ENCODE(0x8c9bd1a0, 0x7b2d, 0x4f01, 0x8d75, 0x01ceba520001)
#define BT_UUID_CEVA_DATA_NOTIFY_VAL \
	BT_UUID_128_ENCODE(0x8c9bd1a0, 0x7b2d, 0x4f01, 0x8d75, 0x01ceba520002)
#define BT_UUID_CEVA_DATA_WRITE_VAL \
	BT_UUID_128_ENCODE(0x8c9bd1a0, 0x7b2d, 0x4f01, 0x8d75, 0x01ceba520003)

#define DATA_RX_MAX_LEN 64

static const struct bt_uuid_128 audio_data_uuid = BT_UUID_INIT_128(BT_UUID_CEVA_AUDIO_DATA_VAL);
static const struct bt_uuid_128 data_notify_uuid = BT_UUID_INIT_128(BT_UUID_CEVA_DATA_NOTIFY_VAL);
static const struct bt_uuid_128 data_write_uuid = BT_UUID_INIT_128(BT_UUID_CEVA_DATA_WRITE_VAL);

static struct bt_conn *default_conn;
static bool notify_enabled;
static uint8_t data_rx_value[DATA_RX_MAX_LEN + 1];

static void data_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	ARG_UNUSED(attr);

	notify_enabled = (value == BT_GATT_CCC_NOTIFY);
	printk("BLE data notifications %s\n", notify_enabled ? "enabled" : "disabled");
}

static ssize_t write_data(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				  const void *buf, uint16_t len, uint16_t offset,
				  uint8_t flags)
{
	uint16_t copy_len;

	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(flags);

	if (offset != 0U) {
		return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
	}

	copy_len = MIN(len, DATA_RX_MAX_LEN);
	memcpy(data_rx_value, buf, copy_len);
	data_rx_value[copy_len] = '\0';

	printk("BLE data write: %u bytes\n", copy_len);
	return len;
}

BT_GATT_SERVICE_DEFINE(audio_data_svc,
	BT_GATT_PRIMARY_SERVICE(&audio_data_uuid),
	BT_GATT_CHARACTERISTIC(&data_notify_uuid.uuid, BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_NONE, NULL, NULL, NULL),
	BT_GATT_CCC(data_ccc_cfg_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
	BT_GATT_CHARACTERISTIC(&data_write_uuid.uuid,
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
			       BT_GATT_PERM_WRITE, NULL, write_data, NULL),
);

static const struct bt_data ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
	BT_DATA_BYTES(BT_DATA_UUID128_ALL, BT_UUID_CEVA_AUDIO_DATA_VAL),
};

static const struct bt_data sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME,
		sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

static void connected(struct bt_conn *conn, uint8_t err)
{
	if (err != 0U) {
		printk("Connection failed, err 0x%02x %s\n", err, bt_hci_err_to_str(err));
		return;
	}

	printk("Connected\n");
	default_conn = bt_conn_ref(conn);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	printk("Disconnected, reason 0x%02x %s\n", reason, bt_hci_err_to_str(reason));

	if (default_conn != NULL) {
		bt_conn_unref(default_conn);
		default_conn = NULL;
	}

	notify_enabled = false;
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
};

static int start_advertising(void)
{
	int err;

	/* Two-core M1: advertise on a SINGLE primary channel (ch37) at the BLE
	 * minimum connectable interval (20 ms). The vphy bridge is channel-agnostic
	 * and relays every primary-channel burst to the central; with all 3 channels
	 * the central (locked on one RF channel) hears 3 back-to-back bursts per
	 * event and its RX FSM locks onto the wrong-channel ones first, corrupting
	 * the correctly-whitened burst. Pinning to ch37 gives one clean burst per
	 * event, decodable whenever the scanner is on ch37. */
	err = bt_le_adv_start(BT_LE_ADV_PARAM(BT_LE_ADV_OPT_CONN |
					      BT_LE_ADV_OPT_DISABLE_CHAN_38 |
					      BT_LE_ADV_OPT_DISABLE_CHAN_39,
					      0x0020, 0x0020, NULL),
			      ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
	if (err != 0) {
		printk("bt_le_adv_start failed: %d\n", err);
		return err;
	}

	printk("Advertising BLE Audio + data sample as \"%s\"\n", CONFIG_BT_DEVICE_NAME);
	return 0;
}

int main(void)
{
	uint32_t counter = 0U;
	int err;

	printk("CEVA BTDM BLE Audio + data sample (board=%s)\n", CONFIG_BOARD);

	err = bt_enable(NULL);
	if (err != 0) {
		printk("bt_enable failed: %d\n", err);
		return 0;
	}

	printk("Bluetooth initialized; BLE Audio host roles and CEVA ISO over HCI are enabled\n");

	{
		bt_addr_le_t addrs[CONFIG_BT_ID_MAX];
		size_t count = ARRAY_SIZE(addrs);
		char addr[BT_ADDR_LE_STR_LEN];

		bt_id_get(addrs, &count);
		for (size_t i = 0; i < count; i++) {
			bt_addr_le_to_str(&addrs[i], addr, sizeof(addr));
			printk("BLE identity[%u]: %s\n", (unsigned int)i, addr);
		}
	}

	err = start_advertising();
	if (err != 0) {
		return 0;
	}

	while (1) {
		uint8_t payload[8];

		if ((default_conn != NULL) && notify_enabled) {
			sys_put_le32(counter, &payload[0]);
			sys_put_le32(k_uptime_get_32(), &payload[4]);

			err = bt_gatt_notify(default_conn, &audio_data_svc.attrs[2], payload,
					     sizeof(payload));
			if (err != 0) {
				printk("BLE data notify failed: %d\n", err);
			} else {
				/* Two-core M3: positive signal that GATT data left the
				 * peripheral (the success path was previously silent). */
				printk("BLE data notify sent seq=%u\n", counter);
				counter++;
			}
		}

		/* Two-core sim: the full-chip Verilator runs ~3400x slower than real
		 * time, so K_SECONDS(1) between notifies is ~57min wall-clock. Use a
		 * short period so the first notification fires promptly after the
		 * central subscribes (M3 proof), without flooding the link. */
		k_sleep(K_MSEC(20));
	}

	return 0;
}
