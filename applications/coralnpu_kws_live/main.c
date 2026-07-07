/*
 * Live PDM KWS — real-time keyword spotting from on-board PDM microphone.
 *
 * Combines:
 *   - cmt_test PDM ping-pong FIFO capture (samples/irq_pdm/irq_pdm.c)
 *   - op_test NPU ring-buffer streaming inference (coralnpu_kws_test.c)
 *
 * Audio path:  PDM DATA0 -> CIC (OSR64, 7.8125 kHz) -> pp_fifo0/1
 * (192 samples per interrupt, ~24.6 ms) -> CPU PCM ring queue -> 16 kHz
 * zero-order-hold resampler -> NPU ring_buffer -> CPU prints prediction.
 *
 * NPU ring buffer mode: CPU writes PCM, NPU consumes fixed 15840-sample
 * windows, and CPU advances the read pointer by 400 ms after each result.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/sys_io.h>
#include <zephyr/sys/printk.h>
#include <zephyr/spinlock.h>
#include <zephyr/irq.h>
#include <stdint.h>
#include <stdbool.h>
#include <limits.h>

#include "kws_firmware_manifest.h"

/* ============================================================
 * NPU address map
 * ============================================================ */
#define CORALNPU_BASE_ADDR              0x42000000u
#define CORALNPU_RESET_CTRL             0x00200000u
#define CORALNPU_PC_START               0x00200004u

#define NPU_INFERENCE_STATUS    NOEXT_NPU_INFERENCE_STATUS_ADDR
#define NPU_INFERENCE_OUTPUT    NOEXT_NPU_INFERENCE_OUTPUT_ADDR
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

#define PDM_SAMPLE_RATE_X2   15625u  /* 2 * 7812.5 Hz */
#define MODEL_SAMPLE_RATE    16000u
#define MODEL_SAMPLE_RATE_X2 32000u
#define MODEL_WINDOW_SAMPLES 15840u
/* Original realtime-overlap setting: 6400 samples = 400 ms at 16 kHz.
 * The 24 MHz FPGA NPU takes about 1.266 s per inference, so use a full-window
 * hop for now: lower temporal coverage, but bounded queue pressure.
 */
#define MODEL_HOP_SAMPLES    MODEL_WINDOW_SAMPLES
#define MODEL_HOP_MS         990u

#define MODEL_QUEUE_BYTES    32768u
#define MODEL_QUEUE_SIZE     (MODEL_QUEUE_BYTES / sizeof(int16_t))
#define MODEL_QUEUE_MASK     (MODEL_QUEUE_SIZE - 1u)
#define NPU_COPY_BURST_SAMPLES 512u
#define PROFILE_PRINT_EVERY  10u

#define PCM_DC_TRACK_SHIFT   8u
#define PCM_GAIN_SHIFT       6u

#define AUDIO_THREAD_STACK_SIZE 2048
#define NPU_THREAD_STACK_SIZE   4096
#define AUDIO_THREAD_PRIORITY   K_PRIO_PREEMPT(0)
#define NPU_THREAD_PRIORITY     K_PRIO_PREEMPT(1)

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
			uint32_t v = (uint32_t)d[j] | ((uint32_t)d[j + 1] << 8) |
			             ((uint32_t)d[j + 2] << 16) | ((uint32_t)d[j + 3] << 24);
			sys_write32(v, (mem_addr_t)(CORALNPU_BASE_ADDR + s->paddr + j));
		}
	}

	for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
		const struct noext_npu_load_segment *s = &noext_npu_load_segments[i];
		if (s->paddr < 0x100000u) continue;
		const uint8_t *d = s->data;
		for (uint32_t j = 0u; j < s->filesz; j += 4u) {
			uint32_t v = (uint32_t)d[j] | ((uint32_t)d[j + 1] << 8) |
			             ((uint32_t)d[j + 2] << 16) | ((uint32_t)d[j + 3] << 24);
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

static int npu_wait_ready(void)
{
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
	return 0;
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
#define EVT_MODEL_DATA   BIT(0)

static inline void mmio_write32(uint32_t base, uint32_t off, uint32_t val)
{
	sys_write32(val, (mem_addr_t)(base + off));
}

static inline uint32_t mmio_read32(uint32_t base, uint32_t off)
{
	return sys_read32((mem_addr_t)(base + off));
}

static struct k_event pp_fifo_full_event;
static struct k_event model_data_event;
static struct k_thread audio_thread_data;
static struct k_thread npu_thread_data;
static K_THREAD_STACK_DEFINE(audio_thread_stack, AUDIO_THREAD_STACK_SIZE);
static K_THREAD_STACK_DEFINE(npu_thread_stack, NPU_THREAD_STACK_SIZE);

static int16_t model_queue[MODEL_QUEUE_SIZE];
static int16_t npu_copy_buf[NPU_COPY_BURST_SAMPLES];
static struct k_spinlock model_q_lock;
static struct k_spinlock prof_lock;
static uint32_t model_q_head;
static uint32_t model_q_tail;
static uint32_t model_q_overflow;
static uint32_t resample_accum;
static volatile uint32_t total_pdm_samples;

struct profile_stats {
	uint32_t drain_cycles_sum;
	uint32_t drain_cycles_max;
	uint32_t drain_count;
	uint32_t fifo_interval_sum;
	uint32_t fifo_interval_max;
	uint32_t fifo_interval_count;
	uint32_t pdm_samples;
	uint32_t model_push_samples;
	uint32_t copy_cycles_sum;
	uint32_t copy_cycles_max;
	uint32_t copy_count;
	uint32_t copy_samples;
	uint32_t done_to_ready_sum;
	uint32_t done_to_ready_max;
	uint32_t done_to_ready_count;
	uint32_t ready_to_done_sum;
	uint32_t ready_to_done_max;
	uint32_t ready_to_done_count;
	uint32_t npu_cycles_sum;
	uint32_t npu_cycles_max;
	uint32_t npu_count;
	uint32_t preproc_cycles_sum;
	uint32_t preproc_cycles_max;
	uint32_t classify_cycles_sum;
	uint32_t classify_cycles_max;
	uint32_t consumer_wait_sum;
	uint32_t consumer_wait_max;
	uint32_t consumer_wait_count;
	uint32_t consumer_wait_event_count;
	uint32_t consumer_wait_timeout_count;
};

static struct profile_stats prof;

static void profile_add(uint32_t *sum, uint32_t *max, uint32_t cycles)
{
	*sum += cycles;
	if (cycles > *max) {
		*max = cycles;
	}
}

static void profile_reset_unlocked(void)
{
	prof.drain_cycles_sum = 0u;
	prof.drain_cycles_max = 0u;
	prof.drain_count = 0u;
	prof.fifo_interval_sum = 0u;
	prof.fifo_interval_max = 0u;
	prof.fifo_interval_count = 0u;
	prof.pdm_samples = 0u;
	prof.model_push_samples = 0u;
	prof.copy_cycles_sum = 0u;
	prof.copy_cycles_max = 0u;
	prof.copy_count = 0u;
	prof.copy_samples = 0u;
	prof.done_to_ready_sum = 0u;
	prof.done_to_ready_max = 0u;
	prof.done_to_ready_count = 0u;
	prof.ready_to_done_sum = 0u;
	prof.ready_to_done_max = 0u;
	prof.ready_to_done_count = 0u;
	prof.npu_cycles_sum = 0u;
	prof.npu_cycles_max = 0u;
	prof.npu_count = 0u;
	prof.preproc_cycles_sum = 0u;
	prof.preproc_cycles_max = 0u;
	prof.classify_cycles_sum = 0u;
	prof.classify_cycles_max = 0u;
	prof.consumer_wait_sum = 0u;
	prof.consumer_wait_max = 0u;
	prof.consumer_wait_count = 0u;
	prof.consumer_wait_event_count = 0u;
	prof.consumer_wait_timeout_count = 0u;
}

static void profile_reset(void)
{
	k_spinlock_key_t key = k_spin_lock(&prof_lock);

	profile_reset_unlocked();
	k_spin_unlock(&prof_lock, key);
}

static int16_t pcm_condition_sample(uint16_t raw)
{
	static int32_t dc_q8;
	static bool dc_initialized;

	int32_t sample_q8 = (int32_t)(int16_t)raw << 8;
	if (!dc_initialized) {
		dc_q8 = sample_q8;
		dc_initialized = true;
	}

	dc_q8 += (sample_q8 - dc_q8) >> PCM_DC_TRACK_SHIFT;
	int32_t ac = (sample_q8 - dc_q8) >> 8;
	int32_t boosted = ac << PCM_GAIN_SHIFT;

	if (boosted > INT16_MAX) {
		return INT16_MAX;
	}
	if (boosted < INT16_MIN) {
		return INT16_MIN;
	}
	return (int16_t)boosted;
}

static inline uint32_t model_queue_level(void)
{
	k_spinlock_key_t key = k_spin_lock(&model_q_lock);
	uint32_t level = model_q_head - model_q_tail;

	k_spin_unlock(&model_q_lock, key);
	return level;
}

static void model_queue_push(int16_t sample)
{
	k_spinlock_key_t key = k_spin_lock(&model_q_lock);

	if ((model_q_head - model_q_tail) >= MODEL_QUEUE_SIZE) {
		model_q_tail++;
		model_q_overflow++;
	}
	model_queue[model_q_head & MODEL_QUEUE_MASK] = sample;
	model_q_head++;

	k_spin_unlock(&model_q_lock, key);
}

static uint32_t model_queue_overflow_count(void)
{
	k_spinlock_key_t key = k_spin_lock(&model_q_lock);
	uint32_t ovf = model_q_overflow;

	k_spin_unlock(&model_q_lock, key);
	return ovf;
}

static uint32_t model_queue_pop_chunk(int16_t *dst, uint32_t max_count)
{
	k_spinlock_key_t key = k_spin_lock(&model_q_lock);
	uint32_t level = model_q_head - model_q_tail;
	uint32_t count = (level < max_count) ? level : max_count;
	uint32_t src = model_q_tail;

	for (uint32_t i = 0u; i < count; ++i) {
		dst[i] = model_queue[(src + i) & MODEL_QUEUE_MASK];
	}
	model_q_tail += count;

	k_spin_unlock(&model_q_lock, key);
	return count;
}

static uint32_t resampler_push_sample(int16_t sample)
{
	uint32_t pushed = 0u;

	resample_accum += MODEL_SAMPLE_RATE_X2;
	while (resample_accum >= PDM_SAMPLE_RATE_X2) {
		model_queue_push(sample);
		resample_accum -= PDM_SAMPLE_RATE_X2;
		pushed++;
	}

	return pushed;
}

static uint32_t copy_model_queue_to_npu(uint32_t count, uint32_t *wptr)
{
	uint32_t copied = model_queue_pop_chunk(npu_copy_buf, count);
	uint32_t ring_base = CORALNPU_BASE_ADDR + NPU_RING_BUFFER;
	uint32_t i = 0u;

	while (i < copied) {
		uint32_t pos = (*wptr + i) % NPU_RING_BUFFER_SAMPLES;
		uint32_t addr = ring_base + pos * 2u;
		int16_t s0 = npu_copy_buf[i];
		if ((i + 1u) < copied && ((pos & 1u) == 0u)) {
			int16_t s1 = npu_copy_buf[i + 1u];
			uint32_t word = (uint16_t)s0 | ((uint32_t)(uint16_t)s1 << 16);
			sys_write32(word, (mem_addr_t)addr);
			i += 2u;
		} else {
			uint32_t aligned = addr & ~3u;
			uint32_t shift = (addr & 3u) * 8u;
			uint32_t word = sys_read32((mem_addr_t)aligned);
			word &= ~(0xFFFFu << shift);
			word |= ((uint32_t)(uint16_t)s0) << shift;
			sys_write32(word, (mem_addr_t)aligned);
			i++;
		}
	}

	*wptr = (*wptr + copied) % NPU_RING_BUFFER_SAMPLES;
	npu_write32(NPU_RING_WRITE_PTR, *wptr);
	return copied;
}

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

/* Drain one FIFO (96 words = 192 samples) into the 16 kHz CPU model queue. */
static uint32_t drain_fifo_to_pcm_queue(uint32_t rdata_off)
{
	uint32_t pushed = 0u;

	for (uint32_t w = 0u; w < kPpFifoDepthWords; ++w) {
		uint32_t word = mmio_read32(TOP_EARLGREY_PDM_BASE_ADDR,
					    rdata_off);
		pushed += resampler_push_sample(pcm_condition_sample((uint16_t)(word & 0xFFFFu)));
		pushed += resampler_push_sample(pcm_condition_sample((uint16_t)(word >> 16)));
	}

	return pushed;
}

static void audio_producer_thread(void *arg1, void *arg2, void *arg3)
{
	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	uint32_t last_event_cycle = 0u;

	for (int p = 0;; p++) {
		int expect_fifo = p % 2;  /* 0,1,0,1 — matches irq_pdm.c */
		uint32_t mask = (expect_fifo == 0) ? EVT_FIFO0_FULL : EVT_FIFO1_FULL;
		uint32_t off = (expect_fifo == 0) ? PDM_FIFO0_RDATA_OFFSET
						  : PDM_FIFO1_RDATA_OFFSET;

		k_event_wait(&pp_fifo_full_event, mask, false, K_FOREVER);
		k_event_clear(&pp_fifo_full_event, mask);

		uint32_t event_cycle = k_cycle_get_32();
		uint32_t t0 = k_cycle_get_32();
		uint32_t pushed = drain_fifo_to_pcm_queue(off);
		uint32_t dt = k_cycle_get_32() - t0;
		k_spinlock_key_t key = k_spin_lock(&prof_lock);
		if (last_event_cycle != 0u) {
			uint32_t interval = event_cycle - last_event_cycle;
			profile_add(&prof.fifo_interval_sum,
				    &prof.fifo_interval_max, interval);
			prof.fifo_interval_count++;
		}
		profile_add(&prof.drain_cycles_sum, &prof.drain_cycles_max, dt);
		prof.drain_count++;
		prof.pdm_samples += kPpFifoDepthSamples;
		prof.model_push_samples += pushed;
		k_spin_unlock(&prof_lock, key);
		last_event_cycle = event_cycle;

		total_pdm_samples += kPpFifoDepthSamples;
		k_event_set(&model_data_event, EVT_MODEL_DATA);
	}
}

static void print_result(uint32_t infer_count, uint32_t audio_pos, int pred,
			 int8_t out[4], uint32_t pre_c, uint32_t cls_c, uint32_t total_c,
			 uint32_t q_level, uint32_t ovf,
			 uint32_t rptr, uint32_t wptr)
{
	printk("[%u] end=%u %s score=%d [%d,%d,%d,%d] pre=%u cls=%u total=%u q=%u ovf=%u rptr=%u wptr=%u\n",
	       infer_count, audio_pos, kLabels[pred], out[pred],
	       out[0], out[1], out[2], out[3], pre_c, cls_c, total_c,
	       q_level, ovf, rptr, wptr);
}

static void print_profile(void)
{
	k_spinlock_key_t key = k_spin_lock(&prof_lock);
	struct profile_stats p = prof;

	profile_reset_unlocked();
	k_spin_unlock(&prof_lock, key);

	uint32_t drain_avg = p.drain_count ?
		p.drain_cycles_sum / p.drain_count : 0u;
	uint32_t fifo_interval_avg = p.fifo_interval_count ?
		p.fifo_interval_sum / p.fifo_interval_count : 0u;
	uint32_t copy_avg = p.copy_count ?
		p.copy_cycles_sum / p.copy_count : 0u;
	uint32_t copy_per_sample = p.copy_samples ?
		p.copy_cycles_sum / p.copy_samples : 0u;
	int32_t net_q = (int32_t)p.model_push_samples - (int32_t)p.copy_samples;
	uint32_t done_avg = p.done_to_ready_count ?
		p.done_to_ready_sum / p.done_to_ready_count : 0u;
	uint32_t wall_avg = p.ready_to_done_count ?
		p.ready_to_done_sum / p.ready_to_done_count : 0u;
	uint32_t npu_avg = p.npu_count ?
		p.npu_cycles_sum / p.npu_count : 0u;
	uint32_t pre_avg = p.npu_count ?
		p.preproc_cycles_sum / p.npu_count : 0u;
	uint32_t cls_avg = p.npu_count ?
		p.classify_cycles_sum / p.npu_count : 0u;
	uint32_t wait_avg = p.consumer_wait_count ?
		p.consumer_wait_sum / p.consumer_wait_count : 0u;

	printk("[prof] drain=%u/%u cyc (%u) copy=%u/%u cyc (%u, %u spl, %u cyc/spl) done2ready=%u/%u cyc (%u)\n",
	       drain_avg, p.drain_cycles_max, p.drain_count,
	       copy_avg, p.copy_cycles_max, p.copy_count,
	       p.copy_samples, copy_per_sample,
	       done_avg, p.done_to_ready_max, p.done_to_ready_count);
	printk("[prof] audio fifo_int=%u/%u cyc (%u) pdm=%u model_push=%u net_q=%d\n",
	       fifo_interval_avg, p.fifo_interval_max, p.fifo_interval_count,
	       p.pdm_samples, p.model_push_samples, net_q);
	printk("[prof] npu_wall=%u/%u cyc (%u) npu_fw=%u/%u cyc (%u) pre=%u/%u cls=%u/%u consumer_wait=%u/%u cyc (%u ev=%u to=%u)\n",
	       wall_avg, p.ready_to_done_max, p.ready_to_done_count,
	       npu_avg, p.npu_cycles_max, p.npu_count,
	       pre_avg, p.preproc_cycles_max,
	       cls_avg, p.classify_cycles_max,
	       wait_avg, p.consumer_wait_max, p.consumer_wait_count,
	       p.consumer_wait_event_count, p.consumer_wait_timeout_count);
}

static void npu_consumer_loop(void)
{
	uint32_t infer_count = 0u;
	uint32_t audio_pos = 0u;
	uint32_t copy_progress = 0u;
	uint32_t copy_target = MODEL_WINDOW_SAMPLES;
	uint32_t wptr = 0u;
	uint32_t rptr = 0u;
	uint32_t done_seen_cycle = 0u;
	uint32_t ready_kick_cycle = 0u;
	bool initial_ready = false;
	bool npu_inflight = false;
	bool npu_waiting_for_hop = false;

	resample_accum = 0u;
	npu_write32(NPU_RING_READ_PTR, rptr);
	npu_write32(NPU_RING_WRITE_PTR, wptr);
	profile_reset();

	for (;;) {
		bool did_work = false;

		if (!npu_inflight && (!initial_ready || npu_waiting_for_hop)) {
			uint32_t remaining = copy_target - copy_progress;
			uint32_t burst = (remaining > NPU_COPY_BURST_SAMPLES) ?
				NPU_COPY_BURST_SAMPLES : remaining;
			uint32_t level = model_queue_level();

			if (burst > level) {
				burst = level;
			}
			if (burst > 0u) {
				uint32_t t0 = k_cycle_get_32();
				uint32_t copied = copy_model_queue_to_npu(burst, &wptr);
				uint32_t dt = k_cycle_get_32() - t0;
				if (copied > 0u) {
					k_spinlock_key_t key = k_spin_lock(&prof_lock);
					profile_add(&prof.copy_cycles_sum, &prof.copy_cycles_max, dt);
					prof.copy_count++;
					prof.copy_samples += copied;
					k_spin_unlock(&prof_lock, key);
					copy_progress += copied;
					did_work = true;
				}
			}
		}

		if (!initial_ready && copy_progress == MODEL_WINDOW_SAMPLES) {
			audio_pos = MODEL_WINDOW_SAMPLES;
			initial_ready = true;
			copy_target = MODEL_HOP_SAMPLES;
			copy_progress = 0u;
			printk("Initial mic window: %u samples, wptr=%u\n", audio_pos, wptr);
			ready_kick_cycle = k_cycle_get_32();
			npu_write32(NPU_RING_STATUS, RING_READY);
			npu_inflight = true;
			did_work = true;
			continue;
		}

		uint32_t rs = npu_read32(NPU_RING_STATUS);
		if (rs == RING_DONE && npu_inflight) {
			uint32_t done_cycle = k_cycle_get_32();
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
			uint32_t pre_c = npu_read32(NPU_PREPROC_CYCLES);
			uint32_t cls_c = npu_read32(NPU_CLASSIFY_CYCLES);
			uint32_t total_c = npu_read32(NPU_TOTAL_CYCLES);
			k_spinlock_key_t key = k_spin_lock(&prof_lock);
			if (ready_kick_cycle != 0u) {
				uint32_t wall = done_cycle - ready_kick_cycle;
				profile_add(&prof.ready_to_done_sum,
					    &prof.ready_to_done_max, wall);
				prof.ready_to_done_count++;
			}
			profile_add(&prof.npu_cycles_sum, &prof.npu_cycles_max, total_c);
			profile_add(&prof.preproc_cycles_sum, &prof.preproc_cycles_max, pre_c);
			profile_add(&prof.classify_cycles_sum, &prof.classify_cycles_max, cls_c);
			prof.npu_count++;
			k_spin_unlock(&prof_lock, key);

			rptr = (rptr + MODEL_HOP_SAMPLES) % NPU_RING_BUFFER_SAMPLES;
			npu_write32(NPU_RING_READ_PTR, rptr);
			npu_inflight = false;
			npu_waiting_for_hop = true;
			copy_progress = 0u;
			copy_target = MODEL_HOP_SAMPLES;
			done_seen_cycle = k_cycle_get_32();
			did_work = true;

			print_result(infer_count, audio_pos, pred, out, pre_c, cls_c, total_c,
				     model_queue_level(), model_queue_overflow_count(),
				     rptr, wptr);
			if ((infer_count % PROFILE_PRINT_EVERY) == 0u) {
				print_profile();
			}
		}

		if (initial_ready && npu_waiting_for_hop && copy_progress == MODEL_HOP_SAMPLES &&
		    !npu_inflight && npu_read32(NPU_RING_STATUS) != RING_BUSY) {
			audio_pos += MODEL_HOP_SAMPLES;
			npu_waiting_for_hop = false;
			ready_kick_cycle = k_cycle_get_32();
			npu_write32(NPU_RING_STATUS, RING_READY);
			npu_inflight = true;
			if (done_seen_cycle != 0u) {
				uint32_t dt = k_cycle_get_32() - done_seen_cycle;
				k_spinlock_key_t key = k_spin_lock(&prof_lock);
				profile_add(&prof.done_to_ready_sum, &prof.done_to_ready_max, dt);
				prof.done_to_ready_count++;
				k_spin_unlock(&prof_lock, key);
			}
			did_work = true;
		}

		if (!did_work) {
			uint32_t t0 = k_cycle_get_32();
			uint32_t got = k_event_wait(&model_data_event, EVT_MODEL_DATA,
						    true, K_MSEC(1));
			uint32_t dt = k_cycle_get_32() - t0;
			k_spinlock_key_t key = k_spin_lock(&prof_lock);
			profile_add(&prof.consumer_wait_sum, &prof.consumer_wait_max, dt);
			prof.consumer_wait_count++;
			if (got & EVT_MODEL_DATA) {
				prof.consumer_wait_event_count++;
			} else {
				prof.consumer_wait_timeout_count++;
			}
			k_spin_unlock(&prof_lock, key);
		}
	}
}

static void npu_consumer_thread(void *arg1, void *arg2, void *arg3)
{
	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	npu_consumer_loop();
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
	if (npu_wait_ready() != 0) {
		return -1;
	}

	/* 3. PDM init AFTER NPU is ready, so FIFOs don't overflow. */
	pdm_init();
	k_event_init(&model_data_event);

	printk("Streaming... (say 'yes' or 'no')\n");

	k_thread_create(&audio_thread_data, audio_thread_stack,
			K_THREAD_STACK_SIZEOF(audio_thread_stack),
			audio_producer_thread, NULL, NULL, NULL,
			AUDIO_THREAD_PRIORITY, 0, K_NO_WAIT);
	k_thread_create(&npu_thread_data, npu_thread_stack,
			K_THREAD_STACK_SIZEOF(npu_thread_stack),
			npu_consumer_thread, NULL, NULL, NULL,
			NPU_THREAD_PRIORITY, 0, K_NO_WAIT);

	for (;;) {
		k_sleep(K_FOREVER);
	}

	return 0;
}
