// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU highmem accumulator smoke test -- Zephyr port.
// Target: opentitan_earlgrey (FPGA)
// Build:  west build -b opentitan_earlgrey samples/add_highmem/ --pristine
//
// Address scheme:
//   CORALNPU_BASE_ADDR = 0x40800000  (TOP_EARLGREY_CORALNPU_BASE_ADDR)
//   0x000000 - 0x0FFFFF : port0 / ITCM-like memory
//   0x100000 - 0x1FFFFF : port1 / DTCM-like memory
//   0x200000 - 0x200FFF : CoreCSR
//
// NPU firmware behaviour (add_highmem.h):
//   0x1000d4 : output value written by NPU (phase-1)
//   0x1000d8 : DONE_MAGIC = 0x0BADD00D then overwritten with return value
//   0x101000 : shared counter used by phase-2 loop (counts 2..257, then frozen)

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <stdint.h>
#include <stddef.h>

#include "longadd.h"

#define CORALNPU_BASE_ADDR       0x40800000u

// Highmem CoreCSR offsets. Do not use 0x18000. Do not do CSR remap.
#define CORALNPU_RESET_CTRL      0x00200000u
#define CORALNPU_PC_START        0x00200004u
#define CORALNPU_CORE_STATUS     0x00200008u

// NPU DTCM output/status offsets.
// FabricMux masks Ibex offset with 0xFFEFFFFF (clears bit20).
//   NPU 0x1000d4 (SRAM 0xd4)  <-> Ibex offset 0x1000d4  (output value)
//   NPU 0x1000d8 (SRAM 0xd8)  <-> Ibex offset 0x1000d8  (DONE_MAGIC / result)
#define CORALNPU_STATUS_OFFSET   0x001000d8u
#define CORALNPU_OUTPUT_OFFSET   0x001000d4u
#define CORALNPU_SHARED_OFFSET   0x00101000u

#define CORALNPU_DONE_MAGIC      0x0BADD00Du
#define CORALNPU_NUM_OUTPUTS     5u

// Timing constants. fpga: 1000u, sim: 1u
#define CORALNPU_BOOT_DELAY_US   1000u
#define CORALNPU_POLL_STEP_US    10u
#define CORALNPU_POLL_TIMEOUT_US 2000u

// ---------------------------------------------------------------------------
// Zephyr MMIO helpers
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

// ---------------------------------------------------------------------------
// Load CoralNPU firmware into ITCM while the core is held in reset.
// ---------------------------------------------------------------------------
static void coralnpu_load_firmware(void)
{
    npu_write32(CORALNPU_RESET_CTRL, 0x1u);  // reset=1, cg=0: clock on
    k_busy_wait(10u);

    printk("coralnpu fw-load: writing %u words to ITCM\n",
           (unsigned)CORALNPU_FW_WORDS);

    for (size_t i = 0; i < CORALNPU_FW_WORDS; ++i) {
        npu_write32((uint32_t)(i * sizeof(uint32_t)), coralnpu_fw[i]);
    }

    printk("coralnpu fw-load: all %u words written OK\n",
           (unsigned)CORALNPU_FW_WORDS);
    // Note: do NOT pre-write to DTCM here. Ibex DTCM writes hang while
    // the NPU is held in reset.
}

// ---------------------------------------------------------------------------
// Start NPU through highmem CoreCSR at offset 0x200000.
// ---------------------------------------------------------------------------
static void coralnpu_start(void)
{
    npu_write32(CORALNPU_RESET_CTRL, 0x1u);   // reset asserted
    npu_write32(CORALNPU_PC_START,   0x00000000u);
    k_busy_wait(10u);
    npu_write32(CORALNPU_RESET_CTRL, 0x0u);   // release reset
    printk("coralnpu: core released (reset deasserted)\n");
}

// ---------------------------------------------------------------------------
// Wait for NPU Phase-1 completion.  Halt NPU before polling because
// FabricArbiter gives NPU DBUS strict priority.
// ---------------------------------------------------------------------------
//static uint32_t coralnpu_wait_done(void)
//{
//    k_busy_wait(CORALNPU_BOOT_DELAY_US);
//
//    // Halt NPU: reset=1, clock still running.
//    //npu_write32(CORALNPU_RESET_CTRL, 0x1u);
//    k_busy_wait(10u);
//
//    printk("coralnpu: NPU halted, polling DONE_MAGIC at 0x%08x...\n",
//           CORALNPU_STATUS_OFFSET);
//    uint32_t elapsed_us = 0u;
//    uint32_t status = 0u;
//
//    while (elapsed_us < CORALNPU_POLL_TIMEOUT_US) {
//        status = npu_read32(CORALNPU_STATUS_OFFSET);
//        if (status == CORALNPU_DONE_MAGIC) break;
//        k_busy_wait(CORALNPU_POLL_STEP_US);
//        elapsed_us += CORALNPU_POLL_STEP_US;
//    }
//
//    printk("coralnpu: poll done after ~%u us, status=0x%08x\n",
//           elapsed_us, status);
//
//    for (uint32_t i = 0u; i < CORALNPU_NUM_OUTPUTS; ++i) {
//        uint32_t v = npu_read32(
//            CORALNPU_OUTPUT_OFFSET + i * sizeof(uint32_t));
//        printk("coralnpu (early-peek) output[%u] = 0x%08x\n", i, v);
//    }
//
//    return status;
//}
//
//// ---------------------------------------------------------------------------
//// Verify Phase-1 output values.
//// ---------------------------------------------------------------------------
//static void coralnpu_check_outputs(void)
//{
//    printk("=== CoralNPU output verification ===\n");
//
//    for (uint32_t i = 0u; i < CORALNPU_NUM_OUTPUTS; ++i) {
//        uint32_t val = npu_read32(
//            CORALNPU_OUTPUT_OFFSET + i * sizeof(uint32_t));
//        printk("coralnpu output[%u] = 0x%08x (%u)\n", i, val, val);
//    }
//}

// ---------------------------------------------------------------------------
// Interleaved DTCM write+read loop for waveform.
// ---------------------------------------------------------------------------
#define CORALNPU_WRITE_BASE  0x00100120u
#define CORALNPU_WRITE_END   0x00100200u
#define CORALNPU_WRITE_STEP  4u
#define CORALNPU_WRITE_WORDS \
    ((CORALNPU_WRITE_END - CORALNPU_WRITE_BASE) / CORALNPU_WRITE_STEP + 1u)

static void coralnpu_waveform_loop(void)
{
    printk("=== CoralNPU interleaved write[0x%08x~0x%08x] / read[0x%08x] ===\n",
           CORALNPU_WRITE_BASE, CORALNPU_WRITE_END, CORALNPU_SHARED_OFFSET);

    volatile uint32_t sink = 0u;
    uint32_t counter   = 0u;
    uint32_t write_idx = 0u;

    while (1u) {
        // Write one incrementing value to the next address.
        uint32_t off = CORALNPU_WRITE_BASE
            + write_idx * CORALNPU_WRITE_STEP;
        npu_write32(off, counter);
        counter++;
        write_idx++;
        if (write_idx >= CORALNPU_WRITE_WORDS) {
            write_idx = 0u;
        }

        // Read NPU live counter.
        uint32_t val = npu_read32(CORALNPU_SHARED_OFFSET);
        sink ^= val;
    }
}

// ---------------------------------------------------------------------------
// Halt-and-read DTCM loop.
// ---------------------------------------------------------------------------
static void coralnpu_halt_and_read_loop(void)
{
    printk("=== CoralNPU DTCM read: 0x%08x ===\n",
           CORALNPU_SHARED_OFFSET);

    volatile uint32_t val = 0u;
    volatile uint32_t counter = 0u;

    while (1u) {
        k_busy_wait(CORALNPU_BOOT_DELAY_US);
        k_busy_wait(10u);
        counter++;
        k_busy_wait(1000u);
        val = npu_read32(CORALNPU_SHARED_OFFSET);
        printk("npu loop: rd 0x%08x from 0x%08x (counter=%u)\n",
               val, CORALNPU_SHARED_OFFSET, counter);
        k_busy_wait(10u);
    }
}

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------
int main(void)
{
    printk("coralnpu: highmem scheme-6 smoke test\n");
    printk("coralnpu: base = 0x%08x\n", CORALNPU_BASE_ADDR);
    printk("coralnpu: reset ctrl offset = 0x%08x\n", CORALNPU_RESET_CTRL);
    printk("coralnpu: pc_start offset   = 0x%08x\n", CORALNPU_PC_START);
    printk("coralnpu: status offset     = 0x%08x\n", CORALNPU_STATUS_OFFSET);
    printk("coralnpu: output offset     = 0x%08x\n", CORALNPU_OUTPUT_OFFSET);

    // 1. Load NPU firmware into ITCM.
    coralnpu_load_firmware();

    // 2. Start NPU through highmem CoreCSR.
    coralnpu_start();

    //// 3. Wait for Phase-1 completion.
    //uint32_t status = coralnpu_wait_done();
    //if (status != CORALNPU_DONE_MAGIC) {
    //    printk("coralnpu Phase-1 FAIL: status=0x%08x (expected 0x%08x)\n",
    //           status, CORALNPU_DONE_MAGIC);
    //} else {
    //    printk("coralnpu: Phase-1 DONE_MAGIC OK\n");
    //}
//
    //// 4. Verify Phase-1 output values.
    //coralnpu_check_outputs();

    // 5. Enter waveform / halt-and-read loop.
    // coralnpu_waveform_loop();
    coralnpu_halt_and_read_loop();

    printk("coralnpu: unreachable PASS\n");
    return 0;
}