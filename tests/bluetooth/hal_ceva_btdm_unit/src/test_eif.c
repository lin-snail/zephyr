/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Unit tests for the virtual EIF (modules/hal_ceva_btdm/porting/
 * ceva_port_eif.c). Exercises the host->controller and controller->host
 * paths in isolation, with no real CEVA stack underneath.
 */

#include <zephyr/ztest.h>
#include <string.h>

#include "ceva_port.h"

/* The sched semaphore is defined in ceva_port_ke.c which we do NOT link
 * here -- provide a stub so ceva_port_eif.c can resolve it.
 */
struct k_sem ceva_port_sched_sem;
void ceva_port_sched_wake(void) { /* no-op */ }

/* The fake-EIF API exported from ceva_port_eif.c (matching rwip_eif_api). */
typedef void (*rwip_eif_callback)(void *, uint8_t);
struct rwip_eif_api {
	void (*read)(uint8_t *, uint32_t, rwip_eif_callback, void *);
	void (*write)(uint8_t *, uint32_t, rwip_eif_callback, void *);
	void (*flow_on)(void);
	bool (*flow_off)(void);
};
const struct rwip_eif_api *rwip_eif_get(uint8_t idx);

/* ------------------------------------------------------------------ */

static uint8_t  c2h_buf[64];
static size_t   c2h_len;
static unsigned c2h_calls;
static void *   c2h_last_ctx;

static void c2h_cb(const uint8_t *data, size_t len, void *ctx)
{
	zassert_true(c2h_len + len <= sizeof(c2h_buf), "overflow");
	memcpy(&c2h_buf[c2h_len], data, len);
	c2h_len += len;
	c2h_calls++;
	c2h_last_ctx = ctx;
}

static volatile bool   read_done;
static volatile uint8_t read_status;
static void read_cb(void *arg, uint8_t status)
{
	read_done   = true;
	read_status = status;
	*(int *)arg = 0xC0FFEE;
}

static void reset_state(void)
{
	c2h_len      = 0;
	c2h_calls    = 0;
	c2h_last_ctx = NULL;
	read_done    = false;
	read_status  = 0xFF;
	ceva_port_eif_c2h_register(NULL, NULL);
}

/* ------------------------------------------------------------------ */

ZTEST(ceva_port_eif, test_eif_get_returns_valid_for_idx0)
{
	const struct rwip_eif_api *eif = rwip_eif_get(0);

	zassert_not_null(eif, "rwip_eif_get(0) must return non-NULL");
	zassert_not_null(eif->read,  "read fn missing");
	zassert_not_null(eif->write, "write fn missing");
	zassert_is_null(rwip_eif_get(1), "only idx 0 is supported");
}

ZTEST(ceva_port_eif, test_c2h_forwards_to_registered_callback)
{
	reset_state();
	int marker = 42;
	ceva_port_eif_c2h_register(c2h_cb, &marker);

	const struct rwip_eif_api *eif = rwip_eif_get(0);
	uint8_t payload[] = { 0xDE, 0xAD, 0xBE, 0xEF };

	eif->write(payload, sizeof(payload), NULL, NULL);

	zassert_equal(c2h_calls, 1, "exactly one cb call expected");
	zassert_equal(c2h_len, sizeof(payload), "len mismatch");
	zassert_mem_equal(c2h_buf, payload, sizeof(payload), "payload mismatch");
	zassert_equal(c2h_last_ctx, &marker, "ctx not threaded");
}

ZTEST(ceva_port_eif, test_h2c_immediate_when_request_pending)
{
	reset_state();

	const struct rwip_eif_api *eif = rwip_eif_get(0);
	uint8_t dest[8] = {0};
	int     cb_arg  = 0;

	/* Request 4 bytes BEFORE any data arrives. */
	eif->read(dest, 4, read_cb, &cb_arg);
	zassert_false(read_done, "must not complete with empty buffer");

	/* Push 4 bytes -> read should complete synchronously. */
	uint8_t data[] = { 1, 2, 3, 4 };
	int rc = ceva_port_eif_h2c_push(data, sizeof(data));
	zassert_equal(rc, 0, "h2c push rc=%d", rc);

	zassert_true(read_done, "read cb not invoked");
	zassert_equal(read_status, 0, "status non-zero");
	zassert_equal(cb_arg, 0xC0FFEE, "arg not passed");
	zassert_mem_equal(dest, data, 4, "data not copied");
}

ZTEST(ceva_port_eif, test_h2c_buffered_when_no_request)
{
	reset_state();

	const struct rwip_eif_api *eif = rwip_eif_get(0);
	uint8_t data[] = { 0xAA, 0xBB, 0xCC };
	int     rc = ceva_port_eif_h2c_push(data, sizeof(data));
	zassert_equal(rc, 0, "push rc=%d", rc);

	/* Now post a read for those 3 bytes -- should complete from buffer. */
	uint8_t dest[3] = {0};
	int     cb_arg  = 0;
	eif->read(dest, 3, read_cb, &cb_arg);

	zassert_true(read_done, "read cb not invoked from buffered data");
	zassert_mem_equal(dest, data, 3, "buffered data wrong");
}

ZTEST_SUITE(ceva_port_eif, NULL, NULL, NULL, NULL, NULL);
