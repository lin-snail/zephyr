# Coral NPU 实时麦克风 KWS 工程交接

本文档是 OpenTitan Earlgrey FPGA + Coral NPU 上实时麦克风关键词识别
工程的中文交接说明。当前目标是让接手人能直接构建、烧录、看日志、
调窗口参数，并理解 CPU/NPU 两侧的边界。

## 仓库和分支

CPU 侧 Zephyr 仓库：

```text
/home/user008/soc_test/zephyr
branch: op_test
remote: git@192.168.1.4:jeff.lin/zephyr.git
```

NPU 固件侧 Coral 仓库：

```text
/home/user008/Tenserflow-lite-micro-kws/tenserflow-lite-micro-kws/third_party/coralnpu
branch: main
internal remote: git@192.168.1.4:yefs/coralnpu-kws.git
```

不要用 Zephyr 的 `main_v0.1`，那个分支之前 merge 状态不干净。

## 关键文件

CPU 侧主要改这里：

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

NPU 侧主要文件：

```text
my_models/speech_commands/BUILD
my_models/speech_commands/run_simple_ring.cc
my_models/speech_commands/audio_preprocessor_model_data.cc
my_models/speech_commands/micro_speech_model_data.cc
my_models/speech_commands/README_KWS_RING_zh.md
```

`applications/coralnpu_kws_live/npu_firmware_simple.cc` 和
`my_models/speech_commands/run_simple_ring.cc` 是同一份固件逻辑的两份拷贝。
改 NPU 固件逻辑时必须保持两边一致。

## 当前硬件时钟假设

当前验证通过的 FPGA bitstream 不是旧的低频配置，实测和日志推导为：

```text
clk_main ~= 48 MHz
clk_io   ~= 48 MHz
io_div4  ~= 12 MHz
NPU clk  ~= 48 MHz
```

依据：

```text
npu_fw   ~= 30.37M NPU cycles
npu_wall ~= 633 ms
30.37M / 0.633s ~= 48 MHz
```

PDM 和 UART 也对应 `io_div4=12 MHz`：

```text
PDM_CLK_DIV=5 时，麦克风 PDM 时钟为 1 MHz
UART DTS clock-frequency 必须写 12000000，否则 460800 会乱码
```

当前 Zephyr 配置：

```text
UART input clock: 12 MHz
UART baud:        460800
rv_timer tick:    1 MHz
PDM input clock:  12 MHz
PDM clk div:      5
PDM output clock: 1 MHz
PDM PCM rate:     15.625 kHz
```

## rv_timer 和 k_cycle_get_32()

`rv_timer clk_i` 是硬件连到 `clk_io_div4_timers` 的，软件不能选择输入时钟。
软件只能配置 prescaler 和 step。

当前配置在：

```text
soc/lowrisc/opentitan/soc.c
```

关键值：

```c
#define RV_TIMER_CFG0_PRESCALE_VAL  11
#define RV_TIMER_CFG0_STEP_VAL       1
```

在 `rv_timer clk_i = 12 MHz` 时：

```text
mtime tick = 12 MHz / (11 + 1) = 1 MHz
```

所以当前平台上 `k_cycle_get_32()` 的差值单位可以按微秒理解。之前看到
`npu_wall ~= 633000 cyc`，就是约 633 ms。

如果以后 bitstream 改了 `clk_io`，下面几处要一起改：

```text
boards/.../opentitan_earlgrey.dts  UART clock-frequency
soc/lowrisc/opentitan/soc.c        rv_timer prescaler
applications/.../main.c            PDM_CLK_DIV
samples/irq_pdm/irq_pdm.c          PDM_CLK_DIV 和录音脚本采样率说明
```

## 整体数据流

```text
PDM microphone
  -> PDM DATA0
  -> CIC decimator, OSR64
  -> FIFO0/FIFO1 ping-pong 中断，每次 192 个 PCM sample
  -> audio_producer_thread
  -> DC tracking + gain
  -> 15.625 kHz PCM 直接入队（不重采样）
  -> CPU model_queue
  -> npu_consumer_thread
  -> NPU ring_buffer
  -> NPU audio preprocessor，49 帧
  -> NPU micro_speech classifier
  -> CPU 打印 KWS 结果
```

核心原则：

```text
音频生产者只负责持续 drain PDM，不等 NPU。
NPU 消费者只在一轮推理完成后，从 model_queue 取下一段音频写进 NPU ring。
```

这样 PDM FIFO 服务不会被 633 ms 的 NPU 推理阻塞。

## 当前窗口参数

CPU 音频输入是 15.625 kHz，当前不再重采样到模型标称的 16 kHz。

KWS 窗口：

```c
MODEL_WINDOW_SAMPLES = 15840
MODEL_HOP_SAMPLES    = 8960
```

NPU 按 16 kHz 解释时：

```text
window = 15840 / 16000 = 990 ms
hop    = 8960 / 16000 = 560 ms
```

但按实际 15.625 kHz PDM 输入计算：

```text
window = 15840 / 15625 = 1013.76 ms
hop    = 8960 / 15625 = 573.44 ms
```

## CPU 线程说明

`audio_producer_thread()`：

- 轮询 `PP_STATUS`，根据 `FLAG0/FLAG1` 排空实际已满的 FIFO。ISR event
  仍用于中断确认，但不再作为选择 FIFO 的依据，因此 FIFO full event
  丢失或乱序不会阻塞录音。
- 每次 drain 96 个 32-bit FIFO word，也就是 192 个 PCM sample。
- 对每个 sample 做 `pcm_condition_sample()`：DC tracking 和 gain。
- 不做重采样，每个 15.625 kHz int16 PCM sample 一对一写入
  `model_queue`。
- 更新 profile：
  - `fifo_interval`
  - `drain_cycles`
  - `pdm_samples`
  - `model_push_samples`
- 通过 `model_data_event` 通知消费者有新数据。

`npu_consumer_thread()`：

- 启动时先等待 `model_queue` 有 15840 个 sample。
- 填满 NPU `ring_buffer` 的初始窗口。
- 写 `ring_status=READY` 让 NPU 开始推理。
- 等 NPU 写 `ring_status=DONE`。
- 读取分类结果、NPU cycle 计数和 ring 指针。
- 把 CPU/NPU 读指针推进 `MODEL_HOP_SAMPLES`。
- 从 `model_queue` 取下一段 hop 写入 NPU ring。
- 每次推理打印一行结果，其中 `cpu_enter_cyc` 是 CPU 写
  `ring_status=READY` 前读取的时间，`cpu_exit_cyc` 是 CPU 检测到
  `ring_status=DONE` 后读取的时间，`wall_cyc/wall_us` 是端到端推理
  等待时间；同时打印 NPU 内部的 `npu_preproc_cyc`、
  `npu_classify_cyc` 和 `npu_total_cyc`。

`npu_consumer_thread()` 里的 wait 不是主要瓶颈。现在 profile 里
`consumer_wait` 主要是消费者等音频数据或轮询事件；真正决定吞吐的是
NPU 单次推理的 wall time。

## NPU 固件原理

NPU 固件是：

```text
my_models/speech_commands/run_simple_ring.cc
```

它是一个 ring-buffer-only KWS 固件，初始化两个 TFLite Micro 模型：

```text
audio_preprocessor_model_data.cc
micro_speech_model_data.cc
```

CPU 可见的共享符号：

```text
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

握手流程：

```text
CPU 加载 NPU firmware 并释放 reset
NPU 初始化 TFLM 模型和 tensor arena
NPU 写 init_done=1
NPU 写 ring_ready=1
CPU 填初始 ring window
CPU 写 ring_status=READY
NPU 看到 READY 后写 BUSY
NPU 运行 audio preprocessor + classifier
NPU 写 output score 和 cycle counter
NPU 写 ring_status=DONE
CPU 消费结果，写下一段 hop，再写 READY
```

状态值：

```text
0 = IDLE
1 = READY
2 = BUSY
3 = DONE
```

分类标签：

```text
0 silence
1 unknown
2 yes
3 no
```

NPU 特征提取参数：

```c
kAudioFrameSize  = 480;
kAudioStrideSize = 320;
kFeatureSize     = 40;
kFeatureCount    = 49;
```

NPU 实际消费窗口：

```text
480 + (49 - 1) * 320 = 15840 samples
15840 / 16000 Hz = 990 ms
```

CPU 的 `MODEL_WINDOW_SAMPLES` 必须和这里一致。

## NPU 共享变量写入注意事项

不要只靠 C/C++ `volatile` 写 CPU 可见共享变量。之前测试里 GCC 会优化掉或
重排关键 store，导致 CPU/NPU 通讯异常。

NPU 固件里 CPU 可见变量要用 inline asm store：

```c
asm volatile("sw %0, 0(%1)" : : "r"(val), "r"(&ring_status) : "memory");
asm volatile("sb %0, 0(%1)" : : "r"(byte), "r"(addr) : "memory");
```

需要保持这个规则的变量包括：

```text
init_done
ring_ready
ring_status
inference_status
total_cycles
inference_output
```

`noinline`、`O0`、`used`、`volatile` 单独都不够可靠。可以让主推理代码
保持优化，但 CPU 通讯寄存器/共享变量写入要包装成专用函数并用 inline asm。

## 只改 CPU 侧时的编译

改 `main.c`、DTS、`soc.c`、overlay、`prj.conf` 后用：

```sh
cd /home/user008/soc_test/zephyr
rm -rf build_coralnpu_kws_live
pixi run west build -b opentitan_earlgrey applications/coralnpu_kws_live -d build_coralnpu_kws_live
```

输出：

```text
build_coralnpu_kws_live/zephyr/zephyr.elf
```

必须先删 build 目录。CMake 可能缓存旧的 NPU manifest 地址，不删会用旧符号。

## 改 NPU 固件时的完整流程

建议先改 Zephyr 里的固件副本：

```text
/home/user008/soc_test/zephyr/applications/coralnpu_kws_live/npu_firmware_simple.cc
```

同步到 Coral NPU 仓库：

```sh
cd /home/user008/Tenserflow-lite-micro-kws/tenserflow-lite-micro-kws/third_party/coralnpu
cp /home/user008/soc_test/zephyr/applications/coralnpu_kws_live/npu_firmware_simple.cc \
   my_models/speech_commands/run_simple_ring.cc
```

编译 NPU ELF：

```sh
pixi run bazel build //my_models/speech_commands:run_simple_ring_binary
```

把 ELF 拷回 Zephyr，并重新生成符号和 manifest：

```sh
cd /home/user008/soc_test/zephyr
rm applications/coralnpu_kws_live/npu_firmware/npu_firmware.elf
cp /home/user008/Tenserflow-lite-micro-kws/tenserflow-lite-micro-kws/third_party/coralnpu/bazel-bin/my_models/speech_commands/run_simple_ring_binary.elf \
   applications/coralnpu_kws_live/npu_firmware/npu_firmware.elf
cd applications/coralnpu_kws_live/npu_firmware
./extract_npu_symbols.sh
python3 generate_manifest.py
```

最后 clean rebuild Zephyr：

```sh
cd /home/user008/soc_test/zephyr
rm -rf build_coralnpu_kws_live
pixi run west build -b opentitan_earlgrey applications/coralnpu_kws_live -d build_coralnpu_kws_live
```

注意：

- Bazel 编译的是 `run_simple_ring.cc`，不是 Zephyr 里的
  `npu_firmware_simple.cc`。
- 改了固件源码后符号地址可能变化，必须重新跑
  `extract_npu_symbols.sh` 和 `generate_manifest.py`。
- `npu_firmware.elf` 可能是只读文件，覆盖前先 `rm`。

## 调参指南

### 窗口大小

CPU 侧：

```c
MODEL_WINDOW_SAMPLES
```

NPU 侧：

```c
kAudioFrameSize
kAudioStrideSize
kFeatureCount
```

当前模型要求 49 帧特征，所以窗口是 15840 sample。只改 CPU 的
`MODEL_WINDOW_SAMPLES` 不够，NPU 特征提取和模型输入也要对应。

### Hop 大小

CPU 侧：

```c
MODEL_HOP_SAMPLES
```

常用值：

```text
15840 = 990 ms，无重叠，当前 48 MHz 下稳定
6400  = 400 ms，原重叠目标，当前 48 MHz 下超载
```

400 ms hop 要稳定，需要：

```text
NPU wall time <= 400 ms
```

当前 NPU cycles 约 30.37M，所以需要的 NPU 频率约：

```text
30.37M / 0.400s ~= 76 MHz
```

### PDM 采样率

当前：

```text
io_div4 = 12 MHz
PDM_CLK_DIV = 5
PDM clock = 12 MHz / (2 * (5 + 1)) = 1 MHz
PCM = 1 MHz / OSR64 = 15.625 kHz
```

如果要回到 500 kHz PDM：

```text
PDM_CLK_DIV = 11
PCM = 7.8125 kHz
PDM_SAMPLE_RATE_X2 = 15625
```

如果保持 1 MHz PDM：

```text
PDM_SAMPLE_RATE_X2 = 31250
```

### UART

当前：

```text
clock-frequency = 12000000
current-speed = 460800
```

如果串口乱码，先检查：

```text
1. bitstream 的 io_div4 实际频率
2. DTS 里的 clock-frequency
3. 串口工具设置的 baudrate
```

时钟写错时，实际 baud 会按相同比例偏掉。

### CPU 队列

当前：

```c
MODEL_QUEUE_BYTES = 32768
MODEL_QUEUE_SIZE  = 16384 int16 samples
```

如果 `ovf` 增长，说明消费者吞吐不够。优先看这些 profile：

```text
npu_wall
done2ready
audio net_q
q
ovf
```

不要盲目加大队列。加队列只能换延迟，不能解决持续超载。

## 当前稳定日志怎么读

48 MHz NPU、990 ms hop 下稳定日志形态：

```text
[prof] drain=461/... cyc
[prof] audio fifo_int=12288/... cyc pdm=154752 model_push=158466 net_q=66
[prof] npu_wall=63319x/... cyc npu_fw=3037xxxx/... cyc
q ~= 10000
ovf=0
```

解释：

```text
fifo_int 12288 us = 192 / 15625 Hz
npu_wall 633 ms   = 30.37M / 48 MHz
net_q 接近 0      = 生产者/消费者长期平衡
ovf=0             = 没有持续丢旧音频
```

每次推理都会打印一行结果；profile 每 10 次打印一次，避免 UART 本身成为
实时性开销源。

## 串口导出音频

`samples/irq_pdm/irq_pdm.c` 用来从串口导出原始 PCM 时，当前配置应使用：

```sh
--baudrate 460800 --sample-rate 15625
```

输出是 signed 16-bit little-endian PCM。WAV 的 sample rate 要写当前 PDM
PCM rate，不是模型的 16 kHz rate。

## 已知问题

- 性能已稳定，`ovf=0`；但识别结果仍以 `unknown` 为主，偶尔 `silence/no`。
  下一步应看实时音频质量、gain/DC、模型适配。
- 当前窗口无重叠；400 ms hop 在 48 MHz NPU 下会持续积压。
- `preproc_cycles` 和 `classify_cycles` 当前 live log 里是 0；
  可靠指标是 NPU `total_cycles` 和 CPU `npu_wall`。
- 当前 NPU wrapper 是单 clock，用 `clk_main_secure`。想让 NPU 频率高于总线，
  需要 CDC 架构改造，不是单纯改一个 clock 连接。

## Git 提交信息

Zephyr 已推送到内部 GitLab：

```text
branch: op_test
remote: git@192.168.1.4:jeff.lin/zephyr.git
```

重要提交：

```text
c38d8b661d8 Expand Coral NPU KWS handoff documentation
99111694ec5 Document live Coral NPU KWS handoff
b846f68a338 Profile live Coral NPU KWS streaming
b580dea024b test: stream NPU audio with 400ms hops
97a066b42a2 feat: add live PDM KWS with NPU ring buffer mode
```

提交身份：

```sh
git -c user.name="AndreaFrederica" -c user.email="andreafrederica@outlook.com" ...
```
