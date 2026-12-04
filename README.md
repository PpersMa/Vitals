# PulseBar

原 NetSpeedLite。纯 Win32 实现的 Windows 任务栏实时监控工具——左侧网络、右侧机器，双击分区弹出对应的独立监视器窗口，无任何 GUI 框架依赖的 Python 程序。

## 特性

- **任务栏内嵌状态框**（216×36）：像"驱动大师温度框"一样固定在任务栏右侧。左半显示实时 ↓/↑ 网速（自动换算 B/s → KB/s → MB/s），数值 Consolas 右对齐定宽，位数变化不抖列；右半显示 CPU/GPU 温度、功率与负载，三段定宽列，只有温度数字按四档色阶变色（阈值可配，见下文），功率/负载保持次级色。鼠标悬停分区高亮 + 手型光标
- **不遮挡托盘 `^`**：精确定位通知区"显示隐藏图标"按钮，状态框右缘硬锁在其左侧 6px；托盘图标增减导致 `^` 移位时每秒自动让位，无需重启
- **双击分区弹独立监视器**：双击左半区弹**网络监视器**、右半区弹**机器监视器**（1080×712，可同时开、独立关闭）；托盘双击/菜单同样按分区生效
- **精确到每进程的流量统计**：通过管理员 ETW 会话（`Microsoft-Windows-Kernel-Network`）采集真实收发字节，不是连接数估算；累计量落盘持久化，从授权时刻起跨重启连续，跨开机自动归零，托盘菜单可手动重置
- **机器传感器**：CPU/GPU 温度与功率、负载、内存占用，基于 LibreHardwareMonitor（独立采集器进程，状态文件通信，崩溃不影响网络功能）
- **每进程资源详情**（机器监视器）：内存（Working Set）/ 内存占比 / CPU% / 磁盘读速·写速 / 累计读写，后台线程每 2s 采样，不阻塞界面
- **B+ 信息密度界面**：64px 紧凑指标条（label 左 / 数值右同基线）、标题渐变饰条、自绘表格（斑马纹、hover 行高亮、点选行 + Ctrl 多选）、排序方向几何箭头、按钮 hover/按下/选中四态
- **表格可复制**：Ctrl+C 复制选中行（制表符分隔，带列名头行，可直接粘进 Excel）；选中期间自动刷新冻结并在状态行明示，清除选中立即恢复
- **搜索与筛选**：即时搜索（进程名 / PID / IP，命中子串高亮）、全部/活跃/已退出三档筛选、已退出进程 ≥3 条自动分组线；每个窗口 7 种排序一键切换
- **低占用**：纯 `ctypes` 调用 Win32/GDI API，无 Tkinter / Qt / Electron，全部界面 GDI 自绘

界面效果预览（设计稿）：[docs/ui_preview_v1.html](docs/ui_preview_v1.html)

## 架构

```
┌────────────────────────┐  etw_stats.json (每进程速率)   ┌──────────────────────┐
│ netspeed_lite.py       │ ←───────────────────────────  │ etw_collector.py     │
│ 主程序（任务栏框+托盘  │  etw_totals.json (累计基线)   │ ETW 采集器（管理员） │
│ +双监视器窗口+自绘UI） │  etw_stop.flag / reset.flag → │ pyetwkit 消费事件    │
│                        │                               └──────────────────────┘
│                        │  machine_stats.json (温度等)  ┌──────────────────────┐
│                        │ ←───────────────────────────  │ machine_collector.py │
│                        │  machine_stop.flag ────────→  │ 传感器采集器（管理员）│
└────────────────────────┘                               │ LibreHardwareMonitor│
                                                         └──────────────────────┘
```

三进程设计：两个采集器均以管理员身份独立运行，通过状态文件与主程序单向通信。任一采集器崩溃只影响对应数据显示（回退 `-`），主程序与其他功能不受影响。

## 安装与运行

```bat
pip install -r requirements.txt
run.bat
```

机器传感器需要 [LibreHardwareMonitor](https://github.com/LibreHardwareMonitor/LibreHardwareMonitor/releases)（v0.9.6+）的 DLL：下载 `LibreHardwareMonitor.zip`，解压把全部 `.dll` 放进项目根目录的 `lib/` 文件夹。

首次启动弹一次 UAC（主程序自提权），点"是"后两个采集器自动拉起，不再二次确认。

### 开机自启

运行 `make_shortcuts.py` 可在桌面和 `启动` 文件夹创建快捷方式（优先指向 `dist/NetSpeedLite/NetSpeedLite.exe`，无打包产物时回退源码）；桌面启动即为完整流程（含 UAC）。重新打包 exe 后无需重建快捷方式（指向的是固定路径）。

### 配置

`config.json` 与 exe 同目录（源码运行时在项目根目录），可手改；改后重启生效：

| 字段 | 默认 | 说明 |
|---|---|---|
| `interval` | `1.0` | 界面刷新间隔（秒），托盘菜单也可切换 |
| `nic` | `全部网卡` | 限定网卡 |
| `offset` | `null` | 浮动模式下的窗口位置；嵌入任务栏时忽略 |
| `temp_warm` | `60` | 温度进入黄色档的起点（°C） |
| `temp_hot` | `70` | 温度进入橙色档的起点（°C） |
| `temp_crit` | `85` | 温度进入红色档的起点（°C） |

阈值对任务栏框与机器监视器卡片同时生效；省略字段时按默认值处理。

### 打包为 exe（免 Python 环境）

```bash
pip install pyinstaller
pyinstaller --noconfirm --clean --onedir --windowed --icon app.ico --name NetSpeedLite netspeed_lite.py
pyinstaller --noconfirm --clean --onefile --windowed --name NetSpeedLiteEtw etw_collector.py
pyinstaller --noconfirm --clean --onefile --windowed --name NetSpeedLiteMachine --add-binary "lib/*.dll;." machine_collector.py
cp NetSpeedLiteEtw.exe NetSpeedLiteMachine.exe app.ico dist/NetSpeedLite/   # 采集器与图标放进主程序目录
```

**资源占用实测**（参考机：约 300 进程）：

| 进程 | 内存 | 说明 |
|---|---|---|
| 主程序（源码运行） | ~30 MB | 其中约 18 MB 是 CPython 解释器地板 |
| 主程序（exe） | ~41.5 MB | PyInstaller 解包开销 |
| ETW 采集器（exe） | ~23 MB | pyetwkit 事件消费 |
| 机器采集器（exe） | ~109 MB | pythonnet + .NET 运行时地板，重写 C#/Rust 可压到 <10 MB |

磁盘占用：exe 版目录 ~44 MB。**日常建议直接源码运行**；exe 版适合分发或换机部署。

## 已知限制

- UAC 每次启动需确认一次，Windows 无法静默提权
- CPU 功率读 MSR 需要内核驱动：非管理员时温度/功率显示 `-`，负载与内存仍可用（Intel 机型多数温度可读）
- GPU 功率/显存依赖 NVIDIA/AMD 驱动接口，部分机型需提权后才出值
- 机器监视器打开期间后台每 2s 采样一轮（psutil 逐进程路线，约占单核 40%），关闭窗口即停止采样
- 图标按进程名缓存：同名不同 exe 复用同一图标；已退出进程显示默认图标
- ETW 采集器被强杀可能残留僵尸会话，但下次启动会自动用 `logman` 清理
- 历史上未记录过名字就已退出的进程只显示 PID（进程死了名字无从查起），新进程都会被记住名字

## 参与共创

欢迎 PR！这个项目还有很多可以打磨的地方：

- **Windows 11 适配**：任务栏嵌入坐标在 Win11 上未充分测试；`^` 定位按 Win10 通知区类名实现，Win11 新任务栏走 `nrect.left` 兜底，未在 Win11 实机核验
- **暗色/亮色主题自适应**：目前按深色主题绘制（B+ 视觉体系，色板见代码常量区）
- **DPI 缩放**：高分屏下布局按 96 DPI 设计，150% 缩放未适配
- **采样性能**：机器监视器逐进程采样可换 `NtQuerySystemInformation` 单次调用，0.8s → <50ms
- **传感器扩展**：主板/硬盘温度、电池、风扇转速（LHM 已支持，加选取即可）
- **低内存原生重写**：机器采集器换 C#/Rust 原生可把 ~109 MB 压到 <10 MB

流程很简单：Fork → 改 → 提 PR。Issue 提 bug 时请附 Windows 版本和复现步骤。

## License

MIT
