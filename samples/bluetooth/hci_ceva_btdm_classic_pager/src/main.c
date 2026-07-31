/*
 * Copyright lowRISC contributors (OpenTitan project).
 * SPDX-License-Identifier: Apache-2.0
 *
 * CEVA BTDM BR/EDR pager (direct page initiator) sample.
 *
 * This is the paging side of the two-core BR/EDR vphy bridge: a real CEVA
 * controller driven by Zephyr that directly pages the acceptor core
 * (samples/bluetooth/hci_ceva_btdm_classic_acceptor) at its known BD_ADDR and
 * establishes a BR/EDR ACL link.
 *
 * Inquiry is deliberately skipped (§A3 of the DM/BR-EDR handoff): the random
 * backoff is prohibitively expensive under the ~3400x full-chip sim slowdown, so
 * we page a fixed, known address instead.
 *
 * Target BD_ADDR = co_default_bdaddr = AB:89:67:45:23:01. In bt_addr_t the bytes
 * are stored little-endian, so display AB:89:67:45:23:01 -> val {01,23,45,67,89,AB}.
 *
 * DM-M1 milestone: print "Connected" once the ACL (BR/EDR) link is up.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/addr.h>

/*
 * CLKN phase alignment (porting layer). The pager loads the SAME fixed CLKN
 * epoch as the acceptor before paging, so its page (TX) hop phase matches the
 * acceptor's page-scan (RX) hop phase. See ceva_port_clkn_align() docs.
 */
extern int ceva_port_clkn_align(uint32_t clkn_hs);
extern uint32_t ceva_port_clkn_get(void);

#define DM_M1_CLKN_EPOCH 0u

/* Acceptor identity (BR/EDR public). Display AB:89:67:45:23:01. */
static const bt_addr_t target_addr = {
	.val = { 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB },
};

static struct bt_conn *default_conn;

static void page_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(page_work, page_work_handler);

/*
 * Re-page watchdog interval. The CEVA controller, in this two-core sim, emits a
 * single page burst per HCI_Create_Connection and does not autonomously repeat
 * the page train for the full page timeout the way silicon does (no Connection
 * Complete / Page Timeout event is ever reported, so the host's connected(err)
 * retry never fires either). To still land a page in the acceptor's (now
 * near-continuous) page-scan window, the host re-issues paging periodically:
 * tear down the stuck INITIATING conn and create a fresh one, producing a new
 * page burst each period. With the acceptor scanning ~continuously, a burst has
 * high probability of coinciding within a few retries.
 */
/*
 * Aggressive re-page cadence. Each HCI_Create_Connection yields one page burst;
 * to maximise the chance a burst arrives while the acceptor's periodic page-scan
 * RX window is open, re-page as fast as the create/cancel handshake allows. At
 * ~3400x sim slowdown a larger value would give only a handful of bursts per
 * run; 20 ms keeps the burst train dense without starving the cancel handshake.
 *
 * NOTE (DM-M1 post-mortem, updated 2026-06-30): a 500 ms variant was tried on the
 * theory that the page->FHS->connect handshake was being cancelled too early. It
 * made no difference -- the re-page cadence is NOT the blocker, so this stays at
 * 20 ms. The earlier "FHS header HEC fails 100%" reading was later REFUTED: with
 * the sync-marker geometry + whitening-seed fixes, the FHS header decodes clean
 * (hec_err=0) and the whole payload is recovered; the stall is now isolated to the
 * very last air-bit of the FHS CRC tail, lost inside the opentitan-side vphy_2wire
 * sim shim's frame-vs-air-bit resampling (not this firmware, not the CEVA IP).
 * Full chain: opentitan two_core_bt/REPORT_WHY_BTSIM_FAILS_NEEDS_FPGA_v1.md.
 * Real fix = real FPGA (bit-accurate QSFP28 link). Kept at 20 ms.
 */
#define REPAGE_INTERVAL K_MSEC(20)

static uint32_t page_attempt;

static void page_work_handler(struct k_work *work)
{
	int err;

	/*
	 * If a previous attempt is still outstanding (conn exists, not yet
	 * connected), cancel it so we can issue a fresh page train.
	 *
	 * Ownership rule (to avoid the double-unref/use-after-free that a naive
	 * version hit): bt_conn_disconnect() on an INITIATING BR conn sends
	 * HCI_Create_Connection_Cancel, which makes the host fire connected(err)
	 * — and connected() is what unrefs default_conn and sets it NULL. So here
	 * we must NOT unref after disconnect; the callback already owns teardown.
	 * We just request the cancel and return; the callback re-schedules paging.
	 */
	if (default_conn != NULL) {
		struct bt_conn_info info;

		if (bt_conn_get_info(default_conn, &info) == 0 &&
		    info.state == BT_CONN_STATE_CONNECTED) {
			return; /* already connected */
		}

		err = bt_conn_disconnect(default_conn,
					 BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		printk("Re-page: cancelling stuck page attempt (err %d)\n", err);
		/* connected(err) will unref + re-schedule. Re-arm the watchdog too in
		 * case the cancel produces no callback. */
		k_work_schedule(&page_work, REPAGE_INTERVAL);
		return;
	}

	printk("Paging acceptor AB:89:67:45:23:01 (attempt %u, direct, no inquiry)...\n",
	       ++page_attempt);

	default_conn = bt_conn_create_br(&target_addr, BT_BR_CONN_PARAM_DEFAULT);
	if (default_conn == NULL) {
		printk("bt_conn_create_br returned NULL; retrying\n");
	}

	/* Periodic re-page watchdog: fires a fresh page burst every interval until
	 * connected (the connected() handler cancels this work on success). */
	k_work_schedule(&page_work, REPAGE_INTERVAL);
}

static void connected(struct bt_conn *conn, uint8_t err)
{
	if (err) {
		printk("Connection failed, err 0x%02x %s\n", err, bt_hci_err_to_str(err));
		if (default_conn != NULL) {
			bt_conn_unref(default_conn);
			default_conn = NULL;
		}
		/*
		 * Do NOT schedule re-page here. The periodic watchdog (page_work) is the
		 * single owner of the re-page cadence; scheduling a second one here would
		 * race two work items (one finds default_conn==NULL and creates, the
		 * other then finds it non-NULL and cancels) → cancel/create thrash.
		 * k_work_schedule is idempotent, so the already-armed watchdog will fire.
		 */
		return;
	}

	/* Success: stop the re-page watchdog. */
	k_work_cancel_delayable(&page_work);
	printk("Connected\n");
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	printk("Disconnected, reason 0x%02x %s\n", reason, bt_hci_err_to_str(reason));

	if (default_conn != NULL) {
		bt_conn_unref(default_conn);
		default_conn = NULL;
	}
}

static struct bt_conn_cb conn_callbacks = {
	.connected = connected,
	.disconnected = disconnected,
};

static void bt_ready(int err)
{
	if (err) {
		printk("Bluetooth init failed (err %d)\n", err);
		return;
	}

	printk("Bluetooth initialized\n");

	/*
	 * Align CLKN to the same fixed epoch as the acceptor before paging, so the
	 * page (TX) hop phase matches the acceptor's page-scan (RX) hop phase.
	 */
	printk("CLKN before align: %u\n", ceva_port_clkn_get());
	ceva_port_clkn_align(DM_M1_CLKN_EPOCH);

	/*
	 * Page immediately. The BR/EDR page train runs for the full page timeout,
	 * which comfortably covers any startup skew before the acceptor enters
	 * page scan, so no artificial (sim-time-expensive) pre-page delay is used.
	 */
	k_work_schedule(&page_work, K_NO_WAIT);
}

int main(void)
{
	int err;

	printk("CEVA BTDM BR/EDR pager start...\n");

	bt_conn_cb_register(&conn_callbacks);

	err = bt_enable(bt_ready);
	if (err) {
		printk("Bluetooth init failed (err %d)\n", err);
	}

	return 0;
}
