// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU chip-level firmware-load test.
//
// Writes the coralnpu_fw[] payload from coralnpu.h into the CoralNPU
// ITCM word-by-word through the TL-UL bridge, seeds the DTCM input buffers,
// releases the NPU reset, then reads the output vector back through Ibex.

#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "coralnpu.h"

// CoralNPU peripheral base address in top_earlgrey (peri xbar).
#define CORALNPU_BASE_ADDR 0x40560000u

// CoreCSR.resetReg offset relative to CORALNPU_BASE_ADDR (AXI 0x18000).
// TL-UL address: 0x40578000. Note: 0x40590000 (0x30000) is outside the
// FPGA TL-UL window and causes mcause=7 on real hardware.
#define CORALNPU_FABRICMUX_RESET_OFFSET 0x00018000u

// The bundled hello_world_add_floats image uses DTCM buffers at fixed
// gp-relative addresses.  Layout in NPU AXI space:
//   input1 : DTCM offset 0x10000  (8 x float32)
//   input2 : DTCM offset 0x10020  (8 x float32)
//   output : DTCM offset 0x10040  (8 x float32)
// NPU computes output[i] = input1[i] + input2[i] then halts.
#define CORALNPU_DTCM_INPUT1_OFFSET 0x00010000u
#define CORALNPU_DTCM_INPUT2_OFFSET 0x00010020u
#define CORALNPU_DTCM_OUTPUT_OFFSET 0x00010040u
#define CORALNPU_DTCM_STATUS_OFFSET 0x00010060u
#define CORALNPU_DTCM_VECTOR_WORDS 8u

// Number of accumulation steps and one-shot NPU execution wait.
#define CORALNPU_ACCUM_STEPS 5u
#define CORALNPU_NPU_RUN_DELAY_US 2000u
#define CORALNPU_DONE_MAGIC 0x0BADD00Du

// input1 initial: 0.0f x8 (accumulator starts at zero)
static const uint32_t kZeroVec[CORALNPU_DTCM_VECTOR_WORDS] = {
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
};

// input2: 1.0f x8 (constant +1 increment per step)
static const uint32_t kOneVec[CORALNPU_DTCM_VECTOR_WORDS] = {
    0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u,
    0x3F800000u, 0x3F800000u, 0x3F800000u, 0x3F800000u,
};

static void coralnpu_write32(uint32_t offset, uint32_t value)
{
    sys_write32(value, CORALNPU_BASE_ADDR + offset);
}

static uint32_t coralnpu_read32(uint32_t offset)
{
    return sys_read32(CORALNPU_BASE_ADDR + offset);
}

static void write_words(uint32_t offset, const uint32_t *data, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        coralnpu_write32(offset + i * sizeof(uint32_t), data[i]);
    }
}

// Decode positive IEEE 754 single-precision float to unsigned integer.
// Works correctly for the exact-integer values produced by this accumulator.
static uint32_t fp32_to_uint(uint32_t bits)
{
    if ((bits & 0x7F800000u) == 0u) {
        return 0u;  // zero / denormal
    }

    int e = (int)((bits >> 23) & 0xFFu) - 127;
    uint32_t m = (bits & 0x7FFFFFu) | 0x800000u;

    if (e < 0) {
        return 0u;
    }

    return (e >= 23) ? (m << (uint32_t)(e - 23))
                     : (m >> (uint32_t)(23 - e));
}

int main(void)
{
    printk("OpenTitan Zephyr booted\n");

    printk("coralnpu fw-load: writing %u words to ITCM\n",
           (unsigned int)CORALNPU_FW_WORDS);

    // Write ITCM first (4 words per line, zero-pad the last partial line).
    const size_t kWordsPerLine = 4;
    size_t nlines = (CORALNPU_FW_WORDS + kWordsPerLine - 1) / kWordsPerLine;

    for (size_t line = 0; line < nlines; line++) {
        for (size_t lane = 0; lane < kWordsPerLine; lane++) {
            size_t idx = line * kWordsPerLine + lane;
            uint32_t val = (idx < CORALNPU_FW_WORDS) ? coralnpu_fw[idx] : 0u;
            uint32_t offset = (uint32_t)(idx * 4);
            coralnpu_write32(offset, val);
        }
    }

    printk("coralnpu fw-load: all %u words written OK\n",
           (unsigned int)CORALNPU_FW_WORDS);

    /* Verify ITCM lane behavior: print first 8 words from ITCM and compare. */
    printk("ITCM readback diagnostic (idx: got -> expected):\n");
    for (size_t i = 0; i < 8; ++i) {
        uint32_t got = coralnpu_read32((uint32_t)(i * 4));
        printk("  [%u@0x%02x] 0x%08x -> 0x%08x %s\n",
               (unsigned int)i, (unsigned int)(i*4), got, coralnpu_fw[i],
               (got == coralnpu_fw[i]) ? "OK" : "MISMATCH");
    }
    // Assert reset so Ibex owns DTCM during the initial seed writes.
    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x1u);

    // Seed: input1 = 0.0f (accumulator start), input2 = 1.0f (step increment).
    write_words(CORALNPU_DTCM_INPUT1_OFFSET, kZeroVec,
                CORALNPU_DTCM_VECTOR_WORDS);
    write_words(CORALNPU_DTCM_INPUT2_OFFSET, kOneVec,
                CORALNPU_DTCM_VECTOR_WORDS);

    // Clear old output/status so stale values cannot mask a failure.
    write_words(CORALNPU_DTCM_OUTPUT_OFFSET, kZeroVec,
                CORALNPU_DTCM_VECTOR_WORDS);
    coralnpu_write32(CORALNPU_DTCM_STATUS_OFFSET, 0u);

    printk("=== CoralNPU accumulator: +1.0 per step, %u steps ===\n",
           (unsigned int)CORALNPU_ACCUM_STEPS);

    // Release reset once: the NPU firmware performs all five accumulation steps
    // and writes the scalar step results into DTCM output[0..4].
    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x0u);

    /*
     * Poll STATUS before stopping NPU.
     * Re-asserting reset BEFORE reading can wipe the NPU store-buffer or
     * internal cache state, causing STATUS to read back 0 even though the
     * NPU already wrote DONE_MAGIC.  Poll here while NPU is in its
     * terminal "j 0x6c" loop (not touching DTCM) to avoid that race.
     */
    uint32_t done = 0;
    for (int _poll = 0; _poll < 100000; _poll++) {
        k_busy_wait(1);
        done = coralnpu_read32(CORALNPU_DTCM_STATUS_OFFSET);
        if (done == CORALNPU_DONE_MAGIC) break;
    }

    /* Stop NPU only after result is secured. */
    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x1u);


    if (done != CORALNPU_DONE_MAGIC) {
        printk("CoralNPU done magic mismatch: got 0x%08x, expected 0x%08x\n",
               done, CORALNPU_DONE_MAGIC);
        return 0;
    }

    printk("CoralNPU done magic OK: 0x%08x\n", done);

    for (uint32_t step = 0u; step < CORALNPU_ACCUM_STEPS; ++step) {
        uint32_t accum = coralnpu_read32(
            CORALNPU_DTCM_OUTPUT_OFFSET + step * sizeof(uint32_t));

        printk("step %u -> accum=%u  (0x%08x)\n",
               step + 1u, fp32_to_uint(accum), accum);
    }

    printk("coralnpu: accumulation done\n");

    return 0;
}
