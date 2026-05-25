# 从 0 开始配置 OpenTitan 调试环境

这份文档假设你是第一次配环境，目标只有一个：

**把 `C:\Users\jchzc\Desktop\highmembit\zephyr.elf` 烧到板子上，然后用 J-Link + GDB 调试它。**

本文档会按最笨、最稳的顺序来写，不跳步。

---

## 1. 最终你要做成什么样

最后应该满足这几件事：

1. 你打开 PowerShell，能正常使用 `python`
2. 你能运行烧录脚本：
   `C:\Users\jchzc\Desktop\flash_ot_elf.py`
3. 你能启动：
   `D:\jlink\JLinkGDBServerCL.exe`
4. 你能启动：
   `riscv32-unknown-elf-gdb`
5. 你能在 GDB 里停到：
   - `__start`
   - `main()`
6. 你能在 GDB 里直接看到本地源码：
   `D:\opentitan\zephyr\samples\add_highmem\add_highmem.c`

---

## 2. 你需要安装什么

你至少需要这 4 类东西：

1. Python
2. J-Link 软件包
3. RISC-V GDB 工具链
4. Python 依赖 `pylink-square`

---

## 3. 官方下载地址

下面是官方入口。版本以后可能会变，所以优先点官网页面，不要迷信旧版本号。

### 3.1 Python

官方首页：

- https://www.python.org/downloads/windows/

建议：

- 下 Windows x86-64 版本
- 安装时勾选 `Add python.exe to PATH`

### 3.2 SEGGER J-Link

官方首页：

- https://www.segger.com/downloads/jlink/

你安装完以后，通常会得到这些文件：

- `JLink.exe`
- `JLinkGDBServer.exe`
- `JLinkGDBServerCL.exe`
- `JLink_x64.dll`

你这台机器上当前路径是：

- `D:\jlink\JLinkGDBServerCL.exe`
- `D:\jlink\JLink_x64.dll`

### 3.3 RISC-V GDB 工具链

官方 xPack 页面：

- https://xpack-dev-tools.github.io/riscv-none-elf-gcc-xpack/

常见可执行文件名：

- `riscv32-unknown-elf-gdb`
- 或 `riscv-none-elf-gdb`

你这台机器当前可用的是：

- `C:\Users\jchzc\AppData\Local\pixi\bin\riscv32-unknown-elf-gdb.cmd`

### 3.4 Python 包 `pylink-square`

官方 PyPI 页面：

- https://pypi.org/project/pylink-square/

安装命令：

```powershell
pip install pylink-square
```

---

## 4. 先确认你本机现在的关键文件

你当前已经在用这些路径：

- ELF：
  `C:\Users\jchzc\Desktop\highmembit\zephyr.elf`
- 烧录脚本：
  `C:\Users\jchzc\Desktop\flash_ot_elf.py`
- J-Link GDB Server：
  `D:\jlink\JLinkGDBServerCL.exe`
- J-Link DLL：
  `D:\jlink\JLink_x64.dll`
- OpenTitan 工作目录：
  `D:\opentitan`
- 本地源码目录：
  `D:\opentitan\zephyr\samples\add_highmem\add_highmem.c`

---

## 5. 配 Python 环境

### 5.1 为什么要配这个

你的烧录脚本是 Python 写的，里面还依赖 `pylink-square` 去控制 J-Link。

如果 `python` 本身坏掉，烧录第一步就过不去。

### 5.2 最稳的做法：给 `D:\opentitan` 单独建一个虚拟环境

打开 PowerShell，执行：

```powershell
D:\python\python.exe -m venv D:\opentitan\.venv
```

如果你本机 Python 路径不是这个，就改成你自己的正常 Python。

### 5.3 激活虚拟环境

```powershell
D:\opentitan\.venv\Scripts\Activate.ps1
```

激活成功后，PowerShell 前面通常会出现：

```text
(.venv)
```

### 5.4 安装依赖

```powershell
python -m pip install --upgrade pip
python -m pip install pylink-square
```

### 5.5 验证 Python 和 PyLink

```powershell
python -c "import sys; print(sys.executable)"
python -c "import pylink; print('pylink ok')"
```

如果第二条输出 `pylink ok`，说明 Python 环境已经能跑烧录脚本了。

---

## 6. 进入 `D:\opentitan` 就自动进环境

如果你不想每次手动激活，可以用 PowerShell profile 自动处理。

你这台机器已经配过一次，核心逻辑是：

1. 打开新的 PowerShell
2. `cd D:\opentitan`
3. 自动进入 `D:\opentitan\.venv`

你可以验证：

```powershell
cd D:\opentitan
$env:VIRTUAL_ENV
Get-Command python
```

正常应该看到：

- `VIRTUAL_ENV` 指向 `D:\opentitan\.venv`
- `python` 指向 `D:\opentitan\.venv\Scripts\python.exe`

如果没有自动进环境，就手动执行：

```powershell
D:\opentitan\.venv\Scripts\Activate.ps1
```

---

## 7. 确认烧录脚本能跑

先在 `D:\opentitan` 下进入环境：

```powershell
cd D:\opentitan
```

然后试一下帮助信息：

```powershell
python C:\Users\jchzc\Desktop\flash_ot_elf.py --help
```

如果能看到：

```text
usage: flash_ot_elf.py ...
```

说明脚本本身能启动。

---

## 8. 正式烧录 ELF

这一步只是烧录，不让程序自动跑起来。

命令：

```powershell
python C:\Users\jchzc\Desktop\flash_ot_elf.py C:\Users\jchzc\Desktop\highmembit\zephyr.elf --norestart
```

你应该在一个 PowerShell 窗口里单独执行它。

这个窗口不要急着关。

---

## 9. 启动 J-Link GDB Server

再打开第二个 PowerShell 窗口，执行：

```powershell
D:\jlink\JLinkGDBServerCL.exe -if JTAG -device RISC-V -endian little -speed 1000 -port 2331
```

说明：

- `-if JTAG`：使用 JTAG
- `-device RISC-V`：目标是 RISC-V
- `-speed 1000`：JTAG 速度 1000 kHz
- `-port 2331`：GDB 默认连这个端口

看到下面这句时，不要关窗口：

```text
Waiting for GDB connection...
```

这说明 J-Link 已经准备好，正在等 GDB 连进来。

---

## 10. 启动 GDB

再打开第三个 PowerShell 窗口，执行：

```powershell
C:\Users\jchzc\AppData\Local\pixi\bin\riscv32-unknown-elf-gdb.cmd C:\Users\jchzc\Desktop\highmembit\zephyr.elf
```

进入 GDB 后，不要乱输，按下面顺序来。

---

## 11. 第一次连板调试的完整命令

在 GDB 里依次输入：

```gdb
set remotetimeout 60
target remote localhost:2331
monitor halt
monitor reset
hbreak *0x20000400
continue
```

这一步的目标是：

**先停在程序入口 `__start`。**

接着继续：

```gdb
hbreak main
continue
```

这一步的目标是：

**停在 `main()` 的第一条可执行语句。**

---

## 12. 为什么会停在第 227 行

这是正常的。

你的 `main()` 在源码里大概是这样：

```c
int main(void)
{
    printk(...);
```

GDB 通常会停在 **第一条真正可执行语句**，不是停在 `int main(void)` 这一行本身。

你现在这份源码里，对应行号是：

- `225`：`int main(void)`
- `227`：第一条 `printk(...)`

所以 GDB 停在 `227` 完全正常。

---

## 13. 让 GDB 能显示你本地源码

### 13.1 为什么要做映射

ELF 里记的是编译机器上的 Linux 路径，例如：

```text
/home/user008/zephyr/samples/add_highmem/add_highmem.c
```

但你本机源码在 Windows 路径：

```text
D:\opentitan\zephyr\samples\add_highmem\add_highmem.c
```

所以你要告诉 GDB：这两个其实是同一个文件。

### 13.2 映射命令

```gdb
set substitute-path /home/user008/zephyr D:/opentitan/zephyr
```

然后测试：

```gdb
list
```

如果当前停在 `main()`，就应该能看到源码。

### 13.3 如果停在 `vector.S` 还看不到

这也正常，因为你本地不一定有：

```text
D:\opentitan\zephyr\soc\common\riscv-privileged\vector.S
```

这不影响你后面在 `main()` 看 `add_highmem.c`。

---

## 14. 每次都要重新映射吗

如果你什么都不配，**每次重新打开 GDB 都要再输一次**：

```gdb
set substitute-path /home/user008/zephyr D:/opentitan/zephyr
```

更好的做法是写一个 `.gdbinit`。

---

## 15. 配 `.gdbinit`，以后自动映射

在 `D:\opentitan` 下新建文件：

```text
D:\opentitan\.gdbinit
```

内容建议写成：

```gdb
set substitute-path /home/user008/zephyr D:/opentitan/zephyr
set remotetimeout 60

define otconnect
  target remote localhost:2331
  monitor halt
  monitor reset
end
```

这样以后你进 GDB 后只要输入：

```gdb
otconnect
```

就能自动连板并 reset。

---

## 16. 你以后每次调试的最短流程

### 窗口 1：烧录

```powershell
cd D:\opentitan
python C:\Users\jchzc\Desktop\flash_ot_elf.py C:\Users\jchzc\Desktop\highmembit\zephyr.elf --norestart
```

### 窗口 2：J-Link GDB Server

```powershell
D:\jlink\JLinkGDBServerCL.exe -if JTAG -device RISC-V -endian little -speed 1000 -port 2331
```

### 窗口 3：GDB

```powershell
C:\Users\jchzc\AppData\Local\pixi\bin\riscv32-unknown-elf-gdb.cmd C:\Users\jchzc\Desktop\highmembit\zephyr.elf
```

进 GDB 后：

```gdb
set substitute-path /home/user008/zephyr D:/opentitan/zephyr
set remotetimeout 60
target remote localhost:2331
monitor halt
monitor reset
hbreak *0x20000400
continue
hbreak main
continue
```

---

## 17. 到 `main()` 后怎么调

先看现场：

```gdb
list
bt
info locals
display/i $pc
```

然后开始单步：

```gdb
next
next
step
```

说明：

- `next`：走下一行，但不进入函数内部
- `step`：走下一行，如果这一行调用函数，就进去

---

## 18. 建议下的关键断点

你这份代码里，建议下这些断点：

```gdb
break coralnpu_load_firmware
break coralnpu_start
break coralnpu_wait_done
break coralnpu_halt_and_read_loop
break coralnpu_waveform_read_loop
```

看当前断点：

```gdb
info breakpoints
```

删掉一个多余断点：

```gdb
delete 3
```

---

## 19. 常用 GDB 指令速查

下面这些够你日常用了。

### 19.1 断点

```gdb
hbreak main
break coralnpu_start
break add_highmem.c:227
info breakpoints
delete 3
disable 2
enable 2
clear add_highmem.c:227
```

说明：

- `hbreak`：硬件断点，代码在 flash 里时优先用这个
- `break`：普通断点

### 19.2 运行控制

```gdb
continue
next
step
finish
until
advance add_highmem.c:240
```

说明：

- `continue`：继续运行到下一个断点
- `next`：单步，不进函数
- `step`：单步，进函数
- `finish`：直接跑出当前函数

### 19.3 查看源码

```gdb
list
list 225,240
list add_highmem.c:202,220
list main
info source
```

### 19.4 查看变量

```gdb
info args
info locals
p done
p/x done
p i_loop
ptype done
display done
undisplay 1
set var i_loop = 0
```

### 19.5 查看寄存器

```gdb
info registers
p/x $pc
p/x $sp
p/x $ra
p/x $a0
set $pc = 0x20000400
```

### 19.6 查看内存和寄存器映射

```gdb
x/4wx 0x40A00000
x/8wx 0x40800000
x/8wx 0x40900040
x/1wx 0x40900060
x/32bx 0x10000000
set {int}0x40A00000 = 1
```

说明：

- `x/4wx`：按 4 个 32-bit 十六进制字读取
- `set {int}地址 = 值`：直接写内存或 MMIO

### 19.7 观察点

```gdb
watch done
watch i_loop
rwatch done
awatch done
info watchpoints
```

### 19.8 调用栈

```gdb
bt
frame 0
frame 1
up
down
info frame
```

### 19.9 汇编

```gdb
disassemble
disassemble /m main
x/10i $pc
display/i $pc
```

---

## 20. 你现在这份源码最值得看的几处

你当前本地文件：

- `D:\opentitan\zephyr\samples\add_highmem\add_highmem.c`

你可以重点看这些位置：

```text
202  coralnpu_halt_and_read_loop()
215  val = npu_read32(CORALNPU_SHARED_OFFSET);
225  int main(void)
227  printk("coralnpu: highmem scheme-6 smoke test\n");
235  coralnpu_load_firmware();
238  coralnpu_start();
```

如果你想直接看 `coralnpu_halt_and_read_loop()`：

```gdb
list add_highmem.c:202,220
break coralnpu_halt_and_read_loop
continue
```

---

## 21. 常见问题

### 21.1 `python` 跑不起来

如果看到类似：

```text
ModuleNotFoundError: No module named 'encodings'
```

说明你调用到了坏掉的 Python，不是脚本错了。

应该切到正常 Python 或 `.venv` 里的 Python。

### 21.2 J-Link GDB Server 一会儿就退出

如果看到：

```text
Waiting for GDB connection...
Restoring target state and closing J-Link connection...
Shutting down...
```

说明 GDB 没及时连进来，或者会话结束了。

先开 J-Link Server，再立刻开 GDB 连它。

### 21.3 `list` 看不到源码

先确认你已经执行：

```gdb
set substitute-path /home/user008/zephyr D:/opentitan/zephyr
```

然后再试：

```gdb
list add_highmem.c:225,240
```

### 21.4 提示 `Source file is more recent than executable`

这不是致命错误，只是说本地 `.c` 文件时间和 ELF 里的编译信息不是完全一致。

只要关键行号能对上，一般还能正常调。

---

## 22. 最后给你一份最短抄作业版

### 第一步

```powershell
cd D:\opentitan
python C:\Users\jchzc\Desktop\flash_ot_elf.py C:\Users\jchzc\Desktop\highmembit\zephyr.elf --norestart
```

### 第二步

```powershell
D:\jlink\JLinkGDBServerCL.exe -if JTAG -device RISC-V -endian little -speed 1000 -port 2331
```

### 第三步

```powershell
C:\Users\jchzc\AppData\Local\pixi\bin\riscv32-unknown-elf-gdb.cmd C:\Users\jchzc\Desktop\highmembit\zephyr.elf
```

### 第四步：进 GDB 后输入

```gdb
set substitute-path /home/user008/zephyr D:/opentitan/zephyr
set remotetimeout 60
target remote localhost:2331
monitor halt
monitor reset
hbreak *0x20000400
continue
hbreak main
continue
list
bt
info locals
display/i $pc
```

---

## 23. 这份文档对应你当前机器的实际路径

- 工作目录：`D:\opentitan`
- 虚拟环境：`D:\opentitan\.venv`
- ELF：`C:\Users\jchzc\Desktop\highmembit\zephyr.elf`
- 烧录脚本：`C:\Users\jchzc\Desktop\flash_ot_elf.py`
- 本地源码：`D:\opentitan\zephyr\samples\add_highmem\add_highmem.c`
- J-Link：`D:\jlink\JLinkGDBServerCL.exe`
- GDB：`C:\Users\jchzc\AppData\Local\pixi\bin\riscv32-unknown-elf-gdb.cmd`

如果这些路径以后变了，记得同步改命令。
