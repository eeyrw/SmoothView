# SmoothView

新一代示波器波形显示 UI：基于 **SDL3** 的显卡加速渲染，抛弃传统旋钮面板思维，直接用鼠标在波形画布上缩放、平移、选中并拖拽通道。

当前版本：**v0.1.0**（第一版波形展示 UI，Demo 信号源）。

![SmoothView 主界面](docs/images/smoothview-main.png)

选中通道后直接拖拽波形，实时改变通道偏置并显示读数：

![拖拽通道](docs/images/smoothview-drag-channel.png)

## 已实现功能

- **SDL3 GPU 加速渲染**：优先创建 SDL3 的 `gpu` renderer，失败时回退到平台 GPU 后端（OpenGL / Vulkan / D3D11 / D3D12 / Metal）；不会静默使用软件渲染器。Windows、Linux、macOS 使用同一套 SDL3 代码，不依赖 Direct2D。
- **矢量自绘界面**：扁平化暗色布局，侧栏分区使用整行高亮与细分割线，不使用卡片堆叠；抗锯齿折线、网格、刻度、悬停十字线和读数浮层。
- **波形渲染**：按像素列自适应抽取——平滑信号绘制列均值曲线，剧烈跳变/高频混叠处自动切换为 min/max 包络，避免高采样率下锯齿和假波形。
- **四个演示通道**：25 MSa/s、250 kpts、10 ms 窗口；正弦/方波/三角波/突发信号（含瞬态阻尼振铃）。运行状态下在 6 帧采集环中平滑切换。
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
| `Space` | 暂停 / 继续采集（继续后 Demo 会周期性切换采集帧） |
| `S` | 单次采集（推进一帧并停止） |
| `1`–`4` | 选中 CH1–CH4 |
| `X` / `Y` / `R` | 适配时间轴 / 适配电压轴 / 复位视图 |
| `Esc` | 取消通道选中（同时取消水平拖动后的选中状态） |
| `+` / `-` | 以视图中心缩放时间轴 |

> 平移/缩放存在软限位：X 轴允许一定越界（约 ±50% 捕获时长）以防误操作丢失波形；Y 轴缩放范围为 0.02 V–80 V（跨度），平移范围约 ±40 V。

## 构建

依赖：

- CMake ≥ 3.21，C++20 编译器
- SDL3 ≥ 3.2（开发包）
- SDL3_ttf ≥ 3.2（开发包）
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

需要先安装 SDL3 与 SDL3_ttf 的 CMake 包（例如通过 vcpkg：`vcpkg install sdl3 sdl3-ttf`，或把官方开发包解压到 `CMAKE_PREFIX_PATH` 可找到的位置）。Windows 版本与 Linux 共用全部渲染与交互代码，渲染器仍是 SDL3（`gpu` / D3D11 / D3D12 / OpenGL 回退）。

### 命令行选项

```text
SmoothView [options]
  --width N                 初始窗口宽度（默认 1500）
  --height N                初始窗口高度（默认 940；窗口最小尺寸 1120x720）
  --allow-software          仅当 GPU 渲染器不可用时才允许回退 SDL software renderer
  --paused                  启动时暂停采集
  --screenshot FILE.bmp     渲染 UI、保存 BMP 截图后退出（离屏/自动化用）
  --frames N                --screenshot 前额外渲染的帧数（默认 2）
  --version / --help
```

示例：

```bash
./build/SmoothView
./build/SmoothView --paused --width 1600 --height 1000
SDL_VIDEODRIVER=offscreen ./build/SmoothView --allow-software \
    --screenshot /tmp/smoothview.bmp --frames 2
```

> 说明：`--screenshot` 写出的文件是 SDL 原生保存的 BMP；需要 PNG 时可使用 ImageMagick 等工具转换。

### 硬件协议探针（可选）

如果系统有 `libusb-1.0` 开发包（`pkg-config libusb-1.0`），CMake 会额外构建 `dscope_probe`；它不依赖 SDL，也不属于主程序运行路径。

```bash
# FPGA 位流已加载时可直接采集；未加载时通过 --bitstream 指定厂商位流文件
./build/dscope_probe --rate 1000000 --samples 65536 --vdiv 1000 --offset 512
./build/dscope_probe --bitstream /path/to/DSCopeU2P20.bin \
    --rate 1000000 --samples 65536 --vdiv 1000 --offset 512 --csv capture.csv
```

探针只做以下操作：读取固件/状态/HDL 版本；在 `FPGA_DONE=0` 且提供了位流时执行 FPGA 配置；按默认表配置双通道 DSO；ARM；读取触发头与数据包；解析状态块并打印两个通道的原始值统计、边沿平均周期；可选导出原始 8 位样本 CSV。它**不会写入 EEPROM/NVM 或固件**，当前使用默认前端表与试验性 offset，输出的原始值不能当作已校准电压。构建时可使用 `-DSMOOTHVIEW_BUILD_HARDWARE_PROBE=OFF` 关闭。

本机实测输出示例（CH0 接方波校准端）：

```text
DSCope U2P20 | firmware 2.2 (read 2)
HDL version: 0x0E
ARM ok (setting 372 bytes, BULK_WR value 186)
Trigger header: got=512 check_id=0x55555555
Data packet: got=131584 bytes (expected 131584)
Metadata: pkt=0xA500 vlen=65536 divider=100 trig_ch=0 trig_off=0 stream=1 measure_valid=1 tog=1
Channel 0: raw min=62 max=132 mean=97.19 rms=103.12 transitions=152 edge_period=499.7 samples (~2001.314 Hz)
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

   当前覆盖 16 个编号场景（`build/ui_test_artifacts/00…15`，其中 15 号是悬停）：
   - 初始视图/尺寸/选中状态
   - 直接拖拽 CH4 波形（拖动中与释放后，偏置变化量符合像素换算）
   - 滚轮缩放 X、Shift+滚轮缩放 Y、Ctrl+滚轮同时缩放，锚点保持
   - 空白画布拖动平移、`R` 复位
   - 概览窗口拖动平移、概览左边缘手柄缩放
   - Run 按钮、Single 按钮（单次采集推进一帧并停止）
   - 眼睛图标隐藏通道、点击通道行选中
   - Esc 取消选中
   - FIT Y 按钮、悬停命中通道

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

- 本机已识别 **DSCope U2P20 (`2a0e:0027`)**，固件版本 `2.2`。
- 已通过仓库内独立协议探针 `tools/dscope_probe.cpp` 实机验证：FPGA 位流加载成功（`HW_STATUS 0xB0 → 0xC9`，HDL `0x0E`）、DSL ARM 成功、512 字节触发位置包与数据包读取成功、状态块解析成功。
- 把一路通道接到示波器自带方波校准端后，**CH0** 采集到约 **2 kHz、占空比约 50%、约 2.9 Vpp** 的稳定方波（1 MSa/s、65536 点、1 V/div、未加载 EEPROM 校准的试验配置）；探针程序测得边沿平均周期 499.7 个采样点（约 2001 Hz）。CH1 为常数，说明校准信号接在 CH0。
- v0.1.0 的界面运行在内置 Demo 信号源上；硬件采集尚未接入 UI。原因是当前未校准配置下 raw 零点与状态块 `hw_offset` 的映射还未对齐（详见协议笔记第 7.1 节），需要接入 EEPROM 校准/零点校准后再把硬件波形显示为可信的电压值。
- 仓库不包含任何厂商 `.bin` / `.fw` 二进制文件；实机测试时位流文件取自本机参考工程目录，不随仓库分发。
- 详细实测记录见 [`docs/dsview-oscilloscope-protocol.md`](docs/dsview-oscilloscope-protocol.md) 第 7.1 节。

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
│   └── waveform/Waveform.hpp             # Capture / Channel / Viewport / 测量与抽取声明
├── src/
│   ├── main.cpp                          # 参数解析、SDL 初始化、窗口/后端创建
│   ├── app/
│   │   ├── App.hpp / App.cpp             # 界面状态机、布局、绘制、输入处理
│   │   └── Theme.hpp                     # 调色板
│   ├── hardware/
│   │   └── DscopeProtocol.cpp            # 协议解析实现（不依赖 libusb，可单测）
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

- 真实 DSCope U2P20 的 USB 采集链路已通过独立探针打通（FPGA 配置、ARM、采集、状态块、找到 CH0 上的 2 kHz 方波校准信号），但尚未接入 UI；下一步接入 EEPROM 校准/零点校准后把硬件采集源接到波形界面。
- 仅支持 Demo 数据；CSV / 原生捕获文件导入导出未实现。
- 触发系统、探头倍率、逐通道独立 V/div、校准、通道标签编辑、注释/光标测量尚未实现。
- 当前测量只针对选中通道的可见窗口；频率估算对纯噪声/强瞬态信号可能给出无意义值（后续加入置信度与测量有效性判断）。
- 界面文字为英文技术标签；中文 UI 与本地化在后续版本考虑。

## 版本管理约定

- 分支：`main`。
- 每个可运行阶段提交一次；提交信息使用 `type(scope): summary`（如 `feat(ui): ...`、`docs(protocol): ...`、`test(ui): ...`）。
- `.deps/`、`build/`、截图 BMP、测试产物均在 `.gitignore` 中，不进入版本库。
