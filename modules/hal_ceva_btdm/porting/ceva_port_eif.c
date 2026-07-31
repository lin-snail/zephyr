/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Virtual EIF (External InterFace) for the CEVA HCI transport layer.
 *
 * The CEVA controller can talk to a host through a `struct rwip_eif_api`
 * pointer obtained from rwip_eif_get(idx). That API is byte-stream
 * oriented (read/write callbacks) and was originally designed for a
 * physical UART driven by modules/h4tl/.
 *
 * In our integration we want Zephyr Host to talk to CEVA in-process
 * over function calls, not through a UART. The cleanest hook that
 * requires NO modification of CEVA source is to provide our own
 * rwip_eif_get() that returns a software-only EIF whose .read/.write
 * push bytes into ring buffers shared with the hci_ceva_btdm Zephyr
 * driver. h4tl.c then just calls our read/write the way it would call
 * a UART, and frames the H:4 stream for us automatically.
 *
 * Direction convention:
 *   - Host->Controller (h2c): driver receives a net_buf from Zephyr
 *     Host, frames H:4, calls ceva_port_eif_h2c_push() which feeds the
 *     `eif.read()` callback that h4tl polls.
 *   - Controller->Host (c2h): h4tl calls eif.write() with framed H:4
 *     bytes; we forward to the registered ceva_port_c2h_cb_t.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/ring_buffer.h>
#include <zephyr/logging/log.h>
#include <string.h>

#include "ceva_port.h"

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

/* Forward types matching modules/rwip/api/rwip.h. */
typedef void (*rwip_eif_callback)(void *dummy, uint8_t status);

struct rwip_eif_api {
	void (*read)(uint8_t *bufptr, uint32_t size,
		     rwip_eif_callback callback, void *dummy);
	void (*write)(uint8_t *bufptr, uint32_t size,
		      rwip_eif_callback callback, void *dummy);
	void (*flow_on)(void);
	bool (*flow_off)(void);
};

/* ------------------------------------------------------------------ */
/* Pending read state (h4tl waits for N bytes via .read()).            */
/* ------------------------------------------------------------------ */

#define H2C_BUF_SIZE 1024
RING_BUF_DECLARE(h2c_rb, H2C_BUF_SIZE);

static struct {
	uint8_t          *dst;
	uint32_t          remaining;
	rwip_eif_callback cb;
	void             *cb_arg;
	struct k_spinlock lk;
} g_read;

/* C2H upstream callback registered by the HCI driver. */
static struct {
	ceva_port_c2h_cb_t cb;
	void              *ctx;
} g_c2h;

static rwip_eif_callback try_complete_read_locked(void **cb_arg)
{
	if (g_read.dst == NULL || g_read.remaining == 0u) {
		return NULL;
	}
	uint32_t got = ring_buf_get(&h2c_rb, g_read.dst, g_read.remaining);
	g_read.dst       += got;
	g_read.remaining -= got;

	if (g_read.remaining == 0u) {
		rwip_eif_callback cb = g_read.cb;
		*cb_arg = g_read.cb_arg;
		g_read.dst = NULL;
		g_read.cb  = NULL;
		g_read.cb_arg = NULL;
		return cb;
	}

	return NULL;
}

static void eif_read(uint8_t *bufptr, uint32_t size,
		     rwip_eif_callback callback, void *dummy)
{
	void *cb_arg = NULL;
	rwip_eif_callback cb;

	k_spinlock_key_t k = k_spin_lock(&g_read.lk);

	if (g_read.dst != NULL && g_read.remaining != 0u) {
		LOG_ERR("overlapping EIF read request");
		k_spin_unlock(&g_read.lk, k);
		if (callback) {
			callback(dummy, 1 /* error */);
		}
		return;
	}

	g_read.dst       = bufptr;
	g_read.remaining = size;
	g_read.cb        = callback;
	g_read.cb_arg    = dummy;
	cb = try_complete_read_locked(&cb_arg);
	k_spin_unlock(&g_read.lk, k);

	if (cb) {
		cb(cb_arg, 0 /* RWIP_EIF_STATUS_OK */);
	}
}

static void eif_write(uint8_t *bufptr, uint32_t size,
		      rwip_eif_callback callback, void *dummy)
{
	if (g_c2h.cb) {
		g_c2h.cb(bufptr, size, g_c2h.ctx);
	} else {
		LOG_WRN("c2h cb not registered; %u bytes dropped", size);
	}
	if (callback) {
		callback(dummy, 0 /* OK */);
	}
}

static void eif_flow_on(void) { /* nothing -- we have a ring buffer */ }

static bool eif_flow_off(void) { return true; }

static const struct rwip_eif_api g_fake_eif = {
	.read     = eif_read,
	.write    = eif_write,
	.flow_on  = eif_flow_on,
	.flow_off = eif_flow_off,
};

/* ------------------------------------------------------------------ */
/* Replacement rwip_eif_get(): returns the virtual EIF for index 0.    */
/* ------------------------------------------------------------------ */
__attribute__((weak)) const struct rwip_eif_api *rwip_eif_get(uint8_t idx)
{
	if (idx == 0u) {
		return &g_fake_eif;
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Public porting API consumed by hci_ceva_btdm.c                      */
/* ------------------------------------------------------------------ */

int ceva_port_eif_h2c_push(const uint8_t *data, size_t len)
{
	void *cb_arg = NULL;
	rwip_eif_callback cb;
	k_spinlock_key_t k;
	uint32_t put;

	if (len > UINT32_MAX) {
		return -EMSGSIZE;
	}

	k = k_spin_lock(&g_read.lk);
	if (ring_buf_space_get(&h2c_rb) < len) {
		k_spin_unlock(&g_read.lk, k);
		LOG_ERR("h2c ring overflow: %zu requested", len);
		return -ENOSPC;
	}

	put = ring_buf_put(&h2c_rb, data, len);
	if (put != len) {
		k_spin_unlock(&g_read.lk, k);
		LOG_ERR("h2c ring overflow: %zu requested, %u accepted",
			len, put);
		return -ENOSPC;
	}
	cb = try_complete_read_locked(&cb_arg);
	k_spin_unlock(&g_read.lk, k);

	if (cb) {
		cb(cb_arg, 0 /* RWIP_EIF_STATUS_OK */);
	}

	ceva_port_sched_wake();
	return 0;
}

void ceva_port_eif_c2h_register(ceva_port_c2h_cb_t cb, void *ctx)
{
	g_c2h.cb  = cb;
	g_c2h.ctx = ctx;
}
