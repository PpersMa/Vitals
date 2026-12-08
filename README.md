# Vitals

Windows 任务栏实时监控条：左边网速，右边机器状态。纯 Win32 / GDI 手写，单 exe 约 1 MB，无运行时依赖。

## 🚀 下载

到 [Releases](https://github.com/PpersMa/PulseBar/releases) 下载 `Vitals-v0.1-win64.zip`，解压任意目录，双击 `Vitals.exe` 即可。首次启动会弹一次 UAC（为了读取其他进程的名字与路径）。

需要 Windows 10 1903+ / Windows 11 x64。

## ✨ 功能

### 🖥 任务栏状态条

固定在通知区左侧，托盘图标增减时自动让位，不遮挡 `^`。

```
↓ 3.7K/s   ↑ 213K/s  │ CPU 46%  54°C  GPU 61%  58°C
```

左半网络、右半机器；数值等宽对齐，位数变化不抖列；温度数字按四档色阶变化。双击左半打开网络监视器，双击右半打开机器监视器。

### 📊 网络监视器

四张主卡 + 一条指标带 + 连接表。

- **四张卡**：网卡下载、网卡上传、进程归因、累计。每张卡自带 60 秒迷你曲线，当前值与趋势在同一个视觉单元里。
- **指标带**：连接数、进程数、统计源、刷新间隔，一行扫完。
- **连接表**：进程 / PID / 连接数 / 上下行实时与累计 / 本地 / 远端 / 状态。点列头排序，顶部即时搜索（进程名、PID、IP 都认），全部 / 活跃 / 未识别三档筛选。
- **三种口径分开算**：网卡总量（含 UDP、IPv6、系统流量）、进程归因（仅 TCP，剔除本机回环）、累计。任务栏与卡片共用同一个取数函数，数值逐字符一致。

### 🌡 机器监视器

四张主卡 + 指标带 + 进程表。

- **四张卡**：CPU 负载、GPU 负载、内存已用 / 总、温度 CPU / GPU。前三张带 60 秒曲线。
- **指标带**：进程数、内存合计、CPU / GPU 功率、磁盘读写合计。
- **进程表**：PID / 进程 / 内存 / 占比 / CPU% / 磁盘读写 / 累计。每两秒采样一次，后台线程，不卡界面。

### 🖱 进程行右键

| 菜单项 | 做什么 |
|---|---|
| 打开文件所在位置 | 资源管理器打开并选中该 exe |
| 复制完整路径 / 复制 PID | 进剪贴板 |
| 在网上搜索 xxx.exe | 默认浏览器 Bing 搜索 |
| VirusTotal 查此文件 | 后台算整文件 SHA256，算完打开对应页面 |
| 文件属性 | 系统属性页：签名、版本、大小 |
| 只看此进程 | 列表过滤到该 PID，再点恢复 |
| 在任务管理器中查找 | 复制 PID + 打开任务管理器 |
| 该进程防火墙规则 | 按 exe 路径枚举现有规则 |
| 结束此进程 | 二次确认后结束，权限不足会如实说明 |

### ⌨️ 其他

- 文字可用鼠标拖选、`Ctrl+C` 复制；表格 `Ctrl+C` 复制选中行（制表符分隔，可直接粘进 Excel）。
- 字号四档（100 / 115 / 130 / 150%）、刷新间隔四档（0.5 / 1 / 2 / 5 秒）、开机自启、温度阈值可配。
- 状态与配置写在 `%LOCALAPPDATA%\Vitals\`，程序目录只读也能跑。

## 🔧 从源码构建

需要 MinGW-w64（gcc + windres）：

```bat
cd c_port
build.bat
```

产物在 `c_port/dist/`：`Vitals.exe`、`VitalsEtw.exe`。

## 🧪 自检

```bat
Vitals.exe --selftest=ui        界面几何 / 排序 / 筛选 / 卡片与任务栏同源
Vitals.exe --selftest=settings  设置页控件几何 + 命中（四档字号）
Vitals.exe --selftest=dpi       96 / 144 dpi 几何
Vitals.exe --selftest=net       网卡取数
Vitals.exe --selftest=fw        防火墙规则枚举
Vitals.exe --selftest=etwauto   etw_auto 配置往返
Vitals.exe --killtest           真杀一个子进程
Vitals.exe --hashfile=<file>    SHA256，可与 certutil 对账
```

退出码 `0` 为通过，结果同时写入当前目录 `selftest_*.txt`。

## 📁 目录

```
c_port/            源码（src / include / res / build.bat）
docs/README.txt    随包发布的用户手册
_archive/          历史版本与 Python 源码（不入库）
```

## 📄 License

MIT。随包的 `VitalsMachine.exe` 内含 LibreHardwareMonitor（MPL-2.0）与 .NET 运行时，遵循其各自许可。
