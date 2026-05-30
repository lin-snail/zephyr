// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU keyword spotting sample -- simplified Zephyr port.
// Target: opentitan_earlgrey (FPGA)

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <stddef.h>
#include <stdint.h>

#include "kws_test_sample.h"
#include "noext_npu_firmware_manifest.h"
#include "run_speech_commands_noext_vmem.h"

#define CORALNPU_BASE_ADDR   0x40800000u
#define CORALNPU_RESET_CTRL  0x00200000u
#define CORALNPU_PC_START    0x00200004u
#define CORALNPU_CORE_STATUS 0x00200008u
#define CORALNPU_SHARED_OFFSET   0x0010FFF0u  /* kDtcmAccumulatorAddress */

#define CORALNPU_STATUS_FAULT    (1u << 1)
#define INFERENCE_STATUS_BUSY    (-1)
#define INFERENCE_STATUS_DONE    0
#define POLL_STEP_US             1000000u
#define POLL_TIMEOUT_US          600000000u

static inline void npu_write32(uint32_t offset, uint32_t value)
{
    sys_write32(value, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t npu_read32(uint32_t offset)
{
    return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static void npu_write_bytes(uint32_t offset, const void *src, size_t size)
{
    const uint8_t *bytes = (const uint8_t *)src;
    size_t word_count = size / sizeof(uint32_t);

    for (size_t i = 0; i < word_count; ++i) {
        uint32_t value =
            ((uint32_t)bytes[i * 4u + 0u] << 0u) |
            ((uint32_t)bytes[i * 4u + 1u] << 8u) |
            ((uint32_t)bytes[i * 4u + 2u] << 16u) |
            ((uint32_t)bytes[i * 4u + 3u] << 24u);

        npu_write32(offset + (uint32_t)(i * 4u), value);
    }

    if ((size % sizeof(uint32_t)) != 0u) {
        size_t tail = word_count * sizeof(uint32_t);
        uint32_t value = 0u;

        for (size_t i = tail; i < size; ++i) {
            value |= (uint32_t)bytes[i] << ((i - tail) * 8u);
        }
        npu_write32(offset + (uint32_t)tail, value);
    }
}

static void npu_read_bytes(uint32_t offset, void *dst, size_t size)
{
    uint8_t *bytes = (uint8_t *)dst;
    size_t word_count = size / sizeof(uint32_t);

    for (size_t i = 0; i < word_count; ++i) {
        uint32_t value = npu_read32(offset + (uint32_t)(i * 4u));

        bytes[i * 4u + 0u] = (uint8_t)(value >> 0u);
        bytes[i * 4u + 1u] = (uint8_t)(value >> 8u);
        bytes[i * 4u + 2u] = (uint8_t)(value >> 16u);
        bytes[i * 4u + 3u] = (uint8_t)(value >> 24u);
    }

    if ((size % sizeof(uint32_t)) != 0u) {
        size_t tail = word_count * sizeof(uint32_t);
        uint32_t value = npu_read32(offset + (uint32_t)tail);

        for (size_t i = tail; i < size; ++i) {
            bytes[i] = (uint8_t)(value >> ((i - tail) * 8u));
        }
    }
}

static void npu_zero_bytes(uint32_t offset, size_t size)
{
    size_t word_count = size / sizeof(uint32_t);

    for (size_t i = 0; i < word_count; ++i) {
        npu_write32(offset + (uint32_t)(i * 4u), 0u);
    }

    if ((size % sizeof(uint32_t)) != 0u) {
        size_t tail = word_count * sizeof(uint32_t);
        npu_write32(offset + (uint32_t)tail, 0u);
    }
}

/* Load only IMEM (paddr < 0x100000) while NPU is held in reset.
 * DTCM must NOT be written while in reset -- see coralnpu_load_dtcm(). */
static void coralnpu_load_firmware(void)
{
    npu_write32(CORALNPU_RESET_CTRL, 0x1u);
    k_busy_wait(10u);
    uint32_t rst_check = npu_read32(CORALNPU_RESET_CTRL);
    printk("coralnpu kws: RESET_CTRL after assert = 0x%08x (expected 0x1)\n", rst_check);

    printk("coralnpu kws: loading IMEM segments, total file bytes=%u\n",
           (unsigned)NOEXT_NPU_LOAD_FILE_BYTES);

    for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
        const struct noext_npu_load_segment *seg = &noext_npu_load_segments[i];

        if (seg->paddr >= 0x00100000u) {
            printk("coralnpu kws: skip segment %u (DTCM, written before reset)\n",
                   (unsigned)i);
            continue;
        }
        printk("coralnpu kws: IMEM segment %u paddr=0x%08x filesz=%u memsz=%u\n",
               (unsigned)i, seg->paddr, seg->filesz, seg->memsz);
        npu_write_bytes(seg->paddr, seg->data, seg->filesz);
        if (seg->memsz > seg->filesz) {
            npu_zero_bytes(seg->paddr + seg->filesz, seg->memsz - seg->filesz);
        }
    }
}

/* Load DTCM segments (paddr >= 0x100000) BEFORE asserting reset. */
static void coralnpu_load_dtcm(void)
{
    printk("coralnpu kws: loading DTCM segments (before reset)\n");

    for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
        const struct noext_npu_load_segment *seg = &noext_npu_load_segments[i];

        if (seg->paddr < 0x00100000u) {
            continue;
        }
        printk("coralnpu kws: DTCM segment %u paddr=0x%08x filesz=%u memsz=%u\n",
               (unsigned)i, seg->paddr, seg->filesz, seg->memsz);
        npu_write_bytes(seg->paddr, seg->data, seg->filesz);
        if (seg->memsz > seg->filesz) {
            npu_zero_bytes(seg->paddr + seg->filesz, seg->memsz - seg->filesz);
        }
    }
}

static void coralnpu_prepare_inference(void)
{
    int32_t busy = INFERENCE_STATUS_BUSY;

    npu_write_bytes(NOEXT_NPU_INFERENCE_INPUT_ADDR,
                    kws_test_sample_input,
                    NOEXT_NPU_INFERENCE_INPUT_SIZE);
    npu_write_bytes(NOEXT_NPU_INFERENCE_STATUS_ADDR, &busy, sizeof(busy));
    printk("coralnpu kws: input data written, waiting for core to be ready\n");
}

static void coralnpu_start(void)
{
    npu_write32(CORALNPU_RESET_CTRL, 0x1u);  /* re-assert reset (align add_highmem) */
    npu_write32(CORALNPU_PC_START, NOEXT_NPU_ENTRY_POINT);
    k_busy_wait(10u);
    uint32_t pc_rb = npu_read32(CORALNPU_PC_START);
    printk("coralnpu kws: PC_START readback = 0x%08x (expected 0x%08x)\n",
           pc_rb, NOEXT_NPU_ENTRY_POINT);
    npu_write32(CORALNPU_RESET_CTRL, 0x0u);
    k_busy_wait(10u);
    uint32_t rst_rb = npu_read32(CORALNPU_RESET_CTRL);
    printk("coralnpu kws: RESET_CTRL readback = 0x%08x (expected 0x0)\n", rst_rb);
    printk("coralnpu kws: core released\n");
}

static int coralnpu_wait_done(void)
{
    uint32_t elapsed_us = 0u;
    int32_t status = INFERENCE_STATUS_BUSY;
    uint32_t last_print_us = 0u;

    while (elapsed_us < POLL_TIMEOUT_US) {
        npu_read_bytes(NOEXT_NPU_INFERENCE_STATUS_ADDR, &status, sizeof(status));
        if (status == INFERENCE_STATUS_DONE) {
            printk("coralnpu kws: inference done after ~%u us\n", elapsed_us);
            return 0;
        }
        if ((npu_read32(CORALNPU_CORE_STATUS) & CORALNPU_STATUS_FAULT) != 0u) {
            printk("coralnpu kws: core fault, core_status=0x%08x status=%d\n",
                   npu_read32(CORALNPU_CORE_STATUS), status);
            return -2;
        }
        if (elapsed_us - last_print_us >= 1000000u) {
            last_print_us = elapsed_us;
            uint32_t cs   = npu_read32(CORALNPU_CORE_STATUS);
            uint32_t rst  = npu_read32(CORALNPU_RESET_CTRL);
            uint32_t toh0 = npu_read32(NOEXT_NPU_TOHOST_ADDR);
            uint32_t toh1 = npu_read32(NOEXT_NPU_TOHOST_ADDR + 4u);
            uint32_t trdy = npu_read32(NOEXT_NPU_TOHOST_READY_ADDR);
            uint32_t fh0  = npu_read32(NOEXT_NPU_FROMHOST_ADDR);
            printk("coralnpu kws: [%u s]\n", elapsed_us / 1000000u);
            printk("  rst_ctrl=0x%08x  core_status=0x%08x (fault=%d)\n",
                   rst, cs, (int)((cs >> 1) & 1u));
            printk("  infer_status=%d\n", status);
            printk("  tohost=0x%08x_%08x  tohost_ready=0x%08x\n",
                   toh1, toh0, trdy);
            printk("  fromhost=0x%08x\n", fh0);
        }
        k_busy_wait(POLL_STEP_US);
        elapsed_us += POLL_STEP_US;
    }

    npu_read_bytes(NOEXT_NPU_INFERENCE_STATUS_ADDR, &status, sizeof(status));
    printk("coralnpu kws: timeout, core_status=0x%08x status=%d\n",
           npu_read32(CORALNPU_CORE_STATUS), status);
    return -1;
}

static int coralnpu_read_prediction(void)
{
    int8_t output[NOEXT_NPU_INFERENCE_OUTPUT_SIZE];
    int pred = 0;

    npu_read_bytes(NOEXT_NPU_INFERENCE_OUTPUT_ADDR,
                   output,
                   NOEXT_NPU_INFERENCE_OUTPUT_SIZE);

    printk("coralnpu kws: output logits:");
    for (uint32_t i = 0u; i < NOEXT_NPU_INFERENCE_OUTPUT_SIZE; ++i) {
        printk(" %d", output[i]);
        if (output[i] > output[pred]) {
            pred = (int)i;
        }
    }
    printk("\n");

    if (pred == kws_test_sample_expected_pred) {
        printk("coralnpu kws: predicted %d (%s)\n",
               pred, kws_test_sample_label_name);
    } else {
        printk("coralnpu kws: predicted %d\n", pred);
    }

    return pred;
}

int main(void)
{
    int ret;

    printk("coralnpu kws: simplified sample\n");
    printk("coralnpu kws: base = 0x%08x\n", CORALNPU_BASE_ADDR);
    printk("coralnpu kws: reset ctrl offset = 0x%08x\n", CORALNPU_RESET_CTRL);
    printk("coralnpu kws: pc_start offset   = 0x%08x\n", CORALNPU_PC_START);
    printk("coralnpu kws: status addr       = 0x%08x\n",
           NOEXT_NPU_INFERENCE_STATUS_ADDR);
    printk("coralnpu kws: output addr       = 0x%08x\n",
           NOEXT_NPU_INFERENCE_OUTPUT_ADDR);

    /* Write DTCM and input BEFORE asserting reset (DTCM writes hang in reset) */
    coralnpu_load_dtcm();
    coralnpu_prepare_inference();
    /* Load IMEM while in reset, then release */
    coralnpu_load_firmware();
    coralnpu_start();
    /* Read accumulator (shared counter) once after NPU start -- ref add_highmem halt-and-read. */
    while(1)
    {
        uint32_t accum_val = npu_read32(CORALNPU_SHARED_OFFSET);
        printk("coralnpu kws: accum @ 0x%08x = 0x%08x\n",
               CORALNPU_SHARED_OFFSET, accum_val);
    }

    ret = coralnpu_wait_done();
    if (ret != 0) {
        printk("coralnpu kws: FAIL ret=%d\n", ret);
        return ret;
    }

    coralnpu_read_prediction();
    printk("coralnpu kws: PASS\n");
    return 0;
}
