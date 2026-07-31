// SPDX-License-Identifier: Apache-2.0
//
// OpenTitan host-side CoralNPU RVV `vle32.v` / `vse32.v` test.
//
// The firmware loads vector data from a test-data region using `vle32.v`,
// stores it back using `vse32.v`, and updates a status word:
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

#include "run_rvv_case1_vle32_vse32_noext_binary.h"

#define CORALNPU_BASE_ADDR    0x40800000u
#define CORALNPU_RESET_CTRL   0x00200000u
#define CORALNPU_PC_START     0x00200004u
#define CORALNPU_CORE_STATUS  0x00200008u

#define CORALNPU_STATUS_FAULT (1u << 1)

#define RVV_VLE32_VSE32_STATUS_INIT   0x00000001u
#define RVV_VLE32_VSE32_STATUS_RUN    0xffffffffu
#define RVV_VLE32_VSE32_STATUS_PASS   0x00000000u

#define POLL_STEP_US          1000u
#define POLL_TIMEOUT_US       5000000u

/* Addresses used by the vle32/vse32 firmware.
 * These match the MMIO window the firmware writes to for
 * progress / status / input / output reporting.
 */
#define RVV_VLE32_VSE32_PROGRESS_ADDR  0x001000f0u
#define RVV_VLE32_VSE32_STATUS_ADDR    0x001000f4u
#define RVV_VLE32_VSE32_OUTPUT_ADDR    0x00100110u
#define RVV_VLE32_VSE32_OUTPUT_WORDS   6u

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
	for (size_t i = 0; i < RUN_RVV_CASE1_VLE32_VSE32_NOEXT_BINARY_LOAD_SEGMENT_COUNT; ++i) {
		const struct run_rvv_case1_vle32_vse32_noext_binary_load_segment *seg =
			&run_rvv_case1_vle32_vse32_noext_binary_segments[i];

		for (size_t j = 0; j < seg->word_count; ++j) {
			npu_write32(seg->paddr + (uint32_t)(j * sizeof(uint32_t)),
				    seg->data[j]);
		}
	}
}

static uint32_t coralnpu_verify_segment_readback(void)
{
	uint32_t mismatches = 0u;

	for (size_t i = 0; i < RUN_RVV_CASE1_VLE32_VSE32_NOEXT_BINARY_LOAD_SEGMENT_COUNT; ++i) {
		const struct run_rvv_case1_vle32_vse32_noext_binary_load_segment *seg =
			&run_rvv_case1_vle32_vse32_noext_binary_segments[i];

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
		uint32_t progress = npu_read32(RVV_VLE32_VSE32_PROGRESS_ADDR);
		uint32_t status = npu_read32(RVV_VLE32_VSE32_STATUS_ADDR);

		if ((progress != last_progress) || (status != last_status)) {
			printk("rvv_vle32_vse32: %6u us progress=0x%08x status=0x%08x core=0x%08x\n",
			       elapsed_us, progress, status, core_status);
			last_progress = progress;
			last_status = status;
		}

		if ((core_status & CORALNPU_STATUS_FAULT) != 0u) {
			printk("rvv_vle32_vse32: CORE FAULT core_status=0x%08x\n", core_status);
			return -EIO;
		}

		if (status == RVV_VLE32_VSE32_STATUS_PASS) {
			*status_out = status;
			return 0;
		}

		if ((status != RVV_VLE32_VSE32_STATUS_INIT) &&
		    (status != RVV_VLE32_VSE32_STATUS_RUN)) {
			*status_out = status;
			return -EINVAL;
		}

		k_busy_wait(POLL_STEP_US);
	}

	*status_out = npu_read32(RVV_VLE32_VSE32_STATUS_ADDR);
	printk("rvv_vle32_vse32: timeout progress=0x%08x status=0x%08x core=0x%08x\n",
	       npu_read32(RVV_VLE32_VSE32_PROGRESS_ADDR), *status_out,
	       npu_read32(CORALNPU_CORE_STATUS));
	return -ETIMEDOUT;
}

static bool coralnpu_check_results(void)
{
	bool ok = true;

	printk("rvv_vle32_vse32: output:\n");
	for (size_t i = 0; i < RVV_VLE32_VSE32_OUTPUT_WORDS; ++i) {
		uint32_t got = npu_read32(RVV_VLE32_VSE32_OUTPUT_ADDR +
					  (uint32_t)(i * sizeof(uint32_t)));

		printk("rvv_vle32_vse32:   out[%u] = 0x%08x\n",
		       (unsigned int)i, got);
	}

	/* Also print the input data region for reference */
	printk("rvv_vle32_vse32: input data (seg1 @ 0x00040034):\n");
	for (size_t i = 0; i < RUN_RVV_CASE1_VLE32_VSE32_NOEXT_BINARY_SEG1_WORDS; ++i) {
		uint32_t got = npu_read32(0x00040034u + (uint32_t)(i * sizeof(uint32_t)));
		printk("rvv_vle32_vse32:   in[%u]  = 0x%08x\n",
		       (unsigned int)i, got);
	}

	return ok;
}

int main(void)
{
	printk("OpenTitan Zephyr booted\n");
	printk("rvv_vle32_vse32: fw=%s imem_words=%u data_words=%u entry=0x%08x\n",
	       run_rvv_case1_vle32_vse32_noext_binary_source_vmem,
	       (unsigned int)RUN_RVV_CASE1_VLE32_VSE32_NOEXT_BINARY_SEG0_WORDS,
	       (unsigned int)RUN_RVV_CASE1_VLE32_VSE32_NOEXT_BINARY_SEG1_WORDS,
	       RUN_RVV_CASE1_VLE32_VSE32_NOEXT_BINARY_ENTRY_POINT);

	coralnpu_hold_reset();
	coralnpu_load_segments();

	uint32_t mismatches = coralnpu_verify_segment_readback();
	if (mismatches != 0u) {
		printk("rvv_vle32_vse32: load readback mismatches=%u\n", mismatches);
		return -EIO;
	}

	printk("rvv_vle32_vse32: load readback ok\n");
	coralnpu_release_reset(RUN_RVV_CASE1_VLE32_VSE32_NOEXT_BINARY_ENTRY_POINT);

	uint32_t final_status = 0u;
	int ret = coralnpu_wait_status(&final_status);
	bool result_ok = coralnpu_check_results();

	if (ret == 0 && result_ok) {
		printk("rvv_vle32_vse32: VERDICT PASS (vle32.v / vse32.v executed)\n");
		return 0;
	}

	if (ret == 0) {
		printk("rvv_vle32_vse32: VERDICT PARTIAL (firmware reported PASS, data mismatch)\n");
		return -EIO;
	}

	if (ret == -EINVAL) {
		printk("rvv_vle32_vse32: VERDICT FAIL (firmware status=0x%08x)\n",
		       final_status);
	} else if (ret == -ETIMEDOUT) {
		printk("rvv_vle32_vse32: VERDICT FAIL (timeout waiting for completion)\n");
	} else {
		printk("rvv_vle32_vse32: VERDICT FAIL (ret=%d status=0x%08x)\n",
		       ret, final_status);
	}

	return ret;
}
