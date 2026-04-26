# FRDM-MCXA156 + top_fpga I3C 测试操作手册

## 环境说明

| 项目 | 内容 |
|------|------|
| 主机 OS | Windows，工作目录 `D:\source_code\zephyr` |
| 构建工具 | pixi（`pixi.toml` 管理），ninja 直接调用 |
| SDK | `C:\zephyr-sdk-1.0.1\zephyr-sdk-1.0.1` |
| 目标板 | FRDM-MCXA156（MCX A156，ARM Cortex-M33） |
| DUT | top_fpga（SPI register slave + I2C slave @ 0x50） |
| 构建输出 | `D:\source_code\zephyr\build\frdm_mcxa156_i3c\` |

---

## 步骤一：编译固件

> **注意**：由于 pixi 环境内 CMake 4.3.2 与 Zephyr 存在兼容性问题，  
> **首次**或**修改代码后**需要分两步完成：先用 `pixi run build-i3c` 触发 CMake 配置，  
> 再用 ninja 直接编译。后续增量编译只需第二步。

### 1.1 首次 / 修改代码后——完整编译

打开 PowerShell，进入工作目录：

```powershell
cd D:\source_code\zephyr
```

**第一步**：触发 CMake 配置（会失败，但目的是生成 build.ninja，忽略报错）：

```powershell
pixi run build-i3c
```

> 预期输出末尾含 `CMake Error` 或 `FATAL ERROR`，属正常现象，  
> 只要看到 `-- Build files have been written to: ...frdm_mcxa156_i3c` 即可继续。

**第二步**：直接用 ninja 编译：

```powershell
$env:ZEPHYR_SDK_INSTALL_DIR = "C:\zephyr-sdk-1.0.1\zephyr-sdk-1.0.1"
$env:ZEPHYR_BASE            = "D:\source_code\zephyr\zephyr"
.pixi\envs\default\Library\bin\ninja.exe -C build\frdm_mcxa156_i3c
```

编译成功标志：

```
[178/178] Linking C executable zephyr\zephyr.elf
Memory region    Used Size   Region Size   %age Used
         FLASH:    ~54 KB          1 MB      ~5%
           RAM:    ~10 KB        120 KB      ~8%
```

### 1.2 增量编译（仅修改了 .c / .h，未改 Kconfig / DTS）

```powershell
cd D:\source_code\zephyr
$env:ZEPHYR_SDK_INSTALL_DIR = "C:\zephyr-sdk-1.0.1\zephyr-sdk-1.0.1"
$env:ZEPHYR_BASE            = "D:\source_code\zephyr\zephyr"
.pixi\envs\default\Library\bin\ninja.exe -C build\frdm_mcxa156_i3c
```

### 1.3 编译产物位置

| 文件 | 用途 |
|------|------|
| `build\frdm_mcxa156_i3c\zephyr\zephyr.elf` | GDB 调试 / Ozone |
| `build\frdm_mcxa156_i3c\zephyr\zephyr.bin` | 直接烧录 |
| `build\frdm_mcxa156_i3c\zephyr\zephyr.map` | 符号地图 |

---

## 步骤二：烧录固件

### 方式 A：LinkServer（NXP 官方，推荐）

```powershell
cd D:\source_code\zephyr
$env:ZEPHYR_SDK_INSTALL_DIR = "C:\zephyr-sdk-1.0.1\zephyr-sdk-1.0.1"
$env:ZEPHYR_BASE            = "D:\source_code\zephyr\zephyr"
.pixi\envs\default\Scripts\west.exe flash -d build\frdm_mcxa156_i3c --runner linkserver
```

### 方式 B：J-Link

```powershell
.pixi\envs\default\Scripts\west.exe flash -d build\frdm_mcxa156_i3c --runner jlink
```

### 方式 C：直接拖拽 .bin（板子枚举为 U 盘时）

将 `build\frdm_mcxa156_i3c\zephyr\zephyr.bin` 拖拽复制到 FRDM 虚拟 U 盘即可。

---

## 步骤三：串口连接

| 参数 | 值 |
|------|----|
| 波特率 | 115200 |
| 数据位 | 8 |
| 停止位 | 1 |
| 校验 | None |
| 流控 | None |

推荐工具：PuTTY / Tera Term / XShell

板子上电 / 复位后，串口打印：

```
=================================================
 MCXA156 + top_fpga DV mirror
   1: T1 SPI ID readback
   2: T2 SPI RO_REGS loopback
   3: T3 I2C write -> WO_REGS
   4: T4 I2C read  -> RO_REGS
   5: T5 smoke (T1..T4)
   t: read P3T1755 temperature
   a: SPI send 'a' (legacy)
   0/h: skip / show this menu
=================================================
```

---

## 步骤四：手动执行测试用例

### T1 — SPI ID 回读

按键 `1`，预期输出：

```
--- T1: SPI ID readback ---
CHK OK   ID_HI: 0xa5
CHK OK   ID_LO: 0x3c
>>> T1 PASSED  (checks=2)
```

### T2 — SPI RO_REGS 环回

按键 `2`，预期输出：

```
--- T2: SPI RO_REGS loopback ---
CHK OK   RO[0]: 0xde
CHK OK   RO[1]: 0xad
CHK OK   RO[2]: 0xbe
CHK OK   RO[3]: 0xef
>>> T2 PASSED  (checks=4)
```

### T3 — I2C 写 → WO_REGS

按键 `3`，预期输出：

```
--- T3: I2C write -> WO_REGS ---
STATUS = 0x08 (bit3=osync_done)
CHK OK   WO[0]: 0x11
>>> T3 PASSED  (checks=2)
```

### T4 — I2C 读 → RO_REGS

按键 `4`，预期输出：

```
--- T4: I2C read -> RO_REGS ---
CHK OK   I2C_RD_BYTE: 0xde
>>> T4 PASSED  (checks=1)
```

### T5 — Smoke（T1..T4 全部）

按键 `5`，预期输出：

```
=== T5: SMOKE (T1..T4) ===
--- T1: SPI ID readback ---
...
--- T4: I2C read -> RO_REGS ---
...
>>> T5/SMOKE PASSED  (checks=9)
```

### 辅助功能

| 按键 | 说明 |
|------|------|
| `t` | 读取板载 P3T1755 温度，打印摄氏度 |
| `a` | SPI 发送 `0x61`，打印 rx 字节 |
| `h` | 重新显示菜单 |

---

## 步骤五：用 PowerShell 自动发送按键（无需手动串口工具）

```powershell
# 修改 COM3 为实际串口号
$port = New-Object System.IO.Ports.SerialPort COM3, 115200
$port.ReadTimeout  = 2000
$port.WriteTimeout = 1000
$port.Open()

foreach ($key in @("1","2","3","4","5")) {
    $port.Write($key)
    Start-Sleep -Milliseconds 800
    $out = $port.ReadExisting()
    Write-Host "=== Key '$key' ===" -ForegroundColor Cyan
    Write-Host $out
}

$port.Close()
```

---

## 常见问题

| 现象 | 原因 | 解决 |
|------|------|------|
| `spi_read_id ret=-5` | top_fpga SPI 未连接 / CS 线错误 | 检查 lpspi0 硬件连线 |
| `i2c_write ret=-5 (slave 0x50)` | top_fpga I2C slave 未上电或地址不匹配 | 检查 i3c0 SCL/SDA 连线，确认从机地址 |
| `STATUS = 0x00 (osync_done=0)` | 等待时间不足 / 同步逻辑未触发 | 确认 FPGA 固件已下载并运行 |
| `P3T1755 not found` | i3c DAA 未完成 | 确认板载温度传感器跳线正常 |
| `pixi run build-i3c` 报 `CMake Error` | CMake 4.3.2 兼容性问题 | 正常，继续执行 ninja 步骤 |

---

## 快速参考（一行命令汇总）

```powershell
# 完整编译（首次 or 改了 DTS/Kconfig）
pixi run build-i3c ; .pixi\envs\default\Library\bin\ninja.exe -C build\frdm_mcxa156_i3c

# 增量编译
.pixi\envs\default\Library\bin\ninja.exe -C build\frdm_mcxa156_i3c

# 烧录
.pixi\envs\default\Scripts\west.exe flash -d build\frdm_mcxa156_i3c

# 查看编译产物
Get-ChildItem build\frdm_mcxa156_i3c\zephyr | Where-Object { $_.Name -match "\.(elf|bin|map)$" }
```
