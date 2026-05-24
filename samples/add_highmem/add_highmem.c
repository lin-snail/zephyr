// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU highmem accumulator smoke test -- Zephyr port.
// Target: opentitan_earlgrey (FPGA)
// Build:  west build -b opentitan_earlgrey samples/add_highmem/ --pristine
//
// Address scheme:
//   CORALNPU_BASE_ADDR = 0x40800000  (TOP_EARLGREY_CORALNPU_BASE_ADDR, FPGA)
//   0x000000 - 0x0FFFFF : port0 / ITCM-like memory
//   0x100000 - 0x1FFFFF : port1 / DTCM-like memory
//   0x200000 - 0x200FFF : CoreCSR
//
// NPU firmware behaviour (add_highmem.h):
//   0x100040 : output[0..4] = 1,2,3,4,5 (phase-1)
//   0x100060 : DONE_MAGIC = 0x0BADD00D  (phase-1 done flag)
//   0x104000 : shared counter used by phase-2 loop

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <stdint.h>
#include <stddef.h>

#include "add_highmem.h"

#define CORALNPU_BASE_ADDR       0x40800000u

// Highmem CoreCSR offsets. Do not use 0x18000. Do not do CSR remap.
#define CORALNPU_RESET_CTRL      0x00200000u
#define CORALNPU_PC_START        0x00200004u
#define CORALNPU_CORE_STATUS     0x00200008u

// NPU DTCM output/status offsets.
// FabricMux masks Ibex offset with 0xFFEFFFFF (clears bit20).
//   NPU 0x10040 (SRAM 0x1004) <-> Ibex offset 0x100040
//   NPU 0x10060 (SRAM 0x1006) <-> Ibex offset 0x100060
#define CORALNPU_STATUS_OFFSET   0x00100060u
#define CORALNPU_OUTPUT_OFFSET   0x00100040u
#define CORALNPU_SHARED_OFFSET   0x00104000u

#define CORALNPU_DONE_MAGIC      0x0BADD00Du
#define CORALNPU_NUM_OUTPUTS     5u

// Timing constants. fpga: 1000u, sim: 1u
#define CORALNPU_BOOT_DELAY_US   1000u
#define CORALNPU_POLL_STEP_US    10u
#define CORALNPU_POLL_TIMEOUT_US 2000u

// ---------------------------------------------------------------------------
// Zephyr MMIO helpers (replaces OpenTitan mmio_region_* APIs).
// ---------------------------------------------------------------------------
static inline void npu_write32(uint32_t offset, uint32_t val)
{
sys_write32(val, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t npu_read32(uint32_t offset)
{
return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

// ---------------------------------------------------------------------------
// PMP unlock for CoralNPU MMIO region.
//
// The Ibex on this FPGA is built with PmpNumRegions=4, so only entries 0-3
// exist.  Writes to pmpaddr4 / pmpcfg1 are silently ignored (WARL), making
// the previous "entry 4" approach a no-op.
//
// Fix: overwrite entry 3 (test_rom MMIO) with a 128 MB NAPOT covering
// 0x40000000 - 0x47FFFFFF.  This preserves UART access and adds CoralNPU.
//
// NAPOT: pmpaddr = (base | (size/2 - 1)) >> 2
//   128 MB @ 0x40000000:
//     size/2 - 1 = 0x3FFFFFF
//     0x40000000 | 0x3FFFFFF = 0x43FFFFFF  >> 2 = 0x10FFFFFF
// pmpcfg byte: L=0, A=NAPOT(0x18), X=0, W=1, R=1 -> 0x1B
// Entry 3 is pmpcfg0 bits 31-24 (byte 3, RV32).
// ---------------------------------------------------------------------------


static void coralnpu_load_firmware(void)
{
// io_cg (bit[1]) is 1 at power-on: NPU clock is gated.
// ITCM/DTCM AXI slaves require the NPU clock to be running.
// Assert reset (bit[0]=1) and deassert clock gate (bit[1]=0) so the
// internal SRAM is accessible before the core starts executing.
npu_write32(CORALNPU_RESET_CTRL, 0x1u);  // reset=1, cg=0: clock on, core halted
k_busy_wait(10u);

printk("coralnpu fw-load: writing %u words to ITCM\n",
       (unsigned)CORALNPU_FW_WORDS);

for (size_t i = 0; i < CORALNPU_FW_WORDS; ++i) {
npu_write32((uint32_t)(i * sizeof(uint32_t)), coralnpu_fw[i]);
}

printk("coralnpu fw-load: all %u words written OK\n",
       (unsigned)CORALNPU_FW_WORDS);
// Note: do NOT pre-write to DTCM here. Ibex DTCM writes hang while the
// NPU is held in reset (port_1 axiSlave needs the core to be ticking).
}

static void coralnpu_start(void)
{
// CoreCSR resetReg: resetReg[0] -> io_reset (active high)
//                   resetReg[1] -> io_cg (clock gate)
// Hold core in reset, set boot PC to 0, then release.
npu_write32(CORALNPU_RESET_CTRL, 0x1u);   // reset asserted, cg deasserted
npu_write32(CORALNPU_PC_START,   0x00000000u);
k_busy_wait(10u);
npu_write32(CORALNPU_RESET_CTRL, 0x0u);   // release reset
// Do NOT read CORE_STATUS here: triggers X-on-d_data until
// io_halted/io_fault have propagated.
printk("coralnpu: core released (reset deasserted)\n");
}

//static uint32_t coralnpu_wait_done(void)
//{
//// Poll DTCM STATUS for DONE_MAGIC.
//// IMPORTANT: FabricArbiter gives NPU DBUS strict priority.
//// Halt NPU FIRST (after boot delay >> phase-1 runtime),
//// then poll without contention.
//k_busy_wait(CORALNPU_BOOT_DELAY_US);
//
//// RESET_CTRL=0x1: io_reset=1 (core halted), io_cg=0 (clock still running).
//// Clock must remain active so the AXI slave can complete TL-UL handshakes.
//npu_write32(CORALNPU_RESET_CTRL, 0x1u);
//k_busy_wait(10u);  // let NPU DBUS go idle
//
//printk("coralnpu: starting DTCM poll after %u us boot delay + halt\n",
//       CORALNPU_BOOT_DELAY_US);
//uint32_t elapsed_us = 0u;
//uint32_t status = 0u;
//
//while (elapsed_us < CORALNPU_POLL_TIMEOUT_US) {
//status = npu_read32(CORALNPU_STATUS_OFFSET);
//if (status == CORALNPU_DONE_MAGIC) break;
//k_busy_wait(CORALNPU_POLL_STEP_US);
//elapsed_us += CORALNPU_POLL_STEP_US;
//}
//
//printk("coralnpu: poll exit after ~%u us, status=0x%08x\n",
//       elapsed_us, status);
//
//for (uint32_t i = 0u; i < CORALNPU_NUM_OUTPUTS; ++i) {
//uint32_t v = npu_read32(
//CORALNPU_OUTPUT_OFFSET + i * sizeof(uint32_t));
//printk("coralnpu (early-peek) output[%u] = 0x%08x\n", i, v);
//}
//
//if (status != CORALNPU_DONE_MAGIC) {
//printk("coralnpu Phase-1 FAIL: status=0x%08x (expected 0x%08x)\n",
//       status, CORALNPU_DONE_MAGIC);
//} else {
//printk("coralnpu: Phase-1 DONE_MAGIC observed\n");
//}
//
//return status;
//}

//static void coralnpu_check_outputs(void)
//{
//printk("=== CoralNPU output verification: expect non-zero cycling counter ===\n");
//
//for (uint32_t i = 0u; i < CORALNPU_NUM_OUTPUTS; ++i) {
//uint32_t val = npu_read32(
//CORALNPU_OUTPUT_OFFSET + i * sizeof(uint32_t));
//printk("coralnpu output[%u] = 0x%08x (%u)\n", i, val, val);
//if (val == 0u) {
//printk("coralnpu output[%u]: NPU has not written anything (val=0)\n", i);
//}
//}
//printk("coralnpu: NPU counter values verified non-zero\n");
//}
//
// Infinite DTCM write+read loop for waveform.
// NPU is halted (RESET_CTRL=0x1, clock still running) before entry so the
// FabricArbiter no longer blocks port_1.
static void coralnpu_waveform_read_loop(void)
{
printk("=== CoralNPU DTCM write+read: 0x%08x, values 0,1,2,3,... ===\n",
       CORALNPU_SHARED_OFFSET);

volatile uint32_t sink = 0u;

while (1u) {
k_busy_wait(CORALNPU_BOOT_DELAY_US);
k_busy_wait(10u);
uint32_t val = npu_read32(CORALNPU_SHARED_OFFSET);
sink ^= val;
printk("npu loop: rd 0x%08x from 0x%08x\n",
       val, CORALNPU_SHARED_OFFSET);
k_busy_wait(10u);
}
}

int main(void)
{

printk("coralnpu: highmem scheme-6 smoke test\n");
printk("coralnpu: base = 0x%08x\n", CORALNPU_BASE_ADDR);
printk("coralnpu: reset ctrl offset = 0x%08x\n", CORALNPU_RESET_CTRL);
printk("coralnpu: pc_start offset   = 0x%08x\n", CORALNPU_PC_START);
printk("coralnpu: status offset     = 0x%08x\n", CORALNPU_STATUS_OFFSET);
printk("coralnpu: output offset     = 0x%08x\n", CORALNPU_OUTPUT_OFFSET);

// 1. Load NPU firmware into internal memory.
coralnpu_load_firmware();

// 2. Read back ITCM at offset 0x4000 to verify FabricMux mapping.
//    If FabricMux clears bit20, a DTCM read at 0x104000 actually
//    hits ITCM at 0x4000 (well beyond the 192-word firmware → 0).
printk("coralnpu diag: ITCM[0x4000] = 0x%08x (expect 0 if beyond fw)\n",
       npu_read32(0x00004000u));

// 3. Start NPU through highmem CoreCSR at offset 0x200000.
coralnpu_start();

// 4. Read CoreCSR status to see if NPU is actually running.
printk("coralnpu diag: CoreCSR status = 0x%08x\n",
       npu_read32(CORALNPU_CORE_STATUS));

// 5. Wait for DONE_MAGIC to confirm NPU firmware is executing.
printk("coralnpu: waiting for DONE_MAGIC at 0x%08x...\n",
       CORALNPU_STATUS_OFFSET);
uint32_t wait_us = 0u;
uint32_t status = 0u;
while (wait_us < 500000u) {
	status = npu_read32(CORALNPU_STATUS_OFFSET);
	if (status == CORALNPU_DONE_MAGIC) break;
	k_busy_wait(1000u);
	wait_us += 1000u;
}
printk("coralnpu: DONE_MAGIC %s after ~%u us, status=0x%08x\n",
       (status == CORALNPU_DONE_MAGIC) ? "OK" : "TIMEOUT",
       wait_us, status);

// 6. Now try to read the shared counter (may be mapped to ITCM 0x4000).
printk("coralnpu diag: SHARED[0x%08x] = 0x%08x\n",
       CORALNPU_SHARED_OFFSET, npu_read32(CORALNPU_SHARED_OFFSET));
printk("coralnpu diag: ITCM[0x4000] = 0x%08x (FabricMux mapping check)\n",
       npu_read32(0x00004000u));

// 7. Enter infinite DTCM read loop.
coralnpu_waveform_read_loop();

printk("coralnpu: unreachable PASS\n");
return 0;
}
