// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU vsetvli instruction test -- Zephyr/OpenTitan host side.
//
// NPU firmware (coralnpu_vsetvli_fw.vmem) does:
//   0x10000-0x1001C : writes test data [10,20,30,40,50,60,70,80]
//   vsetvli a2, a3(=8), e32m1ta => vl written to 0x10080
//   vle32.v v0, (0x10000) + vse32.v v0, (0x10040)
//   0x10090 = 0x0BADD00D  (done magic)
//
// Build: west build -b opentitan_earlgrey samples/rvv_test_ve -p always

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "vsetvli_fw_manifest.h"

#define CORALNPU_BASE_ADDR       0x40800000u
#define CORALNPU_RESET_CTRL      0x00200000u
#define CORALNPU_PC_START        0x00200004u
#define CORALNPU_CORE_STATUS     0x00200008u
#define CORALNPU_STATUS_FAULT    (1u << 1)
#define CORALNPU_DONE_MAGIC      0x0BADD00Du

/* NPU-local ITCM offsets where firmware writes results at runtime */
#define VE_DATA_SRC_OFFSET  0x00010000u  /* source data / test return value */
#define VE_VEC_DST_OFFSET   0x00010040u  /* vector copy destination */
#define VE_VL_RESULT_OFFSET 0x00010080u  /* vl from first vsetvli */
#define VE_DONE_OFFSET      0x00010090u  /* done magic */
#define VE_VEC_LEN          8u

#define POLL_STEP_US        1000u
#define POLL_TIMEOUT_US     5000000u

static inline void npu_write32(uint32_t off, uint32_t val)
{
    sys_write32(val, (mem_addr_t)(CORALNPU_BASE_ADDR + off));
}

static inline uint32_t npu_read32(uint32_t off)
{
    return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + off));
}

static void npu_write_bytes(uint32_t off, const void *src, size_t sz)
{
    const uint8_t *b = (const uint8_t *)src;
    size_t wc = sz / 4u;

    for (size_t i = 0u; i < wc; ++i) {
        uint32_t v = ((uint32_t)b[i*4+0] <<  0) |
                     ((uint32_t)b[i*4+1] <<  8) |
                     ((uint32_t)b[i*4+2] << 16) |
                     ((uint32_t)b[i*4+3] << 24);
        npu_write32(off + (uint32_t)(i * 4u), v);
    }
    for (size_t i = wc * 4u; i < sz; ++i) {
        uint32_t a  = (off + (uint32_t)i) & ~0x3u;
        uint32_t sh = ((off + (uint32_t)i) & 0x3u) * 8u;
        uint32_t w  = npu_read32(a);
        w = (w & ~(0xffu << sh)) | ((uint32_t)b[i] << sh);
        npu_write32(a, w);
    }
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
    for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
        const struct noext_npu_load_segment *s = &noext_npu_load_segments[i];
        if (s->filesz > 0u) {
            npu_write_bytes(s->paddr, s->data, s->filesz);
        }
        /* seg[1].memsz == 0, no DTCM zeroing for this test */
    }
}

static void coralnpu_clear_result_area(void)
{
    npu_write32(VE_DONE_OFFSET, 0u);
    npu_write32(VE_VL_RESULT_OFFSET, 0u);
    for (uint32_t i = 0u; i < VE_VEC_LEN; ++i) {
        npu_write32(VE_VEC_DST_OFFSET + i * 4u, 0u);
    }
}

static int coralnpu_wait_done(void)
{
    uint32_t elapsed = 0u;
    uint32_t last_done = 0xffffffffu;
    uint32_t last_vl   = 0xffffffffu;

    while (elapsed < POLL_TIMEOUT_US) {
        uint32_t cs   = npu_read32(CORALNPU_CORE_STATUS);
        uint32_t done = npu_read32(VE_DONE_OFFSET);
        uint32_t vl   = npu_read32(VE_VL_RESULT_OFFSET);

        if (done != last_done || vl != last_vl) {
            printk("ve: %6u us  done=0x%08x  vl=%u  core=0x%08x\n",
                   elapsed, done, vl, cs);
            last_done = done;
            last_vl   = vl;
        }

        if ((cs & CORALNPU_STATUS_FAULT) != 0u) {
            printk("ve: CORE FAULT  core_status=0x%08x\n", cs);
            return -100;
        }

        if (done == CORALNPU_DONE_MAGIC) {
            printk("ve: DONE after %u us\n", elapsed);
            return 0;
        }

        k_busy_wait(POLL_STEP_US);
        elapsed += POLL_STEP_US;
    }

    printk("ve: TIMEOUT after %u us\n", elapsed);
    return -1;
}

static void coralnpu_print_results(void)
{
    uint32_t vl     = npu_read32(VE_VL_RESULT_OFFSET);
    uint32_t done   = npu_read32(VE_DONE_OFFSET);
    uint32_t result = npu_read32(VE_DATA_SRC_OFFSET);

    printk("ve: === result summary ===\n");
    printk("ve:   done        = 0x%08x (%s)\n",
           done, (done == CORALNPU_DONE_MAGIC) ? "MAGIC-OK" : "NOT-MAGIC");
    printk("ve:   vl (vsetvli)= %u\n", vl);
    printk("ve:   test_result = 0x%08x (%s)\n",
           result, (result == 0u) ? "PASS" : "FAIL");

    printk("ve:   vec_dst (expect [10,20,...,80]):\n");
    for (uint32_t i = 0u; i < VE_VEC_LEN; ++i) {
        uint32_t val = npu_read32(VE_VEC_DST_OFFSET + i * 4u);
        uint32_t exp = (i + 1u) * 10u;
        printk("ve:     [%u]=%u exp=%u %s\n",
               i, val, exp, (val == exp) ? "OK" : "MISMATCH");
    }

    if (done == CORALNPU_DONE_MAGIC && vl != 0u) {
        printk("ve: VERDICT: vsetvli EXECUTED (RVV hw available)\n");
    } else {
        printk("ve: VERDICT: vsetvli STALLED (enableRvv=false on this bitstream)\n");
    }
}

int main(void)
{
    printk("ve: CoralNPU vsetvli test\n");
    printk("ve: fw=%s  imem=%u bytes  entry=0x%08x\n",
           noext_npu_source_vmem,
           noext_npu_load_file_bytes,
           NOEXT_NPU_ENTRY_POINT);

    coralnpu_hold_reset();
    coralnpu_load_segments();
    coralnpu_clear_result_area();

    printk("ve: releasing NPU reset\n");
    coralnpu_release_reset(NOEXT_NPU_ENTRY_POINT);

    int rc = coralnpu_wait_done();
    coralnpu_print_results();

    if (rc == 0) {
        printk("ve: TEST PASSED\n");
    } else if (rc == -100) {
        printk("ve: TEST FAILED (hw fault)\n");
    } else {
        printk("ve: TEST FAILED (timeout - vsetvli likely stalls pipeline)\n");
    }

    return 0;
}
