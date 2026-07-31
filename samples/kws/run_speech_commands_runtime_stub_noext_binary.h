// Copyright lowRISC contributors (OpenTitan project).
// Licensed under the Apache License, Version 2.0, see LICENSE for details.
// SPDX-License-Identifier: Apache-2.0
//
// CoralNPU firmware image (ITCM code only, trailing zeros stripped).
// Generated from: run_speech_commands_runtime_stub_noext_binary.vmem
#ifndef SAMPLES_CYK_ADD_RUN_SPEECH_COMMANDS_RUNTIME_STUB_NOEXT_BINARY_H_
#define SAMPLES_CYK_ADD_RUN_SPEECH_COMMANDS_RUNTIME_STUB_NOEXT_BINARY_H_

#include <stdint.h>
#include <stddef.h>

//struct noext_npu_load_segment {
//  uint32_t paddr;
//  uint32_t filesz;
//  uint32_t memsz;
//  const uint8_t *data;
//};
//
//static const struct noext_npu_load_segment noext_npu_load_segments[2u] = {
//  {0x00000000u, 234564u, 234564u, noext_npu_segment_0_data},
//  {0x00100000u, 16384u, 524288u, noext_npu_segment_1_data},
//};

#define RUN_SPEECH_COMMANDS_RUNTIME_STUB_NOEXT_FW_WORDS (216u)
#define NOEXT_NPU_ENTRY_POINT 0x00000000u
#define NOEXT_NPU_LOAD_SEGMENT_COUNT 2u
static const uint32_t noext_npu_entry_point = 0x00000000u;

#define NOEXT_NPU_INFERENCE_INPUT_ADDR 0x00100120u
#define NOEXT_NPU_INFERENCE_INPUT_SIZE 15996u
static const uint32_t noext_npu_inference_input_addr = 0x00100120u;
static const uint32_t noext_npu_inference_input_size = 15996u;
#define NOEXT_NPU_INFERENCE_OUTPUT_ADDR 0x001000f0u
#define NOEXT_NPU_INFERENCE_OUTPUT_SIZE 35u
static const uint32_t noext_npu_inference_output_addr = 0x001000f0u;
static const uint32_t noext_npu_inference_output_size = 35u;
#define NOEXT_NPU_INFERENCE_STATUS_ADDR 0x00100114u
#define NOEXT_NPU_INFERENCE_STATUS_SIZE 4u
static const uint32_t noext_npu_inference_status_addr = 0x00100114u;
static const uint32_t noext_npu_inference_status_size = 4u;
#define NOEXT_NPU_TOHOST_ADDR 0x00100000u
#define NOEXT_NPU_TOHOST_SIZE 8u
static const uint32_t noext_npu_tohost_addr = 0x00100000u;
static const uint32_t noext_npu_tohost_size = 8u;
#define NOEXT_NPU_FROMHOST_ADDR 0x00100080u
#define NOEXT_NPU_FROMHOST_SIZE 8u
static const uint32_t noext_npu_fromhost_addr = 0x00100080u;
static const uint32_t noext_npu_fromhost_size = 8u;
#define NOEXT_NPU_TOHOST_READY_ADDR 0x00100040u
#define NOEXT_NPU_TOHOST_READY_SIZE 8u
static const uint32_t noext_npu_tohost_ready_addr = 0x00100040u;
static const uint32_t noext_npu_tohost_ready_size = 8u;
#define NOEXT_NPU_FROMHOST_READY_ADDR 0x001000c0u
#define NOEXT_NPU_FROMHOST_READY_SIZE 8u
static const uint32_t noext_npu_fromhost_ready_addr = 0x001000c0u;
static const uint32_t noext_npu_fromhost_ready_size = 8u;
static const uint32_t run_speech_commands_runtime_stub_noext_binary_fw[RUN_SPEECH_COMMANDS_RUNTIME_STUB_NOEXT_FW_WORDS] = {
  0xb0205073u, 0xb8205073u, 0xb0202573u, 0xb82025f3u, 
  0x00180117u, 0xff010113u, 0x00101197u, 0x8b818193u, 
  0x00000213u, 0x00000313u, 0x00000393u, 0x00000413u, 
  0x00000493u, 0x00000593u, 0x00000613u, 0x00000693u, 
  0x00000713u, 0x00000793u, 0x00000813u, 0x00000893u, 
  0x00000913u, 0x00000993u, 0x00000a13u, 0x00000a93u, 
  0x00000b13u, 0x00000b93u, 0x00000c13u, 0x00000c93u, 
  0x00000d13u, 0x00000d93u, 0x00000e13u, 0x00000e93u, 
  0x00000f13u, 0x00000f93u, 0x81018513u, 0x00100597u, 
  0x05858593u, 0x25c000efu, 0x36000413u, 0x36000493u, 
  0x00947a63u, 0x00042283u, 0x000280e7u, 0x00440413u, 
  0xfe946ae3u, 0x00000297u, 0x0f428293u, 0x30529073u, 
  0x000062b7u, 0x60028293u, 0x3002a073u, 0x00100297u, 
  0x00c28293u, 0x0badd537u, 0x00d50513u, 0x00a2a023u, 
  0x00000513u, 0x00000593u, 0x00000097u, 0x05c08093u, 
  0x000080e7u, 0x00050913u, 0x0b8000efu, 0x36000413u, 
  0x36000493u, 0x00940a63u, 0xffc48493u, 0x0004a283u, 
  0x000280e7u, 0xfe941ae3u, 0x00090513u, 0x00100297u, 
  0xfbc28293u, 0x00a2a023u, 0x00050663u, 0x00100073u, 
  0x0100006fu, 0xb0202573u, 0xb82025f3u, 0x08000073u, 
  0x0000006fu, 0x00100797u, 0xf8c78793u, 0xfff00713u, 
  0x00e7a023u, 0x00100713u, 0x00e7a223u, 0x0047a683u, 
  0x00101737u, 0x00d72023u, 0x0047a603u, 0x10060693u, 
  0x00060793u, 0x00178793u, 0x00f72023u, 0xfef69ce3u, 
  0x10160613u, 0x00100797u, 0xf4c78793u, 0x00c7a223u, 
  0x0047a683u, 0x00101737u, 0x00d72023u, 0x0007a023u, 
  0x00000513u, 0x00008067u, 0x00100073u, 0x0000006fu, 
  0x00050593u, 0x00000513u, 0x0040006fu, 0xfd010113u, 
  0x01512a23u, 0x01612823u, 0x01712623u, 0x01912223u, 
  0x02112623u, 0x02812423u, 0x02912223u, 0x03212023u, 
  0x01312e23u, 0x01412c23u, 0x01812423u, 0x00050c93u, 
  0x00058b13u, 0x00100a97u, 0xeeca8a93u, 0x00100b93u, 
  0x000aa483u, 0x02048063u, 0x0044a403u, 0x0884a983u, 
  0xfff40913u, 0x00241413u, 0x00898a33u, 0x00848433u, 
  0x02095c63u, 0x02c12083u, 0x02812403u, 0x02412483u, 
  0x02012903u, 0x01c12983u, 0x01812a03u, 0x01412a83u, 
  0x01012b03u, 0x00c12b83u, 0x00812c03u, 0x00412c83u, 
  0x03010113u, 0x00008067u, 0x020b0063u, 0x00099a63u, 
  0xfff90913u, 0xffca0a13u, 0xffc40413u, 0xfb5ff06fu, 
  0x07ca2783u, 0xff6796e3u, 0x0044a703u, 0x00442783u, 
  0xfff70713u, 0x03271e63u, 0x0124a223u, 0xfc078ae3u, 
  0x0044ac03u, 0x00098a63u, 0x1009a683u, 0x012b9733u, 
  0x00d776b3u, 0x02069263u, 0x000780e7u, 0x0044a783u, 
  0xf58798e3u, 0x000aa783u, 0xfaf484e3u, 0xf45ff06fu, 
  0x00042223u, 0xfc9ff06fu, 0x1049a683u, 0xffca2583u, 
  0x00d77733u, 0x00071863u, 0x000c8513u, 0x000780e7u, 
  0xfcdff06fu, 0x00058513u, 0x000780e7u, 0xfc1ff06fu, 
  0x02b57063u, 0x00b562b3u, 0x0032f293u, 0x00029e63u, 
  0x00052023u, 0x00450513u, 0xfeb56ce3u, 0x00008067u, 
  0x00b51463u, 0x00008067u, 0x00100073u, 0x02b57c63u, 
  0x00b562b3u, 0x00c2e2b3u, 0x0032f293u, 0x02029863u, 
  0x40c502b3u, 0x40a58333u, 0x0262e263u, 0x00062283u, 
  0x00460613u, 0x00552023u, 0x00450513u, 0xfeb568e3u, 
  0x00008067u, 0x00b51463u, 0x00008067u, 0x00100073u
};

/* Compatibility aliases for add_highmem.c */
#define CORALNPU_FW_WORDS RUN_SPEECH_COMMANDS_RUNTIME_STUB_NOEXT_FW_WORDS
#define coralnpu_fw       run_speech_commands_runtime_stub_noext_binary_fw

#endif  // SAMPLES_CYK_ADD_RUN_SPEECH_COMMANDS_RUNTIME_STUB_NOEXT_BINARY_H_
