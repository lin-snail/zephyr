/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Random number sourcing for the CEVA controller.
 *
 * The Zephyr Bluetooth Host owns its own random source via
 * `zephyr,entropy` chosen + entropy_get_entropy(); we use the same
 * device for the controller. On OpenTitan that resolves to the
 * EDN/CSRNG block, which is the recommended FIPS-grade source.
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/entropy.h>
#include <zephyr/logging/log.h>

#include "ceva_port.h"

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

#if DT_HAS_CHOSEN(zephyr_entropy)
#define ENTROPY_DEV DEVICE_DT_GET(DT_CHOSEN(zephyr_entropy))
#endif

/*
 * The CEVA stack calls co_rand_byte/word/hex; the underlying primitive
 * on most platforms is rwip_rand(). Provide a `weak` rwip_rand() that
 * the stack can override if it ships its own.
 */
__attribute__((weak)) uint32_t rwip_rand(void)
{
	uint32_t v = 0;

#if DT_HAS_CHOSEN(zephyr_entropy)
	if (!device_is_ready(ENTROPY_DEV)) {
		/* Fall back to k_cycle_get if entropy not ready yet. */
		v = (uint32_t)k_cycle_get_32();
		v ^= (uint32_t)k_uptime_ticks();
		return v;
	}

	if (entropy_get_entropy(ENTROPY_DEV, (uint8_t *)&v, sizeof(v)) != 0) {
		LOG_WRN("entropy_get_entropy failed; using cycle counter");
		v = (uint32_t)k_cycle_get_32();
	}
	return v;
#else
	v = (uint32_t)k_cycle_get_32();
	v ^= (uint32_t)k_uptime_ticks();
	return v;
#endif
}

/* Some CEVA versions also expose co_rand_word()/co_rand_byte() as the
 * public API. They normally live in modules/common/src/co_utils.c; if
 * that file is included in the build these `weak`s are silently
 * overridden.
 */
__attribute__((weak)) uint32_t co_rand_word(void)
{
	return rwip_rand();
}

__attribute__((weak)) uint8_t co_rand_byte(void)
{
	return (uint8_t)(rwip_rand() & 0xFFu);
}
