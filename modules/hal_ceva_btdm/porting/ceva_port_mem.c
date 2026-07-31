/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Heap registration for CEVA `ke_mem`. ke_mem_init() takes one
 * (type, base, size) tuple per allocator; we feed it 4 statically
 * carved-out arrays sized via Kconfig.
 *
 * KE_MEM_* type indices match modules/ke/api/ke_mem.h enum -- if they
 * shift in a future CEVA drop, fix the order of init calls below.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "ceva_port.h"

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

extern void ke_mem_init(uint8_t type, uint8_t *heap, uint16_t heap_size);

/* CEVA ke_mem heap type indices (from modules/ke/api/ke_mem.h). */
enum {
	CEVA_KE_MEM_ENV           = 0,
	CEVA_KE_MEM_MSG           = 1,
	CEVA_KE_MEM_NON_RETENTION = 2,
	CEVA_KE_MEM_RETENTION     = 3,
};

#define HEAP_ALIGN __aligned(sizeof(uint32_t))

static uint8_t HEAP_ALIGN ke_heap_env          [CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_ENV];
static uint8_t HEAP_ALIGN ke_heap_msg          [CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_MSG];
static uint8_t HEAP_ALIGN ke_heap_non_retention[CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_NON_RETENTION];
static uint8_t HEAP_ALIGN ke_heap_retention    [CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_RETENTION];

int ceva_port_mem_init(void)
{
	ke_mem_init(CEVA_KE_MEM_ENV,           ke_heap_env,
		    sizeof(ke_heap_env));
	ke_mem_init(CEVA_KE_MEM_MSG,           ke_heap_msg,
		    sizeof(ke_heap_msg));
	ke_mem_init(CEVA_KE_MEM_NON_RETENTION, ke_heap_non_retention,
		    sizeof(ke_heap_non_retention));
	ke_mem_init(CEVA_KE_MEM_RETENTION,     ke_heap_retention,
		    sizeof(ke_heap_retention));

	LOG_INF("ke_mem heaps initialised: env=%u msg=%u non_ret=%u ret=%u",
		(unsigned)sizeof(ke_heap_env),
		(unsigned)sizeof(ke_heap_msg),
		(unsigned)sizeof(ke_heap_non_retention),
		(unsigned)sizeof(ke_heap_retention));
	return 0;
}
