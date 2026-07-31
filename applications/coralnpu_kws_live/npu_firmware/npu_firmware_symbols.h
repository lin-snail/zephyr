#ifndef NPU_FIRMWARE_SYMBOLS_H_
#define NPU_FIRMWARE_SYMBOLS_H_
/*
 * Auto-generated from NPU firmware ELF. Do not edit manually.
 * Re-run extract_npu_symbols.sh to regenerate.
 */

#include <stddef.h>
#include <stdint.h>

#define NPU_SYM_init_done                           0x00100108u
#define NPU_SYM_init_done_SIZE                      0x00000004u
#define NPU_SYM_ring_ready                          0x001000f0u
#define NPU_SYM_ring_ready_SIZE                     0x00000004u
#define NPU_SYM_ring_status                         0x001000f4u
#define NPU_SYM_ring_status_SIZE                    0x00000004u
#define NPU_SYM_ring_read_ptr                       0x00100130u
#define NPU_SYM_ring_read_ptr_SIZE                  0x00000004u
#define NPU_SYM_ring_write_ptr                      0x00100134u
#define NPU_SYM_ring_write_ptr_SIZE                 0x00000004u
#define NPU_SYM_ring_stride                         0x0010012cu
#define NPU_SYM_ring_stride_SIZE                    0x00000004u
#define NPU_SYM_inference_status                    0x00100104u
#define NPU_SYM_inference_status_SIZE               0x00000004u
#define NPU_SYM_inference_output                    0x00100120u
#define NPU_SYM_inference_output_SIZE               0x00000004u
#define NPU_SYM_inference_mode                      0x00100100u
#define NPU_SYM_inference_mode_SIZE                 0x00000004u
#define NPU_SYM_inference_command                   0x0010010cu
#define NPU_SYM_inference_command_SIZE              0x00000004u
#define NPU_SYM_total_cycles                        0x00100128u
#define NPU_SYM_total_cycles_SIZE                   0x00000004u
#define NPU_SYM_preproc_cycles                      0x00100110u
#define NPU_SYM_preproc_cycles_SIZE                 0x00000004u
#define NPU_SYM_classify_cycles                     0x00100124u
#define NPU_SYM_classify_cycles_SIZE                0x00000004u
#define NPU_SYM_pcm_input                           0x00100140u
#define NPU_SYM_pcm_input_SIZE                      0x0000b7c0u
#define NPU_SYM_ring_buffer                         0x001161b0u
#define NPU_SYM_ring_buffer_SIZE                    0x0000a000u

#endif /* NPU_FIRMWARE_SYMBOLS_H_ */
