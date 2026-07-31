// SPDX-License-Identifier: Apache-2.0
//
// OpenTitan host-side CoralNPU RVV `vor` test.
//
// The firmware loads two 4-lane vectors from DTCM, executes `vor`, stores the
// result back to DTCM, and updates a status word:
//   1          : initial value from the firmware image
//   0xffffffff : test entered / running
//   0          : PASS
//   other      : firmware-side failure code

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "run_rvv_vor_noext_binary.h"

#define CORALNPU_BASE_ADDR    0x40800000u
#define CORALNPU_RESET_CTRL   0x00200000u
#define CORALNPU_PC_START     0x00200004u
#define CORALNPU_CORE_STATUS  0x00200008u

#define CORALNPU_STATUS_FAULT (1u << 1)

#define RVV_VOR_STATUS_INIT   0x00000001u
#define RVV_VOR_STATUS_RUN    0xffffffffu
#define RVV_VOR_STATUS_PASS   0x00000000u

#define POLL_STEP_US          1000u
#define POLL_TIMEOUT_US       5000000u

static const uint32_t rvv_vor_expected[RVV_VOR_OUTPUT_WORDS] = {
	0xffff00ffu,
	0xffffffffu,
	0x97755779u,
	0xffffffffu,
};

static inline void npu_write32(uint32_t offset, uint32_t value)
{
	sys_write32(value, (mem_addr_t)(CORALNPU_BASE_ADDR + offset));
}

static inline uint32_t npu_read32(uint32_t offset)
{
	return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + offset));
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
	for (size_t i = 0; i < RVV_VOR_LOAD_SEGMENT_COUNT; ++i) {
		const struct rvv_vor_load_segment *seg = &rvv_vor_segments[i];

		for (size_t j = 0; j < seg->word_count; ++j) {
			npu_write32(seg->paddr + (uint32_t)(j * sizeof(uint32_t)),
				    seg->data[j]);
		}
	}
}

static uint32_t coralnpu_verify_segment_readback(void)
{
	uint32_t mismatches = 0u;

	for (size_t i = 0; i < RVV_VOR_LOAD_SEGMENT_COUNT; ++i) {
		const struct rvv_vor_load_segment *seg = &rvv_vor_segments[i];

		for (size_t j = 0; j < seg->word_count; ++j) {
			uint32_t addr = seg->paddr + (uint32_t)(j * sizeof(uint32_t));
			uint32_t got = npu_read32(addr);

			if (got != seg->data[j]) {
				++mismatches;
			}
		}
	}

	return mismatches;
}

static int coralnpu_wait_status(uint32_t *status_out)
{
	uint32_t last_progress = 0xffffffffu;
	uint32_t last_status = 0xffffffffu;

	for (uint32_t elapsed_us = 0u; elapsed_us < POLL_TIMEOUT_US;
	     elapsed_us += POLL_STEP_US) {
		uint32_t core_status = npu_read32(CORALNPU_CORE_STATUS);
		uint32_t progress = npu_read32(RVV_VOR_PROGRESS_ADDR);
		uint32_t status = npu_read32(RVV_VOR_STATUS_ADDR);

		if ((progress != last_progress) || (status != last_status)) {
			printk("rvv_vor: %6u us progress=0x%08x status=0x%08x core=0x%08x\n",
			       elapsed_us, progress, status, core_status);
			last_progress = progress;
			last_status = status;
		}

		if ((core_status & CORALNPU_STATUS_FAULT) != 0u) {
			printk("rvv_vor: CORE FAULT core_status=0x%08x\n", core_status);
			return -EIO;
		}

		if (status == RVV_VOR_STATUS_PASS) {
			*status_out = status;
			return 0;
		}

		if ((status != RVV_VOR_STATUS_INIT) && (status != RVV_VOR_STATUS_RUN)) {
			*status_out = status;
			return -EINVAL;
		}

		k_busy_wait(POLL_STEP_US);
	}

	*status_out = npu_read32(RVV_VOR_STATUS_ADDR);
	printk("rvv_vor: timeout progress=0x%08x status=0x%08x core=0x%08x\n",
	       npu_read32(RVV_VOR_PROGRESS_ADDR), *status_out,
	       npu_read32(CORALNPU_CORE_STATUS));
	return -ETIMEDOUT;
}

static bool coralnpu_check_results(void)
{
	bool ok = true;

	printk("rvv_vor: input0:\n");
	for (size_t i = 0; i < RVV_VOR_OUTPUT_WORDS; ++i) {
		printk("rvv_vor:   a[%u] = 0x%08x\n",
		       (unsigned int)i,
		       npu_read32(RVV_VOR_INPUT0_ADDR + (uint32_t)(i * 4u)));
	}

	printk("rvv_vor: input1:\n");
	for (size_t i = 0; i < RVV_VOR_OUTPUT_WORDS; ++i) {
		printk("rvv_vor:   b[%u] = 0x%08x\n",
		       (unsigned int)i,
		       npu_read32(RVV_VOR_INPUT1_ADDR + (uint32_t)(i * 4u)));
	}

	printk("rvv_vor: result:\n");
	for (size_t i = 0; i < RVV_VOR_OUTPUT_WORDS; ++i) {
		uint32_t got = npu_read32(RVV_VOR_OUTPUT_ADDR + (uint32_t)(i * 4u));
		uint32_t exp = rvv_vor_expected[i];

		if (got != exp) {
			ok = false;
		}

		printk("rvv_vor:   out[%u] = 0x%08x expected=0x%08x %s\n",
		       (unsigned int)i, got, exp, (got == exp) ? "OK" : "MISMATCH");
	}

	return ok;
}

int main(void)
{
	printk("OpenTitan Zephyr booted\n");
	printk("rvv_vor: fw=%s imem_words=%u dtcm_words=%u entry=0x%08x\n",
	       rvv_vor_source_vmem,
	       (unsigned int)RVV_VOR_IMEM_WORDS,
	       (unsigned int)RVV_VOR_DTCM_WORDS,
	       RVV_VOR_ENTRY_POINT);

	coralnpu_hold_reset();
	coralnpu_load_segments();

	uint32_t mismatches = coralnpu_verify_segment_readback();
	if (mismatches != 0u) {
		printk("rvv_vor: load readback mismatches=%u\n", mismatches);
		return -EIO;
	}

	printk("rvv_vor: load readback ok\n");
	coralnpu_release_reset(RVV_VOR_ENTRY_POINT);

	uint32_t final_status = 0u;
	int ret = coralnpu_wait_status(&final_status);
	bool result_ok = coralnpu_check_results();

	if (ret == 0 && result_ok) {
		printk("rvv_vor: VERDICT PASS (`vor` executed and results match)\n");
		return 0;
	}

	if (ret == 0) {
		printk("rvv_vor: VERDICT PARTIAL (firmware reported PASS, data mismatch)\n");
		return -EIO;
	}

	if (ret == -EINVAL) {
		printk("rvv_vor: VERDICT FAIL (firmware status=0x%08x)\n", final_status);
	} else if (ret == -ETIMEDOUT) {
		printk("rvv_vor: VERDICT FAIL (timeout waiting for `vor` completion)\n");
	} else {
		printk("rvv_vor: VERDICT FAIL (ret=%d status=0x%08x)\n", ret, final_status);
	}

	return ret;
}
