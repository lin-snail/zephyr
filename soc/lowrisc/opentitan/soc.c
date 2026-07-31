/*
 * Copyright (c) 2023 Rivos Inc.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/arch/cpu.h>
#include <zephyr/arch/riscv/csr.h>
#include <zephyr/devicetree.h>
#include <zephyr/init.h>
#include <zephyr/irq.h>
#include <zephyr/sys/util.h>

/* OpenTitan power management regs. */
#define PWRMGR_BASE (DT_REG_ADDR(DT_NODELABEL(pwrmgr)))
#define PWRMGR_CFG_CDC_SYNC_REG_OFFSET  0x018
#define PWRMGR_RESET_EN_REG_OFFSET      0x02c
#define PWRMGR_RESET_EN_WDOG_SRC_MASK   0x002

/*
 * Ibex rv_timer peripheral registers.
 *
 * BUG FIX: DT_REG_ADDR(DT_NODELABEL(mtimer)) returns 0x40100110 which is the
 * address of the TIMER_V_LOWER0 (mtime) register, NOT the rv_timer peripheral
 * base address.  All CTRL/CFG/INTR_ENABLE offsets are relative to the
 * peripheral base 0x40100000.  Using the mtime address as base causes every
 * control-register write to land at the wrong address (e.g. CTRL ends up at
 * 0x40100114 instead of 0x40100004), silently leaving the timer unconfigured.
 */
#define RV_TIMER_BASE                   0x40100000UL
#define RV_TIMER_CTRL_REG_OFFSET        0x004
#define RV_TIMER_INTR_ENABLE_REG_OFFSET 0x100
#define RV_TIMER_CFG0_REG_OFFSET        0x10c
#define RV_TIMER_CFG0_PRESCALE_MASK     0xfff
#define RV_TIMER_CFG0_PRESCALE_OFFSET   0
#define RV_TIMER_CFG0_STEP_MASK         0xff
#define RV_TIMER_CFG0_STEP_OFFSET       16
#define RV_TIMER_LOWER0_OFFSET          0x110
#define RV_TIMER_UPPER0_OFFSET          0x114
#define RV_TIMER_COMPARE_LOWER0_OFFSET  0x118
#define RV_TIMER_COMPARE_UPPER0_OFFSET  0x11c

/*
 * Prescaler for CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC = 1 000 000 Hz (1 MHz).
 * On this FPGA image, rv_timer is clocked from the 12 MHz peripheral clock.
 * prescaler = (RV_TIMER_HZ / TIMER_HZ) - 1 = (12 000 000 / 1 000 000) - 1 = 11.
 * step = 1 (increment mtime by 1 every (prescaler+1) rv_timer cycles).
 */
#define RV_TIMER_CFG0_PRESCALE_VAL  11
#define RV_TIMER_CFG0_STEP_VAL       1

#define IBEX_INTERNAL_NMI_MCAUSE        0x7fffffe0UL
#define IBEX_EXTERNAL_NMI_CAUSE         31UL

static void ibex_internal_nmi_isr(const void *arg)
{
	ARG_UNUSED(arg);
}

unsigned long __soc_handle_irq(unsigned long mcause)
{
	if (mcause == IBEX_INTERNAL_NMI_MCAUSE) {
		return IBEX_EXTERNAL_NMI_CAUSE;
	}

	if (mcause < 32UL) {
		csr_read_clear(mip, 1UL << mcause);
	}

	return mcause;
}

void soc_early_init_hook(void)
{
/* Enable the watchdog reset (bit 1). */
sys_write32(2u, PWRMGR_BASE + PWRMGR_RESET_EN_REG_OFFSET);
/* Write CFG_CDC_SYNC to commit change. */
sys_write32(1u, PWRMGR_BASE + PWRMGR_CFG_CDC_SYNC_REG_OFFSET);
/* Poll CFG_CDC_SYNC register until it reads 0. */
while (sys_read32(PWRMGR_BASE + PWRMGR_CFG_CDC_SYNC_REG_OFFSET)) {
}

/*
 * Initialise the rv_timer so it behaves as a standard RISC-V
 * machine timer ticking at CONFIG_SYS_CLOCK_HW_CYCLES_PER_SEC.
 *
 * Steps (order matters):
 *  1. Stop the timer before touching configuration.
 *  2. Reset mtime to 0 to start from a known state.
 *  3. Set mtimecmp to MAX to prevent an immediate compare-match
 *     interrupt before the Zephyr timer ISR is set up.
 *  4. Configure prescaler so the timer ticks at 1 MHz.
 *  5. Enable the per-hart timer interrupt in rv_timer.
 *  6. Start the timer.
 */

/* 1. Stop timer. */
sys_write32(0u, RV_TIMER_BASE + RV_TIMER_CTRL_REG_OFFSET);

/* 2. Reset mtime to 0. */
sys_write32(0u, RV_TIMER_BASE + RV_TIMER_LOWER0_OFFSET);
sys_write32(0u, RV_TIMER_BASE + RV_TIMER_UPPER0_OFFSET);

/* 3. Set mtimecmp to 0xFFFFFFFF_FFFFFFFF to prevent immediate IRQ. */
sys_write32(0xFFFFFFFFu, RV_TIMER_BASE + RV_TIMER_COMPARE_UPPER0_OFFSET);
sys_write32(0xFFFFFFFFu, RV_TIMER_BASE + RV_TIMER_COMPARE_LOWER0_OFFSET);

/* 4. Set prescaler and step (CFG0). */
sys_write32(
(RV_TIMER_CFG0_STEP_VAL       << RV_TIMER_CFG0_STEP_OFFSET) |
(RV_TIMER_CFG0_PRESCALE_VAL   << RV_TIMER_CFG0_PRESCALE_OFFSET),
RV_TIMER_BASE + RV_TIMER_CFG0_REG_OFFSET);

/* 5. Enable timer interrupt for hart 0. */
sys_write32(1u, RV_TIMER_BASE + RV_TIMER_INTR_ENABLE_REG_OFFSET);

/* 6. Start timer. */
sys_write32(1u, RV_TIMER_BASE + RV_TIMER_CTRL_REG_OFFSET);

IRQ_CONNECT(IBEX_EXTERNAL_NMI_CAUSE, 0, ibex_internal_nmi_isr, NULL, 0);
}
