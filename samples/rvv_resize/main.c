// SPDX-License-Identifier: Apache-2.0
//
// OpenTitan host-side CoralNPU RVV bilinear resize test.
//
// The firmware performs a bilinear resize operation using RISC-V vector
// instructions and writes RVV_RESIZE_DONE_MAGIC to RVV_RESIZE_DONE_ADDR
// upon successful completion.

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "run_asm_register_resize_bilinear_noext_binary.h"

#define CORALNPU_BASE_ADDR    0x40800000u
#define CORALNPU_RESET_CTRL   0x00200000u
#define CORALNPU_PC_START     0x00200004u
#define CORALNPU_CORE_STATUS  0x00200008u

#define CORALNPU_STATUS_FAULT (1u << 1)

#define POLL_STEP_US          1000u
#define POLL_TIMEOUT_US       5000000u

/* Memory dump range for post-execution inspection */
#define DUMP_START_ADDR       0x001000d0u
#define DUMP_END_ADDR         0x00100110u

static inline void npu_write32(uint32_t offset, uint32_t value)
{
        sys_write32(value, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t npu_read32(uint32_t offset)
{
        return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static void coralnpu_hold_reset(void)
{
        npu_write32(CORALNPU_RESET_CTRL, 0x1u);
        k_busy_wait(10u);
}

static void coralnpu_release_reset(uint32_t entry)
{
        npu_write32(CORALNPU_PC_START, entry);
        k_busy_wait(10u);
        npu_write32(CORALNPU_RESET_CTRL, 0x0u);
        k_busy_wait(10u);
}

static void coralnpu_load_segments(void)
{
        for (size_t i = 0; i < RVV_RESIZE_LOAD_SEGMENT_COUNT; ++i) {
                const struct rvv_resize_load_segment *seg =
                        &rvv_resize_segments[i];

                for (size_t j = 0; j < seg->word_count; ++j) {
                        npu_write32(seg->paddr +
                                    (uint32_t)(j * sizeof(uint32_t)),
                                    seg->data[j]);
                }
        }
}

static uint32_t coralnpu_verify_segment_readback(void)
{
        uint32_t mismatches = 0u;

        for (size_t i = 0; i < RVV_RESIZE_LOAD_SEGMENT_COUNT; ++i) {
                const struct rvv_resize_load_segment *seg =
                        &rvv_resize_segments[i];

                for (size_t j = 0; j < seg->word_count; ++j) {
                        uint32_t addr = seg->paddr +
                                        (uint32_t)(j * sizeof(uint32_t));
                        uint32_t got = npu_read32(addr);

                        if (got != seg->data[j]) {
                                ++mismatches;
                                printk("rvv_resize: readback mismatch "
                                       "paddr=0x%08x got=0x%08x exp=0x%08x\n",
                                       addr, got, seg->data[j]);
                        }
                }
        }

        return mismatches;
}

static int coralnpu_wait_done(void)
{
        uint32_t last_done = 0xffffffffu;

        for (uint32_t elapsed_us = 0u; elapsed_us < POLL_TIMEOUT_US;
             elapsed_us += POLL_STEP_US) {
                uint32_t core_status = npu_read32(CORALNPU_CORE_STATUS);
                uint32_t done = npu_read32(RVV_RESIZE_DONE_ADDR);

                if (done != last_done) {
                        printk("rvv_resize: %6u us done=0x%08x core=0x%08x\n",
                               elapsed_us, done, core_status);
                        last_done = done;
                }

                if ((core_status & CORALNPU_STATUS_FAULT) != 0u) {
                        printk("rvv_resize: CORE FAULT core_status=0x%08x\n",
                               core_status);
                        return -EIO;
                }

                if (done == RVV_RESIZE_DONE_MAGIC) {
                        printk("rvv_resize: DONE_MAGIC received at %u us\n",
                               elapsed_us);
                        return 0;
                }

                k_busy_wait(POLL_STEP_US);
        }

        printk("rvv_resize: timeout done=0x%08x core=0x%08x\n",
               npu_read32(RVV_RESIZE_DONE_ADDR),
               npu_read32(CORALNPU_CORE_STATUS));
        return -ETIMEDOUT;
}

static void coralnpu_dump_memory(uint32_t start, uint32_t end)
{
        printk("rvv_resize: memory dump [0x%08x - 0x%08x]:\n", start, end);
        for (uint32_t addr = start; addr <= end; addr += 4u) {
                uint32_t val = npu_read32(addr);

                if (val != 0u) {
                        printk("rvv_resize:   0x%08x = 0x%08x\n", addr, val);
                }
        }
}

static void coralnpu_dump_input(void)
{
        printk("rvv_resize: input data:\n");
        for (size_t i = 0; i < RVV_RESIZE_DTCM_WORDS; ++i) {
                uint32_t addr = RVV_RESIZE_INPUT_ADDR +
                                (uint32_t)(i * sizeof(uint32_t));
                uint32_t val = npu_read32(addr);

                printk("rvv_resize:   input[%u] @ 0x%08x = 0x%08x\n",
                       (unsigned int)i, addr, val);
        }
}

int main(void)
{
        printk("OpenTitan Zephyr booted\n");
        printk("rvv_resize: fw=%s imem_words=%u dtcm_words=%u entry=0x%08x\n",
               rvv_resize_source_vmem,
               (unsigned int)RVV_RESIZE_IMEM_WORDS,
               (unsigned int)RVV_RESIZE_DTCM_WORDS,
               RVV_RESIZE_ENTRY_POINT);

        /* Step 1: Hold NPU in reset and load firmware */
        coralnpu_hold_reset();
        coralnpu_load_segments();

        /* Step 2: Verify loaded data */
        uint32_t mismatches = coralnpu_verify_segment_readback();
        if (mismatches != 0u) {
                printk("rvv_resize: load readback mismatches=%u\n", mismatches);
                return -EIO;
        }
        printk("rvv_resize: load readback ok\n");

        /* Step 3: Dump input before execution */
        coralnpu_dump_input();

        /* Step 4: Release reset and run */
        printk("rvv_resize: releasing reset, entry=0x%08x\n",
               RVV_RESIZE_ENTRY_POINT);
        coralnpu_release_reset(RVV_RESIZE_ENTRY_POINT);

        /* Step 5: Wait for completion */
        int ret = coralnpu_wait_done();

        /* Step 6: Dump results */
        printk("rvv_resize: post-execution state:\n");
        coralnpu_dump_input();
        coralnpu_dump_memory(DUMP_START_ADDR, DUMP_END_ADDR);

        /* Step 7: Verdict */
        if (ret == 0) {
                printk("rvv_resize: VERDICT PASS "
                       "(bilinear resize completed successfully)\n");
                return 0;
        }

        if (ret == -ETIMEDOUT) {
                printk("rvv_resize: VERDICT FAIL "
                       "(timeout waiting for completion)\n");
        } else {
                printk("rvv_resize: VERDICT FAIL (ret=%d)\n", ret);
        }

        return ret;
}
