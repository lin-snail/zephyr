# Coral NPU KWS 工程改动记录（2026-07-25）

## 1. 这份文档是给谁看的

这份文档面向第一次接触本工程的人。阅读者不需要提前理解 Zephyr、
PDM 麦克风、PCM、NPU、环形缓冲区或关键词识别。

本文记录：

- 这次工作的目的；
- 当前代码所在的仓库、分支和基准提交；
- `coralnpu_kws_live` 和 `coralnpu_kws_testwav` 分别做什么；
- 本次修改了哪些文件、为什么修改；
- 如何编译；
- 编译和板上测试得到了什么结果；
- 当前仍需注意的问题。

本文中的文件路径都以 Zephyr 仓库根目录为起点。例如
`applications/coralnpu_kws_live/main.c` 是仓库内的相对路径。

---

## 2. 最终目标和结果

本次工作有两个目标。

第一个目标是建立一个 WAV 离线测试工程：

```text
预先准备好的 WAV
  -> 编译进 CPU 固件 ROM
  -> CPU 读取 PCM
  -> CPU 写入 NPU
  -> NPU 做关键词识别
  -> 音频处理结束后统一打印哪些窗口识别为 yes
```

第二个目标是修正实时麦克风工程：

```text
PDM 麦克风
  -> CPU 连续读取 PCM
  -> CPU 写入 NPU
  -> NPU 做关键词识别
  -> 串口实时打印识别结果和耗时
```

最终结果：

- 新增的 WAV 工程可以编译；
- WAV 文件可以在构建时选择；
- WAV 工程与 live 工程使用相同的 NPU 固件、窗口和 ring buffer 搬运方式；
- live 工程的 FIFO 调度改为以硬件状态为准，不再强制假设
  `FIFO0 -> FIFO1 -> FIFO0 -> FIFO1`；
- live 工程会打印每次 NPU 推理前后的 CPU 时间戳和 NPU cycle；
- live 工程已去掉 15.625 kHz 到 16 kHz 的零阶保持重采样；
- DC 去除仍然保留；
- 用户板上实测：去掉重采样后，live 工程已经可以识别 `yes`。

---

## 3. Git 仓库快照

### 3.1 仓库

```text
仓库名称：zephyr
远程名称：origin
远程地址：git@192.168.1.4:jeff.lin/zephyr.git
```

### 3.2 当前分支

```text
cmt_02
```

### 3.3 本次修改所基于的提交

```text
完整提交 ID：
b1fd2d12f83e72509a1d63a72e93b61ba8a603a1

短提交 ID：
b1fd2d12f83

提交标题：
change kws time

作者：
cmt

提交时间：
2026-07-17T20:38:10+08:00
```

重要说明：本文记录的改动目前还在 Git 工作区中，尚未创建新的 commit。
因此上面的 ID 是“本次修改开始前的基准提交”，不是包含本文全部改动的
最终提交。运行 `git describe --always --dirty` 时得到：

```text
b1fd2d12f83-dirty
```

其中 `dirty` 表示工作区有尚未提交的修改。

### 3.4 查询这些信息的命令

在仓库根目录运行：

```sh
git branch --show-current
git rev-parse HEAD
git log -1 --format='%H%n%h%n%an%n%ad%n%s' --date=iso-strict
git remote -v
git describe --always --dirty
git status --short
```

---

## 4. 初学者需要先理解的名词

### 4.1 CPU

CPU 负责运行 Zephyr 程序、读取麦克风、搬运 PCM、控制 NPU，并通过串口
打印结果。CPU 不负责执行神经网络的主要计算。

### 4.2 NPU

NPU 是专门执行神经网络的处理器。本工程中 NPU 负责：

1. 把 PCM 音频转换成语音特征；
2. 运行 micro speech 模型；
3. 输出四个分类分数：
   `silence`、`unknown`、`yes`、`no`。

### 4.3 PDM

PDM 是板载数字麦克风输出的数据格式。PDM 不能直接送给语音模型，
硬件首先用 CIC 滤波器把它转换成普通 PCM。

### 4.4 PCM

PCM 是一串有正负值的音频采样。本工程使用的单个 PCM 是 16-bit：

```text
-32768 到 32767
```

### 4.5 FIFO 和 ping-pong

FIFO 是硬件暂存数据的队列。PDM 硬件提供 FIFO0 和 FIFO1：

```text
硬件填充一个 FIFO 时，CPU 可以读取另一个 FIFO。
```

这种两个缓冲区轮换使用的方式叫 ping-pong。

每个 FIFO 满时包含：

```text
96 个 32-bit word
每个 word 包含两个 16-bit PCM
总计 192 个 PCM sample
```

### 4.6 MMIO

MMIO 表示 CPU 通过固定内存地址访问硬件。CPU 写 NPU ring buffer 时，
不是调用文件接口，而是使用 `sys_write32()` 直接写硬件地址。

### 4.7 Ring buffer

Ring buffer 是首尾相连的环形缓冲区。写到末尾后会回到开头继续写。

本工程的 NPU ring buffer 容量为：

```text
20480 samples
40960 bytes
```

CPU 和 NPU 通过 read pointer、write pointer 和状态值协调：

```text
IDLE  = 0
READY = 1
BUSY  = 2
DONE  = 3
```

### 4.8 窗口和 hop

模型不会一次处理无限长音频，而是每次处理一小段，这一小段叫窗口。
下一个窗口向前移动多少 sample，叫 hop。

当前参数：

```text
窗口：15840 samples
hop： 8960 samples
重叠：6880 samples
```

NPU 模型按 16 kHz 理解时：

```text
窗口：990 ms
hop： 560 ms
```

live 实际输入现在是 15.625 kHz，而且不重采样，因此真实麦克风时间为：

```text
窗口：1013.76 ms
hop： 573.44 ms
```

### 4.9 DC 偏置

理想 PCM 的静音中心应该接近 0，但麦克风和 CIC 可能让所有 sample 整体
偏正或偏负，这就是直流偏置。

live 工程使用一个很慢的 DC tracker 估算并减掉这个偏置：

```text
PCM_DC_TRACK_SHIFT = 8
```

在 15.625 kHz 下对应的范围大约为 9.7 Hz，主要去掉静态偏置，通常不会
明显破坏正常语音，所以本次没有删除 DC 去除。

### 4.10 增益

当前 live 软件增益：

```text
PCM_GAIN_SHIFT = 7
增益 = 2^7 = 128 倍
约 42.1 dB
```

如果放大后超过 int16 范围，程序会把数值限制到 `-32768` 或 `32767`。
这叫饱和或削波。识别再次变差时，应优先检查增益是否过大。

---

## 5. 当前两个工程的区别

### 5.1 实时麦克风工程

目录：

```text
applications/coralnpu_kws_live/
```

当前流程：

```text
PDM microphone
  -> CIC，得到 15.625 kHz PCM
  -> FIFO0/FIFO1
  -> PP_STATUS 判断哪个 FIFO 已满
  -> DC 去除
  -> 128 倍软件增益
  -> 不重采样
  -> CPU model_queue
  -> NPU ring buffer
  -> NPU 推理
  -> 串口打印 yes 和耗时
```

### 5.2 WAV 离线工程

目录：

```text
applications/coralnpu_kws_testwav/
```

当前流程：

```text
16 kHz、mono、16-bit PCM WAV
  -> 构建时嵌入 CPU ROM
  -> 运行时解析 RIFF/WAVE 头
  -> 直接读取 data chunk 中的 PCM
  -> NPU ring buffer
  -> NPU 推理
  -> 完整音频处理结束后统一打印 yes 窗口
```

WAV 工程不会对 PCM 再做：

- DC 去除；
- 128 倍增益；
- 重采样。

因此“写入 NPU 的格式和窗口相同”不等于“麦克风和 WAV 的 PCM 内容相同”。

---

## 6. 本次修改的文件

### 6.1 修改实时麦克风主程序

文件：

```text
applications/coralnpu_kws_live/main.c
```

完成了以下修改。

#### A. FIFO 调度改用 PP_STATUS

修改前，程序假设 FIFO full event 必须严格交替出现：

```text
FIFO0 -> FIFO1 -> FIFO0 -> FIFO1
```

如果某一个 event 丢失或顺序变化，线程可能一直等待错误的 FIFO。

修改后，每次读取 PDM 的 `PP_STATUS`：

```text
FLAG0 有效 -> 读取 FIFO0
FLAG1 有效 -> 读取 FIFO1
都无效     -> 休眠 1 ms 后重试
```

ISR 仍清中断并记录 event，但 event 不再决定读哪个 FIFO。这与用于
对照的历史提交 `21390634ea66eb84bd82e611348d217881d0e4e7` 中
`samples/irq_pdm/irq_pdm.c` 的调度思路一致。

#### B. 增加 NPU 推理时间日志

CPU 在设置 `RING_STATUS=READY` 前读取一次 `k_cycle_get_32()`，检测到
`RING_STATUS=DONE` 后再读取一次。

串口字段：

```text
window
yes
count
cpu_enter_cyc
cpu_exit_cyc
wall_cyc
wall_us
npu_preproc_cyc
npu_classify_cyc
npu_total_cyc
```

当前 rv_timer 约为 1 MHz，所以：

```text
1 CPU cycle 约等于 1 us
```

`wall_us` 是 CPU 从启动推理到发现推理完成的实际等待时间。
`npu_total_cyc` 是 NPU 内部 cycle；NPU 时钟约为 48 MHz。

#### C. 去掉重采样

修改前：

```text
15.625 kHz PCM
  -> 零阶保持重采样
  -> 16 kHz PCM
```

零阶保持的做法会定期复制一个 sample。

修改后：

```text
一个 PDM PCM sample
  -> DC 去除和增益
  -> 一个 model_queue sample
```

所有 resampler 状态和 `resampler_push_sample()` 已删除。

板上结果：用户确认去掉重采样后已经可以识别 `yes`。

#### D. 保留 DC 去除

DC 去除只针对很低频的基线偏置，对语音频段影响较小，因此本次保留。

### 6.2 更新 live 工程说明

文件：

```text
applications/coralnpu_kws_live/HANDOFF_zh.md
applications/coralnpu_kws_live/HANDOFF.md
```

更新内容：

- FIFO 调度方式；
- 是否重采样；
- 当前窗口和 hop；
- 15.625 kHz 下的真实时间；
- CPU/NPU 时间日志字段。

### 6.3 新增 WAV 测试工程

新增目录：

```text
applications/coralnpu_kws_testwav/
```

文件作用：

```text
CMakeLists.txt
  选择 WAV、生成字节 include、加入构建。

main.c
  解析 WAV、加载 NPU 固件、搬运 PCM、运行窗口、保存并打印结果。

prj.conf
  Zephyr 串口、控制台和主栈配置。

boards/opentitan_earlgrey.overlay
  OpenTitan Earlgrey 对应的应用 overlay。

wav_config.h.in
  CMake 生成当前 WAV 文件名所用的模板。

README.md
  WAV 工程的简短构建说明。

test1.wav
  当前默认测试音频，16 kHz、mono、16-bit PCM，约 10 秒。
```

WAV 通过 CMake 的 `generate_inc_file_for_target()` 转换成字节数组，
再由 `static const uint8_t selected_wav[]` 引用。因为它是 const 数据，
链接器将它放进 CPU 固件 ROM，而不是在运行时从磁盘读取。

默认 WAV 已同步为：

```text
applications/coralnpu_kws_testwav/test1.wav
```

CPU 写 NPU 时每次最多处理 512 samples，把两个 int16 打包成一个
32-bit word，并更新 `NPU_RING_WRITE_PTR`。首次写 15840 samples，
后续窗口每次写 8960 个新 samples。

WAV 全部处理完成后才打印：

```text
窗口编号
窗口开始时间
窗口结束时间
yes confidence
```

### 6.4 新增本次工作记录

文件：

```text
applications/CORALNPU_KWS_WORKLOG_20260725_zh.md
```

也就是当前这份文档，用于保存工程背景、Git 快照、改动、命令、结果和
已知问题。

---

## 7. NPU 固件是否相同

两个工程的 CMake 都包含：

```text
applications/coralnpu_kws/kws_firmware_manifest.h
```

因此两边使用同一个 NPU 固件 manifest、共享变量地址和模型数据。

相同项：

```text
NPU 固件
15840-sample 窗口
8960-sample hop
20480-sample ring buffer
512-sample CPU 搬运 burst
两个 int16 打包成一个 32-bit MMIO word
ring read/write pointer 推进方式
```

不同项主要位于进入 NPU 之前：

```text
live：PDM、DC、增益、实时队列
WAV：ROM 中的 16 kHz PCM，直接搬运
```

---

## 8. 编译命令

以下命令都从仓库根目录执行。

如果当前不在仓库根目录：

```sh
cd /home/user006/gitlab/zephyr
```

### 8.1 编译实时麦克风工程

首次构建或需要清理旧配置时：

```sh
pixi run west build \
  -b opentitan_earlgrey \
  applications/coralnpu_kws_live \
  -d build_coralnpu_kws_live \
  --pristine
```

增量构建：

```sh
pixi run west build -d build_coralnpu_kws_live
```

ELF 位置：

```text
build_coralnpu_kws_live/zephyr/zephyr.elf
```

### 8.2 编译默认 WAV 工程

默认使用 `applications/coralnpu_kws_testwav/test1.wav`：

```sh
pixi run west build \
  -b opentitan_earlgrey \
  applications/coralnpu_kws_testwav \
  -d build_coralnpu_kws_testwav \
  --pristine
```

ELF 位置：

```text
build_coralnpu_kws_testwav/zephyr/zephyr.elf
```

### 8.3 选择其他 WAV

WAV 必须是：

```text
未压缩 PCM
单声道
16000 Hz
16-bit
```

指定仓库内相对路径：

```sh
pixi run west build \
  -b opentitan_earlgrey \
  applications/coralnpu_kws_testwav \
  -d build_coralnpu_kws_testwav \
  --pristine -- \
  -DKWS_WAV_FILE=another.wav
```

这里的相对路径以 `applications/coralnpu_kws_testwav/` 为基准。
也可以传入 WAV 的绝对路径。

更换 WAV 后必须重新编译并重新烧录，因为 WAV 被编译进 ROM。

### 8.4 只验证 ELF 目标

配置完成后，也可以只构建 ELF：

```sh
ninja -C build_coralnpu_kws_live zephyr/zephyr.elf
ninja -C build_coralnpu_kws_testwav zephyr/zephyr.elf
```

### 8.5 本次没有记录烧录命令

本次会话完成了源码修改和 ELF 编译验证，但没有执行或确认板卡烧录工具的
命令。不要根据本文猜测烧录参数；应继续使用该硬件环境原有且已验证的
烧录流程。

### 8.6 本次验证实际使用的构建命令

本次会话使用 `/tmp` 下的临时构建目录，避免污染仓库工作区。

live 工程：

```sh
pixi run west build \
  -b opentitan_earlgrey \
  applications/coralnpu_kws_live \
  -d /tmp/build_coralnpu_kws_live \
  --target zephyr/zephyr.elf

ninja -C /tmp/build_coralnpu_kws_live zephyr/zephyr.elf
```

WAV 工程：

```sh
pixi run west build \
  -b opentitan_earlgrey \
  applications/coralnpu_kws_testwav \
  -d /tmp/build_coralnpu_kws_testwav_doc \
  --pristine \
  --target zephyr/zephyr.elf

ninja -C /tmp/build_coralnpu_kws_testwav_doc zephyr/zephyr.elf
```

最终两个 `ninja ... zephyr/zephyr.elf` 命令均返回成功，结果见下一节。

---

## 9. 编译结果

### 9.1 live 工程

编译和链接通过：

```text
Memory region         Used Size  Region Size  %age Used
ROM                    412340 B         1 MB     39.32%
RAM                     49776 B        64 KB     75.95%
IDT_LIST                    0 B         4 KB      0.00%
```

### 9.2 WAV 工程

使用默认 `test1.wav` 编译和链接通过：

```text
Memory region         Used Size  Region Size  %age Used
ROM                    730160 B         1 MB     69.63%
RAM                      7456 B        64 KB     11.38%
IDT_LIST                    0 B         4 KB      0.00%
```

WAV 工程 ROM 使用量更大，是因为约 320 KB 的 WAV 被直接嵌入 ROM。

---

## 10. 板上时间结果

实际串口日志示例：

```text
window=7 yes=0 count=0 cpu_enter_cyc=5144301 cpu_exit_cyc=5780222 wall_cyc=635921 wall_us=635921 npu_preproc_cyc=0 npu_classify_cyc=0 npu_total_cyc=30491865
window=8 yes=0 count=0 cpu_enter_cyc=5794284 cpu_exit_cyc=6428637 wall_cyc=634353 wall_us=634353 npu_preproc_cyc=0 npu_classify_cyc=0 npu_total_cyc=30447125
window=9 yes=0 count=0 cpu_enter_cyc=6442255 cpu_exit_cyc=7077537 wall_cyc=635282 wall_us=635282 npu_preproc_cyc=0 npu_classify_cyc=0 npu_total_cyc=30457521
```

三次 CPU wall time：

```text
635.921 ms
634.353 ms
635.282 ms
平均约 635.185 ms
```

按 48 MHz NPU 时钟换算，`npu_total_cyc` 平均对应约 634.7 ms，
与 CPU wall time 基本一致。这说明：

- CPU 成功启动 NPU；
- NPU 成功完成推理；
- READY/DONE 握手正常；
- `npu_total_cyc` 可用；
- CPU 轮询带来的额外误差约在 1 ms 内。

当前 `npu_preproc_cyc` 和 `npu_classify_cyc` 仍为 0，说明当前 NPU 固件
没有正确提供这两个分阶段计数。判断总耗时时应使用：

```text
wall_us
npu_total_cyc
```

---

## 11. 当前仍需注意的问题

### 11.1 live 实际不是 16 kHz

去掉重采样后，live 把 15.625 kHz PCM 直接交给标称 16 kHz 的模型。
采样率差约 2.34%。当前实测识别效果变好，因此保留了这个状态，但它是
需要明确记录的模型输入差异。

### 11.2 NPU 比音频 hop 慢

当前：

```text
NPU 推理约 635 ms
实际麦克风 hop 约 573.44 ms
```

再加上约 14 ms 的 CPU 搬运/准备时间，完整处理周期约 649 ms。
处理速度仍慢于新音频产生速度，长时间运行时 `model_queue` 可能积压并
溢出。短时间识别成功不代表长时间一定不会丢数据。

### 11.3 live 增益较大

当前软件增益是 128 倍。如果出现削波、噪声大或识别再次变差，可以优先
A/B 测试：

```c
PCM_GAIN_SHIFT = 6  // 64倍
```

不要同时修改增益、DC、窗口和模型，否则无法判断究竟是哪一项产生效果。

### 11.4 DC 去除暂时保留

当前没有记录 live 原始 PCM 的长期平均值，因此无法用实测数据证明
DC 偏置到底有多大。基于滤波器只影响约 10 Hz 以下内容，本次选择保留。
如果以后要验证，应只切换 DC 去除这一项，并导出送入 NPU 前的最终 PCM
进行对比。

### 11.5 工作区尚未提交

交接前应先检查：

```sh
git status --short
git diff --check
git diff
```

确认 WAV、源码和本文档都属于准备提交的内容后，再由负责人决定 commit
标题、是否提交二进制 WAV、以及是否推送到远程仓库。

---

## 12. 建议的新手验证顺序

不要一上来同时修改很多参数。建议按下面顺序操作。

1. 不改代码，编译 `coralnpu_kws_testwav`。
2. 烧录后确认 `test1.wav` 可以输出合理的 yes 窗口。
3. 编译并烧录 `coralnpu_kws_live`。
4. 对着麦克风说 `yes`，确认串口出现 `yes=1`。
5. 查看 `wall_us` 是否仍约为 635000。
6. 连续运行一段时间，观察识别是否随时间恶化。
7. 如果开始正常、后来变差，优先排查 model queue 积压。
8. 如果一直很差，先检查增益和最终 PCM 音质。
9. 每次只改一个变量，记录修改前后的日志。

这样才能区分问题来自：

```text
麦克风/PDM
音频幅度或削波
DC 偏置
采样率处理
实时队列积压
CPU/NPU 握手
NPU 运算
模型本身
```
