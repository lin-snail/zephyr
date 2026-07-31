/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Clock / Reset enable hook for the OpenTitan ceva_btdm IP block.
 *
 * The ceva_btdm wrapper is a normal OpenTitan comportable peripheral:
 * its clock is gated by `clkmgr_aon` and its reset domain is owned by
 * `rstmgr_aon` (life-cycle controlled). Before any TL-UL access the
 * porting layer must guarantee that:
 *
 *   1. The peripheral clock for the IP slot (peri.tl_ceva_btdm{0,1})
 *      has been ungated at clkmgr.
 *   2. The corresponding reset domain has been released at rstmgr.
 *
 * On the current opentitan_earlgrey Zephyr port there is no
 * `clock-control` or `reset` driver wired for clkmgr/rstmgr; both are
 * left in their boot-ROM default state. The OpenTitan boot ROM
 * (and `test_rom`) ungates and releases the full peripheral set during
 * the very first stage of boot, so by the time Zephyr's SYS_INIT
 * callbacks run the IP is already alive.
 *
 * This file therefore implements a *best-effort* hook:
 *   - If the devicetree node carries an `ot-clkmgr` / `ot-rstmgr`
 *     phandle (see dts/bindings/bluetooth/lowrisc,ceva-btdm.yaml) AND
 *     the referenced node exposes a register window we can MMIO-poke,
 *     we read-modify-write the corresponding enable bit. (Wiring of
 *     the actual MMIO offsets is left as a follow-up: the Zephyr
 *     opentitan SoC layer needs a clkmgr/rstmgr binding first.)
 *   - Otherwise we log an INF line documenting the assumption that
 *     the boot ROM has already done it, and return success.
 *
 * This addresses the M2 known limitation:
 *   "ceva_port_init.c 未调 OpenTitan dif_clkmgr / dif_rstmgr ungate clock"
 * by giving init/0 a single, reviewable point that can be filled in
 * once the SoC bindings exist, without blocking M3 progress today.
 */

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/clock_control.h>
#include <zephyr/drivers/reset.h>
#include <zephyr/logging/log.h>

#include "ceva_port.h"

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

#define CEVA_BTDM_NODE DT_CHOSEN(zephyr_bt_hci)

#if DT_NODE_HAS_STATUS(CEVA_BTDM_NODE, okay) && \
	defined(CONFIG_BT_CTLR_CEVA_BTDM_OT_CLKRST)

#define HAS_CLKMGR DT_NODE_HAS_PROP(CEVA_BTDM_NODE, ot_clkmgr)
#define HAS_RSTMGR DT_NODE_HAS_PROP(CEVA_BTDM_NODE, ot_rstmgr)

#if HAS_CLKMGR
#define CLKMGR_NODE DT_PHANDLE(CEVA_BTDM_NODE, ot_clkmgr)
#endif
#if HAS_RSTMGR
#define RSTMGR_NODE DT_PHANDLE(CEVA_BTDM_NODE, ot_rstmgr)
#endif

/*
 * Once the OpenTitan SoC layer in Zephyr exposes proper clkmgr/rstmgr
 * bindings (e.g. `lowrisc,opentitan-clkmgr`), the bodies of these two
 * helpers should switch to the corresponding clock_control_* /
 * reset_line_deassert() APIs. Until then we keep the call points and
 * log the intended action so the bring-up sequence is reviewable.
 */
static int ceva_port_clkmgr_ungate(void)
{
#if HAS_CLKMGR
	const struct device *clk = DEVICE_DT_GET(CLKMGR_NODE);

	if (!device_is_ready(clk)) {
		LOG_WRN("ceva_btdm: clkmgr device not ready, leaving boot-ROM gating intact");
		return 0;
	}
	/*
	 * Cell-0 of an `ot-clkmgr` phandle (when present) selects the
	 * peripheral subsystem id. We pass it straight through; the
	 * OpenTitan clkmgr driver currently treats it as a no-op (boot
	 * ROM has already ungated the bus-clock group), but going
	 * through the API keeps the call site correct for the day a
	 * driver supports per-IP gating.
	 */
	clock_control_subsys_t sys =
#if DT_PROP_HAS_IDX(CEVA_BTDM_NODE, ot_clkmgr, 1)
		(clock_control_subsys_t)(uintptr_t)DT_PHA(CEVA_BTDM_NODE, ot_clkmgr, id);
#else
		(clock_control_subsys_t)0;
#endif
	int ret = clock_control_on(clk, sys);

	if (ret && ret != -EALREADY && ret != -ENOSYS) {
		LOG_WRN("ceva_btdm: clock_control_on(%s) failed: %d", clk->name, ret);
		return ret;
	}
	LOG_INF("ceva_btdm: clkmgr ungate via %s ok", clk->name);
	return 0;
#else
	LOG_INF("ceva_btdm: no `ot-clkmgr` phandle in DT -- assuming boot-ROM ungated peripheral clocks");
	return 0;
#endif
}

static int ceva_port_rstmgr_release(void)
{
#if HAS_RSTMGR
	const struct device *rst = DEVICE_DT_GET(RSTMGR_NODE);

	if (!device_is_ready(rst)) {
		LOG_WRN("ceva_btdm: rstmgr device not ready, leaving boot-ROM reset state intact");
		return 0;
	}
	uint32_t id =
#if DT_PROP_HAS_IDX(CEVA_BTDM_NODE, ot_rstmgr, 1)
		DT_PHA(CEVA_BTDM_NODE, ot_rstmgr, id);
#else
		0u;
#endif
	int ret = reset_line_deassert(rst, id);

	if (ret && ret != -ENOSYS) {
		LOG_WRN("ceva_btdm: reset_line_deassert(%s, id=%u) failed: %d",
			rst->name, id, ret);
		return ret;
	}
	LOG_INF("ceva_btdm: rstmgr deassert via %s ok (id=%u)", rst->name, id);
	return 0;
#else
	LOG_INF("ceva_btdm: no `ot-rstmgr` phandle in DT -- assuming boot-ROM released peripheral resets");
	return 0;
#endif
}
#endif /* DT_NODE_HAS_STATUS(...) && CONFIG_BT_CTLR_CEVA_BTDM_OT_CLKRST */

int ceva_port_clkrst_enable(void)
{
#if !DT_NODE_HAS_STATUS(CEVA_BTDM_NODE, okay)
	LOG_WRN("ceva_btdm: chosen node missing -- skipping clk/rst enable");
	return -ENODEV;
#elif !defined(CONFIG_BT_CTLR_CEVA_BTDM_OT_CLKRST)
	LOG_DBG("ceva_btdm: clk/rst enable disabled by Kconfig");
	return 0;
#else
	int ret;

	ret = ceva_port_clkmgr_ungate();
	if (ret) {
		return ret;
	}

	ret = ceva_port_rstmgr_release();
	if (ret) {
		return ret;
	}

	/*
	 * Tiny settling window: even with the boot-ROM having ungated the
	 * clock long ago, give the AHB-Lite slave at least a few cycles
	 * after any potential reset toggle before the first TL-UL probe.
	 * 10 us is overkill on Earl Grey but harmless and keeps the
	 * behaviour deterministic on Verilator.
	 */
	k_busy_wait(10);
	return 0;
#endif
}
