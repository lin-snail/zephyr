/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * M4 prep: end-to-end ISO frame round-trip through the virtual EIF.
 *
 * Same shape as test_eif_e2e.c (HCI_Reset CMD/CC), but for H:4 ISO
 * frames (type 0x05, 4-byte header with a 14-bit little-endian length).
 * Two purposes:
 *
 *   1. Prove the EIF byte path is frame-type agnostic — i.e. routing
 *      ISO PDUs over the same hci_ceva_btdm <-> ceva_port_eif <->
 *      vendor h4tl/hci_data_path pipeline works for arbitrary payload
 *      sizes including the LE Audio max SDU (155 octets octets unicast
 *      / 251 broadcast). No vendor ISO autogen header is needed for
 *      this layer — the data path is byte-stream H:4.
 *
 *   2. Catch regressions in the H:4 ISO header decode (14-bit len mask)
 *      should ceva_port_eif ever introduce per-frame-type framing.
 *
 * What this does NOT test (and cannot, until §15 #1 unblocks vendor
 * `_reg_em_iso_*.h`): the controller's LL ISO scheduling, EM
 * descriptor placement, BIS encryption, or air-time framing. Those
 * live in `ip/ble/iso/lli` + `ip/ble/iso/lld` and execute on real
 * silicon with the vendor controller linked.
 */

#include <zephyr/ztest.h>
#include <zephyr/sys/byteorder.h>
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

#define H4_ISO 0x05

/* Build an ISO data packet payload of `len` bytes and prepend H:4 ISO
 * header. Returns total bytes written into `out` (4 + len).
 */
static size_t build_iso_frame(uint8_t *out, size_t cap, uint16_t handle,
			      const uint8_t *payload, uint16_t len)
{
	zassert_true(len <= 0x3FFF, "ISO len exceeds 14-bit field");
	zassert_true(cap >= 5u + len, "build buffer too small");
	out[0] = H4_ISO;
	sys_put_le16(handle & 0x0FFF, &out[1]);    /* handle (12-bit) */
	sys_put_le16(len & 0x3FFF,   &out[3]);     /* len  (14-bit)  */
	memcpy(&out[5], payload, len);
	(void)payload;
	/* Note: byte layout is type(1) + handle(2) + len(2) but the EIF
	 * sees `type` as part of the byte stream, so total = 1+2+2+len.
	 */
	return 5 + len;
}

/* C2H side capture (driver-facing). */
static uint8_t  driver_rx[512];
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

/* "CEVA"-side staged read buffer. Filled by the EIF.read() callback
 * once h2c push has supplied enough bytes.
 */
static uint8_t  ceva_in[512];
static size_t   ceva_in_expect;
static volatile bool ceva_read_done;

static const struct rwip_eif_api *eif;

static void ceva_read_cb(void *arg, uint8_t status)
{
	ARG_UNUSED(arg);
	zassert_equal(status, 0, "ceva read status non-zero");
	ceva_read_done = true;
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
	driver_rx_len   = 0;
	driver_rx_calls = 0;
	ceva_read_done  = false;
	ceva_in_expect  = 0;
	memset(driver_rx, 0, sizeof(driver_rx));
	memset(ceva_in,   0, sizeof(ceva_in));

	ceva_port_eif_c2h_register(driver_c2h, NULL);
}

/* ------------------------------------------------------------------ */
/* T1: short ISO frame (16-byte unicast SDU, typical LC3 8 kHz / 7.5 ms) */
/* ------------------------------------------------------------------ */
ZTEST(ceva_iso_e2e, test_short_iso_frame_h2c)
{
	uint8_t  payload[16];
	uint8_t  frame[64];
	size_t   frame_len;

	for (int i = 0; i < (int)sizeof(payload); i++) {
		payload[i] = (uint8_t)(0xA0 + i);
	}
	frame_len = build_iso_frame(frame, sizeof(frame), 0x0042,
				    payload, sizeof(payload));

	/* Stage CEVA-side read for the full frame, then push from driver. */
	ceva_in_expect = frame_len;
	eif->read(ceva_in, frame_len, ceva_read_cb, NULL);

	int ret = ceva_port_eif_h2c_push(frame, frame_len);
	zassert_equal(ret, 0, "h2c_push returned %d", ret);

	/* Allow the EIF worker to drain into the read callback. */
	for (int i = 0; i < 100 && !ceva_read_done; i++) {
		k_sleep(K_MSEC(1));
	}
	zassert_true(ceva_read_done, "ceva read never completed");
	zassert_mem_equal(ceva_in, frame, frame_len,
			  "CEVA did not see identical ISO bytes");
}

/* ------------------------------------------------------------------ */
/* T2: max-length ISO SDU (251 bytes, broadcast LE Audio worst case)    */
/* ------------------------------------------------------------------ */
ZTEST(ceva_iso_e2e, test_max_iso_sdu_h2c)
{
	uint8_t  payload[251];
	uint8_t  frame[5 + 251];
	size_t   frame_len;

	for (int i = 0; i < (int)sizeof(payload); i++) {
		payload[i] = (uint8_t)i;
	}
	frame_len = build_iso_frame(frame, sizeof(frame), 0x0123,
				    payload, sizeof(payload));
	zassert_equal(frame_len, sizeof(frame), "frame_len wrong");

	ceva_in_expect = frame_len;
	eif->read(ceva_in, frame_len, ceva_read_cb, NULL);

	/* Push in two chunks to also exercise resume-after-partial path. */
	int ret = ceva_port_eif_h2c_push(frame, 100);
	zassert_equal(ret, 0, "h2c_push #1 returned %d", ret);
	ret = ceva_port_eif_h2c_push(frame + 100, frame_len - 100);
	zassert_equal(ret, 0, "h2c_push #2 returned %d", ret);

	for (int i = 0; i < 200 && !ceva_read_done; i++) {
		k_sleep(K_MSEC(1));
	}
	zassert_true(ceva_read_done, "ceva read never completed (max SDU)");
	zassert_mem_equal(ceva_in, frame, frame_len,
			  "max-SDU bytes diverged");
}

/* ------------------------------------------------------------------ */
/* T3: c2h direction — controller -> driver round-trip.                 */
/* ------------------------------------------------------------------ */
ZTEST(ceva_iso_e2e, test_iso_frame_c2h)
{
	uint8_t  payload[64];
	uint8_t  frame[5 + 64];
	size_t   frame_len;

	for (int i = 0; i < (int)sizeof(payload); i++) {
		payload[i] = (uint8_t)(0x55 ^ i);
	}
	frame_len = build_iso_frame(frame, sizeof(frame), 0x0007,
				    payload, sizeof(payload));

	/* "CEVA" emits the frame onto the EIF; driver_c2h must capture it. */
	eif->write(frame, frame_len, NULL, NULL);

	for (int i = 0; i < 100 && driver_rx_len < frame_len; i++) {
		k_sleep(K_MSEC(1));
	}
	zassert_equal(driver_rx_len, frame_len,
		      "c2h len got %u expected %u",
		      (unsigned)driver_rx_len, (unsigned)frame_len);
	zassert_mem_equal(driver_rx, frame, frame_len,
			  "c2h ISO bytes diverged");
	zassert_true(driver_rx_calls >= 1, "driver_c2h never called");
}

ZTEST_SUITE(ceva_iso_e2e, NULL, suite_setup, test_before, NULL, NULL);
