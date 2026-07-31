// SPDX-License-Identifier: Apache-2.0
//
// OpenTitan host-side CoralNPU RVV `vle8/vse8` case-2 test.
//
// The firmware (case 2) executes a 28-byte vle8/vse8 loop:
//   - vle8.v v1, (src)   -- load 28 bytes from DTCM src into v1
//   - vse8.v v0, (dst)   -- store v0 to DTCM dst (v0 independent of v1)
//
// Status word at RVV_VLE8_STATUS_ADDR:
//   0x00000001 : initial value (loaded from firmware image)
//   0xffffffff : firmware running
//   0x00000000 : PASS (firmware self-reports success)
//   other      : firmware-side failure code
//
// The test verifies:
//   1. Firmware reaches PASS status.
//   2. Source bytes at RVV_VLE8_SRC_ADDR are unchanged after the load.
//   3. Destination bytes at RVV_VLE8_DST_ADDR are printed for inspection.

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "run_rvv_case2_vle8_vse8_28_noext_binary.h"

#define CORALNPU_BASE_ADDR    0x40800000u
#define CORALNPU_RESET_CTRL   0x00200000u
#define CORALNPU_PC_START     0x00200004u
#define CORALNPU_CORE_STATUS  0x00200008u

#define CORALNPU_STATUS_FAULT (1u << 1)

#define RVV_VLE8_STATUS_INIT  0x00000001u
#define RVV_VLE8_STATUS_RUN   0xffffffffu
#define RVV_VLE8_STATUS_PASS  0x00000000u

#define POLL_STEP_US          1000u
#define POLL_TIMEOUT_US       5000000u

/* Source bytes loaded from the firmware image (28 bytes, little-endian). */
static const uint8_t rvv_vle8_src_expected[RVV_VLE8_DATA_BYTES] = {
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
        0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f,
        0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27,
        0x28, 0x29, 0x2a, 0x2b,
};

static inline void npu_write32(uint32_t offset, uint32_t value)
{
        sys_write32(value, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t npu_read32(uint32_t offset)
{
        return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint8_t npu_read8(uint32_t offset)
{
        return sys_read8((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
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
        for (size_t i = 0; i < RVV_VLE8_LOAD_SEGMENT_COUNT; ++i) {
                const struct rvv_vle8_load_segment *seg = &rvv_vle8_segments[i];

                for (size_t j = 0; j < seg->word_count; ++j) {
                        npu_write32(seg->paddr + (uint32_t)(j * sizeof(uint32_t)),
                                    seg->data[j]);
                }
        }
}

static uint32_t coralnpu_verify_segment_readback(void)
{
        uint32_t mismatches = 0u;

        for (size_t i = 0; i < RVV_VLE8_LOAD_SEGMENT_COUNT; ++i) {
                const struct rvv_vle8_load_segment *seg = &rvv_vle8_segments[i];

                for (size_t j = 0; j < seg->word_count; ++j) {
                        uint32_t addr = seg->paddr +
                                        (uint32_t)(j * sizeof(uint32_t));
                        uint32_t got = npu_read32(addr);

                        if (got != seg->data[j]) {
                                ++mismatches;
                        }
                }
        }

        return mismatches;
}

static int coralnpu_wait_status(uint32_t *status_out)
{
        uint32_t last_status = 0xffffffffu;

        for (uint32_t elapsed_us = 0u; elapsed_us < POLL_TIMEOUT_US;
             elapsed_us += POLL_STEP_US) {
                uint32_t core_status = npu_read32(CORALNPU_CORE_STATUS);
                uint32_t status = npu_read32(RVV_VLE8_STATUS_ADDR);

                if (status != last_status) {
                        printk("rvv_vle8: %6u us status=0x%08x core=0x%08x\n",
                               elapsed_us, status, core_status);
                        last_status = status;
                }

                if ((core_status & CORALNPU_STATUS_FAULT) != 0u) {
                        printk("rvv_vle8: CORE FAULT core_status=0x%08x\n",
                               core_status);
                        return -EIO;
                }

                if (status == RVV_VLE8_STATUS_PASS) {
                        *status_out = status;
                        return 0;
                }

                if ((status != RVV_VLE8_STATUS_INIT) &&
                    (status != RVV_VLE8_STATUS_RUN)) {
                        *status_out = status;
                        return -EINVAL;
                }

                k_busy_wait(POLL_STEP_US);
        }

        *status_out = npu_read32(RVV_VLE8_STATUS_ADDR);
        printk("rvv_vle8: timeout status=0x%08x core=0x%08x\n",
               *status_out, npu_read32(CORALNPU_CORE_STATUS));
        return -ETIMEDOUT;
}

static bool coralnpu_check_results(void)
{
        bool ok = true;

        /* Verify source bytes are unchanged after vle8.v */
        bool src_ok = true;

        for (size_t i = 0; i < RVV_VLE8_DATA_BYTES; ++i) {
                uint8_t got = npu_read8(RVV_VLE8_SRC_ADDR + (uint32_t)i);
                uint8_t exp = rvv_vle8_src_expected[i];

                if (got != exp) {
                        src_ok = false;
                        ok = false;
                }
        }

        if (src_ok) {
                printk("rvv_vle8: src[0..27] unchanged OK\n");
        } else {
                printk("rvv_vle8: src MISMATCH:\n");
                for (size_t i = 0; i < RVV_VLE8_DATA_BYTES; ++i) {
                        uint8_t got = npu_read8(RVV_VLE8_SRC_ADDR + (uint32_t)i);
                        uint8_t exp = rvv_vle8_src_expected[i];

                        printk("rvv_vle8:   src[%2u]=0x%02x exp=0x%02x %s\n",
                               (unsigned int)i, got, exp,
                               (got == exp) ? "OK" : "MISMATCH");
                }
        }

        /* Print destination bytes written by vse8.v v0 */
        printk("rvv_vle8: dst (written by vse8.v v0):\n");
        for (size_t i = 0; i < RVV_VLE8_DATA_BYTES; ++i) {
                uint8_t got = npu_read8(RVV_VLE8_DST_ADDR + (uint32_t)i);

                printk("rvv_vle8:   dst[%2u]=0x%02x\n",
                       (unsigned int)i, got);
        }

        return ok;
}

int main(void)
{
        printk("OpenTitan Zephyr booted\n");
        printk("rvv_vle8: fw=%s imem=%u dtcm=%u entry=0x%08x\n",
               rvv_vle8_source_vmem,
               (unsigned int)RVV_VLE8_IMEM_WORDS,
               (unsigned int)RVV_VLE8_DTCM_WORDS,
               RVV_VLE8_ENTRY_POINT);
        printk("rvv_vle8: src=0x%08x dst=0x%08x bytes=%u\n",
               RVV_VLE8_SRC_ADDR, RVV_VLE8_DST_ADDR, RVV_VLE8_DATA_BYTES);

        coralnpu_hold_reset();
        coralnpu_load_segments();

        uint32_t mismatches = coralnpu_verify_segment_readback();

        if (mismatches != 0u) {
                printk("rvv_vle8: load readback mismatches=%u\n", mismatches);
                return -EIO;
        }

        printk("rvv_vle8: load readback ok\n");
        coralnpu_release_reset(RVV_VLE8_ENTRY_POINT);

        uint32_t final_status = 0u;
        int ret = coralnpu_wait_status(&final_status);
        bool result_ok = coralnpu_check_results();

        if (ret == 0 && result_ok) {
                printk("rvv_vle8: VERDICT PASS (vle8/vse8 ok, src intact)\n");
                return 0;
        }

        if (ret == 0) {
                printk("rvv_vle8: VERDICT PARTIAL (fw PASS but src mismatch)\n");
                return -EIO;
        }

        if (ret == -EINVAL) {
                printk("rvv_vle8: VERDICT FAIL (fw status=0x%08x)\n",
                       final_status);
        } else if (ret == -ETIMEDOUT) {
                printk("rvv_vle8: VERDICT FAIL (timeout)\n");
        } else {
                printk("rvv_vle8: VERDICT FAIL (ret=%d status=0x%08x)\n",
                       ret, final_status);
        }

        return ret;
}
