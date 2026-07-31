// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU KWS (Keyword Spotting) inference test, Zephyr port.
//
// Loads the dual-model KWS firmware into NPU ITCM/DTCM,
// releases the NPU, then polls inference_status for results.
//
// Firmware: audio_preprocessor_int8 + micro_speech_quantized
//   PCM input (built-in "yes" audio) → 49×40 features → 4-class output
//   Expected: inference_output[2] (yes) has highest value

#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "kws_firmware_manifest.h"
#include "0a2b400e_nohash_0.h"  /* kws_pcm[KWS_PCM_LENGTH] */

/* ============================================================
 * NPU 地址定义
 *
 * 来源: OpenTitan main_v0.1 分支
 *   - hw/top_earlgrey/sw/autogen/top_earlgrey_memory.h (line 874)
 *   - hw/ip/coralnpu/rtl/coralnpu_autoboot_axi.sv (CsrBaseAddr = 0x200000)
 *   - hw/ip/coralnpu/rtl/coralnpu_tlul_to_axi.sv (ITCM/DTCM/CoreCSR map)
 *
 * 地址映射 (NPU 内部 22-bit AXI 地址):
 *   0x000000-0x0FFFFF  ITCM (1 MiB)
 *   0x100000-0x1FFFFF  DTCM (1 MiB)
 *   0x200000-0x200FFF  CoreCSR (4 KiB)
 * ============================================================ */
#define CORALNPU_BASE_ADDR              0x42000000u

/* CoreCSR 寄存器 (NPU 内部偏移, HighmemAxi 布局) */
#define CORALNPU_RESET_CTRL             0x00200000u
#define CORALNPU_PC_START               0x00200004u
#define CORALNPU_CORE_STATUS            0x00200008u

/* KWS 固件 DTCM 符号地址 (来自 kws_firmware_manifest.h) */
#define CORALNPU_INFERENCE_STATUS       NOEXT_NPU_INFERENCE_STATUS_ADDR
#define CORALNPU_INFERENCE_MODE         NOEXT_NPU_INFERENCE_MODE_ADDR
#define CORALNPU_INFERENCE_OUTPUT       NOEXT_NPU_INFERENCE_OUTPUT_ADDR
#define CORALNPU_INFERENCE_COMMAND      NOEXT_NPU_INFERENCE_COMMAND_ADDR
#define CORALNPU_PCM_INPUT              NOEXT_NPU_INFERENCE_INPUT_ADDR

/* Benchmark 计时变量地址 */
#define CORALNPU_PREPROC_CYCLES         NOEXT_NPU_PREPROC_CYCLES_ADDR
#define CORALNPU_CLASSIFY_CYCLES        NOEXT_NPU_CLASSIFY_CYCLES_ADDR
#define CORALNPU_TOTAL_CYCLES           NOEXT_NPU_TOTAL_CYCLES_ADDR

/* 环形缓冲区地址 (inference_mode == 3) */
#define CORALNPU_RING_STATUS            0x00100110u
#define CORALNPU_RING_STRIDE            0x00100114u
#define CORALNPU_RING_READ_PTR          0x00100118u
#define CORALNPU_RING_WRITE_PTR         0x0010011cu
#define CORALNPU_RING_BUFFER            0x00116190u
#define CORALNPU_RING_BUFFER_SIZE       20480u  /* 样本数 */

/* 环形缓冲区状态 */
#define RING_STATUS_IDLE     0u
#define RING_STATUS_READY    1u
#define RING_STATUS_BUSY     2u
#define RING_STATUS_DONE     3u

/* NPU 时钟频率 */
#define NPU_CLK_HZ          24000000u
#define AUDIO_SAMPLE_RATE    16000u

/* 分类标签 */
#define NUM_CATEGORIES 4
static const char *category_labels[NUM_CATEGORIES] = {
	"silence", "unknown", "yes", "no",
};

/* 超时: 24MHz 下推理预计 1-3 秒, 留 10 秒余量 */
#define KWS_INFERENCE_TIMEOUT_US  10000000u
#define KWS_POLL_STEP_US          1000u

/* ============================================================
 * NPU MMIO 读写
 * ============================================================ */
static void npu_write32(uint32_t offset, uint32_t value)
{
	sys_write32(value, CORALNPU_BASE_ADDR + offset);
}

static uint32_t npu_read32(uint32_t offset)
{
	return sys_read32(CORALNPU_BASE_ADDR + offset);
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
		sys_write32(value, CORALNPU_BASE_ADDR + offset +
				  (uint32_t)(i * sizeof(uint32_t)));
	}

	/* 尾部字节 */
	size_t tail = word_count * sizeof(uint32_t);
	for (size_t i = tail; i < size; ++i) {
		uint32_t aligned_off = (offset + (uint32_t)i) & ~0x3u;
		uint32_t shift = ((offset + (uint32_t)i) & 0x3u) * 8u;
		uint32_t word = sys_read32(CORALNPU_BASE_ADDR + aligned_off);
		word = (word & ~(0xffu << shift)) | ((uint32_t)bytes[i] << shift);
		sys_write32(word, CORALNPU_BASE_ADDR + aligned_off);
	}
}

/* ============================================================
 * NPU 固件加载 (segment-based, 参考 cyk_kws)
 * ============================================================ */
static int npu_load_firmware(void)
{
	printk("=== NPU 固件加载 ===\n");

	/* Step 1: 持复位 (防止 autoboot 干扰) */
	printk("  1. Assert reset...\n");
	npu_write32(CORALNPU_RESET_CTRL, 0x1u);
	k_busy_wait(10);

	/* Step 2: 加载 ITCM segments (paddr < 0x100000) */
	printk("  2. Loading ITCM segments...\n");
	for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
		const struct noext_npu_load_segment *seg =
			&noext_npu_load_segments[i];
		if (seg->paddr >= 0x00100000u) {
			continue;
		}
		printk("     ITCM seg[%u] paddr=0x%08x filesz=%u\n",
		       (unsigned)i, seg->paddr, seg->filesz);
		uint32_t t0 = k_cycle_get_32();
		npu_write_bytes(seg->paddr, seg->data, seg->filesz);
		uint32_t t1 = k_cycle_get_32();
		printk("     loaded in %u cycles\n", t1 - t0);
	}

	/* Step 3: 加载 DTCM segments (paddr >= 0x100000) */
	printk("  3. Loading DTCM segments...\n");
	for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
		const struct noext_npu_load_segment *seg =
			&noext_npu_load_segments[i];
		if (seg->paddr < 0x00100000u) {
			continue;
		}
		printk("     DTCM seg[%u] paddr=0x%08x filesz=%u memsz=%u\n",
		       (unsigned)i, seg->paddr, seg->filesz, seg->memsz);
		uint32_t t0 = k_cycle_get_32();
		npu_write_bytes(seg->paddr, seg->data, seg->filesz);
		/* BSS 部分清零 */
		if (seg->memsz > seg->filesz) {
			uint32_t bss_start = seg->paddr + seg->filesz;
			uint32_t bss_size = seg->memsz - seg->filesz;
			for (uint32_t j = 0; j < bss_size; j += 4) {
				sys_write32(0, CORALNPU_BASE_ADDR + bss_start + j);
			}
		}
		uint32_t t1 = k_cycle_get_32();
		printk("     loaded in %u cycles\n", t1 - t0);
	}

	/* Step 4: 设置 inference_mode = 2 (外部 PCM 模式) */
	printk("  4. Set inference_mode = 2 (external PCM)\n");
	npu_write32(CORALNPU_INFERENCE_MODE, 2u);

	/* Step 5: 写入外部 PCM 音频到 pcm_input */
	{
		const uint32_t kPcmNeeded = 15840u; /* 480 + 48×320 */
		uint32_t pcm_count = (KWS_PCM_LENGTH < kPcmNeeded)
		                     ? KWS_PCM_LENGTH : kPcmNeeded;
		printk("  5. Writing PCM: %u samples (%u bytes)\n",
		       (unsigned)pcm_count, (unsigned)(pcm_count * 2));
		uint32_t t0 = k_cycle_get_32();
		uint32_t pcm_word_count = (pcm_count + 1) / 2;
		const uint16_t *pcm = (const uint16_t *)kws_pcm;
		for (uint32_t i = 0; i < pcm_word_count; i++) {
			uint32_t lo = (uint32_t)pcm[i * 2];
			uint32_t hi = (i * 2 + 1 < pcm_count)
			              ? (uint32_t)pcm[i * 2 + 1] : 0;
			npu_write32(CORALNPU_PCM_INPUT + i * 4, lo | (hi << 16));
		}
		uint32_t t1 = k_cycle_get_32();
		printk("     PCM inject: %u cycles (%u ms @ 24MHz)\n",
		       t1 - t0, (t1 - t0) / 24000u);
	}

	/* Step 6: 设置 inference_status = -1 */
	npu_write32(CORALNPU_INFERENCE_STATUS, 0xFFFFFFFFu);

	/* Step 7: 设置 PC_START = 0 (ITCM 起始) */
	printk("  6. Set PC_START = 0x%08x\n", NOEXT_NPU_ENTRY_POINT);
	npu_write32(CORALNPU_PC_START, NOEXT_NPU_ENTRY_POINT);

	/* Step 8: 释放复位 */
	printk("  7. Release reset\n");
	npu_write32(CORALNPU_RESET_CTRL, 0x0u);

	printk("  NPU started!\n");
	return 0;
}

/* ============================================================
 * 推理结果读取
 * ============================================================ */
static void npu_print_result(void)
{
	int32_t status = (int32_t)npu_read32(CORALNPU_INFERENCE_STATUS);

	uint32_t output_word = npu_read32(CORALNPU_INFERENCE_OUTPUT);
	int8_t out[NUM_CATEGORIES] = {
		(int8_t)(output_word & 0xFF),
		(int8_t)((output_word >> 8) & 0xFF),
		(int8_t)((output_word >> 16) & 0xFF),
		(int8_t)((output_word >> 24) & 0xFF),
	};

	/* argmax */
	int max_idx = 0;
	for (int i = 1; i < NUM_CATEGORIES; i++) {
		if (out[i] > out[max_idx]) {
			max_idx = i;
		}
	}

	printk("=== 推理结果 ===\n");
	printk("  inference_status = %d\n", (int)status);
	printk("  inference_output = [%d, %d, %d, %d]\n",
	       out[0], out[1], out[2], out[3]);
	printk("  prediction = %s (index=%d, value=%d)\n",
	       category_labels[max_idx], max_idx, out[max_idx]);
	printk("  [silence=%d, unknown=%d, yes=%d, no=%d]\n",
	       out[0], out[1], out[2], out[3]);
}

/* ============================================================
 * Benchmark 计时读取
 * ============================================================ */
static void npu_print_benchmark(void)
{
	uint32_t preproc_c = npu_read32(CORALNPU_PREPROC_CYCLES);
	uint32_t classify_c = npu_read32(CORALNPU_CLASSIFY_CYCLES);
	uint32_t total_c = npu_read32(CORALNPU_TOTAL_CYCLES);

	printk("=== Benchmark ===\n");
	printk("  Preprocessor : %u cycles (%u ms @ 24MHz)\n",
	       preproc_c, preproc_c / 24000u);
	printk("  Classifier   : %u cycles (%u ms @ 24MHz)\n",
	       classify_c, classify_c / 24000u);
	printk("  Total        : %u cycles (%u ms @ 24MHz)\n",
	       total_c, total_c / 24000u);
}

/* ============================================================
 * 环形缓冲区流式 KWS
 * ============================================================ */

/**
 * 写入 PCM 样本到 NPU 环形缓冲区
 * 处理回绕: 如果写入跨越缓冲区末尾，分两段写
 */
static void ring_write_samples(const int16_t *samples, uint32_t count,
                               uint32_t write_ptr)
{
	for (uint32_t i = 0; i < count; i++) {
		uint32_t pos = (write_ptr + i) % CORALNPU_RING_BUFFER_SIZE;
		uint32_t addr = CORALNPU_RING_BUFFER + pos * 2;
		/* 每次写 2 个样本 (32-bit) */
		if (i + 1 < count) {
			uint32_t lo = (uint16_t)samples[i];
			uint32_t hi = (uint16_t)samples[i + 1];
			npu_write32(addr, lo | (hi << 16));
			i++;
		} else {
			/* 最后一个奇数样本 */
			uint32_t aligned = addr & ~3u;
			uint32_t word = npu_read32(aligned);
			uint32_t shift = (addr & 3u) * 8;
			word = (word & ~(0xFFFFu << shift)) | ((uint16_t)samples[i] << shift);
			npu_write32(aligned, word);
		}
	}
}

/**
 * 流式 KWS 推理 (环形缓冲区模式)
 *
 * @param audio_stream  音频数据指针 (int16 PCM)
 * @param total_samples 音频总样本数
 * @param stride_samples 每次推理后窗口滑动的样本数
 *                       0 = 自适应 (根据推理时间自动计算)
 * @return 0=成功
 */
int npu_streaming_kws(const int16_t *audio_stream, uint32_t total_samples,
                      uint32_t stride_samples)
{
	/* 1. 加载固件 */
	printk("=== Streaming KWS ===\n");
	int ret = npu_load_firmware();
	if (ret != 0) {
		printk("FAILED: firmware load error\n");
		return ret;
	}

	/* 2. 设置环形缓冲区模式 */
	npu_write32(CORALNPU_INFERENCE_MODE, 3u);
	npu_write32(CORALNPU_RING_STRIDE, stride_samples ? stride_samples : 320u);
	npu_write32(CORALNPU_RING_READ_PTR, 0u);
	npu_write32(CORALNPU_RING_WRITE_PTR, 0u);

	/* 3. 写入首批音频 (至少 15840 样本) */
	uint32_t initial = (total_samples < 15840u) ? total_samples : 15840u;
	printk("Writing initial %u samples to ring buffer...\n", initial);
	uint32_t t0 = k_cycle_get_32();
	ring_write_samples(audio_stream, initial, 0u);
	uint32_t t1 = k_cycle_get_32();
	printk("  Ring write: %u cycles (%u ms)\n", t1 - t0, (t1 - t0) / 24000u);

	npu_write32(CORALNPU_RING_WRITE_PTR, initial);

	/* 4. 启动 NPU (inference_mode=3 已设置) */

	/* 5. 流式推理循环 */
	uint32_t audio_pos = initial;  /* 已写入的音频位置 */
	uint32_t infer_count = 0;
	uint32_t total_stride = 0;

	while (audio_pos < total_samples || npu_read32(CORALNPU_RING_STATUS) == RING_STATUS_DONE) {
		uint32_t ring_status = npu_read32(CORALNPU_RING_STATUS);

		if (ring_status == RING_STATUS_DONE) {
			/* 推理完成，读取结果 */
			uint32_t total_c = npu_read32(CORALNPU_TOTAL_CYCLES);
			uint32_t preproc_c = npu_read32(CORALNPU_PREPROC_CYCLES);
			uint32_t classify_c = npu_read32(CORALNPU_CLASSIFY_CYCLES);

			uint32_t output_word = npu_read32(CORALNPU_INFERENCE_OUTPUT);
			int8_t out[4] = {
				(int8_t)(output_word & 0xFF),
				(int8_t)((output_word >> 8) & 0xFF),
				(int8_t)((output_word >> 16) & 0xFF),
				(int8_t)((output_word >> 24) & 0xFF),
			};
			int max_idx = 0;
			for (int i = 1; i < 4; i++) {
				if (out[i] > out[max_idx]) max_idx = i;
			}

			infer_count++;
			printk("[%u] pred=%s (%d) preproc=%u classify=%u total=%u cycles\n",
			       infer_count, category_labels[max_idx], max_idx,
			       preproc_c, classify_c, total_c);

			/* 计算自适应 stride */
			uint32_t stride = stride_samples;
			if (stride == 0) {
				/* 自适应: 推理期间到达的样本数 */
				stride = total_c * AUDIO_SAMPLE_RATE / NPU_CLK_HZ;
				if (stride < 320u) stride = 320u;  /* 最小 20ms */
			}
			total_stride += stride;

			/* 滑动窗口 */
			uint32_t read_ptr = npu_read32(CORALNPU_RING_READ_PTR);
			read_ptr = (read_ptr + stride) % CORALNPU_RING_BUFFER_SIZE;
			npu_write32(CORALNPU_RING_READ_PTR, read_ptr);

			/* 写入新音频 */
			uint32_t available = total_samples - audio_pos;
			if (available > 0) {
				uint32_t to_write = (available < stride) ? available : stride;
				uint32_t write_ptr = npu_read32(CORALNPU_RING_WRITE_PTR);
				ring_write_samples(audio_stream + audio_pos, to_write, write_ptr);
				write_ptr = (write_ptr + to_write) % CORALNPU_RING_BUFFER_SIZE;
				npu_write32(CORALNPU_RING_WRITE_PTR, write_ptr);
				audio_pos += to_write;
			}

			/* 触发下一次推理 */
			npu_write32(CORALNPU_RING_STATUS, RING_STATUS_READY);

		} else if (ring_status == RING_STATUS_IDLE) {
			/* NPU 就绪，触发首次推理 */
			npu_write32(CORALNPU_RING_STATUS, RING_STATUS_READY);
		}

		k_busy_wait(1000u);  /* 1ms 轮询 */
	}

	printk("\n=== Streaming KWS Done ===\n");
	printk("Total inferences: %u\n", infer_count);
	printk("Total stride: %u samples (%u ms)\n",
	       total_stride, total_stride * 1000 / AUDIO_SAMPLE_RATE);
	return 0;
}

/* ============================================================
 * 主函数
 * ============================================================ */
int main(void)
{
	printk("CoralNPU KWS inference test\n");
	printk("NPU base: 0x%08x\n", CORALNPU_BASE_ADDR);
	printk("pcm_input: 0x%08x (%u bytes)\n",
	       CORALNPU_PCM_INPUT, NOEXT_NPU_INFERENCE_INPUT_SIZE);
	printk("inference_status: 0x%08x\n", CORALNPU_INFERENCE_STATUS);
	printk("inference_output: 0x%08x (%u bytes)\n",
	       CORALNPU_INFERENCE_OUTPUT, NOEXT_NPU_INFERENCE_OUTPUT_SIZE);
	printk("\n");

	/* 1. 加载固件并启动 NPU */
	int ret = npu_load_firmware();
	if (ret != 0) {
		printk("FAILED: firmware load error\n");
		return ret;
	}

	/* 2. 轮询 inference_status */
	/*    固件使用内置测试音频, 单次模式, 推理完成后 status=0 */
	printk("\n=== 等待推理完成 ===\n");
	printk("  Polling inference_status @ 0x%08x...\n",
	       CORALNPU_BASE_ADDR + CORALNPU_INFERENCE_STATUS);

	uint32_t elapsed_us = 0;
	int32_t prev_status = -2;
	int32_t final_status = -1;

	while (elapsed_us < KWS_INFERENCE_TIMEOUT_US) {
		int32_t status = (int32_t)npu_read32(CORALNPU_INFERENCE_STATUS);

		if (status != prev_status) {
			printk("  [%u us] inference_status = %d\n",
			       elapsed_us, (int)status);
			prev_status = status;
		}

		if (status >= 0) {
			final_status = status;
			break;
		}

		if (status < -1) {
			printk("  ERROR: inference_status = %d\n", (int)status);
			final_status = status;
			break;
		}

		k_busy_wait(KWS_POLL_STEP_US);
		elapsed_us += KWS_POLL_STEP_US;
	}

	if (elapsed_us >= KWS_INFERENCE_TIMEOUT_US) {
		printk("TIMEOUT after %u us!\n", elapsed_us);
		printk("Last inference_status = %d\n",
		       (int)npu_read32(CORALNPU_INFERENCE_STATUS));
		return -1;
	}

	/* 3. 打印 benchmark 计时 */
	printk("\n");
	npu_print_benchmark();

	/* 4. 打印推理结果 */
	printk("\n");
	npu_print_result();

	/* 5. 验证 */
	if (final_status != 0) {
		printk("\nFAILED: inference_status = %d, expected 0\n",
		       (int)final_status);
		return -1;
	}

	uint32_t output_word = npu_read32(CORALNPU_INFERENCE_OUTPUT);
	int8_t yes_logit = (int8_t)((output_word >> 16) & 0xFF);

	printk("\n");
	if (yes_logit > 0) {
		printk("PASS: inference successful, yes logit = %d\n",
		       yes_logit);
	} else {
		printk("WARNING: inference completed but yes logit = %d\n",
		       yes_logit);
	}

#ifdef KWS_STREAMING_MODE
	/* ── 流式 KWS 模式 ── */
	printk("\n=== Starting Streaming KWS ===\n");
	/* 使用内置测试音频循环播放，模拟实时音频流 */
	/* 实际部署时替换为 PDM 麦克风实时采集 */
	npu_streaming_kws(kws_pcm, KWS_PCM_LENGTH, 0u);
	/* stride=0 表示自适应 (根据推理时间自动计算) */
#endif

	return 0;
}
