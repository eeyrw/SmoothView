# SmoothView

新一代示波器波形显示 UI：基于 **SDL3** 的显卡加速渲染，抛弃传统旋钮面板思维，直接用鼠标在波形画布上缩放、平移、选中并拖拽通道。

当前版本：**v0.2.0**（波形展示 UI + DSCope U2P20 USB 采集源，支持在 Demo 与真实硬件之间切换）。

![SmoothView 主界面](docs/images/smoothview-main.png)

选中通道后直接拖拽波形，实时改变通道偏置并显示读数：

![拖拽通道](docs/images/smoothview-drag-channel.png)

真实 DSCope U2P20 采集（CH0 接示波器自带 1 kHz 方波校准端，1 MSa/s、8192 点/通道、1 V/div，自动垂直适配）：

![DSCope U2P20 实测](docs/images/smoothview-dscope.png)

## 已实现功能

- **SDL3 GPU 加速渲染**：优先创建 SDL3 的 `gpu` renderer，失败时回退到平台 GPU 后端（OpenGL / Vulkan / D3D11 / D3D12 / Metal）；不会静默使用软件渲染器。Windows、Linux、macOS 使用同一套 SDL3 代码，不依赖 Direct2D。
- **矢量自绘界面**：扁平化暗色布局，侧栏分区使用整行高亮与细分割线，不使用卡片堆叠；抗锯齿折线、网格、刻度、悬停十字线和读数浮层。
- **波形渲染**：按像素列自适应抽取——平滑信号绘制列均值曲线，剧烈跳变/高频混叠处自动切换为 min/max 包络，避免高采样率下锯齿和假波形。
- **四个演示通道**：25 MSa/s、250 kpts、10 ms 窗口；正弦/方波/三角波/突发信号（含瞬态阻尼振铃）。运行状态下在 6 帧采集环中平滑切换。
- **真实硬件采集源（DSCope U2P20）**：通过 `--source dscope` 接入 USB 示波器；自动加载 FPGA 位流（需要时）、读取 EEPROM 前端校准表、配置双通道 DSO、ARM 采集并把 raw 样本换算为电压交给同一套 UI。`Run` 周期重复采集（当前 700 ms 间隔），`Single` 采一帧后停止；错误在顶部状态栏显示 `HW ERROR` 并保留最后一帧。硬件采集在未找到 libusb 时自动不编译，主程序仍可使用 Demo 源。
- **连续坐标轴缩放**：滚轮、Shift+滚轮、Ctrl+滚轮，或把鼠标移到 X/Y 轴刻度区直接滚动；均以鼠标位置为锚点。
- **直接操作波形**：
  - 在波形上按下并拖动：选中该通道并实时纵向移动它（鼠标指针变为上下调整样式，显示偏置气泡）。
  - 在空白画布上拖动：同时平移 X/Y 视图。
  - 双击空白画布 / `R`：复位视图。
  - 悬停任意通道：显示十字线、各通道在该采样点的读数浮层与标记点。
- **概览导航条**：显示全捕获波形；拖动高亮窗口平移时间窗，拖动左右方形手柄调整 X 轴范围。
- **通道控制**：点击通道行选中，点击眼睛图标显示/隐藏；隐藏通道不参与自动 Y 适配。
- **实时测量**：对选中通道当前可见时间窗计算 Vpp、RMS、频率（带迟滞的上升沿平均周期）、均值；显示偏置变化不会污染信号测量值。
- **传输控制**：`Pause / Run`、`Single`、`FIT X`、`FIT Y`、`RESET`，以及键盘快捷键。
- **窗口与 HiDPI**：可调整窗口大小、隐藏非必要装饰；文本纹理按设备像素比生成以保持清晰。

## 交互速查

| 操作 | 效果 |
|---|---|
| 在画布上滚动滚轮 | 以鼠标位置为锚点缩放时间轴（X） |
| `Shift` + 滚轮 | 以鼠标位置为锚点缩放电压轴（Y） |
| `Ctrl` / `Cmd` + 滚轮 | 同时缩放 X、Y 轴 |
| 在右侧 Y 轴刻度区滚动 | 缩放 Y 轴（以鼠标高度为锚点） |
| 在底部 X 轴刻度区滚动 | 缩放 X 轴（以鼠标横坐标为锚点） |
| 在空白画布上左键拖动 | 同时平移时间轴与电压轴 |
| 在波形轨迹上左键拖动 | 选中该通道并上下移动（拖动过程中持续更新） |
| 双击画布空白处 | 复位到默认视图 |
| 拖动概览条内的高亮窗口 | 平移可见时间窗 |
| 拖动概览窗口左右边缘 | 调整可见时间窗的起点 / 终点 |
| 点击通道行 | 选中通道，测量面板随之切换 |
| 点击通道左侧眼睛图标 | 显示 / 隐藏该通道 |
| `Space` | 暂停 / 继续采集（Demo 切换采集帧；DSCope 周期性重新采集） |
| `S` | 单次采集（Demo 推进一帧；DSCope 重新采集一次） |
| `1`–`4` | 选中通道（Demo CH1–CH4；DSCope 有 CH0/CH1 两路） |
| `X` / `Y` / `R` | 适配时间轴 / 适配电压轴 / 复位视图 |
| `Esc` | 取消通道选中（同时取消水平拖动后的选中状态） |
| `+` / `-` | 以视图中心缩放时间轴 |

> 平移/缩放存在软限位：X 轴允许一定越界（约 ±50% 捕获时长）以防误操作丢失波形；Y 轴缩放范围为 0.02 V–80 V（跨度），平移范围约 ±40 V。

## 构建

依赖：

- CMake ≥ 3.21，C++20 编译器
- SDL3 ≥ 3.2（开发包）
- SDL3_ttf ≥ 3.2（开发包）
- 可选：`libusb-1.0` 开发包（`pkg-config libusb-1.0`）→ 启用 DSCope U2P20 USB 采集源与 `dscope_probe`
- Linux 下用于界面与数字的两个系统字体：默认按 `Lato` + `DejaVu Sans Mono` 查找；可通过环境变量 `SMOOTHVIEW_FONT_SANS`、`SMOOTHVIEW_FONT_MONO` 指向任意 TrueType 字体。

### Linux

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/SmoothView
```

当前开发机没有系统级 SDL3/SDL3_ttf 开发包，所以仓库支持一个本地开发前缀 `.deps/usr`（已被 `.gitignore` 忽略）：

- 把 `libsdl3-dev`、`libsdl3-ttf-dev`、`libsdl3-ttf0` 等开发包解包到 `.deps/usr`；
- `CMakeLists.txt` 检测到 `.deps/usr` 时会自动前置 `CMAKE_PREFIX_PATH` 并写入 rpath；
- 运行库 `libSDL3.so.0.4.2` 可软链到系统已安装的同版本运行库。

```bash
# 示例：不需要 root，仅当前仓库有效
apt-get download libsdl3-dev libsdl3-ttf-dev libsdl3-ttf0
for f in *.deb; do dpkg-deb -x "$f" .deps; done
ln -sf /usr/lib/x86_64-linux-gnu/libSDL3.so.0.4.2 .deps/usr/lib/x86_64-linux-gnu/
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

> 运行 `./build/SmoothView` 时如果启用了 `.deps`，rpath 会自动指向 `.deps/usr/lib/<arch>`；如果系统中已安装对应开发包，也可以直接删除 `.deps` 使用系统包。

### Windows

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

需要先安装 SDL3 与 SDL3_ttf 的 CMake 包（例如通过 vcpkg：`vcpkg install sdl3 sdl3-ttf`，或把官方开发包解压到 `CMAKE_PREFIX_PATH` 可找到的位置）。Windows 版本与 Linux 共用全部渲染与交互代码，渲染器仍是 SDL3（`gpu` / D3D11 / D3D12 / OpenGL 回退）。当前 DSCope USB 采集源依赖 `pkg-config` 查找 `libusb-1.0`，在 Windows 上默认不编译（可用 `--source demo` 正常使用 UI；如需在 Windows 使用硬件源，需要为 libusb 提供 pkg-config 或调整 CMake 查找方式）。

### 命令行选项

```text
SmoothView [options]
  --width N                 初始窗口宽度（默认 1500）
  --height N                初始窗口高度（默认 940；窗口最小尺寸 1120x720）
  --allow-software          仅当 GPU 渲染器不可用时才允许回退 SDL software renderer
  --paused                  启动时暂停采集
  --source NAME             采集源：demo（默认）或 dscope
  --bitstream PATH          DSCope FPGA 厂商位流（FPGA_DONE=0 时必需，如 DSCopeU2P20.bin）
  --rate HZ                 DSCope 每通道采样率（默认 1000000；10 kHz–100 MHz）
  --samples N               DSCope 每通道采样点数（默认 8192；1024 的倍数，最大 4000000）
  --vdiv MV                 DSCope 垂直档位 mV/div（10/20/50/100/200/500/1000/2000，默认 1000）
  --offset N                DSCope 前端 offset 代码 0–255（默认 128）
  --screenshot FILE.bmp     渲染 UI、保存 BMP 截图后退出（离屏/自动化用）
  --frames N                --screenshot 前额外渲染的帧数（默认 2）
  --screenshot-delay-ms N   按正常帧率运行 N ms 后再截图（用于无头验证实时采集）
  --version / --help
```

示例：

```bash
# Demo 源
./build/SmoothView
./build/SmoothView --paused --width 1600 --height 1000

# 真实 DSCope U2P20：FPGA 已配置（例如刚运行过 dscope_probe）时
./build/SmoothView --source dscope --rate 1000000 --samples 8192 --vdiv 1000

# FPGA 未配置时提供厂商位流（路径按实际位置修改）
./build/SmoothView --source dscope --bitstream /path/to/DSCopeU2P20.bin

# 无头离屏截图（测试/文档用）
SDL_VIDEODRIVER=offscreen ./build/SmoothView --allow-software \
    --screenshot /tmp/smoothview.bmp --frames 2
SDL_VIDEODRIVER=offscreen ./build/SmoothView --allow-software --source dscope --paused \
    --screenshot /tmp/smoothview_hw.bmp --frames 2
# 无头验证实时后台采集（运行 1.8 s 后截图；docs/images/smoothview-dscope.png 即由此生成）
SDL_VIDEODRIVER=offscreen ./build/SmoothView --allow-software --source dscope \
    --screenshot /tmp/smoothview_hw_live.bmp --screenshot-delay-ms 1800
```

硬件模式说明：

- 启动时先打开设备并采集首帧（`--paused` 只影响之后是否自动继续采集，不会跳过首帧）；窗口显示的是真实采集结果。
- `Run` 约每 700 ms 触发一次新的采集，采集在**后台线程**执行（本机单次约 320 ms，不阻塞 UI）；`Single` 请求采集一次后停止；结果到达时若正在拖拽，会等手势结束后再应用，避免目标跳动；拖动通道或平移/缩放时暂停发起新的自动采集。
- 通道名沿用硬件命名 `CH0` / `CH1`，通道行副标题显示 `DSCope input N · 档位`；顶部源信息显示 `DSCope U2P20`、采样率、点数与时长。
- 打开设备失败、首帧失败或后续采集失败时：启动阶段失败会打印原因并自动回退 Demo 源；运行阶段失败会保留最后一帧，顶部显示 `HW ERROR`，状态栏显示错误文本并停止自动采集，可按 `Run` / `Single` 重试。
- 使用 EEPROM 中的 `preoff/vpos_trans/vgain` 前端表（若读取失败则回退默认表）；**自动零点/细增益校准尚未实现**，电压绝对精度仍属实验性质，界面上的通道纵向拖动只改变显示偏置，不影响原始测量值。

> 说明：`--screenshot` 写出的文件是 SDL 原生保存的 BMP；需要 PNG 时可使用 ImageMagick 等工具转换。

### 硬件协议探针（可选）

如果系统有 `libusb-1.0` 开发包（`pkg-config libusb-1.0`），CMake 会额外构建 `dscope_probe`；它不依赖 SDL，也不属于主程序运行路径。

```bash
# FPGA 位流已加载时可直接采集；未加载时通过 --bitstream 指定厂商位流文件
./build/dscope_probe --rate 1000000 --samples 65536 --vdiv 1000 --offset 128
./build/dscope_probe --bitstream /path/to/DSCopeU2P20.bin \
    --rate 1000000 --samples 65536 --vdiv 1000 --offset 128 --csv capture.csv
```

探针只做以下操作：读取固件/状态/HDL 版本；在 `FPGA_DONE=0` 且提供了位流时执行 FPGA 配置；按**默认表**配置双通道 DSO（不读取 EEPROM 校准，便于协议诊断）；ARM；读取触发头与数据包；解析状态块并打印两个通道的原始值统计、边沿平均周期；可选导出原始 8 位样本 CSV。它**不会写入 EEPROM/NVM 或固件**，输出的原始值不能当作已校准电压。构建时可使用 `-DSMOOTHVIEW_BUILD_HARDWARE_PROBE=OFF` 关闭。

本机实测输出示例（CH0 接方波校准端）：

```text
DSCope U2P20 | firmware 2.2 (read 2)
HDL version: 0x0E
ARM ok (setting 372 bytes, BULK_WR value 186)
Trigger header: got=512 check_id=0x55555555
Data packet: got=131584 bytes (expected 131584)
Metadata: pkt=0xA500 vlen=65536 divider=100 trig_ch=0 trig_off=0 stream=1 measure_valid=1 tog=1
Channel 0: raw min=62 max=132 mean=97.19 rms=103.12 transitions=152 edge_spacing=499.7 samples (~1000.657 Hz square)
Channel 1: raw min=135 max=137 mean=135.99 rms=135.99 transitions=0
```

## 测试

```bash
ctest --test-dir build --output-on-failure
```

包含两层测试：

1. **`smoothview_tests`**：核心数学、数据模型与协议解析测试
   - 视口坐标映射、几何辅助
   - Demo 采集数据尺寸/采样率
   - 测量（Vpp、RMS、均值、频率；验证偏置不影响测量）
   - 抽取（高密度 min/max、低密度逐点、命中垂直区间）
   - DSCope 协议结构体大小、采样分频、VGA 表、offset 命令编码、状态块解析（含 `0xA500` 包校验、截断/错误包拒绝）。

2. **`smoothview_ui_tests`**：真正的 UI 交互回归，不弹出任何窗口
   - 使用 SDL 官方的无头测试思路：`dummy` 视频驱动 + 隐藏窗口 + 软件渲染器（仅测试环境）。
   - 在帧边界通过 `SDL_PushEvent` 注入合成的鼠标/滚轮/键盘事件；事件按帧调度，走与真实运行相同的 `SDL_PollEvent → handleEvent` 路径。
   - 由于 SDL 的注入事件**不会改变** `SDL_GetModState()` 等设备轮询状态，应用中的 Shift/Ctrl 修饰键改为从 `KEY_DOWN / KEY_UP` 事件自行维护，保证可测试性。
   - 每个场景保存截图到 `build/ui_test_artifacts/*.bmp`，并对 `App::debugState()` 的数值做断言。

   当前覆盖 18 个编号场景（`build/ui_test_artifacts/00…17`，其中 15 号是悬停，16/17 号用模拟的外部 `CaptureSource` 验证单次与后台实时采集路径）：
   - 初始视图/尺寸/选中状态
   - 直接拖拽 CH4 波形（拖动中与释放后，偏置变化量符合像素换算）
   - 滚轮缩放 X、Shift+滚轮缩放 Y、Ctrl+滚轮同时缩放，锚点保持
   - 空白画布拖动平移、`R` 复位
   - 概览窗口拖动平移、概览左边缘手柄缩放
   - Run 按钮、Single 按钮（单次采集推进一帧并停止）
   - 眼睛图标隐藏通道、点击通道行选中
   - Esc 取消选中
   - FIT Y 按钮、悬停命中通道
   - 外部采集源（模拟硬件）：首帧注入、Single 触发重新采集并停止（16 号）、Run 启动后台采集线程并在后续帧应用结果（17 号），校验 Capture ID、2 通道视图与运行状态

测试参考的 SDL 官方做法：

- SDL 的 `testautomation_events.c` 使用 `SDL_PushEvent()`、`SDL_PumpEvents()`、`SDL_PollEvent()` 验证事件队列与事件过滤器；
- SDL 的自动化测试支持 `dummy` 视频驱动与无窗口运行（用于 `testautomation` 套件与 `testautomation_mouse` / `video` 等）；
- SDL 的事件监听/注入注意事项：`SDL_AddEventWatch` 适合观察事件，`SDL_PushEvent` 投递的事件不修改真实设备轮询状态。

参考资料：
- SDL3 `test/testautomation.c`、`test/testautomation_events.c`、`test/testautomation_video.c`（libsdl-org/SDL）
- SDL Wiki：`SDL_AddEventWatch`、`SDL_PushEvent`
- `SDL_HINT_VIDEO_DRIVER` / `SDL_HINT_RENDER_DRIVER`

## DSView 示波器协议参考

协议笔记位于 [`docs/dsview-oscilloscope-protocol.md`](docs/dsview-oscilloscope-protocol.md)。只参考了 `/home/yuan/DSView` 中 DSCope 示波器相关部分：

- `libsigrok4DSL/hardware/DSL/command.*`：USB 控制传输封装
- `libsigrok4DSL/hardware/DSL/dsl.*` / `dscope.c`：DSCope 配置命令、FPGA ARM、采集与状态包
- `DSView/pv/view/dsosignal.cpp` 等：原始 8 位采样到电压的换算关系

**没有参考** DSView 的任何 UI 实现，也没有参考 DSLogic 逻辑分析仪的数据格式与触发逻辑。

硬件现状：

- 本机 **DSCope U2P20 (`2a0e:0027`)** 已接入主程序：`./build/SmoothView --source dscope` 可以打开设备、读取 EEPROM 前端校准表、采集并驱动现有 UI 显示 CH0/CH1。
- USB 采集链路已实机验证：FPGA 位流加载（`HW_STATUS 0xB0 → 0xC9`，HDL `0x0E`）、DSL ARM、512 字节触发位置包与数据包读取、状态块解析、EEPROM 只读校准。
- 把一路通道接到示波器自带方波校准端时，**CH0** 采集到约 **1 kHz、占空比约 50%、约 2.95 Vpp** 的稳定方波（1 MSa/s、1 V/div）；CH1 为 0 V 附近噪声，说明校准信号接在 CH0。
- 通过 `--source dscope` 在真实 UI 中已确认：CH0 显示该 1 kHz 方波，界面测量 **Vpp 2.98 V、频率 1.00 kHz、均值 1.491 V**，CH1 约 0 V；硬件采集在后台线程运行，离屏实时模式截图见 `docs/images/smoothview-dscope.png`。
- 已加载 EEPROM 前端表（`preoff/vpos_trans/vgain`），无信号时零点基本对齐到 `hw_offset=128`（约 1 LSB 噪声）；但 DSView 的自动 zero / ADC fine-gain 校准状态机尚未移植，其他档位与温度下的绝对电压精度仍属实验性质，建议用已知信号复核。
- 仓库不包含任何厂商 `.bin` / `.fw` 二进制文件；实机测试时位流文件取自本机参考工程目录，不随仓库分发。
- 详细协议与实测记录见 [`docs/dsview-oscilloscope-protocol.md`](docs/dsview-oscilloscope-protocol.md) 第 7.1、8、9 节。

## 目录结构

```text
SmoothView/
├── CMakeLists.txt
├── README.md
├── docs/
│   ├── dsview-oscilloscope-protocol.md   # DSCope 协议笔记
│   └── images/                           # README 截图
├── include/smoothview/
│   ├── core/Types.hpp                    # Color / Vec2 / Rect
│   ├── hardware/DscopeProtocol.hpp       # DSCope 常量/结构/命令与状态块解析
│   ├── render/RenderBackend.hpp          # 与后端无关的 2D 绘制接口
│   └── waveform/
│       ├── CaptureSource.hpp             # 外部采集源接口（硬件源注入 UI）
│       └── Waveform.hpp                  # Capture / Channel / Viewport / 测量与抽取声明
├── src/
│   ├── main.cpp                          # 参数解析、SDL/DSCope 源创建、回退逻辑
│   ├── app/
│   │   ├── App.hpp / App.cpp             # 界面状态机、布局、绘制、输入处理
│   │   └── Theme.hpp                     # 调色板
│   ├── hardware/
│   │   ├── DscopeProtocol.cpp            # 协议解析实现（不依赖 libusb，可单测）
│   │   └── DscopeSource.hpp / .cpp       # DSCope U2P20 libusb 采集源（可选编译）
│   ├── render/sdl/
│   │   └── SdlRenderBackend.hpp / .cpp   # SDL3 渲染后端（几何、圆角、抗锯齿线、文字缓存）
│   └── waveform/
│       ├── Waveform.cpp                  # 抽取、命中、测量
│       └── DemoSource.cpp                # 六帧 Demo 信号生成
├── tools/
│   └── dscope_probe.cpp                  # 可选 libusb 硬件探针（独立于 UI）
├── tests/
│   ├── test_main.cpp                     # 核心与协议单元测试
│   └── ui_test_main.cpp                  # 无头 UI 交互回归
└── .deps/                                # 本地开发依赖（不入库）
```

## 设计要点

- **逻辑像素渲染**：应用在逻辑像素坐标中布局；SDL 后端通过 `SDL_SetRenderLogicalPresentation` 处理 HiDPI 输出缩放，并按设备像素比缓存文字纹理。
- **后端抽象**：`RenderBackend` 只暴露矢量图元、裁剪、文字、截图；SDL 后端用 `SDL_RenderGeometry` 实现带羽化边缘的粗线/折线和圆角矩形。绘制逻辑不直接依赖 SDL 绘制 API，便于后续维护和扩展。
- **直接操作优先**：选中通道不靠传统旋钮，而是直接在画布命中轨迹；`traceSpanAtX` 按像素列计算垂直范围，因此方波/包络也能准确命中。
- **采集环与交互解耦**：Demo 采集帧预先计算；拖拽期间推迟采集帧切换，松开后恢复，避免拖拽目标跳动。
- **实时测量与偏置分离**：`measureVisible()` 只对原始信号作测量，拖拽通道的显示偏置不改变 Vpp/RMS/频率/均值，避免“拖动视图改变测量结果”。

## 已知限制与后续方向

- 尚未移植 DSView 的自动零点/ADC fine-gain 校准状态机（`dso_zero`），残余零点误差约几个 raw code；更高采样率、单通道、AC 耦合与高级触发未实现。
- DSCope 实时采集目前以 700 ms 间隔在后台线程重新采集（单次 8 kpts 约 320 ms）；更高采样率/深度、单通道、AC 耦合与高级触发尚未实现或未优化。
- 仅支持 Demo 数据源与 DSCope U2P20；CSV / 原生捕获文件导入导出未实现。
- 逐通道独立 V/div、通道标签编辑、注释/光标测量尚未实现。
- 当前测量只针对选中通道的可见窗口；频率估算对纯噪声/强瞬态信号可能给出无意义值（后续加入置信度与测量有效性判断）。
- 界面文字为英文技术标签；中文 UI 与本地化在后续版本考虑。

## 版本管理约定

- 分支：`main`。
- 每个可运行阶段提交一次；提交信息使用 `type(scope): summary`（如 `feat(ui): ...`、`docs(protocol): ...`、`test(ui): ...`）。
- `.deps/`、`build/`、截图 BMP、测试产物均在 `.gitignore` 中，不进入版本库。
