// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU keyword spotting sample -- Zephyr port.
// Target: opentitan_earlgrey (FPGA)
// Build:  west build -b opentitan_earlgrey samples/kws/ --pristine

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <stdint.h>

#include "kws_test_sample.h"

#define CORALNPU_BASE_ADDR 0x40800000u

#define CORALNPU_RESET_CTRL  0x00200000u
#define CORALNPU_PC_START    0x00200004u
#define CORALNPU_CORE_STATUS 0x00200008u
#define CORALNPU_SHARED_OFFSET   0x00101000u  /* kDtcmAccumulatorAddress */

#define STATUS_FAULT (1u << 1)

#define RESET_BIT      (1u << 0)
#define CLOCK_GATE_BIT (1u << 1)

#define INFERENCE_STATUS_DONE 0
#define INFERENCE_STATUS_BUSY (-1)

#define POLL_TIMEOUT_US  3000000000u
#define POLL_INTERVAL_US 10u
#define DEBUG_LOG_INTERVAL_US 10000000u

static inline void npu_write32(uint32_t offset, uint32_t val)
{
    sys_write32(val, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t npu_read32(uint32_t offset)
{
    return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline void npu_write8(uint32_t offset, uint8_t val)
{
    sys_write8(val, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint8_t npu_read8(uint32_t offset)
{
    return sys_read8((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static void npu_write(uint32_t paddr, const void *src, uint32_t size)
{
    const uint8_t *bytes = src;

    for (uint32_t i = 0u; i < size; i++) {
        npu_write8(paddr + i, bytes[i]);
    }
}

static void npu_read(uint32_t paddr, void *dst, uint32_t size)
{
    uint8_t *bytes = dst;

    for (uint32_t i = 0u; i < size; i++) {
        bytes[i] = npu_read8(paddr + i);
    }
}

static uint64_t npu_read_u64(uint32_t paddr)
{
    uint64_t value = 0u;

    npu_read(paddr, &value, sizeof(value));
    return value;
}

static void npu_write_u64(uint32_t paddr, uint64_t value)
{
    npu_write(paddr, &value, sizeof(value));
}

#if defined(NOEXT_NPU_TOHOST_ADDR) && defined(NOEXT_NPU_FROMHOST_ADDR) && \
    defined(NOEXT_NPU_TOHOST_READY_ADDR) && defined(NOEXT_NPU_FROMHOST_READY_ADDR)
#define HTIF_SYS_CLOSE 57u
#define HTIF_SYS_LSEEK 62u
#define HTIF_SYS_READ  63u
#define HTIF_SYS_WRITE 64u
#define HTIF_SYS_EXIT  93u

static uint64_t npu_handle_htif_packet(const uint64_t packet[8])
{
    uint64_t syscall = packet[0];

    if (syscall == HTIF_SYS_WRITE) {
        return packet[3];
    }
    if (syscall == HTIF_SYS_READ || syscall == HTIF_SYS_CLOSE ||
        syscall == HTIF_SYS_LSEEK || syscall == HTIF_SYS_EXIT) {
        return 0u;
    }
    return (uint64_t)-1;
}

static void npu_service_htif(void)
{
    uint64_t tohost = npu_read_u64(NOEXT_NPU_TOHOST_ADDR);
    uint64_t tohost_ready = npu_read_u64(NOEXT_NPU_TOHOST_READY_ADDR);

    if (tohost == 0u && tohost_ready == 0u) {
        return;
    }

    if (tohost & 1u) {
        npu_write_u64(NOEXT_NPU_TOHOST_ADDR, 0u);
        npu_write_u64(NOEXT_NPU_TOHOST_READY_ADDR, 0u);
        npu_write_u64(NOEXT_NPU_FROMHOST_ADDR, 1u);
        npu_write_u64(NOEXT_NPU_FROMHOST_READY_ADDR, 1u);
        return;
    }

    uint32_t packet_addr = (uint32_t)tohost;
    uint64_t packet[8];

    for (uint32_t i = 0u; i < 8u; i++) {
        packet[i] = npu_read_u64(packet_addr + i * 8u);
    }

    uint64_t result = npu_handle_htif_packet(packet);

    npu_write_u64(packet_addr, result);
    npu_write_u64(NOEXT_NPU_TOHOST_ADDR, 0u);
    npu_write_u64(NOEXT_NPU_TOHOST_READY_ADDR, 0u);
    npu_write_u64(NOEXT_NPU_FROMHOST_ADDR, 1u);
    npu_write_u64(NOEXT_NPU_FROMHOST_READY_ADDR, 1u);
}
#else
static void npu_service_htif(void) {}
#endif

static void npu_zero(uint32_t paddr, uint32_t size)
{
    for (uint32_t i = 0u; i < size; i++) {
        npu_write8(paddr + i, 0u);
    }
}

static void npu_log_debug_snapshot(const char *tag, int32_t status_val)
{
    uint64_t tohost = npu_read_u64(NOEXT_NPU_TOHOST_ADDR);
    uint64_t fromhost = npu_read_u64(NOEXT_NPU_FROMHOST_ADDR);
    uint64_t tohost_ready = npu_read_u64(NOEXT_NPU_TOHOST_READY_ADDR);
    uint64_t fromhost_ready = npu_read_u64(NOEXT_NPU_FROMHOST_READY_ADDR);

    printk("coralnpu kws: %s core_status=0x%08x inf_status=%d"
           " tohost=0x%08llx fromhost=0x%08llx"
           " tohost_rdy=0x%08llx fromhost_rdy=0x%08llx\n",
           tag,
           npu_read32(CORALNPU_CORE_STATUS),
           status_val,
           (unsigned long long)tohost,
           (unsigned long long)fromhost,
           (unsigned long long)tohost_ready,
           (unsigned long long)fromhost_ready);
}

static void npu_load_firmware(void)
{
    printk("coralnpu kws: loading %u segment(s), %u file bytes\n",
           (unsigned)NOEXT_NPU_LOAD_SEGMENT_COUNT,
           //(unsigned)NOEXT_NPU_LOAD_FILE_BYTES);

    for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; i++) {
        const struct noext_npu_load_segment *seg = &noext_npu_load_segments[i];

        printk("coralnpu kws: segment %u paddr=0x%08x filesz=%u memsz=%u\n",
               (unsigned)i, seg->paddr, seg->filesz, seg->memsz);
        npu_write(seg->paddr, seg->data, seg->filesz);
        if (seg->memsz > seg->filesz) {
            npu_zero(seg->paddr + seg->filesz, seg->memsz - seg->filesz);
        }
    }
}

int npu_run_inference(const int8_t *input, int8_t *output)
{
    int32_t status_val = INFERENCE_STATUS_BUSY;

    npu_write32(CORALNPU_RESET_CTRL, RESET_BIT);
    k_busy_wait(10u);
    printk("coralnpu kws: reset asserted, core_status=0x%08x\n",
           npu_read32(CORALNPU_CORE_STATUS));

    npu_load_firmware();

    npu_write32(CORALNPU_PC_START, NOEXT_NPU_ENTRY_POINT);
    npu_write(NOEXT_NPU_INFERENCE_INPUT_ADDR, input, NOEXT_NPU_INFERENCE_INPUT_SIZE);

    int32_t busy = INFERENCE_STATUS_BUSY;

    npu_write(NOEXT_NPU_INFERENCE_STATUS_ADDR, &busy, sizeof(busy));
    npu_read(NOEXT_NPU_INFERENCE_STATUS_ADDR, &status_val, sizeof(status_val));
    printk("coralnpu kws: input data written, waiting for core to be ready\n");
    printk("coralnpu kws: after preload input/status, inf_status=%d\n", status_val);
    npu_log_debug_snapshot("before-release", status_val);

    npu_write32(CORALNPU_RESET_CTRL, 0u);
    printk("coralnpu kws: core released, waiting for inference\n");
    npu_log_debug_snapshot("after-release", status_val);

    uint32_t elapsed_us = 0u;
    uint32_t next_log_us = 0u;

    while (elapsed_us < POLL_TIMEOUT_US) {
        npu_service_htif();
        npu_read(NOEXT_NPU_INFERENCE_STATUS_ADDR, &status_val, sizeof(status_val));
        if (status_val == INFERENCE_STATUS_DONE) {
            npu_log_debug_snapshot("done", status_val);
            break;
        }
        if (npu_read32(CORALNPU_CORE_STATUS) & STATUS_FAULT) {
            npu_log_debug_snapshot("fault", status_val);
            return -2;
        }
        if (elapsed_us >= next_log_us) {
            npu_log_debug_snapshot("poll", status_val);
            next_log_us += DEBUG_LOG_INTERVAL_US;
        }
        k_busy_wait(POLL_INTERVAL_US);
        elapsed_us += POLL_INTERVAL_US;
    }

    if (status_val != INFERENCE_STATUS_DONE) {
        npu_log_debug_snapshot("timeout", status_val);
        return -1;
    }

    npu_read(NOEXT_NPU_INFERENCE_OUTPUT_ADDR, output, NOEXT_NPU_INFERENCE_OUTPUT_SIZE);
    return 0;
}

int coralnpu_selftest(void)
{
    int8_t output[NOEXT_NPU_INFERENCE_OUTPUT_SIZE];
    int ret = npu_run_inference(kws_test_sample_input, output);

    if (ret != 0) {
        return ret;
    }

    int pred = 0;

    printk("coralnpu kws: output logits:");
    for (uint32_t i = 0u; i < NOEXT_NPU_INFERENCE_OUTPUT_SIZE; i++) {
        printk(" %d", output[i]);
        if (output[i] > output[pred]) {
            pred = (int)i;
        }
    }
    printk("\n");

    if (pred != kws_test_sample_expected_pred) {
        printk("coralnpu kws: prediction mismatch, got %d expected %d\n",
               pred, kws_test_sample_expected_pred);
        return -3;
    }

    printk("coralnpu kws: predicted %d (%s)\n",
           pred, kws_test_sample_label_name);
    return 0;
}

int main(void)
{
    printk("coralnpu kws: Zephyr sample\n");
    printk("coralnpu kws: base = 0x%08x\n", CORALNPU_BASE_ADDR);
    printk("coralnpu kws: reset ctrl offset = 0x%08x\n", CORALNPU_RESET_CTRL);
    printk("coralnpu kws: pc_start offset   = 0x%08x\n", CORALNPU_PC_START);

    int ret = coralnpu_selftest();

    if (ret == 0) {
        printk("coralnpu kws: PASS\n");
    } else {
        printk("coralnpu kws: FAIL ret=%d\n", ret);
    }

    return ret;
}
