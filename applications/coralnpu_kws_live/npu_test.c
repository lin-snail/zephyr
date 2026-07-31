/*
 * NPU firmware test — pre-recorded audio test without PDM.
 * Loads NPU firmware, writes test audio to ring buffer, triggers inference.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/printk.h>
#include <stdint.h>

#include "kws_firmware_manifest.h"

/* NPU address map */
#define CORALNPU_BASE_ADDR  0x42000000u
#define CORALNPU_RESET_CTRL 0x00200000u
#define CORALNPU_PC_START   0x00200004u

/* Shared variable addresses from manifest */
#define NPU_INIT_DONE        NOEXT_NPU_INIT_DONE_ADDR
#define NPU_RING_READY       NOEXT_NPU_RING_READY_ADDR
#define NPU_RING_STATUS      NOEXT_NPU_RING_STATUS_ADDR
#define NPU_RING_STRIDE      NOEXT_NPU_RING_STRIDE_ADDR
#define NPU_RING_READ_PTR    NOEXT_NPU_RING_READ_PTR_ADDR
#define NPU_RING_WRITE_PTR   NOEXT_NPU_RING_WRITE_PTR_ADDR
#define NPU_RING_BUFFER      NOEXT_NPU_RING_BUFFER_ADDR
#define NPU_RING_BUF_SIZE    NOEXT_NPU_RING_BUFFER_SIZE
#define NPU_INFERENCE_STATUS NOEXT_NPU_INFERENCE_STATUS_ADDR
#define NPU_INFERENCE_OUTPUT NOEXT_NPU_INFERENCE_OUTPUT_ADDR
#define NPU_TOTAL_CYCLES     NOEXT_NPU_TOTAL_CYCLES_ADDR
#define NPU_LOG_ADDR         NOEXT_NPU_LOG_ADDR
#define NPU_LOG_SIZE         NOEXT_NPU_LOG_SIZE
#define NPU_LOG_HEAD         NOEXT_NPU_LOG_HEAD_ADDR

#define RING_IDLE  0u
#define RING_READY 1u
#define RING_BUSY  2u
#define RING_DONE  3u

/* Ring buffer is int16 samples, 20480 samples = 40960 bytes */
#define RING_SAMPLES (NPU_RING_BUF_SIZE / 2)

static inline void npu_write32(uint32_t off, uint32_t val)
{
	sys_write32(val, (mem_addr_t)(CORALNPU_BASE_ADDR + off));
}

static inline uint32_t npu_read32(uint32_t off)
{
	return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + off));
}

/* NPU log reader */
static uint32_t g_log_tail = 0;

static void npu_print_log(void)
{
	uint32_t head = npu_read32(NPU_LOG_HEAD);
	if (head == g_log_tail) {
		return;
	}
	while (g_log_tail != head) {
		uint32_t off = NPU_LOG_ADDR + (g_log_tail % NPU_LOG_SIZE);
		char c = (char)(npu_read32(off) & 0xFF);
		if (c == '\n') {
			printk("\n");
		} else if (c >= 32 && c < 127) {
			printk("%c", c);
		}
		g_log_tail++;
	}
}

static void npu_load_firmware(void)
{
	printk("Loading NPU firmware...\n");

	/* Assert reset */
	npu_write32(CORALNPU_RESET_CTRL, 1u);
	k_busy_wait(10);

	/* Load ITCM */
	for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
		const struct noext_npu_load_segment *s = &noext_npu_load_segments[i];
		if (s->paddr >= 0x100000u) continue;
		const uint8_t *d = s->data;
		for (uint32_t j = 0u; j < s->filesz; j += 4u) {
			uint32_t v = (uint32_t)d[j] | ((uint32_t)d[j+1] << 8) |
			             ((uint32_t)d[j+2] << 16) | ((uint32_t)d[j+3] << 24);
			sys_write32(v, (mem_addr_t)(CORALNPU_BASE_ADDR + s->paddr + j));
		}
	}

	/* Load DTCM + zero BSS */
	for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
		const struct noext_npu_load_segment *s = &noext_npu_load_segments[i];
		if (s->paddr < 0x100000u) continue;
		const uint8_t *d = s->data;
		for (uint32_t j = 0u; j < s->filesz; j += 4u) {
			uint32_t v = (uint32_t)d[j] | ((uint32_t)d[j+1] << 8) |
			             ((uint32_t)d[j+2] << 16) | ((uint32_t)d[j+3] << 24);
			sys_write32(v, (mem_addr_t)(CORALNPU_BASE_ADDR + s->paddr + j));
		}
		if (s->memsz > s->filesz) {
			for (uint32_t j = s->paddr + s->filesz;
			     j < s->paddr + s->memsz; j += 4u) {
				sys_write32(0u, (mem_addr_t)(CORALNPU_BASE_ADDR + j));
			}
		}
	}

	/* Set PC_START and release reset */
	npu_write32(CORALNPU_PC_START, NOEXT_NPU_ENTRY_POINT);
	npu_write32(CORALNPU_RESET_CTRL, 0u);
	printk("Firmware loaded (%u bytes)\n", NOEXT_NPU_LOAD_FILE_BYTES);
}

int main(void)
{
	printk("=== NPU Firmware Test ===\n");

	/* 1. Load firmware */
	npu_load_firmware();

	/* 2. Wait for init_done */
	printk("Waiting for init_done...\n");
	uint32_t t0 = k_cycle_get_32();
	while (npu_read32(NPU_INIT_DONE) != 1u) {
		if (k_cycle_get_32() - t0 > k_ms_to_cyc_ceil32(30000u)) {
			printk("TIMEOUT: init_done not set\n");
			npu_print_log();
			return -1;
		}
		npu_print_log();
		k_busy_wait(10000u);
	}
	printk("init_done=1\n");
	npu_print_log();

	/* 3. Wait for ring_ready */
	printk("Waiting for ring_ready...\n");
	t0 = k_cycle_get_32();
	while (npu_read32(NPU_RING_READY) != 1u) {
		if (k_cycle_get_32() - t0 > k_ms_to_cyc_ceil32(10000u)) {
			printk("TIMEOUT: ring_ready not set\n");
			npu_print_log();
			return -1;
		}
		npu_print_log();
		k_busy_wait(10000u);
	}
	printk("ring_ready=1\n");
	npu_print_log();

	/* 4. Write test audio to ring buffer (15840 samples of silence) */
	printk("Writing test audio to ring buffer...\n");
	uint32_t ring_addr = CORALNPU_BASE_ADDR + NPU_RING_BUFFER;
	for (uint32_t i = 0u; i < 15840u; i++) {
		/* Write silence (0) or a simple pattern */
		int16_t sample = (int16_t)(i & 0x7FF);  /* Simple ramp pattern */
		uint32_t byte_off = (i % RING_SAMPLES) * 2u;
		sys_write32((uint16_t)sample, (mem_addr_t)(ring_addr + byte_off));
	}
	npu_write32(NPU_RING_WRITE_PTR, 15840u % RING_SAMPLES);
	npu_write32(NPU_RING_READ_PTR, 0u);
	printk("Audio written: 15840 samples\n");

	/* 5. Trigger inference */
	printk("Setting ring_status=1...\n");
	npu_write32(NPU_RING_STATUS, RING_READY);

	/* 6. Wait for inference to complete */
	printk("Waiting for inference...\n");
	t0 = k_cycle_get_32();
	while (npu_read32(NPU_RING_STATUS) != RING_DONE) {
		if (k_cycle_get_32() - t0 > k_ms_to_cyc_ceil32(10000u)) {
			printk("TIMEOUT: inference not done\n");
			printk("ring_status=%u is=%d\n",
			       npu_read32(NPU_RING_STATUS),
			       (int32_t)npu_read32(NPU_INFERENCE_STATUS));
			npu_print_log();
			return -1;
		}
		npu_print_log();
		k_busy_wait(10000u);
	}

	/* 7. Read results */
	printk("\n=== Inference Result ===\n");
	printk("ring_status=%u\n", npu_read32(NPU_RING_STATUS));
	printk("inference_status=%d\n", (int32_t)npu_read32(NPU_INFERENCE_STATUS));
	printk("total_cycles=%u\n", npu_read32(NPU_TOTAL_CYCLES));

	uint32_t out = npu_read32(NPU_INFERENCE_OUTPUT);
	int8_t out_bytes[4] = {
		(int8_t)(out & 0xFF),
		(int8_t)((out >> 8) & 0xFF),
		(int8_t)((out >> 16) & 0xFF),
		(int8_t)((out >> 24) & 0xFF),
	};
	printk("output: [%d, %d, %d, %d]\n",
	       out_bytes[0], out_bytes[1], out_bytes[2], out_bytes[3]);

	const char *labels[] = {"silence", "unknown", "yes", "no"};
	int pred = 0;
	for (int i = 1; i < 4; i++) {
		if (out_bytes[i] > out_bytes[pred]) pred = i;
	}
	printk("prediction: %s (score=%d)\n", labels[pred], out_bytes[pred]);

	/* Print any remaining NPU logs */
	npu_print_log();

	printk("\n=== Test Complete ===\n");
	return 0;
}
