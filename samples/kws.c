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

void SetProgress(uint32_t value) { main_accumulator = value; }

TfLiteStatus RegisterOps(SpeechCommandsOpResolver& resolver) {
  SetProgress(0x2100);
  TfLiteStatus status = resolver.AddResizeBilinear();
  if (status != kTfLiteOk) {
    SetProgress(0x21ff);
    return status;
  }

  SetProgress(0x2200);
  status = resolver.AddConv2D(Register_CONV_2D());
  if (status != kTfLiteOk) {
    SetProgress(0x22ff);
    return status;
  }

  SetProgress(0x2300);
  status = resolver.AddMaxPool2D(Register_MAX_POOL_2D());
  if (status != kTfLiteOk) {
    SetProgress(0x23ff);
    return status;
  }

  SetProgress(0x2400);
  status = resolver.AddReshape();
  if (status != kTfLiteOk) {
    SetProgress(0x24ff);
    return status;
  }

  SetProgress(0x2500);
  status = resolver.AddFullyConnected();
  if (status != kTfLiteOk) {
    SetProgress(0x25ff);
    return status;
  }

  SetProgress(0x2600);
  return kTfLiteOk;
}

int RunInference(tflite::MicroInterpreter& interpreter) {
  SetProgress(0x4000);
  TfLiteTensor* input = interpreter.input(0);
  if (input == nullptr || input->bytes != kInputSize ||
      input->type != kTfLiteInt8) {
    SetProgress(0x40ff);
    return -3;
  }

  SetProgress(0x4100);
  coralnpu_v2::opt::Memcpy(input->data.data, inference_input, kInputSize);

  SetProgress(0x4200);
  if (interpreter.Invoke() != kTfLiteOk) {
    SetProgress(0x42ff);
    return -4;
  }

  SetProgress(0x4300);
  TfLiteTensor* output = interpreter.output(0);
  if (output == nullptr || output->bytes != kOutputSize ||
      output->type != kTfLiteInt8) {
    SetProgress(0x43ff);
    return -5;
  }

  SetProgress(0x4400);
  coralnpu_v2::opt::Memcpy(inference_output, output->data.data, kOutputSize);
  SetProgress(0x4500);
  return 0;
}

}  // namespace

int main() {
  SetProgress(0x1000);
  const tflite::Model* model = tflite::GetModel(g_speech_commands_model);

  if (model->version() != TFLITE_SCHEMA_VERSION) {
    SetProgress(0x10ff);
    inference_status = -10;
    return -1;
  }

  SetProgress(0x2000);
  SpeechCommandsOpResolver resolver;
  if (RegisterOps(resolver) != kTfLiteOk) {
    SetProgress(0x20ff);
    inference_status = -11;
    return -1;
  }

  SetProgress(0x3000);
  tflite::MicroInterpreter interpreter(model, resolver, tensor_arena,
                                       kTensorArenaSize, nullptr, nullptr,
                                       true);

  SetProgress(0x3100);
  if (interpreter.AllocateTensors() != kTfLiteOk) {
    SetProgress(0x31ff);
    inference_status = -2;
    return -1;
  }

  SetProgress(0x3200);
  inference_status = -1;
  const int result = RunInference(interpreter);
  SetProgress(result == 0 ? 0x5000 : 0x50ff);
  inference_status = result;
  return result == 0 ? 0 : -1;
}