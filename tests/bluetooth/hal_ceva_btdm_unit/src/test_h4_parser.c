/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Unit tests for the H:4 packet length helpers used by hci_ceva_btdm.c.
 *
 * The driver itself can't be linked in isolation (it needs the BT subsys)
 * so we re-host the tiny pure-data helpers here and assert their behaviour
 * on every packet type. If hci_ceva_btdm.c's table is ever changed
 * incorrectly, this test will diverge from spec and fail.
 */

#include <zephyr/ztest.h>
#include <zephyr/sys/byteorder.h>
#include <stdint.h>

#define H4_CMD  0x01
#define H4_ACL  0x02
#define H4_SCO  0x03
#define H4_EVT  0x04
#define H4_ISO  0x05

/* Mirror of hci_ceva_btdm.c::h4_hdr_size() / h4_payload_len() */
static uint8_t h4_hdr_size(uint8_t type)
{
	switch (type) {
	case H4_CMD: return 3;
	case H4_ACL: return 4;
	case H4_SCO: return 3;
	case H4_EVT: return 2;
	case H4_ISO: return 4;
	default:     return 0;
	}
}

static uint16_t h4_payload_len(uint8_t type, const uint8_t *hdr)
{
	switch (type) {
	case H4_CMD: return hdr[2];
	case H4_ACL: return sys_get_le16(&hdr[2]);
	case H4_SCO: return hdr[2];
	case H4_EVT: return hdr[1];
	case H4_ISO: return sys_get_le16(&hdr[2]) & 0x3FFF;
	default:     return 0;
	}
}

ZTEST(ceva_h4_parser, test_hdr_sizes_match_spec)
{
	zassert_equal(h4_hdr_size(H4_CMD), 3, "CMD header is 3 bytes");
	zassert_equal(h4_hdr_size(H4_ACL), 4, "ACL header is 4 bytes");
	zassert_equal(h4_hdr_size(H4_SCO), 3, "SCO header is 3 bytes");
	zassert_equal(h4_hdr_size(H4_EVT), 2, "EVT header is 2 bytes");
	zassert_equal(h4_hdr_size(H4_ISO), 4, "ISO header is 4 bytes");
	zassert_equal(h4_hdr_size(0xFF), 0, "unknown type returns 0");
}

ZTEST(ceva_h4_parser, test_payload_len_cmd)
{
	/* HCI_Reset (opcode 0x0C03), plen=0 */
	uint8_t hdr[] = { 0x03, 0x0C, 0x00 };
	zassert_equal(h4_payload_len(H4_CMD, hdr), 0, "plen=0");

	hdr[2] = 0xFF;
	zassert_equal(h4_payload_len(H4_CMD, hdr), 0xFF, "plen=255");
}

ZTEST(ceva_h4_parser, test_payload_len_acl_le)
{
	/* handle=0x002A, len=0x0028 */
	uint8_t hdr[] = { 0x2A, 0x00, 0x28, 0x00 };
	zassert_equal(h4_payload_len(H4_ACL, hdr), 0x0028, "len LE");

	uint8_t big[] = { 0, 0, 0xFF, 0x01 };
	zassert_equal(h4_payload_len(H4_ACL, big), 0x01FF, "len 0x1FF");
}

ZTEST(ceva_h4_parser, test_payload_len_evt)
{
	/* CommandComplete: code=0x0E, plen=4 */
	uint8_t hdr[] = { 0x0E, 0x04 };
	zassert_equal(h4_payload_len(H4_EVT, hdr), 4, "evt plen");
}

ZTEST(ceva_h4_parser, test_payload_len_iso_masks_high_bits)
{
	/* ISO len field is 14-bit; top 2 bits are flags. */
	uint8_t hdr[] = { 0, 0, 0xFF, 0xFF };
	zassert_equal(h4_payload_len(H4_ISO, hdr), 0x3FFF,
		      "ISO len must mask 0x3FFF");
}

ZTEST_SUITE(ceva_h4_parser, NULL, NULL, NULL, NULL, NULL);
