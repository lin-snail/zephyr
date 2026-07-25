# Coral NPU Live KWS Engineering Handoff

This document is the handoff note for the live microphone keyword spotting
pipeline on OpenTitan Earlgrey FPGA with Coral NPU firmware.

## Repositories

Zephyr CPU-side repository:

```text
/home/user008/soc_test/zephyr
branch: op_test
```

Coral NPU firmware repository:

```text
/home/user008/Tenserflow-lite-micro-kws/tenserflow-lite-micro-kws/third_party/coralnpu
branch: main
```

Do not use Zephyr `main_v0.1`; that branch has bad merge state.

## Main Files

CPU side:

```text
applications/coralnpu_kws_live/main.c
applications/coralnpu_kws_live/npu_firmware_simple.cc
applications/coralnpu_kws_live/npu_firmware/npu_firmware.elf
applications/coralnpu_kws_live/npu_firmware/kws_firmware_manifest.h
applications/coralnpu_kws_live/npu_firmware/npu_firmware_symbols.h
applications/coralnpu_kws_live/npu_firmware/extract_npu_symbols.sh
applications/coralnpu_kws_live/npu_firmware/generate_manifest.py
applications/coralnpu_kws_live/prj.conf
applications/coralnpu_kws_live/boards/opentitan_earlgrey.overlay
boards/lowrisc/opentitan_earlgrey/opentitan_earlgrey.dts
soc/lowrisc/opentitan/soc.c
samples/irq_pdm/irq_pdm.c
```

NPU side:

```text
my_models/speech_commands/BUILD
my_models/speech_commands/run_simple_ring.cc
my_models/speech_commands/audio_preprocessor_model_data.cc
my_models/speech_commands/micro_speech_model_data.cc
```

`applications/coralnpu_kws_live/npu_firmware_simple.cc` and
`my_models/speech_commands/run_simple_ring.cc` should be kept identical when
changing firmware logic.

## Current Hardware Assumptions

The currently tested FPGA bitstream appears to run:

```text
clk_main ~= 48 MHz
clk_io   ~= 48 MHz
io_div4  ~= 12 MHz
NPU clk  ~= 48 MHz
```

Evidence from live logs:

```text
npu_fw   ~= 30.37M NPU cycles
npu_wall ~= 633 ms
30.37M / 0.633s ~= 48 MHz
```

PDM and UART also indicate `io_div4=12 MHz`:

- PDM clock is `1 MHz` with `PDM_CLK_DIV=5`.
- UART requires DTS clock-frequency to be `12000000`.

Zephyr is configured for this bitstream:

```text
UART input clock: 12 MHz
UART baud:        460800
rv_timer tick:    1 MHz
PDM input clock:  12 MHz
PDM clk div:      5
PDM output clock: 1 MHz
PDM PCM rate:     15.625 kHz
```

## Clock And Timer Details

`rv_timer clk_i` is hardware-wired to `clk_io_div4_timers`. Software does not
choose the input clock. Software only writes `CFG0.prescale` and `CFG0.step`.

Current Zephyr timer setup is in `soc/lowrisc/opentitan/soc.c`:

```c
#define RV_TIMER_CFG0_PRESCALE_VAL  11
#define RV_TIMER_CFG0_STEP_VAL       1
```

With `rv_timer clk_i = 12 MHz`:

```text
mtime tick = 12 MHz / (11 + 1) = 1 MHz
```

On this platform `k_cycle_get_32()` reads RISC-V `mtime`, so profile cycle
differences are microseconds after this setup.

If a future bitstream changes `clk_io`, update these together:

```text
boards/.../opentitan_earlgrey.dts  UART clock-frequency
soc/lowrisc/opentitan/soc.c        rv_timer prescaler
applications/.../main.c            PDM_CLK_DIV
samples/irq_pdm/irq_pdm.c          PDM_CLK_DIV and capture sample rate notes
```

## End-To-End Pipeline

```text
PDM microphone
  -> PDM DATA0
  -> CIC decimator, OSR64
  -> ping-pong FIFO0/FIFO1, 192 PCM samples per interrupt
  -> audio_producer_thread
  -> DC tracking + gain
  -> 15.625 kHz PCM directly queued (no resampling)
  -> CPU model_queue
  -> npu_consumer_thread
  -> NPU ring buffer
  -> NPU audio preprocessor model, 49 frames
  -> NPU micro_speech classifier
  -> CPU prints KWS result
```

## Current Runtime Parameters

CPU audio input is 15.625 kHz and is no longer resampled to the model's
nominal 16 kHz rate.

KWS windowing:

```c
MODEL_WINDOW_SAMPLES = 15840
MODEL_HOP_SAMPLES    = 8960
```

As interpreted by the NPU at 16 kHz:

```text
window = 15840 / 16000 = 990 ms
hop    = 8960 / 16000 = 560 ms
```

At the actual 15.625 kHz PDM input rate:

```text
window = 15840 / 15625 = 1013.76 ms
hop    = 8960 / 15625 = 573.44 ms
```

## CPU Thread Model

`audio_producer_thread()`:

- Polls `PP_STATUS` and drains whichever FIFO is actually full. ISR events are
  retained for interrupt acknowledgement, but are not the source of truth, so
  a missing or reordered FIFO-full event cannot block capture.
- Drains 96 32-bit FIFO words = 192 PCM samples.
- Runs `pcm_condition_sample()` for DC removal and gain.
- Pushes each 15.625 kHz PCM sample directly into `model_queue` without
  resampling.
- Updates profile counters:
  - `fifo_interval`
  - `drain_cycles`
  - `pdm_samples`
  - `model_push_samples`
- Signals `model_data_event`.

`npu_consumer_thread()`:

- Fills the initial 15840-sample NPU ring window.
- Sets NPU `ring_status = READY`.
- Polls for NPU `DONE`.
- Reads output scores and cycle counters.
- Advances CPU/NPU read pointer by `MODEL_HOP_SAMPLES`.
- Copies the next hop from `model_queue` to the NPU ring buffer.
- Prints one result per inference. `cpu_enter_cyc` is sampled immediately
  before CPU writes `ring_status=READY`, and `cpu_exit_cyc` immediately after
  CPU observes `ring_status=DONE`. `wall_cyc/wall_us` reports end-to-end
  inference wait time, alongside the NPU's internal preprocessor, classifier,
  and total cycle counters.

The audio producer does not wait for NPU. This keeps PDM FIFO service independent
from NPU inference time.

## NPU Firmware Model

The NPU firmware is `run_simple_ring.cc`. It is a ring-buffer-only KWS firmware.

Shared symbols exported to CPU:

```c
inference_status
init_done
preproc_cycles
classify_cycles
total_cycles
inference_output[4]
ring_buffer[20480]
ring_write_ptr
ring_read_ptr
ring_stride
ring_status
ring_ready
npu_log
npu_log_head
```

Handshake:

```text
CPU loads firmware and releases reset
NPU initializes TFLM models and tensors
NPU writes init_done=1
NPU writes ring_ready=1
CPU fills ring window
CPU writes ring_status=READY
NPU sees READY, writes BUSY
NPU runs inference
NPU writes output scores and cycle counters
NPU writes ring_status=DONE
CPU consumes result and writes next READY
```

Ring status values:

```text
0 = IDLE
1 = READY
2 = BUSY
3 = DONE
```

NPU inference steps:

1. Read 49 audio frames from `ring_buffer`.
2. Each frame is 480 samples.
3. Consecutive frames are offset by 320 samples.
4. Run TFLite Micro audio preprocessor for each frame.
5. Collect 49 x 40 int8 features.
6. Run micro_speech classifier.
7. Write 4 int8 scores:

```text
0 silence
1 unknown
2 yes
3 no
```

The firmware measures NPU-side cycles with `mcycle`:

```text
preproc_cycles
classify_cycles
total_cycles
```

Currently `preproc_cycles` and `classify_cycles` are observed as zero in live
logs, while `total_cycles` is valid. The main performance metric used in live
profiling is CPU-side `npu_wall` plus NPU `total_cycles`.

## Critical NPU Firmware Caveat

Do not rely on C/C++ `volatile` alone for shared variables written by NPU and
read by CPU. GCC optimized away or reordered some stores during prior tests.

The firmware uses inline assembly helpers:

```c
asm volatile("sw %0, 0(%1)" : : "r"(val), "r"(&ring_status) : "memory");
asm volatile("sb %0, 0(%1)" : : "r"(byte), "r"(addr) : "memory");
```

Keep this pattern for CPU-visible shared state:

```text
init_done
ring_ready
ring_status
inference_status
total_cycles
inference_output
```

`noinline`, `O0`, `used`, and `volatile` were not sufficient by themselves.

## Build: CPU-Only Change

Use this after editing `main.c`, DTS, `soc.c`, overlay, or `prj.conf`:

```sh
cd /home/user008/soc_test/zephyr
rm -rf build_coralnpu_kws_live
pixi run west build -b opentitan_earlgrey applications/coralnpu_kws_live -d build_coralnpu_kws_live
```

Output:

```text
build_coralnpu_kws_live/zephyr/zephyr.elf
```

Always remove the build directory. CMake may otherwise reuse old generated NPU
manifest addresses.

## Build: NPU Firmware Change

Edit the Zephyr copy first:

```text
/home/user008/soc_test/zephyr/applications/coralnpu_kws_live/npu_firmware_simple.cc
```

Sync it into the Coral repo:

```sh
cd /home/user008/Tenserflow-lite-micro-kws/tenserflow-lite-micro-kws/third_party/coralnpu
cp /home/user008/soc_test/zephyr/applications/coralnpu_kws_live/npu_firmware_simple.cc \
   my_models/speech_commands/run_simple_ring.cc
```

Build the NPU ELF:

```sh
pixi run bazel build //my_models/speech_commands:run_simple_ring_binary
```

Copy the ELF into Zephyr and regenerate symbols/manifest:

```sh
cd /home/user008/soc_test/zephyr
rm applications/coralnpu_kws_live/npu_firmware/npu_firmware.elf
cp /home/user008/Tenserflow-lite-micro-kws/tenserflow-lite-micro-kws/third_party/coralnpu/bazel-bin/my_models/speech_commands/run_simple_ring_binary.elf \
   applications/coralnpu_kws_live/npu_firmware/npu_firmware.elf
cd applications/coralnpu_kws_live/npu_firmware
./extract_npu_symbols.sh
python3 generate_manifest.py
```

Then clean rebuild Zephyr:

```sh
cd /home/user008/soc_test/zephyr
rm -rf build_coralnpu_kws_live
pixi run west build -b opentitan_earlgrey applications/coralnpu_kws_live -d build_coralnpu_kws_live
```

## Tuning Guide

### Window Size

CPU-side window size is:

```c
MODEL_WINDOW_SAMPLES
```

NPU-side feature extraction is hard-coded for:

```c
kAudioFrameSize   = 480
kAudioStrideSize  = 320
kFeatureCount     = 49
```

The NPU consumes:

```text
480 + (49 - 1) * 320 = 15840 samples
```

If you change `MODEL_WINDOW_SAMPLES`, update the NPU firmware frame/feature
logic as well. The current model expects 49 feature frames.

### Hop Size

CPU-side hop is:

```c
MODEL_HOP_SAMPLES
```

Useful values:

```text
15840 = 990 ms, no overlap, stable at 48 MHz
6400  = 400 ms, original overlapping target, overloads at 48 MHz
```

For 400 ms hop to be stable:

```text
NPU wall time <= 400 ms
```

Current NPU cycles are about `30.37M`, so required NPU clock is:

```text
30.37M / 0.400s ~= 76 MHz
```

### PDM Rate

Current:

```text
io_div4 = 12 MHz
PDM_CLK_DIV = 5
PDM clock = 12 MHz / (2 * (5 + 1)) = 1 MHz
PCM = 1 MHz / OSR64 = 15.625 kHz
```

If you want 500 kHz PDM again:

```text
PDM_CLK_DIV = 11
PCM = 7.8125 kHz
PDM_SAMPLE_RATE_X2 = 15625
```

If keeping 1 MHz PDM:

```text
PDM_SAMPLE_RATE_X2 = 31250
```

### UART

Current:

```text
clock-frequency = 12000000
current-speed = 460800
```

If the serial monitor shows garbage, verify both:

1. The bitstream `io_div4` frequency.
2. The DTS `clock-frequency`.

Wrong DTS clock makes actual baud scale by the same ratio.

### CPU Queue

Queue size:

```c
MODEL_QUEUE_BYTES = 32768
MODEL_QUEUE_SIZE  = 16384 int16 samples
```

If `ovf` increases, consumer is not keeping up. First inspect:

```text
npu_wall
done2ready
audio net_q
q
ovf
```

Do not blindly enlarge the queue unless you are intentionally accepting more
latency.

## Expected Runtime Logs

Current stable profile at 48 MHz, 990 ms hop:

```text
[prof] drain=461/... cyc
[prof] audio fifo_int=12288/... cyc pdm=154752 model_push=158466 net_q=66
[prof] npu_wall=63319x/... cyc npu_fw=3037xxxx/... cyc
q ~= 10000
ovf=0
```

Interpretation:

```text
fifo_int 12288 us = 192 / 15625 Hz
npu_wall 633 ms   = 30.37M / 48 MHz
net_q near 0      = stable producer/consumer balance
```

## UART Audio Capture

For `samples/irq_pdm/irq_pdm.c`, use:

```sh
--baudrate 460800 --sample-rate 15625
```

The sample streams raw signed 16-bit little-endian PCM. WAV sample rate must
match the current PDM PCM rate, not the model rate.

## Known Issues

- Predictions are still mostly `unknown` with occasional `silence` or `no`.
  Performance is stable; audio quality/model adaptation remains.
- Current mode has no window overlap.
- `preproc_cycles` and `classify_cycles` currently print zero in live logs;
  `total_cycles` and CPU `npu_wall` are the reliable timing numbers.
- NPU is single-clock in the current wrapper. It uses `clk_main_secure`.
  Running NPU faster than the TL bus requires CDC architecture work, not just
  changing the NPU clock connection.

## Git Notes

Zephyr commits of interest:

```text
99111694ec5 Document live Coral NPU KWS handoff
b846f68a338 Profile live Coral NPU KWS streaming
b580dea024b test: stream NPU audio with 400ms hops
97a066b42a2 feat: add live PDM KWS with NPU ring buffer mode
```

Use commit identity:

```sh
git -c user.name="AndreaFrederica" -c user.email="andreafrederica@outlook.com" ...
```
