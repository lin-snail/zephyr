/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Top-level CEVA controller bring-up sequence.
 *
 *   ceva_port_init()
 *     ├── ceva_port_em_init()    map MMIO + EM windows
 *     ├── ceva_port_mem_init()   register the 4 ke_mem heaps
 *     ├── rwip_init(error)       CEVA platform init (will call ke_init,
 *     │                          ke_task_init, ke_event_init, hci_init)
 *     ├── ceva_port_irq_init()   IRQ_CONNECT all 13 lines
 *     └── ceva_port_ke_thread_start()  spawn the scheduler thread
 *
 * It is safe to call multiple times -- subsequent calls are no-ops.
 */

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/logging/log.h>
#include <zephyr/devicetree.h>

#include "ceva_port.h"
#include "reg_ipcore.h"

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

/*
 * Multi-instance contract (PORTING_PLAN §15 item 6):
 *
 * The CEVA RivieraWaves controller library carries module-private
 * global state (modules/ke, ip/em/, ip/sch/, ip/ble/ll, ip/bt) and
 * therefore can drive AT MOST ONE OpenTitan ceva_btdm instance per
 * Zephyr image. The chosen `zephyr,bt-hci` node selects which.
 *
 * To make accidental dual-instance configurations fail loudly at
 * compile time rather than silently mis-driving one IP, refuse to
 * build when more than one ceva_btdm node is `status = "okay"`.
 * Boards that physically populate both ceva_btdm0 and ceva_btdm1
 * MUST disable the unused one in their overlay.
 */
#define CEVA_BTDM_NODE_OK(node_id) DT_NODE_HAS_STATUS(node_id, okay) +
BUILD_ASSERT(
	(DT_FOREACH_STATUS_OKAY(lowrisc_ceva_btdm, CEVA_BTDM_NODE_OK) 0) <= 1,
	"More than one ceva_btdm instance is `status = \"okay\"`. The CEVA "
	"controller library is single-instance by design; disable the "
	"unused ceva_btdm node in your board overlay.");
#undef CEVA_BTDM_NODE_OK

extern int ceva_port_em_init(void);
extern int ceva_port_mem_init(void);
extern int ceva_port_irq_init(void);
extern int ceva_port_ke_thread_start(void);

/* From modules/rwip/api/rwip.h */
extern void rwip_init(uint32_t error);

static atomic_t s_inited = ATOMIC_INIT(0);

int ceva_port_init(void)
{
	int ret;

	if (atomic_set(&s_inited, 1) == 1) {
		return 0;
	}

	LOG_INF("CEVA BTDM controller bring-up starting");

	ret = ceva_port_clkrst_enable();
	if (ret) {
		LOG_ERR("ceva_port_clkrst_enable failed: %d", ret);
		goto undo;
	}

	ret = ceva_port_em_init();
	if (ret) {
		LOG_ERR("ceva_port_em_init failed: %d", ret);
		goto undo;
	}

	ret = ceva_port_mem_init();
	if (ret) {
		LOG_ERR("ceva_port_mem_init failed: %d", ret);
		goto undo;
	}

	rwip_init(0u);

	/*
	 * T8.9a / v12: Configure sync_pulse_src via IP_RADIOCNTL1 (the "real"
	 * register at 0x50300074, driven by rw_dm_reg.v).  rf_extrc.c already
	 * wrote xrfsel=2, jefselect=1 in rwip_init().  Only bit14 is missing.
	 * Using setf (read-modify-write) to avoid clobbering rf_extrc's config.
	 *
	 * NEVER use reg_blecore.h BLE_RADIOCNTL1 (0x50200074) — that is a
	 * dead shell in this dual-mode RTL: writes dropped, reads return 0.
	 */
#ifndef CEVA_SKIP_RADIOCNTL1_FIX
	ip_radiocntl1_sync_pulse_src_setf(1);
	printk("RADIOCNTL1(IP) sync_pulse_src=1 (external sync) readback=0x%08x\n", ip_radiocntl1_get());
#else
	printk("RADIOCNTL1(IP) fix: OFF readback=0x%08x\n", ip_radiocntl1_get());
#endif

	LOG_INF("rwip_init() returned");

	ret = ceva_port_irq_init();
	if (ret) {
		LOG_ERR("ceva_port_irq_init failed: %d", ret);
		goto undo;
	}

	ret = ceva_port_ke_thread_start();
	if (ret) {
		LOG_ERR("ceva_port_ke_thread_start failed: %d", ret);
		goto undo;
	}

	LOG_INF("CEVA BTDM controller bring-up done");
	return 0;

undo:
	atomic_set(&s_inited, 0);
	return ret;
}
/* T8.11d: secondary readback accessor — called from HCI driver open path
 * after console is ready, guaranteeing the self-test line reaches uart.log */
uint32_t ceva_port_radiocntl1_readback(void)
{
	return ip_radiocntl1_get();
}

/* ------------------------------------------------------------------ */
/* DM-M1 two-core CLKN phase alignment                                 */
/* ------------------------------------------------------------------ */
/*
 * rwip_time_t / rwip_time_get / rwip_time_set live in the CEVA stack
 * (modules/rwip/api/rwip.h, which is on the porting include path). Use the real
 * declarations so the by-value struct return ABI matches the CEVA library.
 * We only consume the .hs field (half-slot = the BR/EDR native clock CLKN).
 */
#include "rwip.h"

uint32_t ceva_port_clkn_get(void)
{
	if (atomic_get(&s_inited) != 1) {
		return 0u;
	}
	return rwip_time_get().hs;
}

int ceva_port_clkn_align(uint32_t clkn_hs)
{
	uint32_t before;
	uint32_t after;

	if (atomic_get(&s_inited) != 1) {
		return -EAGAIN; /* controller not brought up yet */
	}

	before = rwip_time_get().hs;
	/* Immediate clock shift: write the hardware slot clock (CLKN). 28-bit. */
	rwip_time_set(clkn_hs & 0x0FFFFFFFu);
	after = rwip_time_get().hs;

	printk("CLKN align: before=%u set=%u after=%u\n",
	       before, clkn_hs & 0x0FFFFFFFu, after);

	return 0;
}