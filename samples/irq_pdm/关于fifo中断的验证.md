# fifo中断验证

## 1. 文档目的

本文档不是产品功能说明，而是本次 `samples/irq_pdm` 联调版本的验证边界说明。

这版代码的核心目标是验证两件事：

- `PDM ping-pong FIFO` 的交叉采样和交叉排空是否按中断机制正常工作
- `PDM DATA0 -> PCM -> UART` 的连续数据搬运链路是否打通
- 中断有没有按预期触发
- 数据是不是按预期从 PDM FIFO 被搬到 UART

## 2. 本次验证结论

当前版本验证的是 `PDM ping-pong FIFO interrupt flow`，不是完整音频质量验收。

已经明确的结论是：

- PDM 侧采用 `FIFO0 / FIFO1` 交替工作的 ping-pong 机制
- `pp_fifo0_full` 和 `pp_fifo1_full` 分别通过独立中断通知软件
- 软件不是轮询 FIFO，而是等待中断后再排空对应 FIFO
- FIFO 中的 PCM 数据会被拆成 `16-bit sample` 后连续送到 UART
- UART 发送已经改成 `TX interrupt-driven`
- 当前 DATA0 输出目标为 `mono / signed 16-bit / little-endian / about 15625 Hz`

## 3. 当前硬件和采样参数

当前参数前提如下：

- PDM 源时钟：`12 MHz`
- `clk_div = 5`
- 时钟公式：`PDM_CLK = 12 MHz / (2 * (clk_div + 1))`
- 计算结果：`PDM_CLK = 1 MHz`
- `OSR = 64`
- PCM 采样率：`1000000 / 64 = 15625 Hz`

结论：

- 当前不是严格 `16000 Hz`
- 当前是约 `15.625 kHz`
- 这是在现有分频公式下接受的约 `16 kHz` 配置

## 4. 中断验证的真实对象

这次要验证的不是“麦克风有没有声音”这么简单，而是下面这条数据路径是否成立：

```text
PDM DATA0
  -> PDM CIC / decimation
  -> ping-pong FIFO0 / FIFO1 交替写入
  -> FIFO full interrupt
  -> ISR 置位事件
  -> 主循环等待事件后排空对应 FIFO
  -> 取出 32-bit word
  -> 拆成两个 16-bit PCM sample
  -> PCM 条件处理
  -> UART TX ring buffer
  -> UART TX interrupt
  -> 串口输出
```

如果这条链路成立，就说明：

- PDM 侧硬件在持续产出 PCM
- ping-pong FIFO 的交替切换在工作
- 中断到主循环的交接在工作
- FIFO 数据搬运到 UART 的软件链路在工作

## 5. PDM ping-pong FIFO 是怎么工作的

当前代码验证的是典型的 ping-pong 模式。

行为模型如下：

- 硬件不会只用一个 FIFO 持续写
- 硬件会在 `FIFO0` 和 `FIFO1` 之间交替填充
- 当某个 FIFO 填满后，硬件切到另一个 FIFO 继续写
- 同时对刚填满的 FIFO 触发一个 full 中断
- 软件收到中断后，去排空刚刚填满的那个 FIFO

也就是：

```text
硬件填 FIFO0 -> FIFO0 满 -> 触发 pp_fifo0_full -> 硬件切去填 FIFO1
软件排空 FIFO0

硬件填 FIFO1 -> FIFO1 满 -> 触发 pp_fifo1_full -> 硬件切去填 FIFO0
软件排空 FIFO1
```

这就是本文所说的“交叉采样”或“交叉排空”。

准确一点说：

- 硬件在交替写两个 FIFO
- 软件在中断驱动下交替读两个 FIFO

## 6. 代码里已经写了中断交叉采样逻辑

当前代码里，这部分不是口头假设，而是已经明确实现了。

已实现的关键点包括：

- `pp_fifo0_full` 对应独立 ISR
- `pp_fifo1_full` 对应独立 ISR
- ISR 里先清 `INTR_STATE`
- ISR 再通过 `k_event_set()` 通知主循环
- 主循环通过 `pp_wait_full()` 阻塞等待指定 FIFO 的 full 事件
- 主循环每次只排空当前应该到来的那个 FIFO
- `expect_fifo = p % 2`，按 `0 -> 1 -> 0 -> 1` 顺序交替等待

因此，这版程序的核心不是“死循环读 FIFO”，而是：

`等待 FIFO 满中断 -> 排空对应 FIFO -> 等下一次另一个 FIFO 满中断`

## 7. 详细数据移动说明

### 7.1 PDM 到 FIFO

`DATA0` 的 PDM bitstream 进入 PDM 硬件后，经过内部 `CIC / OSR64` 降采样，生成 PCM 数据。

这些 PCM 数据不会直接到 UART，而是先进入 ping-pong FIFO。

FIFO 组织方式是：

- 单次软件读取粒度是 `32-bit word`
- 每个 `word` 里打包两个连续的 `16-bit sample`

格式如下：

```text
word[15:0]   = sample0
word[31:16]  = sample1
```

### 7.2 FIFO 满到 ISR

当硬件把当前活动 FIFO 填满后：

- 如果当前满的是 `FIFO0`，触发 `pp_fifo0_full`
- 如果当前满的是 `FIFO1`，触发 `pp_fifo1_full`

ISR 做的事情非常明确：

- 清除对应的 PDM 中断状态位
- 不在 ISR 里大规模搬数据
- 只通过 `k_event` 把“哪个 FIFO 满了”的事实交给主循环

这样做的原因是：

- ISR 要尽量短
- 真正的数据排空在主循环做，更稳妥

### 7.3 主循环排空 FIFO

主循环不是轮询状态寄存器刷 FIFO，而是阻塞等待事件。

流程如下：

1. 等待 `FIFO0 full` 或 `FIFO1 full`
2. 根据当前轮次确定应当排空哪个 FIFO
3. 读取该 FIFO 的 `RDATA`
4. 连续读取 `96` 个 `32-bit word`
5. 每个 `word` 拆成两个 `16-bit sample`
6. 对 sample 做条件处理
7. 写入 UART 发送路径

这里有一个关键结论：

- 一个 FIFO 满批次不是 96 个 sample
- 而是 `96 words = 192 samples`

### 7.4 PCM 到 UART

每个拆出来的 `16-bit sample` 会按 little-endian 发送：

```text
byte0 = sample[7:0]
byte1 = sample[15:8]
```

发送链路不是 `printk` 文本输出，而是：

- sample 转成 2 个字节
- 字节进入 UART TX ring buffer
- UART TX 中断从 ring buffer 取数据
- 驱动调用 `uart_fifo_fill()` 把字节写入 UART 硬件 FIFO

因此当前串口线上看到的是：

- 原始二进制流
- 不是 ASCII
- 不是十六进制文本
- 不是带换行的日志

## 8. 为什么 FIFO 是 32 位，但输出仍然是 16-bit PCM

这里最容易被误解。

要区分两件事：

- FIFO 的存储读取粒度
- 实际音频 sample 位宽

当前情况是：

- FIFO 读取粒度确实是 `32-bit`
- 但每个 `32-bit word` 里装的是两个 `16-bit sample`

所以：

- FIFO 是 `32-bit` 宽，不等于音频就是 `32-bit`
- 只要软件按两个 `16-bit` sample 正确拆包，输出就是 `16-bit PCM`

## 9. 当前版本已经证明了什么

当前版本如果运行现象正常，能证明的是：

- PDM 硬件确实在产出数据
- ping-pong FIFO 交替工作成立
- FIFO 满中断路径成立
- ISR 到主循环的事件交接成立
- 主循环能把 FIFO 数据批量搬出来
- UART 能持续发送 PCM 二进制流

这已经足以证明：

- 本次“中断验证”的主目标是成立的

## 10. 当前版本不能单独证明什么

下面这些结论，不能只靠“有中断、有数据、有波形”直接推出：

- 麦克风声音保真度已经达标
- 音质已经满足项目最终要求
- 增益参数已经最优
- 直流偏置已经最优消除
- 上位机抓包绝对零丢字节
- 录到的 WAV 一定主观可听效果优秀

也就是说：

- 中断链路验证通过
- 不等于音频质量验收通过

## 11. 为什么会出现“看得到变化但听不到明显声音”

这个现象不能直接否定中断验证结果。

因为“中断链路工作正常”和“回放听起来明显”是两个层级的问题。

即使中断链路完全正确，仍然可能因为以下原因导致听感很差：

- `CIC_SHIFT` 过大，交流分量幅度太小
- 直流偏置过大，波形整体漂移
- 软件增益不足
- WAV 写入参数错误
- 抓串口时有丢字节
- 上位机把二进制流按错误位宽或错误字节序解析
- 麦克风本体、供电、走线、接地存在问题

因此：

- “有变化”可以证明链路有响应
- “没听清楚”不能直接证明中断链路有 bug

## 12. 不应直接归咎于本侧代码的情况

以下情况不能直接判定为 `irq_pdm.c` 代码错误：

- 上位机把二进制流当文本抓取
- 串口流中途丢字节，导致 sample 边界错位
- WAV 用了错误参数，如 `8-bit`、`stereo`、`big-endian`
- 麦克风硬件接线、供电或时钟条件异常
- 只依据“主观听感不好”否定中断链路
- 把 FIFO 是 `32-bit` 宽误解为输出不是 `16-bit PCM`

## 13. 一句话结论

当前版本的主要验证对象已经明确：

`验证 PDM ping-pong FIFO 在中断驱动下的交替填充、交替通知、交替排空，以及 DATA0 PCM 数据经 FIFO 搬运后通过 UART 连续输出。`

如果后续出现问题，应先区分：

- 是“中断搬运链路失败”
- 还是“音频幅度/解码/硬件条件导致听感不好”

这两类问题不能混为一谈。
