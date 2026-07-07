/*
 * Live PDM KWS — real-time keyword spotting from on-board PDM microphone.
 *
 * Combines:
 *   - cmt_test PDM ping-pong FIFO capture (samples/irq_pdm/irq_pdm.c)
 *   - op_test NPU ring-buffer streaming inference (coralnpu_kws_test.c)
 *
 * Audio path:  PDM DATA0 → CIC (OSR64, 7.8125 kHz) → pp_fifo0/1 (192 samples
 * per interrupt, ~24.6 ms) → ISR drains into NPU ring_buffer → NPU runs
 * micro_speech pipeline → CPU prints prediction.
 *
 * NPU ring buffer mode (inference_mode=3): CPU writes PCM, NPU consumes
 * 480-sample frames with adaptive stride; ring_status handshake drives the
 * pipeline (IDLE → READY → BUSY → DONE).
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/printk.h>
#include <zephyr/irq.h>
#include <stdint.h>
#include <stdbool.h>

#include "kws_firmware_manifest.h"

/* ============================================================
 * NPU address map
 * ============================================================ */
#define CORALNPU_BASE_ADDR              0x42000000u
#define CORALNPU_RESET_CTRL             0x00200000u
#define CORALNPU_PC_START               0x00200004u

#define NPU_INFERENCE_STATUS    NOEXT_NPU_INFERENCE_STATUS_ADDR
#define NPU_INFERENCE_OUTPUT    NOEXT_NPU_INFERENCE_OUTPUT_ADDR
#define NPU_INFERENCE_MODE      NOEXT_NPU_INFERENCE_MODE_ADDR
#define NPU_INFERENCE_INPUT     NOEXT_NPU_INFERENCE_INPUT_ADDR
#define NPU_INFERENCE_COMMAND   NOEXT_NPU_INFERENCE_COMMAND_ADDR
#define NPU_INIT_DONE           NOEXT_NPU_INIT_DONE_ADDR
#define NPU_RING_READY          NOEXT_NPU_RING_READY_ADDR
#define NPU_LOG_ADDR            NOEXT_NPU_LOG_ADDR
#define NPU_LOG_SIZE            NOEXT_NPU_LOG_SIZE
#define NPU_LOG_HEAD            NOEXT_NPU_LOG_HEAD_ADDR

#define NPU_RING_STATUS         NOEXT_NPU_RING_STATUS_ADDR
#define NPU_RING_STRIDE         NOEXT_NPU_RING_STRIDE_ADDR
#define NPU_RING_READ_PTR       NOEXT_NPU_RING_READ_PTR_ADDR
#define NPU_RING_WRITE_PTR      NOEXT_NPU_RING_WRITE_PTR_ADDR
#define NPU_RING_BUFFER         NOEXT_NPU_RING_BUFFER_ADDR
#define NPU_RING_BUFFER_BYTES   NOEXT_NPU_RING_BUFFER_SIZE   /* 40960 bytes */
#define NPU_RING_BUFFER_SAMPLES (NOEXT_NPU_RING_BUFFER_SIZE / 2)  /* 20480 samples */
#define NPU_PREPROC_CYCLES      NOEXT_NPU_PREPROC_CYCLES_ADDR
#define NPU_CLASSIFY_CYCLES     NOEXT_NPU_CLASSIFY_CYCLES_ADDR
#define NPU_TOTAL_CYCLES        NOEXT_NPU_TOTAL_CYCLES_ADDR

#define RING_IDLE  0u
#define RING_READY 1u
#define RING_BUSY  2u
#define RING_DONE  3u

#define NPU_CLK_HZ        24000000u
#define AUDIO_SAMPLE_RATE 15625u   /* PDM output rate at CLK_DIV=5, OSR64 */

static const char *const kLabels[4] = {"silence", "unknown", "yes", "no"};

static inline void npu_write32(uint32_t off, uint32_t val)
{
	sys_write32(val, (mem_addr_t)(CORALNPU_BASE_ADDR + off));
}

static inline uint32_t npu_read32(uint32_t off)
{
	return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + off));
}

/* Read and print NPU log buffer (circular string buffer). */
static uint32_t g_npu_log_tail = 0;

static void npu_print_log(void)
{
	uint32_t head = npu_read32(NPU_LOG_HEAD);
	if (head == g_npu_log_tail) {
		return;
	}

	char buf[NPU_LOG_SIZE + 1];
	uint32_t i = 0;
	while (g_npu_log_tail != head && i < NPU_LOG_SIZE) {
		uint32_t off = NPU_LOG_ADDR + (g_npu_log_tail % NPU_LOG_SIZE);
		buf[i] = (char)(npu_read32(off) & 0xFF);
		g_npu_log_tail++;
		i++;
	}
	buf[i] = '\0';
	printk("[NPU] %s", buf);
}

/* ============================================================
 * NPU firmware loader (split ITCM/DTCM segments)
 * ============================================================ */
static void npu_load_firmware(void)
{
	printk("Loading NPU firmware...\n");

	/* Step 1: Assert reset (prevent autoboot). */
	npu_write32(CORALNPU_RESET_CTRL, 1u);
	k_busy_wait(10);

	/* Step 2: Load ITCM segments. */
	for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
		const struct noext_npu_load_segment *s = &noext_npu_load_segments[i];
		if (s->paddr >= 0x100000u) {
			continue;
		}
		const uint8_t *d = s->data;
		for (uint32_t j = 0u; j < s->filesz; j += 4u) {
			uint32_t v = (uint32_t)d[j]
				| ((uint32_t)d[j + 1] << 8)
				| ((uint32_t)d[j + 2] << 16)
				| ((uint32_t)d[j + 3] << 24);
			sys_write32(v, (mem_addr_t)(CORALNPU_BASE_ADDR + s->paddr + j));
		}
	}

	/* Step 3: Load DTCM segments + zero BSS. */
	for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
		const struct noext_npu_load_segment *s = &noext_npu_load_segments[i];
		if (s->paddr < 0x100000u) {
			continue;
		}
		const uint8_t *d = s->data;
		for (uint32_t j = 0u; j < s->filesz; j += 4u) {
			uint32_t v = (uint32_t)d[j]
				| ((uint32_t)d[j + 1] << 8)
				| ((uint32_t)d[j + 2] << 16)
				| ((uint32_t)d[j + 3] << 24);
			sys_write32(v, (mem_addr_t)(CORALNPU_BASE_ADDR + s->paddr + j));
		}
		if (s->memsz > s->filesz) {
			for (uint32_t j = s->paddr + s->filesz;
			     j < s->paddr + s->memsz; j += 4u) {
				sys_write32(0u, (mem_addr_t)(CORALNPU_BASE_ADDR + j));
			}
		}
	}

	/* Step 4: Set inference_mode = 2 (external PCM mode). */
	npu_write32(NPU_INFERENCE_MODE, 2u);

	/* Step 5: Write silence to pcm_input (NPU firmware expects valid data). */
	printk("  Writing initial PCM silence...\n");
	for (uint32_t i = 0u; i < (15840u / 2u); i++) {
		npu_write32(NPU_INFERENCE_INPUT + i * 4u, 0u);
	}

	/* Step 6: Set inference_status = -1. */
	npu_write32(NPU_INFERENCE_STATUS, 0xFFFFFFFFu);

	/* Step 6: Set PC_START = entry point. */
	npu_write32(CORALNPU_PC_START, NOEXT_NPU_ENTRY_POINT);

	/* Step 7: Release reset — NPU starts running. */
	npu_write32(CORALNPU_RESET_CTRL, 0u);

	printk("Firmware loaded (%u bytes)\n", NOEXT_NPU_LOAD_FILE_BYTES);
}

static void npu_start_ring_mode(void)
{
	/* 1. Wait for NPU firmware init_done (models allocated). */
	printk("  Waiting for NPU init_done...\n");
	uint32_t t0 = k_cycle_get_32();
	uint32_t last_log = t0;
	while (npu_read32(NPU_INIT_DONE) != 1u) {
		uint32_t now = k_cycle_get_32();
		if (now - t0 > k_ms_to_cyc_ceil32(30000u)) {
			printk("\nWARN: NPU init_done timeout is=%d\n",
			       (int32_t)npu_read32(NPU_INFERENCE_STATUS));
			npu_print_log();
			break;
		}
		if (now - last_log > k_ms_to_cyc_ceil32(1000u)) {
			last_log = now;
			npu_print_log();
		}
		k_busy_wait(1000u);
	}
	printk("  NPU init_done=%u is=%d\n",
	       npu_read32(NPU_INIT_DONE),
	       (int32_t)npu_read32(NPU_INFERENCE_STATUS));
	npu_print_log();

	/* 2. Wait for firmware to signal ring_ready. */
	printk("  Waiting for NPU ring_ready...\n");
	t0 = k_cycle_get_32();
	while (npu_read32(NPU_RING_READY) != 1u) {
		uint32_t now = k_cycle_get_32();
		if (now - t0 > k_ms_to_cyc_ceil32(10000u)) {
			printk("WARN: NPU ring_ready timeout\n");
			npu_print_log();
			break;
		}
		if (now - last_log > k_ms_to_cyc_ceil32(1000u)) {
			last_log = now;
			npu_print_log();
		}
		k_busy_wait(1000u);
	}
	npu_print_log();

	/* 3. Set ring buffer pointers. */
	npu_write32(NPU_RING_STRIDE, 0u);   /* adaptive */
	npu_write32(NPU_RING_READ_PTR, 0u);
	npu_write32(NPU_RING_WRITE_PTR, 0u);

	printk("NPU ring mode: is=%d rs=%u ring_ready=%u\n",
	       (int32_t)npu_read32(NPU_INFERENCE_STATUS),
	       npu_read32(NPU_RING_STATUS),
	       npu_read32(NPU_RING_READY));
	printk("NPU started in ring buffer mode\n");
}

/* ============================================================
 * PDM capture (from cmt_test samples/irq_pdm/irq_pdm.c)
 * ============================================================ */
#define TOP_EARLGREY_PINMUX_AON_BASE_ADDR  0x40460000u
#define TOP_EARLGREY_PDM_BASE_ADDR         0x400F0000u

#define PLIC_SRC_PDM_PP_FIFO0_FULL         132u
#define PLIC_SRC_PDM_PP_FIFO1_FULL         133u

/* DATA0 target: 6 MHz / (2*(5+1)) = 500 kHz PDM, /OSR64 = 7.8125 kHz PCM. */
#define PDM_CLK_DIV                        5u
#define PDM_DATA0_CIC_SHIFT                8u
#define PDM_BONE_CIC_SHIFT                 15u

#define PINMUX_MIO_PERIPH_INSEL_0_OFFSET        0xf4u
#define PINMUX_MIO_OUTSEL_0_OFFSET              0x2a0u
#define PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET 0x4u
#define PINMUX_MIO_OUTSEL_REGWEN_0_OFFSET       0x114u
#define PINMUX_PERIPH_IN_PDM_DATA0              46u
#define PINMUX_INSEL_IOC10                       34u
#define PINMUX_MIO_OUT_IOC9                      31u
#define PINMUX_OUTSEL_PDM_CLK                    53u

enum {
	PDM_INTR_STATE_OFFSET  = 0x00,
	PDM_INTR_ENABLE_OFFSET = 0x04,
	PDM_CTRL_OFFSET        = 0x10,
	PDM_CFG_OFFSET         = 0x14,
	PDM_FIFO_CTRL_OFFSET   = 0x18,
	PDM_STATUS_OFFSET      = 0x1c,
	PDM_PP_STATUS_OFFSET   = 0x28,
	PDM_FIFO0_RDATA_OFFSET = 0x2c,
	PDM_FIFO1_RDATA_OFFSET = 0x30,
};

enum {
	PDM_CTRL_EN            = 1u << 0,
	PDM_CTRL_CLR_FIFO      = 1u << 1,
	PDM_CTRL_CH_SEL_STEREO = 2u << 2,
	PDM_CTRL_OSR_64        = 0u << 4,
	PDM_CTRL_PP_EN         = 1u << 9,
	PDM_CTRL_FIFO0_CLR     = 1u << 10,
	PDM_CTRL_FIFO1_CLR     = 1u << 11,
};

enum {
	PDM_STATUS_ACTIVE = 1u << 0,
};

enum {
	PDM_INTR_PP_FIFO0_FULL = 1u << 8,
	PDM_INTR_PP_FIFO1_FULL = 1u << 9,
};

enum {
	kPpFifoDepthWords   = 96,
	kPpFifoDepthSamples = 96 * 2,   /* 192 samples per interrupt */
};

#define EVT_FIFO0_FULL   BIT(0)
#define EVT_FIFO1_FULL   BIT(1)

static inline void mmio_write32(uint32_t base, uint32_t off, uint32_t val)
{
	sys_write32(val, (mem_addr_t)(base + off));
}

static inline uint32_t mmio_read32(uint32_t base, uint32_t off)
{
	return sys_read32((mem_addr_t)(base + off));
}

static struct k_event pp_fifo_full_event;

static void pdm_pp_fifo0_full_isr(const void *arg)
{
	ARG_UNUSED(arg);
	mmio_write32(TOP_EARLGREY_PDM_BASE_ADDR, PDM_INTR_STATE_OFFSET,
		     PDM_INTR_PP_FIFO0_FULL);
	k_event_set(&pp_fifo_full_event, EVT_FIFO0_FULL);
}

static void pdm_pp_fifo1_full_isr(const void *arg)
{
	ARG_UNUSED(arg);
	mmio_write32(TOP_EARLGREY_PDM_BASE_ADDR, PDM_INTR_STATE_OFFSET,
		     PDM_INTR_PP_FIFO1_FULL);
	k_event_set(&pp_fifo_full_event, EVT_FIFO1_FULL);
}

static void pdm_plic_connect(uint32_t src, void (*isr)(const void *))
{
	unsigned int zirq = (unsigned int)(RISCV_IRQ_MEXT |
				   ((src + 1u) << 8));
	arch_irq_connect_dynamic(zirq, 1u, isr, NULL, 0);
	irq_enable(zirq);
}

static void pinmux_init(void)
{
	uint32_t base = TOP_EARLGREY_PINMUX_AON_BASE_ADDR;

	mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_REGWEN_0_OFFSET +
		     PINMUX_PERIPH_IN_PDM_DATA0 * 4u, 1u);
	mmio_write32(base, PINMUX_MIO_PERIPH_INSEL_0_OFFSET +
		     PINMUX_PERIPH_IN_PDM_DATA0 * 4u, PINMUX_INSEL_IOC10);

	mmio_write32(base, PINMUX_MIO_OUTSEL_REGWEN_0_OFFSET +
		     PINMUX_MIO_OUT_IOC9 * 4u, 1u);
	mmio_write32(base, PINMUX_MIO_OUTSEL_0_OFFSET +
		     PINMUX_MIO_OUT_IOC9 * 4u, PINMUX_OUTSEL_PDM_CLK);
}

/* Full PDM init — matches irq_pdm.c main() register write order exactly.
 * Called AFTER NPU is ready so FIFOs don't overflow during firmware load.
 */
static void pdm_init(void)
{
	uint32_t pdm = TOP_EARLGREY_PDM_BASE_ADDR;

	k_event_init(&pp_fifo_full_event);
	pdm_plic_connect(PLIC_SRC_PDM_PP_FIFO0_FULL, pdm_pp_fifo0_full_isr);
	pdm_plic_connect(PLIC_SRC_PDM_PP_FIFO1_FULL, pdm_pp_fifo1_full_isr);

	mmio_write32(pdm, PDM_CFG_OFFSET,
		     PDM_CLK_DIV | (PDM_DATA0_CIC_SHIFT << 8) |
		     (PDM_BONE_CIC_SHIFT << 13));
	mmio_write32(pdm, PDM_FIFO_CTRL_OFFSET, (4u) | (4u << 8));

	/* Clear both ping-pong FIFOs first. */
	mmio_write32(pdm, PDM_CTRL_OFFSET,
		     PDM_CTRL_FIFO0_CLR | PDM_CTRL_FIFO1_CLR);
	mmio_write32(pdm, PDM_INTR_STATE_OFFSET, 0xFFFFu);
	mmio_write32(pdm, PDM_INTR_ENABLE_OFFSET,
		     PDM_INTR_PP_FIFO0_FULL | PDM_INTR_PP_FIFO1_FULL);

	mmio_write32(pdm, PDM_CTRL_OFFSET,
		     PDM_CTRL_EN | PDM_CTRL_CH_SEL_STEREO |
		     PDM_CTRL_OSR_64 | PDM_CTRL_PP_EN);

	/* Let the CIC pipeline settle, then discard startup detritus. */
	k_busy_wait(500);
	/* CTRL is a full-word write register (not set/clear), so we MUST keep
	 * EN/CH_SEL/OSR/PP_EN asserted while pulsing FIFO*_CLR.
	 */
	mmio_write32(pdm, PDM_CTRL_OFFSET,
		     PDM_CTRL_EN | PDM_CTRL_CH_SEL_STEREO |
		     PDM_CTRL_OSR_64 | PDM_CTRL_PP_EN |
		     PDM_CTRL_FIFO0_CLR | PDM_CTRL_FIFO1_CLR);
	k_busy_wait(50);

	uint32_t ctrl = mmio_read32(pdm, PDM_CTRL_OFFSET);
	printk("PDM CTRL    = 0x%08x\n", ctrl);
	printk("PDM STATUS  = 0x%08x (ACTIVE=%u)\n",
	       mmio_read32(pdm, PDM_STATUS_OFFSET),
	       mmio_read32(pdm, PDM_STATUS_OFFSET) & 1u);
}

/* Drain one FIFO (96 words = 192 samples) into the NPU ring buffer.
 * Ring buffer is an int16 array of 20480 samples (40960 bytes).
 * write_ptr is a sample index; each 32-bit PDM FIFO word = 2 samples.
 */
static void drain_fifo_to_ring(uint32_t rdata_off)
{
	uint32_t wptr = npu_read32(NPU_RING_WRITE_PTR);

	for (uint32_t w = 0u; w < kPpFifoDepthWords; ++w) {
		uint32_t word = mmio_read32(TOP_EARLGREY_PDM_BASE_ADDR,
					    rdata_off);
		/* Byte address inside ring: sample_index * 2 */
		uint32_t byte_off = (wptr % NPU_RING_BUFFER_SAMPLES) * 2u;
		sys_write32(word, (mem_addr_t)(CORALNPU_BASE_ADDR +
			       NPU_RING_BUFFER + byte_off));
		wptr += 2u;
	}

	npu_write32(NPU_RING_WRITE_PTR,
		    wptr % NPU_RING_BUFFER_SAMPLES);
}

/* ============================================================
 * Main: wire PDM capture into NPU ring buffer, poll for results.
 * ============================================================ */
int main(void)
{
	printk("=== Live PDM KWS ===\n");

	/* 1. Pinmux. */
	pinmux_init();

	/* 2. Load NPU firmware (heavy MMIO, ~0.5s). */
	npu_load_firmware();
	npu_start_ring_mode();

	/* 3. PDM init AFTER NPU is ready, so FIFOs don't overflow. */
	pdm_init();

	printk("Streaming... (say 'yes' or 'no')\n");

	uint32_t total_samples = 0u;
	uint32_t infer_count = 0u;
	uint32_t last_log_cycle = k_cycle_get_32();
	uint32_t one_sec_cycles = k_ms_to_cyc_ceil32(1000u);

	/* Main loop: matches irq_pdm.c for(p=0;;p++) pattern exactly. */
	for (int p = 0;; p++) {
		int expect_fifo = p % 2;  /* 0,1,0,1 — matches irq_pdm.c */
		uint32_t mask = (expect_fifo == 0) ? EVT_FIFO0_FULL : EVT_FIFO1_FULL;
		uint32_t off = (expect_fifo == 0) ? PDM_FIFO0_RDATA_OFFSET
						  : PDM_FIFO1_RDATA_OFFSET;

		k_event_wait(&pp_fifo_full_event, mask, mask, K_FOREVER);
		k_event_clear(&pp_fifo_full_event, mask);

		drain_fifo_to_ring(off);
		total_samples += kPpFifoDepthSamples;

		uint32_t rs = npu_read32(NPU_RING_STATUS);

		/* Log once per second. */
		uint32_t now = k_cycle_get_32();
		if (now - last_log_cycle >= one_sec_cycles) {
			last_log_cycle = now;
			printk("[p=%d] samples=%u rs=%u is=%d wptr=%u rptr=%u\n",
			       p, total_samples, rs,
			       (int32_t)npu_read32(NPU_INFERENCE_STATUS),
			       npu_read32(NPU_RING_WRITE_PTR),
			       npu_read32(NPU_RING_READ_PTR));
			npu_print_log();
		}

		/* Kick off the first inference once the window is full. */
		if (total_samples >= 15840u && rs == RING_IDLE) {
			printk(">> Kick NPU inference (samples=%u rs=%u)\n",
			       total_samples, rs);
			npu_write32(NPU_RING_STATUS, RING_READY);
		}

		/* Consume any completed inference. */
		if (rs == RING_DONE) {
			npu_print_log();
			uint32_t out_word = npu_read32(NPU_INFERENCE_OUTPUT);
			int8_t out[4] = {
				(int8_t)(out_word & 0xFF),
				(int8_t)((out_word >> 8) & 0xFF),
				(int8_t)((out_word >> 16) & 0xFF),
				(int8_t)((out_word >> 24) & 0xFF),
			};
			int pred = 0;
			for (int i = 1; i < 4; i++) {
				if (out[i] > out[pred]) {
					pred = i;
				}
			}
			infer_count++;
			uint32_t total_c = npu_read32(NPU_TOTAL_CYCLES);
			printk("[%u] %s (score=%d cyc=%u rptr=%u wptr=%u)\n",
			       infer_count, kLabels[pred], out[pred],
			       total_c,
			       npu_read32(NPU_RING_READ_PTR),
			       npu_read32(NPU_RING_WRITE_PTR));

			uint32_t stride = (uint32_t)((uint64_t)total_c *
						     AUDIO_SAMPLE_RATE /
						     NPU_CLK_HZ);
			if (stride < 320u) {
				stride = 320u;
			}
			uint32_t rptr = npu_read32(NPU_RING_READ_PTR);
			npu_write32(NPU_RING_READ_PTR,
				    (rptr + stride) % NPU_RING_BUFFER_SAMPLES);
			npu_write32(NPU_RING_STATUS, RING_READY);
			printk(">> Next inference kicked (stride=%u rptr=%u)\n",
			       stride, npu_read32(NPU_RING_READ_PTR));
		}
	}

	return 0;
}
