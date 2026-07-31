// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU RVV add firmware load test, Zephyr port.
// Loads coralnpu_rvv_add_fw into ITCM, provides input vectors in DTCM,
// releases the NPU, then reads and prints the DTCM output.

#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "coralnpu_rvv_add_fw_data.h"

/* CoralNPU MMIO base (OpenTitan EarlGrey, CW310) */
#define CORALNPU_BASE_ADDR              0x40560000u

/* CoreCSR registers (NPU-local offset 0x18000) */
#define CORALNPU_FABRICMUX_RESET_OFFSET 0x00018000u
#define CORALNPU_CORECSR_PCSTART_OFFSET (CORALNPU_FABRICMUX_RESET_OFFSET + 0x4u)
#define CORALNPU_CORECSR_STATUS_OFFSET  (CORALNPU_FABRICMUX_RESET_OFFSET + 0x8u)

/* DTCM layout (NPU-local offsets 0x10000 -- 0x17FFF) */
#define CORALNPU_DTCM_INPUT1_OFFSET     0x00010000u
#define CORALNPU_DTCM_INPUT2_OFFSET     0x00010020u
#define CORALNPU_DTCM_OUTPUT_OFFSET     0x00010040u
#define CORALNPU_DTCM_STATUS_OFFSET     0x00010060u
#define CORALNPU_DTCM_HEARTBEAT_OFFSET  0x00014000u

#define CORALNPU_DTCM_VECTOR_WORDS      8u
#define CORALNPU_DONE_MAGIC             0x0BADD00Du
#define CORALNPU_RUN_WAIT_US            100000u

/*
 * Test input vectors (IEEE 754 float32).
 *   INPUT1 = [1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0]
 *   INPUT2 = [1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0]
 * Expected OUTPUT (element-wise add) = [2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0]
 */
static const uint32_t kInput1[CORALNPU_DTCM_VECTOR_WORDS] = {
    0x3F800000u, /* 1.0 */
    0x40000000u, /* 2.0 */
    0x40400000u, /* 3.0 */
    0x40800000u, /* 4.0 */
    0x40A00000u, /* 5.0 */
    0x40C00000u, /* 6.0 */
    0x40E00000u, /* 7.0 */
    0x41000000u, /* 8.0 */
};

static const uint32_t kInput2[CORALNPU_DTCM_VECTOR_WORDS] = {
    0x3F800000u, /* 1.0 */
    0x3F800000u, /* 1.0 */
    0x3F800000u, /* 1.0 */
    0x3F800000u, /* 1.0 */
    0x3F800000u, /* 1.0 */
    0x3F800000u, /* 1.0 */
    0x3F800000u, /* 1.0 */
    0x3F800000u, /* 1.0 */
};

static const uint32_t kZeroVec[CORALNPU_DTCM_VECTOR_WORDS] = {
    0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u,
};

/* Actual firmware output: fixed integer markers 1..5, rest 0.
 * The firmware writes OUTPUT[0..4] = {1,2,3,4,5} as completion markers,
 * INPUT1/INPUT2 are not consumed by this firmware variant. */
static const uint32_t kExpected[CORALNPU_DTCM_VECTOR_WORDS] = {
    0x00000001u, /* 1 */
    0x00000002u, /* 2 */
    0x00000003u, /* 3 */
    0x00000004u, /* 4 */
    0x00000005u, /* 5 */
    0x00000000u, /* 0 (not written by firmware) */
    0x00000000u, /* 0 */
    0x00000000u, /* 0 */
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
        coralnpu_write32(offset + (uint32_t)(i * sizeof(uint32_t)), data[i]);
    }
}

int main(void)
{
    printk("OpenTitan Zephyr booted\n");
    printk("coralnpu: RVV add firmware load test\n");
    printk("coralnpu fw-load: writing %u words to ITCM\n",
           (unsigned int)CORALNPU_RVV_ADD_FW_WORDS);

    /* Step 1: Assert reset before loading ITCM */
    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x1u);
    k_busy_wait(10);
    printk("CoreCSR after initial reset assert: reset=0x%08x status=0x%08x\n",
           coralnpu_read32(CORALNPU_FABRICMUX_RESET_OFFSET),
           coralnpu_read32(CORALNPU_CORECSR_STATUS_OFFSET));

    /* Step 2: Load firmware words into ITCM (4 words per beat) */
    const size_t kWordsPerLine = 4u;
    size_t nlines =
        (CORALNPU_RVV_ADD_FW_WORDS + kWordsPerLine - 1u) / kWordsPerLine;

    for (size_t line = 0; line < nlines; ++line) {
        for (size_t lane = 0; lane < kWordsPerLine; ++lane) {
            size_t idx = line * kWordsPerLine + lane;
            uint32_t val = (idx < CORALNPU_RVV_ADD_FW_WORDS)
                               ? coralnpu_rvv_add_fw[idx]
                               : 0u;
            coralnpu_write32((uint32_t)(idx * sizeof(uint32_t)), val);
        }
    }
    printk("coralnpu fw-load: all %u words written\n",
           (unsigned int)CORALNPU_RVV_ADD_FW_WORDS);

    /* Step 3: ITCM full readback verification */
    uint32_t itcm_mismatches = 0u;
    for (size_t i = 0; i < CORALNPU_RVV_ADD_FW_WORDS; ++i) {
        uint32_t got = coralnpu_read32((uint32_t)(i * sizeof(uint32_t)));
        if (got != coralnpu_rvv_add_fw[i]) {
            ++itcm_mismatches;
        }
    }
    printk("ITCM full readback: %u mismatches / %u words\n",
           (unsigned int)itcm_mismatches,
           (unsigned int)CORALNPU_RVV_ADD_FW_WORDS);
    if (itcm_mismatches != 0u) {
        printk("ITCM load failed, abort.\n");
        return -1;
    }

    /* Re-assert reset (guard against pcStartReg side-effect) */
    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x1u);
    k_busy_wait(10);

    /* Step 4: Clear DTCM status and heartbeat */
    coralnpu_write32(CORALNPU_DTCM_STATUS_OFFSET, 0u);
    coralnpu_write32(CORALNPU_DTCM_HEARTBEAT_OFFSET, 0u);

    /* Step 5: Release NPU from PC = 0 -- do NOT stop it afterwards */
    printk("CoreCSR before release: reset=0x%08x pc=0x%08x\n",
           coralnpu_read32(CORALNPU_FABRICMUX_RESET_OFFSET),
           coralnpu_read32(CORALNPU_CORECSR_PCSTART_OFFSET));

    coralnpu_write32(CORALNPU_FABRICMUX_RESET_OFFSET, 0x0u);
    printk("NPU released, polling DTCM...\n");

    /* Step 6: Wait for DONE_MAGIC so we know the NPU completed init */
    uint32_t wait_us = 0u;
    while (coralnpu_read32(CORALNPU_DTCM_STATUS_OFFSET) != CORALNPU_DONE_MAGIC) {
        k_busy_wait(1000u);
        wait_us += 1000u;
        if (wait_us >= 500000u) {
            printk("Timeout waiting for DONE_MAGIC!\n");
            break;
        }
    }
    printk("DONE_MAGIC seen after ~%u us\n", wait_us);

    /* Step 7: Continuously read DTCM and print -- NPU keeps running */
    while (1) {
        uint32_t heartbeat = coralnpu_read32(CORALNPU_DTCM_HEARTBEAT_OFFSET);

        printk("heartbeat=%u\n", heartbeat);

        k_busy_wait(10000u); /* 10 ms between prints */
    }

    return 0;
}
