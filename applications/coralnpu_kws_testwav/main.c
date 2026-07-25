/*
 * Offline WAV keyword spotting using the same Coral NPU ring-buffer protocol
 * and window geometry as coralnpu_kws_live.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "kws_firmware_manifest.h"
#include "wav_config.h"

#define CORALNPU_BASE_ADDR  0x42000000u
#define CORALNPU_RESET_CTRL 0x00200000u
#define CORALNPU_PC_START   0x00200004u

#define NPU_INFERENCE_STATUS    NOEXT_NPU_INFERENCE_STATUS_ADDR
#define NPU_INFERENCE_OUTPUT    NOEXT_NPU_INFERENCE_OUTPUT_ADDR
#define NPU_INIT_DONE           NOEXT_NPU_INIT_DONE_ADDR
#define NPU_RING_READY          NOEXT_NPU_RING_READY_ADDR
#define NPU_LOG_ADDR            NOEXT_NPU_LOG_ADDR
#define NPU_LOG_SIZE            NOEXT_NPU_LOG_SIZE
#define NPU_LOG_HEAD            NOEXT_NPU_LOG_HEAD_ADDR
#define NPU_RING_STATUS         NOEXT_NPU_RING_STATUS_ADDR
#define NPU_RING_READ_PTR       NOEXT_NPU_RING_READ_PTR_ADDR
#define NPU_RING_WRITE_PTR      NOEXT_NPU_RING_WRITE_PTR_ADDR
#define NPU_RING_BUFFER         NOEXT_NPU_RING_BUFFER_ADDR
#define NPU_RING_BUFFER_SAMPLES (NOEXT_NPU_RING_BUFFER_SIZE / 2u)

#define RING_READY 1u
#define RING_BUSY  2u
#define RING_DONE  3u

#define MODEL_SAMPLE_RATE        16000u
#define MODEL_WINDOW_SAMPLES     15840u
#define MODEL_HOP_SAMPLES        8960u
#define NPU_COPY_BURST_SAMPLES   512u
#define KWS_CLASS_COUNT          4u
#define KWS_CLASS_YES            2u
#define NPU_READY_TIMEOUT_MS     30000u
#define NPU_INFERENCE_TIMEOUT_MS 30000u

static const uint8_t selected_wav[] = {
#include "selected_audio.wav.inc"
};

struct wav_pcm {
	const uint8_t *data;
	uint32_t samples;
};

struct yes_result {
	uint32_t window;
	uint16_t confidence_permille;
};

#define MAX_RESULT_WINDOWS ((sizeof(selected_wav) / sizeof(int16_t)) / MODEL_HOP_SAMPLES + 2u)

static struct yes_result yes_results[MAX_RESULT_WINDOWS];
static uint32_t yes_result_count;
static uint32_t npu_log_tail;

static inline void npu_write32(uint32_t off, uint32_t val)
{
	sys_write32(val, (mem_addr_t)(CORALNPU_BASE_ADDR + off));
}

static inline uint32_t npu_read32(uint32_t off)
{
	return sys_read32((mem_addr_t)(CORALNPU_BASE_ADDR + off));
}

static uint16_t get_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static int parse_wav(struct wav_pcm *pcm)
{
	const uint8_t *fmt = NULL;
	const uint8_t *data = NULL;
	uint32_t fmt_size = 0u;
	uint32_t data_size = 0u;
	size_t pos = 12u;

	if (sizeof(selected_wav) < 12u || memcmp(selected_wav, "RIFF", 4u) != 0 ||
	    memcmp(selected_wav + 8u, "WAVE", 4u) != 0) {
		printk("ERROR: %s is not a RIFF/WAVE file\n", KWS_WAV_NAME);
		return -1;
	}

	while (pos + 8u <= sizeof(selected_wav)) {
		const uint8_t *chunk = selected_wav + pos;
		uint32_t chunk_size = get_le32(chunk + 4u);
		size_t payload = pos + 8u;

		if (chunk_size > sizeof(selected_wav) - payload) {
			printk("ERROR: truncated WAV chunk\n");
			return -1;
		}
		if (memcmp(chunk, "fmt ", 4u) == 0 && fmt == NULL) {
			fmt = selected_wav + payload;
			fmt_size = chunk_size;
		} else if (memcmp(chunk, "data", 4u) == 0 && data == NULL) {
			data = selected_wav + payload;
			data_size = chunk_size;
		}
		pos = payload + chunk_size + (chunk_size & 1u);
	}

	if (fmt == NULL || fmt_size < 16u || data == NULL) {
		printk("ERROR: WAV requires fmt and data chunks\n");
		return -1;
	}
	if (get_le16(fmt) != 1u || get_le16(fmt + 2u) != 1u ||
	    get_le32(fmt + 4u) != MODEL_SAMPLE_RATE || get_le16(fmt + 12u) != 2u ||
	    get_le16(fmt + 14u) != 16u) {
		printk("ERROR: WAV must be PCM, mono, 16000 Hz, 16-bit\n");
		return -1;
	}
	if ((data_size & 1u) != 0u) {
		printk("ERROR: WAV data size is not sample aligned\n");
		return -1;
	}

	pcm->data = data;
	pcm->samples = data_size / 2u;
	return 0;
}

static void npu_print_log(void)
{
	uint32_t head = npu_read32(NPU_LOG_HEAD);
	char buf[NPU_LOG_SIZE + 1u];
	uint32_t i = 0u;

	while (npu_log_tail != head && i < NPU_LOG_SIZE) {
		uint32_t off = NPU_LOG_ADDR + (npu_log_tail % NPU_LOG_SIZE);

		buf[i++] = (char)(npu_read32(off) & 0xffu);
		npu_log_tail++;
	}
	buf[i] = '\0';
	if (i != 0u) {
		printk("[NPU] %s", buf);
	}
}

static void npu_load_firmware(void)
{
	npu_write32(CORALNPU_RESET_CTRL, 1u);
	k_busy_wait(10u);

	for (uint32_t pass = 0u; pass < 2u; ++pass) {
		for (uint32_t i = 0u; i < NOEXT_NPU_LOAD_SEGMENT_COUNT; ++i) {
			const struct noext_npu_load_segment *s = &noext_npu_load_segments[i];
			bool external = s->paddr >= 0x100000u;

			if (external != (pass != 0u)) {
				continue;
			}
			for (uint32_t j = 0u; j < s->filesz; j += 4u) {
				const uint8_t *d = s->data + j;
				uint32_t v = (uint32_t)d[0] | ((uint32_t)d[1] << 8) |
					     ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24);

				sys_write32(v, (mem_addr_t)(CORALNPU_BASE_ADDR + s->paddr + j));
			}
			for (uint32_t j = s->filesz; j < s->memsz; j += 4u) {
				sys_write32(0u, (mem_addr_t)(CORALNPU_BASE_ADDR + s->paddr + j));
			}
		}
	}

	npu_write32(CORALNPU_PC_START, NOEXT_NPU_ENTRY_POINT);
	npu_write32(CORALNPU_RESET_CTRL, 0u);
}

static int wait_for_value(uint32_t addr, uint32_t value, uint32_t timeout_ms)
{
	int64_t deadline = k_uptime_get() + timeout_ms;

	while (npu_read32(addr) != value) {
		if (k_uptime_get() >= deadline) {
			return -1;
		}
		k_busy_wait(1000u);
	}
	return 0;
}

static int npu_start(void)
{
	printk("Loading NPU firmware...\n");
	npu_load_firmware();

	if (wait_for_value(NPU_INIT_DONE, 1u, NPU_READY_TIMEOUT_MS) != 0) {
		printk("ERROR: timeout waiting for init_done\n");
		npu_print_log();
		return -1;
	}
	if (wait_for_value(NPU_RING_READY, 1u, NPU_READY_TIMEOUT_MS) != 0) {
		printk("ERROR: timeout waiting for ring_ready\n");
		npu_print_log();
		return -1;
	}
	return 0;
}

/* Same 32-bit packed MMIO copy and 512-sample burst size as the live app. */
static void copy_wav_to_npu(const struct wav_pcm *pcm, uint32_t source, uint32_t count,
			    uint32_t *wptr)
{
	uint32_t ring_base = CORALNPU_BASE_ADDR + NPU_RING_BUFFER;

	while (count != 0u) {
		uint32_t burst = count > NPU_COPY_BURST_SAMPLES ? NPU_COPY_BURST_SAMPLES : count;
		uint32_t i = 0u;

		while (i < burst) {
			uint32_t pos = (*wptr + i) % NPU_RING_BUFFER_SAMPLES;
			uint32_t addr = ring_base + pos * 2u;
			int16_t s0 = (int16_t)get_le16(pcm->data + (source + i) * 2u);

			if (i + 1u < burst && (pos & 1u) == 0u) {
				int16_t s1 = (int16_t)get_le16(pcm->data + (source + i + 1u) * 2u);
				uint32_t word = (uint16_t)s0 | ((uint32_t)(uint16_t)s1 << 16);

				sys_write32(word, (mem_addr_t)addr);
				i += 2u;
			} else {
				uint32_t aligned = addr & ~3u;
				uint32_t shift = (addr & 3u) * 8u;
				uint32_t word = sys_read32((mem_addr_t)aligned);

				word &= ~(0xffffu << shift);
				word |= (uint32_t)(uint16_t)s0 << shift;
				sys_write32(word, (mem_addr_t)aligned);
				i++;
			}
		}

		*wptr = (*wptr + burst) % NPU_RING_BUFFER_SAMPLES;
		npu_write32(NPU_RING_WRITE_PTR, *wptr);
		source += burst;
		count -= burst;
	}
}

static uint16_t confidence_permille(int8_t score)
{
	/* Classifier output is int8 Softmax: scale=1/256, zero point=-128. */
	uint32_t quantized_probability = (uint8_t)((int16_t)score + 128);

	return (uint16_t)((quantized_probability * 1000u + 128u) / 256u);
}

static void save_result(uint32_t window, uint32_t output_word)
{
	int8_t out[KWS_CLASS_COUNT] = {
		(int8_t)(output_word & 0xffu),
		(int8_t)((output_word >> 8) & 0xffu),
		(int8_t)((output_word >> 16) & 0xffu),
		(int8_t)((output_word >> 24) & 0xffu),
	};
	uint32_t prediction = 0u;

	for (uint32_t i = 1u; i < KWS_CLASS_COUNT; ++i) {
		if (out[i] > out[prediction]) {
			prediction = i;
		}
	}
	if (prediction == KWS_CLASS_YES && yes_result_count < ARRAY_SIZE(yes_results)) {
		yes_results[yes_result_count].window = window;
		yes_results[yes_result_count].confidence_permille =
			confidence_permille(out[KWS_CLASS_YES]);
		yes_result_count++;
	}
}

static int process_wav(const struct wav_pcm *pcm, uint32_t windows)
{
	uint32_t rptr = 0u;
	uint32_t wptr = 0u;
	uint32_t source = 0u;

	npu_write32(NPU_RING_READ_PTR, rptr);
	npu_write32(NPU_RING_WRITE_PTR, wptr);
	copy_wav_to_npu(pcm, source, MODEL_WINDOW_SAMPLES, &wptr);
	source += MODEL_WINDOW_SAMPLES;

	for (uint32_t window = 0u; window < windows; ++window) {
		npu_write32(NPU_RING_STATUS, RING_READY);
		if (wait_for_value(NPU_RING_STATUS, RING_DONE, NPU_INFERENCE_TIMEOUT_MS) != 0) {
			printk("ERROR: NPU timeout at window %u (status=%u)\n", window + 1u,
			       npu_read32(NPU_RING_STATUS));
			npu_print_log();
			return -1;
		}
		if ((int32_t)npu_read32(NPU_INFERENCE_STATUS) != 0) {
			printk("ERROR: NPU inference failed at window %u (status=%d)\n",
			       window + 1u, (int32_t)npu_read32(NPU_INFERENCE_STATUS));
			npu_print_log();
			return -1;
		}

		save_result(window, npu_read32(NPU_INFERENCE_OUTPUT));
		if (window + 1u == windows) {
			break;
		}

		rptr = (rptr + MODEL_HOP_SAMPLES) % NPU_RING_BUFFER_SAMPLES;
		npu_write32(NPU_RING_READ_PTR, rptr);
		copy_wav_to_npu(pcm, source, MODEL_HOP_SAMPLES, &wptr);
		source += MODEL_HOP_SAMPLES;

		while (npu_read32(NPU_RING_STATUS) == RING_BUSY) {
			k_busy_wait(100u);
		}
	}
	return 0;
}

static void print_summary(const struct wav_pcm *pcm, uint32_t windows)
{
	uint32_t ignored =
		pcm->samples - (MODEL_WINDOW_SAMPLES + (windows - 1u) * MODEL_HOP_SAMPLES);

	printk("\n=== WAV KWS RESULT ===\n");
	printk("audio=%s samples=%u duration_ms=%u\n", KWS_WAV_NAME, pcm->samples,
	       pcm->samples * 1000u / MODEL_SAMPLE_RATE);
	printk("window_samples=%u hop_samples=%u total_windows=%u "
	       "ignored_tail_samples=%u\n",
	       MODEL_WINDOW_SAMPLES, MODEL_HOP_SAMPLES, windows, ignored);
	printk("yes_windows=%u\n", yes_result_count);

	for (uint32_t i = 0u; i < yes_result_count; ++i) {
		uint32_t window = yes_results[i].window;
		uint32_t start_ms = window * MODEL_HOP_SAMPLES * 1000u / MODEL_SAMPLE_RATE;
		uint32_t end_ms = start_ms + MODEL_WINDOW_SAMPLES * 1000u / MODEL_SAMPLE_RATE;
		uint16_t confidence = yes_results[i].confidence_permille;

		printk("window=%u start_ms=%u end_ms=%u yes_confidence=%u.%u%%\n", window + 1u,
		       start_ms, end_ms, confidence / 10u, confidence % 10u);
	}
	printk("=== END RESULT ===\n");
}

int main(void)
{
	struct wav_pcm pcm;
	uint32_t windows;

	printk("=== Coral NPU WAV KWS ===\n");
	if (parse_wav(&pcm) != 0) {
		return -1;
	}
	if (pcm.samples < MODEL_WINDOW_SAMPLES) {
		printk("ERROR: WAV has %u samples; at least %u are required\n", pcm.samples,
		       MODEL_WINDOW_SAMPLES);
		return -1;
	}

	windows = 1u + (pcm.samples - MODEL_WINDOW_SAMPLES) / MODEL_HOP_SAMPLES;
	printk("Selected %s: %u samples, processing %u windows...\n", KWS_WAV_NAME, pcm.samples,
	       windows);

	if (npu_start() != 0 || process_wav(&pcm, windows) != 0) {
		return -1;
	}
	print_summary(&pcm, windows);
	return 0;
}
