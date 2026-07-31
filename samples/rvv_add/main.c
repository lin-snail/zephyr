// SPDX-License-Identifier: Apache-2.0
//
// OpenTitan host-side CoralNPU RVV `vadd.vi` test.

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "run_rvv_case4_vadd_vi_noext_binary.h"

#define CORALNPU_BASE_ADDR    0x40800000u
#define CORALNPU_RESET_CTRL   0x00200000u
#define CORALNPU_PC_START     0x00200004u
#define CORALNPU_CORE_STATUS  0x00200008u

#define CORALNPU_STATUS_FAULT (1u << 1)
#define RVV_VADD_VI_DONE_MAGIC 0x0BADD00Du

#define POLL_STEP_US          1000u
#define POLL_TIMEOUT_US       5000000u

static const uint32_t rvv_vadd_vi_src_expected[RVV_VADD_VI_VEC_LEN] = {
	1u, 2u, 3u, 4u,
};

static const uint32_t rvv_vadd_vi_dst_expected[RVV_VADD_VI_VEC_LEN] = {
	2u, 3u, 4u, 5u,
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
	for (size_t i = 0; i < RVV_VADD_VI_LOAD_SEGMENT_COUNT; ++i) {
		const struct rvv_vadd_vi_load_segment *seg = &rvv_vadd_vi_segments[i];

		for (size_t j = 0; j < seg->word_count; ++j) {
			npu_write32(seg->paddr + (uint32_t)(j * sizeof(uint32_t)),
				    seg->data[j]);
		}
	}
}

static uint32_t coralnpu_verify_segment_readback(void)
{
	uint32_t mismatches = 0u;

	for (size_t i = 0; i < RVV_VADD_VI_LOAD_SEGMENT_COUNT; ++i) {
		const struct rvv_vadd_vi_load_segment *seg = &rvv_vadd_vi_segments[i];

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

static int coralnpu_wait_done(void)
{
	uint32_t last_progress = 0xffffffffu;
	uint32_t last_done = 0xffffffffu;

	for (uint32_t elapsed_us = 0u; elapsed_us < POLL_TIMEOUT_US;
	     elapsed_us += POLL_STEP_US) {
		uint32_t core_status = npu_read32(CORALNPU_CORE_STATUS);
		uint32_t progress = npu_read32(RVV_VADD_VI_PROGRESS_ADDR);
		uint32_t done = npu_read32(RVV_VADD_VI_DONE_ADDR);

		if ((progress != last_progress) || (done != last_done)) {
			printk("rvv_add: %6u us progress=0x%08x done=0x%08x core=0x%08x\n",
			       elapsed_us, progress, done, core_status);
			last_progress = progress;
			last_done = done;
		}

		if ((core_status & CORALNPU_STATUS_FAULT) != 0u) {
			printk("rvv_add: CORE FAULT core_status=0x%08x\n", core_status);
			return -EIO;
		}

		if (done == RVV_VADD_VI_DONE_MAGIC) {
			return 0;
		}

		k_busy_wait(POLL_STEP_US);
	}

	printk("rvv_add: timeout progress=0x%08x done=0x%08x core=0x%08x\n",
	       npu_read32(RVV_VADD_VI_PROGRESS_ADDR), npu_read32(RVV_VADD_VI_DONE_ADDR),
	       npu_read32(CORALNPU_CORE_STATUS));
	return -ETIMEDOUT;
}

static bool coralnpu_check_vector(const char *name, uint32_t base,
				  const uint32_t *expected)
{
	bool ok = true;

	printk("rvv_add: %s:\n", name);
	for (size_t i = 0; i < RVV_VADD_VI_VEC_LEN; ++i) {
		uint32_t got = npu_read32(base + (uint32_t)(i * 4u));
		uint32_t exp = expected[i];

		if (got != exp) {
			ok = false;
		}

		printk("rvv_add:   [%u] = 0x%08x expected=0x%08x %s\n",
		       (unsigned int)i, got, exp, (got == exp) ? "OK" : "MISMATCH");
	}

	return ok;
}

int main(void)
{
	printk("OpenTitan Zephyr booted\n");
	printk("rvv_add: fw=%s imem_words=%u dtcm_words=%u entry=0x%08x\n",
	       rvv_vadd_vi_source_vmem,
	       (unsigned int)RVV_VADD_VI_IMEM_WORDS,
	       (unsigned int)RVV_VADD_VI_DTCM_WORDS,
	       RVV_VADD_VI_ENTRY_POINT);

	coralnpu_hold_reset();
	coralnpu_load_segments();

	uint32_t mismatches = coralnpu_verify_segment_readback();
	if (mismatches != 0u) {
		printk("rvv_add: load readback mismatches=%u\n", mismatches);
		return -EIO;
	}

	printk("rvv_add: load readback ok\n");
	coralnpu_release_reset(RVV_VADD_VI_ENTRY_POINT);

	int ret = coralnpu_wait_done();
	bool src_ok = coralnpu_check_vector("src", RVV_VADD_VI_SRC_ADDR,
					    rvv_vadd_vi_src_expected);
	bool dst_ok = coralnpu_check_vector("dst", RVV_VADD_VI_DST_ADDR,
					    rvv_vadd_vi_dst_expected);

	if ((ret == 0) && src_ok && dst_ok) {
		printk("rvv_add: VERDICT PASS (`vadd.vi` executed and results match)\n");
		return 0;
	}

	if (ret == 0) {
		printk("rvv_add: VERDICT PARTIAL (completed, but data mismatch)\n");
		return -EIO;
	}

	printk("rvv_add: VERDICT FAIL (ret=%d)\n", ret);
	return ret;
}
