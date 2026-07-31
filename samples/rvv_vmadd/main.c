// SPDX-License-Identifier: Apache-2.0
//
// OpenTitan host-side CoralNPU RVV `vmadd.vx` test.

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "run_rvv_case_vmadd_vx_noext_binary.h"

#define CORALNPU_BASE_ADDR     0x40800000u
#define CORALNPU_RESET_CTRL    0x00200000u
#define CORALNPU_PC_START      0x00200004u
#define CORALNPU_CORE_STATUS   0x00200008u

#define CORALNPU_STATUS_FAULT  (1u << 1)
#define RVV_VMADD_VX_DONE_MAGIC 0x0BADD00Du
#define RVV_VMADD_VX_PASS_PROGRESS 0x00000004u

#define POLL_STEP_US           1000u
#define POLL_TIMEOUT_US        5000000u

static const uint32_t rvv_vmadd_vx_src0_expected[RVV_VMADD_VX_VEC_LEN] = {
	10u, 20u, 30u, 40u,
};

static const uint32_t rvv_vmadd_vx_src1_expected[RVV_VMADD_VX_VEC_LEN] = {
	1u, 2u, 3u, 4u,
};

static const uint32_t rvv_vmadd_vx_dst_expected[RVV_VMADD_VX_VEC_LEN] = {
	13u, 26u, 39u, 52u,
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
	for (size_t i = 0; i < RVV_VMADD_VX_LOAD_SEGMENT_COUNT; ++i) {
		const struct rvv_vmadd_vx_load_segment *seg = &rvv_vmadd_vx_segments[i];

		for (size_t j = 0; j < seg->word_count; ++j) {
			npu_write32(seg->paddr + (uint32_t)(j * sizeof(uint32_t)),
				    seg->data[j]);
		}
	}
}

static uint32_t coralnpu_verify_segment_readback(void)
{
	uint32_t mismatches = 0u;

	for (size_t i = 0; i < RVV_VMADD_VX_LOAD_SEGMENT_COUNT; ++i) {
		const struct rvv_vmadd_vx_load_segment *seg = &rvv_vmadd_vx_segments[i];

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

static int coralnpu_wait_done(uint32_t *final_progress, uint32_t *final_status)
{
	uint32_t last_progress = 0xffffffffu;
	uint32_t last_status = 0xffffffffu;
	uint32_t last_done = 0xffffffffu;

	for (uint32_t elapsed_us = 0u; elapsed_us < POLL_TIMEOUT_US;
	     elapsed_us += POLL_STEP_US) {
		uint32_t core_status = npu_read32(CORALNPU_CORE_STATUS);
		uint32_t progress = npu_read32(RVV_VMADD_VX_PROGRESS_ADDR);
		uint32_t status = npu_read32(RVV_VMADD_VX_STATUS_ADDR);
		uint32_t done = npu_read32(RVV_VMADD_VX_DONE_ADDR);

		if ((progress != last_progress) || (status != last_status) ||
		    (done != last_done)) {
			printk("rvv_vmadd: %6u us progress=0x%08x status=0x%08x done=0x%08x core=0x%08x\n",
			       elapsed_us, progress, status, done, core_status);
			last_progress = progress;
			last_status = status;
			last_done = done;
		}

		if ((core_status & CORALNPU_STATUS_FAULT) != 0u) {
			printk("rvv_vmadd: CORE FAULT core_status=0x%08x\n", core_status);
			*final_progress = progress;
			*final_status = status;
			return -EIO;
		}

		if ((progress == RVV_VMADD_VX_PASS_PROGRESS) &&
		    (done == RVV_VMADD_VX_DONE_MAGIC)) {
			*final_progress = progress;
			*final_status = status;
			return 0;
		}

		if ((progress >= 0x00000200u) && (progress < 0x00000210u)) {
			*final_progress = progress;
			*final_status = status;
			return -EINVAL;
		}

		k_busy_wait(POLL_STEP_US);
	}

	*final_progress = npu_read32(RVV_VMADD_VX_PROGRESS_ADDR);
	*final_status = npu_read32(RVV_VMADD_VX_STATUS_ADDR);
	printk("rvv_vmadd: timeout progress=0x%08x status=0x%08x done=0x%08x core=0x%08x\n",
	       *final_progress, *final_status,
	       npu_read32(RVV_VMADD_VX_DONE_ADDR),
	       npu_read32(CORALNPU_CORE_STATUS));
	return -ETIMEDOUT;
}

static bool coralnpu_check_vector(const char *name, uint32_t base,
				  const uint32_t *expected)
{
	bool ok = true;

	printk("rvv_vmadd: %s:\n", name);
	for (size_t i = 0; i < RVV_VMADD_VX_VEC_LEN; ++i) {
		uint32_t got = npu_read32(base + (uint32_t)(i * 4u));
		uint32_t exp = expected[i];

		if (got != exp) {
			ok = false;
		}

		printk("rvv_vmadd:   [%u] = 0x%08x expected=0x%08x %s\n",
		       (unsigned int)i, got, exp, (got == exp) ? "OK" : "MISMATCH");
	}

	return ok;
}

int main(void)
{
	printk("OpenTitan Zephyr booted\n");
	printk("rvv_vmadd: fw=%s imem_words=%u dtcm_words=%u entry=0x%08x\n",
	       rvv_vmadd_vx_source_vmem,
	       (unsigned int)RVV_VMADD_VX_IMEM_WORDS,
	       (unsigned int)RVV_VMADD_VX_DTCM_WORDS,
	       RVV_VMADD_VX_ENTRY_POINT);

	coralnpu_hold_reset();
	coralnpu_load_segments();

	uint32_t mismatches = coralnpu_verify_segment_readback();
	if (mismatches != 0u) {
		printk("rvv_vmadd: load readback mismatches=%u\n", mismatches);
		return -EIO;
	}

	printk("rvv_vmadd: load readback ok\n");
	coralnpu_release_reset(RVV_VMADD_VX_ENTRY_POINT);

	uint32_t final_progress = 0u;
	uint32_t final_status = 0u;
	int ret = coralnpu_wait_done(&final_progress, &final_status);
	bool src0_ok = coralnpu_check_vector("src0", RVV_VMADD_VX_SRC0_ADDR,
					     rvv_vmadd_vx_src0_expected);
	bool src1_ok = coralnpu_check_vector("src1", RVV_VMADD_VX_SRC1_ADDR,
					     rvv_vmadd_vx_src1_expected);
	bool dst_ok = coralnpu_check_vector("dst", RVV_VMADD_VX_DST_ADDR,
					    rvv_vmadd_vx_dst_expected);

	printk("rvv_vmadd: return=0x%08x\n", npu_read32(RVV_VMADD_VX_RETURN_ADDR));

	if ((ret == 0) && src0_ok && src1_ok && dst_ok) {
		printk("rvv_vmadd: VERDICT PASS (`vmadd.vx` executed and results match)\n");
		return 0;
	}

	if (ret == 0) {
		printk("rvv_vmadd: VERDICT PARTIAL (completed, but data mismatch)\n");
		return -EIO;
	}

	printk("rvv_vmadd: VERDICT FAIL (ret=%d progress=0x%08x status=0x%08x)\n",
	       ret, final_progress, final_status);
	return ret;
}
