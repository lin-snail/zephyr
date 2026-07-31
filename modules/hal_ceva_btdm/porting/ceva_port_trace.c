/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/printk.h>

#include "ceva_port.h"

#if defined(CONFIG_BT_CTLR_CEVA_BTDM_MMIO_TRACE)

extern uintptr_t REG_BTDM_BASE_ADDR;

static atomic_t s_trace_count = ATOMIC_INIT(0);

static uintptr_t trace_offset(uintptr_t mapped)
{
	if (REG_BTDM_BASE_ADDR != 0u && mapped >= REG_BTDM_BASE_ADDR) {
		return mapped - REG_BTDM_BASE_ADDR;
	}

	return mapped;
}

static bool trace_is_relevant(uintptr_t mapped)
{
	uintptr_t offset = trace_offset(mapped);

	switch (offset) {
	case 0x0018u: /* IP_INTCNTL1 */
	case 0x001cu: /* IP_INTSTAT1 */
	case 0x0020u: /* IP_INTACK1 */
	case 0x0070u: /* IP_RADIOCNTL0 */
	case 0x0074u: /* IP_RADIOCNTL1 */
	case 0x00e8u: /* IP_CLKNTGT1 */
	case 0x00ecu: /* IP_HMICROSECTGT1 */
	case 0x00f0u: /* IP_CLKNTGT2 */
	case 0x00f4u: /* IP_HMICROSECTGT2 */
	case 0x00f8u: /* IP_CLKNTGT3 */
	case 0x00fcu: /* IP_HMICROSECTGT3 */
	case 0x0100u: /* IP_SLOTCLK */
	case 0x0104u: /* IP_FINETIMECNT */
		return true;
	default:
		return false;
	}
}

void ceva_port_trace_access(const char *op, uintptr_t raw, uintptr_t mapped,
				    uint32_t value, uint8_t width)
{
	if (!trace_is_relevant(mapped)) {
		return;
	}

	atomic_val_t index = atomic_inc(&s_trace_count);

	if (index >= CONFIG_BT_CTLR_CEVA_BTDM_MMIO_TRACE_LIMIT) {
		return;
	}

	printk("CEVA_MMIO_TRACE %ld %s width=%u raw=0x%08lx off=0x%08lx val=0x%08x\n",
	       (long)index, op, width, (unsigned long)raw,
	       (unsigned long)trace_offset(mapped), value);
}

#endif