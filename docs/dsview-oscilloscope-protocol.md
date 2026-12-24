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

- 固件文件：`DSCopeU2P20.fw`；FPGA 位流：`DSCopeU2P20.bin`（厂商文件，不随 SmoothView 仓库分发）。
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

随后参考代码调用 `dsl_hdl_version()` 校验 `0x0E`，并写 `CTR0_ADDR (0x70)` 清零（`dsl_wr_reg` 走 `DSL_CTL_I2C_REG`，`offset=addr,size=1`）。

> 位流/固件是厂商专有二进制文件，不属于 SmoothView 仓库。后端应允许通过命令行参数或环境变量指定文件路径；找不到文件时应明确报错，而不是跳过 FPGA 配置直接采集。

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
| `0x58` | 触发保持时间 | `0x58 + (trigger_holdoff << 8)` |
| 整字 `0xA5A5A500` | DSO 配置同步 | `SR_CONF_DSO_SYNC` |
| 全 `1` | 无效 | |

### 4.1 通道使能/耦合命令

`SR_CONF_PROBE_EN` 与 `SR_CONF_PROBE_COUPLING` 共用一段逻辑：

- 双通道（`DSL_DSO200x2`、通道模式 `EN` 字段为 `0x0E00`）：
  - 基础值：`0x0E00 + (index << 7)`；
  - 若 DC 耦合或处于 zero 校准：`+ 0x100`；
  - 若 GND 耦合：清除 bit 9（`&= ~0x200`）。
- 单通道时使用 `0x1600` / `0x1A00` 选择不同前端路径。SmoothView 第一版只使用双通道。

同时还需要写模拟前端控制寄存器：

- 通道 0：`dest = 16 (DSL_CTL_DSO_EN0)`，数据 `bmCH_CH0 = 0x80` 使能，`~0x80` 关闭；
- 通道 1：`dest = 19 (DSL_CTL_DSO_EN1)`，数据 `bmCH_CH1 = 0x20` 使能，`~0x20` 关闭；
- 参考 `config_set(SR_CONF_PROBE_EN)` 还会在切换后重发采样率命令并重算 `limit_samples = dso_depth / 使能通道数`。
- zero 校准结束时会写 `COMB_ADDR+6 = 0x3F?`（实际为 `0b0011`，即 `0x03`），并恢复两路 EN 高有效。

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
preoff     = vga_defaults[vga_id].preoff = 60
offset_mid = 512 (默认 offset)
offset_max = 1023
pwm_off    = (offset + comb_compensate) / offset_max * vpos_trans
comb_compensate = (comb_comp != 0 且使能单通道) ? ... : 0
dso_offset = (offset << 32) + pwm_off + preoff
cmd        = 0x10 + (index << 7) + (dso_offset << 8)
```

双通道时 `comb_compensate = 0`；`vpos_trans` 初值为 `930`。参考代码中 `offset` 在 `[ref_min, ref_max] = [10, 245]` 之间会被限幅，默认 `512` 会先被限幅到 `245`（见 `config_set(SR_CONF_PROBE_OFFSET)` 对 `ch->offset` 的限制），随后 `pwm_off = floor/截断(245/1023*930)`。**这一限幅与默认值的关系需要实机验证**；直接使用默认 512 是否安全尚未确认。独立实现应先在硬件上确认零点位置，再决定默认 offset 参数。

`vpos_trans` 来自 `cmd_zero_info`（EEPROM）或 profile 默认值；`offset` 与 `hw_offset` 的关系也由 FPGA/固件维护。

### 4.4 采样率与触发默认参数

- `DSL_setting` 的采样率分频（见第 5 节）与 `dso_cmd_gen(SR_CONF_SAMPLERATE)` 使用同一个 `divider`：
  `divider = ceil(channel_mode.max_samplerate / cur_samplerate / enabled_channels)`。
- U2P20 双通道、100 MHz 时 `divider = ceil(200/100/2) = 1`。
- 触发关闭时（`trigger_en = 0`，`trigger_stages = 0`，所有 `trigger0/1` 为 `'X'`）：
  `trigger_source` 默认为 `DSO_TRIGGER_AUTO`（来自 `dscope.c` 初始化），`trigger_slope = DSO_TRIGGER_RISING (0)`，`trigger_margin = 8`，`trigger_holdoff = 0`，`trigger_hpos = 0`，`trig_value = 128`（8 位中点）。
- 触发源编码：`trigger_source = (trigger_channel << 4) | source`；`source` 枚举见 `libsigrok.h`（如 `DSO_TRIGGER_AUTO`、`DSO_TRIGGER_CH0` 等）。需要实机确认自动触发时是否必须设置 `trigger_en` 之外的其他位。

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

### 6.3 样本排列、长度与触发偏移

- `dso.data = cur_buf + 2 * trig_offset`（双通道，每采样点 2 字节）。
- `dso.num_samples = min(channel_mode.num * vlen / ch_num, limit_samples)`。
  - 双通道：`2 * vlen / 2 = vlen`。
- 每个样本点两字节：`byte[0] = CH0`，`byte[1] = CH1`；即 `ch0 = data[2*s]`，`ch1 = data[2*s+1]`。
- `trig_offset` 是状态包给出的 0–7 对样本的偏移，用于跳过触发点前的对齐样本。
- 只有单通道使能时，状态包里的布局/交织方式可能与双通道不同（`actual_samples * 1` 字节、offset 公式改变）；第一版只保证双通道。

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

在加载 `DSCopeU2P20.bin` 后，使用参考流程执行了一次 1 MSa/s、双通道、65536 点、1 V/div 的采集（`DSL_setting.mode = 0x0010`、`div_l=100`、`ch_en_l=0x3`、`trigger_en=0`）：

- FPGA 配置成功，`HW_STATUS` 从 `0xB0` 变为 `0xC9`（`GPIF_DONE/FPGA_DONE/LED_GREEN` 置位），HDL 版本读回 `0x0E`。
- `BULK_WR` 的 3 字节参数使用 `sizeof(DSL_setting)/2 = 186` 时，ARM 成功，`bulk OUT` 实际传输 372 字节；说明 `DSL_setting` 大小为 **372 字节**。至于该参数量纲是“16 位字数”还是“字节数”，仍建议在更多固件上复核。
- 数据包长度 131,584 字节 = 512 字节对齐后的 `65536*2 + 512`；`pkt_id=0xA500`、`vlen=65536`、`sample_divider=100`、`trig_offset=0`，与第 6 节公式一致。
- 把一路通道接到示波器自带方波校准端，CH0 数据出现稳定方波：**高、低电平约 63 与 132（8 位 raw）**，周期约 500 个采样点（1 MSa/s 下为 **2 kHz**，占空比约 50%），峰峰值约 69 个 raw code，按 1 V/div 换算约 **2.94 Vpp**。CH1 为常数（约 136），说明校准信号接在 **CH0**。
- 改变 OFFSET 命令中的 `offset`（默认表 `vpos_trans=930`、`preoff=60`）时，CH0 方波整体平移，约每 1 个 offset 单位移动 0.25 个 raw code；状态块 `hw_offset` 字节实测等于 `offset & 0xff`。在当前未加载 EEPROM 校准、未做 zero 校准的配置下，raw 零点与 `hw_offset` 字段并不能直接对应（例如 offset=512 时实测方波 raw 63/132、`hw_offset=0`），因此 **DSView 的 `(hw_offset - raw)` 公式不能直接用于未经校准的默认配置**。
- 已读取到有效 EEPROM 校准数据（未写入）：例如 CH0 `preoff[]={71,57,50,47,72,55,50,46}`（对应 10/20/50/100/200/500/1000/2000 mV/div）、`vpos_trans=920`、`vgain[1000mV]=0x06CA<<8`；CH1 `preoff[]={63,48,39,35,65,46,39,36}`、`vpos_trans=915`、`vgain[1000mV]=0x0647<<8`。后续应使用这些校准值并实现 zero 校准/零点映射，而不是长期依赖默认表。

这表明 USB 控制、FPGA 配置、DSL ARM、Bulk 传输和状态块解析链路均已打通；剩余关键问题是**未校准配置下 raw 零点/hw_offset 的映射**，以及更高采样率与单通道模式。

- `get_measure()` 中的 `acc_mean`、`acc_square` 等是 FPGA 累加统计，需除以有效样本数后按相同 scale 换算；具体 bit 精度和溢出行为待实机确认。

## 8. 校准与探头 EEPROM（后续工作）

`dso_load_eep()`（`dscope.c`）在打开设备时从 NVM 读取每个通道的：

- `cmd_zero_info`：各档位 `preoff`、`comb_diff_top/botom`、`vpos_trans`、`comb_comp`、`digi_fgain`、四路 ADC fine gain 校准码等；
- `cmd_vga_info`：各档位 `vgain`。

地址规则（U2P20 非 SEEP/FLASH 分支）：

- 零偏信息地址：`(zero_big_addr << 8) + zero_info.zero_addr`，`zero_big_addr=0x20`，`zero_base_addr=0x40`，`zero_info.zero_addr = 0x40 + index * (sizeof(cmd_zero_info) + sizeof(cmd_vga_info))`。
- VGA 信息地址：`... + vga_info.vga_addr`，`vga_info.vga_addr = zero_info.zero_addr + sizeof(cmd_zero_info)`。
- 若读回的地址字段不匹配，认为 EEPROM 无效并回退到默认表。

`dso_zero()` 是自动零点/细增益校准状态机，需要在采集数据流上反复读取状态累加值并下发 vdiv/offset 命令。它依赖 `mstatus_valid`，而 `mstatus` 来自接收到的状态块。SmoothView 第一版不实现校准；上电后第一次采集前建议确认 `vpos_trans`、默认 `vgain` 和 `offset` 是否能得到合理波形。

`DSL_CTL_NVM`（dest 12）的读写在 `dsl_wr_nvm/dsl_rd_nvm` 中通过 I2C 桥完成，本阶段未移植。

## 9. 建议的 SmoothView 硬件后端实现范围（第一版）

1. 打开 `2a0e:0027`，claim interface 0；读取固件版本（major 必须为 2）与 `HW_STATUS`。
2. 若 `FPGA_DONE == 0`，从用户提供的路径加载 `DSCopeU2P20.bin` 并执行第 3 节流程；校验 HDL 版本 `0x0E`。
3. 使用默认表配置双通道（CH0/CH1 均使能）：
   - 写 DSO sync（`0xA5A5A500`）与通道前端（EN0/EN1、耦合）；
   - 选择 VDIV（例如 1000 mV/div 或 2000 mV/div，先小范围试采）；
   - 发送 VDIV、OFFSET 默认值、采样率（先 1–10 MSa/s 低速，降低 USB/内存压力）、触发关闭参数；
4. `STOP`，准备 `DSL_setting`（先低速/较小 `limit_samples` 如 16384–262144，`limit_samples` 应是 1024 对齐相关值，需实测），ARM；
5. 提交 512 字节触发头与数据 bulk IN，发 `START`；解析 `pkt_id`、`vlen`、`trig_offset`、`sample_divider`、`hw_offset`；
6. 将 8 位交织样本按第 7 节换成电压，生成 2 个 `Channel`（或 4 通道中的前 2 路）交给现有 UI；
7. 实机确认 `BULK_WR` 长度字段、`limit_samples`/`actual_samples`、缺少 EEPROM 校准时的零点，再扩展到更高采样率、单通道、触发、分段采集。

## 10. 安全与边界

- 仅通过已公开的参考代码路径与设备交互；不写入固件、不擦除 EEPROM、不执行未知的 NVM 写操作。
- 打开设备前应确保 DSView 或其他进程没有占用接口。
- FPGA 位流文件由用户提供时，应校验文件存在且大小合理（U2P20 的官方 `.bin` 文件可在参考工程 `DSView/res/DSCopeU2P20.bin` 中看到，但不复制进本仓库）。
- 采集数据、寄存器默认值以实机读回为准；本文档中标为“待验证”的项不要当成既成事实。
