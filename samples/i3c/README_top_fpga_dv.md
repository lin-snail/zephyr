# MCXA156 + top_fpga 验证测试说明

本文件描述 `samples/i3c` 下基于 MCXA156 主控 + `top_fpga` (i3c-slave-design) 的板级验证用例，
以及它们与原始 SystemVerilog/UVM DV 测试 (`i3c/i3c-slave-design/unzipped/fpga/dv/`) 的对应关系。

---

## 1. 验证拓扑

```
   MCXA156 (Host / Master)                       top_fpga  (DUT)
   ┌──────────────────────┐                      ┌──────────────────────────┐
   │ lpspi0   (SPI M) ────┼──── SPI 4-wire ─────▶│ SPI register slave       │
   │                      │   (SCLK/MOSI/MISO/CS) │  CMD: 0x01 W / 0x02 R    │
   │                      │                      │       0xA5 ID            │
   │                      │                      │                          │
   │ i3c0     (I2C M)*────┼──── SCL / SDA  ─────▶│ I2C / I3C slave  @ 0x50  │
   │                      │                      │  RO_REGS / WO_REGS / ... │
   │ uart_console ────────┼──── 串口命令行       │                          │
   └──────────────────────┘                      └──────────────────────────┘

   * mcux_i3c 驱动同时实现 i2c_api，所以 app 直接对 i3c0 调用
     i2c_write() / i2c_read() 即可在 legacy I2C 模式下访问 top_fpga 的从机端。
```

DV 侧 `tb/top_fpga_if.sv` 用 SV/UVM 写了一个 SPI master BFM 和一个 I2C master BFM，
直接接到 `top_fpga` 的 pad 上。板上对应关系：

| DV BFM (`top_fpga_if.sv`)         | 板上实际硬件                          |
| --------------------------------- | ------------------------------------- |
| `spi_xfer_byte / spi_write_reg8`  | `lpspi0` (`SPI_DEV`)，`spi_transceive` |
| `i2c_write_byte / i2c_read_byte`  | `i3c0`   (`I3C_DEV`)，`i2c_write/read` |
| `apply_reset`                     | 板上复位按键 / `west flash` 后启动     |

DUT 在两种环境下完全相同：就是 `spi + i3c + fpga` 的 `top_fpga`。

---

## 2. top_fpga 寄存器映射

与 `dv/tests/top_fpga_test_pkg.sv` 中常量保持一致：

| 名称              | 地址          | 说明                                        |
| ----------------- | ------------- | ------------------------------------------- |
| `ADDR_ID_HI`      | `0x0000`      | ID 高字节，固定 `0xA5`                      |
| `ADDR_ID_LO`      | `0x0001`      | ID 低字节，固定 `0x3C`                      |
| `ADDR_SOFT_RST`   | `0x0002`      | 软复位                                      |
| `ADDR_CTRL`       | `0x0010`      | 控制寄存器（使能位通常写 `0x01`）           |
| `ADDR_SLV_SA`     | `0x0011`      | 从机静态地址（默认 `0x50`）                 |
| `ADDR_STATUS`     | `0x0020`      | 状态寄存器，bit3 = `osync_done` (粘滞)      |
| `ADDR_STATUS_CLR` | `0x0021`      | 写 `0x1F` 清状态                            |
| `ADDR_RO_BASE`    | `0x0100..103` | RO_REGS：MCU 经 SPI 写、I2C 主机读          |
| `ADDR_WO_BASE`    | `0x0200..203` | WO_REGS：I2C 主机写、MCU 经 SPI 读回        |
| `ADDR_TOUCH_BASE` | `0x0300..303` | TOUCH 寄存器                                |

SPI 帧格式：

```
  写:  CMD(0x01) | ADDR_H | ADDR_L | DATA
  读:  CMD(0x02) | ADDR_H | ADDR_L | dummy(pre-fetch) | DATA
  ID:  CMD(0xA5) | dummy  | dummy   →  rx[1]=ID_HI, rx[2]=ID_LO
```

I2C 协议格式（top_fpga 上的简单寄存器协议）：

```
  写: START | ADDR+W | REGIDX | DATA0 [.. DATAn] | STOP
  读: START | ADDR+R | DATA0 (master NACK)        | STOP
```

---

## 3. 测试用例（与 DV UVM tests 对照）

| 板上键 | 函数                  | DV 对应类                       | 校验点                                                |
| ------ | --------------------- | ------------------------------- | ----------------------------------------------------- |
| `1`    | `tc_t1_spi_id`        | `top_fpga_id_test`              | `ID_HI=0xA5`, `ID_LO=0x3C`                            |
| `2`    | `tc_t2_spi_loopback`  | `top_fpga_spi_loopback_test`    | `RO[0..3]` 写入 `DE AD BE EF` 后能 SPI 读回           |
| `3`    | `tc_t3_i2c_write`     | `top_fpga_i2c_write_test`       | I2C 写 `regidx=0,data=0x11` → SPI 读 `WO[0]==0x11`；`STATUS.bit3 (osync_done) == 1` |
| `4`    | `tc_t4_i2c_read`      | `top_fpga_i2c_read_test`        | SPI 写 `RO[0]=0xDE` → I2C 单字节读 `==0xDE`           |
| `5`    | `tc_t5_smoke`         | `top_fpga_smoke_test`           | 顺序跑 T1..T4                                          |

辅助键：

| 键   | 行为                                                |
| ---- | --------------------------------------------------- |
| `t`  | 读取板载 P3T1755 温度（保留旧 sample 行为）          |
| `a`  | 通过 lpspi0 发送 `0x61`（保留旧 sample 行为）        |
| `h`  | 打印菜单                                            |
| `0`  | skip                                                |

每个用例运行后会打印：

```
>>> Tx PASSED  (checks=N)
>>> Tx FAILED  (checks=N errors=M)
```

---

## 4. 涉及到的文件

| 文件                                         | 作用                                       |
| -------------------------------------------- | ------------------------------------------ |
| `samples/i3c/src/main.c`                     | 5 个测试用例 + UART 菜单 + SPI/I2C BFM    |
| `samples/i3c/prj.conf`                       | 启用 `CONFIG_I3C` / `CONFIG_I2C` / `CONFIG_SPI` / `CONFIG_P3T1755` |
| `samples/i3c/CMakeLists.txt`                 | 标准 Zephyr sample 工程                   |
| `boards/nxp/frdm_mcxa156/frdm_mcxa156.dts`   | `i3c0` / `lpspi0` / P3T1755 节点定义      |
| `i3c/i3c-slave-design/unzipped/fpga/dv/`     | 参考 SV/UVM testbench 源（DV 真值）        |

---

## 5. 与 DV 的不一致点 / 注意事项

1. **CRC / Pre-fetch byte**：DV BFM 的读时序是 `CMD + ADDR_H + ADDR_L + 1 byte pre-fetch + 1 byte data`，
   板上 main.c 完全照搬。如果 RTL 改了 pre-fetch 字节数，需要同步调整 `spi_read_reg8`。

2. **I2C 速率**：DV 用 200 kHz；板上速率由 `frdm_mcxa156.dts` 中 `i2c-scl-hz = <DT_FREQ_K(400)>` 决定，
   功能验证不受影响，时序极端的 case 需要额外注意。

3. **SPI 时序**：DV BFM 是 CPOL=0/CPHA=0/MSB first，5MHz；这里用 1MHz 保守一点，
   通过 `SPI_OP_MODE_MASTER | SPI_TRANSFER_MSB | SPI_WORD_SET(8)` 设置。

4. **i3c0 同时挂 P3T1755 + top_fpga 的 I2C slave**：两者地址不冲突
   （P3T1755 PID 通过 i3c device，top_fpga 走 legacy I2C @ 0x50）。
   如果将来 top_fpga 改用 I3C 动态地址，需要在 DTS 中增加节点并改用 `i3c_*` API。

5. **STATUS.bit3 (osync_done)**：DV 在 `repeat(1000) @(posedge clk_in)` 后采样；
   板上用 `k_msleep(2)` 等待，对 i3c0 时钟 4 MHz 已经足够。如果 RTL 改了同步层级数，需要调整。

6. **板上没接 top_fpga 时**：T1/T2 会在 `spi_transceive` 处看到读回全 0xFF/0x00，
   T3/T4 会在 `i2c_write/read` 处返回 `-EIO/-ENXIO`，main.c 都会用 `LOG_ERR` 打出来。

---

## 6. 编译 / 烧录命令

```powershell
# 在 zephyr workspace 根目录下
west build -b frdm_mcxa156 zephyr/samples/i3c -p auto
west flash
```

打开串口 (115200, 8N1)，按 `h` 看菜单，按 `5` 跑 smoke。
