# BYPASS EIF — HCI 直通注入 计划书 v1

> 状态: **设计稿 / 待评审**  (本文件只做设计与可行性论证,不动任何代码)
> 作者: Claude(架构师)  日期: 2026-07-27
> 范围: `zephyr/modules/hal_ceva_btdm/porting/` + `zephyr/drivers/bluetooth/hci/hci_ceva_btdm.c`
> 关联文档: `PORTING_ARCHITECTURE.md`、`PORTING_LAYER_BRIEFING_v1.md`、`IMPLEMENTATION_REPORT.md`

---

## 0. TL;DR(给老板的一页纸)

**一句话**:现在 Host 给 CEVA 的 HCI 包,要先拆成字节流塞进 1KB 环形缓冲,CEVA 线程再用 H4TL
状态机一字一字重组回包——这是为了"假装走 UART"。本计划提出在 porting 层另开一条**结构化直通**:
Host 直接把"一个完整的 HCI 命令/ACL 包"排进队列,CEVA 线程取出后**直接喂给 `hci_cmd_received()`**,
跳过"包→字节→包"的来回拆装。

**收益**(诚实评估):
- 路径更短、语义更干净、每个包省一次"拆/装"的拷贝和状态机开销。
- 队列里是**结构化条目**(能直接读 opcode),比字节流环形缓冲好调试。
- 为未来高频 ISO(LE Audio)留出更宽的入口(但**当前项目不需要**)。

**代价/风险**:
- 失去 H4TL 的字节流级保护(失步恢复、流控)——结构化入口其实**更不容易失步**,但要自己加参数校验。
- 直接调 `hci_cmd_received` / `hci_acl_tx_data_received` 把我们和 CEVA 内部 API 耦合得更紧。
- 线程安全是**头号难点**:CEVA 是单线程内核,Host 线程绝对不能直接调 CEVA,必须"排队 + 按门铃"。

**结论**:技术上可行,线程安全模型已经清楚(见第 7 节)。但**对当前 BLE connect + 数据通道收益很小**,
建议作为"可观测性与未来 ISO 准备"的改进项,**优先级低于**当前 bring-up 工作。详见第 13 节决策建议。

---

## 1. 名词与缩写

| 缩写 | 全称 / 含义 |
|------|-------------|
| HCI  | Host-Controller Interface(主机-控制器接口) |
| H4   | HCI over UART 的成帧协议(类型字节 + 头 + 负载) |
| H4TL | H4 Transport Layer,CEVA 里负责"字节流 ↔ HCI 帧"的状态机 |
| EIF  | External Interface,CEVA 对外的收发抽象(`struct rwip_eif_api`) |
| h2c  | Host → Controller(下行) |
| c2h  | Controller → Host(上行) |
| ke   | CEVA 的微内核(Kernel Event),消息驱动调度器 |
| lld  | Link Layer Driver,真正摸硬件的软件层 |
| ISO  | Isochronous,等时通道(LE Audio 的 CIS/BIS) |
| 环形缓冲 | ring buffer,先进先出的字节环 |
| 二值信号量 | max=1 的信号量,多次唤醒只记一次"有活" |

---

## 2. 背景与动机

### 2.1 我们现在的做法:"假装走 UART"

CEVA 原生设计是 **Host 通过物理 UART 把 H4 字节流喂给 Controller**。所以 CEVA 软件栈最底层有一条
H4TL 状态机([h4tl.c:73-82](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/h4tl/src/h4tl.c)),
专门干"从字节流重组出 HCI 包"的活。

但我们的 Zephyr Host 和 CEVA Controller **跑在同一个进程里**——完全可以用函数调用,根本不需要 UART。
于是 porting 层做了一个**虚拟 EIF**([ceva_port_eif.c](../porting/ceva_port_eif.c)):用 1KB 的环形缓冲
假装是"UART 收到的字节",让 CEVA 的 H4TL 照常工作。

**问题**:Host 手里明明是**一个完整的结构化 HCI 包**(opcode + 长度 + 参数),却要:
1. 拆成字节流(type、opcode 低字节、opcode 高字节、paramlen、param……)
2. 塞进环形缓冲
3. CEVA 线程被唤醒,H4TL 状态机再一字一字**拼回来**
4. 拼完整帧才调 `hci_cmd_received`

这是一次"包 → 字节 → 包"的往返。在系统设计上有点绕,但**它工作得很好**,这就是它至今没改的原因。

### 2.2 为什么要考虑 bypass

动机分几层(按重要性):

1. **语义清晰**:结构化包走结构化入口,比"假装字节流"更直观,新人看代码少绕一个弯。
2. **可观测性**:inject 队列里能直接看到 opcode,而环形缓冲里只有字节,调试时要多一步解析。
3. **省一点开销**:每包省一次拆装拷贝 + 状态机跑。对单包影响微乎其微,但对**高频小包**(未来 ISO
   每 7.5ms 一帧)有意义。
4. **架构选项**:给"Host 和 Controller 同进程"这种部署一个更直接的通道,不必被 UART 原语绑架。

**反方观点**(必须摆在台面上):当前环形缓冲方案是**经过验证、正在跑通的**。BLE connect 全流程依赖
它。任何改动都有回归风险。如果收益不大,改它就是"为了好看而冒险"。**这是老板评审时要权衡的核心**。

---

## 3. 当前架构剖析(改之前长什么样)

### 3.1 总体数据流(h2c + c2h 双向)

```
================== h2c: Host -> Controller(下行)==================

 Zephyr Host 进程                               CEVA 单线程
 +-------------------------+                    +-------------------------------+
 | bt_send(buf)            |                    |  h4tl 状态机 -> hci 路由      |
 |  -> hci_drv .send       |                    |   ^        -> ke task         |
 +-----------+-------------+                    +---+----------------------------+
             |                                      |
             | ceva_hci_send [hci_ceva_btdm.c:341]  | (CEVA 线程被唤醒后从这里读)
             |   type 翻译  L347                    |
             |   h2c_push x2 L383/385               |
             v                                      |
 +-----------------------------+                    |
 | ceva_port_eif_h2c_push      |                    |
 |  [ceva_port_eif.c:159]      |                    |
 |    ring_buf_put(h2c_rb,...) |---+                |
 |    sched_wake()        L191 |   |   +-------------------+
 +-----------------------------+   +-->| h2c_rb (1KB 环形) |
             |                        |   [ceva_port_eif   |
             | k_sem_give             |    .c:53-54]       |
             v                        |   +-------+---------+
 +-------------------------+          |           |
 | ceva_port_sched_sem     |<---------+           | eif_read
 |  (二值门铃) [ke.c:41]   |                      | [ceva_port_eif.c:91]
 +-----------+-------------+                      v
             | k_sem_take            +----------------------+
             v                       | h4tl RX 状态机      |
 +-------------------------+         | START->HDR->PAYL    |
 | ceva 线程 [ke.c:76]     |         | [h4tl.c:306-351]    |
 |  for(;;){               |         +----------+-----------+
 |    k_sem_take(sem);     |<-------------------+ 完整一帧
 |    rwip_schedule(); L91 |        hci_cmd_received [h4tl.c:430]
 |  }                      |        hci_acl_tx_data_received [h4tl.c:843]
 +-------------------------+                    |
             |                                  v
             |          hci.c 路由 -> ke_msg [hci.c:1175] -> task -> driver -> sch -> EM -> HW


================== c2h: Controller -> Host(上行)==================

 CEVA 内部事件                                  Zephyr Host 进程
 +-------------------------------+              +-------------------------+
 | hci_send_2_host -> h4tl 组帧  |              | bt_hci_recv (BT core)   |
 |  eif_write [ceva_port_eif     |              |   ^                     |
 |   .c:120]                     |              |   | d->recv [L213]       |
 +-----------+-------------------+              +---+---------------------+
             | 字节流                                ^
             v                                      |
 +-----------------------------+                    |
 | g_c2h.cb = c2h_feed         |                    |
 |  [hci_ceva_btdm.c:221]      |---- 重组完整帧 ----+
 |  字节流 -> HCI 帧 (状态机)   |   (PARSE_TYPE/HDR/PAYL)
 +-----------------------------+
```

### 3.2 逐函数追踪(h2c 下行,精确到行)

| 步 | 函数 / 位置 | 干了什么 |
|----|-------------|----------|
| 1 | `bt_send(buf)` → `.send = ceva_hci_send` [hci_ceva_btdm.c:398](../../drivers/bluetooth/hci/hci_ceva_btdm.c) | Zephyr BT core 调驱动的 send |
| 2 | `ceva_hci_send` [L341-393](../../drivers/bluetooth/hci/hci_ceva_btdm.c) | 入口。L347-358 把 BT_BUF_CMD/ACL_OUT/ISO_OUT 翻译成 H4 类型字节 |
| 2a | (特例) HCI_Reset loopback [L360-381](../../drivers/bluetooth/hci/hci_ceva_btdm.c) | 已有的 **bypass 先例**:不送 CEVA,直接合成 Command Complete 事件经 c2h_feed 回吐。这是"绕过 EIF"的现存证据 |
| 3 | `ceva_port_eif_h2c_push(&type, 1)` [L383](../../drivers/bluetooth/hci/hci_ceva_btdm.c) | 先压 1 字节类型 |
| 4 | `ceva_port_eif_h2c_push(buf->data, buf->len)` [L385](../../drivers/bluetooth/hci/hci_ceva_btdm.c) | 再压 N 字节负载 |
| 5 | `ceva_port_eif_h2c_push` [ceva_port_eif.c:159-193](../porting/ceva_port_eif.c) | `ring_buf_put(&h2c_rb, data, len)` 塞字节环;`try_complete_read_locked` 若 h4tl 正挂着 pending read 就直接喂;**L191 `ceva_port_sched_wake()`** 按门铃 |
| 6 | `ceva_port_sched_wake` [ceva_port_ke.c:63-67](../porting/ceva_port_ke.c) | 只 `k_sem_give(&ceva_port_sched_sem)`,中断里也能调,**不跑调度器** |
| 7 | ceva 线程 [ceva_port_ke.c:76-93](../porting/ceva_port_ke.c) | `for(;;){ k_sem_take(sem,FOREVER); rwip_schedule(); }` 醒来跑调度 |
| 8 | `rwip_schedule` [rwip.c:982-992](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/rwip/src/rwip.c) | L990 `ke_event_schedule()` 处理已排队事件;间接触发 h4tl 把环形缓冲里的字节读出来 |
| 9 | `eif_read` [ceva_port_eif.c:91-118](../porting/ceva_port_eif.c) | CEVA 通过虚拟 EIF 的 read 回调从 h2c_rb 取字节 |
| 10 | h4tl RX 状态机 [h4tl.c:306-351](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/h4tl/src/h4tl.c) | `RX_START → RX_HDR → RX_PAYL`:先读 1 字节类型,再读头部,再读负载 |
| 11 | `hci_cmd_received(opcode, len, payload)` [h4tl.c:430](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/h4tl/src/h4tl.c) | 一帧重组完整,h4tl 调它进 HCI 层(`hci_acl_tx_data_received` 同理 [h4tl.c:843](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/h4tl/src/h4tl.c)) |
| 12 | hci.c 路由 [hci.c:1102/1117/1141](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/ip/hci/src/hci.c) | 按 opcode 选 `dest = TASK_LM/LLM/LLC` |
| 13 | `ke_msg_send(param)` [hci.c:1175](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/ip/hci/src/hci.c) | 打包成 ke 消息扔进任务队列 |

**关键观察**:第 3-11 步就是"包 → 字节 → 字节 → 包"的往返。bypass 想砍掉的就是第 5-11 步里的环形缓冲和 H4TL 状态机。

### 3.3 关键数据结构(现状)

```c
// ceva_port_eif.c:53-54  —— 1KB 字节环形缓冲
#define H2C_BUF_SIZE 1024;
RING_BUF_DECLARE(h2c_rb, H2C_BUF_SIZE);

// ceva_port_eif.c:137-142  —— 假装是 UART 的 EIF
const struct rwip_eif_api g_fake_eif = {
    .read    = eif_read,     // CEVA 从环形缓冲"收字节"
    .write   = eif_write,    // CEVA 往这里"发字节"(c2h)
    .flow_on = ...,
    .flow_off= ...,
};

// ceva_port_eif.c:147-153  —— weak 覆盖,让 CEVA 用我们的假 EIF
__attribute__((weak)) const struct rwip_eif_api *rwip_eif_get(uint8_t idx) {
    return &g_fake_eif;
}
```

### 3.4 线程模型(铁律,来自 ceva_port_ke.c)

这是 bypass 设计的地基,逐条列死:

| 事实 | 位置 | 含义 |
|------|------|------|
| **所有 CEVA 工作**跑在**单一专用线程** | [ceva_port_ke.c:8](../porting/ceva_port_ke.c) | CEVA 内核状态只在这一个线程里碰 |
| 二值信号量 `ceva_port_sched_sem`(init=0, max=1) | [ceva_port_ke.c:41](../porting/ceva_port_ke.c) | 多次唤醒合并成一次"有活"通知 |
| `ceva_port_sched_wake()` = `k_sem_give()` | [ceva_port_ke.c:63-67](../porting/ceva_port_ke.c) | 只按门铃,不干活,**中断里可调** |
| 线程主循环 `take(sem) → rwip_schedule()` | [ceva_port_ke.c:87-92](../porting/ceva_port_ke.c) | 醒来就把积压工作一次干完 |
| grep mutex/semaphore 在 ke/ 下为空 | (CEVA 内核) | CEVA 自身**没有锁**,完全靠单线程串行化 |
| 临界区用 `GLOBAL_INT_DISABLE()` | ke_msg.c:74 等 | 关中断保护队列操作 |

**推论(bypass 必须遵守)**:
- Host 线程**绝对不能**直接调 `hci_cmd_received` / `hci_acl_tx_data_received`——那是 CEVA 内核入口,在 Host 线程调会撕裂单线程假设。
- 唯一安全的方式:**Host 线程把活儿排进队列 + 按门铃 → ceva 线程醒来后在它自己的上下文里调**。
- 这正是现有 `h2c_push → sched_wake` 做的事,bypass 只是**换一种排队内容**(结构化条目 vs 字节流)。

---

## 4. bypass 目标设计(改完之后长什么样)

### 4.1 设计原则

1. **不改 CEVA vendor 源码**(CLAUDE.md 硬约束)。只调它的导出 API(`hci.h` 里声明的函数)。
2. **复用现有线程模型**:不新建线程,不新建同步原语,继续用 `ceva_port_sched_sem` 这个门铃。
3. **保留 EIF 作为后路**:H4TL 在 `rwip_init` 里会被 `h4tl_init`([rwip.c:781/783](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/rwip/src/rwip.c))初始化,不能不让它初始化。bypass 后 EIF 仍然存在,只是**不走流量**(成为闲置备用通道)。
4. **可灰度、可回滚**:bypass 与环形缓冲两条路并存,用一个 Kconfig 开关切换,出问题立刻能切回去。

### 4.2 bypass 后的数据流(目标)

```
================== h2c bypass: Host -> Controller(下行)==================

 Zephyr Host 进程                               CEVA 单线程
 +-------------------------+                    +-------------------------------+
 | bt_send(buf)            |                    | hci(直接入口) -> ke task      |
 |  -> hci_drv .send       |                    |   ^                 -> driver |
 +-----------+-------------+                    +---+----------------------------+
             |                                      |
             | ceva_hci_send(改) [hci_ceva_btdm.c]  | hci_cmd_received
             |   type 翻译                          |  [hci.h:312]
             |   ceva_port_hci_inject() ----+       | hci_acl_tx_data_received
             |     (结构化条目,不压字节)    |       |  [hci.h:337]
             +------------------------------+       |   (跳过 h4tl)
                                                   |
 +-------------------------------+                 |
 | ceva_port_hci_inject          |                 |
 |  [新文件 ceva_port_hci.c]     |                 |
 |    入口参数校验(opcode/handle)|                 |
 |    构造 inject 条目(拷贝)    |                 |
 |    k_fifo_put(条目)  [线程安全]|                |
 |    sched_wake()  [ke.c:63] ---+---> 门铃        |
 +-------------------------------+      |          |
                                       v          |
 +-------------------------------+      |          |
 | ceva 线程 [ke.c:76]           |      |          |
 |  for(;;){                     |<-----+          |
 |    k_sem_take(sem);           |                 |
 |    drain_inject_queue();  ----+-----------------+
 |    rwip_schedule();           |   取条目 -> 调 hci_cmd_received/hci_acl_tx_data_received
 |  }                            |   (均在 ceva 线程上下文,线程安全)
 +-------------------------------+


================== c2h: 维持现状(Phase 1 不动)==================
   仍走 eif_write [ceva_port_eif.c:120] -> c2h_feed [hci_ceva_btdm.c:221] -> bt_hci_recv
   (c2h 的字节流重组保留;Phase 2 再考虑 hook hci_send_2_host,见第 12 节)
```

### 4.3 核心数据结构(新增)

```c
// 新文件: ceva_port_hci.c / ceva_port_hci.h

// 一条 inject 队列条目:一个完整的结构化 HCI 包
struct ceva_hci_inject_entry {
    uint8_t  type;       // H4_CMD(0x01) / H4_ACL(0x02) / H4_ISO(0x05)
    uint16_t meta;       // CMD: opcode;  ACL/ISO: handle|flags_bf
    uint16_t len;        // payload 字节数
    /* payload 紧跟在后面(柔性数组 / 或指向独立缓冲) */
    uint8_t  payload[];  // C99 柔性数组成员
};

// 队列:复用 Zephyr 的 k_fifo(自带 spinlock,跨线程 push 安全)
K_FIFO_DEFINE(ceva_hci_inject_fifo);
```

### 4.4 bypass 目标函数(CEVA 导出,我们直接调)

| CEVA 导出函数 | 声明位置 | 作用 | 对应 H4 类型 |
|---------------|----------|------|-------------|
| `hci_cmd_received(opcode, length, payload)` | [hci.h:312](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/ip/hci/api/hci.h) | 下行命令入口 | H4_CMD (0x01) |
| `hci_acl_tx_data_received(hdl_flags, datalen, payload)` | [hci.h:337](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/ip/hci/api/hci.h) | 下行 ACL 数据入口 | H4_ACL (0x02) |
| `hci_evt_received(code, length, payload)` | [hci.h:408](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/ip/hci/api/hci.h) | **上行**事件入口(仅 Phase 2 c2h bypass 用) | H4_EVT (0x04) |

> 注意:ISO(0x05)在当前 CEVA 版本里**没有独立的 `hci_iso_tx_data_received` 导出**,
> 走的是 ACL 同一条入口或经 lld 专项处理。Phase 1 先覆盖 CMD + ACL,ISO 留待确认(见第 11 节风险 R5)。

---

## 5. 改动清单(逐文件,精确到函数)

### 5.1 新增文件

| 文件 | 职责 |
|------|------|
| `porting/ceva_port_hci.c` | inject 队列实现:`ceva_port_hci_inject()`、`ceva_port_hci_drain()` |
| `porting/include/ceva_port_hci.h` | 上述函数的对外声明 + `ceva_hci_inject_entry` 结构 |

### 5.2 修改文件

#### A. `porting/include/ceva_port.h`
- 新增对外声明:`ceva_port_hci_inject()`、`ceva_port_hci_drain()`。
- 这是 porting 层的"总头文件",bypass 接口在这里统一导出。

#### B. `porting/ceva_port_ke.c`(挂 drain 钩子)
- **改 `ceva_thread_entry`** [L76-93](../porting/ceva_port_ke.c):在 `k_sem_take` 之后、`rwip_schedule()` 之前,调用 `ceva_port_hci_drain()`。
- 为什么放这里:drain **必须在 ceva 线程上下文执行**(线程安全的硬要求),而 `ceva_thread_entry` 就是 ceva 线程的主循环,是最自然的挂载点。
- **解耦设计**:为了不让 ke.c 硬依赖 hci.c,建议在 ke.c 里暴露一个**弱符号 pre-schedule hook**:

  ```c
  __attribute__((weak)) void ceva_port_pre_schedule_hook(void) { /* 默认空 */ }
  static void ceva_thread_entry(...) {
      for (;;) {
          k_sem_take(&ceva_port_sched_sem, K_FOREVER);
          ceva_port_pre_schedule_hook();   // bypass 的 drain 挂这里
          rwip_schedule();
      }
  }
  ```
  然后 `ceva_port_hci.c` 里强定义这个 hook,内部调 `ceva_port_hci_drain()`。ke.c 完全不知道 hci 的存在。

#### C. `drivers/bluetooth/hci/hci_ceva_btdm.c`(改 send 入口)
- **改 `ceva_hci_send`** [L341-393](../../drivers/bluetooth/hci/hci_ceva_btdm.c):
  - 保留 L347-358 的 type 翻译。
  - 保留 L360-381 的 HCI_Reset loopback(已有的 bypass 先例,不动)。
  - **替换 L383-385 的两次 `h2c_push`**,改成一次结构化 inject:

    ```c
    // 原来(字节流):
    // err = ceva_port_eif_h2c_push(&type, 1);
    // if (err == 0) err = ceva_port_eif_h2c_push(buf->data, buf->len);

    // bypass(结构化):
    if (type == H4_CMD) {
        uint16_t opcode = sys_get_le16(&buf->data[0]);
        err = ceva_port_hci_inject(H4_CMD, opcode, buf->data + 3, buf->len - 3);
    } else { /* H4_ACL / H4_ISO */
        uint16_t hdl_flags = sys_get_le16(&buf->data[0]);
        err = ceva_port_hci_inject(type, hdl_flags, buf->data + 4, buf->len - 4);
    }
    ```

#### D. `porting/ceva_port_eif.c`(保留,不动主逻辑)
- **不删** `g_fake_eif` / `rwip_eif_get` / `h2c_rb`:H4TL 在 `rwip_init` 里仍会 `h4tl_init`([rwip.c:781/783](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/rwip/src/rwip.c)),需要 EIF 存在。只是 h2c 流量不再走 `h2c_rb`,环形缓冲变成闲置。
- c2h 方向(`eif_write` → c2h_feed)Phase 1 **完全保留**。

#### E. Kconfig(开关)
- 新增 `CONFIG_CEVA_PORT_HCI_BYPASS_EIF`(默认 **n**)。
- `ceva_hci_send` 里用 `#if IS_ENABLED(CONFIG_CEVA_PORT_HCI_BYPASS_EIF)` 在两条路径间切换,保证可回滚。

### 5.3 不需要改的地方

- **CEVA vendor 源码**(`CEVA_BT5.2/...` 下所有):一行都不碰。
- `h4tl.c` / `hci.c` / `rwip.c`:不动,它们照常工作,只是 bypass 路径绕开了它们。
- EM / sch / lld:与 bypass 无关。

---

## 6. 整体修改流程(分阶段)

### Phase 0:调研与基线(0.5 天,不改代码)
1. 复核 `hci_cmd_received` / `hci_acl_tx_data_received` 的**确切签名和上下文要求**(读 [hci_tl.c:1574/1908](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/ip/hci/src/hci_tl.c) 实现,确认没有隐含的"H4TL 必须先初始化某状态"前置条件)。
2. 确认 ISO 下行入口(当前 CEVA 版本到底有没有 `hci_iso_tx_data_received`,还是复用 ACL 入口)。
3. 跑一次当前环形缓冲方案的基线,记录**关键里程碑时间戳**(boot banner / adv enable / connect),作为 bypass 后的回归对比基准。
4. 确认 `k_fifo` 在我们的 Zephyr 配置里可用(标准 API,应该没问题)。

### Phase 1:h2c bypass(单向,核心,1-2 天)
1. 新建 `ceva_port_hci.h` / `ceva_port_hci.c`:
   - `ceva_port_hci_inject(type, meta, payload, len)`:校验 + 构造条目 + `k_fifo_put` + `sched_wake`。
   - `ceva_port_hci_drain()`:`while (k_fifo_get) { 按 type 调 hci_cmd_received / hci_acl_tx_data_received; }`。
2. `ceva_port_ke.c` 加 `ceva_port_pre_schedule_hook` 弱符号,主循环里调它。
3. `ceva_port.h` 导出新接口。
4. `hci_ceva_btdm.c` 的 `ceva_hci_send` 在 Kconfig 开关下改走 inject。
5. Kconfig 加 `CONFIG_CEVA_PORT_HCI_BYPASS_EIF`。
6. **冒烟测试**:开开关,跑 IP 级回归(`run_all_ip_tests.sh`),确认 HCI 命令仍被 CEVA 正确处理(看 `ALL ... TESTS PASSED`)。

### Phase 2:c2h bypass(可选,双向对称,2-3 天)
1. 调研 `hci_send_2_host` 的内部路径,找最小侵入的 hook 点(候选:`eif_write` 端做"整包直送"优化,或 hook `hci_evt_received` 的上游)。
2. 在 `ceva_port_hci.c` 加 c2h 注册接口,让 CEVA 事件直接以结构化形式回调到 `c2h_feed` 的等价物(跳过字节流重组)。
3. 测试事件回送(adv report / command complete)。

### Phase 3:全链路回归 + 决策(1 天)
1. 在 `/home/user007/project/project_zephyr_sim_yfs/from_mainv0.1` 环境中开启 bypass,重新构建
   peripheral 与 central 两端 Zephyr ELF。不得复用旧驱动生成的既有 ELF 作为验收产物。
2. 使用 `util/ceva_btdm/run_two_core_vphy.sh` 启动双核 vPHY 全芯片仿真,在同一轮运行中依次完成
   M1(双端 Connected)、M2(GATT 服务及 Notify Characteristic 发现)、M3(中心端实际收到 Notify)。
3. 连续完成 3 轮 M3,并保留每轮的构建标识、Git 提交号、`summary.txt`、两端 UART 日志及
   `bridge.log`;至少保留 1 轮 M1 阶段的 FST 波形。
4. 通过日志打点或统计计数器证明 HCI 下行实际经过 Direct Inject 路径,且未回退到旧 EIF/H4TL
   下行路径。
5. 对比 Phase 0 基线,确认 M1/M2/M3 功能无回归;量化延迟差异为可选项。
6. **决策**:收益是否值得长期维护两条路径?若不值得,关掉开关保留代码;若有害,删除。

---

## 7. 线程安全设计(头号难点,单独成章)

### 7.1 谁在哪个线程跑

| 代码 | 运行线程 | 说明 |
|------|----------|------|
| `ceva_hci_send`(含 inject 调用) | **Host 线程**(BT TX / system workqueue) | Zephyr BT core 调驱动 send |
| `ceva_port_hci_inject` 的排队部分 | **Host 线程** | 跟着 send 跑 |
| `k_fifo_put` | Host 线程 | k_fifo 自带 spinlock,**跨线程安全** |
| `ceva_port_sched_wake` | Host 线程(或 ISR) | 只 `k_sem_give`,中断安全 |
| `ceva_port_hci_drain` | **ceva 线程** | 在 `ceva_thread_entry` 主循环里 |
| `hci_cmd_received` / `hci_acl_tx_data_received` | **ceva 线程** | 由 drain 在 ceva 线程上下文调用 ✓ |

### 7.2 为什么这样安全

- **结构化条目的生命周期**:Host 线程构造 + `k_fifo_put` 后就放手(条目所有权转移给队列);ceva 线程 `k_fifo_get` 拿到后独占使用。**所有权通过队列交接,两端不同时碰同一个条目**——经典的 single-producer-single-consumer。
- **payload 拷贝**:inject 时把 `buf->data` **拷贝**进条目(或 ref 一个 net_buf),Host 的原 buf 可以立即 `net_buf_unref`([hci_ceva_btdm.c:391](../../drivers/bluetooth/hci/hci_ceva_btdm.c) 现有逻辑),ceva 线程拿到的是独立副本,无悬挂指针。
- **门铃合并**:Host 连续 inject 多个包,多次 `k_sem_give` 因 max=1 合并;ceva 线程醒来后 drain 循环把队列里**所有**条目一次处理完——不丢包(队列是 FIFO,先进先出)。

### 7.3 必须警惕的陷阱

1. **绝对不能**在 Host 线程里直接调 `hci_cmd_received`(哪怕"看起来只是个函数调用")。那会撕裂 CEVA 单线程假设,后果是随机的、极难调试的状态损坏。
2. `ceva_port_pre_schedule_hook` **必须**在 ceva 线程主循环里被调,不能在别处。drain 只能通过它进入 ceva 线程。
3. drain 里调 `hci_cmd_received` 会触发 `ke_msg_send`,ke_msg 有自己的 `GLOBAL_INT_DISABLE` 临界区(ke_msg.c:74),这部分 CEVA 已经处理好,我们不用管。
4. 队列溢出:k_fifo 无界(用堆),频繁 inject 可能吃内存。**必须**加深度上限 + 背压(见 8.4)。

---

## 8. 风险清单 + 缓解(分级)

### R1【高】失去 H4TL 的字节流级保护
- **现状**:H4TL 有 `OUT_OF_SYNC` 状态([h4tl.c:73-82](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/h4tl/src/h4tl.c)),字节流错乱能自动丢到下一个类型字节重新同步。
- **bypass 后**:结构化入口**不存在失步问题**(每个条目都是完整一帧),这反而是优点。但代价是没有"畸形字节自动恢复"——如果 Host 给了畸形包,直接进 CEVA。
- **缓解**:在 `ceva_port_hci_inject` 入口做**参数校验**(opcode 合法性、length 上界、type ∈ {CMD,ACL,ISO})。

### R2【高】回归破坏正在跑的 BLE connect
- **现状**:环形缓冲方案是验证过的、M1/M2/M3 全闭环依赖它。
- **bypass 后**:任何 inject/drain 的 bug 都可能砸掉 bring-up。
- **缓解**:**Kconfig 开关默认关**,两条路径并存;出问题立刻 `CONFIG_CEVA_PORT_HCI_BYPASS_EIF=n` 切回。Phase 3 不通过就不合并。

### R3【中】与 CEVA 内部 API 耦合加深
- **现状**:我们通过 EIF 抽象和 CEVA 解耦,只依赖 `rwip_eif_api` 这个接口。
- **bypass 后**:直接调 `hci_cmd_received` 绑定了 CEVA 内部函数签名。CEVA 升级若改签名,我们要跟着改。
- **缓解**:把对 CEVA 的调用集中在 `ceva_port_hci.c` 一个文件里(适配层),升级时只改这一处。

### R4【中】c2h 方向不对称(若只做 Phase 1)
- **现状**:h2c 走 inject(结构化),c2h 还走 eif_write(字节流)。两条路径风格不一致,调试时要切换心智模型。
- **缓解**:文档里讲清楚;或在 c2h 的 `c2h_feed` 端做"整包直送"优化(Phase 2)。

### R5【中】ISO 下行入口未确认
- **现状**:当前 CEVA 版本是否有独立的 ISO 下行导出函数未核实。
- **缓解**:Phase 0 调研确认。若无独立入口,ISO 暂时仍走环形缓冲(混合模式),或经 ACL 入口探路。

### R6【低】队列无界增长
- **缓解**:inject 时检查 `k_fifo` 深度(或维护一个 atomic 计数),超上限返回 `-ENOSPC` 给 `ceva_hci_send`,Host 层会重试或丢包(与环形缓冲满时行为一致)。

### R7【低】初始化时序
- **现状**:`rwip_init` 在 boot 时 `h4tl_init`([rwip.c:781/783](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/rwip/src/rwip.c)),此时 inject 队列和 drain 钩子必须已就绪。
- **缓解**:`K_FIFO_DEFINE` 是编译期静态初始化,天然就绪;drain 钩子是弱符号,ceva 线程启动前 hook 已链接。无运行时竞态。

### R8【低】可观测性回归
- 环形缓冲方案的 `try_complete_read_locked` 有调试钩子;bypass 后这些钩子不触发。
- **缓解**:在 inject/drain 加 `LOG_DBG` 打点(opcode / handle / 长度),可观测性反而**更好**。

---

## 9. 收益评估(诚实版)

| 维度 | 收益 | 量化估计 | 备注 |
|------|------|----------|------|
| 延迟 | 每包省一次"拆/装" | 单包省 ~1-10µs(估算) | 对 BLE connect 握手**无感**,对高频 ISO 有意义 |
| CPU | 少一次 payload 拷贝 + 状态机 | 微小 | 单线程下 CPU 本就紧张,省一点是一点 |
| 代码可读性 | 结构化包走结构化入口 | 定性提升 | 新人少绕 H4TL 这个弯 |
| 可观测性 | 队列条目可直接看 opcode | 定性提升 | 比解析字节流容易 |
| 架构清洁度 | 摆脱"假装 UART" | 定性提升 | 同进程部署的更自然通道 |
| **对当前项目** | **几乎无功能收益** | — | BLE connect 不依赖它,bypass 不是 bring-up 的解药 |

**结论**:bypass 是**工程质量改进**,不是**功能解锁**。不要把它当成解决当前 TX/connect 问题的手段。

---

## 10. 与现有 bypass 先例的关系

[hci_ceva_btdm.c:360-381](../../drivers/bluetooth/hci/hci_ceva_btdm.c) 已经有一个 **HCI_Reset loopback bypass**:
- 它在 `CONFIG_BT_CEVA_BTDM_BRINGUP_LOOPBACK` 下,截获 HCI_Reset,**不送 CEVA**,直接合成 Command Complete 事件回吐。
- 这是"绕过 EIF/CEVA"的现存证据,证明这种思路在代码库里是被接受的。

**区别**:
- 现有 loopback 是**单命令特例**(只针对 Reset),目的是让 `bt_enable()` 在 CEVA 没起来时也能返回。
- 本计划是**通用结构化通道**(覆盖所有 CMD/ACL),目的是替换日常传输路径。
- loopback 不涉及线程安全(它直接在 Host 线程合成事件回吐,没碰 CEVA 状态);本计划必须严格走 ceva 线程。

---

## 11. 测试与验证

### 11.1 单元级(IP 级,无需 Zephyr)
- 开 `CONFIG_CEVA_PORT_HCI_BYPASS_EIF=y`,跑 `run_all_ip_tests.sh`。
- 通过标志:日志出现 `ALL ... TESTS PASSED`。
- 重点看 HCI controller 回归(`ceva_ble_regression.rs`)——它发的每条 HCI 命令现在都走 inject。

### 11.2 全芯片级(from_mainv0.1 双核 BLE)

- 验收工程固定为
  `/home/user007/project/project_zephyr_sim_yfs/from_mainv0.1`。
- 开启 `CONFIG_CEVA_PORT_HCI_BYPASS_EIF=y`,重新构建 peripheral 与 central 两端 Zephyr ELF;
  构建结果必须来自包含本次新蓝牙驱动的源码版本,不得直接复用历史 `build_hci_ceva_btdm_*`
  目录中的旧 ELF。
- 使用下列入口启动双核 vPHY 仿真:

```bash
cd /home/user007/project/project_zephyr_sim_yfs/from_mainv0.1

SYNC_SYM=39 EXTRA_PLUSARGS="+vphy_rxwin_min=700" \
STOP_ON=m3 POST_CONNECT_GRACE=2400 \
  bash util/ceva_btdm/run_two_core_vphy.sh \
  --timeout 6000 --keep-workdir \
  --peripheral-elf <新构建的 peripheral ELF> \
  --central-elf <新构建的 central ELF>
```

- M1:外设端与中心端 UART 日志均出现 `Connected`。
- M2:中心端日志出现 GATT Primary Service 发现以及 Notify Characteristic 发现证据。
- M3:中心端成功订阅,外设端 CCC 就绪,并且中心端日志实际出现 `[NOTIFY] N bytes`;
  M3 只认接收端证据,发送端 `notify sent` 不能单独作为通过依据。
- M1、M2、M3 必须来自同一个新生成的 `logs/ceva_btdm_sim/two_core_<时间戳>/` 目录。
- `exit=124` 仅表示超时/结果不确定,不能自动判为通过或失败;最终以 UART 接收端证据和
  `summary.txt` 为准。
- 对比 Phase 0 基线:boot banner、adv enable、`CONNECT_IND`、`Connected`、GATT discover、
  subscribe 和 notify 各阶段均不得出现功能回归。

### 11.3 线程安全专项
- 压力测试:Host 线程高频连发 N 条 HCI 命令(灌满 inject 队列),观察 ceva 线程 drain 是否全部正确处理、有无丢包/错乱。
- 可加一个调试计数器:`inject_in` / `drain_out`,跑完比对相等。

### 11.4 回滚验证
- 把开关切回 `n`,确认环形缓冲路径完全不受影响(代码路径隔离)。

### 11.5 最终验收标准

以下条件必须全部满足:

1. 验收对象是本次提交的新 CEVA 蓝牙驱动,peripheral 与 central ELF 均由包含该驱动的源码
   重新构建。
2. 在 `from_mainv0.1` 双核 vPHY 仿真中,同一轮运行完整达到 M1、M2、M3。
3. 连续 3 轮均达到 M3,排除一次性时序偶然成功。
4. 每轮保留源码 Git 提交号、配置文件、ELF 路径或校验值、`summary.txt`、
   `uart_a_peripheral.log`、`uart_b_central.log` 和 `bridge.log`;至少一轮保留 FST 波形。
5. Direct Inject 路径必须具备可观测证据。建议保留 `inject_in`、`drain_out`、
   `inject_reject`、`eif_h2c_fallback` 计数器,要求:
   - `inject_in == drain_out`;
   - `inject_reject == 0`;
   - `eif_h2c_fallback == 0`。
6. 关闭 `CONFIG_CEVA_PORT_HCI_BYPASS_EIF` 后,旧 EIF/H4TL 环形缓冲路径仍能构建并完成基线
   回归,证明回滚通道有效。
7. 队列压力测试无内存泄漏、越界、乱序、死锁和不可解释丢包;队列满时能够返回明确错误,
   不允许静默丢弃 HCI 包。

只有以上条件全部满足,Phase 1 才可判定验收通过。已有历史 M1/M2/M3 日志只能作为环境基线,
不能替代新驱动的重新构建与重新运行证据。

---

## 12. 决策建议(给老板)

**推荐方案**:**Phase 1 做,h2c 单向 bypass**,作为可观测性与架构清洁度改进。

理由:
1. 技术风险可控(Kconfig 开关 + 弱符号 hook,可灰度可回滚)。
2. 线程安全模型清晰(复用现有门铃,所有权经队列交接)。
3. 不碰 CEVA vendor 源码,符合硬约束。
4. 为未来 ISO 高频场景预留更宽入口。

**不推荐**:
- 不要现在做 Phase 2(c2h bypass)——收益更小、复杂度更高,等 Phase 1 稳定后再评估。
- 不要把 bypass 当成解决当前 BLE connect / TX 问题的手段——它不是 bring-up 的解药(见第 9 节)。

**优先级**:**低于**当前 bring-up 工作(T8.6* 及后续)。建议在 BLE connect 全链路稳定后再排期。

---

## 13. 附录:源码引用索引

### 13.1 porting 层(我们的代码)
| 文件 | 关键行 | 内容 |
|------|--------|------|
| [ceva_port_ke.c](../porting/ceva_port_ke.c) | L8 | "All CEVA work runs on a single dedicated thread" |
| | L41 | `K_SEM_DEFINE(ceva_port_sched_sem, 0, 1)` |
| | L63-67 | `ceva_port_sched_wake` = `k_sem_give` |
| | L76-93 | `ceva_thread_entry` 主循环(drain 钩子挂这里) |
| [ceva_port_eif.c](../porting/ceva_port_eif.c) | L53-54 | `H2C_BUF_SIZE 1024` + `RING_BUF_DECLARE(h2c_rb)` |
| | L91-118 | `eif_read`(CEVA 收字节) |
| | L120-131 | `eif_write`(CEVA 发字节 → c2h) |
| | L137-142 | `g_fake_eif` 结构体 |
| | L147-153 | `rwip_eif_get` weak 覆盖 |
| | L159-193 | `ceva_port_eif_h2c_push`(L191 调 sched_wake) |
| | L195-199 | `ceva_port_eif_c2h_register` |
| [ceva_port.h](../porting/include/ceva_port.h) | — | porting 层总头文件(bypass 接口加这里) |

### 13.2 Zephyr HCI 驱动
| 文件 | 关键行 | 内容 |
|------|--------|------|
| [hci_ceva_btdm.c](../../drivers/bluetooth/hci/hci_ceva_btdm.c) | L221 | `c2h_feed`(字节流重组) |
| | L302-311 | `ceva_hci_open`,L311 注册 c2h_feed |
| | L341-393 | `ceva_hci_send`(bypass 改这里) |
| | L360-381 | HCI_Reset loopback bypass 先例 |
| | L383-385 | 现有 `h2c_push` 两次(要替换) |
| | L398 | `.send = ceva_hci_send` |

### 13.3 CEVA vendor(只读,不改)
| 文件 | 关键行 | 内容 |
|------|--------|------|
| [hci.h](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/ip/hci/api/hci.h) | L312 | `hci_cmd_received` 声明(bypass 目标) |
| | L337 | `hci_acl_tx_data_received` 声明 |
| | L408 | `hci_evt_received` 声明(Phase 2) |
| [h4tl.c](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/h4tl/src/h4tl.c) | L73-82 | `H4TL_STATE_RX` 枚举 |
| | L306-351 | RX 状态机(bypass 跳过它) |
| | L430 | h4tl 调 `hci_cmd_received` |
| | L843 | h4tl 调 `hci_acl_tx_data_received` |
| [rwip.c](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/modules/rwip/src/rwip.c) | L781/783 | `h4tl_init(1/0, rwip_eif_get(...))`(EIF 不能删的原因) |
| | L982-992 | `rwip_schedule` → L990 `ke_event_schedule` |
| [hci.c](../../../../../../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/ip/hci/src/hci.c) | L1102/1117/1141 | `dest = TASK_LM/LLM/LLC` 路由 |
| | L1175 | `ke_msg_send` |

### 13.4 H4 类型常量
| 文件 | 行 | 常量 |
|------|----|------|
| [hci_types.h](../../../include/zephyr/bluetooth/hci_types.h) | L30-34 | `BT_HCI_H4_CMD 0x01` / `ACL 0x02` / `SCO 0x03` / `EVT 0x04` / `ISO 0x05` |

---

## 14. 变更日志

| 版本 | 日期 | 变更 |
|------|------|------|
| v1 | 2026-07-27 | 初版。完成现状剖析、bypass 设计、改动清单、线程安全、风险、分阶段计划。 |

---

> **下一步**:本文件待评审。评审通过后按 Phase 0 → Phase 1 顺序执行。Phase 0 调研结果
> (hci_cmd_received 上下文要求、ISO 入口)补到 v2。
