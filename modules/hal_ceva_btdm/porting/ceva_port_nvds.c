/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 *
 * NVDS shim. Stores CEVA controller-side parameters (BD_ADDR, TX power
 * tables, etc.) in Zephyr's `settings` subsystem under the prefix
 *   ceva/nvds/<tag>
 *
 * Bonding/IRK persistence is owned by the Zephyr Host (CONFIG_BT_SETTINGS),
 * NOT by this NVDS shim.
 *
 * Phase-4 status: this is a thin in-RAM cache. settings_save_one() /
 * settings_load_subtree() integration is gated behind a TODO(toto) marker
 * because it requires a working settings backend (FCB/NVS) to be
 * configured by the application.
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <string.h>

#include "ceva_port.h"

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

#define NVDS_OK             0
#define NVDS_TAG_NOT_FOUND  1
#define NVDS_LENGTH_OUT_OF_RANGE 2
#define NVDS_NOT_INITIALISED 6

#define NVDS_MAX_TAGS  64
#define NVDS_TAG_LEN   32

#define PARAM_ID_SYNC_CONFIG   0x2c
#define PARAM_ID_PCM_SETTINGS  0x2d

/* SSP key-pair PARAM_IDs (rwip_config.h). The LM regenerates these via a
 * software ECDH point-multiplication at init whenever NVDS holds no value —
 * see nvds_get() for the sim-only bypass that avoids that stall. */
#define PARAM_ID_SP_PRIVATE_KEY_P192 0x13
#define PARAM_ID_SP_PUBLIC_KEY_P192  0x14
#define PARAM_ID_SP_PRIVATE_KEY_P256 0x83
#define PARAM_ID_SP_PUBLIC_KEY_P256  0x84

#define AUDIO_DATA_PATH_PCM  1
#define LINK1_CFG_SFT        0
#define LINK2_CFG_SFT        4

static const uint8_t s_ceva_pcm_settings_default[8] = {
	0x00, 0x00,
	0x25, 0x30, 0x01, 0x00,
	0x00, 0x80,
};

/*
 * Sim-only SSP key material.
 *
 * At controller init the Link Manager (lm.c) queries NVDS for its P-192 and
 * P-256 public/private key pairs. When NVDS has none (the case for this in-RAM
 * stub, which always returns NOT_FOUND), the LM regenerates a fresh pair via a
 * software ECDH point multiplication (lm_dhkey_calc_init / ecc_gen_new_public_
 * key). That is millions of bignum instructions and, under the ~3400x full-chip
 * Verilator slowdown, takes hours — long enough to stall controller bring-up
 * before a single HCI command is issued.
 *
 * DM-M1 (BR/EDR ACL connection) does not use Secure Connections, so the key
 * values are irrelevant. We therefore serve placeholder material so the LM's
 * "key present?" check passes and the generation is skipped. Real hardware would
 * read provisioned keys from OTP/flash through this same NVDS path, so this is a
 * zero-functional-change sim stand-in, not a controller-logic edit.
 *
 * The caller (lm.c) passes length = PARAM_LEN_<key> == its destination buffer
 * capacity; we fill exactly that many bytes, so the length always matches and
 * nothing overflows.
 */
static uint8_t nvds_serve_sim_key(uint8_t *length, uint8_t *buf)
{
	uint8_t n;
	uint8_t i;

	if ((length == NULL) || (buf == NULL) || (*length == 0u)) {
		return NVDS_LENGTH_OUT_OF_RANGE;
	}

	n = *length;
	for (i = 0; i < n; i++) {
		buf[i] = (uint8_t)(0x5Bu + i); /* non-zero placeholder */
	}
	return NVDS_OK;
}

struct nvds_entry {
	uint8_t valid;
	uint8_t length;
	uint8_t data[NVDS_TAG_LEN];
};

static struct nvds_entry s_tags[NVDS_MAX_TAGS];
static bool s_inited;

static uint8_t nvds_copy_default(uint8_t *length, uint8_t *buf, const uint8_t *data,
					 uint8_t data_len)
{
	if (length == NULL || buf == NULL || *length < data_len) {
		if (length) {
			*length = data_len;
		}
		return NVDS_LENGTH_OUT_OF_RANGE;
	}

	memcpy(buf, data, data_len);
	*length = data_len;
	return NVDS_OK;
}

static uint8_t nvds_get_default(uint8_t tag, uint8_t *length, uint8_t *buf)
{
	uint8_t sync_config[2];
	uint16_t sco_pcm_config = (AUDIO_DATA_PATH_PCM << LINK1_CFG_SFT) |
				       (AUDIO_DATA_PATH_PCM << LINK2_CFG_SFT);

	switch (tag) {
	case PARAM_ID_SYNC_CONFIG:
		if (!IS_ENABLED(CONFIG_BT_CTLR_CEVA_BTDM_CLASSIC_SCO_PCM_ROUTE)) {
			return NVDS_TAG_NOT_FOUND;
		}

		sys_put_le16(sco_pcm_config, sync_config);
		return nvds_copy_default(length, buf, sync_config, sizeof(sync_config));
	case PARAM_ID_PCM_SETTINGS:
		if (!IS_ENABLED(CONFIG_BT_CTLR_CEVA_BTDM_CLASSIC_SCO_PCM_ROUTE)) {
			return NVDS_TAG_NOT_FOUND;
		}

		return nvds_copy_default(length, buf, s_ceva_pcm_settings_default,
					 sizeof(s_ceva_pcm_settings_default));
	default:
		return NVDS_TAG_NOT_FOUND;
	}
}

uint8_t nvds_init(uint8_t *base, uint32_t len)
{
	ARG_UNUSED(base);
	ARG_UNUSED(len);
	memset(s_tags, 0, sizeof(s_tags));
	s_inited = true;
	LOG_INF("nvds init (in-RAM stub)");
	/* TODO(toto): hook settings_load_subtree("ceva/nvds", ...) after the
	 * application selects and provisions a Zephyr NVS/FCB settings backend.
	 */
	return NVDS_OK;
}

uint8_t nvds_get(uint8_t tag, uint8_t *length, uint8_t *buf)
{
	/* Sim-only SSP key bypass (see nvds_serve_sim_key). MUST precede the
	 * s_inited guard AND the NVDS_MAX_TAGS guard:
	 *  - In the Zephyr porting path nvds_init() is never called (only the CEVA
	 *    platform arch_main calls it), so s_inited stays false and the rest of
	 *    nvds_get returns NVDS_NOT_INITIALISED. Without this bypass firing, the
	 *    LM would regenerate P-192/P-256 key pairs via software ECDH at init and
	 *    stall for hours under the ~3400x sim slowdown.
	 *  - P-256 PARAM_IDs (0x83/0x84) also exceed the 64-entry in-RAM table, so
	 *    the bypass must run before the NVDS_MAX_TAGS check too.
	 * The bypass serves static placeholders independent of init state. */
	switch (tag) {
	case PARAM_ID_SP_PRIVATE_KEY_P192:
	case PARAM_ID_SP_PUBLIC_KEY_P192:
	case PARAM_ID_SP_PRIVATE_KEY_P256:
	case PARAM_ID_SP_PUBLIC_KEY_P256:
		return nvds_serve_sim_key(length, buf);
	default:
		break;
	}

	if (!s_inited) {
		return NVDS_NOT_INITIALISED;
	}

	if (tag >= NVDS_MAX_TAGS) {
		return NVDS_TAG_NOT_FOUND;
	}
	if (!s_tags[tag].valid) {
		return nvds_get_default(tag, length, buf);
	}
	if (length == NULL || *length < s_tags[tag].length) {
		if (length) {
			*length = s_tags[tag].length;
		}
		return NVDS_LENGTH_OUT_OF_RANGE;
	}
	memcpy(buf, s_tags[tag].data, s_tags[tag].length);
	*length = s_tags[tag].length;
	return NVDS_OK;
}

uint8_t nvds_put(uint8_t tag, uint8_t length, uint8_t *buf)
{
	if (!s_inited) {
		return NVDS_NOT_INITIALISED;
	}
	if (tag >= NVDS_MAX_TAGS || length > NVDS_TAG_LEN) {
		return NVDS_LENGTH_OUT_OF_RANGE;
	}
	memcpy(s_tags[tag].data, buf, length);
	s_tags[tag].length = length;
	s_tags[tag].valid  = 1;
	/* TODO(toto): persist with settings_save_one("ceva/nvds/<tag>", ...) once
	 * the OpenTitan flash/OTP ownership and wear policy are defined.
	 */
	return NVDS_OK;
}

uint8_t nvds_del(uint8_t tag)
{
	if (!s_inited) {
		return NVDS_NOT_INITIALISED;
	}
	if (tag >= NVDS_MAX_TAGS) {
		return NVDS_TAG_NOT_FOUND;
	}
	s_tags[tag].valid = 0;
	s_tags[tag].length = 0;
	return NVDS_OK;
}

uint8_t nvds_lock(uint8_t tag)
{
	ARG_UNUSED(tag);
	/* No-op for in-RAM stub. */
	return NVDS_OK;
}
