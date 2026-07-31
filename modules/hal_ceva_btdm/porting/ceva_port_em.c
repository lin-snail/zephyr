/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Exchange Memory (EM) mapping for the CEVA controller.
 *
 * On a real CEVA-licensed SoC the EM is a tightly-coupled SRAM at a
 * fixed physical address inside the IP. On OpenTitan it is exposed as
 * a TL-UL window of the ceva_btdm IP block, advertised in the
 * devicetree node as the second `reg` entry with name "em".
 *
 * The CEVA C source typically references the EM through a single base
 * symbol `EM_BASE_ADDR` (or `_em_base`) plus per-region offsets defined
 * in ip/em/api/em_map.h, ip/ble/ll/api/em_map_ble.h, etc. We provide
 * that base symbol here.
 *
 * NOTE: When the linker complains about `multiple definition of
 * EM_BASE_ADDR` because some CEVA platform file already supplies one,
 * delete that platform file (it lives under plf/refip or plf/bluegrip
 * and is intentionally NOT compiled in this build).
 */

#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <zephyr/device.h>
#include <zephyr/sys/device_mmio.h>
#include <zephyr/logging/log.h>

#include "ceva_port.h"

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

#define CEVA_BTDM_NODE DT_CHOSEN(zephyr_bt_hci)

#if DT_NODE_HAS_STATUS(CEVA_BTDM_NODE, okay)

/*
 * MMIO mappings.
 *
 * The OpenTitan ceva_btdm IP exposes a single 128 KiB TL-UL slave
 * window (DT reg-size 0x20000). Per vendor RTL
 * (rw_dm_ahb_if/verilog/rtl/rw_dm_ahb_if.v + the OT wrapper
 * ceva_btdm_tlul_to_ahb.sv with AhbAddrW=16, i.e. 17-bit haddr), the
 * window is split exactly in half:
 *   haddr[16]=0  ->  register file (DM/BT/BLE), lower 64 KiB
 *   haddr[16]=1  ->  Exchange Memory,           upper 64 KiB
 * We map the whole window once and split it via CEVA_PORT_EM_OFFSET
 * (Kconfig, default 0x10000).
 */
DEVICE_MMIO_TOPLEVEL_STATIC(ceva_btdm_regs, CEVA_BTDM_NODE);

/* EM region inside the ceva_btdm TL-UL window. The default is read
 * from CONFIG_BT_CTLR_CEVA_BTDM_EM_OFFSET (verified against vendor RTL
 * to be 0x10000 on rw-dm-hw-v11_00_03 -- see Kconfig help for the
 * derivation). Override here only if your IP variant differs.
 */
#ifndef CEVA_PORT_EM_OFFSET
#ifdef CONFIG_BT_CTLR_CEVA_BTDM_EM_OFFSET
#define CEVA_PORT_EM_OFFSET ((uintptr_t)CONFIG_BT_CTLR_CEVA_BTDM_EM_OFFSET)
#else
#define CEVA_PORT_EM_OFFSET 0x10000u
#endif
#endif

/*
 * Invariants derived from vendor RTL (see Kconfig help). If any of
 * these trip, either the IP changed (re-derive) or somebody overrode
 * CEVA_PORT_EM_OFFSET incorrectly.
 *   1. Must be a power-of-two aligned page (>= 4 KiB).
 *   2. Must equal half the TL-UL window for current rw-dm-hw v11.x
 *      (haddr[16] selects reg vs EM). Stored as the documented value
 *      0x10000; loosened to "at least 0x10000" so future IP variants
 *      with wider AhbAddrW remain accepted with a Kconfig override.
 *   3. EM region must fit inside the DT-declared MMIO window.
 */
BUILD_ASSERT((CEVA_PORT_EM_OFFSET & 0xFFFu) == 0,
	     "CEVA_PORT_EM_OFFSET must be 4 KiB aligned");
BUILD_ASSERT(CEVA_PORT_EM_OFFSET >= 0x10000u,
	     "CEVA_PORT_EM_OFFSET below vendor-RTL minimum 0x10000 -- "
	     "EM_BASE_ADDR would overlap the DM/BT/BLE register file. "
	     "See Kconfig help BT_CTLR_CEVA_BTDM_EM_OFFSET for derivation.");
BUILD_ASSERT(CEVA_PORT_EM_OFFSET < DT_REG_SIZE_BY_NAME(CEVA_BTDM_NODE, regs),
	     "CEVA_PORT_EM_OFFSET past end of ceva_btdm MMIO window");

uintptr_t EM_BASE_ADDR;          /* CEVA expects a writable global. */
uintptr_t REG_BTDM_BASE_ADDR;    /* Some CEVA branches use this name. */

int ceva_port_em_init(void)
{
	DEVICE_MMIO_TOPLEVEL_MAP(ceva_btdm_regs, K_MEM_CACHE_NONE);

	REG_BTDM_BASE_ADDR = (uintptr_t)DEVICE_MMIO_TOPLEVEL_GET(ceva_btdm_regs);
	EM_BASE_ADDR       = REG_BTDM_BASE_ADDR + CEVA_PORT_EM_OFFSET;

	LOG_INF("ceva_btdm regs @ %p, EM @ %p (offset 0x%x)",
		(void *)REG_BTDM_BASE_ADDR, (void *)EM_BASE_ADDR,
		(unsigned)CEVA_PORT_EM_OFFSET);
	return 0;
}

#else /* !okay */

uintptr_t EM_BASE_ADDR;
uintptr_t REG_BTDM_BASE_ADDR;

int ceva_port_em_init(void)
{
	LOG_ERR("No `chosen { zephyr,bt-hci }` node -- EM cannot be mapped");
	return -ENODEV;
}

#endif
