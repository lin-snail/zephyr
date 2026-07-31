/*
 * NPU streaming inference test with real audio.
 * Uses test PCM audio (16kHz, "yes"), 400ms hop.
 * The NPU input window remains 15840 samples; each step adds 400ms.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/printk.h>
#include <stdint.h>

#include "kws_firmware_manifest.h"
#include "0a2b400e_nohash_0.h"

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

#define RING_SAMPLES (NPU_RING_BUF_SIZE / 2)

/* Audio params */
#define AUDIO_RATE      16000u
#define INPUT_SAMPLES   15840u
#define HOP_MS          400u
#define HOP_SAMPLES     (AUDIO_RATE * HOP_MS / 1000u)  /* 6400 */

static const char *labels[] = {"silence", "unknown", "yes", "no"};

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
	npu_write32(CORALNPU_RESET_CTRL, 1u);
	k_busy_wait(10);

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

	npu_write32(CORALNPU_PC_START, NOEXT_NPU_ENTRY_POINT);
	npu_write32(CORALNPU_RESET_CTRL, 0u);
	printk("Firmware loaded (%u bytes)\n", NOEXT_NPU_LOAD_FILE_BYTES);
}

/* Write int16 samples to the NPU ring buffer at the given sample position. */
static void ring_write(const int16_t *src, uint32_t count, uint32_t write_pos)
{
	uint32_t ring_base = CORALNPU_BASE_ADDR + NPU_RING_BUFFER;
	uint32_t i = 0u;
	while (i < count) {
		uint32_t pos = (write_pos + i) % RING_SAMPLES;
		uint32_t addr = ring_base + pos * 2u;
		if ((i + 1u) < count && ((pos & 1u) == 0u)) {
			uint32_t lo = (uint16_t)src[i];
			uint32_t hi = (uint16_t)src[i + 1u];
			sys_write32(lo | (hi << 16), (mem_addr_t)addr);
			i += 2u;
		} else {
			uint32_t aligned = addr & ~3u;
			uint32_t shift = (addr & 3u) * 8u;
			uint32_t word = sys_read32((mem_addr_t)aligned);
			word &= ~(0xFFFFu << shift);
			word |= ((uint32_t)(uint16_t)src[i]) << shift;
			sys_write32(word, (mem_addr_t)aligned);
			i++;
		}
	}
}

int main(void)
{
	printk("=== NPU Streaming Test ===\n");
	printk("Audio: %u samples (%u ms @ %u Hz)\n",
	       KWS_PCM_LENGTH, KWS_PCM_LENGTH * 1000 / AUDIO_RATE, AUDIO_RATE);
	printk("Input window: %u samples (%u ms)\n",
	       INPUT_SAMPLES, INPUT_SAMPLES * 1000 / AUDIO_RATE);
	printk("Hop/new audio: %u samples (%u ms)\n", HOP_SAMPLES, HOP_MS);
	printk("\n");

	/* 1. Load firmware */
	npu_load_firmware();

	/* 2. Wait for init_done */
	printk("Waiting for init_done...\n");
	uint32_t t0 = k_cycle_get_32();
	while (npu_read32(NPU_INIT_DONE) != 1u) {
		if (k_cycle_get_32() - t0 > k_ms_to_cyc_ceil32(30000u)) {
			printk("TIMEOUT: init_done\n");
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
			printk("TIMEOUT: ring_ready\n");
			npu_print_log();
			return -1;
		}
		npu_print_log();
		k_busy_wait(10000u);
	}
	printk("ring_ready=1\n\n");
	npu_print_log();

	/* 4. Streaming inference loop */
	uint32_t audio_pos = 0;       /* next sample to write */
	uint32_t infer_count = 0;
	uint32_t wptr = 0;            /* ring write pointer */
	uint32_t rptr = 0;            /* ring read pointer */

	/* Write the full model input window before the first inference. */
	uint32_t initial = (KWS_PCM_LENGTH < INPUT_SAMPLES) ? KWS_PCM_LENGTH : INPUT_SAMPLES;
	ring_write(kws_pcm, initial, 0);
	wptr = initial % RING_SAMPLES;
	npu_write32(NPU_RING_WRITE_PTR, wptr);
	audio_pos = initial;
	printk("Initial write: %u samples, wptr=%u\n\n", initial, wptr);

	/* Trigger first inference */
	npu_write32(NPU_RING_STATUS, RING_READY);

	for (;;) {
		/* Wait for inference to complete */
		t0 = k_cycle_get_32();
		while (npu_read32(NPU_RING_STATUS) != RING_DONE) {
			if (k_cycle_get_32() - t0 > k_ms_to_cyc_ceil32(10000u)) {
				printk("TIMEOUT: inference rs=%u is=%d\n",
				       npu_read32(NPU_RING_STATUS),
				       (int32_t)npu_read32(NPU_INFERENCE_STATUS));
				npu_print_log();
				return -1;
			}
			k_busy_wait(1000u);
		}

		/* Read result */
		uint32_t out = npu_read32(NPU_INFERENCE_OUTPUT);
		int8_t out_bytes[4] = {
			(int8_t)(out & 0xFF),
			(int8_t)((out >> 8) & 0xFF),
			(int8_t)((out >> 16) & 0xFF),
			(int8_t)((out >> 24) & 0xFF),
		};
		int pred = 0;
		for (int i = 1; i < 4; i++) {
			if (out_bytes[i] > out_bytes[pred]) pred = i;
		}
		uint32_t cycles = npu_read32(NPU_TOTAL_CYCLES);
		uint32_t ms = cycles / (24000000u / 1000u);

		infer_count++;
		printk("[%u] end=%u/%u %s (%d) [%d,%d,%d,%d] cyc=%u(%ums) rptr=%u wptr=%u\n",
		       infer_count, audio_pos, KWS_PCM_LENGTH,
		       labels[pred], out_bytes[pred],
		       out_bytes[0], out_bytes[1], out_bytes[2], out_bytes[3],
		       cycles, ms, rptr, wptr);
		npu_print_log();

		if (audio_pos >= KWS_PCM_LENGTH) {
			break;
		}

		/* Advance the fixed-size window by 400ms of newly added audio. */
		rptr = (rptr + HOP_SAMPLES) % RING_SAMPLES;
		npu_write32(NPU_RING_READ_PTR, rptr);

		uint32_t to_write = HOP_SAMPLES;
		if (audio_pos + to_write > KWS_PCM_LENGTH) {
			to_write = KWS_PCM_LENGTH - audio_pos;
		}
		ring_write(kws_pcm + audio_pos, to_write, wptr);
		wptr = (wptr + to_write) % RING_SAMPLES;
		npu_write32(NPU_RING_WRITE_PTR, wptr);
		audio_pos += to_write;

		/* Trigger next inference */
		npu_write32(NPU_RING_STATUS, RING_READY);
	}

	printk("\n=== Streaming Test Complete ===\n");
	printk("Total inferences: %u\n", infer_count);
	printk("Audio processed: %u samples (%u ms)\n",
	       KWS_PCM_LENGTH, KWS_PCM_LENGTH * 1000 / AUDIO_RATE);
	npu_print_log();

	return 0;
}
