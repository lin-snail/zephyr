#include <cstdint>

#include "sw/opt/litert-micro/conv.h"
#include "sw/opt/litert-micro/pooling.h"
#include "sw/opt/rvv_opt.h"
#include "tensorflow/lite/core/c/common.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/micro_utils.h"
#include "tensorflow/lite/micro/system_setup.h"
#include "tensorflow/lite/schema/schema_generated.h"

extern "C" {

extern const unsigned char g_speech_commands_model[];
extern const unsigned int g_speech_commands_model_len;

alignas(16) int8_t inference_input[1 * 124 * 129 * 1]
    __attribute__((section(".data")));

alignas(16) int8_t inference_output[1 * 2]
    __attribute__((section(".data")));

volatile int32_t inference_status __attribute__((section(".data"))) = -1;
volatile uint32_t main_accumulator __attribute__((section(".data"))) = 0;

alignas(16) uint8_t tensor_arena[448 * 1024]
    __attribute__((section(".bss")));

}

namespace {

constexpr int kInputSize = 1 * 124 * 129 * 1;
constexpr int kOutputSize = 1 * 2;
constexpr int kTensorArenaSize = 448 * 1024;

using SpeechCommandsOpResolver = tflite::MicroMutableOpResolver<5>;
using coralnpu_v2::opt::litert_micro::Register_CONV_2D;
using coralnpu_v2::opt::litert_micro::Register_MAX_POOL_2D;

TfLiteStatus RegisterOps(SpeechCommandsOpResolver& resolver) {
  main_accumulator = 20;
  TF_LITE_ENSURE_STATUS(resolver.AddResizeBilinear());
  main_accumulator = 21;
  TF_LITE_ENSURE_STATUS(resolver.AddConv2D(Register_CONV_2D()));
  main_accumulator = 22;
  TF_LITE_ENSURE_STATUS(resolver.AddMaxPool2D(Register_MAX_POOL_2D()));
  main_accumulator = 23;
  TF_LITE_ENSURE_STATUS(resolver.AddReshape());
  main_accumulator = 24;
  TF_LITE_ENSURE_STATUS(resolver.AddFullyConnected());
  main_accumulator = 25;
  return kTfLiteOk;
}

int RunInference(tflite::MicroInterpreter& interpreter) {
  TfLiteTensor* input = interpreter.input(0);
  if (input == nullptr || input->bytes != kInputSize ||
      input->type != kTfLiteInt8) {
    return -3;
  }

  coralnpu_v2::opt::Memcpy(input->data.data, inference_input, kInputSize);

  if (interpreter.Invoke() != kTfLiteOk) {
    return -4;
  }

  TfLiteTensor* output = interpreter.output(0);
  if (output == nullptr || output->bytes != kOutputSize ||
      output->type != kTfLiteInt8) {
    return -5;
  }

  coralnpu_v2::opt::Memcpy(inference_output, output->data.data, kOutputSize);
  return 0;
}

}  // namespace

int main() {
  main_accumulator += 1;
  const tflite::Model* model = tflite::GetModel(g_speech_commands_model);

  if (model->version() != TFLITE_SCHEMA_VERSION) {
    main_accumulator += 1;
    inference_status = -10;
    return -1;
  }

  main_accumulator += 1;
  main_accumulator = 10;
  SpeechCommandsOpResolver resolver;
  main_accumulator = 11;
  if (RegisterOps(resolver) != kTfLiteOk) {
    main_accumulator += 1;
    inference_status = -11;
    return -1;
  }

  main_accumulator += 1;
  tflite::MicroInterpreter interpreter(model, resolver, tensor_arena,
                                       kTensorArenaSize, nullptr, nullptr,
                                       true);

  if (interpreter.AllocateTensors() != kTfLiteOk) {
    main_accumulator += 1;
    inference_status = -2;
    return -1;
  }

  main_accumulator += 1;
  inference_status = -1;
  const int result = RunInference(interpreter);
  main_accumulator += 1;
  inference_status = result;
  return result == 0 ? 0 : -1;
}
