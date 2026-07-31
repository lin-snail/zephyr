// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU data-move smoke test -- Zephyr/OpenTitan host side.
//
// 重点：OpenTitan/Ibex CPU 不能执行 RVV 指令。
// 所以这个 .c 文件里面完全不写 RVV inline asm，CPU 只做：
//   1. 通过 sys_write32/sys_read32 写 CoralNPU ITCM/DTCM/CSR
//   2. 加载 NPU firmware manifest
//   3. 初始化 DTCM 测试数据
//   4. 启动 NPU
//   5. 轮询 NPU 写回的结果
//
// RVV 指令如果要测，必须放在 NPU firmware 里面执行，不能放在 Zephyr CPU 代码里。
//
// Target: opentitan_earlgrey FPGA
// Build : west build -b opentitan_earlgrey samples/rvv_test_move/ --pristine

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "noext_npu_firmware_manifest.h"

/* CoralNPU 在 OpenTitan 侧的 MMIO base */
#define CORALNPU_BASE_ADDR        0x40800000u

/* CoralNPU highmem CSR offset */
#define CORALNPU_RESET_CTRL       0x00200000u
#define CORALNPU_PC_START         0x00200004u
#define CORALNPU_CORE_STATUS      0x00200008u

/* CoralNPU highmem memory map */
#define CORALNPU_ITCM_BASE        0x00000000u
#define CORALNPU_ITCM_END         0x00100000u
#define CORALNPU_DTCM_BASE        0x00100000u
#define CORALNPU_DTCM_END         0x00200000u

/* Shared test addresses in DTCM */
#define CORALNPU_PROGRESS_ADDR    0x001000F4u
#define CORALNPU_DONE_ADDR        0x00100108u
#define CORALNPU_COPY_STATUS_ADDR 0x0010010Cu

#define CORALNPU_OUTPUT_BASE      0x00100140u
#define CORALNPU_NUM_OUTPUTS      4u

#define CORALNPU_VEC_SRC          0x001000D0u
#define CORALNPU_VEC_DST          0x00100120u
#define CORALNPU_VEC_LEN          28u

#define CORALNPU_STATUS_FAULT     (1u << 1)
#define CORALNPU_DONE_MAGIC       0x0BADD00Du
#define CORALNPU_COPY_MAGIC       0xC0DEF00Du

#define POLL_STEP_US              1000u
#define POLL_TIMEOUT_US           5000000u

static inline void npu_write32(uint32_t offset, uint32_t value)
{
    sys_write32(value, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t npu_read32(uint32_t offset)
{
    return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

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

static void npu_write_bytes(uint32_t offset, const void *src, size_t size)
{
    const uint8_t *bytes = (const uint8_t *)src;

    if ((offset & 0x3u) != 0u) {
        for (size_t i = 0u; i < size; ++i) {
            npu_write8(offset + (uint32_t)i, bytes[i]);
        }
        return;
    }

    size_t word_count = size / sizeof(uint32_t);

    for (size_t i = 0u; i < word_count; ++i) {
        uint32_t value =
            ((uint32_t)bytes[i * 4u + 0u] << 0) |
            ((uint32_t)bytes[i * 4u + 1u] << 8) |
            ((uint32_t)bytes[i * 4u + 2u] << 16) |
            ((uint32_t)bytes[i * 4u + 3u] << 24);

        npu_write32(offset + (uint32_t)(i * 4u), value);
    }

    for (size_t i = word_count * 4u; i < size; ++i) {
        npu_write8(offset + (uint32_t)i, bytes[i]);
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

    for (size_t i = 0u; i < word_count; ++i) {
        npu_write32(offset + (uint32_t)(i * 4u), 0u);
    }

    for (size_t i = word_count * 4u; i < size; ++i) {
        npu_write8(offset + (uint32_t)i, 0u);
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
        const struct noext_npu_load_segment *seg = &noext_npu_load_segments[i];

        if (seg->filesz > 0u) {
            npu_write_bytes(seg->paddr, seg->data, seg->filesz);
        }

        if (seg->memsz > seg->filesz) {
            npu_zero_bytes(seg->paddr + seg->filesz, seg->memsz - seg->filesz);
        }
    }
}

static void coralnpu_prepare_test_memory(void)
{
    /*
     * 一定要在 release reset 之前清掉 done。
     * 这样可以避免 host 读到上一次运行留下来的 0x0BADD00D，
     * 或者读到 firmware 早期误写的 done 后马上误判完成。
     */
    npu_write32(CORALNPU_PROGRESS_ADDR, 0u);
    npu_write32(CORALNPU_DONE_ADDR, 0u);
    npu_write32(CORALNPU_COPY_STATUS_ADDR, 0u);

    for (uint32_t i = 0u; i < CORALNPU_NUM_OUTPUTS; ++i) {
        npu_write32(CORALNPU_OUTPUT_BASE + i * 4u, 0u);
    }

    /*
     * CPU 只用普通 byte/word MMIO 写 DTCM。
     * 这里不是 RVV。真正的 RVV copy 应该由 NPU firmware 执行。
     */
    for (uint32_t i = 0u; i < CORALNPU_VEC_LEN; ++i) {
        npu_write8(CORALNPU_VEC_SRC + i, (uint8_t)(0x10u + i));
        npu_write8(CORALNPU_VEC_DST + i, 0u);
    }
}

static bool coralnpu_outputs_ok(void)
{
    for (uint32_t i = 0u; i < CORALNPU_NUM_OUTPUTS; ++i) {
        uint32_t val = npu_read32(CORALNPU_OUTPUT_BASE + i * 4u);
        uint32_t expected = i + 1u;

        if (val != expected) {
            return false;
        }
    }

    return true;
}

static uint32_t coralnpu_vector_copy_mismatches(void)
{
    uint32_t mismatches = 0u;

    for (uint32_t i = 0u; i < CORALNPU_VEC_LEN; ++i) {
        uint8_t src = npu_read8(CORALNPU_VEC_SRC + i);
        uint8_t dst = npu_read8(CORALNPU_VEC_DST + i);

        if (src != dst) {
            ++mismatches;
        }
    }

    return mismatches;
}

static int coralnpu_wait_complete(void)
{
    uint32_t elapsed_us = 0u;
    uint32_t last_progress = 0xffffffffu;
    uint32_t last_done = 0xffffffffu;
    uint32_t last_copy_status = 0xffffffffu;
    uint32_t last_mismatches = 0xffffffffu;
    bool warned_done_early = false;

    while (elapsed_us < POLL_TIMEOUT_US) {
        uint32_t cs = npu_read32(CORALNPU_CORE_STATUS);
        uint32_t progress = npu_read32(CORALNPU_PROGRESS_ADDR);
        uint32_t done = npu_read32(CORALNPU_DONE_ADDR);
        uint32_t copy_status = npu_read32(CORALNPU_COPY_STATUS_ADDR);
        uint32_t mismatches = coralnpu_vector_copy_mismatches();
        bool outputs_ok = coralnpu_outputs_ok();

        if (progress != last_progress ||
            done != last_done ||
            copy_status != last_copy_status ||
            mismatches != last_mismatches) {
            printk("move: %6u us progress=0x%08x done=0x%08x copy=0x%08x "
                   "mismatches=%u outputs_ok=%u core=0x%08x\n",
                   elapsed_us, progress, done, copy_status,
                   mismatches, outputs_ok ? 1u : 0u, cs);

            last_progress = progress;
            last_done = done;
            last_copy_status = copy_status;
            last_mismatches = mismatches;
        }

        if ((cs & CORALNPU_STATUS_FAULT) != 0u) {
            printk("move: CORE FAULT core_status=0x%08x\n", cs);
            return -100;
        }

        /*
         * 不能只看 done。
         * 你之前的问题就是 done=0x0BADD00D 在 0us 就出现，
         * 但 28B copy 的 dst 还是全 0。
         *
         * 所以这里要求：
         *   done magic 出现
         *   output[0..3] 正确
         *   src/dst 28B 完全一致
         *
         * 如果新 NPU firmware 会写 copy_status=0xC0DEF00D，也会被打印出来；
         * 但最终仍以 host 读回字节验证为准。
         */
        if (done == CORALNPU_DONE_MAGIC && outputs_ok && mismatches == 0u) {
            printk("move: COMPLETE after %u us\n", elapsed_us);
            return 0;
        }

        if (done == CORALNPU_DONE_MAGIC && mismatches != 0u && !warned_done_early) {
            printk("move: DONE was seen, but vector copy is not ready; continue polling\n");
            warned_done_early = true;
        }

        k_busy_wait(POLL_STEP_US);
        elapsed_us += POLL_STEP_US;
    }

    printk("move: TIMEOUT after %u us\n", elapsed_us);
    return -1;
}

static void coralnpu_verify_outputs(void)
{
    printk("move: output verification:\n");

    for (uint32_t i = 0u; i < CORALNPU_NUM_OUTPUTS; ++i) {
        uint32_t val = npu_read32(CORALNPU_OUTPUT_BASE + i * 4u);
        uint32_t expected = i + 1u;

        printk("  output[%u] = %u (expected %u) %s\n",
               i, val, expected, (val == expected) ? "OK" : "MISMATCH");
    }
}

static int coralnpu_verify_vector_copy(void)
{
    uint32_t mismatches = 0u;

    printk("move: vector copy verification (%uB: 0x%08x -> 0x%08x):\n",
           CORALNPU_VEC_LEN, CORALNPU_VEC_SRC, CORALNPU_VEC_DST);

    for (uint32_t i = 0u; i < CORALNPU_VEC_LEN; ++i) {
        uint8_t src = npu_read8(CORALNPU_VEC_SRC + i);
        uint8_t dst = npu_read8(CORALNPU_VEC_DST + i);

        if (src != dst) {
            if (mismatches < 8u) {
                printk("  byte[%2u]: src=0x%02x (%3u) dst=0x%02x (%3u) MISMATCH\n",
                       i, src, src, dst, dst);
            }
            ++mismatches;
        }
    }

    printk("  mismatches: %u / %u\n", mismatches, CORALNPU_VEC_LEN);
    return (mismatches == 0u) ? 0 : -4;
}

int main(void)
{
    printk("move: CoralNPU data-move smoke test, CPU no RVV\n");
    printk("move: base=0x%08x entry=0x%08x\n",
           CORALNPU_BASE_ADDR, NOEXT_NPU_ENTRY_POINT);

    /*
     * CPU/Ibex 不执行 RVV。
     * 这里 CPU 只是把 NPU 固件和测试数据写进 CoralNPU。
     */
    coralnpu_hold_reset();
    coralnpu_load_segments();
    coralnpu_prepare_test_memory();
    coralnpu_release_reset(NOEXT_NPU_ENTRY_POINT);

    int ret = coralnpu_wait_complete();

    coralnpu_verify_outputs();

    if (ret == 0) {
        ret = coralnpu_verify_vector_copy();
    } else {
        /* 超时/故障时也打印一次 copy 结果，方便调试。 */
        (void)coralnpu_verify_vector_copy();
    }

    if (ret == 0) {
        printk("move: PASS\n");
    } else {
        printk("move: FAIL ret=%d\n", ret);
    }

    return ret;
}
