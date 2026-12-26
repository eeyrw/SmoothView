# SmoothView

新一代示波器波形显示 UI：基于 **SDL3** 的显卡加速渲染，抛弃传统旋钮面板思维，直接用鼠标在波形画布上缩放、平移、选中并拖拽通道。**只显示真实 DSCope U2P20 采集数据，不包含模拟信号源。**

当前版本：**v0.7.19**（智能时基缩放提速：80 ms 防抖、缩放防抖期间暂停旧配置采集、缩小只捕获可见窗口 / 放大保留 2× 上下文、在途帧结束后立即切换新时基；标准示波器 peak-detect 包络：物理像素列实心 min/max 竖条 + 分段树缓存、Auto 硬件周期纳秒→秒单位修正、FFT DC dBV 修正、CLI 采样深度校验、probe CTR0 兼容、触发/状态机审计修复：Auto CH1 触发映射、隐藏通道 AUTO LVL、单双通道偏置保持、缩放后触发位置拖拽、Reset 取消智能时基、Single 强制新帧、触发 holdoff 10 ns tick 修正与配置增量下发提速、DSView 式连续闭环 AUTO 状态机与硬件测量块解析、重复采集配置缓存提速与 DSView 兼容初始化、超量程警示带按实际 ADC 边界延伸与一键升量程、硬件输入量程与显示网格语义分离、AUTO RANGE 自动所选挡位保持稳定、标尺单位集中在通道标题、多通道同时测量显示、触发电平一键拟合信号与视野外提示、自动量程同步计算触发值、通道卡片内 V/div 挡位步进与 AUTO RANGE、智能时基保留 Y/标尺、长记录窗口保护与慢速时基修复、网格 /div 标注与粗细网格对齐、智能时基保留概览上下文、逐通道独立电压标尺、AC 耦合建立时间修复与纵向重配、单通道 2 Mpts/200 MSa/s、更高刷新率采集、FFTW3 加速 FFT、频谱显示增强、更大字号 UI、应用菜单安装与 DEB/TGZ 打包）。

![SmoothView 真实硬件采集](docs/images/smoothview-dscope.png)

> 上图来自本机 DSCope U2P20：CH0 接示波器自带 1 kHz 方波校准端，CH1 悬空；默认 25 MSa/s、262144 点/通道（10.49 ms 窗口）、1 V/div、自动垂直适配。界面实时测量为 Vpp ≈ 3.02 V、频率 1.00 kHz、均值 ≈ +1.41 V，状态栏显示后台实时采集（约 62 FPS）。

## 已实现功能

- **只采真实硬件**：默认且唯一的数据源是 DSCope U2P20（`2a0e:0027`）USB 示波器；没有 Demo 信号、没有模拟数据回退。设备打开失败或首帧采集失败时打印原因并退出，不显示伪造波形。
- **SDL3 GPU 加速渲染**：优先创建 SDL3 的 `gpu` renderer，失败时回退到平台 GPU 后端（OpenGL / Vulkan / D3D11 / D3D12 / Metal）；不会静默使用软件渲染器。Windows、Linux、macOS 共用同一套 SDL3 代码，不依赖 Direct2D。
- **扁平矢量界面**：侧栏分区使用整行高亮与细分割线，不堆叠卡片；按钮/选择芯片统一为实心色块（无彩色描边 + 半透明填充），悬停只改变实心块明度；抗锯齿折线、网格、刻度、悬停十字线、读数浮层与偏置气泡。
- **高分辨率真实 DSCope 采集**：
  - 打开设备、校验固件（major=2）与 HDL（`0x0E`）；`FPGA_DONE=0` 时自动加载仓库自带的 `firmware/DSCopeU2P20.bin`（也支持 `--bitstream PATH` 覆盖），重新插拔后无需手工指定位流；
  - 只读 EEPROM 前端校准表（8 个档位的 `preoff`、`vpos_trans`、`vgain`），读取失败回退默认表；不写 EEPROM/固件；
  - 每次采集可独立配置**采样率**（双通道最高 100 MHz、单通道最高 200 MHz）、**记录深度**（双通道最高 1 Mpts/通道，单通道最高 2 Mpts）、**逐通道 V/div**（10/20/50/100/200/500/1000/2000 mV/div）与**逐通道硬件 offset 代码**（10–245，128 为零点中心）；
  - 双通道 DSO 配置、ARM、512 字节触发位置包与数据包读取、状态块解析；
  - 按 `(hw_offset - raw) * vdiv * 10 / (ref_max-ref_min) / 1000` 换算 CH0/CH1 电压；
  - 配置缓存分层：请求完全相同时只做 STOP→ARM→重发触发位置/Vdiv/offset；仅 V/div、offset、采样率或触发参数变化且模拟拓扑不变时只下发变更的 DSO 命令，不重复 sync/CTR0/COMB/耦合、不重复等待 AC 建立（实机改 V/div+offset+电平约 67–71 ms/帧，切到 AC 才等 150 ms）；
  - 采集在**后台线程**执行（默认 25 MSa/s × 262144 点约 200–320 ms、不阻塞 UI）；`Run` 连续背靠背采集（结果应用后立即发起下一帧，去掉了 700 ms 人为间隔），`Single` 采一帧后停止；拖拽期间到达的结果等手势结束后再应用，避免波形跳变；
  - **单通道 2 Mpts 模式**：顶栏 `ACQ` 选择 `2CH / CH0 / CH1`（或 CLI `--channels 2|ch0|ch1`）。单通道时硬件切换到对应前端路径，使用完整 2 Mpts 记录内存，采样率最高 **200 MSa/s**（双通道为 1 Mpts/通道、最高 100 MSa/s）；`CH0`/`CH1` 前端独立配置与自动量程、智能时基都按当前模式重算。正常采集保持 `COMB_ADDR+6 = 0x03`（`0x0D/0x0E` 仅用于校准，误用会让 200 MSa/s 出现奇偶采样点交错锯齿）。
  - 采集失败保留最后一帧，顶部显示 `HW ERROR`，状态栏显示错误文本并停止自动采集，可按 `Run`/`Single` 重试。
- **缩放自适应采样率（智能时基）**：
  - 默认仍是 25 MSa/s × 262144 点，不把 100 MSa/s 写死成默认；
  - 滚轮/键盘缩放时间轴或拖动概览窗口边缘改变时间跨度后，等待约 80 ms 让手势停稳，再按当前可见窗口长度自动重配硬件：在当前模式记录内存（双通道 1 Mpts/通道、单通道 2 Mpts）内选择可行的最高采样率；
  - 放大时采样率逐级升高（双通道从默认 10.49 ms 窗口放大到约 9 ms 即升到 100 MSa/s；单通道最高 200 MSa/s），到达当前模式上限后继续使用最高采样率；缩小时保持当前较高采样率直到记录长度放不进当前模式内存才降低采样率；缩放不再只是拉伸旧采样点；
  - 放大时在可见窗口之外保留约 2× 窗口的上下文数据（受当前模式记录内存上限约束），重采后视图仍显示原来的可见跨度，并保留用户当前的 Y 缩放/平移、通道偏置与右侧标尺，不会重置；概览条中的窗口保持小于全捕获，可正常拖动平移；缩小时只捕获当前可见跨度（不再附加 2× 上下文），避免长窗口白白拉长硬件记录与 USB 传输时间；
  - 缩放防抖等待期间暂停发起旧配置的连续采集，避免旧的长记录占用采集线程；已有在途帧结束后立即应用新时基（不再额外每 50 ms 轮询），长窗口下减少一次完整的旧帧等待；单次长记录采集本身仍受硬件 240–305 ms 的完整快照时间限制；
  - 单次快照窗口上限约 120 ms（U2P20 单缓冲完整采集上限约 130–140 ms）；继续拉长时间窗会停在安全上限，避免低速超长记录返回流式残包或空包 `vlen=0`；
  - 时间跨度过大或过小时仍受到硬件 10 kHz–100 MHz（双通道）/ 200 MHz（单通道）采样率与 1/2 Mpts 记录内存约束。
- **AUTO 闭环硬件量程（`AUTO` 按钮 / 键 `A`）**：
  - 连续闭环状态机（借鉴并改进了 DSView `DsoSignal::auto_set()`）：每应用一帧新采集只推进一步，而不是一次性按旧帧跳到底；硬件周期统一换算为秒后再与视图/格宽比较（修复了之前把纳秒周期当秒导致 Auto 误判周期过短、采样点数反复变化的问题）。水平方向按约 2.5–6.7 个周期（周期落在 1.5–4 个水平格内）逐帧放大/缩小时间窗，并在记录内存内选可行最高采样率（例如双通道 2 kHz 方波从 10.5 ms/20 周期逐步收敛到约 2.05 ms/4 周期、100 MSa/s、204.8 kpts；1 kHz 方波约 5.24 ms/5.2 周期、100 MSa/s、524.3 kpts）；单通道最高 200 MSa/s；
  - 垂直方向每帧最多移动一档 V/div：解析硬件状态块的原始 ADC 最小/最大值、周期计数与电平有效位，遇到真实削顶/接近满度（raw≤0x20 或 ≥0xE0）时升档；为每个使能硬件通道选最灵敏且不削顶的 V/div（保留约 1 格余量），并用硬件 offset 把信号中点移到 ADC 中央；
  - 触发电平每步按参考通道中点更新；AUTO 开始和结束都把触发源切到 `AUTO`，并把自动触发通道写入硬件触发源命令高半字节（对齐 DSView `SR_CONF_TRIGGER_CHANNEL`）；
  - 约 10 s 超时保护；手动改挡位/耦合/触发/缩放/拖拽、暂停或单次采集会立即取消 Auto，过期在途帧不会覆盖用户操作；稳定的 AUTO 选定挡位保持（30% 利用率迟滞与上次 AUTO 记忆，手动改挡位后清除），避免自然噪声在 20 mV/div 与 10 mV/div 间反复跳档；
  - 新采集完成后自动适配 X/Y 视图；状态栏与顶部状态显示 `AUTO` 收敛中；过期的在途采集不会覆盖新的时基设置。
- **硬件触发**：
  - 侧栏 `TRIGGER` 面板：源 `AUTO / CH0 / CH1 / C0&C1 / C0|C1`、边沿 `RISE / FALL`、触发电平 `- / +`（0.1 V 步进）、HOLDOFF（100 µs 步进，按 10 ns tick 写入硬件）与 NOISE 余量；
  - 画布上虚线触发电平可直接上下拖动，顶部三角标记可左右拖动触发位置（1–99%）；释放后自动重采；
  - 触发源、斜率、电平、位置、余量、holdoff 均下发到 DSCope 硬件（holdoff 按硬件 10 ns tick 换算，界面以真实时间显示）；实机已验证 AUTO、CH0 上升/下降沿以及 10%–90% 触发位置对齐；
  - 当触发源为 CH0/CH1/组合且没有信号跨过触发电平时，不会报 `HW ERROR`：硬件会返回 `trigger.status bit0=0`、`pkt_id=0xA500`、`vlen=0` 的空状态包，SmoothView 将其识别为可重试的 `CaptureFailure::TriggerTimeout`，保留最后一帧、顶部显示 `WAITING`、状态栏提示检查信号/触发源/电平，并在后台持续重试；信号出现后自动恢复采集，停止时清除等待状态，切换配置后也不会被旧请求的超时结果卡住；
  - 触发源与通道使能在 UI 和硬件后端两层校验；单通道模式下引用已禁用通道的触发源会禁用/自动回落为 `AUTO`（与 DSView 行为一致），后端直接拒绝非法组合，避免误当成“无触发”无限等待。
- **AC/DC 耦合**：每个通道行右下角 `DC / AC` 实心芯片，可逐通道切换并立即重采；AC 命令清除耦合位 bit 8。切换耦合后仅自动重配纵向视图（保留时间缩放），使 AC 波形围绕其 0 V 参考线居中显示。DSCope 自带校准方波是 **0–3 V 单极性信号**：DC 耦合时 0 V 参考线在方波低电平（下方）是正常的，中间约为 +1.5 V；切换 AC 后硬件隔直，SmoothView 为 AC 耦合前端留出约 150 ms 建立时间，实机 CH0 方波变为约 ±1.5 V、均值约 0 V，0 V 线位于方波中间。
- **FFT 频谱与加速**：`FFT / TIME` 按钮或键 `F` 切换；对选中通道当前可见时间窗做单边窗函数 FFT，优先使用 **FFTW3 float** 加速（本机实测 262144 点约 0.8 ms、100 万点约 4.6 ms 执行；无 FFTW3 时自动回退内置 radix-2 实现）；
  - 使用可见窗口内尽可能多的样本（FFTW3 下选择最大 5-smooth 长度，最高支持 2,097,152 点），不再在高采样率下只取前 262144 点；高采样率下分辨率显著提高；
  - 窗函数可选 `Hann / Hamming / Blackman / Rect`（FFT 图内右上角窗芯片或键 `W`）；`AVG` 芯片或键 `V` 开启实时功率平均（指数权重 0.25），抑制噪声底；
  - 显示 dBV(RMS)、抛物线插值主峰、最强 3 个次峰/谐波标记（频率标签 + 虚线）、中位噪声底；测量面板为 `PEAK FREQ / PEAK LEVEL / RESOLUTION / WINDOW`；
  - FFT 模式有独立的频率/幅值视图，滚轮缩放频率、`Shift`+滚轮缩放 dB、拖拽平移，`FIT X/Y`、`RESET`、双击复位作用于 FFT 视图；
  - 网上对比主流 FFT 加速库（FFTW、PFFFT、PocketFFT、KISS FFT 等）后，本机是 x86 且已安装 FFTW3，选择 FFTW3 float；PFFFT 在 ARM/单精度小尺寸上很强但未安装，PocketFFT/KISS 在 1D 大尺寸上更慢。
- **UI 可读性**：整体小字号上调约 15–20%（状态栏、侧栏标签、通道副标题、坐标刻度、提示文字、按钮与选择芯片），同时缩短过长提示与通道副标题，避免字号变大后的拥挤。
- **通道间数学运算**：`MATH` 行提供 `OFF / A+B / A-B / A*B / A/B`（A=CH0、B=CH1）；结果追加为紫色 `MATH` 通道，显示/隐藏与拖动偏置跨采集保留；除法对近零分母保护并限幅到 ±10 V。
- **连续坐标轴缩放与逐通道电压标尺**：滚轮、Shift+滚轮、Ctrl+滚轮，或把鼠标移到 X/Y 轴刻度区直接滚动；均以鼠标位置为锚点。时间视图右侧按可见通道显示独立彩色电压标尺与 0 V 参考线；标尺单位（`V / mV / µV`）集中写在顶部通道标题中（例如 `CH0 · mV`），刻度只显示纯数字；标尺读数已扣除该通道显示偏置，直接对应信号真实电压。顶部 `X .../div (major)` 与 `VIEW Y .../div (major)` 表示**显示网格**的粗网格步长；细网格为其 1/4 或 1/5。通道卡片中的 `INPUT ±… V` 是**硬件 ADC 输入量程**（原 10–2000 mV/div 增益档位，对应 ±50 mV–±10 V），不是显示网格缩放。当硬件原始 ADC 码超出 DSView 参考窗口 `[ref_min=10, ref_max=245]` 时，波形框顶部/底部显示红色半透明超量程警示带；警示带会按当前显示视图动态延伸到实际 ADC 量程边界（raw 10/245 对应的电压位置，即削顶区域边界），而不是固定窄条。通道卡片显示 `CLIP`，点击警示文字可直接增大超量程通道的输入量程。拖动某个通道的波形或它的标尺只改变该通道偏置并同步更新该通道标尺；拖动画布平移 X/Y 时所有通道标尺一起变化。
- **直接操作波形**：
  - 在波形或右侧对应通道标尺上按下并拖动：选中该通道并实时纵向移动（指针变为上下调整样式，显示偏置气泡），该通道的标尺与 0 V 线同步跟随，其他通道不受影响。
  - 在空白画布上拖动：同时平移 X/Y 视图，所有通道标尺同步移动。
  - 双击空白画布 / `R`：复位视图。
  - 悬停任意通道：显示十字线、该采样点在各自标尺下的通道真实电压读数浮层与标记点。
- **概览导航条**：显示全捕获波形；拖动高亮窗口平移时间窗，拖动左右方形手柄调整 X 轴范围。
- **波形渲染**：按像素列自适应抽取——稀疏时逐点折线；密集时每列输出**连续列均值折线**，并在剧烈跳变/高频处叠加**独立的垂直 min/max 线段**（按端点对批量绘制、列宽重叠，不再把各列 min/max 点串成一个跨列折线/多边形，避免斜连线、回折和看似缺段；平滑正弦仍保持细线不被撑粗）。
- **实时测量**：对所有使能通道同时计算并分区显示 Vpp、RMS、频率（带迟滞的上升沿平均周期）、均值；多通道时每个通道独立一块，测量区高度随可见通道数量自适应；显示偏置变化不会污染信号测量值。
- **传输控制**：`Pause / Run`、`Single`、`AUTO`、`FFT/TIME`、`FIT X`、`FIT Y`、`RESET`，以及键盘快捷键。
- **窗口与 HiDPI**：可调整窗口大小；文本纹理按设备像素比生成以保持清晰。

## 交互速查

| 操作 | 效果 |
|---|---|
| 在画布上滚动滚轮 | 以鼠标位置为锚点缩放时间轴（X）；停稳约 80 ms 后自动重配采样率/深度 |
| `Shift` + 滚轮 | 以鼠标位置为锚点缩放电压轴（Y） |
| `Ctrl` / `Cmd` + 滚轮 | 同时缩放 X、Y 轴 |
| 在右侧 Y 轴刻度区滚动 | 缩放 Y 轴（以鼠标高度为锚点） |
| 在底部 X 轴刻度区滚动 | 缩放 X 轴（以鼠标横坐标为锚点） |
| 在空白画布上左键拖动 | 同时平移时间轴与电压轴（波形与所有通道标尺同步移动） |
| 在波形轨迹上左键拖动 | 选中该通道并上下移动，对应通道标尺同步更新 |
| 在右侧某个通道的标尺上左键拖动 | 只移动该通道，并更新该通道标尺与 0 V 线 |
| 双击画布空白处 / `R` | 复位到默认视图 |
| 点击通道卡片中的 `-` / `+`（`INPUT ±… V` 两侧） | 手工切换该通道的硬件输入量程（`±50 mV`–`±10 V`），不影响另一通道；这是 ADC 前端增益/防削顶窗口 |
| 点击通道区右上角 `AUTO RANGE` / 画布 `AUTO` / 按 `A` | 连续闭环硬件自动量程：每帧一步调整约 2.5–6.7 周期时间窗与可行最高采样率、逐通道 V/div 和 offset，动态更新参考通道触发电平并切到 `AUTO` 触发；约 10 s 超时。完成前重复点击忽略；手动操作/暂停立即取消；AUTO 选定挡位保持（含 30% 利用率迟滞），避免自然噪声等小信号在 20 mV/div 与 10 mV/div 间反复跳档 |
| 拖动概览条内的高亮窗口 | 平移可见时间窗 |
| 拖动概览窗口左右边缘 | 调整可见时间窗的起点 / 终点 |
| 点击通道行 | 选中/高亮通道；测量面板始终同时显示所有使能通道的指标 |
| 点击通道左侧眼睛图标 | 显示 / 隐藏该通道 |
| 点击顶栏 `ACQ` 的 `2CH / CH0 / CH1` | 切换双通道 / 单通道 2 Mpts 模式并重采 |
| 点击通道行 `DC / AC` | 切换硬件耦合并重采 |
| 点击 `MATH` 行 `OFF/A+B/A-B/A*B/A/B` | 增加/切换/关闭通道间数学通道 |
| 点击 `TRIGGER` 源/斜率/电平/HOLDOFF/NOISE 芯片 | 修改触发设置并重采 |
| 拖动画布上的触发电平虚线 / 顶部位置三角 | 直接调整触发电平 / 触发位置，释放后重采 |
| 点击 `TRIGGER` 右侧 `AUTO LVL` 或画布边缘的 `CLICK TO FIT SIGNAL` 提示条 | 把触发电平设为当前触发通道可见信号的 50% 中点，立即让触发线回到信号上并重采 |
| 点击 `FFT` / 按 `F` | 切换时间视图与 FFT 频谱视图 |
| FFT 图内 `HANN/HAMM/BLACK/RECT` 芯片或 `W` | 循环切换 FFT 窗函数 |
| FFT 图内 `AVG` 芯片或 `V` | 开关 FFT 实时功率平均 |
| `Space` | 暂停 / 继续后台实时采集 |
| `S` | 单次采集（重新采集一帧并停止） |
| `1`–`4` | 选中通道（DSCope 为 CH0/CH1，开启 MATH 后为 3 路） |
| `X` / `Y` / `R` | 适配时间轴 / 适配电压轴 / 复位视图 |
| `Esc` | 取消通道选中 |
| `+` / `-` | 以视图中心缩放时间轴 |

> 平移/缩放存在软限位：X 轴允许约 ±50% 捕获时长的越界；Y 轴缩放跨度为 0.02 V–80 V，平移范围约 ±40 V。时间轴缩放会在手势停稳后自动重配硬件采样率/深度（最多 100 MSa/s、1 Mpts/通道，单次快照窗口上限约 120 ms）；纵向 V/div 自动量程与约 2.5–6.7 周期时间窗口由闭环 `AUTO` 状态机逐帧设置。

## 构建

依赖：

- CMake ≥ 3.21，C++20 编译器
- SDL3 ≥ 3.2（开发包）
- SDL3_ttf ≥ 3.2（开发包）
- **libusb-1.0**（开发包 + `pkg-config libusb-1.0`）：真实 DSCope 采集源必需；未找到时程序仍可编译，但运行时没有可用采集源并直接报错退出
- **FFTW3 float（可选，推荐）**（开发包 `libfftw3-dev` + `pkg-config fftw3f`）：提供 FFT 加速；未找到时自动回退内置 radix-2 FFT，不影响功能
- Linux 系统字体：默认按 `Lato` + `DejaVu Sans Mono` 查找；可通过 `SMOOTHVIEW_FONT_SANS`、`SMOOTHVIEW_FONT_MONO` 指向任意 TrueType 字体

### Linux

```bash
# 发行版示例（Debian/Ubuntu）：libsdl3-dev libsdl3-ttf-dev libusb-1.0-0-dev libfftw3-dev
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/SmoothView
```

当前开发机没有系统级 SDL3/SDL3_ttf 开发包，因此仓库支持一个本地开发前缀 `.deps/usr`（已被 `.gitignore` 忽略）：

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

SDL3/SDL3_ttf 通过 CMake 包查找（例如 vcpkg：`vcpkg install sdl3 sdl3-ttf`）。渲染与交互代码与 Linux 共用 SDL3（`gpu` / D3D11 / D3D12 / OpenGL 回退）。**Windows 下真实 DSCope 采集源当前需要额外提供 `libusb-1.0` 的 pkg-config 包**（`pkg-config libusb-1.0`）；未启用硬件源时程序没有模拟数据源可用，会直接报错退出，需先完成 libusb 接入。

### 命令行选项

```text
SmoothView [options]
  --width N                 初始窗口宽度（默认 1500）
  --height N                初始窗口高度（默认 940；窗口最小尺寸 1120x720）
  --allow-software          仅当 GPU 渲染器不可用时才允许回退 SDL software renderer
  --paused                  先采集并显示首帧，随后保持暂停
  --source dscope           采集源（仅支持真实 DSCope 硬件；默认即 dscope）
  --channels 2|ch0|ch1      采集模式（默认 2；ch0/ch1 为单通道 2 Mpts 模式）
  --bitstream PATH          可选：覆盖内置的 firmware/DSCopeU2P20.bin FPGA 位流
  --rate HZ                 每通道采样率（默认 25000000；10 kHz–100 MHz，单通道最高 200 MHz）
  --samples N               每通道采样点数（默认 262144；1024 的倍数，最大 2 Mpts）
  --vdiv MV                 默认垂直档位 mV/div（10/20/50/100/200/500/1000/2000，默认 1000）
  --offset N                默认前端 offset 代码 0–255（默认 128）
  --screenshot FILE.bmp     渲染 UI、保存 BMP 截图后退出（离屏/自动化用）
  --frames N                --screenshot 前额外渲染的帧数（默认 2）
  --screenshot-delay-ms N   按正常帧率运行 N ms 后再截图（无头验证实时采集）
  --no-dialog               不显示设备未连接的图形错误对话框（脚本/CI 用）
  --version / --help
```

示例：

```bash
# 直接启动真实硬件采集（FPGA 位流已配置时）
./build/SmoothView

# 默认会自动使用仓库内 firmware/DSCopeU2P20.bin；仅在需要覆盖位流时传 --bitstream
./build/SmoothView --bitstream /path/to/DSCopeU2P20.bin

# 先采一帧显示后暂停；显式指定采样率/深度/档位
./build/SmoothView --paused --rate 25000000 --samples 262144 --vdiv 1000

# 单通道 2 Mpts / 200 MSa/s 模式（CH0）
./build/SmoothView --channels ch0 --rate 200000000 --samples 1999872

# 无头实时验证（1.8 秒后截图；docs/images/smoothview-dscope.png 由此生成）
SDL_VIDEODRIVER=offscreen ./build/SmoothView --allow-software \
    --screenshot /tmp/smoothview_hw.bmp --screenshot-delay-ms 1800
```

> `--screenshot` 写出的文件是 SDL 原生保存的 BMP；需要 PNG 时可用 ImageMagick 等工具转换。

### 安装到应用菜单与打包

**用户级安装（推荐，无需 root）**：安装到 `~/.local`，包含程序、内置 FPGA 位流、SDL3_ttf 运行库、图标和 `.desktop` 菜单项。

```bash
./scripts/install-local.sh
# 或者手动执行：
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cmake --install build --prefix "$HOME/.local"
```

安装后在应用菜单搜索 **SmoothView** 即可看到（如果菜单未立即刷新，执行 `update-desktop-database "$HOME/.local/share/applications"` 或重新登录桌面）。桌面入口使用绝对 `Exec` 路径，不依赖 `~/.local/bin` 是否在 `PATH` 中。

**系统级安装**：

```bash
sudo cmake --install build --prefix /usr/local
```

**生成 DEB / TGZ 安装包**：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
cpack --config build/CPackConfig.cmake -G DEB
cpack --config build/CPackConfig.cmake -G TGZ
# 产物在 build/dist/：
#   smoothview_<version>_amd64.deb
#   smoothview-<version>-linux-x86_64.tar.gz
sudo apt install ./build/dist/smoothview_*.deb
```

DEB 包依赖系统提供 `libusb-1.0-0`、`libfftw3-single3`、`libsdl3-0`；构建机使用 `.deps` 时会把 `libSDL3_ttf.so.0` 一起打包到 `/usr/lib`（安装 RPATH 为 `$ORIGIN/../lib`），不再依赖源码目录。

硬件运行说明：

- 启动时在创建窗口前完成设备打开与首帧采集；失败时打印原因并直接退出，绝不回退到模拟信号。从应用菜单启动且示波器未连接/被占用时，会显示带 `Retry / Quit` 的图形错误对话框（等待插上设备后重试），不会显示空白窗口或卡在启动器；终端/脚本可用 `--no-dialog` 或 `SMOOTHVIEW_NO_DIALOG=1` 关闭对话框。桌面菜单项关闭 `StartupNotify`，避免未连接设备时桌面启动器一直转圈。
- 重新插拔设备后 FPGA 位流会丢失，`SmoothView` 会自动加载内置的 `firmware/DSCopeU2P20.bin`（搜索顺序：`--bitstream` 参数、`SMOOTHVIEW_BITSTREAM` 环境变量、可执行文件/安装前缀旁、当前目录、构建期仓库路径）；支持 `cmake --install` 将位流安装到 `share/smoothview/firmware/`。
- `--paused` 只影响首帧之后是否自动继续采集，不会跳过首帧。
- 运行中采集失败会保留最后一帧，顶部显示 `HW ERROR`，状态栏显示错误文本并停止自动采集；可按 `Run` / `Single` 重试。
- 采集初始化对齐 DSView：打开已配置 FPGA 的设备时先清 `CTR0` 再读 HDL 版本，避免从 DSView 切换回来后读到错误版本号；重复采集使用配置缓存轻量路径（STOP → ARM → 重发触发位置/Vdiv/offset → START），参数微调走增量 DSO 命令更新，AC 耦合仅在实际切换时等待建立；本机默认双通道 25 MSa/s × 262144 点稳态约 70 ms/帧（首帧含完整配置约 220–240 ms）。
- 使用 EEPROM 前端表（若读取失败则用默认表）；**自动零点/细增益校准状态机尚未移植**，绝对电压精度仍属实验性质。
- 长时间记录（约超过 0.14 s，例如低速采样率下的大点数）硬件会在 roll 窗口内返回部分数据并置位状态块 bit31；当前单帧采集按实际样本数显示，完整 roll 连续流拼接尚未实现。
- 默认 25 MSa/s、262144 点/通道（10.49 ms 窗口）在 1 kHz 方波上每个周期约 25000 点，满屏约 243 点/像素；放大时间轴后会智能提升到最高 100 MSa/s（双通道）或 200 MSa/s（单通道）；闭环 `AUTO` 在 1 kHz 方波上逐帧收敛到 100 MSa/s、约 524 kpts、5.24 ms。

### 硬件协议探针（可选）

如果检测到 `libusb-1.0`，CMake 会额外构建 `dscope_probe`（`-DSMOOTHVIEW_BUILD_HARDWARE_PROBE=OFF` 可关闭）。它不依赖 SDL，按**默认前端表**配置设备，用于协议诊断、原始值统计和 CSV 导出：

```bash
./build/dscope_probe --rate 1000000 --samples 65536 --vdiv 1000 --offset 128
./build/dscope_probe --rate 1000000 --samples 65536 --vdiv 1000 --offset 128 --csv capture.csv
```

探针流程：读取固件/状态/HDL → 必要时加载 FPGA 位流 → 配置双通道 DSO → ARM → 读取触发头/数据包 → 解析状态块 → 打印 raw min/max/mean/rms、边沿间隔与方波频率估计；不写 EEPROM/NVM 或固件。

本机实测输出示例（CH0 接方波校准端，1 kHz）：

```text
DSCope U2P20 | firmware 2.2 (read 2)
HDL version: 0x0E
ARM ok (setting 372 bytes, BULK_WR value 186)
Trigger header: got=512 check_id=0x55555555
Data packet: got=131584 bytes (expected 131584)
Metadata: pkt=0xA500 vlen=65536 divider=100 trig_ch=0 trig_off=0 stream=1 measure_valid=1 tog=1
Channel 0: raw min=62 max=133 mean=97.70 rms=103.55 transitions=150 edge_spacing=499.7 samples (~1000.554 Hz square)
Channel 1: raw min=135 max=137 mean=136.10 rms=136.10 transitions=0
```

## 测试

```bash
ctest --test-dir build --output-on-failure
```

1. **`smoothview_tests`**：核心单元测试（不依赖硬件/SDL）
   - 视口坐标映射、几何辅助
   - 波形抽取（高密度 min/max、低密度逐点、命中垂直区间；上升沿包络点连续性）
   - 测量（Vpp、RMS、均值、频率；偏置不影响测量）
   - 数学通道（加减乘除、近零保护、限幅、OFF）
   - FFT 频谱（Hann/Hamming 等窗函数、bin 对齐与非 bin 对齐峰值插值、dBV、分辨率、峰值列表、功率平均、最短窗口补零、非 2 次幂窗口）
   - 触发与耦合命令编码（触发源/斜率/电平码/位置/余量/holdoff、AC/DC、单通道 0x1600/0x1A00 路径、comb 补偿、每通道 V/div/offset）
   - DSCope 协议：结构体大小、采样分频、VGA 表、offset 命令编码（`offset_max=255`）、双通道/单通道状态块解析（包 ID 校验、截断/错误包拒绝）

2. **`smoothview_ui_tests`**：无头 UI 交互回归，不弹任何窗口
   - 使用 SDL 官方无头测试思路：`dummy` 视频驱动 + 隐藏窗口 + 软件渲染器（测试环境专用）。
   - 在帧边界通过 `SDL_PushEvent` 注入鼠标/滚轮/键盘事件，走与真实运行相同的 `SDL_PollEvent → handleEvent` 路径；修饰键状态由 `KEY_DOWN/KEY_UP` 自行维护，不依赖 `SDL_GetModState()`。
   - 测试专用合成源 `tests/DemoTestSource.*` 与 `FakeExternalSource` **只编译进测试可执行文件**，不进入 `SmoothView` 产品；所有交互都经过真实的外部 `CaptureSource` 注入与后台采集线程路径。
   - 61 个编号场景（`build/ui_test_artifacts/00…60`）：拖拽通道（拖动中/释放后）、X/Y/双轴缩放锚点、画布平移与复位、逐通道标尺拖动与画布平移时双标尺同步、AC 耦合纵向重配以 0 V 为中线、概览拖动与边缘缩放、Run/Single 按钮、通道显隐/选中、Esc、FIT Y、悬停命中、外部采集源 Single/Run 后台采集，以及数学通道、耦合与触发控件、触发电平/位置拖拽、触发电平步进按钮、FFT 频谱与频率缩放、闭环硬件 AUTO 量程（含逐帧中间步骤、硬件 raw 超量程反馈、手动取消）、缩放后的智能时基重采（1 MSa/s → 100 MSa/s）与重采后概览窗口拖动、单通道 200 MSa/s/2 Mpts 模式切换、单通道 CH1 耦合芯片、单通道触发源自动回落、无触发事件的 WAITING 重试状态、超时后重试恢复、等待中停止清除状态、切回 AUTO 后旧超时结果失效、通道卡片 V/div 手动步进与 CH1 独立挡位、通道区 AUTO RANGE 挡位更新、长窗口 120 ms 快照上限保护（缩小仅抓可见窗口、按方向单调调整采样率）、智能时基重采保留 Y 缩放/通道偏置/标尺、视野外触发提示点击拟合信号、TRIGGER `AUTO LVL` 按钮、AUTO RANGE 自动触发值、多通道同时测量显示、AUTO RANGE 重复点击稳定性（含自然噪声 20→10 mV/div 回归）、输入超量程警示带/CLIP 标记/点击升量程、连续背靠背采集刷新、FFT 窗函数/平均选项、隐藏通道触发 AUTO LVL、单通道切换保留 CH1 显示偏置、CH1 自动/手动 AUTO 触发通道、Reset 取消未执行智能时基重采、缩放后触发位置拖拽、连续采集中 Single 强制新帧。

## DSCope U2P20 实机状态

- 设备：`2a0e:0027`，固件 `2.2`；FPGA 位流 `DSCopeU2P20.bin`，加载后 HDL `0x0E`。
- 已完成并接入 UI：USB 控制、FPGA 位流按需加载、EEPROM 前端表读取、双通道/单通道 DSO 配置、动态采样率/深度、逐通道 V/div/OFFSET、AC/DC 耦合、硬件触发（源/斜率/电平/位置/余量/holdoff）、单通道 COMB 组合路径、ARM、触发位置包、数据包读取、状态块解析、电压换算、后台连续采集与错误处理。
- 实机验证结果（2026-12-24）：
  - CH0 接自带 1 kHz 方波校准端（约 0–2.94 V）：默认 25 MSa/s × 262144 点显示稳定完整方波；放大 4 档滚轮后智能时基自动重采为 100 MSa/s × 1,000,000 点（受 1 Mpts 内存上限约束，捕获 10 ms、视图保持约 5.74 ms，概览窗口约 57% 宽可拖动）；闭环 AUTO 收敛到 100 MSa/s、约 524 kpts、5.24 ms、CH0 500 mV/div + offset 197，界面 Vpp ≈ 2.96 V、频率 1.00 kHz；
  - AC 耦合：CH0 方波均值由约 +1.45 V 降到约 +0.05 V，波形约 ±1.49 V 围绕 0 V；
  - 硬件触发：CH0 上升沿 1.5 V，在 50 MSa/s × 400384 点下触发沿精确落在 50%（误差 0 点）；1 MSa/s 下 10%–90% 触发位置误差约 1 个采样点；下降沿与 AUTO 源正常；
  - 高采样率/深度：100 MSa/s × 1 Mpts、100 MSa/s × 574464 点、50 MSa/s × 400 kpts 等组合采集成功，单次约 200–350 ms；UI 实时渲染约 60–62 FPS；
  - 单通道模式：CH0 单通道 200 MSa/s × 2,000,000 点采集成功（约 255 ms，10 ms 窗口）；100 MSa/s × 2,000,000 点、CH1 单通道 100 MSa/s 也正常；切回双通道 25 MSa/s × 262144 点正常；修复 COMB 模式后 200 MSa/s 奇偶采样点交错误差由约 0.2 V 降到 <0.01 V；完整 `dso_zero()` 校准状态机仍未移植，绝对精度/边沿细节仍属实验性质；
  - FFT：默认 25 MSa/s × 262144 点（Hann）基波峰值 1.00 kHz（+2.7 dBV），可见 3/5/7 次谐波标记，分辨率 95.37 Hz；FFTW3 float 加速启用；单通道 200 MSa/s × 2M 时 FFT 可覆盖完整 2M 窗口、分辨率约 100 Hz；
  - 连续采集：`Run` 无 700 ms 间隔，硬件帧完成后立即发起下一帧；UI 渲染约 60 FPS；
  - 数学通道、MATH 显隐/偏置保留、触发线拖动、电平步进按钮均通过无头 UI 测试。
- 尚未完成/限制：DSView `dso_zero()` 自动零点与 ADC fine-gain 校准状态机尚未移植（当前依赖 EEPROM 前端表与 comb LUT；单通道高采样率下边沿过冲校准仍属实验性质）；`C0&C1` / `C0|C1` 组合触发和 CH1 触发仅按协议编码下发，未用双路信号实机覆盖；CSV/捕获文件导入导出尚未实现。
- 协议与实测细节见 [`docs/dsview-oscilloscope-protocol.md`](docs/dsview-oscilloscope-protocol.md)（第 4.3、4.4、7.1、9 节）。

> 参考范围声明：只参考了 `/home/yuan/DSView` 中 DSCope 示波器通信协议和 raw→电压换算的实现，不参考 DSView UI，也不参考 DSLogic 逻辑分析仪部分；仓库仅内置运行 DSCope U2P20 所需的 FPGA 位流 `firmware/DSCopeU2P20.bin`（来源与校验和见 `firmware/README.md`），不包含 USB 固件 `.fw`。

## 目录结构

```text
SmoothView/
├── CMakeLists.txt
├── README.md
├── docs/
│   ├── dsview-oscilloscope-protocol.md   # DSCope 协议与实机记录
│   └── images/smoothview-dscope.png      # 真实硬件采集截图
├── assets/
│   ├── smoothview.svg                    # 应用图标矢量源
│   └── icons/smoothview-*.png            # 菜单/桌面图标 16–256 px
├── firmware/
│   ├── DSCopeU2P20.bin                   # 内置 FPGA 位流（插拔后自动加载）
│   └── README.md                         # 位流来源、大小与 SHA-256
├── packaging/
│   └── InstallDesktop.cmake.in           # 安装时生成 .desktop 菜单项
├── scripts/
│   └── install-local.sh                  # 一键构建并安装到 ~/.local
├── include/smoothview/
│   ├── core/Types.hpp                    # Color / Vec2 / Rect
│   ├── hardware/DscopeProtocol.hpp       # DSCope 常量/结构/命令与状态块解析
│   ├── render/RenderBackend.hpp          # 与后端无关的 2D 绘制接口
│   └── waveform/
│       ├── CaptureSource.hpp             # 外部采集源接口与采集请求
│       ├── Analysis.hpp                  # 数学运算与 FFT 频谱
│       └── Waveform.hpp                  # Capture / Channel / Viewport / 测量与抽取声明
├── src/
│   ├── main.cpp                          # 参数解析、DSCope 打开/首帧采集、窗口/后端创建
│   ├── app/
│   │   ├── App.hpp / App.cpp             # 界面状态机、布局、绘制、输入、后台采集线程、自动量程
│   │   └── Theme.hpp                     # 调色板
│   ├── hardware/
│   │   ├── DscopeProtocol.cpp            # 协议解析实现（不依赖 libusb，可单测）
│   │   └── DscopeSource.hpp / .cpp       # DSCope U2P20 libusb 采集源
│   ├── render/sdl/
│   │   └── SdlRenderBackend.hpp / .cpp   # SDL3 渲染后端（几何、抗锯齿线、文字缓存）
│   └── waveform/
│       ├── Analysis.cpp                  # 数学运算与 FFT
│       └── Waveform.cpp                  # 抽取、命中、测量
├── tools/
│   └── dscope_probe.cpp                  # 可选 libusb 协议探针
├── tests/
│   ├── test_main.cpp                     # 核心与协议单元测试
│   ├── ui_test_main.cpp                  # 无头 UI 交互回归
│   ├── DemoTestSource.hpp / .cpp         # 仅测试用的确定性合成源
└── .deps/                                # 本地开发依赖（不入库）
```

## 设计要点

- **逻辑像素渲染**：应用在逻辑像素坐标中布局；SDL 后端通过 `SDL_SetRenderLogicalPresentation` 处理 HiDPI 输出缩放，并按设备像素比缓存文字纹理。
- **后端抽象**：`RenderBackend` 只暴露矢量图元、裁剪、文字、截图；SDL 后端用 `SDL_RenderGeometry` 实现带羽化边缘的粗线/折线和小圆角矩形。
- **采集与 UI 解耦**：`CaptureSource` 只负责按 `CaptureRequest`（采样率、深度、逐通道 V/div/offset、AC/DC、触发设置）产出完整 `Capture`；`App` 不包含任何 USB/协议代码。后台线程快照请求与配置版本，过期结果不会清除暂停状态的重采请求；拖拽期间延迟应用，保证交互不被 320 ms 的采集阻塞。
- **硬件自动量程与智能时基**：时间轴缩放停稳约 80 ms 后按可见窗口长度和记录内存选择可行最高采样率；放大时额外采集约 2× 可见窗口的上下文（受内存上限约束）供概览条拖动平移，缩小时只采集可见窗口并按方向只在内存不足时降低采样率，限制在硬件可完整单次快照的约 120 ms 窗口内；防抖期间暂停旧配置连续采集，在途帧结束后立即切换到新时基；`AUTO` 是 DSView 式连续闭环状态机：每帧推进一步时间窗（约 2.5–6.7 周期）与逐通道 V/div，读取硬件测量块并按 raw 削顶/接近满度标志升档，通过硬件 offset 将波形中点移到 ADC 中央，最后更新触发中点和自动触发通道。
- **直接操作优先**：`traceSpanAtX` 按像素列计算垂直范围，因此方波/包络也能准确命中；拖拽改变的是显示偏置，不改变信号测量值。
- **电压换算与校准分离**：`DscopeSource` 用 EEPROM 前端表配置硬件并按下发档位换算电压；未来接入 `dso_zero` 自动校准只需改采集源，不影响 UI。

## 版本管理约定

- 分支：`main`；每个可运行阶段提交一次，提交信息使用 `type(scope): summary`。
- `.deps/`、`build/`、截图 BMP、测试产物均在 `.gitignore` 中，不进入版本库；文档图片以 PNG 存放在 `docs/images/`。
