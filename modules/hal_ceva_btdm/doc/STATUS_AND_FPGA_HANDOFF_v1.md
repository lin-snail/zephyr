# CEVA BTDM (Zephyr 侧) 现状与 FPGA 交接说明 v1

> 面向 clone/pull 本仓库的人。日期 2026-06-30。讲清 Zephyr 这一侧的固件现状、
> 哪些验证过、BR/EDR 为什么在仿真里差最后一步、以及上真实 FPGA 时 Zephyr 侧要做什么。
> 配套阅读（在 sibling 的 `opentitan/` 仓库）：
> - 仿真为何跑不通 BR/EDR：`opentitan/logs/ceva_btdm_sim/two_core_bt/REPORT_WHY_BTSIM_FAILS_NEEDS_FPGA_v1.md`
> - FPGA 综合/烧录路线：`opentitan/logs/ceva_btdm_sim/fpga_synth/FPGA_BUILD_AND_FLASH_GUIDE_v1.md`

---

## 0. 一句话现状

**BLE 在全芯片双核仿真里已端到端全闭环（连接 + GATT 通知）。BR/EDR（经典蓝牙）的控制器
固件、HCI、协议栈也都就绪并跑到了 ACL 连接握手的最后一步，只差 FHS 包的最后 1 个校验
air-bit——而这 1 bit 已实证定位在仿真空口垫片（`opentitan` 侧的 `vphy_2wire.sv`，不是
Zephyr 固件、也不是 CEVA IP 本身）。Zephyr 侧无需为此改动；真正打通要靠真实 FPGA。**

---

## 1. 固件清单（`samples/bluetooth/`）与验证状态

| sample | 用途 | 状态 |
|---|---|---|
| `hci_ceva_btdm` | 基础 HCI 示例（控制器 bring-up 冒烟） | ✅ 可跑 |
| `hci_ceva_btdm_ble_audio_data` | **BLE 主力固件**：LE Audio + 自定义 GATT 数据通道 | ✅ 双核仿真 M1+M2+M3 端到端闭环（连接→GATT 通知 `[NOTIFY]`） |
| `hci_ceva_btdm_central_passive` | BLE central 被动扫描 | ✅ PASS 证据已归档 |
| `hci_ceva_btdm_central_gatt` / `_encrypt` | BLE central GATT / 加密连接 | ⚠️ 连接/SMP 公钥交换可过；level-2 ECDH（纯软件 P-256）算不完，需 OTBN/FPGA |
| `hci_ceva_btdm_test_runner` | **双角色 CevaTestRunner**：同固件运行期协商 leader/follower，批量跑多 case | ✅ connect/disconnect/cancel_connect 3/3 PASS；依赖 LL Control PDU 的 case（DLE/conn_param/PHY/encrypt/ISO）在双核仿真里整层不工作，留 FPGA |
| `hci_ceva_btdm_classic_pager` | **BR/EDR 主端**（pager，发起 paging） | ⏳ paging 通、完整发出 FHS；ACL 连接差 sim 垫片那 1 bit |
| `hci_ceva_btdm_classic_acceptor` | **BR/EDR 从端**（acceptor，page scan + 收 FHS） | ⏳ 收到并解出 FHS header + 整个 payload；卡在 CRC 最后 1 air-bit（见 §3） |
| `hci_ceva_btdm_classic_audio` | BT Classic Audio 示例 | ⚠️ 依赖 ACL 连接，先解决 §3 |

注：`⏳` = 固件/协议就绪、跑到了目标流程、卡点在仿真空口垫片而非本固件；`⚠️` = 有已知的
仿真环境限制（纯软件加密 / LL 过程层），结论见 [opentitan 的 memory 与 handoff 文档]。

---

## 2. 怎么构建（在 `zephyr/` 目录下，经 pixi 调 west）

```bash
# BLE 主力固件
pixi run ceva_hci_ble_audio_data_config   # 全量重配 (west build -p always ...)
pixi run ceva_hci_ble_audio_data_build    # 增量重建

# 基础 HCI / BT Classic Audio
pixi run ceva_hci_config       / ceva_hci_build
pixi run ceva_hci_classic_audio_config / _build
```

BR/EDR 两核固件（pager/acceptor）与 test_runner 的 build 目录见
`opentitan/util/ceva_btdm/run_two_core_vphy.sh` 的 `--peripheral-elf/--central-elf` 参数；
固件 ELF 产物在 `zephyr/build_hci_ceva_btdm_*/zephyr/zephyr.elf`。

> ⚠️ **非交互 shell（CI / 后台）构建必看**：必须先
> `export ZEPHYR_TOOLCHAIN_VARIANT=zephyr` +
> `export ZEPHYR_SDK_INSTALL_DIR=<workspace>/.zephyr-sdk/zephyr-sdk-1.0.1`（隐藏目录），
> 否则 CMake 会撞上系统 SDK 0.17.0 而 configure 失败；且 `-p always` 会先擦掉旧 ELF，没有退路。

---

## 3. BR/EDR 为什么在仿真里差最后一步（与 Zephyr 固件无关）

BR/EDR 两核 ACL 连接的现象：master（pager）完整发出 FHS，slave（acceptor）解出 header +
整个 payload，但紧跟的 **10-bit CRC 收到第 6 bit 后永久卡死**，连接握手完不成。

根因**不在 Zephyr 固件**，而在 `opentitan` 侧用来在纯软件仿真里模拟"空中接口"的垫片
`vphy_2wire.sv`：它是帧级（5 MHz 打包/拆包）的简化模型，与 CEVA modem 内部的逐 air-bit
采样节奏对不齐，在 FHS 的 FEC+CRC 尾部恰好漏 1 个 air-bit。BLE 没有这种 FEC+CRC 尾部时序，
所以同一套固件 BLE 能全闭环。完整证据链见 opentitan 的 `REPORT_WHY_BTSIM_FAILS_NEEDS_FPGA_v1.md`。

**结论**：这是仿真空口模型的限制，不是 Zephyr 固件 bug、也不是 CEVA IP bug。Zephyr 侧
不需要为此打补丁（曾试过把 pager 的 re-page 间隔从 20ms 调到 500ms，无效——见
`samples/bluetooth/hci_ceva_btdm_classic_pager/src/main.c` 的 post-mortem 注释）。

---

## 4. 上真实 FPGA 时，Zephyr 侧要做什么

FPGA 路线（VU13P 双板 + QSFP28 GTY 空口）的硬件/RTL 工作主要在 `opentitan` 侧（见那边的
FPGA guide）。Zephyr 侧需要配合的点：

- **双角色固件**：leader/follower 由**编译期 Kconfig 位**决定（运行期再经侧信道握手确认）。
  bitstream 两块板可相同，但**固件要 build 两次、差这一位**——一块烧 leader 固件、一块烧
  follower 固件。`hci_ceva_btdm_test_runner` 已实现"同固件运行期协商角色"的机制，可作基础。
- **角色握手侧信道**：仿真里用 uart1 HELLO 握手。VU13P 板上无 UART/GPIO 排针，握手要改走
  host-PCIe 下发或复用 QSFP——这部分方案待定（见 opentitan FPGA guide 的 S3 + P0 阻塞）。
- **固件本身基本不动**：HCI 驱动 `drivers/bluetooth/hci/hci_ceva_btdm.c`、porting 层
  `modules/hal_ceva_btdm/`、各 BR/EDR sample 在 FPGA 上应可直接复用——因为 sim 已验证到
  ACL 握手前的全部固件路径，剩下的是物理空口（硬件）的事。

---

## 5. 相关文档索引

- 本仓库：`modules/hal_ceva_btdm/doc/README.md`（porting 层结构）、`IMPLEMENTATION_REPORT.md`（实现细节与 TODO）
- opentitan 仓库：
  - `logs/ceva_btdm_sim/two_core_bt/REPORT_WHY_BTSIM_FAILS_NEEDS_FPGA_v1.md`（为什么转 FPGA）
  - `logs/ceva_btdm_sim/fpga_synth/FPGA_BUILD_AND_FLASH_GUIDE_v1.md`（FPGA 综合/烧录路线）
  - `logs/ceva_btdm_sim/two_core_bt/ARCHITECT_HANDOFF_DM_BREDR_M1_v3.md`（BR/EDR 调试交接）
  - `logs/ceva_btdm_sim/two_core_ble/`（BLE 闭环的 PASS 证据 + 波形指南）
