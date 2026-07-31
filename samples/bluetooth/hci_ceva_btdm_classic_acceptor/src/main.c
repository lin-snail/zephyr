/*
 * Copyright lowRISC contributors (OpenTitan project).
 * SPDX-License-Identifier: Apache-2.0
 *
 * CEVA BTDM BR/EDR acceptor (page-scan responder) sample.
 *
 * This is the page-scan side of the two-core BR/EDR vphy bridge: a real CEVA
 * controller driven by Zephyr that waits for an incoming ACL connection from the
 * pager core (samples/bluetooth/hci_ceva_btdm_classic_pager).
 *
 * DM-M1 milestone: print "Connected" once the ACL (BR/EDR) link is up.
 *
 * BD_ADDR: the CEVA controller defaults to co_default_bdaddr = AB:89:67:45:23:01
 * (see CEVA_BT5.2 .../modules/common/src/co_utils.c). The pager direct-pages that
 * exact address, so no address provisioning is needed here.
 *
 * Page-scan is forced to a near-continuous, interlaced schedule. The controller
 * default (1.28 s interval, 11.25 ms window) is far too sparse under the ~3400x
 * full-chip sim slowdown — the acceptor would only wake into page scan once or
 * twice across an entire multi-minute run and almost certainly miss the page
 * train. Near-continuous scan maximises the chance of catching the pager.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/byteorder.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/bluetooth/classic/classic.h>

/*
 * CLKN phase alignment (porting layer, modules/hal_ceva_btdm). Pins the BR/EDR
 * native clock so both independently-booted cores share the same page-hopping
 * phase — see ceva_port_clkn_align() docs. Declared extern to avoid pulling the
 * porting private header into the sample.
 */
extern int ceva_port_clkn_align(uint32_t clkn_hs);
extern uint32_t ceva_port_clkn_get(void);

/* Shared, deterministic CLKN epoch both cores load before BR activity. */
#define DM_M1_CLKN_EPOCH 0u

static void connected(struct bt_conn *conn, uint8_t err)
{
	struct bt_conn_info info;

	if (err) {
		printk("Connection failed, err 0x%02x %s\n", err, bt_hci_err_to_str(err));
		return;
	}

	if (bt_conn_get_info(conn, &info) == 0 && info.type != BT_CONN_TYPE_BR) {
		return;
	}

	printk("Connected\n");
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	printk("Disconnected, reason 0x%02x %s\n", reason, bt_hci_err_to_str(reason));
}

static struct bt_conn_cb conn_callbacks = {
	.connected = connected,
	.disconnected = disconnected,
};

/* Near-continuous interlaced page scan (0.625 ms units). */
static void force_aggressive_page_scan(void)
{
	struct bt_hci_cp_write_page_scan_activity *act;
	struct bt_hci_cp_write_page_scan_type *type;
	struct net_buf *buf;
	int err;

	buf = bt_hci_cmd_alloc(K_FOREVER);
	if (buf) {
		act = net_buf_add(buf, sizeof(*act));
		act->interval = sys_cpu_to_le16(0x0012); /* 11.25 ms */
		act->window   = sys_cpu_to_le16(0x0011); /* 10.625 ms (~94% duty) */
		err = bt_hci_cmd_send_sync(BT_HCI_OP_WRITE_PAGE_SCAN_ACTIVITY, buf, NULL);
		printk("Write_Page_Scan_Activity err=%d\n", err);
	}

	buf = bt_hci_cmd_alloc(K_FOREVER);
	if (buf) {
		type = net_buf_add(buf, sizeof(*type));
		type->type = 0x01; /* interlaced scan */
		err = bt_hci_cmd_send_sync(BT_HCI_OP_WRITE_PAGE_SCAN_TYPE, buf, NULL);
		printk("Write_Page_Scan_Type err=%d\n", err);
	}
}

static void bt_ready(int err)
{
	if (err) {
		printk("Bluetooth init failed (err %d)\n", err);
		return;
	}

	printk("Bluetooth initialized\n");

	/*
	 * Align CLKN to a fixed epoch so this core's page-scan hop phase matches the
	 * pager's page hop phase (both call the same align before BR activity). Under
	 * the lockstep-aligned two-core sim the two cores reach here at near-identical
	 * sim ticks, so loading the same CLKN collapses the hop-phase mismatch.
	 */
	printk("CLKN before align: %u\n", ceva_port_clkn_get());
	ceva_port_clkn_align(DM_M1_CLKN_EPOCH);

	/*
	 * Program the aggressive page-scan interval/window BEFORE enabling scan.
	 * Ordering is critical: bt_br_set_connectable() -> HCI_Write_Scan_Enable
	 * makes the CEVA LM call ld_pscan_start() immediately, latching whatever
	 * page_scan_intv is current (default PAGE_SCAN_INTV_DFT=0x0800=1.28 s). Once
	 * page-scan is running, re-issuing Write_Scan_Enable is a no-op (LM guard at
	 * lm_task.c: "if current state != PAGE_SCAN"), so a later activity write does
	 * NOT re-arm the running scan. At ~3400x full-chip sim slowdown a 1.28 s scan
	 * interval puts the first RX window ~72 min wall-clock out (beyond the run),
	 * so radio_rx_en never asserts. Writing the 11.25 ms interval first makes the
	 * very first armed scan use it (~38 s wall-clock to first window).
	 */
	force_aggressive_page_scan();

	err = bt_br_set_connectable(true, NULL);
	if (err) {
		printk("BR/EDR set connectable failed (err %d)\n", err);
		return;
	}

	err = bt_br_set_discoverable(true, false);
	if (err) {
		/* Not fatal for direct page; the pager does not inquire. */
		printk("BR/EDR set discoverable failed (err %d)\n", err);
	}

	printk("BR/EDR acceptor ready: connectable + page-scanning, waiting for page\n");
}

int main(void)
{
	int err;

	printk("CEVA BTDM BR/EDR acceptor start...\n");

	bt_conn_cb_register(&conn_callbacks);

	err = bt_enable(bt_ready);
	if (err) {
		printk("Bluetooth init failed (err %d)\n", err);
	}

	return 0;
}
