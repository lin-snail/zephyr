// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU keyword spotting sample -- simplified Zephyr port.
// Target: opentitan_earlgrey (FPGA)

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <stddef.h>
#include <stdint.h>

#include "kws_test_vectors.h"
#include "noext_npu_firmware_manifest_v2.h"

#define CORALNPU_BASE_ADDR   0x40800000u
#define CORALNPU_RESET_CTRL  0x00200000u
#define CORALNPU_PC_START    0x00200004u
#define CORALNPU_CORE_STATUS 0x00200008u
#define CORALNPU_SHARED_OFFSET 0x001000F4u  /* main_accumulator in this firmware */

#define CORALNPU_STATUS_FAULT    (1u << 1)
#define INFERENCE_STATUS_BUSY    (-1)
#define INFERENCE_STATUS_DONE    0
#define POLL_STEP_US             1000u
#define POLL_TIMEOUT_US          600000000u
#define POLL_HEARTBEAT_US        1000000u
#define HTIF_SYS_WRITE           64u
#define HTIF_LOG_CHUNK_BYTES     96u
#define NPU_RESOLVER_BASE        0x001ffea4u
#define NPU_RESOLVER_REG_SIZE    28u
#define NPU_RESOLVER_REG_COUNT   5u
#define KWS_TEST_SAMPLE_INDEX    0u
#define KWS_LABEL_NAME_LEN       5u

static const uint8_t *kws_test_vectors_bytes(void)
{
    return (const uint8_t *)kws_test_vectors_words;
}

static const uint8_t *kws_test_input(void)
{
    return &kws_test_vectors_bytes()[INPUTS_OFFSET +
                                     KWS_TEST_SAMPLE_INDEX * NOEXT_NPU_INFERENCE_INPUT_SIZE];
}

static int32_t kws_test_read_i32(uint32_t offset)
{
    const uint8_t *bytes = &kws_test_vectors_bytes()[offset];

    return (int32_t)(((uint32_t)bytes[0] << 0u) |
                     ((uint32_t)bytes[1] << 8u) |
                     ((uint32_t)bytes[2] << 16u) |
                     ((uint32_t)bytes[3] << 24u));
}

static int32_t kws_test_expected_pred(void)
{
    return kws_test_read_i32(BASELINE_PREDS_OFFSET +
                             KWS_TEST_SAMPLE_INDEX * sizeof(int32_t));
}

static void kws_test_label_name(int pred, char label[KWS_LABEL_NAME_LEN + 1u])
{
    const uint32_t offset = LABEL_NAMES_OFFSET + (uint32_t)pred * KWS_LABEL_NAME_LEN;

    for (uint32_t i = 0u; i < KWS_LABEL_NAME_LEN; ++i) {
        label[i] = (char)kws_test_vectors_bytes()[offset + i];
    }
    label[KWS_LABEL_NAME_LEN] = '\0';
}

static inline void npu_write32(uint32_t offset, uint32_t value)
{
    sys_write32(value, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t npu_read32(uint32_t offset)
{
    return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline void npu_write64(uint32_t offset, uint64_t value)
{
    npu_write32(offset, (uint32_t)value);
    npu_write32(offset + 4u, (uint32_t)(value >> 32u));
}

static inline uint64_t npu_read64(uint32_t offset)
{
    uint64_t lo = npu_read32(offset);
    uint64_t hi = npu_read32(offset + 4u);

    return lo | (hi << 32u);
}

static void npu_write8(uint32_t offset, uint8_t value)
{
    uint32_t aligned_offset = offset & ~0x3u;
    uint32_t shift = (offset & 0x3u) * 8u;
    uint32_t word = npu_read32(aligned_offset);

    word = (word & ~(0xffu << shift)) | ((uint32_t)value << shift);
    npu_write32(aligned_offset, word);
}

static uint8_t npu_read8(uint32_t offset)
{
    uint32_t aligned_offset = offset & ~0x3u;
    uint32_t shift = (offset & 0x3u) * 8u;

    return (uint8_t)(npu_read32(aligned_offset) >> shift);
}

static const char *coralnpu_progress_name(uint32_t value)
{
    switch (value) {
    case 0x1000u: return "main: model loaded";
    case 0x10ffu: return "main: model version mismatch";
    case 0x2000u: return "main: register ops";
    case 0x20ffu: return "main: register ops failed";
    case 0x2100u: return "ops: AddResizeBilinear";
    case 0x21ffu: return "ops: AddResizeBilinear failed";
    case 0x2200u: return "ops: AddConv2D";
    case 0x22ffu: return "ops: AddConv2D failed";
    case 0x2300u: return "ops: AddMaxPool2D";
    case 0x23ffu: return "ops: AddMaxPool2D failed";
    case 0x2400u: return "ops: AddReshape";
    case 0x24ffu: return "ops: AddReshape failed";
    case 0x2500u: return "ops: AddFullyConnected";
    case 0x25ffu: return "ops: AddFullyConnected failed";
    case 0x2600u: return "ops: done";
    case 0x3000u: return "main: interpreter ctor";
    case 0x3100u: return "main: AllocateTensors";
    case 0x31ffu: return "main: AllocateTensors failed";
    case 0x3200u: return "main: RunInference";
    case 0x4000u: return "infer: validate input";
    case 0x40ffu: return "infer: input invalid";
    case 0x4100u: return "infer: copy input";
    case 0x4200u: return "infer: invoke";
    case 0x42ffu: return "infer: invoke failed";
    case 0x4300u: return "infer: validate output";
    case 0x43ffu: return "infer: output invalid";
    case 0x4400u: return "infer: copy output";
    case 0x4500u: return "infer: done";
    case 0x5000u: return "main: success";
    case 0x50ffu: return "main: failure";
    default: return "";
    }
}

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

static void coralnpu_htif_dump_write(uint32_t buffer_addr, uint32_t size)
{
    char chunk[HTIF_LOG_CHUNK_BYTES + 1u];

    while (size > 0u) {
        uint32_t chunk_size = size;

        if (chunk_size > HTIF_LOG_CHUNK_BYTES) {
            chunk_size = HTIF_LOG_CHUNK_BYTES;
        }

        npu_read_bytes(buffer_addr, chunk, chunk_size);
        for (uint32_t i = 0u; i < chunk_size; ++i) {
            if (chunk[i] == '\0') {
                chunk[i] = ' ';
            }
        }
        chunk[chunk_size] = '\0';
        printk("coralnpu htif: %s", chunk);

        buffer_addr += chunk_size;
        size -= chunk_size;
    }
}

static void coralnpu_service_htif(void)
{
    uint64_t tohost_ready = npu_read64(NOEXT_NPU_TOHOST_READY_ADDR);

    if (tohost_ready == 0u) {
        return;
    }

    uint64_t tohost = npu_read64(NOEXT_NPU_TOHOST_ADDR);

    if ((tohost & 0x1u) != 0u) {
        printk("coralnpu htif: exit status=%u\n", (uint32_t)(tohost >> 1u));
    } else if (tohost != 0u) {
        uint32_t packet_addr = (uint32_t)tohost;
        uint32_t syscall_num = (uint32_t)npu_read64(packet_addr + 0u);
        uint32_t arg0 = (uint32_t)npu_read64(packet_addr + 8u);
        uint32_t arg1 = (uint32_t)npu_read64(packet_addr + 16u);
        uint32_t arg2 = (uint32_t)npu_read64(packet_addr + 24u);
        uint64_t retval = 0u;

        if (syscall_num == HTIF_SYS_WRITE) {
            if (arg2 != 0u) {
                coralnpu_htif_dump_write(arg1, arg2);
            }
            retval = arg2;
        } else {
            printk("coralnpu htif: syscall=%u a0=0x%08x a1=0x%08x a2=0x%08x\n",
                   syscall_num, arg0, arg1, arg2);
        }

        npu_write64(packet_addr + 0u, retval);
    }

    npu_write64(NOEXT_NPU_TOHOST_ADDR, 0u);
    npu_write64(NOEXT_NPU_TOHOST_READY_ADDR, 0u);
    npu_write64(NOEXT_NPU_FROMHOST_ADDR, 1u);
    npu_write64(NOEXT_NPU_FROMHOST_READY_ADDR, 1u);
}

static void coralnpu_dump_resolver(void)
{
    uint32_t registrations_len = npu_read32(NPU_RESOLVER_BASE + 144u);
    uint32_t num_builtin_ops = npu_read32(NPU_RESOLVER_BASE + 188u);

    printk("coralnpu resolver: base=0x%08x registrations_len=%u num_builtin_ops=%u\n",
           NPU_RESOLVER_BASE, registrations_len, num_builtin_ops);

    for (uint32_t i = 0u; i < NPU_RESOLVER_REG_COUNT; ++i) {
        uint32_t reg_base = NPU_RESOLVER_BASE + 4u + i * NPU_RESOLVER_REG_SIZE;
        uint32_t builtin_code = npu_read32(reg_base + 20u);
        uint32_t builtin_codes_entry = npu_read32(NPU_RESOLVER_BASE + 148u + i * 4u);
        uint32_t parser_entry = npu_read32(NPU_RESOLVER_BASE + 168u + i * 4u);

        printk("coralnpu resolver: reg[%u] builtin=%u builtin_codes[%u]=%u parser=0x%08x\n",
               i, builtin_code, i, builtin_codes_entry, parser_entry);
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
                    kws_test_input(),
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
    uint32_t last_accum = 0xffffffffu;
    uint32_t last_heartbeat_us = 0u;

    while (elapsed_us < POLL_TIMEOUT_US) {
        uint32_t cs;
        uint32_t rst;
        uint32_t accum;
        uint32_t toh0;
        uint32_t toh1;
        uint32_t trdy;
        uint32_t fh0;

        npu_read_bytes(NOEXT_NPU_INFERENCE_STATUS_ADDR, &status, sizeof(status));
        coralnpu_service_htif();
        cs = npu_read32(CORALNPU_CORE_STATUS);
        rst = npu_read32(CORALNPU_RESET_CTRL);
        accum = npu_read32(CORALNPU_SHARED_OFFSET);
        toh0 = npu_read32(NOEXT_NPU_TOHOST_ADDR);
        toh1 = npu_read32(NOEXT_NPU_TOHOST_ADDR + 4u);
        trdy = npu_read32(NOEXT_NPU_TOHOST_READY_ADDR);
        fh0 = npu_read32(NOEXT_NPU_FROMHOST_ADDR);

        if (accum != last_accum ||
            elapsed_us - last_heartbeat_us >= POLL_HEARTBEAT_US) {
            const char *name = coralnpu_progress_name(accum);

            printk("coralnpu kws: progress @%u us accum=0x%08x",
                   elapsed_us, accum);
            if (name[0] != '\0') {
                printk(" (%s)", name);
            }
            printk(" status=%d rst=0x%08x core=0x%08x\n", status, rst, cs);
            printk("  tohost=0x%08x_%08x tohost_ready=0x%08x fromhost=0x%08x\n",
                   toh1, toh0, trdy, fh0);
            last_accum = accum;
            last_heartbeat_us = elapsed_us;
        }

        if (status == INFERENCE_STATUS_DONE) {
            printk("coralnpu kws: inference done after ~%u us\n", elapsed_us);
            return 0;
        }
        if ((cs & CORALNPU_STATUS_FAULT) != 0u) {
            printk("coralnpu kws: core fault, core_status=0x%08x status=%d\n",
                   cs, status);
            coralnpu_dump_resolver();
            return -100;
        }
        if (status != INFERENCE_STATUS_BUSY) {
            printk("coralnpu kws: firmware error status=%d\n", status);
            coralnpu_dump_resolver();
            return status;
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
    int32_t expected_pred = kws_test_expected_pred();
    char pred_label[KWS_LABEL_NAME_LEN + 1u];
    char expected_label[KWS_LABEL_NAME_LEN + 1u];
    int pred = 0;

    /* --- Diagnostic: scan DTCM 0x00100000..0x001000ff after inference.
     * Non-zero entries reveal where NPU actually wrote output.
     * Confirms STATUS (0x001000f8) and ACCUM (0x001000f4) values.
     * If input[0..7] (0x001000100) is zero: NPU startup zeroed the input. */
    printk("post-infer DTCM scan [0x00100000..0x001000ff]:\n");
    for (uint32_t _a = 0x00100000u; _a < 0x00100100u; _a += 4u) {
        uint32_t _v = npu_read32(_a);
        if (_v != 0u) {
            printk("  0x%08x: 0x%08x\n", _a, _v);
        }
    }
    {
        uint32_t post_inp0 = npu_read32(NOEXT_NPU_INFERENCE_INPUT_ADDR);
        uint32_t post_inp1 = npu_read32(NOEXT_NPU_INFERENCE_INPUT_ADDR + 4u);
        printk("post-infer: input[0..7]=0x%08x 0x%08x (expect non-zero)\n",
               post_inp0, post_inp1);
        if (post_inp0 == 0u && post_inp1 == 0u) {
            printk("  WARNING: input zeroed by NPU startup -- root cause\n");
        }
    }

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

    kws_test_label_name(pred, pred_label);
    if (expected_pred >= 0 &&
        expected_pred < (int32_t)(LABEL_NAMES_SIZE / KWS_LABEL_NAME_LEN)) {
        kws_test_label_name((int)expected_pred, expected_label);
    } else {
        expected_label[0] = '\0';
    }

    printk("coralnpu kws: predicted %d (%s), expected %d (%s)\n",
           pred, pred_label, expected_pred, expected_label);

    if (pred != expected_pred) {
        printk("coralnpu kws: prediction mismatch\n");
        return -1;
    }

    return 0;
}

int main(void)
{
    int ret;

    printk("coralnpu kws: simplified sample\n");
    printk("coralnpu kws: patch = rvv-copy-x13 + htif-ack + resolver-dump\n");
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

    /* --- Diagnostic: verify DTCM before NPU start ---
     * input[0..7] should be non-zero (0xece1e9eb ... for sample 0).
     * status must be -1.  output must be 0.
     * If input is 0 here the prepare_inference write failed. */
    {
        uint32_t pre_inp0 = npu_read32(NOEXT_NPU_INFERENCE_INPUT_ADDR);
        uint32_t pre_inp1 = npu_read32(NOEXT_NPU_INFERENCE_INPUT_ADDR + 4u);
        int32_t  pre_status;
        npu_read_bytes(NOEXT_NPU_INFERENCE_STATUS_ADDR, &pre_status,
                       sizeof(pre_status));
        uint32_t pre_out = npu_read32(NOEXT_NPU_INFERENCE_OUTPUT_ADDR);
        printk("pre-start: input[0..7]=0x%08x 0x%08x (expect non-zero)\n",
               pre_inp0, pre_inp1);
        printk("pre-start: status=%d (expect -1)\n", pre_status);
        printk("pre-start: output=0x%08x (expect 0x0)\n", pre_out);
    }

    /* Load IMEM while in reset, then release */
    coralnpu_load_firmware();
    coralnpu_start();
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

    ret = coralnpu_read_prediction();
    if (ret != 0) {
        printk("coralnpu kws: FAIL ret=%d\n", ret);
        return ret;
    }

    printk("coralnpu kws: PASS\n");
    return 0;
}
