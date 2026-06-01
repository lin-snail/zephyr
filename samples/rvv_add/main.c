// SPDX-License-Identifier: Apache-2.0
//
// OpenTitan host-side CoralNPU RVV vadd smoke test.
//
// This sample loads `coralnpu_vadd_fw.vmem` into CoralNPU ITCM, releases the
// NPU, and verifies that the firmware executes past the RVV instructions by
// polling a done marker in DTCM. The current firmware image only exposes
// completion through DTCM status, so validation here is "instruction executes
// without trapping" rather than "check a stored vector result".

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "coralnpu_vadd_fw_data.h"

#define CORALNPU_BASE_ADDR    0x40800000u

#define CORALNPU_RESET_CTRL   0x00200000u
#define CORALNPU_PC_START     0x00200004u
#define CORALNPU_CORE_STATUS  0x00200008u

#define CORALNPU_ITCM_BASE    0x00000000u
#define CORALNPU_DTCM_BASE    0x00100000u

#define CORALNPU_DONE_ADDR    0x00100000u
#define CORALNPU_DONE_MAGIC   0x0BADD00Du
#define CORALNPU_STATUS_FAULT (1u << 1)

#define POLL_STEP_US          1000u
#define POLL_TIMEOUT_US       1000000u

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

static void coralnpu_load_fw(void)
{
	for (size_t i = 0; i < CORALNPU_VADD_FW_WORDS; ++i) {
		npu_write32(CORALNPU_ITCM_BASE + (uint32_t)(i * sizeof(uint32_t)),
			    coralnpu_vadd_fw[i]);
	}
}

static uint32_t coralnpu_verify_fw_readback(void)
{
	uint32_t mismatches = 0u;

	for (size_t i = 0; i < CORALNPU_VADD_FW_WORDS; ++i) {
		uint32_t got =
			npu_read32(CORALNPU_ITCM_BASE + (uint32_t)(i * sizeof(uint32_t)));

		if (got != coralnpu_vadd_fw[i]) {
			++mismatches;
		}
	}

	return mismatches;
}

static int coralnpu_wait_done(void)
{
	for (uint32_t elapsed_us = 0u; elapsed_us < POLL_TIMEOUT_US;
	     elapsed_us += POLL_STEP_US) {
		uint32_t core_status = npu_read32(CORALNPU_CORE_STATUS);
		uint32_t done = npu_read32(CORALNPU_DONE_ADDR);

		if ((core_status & CORALNPU_STATUS_FAULT) != 0u) {
			printk("rvv_add: CORE FAULT core_status=0x%08x done=0x%08x\n",
			       core_status, done);
			return -EIO;
		}

		if (done == CORALNPU_DONE_MAGIC) {
			printk("rvv_add: done after %u us, core_status=0x%08x\n",
			       elapsed_us, core_status);
			return 0;
		}

		k_busy_wait(POLL_STEP_US);
	}

	printk("rvv_add: timeout waiting for done magic, core_status=0x%08x done=0x%08x\n",
	       npu_read32(CORALNPU_CORE_STATUS), npu_read32(CORALNPU_DONE_ADDR));
	return -ETIMEDOUT;
}

int main(void)
{
	printk("OpenTitan Zephyr booted\n");
	printk("rvv_add: load %u words from coralnpu_vadd_fw_data.h\n",
	       (unsigned int)CORALNPU_VADD_FW_WORDS);

	coralnpu_hold_reset();
	npu_write32(CORALNPU_DTCM_BASE, 0u);

	coralnpu_load_fw();

	uint32_t mismatches = coralnpu_verify_fw_readback();
	if (mismatches != 0u) {
		printk("rvv_add: ITCM readback mismatches=%u\n", mismatches);
		return -EIO;
	}

	printk("rvv_add: ITCM readback ok\n");
	coralnpu_release_reset(0u);

	int ret = coralnpu_wait_done();
	if (ret != 0) {
		return ret;
	}

	printk("rvv_add: RVV instruction sequence executed successfully\n");
	return 0;
}
