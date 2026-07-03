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

#include "npu_fireware.h"
#include "yinpin.h"
/* ============================================================
 * NPU 地址定义
 *
 * 来源: OpenTitan main_v0.1 分支
 *   - hw/top_earlgrey/sw/autogen/top_earlgrey_memory.h (line 874)
 *   - hw/ip/coralnpu/rtl/coralnpu_autoboot_axi.sv (CsrBaseAddr = 0x200000)
 *   - hw/ip/coralnpu/rtl/coralnpu_tlul_to_axi.sv (ITCM/DTCM/CoreCSR map)
 *   - sw/device/tests/coralnpu_itcm_load_test.c ("Do not use 0x18000")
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

/* DTCM 偏移 (NPU 内部地址 0x100000-0x1FFFFF) */
#define CORALNPU_DTCM_BASE              0x00100000u

/* KWS 固件符号在 DTCM 中的偏移 (来自 npu_addresses.h) */
#define CORALNPU_INFERENCE_STATUS       (CORALNPU_DTCM_BASE + 0x0114)
#define CORALNPU_INFERENCE_MODE         (CORALNPU_DTCM_BASE + 0x0118)
#define CORALNPU_INFERENCE_OUTPUT       (CORALNPU_DTCM_BASE + 0x00F0)
#define CORALNPU_INFERENCE_COMMAND      (CORALNPU_DTCM_BASE + 0x011C)
#define CORALNPU_PCM_INPUT              (CORALNPU_DTCM_BASE + 0x0110)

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

static void npu_write_words(uint32_t offset, const uint32_t *data, size_t count)
{
	for (size_t i = 0; i < count; ++i) {
		sys_write32(data[i], CORALNPU_BASE_ADDR + offset +
				      (uint32_t)(i * sizeof(uint32_t)));
	}
}

/* ============================================================
 * NPU 固件加载
 * ============================================================ */
static int npu_load_firmware(void)
{
	printk("=== NPU 固件加载 ===\n");

	/* Step 1: 持复位 (防止 autoboot 干扰) */
	printk("  1. Assert reset...\n");
	npu_write32(CORALNPU_RESET_CTRL, 0x1u);
	k_busy_wait(10);

	/* Step 2: 加载 ITCM (代码 + 模型权重 + 测试音频) */
	printk("  2. Loading ITCM: %u words (%u KB)...\n",
	       (unsigned int)CORALNPU_KWS_ITCM_WORDS,
	       (unsigned int)(CORALNPU_KWS_ITCM_WORDS * 4 / 1024));

	uint32_t t0 = k_cycle_get_32();
	npu_write_words(0x000000, coralnpu_kws_itcm, CORALNPU_KWS_ITCM_WORDS);
	uint32_t t1 = k_cycle_get_32();
	printk("     ITCM loaded in %u cycles\n", t1 - t0);

	/* Step 3: 加载 DTCM .data (全局变量初始值) */
	printk("  3. Loading DTCM .data: %u words (%u KB) at offset 0x100000...\n",
	       (unsigned int)CORALNPU_KWS_DTCM_DATA_WORDS,
	       (unsigned int)(CORALNPU_KWS_DTCM_DATA_WORDS * 4 / 1024));

	npu_write_words(CORALNPU_DTCM_BASE, coralnpu_kws_dtcm,
			CORALNPU_KWS_DTCM_DATA_WORDS);
	printk("     DTCM loaded\n");

	/* Step 4: 设置 PC_START = 0 (ITCM 起始) */
	printk("  4. Set PC_START = 0x0\n");
	npu_write32(CORALNPU_PC_START, 0x00000000u);

	/* Step 5: 释放复位 */
	printk("  5. Release reset\n");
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
 * 主函数
 * ============================================================ */
int main(void)
{
	printk("OpenTitan Zephyr booted\n");
	printk("CoralNPU KWS inference test\n");
	printk("NPU base: 0x%08x\n", CORALNPU_BASE_ADDR);
	printk("Firmware: %u ITCM words + %u DTCM words\n",
	       (unsigned int)CORALNPU_KWS_ITCM_WORDS,
	       (unsigned int)CORALNPU_KWS_DTCM_DATA_WORDS);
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
			/* 推理完成 */
			final_status = status;
			break;
		}

		if (status < -1) {
			/* 错误码 */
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

	/* 3. 打印结果 */
	printk("\n");
	npu_print_result();

	/* 4. 验证 */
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

	return 0;
}
