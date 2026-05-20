// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU accumulator firmware (RV32IMF, ITCM-only).
//
// Firmware behaviour:
//   On reset release, starts from 0.0f and performs five fadd.s operations
//   with +1.0f.  Each step result is written to DTCM output[step] at
//   0x10040 + 4 * step.  A done magic is written to DTCM 0x10060, then
//   the firmware stays in an ITCM-only loop.

#ifndef OPENTITAN_SW_DEVICE_TESTS_CORALNPU_FW_DATA_H_
#define OPENTITAN_SW_DEVICE_TESTS_CORALNPU_FW_DATA_H_

#include <stdint.h>
#include <stddef.h>

#define CORALNPU_FW_WORDS (28u)

static const uint32_t coralnpu_fw[CORALNPU_FW_WORDS] = {
  0xb0205073u, 0xb8205073u, 0x000062b7u, 0x60028293u,
  0x3002a073u, 0x000102b7u, 0x00010337u, 0x02030313u,
  0x000103b7u, 0x04038393u, 0x3f800e37u, 0x0002a023u,
  0x01c32023u, 0x0002a007u, 0x00032087u, 0x00500e93u,
  0x00107053u, 0x0003a027u, 0x0002a027u, 0x00438393u,
  0xfffe8e93u, 0xfe0e96e3u, 0x0baddf37u, 0x00df0f13u,
  0x00010fb7u, 0x060f8f93u, 0x01efa023u, 0x0000006fu,
};

#endif  // OPENTITAN_SW_DEVICE_TESTS_CORALNPU_FW_DATA_H_
