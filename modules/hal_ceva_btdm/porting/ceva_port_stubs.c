/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Link-time stubs for CONFIG_BT_CTLR_CEVA_BTDM_PORTING_ONLY.
 *
 * These are deliberately weak so the real CEVA controller objects override
 * them whenever the vendor source tree is linked. They let the Zephyr HCI
 * driver, virtual EIF, and OpenTitan devicetree integration compile in a
 * bring-up build before the proprietary register-autogen headers are present.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <stdint.h>

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

__attribute__((weak)) void rwip_init(uint32_t error)
{
	ARG_UNUSED(error);
	LOG_WRN("ceva_btdm: rwip_init stubbed (PORTING_ONLY)");
}

__attribute__((weak)) void rwip_schedule(void)
{
}

__attribute__((weak)) void rwbt_isr(void)
{
}

__attribute__((weak)) void rwble_isr(void)
{
}

__attribute__((weak)) void rwip_isr(void)
{
}

__attribute__((weak)) void rwip_bts_isr(void)
{
}

__attribute__((weak)) void ke_mem_init(uint8_t type, uint8_t *heap, uint16_t heap_size)
{
	ARG_UNUSED(type);
	ARG_UNUSED(heap);
	ARG_UNUSED(heap_size);
	LOG_WRN("ceva_btdm: ke_mem_init stubbed (PORTING_ONLY)");
}
