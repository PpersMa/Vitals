# PulseBar

Windows 任务栏实时监控条：左边网速、右边机器状态。纯 Win32 / GDI 手写，单 exe 约 1 MB，无运行时、无框架、不装驱动。

当前版本 **v0.1**（源码目录 `c_port/`）。同名早期 Python 实现已归档到 `_archive/`，不再维护。

## 下载

到 [Releases](https://github.com/PpersMa/PulseBar/releases) 下载 `PulseBar-v0.1-win64.zip`，解压即用，双击 `PulseBar.exe`。

解压后目录应包含：

```
PulseBar.exe              主程序
PulseBarEtw.exe           精确流量采集器（可选，需管理员）
NetSpeedLiteMachine.exe   温度采集器（可选，14 MB，Python 打包）
README.txt                使用说明
```

## 特性

- **任务栏状态框**：固定在通知区左侧，托盘图标增减时自动让位，不遮 `^`。左半网速（B/s → KB/s → MB/s），右半 CPU / GPU 温度、功率、负载。双击左半弹网络监视器、右半弹机器监视器。
- **每进程流量**：管理员 ETW 采集真实收发字节；本机 ETW 投递不了事件时自动降级到 TCP 连接级统计，界面写明当前口径，没数据就说没数据，不假装有。
- **口径分账**：网卡总量（`GetIfTable2`，含 UDP/IPv6/系统流量）、进程归因（仅 TCP，剔除回环）、累计三格分开显示，差额就是没归因到进程的那部分，不再出现"两个都叫总量却对不上"。
- **进程表**：搜索、排序、Ctrl 多选、Ctrl+C 复制（制表符分隔，可直接粘进 Excel）、图标异步预取。
- **进程行右键**：打开文件位置 / 复制路径 / 复制 PID / 搜索 / VirusTotal 查哈希 / 文件属性 / 只看此进程 / 在任务管理器中查找 / 该进程防火墙规则 / 结束进程（二次确认）。
- **机器传感器**：CPU/GPU 温度、功率、显存，走 LibreHardwareMonitor 后端，独立采集器进程，崩了不影响网络功能。

## 从源码构建

需要 MinGW-w64（gcc + windres）：

```bat
cd c_port
build.bat
```

产物在 `c_port/dist/`：`PulseBar.exe`、`PulseBarEtw.exe`。
`windres` 路径不能带空格——`build.bat` 里已处理（带空格的工具链会走 `C:\mw` 副本，否则报 `no resources`）。

`build.bat` 只做资源编译与链接，不产出温度采集器：`NetSpeedLiteMachine.exe` 是 Python 打包的历史产物，直接复用，源码在 `_archive/py版源码/`。

## 自检

```bat
PulseBar.exe --selftest=ui        界面几何 / 排序 / 筛选 / 卡片与任务栏同源
PulseBar.exe --selftest=settings  设置页控件几何 + 命中（四档字号）
PulseBar.exe --selftest=dpi       96 / 144 dpi 几何
PulseBar.exe --selftest=net       网卡取数
PulseBar.exe --selftest=fw        防火墙规则枚举（--fw-path=<exe> 指定目标）
PulseBar.exe --selftest=etwauto   etw_auto 配置往返
PulseBar.exe --killtest           真杀一个子进程，验证结束进程路径
PulseBar.exe --hashfile=<file>    SHA256 计算，与 certutil 对账
```

退出码 `0` 为通过，结果同时写入当前目录 `selftest_*.txt`。

## 目录

```
c_port/            源码（src / include / res / build.bat）
docs/README.txt    随包发布的用户手册
_archive/          历史版本与 Python 源码（不入库）
```

## 已知限制

- Windows 10 任务管理器没有搜索框，也没有命令行 PID 参数：右键「在任务管理器中查找」是**复制 PID + 打开窗口**，不是自动高亮。要一眼看到某个进程，用「只看此进程」——过滤在本程序内完成。
- TCP 连接级统计只覆盖 TCP/IPv4，不含 UDP 与 IPv6；开启前的历史流量不计。
- 功率 / 显存需要 Ring0，普通权限下显示 `-`。
- 150% 缩放只验了几何（`--selftest=dpi`），字体观感仍需真机确认。

## License

MIT。随包的 `NetSpeedLiteMachine.exe` 内含 LibreHardwareMonitor（MPL-2.0）与 .NET 运行时，遵循其各自许可。
