/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Time-base bridge for the CEVA controller.
 *
 * CEVA's ip/ble/ll/ uses two distinct time bases:
 *   1. The hardware "Bluetooth Timestamp" (BTS) that ticks at 1 µs and is
 *      maintained by the ceva_btdm IP itself (see DM_TIMESTAMP_TGT* IRQs).
 *      The LL never asks the porting layer about this -- it reads HW
 *      registers via lld code paths.
 *   2. A coarse software clock (rwip_time_t) used by ke_timer and
 *      housekeeping. This is what we provide here.
 *
 * rwip_time_t is the {hs (half-slot, 312.5 µs), hus (half-µs)} pair on
 * most CEVA branches; we approximate it from k_uptime_ticks() because
 * the precise alignment is not required for software-only timekeeping.
 * Anything timing-critical hits the HW time-base directly.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "ceva_port.h"

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

/* If/when the real rwip.h `rwip_time_t` is reachable through includes,
 * remove this fallback definition. The fields below are conservative
 * (32-bit half-slot count + 16-bit half-µs).
 */
struct rwip_time_t_fallback {
	uint32_t hs;
	uint16_t hus;
};

/* Convert a Zephyr uptime in µs to a CEVA rwip_time_t. */
static void us_to_rwip_time(uint64_t us, struct rwip_time_t_fallback *t)
{
	/* 1 half-slot = 312.5 µs = 625 / 2 µs. */
	uint64_t total_hus = us * 2u;       /* in half-µs */
	uint64_t hs        = total_hus / 1250u; /* 625 µs = 1250 hus */
	uint64_t rem_hus   = total_hus - hs * 1250u;

	t->hs  = (uint32_t)hs;
	t->hus = (uint16_t)rem_hus;
}

/*
 * Real rwip_time_get() is provided by the CEVA stack on top of platform
 * functions. If the link fails with `multiple definition of rwip_time_get`
 * remove this; if it fails with `undefined reference` keep it.
 *
 * For Phase-4 we provide a software fallback gated by a weak attribute.
 */
__attribute__((weak)) struct rwip_time_t_fallback rwip_time_get(void)
{
	struct rwip_time_t_fallback t = {0};
	us_to_rwip_time(k_ticks_to_us_floor64(k_uptime_ticks()), &t);
	return t;
}

/*
 * Some CEVA branches additionally call platform_time_get() / arch_time_get();
 * forward those to k_uptime_get() for log-stamping purposes.
 */
__attribute__((weak)) uint32_t platform_time_get(void)
{
	return (uint32_t)k_uptime_get();
}
