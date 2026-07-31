/*
 * Copyright (c) 2026 lowRISC contributors.
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef REG_ACCESS_H_
#define REG_ACCESS_H_

#include <stdint.h>
#include <string.h>

#if defined(CFG_EMB)
#include "co_utils.h"
#include "em_map.h"
#endif

#ifdef EM_BASE_ADDR
#undef EM_BASE_ADDR
#endif

#include "ceva_port.h"

extern uintptr_t EM_BASE_ADDR;
extern uintptr_t REG_BTDM_BASE_ADDR;

#if defined(CONFIG_BT_CTLR_CEVA_BTDM_MMIO_TRACE)
#define CEVA_PORT_TRACE_ACCESS(op, raw, mapped, value, width) \
	ceva_port_trace_access((op), (uintptr_t)(raw), (uintptr_t)(mapped), \
			       (uint32_t)(value), (uint8_t)(width))
#else
#define CEVA_PORT_TRACE_ACCESS(op, raw, mapped, value, width) \
	do { \
		(void)(raw); \
		(void)(mapped); \
		(void)(value); \
		(void)(width); \
	} while (0)
#endif

static inline uintptr_t ceva_port_reg_addr(uintptr_t addr)
{
	uint32_t legacy = (uint32_t)addr;

	if ((legacy & 0xfff00000u) == 0x50000000u) {
		return EM_BASE_ADDR + (legacy & 0x0000ffffu);
	}

	if ((legacy & 0xfff00000u) == 0x50100000u) {
		return REG_BTDM_BASE_ADDR + 0x400u + (legacy & 0x0000ffffu);
	}

	if ((legacy & 0xfff00000u) == 0x50200000u) {
		return REG_BTDM_BASE_ADDR + 0x800u + (legacy & 0x0000ffffu);
	}

	if ((legacy & 0xfff00000u) == 0x50300000u) {
		return REG_BTDM_BASE_ADDR + (legacy & 0x0000ffffu);
	}

	return addr;
}

static inline int ceva_port_reg_is_radiocntl0(uintptr_t addr)
{
	uint32_t legacy = (uint32_t)addr;

	return ((legacy & 0xfff00000u) == 0x50100000u ||
		(legacy & 0xfff00000u) == 0x50200000u ||
		(legacy & 0xfff00000u) == 0x50300000u) &&
		((legacy & 0x0000ffffu) == 0x70u);
}

static inline uint32_t ceva_port_reg_rd(uintptr_t addr)
{
	uintptr_t mapped = ceva_port_reg_addr(addr);
	uint32_t value = *(volatile uint32_t *)mapped;

	if (ceva_port_reg_is_radiocntl0(addr)) {
		value |= 0x2u;
	}

	CEVA_PORT_TRACE_ACCESS("R32", addr, mapped, value, 4);
	return value;
}

static inline void ceva_port_reg_wr(uintptr_t addr, uint32_t value)
{
	uintptr_t mapped = ceva_port_reg_addr(addr);

	if (ceva_port_reg_is_radiocntl0(addr)) {
		value |= 0x2u;
	}

	CEVA_PORT_TRACE_ACCESS("W32", addr, mapped, value, 4);
	*(volatile uint32_t *)mapped = value;
}

static inline uint16_t ceva_port_em_rd16(uintptr_t addr)
{
	uintptr_t mapped = ceva_port_reg_addr(addr);
	uint16_t value = *(volatile uint16_t *)mapped;

	CEVA_PORT_TRACE_ACCESS("R16", addr, mapped, value, 2);
	return value;
}

static inline void ceva_port_em_wr16(uintptr_t addr, uint16_t value)
{
	uintptr_t mapped = ceva_port_reg_addr(addr);

	CEVA_PORT_TRACE_ACCESS("W16", addr, mapped, value, 2);
	*(volatile uint16_t *)mapped = value;
}

static inline uint8_t ceva_port_em_rd8(uintptr_t addr)
{
	uintptr_t mapped = ceva_port_reg_addr(addr);
	uint8_t value = *(volatile uint8_t *)mapped;

	CEVA_PORT_TRACE_ACCESS("R8", addr, mapped, value, 1);
	return value;
}

static inline void ceva_port_em_wr8(uintptr_t addr, uint8_t value)
{
	uintptr_t mapped = ceva_port_reg_addr(addr);

	CEVA_PORT_TRACE_ACCESS("W8", addr, mapped, value, 1);
	*(volatile uint8_t *)mapped = value;
}

#define REG_PL_RD(addr)              (*(volatile uint32_t *)(addr))
#define REG_PL_WR(addr, value)       (*(volatile uint32_t *)(addr)) = (value)

#define REG_IP_RD(addr)              ceva_port_reg_rd((uintptr_t)(addr))
#define REG_IP_WR(addr, value)       ceva_port_reg_wr((uintptr_t)(addr), (uint32_t)(value))

#define REG_BLE_RD(addr)             ceva_port_reg_rd((uintptr_t)(addr))
#define REG_BLE_WR(addr, value)      ceva_port_reg_wr((uintptr_t)(addr), (uint32_t)(value))

#define REG_BT_RD(addr)              ceva_port_reg_rd((uintptr_t)(addr))
#define REG_BT_WR(addr, value)       ceva_port_reg_wr((uintptr_t)(addr), (uint32_t)(value))

#define EM_BLE_RD(addr)              ceva_port_em_rd16((uintptr_t)(addr))
#define EM_BLE_WR(addr, value)       ceva_port_em_wr16((uintptr_t)(addr), (uint16_t)(value))

#define EM_BT_RD(addr)               ceva_port_em_rd16((uintptr_t)(addr))
#define EM_BT_WR(addr, value)        ceva_port_em_wr16((uintptr_t)(addr), (uint16_t)(value))

#define EM_RD(addr)                  ceva_port_em_rd16((uintptr_t)(addr))
#define EM_WR(addr, value)           ceva_port_em_wr16((uintptr_t)(addr), (uint16_t)(value))

#define REG_ACC_RD(addr)             (0u)
#define REG_ACC_WR(addr, value)      do { (void)(addr); (void)(value); } while (0)
#define REG_RTC_RD(addr)             (0u)
#define REG_RTC_WR(addr, value)      do { (void)(addr); (void)(value); } while (0)

#if defined(CFG_EMB)
static inline void em_rd(void *sys_addr, uint16_t em_addr, uint16_t len)
{
	uintptr_t mapped = EM_BASE_ADDR + em_addr;
	CEVA_PORT_TRACE_ACCESS("EMRD", em_addr, mapped, len, len);
	memcpy(sys_addr, (void *)mapped, len);
}

static inline void em_wr(void const *sys_addr, uint16_t em_addr, uint16_t len)
{
	uintptr_t mapped = EM_BASE_ADDR + em_addr;
	CEVA_PORT_TRACE_ACCESS("EMWR", em_addr, mapped, len, len);
	memcpy((void *)mapped, sys_addr, len);
}

static inline void em_cpy(uint16_t dst_em_addr, uint16_t src_em_addr, uint16_t len)
{
	uintptr_t dst = EM_BASE_ADDR + dst_em_addr;
	uintptr_t src = EM_BASE_ADDR + src_em_addr;
	CEVA_PORT_TRACE_ACCESS("EMCPY", dst_em_addr, dst, len, len);
	memcpy((void *)dst, (void *)src, len);
}

static inline void em_set(int value, uint16_t em_addr, uint16_t len)
{
	uintptr_t mapped = EM_BASE_ADDR + em_addr;
	CEVA_PORT_TRACE_ACCESS("EMSET", em_addr, mapped, value, len);
	memset((void *)mapped, value, len);
}

static inline uint32_t em_rd24p(uint16_t em_addr)
{
	uintptr_t mapped = EM_BASE_ADDR + em_addr;
	uint32_t value = co_read24p((void *)mapped);
	CEVA_PORT_TRACE_ACCESS("R24", em_addr, mapped, value, 3);
	return value;
}

static inline void em_wr24p(uint16_t em_addr, uint32_t value)
{
	uintptr_t mapped = EM_BASE_ADDR + em_addr;
	CEVA_PORT_TRACE_ACCESS("W24", em_addr, mapped, value, 3);
	co_write24p((void *)mapped, value);
}

static inline uint32_t em_rd32p(uint16_t em_addr)
{
	uintptr_t mapped = EM_BASE_ADDR + em_addr;
	uint32_t value = co_read32p((void *)mapped);
	CEVA_PORT_TRACE_ACCESS("R32", em_addr, mapped, value, 4);
	return value;
}

static inline void em_wr32p(uint16_t em_addr, uint32_t value)
{
	uintptr_t mapped = EM_BASE_ADDR + em_addr;
	CEVA_PORT_TRACE_ACCESS("W32", em_addr, mapped, value, 4);
	co_write32p((void *)mapped, value);
}

static inline uint16_t em_rd16p(uint16_t em_addr)
{
	uintptr_t mapped = EM_BASE_ADDR + em_addr;
	uint16_t value = co_read16p((void *)mapped);
	CEVA_PORT_TRACE_ACCESS("R16", em_addr, mapped, value, 2);
	return value;
}

static inline void em_wr16p(uint16_t em_addr, uint16_t value)
{
	uintptr_t mapped = EM_BASE_ADDR + em_addr;
	CEVA_PORT_TRACE_ACCESS("W16", em_addr, mapped, value, 2);
	co_write16p((void *)mapped, value);
}

static inline uint16_t em_rd8p(uint16_t em_addr)
{
	return ceva_port_em_rd8(EM_BASE_ADDR + em_addr);
}

static inline void em_wr8p(uint16_t em_addr, uint8_t value)
{
	ceva_port_em_wr8(EM_BASE_ADDR + em_addr, value);
}
#endif

#endif /* REG_ACCESS_H_ */
