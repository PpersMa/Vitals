# PulseBar

原 NetSpeedLite。纯 Win32 实现的 Windows 任务栏实时监控工具——左侧网络、右侧机器，一个 ~30 MB 内存、无任何 GUI 框架依赖的 Python 程序。

## 特性

- **任务栏内嵌状态框**：像"驱动大师温度框"一样固定在任务栏右侧。左半显示实时 ↓/↑ 网速（自动换算 B/s → KB/s → MB/s），右半显示 CPU/GPU 温度、功率与负载，温度过高自动变橙色/红色
- **精确到每进程的流量统计**：通过管理员 ETW 会话（`Microsoft-Windows-Kernel-Network`）采集真实收发字节，不是连接数估算
- **机器传感器**：CPU/GPU 温度与功率、负载、内存占用，基于 LibreHardwareMonitor（独立采集器进程，状态文件通信，崩溃不影响网络功能）
- **累计持久化**：累计量落盘 `etw_totals.json`，从授权时刻起跨重启连续统计，不随工具开关清零；跨开机自动归零，也可在托盘菜单手动重置
- **详情面板**：网络 + 机器双排卡片总览 + 可复制表格 + 搜索过滤 + 全部/活/死进程筛选 + 7 种排序 + 每行应用图标
- **低占用**：纯 `ctypes` 调用 Win32 API，无 Tkinter / Qt / Electron

## 架构

```
┌────────────────────────┐  etw_stats.json (每进程速率)   ┌──────────────────────┐
│ netspeed_lite.py       │ ←───────────────────────────  │ etw_collector.py     │
│ 主程序（任务栏框+托盘  │  etw_totals.json (累计基线)   │ ETW 采集器（管理员） │
│ +详情面板+图标自绘）   │  etw_stop.flag / reset.flag → │ pyetwkit 消费事件    │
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

运行 `make_shortcuts.py` 可在桌面和 `启动` 文件夹创建快捷方式；桌面启动即为完整流程（含 UAC）。

### 打包为 exe（免 Python 环境）

```bash
pip install pyinstaller
pyinstaller --noconfirm --noconsole --clean --name NetSpeedLite --icon app.ico netspeed_lite.py
pyinstaller --noconfirm --noconsole --onefile --clean --name NetSpeedLiteEtw etw_collector.py
pyinstaller --noconfirm --noconsole --onefile --clean --name NetSpeedLiteMachine --add-binary "lib/*.dll;." machine_collector.py
cp NetSpeedLiteEtw.exe NetSpeedLiteMachine.exe app.ico dist/NetSpeedLite/   # 采集器与图标放进主程序目录
```

**日常建议直接源码运行**（主程序约 30 MB 内存，其中 18 MB 是 CPython 解释器地板）；exe 版适合分发或换机部署（磁盘 ~41 MB）。

## 已知限制

- UAC 每次启动需确认一次，Windows 无法静默提权
- CPU 功率读 MSR 需要内核驱动：非管理员时温度/功率显示 `-`，负载与内存仍可用（Intel 机型多数温度可读）
- GPU 功率/显存依赖 NVIDIA/AMD 驱动接口，部分机型需提权后才出值
- 图标按进程名缓存：同名不同 exe 复用同一图标；已退出进程显示默认图标
- ETW 采集器被强杀可能残留僵尸会话，但下次启动会自动用 `logman` 清理
- 历史上未记录过名字就已退出的进程只显示 PID（进程死了名字无从查起），新进程都会被记住名字

## 参与共创

欢迎 PR！这个项目还有很多可以打磨的地方：

- **Windows 11 适配**：任务栏嵌入坐标在 Win11 上未充分测试
- **暗色/亮色主题自适应**：目前按深色主题绘制
- **UI 打磨**：详情面板排版、图标栏体验、DPI 缩放
- **传感器扩展**：主板/硬盘温度、电池、风扇转速（LHM 已支持，加选取即可）
- **低内存原生重写**：Rust/C 重写可压到 1–2 MB（Python 路线的下限约 30 MB）

流程很简单：Fork → 改 → 提 PR。Issue 提 bug 时请附 Windows 版本和复现步骤。

## License

MIT
