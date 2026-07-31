// SPDX-License-Identifier: Apache-2.0
//
// OpenTitan host-side CoralNPU RVV `addresize` test.
//
// The firmware is self-checking: it moves through INIT/RUN/PASS states in
// DTCM and leaves a return code in a companion word for debug on failure.

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "run_asm_addresize_fullshape_noext_binary.h"

#define CORALNPU_BASE_ADDR    0x40800000u
#define CORALNPU_RESET_CTRL   0x00200000u
#define CORALNPU_PC_START     0x00200004u
#define CORALNPU_CORE_STATUS  0x00200008u

#define CORALNPU_STATUS_FAULT (1u << 1)

#define RVV_ADDRESIZE_STATUS_INIT  0x00000001u
#define RVV_ADDRESIZE_STATUS_RUN   0xffffffffu
#define RVV_ADDRESIZE_STATUS_PASS  0x00000000u

#define POLL_STEP_US               1000u
#define POLL_TIMEOUT_US            5000000u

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
	for (size_t i = 0; i < RVV_ADDRESIZE_LOAD_SEGMENT_COUNT; ++i) {
		const struct rvv_addresize_load_segment *seg = &rvv_addresize_segments[i];

		for (size_t j = 0; j < seg->word_count; ++j) {
			npu_write32(seg->paddr + (uint32_t)(j * sizeof(uint32_t)),
				    seg->data[j]);
		}
	}
}

static uint32_t coralnpu_verify_segment_readback(void)
{
	uint32_t mismatches = 0u;

	for (size_t i = 0; i < RVV_ADDRESIZE_LOAD_SEGMENT_COUNT; ++i) {
		const struct rvv_addresize_load_segment *seg = &rvv_addresize_segments[i];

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

static void coralnpu_dump_control_block(void)
{
	for (uint32_t i = 0; i < RVV_ADDRESIZE_CONTROL_BLOCK_WORDS; ++i) {
		uint32_t addr = RVV_ADDRESIZE_CONTROL_BLOCK_ADDR + (i * sizeof(uint32_t));

		printk("rvv_addresize: ctrl[%u] @ 0x%08x = 0x%08x\n",
		       (unsigned int)i,
		       addr,
		       npu_read32(addr));
	}
}

static int coralnpu_wait_status(uint32_t *status_out, uint32_t *retval_out)
{
	uint32_t last_status = 0xdeadbeefu;
	uint32_t last_retval = 0xdeadbeefu;

	for (uint32_t elapsed_us = 0u; elapsed_us < POLL_TIMEOUT_US;
	     elapsed_us += POLL_STEP_US) {
		uint32_t core_status = npu_read32(CORALNPU_CORE_STATUS);
		uint32_t status = npu_read32(RVV_ADDRESIZE_STATUS_ADDR);
		uint32_t retval = npu_read32(RVV_ADDRESIZE_RETVAL_ADDR);

		if ((status != last_status) || (retval != last_retval)) {
			printk("rvv_addresize: %6u us status=0x%08x retval=0x%08x core=0x%08x\n",
			       elapsed_us, status, retval, core_status);
			last_status = status;
			last_retval = retval;
		}

		if ((core_status & CORALNPU_STATUS_FAULT) != 0u) {
			printk("rvv_addresize: CORE FAULT core_status=0x%08x\n", core_status);
			return -EIO;
		}

		if (status == RVV_ADDRESIZE_STATUS_PASS) {
			*status_out = status;
			*retval_out = retval;
			return 0;
		}

		if ((status != RVV_ADDRESIZE_STATUS_INIT) &&
		    (status != RVV_ADDRESIZE_STATUS_RUN)) {
			*status_out = status;
			*retval_out = retval;
			return -EINVAL;
		}

		k_busy_wait(POLL_STEP_US);
	}

	*status_out = npu_read32(RVV_ADDRESIZE_STATUS_ADDR);
	*retval_out = npu_read32(RVV_ADDRESIZE_RETVAL_ADDR);
	printk("rvv_addresize: timeout status=0x%08x retval=0x%08x core=0x%08x\n",
	       *status_out, *retval_out, npu_read32(CORALNPU_CORE_STATUS));
	return -ETIMEDOUT;
}

int main(void)
{
	printk("OpenTitan Zephyr booted\n");
	printk("rvv_addresize: fw=%s imem_words=%u dtcm_words=%u entry=0x%08x\n",
	       rvv_addresize_source_vmem,
	       (unsigned int)RVV_ADDRESIZE_IMEM_WORDS,
	       (unsigned int)RVV_ADDRESIZE_DTCM_WORDS,
	       RVV_ADDRESIZE_ENTRY_POINT);

	coralnpu_hold_reset();
	coralnpu_load_segments();

	uint32_t mismatches = coralnpu_verify_segment_readback();
	if (mismatches != 0u) {
		printk("rvv_addresize: load readback mismatches=%u\n", mismatches);
		coralnpu_dump_control_block();
		return -EIO;
	}

	printk("rvv_addresize: load readback ok\n");
	coralnpu_dump_control_block();
	coralnpu_release_reset(RVV_ADDRESIZE_ENTRY_POINT);

	uint32_t final_status = 0u;
	uint32_t final_retval = 0u;
	int ret = coralnpu_wait_status(&final_status, &final_retval);

	coralnpu_dump_control_block();

	if (ret == 0 && final_retval == 0u) {
		printk("rvv_addresize: VERDICT PASS (firmware self-check passed)\n");
		return 0;
	}

	if (ret == 0) {
		printk("rvv_addresize: VERDICT PARTIAL (PASS status with retval=0x%08x)\n",
		       final_retval);
		return -EIO;
	}

	if (ret == -EINVAL) {
		printk("rvv_addresize: VERDICT FAIL (firmware status=0x%08x retval=0x%08x)\n",
		       final_status, final_retval);
	} else if (ret == -ETIMEDOUT) {
		printk("rvv_addresize: VERDICT FAIL (timeout waiting for completion)\n");
	} else {
		printk("rvv_addresize: VERDICT FAIL (ret=%d status=0x%08x retval=0x%08x)\n",
		       ret, final_status, final_retval);
	}

	return ret;
}
