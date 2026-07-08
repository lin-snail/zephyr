# Coral NPU Live KWS Handoff

## Scope

This app streams live PDM microphone audio into the Coral NPU keyword spotting
firmware on OpenTitan Earlgrey FPGA.

CPU-side Zephyr app:

```text
/home/user008/soc_test/zephyr/applications/coralnpu_kws_live
```

NPU firmware source tree:

```text
/home/user008/Tenserflow-lite-micro-kws/tenserflow-lite-micro-kws/third_party/coralnpu
```

Use Zephyr branch:

```text
op_test
```

Do not use `main_v0.1`; that branch has bad merge state.

## Current Hardware Assumptions

The current FPGA bitstream appears to run:

```text
clk_main ~= 48 MHz
clk_io   ~= 48 MHz
io_div4  ~= 12 MHz
NPU clk  ~= 48 MHz
```

Evidence:

- NPU firmware reports about `30.37M` cycles per inference.
- CPU wall profile reports about `633 ms` per inference.
- `30.37M / 0.633s ~= 48 MHz`.
- PDM output clock became `1 MHz` with `PDM_CLK_DIV=5`, implying `io_div4=12 MHz`.
- UART required updated board clock configuration to avoid baud mismatch.

Zephyr has been updated for this:

- UART input clock: `12 MHz`
- UART baud: `460800`
- rv_timer prescaler: `11`, keeping `k_cycle_get_32()` at `1 MHz`
- PDM `CLK_DIV=5`, producing `1 MHz` PDM clock
- PDM PCM rate: `1 MHz / OSR64 = 15.625 kHz`

## Audio Pipeline

```text
PDM mic
  -> PDM DATA0
  -> CIC OSR64
  -> ping-pong FIFO0/FIFO1, 192 samples per interrupt
  -> audio_producer_thread
  -> DC tracking + gain
  -> 15.625 kHz to 16 kHz zero-order-hold resampler
  -> CPU model_queue
  -> npu_consumer_thread
  -> NPU ring buffer
  -> NPU inference
  -> CPU result log
```

Important constants in `main.c`:

```c
PDM_SAMPLE_RATE_X2   = 31250   // 2 * 15625 Hz
MODEL_SAMPLE_RATE    = 16000
MODEL_WINDOW_SAMPLES = 15840   // 990 ms
MODEL_HOP_SAMPLES    = MODEL_WINDOW_SAMPLES
```

Current mode is intentionally non-overlapping:

```text
window = 15840 / 16000 = 990 ms
hop    = 15840 / 16000 = 990 ms
```

The original overlapping mode was:

```text
hop = 6400 samples = 400 ms
```

At 48 MHz NPU clock, one inference is about `633 ms`, so 400 ms overlap still
overloads the system. The full-window hop avoids accumulation and keeps
`ovf=0`.

## Thread Model

`audio_producer_thread`:

- Waits for PDM FIFO0/FIFO1 full events in strict alternating order.
- Drains 96 32-bit FIFO words = 192 PCM samples.
- Applies DC tracking and gain.
- Resamples from 15.625 kHz to 16 kHz.
- Pushes samples into `model_queue`.
- Updates audio profile counters.

`npu_consumer_thread`:

- Fills the initial 15840-sample NPU window.
- Sets `RING_READY`.
- On `RING_DONE`, prints inference result.
- Copies the next hop from `model_queue` into the NPU ring.
- Advances NPU read/write pointers.
- Prints profile every 10 inferences.

## Expected Profile At 48 MHz

Representative stable log:

```text
[prof] audio fifo_int=12288/... cyc (...) pdm=154752 model_push=158466 net_q=66
[prof] npu_wall=63319x/... cyc (10) npu_fw=3037xxxx/... cyc (10)
q ~= 10000
ovf=0
```

Interpretation:

- `k_cycle_get_32()` is configured as 1 MHz, so profile cycles are microseconds.
- PDM FIFO interval is about `12288 us`, matching `192 / 15625 Hz`.
- NPU inference wall time is about `633 ms`.
- Queue is stable in full-window-hop mode.

## Build Commands

### Zephyr Live App

Run this after any CPU-side change:

```sh
cd /home/user008/soc_test/zephyr
rm -rf build_coralnpu_kws_live
pixi run west build -b opentitan_earlgrey applications/coralnpu_kws_live -d build_coralnpu_kws_live
```

Output:

```text
/home/user008/soc_test/zephyr/build_coralnpu_kws_live/zephyr/zephyr.elf
```

### NPU Firmware

Only needed if `npu_firmware_simple.cc` changes:

```sh
cd /home/user008/Tenserflow-lite-micro-kws/tenserflow-lite-micro-kws/third_party/coralnpu
cp /home/user008/soc_test/zephyr/applications/coralnpu_kws_live/npu_firmware_simple.cc \
   my_models/speech_commands/run_simple_ring.cc
pixi run bazel build //my_models/speech_commands:run_simple_ring_binary
```

Then sync ELF and regenerate manifest:

```sh
cd /home/user008/soc_test/zephyr
rm applications/coralnpu_kws_live/npu_firmware/npu_firmware.elf
cp /home/user008/Tenserflow-lite-micro-kws/tenserflow-lite-micro-kws/third_party/coralnpu/bazel-bin/my_models/speech_commands/run_simple_ring_binary.elf \
   applications/coralnpu_kws_live/npu_firmware/npu_firmware.elf
cd applications/coralnpu_kws_live/npu_firmware
./extract_npu_symbols.sh
python3 generate_manifest.py
```

Always clean rebuild Zephyr after regenerating the manifest.

## UART And Audio Capture

Live app UART is currently:

```text
460800 baud
```

The standalone `samples/irq_pdm/irq_pdm.c` sample is also updated for:

```text
PDM clock = 1 MHz
PCM rate  = 15.625 kHz
```

When using the PC UART capture script for raw PCM, set:

```sh
--baudrate 460800 --sample-rate 15625
```

## Important Pitfalls

- `k_cycle_get_32()` reads RISC-V `mtime` on this platform. Its apparent unit
  depends on `rv_timer` prescaler in `soc/lowrisc/opentitan/soc.c`.
- `rv_timer clk_i` is hardware-wired to `clk_io_div4_timers`; software only sets
  `prescaler` and `step`.
- PDM input clock is also derived from `io_div4`. If FPGA `clk_io` changes,
  update PDM divider, UART DTS clock, and rv_timer prescaler together.
- Keep PDM initialization after NPU firmware loading. Firmware loading performs
  many MMIO writes and can starve PDM FIFO service if PDM starts first.
- Do not spam UART logs at 115200. Current baud is 460800, but profile logs are
  still intentionally low-frequency.
- NPU firmware shared-variable writes must use inline assembly store helpers;
  volatile alone was not sufficient.
- Bazel builds `my_models/speech_commands/run_simple_ring.cc`, not the Zephyr
  copy. Sync the source before rebuilding firmware.
- If NPU firmware changes, regenerate symbol headers and manifest before
  building Zephyr.

## Current Limitations

- Recognition quality is still mostly `unknown` / `silence` / occasional `no`.
  Performance is now stable; audio/model accuracy is the next issue.
- Full-window hop has no overlap. It is stable at 48 MHz but lower temporal
  coverage than the original 400 ms hop.
- To restore 400 ms overlapping KWS, NPU inference must be below 400 ms. With
  about `30.37M` NPU cycles per inference, that requires about `76 MHz` or
  faster NPU clock, or a smaller model/window.
- NPU currently shares `clk_main_secure`; single-clock Coral wrapper does not
  support independently clocking NPU faster than the TL bus without CDC work.

