// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU runtime-stub smoke test -- Zephyr port.
// Target: opentitan_earlgrey (FPGA)
// Build:  west build -b opentitan_earlgrey samples/rvvtest/ --pristine

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <stddef.h>
#include <stdint.h>

#include "noext_npu_firmware_manifest.h"

#define CORALNPU_BASE_ADDR       0x40800000u
#define CORALNPU_RESET_CTRL      0x00200000u
#define CORALNPU_PC_START        0x00200004u
#define CORALNPU_CORE_STATUS     0x00200008u
#define CORALNPU_SHARED_OFFSET   0x001000F4u

#define CORALNPU_STATUS_FAULT    (1u << 1)
#define CORALNPU_DONE_MAGIC      0x0BADD00Du
#define CORALNPU_DONE_ADDR       0x00100108u
#define CORALNPU_OUTPUT_BASE     0x00100140u
#define CORALNPU_NUM_OUTPUTS     4u
#define POLL_STEP_US             1000u
#define POLL_TIMEOUT_US          5000000u

static inline void npu_write32(uint32_t offset, uint32_t value)
{
    sys_write32(value, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t npu_read32(uint32_t offset)
{
    return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

/* Read-modify-write byte access (NPU bus has no byte strobes). */
static void npu_write8(uint32_t offset, uint8_t value)
{
    uint32_t aligned = offset & ~0x3u;
    uint32_t shift = (offset & 0x3u) * 8u;
    uint32_t word = npu_read32(aligned);

    word = (word & ~(0xffu << shift)) | ((uint32_t)value << shift);
    npu_write32(aligned, word);
}

static uint8_t npu_read8(uint32_t offset)
{
    uint32_t aligned = offset & ~0x3u;
    uint32_t shift = (offset & 0x3u) * 8u;

    return (uint8_t)(npu_read32(aligned) >> shift);
}

/* Word-aligned bulk write with read-modify-write tail. */
static void npu_write_bytes(uint32_t offset, const void *src, size_t size)
{
    const uint8_t *bytes = (const uint8_t *)src;
    size_t word_count = size / sizeof(uint32_t);

    if ((offset & 0x3u) != 0u) {
        for (size_t i = 0; i < size; ++i) {
            npu_write8(offset + (uint32_t)i, bytes[i]);
        }
        return;
    }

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
        for (size_t i = tail; i < size; ++i) {
            npu_write8(offset + (uint32_t)i, bytes[i]);
        }
    }
}

static void npu_read_bytes(uint32_t offset, void *dst, size_t size)
{
    uint8_t *bytes = (uint8_t *)dst;
    size_t word_count = size / sizeof(uint32_t);

    if ((offset & 0x3u) != 0u) {
        for (size_t i = 0; i < size; ++i) {
            bytes[i] = npu_read8(offset + (uint32_t)i);
        }
        return;
    }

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
    while (size > 0u && (offset & 0x3u) != 0u) {
        npu_write8(offset, 0u);
        ++offset;
        --size;
    }

    size_t word_count = size / sizeof(uint32_t);
    for (size_t i = 0; i < word_count; ++i) {
        npu_write32(offset + (uint32_t)(i * 4u), 0u);
    }

    if ((size % sizeof(uint32_t)) != 0u) {
        size_t tail = word_count * sizeof(uint32_t);
        for (size_t i = tail; i < size; ++i) {
            npu_write8(offset + (uint32_t)i, 0u);
        }
    }
}

/* Load DTCM segments (paddr >= 0x100000) BEFORE asserting reset.
 * Ibex DTCM writes can hang while NPU is in reset. */
static void coralnpu_load_dtcm(void)
{
    for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
        const struct noext_npu_load_segment *seg = &noext_npu_load_segments[i];

        if (seg->paddr < 0x00100000u) {
            continue;
        }
        printk("rvvtest: DTCM seg %u paddr=0x%08x filesz=%u memsz=%u\n",
               (unsigned)i, seg->paddr, seg->filesz, seg->memsz);
        npu_write_bytes(seg->paddr, seg->data, seg->filesz);
        if (seg->memsz > seg->filesz) {
            npu_zero_bytes(seg->paddr + seg->filesz,
                           seg->memsz - seg->filesz);
        }
    }
}

/* Load IMEM (paddr < 0x100000) while NPU is held in reset. */
static void coralnpu_load_firmware(void)
{
    npu_write32(CORALNPU_RESET_CTRL, 0x1u);
    k_busy_wait(10u);

    printk("rvvtest: IMEM load, total file bytes=%u\n",
           (unsigned)NOEXT_NPU_LOAD_FILE_BYTES);

    for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
        const struct noext_npu_load_segment *seg = &noext_npu_load_segments[i];

        if (seg->paddr >= 0x00100000u) {
            continue;
        }
        printk("rvvtest: IMEM seg %u paddr=0x%08x filesz=%u memsz=%u\n",
               (unsigned)i, seg->paddr, seg->filesz, seg->memsz);
        npu_write_bytes(seg->paddr, seg->data, seg->filesz);
        if (seg->memsz > seg->filesz) {
            npu_zero_bytes(seg->paddr + seg->filesz,
                           seg->memsz - seg->filesz);
        }
    }
}

/* Release NPU from reset. */
static void coralnpu_start(void)
{
    npu_write32(CORALNPU_RESET_CTRL, 0x1u);
    npu_write32(CORALNPU_PC_START, NOEXT_NPU_ENTRY_POINT);
    k_busy_wait(10u);
    npu_write32(CORALNPU_RESET_CTRL, 0x0u);
    k_busy_wait(10u);

    printk("rvvtest: core released, entry=0x%08x\n",
           NOEXT_NPU_ENTRY_POINT);
}

/* Poll until firmware writes DONE_MAGIC or timeout. */
static int coralnpu_wait_done(void)
{
    uint32_t elapsed_us = 0u;
    uint32_t last_accum = 0xffffffffu;

    while (elapsed_us < POLL_TIMEOUT_US) {
        uint32_t cs = npu_read32(CORALNPU_CORE_STATUS);
        uint32_t accum = npu_read32(CORALNPU_SHARED_OFFSET);
        uint32_t done = npu_read32(CORALNPU_DONE_ADDR);

        if (accum != last_accum || done == CORALNPU_DONE_MAGIC) {
            printk("rvvtest: %6u us accum=0x%08x done=0x%08x "
                   "core=0x%08x\n",
                   elapsed_us, accum, done, cs);
            last_accum = accum;
        }

        if (done == CORALNPU_DONE_MAGIC) {
            printk("rvvtest: DONE after %u us\n", elapsed_us);
            return 0;
        }

        if ((cs & CORALNPU_STATUS_FAULT) != 0u) {
            printk("rvvtest: CORE FAULT core_status=0x%08x\n", cs);
            return -100;
        }

        k_busy_wait(POLL_STEP_US);
        elapsed_us += POLL_STEP_US;
    }

    printk("rvvtest: TIMEOUT after %u us\n", elapsed_us);
    return -1;
}

static void coralnpu_verify_outputs(void)
{
    printk("rvvtest: output verification:\n");
    for (uint32_t i = 0u; i < CORALNPU_NUM_OUTPUTS; ++i) {
        uint32_t val = npu_read32(CORALNPU_OUTPUT_BASE + i * 4u);
        uint32_t expected = i + 1u;
        printk("  output[%u] = %u (expected %u) %s\n",
               i, val, expected,
               (val == expected) ? "OK" : "MISMATCH");
    }
}

int main(void)
{
    printk("rvvtest: CoralNPU runtime-stub smoke test\n");
    printk("rvvtest: base=0x%08x entry=0x%08x\n",
           CORALNPU_BASE_ADDR, NOEXT_NPU_ENTRY_POINT);
    printk("rvvtest: seg0=%u bytes  seg1=%u bytes\n",
           (unsigned)noext_npu_load_segments[0].filesz,
           (unsigned)noext_npu_load_segments[1].filesz);

    /* 1. Load DTCM before reset (DTCM writes hang in reset). */
    coralnpu_load_dtcm();

    /* 2. Load IMEM (asserts reset, loads, keeps reset). */
    coralnpu_load_firmware();

    /* 3. Release reset → NPU runs. */
    coralnpu_start();

    /* 4. Wait for completion (DONE_MAGIC at 0x00100108). */
    int ret = coralnpu_wait_done();

    /* 5. Verify outputs. */
    if (ret == 0) {
        coralnpu_verify_outputs();
    }

    if (ret == 0) {
        printk("rvvtest: PASS\n");
    } else {
        printk("rvvtest: FAIL ret=%d\n", ret);
    }

    return ret;
}
