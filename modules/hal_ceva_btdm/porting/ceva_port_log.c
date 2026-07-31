/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Logging shim for the CEVA controller. Registers the `ceva_btdm` log
 * module and provides default platform_assert / dbg sinks.
 *
 * The CEVA stack typically calls platform_assert_err(file, line, p0, p1)
 * on hard errors and dbg_*() macros for tracing. We bind both into the
 * Zephyr LOG subsystem.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>

#include "ceva_port.h"

LOG_MODULE_REGISTER(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

/* CEVA hard-fault / assertion sink. Many ports panic here; we log + halt. */
__attribute__((weak)) void platform_assert_err(const char *file, int line,
					       int param0, int param1)
{
	LOG_ERR("CEVA assertion: %s:%d (p0=%d p1=%d)",
		file ? file : "(?)", line, param0, param1);
	LOG_PANIC();
	k_oops();
}

/* Some CEVA branches rely on `rwip_assert`; provide a weak alias. */
__attribute__((weak)) void rwip_assert(const char *file, int line,
				       int param0, int param1, uint8_t type)
{
	(void)type;
	platform_assert_err(file, line, param0, param1);
}

/* dbg_*() text traces, when CFG_DBG is set. Route to LOG_DBG. */
__attribute__((weak)) void dbg_print(const char *fmt, ...)
{
	/* Variadic forwarding to LOG_* needs LOG_PRINTK; keep simple sink. */
	ARG_UNUSED(fmt);
}
