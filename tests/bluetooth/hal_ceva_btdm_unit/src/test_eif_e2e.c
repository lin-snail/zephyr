/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Integration-style test: exercise the full virtual EIF round-trip.
 *
 * This simulates what hci_ceva_btdm.c does for an HCI_Reset round-trip
 * (PORTING_PLAN.md Phase 8 step 2):
 *
 *   driver --(h2c push: H:4 CMD HCI_Reset)--> EIF.read --> "CEVA"
 *   "CEVA" --(EIF.write: H:4 EVT CC HCI_Reset)--> c2h cb --> driver
 *
 * Here "CEVA" is replaced by a tiny in-test responder that asserts what
 * it received and writes back a Command Complete. This is the closest
 * we can get to the real bring-up data path without hardware.
 */

#include <zephyr/ztest.h>
#include <string.h>

#include "ceva_port.h"

/* Stubs (ke.c not linked) */
extern struct k_sem ceva_port_sched_sem;
extern void ceva_port_sched_wake(void);

typedef void (*rwip_eif_callback)(void *, uint8_t);
struct rwip_eif_api {
	void (*read)(uint8_t *, uint32_t, rwip_eif_callback, void *);
	void (*write)(uint8_t *, uint32_t, rwip_eif_callback, void *);
	void (*flow_on)(void);
	bool (*flow_off)(void);
};
const struct rwip_eif_api *rwip_eif_get(uint8_t idx);

/* ------------------------------------------------------------------ */

#define H4_CMD 0x01
#define H4_EVT 0x04

/* HCI_Reset command (H:4): type=01 op=0x0C03 plen=0 */
static const uint8_t reset_cmd[] = { H4_CMD, 0x03, 0x0C, 0x00 };

/* HCI Command Complete for HCI_Reset, status=success (H:4):
 * type=04 evt=0x0E plen=4 num_pkts=1 op=0x0C03 status=00
 */
static const uint8_t reset_cc[] = { H4_EVT, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00 };

/* Captured by the c2h callback (i.e. what the driver would see). */
static uint8_t  driver_rx[32];
static size_t   driver_rx_len;
static unsigned driver_rx_calls;

static void driver_c2h(const uint8_t *data, size_t len, void *ctx)
{
	ARG_UNUSED(ctx);
	zassert_true(driver_rx_len + len <= sizeof(driver_rx),
		     "driver_rx overflow");
	memcpy(&driver_rx[driver_rx_len], data, len);
	driver_rx_len += len;
	driver_rx_calls++;
}

/* "CEVA" side: a single staged read of 4 bytes; once it completes
 * (i.e. the h2c push from the driver fully satisfied it), write the CC
 * back through the EIF -- which lands in driver_c2h above.
 */
static uint8_t  ceva_in[16];
static size_t   ceva_in_len;
static volatile bool ceva_read_done;

static const struct rwip_eif_api *eif;

static void ceva_read_cb(void *arg, uint8_t status)
{
	ARG_UNUSED(arg);
	zassert_equal(status, 0, "ceva read status non-zero");
	ceva_in_len    = 4;
	ceva_read_done = true;

	/* "CEVA" decides this is HCI_Reset and writes back CC. */
	zassert_mem_equal(ceva_in, reset_cmd, sizeof(reset_cmd),
			  "CEVA did not see HCI_Reset bytes");

	eif->write((uint8_t *)reset_cc, sizeof(reset_cc), NULL, NULL);
}

static void *suite_setup(void)
{
	eif = rwip_eif_get(0);
	zassert_not_null(eif, "EIF idx 0 must exist");
	return NULL;
}

static void test_before(void *fixture)
{
	ARG_UNUSED(fixture);
	driver_rx_len = 0;
	driver_rx_calls = 0;
	ceva_in_len = 0;
	ceva_read_done = false;
	memset(driver_rx, 0, sizeof(driver_rx));
	memset(ceva_in,   0, sizeof(ceva_in));
	ceva_port_eif_c2h_register(driver_c2h, NULL);
}

ZTEST(ceva_port_eif_e2e, test_hci_reset_round_trip)
{
	/* "CEVA" arms a 4-byte read that expects the H:4 HCI_Reset frame. */
	eif->read(ceva_in, sizeof(reset_cmd), ceva_read_cb, NULL);
	zassert_false(ceva_read_done,
		      "read must not complete before driver pushes");

	/* Driver pushes the H:4 HCI_Reset bytes -- one push, exact length. */
	int rc = ceva_port_eif_h2c_push((uint8_t *)reset_cmd,
					sizeof(reset_cmd));
	zassert_equal(rc, 0, "h2c_push rc=%d", rc);

	/* CEVA's read cb must have fired synchronously and itself emitted
	 * the CC packet, which our driver_c2h captured.
	 */
	zassert_true(ceva_read_done, "ceva read cb did not run");
	zassert_equal(driver_rx_calls, 1,
		      "expected exactly one c2h callback (got %u)",
		      driver_rx_calls);
	zassert_equal(driver_rx_len, sizeof(reset_cc),
		      "driver got wrong CC length: %zu", driver_rx_len);
	zassert_mem_equal(driver_rx, reset_cc, sizeof(reset_cc),
			  "driver did not receive verbatim CC");
}

ZTEST(ceva_port_eif_e2e, test_h2c_chunked_push_satisfies_single_read)
{
	/* CEVA arms a 4-byte read, driver pushes 1 + 3 bytes. */
	test_before(NULL); /* reset state, also armed via ceva_read_cb */

	eif->read(ceva_in, 4, ceva_read_cb, NULL);

	zassert_equal(ceva_port_eif_h2c_push((uint8_t *)reset_cmd, 1), 0,
		      "first push failed");
	zassert_false(ceva_read_done, "completed too early after 1 byte");

	zassert_equal(ceva_port_eif_h2c_push((uint8_t *)&reset_cmd[1], 3), 0,
		      "second push failed");
	zassert_true(ceva_read_done, "expected completion after 4 bytes total");

	zassert_mem_equal(ceva_in, reset_cmd, 4, "chunked bytes mis-assembled");
}

ZTEST_SUITE(ceva_port_eif_e2e, NULL, suite_setup, test_before, NULL, NULL);
