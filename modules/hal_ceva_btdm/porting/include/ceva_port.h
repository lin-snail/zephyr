/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Internal porting-layer header for the CEVA RivieraWaves BT5.2 controller
 * running on top of Zephyr / OpenTitan ceva_btdm IP.
 *
 * Public symbols here are consumed only by:
 *   - drivers/bluetooth/hci/hci_ceva_btdm.c
 *   - modules/hal_ceva_btdm/porting/ceva_port_*.c
 */

#ifndef CEVA_PORT_H_
#define CEVA_PORT_H_

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/sys/atomic.h>

#ifndef CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL
#define CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL 3
#endif

#ifndef CONFIG_BT_CTLR_CEVA_BTDM_RX_STACK_SIZE
#define CONFIG_BT_CTLR_CEVA_BTDM_RX_STACK_SIZE 2048
#endif

#ifndef CONFIG_BT_CTLR_CEVA_BTDM_RX_PRIO
#define CONFIG_BT_CTLR_CEVA_BTDM_RX_PRIO -2
#endif

#ifndef CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_ENV
#define CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_ENV 2048
#endif

#ifndef CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_MSG
#define CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_MSG 8192
#endif

#ifndef CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_NON_RETENTION
#define CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_NON_RETENTION 4096
#endif

#ifndef CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_RETENTION
#define CONFIG_BT_CTLR_CEVA_BTDM_KE_HEAP_RETENTION 2048
#endif

#ifndef CONFIG_BT_CTLR_CEVA_BTDM_EM_OFFSET
#define CONFIG_BT_CTLR_CEVA_BTDM_EM_OFFSET 0x10000
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Top-level controller bring-up                                      */
/* ------------------------------------------------------------------ */

/**
 * Wake the CEVA scheduler thread (calls rwip_schedule()).
 * Safe from ISR or thread context.
 */
void ceva_port_sched_wake(void);    //// 唤醒 CEVA 调度线程(give 信号量)

/**
 * One-time controller bring-up: clocks/reset, EM map, ke_init,
 * rwip_init, IRQ wiring, scheduler thread. Idempotent.
 *
 * Returns 0 on success, negative errno on failure.
 */
int ceva_port_init(void);     // ★ 一键开机:时钟/复位/EM/ke/rwip/IRQ/线程

/**
 * T8.11d: Return the current IP_RADIOCNTL1 readback value.
 * Usable after console is ready (called from HCI driver open path).
 */
uint32_t ceva_port_radiocntl1_readback(void);       // 读回 RADIOCNTL1 当前值(验收用)

/**
 * DM-M1 two-core sim helper: pin the BR/EDR native clock (CLKN) to a fixed
 * value via rwip_time_set(), so two independently-booted cores share the same
 * page/page-scan frequency-hopping phase.
 *
 * BR/EDR page hopping frequency = f((CLKN + CS-CLKOFF) mod 2^28); CLKN is the
 * free-running hardware slot clock (rwip_time_get().hs reads ip_slotclk). Two
 * cores boot at different instants, so their CLKNs are out of phase and their
 * page (TX) vs page-scan (RX) hop channels never coincide — the acceptor
 * receives the bits but the access-code correlator is tuned to a different
 * channel and never declares sync. Under the lockstep-aligned two-core sim,
 * calling this on both cores just before BR activity collapses the CLKN phase
 * difference so the hop sequences rendezvous.
 *
 * @param clkn_hs  Half-slot value to load into CLKN (e.g. 0).
 * @return 0 on success, negative errno if the controller is not yet inited.
 */
int ceva_port_clkn_align(uint32_t clkn_hs); // 把 BR/EDR 本地时钟(CLKN)钉到固定值

/**
 * Read back the current CLKN (rwip_time_get().hs) — for diagnostics/logging,
 * lets two-core runs print and compare each core's native clock.
 */
uint32_t ceva_port_clkn_get(void); // 读回 CLKN 当前值(诊断用)

/**
 * Best-effort: ungate the ceva_btdm IP clock and release its reset
 * via OpenTitan clkmgr/rstmgr (when wired through devicetree). Safe
 * to call before any MMIO access. Implementation in ceva_port_clkrst.c.
 */
int ceva_port_clkrst_enable(void);   // 开 CEVA IP 的时钟、放复位

/* ------------------------------------------------------------------ */
/* Fake EIF -- the bridge between Zephyr HCI driver and CEVA hci_tl.  */
/* ------------------------------------------------------------------ */

/**
 * Push an HCI byte stream (H:4 framed) from the Zephyr HCI driver
 * into the CEVA controller. Mirrors what a real UART RX would deliver.
 *
 * Called from hci_ceva_btdm.c:ceva_send().
 */
int ceva_port_eif_h2c_push(const uint8_t *data, size_t len); // 向 CEVA 控制器推送 HCI 字节流

/**
 * Callback type used by the porting layer to deliver an H:4-framed
 * byte stream from the CEVA controller back to the Zephyr HCI driver.
 */
typedef void (*ceva_port_c2h_cb_t)(const uint8_t *data, size_t len, void *ctx);// 回调函数类型

/**
 * Register the upstream callback (driver -> bt_recv path).
 * Pass NULL to unregister.
 */
void ceva_port_eif_c2h_register(ceva_port_c2h_cb_t cb, void *ctx);//意思:"CEVA 控制器以后有数据要给 Host 时,请调用 my_handler,我把 ctx 也传回给你。"

#if defined(CONFIG_CEVA_PORT_HCI_BYPASS_EIF)
/**
 * Queue one complete HCI packet for processing on the CEVA scheduler thread.
 * The packet excludes the H:4 type byte but includes its native HCI header.
 */
int ceva_port_hci_direct_inject(uint8_t type, const uint8_t *data, size_t len);

/** Drain all queued Direct Inject packets. CEVA scheduler thread only. */
void ceva_port_hci_direct_drain(void);

/** Record an intentional fallback to the legacy EIF Host-to-Controller path. */
void ceva_port_hci_direct_note_eif_fallback(void);

/** Print acceptance counters for the Direct Inject path. */
void ceva_port_hci_direct_stats_log(void);
#endif

/* ------------------------------------------------------------------ */
/* Misc shared state                                                  */
/* ------------------------------------------------------------------ */

extern struct k_sem ceva_port_sched_sem;

#if defined(CONFIG_BT_CTLR_CEVA_BTDM_MMIO_TRACE)   //// trace 函数声明(只在 trace 开时)
void ceva_port_trace_access(const char *op, uintptr_t raw, uintptr_t mapped,
				    uint32_t value, uint8_t width);
#endif

#ifdef __cplusplus
}
#endif

#endif /* CEVA_PORT_H_ */
