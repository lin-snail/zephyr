/**
 * Simplified NPU firmware: ring buffer mode only + TFLite inference + string log.
 * No mode 0/1/2 — only mode 3 (ring buffer streaming KWS).
 *
 * NPU→CPU log pipe: NPU writes strings to npu_log[] circular buffer.
 */

#include <cstdint>
#include <cstring>

#include "tensorflow/lite/core/c/common.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/micro_utils.h"
#include "tensorflow/lite/schema/schema_generated.h"
#include "tensorflow/lite/micro/system_setup.h"

extern "C" {

/* ── Log pipe ── */
#define NPU_LOG_SIZE 512
volatile char npu_log[NPU_LOG_SIZE] __attribute__((section(".data")));
volatile uint32_t npu_log_head __attribute__((section(".data"))) = 0;

/* ── Host-Device shared variables ── */
volatile int32_t inference_status __attribute__((section(".data"), used)) = -1;
volatile uint32_t init_done __attribute__((section(".data"), used)) = 0;
volatile uint32_t inference_mode __attribute__((section(".data"))) = 0;
volatile uint32_t inference_command __attribute__((section(".data"))) = 0;
volatile uint32_t preproc_cycles __attribute__((section(".data"))) = 0;
volatile uint32_t classify_cycles __attribute__((section(".data"))) = 0;
volatile uint32_t total_cycles __attribute__((section(".data"), used)) = 0;
alignas(16) int8_t inference_output[4] __attribute__((section(".data")));

/* PCM input (unused in ring mode, keep for address compat) */
alignas(16) int16_t pcm_input[480 * 49] __attribute__((section(".data")));

/* Ring buffer */
constexpr uint32_t kRingBufferSize = 20480;
alignas(16) int16_t ring_buffer[kRingBufferSize] __attribute__((section(".bss")));
volatile uint32_t ring_write_ptr __attribute__((section(".data"))) = 0;
volatile uint32_t ring_read_ptr __attribute__((section(".data"))) = 0;
volatile uint32_t ring_stride __attribute__((section(".data"))) = 0;
volatile uint32_t ring_status __attribute__((section(".data"))) = 0;
volatile uint32_t ring_ready __attribute__((section(".data"), used)) = 0;

/* Model data */
extern const unsigned char g_audio_preprocessor_model[];
extern const unsigned int g_audio_preprocessor_model_len;
extern const unsigned char g_micro_speech_model[];
extern const unsigned int g_micro_speech_model_len;

}  /* extern "C" */

/* ── Constants ── */
namespace {
constexpr int kAudioFrameSize = 480;
constexpr int kAudioStrideSize = 320;
constexpr int kFeatureSize = 40;
constexpr int kFeatureCount = 49;
constexpr int kFeatureElementCount = kFeatureSize * kFeatureCount;
constexpr int kCategoryCount = 4;

constexpr const char* kCategoryLabels[kCategoryCount] = {
    "silence", "unknown", "yes", "no",
};

using AudioPreprocessorOpResolver = tflite::MicroMutableOpResolver<18>;
using MicroSpeechOpResolver = tflite::MicroMutableOpResolver<4>;
}  /* namespace */

/* ── Volatile write helpers ── */

__attribute__((noinline, optimize("O0")))
static void npu_log_write(const char *msg) {
  uint32_t h = npu_log_head;
  while (*msg) {
    npu_log[h % NPU_LOG_SIZE] = *msg++;
    h++;
  }
  npu_log[h % NPU_LOG_SIZE] = '\n';
  h++;
  npu_log_head = h;
}

/* Use inline asm stores to prevent GCC from optimizing away volatile writes.
 * The compiler may strip even noinline+O0 functions if it thinks there's
 * no observable side effect. Inline asm with "memory" clobber is bulletproof.
 */
__attribute__((used, noinline))
static uint32_t npu_get_ring_status(void) {
  uint32_t val;
  asm volatile("lw %0, 0(%1)" : "=r"(val) : "r"(&ring_status) : "memory");
  return val;
}

__attribute__((used, noinline))
static void npu_set_ring_status(uint32_t val) {
  asm volatile("sw %0, 0(%1)" : : "r"(val), "r"(&ring_status) : "memory");
}

__attribute__((used, noinline))
static void npu_signal_ready(void) {
  uint32_t val = 1;
  asm volatile("sw %0, 0(%1)" : : "r"(val), "r"(&ring_ready) : "memory");
}

__attribute__((used, noinline))
static void npu_set_init_done(uint32_t val) {
  asm volatile("sw %0, 0(%1)" : : "r"(val), "r"(&init_done) : "memory");
}

__attribute__((used, noinline))
static void npu_set_inference_status(int32_t val) {
  asm volatile("sw %0, 0(%1)" : : "r"(val), "r"(&inference_status) : "memory");
}

__attribute__((used, noinline))
static void npu_set_preproc_cycles(uint32_t val) {
  asm volatile("sw %0, 0(%1)" : : "r"(val), "r"(&preproc_cycles) : "memory");
}

__attribute__((used, noinline))
static void npu_set_classify_cycles(uint32_t val) {
  asm volatile("sw %0, 0(%1)" : : "r"(val), "r"(&classify_cycles) : "memory");
}

__attribute__((used, noinline))
static void npu_set_total_cycles(uint32_t val) {
  asm volatile("sw %0, 0(%1)" : : "r"(val), "r"(&total_cycles) : "memory");
}

__attribute__((used, noinline))
static void npu_write_output(int idx, int8_t val) {
  uint32_t addr = (uint32_t)&inference_output[idx];
  asm volatile("sb %0, 0(%1)" : : "r"((uint32_t)(uint8_t)val), "r"(addr) : "memory");
}

/* ── Inference helpers ── */

TfLiteStatus RegisterAudioPreprocessorOps(AudioPreprocessorOpResolver& resolver) {
  TF_LITE_ENSURE_STATUS(resolver.AddReshape());
  TF_LITE_ENSURE_STATUS(resolver.AddCast());
  TF_LITE_ENSURE_STATUS(resolver.AddStridedSlice());
  TF_LITE_ENSURE_STATUS(resolver.AddConcatenation());
  TF_LITE_ENSURE_STATUS(resolver.AddMul());
  TF_LITE_ENSURE_STATUS(resolver.AddAdd());
  TF_LITE_ENSURE_STATUS(resolver.AddDiv());
  TF_LITE_ENSURE_STATUS(resolver.AddMinimum());
  TF_LITE_ENSURE_STATUS(resolver.AddMaximum());
  TF_LITE_ENSURE_STATUS(resolver.AddWindow());
  TF_LITE_ENSURE_STATUS(resolver.AddFftAutoScale());
  TF_LITE_ENSURE_STATUS(resolver.AddRfft());
  TF_LITE_ENSURE_STATUS(resolver.AddEnergy());
  TF_LITE_ENSURE_STATUS(resolver.AddFilterBank());
  TF_LITE_ENSURE_STATUS(resolver.AddFilterBankSquareRoot());
  TF_LITE_ENSURE_STATUS(resolver.AddFilterBankSpectralSubtraction());
  TF_LITE_ENSURE_STATUS(resolver.AddPCAN());
  TF_LITE_ENSURE_STATUS(resolver.AddFilterBankLog());
  return kTfLiteOk;
}

TfLiteStatus RegisterMicroSpeechOps(MicroSpeechOpResolver& resolver) {
  TF_LITE_ENSURE_STATUS(resolver.AddReshape());
  TF_LITE_ENSURE_STATUS(resolver.AddFullyConnected());
  TF_LITE_ENSURE_STATUS(resolver.AddDepthwiseConv2D());
  TF_LITE_ENSURE_STATUS(resolver.AddSoftmax());
  return kTfLiteOk;
}

int RunPreprocessorFrame(tflite::MicroInterpreter& interpreter,
                          int16_t* frame, int8_t* features_out) {
  TfLiteTensor* input = interpreter.input(0);
  if (input == nullptr || input->bytes != kAudioFrameSize * sizeof(int16_t)) {
    return -3;
  }
  memcpy(input->data.data, frame, kAudioFrameSize * sizeof(int16_t));
  if (interpreter.Invoke() != kTfLiteOk) {
    return -4;
  }
  TfLiteTensor* output = interpreter.output(0);
  if (output == nullptr || output->bytes != kFeatureSize) {
    return -5;
  }
  memcpy(features_out, output->data.data, kFeatureSize);
  return 0;
}

int RunClassifier(tflite::MicroInterpreter& interpreter,
                   int8_t* features, int8_t* output_out) {
  TfLiteTensor* input = interpreter.input(0);
  if (input == nullptr || input->bytes != kFeatureElementCount) {
    return -3;
  }
  memcpy(input->data.data, features, kFeatureElementCount);
  if (interpreter.Invoke() != kTfLiteOk) {
    return -4;
  }
  TfLiteTensor* output = interpreter.output(0);
  if (output == nullptr || output->bytes != kCategoryCount) {
    return -5;
  }
  memcpy(output_out, output->data.data, kCategoryCount);
  return 0;
}

void ring_read_frame(const int16_t* buf, uint32_t buf_size,
                     uint32_t start, int16_t* frame, uint32_t frame_size) {
  uint32_t first = buf_size - start;
  if (first >= frame_size) {
    memcpy(frame, buf + start, frame_size * sizeof(int16_t));
  } else {
    memcpy(frame, buf + start, first * sizeof(int16_t));
    memcpy(frame + first, buf, (frame_size - first) * sizeof(int16_t));
  }
}

/* ── Main ── */

/* Inline asm store macros to prevent GCC optimization.
 * Use memory clobber + volatile to prevent any reordering/removal.
 */
#define STORE_INFER_STATUS(val) do { \
  int32_t _v = (val); \
  asm volatile("sw %0, 0(%1)" : : "r"(_v), "r"(&inference_status) : "memory"); \
  asm volatile("" ::: "memory"); \
} while(0)

#define STORE_INIT_DONE(val) do { \
  uint32_t _v = (val); \
  asm volatile("sw %0, 0(%1)" : : "r"(_v), "r"(&init_done) : "memory"); \
  asm volatile("" ::: "memory"); \
} while(0)

#define STORE_TOTAL_CYCLES(val) do { \
  uint32_t _v = (val); \
  asm volatile("sw %0, 0(%1)" : : "r"(_v), "r"(&total_cycles) : "memory"); \
  asm volatile("" ::: "memory"); \
} while(0)

int main() {
  tflite::InitializeTarget();
  npu_log_write("[NPU] started, loading models...");

  /* Load models */
  const tflite::Model* preproc_model =
      tflite::GetModel(g_audio_preprocessor_model);
  const tflite::Model* speech_model =
      tflite::GetModel(g_micro_speech_model);

  if (preproc_model->version() != TFLITE_SCHEMA_VERSION ||
      speech_model->version() != TFLITE_SCHEMA_VERSION) {
    STORE_INFER_STATUS(-10);
    npu_log_write("[NPU] ERR: model version mismatch");
    return -1;
  }
  npu_log_write("[NPU] models loaded, registering ops...");

  AudioPreprocessorOpResolver preproc_resolver;
  if (RegisterAudioPreprocessorOps(preproc_resolver) != kTfLiteOk) {
    STORE_INFER_STATUS(-11);
    npu_log_write("[NPU] ERR: preproc op register failed");
    return -1;
  }

  MicroSpeechOpResolver speech_resolver;
  if (RegisterMicroSpeechOps(speech_resolver) != kTfLiteOk) {
    STORE_INFER_STATUS(-12);
    npu_log_write("[NPU] ERR: speech op register failed");
    return -1;
  }
  npu_log_write("[NPU] ops registered, allocating tensors...");

  alignas(16) static uint8_t preproc_arena[24 * 1024];
  tflite::MicroInterpreter preproc_interpreter(
      preproc_model, preproc_resolver,
      preproc_arena, sizeof(preproc_arena),
      nullptr, nullptr, true);
  if (preproc_interpreter.AllocateTensors() != kTfLiteOk) {
    STORE_INFER_STATUS(-2);
    npu_log_write("[NPU] ERR: preproc AllocateTensors failed");
    return -1;
  }

  alignas(16) static uint8_t speech_arena[16 * 1024];
  tflite::MicroInterpreter speech_interpreter(
      speech_model, speech_resolver,
      speech_arena, sizeof(speech_arena),
      nullptr, nullptr, true);
  if (speech_interpreter.AllocateTensors() != kTfLiteOk) {
    STORE_INFER_STATUS(-20);
    npu_log_write("[NPU] ERR: speech AllocateTensors failed");
    return -1;
  }

  alignas(16) static int8_t feature_buffer[kFeatureElementCount];
  npu_log_write("[NPU] tensors OK, signaling init_done...");

  /* Signal CPU: init done */
  STORE_INFER_STATUS(0);
  STORE_INIT_DONE(1);

  /* Enter ring buffer mode */
  if (ring_stride == 0) {
    ring_stride = kAudioStrideSize;
  }
  npu_signal_ready();
  npu_log_write("[NPU] ring_ready=1, waiting for data...");

  alignas(16) int16_t frame_buf[kAudioFrameSize];

  while (true) {
    /* Wait for CPU to set ring_status == 1 */
    while (npu_get_ring_status() != 1) {
      /* spin */
    }
    npu_set_ring_status(2);  /* processing */

    uint32_t t_start;
    asm volatile("csrr %0, mcycle" : "=r"(t_start));

    STORE_INFER_STATUS(-1);

    /* Phase 1: preprocessor (49 frames) */
    uint32_t t_preproc_start;
    asm volatile("csrr %0, mcycle" : "=r"(t_preproc_start));

    for (int frame = 0; frame < kFeatureCount; frame++) {
      uint32_t pos = (ring_read_ptr + frame * kAudioStrideSize) % kRingBufferSize;
      ring_read_frame(ring_buffer, kRingBufferSize, pos,
                      frame_buf, kAudioFrameSize);
      int8_t* feat_ptr = feature_buffer + frame * kFeatureSize;
      int result = RunPreprocessorFrame(preproc_interpreter, frame_buf, feat_ptr);
      if (result != 0) {
        STORE_INFER_STATUS(result - 100);
        npu_log_write("[NPU] ERR: preproc frame failed");
        npu_set_ring_status(3);
        goto next_iter;
      }
    }

    {
      uint32_t t_preproc_end;
      asm volatile("csrr %0, mcycle" : "=r"(t_preproc_end));
      npu_set_preproc_cycles(t_preproc_end - t_preproc_start);
    }

    /* Phase 2: classifier */
    {
      uint32_t t_classify_start;
      asm volatile("csrr %0, mcycle" : "=r"(t_classify_start));
      int result = RunClassifier(speech_interpreter, feature_buffer, inference_output);
      if (result != 0) {
        STORE_INFER_STATUS(result - 200);
        npu_log_write("[NPU] ERR: classifier failed");
        npu_set_ring_status(3);
        goto next_iter;
      }
      uint32_t t_classify_end;
      asm volatile("csrr %0, mcycle" : "=r"(t_classify_end));
      npu_set_classify_cycles(t_classify_end - t_classify_start);
    }

    {
      uint32_t t_end;
      asm volatile("csrr %0, mcycle" : "=r"(t_end));
      STORE_TOTAL_CYCLES(t_end - t_start);
      STORE_INFER_STATUS(0);
      npu_set_ring_status(3);  /* done */
    }

    next_iter:;
  }
}
