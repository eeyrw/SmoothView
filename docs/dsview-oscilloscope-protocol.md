# DSView 示波器通信协议笔记

> 参考工程：`/home/yuan/DSView`（commit `8e3099b0`）
> 参考范围仅限 **DSCope 示波器**相关代码，不包含 DSLogic 逻辑分析仪协议、DSView UI 框架、协议解码器和数据存储格式。
>
> 主要依据：
> - `libsigrok4DSL/hardware/DSL/command.c` / `command.h`：USB 控制命令封装
> - `libsigrok4DSL/hardware/DSL/dsl.h`：设备配置表、通道模式、结构体
> - `libsigrok4DSL/hardware/DSL/dsl.c`：NVM、FPGA 配置与 ARM、USB 采集传输、DSO 状态包解析
> - `libsigrok4DSL/hardware/DSL/dscope.c`：DSCope 配置命令、校准、Dso 数据前端
> - `DSView/pv/view/dsosignal.cpp`、`pv/sigsession.cpp`：原始采样值到电压/像素的换算
>
> 这些结论来自对参考代码的静态阅读和本机设备的只读探测，并不是 DreamSourceLab 的官方协议文档；标有“待验证”的部分需要通过实际采集确认。本文档用于独立实现 SmoothView 的采集后端，不复制 DSView 的 UI 或代码。

## 1. 物理连接与端点

- 厂商 ID：`0x2A0E`（Shenzhen DreamSource Technology / DreamSourceLab）。
- 连接接口：USB 配置 1、接口 0，libusb 需要 `libusb_claim_interface(handle, 0)`。
- 控制端点：EP0，vendor 请求。
- 批量端点：
  - Bulk OUT：`0x02`（`2 | LIBUSB_ENDPOINT_OUT`）
  - Bulk IN：`0x06`（`6 | LIBUSB_ENDPOINT_IN`）
- 参考代码的 bulk 超时一般为 1000 ms，控制传输超时 3000 ms。

### 1.1 DSCope 设备配置（参考 `dsl.h` 的 `supported_DSCope[]`）

| PID | 型号 | 速度 | 通道模式 | 默认采样率 | 默认深度 | `vga_id` | 备注 |
|---|---|---|---|---|---|---|---|
| `0x0002` | DSCope | High | `DSL_DSO200x2` | 100 MHz | 1 Mpts | 1 | 早期型号 |
| `0x0004` | DSCope20 | High | `DSL_DSO200x2` | 100 MHz | 1 Mpts | 2 | |
| `0x0022` | DSCope B20 | High | `DSL_DSO200x2` | 100 MHz | 1 Mpts | 2 | |
| `0x0023` | DSCope C20 | High | `DSL_DSO200x2` | 100 MHz | 1 Mpts | 3 | |
| `0x0024` | DSCope C20P | High | `DSL_DSO200x2` | 100 MHz | 1 Mpts | 3 | POGOPIN |
| `0x0025` | DSCope C20 (B) | High | `DSL_DSO200x2` | 100 MHz | 10 Mpts | 3 | 无 BUF |
| `0x0026` | DSCope U2B20 | High | `DSL_DSO200x2` | 100 MHz | 10 Mpts | 4 | AUTO_VGAIN |
| `0x0027` | DSCope U2P20 | High | `DSL_DSO200x2` | 100 MHz | 1 Mpts | 4 | **当前连接的设备** |
| `0x0028` | DSCope U2B100 | High | `DSL_DSO1000x2` | 500 MHz | 10 Mpts | 4 | HMCAD1511，20 MHz 带宽限制 |
| `0x002B` | DSCope U3P100 | High / Super | `DSL_DSO1000x2` | 500 MHz | 1 Mpts | 5 | USB3，HMCAD1511 |

SmoothView 当前优先适配 **DSCope U2P20 (`0x2A0E:0x0027`)**。其关键参数（`dsl.h` `supported_DSCope[]` 中 `0x0027` 项）：

- 固件文件：`DSCopeU2P20.fw`；FPGA 位流：`DSCopeU2P20.bin`（SmoothView 仓库内置 `firmware/DSCopeU2P20.bin`，插拔后自动按需加载；来源与 SHA-256 见 `firmware/README.md`）。
- 能力位：`ANALOG | DSO` 模式；特性 `ZERO | BUF | POGOPIN | AUTO_VGAIN`；**无** `HMCAD1511`、`PREOFF`、`USB30`、`SECURITY`。
- 模拟通道数 2；`hw_depth = 256 MiB`；`dso_depth = 2 Mpts`。
- 默认 DSO 通道模式：`DSL_DSO200x2`（`num=2`、`vld_num=2`、`unit_bits=8`、`min_samplerate=10 kHz`、`max_samplerate=200 MHz`、`hw_max_samplerate=100 MHz`）。
- `default_samplerate = 100 MHz`，`default_samplelimit = 1 Mpts`。
- `vpos_trans = default_pwmtrans = 930`，`default_pwmmargin = 1024 - 930 = 94`。
- 参考范围 `ref_min = 10`、`ref_max = 245`；`default_comb_comp = 22`。
- 电压档位（mV/div）：`10, 20, 50, 100, 200, 500, 1000, 2000`。
- 采样率候选表 `samplerates400`（10 Hz … 400 MHz），实际可用范围会受通道模式和 FPGA 逻辑约束；参考代码默认使用 100 MHz。

### 1.2 本机实测（只读探测）

2026-12-24 对已插入设备做只读控制传输探测：

- `lsusb`：`2a0e:0027`（USB 2.0 High Speed）。
- 固件版本（dest 0）：返回 `2.2`，满足参考代码要求的 major = 2。
- `REVID_VERSION`（dest 1）：低字节 `0x02`，高字节 `0x01`。
- `HW_STATUS`（dest 2）：`0xB0` → `GPIF_DONE=1`、`FPGA_INIT_B=1`、`SYS_OVERFLOW=1`、**`FPGA_DONE=0`**，说明 FPGA 位流尚未加载。参考流程会在打开设备时配置 FPGA。
- 设备节点 `/dev/bus/usb/003/004` 权限为 `crw-rw-rw-`，当前用户可直接访问。

## 2. 控制传输层

所有配置通过 EP0 vendor 请求完成（`command.c`）：

| 请求 | `bmRequestType` | `bRequest` | 说明 |
|---|---|---|---|
| 控制写 | `0x40`（vendor, OUT） | `0xB0` | 发送 `ctl_header + data`，长度 = `4 + size` |
| 控制读预置 | `0x40`（vendor, OUT） | `0xB1` | 只发送 4 字节 `ctl_header` |
| 控制读数据 | `0xC0`（vendor, IN） | `0xB2` | 读取 `size` 字节（`wLength=size`） |

`wValue = 0`，`wIndex = 0`。

### 2.1 控制命令头（`#pragma pack(1)`）

```c
struct ctl_header {
    uint8_t  dest;    // 目标寄存器/命令
    uint16_t offset;  // 目标内偏移
    uint8_t  size;    // 后续数据长度，最大 60
};
struct ctl_wr_cmd {
    struct ctl_header header; // 4 字节
    uint8_t data[60];
};
```

控制读的固定时序（`command_ctl_rd`）：

1. OUT `0xB1` 发送 4 字节 `ctl_header`；
2. `usleep(10 ms)`；
3. IN `0xB2` 读取 `size` 字节。

### 2.2 `dest` 编号（`command.h`）

| 值 | 名称 | 用途 |
|---|---|---|
| 0 | `DSL_CTL_FW_VERSION` | 固件版本（2 字节：major, minor） |
| 1 | `DSL_CTL_REVID_VERSION` | 硬件版本/修订 |
| 2 | `DSL_CTL_HW_STATUS` | 硬件状态位 |
| 3 | `DSL_CTL_PROG_B` | FPGA `PROG_B` 控制 |
| 4 | `DSL_CTL_SYS` | 系统命令（直接读 4 号会返回 PIPE，参考代码未这样用） |
| 5 | `DSL_CTL_LED` | LED |
| 6 | `DSL_CTL_INTRDY` | FPGA 配置/ARM 握手 |
| 7 | `DSL_CTL_WORDWIDE` | GPIF 字宽模式 |
| 8 | `DSL_CTL_START` | 启动采集 |
| 9 | `DSL_CTL_STOP` | 停止采集 |
| 10 | `DSL_CTL_BULK_WR` | 通知下一次 bulk OUT 的长度 |
| 11 | `DSL_CTL_REG` | FPGA 内部寄存器（通过 I2C 桥） |
| 12 | `DSL_CTL_NVM` | EEPROM/NVM 读写 |
| 13 | `DSL_CTL_I2C_DSO` | **写入 8 字节 DSO 配置命令** |
| 14 | `DSL_CTL_I2C_REG` | 扩展 I2C 寄存器写 |
| 15 | `DSL_CTL_I2C_STATUS` | 状态/寄存器/I2C 读取；HDL 版本也从此处读 |
| 16–21 | `DSL_CTL_DSO_EN0/DC0/ATT0/EN1/DC1/ATT1` | 模拟前端通道使能/交直流/衰减控制 |
| 22 | `DSL_CTL_AWG_WR` | AWG（本项目未用） |
| 23–24 | `DSL_CTL_I2C_PROBE` / `I2C_EXT` | 探头/I2C 扩展（U2P20 的 POGOPIN 路径） |

`HW_STATUS`（dest 2，1 字节）位定义：

| 位 | 名称 | 含义 |
|---|---|---|
| 7 | `bmGPIF_DONE` | GPIF 配置完成 |
| 6 | `bmFPGA_DONE` | FPGA 配置完成 |
| 5 | `bmFPGA_INIT_B` | FPGA INIT_B 已释放（高有效） |
| 4 | `bmSYS_OVERFLOW` | 系统溢出（读/写） |
| 3 | `bmSYS_CLR` | 系统清除（ARM 前轮询） |
| 2 | `bmSYS_EN` | 系统使能 |
| 1 | `bmLED_RED` / 0 | `bmLED_GREEN` |

`PROG_B` 写值：`bmWR_PROG_B = 1 << 2`（拉低写 `~0x04`，释放写 `0x04`）。
`INTRDY` 写值：`bmWR_INTRDY = 1 << 7`（低写 `~0x80`，高写 `0x80`）。
`WORDWIDE` 写值：`bmWR_WORDWIDE = 1 << 0`。

### 2.3 HDL 版本读取

`command.h` 中 `HDL_VERSION_ADDR = 0x04`。`dsl_hdl_version()` 从 `DSL_CTL_I2C_STATUS`（dest 15）读取 `HDL_VERSION_ADDR + 1 = 5` 字节，**`rdata[4]` 是 FPGA HDL 版本**。参考代码要求其等于 `0x0E`。

本机加载 FPGA 位流后实测返回 `00 00 00 00 0E`，即 HDL 版本 `0x0E`。

> 注意：`dest=4` 是 `DSL_CTL_SYS`，不是 HDL 版本寄存器；直接读它没有意义。

## 3. FPGA 位流配置流程

当 `HW_STATUS.FPGA_DONE == 0` 时，参考代码 `dsl_fpga_config(hdl, filename)` 通过 Bulk OUT `0x02` 写入 Bitstream 文件（U2P20 为 `DSCopeU2P20.bin`）。步骤：

1. `dest=3`（PROG_B）写 `~0x04`（拉低 PROG_B）；
2. `dest=5`（LED）写 `~GREEN & ~RED`（`0xFC`）；
3. `dest=3` 写 `0x04`（释放 PROG_B）；
4. 轮询 `dest=2` 直到 `FPGA_INIT_B`（bit5）为 1；
5. `dest=6`（INTRDY）写 `0x7F`（拉低）；
6. `dest=10`（BULK_WR）写 3 字节：位流文件长度的小端 24 位；
7. Bulk OUT `0x02` 发送整个位流文件（1000 ms 超时）；
8. `dest=6` 写 `0x80`（拉高）；
9. 轮询 `dest=2` 直到 `GPIF_DONE`（bit7）为 1；
10. `dest=6` 写 `0x7F`；
11. 轮询 `dest=2` 直到 `FPGA_DONE`（bit6）为 1；
12. `dest=5` 写 `0x01`（绿灯）；
13. `dest=7`（WORDWIDE）写 `0x01`（恢复 GPIF word-wide）。

随后参考代码在 `dsl_dev_open()` 中先写 `CTR0_ADDR (0x70)` 清零，再调用 `dsl_hdl_version()` 校验 `0x0E`（`dsl_wr_reg` 走 `DSL_CTL_I2C_REG`，`offset=addr,size=1`）。SmoothView 打开设备时现在也先清 CTR0 再读 HDL 版本，否则先用 DSView 再切回 SmoothView 时可能读到错误版本号。

> 位流是厂商二进制配置数据；SmoothView 仓库内置运行 U2P20 所需的 `firmware/DSCopeU2P20.bin`，并通过 `resolveBitstreamPath()` 按 `--bitstream`、`SMOOTHVIEW_BITSTREAM`、可执行文件/安装目录 `firmware/` 或 `share/smoothview/firmware/`、当前目录、构建期仓库路径依次查找。找不到文件时明确报错，而不是跳过 FPGA 配置直接采集。USB 固件 `.fw` 不内置。

## 4. DSO 8 字节配置命令

写命令统一封装为：`dest = 13 (DSL_CTL_I2C_DSO)`，`offset = 0`，`size = 8`，数据是 64 位小端整数 `cmd`。

命令低字节是子命令号，通道号放在 bit 7（`ch->index << 7`），其余参数按字节向上排列。来自 `dscope.c` 的 `dso_cmd_gen()`：

| 子命令（低字节） | 含义 | 参考构造 |
|---|---|---|
| `0x08` | 垂直档位 VDIV（同时用于 `SR_CONF_TIMEBASE` 分支） | `0x08 + (index << 7) + vgain` |
| `0x10` | 通道偏置 OFFSET | `0x10 + (index << 7) + (dso_offset << 8)` |
| `0x18` | 采样率分频 | `0x18 + (divider << 8)` |
| `0x20` | 触发水平位置 | `0x20 + (trigger_hpos << 8)` |
| `0x28` | 触发斜率 | `0x28 + (trigger_slope << 8)` |
| `0x30` | 触发源 | `0x30 + (trigger_source << 8)` |
| `0x38` | 触发值 | `0x38 + Σ(probe.trig_value << (8*(index+1)))` |
| `0x40` | 触发余量 | `0x40 + (trigger_margin << 8)` |
| `0x58` | 触发保持时间 | `0x58 + (trigger_holdoff << 8)`；`trigger_holdoff` 单位为 **10 ns tick**（DSView UI 把纳秒值 `/10` 后下发，读回时 `*10`） |
| 整字 `0xA5A5A500` | DSO 配置同步 | `SR_CONF_DSO_SYNC` |
| 全 `1` | 无效 | |

### 4.1 通道使能/耦合命令

`SR_CONF_PROBE_EN` 与 `SR_CONF_PROBE_COUPLING` 共用一段逻辑：

- 双通道（`DSL_DSO200x2`、通道模式 `EN` 字段为 `0x0E00`）：
  - 基础值：`0x0E00 + (index << 7)`；
  - 若 DC 耦合或处于 zero 校准：`+ 0x100`；
  - 若 GND 耦合：清除 bit 9（`&= ~0x200`）。
- 单通道时使用 `0x1600` / `0x1A00` 选择不同前端路径。SmoothView 支持双通道与单通道：双通道用 `0x0E00 + (ch<<7) + (ac ? 0 : 0x100)`，单通道 CH0 用 `0x1600 + ...`、CH1 用 `0x1A00 + ...`；实测 CH0 方波 DC 均值约 +1.45 V，切到 AC 后均值约 +0.05 V（±1.49 V 围绕 0 V）。

同时还需要写模拟前端控制寄存器：

- 通道 0：`dest = 16 (DSL_CTL_DSO_EN0)`，数据 `bmCH_CH0 = 0x80` 使能，`~0x80` 关闭；
- 通道 1：`dest = 19 (DSL_CTL_DSO_EN1)`，数据 `bmCH_CH1 = 0x20` 使能，`~0x20` 关闭；
- 参考 `config_set(SR_CONF_PROBE_EN)` 还会在切换后重发采样率命令并重算 `limit_samples = dso_depth / 使能通道数`。
- zero 校准结束时会写 `COMB_ADDR+6 = 0b0011`（`0x03`，正常采集路径），并恢复两路 EN 高有效；`COMB_ADDR+6` 是 `DSL_CTL_I2C_REG` 地址 `0x6E`。`0x0D` / `0x0E` 只是 DSView 零点/comb 校准过程中临时切换到 CH0/CH1 单路径的测试模式，**正常单通道采集也必须恢复 `0x03`**。实机踩坑记录：若单通道采集时误用 `0x0D`，200 MSa/s 波形会出现明显的偶数/奇数采样点交错偏移（放大后的锯齿纹）；恢复 `0x03` 后交错误差从 ~0.2 V 降到 <0.01 V。

### 4.2 VDIV 命令中的 vgain（U2P20，`vga_id = 4`）

`dso_vga()` 在 `vga_defaults[]` 中按 `(vga_id, vdiv mV)` 查表。`vga_id=4` 的 24 位值：

| vdiv (mV/div) | vgain 默认值 |
|---|---|
| 10 | `0x1C6C00` |
| 20 | `0x19E000` |
| 50 | `0x16A800` |
| 100 | `0x142800` |
| 200 | `0x0C7F00` |
| 500 | `0x094000` |
| 1000 | `0x06CF00` |
| 2000 | `0x044F00` |

`vga_defaults[vga_id=4]` 的 `preoff = 60`。

若从 EEPROM 加载了校准值，`dso_load_eep()` 会用 `cmd_vga_info.vgaN << 8` 覆盖 `vgain`；若 `AUTO_VGAIN` 特性开启，zero 校准后还会依据实测 `vpos_trans` 修正 `vgain`。不使用校准时可直接从默认表开始，但幅度精度未经验证。

### 4.3 OFFSET 命令

对没有 `PREOFF` 特性的 U2P20：

```
offset_mid = 1 << (bits - 1)             = 128   (bits = unit_bits = 8)
offset_max = (1 << bits) - 1.0           = 255.0
preoff     = profile 默认 60，或 EEPROM 中对应档位的 preoff
pwm_off    = (uint64_t)((offset + comb_compensate) / offset_max * vpos_trans)
comb_compensate = (comb_comp != 0 且使能单通道) ? ... : 0
dso_offset = (offset << 32) + pwm_off + preoff
cmd        = 0x10 + (index << 7) + (dso_offset << 8)
```

双通道时 `comb_compensate = 0`；`vpos_trans` 默认 930 或来自 EEPROM（本机 CH0=920、CH1=915）。`offset` 是 8 位量程的代码，参考代码 `config_set(SR_CONF_PROBE_OFFSET)` 将其限幅在 `[ref_min, ref_max] = [10, 245]`；**推荐中点 `offset = 128`**。注意 `offset_max` 是 `2^bits - 1 = 255`，不是 `pwm` 硬件计数上限 1023；若误用 1023 会让前端偏置整体算错（本笔记的早期草稿即出现过此错误，已在 7.1 节修正）。

`offset` 的低 8 位会作为状态块中的 `hw_offset` 返回；`vpos_trans` 与 `preoff` 来自 `cmd_zero_info`（EEPROM）或 profile 默认值。正确使用 `offset=128` 时，raw 零点约等于 `hw_offset`；残余的 4–8 个 code 偏差由 EEPROM 的 `preoff/vpos_trans` 修正或由参考代码的 zero 校准消除。

本机实测（v0.4.x）确认状态块 `hw_offset0/1` 与下发的 `offset` 代码一致（`offset=30/80/128/180/220/245` 时读回相同数值），且逐通道独立生效。`offset` 直接决定 0 V 对应的 raw code：`V = (offset - raw) * vdiv*10/235/1000`。因此自动垂直量程可用 `offset = clamp(round(128 + centerVoltage / (vdiv*10/235/1000)), 10, 245)` 将任意直流中点移到 ADC 中间；实测 CH0 0–2.94 V 方波设为 500 mV/div、`offset=197` 后完整无削顶并充分利用 ADC 范围。

### 4.4 采样率与触发默认参数

- `DSL_setting` 的采样率分频（见第 5 节）与 `dso_cmd_gen(SR_CONF_SAMPLERATE)` 使用同一个 `divider`：
  `divider = ceil(channel_mode.max_samplerate / cur_samplerate / enabled_channels)`。
- U2P20 双通道、100 MHz 时 `divider = ceil(200/100/2) = 1`。
- 触发关闭时（`trigger_en = 0`，`trigger_stages = 0`，所有 `trigger0/1` 为 `'X'`）：
  `trigger_source` 默认为 `DSO_TRIGGER_AUTO`（来自 `dscope.c` 初始化），`trigger_slope = DSO_TRIGGER_RISING (0)`，`trigger_margin = 8`，`trigger_holdoff = 0`，`trigger_hpos = 0`，`trig_value = 128`（8 位中点）。
- 触发源编码：`trigger_source = (trigger_channel << 4) | source`；`source` 低 4 位枚举 `AUTO=0, CH0=1, CH1=2, CH0&CH1=3, CH0|CH1=4`，高 4 位为自动触发时的通道；SmoothView 的 `TriggerSettings::autoChannel` 会随 AUTO 参考通道（当前选中/首个使能硬件通道）更新并写入该半字节，默认 0。
- 实机验证（U2P20，v0.4.x）：即使 `DSL_setting.mode` 保持 `0x0010`（不置 `trigger_en` 位），只需依次下发触发位置/斜率/源/比较值/余量/holdoff 命令即可工作；触发源 `AUTO/CH0`、上升/下降沿均正常。
- 触发比较值按通道各自量程换算：`raw = round(offset_code - levelVolts / (vdivmV*10/235/1000))`，CH0/CH1 分别写入 `0x38 + (code0<<8) + (code1<<16)`（单源触发时只需对应通道正确）。
- 触发位置：`hpos = pct * enabled_channels * limit_samples / 200`（源码公式与实测一致）。1 MSa/s × 8192 点下 10%–90% 各档上升沿位置误差 ≤1 个采样点；50 MSa/s × 400384 点、1.5 V 上升沿 50% 时触发沿正好落在第 200192 点（与 50% 窗口位置一致）。

### 4.5 单通道模式（U2P20 实机确认）

`DSL_DSO200x2` 没有单独的“单通道 channel mode”，单通道通过让 `dsl_en_ch_num == 1` 实现：

- **通道使能**：`DSO_EN0/EN1` 只使能目标通道（禁用写 `~0x80` / `~0x20`）；coupling 命令基础路径 CH0 用 `0x1600`、CH1 用 `0x1A00`（DC 再加 `0x100`）；正常采集时 `COMB_ADDR+6` 始终保持 `0x03`（`0x0D/0x0E` 仅用于校准，误用会导致 200 MSa/s 偶数/奇数采样点交错偏移）。
- **采样率/分频**：`divider = ceil(200 MHz / rate / enabled_channels)`；实际采样率 `= 200 MHz / divider / enabled_channels`。双通道最高 100 MSa/s（divider=1），单通道最高 **200 MSa/s**（divider=1）。实机 CH0 单通道 200 MSa/s × 2,000,000 点约 255 ms 采集成功，100 MSa/s × 2,000,000 点同样正常。
- **记录长度**：`limit_samples = dso_depth / enabled_channels`，单通道最高 2,000,000 点/通道（实际按 1024 对齐）；`DSL_setting` 中 `cnt = (actual_samples / (2/enabled_channels)) >> 4`、`dso_cnt = limit_samples / (2/enabled_channels)`、`trig_glb = (enabled_channels << 8)`、`ch_en_l = channelMask`。
- **状态块/数据布局**：单通道 payload 为 1 字节/样本（实际字节数 = `actual_samples`），状态块起始字节偏移 = `2 * (actual_samples / (2/1)) = actual_samples`；`vlen` 解析样本数仍按 `2 * vlen / enabled_channels`（即 `2*vlen`），上限为 `limit_samples`。状态块仍保留两个物理通道的测量槽位（含 `hw_offset0`、`hw_offset1`），即使只使能一个通道。
- **Vdiv/offset 组合补偿**：`enabled_channels == 1` 时 VDIV 命令的 `vgain` 加 `comb_comp << 8`（comb_comp 来自 EEPROM `zero_info[21]`，无 EEPROM 时默认 22）；OFFSET 的 `pwm_off` 使用 `comb_compensate = (offset - 128) / comb_off`，`comb_off = 2 / (10^(24*comb_comp/20/4096) - 1)`。另按 DSView 启动流程，用 EEPROM 中 **有符号 int8** 的 `comb_diff_top/bom` 写 `COMB_ADDR + ch*2` 的 256 项查找表，并把 `digi_fgain` 写入 `ADCC_ADDR+3..6`；缺少校准时单通道波形仍有轻微失真，属实验性精度限制。
- CH1 单通道 1 MSa/s / 100 MSa/s 已验证能正确采集（CH1 悬空约 0 V），切换回双通道后 CH0 方波/CH1 噪声恢复正常。

## 5. 采集参数打包（`DSL_setting`）与 ARM 流程

`dsl_fpga_arm()` 把一段结构体通过 Bulk OUT 发给 FPGA 逻辑。结构体未显式 `#pragma pack`，由多个 `uint16_t` 字段构成（`dsl.h` 中 `struct DSL_setting`），按自然对齐布局、小端字节序发送。

关键字段计算（DSO 模式，`ch_num = 使能通道数`）：

- 同步字：`sync = 0xF5A5F5A5`，`end_sync = 0xFA5AFA5A`。
- 头标记：`mode_header=0x0001`、`divider_header=0x0102`、`count_header=0x0302`、`trig_pos_header=0x0502`、`trig_glb_header=0x0701`、`dso_count_header=0x0802`、`ch_en_header=0x0A02`、`fgain_header=0x0C01`、`trig_header=0x40A0`。
- `mode` 位域：`bit4 DSO`、`bit0 trigger_en`、`bit1 clock_type`、`bit2 clock_edge`、`bit3 rle`、`bit5 half`、`bit6 quarter`、`bit7 analog`、`bit8 filter 1T`、`bit9 instant`、`bit10 slow acquisition`、`bit11 serial trigger`、`bit12 stream`、`bit13 loopback test`、`bit14 external test`、`bit15 internal test`。U2P20 双通道 100 MHz 普通采集：仅 `bit4 DSO` 为 1，即 `mode = 0x0010`。
- 采样率分频：
  ```
  tmp = ceil(max_samplerate / cur_samplerate / ch_num)
  div_h = ((tmp >= pre_div ? pre_div - 1 : tmp - 1) << 8)
  tmp2 = ceil(tmp / pre_div)
  div_l = tmp2 & 0xffff
  div_h += tmp2 >> 16
  ```
  U2P20 DSO200x2 的 `pre_div = 1`，因此 `div_h = tmp2 >> 16`、`div_l = tmp2 & 0xffff`，`div_h` 高字节部分实际为 0；100 MHz 双通道时 `tmp=1`，`div_l=1`。
- 捕获深度：
  ```
  actual_samples = (limit_samples + 1023) & ~1023
  cnt = (actual_samples / (channel_mode.num / ch_num)) >> 4     // 以 16 个采样为单位
  dso_cnt = limit_samples / (channel_mode.num / ch_num)          // 写入 dso_cnt_l/h，不右移 4
  ```
  U2P20 双通道 `channel_mode.num = 2`，`ch_num = 2`，所以分母为 1。`limit_samples` 在双通道时参考值为 `dso_depth / 2 = 1,000,000`。
- 触发位置：`tpos = max(floor(trigger_pos_pct/100 * limit_samples), 64)`，按 64 对齐（`& 0xFFFF << 6`），写入 `tpos_l/h`。DSO 下 `trigger_pos` 由 `trigger_hpos` 覆盖（见上）。
- `trig_glb = ((ch_num & 0x1f) << 8) | (trigger_stages & 0xff)`。
- 通道使能位图：`ch_en_l` 的 bit i 对应通道 i 的 `enabled`。
- `fgain`：取第一个通道的 `digi_fgain`（默认 0；校准后可能非零）。
- 简单触发（`SIMPLE_TRIGGER`）的数字比较字段由 `ds_trigger_get_mask0/1、value0/1、edge0/1` 生成；关闭触发时 `trigger0/1` 均为 `'X'`，对应 mask 通道位为 1、value/edge 为 0。`trig_logic0/1 = (trigger_logic << 1) + inv`；默认 `trigger_logic = 1`、`inv = 0`，即 2；`trig_count = 0`。
  - 注意：依据 `dsl_fpga_arm` 的循环，其余 stage 会填充 `mask=0xffff`、`value=0`、`edge=0`、`logic=2`、`count=0`。高级触发/串行触发需要完整移植 `trigger.c` 及 `DSView` 的触发配置逻辑，第一版不做。
- U2P20 无 `CAPS_FEATURE_USB30`，需要先发 `WORDWIDE = 0x01`。

ARM 步骤（在配置 DSO 寄存器、探头、触发参数之后）：

1. `dest=9 (STOP)`，`size=0`，停止上一次采集。
2. （若为 HMCAD1511 设备）配置 ADC 通道/增益，U2P20 不需要。
3. 发送 `DSL_CTL_WORDWIDE(7)` = `0x01`。
4. 发送 `DSL_CTL_BULK_WR(10)`，数据 3 字节 = `sizeof(DSL_setting) / sizeof(uint16_t)`（参考代码用 `arm_size` 单位是 `uint16_t` 个数；实际传输的字节数是 `sizeof(DSL_setting)`。**该长度单位需通过实测确认**：`BULK_WR` 的 3 字节参数在 FPGA 配置路径中是位流字节数，在 ARM 路径中参考代码传入的是 `sizeof(DSL_setting)/2`，两者量纲不同）。
5. 轮询 `dest=2` 直到 `HW_STATUS.SYS_CLR`（bit3）为 1。
6. Bulk OUT `0x02` 发送 `struct DSL_setting`。
7. 若 `CAPS_FEATURE_LA_CH32`（U2P20 无）再发 `DSL_setting_ext32`。
8. `dest=6 (INTRDY)` 写 `0x80`。
9. 读 `dest=2`，若 `GPIF_DONE`（bit7）为 1 则 ARM 成功。

## 6. 采集与 USB 数据流

`dsl_start_transfers()` + `dev_acquisition_start()`：

1. 在 ARM 之前或之后提交 USB 传输（参考代码顺序：先 `libusb_fill_bulk_transfer` 提交，再发 START）：
   - **触发位置包**：Bulk IN `0x06`，长度 `header_size`。USB2（High Speed）为 **512 字节**；带 `CAPS_FEATURE_USB30` 的设备为 **1024 字节**。
   - **数据包**：Bulk IN `0x06`，长度 `get_buffer_size()`，非流式 DSO 每设备只提交一个 transfer（Linux 下 `num_transfers = 1`；Windows 下 USB2 为 4 个）。
2. 通过 `dest=8 (START)` 发 `size=0` 启动采集。
3. 触发位置包回调检查前 4 字节 `ds_trigger_pos.check_id == 0x55555555`。`ds_trigger_pos` 是 6 个 `uint32_t`（24 字节）：

   ```c
   struct ds_trigger_pos {
       uint32_t check_id;      // 0x55555555
       uint32_t real_pos;
       uint32_t ram_saddr;
       uint32_t remain_cnt_l;
       uint32_t remain_cnt_h;
       uint32_t status;
   };
   ```

   收到长度等于 `header_size` 且校验通过后进入数据阶段（`DSL_DATA`）。
4. 数据包完成后根据状态机停止/继续；DSO 非 instant 模式下 `num_transfers=1`，通常收到一个完整包后结束。

### 6.1 DSO 数据缓冲几何

`get_buffer_size()`（DSO、非 instant）：

```
s = actual_samples * ch_num + header_size
buffer_size = align_up(s, usb3 ? 1024 : 512)
```

U2P20 双通道 1 Mpts 的典型值：

- `actual_samples = (1,000,000 + 1023) & ~1023 = 1,000,494`
- 采样区字节数 = `actual_samples * 2 = 2,000,988`
- `header_size = 512`
- `buffer_size = align_up(2,000,988 + 512, 512) = 2,001,920`

数据包的**布局**（由 `receive_transfer()` 与 `get_measure()` 推导）：

```
[ 0 .. actual_samples*2 )                        采样数据区（交织的 8 位样本）
[ actual_samples*2 .. actual_samples*2 + ... )   DSO 状态/测量块（以 DSO_PKTID 开头）
[ ... 剩余部分是填充到 512/1024 对齐的字节 ]
```

状态块起始字节偏移 = `2 * (actual_samples / (channel_mode.num / ch_num))`。对 U2P20 双通道即 `2 * actual_samples`。

### 6.2 状态/测量块（`get_measure()`）

状态块按 16 位字（2 字节）为索引，参考代码中 `offset` 是状态块起始处的 16 位字索引（对 U2P20 双通道 `offset = actual_samples`，字节偏移 `B = 2 * offset = 2 * actual_samples`）。注意参考代码的指针写法：

- `*((uint16_t *)buf + offset)` → 字节偏移 `B + 0`
- `*((uint32_t *)buf + offset/2 + N/2)` → 字节偏移 `B + 2*N`
- `*((uint64_t *)buf + offset/4 + N/4)` → 字节偏移 `B + 2*N`

设 `B = 2 * actual_samples`（U2P20 双通道 1 Mpts 时为 2,000,988）。实测状态块开头为 `00 a5 5a 00 00 00 01 c0 64 00 00 80 ...`，对应 `pkt_id=0xA500`、`vlen=65536`、`sample_divider=100`。

| 字节偏移（相对 B） | 字段 | 解析 |
|---|---|---|
| 0 | `pkt_id` | `uint16`，有效值 `0xA500`（`DSO_PKTID`） |
| 2 | 未知/保留 | 实测为 `0x005A`；参考代码未使用 |
| 4 | `vlen` / `stream_mode` / `measure_valid` | `uint32`：bits 0–27 = `vlen`；bit30 = `measure_valid`；bit31 = `stream_mode` |
| 8 | `sample_divider` / flags / 触发通道 | `uint32`：bits 0–23 = `sample_divider`；bit30 = `trig_flag`；bit31 = `sample_divider_tog`。最高字节 `buf[B+11]` 与触发字段共用：bits 3–5（整字 bits 27–29）= `trig_ch`，bits 0–2（整字 bits 24–26）= `trig_offset` |
| 66, 67 | `ch0_max`, `ch0_min` | 各 1 字节（实测 `0x85, 0x83`） |
| 68, 72, 76, 80 | `ch0_cyc_cnt/tlen/plen/llen` | 各 `uint32` |
| 84 | `ch0_level_valid/plevel` | `uint32` 的 bit15 / bit14 |
| 86, 87 | `ch0_high_level`, `ch0_low_level` | 各 1 字节 |
| 88, 92 | `ch0_cyc_rlen/flen` | 各 `uint32` |
| 96 | `ch0_acc_square` | `uint64` 低 48 位（实测 ≈ 均值² × 样本数） |
| 102 | `ch0_hw_offset` | 1 字节（参考公式 `(51 + 32*ch)*2` 相对 `B`；见下文实测说明） |
| 104, 108, 112, 116 | `ch0_acc_mean` 及 `p1/p2/p3` | 各 `uint32` |
| 130.. | 通道 1 同结构字段 | 通道 1 的测量字段相对通道 0 整体偏移 **+64 字节**（如 `ch1_max` 在 `B+130`，`ch1_acc_mean` 在 `B+168`，`ch1_hw_offset` 在 `B+166`）；通道 1 子块开头在 `B+128`（实测 `02 a5 89 86 ...`） |

> 参考代码中 `51 + 32*ch` 是 16 位字下标：`buf + offset*2 + (51 + 32*ch)*2`，化简后为 `B + 102 + 64*ch`。

状态块有效条件（非 instant）：

```
pkt_id == 0xA500
sample_divider == ceil(channel_mode.max_samplerate / cur_samplerate / enabled_channels)
vlen != 0
```

参考代码 `get_measure()` 在状态有效时把 `ch0_acc_mean` 等累加（`!zero_branch` 时会把 `p1/p2/p3` 加到主值上）；之后 `receive_transfer()` 的显示侧再按 `hw_offset - acc_mean/sample_count` 计算均值电压。第一版只取出 `vlen`、`pkt_id`、`trig_offset`、`sample_divider`、`hw_offset[0..1]` 和少量状态位即可。

SmoothView v0.7.18 的 `parseMetadata()` 已按上表解析两通道完整测量字段（`min/max`、`cyc_cnt/tlen/plen/llen`、`level_valid/plevel`、`high/low_level`、`cyc_rlen/flen`、`acc_square`、四路 `acc_mean` 累加、`hw_offset`），并在 `Channel::hardware*` 中保存换算为秒的硬件周期（`hardwareCyclePeriodSeconds()`，由 DSView `tfactor = (2/enabled)*1e9/samplerate` 得到纳秒后再乘 `1e-9`）与周期数；闭环 Auto 用这些硬件状态判断周期、raw 削顶/接近满度与有效电平，软件/测试源则回退到波形测量。

### 6.3 样本排列、长度与触发偏移

- `dso.data = cur_buf + 2 * trig_offset`（双通道，每采样点 2 字节）。
- `dso.num_samples = min(channel_mode.num * vlen / ch_num, limit_samples)`。
  - 双通道：`2 * vlen / 2 = vlen`。
- 每个样本点两字节：`byte[0] = CH0`，`byte[1] = CH1`；即 `ch0 = data[2*s]`，`ch1 = data[2*s+1]`。
- `trig_offset` 是状态包给出的 0–7 对样本的偏移，用于跳过触发点前的对齐样本。
- 单通道使能时状态包布局与双通道不同（`actual_samples * 1` 字节、状态块偏移为 `actual_samples`），已在第 4.5 节单独记录并由 SmoothView 支持；CH1 单通道同样使用该布局。

## 7. 原始采样值 → 电压

参考 DSView 的显示换算（`dsosignal.cpp`、`sigsession.cpp`、`dsosnapshot`）：

- `DsoSignal::set_scale(height)`：`_scale = height / (ref_max - ref_min) * _stop_scale`，其中 `_stop_scale` 默认 1（垂直缩放倍率）。
- `get_scale()` 作为 `data_scale` 传给 `DsoSnapshot`。
- `DsoSignal::get_voltage(index)`：

  ```
  v_mV = (hw_offset - raw_byte) * data_scale * k * vfactor * DS_CONF_DSO_VDIVS / view_height
  ```

  代入 `data_scale = view_height / (ref_max - ref_min)`、`DS_CONF_DSO_VDIVS = 10`：

  ```
  v_mV = (hw_offset - raw_byte) * k_mV_per_div * vfactor * 10 / (ref_max - ref_min)
  v_V  = v_mV / 1000
  ```

  其中：
  - `raw_byte`：8 位无符号 ADC 样本（0–255）；
  - `hw_offset`：状态块给出的该通道硬件零点（8 位）；
  - `k_mV_per_div`：当前 VDIV 设置（10/20/50/…/2000 mV/div）；
  - `vfactor`：探头倍率（默认 1）；
  - `ref_min/ref_max`：U2P20 为 10 / 245，因此 `(ref_max-ref_min) = 235`；
  - 符号：`raw > hw_offset` 时电压为负（`hw_offset - raw`）。

  对 U2P20、1000 mV/div、1× 探头：

  ```
  v_V = (hw_offset - raw) * 1000 * 10 / 235 / 1000 = (hw_offset - raw) * 10 / 235
      ≈ (hw_offset - raw) * 0.04255 V/count
  ```

  满量程 235 个 code 对应 10 格 × 1 V/div = 10 V 峰峰；零点 `raw == hw_offset` 对应 0 V。该换算假设前端增益/偏置已按固件默认校准；没有加载 EEPROM 校准或做 zero 校准时，绝对精度和零点可能偏差，需要用已知信号验证。

### 7.1 实机采集验证记录（U2P20，2026-12-24）

在加载 `DSCopeU2P20.bin` 后，使用参考流程执行 1 MSa/s、双通道、65536 点、1 V/div 的采集（`DSL_setting.mode = 0x0010`、`div_l=100`、`ch_en_l=0x3`、`trigger_en=0`）：

- FPGA 配置成功，`HW_STATUS` 从 `0xB0` 变为 `0xC9`（`GPIF_DONE/FPGA_DONE/LED_GREEN` 置位），HDL 版本读回 `0x0E`。
- `BULK_WR` 的 3 字节参数使用 `sizeof(DSL_setting)/2 = 186` 时 ARM 成功，Bulk OUT 实际传输 372 字节；由此确认 `DSL_setting` 大小为 **372 字节**。该参数按 `uint16_t` 字数计，与位流配置路径的字节数单位不同。
- 数据包长度 131,584 字节 = 512 字节对齐后的 `65536*2 + 512`；`pkt_id=0xA500`、`vlen=65536`、`sample_divider=100`、`trig_offset=0`，与第 6 节公式一致。
- 把一路通道接到示波器自带方波校准端时，CH0 出现稳定方波：raw 约 **62..133**（去掉边缘过冲后的主电平约 63 与 132）；高、低电平各约 500 个采样点（1 MSa/s 下 0.5 ms），完整周期约 1000 个采样点 = **1 kHz**，占空比约 50%；峰峰值约 69 个 raw code，按 1 V/div 为 **2.94 Vpp**。CH1 约为常数 136，说明校准信号接在 **CH0**。
- 使用正确的 `offset_max = 255` 与 `offset = 128`（默认表）时，状态块 `hw_offset = 128`，`(hw_offset - raw) * 10/235` 给出方波约 **-0.21 V .. +2.81 V**、CH1 约 -0.3 V。零点偏差约 4–8 个 raw code（≈0.17–0.34 V），来自未按本机 EEPROM 校准的 `preoff/vpos_trans`。
- 读取到本机有效 EEPROM 校准数据（只读，未写入）：
  - CH0：`preoff[]={71,57,50,47,72,55,50,46}`（10/20/50/100/200/500/1000/2000 mV/div）、`vpos_trans=920`、`vgain[1000mV]=0x06CA00`；
  - CH1：`preoff[]={63,48,39,35,65,46,39,36}`、`vpos_trans=915`、`vgain[1000mV]=0x064700`。
  在 `offset=128` 下改用这些 EEPROM 前端值后，无信号输入时 raw 稳定在 128/129 附近（约 1 LSB 噪声），即零点与 `hw_offset=128` 对齐，验证了第 7 节 `(hw_offset - raw) * scale` 公式。
- 加载 EEPROM 前端值后的方波复测（经由 `DscopeSource` 接入 UI，1 MSa/s / 8192 点 / 1 V/div，界面截图 `docs/images/smoothview-dscope.png`）：CH0 显示 **0 .. 2.94 V** 的稳定方波，界面测量 **Vpp 2.98 V、频率 1.00 kHz、均值 1.491 V**；CH1 为 0 V 附近 1 LSB 噪声（约 -43..0 mV）。证明 EEPROM 前端表、电压换算与 UI 采集链路可用。自动 zero 校准仍未移植，其他档位/温度下的绝对精度仍建议用已知信号复核。

其余结论：USB 控制、FPGA 配置、DSL ARM、Bulk 传输、状态块解析、EEPROM 只读校准与单通道模式均已打通；尚未实现参考代码中的完整自动 zero / ADC fine-gain 校准状态机（`dso_zero`、`dsl_probe_cali_fgain`），高级/组合触发也尚未实机覆盖。

- `get_measure()` 中的 `acc_mean`、`acc_square` 等是 FPGA 累加统计，需除以有效样本数后按相同 scale 换算；具体 bit 精度和溢出行为待实机确认。

## 8. 校准与探头 EEPROM

`dso_load_eep()`（`dscope.c`）在打开设备时从 NVM 读取每个通道的：

- `cmd_zero_info`（30 字节）：`zero_addr`、8 个档位的 `preoff`（各 16 位）、`diff0/1`、`vpos_trans`、`comb_comp`、四路 ADC fine gain 校准码、四路 comb fine gain 码；
- `cmd_vga_info`（17 字节）：`vga_addr`、8 个档位的 `vgain`（各 16 位，实际使用时左移 8 位）。

地址规则（U2P20 非 SEEP/FLASH 分支，`sizeof(cmd_zero_info)=30`、`sizeof(cmd_vga_info)=17`、步长 47）：

- 零偏信息地址：`(zero_big_addr << 8) + zero_addr`，`zero_big_addr=0x20`，`zero_addr = 0x40 + index * 47`；
- VGA 信息地址：`(zero_big_addr << 8) + vga_addr`，`vga_addr = zero_addr + 30`；
- 若读回的首字节地址字段不匹配，认为 EEPROM 无效并回退到默认表。

SmoothView v0.4.x 的 `DscopeSource::open()` 会按通道读取上述两个 EEPROM 块，并一次性缓存全部 8 个档位的 `preoff`、`vpos_trans` 与 `vgain`；每次采集按请求的逐通道 `vdivMv` 下发 VDIV/OFFSET 命令；读取失败或值无效的档位回退到默认表。**不写 EEPROM/NVM**。

尚未移植：参考代码完整的 `dso_zero()` 自动零点/细增益校准状态机、`dsl_probe_cali_fgain()`、`AUTO_VGAIN` 的 `vpos_trans` 修正；目前仅从 EEPROM 加载 `preoff/vpos_trans/vgain`、`comb_comp`、有符号 `comb_diff_top/bom`、`digi_fgain` 并写入 COMB 查找表与数字 fine-gain。由于完整自动校准未做，单通道高采样率边沿细节与绝对电压精度仍属实验性质。

`DSL_CTL_NVM`（dest 12）读取通过 `ctlRead(dest=12, offset=addr, len)` 完成；写入未实现。

## 9. SmoothView 硬件后端现状（v0.7.19）

已实现并接入 UI 的部分：

1. `src/hardware/DscopeSource.cpp`（仅在找到 libusb-1.0 时编译）实现 `CaptureSource`：
   - 打开 `2a0e:0027`、claim interface 0，读取固件版本（major=2）与 `HW_STATUS`；
   - `FPGA_DONE=0` 时通过 `resolveBitstreamPath()` 查找并加载内置 `firmware/DSCopeU2P20.bin`（`--bitstream PATH` 可覆盖），校验 HDL `0x0E`；重新插拔后无需人工传路径；
   - 只读 EEPROM 缓存两通道全部 8 个档位的 `preoff/vpos_trans/vgain`，失败回退默认表；
   - **每次 `acquire(request)` 动态配置**：逐通道 DC/AC 耦合、V/div 与 offset code（10–245），采样率分频（双通道 10 kHz–100 MHz、单通道最高 200 MHz），记录长度（双通道最多 1 Mpts/通道；单通道最多 2 Mpts），双通道/单通道选择（`channelMask`，正常采集 COMB 始终写 `0x03`，`0x0D/0x0E` 仅用于校准模式），以及触发源/斜率/电平/位置/余量/holdoff；
   - ARM（`DSL_setting` 372 字节）、发送 START、读取 512 字节触发位置包与数据包，解析状态块，按 `(hw_offset - raw) * vdiv * 10 / (ref_max-ref_min) / 1000` 生成两个 `Channel`（CH0/CH1），并在通道副标题中反映实际档位；
   - 有效采样率按 `200 MHz / divider / enabled_channels` 计算；实测双通道 25 MSa/s × 262144 点、50 MSa/s × 400384 点、100 MSa/s × 1,000,000 点，单通道 200 MSa/s × 2,000,000 点、100 MSa/s × 2,000,000 点均能稳定采集，单次约 200–350 ms；错误通过 `std::string* error` 返回。
2. `App` 通过 `AppOptions::captureSource / initialCapture / captureRequest` 接收外部采集源：
   - 启动时用主线程采集的第一帧初始化视图（窗口显示前完成）；进入主循环后创建后台采集线程，`Run/Pause` 连续背靠背请求 `acquire()`（上一帧应用后立即发起下一帧，无 700 ms 间隔），`Single` 请求一次后停止；
   - 每个请求携带配置版本；若在途结果已过期，自动按最新请求再采一帧；暂停时通过 `forceRecapture_` 保证设置修改最终生效；
   - 采集结果由工作线程写回，UI 线程在帧边界取用；若结果到达时正在拖拽/按键，会等手势结束后再应用；
   - 新采集帧保留用户拖动过的通道显示偏置与显隐状态；采集失败时保留最后一帧，顶部状态显示 `HW ERROR`，状态栏显示错误并停止自动采集；
   - 触发面板提供源/斜率/电平/HOLDOFF/NOISE；画布触发电平线与顶部位置标记可拖动；不可用触发源（例如单通道 CH1 下的 CH0/组合源）会变暗并自动回落 `AUTO`，对应 DSView 对禁用通道触发的保护行为；AC/DC 逐通道按通道名映射（单通道 CH1 也能正确切换硬件 CH1 耦合）；顶栏 `ACQ` 选择 `2CH/CH0/CH1`；MATH 运算与 FFT 视图独立维护状态；
   - **AUTO 连续闭环状态机**：开始/结束时触发源切为 `AUTO`，自动触发通道写入硬件高半字节；每应用一帧只推进一步（对应 DSView `data_auto_lock`）：水平方向按 DSView 准则（周期在 1.5–4 个水平格内，约 2.5–6.7 周期）逐帧乘 2 放大或除 2 缩小时间窗并重算可行最高采样率；垂直方向每帧每通道最多移动一档 V/div，优先读取硬件测量块 raw min/max（削顶/接近满度强制升档）、周期计数与 `level_valid`，逐通道由硬件 offset 将信号中点居中，30% 利用率迟滞 + 上次 AUTO 选定挡位记忆避免噪声反复跳档；参考通道中点同步更新触发电平；约 10 s 超时，手动操作/暂停/单次采集立即取消，状态栏与顶栏显示 `AUTO` 收敛中；重复点击在 Auto 进行中忽略；采集完成后自动适配 X/Y 视图；
   - **缩放自适应采样率（智能时基）**：滚轮/键盘缩放时间轴或拖动概览窗口边缘后，等待 80 ms 手势停稳，再按当前可见时间跨度重算采样率与深度（双通道最高 100 MSa/s/1 Mpts/通道；单通道最高 200 MSa/s、2 Mpts）。放大时额外保留约 2× 可见窗口的上下文（受记录内存上限约束）；缩小时只采集当前可见窗口，不附加 2× 上下文，避免长窗口下无谓拉长记录和 USB 传输。单次快照窗口限制在约 120 ms（硬件完整单缓冲记录上限约 130–140 ms）；超过后硬件会进入滚动流式残包或返回空 `vlen=0` 超时包。重采后视图保持原可见跨度，同时保留用户当前的 Y 缩放/平移、通道偏置与右侧标尺（智能时基只改变水平采集窗口），因此概览窗口不会占满整条概览而失去拖动空间；放大时采样率只升不降；缩小时保持当前采样率直到记录长度放不进当前模式内存才降低；防抖期间暂停发起旧配置的连续采集，在途帧结束后立即切换到新时基；默认启动仍为 25 MSa/s，不把 100/200 MSa/s 写死为默认。
3. `main.cpp` CLI：
   - 唯一采集源为真实硬件：`--source dscope`（默认）；`--channels 2|ch0|ch1`、可选覆盖 `--bitstream PATH`（默认使用内置 `firmware/DSCopeU2P20.bin`）、`--rate HZ`（默认 25 MHz；单通道最高 200 MHz）、`--samples N`（默认 262144；双通道最大 1 Mpts、单通道最大 2 Mpts）、`--vdiv MV`、`--offset N`；
   - 在创建窗口前打开设备并完成首帧采集；失败时打印原因并直接退出，**不回退模拟信号**。
4. `tools/dscope_probe.cpp` 保留为独立的协议验证工具（默认表 / 原始值诊断，不依赖 UI）。

已实测验证的硬件行为（2026-12-24）：

- 动态采样率/深度：25 MHz × 262144、50 MHz × 400384、100 MHz × 400000、100 MHz × 1,000,000 均成功；默认 25 MHz × 262144 单次约 200–320 ms。
- 逐通道 V/div 与 offset：同一请求中 CH0=500 mV/div/offset 200、CH1=1000 mV/div/offset 128 能同时正确换算；offset 代码与 `hw_offset` 一一对应。
- AC 耦合：CH0 1 kHz 方波（0–2.94 V，DC 均值约 +1.45 V）切换 AC 后均值约 0 V（约 +0.02～+0.06 V），范围约 ±1.5 V。实测发现若在写入 AC 耦合命令后立刻 START，前端隔直网络尚未建立，会残留约 +0.45 V 偏移，导致 0 V 线偏在方波中心下方；写入 AC 命令后等待约 150 ms 再 ARM/START 后偏移消失。该方波本身是单极性 0–3 V，DC 耦合时 0 V 线在低电平（底部）属于正常物理读数。
- 触发：CH0 上升/下降沿与 AUTO 源均能触发；1.5 V 上升沿在 50 MSa/s × 400384 点下恰好落在 50% 位置；触发源/斜率/电平/位置命令语义已确认。切换单通道时若触发源引用被禁用通道，SmoothView 自动回落 AUTO，避免硬件超时；CH0 单通道 200 MSa/s 触发沿位置也已验证。
- 无触发事件（已实机矩阵排查）：非 AUTO 触发源且没有信号跨过电平/触发条件不满足时，硬件约 0.3 s 后返回触发头状态位与空状态块 `pkt_id=0xA500`、`vlen=0`、`sample_divider` 与请求一致（快速时基下 `status bit0=0`；慢速长记录下可能出现 `status bit0=1` 但状态块 `triggerFlag=1`）；该行为与触发源（CH0/CH1/C0&C1/C0|C1）、单/双通道、采样率（10 kSa/s–200 MSa/s）、点数（8 kpts–2 Mpts）、电平、余量及 holdoff 无关。SmoothView 用 `isDsoNoTriggerResponse()` 核对触发头、`pkt_id`、`vlen=0`、分频及无触发标志（`triggerFlag` 或 `status bit0=0`）后分类为可重试的 `CaptureFailure::TriggerTimeout`，保留上一帧并显示 `WAITING`，后台持续重试直到信号出现；停止或切换配置后的旧请求超时不会污染状态，AUTO 模式下若出现空包仍按真实错误处理。
- 触发辅助：`TRIGGER` 面板 `AUTO LVL` 与视野外触发提示条可将电平设为当前触发通道可见信号 `(min+max)/2` 的 50% 中点；电平线超出当前 Y 视野时在画布上/下边缘显示可点击提示条；`AUTO RANGE` / `AUTO` 在自动量程时同步计算并设置该触发电平。
- 触发源校验：后端与 UI 共用 `triggerSourceMatchesChannels()`；单通道模式下引用已禁用通道或组合触发会在配置阶段立即报错/回落，不会访问硬件后伪装成无触发等待。
- 输入超量程检测（对齐 DSView）：参考 DSView `DsoSnapshot::append_data()`，逐样本检查原始 ADC 码，`raw < ref_min(10)` 记为正/高端超量程，`raw > ref_max(245)` 记为负/低端超量程。采集同时记录 `inputLimitHigh/LowVolts`（raw=10/245 经 `(hw_offset-raw)*scale` 换算的实际电压边界）；波形框顶部/底部红色半透明警示带从边框延伸到该量程边界所对应的屏幕位置（随 Y 平移/缩放/通道偏置动态更新），通道卡片显示 `CLIP`，点击警示文字将超量程通道输入量程提升一档后重采（到 ±10 V 上限时提示 MAX INPUT RANGE）。DSView 的 `SR_DF_OVERFLOW/HW_STATUS.OVERFLOW` 仅用于逻辑流带宽溢出，不用于 DSO 模拟量超量程。
- 重复采集轻量路径（对齐 DSView）：首次采集下发完整配置（sync、耦合、通道使能、采样率、触发源/斜率/电平/余量/holdoff、Vdiv/offset）；后续相同 `CaptureRequest` 只执行 STOP → ARM → 重发触发位置/Vdiv/offset → START，不再每帧 sync/重配耦合。AC 耦合仅在切换到 AC 时等待 150 ms 建立，稳态 AC 帧不再重复等待。
- UI 输入量程与显示网格：每个硬件通道卡片显示 `INPUT ±… V`（硬件 ADC 输入量程，由 vdiv 档位换算：满量程 10 格，即 ±5×vdiv，对应 ±50 mV–±10 V），两侧 `-`/`+` 手工步进且只影响该通道；通道区右上角 `AUTO RANGE`（以及画布 `AUTO` / 键 `A`）自动量程后立即刷新并下发 `CaptureRequest::channels[ch].vdivMv`。波形顶部 `VIEW Y .../div` 是软件显示网格缩放，与硬件输入量程是不同概念，不再共用 `/div` 命名；
- UI 测量面板：时间模式下按所有使能通道分区同时显示 `VPP / RMS / FREQUENCY / MEAN`（通道越多分区越紧凑，测量区高度自适应）；FFT 模式仍显示选中通道的频谱指标。
- UI 网格与电压标尺：顶部 `X/Y .../div (major)` 表示粗网格（大网格）的实际间距，细网格为大网格的 1/4（2×10ⁿ 步长）或 1/5；时间视图右侧按可见通道绘制与水平大网格对齐的独立彩色标尺与 0 V 参考线（单位 `V/mV/µV` 显示在标尺顶部通道标题中，刻度数字不再重复单位），读数已扣除该通道显示 offset，因此直接对应波形信号电压；拖动通道轨迹或其标尺只更新该通道并同步其标尺，拖动画布平移 X/Y 时所有标尺一起变化。切换 AC 耦合后仅重配纵向范围，使 AC 波形围绕 0 V 参考线居中且不丢失时间缩放。
- 智能时基：1 kHz 方波默认 25 MSa/s × 262144 点（10.49 ms），滚轮放大 4 档（可见窗口 5.74 ms）后自动重采为 100 MSa/s × 1,000,000 点（10 ms，受 1 Mpts 上限约束，视图仍显示 5.74 ms，概览窗口约 57% 宽可拖动）；闭环 AUTO 在 1 kHz 方波上逐步收敛到 100 MSa/s、约 524 kpts、5.24 ms、CH0 500 mV/div + offset 197。
- 快照窗口上限：单/双通道在约 120–128 ms 窗口内返回完整记录（单通道 10 MSa/s × 1.2 Mpts、双通道 5 MSa/s × 600 kpts 均完整）；超过约 140 ms 后硬件转为滚动流式残包（`streamMode=1` 且 `vlen` 不足）或空 `vlen=0` 超时包；SmoothView 智能时基把窗口限制在 120 ms 并拒绝不完整流式快照。
- 单通道：CH0 200 MSa/s × 2,000,000 点、100 MSa/s × 2,000,000 点、CH1 100 MSa/s × 1,000,000 点均正常；正常采集 COMB `0x6E` 保持 `0x03`（误写 `0x0D/0x0E` 会导致 200 MSa/s 奇偶采样点交错偏移）。
- FFT：默认 25 MSa/s × 262144 点（Hann、FFTW3 float + 5-smooth 长度、最高 2,097,152 点）给出 1.00 kHz 基波和 3/5/7 次谐波，分辨率 95.37 Hz；单通道 200 MSa/s × 2,000,000 点分辨率约 100 Hz。支持 Hann/Hamming/Blackman/Rect 窗、实时功率平均与最强 3 个次峰标记。

### 9.1 对照 DSView 的细节审查（v0.7.19）

本轮触发与复杂状态机审计修复：

- **标准示波器 peak-detect 波形绘制**：`buildTraceGeometry()` 在每物理像素 ≤8 个采样点时输出逐点抗锯齿折线；更密集时按物理像素列输出独立 min/max 线段（端点对，不跨列连接），相邻列共享边界采样形成 1 样本重叠防止单点边沿丢失，常量列至少 1 个物理像素高；`drawLineSegments()` 用无羽化实心四边形一次批量提交，竖条宽度按列宽略作重叠避免亚像素缝隙；`MinMaxTree` 分段树缓存（16 样本块）使主图/概览列查询为 O(log N)，每条采集只需构建一次。
- **FFT DC 单位修正**：直流 bin (k=0) 本身就是 RMS/DC 值，不应再除以 √2；之前 1 V 直流会被显示成 -3.01 dBV，现修正为 0 dBV，并补单元测试（AC 正弦仍按幅度/√2 归一化）。
- **CLI 深度约束**：`--samples` 之前允许双通道也填到 2 Mpts，后端会静默截断到 1 Mpts；现按 `2CH` 最大 1 Mpts、`CH0/CH1` 最大 2 Mpts 在参数解析阶段直接拒绝，避免 UI 显示与用户参数不一致。
- **诊断工具初始化一致性**：`dscope_probe` 之前像旧版 SmoothView 一样未清 `CTR0` 就读取 HDL 版本，从 DSView 切回后可能读到垃圾版本；现同样先清 `CTR0`。
- **Auto 硬件周期单位**：DSView 的 `tfactor = (2/enabled)*1e9/samplerate` 算出的 `_period` 单位是纳秒；SmoothView 之前把该值命名为 `hardwarePeriodSeconds` 却未乘 `1e-9`，闭环 Auto 把约 999,000 ns 当成 999,000 s，误判周期极长而不断放大时间窗至 120 ms，期间改变采样率/深度使顶部采样点数忽多忽少。现统一通过 `hardwareCyclePeriodSeconds()` 返回秒，并加单元测试；实机 1 kHz 信号 Auto 正确收敛到 100 MSa/s × 524288 点 × 5.24 ms。
- **Auto CH1 触发映射**：`triggerChannelIndex()` 之前只认 `CH1` 触发源，Auto 的 `autoChannel=1` 时触发线颜色/通道显示偏置/触发位置标记仍按 CH0 处理；现统一按 Auto 通道映射。
- **隐藏通道触发测量**：眼睛图标只是隐藏显示，硬件仍采集该通道；`AUTO LVL` 之前在触发通道被隐藏时回退到其他可见通道计算中点。现触发源的硬件通道不再受显示显隐影响。
- **单双通道切换显示状态**：`copyDisplayState()` 之前按索引配对通道，双通道切单通道 CH1 时 CH1 从索引 1 移到 0，导致显示偏置/显隐丢失；现按通道名匹配。
- **手动 AUTO 触发通道**：手动点 `AUTO` 触发源时会把当前选中的硬件通道写入 `autoChannel`，不再固定 CH0。
- **缩放后的触发位置拖拽**：`positionPercent` 是整条记录的比例，之前拖拽像素直接按 `dx / plot.w * 100%` 计算，在时间轴放大/平移后标记速度与鼠标不一致；现按 `viewSpan / duration` 缩放。
- **Reset/FIT X 与智能时基竞态**：显式复位/适配时间轴时清除尚未触发的智能时基重采（防抖已缩短到 80 ms），避免刚重置又被旧缩放手势重配。
- **缩放时基切换等待**：长窗口下每次缩放会触发硬件完整快照重采（如 10 MSa/s × 900 kpts/90 ms 约 267 ms、5 MSa/s × 600 kpts/120 ms 约 305 ms），之前还有 120 ms 防抖、防抖期间仍不断发起旧配置长帧、缩小额外请求 2× 上下文导致更大记录、以及在途帧结束后额外等待轮询等叠加开销。现改为 80 ms 防抖、防抖期间不再启动旧配置采集、缩小时只抓可见跨度并保持采样率单调下降、在途帧结束即应用新时基；缩小到 30 ms 左右时实机从约 165 ms 降到约 137 ms，长窗口 120 ms 从额外 2× 记录改为只抓可见跨度，同时去掉了最多一整个旧帧的无效等待。
- **WAITING 状态失效**：配置变化时立即清除旧触发等待状态并请求新配置，避免旧超时空包让界面停留在 `WAITING` 或延迟重试。
- **Single 强制新帧**：连续采集在途时点 `Single` 会提升配置版本，使在途旧帧不能清除 `forceRecapture`，保证最终一定执行一帧新的单次采集。

已补齐的差异：

- **硬件状态块测量字段**：不再只读 `vlen/hw_offset/min/max`，现已解析周期计数、周期总长/高低电平长度、电平有效位、`high/low_level`、上升/下降长度、`acc_square` 与四路 `acc_mean`（见 6.2 节），并随采集传给 UI。
- **AUTO 状态机语义**：连续闭环每帧一步、硬件 `level_valid`/周期驱动水平步进、raw 削顶/接近满度驱动垂直升档、触发电平中点、结束/开始时触发源 `AUTO`、自动触发通道高半字节、10 s 超时与数据锁等价物（每帧只评估一次）均已实现；同时保留我们自己的硬件 offset 中点居中和 30% 粘性迟滞，后者比 DSView 原始 Auto 在自然噪声小信号上更稳定。
- **重复采集轻量路径**：参数不变时不再每帧 sync/重配耦合，AC 建立时间只在实际切换时等待；稳态 25 MSa/s × 262144 点约 66–70 ms/帧。
- **配置增量下发**：仅 V/div、offset、采样率、触发设置变化且通道模式/耦合不变时，只发送变更的 DSO 命令并重新 ARM，不重新执行 CTR0/COMB/sync/耦合整流程，AC 自动量程逐步调挡不再每步等待 150 ms；实机 DC/AC 稳态参数微调约 67–71 ms/帧。
- **触发 holdoff 单位**：DSView 的硬件命令使用 10 ns tick；SmoothView 之前把 UI 的纳秒值直接下发，导致实际保持时间比界面显示大 10 倍，v0.7.18 已按 `round(holdoffNs/10)` 换算，并补了协议单元测试。
- **设备重开兼容**：打开设备先清 `CTR0` 再校验 HDL 版本，与 DSView `dsl_dev_open()` 一致，避免从 DSView 切回后读到错误 HDL 版本。

经审查仍保留为后续工作/不同取舍的 DSView 细节：

- **显示包络 mipmap**：DSView 在数据追加时预构建多级 min/max mipmap；SmoothView 已在每帧采集到达时为每通道构建 `MinMaxTree` 分段树缓存（16 样本块，块内 min/max 向上归并，列区间查询 O(log N)），主图与概览共用，不再每帧扫描全部原始样本；后续如需要可再扩展为多级 mipmap 以进一步减少小列宽查询的边界扫描。
- **硬件测量直接用于测量面板**：DSView 面板的均值/RMS/频率等直接取 FPGA 状态块；SmoothView 现在用软件只测当前可见窗口（滚动/缩放后仍与画面一致，也支持测试源），后续可按需把硬件值作为另一组整记录指标显示。
- **自动零点/细增益校准**：DSView 的 `dso_zero()`、`dsl_probe_cali_fgain()`、`AUTO_VGAIN` 的 `vpos_trans` 修正仍未移植，目前只用 EEPROM 前端表，绝对精度与单通道高速边沿仍属实验性质。
- **带宽限制 20 MHz**：DSView 通过 `CTR0` 的 `bmBW20M_SET/CLR` 位切换 20 MHz 带宽限制；SmoothView 打开设备会清零 `CTR0`（默认全带宽），但还没有 UI/请求字段来主动开启 20 MHz 限制。
- **探头倍率 x1/x10/x100**：DSView 通道面板有探头倍率与 `map_min/max` 缩放；SmoothView 目前直接把硬件 V/div 当最终量程。
- **高级触发/多级逻辑触发**：DSView 的 `DSL_setting` 有 16 个触发级并可配置组合逻辑，UI 还有组合触发/边沿多条件；SmoothView 目前只有单级边沿触发（AUTO/CH0/CH1/C0&C1/C0|C1 源）与 margin/holdoff。
- **Stream/Roll 与超长记录**：DSView 支持流模式/滚动长记录与 RLE；SmoothView 为完整性把单次快照限制在 120 ms 内并拒绝不完整流式残包。
- **文件与参考波形**：DSView 可保存/加载会话、导出 CSV、参考波形/FFT 多路；SmoothView 目前只实时显示单次/连续真实采集。
- **采样率/时基选项**：DSView 使用 1-2-5 分度时基表并可配合任意采样率；SmoothView 使用 U2P20 兼容的离散采样率列表与等分日期/深度计划。

后续工作：

- 实现 `dso_zero()` 等价校准流程与 comb fine-gain 校准，消除残余零点偏移、通道间增益差以及单通道高采样率边沿过冲（当前主要依赖 EEPROM 前端表）。
- 实机覆盖 `C0&C1` / `C0|C1` 组合触发与 CH1 触发（双路信号）。
- 分段采集、文件导入导出，以及大深度 USB 缓冲/后台线程进一步优化。

## 10. 安全与边界

- 仅通过已公开的参考代码路径与设备交互；不写入固件、不擦除 EEPROM、不执行未知的 NVM 写操作。
- 打开设备前应确保 DSView 或其他进程没有占用接口。
- 内置的 `firmware/DSCopeU2P20.bin` 仅用于通过官方 FPGA 配置流程加载到未配置的 U2P20；启动加载前校验文件存在且大小合理（341,436 字节），不写入 USB 固件或 EEPROM/NVM。
- 采集数据、寄存器默认值以实机读回为准；本文档中标为“待验证”的项不要当成既成事实。
