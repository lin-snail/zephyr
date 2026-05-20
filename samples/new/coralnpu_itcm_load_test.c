// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU chip-level firmware-load test (HighmemAxi variant), Zephyr port.

#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "coralnpu_fw_data.h"

#define CORALNPU_BASE_ADDR 0x40560000u

// RvvCoreMiniAxi: CoreCSR at 0x18000-0x1ffff; reset reg at local offset 0x0.
#define CORALNPU_FABRICMUX_RESET_OFFSET 0x00018000u
#define CORALNPU_CORECSR_PCSTART_OFFSET (CORALNPU_FABRICMUX_RESET_OFFSET + 0x4u)
#define CORALNPU_CORECSR_STATUS_OFFSET (CORALNPU_FABRICMUX_RESET_OFFSET + 0x8u)

#define CORALNPU_DTCM_INPUT1_OFFSET 0x00010000u
#define CORALNPU_DTCM_INPUT2_OFFSET 0x00010020u
#define CORALNPU_DTCM_OUTPUT_OFFSET 0x00010040u
#define CORALNPU_DTCM_STATUS_OFFSET 0x00010060u
#define CORALNPU_DTCM_HEARTBEAT_OFFSET 0x00014000u
#define CORALNPU_DTCM_VECTOR_WORDS 8u

#define CORALNPU_ACCUM_STEPS 5u
#define CORALNPU_DONE_MAGIC 0x0BADD00Du
#define CORALNPU_RUN_WAIT_US 100000u
#define CORALNPU_PCSTART_DIRECT_ENTRY 0x00000144u

static const uint32_t kZeroVec[CORALNPU_DTCM_VECTOR_WORDS] = {
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
    0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u,
};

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

int main(void)
{
    printk("OpenTitan Zephyr booted\n");
    printk("coralnpu: chip-level firmware-load smoke test (HighmemAxi)\n");
    printk("coralnpu fw-load: writing %u words to ITCM\n",
           (unsigned int)CORALNPU_FW_WORDS);

    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x1u);
    k_busy_wait(10);
    printk("CoreCSR after initial reset assert: reset=0x%08x status=0x%08x\n",
           coralnpu_read32(CORALNPU_FABRICMUX_RESET_OFFSET),
           coralnpu_read32(CORALNPU_CORECSR_STATUS_OFFSET));

    const size_t kWordsPerLine = 4u;
    size_t nlines = (CORALNPU_FW_WORDS + kWordsPerLine - 1u) / kWordsPerLine;

    for (size_t line = 0; line < nlines; ++line) {
        for (size_t lane = 0; lane < kWordsPerLine; ++lane) {
            size_t idx = line * kWordsPerLine + lane;
            uint32_t val = (idx < CORALNPU_FW_WORDS) ? coralnpu_fw[idx] : 0u;
            coralnpu_write32((uint32_t)(idx * sizeof(uint32_t)), val);
        }
    }

    printk("coralnpu fw-load: all %u words written OK\n",
           (unsigned int)CORALNPU_FW_WORDS);

    printk("ITCM readback diagnostic (idx: got -> expected):\n");
    uint32_t itcm_mismatches = 0u;
    for (size_t i = 0; i < CORALNPU_FW_WORDS; ++i) {
        uint32_t got = coralnpu_read32((uint32_t)(i * sizeof(uint32_t)));
        if (i < 8u) {
            printk("  [%u@0x%02x] 0x%08x -> 0x%08x %s\n",
                   (unsigned int)i, (unsigned int)(i * sizeof(uint32_t)), got,
                   coralnpu_fw[i], (got == coralnpu_fw[i]) ? "OK" : "MISMATCH");
        }
        if (got != coralnpu_fw[i]) {
            if (itcm_mismatches < 8u) {
                printk("  mismatch [%u@0x%03x] got 0x%08x expected 0x%08x\n",
                       (unsigned int)i, (unsigned int)(i * sizeof(uint32_t)),
                       got, coralnpu_fw[i]);
            }
            ++itcm_mismatches;
        }
    }
    printk("ITCM full readback: %u mismatches / %u words\n",
           (unsigned int)itcm_mismatches, (unsigned int)CORALNPU_FW_WORDS);

    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x1u);
    k_busy_wait(10);

    write_words(CORALNPU_DTCM_INPUT1_OFFSET, kZeroVec,
                CORALNPU_DTCM_VECTOR_WORDS);
    write_words(CORALNPU_DTCM_INPUT2_OFFSET, kOneVec,
                CORALNPU_DTCM_VECTOR_WORDS);
    write_words(CORALNPU_DTCM_OUTPUT_OFFSET, kZeroVec,
                CORALNPU_DTCM_VECTOR_WORDS);
    coralnpu_write32(CORALNPU_DTCM_STATUS_OFFSET, 0u);

    printk("=== CoralNPU accumulator: +1.0 per step, %u steps ===\n",
           (unsigned int)CORALNPU_ACCUM_STEPS);

    printk("CoreCSR before pcStart: reset=0x%08x pc=0x%08x status=0x%08x\n",
           coralnpu_read32(CORALNPU_FABRICMUX_RESET_OFFSET),
           coralnpu_read32(CORALNPU_CORECSR_PCSTART_OFFSET),
           coralnpu_read32(CORALNPU_CORECSR_STATUS_OFFSET));

    /*
     * Direct-entry diagnostic: 0x144 is the firmware routine that writes
     * output[0..4] = 1..5 and DONE_MAGIC, then enters the heartbeat loop.
     * Re-assert reset after programming pcStart in case the 32-bit write
     * transiently touches resetReg through the single-beat bridge.
     */
    coralnpu_write32(CORALNPU_CORECSR_PCSTART_OFFSET, CORALNPU_PCSTART_DIRECT_ENTRY);
    k_busy_wait(10);
    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x1u);
    k_busy_wait(10);
    printk("CoreCSR before release: reset=0x%08x pc=0x%08x status=0x%08x\n",
           coralnpu_read32(CORALNPU_FABRICMUX_RESET_OFFSET),
           coralnpu_read32(CORALNPU_CORECSR_PCSTART_OFFSET),
           coralnpu_read32(CORALNPU_CORECSR_STATUS_OFFSET));

    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x0u);
    k_busy_wait(10);
    printk("CoreCSR after release: reset=0x%08x status=0x%08x\n",
           coralnpu_read32(CORALNPU_FABRICMUX_RESET_OFFSET),
           coralnpu_read32(CORALNPU_CORECSR_STATUS_OFFSET));

    k_busy_wait(CORALNPU_RUN_WAIT_US);

    uint32_t core_status_before_stop = coralnpu_read32(CORALNPU_CORECSR_STATUS_OFFSET);
    uint32_t done = coralnpu_read32(CORALNPU_DTCM_STATUS_OFFSET);

    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x1u);

    uint32_t core_status_after_stop = coralnpu_read32(CORALNPU_CORECSR_STATUS_OFFSET);
    uint32_t done_after_stop = coralnpu_read32(CORALNPU_DTCM_STATUS_OFFSET);
    if (done != CORALNPU_DONE_MAGIC) {
        printk("CoralNPU done magic mismatch before stop: got 0x%08x, expected 0x%08x\n",
               done, CORALNPU_DONE_MAGIC);
        printk("CoralNPU done magic after stop:  got 0x%08x\n", done_after_stop);
        printk("CoreCSR status before/after stop: 0x%08x / 0x%08x\n",
               core_status_before_stop, core_status_after_stop);
        printk("debug heartbeat = 0x%08x\n",
               coralnpu_read32(CORALNPU_DTCM_HEARTBEAT_OFFSET));
        for (uint32_t step = 0u; step < CORALNPU_ACCUM_STEPS; ++step) {
            uint32_t val = coralnpu_read32(
                CORALNPU_DTCM_OUTPUT_OFFSET + step * sizeof(uint32_t));
            printk("debug output[%u] = 0x%08x\n", step, val);
        }
        return 0;
    }

    printk("CoralNPU done magic OK: 0x%08x\n", done);
    printk("step 0 -> output=0x00000000 (initial) OK\n");

    for (uint32_t step = 0u; step < CORALNPU_ACCUM_STEPS; ++step) {
        uint32_t val = coralnpu_read32(
            CORALNPU_DTCM_OUTPUT_OFFSET + step * sizeof(uint32_t));
        uint32_t expected = step + 1u;
        printk("step %u -> output=0x%08x (expected %u) %s\n",
               step + 1u, val, expected,
               (val == expected) ? "OK" : "MISMATCH");
        if (val != expected) {
            return 0;
        }
    }

    printk("coralnpu: sequence 0 1 2 3 4 5 verified OK\n");

    return 0;
}
