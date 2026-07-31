# OpenTitan CEVA BTDM Zephyr 驱动实现报告

## 1. 结论摘要

本次工作在 Zephyr 仓库中实现了面向 OpenTitan CEVA BTDM IP 的 Bluetooth HCI 驱动和 CEVA RivieraWaves BT5.2 控制器 HAL 集成。当前状态可以分成两个层次：

1. BLE 软件编译集成已经完成：Zephyr Bluetooth Host 可以通过新增 HCI driver 接入 CEVA 控制器端 H4TL/HCI 路径，CEVA vendor BLE controller 源码可以在 Zephyr 构建中编译并链接。
2. BLE Audio 的标准 HCI ISO 软件路径已经接上：Zephyr Host 的 Audio/BAP/CAP/ISO 配置可以和 CEVA `CFG_ISOOHCI` 数据通路一起编译链接。新增 `hci_ceva_btdm_ble_audio_data` sample 同时打开 BLE Audio/ISO 和一个普通 BLE GATT 数据通道，并已完成 build/link 验证。
3. Classic Bluetooth Audio 的 build/link bring-up 已推进到真实 CEVA BR/EDR controller source set：`reg_btcore.h`、`reg_btcore_esco.h`、`reg_btcore_audio.h` 已从 CEVA `RW-BT-CORE-REG.xls` 生成并加入 autogen overlay；`hci_ceva_btdm_classic_audio` 在自研 OpenTitan BTDM 480 KiB SRAM 目标上已完成 full-controller build/link 验证。Classic SCO/eSCO 已按 CEVA 和 Zephyr 其它 vendor driver 的模式补到 controller PCM route：Zephyr port 通过 NVDS 默认值显式配置 `PARAM_ID_SYNC_CONFIG` 和 `PARAM_ID_PCM_SETTINGS`，让 old-style HCI synchronous connection 命令选择 CEVA `AUDIO_DATA_PATH_PCM`。A2DP 还需要当前 workspace 缺失的 `libsbc` west module；HFP/SCO 端到端语音仍需要 OpenTitan wrapper 把 CEVA PCM pins/clocking 接到板级 codec/audio interface。
4. 硬件运行仍有若干必须由 OpenTitan SoC/板级设计确认的接口：CEVA BTDM wrapper 的 clock/reset 控制、真实 RF sysclk gate、OpenTitan flash/OTP/NVDS 持久化策略、以及 Classic HFP voice 所需的 PCM pins/codec routing。当前 OpenTitan wrapper 内部实例化了 CEVA PCM 端口，但 `pcmfsync_in`、`pcmclk_in`、`pcmdin` 绑定为 0，`pcmfsync_out`、`pcmclk_out`、`pcmdout` 等输出未提升到 SoC 顶层。
5. OpenTitan full-chip Verilator 路径已经增加两种 CEVA BTDM 空口仿真目标：`sim_ceva_btdm_vphy` 用于芯片内 BTDM0<->BTDM1 互连 smoke test，`sim_ceva_btdm_vphy_dpi` 用于把 BTDM0 的 `vphy_2wire` air line 通过 UDP DPI aperture 暴露给外部 peer。外部 peer 提供了无依赖 Rust 工具，当前 `loopback` 模式用于验证 RTL aperture 和 host process 连接；真正协议级外部 BLE/BR-EDR 设备模型需要在该 Rust peer 之上继续实现 Link Layer/PHY frame 行为。

本次后续整理把原先混在 `ceva_port_platform.c` 里的职责拆开：

- `ceva_port_platform.c` 只保留参考板/平台 shim 弱符号。
- `ceva_port_rf_params.c` 独立承接 CEVA `flash_*` API 和 BTIPT RF 参数读取。
- `gen_btipt_rf_blob.py` 从 CEVA 硬件包中的 BTIPT `.mem` 文件生成 `rf_btipt.c` 期望的 flash 二进制布局。

关键变化是：RF 参数不再使用全 0 假数据。当前会从 CEVA 包提供的 BTIPT T28ES3 program/data `.mem` 文件生成内置 flash blob，供 vendor `rf_btipt.c` 通过 `flash_read()` 读取。

## 2. 代码位置

主要改动在 Zephyr 仓库内：

- `drivers/bluetooth/hci/hci_ceva_btdm.c`
  - Zephyr Bluetooth HCI driver。
  - 负责把 Zephyr Host 的 HCI command/ACL/ISO buffer 转成 H:4 byte stream。
  - 负责把 CEVA controller 返回的 H:4 event/ACL/ISO byte stream 还原成 Zephyr `net_buf`。
- `drivers/bluetooth/hci/Kconfig.ceva_btdm`
  - HCI driver 配置项。
  - 默认 bring-up 路径支持 loopback/porting-only 静态验证。
- `modules/hal_ceva_btdm/zephyr/CMakeLists.txt`
  - CEVA vendor source glue。
  - 通过 `sourcelist.txt` 拉取 CEVA modules/ip 源码。
  - 新增 BTIPT `.mem` 到 flash blob 的生成步骤。
- `modules/hal_ceva_btdm/porting/`
  - OpenTitan/Zephyr porting layer。
  - 包括 clock/reset、IRQ、kernel event loop、memory、random、logging、exchange memory、EIF bridge、NVDS、platform shim、RF parameter flash。
  - NVDS shim 现在覆盖 CEVA Classic sync/PCM tags：`PARAM_ID_SYNC_CONFIG=0x2C`、`PARAM_ID_PCM_SETTINGS=0x2D`，用于把 old-style SCO/eSCO route 显式设为 controller PCM。
- `modules/hal_ceva_btdm/scripts/gen_btipt_rf_blob.py`
  - 新增生成脚本。
  - 复刻 CEVA WVT 工具对 BTDM001T28ES3 program/data `.mem` 的转换格式。
- `modules/hal_ceva_btdm/controller/include/autogen/`
  - 放置 CEVA register generator 的输出。
  - 新增 BT core、eSCO、audio 生成头，支撑 Classic BR/EDR controller source set 编译。
- `modules/hal_ceva_btdm/doc/IMPLEMENTATION_REPORT.md`
  - 本报告。
- `samples/bluetooth/hci_ceva_btdm/`
  - Bring-up sample。
  - 默认配置用于 loopback/porting-only build。
  - `full_controller.conf` 用于 vendor controller 全量编译链接验证。
  - `overlay-iso.conf` 用于打开 Zephyr Host ISO、BLE Audio、BAP/CAP 和 CEVA ISO over HCI 数据通路。
- `samples/bluetooth/hci_ceva_btdm_ble_audio_data/`
  - BLE Audio + 普通 BLE GATT 数据通道 sample。
  - 打开 Zephyr BLE Audio Host roles、CEVA `CFG_ISOOHCI`/`CFG_ISOGEN`、CIS/BIS，以及一个自定义 notify/write GATT service。
  - 已通过 `pixi run ceva_hci_ble_audio_data_config` build/link 验证。
- `samples/bluetooth/hci_ceva_btdm_classic_audio/`
  - Classic Audio HFP Audio Gateway sample。
  - 使用 Zephyr upstream `samples/bluetooth/classic/handsfree_ag` 应用源，打开 Classic/RFCOMM/HFP/HFP codec negotiation/mSBC 和 CEVA BR/EDR/SCO 配置。
  - sample overlay 将 OpenTitan bring-up 目标 SRAM 覆盖为 480 KiB；full-controller build/link 已验证通过，RAM 使用 138,808 B / 480 KiB。
  - SCO/eSCO route 走 CEVA controller PCM；这避开当前 Zephyr host 没有通用 SCO payload buffer 的限制。
- `dts/bindings/bluetooth/lowrisc,ceva-btdm.yaml`
  - OpenTitan CEVA BTDM IP 的 Zephyr devicetree binding。
- `dts/riscv/lowrisc/opentitan_earlgrey.dtsi`
  - 添加 disabled `ceva_btdm0` 和 `ceva_btdm1` 节点，并扩展 PLIC interrupt 容量。
- `pixi.toml`
  - 本地 Linux 构建环境和任务配置。
  - 新增 `ceva_btdm_air_peer`、`ceva_hci_ble_audio_data_sim_vphy_dpi`、`ceva_hci_classic_audio_sim_vphy_dpi`，用于配合 OpenTitan full-chip Verilator 外部空口 aperture。

## 3. 总体架构

当前数据路径如下：

```text
Zephyr Bluetooth Host
        |
        | bt_hci_driver_api.send()
        v
hci_ceva_btdm.c
        |
        | H:4 framing
        v
ceva_port_eif.c virtual EIF
        |
        | vendor h4tl/eif callbacks
        v
CEVA RivieraWaves controller stack
        |
        | register / EM / IRQ / RF / scheduler shims
        v
OpenTitan CEVA BTDM IP wrapper + CEVA BTDM RTL
```

这里没有外接 UART。H:4 只是复用 CEVA vendor controller 已经实现的 host/controller transport parser。Zephyr driver 和 CEVA H4TL 之间通过 `ceva_port_eif.c` 的虚拟 byte stream 连接。

这样的设计有三个好处：

1. 保持 Zephyr Host 仍走标准 Bluetooth HCI driver 接口。
2. 尽量复用 CEVA vendor controller 原有 H4TL、LL、scheduler、RF 初始化逻辑。
3. 把 OpenTitan 特有的 MMIO、IRQ、clock/reset、NVDS、RF image 来源限制在 porting layer 内。

## 4. OpenTitan 和 CEVA 包边界

OpenTitan 仓库中可以看到 CEVA BTDM IP 的 RTL/wrapper 集成痕迹，尤其是 BTIPT RF controller 相关 RTL：

- `hw/ip/ceva_btdm/rtl_vendor/env/CONF/user_defines_dm.v`
- `hw/ip/ceva_btdm/rtl_vendor/CM/rw_cm_radio_cntl/verilog/rtl/rw_cm_btipt_cntl.v`

但是 OpenTitan 仓库内没有发现可直接供软件读取的 BTIPT RF program/data flash image。实际可用的 BTIPT image 位于 CEVA 硬件包：

```text
CEVA_BT5.2/rw-dm-hw-v11_00_03/FPGA/gaia_bluegrip_btipt_btdm_0B13150D/sdcard/Images/BTDM_52_BTIPT_0B13150D/BTDM001T28_SPI.prog.mem
CEVA_BT5.2/rw-dm-hw-v11_00_03/FPGA/gaia_bluegrip_btipt_btdm_0B13150D/sdcard/Images/BTDM_52_BTIPT_0B13150D/BTDM001T28_SPI.data.mem
```

vendor `rf_btipt.c` 中的 flash offsets 是：

```text
RF_FLASH_BTIPT_PROG_MEM = 0x00D00000
RF_FLASH_BTIPT_DATA_MEM = 0x00D40000
```

`rf_btipt.c` 不是读取普通校准 key/value，而是读取一个专用 flash layout：

```text
Program region:
  uint16_t record_count
  repeated record_count times:
    uint32_t address
    uint16_t word0
    uint16_t word1
    uint16_t word2
    uint16_t word3
    uint16_t word4
    uint16_t word5

Data region:
  uint16_t record_count
  repeated record_count times:
    uint32_t address
    uint16_t value
```

本次实现的 generator 使用 CEVA WVT GUI 工具中的同款转换逻辑：

- `convert_prog_file_T28ES3()` 对应 program `.mem`。
- `convert_data_file_T28ES3()` 对应 data `.mem`。

当前 CEVA 包中统计到的记录数量：

- Program RAM: 3409 条记录。
- Data RAM: 2643 条记录。

生成出的 C 文件放在 build tree 中，不把 vendor `.mem` 内容直接复制进 Zephyr 源码树。这样既能完成构建，又保留 CEVA drop 的原始来源边界。

## 5. HCI driver 实现

`hci_ceva_btdm.c` 的职责是 Zephyr Host 和 CEVA controller 之间的 HCI 适配。

发送方向：

1. Zephyr Host 调用 driver `.send()`。
2. driver 根据 buffer type 选择 H:4 packet type。
3. driver 把 packet type 和 payload 推入 `ceva_port_eif_h2c_push()`。
4. CEVA H4TL/controller stack 从虚拟 EIF 中消费 byte stream。

接收方向：

1. CEVA controller 经 H4TL 输出 H:4 byte stream。
2. `ceva_port_eif.c` 调用 HCI driver 注册的 c2h callback。
3. driver 的 H:4 parser 根据 packet type 和 header length 组包。
4. 完整 HCI event/ACL/ISO packet 通过 `bt_recv()` 或等价路径交还 Zephyr Host。

默认 bring-up 配置支持 loopback，这使得没有真实 CEVA controller 或 RF image 时也能构建并做最小 Host path 验证。

## 6. CEVA vendor source 集成

`modules/hal_ceva_btdm/zephyr/CMakeLists.txt` 不复制 CEVA 源码，而是从 sibling CEVA drop 中读取：

```text
../CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src
```

关键原因：

1. 保留 CEVA vendor drop 的原始结构，后续升级更清楚。
2. 避免把大量未修改 vendor 源码搬进 Zephyr，污染 diff。
3. Zephyr 侧只维护 glue、porting layer、autogen headers 和文档。

当前全控制器构建包含的 CEVA 模块包括：

- `modules/ke`
- `modules/rwip`
- `modules/common`
- `modules/dbg`
- `modules/aes`
- `modules/ecc_p256`
- `modules/rf`
- `modules/h4tl`
- `ip/hci`
- `ip/em`
- `ip/sch`
- `ip/ahi`
- `ip/ble/ll`
- ISO data path / ISO over HCI / isogen，在相关 Kconfig 打开时启用。
- BR/EDR `ip/bt`，在 BR/EDR 配置打开时启用。

vendor `modules/nvds` 没有直接编译进来，因为 Zephyr porting layer 自己提供了 `nvds_*` 符号，避免重复定义。

## 7. Autogen register headers

CEVA controller 源码引用了多组生成寄存器头，例如 `_reg_em_*.h`、`reg_ipcore.h`、`reg_blecore.h`、`reg_btcore*.h` 等。这些不是普通 C 源码文件，而是需要从 CEVA register description 生成。

当前仓库中已经放置在：

```text
modules/hal_ceva_btdm/controller/include/autogen/
```

全控制器构建会把该目录加入 include path。若缺失，porting-only 构建可以继续，full-controller 构建会在预处理阶段失败并提示需要补齐 autogen headers。

Classic BR/EDR 所需的 BT core register headers 已从 CEVA 包内 register description 生成：

```text
modules/hal_ceva_btdm/controller/include/autogen/reg_btcore.h
modules/hal_ceva_btdm/controller/include/autogen/reg_btcore_esco.h
modules/hal_ceva_btdm/controller/include/autogen/reg_btcore_audio.h
```

来源文件为：

```text
CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src/ip/bt/import/reg/RW-BT-CORE-REG.xls
```

使用 BTCORE、ESCO、AUDIO 三组 register sheets。`util/ceva_btdm/check_autogen_headers.py` 当前检查 vendor source 引用的 EM/IP/BLE/BT core 生成头，结果为 referenced 33、present 40、missing 0。这里不手写或猜测寄存器 map，所有 BT core headers 都来自 CEVA generator 输出。

## 8. OpenTitan DTS/MMIO/IRQ

新增 binding：

```text
dts/bindings/bluetooth/lowrisc,ceva-btdm.yaml
```

该 binding 描述 OpenTitan CEVA BTDM IP 节点需要的 `reg`、`interrupts`、`instance-id`，并预留 clock/reset 属性。

Earl Grey DTS 中新增两个 disabled 节点：

```text
ceva_btdm0
ceva_btdm1
```

当前默认 disabled，因为实际板级启用必须确认以下内容：

1. 选用哪个 BTDM instance。
2. CEVA BTDM wrapper 的真实 MMIO base/size。
3. 对应 PLIC interrupt 编号。
4. clock/reset 控制线如何建模。
5. RF/BTIPT 是否已经在该 SoC bitstream 中实际连通。

`ceva_port_em.c` 负责把 vendor 使用的 `EM_BASE_ADDR` 和 `REG_BTDM_BASE_ADDR` 映射到 Zephyr/OpenTitan MMIO 视角。

## 9. Platform shim 与 RF 参数拆分

拆分前，`ceva_port_platform.c` 同时包含：

- LED shim。
- LCD printf shim。
- DMA shim。
- platform reset shim。
- RF sysclk shim。
- ISO data path shim。
- flash init/read/write/erase shim。

问题是 `flash_read()` 并不是普通板级 API，它直接决定 `rf_btipt.c` 能否加载 BTIPT RF program/data image。之前的全 0 返回会让软件看起来“读成功”，但运行时会给 RF 写入无效内容，属于危险的假成功。

拆分后：

- `ceva_port_platform.c`
  - 只保留板级 shim。
  - 对暂时不能接上的硬件接口保留 `TODO(toto)`。
- `ceva_port_rf_params.c`
  - 独立提供 `flash_init()`、`flash_identify()`、`flash_read()`、`flash_write()`、`flash_erase()`。
  - `flash_read()` 只支持 BTIPT program/data 两段。
  - write/erase 明确返回错误，因为当前 Zephyr port 的 BTIPT RF image 是构建期只读 blob。
- `gen_btipt_rf_blob.py`
  - 构建期读取 CEVA `.mem`。
  - 输出 build tree 内的 `ceva_btipt_rf_blob.c`。

这使职责边界更清楚：平台 shim 是“板级外设缺口”，RF 参数文件是“CEVA BTIPT image 来源”。

## 10. 当前真实实现与 stub 状态

已经真实接上的内容：

- Zephyr HCI driver 注册、open、send、RX parser。
- CEVA H4TL/HCI 虚拟 EIF byte stream。
- CEVA vendor source CMake 集成。
- BTIPT T28ES3 program/data `.mem` 到 flash blob 的生成。
- `flash_read()` 对 BTIPT image offset 的读取。
- OpenTitan DTS binding 和 disabled SoC 节点。
- Zephyr build 环境 pixi 任务。
- in-RAM NVDS cache。
- Classic SCO/eSCO PCM route NVDS defaults：`PARAM_ID_SYNC_CONFIG` 返回 `0x0011`，表示 link0/link1 均选择 `AUDIO_DATA_PATH_PCM`；`PARAM_ID_PCM_SETTINGS` 返回 CEVA `ld.c` 中的默认 8 字节 PCM register 配置。
- Zephyr entropy 到 CEVA `rwip_rand()` 的最小适配。
- Zephyr kernel thread 到 CEVA `ke` scheduler 的最小适配。
- CEVA ISO over HCI data path：`CFG_ISOOHCI`、`isoohci.c`、`isoohci_in.c`、`isoohci_out.c` 已纳入 Zephyr full-controller 构建，标准 BLE Audio CIS/BIS SDU 走 HCI ISO packet。
- Zephyr Host BLE Audio 配置：`overlay-iso.conf` 打开 central/peripheral、observer/broadcaster、periodic advertising sync、ISO central/peripheral/broadcaster/sync receiver、BAP unicast server/client、broadcast source/sink/assistant/delegator、PACS/ASCS、CSIP、CAP acceptor/initiator/commander。
- OpenTitan upstream Earlgrey SRAM size 保持 128 KB；CEVA BTDM sample overlays 面向自研 OpenTitan BTDM bring-up 目标覆盖为 480 KiB SRAM。
- BLE Audio + GATT 数据通道 sample：`samples/bluetooth/hci_ceva_btdm_ble_audio_data` 已 build/link 通过，证明 CEVA ISO over HCI 与普通 BLE ATT/GATT 数据服务可在同一镜像中共存。
- Classic HFP AG sample：`samples/bluetooth/hci_ceva_btdm_classic_audio` 已接入 Zephyr Classic/HFP 应用配置；CEVA BR/EDR/ACL/SCO source set 和 BLE/ISO controller 开关在 480 KiB SRAM 目标上已 build/link 通过。

仍是 shim/stub 或待硬件确认的内容：

- OpenTitan CEVA BTDM wrapper clock/reset register contract。
- RF sysclk gate 具体控制方式。
- platform reset 对接 OpenTitan rstmgr 的方式。
- NVDS 持久化到 Zephyr settings/NVS/FCB/OTP/flash 的策略。
- OpenTitan wrapper/板级 PCM/codec routing；CEVA controller 侧 PCM route 已配置，但顶层硬件仍需把 PCM pins 接出去。
- LED/LCD/DMA 参考板 API 的真实 OpenTitan 等价实现。
- A2DP SBC codec module：当前 west workspace 没有 `libsbc`，缺少 `sbc_encoder.h`/`oi_codec_sbc.h`，所以 A2DP sample 没有被纳入已验证范围。

## 11. `TODO(toto)` 列表和原因

当前代码中保留的 `TODO(toto)` 都对应“不能仅靠现有软件仓库安全完成”的点：

1. `ceva_port_platform.c` / `platform_reset()`
   - 需要 OpenTitan reset manager 中 CEVA BTDM reset line 的 DTS/寄存器合同。
   - 在合同明确前，软件不能随意写 rstmgr 或 wrapper register。

2. `ceva_port_platform.c` / `plf_rf_sysclk_cntl_rf_sysclk_en()`
   - vendor `rf_btipt.c` 会在 RF 初始化期间打开 RF sysclk。
   - 但当前 Zephyr tree 没有明确 CEVA BTDM wrapper 或 OpenTitan clkmgr 的 RF sysclk gate register。
   - 需要硬件团队给出寄存器说明后才能实现。

3. `ceva_port_platform.c` / `plf_data_path_itf_get()`
  - 标准 BLE Audio 已走 CEVA ISO over HCI (`ISO_DP_ISOOHCI`) path，不依赖这个平台 hook。
  - 该 hook 只用于 vendor-specific/platform-specific data path，例如 Bluegrip `isopcm` 那类 PCM 硬件直连路径。
  - 如果产品需要 OpenTitan PCM/I2S/codec 直连音频，需要硬件团队先给出 PCM/I2S register、DMA/IRQ、时钟和 codec routing 合同，再补真实 `data_path_itf`。

4. `ceva_port_rf_params.c` / non-blob BTIPT image source
   - full-controller + `btipt` RF 现在通过 CMake 生成 blob。
   - 若未来改成从 OpenTitan flash/OTP 运行时读取，需要定义 flash layout、更新机制和权限。

5. `ceva_port_nvds.c` / settings load/save
   - NVDS 当前是 in-RAM cache。
   - 持久化需要应用选择 Zephyr settings backend，并明确 OpenTitan flash/OTP wear policy 和 ownership。
  - Classic sync/PCM 的 CEVA defaults 已在 in-RAM shim 中提供；后续 settings backend 应保留覆盖能力，不能把这两个 tag 固化到不可配置。

6. `samples/bluetooth/hci_ceva_btdm_classic_audio` / Classic HFP/SCO runtime audio
  - Zephyr Classic HFP AG 应用和真实 CEVA BR/EDR controller build 已接入，并在 480 KiB SRAM custom OpenTitan target 上 build/link 通过。
  - CEVA old-style SCO/eSCO 已显式配置为 controller PCM route；当前 Zephyr host stack 没有 `BT_BUF_SCO`/通用 SCO payload 接收路径，仓库内其它 vendor driver 也采用 controller/vendor PCM route 模式。
  - 当前 OpenTitan CEVA BTDM wrapper 把 PCM 输入绑定为 0，PCM 输出留在 wrapper 内部；需要硬件把 `pcmfsync`、`pcmclk`、`pcmdin`、`pcmdout` 提升到 SoC/board codec route 后，才能声明端到端语音完成。

7. `samples/bluetooth/hci_ceva_btdm_classic_audio` / A2DP
  - Zephyr A2DP source sample 依赖 `libsbc` west module。
  - 当前 workspace 没有 `sbc_encoder.h` 和 `oi_codec_sbc.h`，所以 A2DP 保持 TODO，避免用不可编译配置冒充已支持。

这些 TODO 不是遗漏代码，而是硬件/系统集成合同尚未在当前代码库中出现。保留标记可以避免把 no-op 假装成真实实现。

## 12. 构建环境

本仓库新增 `pixi.toml` 和 lockfile，用于 Linux 上可重复构建。关键环境内容包括：

- `pixi`。
- `west`。
- `cmake` / `ninja`。
- Zephyr Python 依赖。
- Zephyr SDK 1.0.1，安装在 workspace sibling `.zephyr-sdk/zephyr-sdk-1.0.1`。
- west workspace 位于 `/home/user201/project/.west`。
- 外部模块：
  - `modules/crypto/mbedtls`
  - `modules/crypto/tf-psa-crypto`

常用验证命令：

```sh
pixi run ceva_hci_config
pixi run ceva_hci_full_config
pixi run ceva_hci_audio_config
pixi run ceva_hci_ble_audio_data_config
pixi run ceva_hci_classic_audio_config
python3 util/ceva_btdm/check_autogen_headers.py
git diff --check
```

OpenTitan full-chip RTL 仿真相关命令：

```sh
pixi run ceva_btdm_air_peer
pixi run ceva_hci_ble_audio_data_sim_vphy
pixi run ceva_hci_ble_audio_data_sim_vphy_dpi
pixi run ceva_hci_classic_audio_sim_vphy
pixi run ceva_hci_classic_audio_sim_vphy_dpi
```

其中 `*_sim_vphy` 使用 OpenTitan 内部 BTDM0<->BTDM1 virtual PHY 目标；`*_sim_vphy_dpi` 使用 OpenTitan `sim_ceva_btdm_vphy_dpi` 目标，把 BTDM0 空口接到 Rust/UDP peer。运行 `*_sim_vphy_dpi` 前，另一个终端先执行 `pixi run ceva_btdm_air_peer`。

三个 sample build 的意义不同：

- `ceva_hci_config`
  - 默认 loopback/porting-only。
  - 用来确认 Zephyr driver、DTS、Kconfig、基础 porting 编译可用。
- `ceva_hci_full_config`
  - 关闭 loopback 和 porting-only。
  - 编译链接 CEVA vendor controller 源码。
  - 同时触发 BTIPT RF blob 生成。
- `ceva_hci_audio_config`
  - 在 full-controller 基础上叠加 `overlay-iso.conf`。
  - 打开 Zephyr Host BLE Audio/BAP/CAP、Host ISO roles 和 CEVA `CFG_ISOOHCI`。
  - 验证标准 BLE Audio 的 HCI ISO 编译/链接路径。
- `ceva_hci_ble_audio_data_config`
  - 构建独立 BLE Audio + GATT 数据通道 sample。
  - 当前已验证通过：ROM 434,036 B，RAM 93,892 B / 480 KiB。
- `ceva_hci_classic_audio_config`
  - 构建 Classic HFP AG sample。
  - 当前已验证通过：ROM 629,464 B，RAM 138,808 B / 480 KiB。验证配置包含 CEVA BLE、BR/EDR、Central、Peripheral、Broadcaster、Observer、CIS、BIS、ISOGEN、ISOOHCI、ACL=7、SCO=2。

OpenTitan full-chip RTL 验证状态：

- `sim_ceva_btdm_vphy_dpi` FuseSoC setup 已验证通过，生成 filelist 包含 `vphy_2wire.sv`、`btdmdpi.sv`、`btdmdpi.c`、`-DCEVA_BTDM_AIR_VPHY_DPI=1`、`-UCEVA_BTDM_STUB`。
- `sim_ceva_btdm_vphy` 回归 setup 已验证通过，生成 filelist 只包含 `-DCEVA_BTDM_AIR_VPHY_2WIRE=1`，不再误带外部 BTDM DPI 文件。
- Rust peer 已通过 `rustc util/ceva_btdm/btdm_air_peer.rs -O` 编译验证。
- BTDM DPI C endpoint 已通过 `gcc -fsyntax-only -std=c11 -Wall -Wextra` 验证。
- 当前机器已用户态安装 Verilator 4.210 到 `~/.local/verilator/4.210`，并通过 OpenTitan `check_tool_requirements_verilator`。`sim_ceva_btdm_vphy_dpi` full-chip model 已完成 48-job 并行构建，产出 `Vchip_sim_tb`，大小约 127 MiB。

## 13. 运行时风险

尽管 full-controller 可以编译链接，通过真实硬件运行仍有风险：

1. CEVA BTDM wrapper MMIO/IRQ 是否与 DTS 中节点完全一致，需要在目标 bitstream 上确认。
2. BTIPT RF `.mem` 来自 CEVA Gaia/Bluegrip FPGA image 目录，和 OpenTitan 集成的 BTIPT RTL 版本必须匹配。
3. RF sysclk gate 仍是 TODO；如果真实硬件要求显式打开 clock，RF 初始化可能失败。
4. reset path 仍是 TODO；controller fatal reset 当前只记录日志。
5. NVDS 没有持久化，BD_ADDR、TX power table、RF 参数覆盖等运行时配置重启后会丢失。
6. 标准 BLE Audio HCI ISO path 已编译链接；但 PCM/平台直连 audio path 仍需要 OpenTitan PCM/I2S/codec 硬件合同。
7. Classic HFP/SCO 已补到 CEVA controller PCM route，不等于端到端语音已完成；当前 OpenTitan wrapper 仍 tie-off PCM pins，需要硬件顶层/板级 codec route。
8. 当前验证主要是 build/link 级别，还没有真实 OpenTitan+BTIPT 板级 HCI Reset/LE Set Adv Enable/scan/connection/CIS/BIS/HFP/SCO 运行日志。
9. Full-chip Verilator 外部空口 aperture 已经接到线级 `vphy_2wire.air_tx/air_rx`，但 Rust peer 当前只实现 idle/loopback 验证；它不是完整 BLE/BR-EDR Link Layer peer，也不会自动完成 advertising、connection、CIS/BIS 或 SCO 协议交互。
10. 本机 Verilator build 已可用；后续运行 `*_sim_vphy_dpi` 仍需要先准备 Zephyr sample ELF、test ROM VMEM 和 OTP VMEM，并启动 Rust air peer。

## 14. 后续建议

建议按以下顺序推进硬件 bring-up：

1. 在目标 OpenTitan bitstream 中确认 CEVA BTDM instance、MMIO base、EM window、PLIC interrupt line。
2. 打开 DTS 中对应 `ceva_btdm` 节点，并只启用一个 instance 做 bring-up。
3. 用 `full_controller.conf` 构建固件。
4. 上板后先跑 HCI Reset，确认 IRQ、H4TL event、scheduler 都在动。
5. 确认 BTIPT RF version 和 `.mem` image 匹配。
6. 实现 RF sysclk gate。
7. 实现 platform reset。
8. 再做 BLE advertising/scanning。
9. 将 OpenTitan CEVA BTDM wrapper 的 PCM pins/clocking 提升到 SoC 顶层或接入板级 codec/audio interface，完成 Classic HFP/SCO end-to-end voice。
10. 若需要 Classic A2DP，补齐 west `libsbc` module 后再接入 A2DP source/sink sample。
11. 在 Rust `btdm_air_peer` 中实现协议级外部 peer：先解析/生成 `vphy_2wire` frame，再补 BLE advertising/scanning/connection smoke path，最后扩展到 ISO/CIS/BIS 和需要的 BR/EDR/SCO 场景。
12. 最后补 NVDS 持久化和需要的 PCM/平台直连 audio data path。

## 15. 本次完成情况

本次完成：

- 把平台 shim 和 RF 参数/flash 后端拆成独立文件。
- 接入 CEVA BTIPT T28ES3 `.mem` image 的构建期转换。
- 去掉危险的全 0 `flash_read()` 成功返回。
- 接入 CEVA ISO over HCI (`CFG_ISOOHCI`) data path，用于标准 BLE Audio HCI ISO。
- 打开 BLE Audio/BAP/CAP/ISO sample overlay，并增加 `pixi run ceva_hci_audio_config` 验证任务。
- 新增 `samples/bluetooth/hci_ceva_btdm_ble_audio_data`，实现 BLE Audio 配置与 BLE GATT notify/write 数据通道同镜像共存，并通过 `pixi run ceva_hci_ble_audio_data_config` 验证。
- 新增 `samples/bluetooth/hci_ceva_btdm_classic_audio`，接入 Zephyr HFP Audio Gateway 作为 Classic 音频 bring-up sample。
- 增加 CEVA Classic SCO/eSCO PCM route：扩展 NVDS tag 表覆盖 `PARAM_ID_SYNC_CONFIG`/`PARAM_ID_PCM_SETTINGS`，并提供 CEVA 默认 PCM settings，让 old-style HCI synchronous connection 命令明确走 controller PCM。
- 从 CEVA `RW-BT-CORE-REG.xls` 生成并提交 BT core/eSCO/audio register headers，给 CEVA BR/EDR 缺少生成头的情况保留 CMake 早失败诊断。
- 给 CEVA BTDM samples 增加 480 KiB SRAM custom OpenTitan overlay，并通过 `pixi run ceva_hci_classic_audio_config` 验证 full-controller Classic HFP build/link。
- 增加 OpenTitan full-chip Verilator 外部空口 target 和 Zephyr pixi 任务：sample 固件可烧进 simulated flash，BTDM0 空口通过 `vphy_2wire` + UDP DPI 暴露给 Rust peer。
- 新增无依赖 Rust `btdm_air_peer`，提供 `idle`/`loopback` 模式用于验证仿真器开洞和 host process 通路。
- 保持 upstream OpenTitan Earlgrey SRAM DTS size 为 128 KB，与 board yaml/doc 保持一致。
- 为无法凭当前代码库实现的硬件接口加 `TODO(toto)` 和原因说明。
- 补充本详细实现报告。

本次没有做：

- 不修改 CEVA vendor source 本体。
- 不把 CEVA `.mem` 内容复制进 Zephyr 源码树。
- 不虚构 OpenTitan clock/reset/OTP/flash register。
- 不在没有硬件合同的情况下强行实现 RF sysclk/reset/NVDS 持久化。
- 不手写/猜测 CEVA `reg_btcore.h` 或 Classic BT core register map；BT core headers 来自 CEVA generator 输出。
- 不伪造 Zephyr host SCO payload API；当前 Zephyr host 没有通用 SCO RX buffer path，Classic 语音按 CEVA/controller PCM route 补全到软件边界。
- 不把缺少 `libsbc` 的 A2DP 路径声明为已验证。
- 不把当前 Rust loopback peer 声称为完整外部蓝牙设备；协议级 BLE/BR-EDR peer 仍需后续实现。
- 不声称当前 Rust loopback peer 等价于协议级外部蓝牙设备；本机已完成 full-chip Verilator model build，但 BLE/BR-EDR peer 协议模型仍需继续实现。
