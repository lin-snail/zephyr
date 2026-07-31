/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <string.h>
#include <stddef.h>
#include <stdint.h>

LOG_MODULE_DECLARE(ceva_btdm, CONFIG_BT_CTLR_CEVA_BTDM_LOG_LEVEL);

#define FLASH_OK 0
#define FLASH_ERR 1

#define FLASH_TYPE_NUMONYX_M25P128 3

#define RF_FLASH_BTIPT_PROG_MEM 0x00D00000u
#define RF_FLASH_BTIPT_DATA_MEM 0x00D40000u

#ifdef CEVA_BTDM_HAS_BTIPT_BLOB
extern const uint8_t ceva_btipt_prog_flash[];
extern const size_t ceva_btipt_prog_flash_len;
extern const uint8_t ceva_btipt_data_flash[];
extern const size_t ceva_btipt_data_flash_len;
#endif

struct ceva_flash_region {
	uint32_t base;
	const uint8_t *data;
	size_t size;
	const char *name;
};

static void flash_done(void (*callback)(void))
{
	if (callback != NULL) {
		callback();
	}
}

static uint8_t flash_copy_from_region(const struct ceva_flash_region *region,
					      uint32_t offset, uint32_t length,
					      uint8_t *buffer)
{
	uint32_t relative_offset;

	if (buffer == NULL && length != 0U) {
		return FLASH_ERR;
	}
	if (length == 0U) {
		return FLASH_OK;
	}

	if (offset < region->base) {
		return FLASH_ERR;
	}

	relative_offset = offset - region->base;
	if (relative_offset > region->size || length > region->size - relative_offset) {
		LOG_ERR("BTIPT %s flash read out of range: offset=0x%x length=%u size=%zu",
			region->name, offset, length, region->size);
		return FLASH_ERR;
	}

	memcpy(buffer, &region->data[relative_offset], length);
	return FLASH_OK;
}

void flash_init(void)
{
}

uint8_t flash_identify(uint8_t *id, void (*callback)(void))
{
	if (id != NULL) {
		*id = FLASH_TYPE_NUMONYX_M25P128;
	}
	flash_done(callback);
	return FLASH_OK;
}

uint8_t flash_erase(uint8_t flash_type, uint32_t offset, uint32_t size,
		    void (*callback)(void))
{
	ARG_UNUSED(flash_type);
	ARG_UNUSED(offset);
	ARG_UNUSED(size);
	flash_done(callback);
	LOG_WRN("BTIPT RF parameter flash is read-only in the Zephyr port");
	return FLASH_ERR;
}

uint8_t flash_write(uint8_t flash_type, uint32_t offset, uint32_t length,
		    uint8_t *buffer, void (*callback)(void))
{
	ARG_UNUSED(flash_type);
	ARG_UNUSED(offset);
	ARG_UNUSED(length);
	ARG_UNUSED(buffer);
	flash_done(callback);
	LOG_WRN("BTIPT RF parameter flash is read-only in the Zephyr port");
	return FLASH_ERR;
}

uint8_t flash_read(uint8_t flash_type, uint32_t offset, uint32_t length,
		   uint8_t *buffer, void (*callback)(void))
{
	ARG_UNUSED(flash_type);

#ifdef CEVA_BTDM_HAS_BTIPT_BLOB
	const struct ceva_flash_region regions[] = {
		{
			.base = RF_FLASH_BTIPT_PROG_MEM,
			.data = ceva_btipt_prog_flash,
			.size = ceva_btipt_prog_flash_len,
			.name = "program",
		},
		{
			.base = RF_FLASH_BTIPT_DATA_MEM,
			.data = ceva_btipt_data_flash,
			.size = ceva_btipt_data_flash_len,
			.name = "data",
		},
	};

	for (size_t index = 0; index < ARRAY_SIZE(regions); index++) {
		uint32_t start = regions[index].base;

		if (offset >= start && (offset - start) < regions[index].size) {
			uint8_t status = flash_copy_from_region(&regions[index], offset, length, buffer);

			flash_done(callback);
			return status;
		}
	}
#else
	/* TODO(toto): provide the BTIPT RF image source through CMake for non-porting builds. */
#endif

	flash_done(callback);
	LOG_ERR("unsupported CEVA flash read: offset=0x%x length=%u", offset, length);
	return FLASH_ERR;
}
