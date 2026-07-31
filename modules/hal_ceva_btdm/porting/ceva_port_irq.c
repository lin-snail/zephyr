/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * IRQ wiring for the OpenTitan ceva_btdm IP block.
 *
 * The CEVA controller exposes 13 PLIC interrupt lines (see
 * hw/top_earlgrey/data/autogen/top_earlgrey.gen.hjson). They drive the
 * scheduler programming FIFO, scheduler arbiter, alarm, fine-grained
 * timestamps, and error/sleep paths inside the CEVA controller. The CEVA
 * stack expects each line to invoke the matching vendor `*_isr()` C
 * function.
 *
 * What this file does, in order:
 *   1. Per-instance, IRQ_CONNECT() each named line at boot.
 *   2. ISR body: dispatch into the matching CEVA *_isr(), let the vendor
 *      handler clear hardware interrupt status at source, then
 *      ceva_port_sched_wake().
 *
 * STATUS: Phase-4 REVISED.
 *   - Per `plf/bluegrip/src/driver/intcntl/intcntl.c` and
 *     `plf/refip/src/driver/intc/intc.c` in the vendor drop, CEVA
 *     does NOT expose a per-source ISR for each scheduler/HW event.
 *     Instead the IP raises TOP-LEVEL aggregator interrupts
 *     (`rwbt_isr`, `rwble_isr`, `rwip_isr`, and the optional ISO BTS
 *     `rwip_bts_isr`), and each handler reads the IP status registers
 *     to dispatch internally
 *     (sch_arb_sw_isr, sch_prog_fifo_isr, ... are called from inside
 *     `rwip_isr`, NOT from C-level IRQ vectors).
 *   - The OT wrapper splits the BTDM IRQ into 13 PLIC lines per
 *     instance (one per error/timestamp/fifo source), but they all
 *     collapse to the same three vendor handlers based on subsystem:
 *
 *       bt_error                                -> rwbt_isr
 *       ble_error, ble_hop                      -> rwble_isr
 *       dm_{sw,hslot,slp,crypt,timestamp_tgt1,
 *           timestamp_tgt2,timestamp_tgt3,
 *           finetgt,fifo}                       -> rwip_isr
 *       dm_error                                -> IP_INTSTAT0 ack helper
 *
 *     `rwip_bts_isr` is for the vendor ISO BTS interrupt
 *     (INTC_ISO / INTCNTL_BTS). The OpenTitan wrapper's public 13-line
 *     PLIC interface does not expose that source; its
 *     dm_timestamp_tgt{1,2,3} lines are ordinary IP_INTSTAT1 timestamp
 *     target bits handled and acked by `rwip_isr()`.
 *
 *   - Hardware IRQ acknowledge is performed inside the vendor handlers
 *     for the BT/BLE/IP_INTSTAT1 paths. The OpenTitan dm_error line is
 *     driven by IP_INTSTAT0.ERRORINTSTAT, which rwip_isr() does not
 *     read, so it has a small local handler that logs the error type
 *     and writes IP_INTACK0.ERRORINTACK.
 *
 * NOTE on multi-instance: ceva_btdm0 and ceva_btdm1 each have their
 * own 13 IRQ lines. The CEVA controller library is single-instance
 * by design (global state in modules/ke). Phase-4 supports only
 * instance 0 (selected by chosen zephyr,bt-hci). Multi-instance is
 * out of scope until the CEVA stack gains an instance handle.
 */

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <zephyr/irq.h>
#include <zephyr/irq_multilevel.h>
#include <zephyr/logging/log.h>

#include "ceva_port.h"

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

extern uintptr_t REG_BTDM_BASE_ADDR;

#define CEVA_IP_INTSTAT0_OFFSET        0x10u
#define CEVA_IP_INTACK0_OFFSET         0x14u
#define CEVA_IP_ERRORTYPESTAT_OFFSET   0x60u
#define CEVA_IP_ERRORINT_BIT           0x00010000u

static uint32_t ceva_ip_read32(uint32_t offset)
{
	return *(volatile uint32_t *)(uintptr_t)(REG_BTDM_BASE_ADDR + offset);
}

static void ceva_ip_write32(uint32_t offset, uint32_t value)
{
	*(volatile uint32_t *)(uintptr_t)(REG_BTDM_BASE_ADDR + offset) = value;
}

/* ------------------------------------------------------------------ */
/* Vendor aggregator ISRs dispatched from C IRQ vectors. Their bodies  */
/* live in:                                                           */
/*   ip/bt/src/co/rwbt.c               -- void rwbt_isr(void)          */
/*   ip/ble/ll/src/co/rwble.c          -- void rwble_isr(void)         */
/*   modules/rwip/src/rwip_driver.c    -- void rwip_isr(void)          */
/* ------------------------------------------------------------------ */
extern void rwbt_isr(void);
extern void rwble_isr(void);
extern void rwip_isr(void);

#define DEF_AGG_ISR(name, body)							\
	static void ceva_irq_##name(const void *arg)				\
	{									\
		ARG_UNUSED(arg);						\
		body;								\
		ceva_port_sched_wake();						\
	}

DEF_AGG_ISR(bt,   rwbt_isr())
#if defined(CONFIG_BT_CTLR_CEVA_BTDM_BLE)
DEF_AGG_ISR(ble,  rwble_isr())
#endif
DEF_AGG_ISR(dm,   rwip_isr())

#undef DEF_AGG_ISR

static void ceva_irq_dm_error(const void *arg)
{
	ARG_UNUSED(arg);

	if ((ceva_ip_read32(CEVA_IP_INTSTAT0_OFFSET) & CEVA_IP_ERRORINT_BIT) != 0u) {
		uint32_t error_type = ceva_ip_read32(CEVA_IP_ERRORTYPESTAT_OFFSET);

		LOG_DBG("ceva_btdm DM error irq: type=0x%08x", error_type);
		ceva_ip_write32(CEVA_IP_INTACK0_OFFSET, CEVA_IP_ERRORINT_BIT);
	}

	ceva_port_sched_wake();
}

/* ------------------------------------------------------------------ */
/* Wire all 13 lines for the chosen ceva_btdm instance.                */
/* Each line maps to one of the aggregator dispatchers above per       */
/* the table in the file header. The vendor handlers each look at the  */
/* IP status registers internally to figure out which sub-event fired. */
/* ------------------------------------------------------------------ */

#define CEVA_BTDM_NODE DT_CHOSEN(zephyr_bt_hci)

#if !DT_NODE_HAS_STATUS(CEVA_BTDM_NODE, okay)
#warning "No `chosen { zephyr,bt-hci }` node -- CEVA porting layer will not wire IRQs"
#endif

#define IRQ_PRIO 2

#if defined(CONFIG_MULTI_LEVEL_INTERRUPTS)
#define CEVA_IRQN_BY_NAME(name) \
	(IRQ_TO_L2(DT_IRQ_BY_NAME(CEVA_BTDM_NODE, name, irq)) | \
	 DT_IRQ(DT_IRQ_INTC_BY_NAME(CEVA_BTDM_NODE, name), irq))
#else
#define CEVA_IRQN_BY_NAME(name) DT_IRQ_BY_NAME(CEVA_BTDM_NODE, name, irq)
#endif

#define WIRE_LINE(name, agg)							\
	IRQ_CONNECT(CEVA_IRQN_BY_NAME(name),					\
		    IRQ_PRIO, ceva_irq_##agg, NULL, 0);				\
	irq_enable(CEVA_IRQN_BY_NAME(name))

int ceva_port_irq_init(void)
{
#if DT_NODE_HAS_STATUS(CEVA_BTDM_NODE, okay)
	WIRE_LINE(bt_error,          bt);
#if defined(CONFIG_BT_CTLR_CEVA_BTDM_BLE)
	WIRE_LINE(ble_error,         ble);
	WIRE_LINE(ble_hop,           ble);
#endif
	WIRE_LINE(dm_sw,             dm);
	WIRE_LINE(dm_hslot,          dm);
	WIRE_LINE(dm_slp,            dm);
	WIRE_LINE(dm_crypt,          dm);
	WIRE_LINE(dm_timestamp_tgt1, dm);
	WIRE_LINE(dm_timestamp_tgt2, dm);
	WIRE_LINE(dm_timestamp_tgt3, dm);
	WIRE_LINE(dm_finetgt,        dm);
	WIRE_LINE(dm_error,          dm_error);
	WIRE_LINE(dm_fifo,           dm);
	LOG_INF("ceva_btdm IRQs wired (13 PLIC lines -> BT/BLE/DM handlers)");
	return 0;
#else
	return -ENODEV;
#endif
}

#undef WIRE_LINE
#undef CEVA_IRQN_BY_NAME
