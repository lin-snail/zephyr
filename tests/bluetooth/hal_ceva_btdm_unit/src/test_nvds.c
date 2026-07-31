/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Unit tests for the in-RAM NVDS shim (ceva_port_nvds.c).
 */

#include <zephyr/ztest.h>
#include <string.h>

#define NVDS_OK             0
#define NVDS_TAG_NOT_FOUND  1
#define NVDS_LENGTH_OUT_OF_RANGE 2
#define NVDS_NOT_INITIALISED 6

extern uint8_t nvds_init(uint8_t *base, uint32_t len);
extern uint8_t nvds_get(uint8_t tag, uint8_t *length, uint8_t *buf);
extern uint8_t nvds_put(uint8_t tag, uint8_t length, uint8_t *buf);
extern uint8_t nvds_del(uint8_t tag);
extern uint8_t nvds_lock(uint8_t tag);

static void *suite_setup(void)
{
	zassert_equal(nvds_init(NULL, 0), NVDS_OK, "init failed");
	return NULL;
}

ZTEST(ceva_port_nvds, test_get_unknown_tag_returns_not_found)
{
	uint8_t out[16];
	uint8_t len = sizeof(out);
	zassert_equal(nvds_get(7, &len, out), NVDS_TAG_NOT_FOUND,
		      "unknown tag must report not-found");
}

ZTEST(ceva_port_nvds, test_put_then_get_roundtrip)
{
	uint8_t in[]  = { 0xCA, 0xFE, 0xBA, 0xBE, 0x12, 0x34 };
	uint8_t out[8] = {0};
	uint8_t len    = sizeof(out);

	zassert_equal(nvds_put(3, sizeof(in), in), NVDS_OK, "put failed");
	zassert_equal(nvds_get(3, &len, out), NVDS_OK, "get failed");
	zassert_equal(len, sizeof(in), "length mismatch");
	zassert_mem_equal(out, in, sizeof(in), "roundtrip data mismatch");
}

ZTEST(ceva_port_nvds, test_get_with_too_small_buffer_reports_length)
{
	uint8_t in[]   = { 1, 2, 3, 4, 5 };
	uint8_t small  = 2;
	uint8_t buf[2] = {0};

	zassert_equal(nvds_put(5, sizeof(in), in), NVDS_OK, "put failed");
	uint8_t rc = nvds_get(5, &small, buf);
	zassert_equal(rc, NVDS_LENGTH_OUT_OF_RANGE,
		      "expected OUT_OF_RANGE, got %u", rc);
	zassert_equal(small, sizeof(in),
		      "length out arg should reflect required size");
}

ZTEST(ceva_port_nvds, test_del_clears_tag)
{
	uint8_t in[]  = { 9 };
	uint8_t out;
	uint8_t len = 1;

	zassert_equal(nvds_put(11, sizeof(in), in), NVDS_OK, "put failed");
	zassert_equal(nvds_del(11), NVDS_OK, "del failed");
	zassert_equal(nvds_get(11, &len, &out), NVDS_TAG_NOT_FOUND,
		      "tag should be gone after del");
}

ZTEST(ceva_port_nvds, test_oversized_put_rejected)
{
	uint8_t big[64] = {0};
	zassert_equal(nvds_put(0, sizeof(big), big), NVDS_LENGTH_OUT_OF_RANGE,
		      "should reject oversized payload");
}

ZTEST_SUITE(ceva_port_nvds, NULL, suite_setup, NULL, NULL, NULL);
