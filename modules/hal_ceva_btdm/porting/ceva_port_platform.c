/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <string.h>
#include <stdint.h>

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

__attribute__((weak)) void rwbt_isr(void)
{
}

__attribute__((weak)) void platform_reset(uint32_t error)
{
	/* TODO(toto): connect this to the OpenTitan reset manager once the CEVA BTDM
	 * reset line is represented in DTS and the SoC reset contract is documented.
	 */
	LOG_ERR("ceva_btdm platform_reset requested: 0x%x", error);
}

__attribute__((weak)) void led_init(void)
{
}

__attribute__((weak)) void led_set(uint8_t led_number)
{
	ARG_UNUSED(led_number);
}

__attribute__((weak)) void led_reset(uint8_t led_number)
{
	ARG_UNUSED(led_number);
}

__attribute__((weak)) void led_toggle(uint8_t led_number)
{
	ARG_UNUSED(led_number);
}

__attribute__((weak)) uint16_t lcd_printf(int line, const char *format, ...)
{
	ARG_UNUSED(line);
	ARG_UNUSED(format);
	return 0;
}

__attribute__((weak)) void plf_rf_sysclk_cntl_rf_sysclk_en(uint8_t sysclk_en)
{
	/* TODO(toto): wire this to the OpenTitan clock manager or the CEVA BTDM wrapper
	 * RF clock gate after the register-level clock contract is available.
	 */
	ARG_UNUSED(sysclk_en);
}

__attribute__((weak)) void dma_init(void)
{
}

__attribute__((weak)) void dma_isr_handler(void)
{
}

__attribute__((weak)) void dma_copy(uint8_t channel, void *dst,
				   const void *src, uint16_t size)
{
	ARG_UNUSED(channel);
	memcpy(dst, src, size);
}

__attribute__((weak)) void plf_data_path_init(uint8_t init_type)
{
	ARG_UNUSED(init_type);
}

struct data_path_itf;

__attribute__((weak)) const struct data_path_itf *plf_data_path_itf_get(uint8_t type,
								       uint8_t direction)
{
	/* TODO(toto): return a real ISO/PCM data path if the product needs controller-side
	 * isochronous audio transport instead of HCI ISO packets only.
	 */
	ARG_UNUSED(type);
	ARG_UNUSED(direction);
	return NULL;
}
