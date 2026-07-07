#ifndef NPU_FIRMWARE_SYMBOLS_H_
#define NPU_FIRMWARE_SYMBOLS_H_
/*
 * Auto-generated from NPU firmware ELF. Do not edit manually.
 * Re-run extract_npu_symbols.sh to regenerate.
 */

#include <stddef.h>
#include <stdint.h>

#define NPU_SYM_npu_log                             0x001000f4u
#define NPU_SYM_npu_log_SIZE                        0x00000200u
#define NPU_SYM_npu_log_head                        0x001000f0u
#define NPU_SYM_npu_log_head_SIZE                   0x00000004u
#define NPU_SYM_init_done                           0x00100308u
#define NPU_SYM_init_done_SIZE                      0x00000004u
#define NPU_SYM_ring_ready                          0x00100304u
#define NPU_SYM_ring_ready_SIZE                     0x00000004u
#define NPU_SYM_ring_status                         0x00100300u
#define NPU_SYM_ring_status_SIZE                    0x00000004u
#define NPU_SYM_ring_read_ptr                       0x00100328u
#define NPU_SYM_ring_read_ptr_SIZE                  0x00000004u
#define NPU_SYM_ring_write_ptr                      0x0010032cu
#define NPU_SYM_ring_write_ptr_SIZE                 0x00000004u
#define NPU_SYM_ring_stride                         0x00100324u
#define NPU_SYM_ring_stride_SIZE                    0x00000004u
#define NPU_SYM_inference_status                    0x0010030cu
#define NPU_SYM_inference_status_SIZE               0x00000004u
#define NPU_SYM_inference_output                    0x00100320u
#define NPU_SYM_inference_output_SIZE               0x00000004u
#define NPU_SYM_inference_mode                      0x0010baf4u
#define NPU_SYM_inference_mode_SIZE                 0x00000004u
#define NPU_SYM_inference_command                   0x0010baf0u
#define NPU_SYM_inference_command_SIZE              0x00000004u
#define NPU_SYM_total_cycles                        0x00100318u
#define NPU_SYM_total_cycles_SIZE                   0x00000004u
#define NPU_SYM_preproc_cycles                      0x00100310u
#define NPU_SYM_preproc_cycles_SIZE                 0x00000004u
#define NPU_SYM_classify_cycles                     0x00100314u
#define NPU_SYM_classify_cycles_SIZE                0x00000004u
#define NPU_SYM_pcm_input                           0x00100330u
#define NPU_SYM_pcm_input_SIZE                      0x0000b7c0u
#define NPU_SYM_ring_buffer                         0x001163b0u
#define NPU_SYM_ring_buffer_SIZE                    0x0000a000u

#endif /* NPU_FIRMWARE_SYMBOLS_H_ */
