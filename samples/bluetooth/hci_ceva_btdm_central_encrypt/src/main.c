/*
 * Copyright lowRISC contributors (OpenTitan project).
 * SPDX-License-Identifier: Apache-2.0
 *
 * CEVA BTDM central + GATT client sample.
 *
 * Scans for the CEVA BLE Audio peripheral (OT-CEVA-BLE-AUD, public address
 * AB:89:67:45:23:01), connects, discovers its custom service, subscribes to the
 * notify characteristic and periodically writes the write characteristic. This
 * is the central endpoint for the two-core vphy bridge: a real CEVA controller
 * driven by Zephyr acting as central against the peripheral CEVA controller.
 *
 * Pairs with samples/bluetooth/hci_ceva_btdm_ble_audio_data (the peripheral).
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/byteorder.h>

#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/hci.h>

/* Custom service/characteristic UUIDs — must match the peripheral sample. */
#define BT_UUID_CEVA_AUDIO_DATA_VAL \
	BT_UUID_128_ENCODE(0x8c9bd1a0, 0x7b2d, 0x4f01, 0x8d75, 0x01ceba520001)
#define BT_UUID_CEVA_DATA_NOTIFY_VAL \
	BT_UUID_128_ENCODE(0x8c9bd1a0, 0x7b2d, 0x4f01, 0x8d75, 0x01ceba520002)
#define BT_UUID_CEVA_DATA_WRITE_VAL \
	BT_UUID_128_ENCODE(0x8c9bd1a0, 0x7b2d, 0x4f01, 0x8d75, 0x01ceba520003)

static struct bt_uuid_128 uuid_svc    = BT_UUID_INIT_128(BT_UUID_CEVA_AUDIO_DATA_VAL);
static struct bt_uuid_128 uuid_notify = BT_UUID_INIT_128(BT_UUID_CEVA_DATA_NOTIFY_VAL);
static struct bt_uuid_128 uuid_write  = BT_UUID_INIT_128(BT_UUID_CEVA_DATA_WRITE_VAL);
static struct bt_uuid_16  uuid_ccc    = BT_UUID_INIT_16(BT_UUID_GATT_CCC_VAL);

/* Target peripheral identity (public). Display AB:89:67:45:23:01 -> LE val. */
static const bt_addr_le_t target_addr = {
	.type = BT_ADDR_LE_PUBLIC,
	.a = { .val = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB } },
};

static struct bt_conn *central_conn;
static struct bt_gatt_discover_params discover_params;
static struct bt_gatt_subscribe_params subscribe_params;
static uint16_t write_value_handle;
static struct k_work_delayable write_work;
static uint32_t write_seq;
static bool discovery_started;

static void start_scan(void);
static uint8_t discover_func(struct bt_conn *conn,
			     const struct bt_gatt_attr *attr,
			     struct bt_gatt_discover_params *params);

static void start_discovery(struct bt_conn *conn)
{
	int err;

	if (discovery_started) {
		return;
	}

	discovery_started = true;
	memset(&discover_params, 0, sizeof(discover_params));
	memset(&subscribe_params, 0, sizeof(subscribe_params));

	discover_params.uuid = &uuid_svc.uuid;
	discover_params.func = discover_func;
	discover_params.start_handle = 0x0001;
	discover_params.end_handle = 0xffff;
	discover_params.type = BT_GATT_DISCOVER_PRIMARY;
	err = bt_gatt_discover(conn, &discover_params);
	if (err) {
		printk("[DISCOVER] primary service discover failed (err %d)\n", err);
	}
}

/* Periodic write of an incrementing 4-byte sequence to the write characteristic. */
static void write_work_handler(struct k_work *work)
{
	if (!central_conn || !write_value_handle) {
		return;
	}

	uint32_t v = sys_cpu_to_le32(write_seq);
	int err = bt_gatt_write_without_response(central_conn, write_value_handle,
						 &v, sizeof(v), false);
	printk("[WRITE] seq=%u err=%d\n", write_seq, err);
	write_seq++;
	k_work_schedule(&write_work, K_SECONDS(3));
}

static void start_write(void)
{
	printk("[GATT] write char handle=%u; starting periodic writes\n",
	       write_value_handle);
	k_work_init_delayable(&write_work, write_work_handler);
	k_work_schedule(&write_work, K_SECONDS(1));
}

static uint8_t notify_func(struct bt_conn *conn,
			   struct bt_gatt_subscribe_params *params,
			   const void *data, uint16_t length)
{
	if (!data) {
		printk("[NOTIFY] unsubscribed\n");
		params->value_handle = 0U;
		return BT_GATT_ITER_STOP;
	}

	printk("[NOTIFY] %u bytes from handle %u\n", length, params->value_handle);
	return BT_GATT_ITER_CONTINUE;
}

/*
 * Chained discovery:
 *   PRIMARY(svc) -> CHARACTERISTIC(notify) -> DESCRIPTOR(CCC) -> subscribe
 *               -> CHARACTERISTIC(write)   -> start periodic write
 */
static uint8_t discover_func(struct bt_conn *conn,
			     const struct bt_gatt_attr *attr,
			     struct bt_gatt_discover_params *params)
{
	int err;

	if (!attr) {
		printk("[DISCOVER] complete (no more attrs)\n");
		return BT_GATT_ITER_STOP;
	}

	if (!bt_uuid_cmp(discover_params.uuid, &uuid_svc.uuid)) {
		printk("[DISCOVER] primary service found, handle %u\n", attr->handle);
		discover_params.uuid = &uuid_notify.uuid;
		discover_params.start_handle = attr->handle + 1;
		discover_params.type = BT_GATT_DISCOVER_CHARACTERISTIC;
		err = bt_gatt_discover(conn, &discover_params);
		if (err) {
			printk("[DISCOVER] notify char discover failed (err %d)\n", err);
		}
	} else if (!bt_uuid_cmp(discover_params.uuid, &uuid_notify.uuid)) {
		printk("[DISCOVER] notify char found\n");
		subscribe_params.value_handle = bt_gatt_attr_value_handle(attr);
		discover_params.uuid = &uuid_ccc.uuid;
		discover_params.start_handle = attr->handle + 2;
		discover_params.type = BT_GATT_DISCOVER_DESCRIPTOR;
		err = bt_gatt_discover(conn, &discover_params);
		if (err) {
			printk("[DISCOVER] CCC discover failed (err %d)\n", err);
		}
	} else if (!bt_uuid_cmp(discover_params.uuid, &uuid_ccc.uuid)) {
		subscribe_params.notify = notify_func;
		subscribe_params.value = BT_GATT_CCC_NOTIFY;
		subscribe_params.ccc_handle = attr->handle;
		err = bt_gatt_subscribe(conn, &subscribe_params);
		printk("[SUBSCRIBE] notify err=%d (value_handle=%u ccc_handle=%u)\n",
		       err, subscribe_params.value_handle, subscribe_params.ccc_handle);

		/* Now find the write characteristic. */
		discover_params.uuid = &uuid_write.uuid;
		discover_params.start_handle = 0x0001;
		discover_params.type = BT_GATT_DISCOVER_CHARACTERISTIC;
		err = bt_gatt_discover(conn, &discover_params);
		if (err) {
			printk("[DISCOVER] write char discover failed (err %d)\n", err);
		}
	} else if (!bt_uuid_cmp(discover_params.uuid, &uuid_write.uuid)) {
		write_value_handle = bt_gatt_attr_value_handle(attr);
		start_write();
	}

	return BT_GATT_ITER_STOP;
}

static void device_found(const bt_addr_le_t *addr, int8_t rssi, uint8_t type,
			 struct net_buf_simple *ad)
{
	char s[BT_ADDR_LE_STR_LEN];
	int err;

	if (central_conn) {
		return;
	}

	/* Match the target peripheral by ADDRESS, not RSSI (sim RSSI is unreliable). */
	if (bt_addr_le_cmp(addr, &target_addr) != 0) {
		return;
	}

	/* Only connectable advertising. */
	if (type != BT_GAP_ADV_TYPE_ADV_IND &&
	    type != BT_GAP_ADV_TYPE_ADV_DIRECT_IND) {
		return;
	}

	bt_addr_le_to_str(addr, s, sizeof(s));
	printk("Device found: %s (type %u, RSSI %d) -> connecting\n", s, type, rssi);

	if (bt_le_scan_stop()) {
		return;
	}

	/* Two-core sim: the full-chip Verilator runs ~3400x slower than real time,
	 * so every connection event costs minutes of wall-clock. GATT discovery +
	 * subscribe needs ~12-15 ATT round-trips, so we MUST minimise the connection
	 * interval to keep M3 within a tractable wall-clock budget. Use the BLE
	 * minimum 7.5ms interval (0x0006) with zero peripheral latency so events
	 * happen as densely as the spec allows; supervision timeout 4s (0x190).
	 * (BT_LE_CONN_PARAM_DEFAULT = 30-50ms + default latency was the bottleneck:
	 * 1hr grace only passed ~5 ACL packets.) */
	static const struct bt_le_conn_param fast_conn_param = {
		.interval_min = 0x0006, /* 7.5 ms */
		.interval_max = 0x0006, /* 7.5 ms */
		.latency = 0,
		.timeout = 0x0190,      /* 4 s */
	};
	err = bt_conn_le_create(addr, BT_CONN_LE_CREATE_CONN,
				&fast_conn_param, &central_conn);
	if (err) {
		printk("Create conn failed (err %d)\n", err);
		start_scan();
	}
}

static void start_scan(void)
{
	/* Two-core M1: continuous active scan (window == interval) so the scanner is
	 * always listening on its current channel and decodes the matching channel's
	 * burst on the first advertising event — no probabilistic duty-cycle gap. */
	int err = bt_le_scan_start(
		BT_LE_SCAN_PARAM(BT_LE_SCAN_TYPE_ACTIVE,
				 BT_LE_SCAN_OPT_FILTER_DUPLICATE,
				 0x0010, 0x0010),
		device_found);

	printk("Scanning %s (err %d)\n", err ? "FAILED" : "started", err);
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	char s[BT_ADDR_LE_STR_LEN];

	bt_addr_le_to_str(bt_conn_get_dst(conn), s, sizeof(s));

	if (err) {
		printk("Failed to connect to %s (err 0x%02x)\n", s, err);
		bt_conn_unref(central_conn);
		central_conn = NULL;
		start_scan();
		return;
	}

	printk("Connected: %s\n", s);
	discovery_started = false;

	/* encrypt_connect: raise the link to LE security level 2 (encryption via SMP
	 * pairing). The security_changed() callback prints "Security changed: level N"
	 * when the link actually reaches that level — that UART line is the PASS
	 * criterion for this testcase. GATT discovery starts only after that callback
	 * reports L2, so GATT M3 evidence cannot race ahead of encryption. */
	int sec_err = bt_conn_set_security(conn, BT_SECURITY_L2);
	printk("[ENCRYPT] set_security(L2) err=%d\n", sec_err);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	printk("Disconnected (reason 0x%02x)\n", reason);

	k_work_cancel_delayable(&write_work);
	write_value_handle = 0U;
	discovery_started = false;
	subscribe_params.value_handle = 0U;
	subscribe_params.ccc_handle = 0U;

	if (central_conn) {
		bt_conn_unref(central_conn);
		central_conn = NULL;
	}

	start_scan();
}

/* encrypt_connect: fired by the host when the link security level changes
 * (incl. when SMP pairing/encryption completes). Prints the level, which is the
 * PASS criterion ("Security changed: level 2" = encrypted link established). */
static void security_changed(struct bt_conn *conn, bt_security_t level,
			     enum bt_security_err err)
{
	if (err) {
		printk("[ENCRYPT] security FAILED level %u err %d\n", level, err);
		return;
	}

	printk("Security changed: level %u\n", level);

	if (level >= BT_SECURITY_L2) {
		start_discovery(conn);
	}
}

static void pairing_complete(struct bt_conn *conn, bool bonded)
{
	printk("[ENCRYPT] pairing_complete bonded=%u\n", bonded);
}

static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
	printk("[ENCRYPT] pairing_failed reason=%d\n", reason);
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
	.security_changed = security_changed,
};

static struct bt_conn_auth_info_cb auth_info_callbacks = {
	.pairing_complete = pairing_complete,
	.pairing_failed = pairing_failed,
};

int main(void)
{
	int err = bt_enable(NULL);

	if (err) {
		printk("Bluetooth init failed (err %d)\n", err);
		return 0;
	}

	printk("Bluetooth initialized; CEVA central + GATT client\n");

	err = bt_conn_auth_info_cb_register(&auth_info_callbacks);
	printk("[ENCRYPT] auth_info_cb_register err=%d\n", err);

	start_scan();
	return 0;
}
