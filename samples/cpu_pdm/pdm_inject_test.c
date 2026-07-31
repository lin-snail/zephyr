// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// PDM CPU injection test.
//
// Continuously feeds 16-bit PCM samples into INJ_DATA (TEST_MODE), polling
// STATUS.AF_FIFO_FULL and stopping as soon as the audio-frontend PCM buffer
// FIFO is full. The ping-pong packer (CTRL.PP_EN) is enabled so the injected
// LEFT-channel samples are also captured into the PP FIFOs. After stopping,
// the test inspects the air-mic RX FIFO (audio-frontend feature output) and
// the rx_overflow interrupt to determine whether any frames were dropped.
//
// Pipeline under test (TEST_MODE=1, EnableAudioFrontend=1):
//   CPU -> INJ_DATA -> pcm_left_mux -> audio_frontend (PCM FIFO[256] -> RFFT)
//                                            -> feature packer -> RX FIFO[64]
//                                  -> pp packer -> PP FIFO[96w x2]
//
// There is no injection FIFO: each INJ_DATA write produces a one-cycle qe
// strobe that marks a new valid sample and drives the branch point directly.
// The PCM FIFO full flag (STATUS.AF_FIFO_FULL, bit 25) is the stop condition.
// Dropped frames are reported via INTR_STATE.rx_overflow (sticky), which
// covers both af_pcm_overflow (PCM FIFO overflow) and RX-FIFO overflow.

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/sys_io.h>

#include "pdm_inject_test.h"
#include "noext_npu_firmware_manifest_11"

/* OpenTitan top_earlgrey PDM base address */
#define TOP_EARLGREY_PDM_BASE_ADDR  0x400F0000u

#define LOG_INFO(fmt, ...) printk(fmt "\n", ##__VA_ARGS__)
#define CHECK(cond, fmt, ...) do { \
    if (!(cond)) { \
        printk("CHECK FAILED: " fmt "\n", ##__VA_ARGS__); \
    } \
} while (0)

// ===========================================================================
// PDM register offsets
// ===========================================================================
enum {
  PDM_INTR_STATE_OFFSET  = 0x00,
  PDM_INTR_ENABLE_OFFSET = 0x04,
  PDM_CTRL_OFFSET        = 0x10,
  PDM_CFG_OFFSET         = 0x14,
  PDM_FIFO_CTRL_OFFSET   = 0x18,
  PDM_STATUS_OFFSET      = 0x1c,
  PDM_RDATA_OFFSET       = 0x20,
  PDM_PP_STATUS_OFFSET   = 0x28,
  PDM_FIFO0_RDATA_OFFSET = 0x2c,
  PDM_FIFO1_RDATA_OFFSET = 0x30,
  PDM_TEST_MODE_OFFSET   = 0x34,
  PDM_INJ_DATA_OFFSET    = 0x38,
};

// CTRL register fields
enum {
  PDM_CTRL_EN            = 1u << 0,
  PDM_CTRL_CLR_FIFO      = 1u << 1,
  PDM_CTRL_CH_SEL_STEREO = 2u << 2,   // LEFT channel live
  PDM_CTRL_OSR_64        = 0u << 4,
  PDM_CTRL_PP_EN         = 1u << 8,
  PDM_CTRL_FIFO0_CLR     = 1u << 9,
  PDM_CTRL_FIFO1_CLR     = 1u << 10,
};

// TEST_MODE register fields
enum {
  PDM_TEST_MODE_EN = 1u << 0,
};

// STATUS register fields
enum {
  PDM_STATUS_ACTIVE      = 1u << 0,
  PDM_STATUS_FIFO_EMPTY  = 1u << 1,
  PDM_STATUS_FIFO_FULL   = 1u << 2,
  PDM_STATUS_FIFO_LVL_S  = 4,          // bits 12:4
  PDM_STATUS_FIFO_LVL_M  = 0x1FF,
  PDM_STATUS_AF_FIFO_FULL = 1u << 25,  // audio-frontend PCM buffer FIFO full
};

// PP_STATUS register fields
enum {
  PDM_PP_FLAG0         = 1u << 0,
  PDM_PP_FLAG1         = 1u << 1,
  PDM_PP_ACTIVE_FIFO   = 1u << 2,
  PDM_PP_FIFO0_EMPTY   = 1u << 3,
  PDM_PP_FIFO0_LVL_S   = 7,            // bits 14:7
  PDM_PP_FIFO0_LVL_M   = 0xFF,
  PDM_PP_FIFO1_LVL_S   = 15,           // bits 22:15
  PDM_PP_FIFO1_LVL_M   = 0xFF,
};

// INTR_STATE register fields (bit order matches the interrupt_list)
enum {
  PDM_INTR_RX_THRESHOLD = 1u << 0,
  PDM_INTR_RX_OVERFLOW  = 1u << 1,     // PCM-FIFO overflow or RX-FIFO overflow
  PDM_INTR_RX_UNDERFLOW = 1u << 2,
  PDM_INTR_RX_FULL      = 1u << 3,
};


// ===========================================================================
// Helpers
// ===========================================================================

// Read the current air-mic RX FIFO depth from STATUS.
static inline uint32_t rx_fifo_level(uint32_t pdm_base) {
  uint32_t s = sys_read32(pdm_base + PDM_STATUS_OFFSET);
  return (s >> PDM_STATUS_FIFO_LVL_S) & PDM_STATUS_FIFO_LVL_M;
}

// Drain the air-mic RX FIFO: print every 32-bit word and count them.
// Each word packs 4 x int8 log-magnitude features (little-endian).
static uint32_t drain_rx_fifo(uint32_t pdm_base) {
  uint32_t words = 0;
  while (rx_fifo_level(pdm_base) != 0) {
    (void)sys_read32(pdm_base + PDM_RDATA_OFFSET);
    ++words;
  }
  return words;
}

// ===========================================================================
// Main test
// ===========================================================================
int main(void) {
  uint32_t pdm_base = TOP_EARLGREY_PDM_BASE_ADDR;

  // ---- 1. Configure PDM ----
  // CFG: CLK_DIV=7 (PDM clock ~1.5 MHz; unused in test mode but harmless),
  //      CIC_SHIFT=16, BONE_CIC_SHIFT=16 (both unused in test mode).
  sys_write32((7u) | (16u << 8) | (16u << 13), pdm_base + PDM_CFG_OFFSET);
  // FIFO thresholds (unused by this test but initialised for determinism).
  sys_write32((4u) | (4u << 8), pdm_base + PDM_FIFO_CTRL_OFFSET);

  // Clear RX + ping-pong FIFOs and clear all interrupt states.
  sys_write32(PDM_CTRL_CLR_FIFO | PDM_CTRL_FIFO0_CLR |
                          PDM_CTRL_FIFO1_CLR, pdm_base + PDM_CTRL_OFFSET);
  sys_write32(0xFFFFFFFFu, pdm_base + PDM_INTR_STATE_OFFSET);
  // Disable all interrupt enables: this test polls INTR_STATE directly.
  sys_write32(0u, pdm_base + PDM_INTR_ENABLE_OFFSET);

  // Enable TEST_MODE first so the LEFT-channel mux selects the INJ_DATA
  // register before the packer/frontend start clocking. Then enable PDM with
  // PP_EN. CTRL.EN is required because the audio-frontend PCM FIFO is held in
  // clear while the frontend enable is low (en_i follows pdm_en = CTRL.EN).
  sys_write32(PDM_TEST_MODE_EN, pdm_base + PDM_TEST_MODE_OFFSET);
  sys_write32(PDM_CTRL_EN | PDM_CTRL_CH_SEL_STEREO | PDM_CTRL_OSR_64 |
                          PDM_CTRL_PP_EN, pdm_base + PDM_CTRL_OFFSET);

  uint32_t ctrl = sys_read32(pdm_base + PDM_CTRL_OFFSET);
  uint32_t tm = sys_read32(pdm_base + PDM_TEST_MODE_OFFSET);
  CHECK(ctrl & PDM_CTRL_EN, "CTRL.EN not set (0x%08x)", ctrl);
  CHECK(ctrl & PDM_CTRL_PP_EN, "CTRL.PP_EN not set (0x%08x)", ctrl);
  CHECK(tm & PDM_TEST_MODE_EN, "TEST_MODE.EN not set (0x%08x)", tm);
  LOG_INFO("pdm_inj: enabled CTRL=0x%08x TEST_MODE=0x%08x", ctrl, tm);

  k_busy_wait(100);
  uint32_t status = sys_read32(pdm_base + PDM_STATUS_OFFSET);
  CHECK(status & PDM_STATUS_ACTIVE, "PDM not active (0x%08x)", status);

  // ---- 2. Continuously inject into INJ_DATA until PCM FIFO is full ----
  // Poll STATUS.AF_FIFO_FULL before every write and stop the moment it is
  // asserted. Also track whether any rx_overflow was observed during the run.
  uint32_t injected = 0;
  uint32_t full = 0;
  while (1) {
    status = sys_read32(pdm_base + PDM_STATUS_OFFSET);
    if(injected >= KWS_PCM_LENGTH) {
      injected=0;
    }
    if (status & PDM_STATUS_AF_FIFO_FULL) {
      continue;
    }
    // Write one 16-bit sample. Each write generates the qe strobe that marks
    // a new valid sample at the branch point (no FIFO, no backpressure).
    sys_write32((uint32_t)(uint16_t)kws_pcm[injected], pdm_base + PDM_INJ_DATA_OFFSET);
    ++injected;
    

    // STATUS.FIFO_FULL is a live (read-only) mirror of u_rx_fifo.full_o.
    // It is NOT sticky and NOT writable: the only way to clear it is to pop
    // words out of the RX FIFO via RDATA until the water level drops.
    if (sys_read32(pdm_base + PDM_STATUS_OFFSET) & PDM_STATUS_FIFO_FULL) {
      (void)drain_rx_fifo(pdm_base);   // 读出全部 word -> RX FIFO 排空 -> FIFO_FULL 自动回落
      full++;
      if(full >= 50) {
        LOG_INFO("%u", full);
        full=0;
      }
    }
  }

// LOG_INFO("pdm_inj: injected %u samples (stopped_on_full=%d, overflow_hits=%u)",
//          injected, (int)stopped_on_full, overflow_hits);
//
// // ---- 3. Wait for the audio-frontend pipeline to drain ----
// // Give the RFFT feature packer time to consume whatever remains in the PCM
// // FIFO and push the resulting feature words into the RX FIFO.
// k_busy_wait(2000);
//
// // ---- 4. Inspect RX FIFO (audio-frontend feature output) ----
// uint32_t intr_final = sys_read32(pdm_base + PDM_INTR_STATE_OFFSET);
// bool rx_overflow = (intr_final & PDM_INTR_RX_OVERFLOW) != 0;
// bool rx_full = (intr_final & PDM_INTR_RX_FULL) != 0;
// uint32_t rx_residual = rx_fifo_level(pdm_base);
// uint32_t rx_drained = drain_rx_fifo(pdm_base);
//
// LOG_INFO("pdm_inj: RX FIFO residual=%u drained=%u words", rx_residual,
//          rx_drained);
// LOG_INFO("pdm_inj: INTR_STATE=0x%08x rx_overflow=%d rx_full=%d", intr_final,
//          (int)rx_overflow, (int)rx_full);
//
// // ---- 5. Inspect PP FIFOs (raw LEFT-channel sample path) ----
// uint32_t pp = sys_read32(pdm_base + PDM_PP_STATUS_OFFSET);
// uint32_t pp0_lvl = (pp >> PDM_PP_FIFO0_LVL_S) & PDM_PP_FIFO0_LVL_M;
// uint32_t pp1_lvl = (pp >> PDM_PP_FIFO1_LVL_S) & PDM_PP_FIFO1_LVL_M;
// LOG_INFO("pdm_inj: PP_STATUS=0x%08x fifo0_lvl=%u fifo1_lvl=%u", pp, pp0_lvl,
//          pp1_lvl);
//
// // Drain PP FIFOs so we can count how many raw samples were captured.
// uint32_t pp_words = 0;
// while (((sys_read32(pdm_base + PDM_PP_STATUS_OFFSET) >> PDM_PP_FIFO0_LVL_S) &
//         PDM_PP_FIFO0_LVL_M) != 0) {
//   (void)sys_read32(pdm_base + PDM_FIFO0_RDATA_OFFSET);
//   ++pp_words;
// }
// while (((sys_read32(pdm_base + PDM_PP_STATUS_OFFSET) >> PDM_PP_FIFO1_LVL_S) &
//         PDM_PP_FIFO1_LVL_M) != 0) {
//   (void)sys_read32(pdm_base + PDM_FIFO1_RDATA_OFFSET);
//   ++pp_words;
// }
// LOG_INFO("pdm_inj: drained %u PP words (%u samples)", pp_words, pp_words * 2);
//
// // ---- 6. Verdict ----
// // rx_overflow is the authoritative "dropped frame" indicator: it covers both
// // af_pcm_overflow (a PCM sample was discarded because the PCM FIFO was full
// // when it arrived) and RX-FIFO overflow (a feature word was discarded).
// LOG_INFO("pdm_inj: injected=%u rx_overflow=%d -> %s", injected,
//          (int)rx_overflow, rx_overflow ? "FRAMES DROPPED" : "no drops");
//
// // ---- 7. Disable ----
// sys_write32(0u, pdm_base + PDM_TEST_MODE_OFFSET);
// sys_write32(0u, pdm_base + PDM_CTRL_OFFSET);
// k_busy_wait(100);
//
// // Fail only on actual data loss. Stopping on AF_FIFO_FULL without an
// // overflow is the expected, healthy outcome.
// CHECK(!rx_overflow,
//       "DATA LOSS: rx_overflow asserted during injection (INTR_STATE=0x%08x)",
//       intr_final);
//
// LOG_INFO("pdm_inj: PASS (injected %u samples, no RX drops)", injected);
// return true;
}
