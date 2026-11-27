# NetSpeedLite

纯 Win32 实现的 Windows 任务栏实时网速工具——一个 ~30 MB 内存、无任何 GUI 框架依赖的单文件 Python 程序。

## 特性

- **任务栏内嵌状态框**：像"驱动大师温度框"一样固定在任务栏右侧，显示实时 ↓/↑ 速度，自动换算 B/s → KB/s → MB/s
- **精确到每进程的流量统计**：通过管理员 ETW 会话（`Microsoft-Windows-Kernel-Network`）采集真实收发字节，不是连接数估算
- **累计持久化**：累计量落盘 `etw_totals.json`，从授权时刻起跨重启连续统计，不随工具开关清零；跨开机自动归零，也可在托盘菜单手动重置
- **详情面板**：卡片式总览 + 可复制表格 + 搜索过滤 + 7 种排序（↓实时/↑实时/↓总量/↑总量/连接数/进程名/PID）+ 每行应用图标
- **低占用**：纯 `ctypes` 调用 Win32 API，无 Tkinter / Qt / Electron

## 架构

```
┌────────────────────────┐       etw_stats.json (速率/事件)      ┌──────────────────────┐
│ netspeed_lite.py       │ ←──────────────────────────────────  │ etw_collector.py     │
│ 主程序（任务栏框+托盘  │       etw_totals.json (累计基线)      │ ETW 采集器（管理员） │
│ +详情面板+图标自绘）   │ ── etw_stop.flag / etw_reset.flag ──→ │ pyetwkit 消费事件    │
└────────────────────────┘                                       └──────────────────────┘
```

双进程设计：采集器以管理员身份独立运行，通过状态文件与主程序单向通信。主程序被杀不影响采集器继续累计；采集器下次启动会自动清理残留 ETW 会话。

## 安装与运行

```bat
pip install -r requirements.txt
run.bat
```

首次启动会弹一次 UAC（用于提权拉起 ETW 采集器），点"是"即可开始精确统计。

### 开机自启

运行 `make_shortcuts.py` 可在桌面和 `启动` 文件夹创建快捷方式；桌面启动即为完整流程（含 UAC）。

### 打包为 exe（免 Python 环境）

```bash
pip install pyinstaller
pyinstaller --noconfirm --noconsole --clean --name NetSpeedLite --icon app.ico netspeed_lite.py
pyinstaller --noconfirm --noconsole --onefile --clean --name NetSpeedLiteEtw etw_collector.py
cp NetSpeedLiteEtw.exe app.ico dist/NetSpeedLite/   # 采集器与图标放进主程序目录
```

产物约 27 MB 磁盘 / 41 MB 内存（PyInstaller bootloader 开销）。**日常建议直接源码运行**（约 30 MB 内存，其中 18 MB 是 CPython 解释器地板，无可压缩空间）；exe 版适合分发或换机部署。

## 已知限制

- UAC 每次启动需确认一次，Windows 无法静默提权
- 未提权时详情页退化为连接级数据（`net_connections`），实时速率列显示 `-`
- 图标按进程名缓存：同名不同 exe 复用同一图标；已退出进程显示默认图标
- ETW 采集器被强杀可能残留僵尸会话，但下次启动会自动用 `logman` 清理

## 参与共创

欢迎 PR！这个项目还有很多可以打磨的地方：

- **Windows 11 适配**：任务栏嵌入坐标在 Win11 上未充分测试
- **暗色/亮色主题自适应**：目前按深色主题绘制
- **图标栏体验**：水平滚动跟随、更精细的 DPI 缩放
- **低内存原生重写**：Rust/C 重写可压到 1–2 MB（Python 路线的下限约 30 MB）

流程很简单：Fork → 改 → 提 PR。Issue 提 bug 时请附 Windows 版本和复现步骤。

## License

MIT
