/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Structured Host-to-Controller injection for the CEVA BTDM controller.
 *
 * The Zephyr HCI driver enqueues complete HCI packets here.  The dedicated
 * CEVA scheduler thread drains the queue and calls the vendor HCI entry points,
 * preserving the controller's single-threaded execution model.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/printk.h>

#include "ceva_port.h"
#include "hci.h"

#if defined(CONFIG_BT_CTLR_CEVA_BTDM_ISOOHCI)
#include "co_hci.h"
#include "isoohci.h"
#endif

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

#define CEVA_H4_CMD 0x01
#define CEVA_H4_ACL 0x02
#define CEVA_H4_ISO 0x05

struct ceva_hci_inject_entry {
	uint16_t len;
	uint8_t type;
	uint8_t data[CONFIG_CEVA_PORT_HCI_DIRECT_INJECT_MAX_PACKET_SIZE];
};

K_MSGQ_DEFINE(ceva_hci_inject_q, sizeof(struct ceva_hci_inject_entry),
	      CONFIG_CEVA_PORT_HCI_DIRECT_INJECT_QUEUE_DEPTH, sizeof(uint32_t));

static atomic_t inject_in;
static atomic_t drain_out;
static atomic_t inject_reject;
static atomic_t eif_h2c_fallback;
static uint32_t logged_type_mask;

static int ceva_hci_packet_validate(uint8_t type, const uint8_t *data, size_t len)
{
	size_t expected;

	if (data == NULL) {
		return -EINVAL;
	}

	switch (type) {
	case CEVA_H4_CMD:
		if (len < 3u) {
			return -EMSGSIZE;
		}
		expected = 3u + data[2];
		break;
	case CEVA_H4_ACL:
		if (len < 4u) {
			return -EMSGSIZE;
		}
		expected = 4u + sys_get_le16(&data[2]);
		break;
	case CEVA_H4_ISO:
#if defined(CONFIG_BT_CTLR_CEVA_BTDM_ISOOHCI)
		if (len < 4u) {
			return -EMSGSIZE;
		}
		expected = 4u + (sys_get_le16(&data[2]) & 0x3fffu);
		break;
#else
		return -ENOTSUP;
#endif
	default:
		return -EPROTONOSUPPORT;
	}

	if (expected != len) {
		return -EMSGSIZE;
	}

	if (len > CONFIG_CEVA_PORT_HCI_DIRECT_INJECT_MAX_PACKET_SIZE) {
		return -EMSGSIZE;
	}

	return 0;
}

int ceva_port_hci_direct_inject(uint8_t type, const uint8_t *data, size_t len)
{
	struct ceva_hci_inject_entry entry;
	int err;

	err = ceva_hci_packet_validate(type, data, len);
	if (err != 0) {
		atomic_inc(&inject_reject);
		return err;
	}

	entry.type = type;
	entry.len = (uint16_t)len;
	memcpy(entry.data, data, len);

	err = k_msgq_put(&ceva_hci_inject_q, &entry, K_NO_WAIT);
	if (err != 0) {
		atomic_inc(&inject_reject);
		return -ENOSPC;
	}

	atomic_inc(&inject_in);
	ceva_port_sched_wake();
	return 0;
}

static int ceva_hci_cmd_drain(const struct ceva_hci_inject_entry *entry)
{
	uint16_t opcode = sys_get_le16(&entry->data[0]);
	uint8_t param_len = entry->data[2];
	uint8_t *payload = param_len != 0u ? (uint8_t *)&entry->data[3] : NULL;

	hci_cmd_received(opcode, param_len, payload);
	return 0;
}

static int ceva_hci_acl_drain(const struct ceva_hci_inject_entry *entry)
{
	uint16_t hdl_flags = sys_get_le16(&entry->data[0]);
	uint16_t data_len = sys_get_le16(&entry->data[2]);
	uint8_t *payload = NULL;

	if (data_len != 0u) {
		payload = hci_acl_tx_data_alloc(hdl_flags, data_len);
		if (payload == NULL) {
			return -ENOMEM;
		}
		memcpy(payload, &entry->data[4], data_len);
	}

	hci_acl_tx_data_received(hdl_flags, data_len, payload);
	return 0;
}

#if defined(CONFIG_BT_CTLR_CEVA_BTDM_ISOOHCI)
static int ceva_hci_iso_drain(const struct ceva_hci_inject_entry *entry)
{
	struct hci_iso_hdr hdr = {
		.conhdl_flags = sys_get_le16(&entry->data[0]),
		.iso_data_load_len = sys_get_le16(&entry->data[2]) & 0x3fffu,
	};
	uint8_t *payload = isoohci_in_buf_alloc(&hdr);

	if (payload == NULL) {
		return -ENOMEM;
	}

	if (hdr.iso_data_load_len != 0u) {
		memcpy(payload, &entry->data[4], hdr.iso_data_load_len);
	}
	isoohci_in_buf_received(&hdr, payload);
	return 0;
}
#endif

void ceva_port_hci_direct_drain(void)
{
	struct ceva_hci_inject_entry entry;

	while (k_msgq_get(&ceva_hci_inject_q, &entry, K_NO_WAIT) == 0) {
		int err;

		switch (entry.type) {
		case CEVA_H4_CMD:
			err = ceva_hci_cmd_drain(&entry);
			break;
		case CEVA_H4_ACL:
			err = ceva_hci_acl_drain(&entry);
			break;
		case CEVA_H4_ISO:
#if defined(CONFIG_BT_CTLR_CEVA_BTDM_ISOOHCI)
			err = ceva_hci_iso_drain(&entry);
#else
			err = -ENOTSUP;
#endif
			break;
		default:
			err = -EPROTONOSUPPORT;
			break;
		}

		if (err != 0) {
			atomic_inc(&inject_reject);
			LOG_ERR("Direct Inject drain failed: type=0x%02x len=%u err=%d",
				entry.type, entry.len, err);
			continue;
		}

		atomic_inc(&drain_out);

		/*
		 * Keep observability out of the controller's packet-by-packet hot
		 * path. Full-chip simulation is timing-sensitive and a synchronous
		 * printk for every packet can move radio scheduling relative to the
		 * peer. Log the first packet of each H4 type and periodic snapshots.
		 */
		uint32_t type_bit = BIT(entry.type);
		long drained = (long)atomic_get(&drain_out);

		if ((logged_type_mask & type_bit) == 0u || (drained % 32) == 0) {
			logged_type_mask |= type_bit;
			printk("CEVA HCI DIRECT type=0x%02x len=%u inject_in=%ld drain_out=%ld "
			       "inject_reject=%ld eif_h2c_fallback=%ld\n",
			       entry.type, entry.len, (long)atomic_get(&inject_in), drained,
			       (long)atomic_get(&inject_reject),
			       (long)atomic_get(&eif_h2c_fallback));
		}
	}
}

void ceva_port_hci_direct_note_eif_fallback(void)
{
	atomic_inc(&eif_h2c_fallback);
}

void ceva_port_hci_direct_stats_log(void)
{
	printk("CEVA HCI DIRECT STATS inject_in=%ld drain_out=%ld inject_reject=%ld "
	       "eif_h2c_fallback=%ld queued=%u\n",
	       (long)atomic_get(&inject_in), (long)atomic_get(&drain_out),
	       (long)atomic_get(&inject_reject), (long)atomic_get(&eif_h2c_fallback),
	       k_msgq_num_used_get(&ceva_hci_inject_q));
}
