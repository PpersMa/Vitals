# PulseBar Python → C 重写计划 v1

> 决策文档，2026-12-07 汇编。目标：把当前 Python ctypes/GDI 程序重写为纯 C，压缩体积与内存，功能不降级。
> 基线：`netspeed_lite.py` 2339 行 / `etw_collector.py` 280 行 / `machine_collector.py` 187 行，git `1c9b9a2`。

## 一、目标与硬基线

| 指标 | 现状实测 | C 版目标 | 判过线方式 |
|---|---|---|---|
| 主程序 exe | `~41.5MB` | `≤512KiB` | `Get-Item .\pulsebar.exe` |
| ETW 采集器 | `~23MB`（内存未测） | `≤256KiB` exe / `≤5MB` WS | 见第五节命令 |
| 机器采集器 | `~109MB`（.NET 地板） | `≤256KiB` exe / `≤5MB` WS | 同上 |
| dist 合计 | `44MB` | `≤1.0MB` | `Get-ChildItem .\dist -Recurse -File \| Measure-Object Length -Sum` |
| 进程采样单轮 | `0.8~1.3s` / 297 进程 | `≤0.15s` | 打点计时 |
| 任务栏框 | `216×36` | 不变 | `GetWindowRect` |

**本机工具链（只读实测，2026-12-07）**
- `gcc` = `E:\Min GW\mingw64\bin\gcc.exe`，MinGW-W64 **8.1.0**（注意 `Min GW` 中间有空格，路径必须加引号）
- `cl.exe` / `windres` / `dumpbin` / `llvm-readobj`：`NOT FOUND`
- `dotnet.exe` 存在但 `--list-sdks` 为空，**无 SDK**，只有 runtime 3.1/6.0 → NativeAOT 本机不可测
- `libtdh.a` / `libpdh.a` / `libwbemuuid.a` + `tdh.h`/`evntrace.h`/`pdh.h` 均在 MinGW 目录内
- OS：Windows 10 Pro 22H2 build 19045.6466 —— **不是 Win11**，任务栏结论不可外推

## 二、动手前先修的 4 个既有 bug（反证，均已源码核验）

这四条是针对"当前代码已完成"这一结论的可核验反证，C 版禁止照抄：

1. **ETW 停止开关语义相反**：`netspeed_lite.py:581-588` 的 `stop_etw_collector()` 执行 `os.remove(ETW_STOP)`，但 `etw_collector.py:242` 是「文件存在即退出」；`etw_collector.py:6-8` 注释却写「主程序写 etw_stop.flag」。→ 菜单"停止精确流量统计"实际停不掉。C 版：`Flag_Create(etw_stop.flag)` 请求停止 / `Flag_Clear` 启动前清旧。
2. **5 秒新鲜度跨午夜误判**：`netspeed_lite.py:544-546` 用 `abs(天文秒差)`，23:59:59→00:00:01 算出 86398 秒，采集器被误判退出。C 版改环形差 `min(diff, 86400-diff)`，记为有意修正。
3. **自建 ETW 消费者有历史失败记录**：`etw_collector.py:12-13` 实录「StartTrace/EnableTrace/OpenTrace 全成功但 ProcessTrace 收不到事件，改 pyetwkit 才稳定」。→ M5 必须设 10 秒 ≥100 事件硬门槛，否则回退桥接，不得阻塞后续里程碑。
4. **ETW 退出帧/JSON schema 是脆弱契约**：`etw_totals.json` 的 `{"boot","since","totals":{pid:[down,up]}}` 若被破坏，跨重启累计全丢；首帧必须用 `_prev_totals` 基线（`etw_collector.py:229-230`），否则把历史累计算成瞬时速度。C 版列为独立交付物。

## 三、四卡点分叉（首选 / 备选 / 避开 + 失效条件）

### 卡点 1：ETW 每进程流量
- **首选**：C 自消费 `StartTraceW`+`EnableTraceEx2`+`ProcessTrace`+`TdhGetEventInformation`；provider `7dd42a49-5329-4832-8dfd-43d979153a88`；收 10/26/42/58、发 11/27/43/59，**12/13 是 connect/disconnect 不计字节**；负载 `PID@0`、`size@4`（uint32），但**必须先由 `TdhGetEventInformation`/`TdhGetProperty` 校验属性名与偏移后才可直读**。每进程 PID 只能取 payload 的 `PID@0`，`EVENT_HEADER.ProcessId` **不可用**（`etw_collector.py:6` 记录其恒为 0）。预估 `+1~2MB` WS / `+50~150KiB` exe。
  - 失效条件：非提权 `StartTrace`→error 5；会话 DACL 未授权；schema 缺失 `ERROR_NOT_FOUND`；强杀残留会话 `StartTraceW=183`。
  - 反证：`wevtutil gp` 本机实测事件号；`EnableTraceEx2` 文档需 admin/Performance Log Users；agent-speed spec 实测 PID@0/size@4。
- **备选**：保留 pyetwkit 提权 helper 写状态文件，C 侧轻量 JSON 读。仍带 Python 运行时（23MB），dist 压不到 2MB，接受体积目标豁免。
- **避开**：`GetPerTcpConnectionEStats` 替代——仅 TCP、UDP 无等价字节计数、连接关闭丢计数，功能不全。

**共同约束**：跨重启累计只能靠 `etw_totals.json`，键必须是 `(PID, 创建时间)` 而非纯 PID。

### 卡点 2：硬件传感器（本机最优 = 纯 C 系统计数器，非 NativeAOT）
- **首选**：PDH 优先 + WMI 回退 + NVML：
  - CPU/系统温度：`PdhAddCounterW(L"\Thermal Zone Information(*)\High Precision Temperature")`（本机两实例读数 3010/2900，0.1K 单位）
  - WMI 回退：`IWbemServices::ExecQuery(root\wmi, MSAcpi_ThermalZoneTemperature)`（**本机返回空**，仅作回退）
  - GPU：`LoadLibraryA("nvml.dll")` + `GetProcAddress` 调 `nvmlDeviceGetTemperature` / `nvmlDeviceGetPowerUsage`（本机 RTX 3070，`nvml.dll` 存在）
  - CPU 负载/内存：`Pdh` + `GlobalMemoryStatusEx`；CPU 频率/功率无 Ring0 时写 null，界面按现有逻辑显示 `-`
  - 预估 `≤0.3MB` exe / `2~4MB` WS，无第三方 DLL。
  - 失效条件：OEM 无 ACPI 热区；无 NVIDIA 时 GPU 温度需 ADL/IGCL；WMI 服务不可用。**跨厂商不可承诺数值等价**：取不到的字段一律输出 `null`，UI 显示 `-`（`netspeed_lite.py:1418-1422` 已有回退）。本机 NVML 覆盖 RTX 3070，但不能外推到其他 GPU。
  - 反证：本机 `Get-CimInstance` 空但 `Get-Counter` 有值；`Win32_TemperatureProbe.CurrentReading` 官方称 WMI 不填充；MinGW 有 pdh/wbemcli 头与库。
- **备选**：C# + NativeAOT——本机无 SDK、`link.exe`/`cl.exe` 缺失，官方前置 VS2022 Desktop development with C++，**新环境验证后再纳入，默认关闭**。
- **避开**：C 读 MSR + WinRing0——Defender 判 `VulnerableDriver:WinNT/Winring0`、CVE-2020-14979 可任意内核读写、本机无该驱动，总体不可接受。

### 卡点 3：Win11 任务栏嵌入
- **首选**：保留子窗口嵌入但加固锚定——枚举所有 `Shell_TrayWnd` 并用 `GetWindowThreadProcessId` 过滤 explorer.exe；`RegisterWindowMessageW(L"TaskbarCreated")` + `WM_SETTINGCHANGE`/`WM_DPICHANGED` 重算；用 `GetWindowRect` 或 `SHAppBarMessage(ABM_GETTASKBARPOS)` 定位，**不依赖 `TrayNotifyWnd\Button` 语义**。本机 Win10 22H2 该路径有效（框 216×36，`^` 按钮 rect=(2192,1400)-(2216,1440)）。
  - 失效条件：Win11 XAML 托盘不提供旧子窗口；explorer 重启；多显示器/DPI。
  - 反证：Windhawk #1704 记录 `FindWindow` 可命中第三方窗口；Win11 任务栏是 `Taskbar.TaskbarFrame`/`SystemTray.SystemTrayFrame`（XAML）而非 `ToolbarWindow32`。
- **备选**：托盘图标 + 自绘浮窗（`WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE` + `HWND_TOPMOST`），无永久任务栏条、图标可能进溢出区。
- **避开**：伪装 `Shell_TrayWnd` / 注入 explorer（Z-order 劫持 + watchdog），Win11 更新即失效且可能被判篡改 shell。

### 卡点 4：MinGW-w64 GUI exe
- **首选**：纯 C + MinGW，源码/目标文件在前、库在后：
  ```bat
  "E:\Min GW\mingw64\bin\gcc.exe" -std=c11 -Os -DUNICODE -D_UNICODE ^
    -ffunction-sections -fdata-sections -mwindows -municode ^
    src\*.c res\pulsebar.rc -o PulseBar.exe ^
    -Wl,--gc-sections -Wl,--subsystem,windows -static-libgcc -static ^
    -luser32 -lgdi32 -lshell32 -lmsimg32 -luxtheme -lshcore -ladvapi32 ^
    -liphlpapi -lpsapi -ltdh -lpdh -lole32 -loleaut32 -lwbemuuid -lcomctl32
  ```
  - 预估 `0.2~0.8MB` exe，无 `libgcc_s_seh-1.dll`/`libwinpthread-1.dll`，仅系统 DLL。
  - 失效条件：用 C++/异常/`std::thread` 会重新引入 GCC DLL；`wWinMain` 与 `-municode` 不匹配会 `undefined reference to WinMain`；`-static` 不消除 `msvcrt.dll`/`ucrtbase.dll`。
  - 验收：`objdump -p .\PulseBar.exe | grep -i "Subsystem"` 应为 `00000002 (Windows GUI)`；`grep "DLL Name"` 不应出现 MinGW DLL。
- **备选**：采集器用 `-mconsole -municode` + `FreeConsole()` / `CREATE_NO_WINDOW`。
- **避开**：MSVC 或 NativeAOT 作为默认工具链——本机均不可用。

## 四、C 文件结构（约 4580 行）

| 文件 | 职责 | 行数 |
|---|---|---|
| `include/pulsebar.h` | `App/Pane/NetRow/ProcRow/SpeedMon/Cfg` 结构体、消息 ID、颜色、列宽 | 350 |
| `include/state.h` | 状态文件 schema、flag 路径 | 120 |
| `src/main.c` | `wWinMain`、`EnsureAdmin`、DPI 初始化、消息循环 | 180 |
| `src/util.c` | 四种格式化、`C565`、`Temp_Color4`、截断、`Ip_IsPublic` | 280 |
| `src/jsonlite.c` | 字段级 JSON 读写；`.tmp`+`MoveFileExW` | 380 |
| `src/cfg.c` | `Cfg_Load/Cfg_Save`、阈值与偏移持久化 | 160 |
| `src/netmon.c` | `GetIfTable2` / `GetExtendedTcpTable` / `GetExtendedUdpTable`（含 AF_INET6） | 330 |
| `src/proc.c` | Toolhelp + psapi + IO/CPU 差值；后台线程入口 | 300 |
| `src/etw.c` | ETW 全量 + Tdh 解析 + 100ms pump 线程 | 450 |
| `src/sensor.c` | PDH/WMI/NVML；无 .NET | 320 |
| `src/state.c` | 读三个 json + flag；5s 新鲜度（环形差修正） | 350 |
| `src/bar.c` | 任务栏嵌入/浮动/分区悬停/状态框绘制 | 300 |
| `src/tray.c` | `Shell_NotifyIconW`、菜单、tip | 220 |
| `src/cards.c` | 两窗卡片、GradientFill 饰条、状态行 | 320 |
| `src/table.c` | 自绘表格全部 + 复制 + 排序筛选 | 680 |
| `src/detail.c` | 详情窗创建/绘制、按钮四态子类 | 400 |
| `src/wndproc.c` | 全部消息分支 + Paint + Refresh | 420 |
| `res/pulsebar.rc` + `resource.h` | 图标、版本信息、DPI manifest | 100 |

### 逐函数映射（关键项，全表见架构映射师交付）

| Python（行号） | C 侧 | 策略 | 风险 |
|---|---|---|---|
| `SpeedMonitor._counters`(675) | `GetIfTable2` / `MIB_IF_TABLE2` | 重做 | 必须 `InOctets64/OutOctets64`，32 位表会回绕 |
| `ConnWatcher.sample`(752) | `GetExtendedTcpTable(UdpTable)` | 重做 | 漏 AF_INET6 会少行；原 rows 截断 300 |
| `ProcSampler.sample`(837) | Toolhelp + `PROCESS_MEMORY_COUNTERS_EX.PrivateUsage` + `GetProcessIoCounters` + `GetProcessTimes` | 重做 | 字段必须逐项落 API，不用"等价替代"表述；跳过 System Idle |
| `App.create`(934) | `App_Create` | 重做 | **先注册 tray 再 attach**（实测死锁 3~7s）；后台线程在 977 |
| `App._tray_layout`(1079) | `Tray_Layout` | 直译 | Win11 类名变化；boundary 每秒比较 |
| `_draw_table`(1727) / `_draw_cell`(1669) | `Table_Draw` / `Table_DrawCell` | 直译 | GDI SelectObject 成对恢复；搜索高亮按实测宽度定位（CJK） |
| `wndproc`(2049-2263) | 单个 `LRESULT CALLBACK` | 重做 | 拖动坐标用 `GET_X_LPARAM`，禁止当 `POINT*` |
| `etw_collector._callback`(98) | `Etw_OnEvent(EVENT_RECORD*)` | 重做 | schema 校验后直读 PID@0/size@4；禁信头 process_id |
| `machine_collector.__init__`(55) | `Machine_Init`(PDH/WMI/NVML) | 重做 | 删 pythonnet/LHM；无 Ring0 则温度功率 null |

**删除不移植**：`ctypes` ABI 层（`netspeed_lite.py:32-274`）、`pythonnet`/`clr.AddReference`（`machine_collector.py:56-67`，109MB 地板来源）、`psutil`（换 Win32 API，能力不删）、第三方 JSON 库（自写 `jsonlite.c`）。

**必须保留**：`etw_totals.json` schema 与跨重启语义；`etw_stats.json` 七字段 / `machine_stats.json` 四字段 / `enabled:false` 退出帧；三套 flag 协议；owner-draw 四态 + `WM_DRAWITEM`；GradientFill 失败回退 FillRect；`SetProcessDpiAwareness(2)`→`SetProcessDPIAware` 回退；跨进程 `SetParent` + tray 先注册顺序。

## 五、里程碑 M1~M6（编号按架构映射师，附风险师纠错对照）

| 里程碑 | 交付物 | 可判真假的验收条件 | 失效回退 |
|---|---|---|---|
| **M1** MinGW 骨架 + 任务栏条 | `main.c/bar.c/tray.c/cfg.c/jsonlite.c`、`build.bat`、`--selftest=m1` | ③ `objdump -p PulseBar.exe \| grep -E "DLL Name: (user32\|gdi32\|shell32\|msimg32)"` 命中 4 行；④ selftest ≤2s 退出 0 打印 `M1_OK classes=2 windows=3 tray=1 bar=216x36`；⑤ Subsystem=`00000002 (Windows GUI)` | attach 失败自动 float，selftest 带 `attach=0` 仍算过；禁止引入 MSVC/.NET（风险师 M1 纠错） |
| **M2** 网络数据 + ETW 状态只读桥 | `netmon.c/state.c` | ① `--selftest=net --iterations=100` 打印 `p95_ms=<X> rows=<N>`，`p95_ms<50`；② 与 `psutil.net_connections(kind='inet')` 差 ≤5%（10 次取最大）；③ fixture 注入 1s 内 down/up 非 `-`，删除后回退 `-`；④ 10 次无 `ERROR_INSUFFICIENT_BUFFER` 未重试 | 权限不足重跑一次；仍失败显示 0 行 + 状态文字 |
| **M3** 机器状态 + 后台进程采样 | `sensor.c/proc.c` | ① `--selftest=proc` 打印 `p95_ms<1500 nproc=<N>`；② nproc 与 `tasklist /NH /FO CSV` 差 ≤2；③ stale fixture 6s 后 1 tick 内 `sensors=null ui='-'`，≤1s；④ reset 后 `etw_totals.json` keys 为 `['boot','since','totals']` 且每值长度 2 | 温度功率写 null 显示 `-`；**NativeAOT 默认关闭**（风险师 M5 纠错→M3）；WMI 失败不影响进程表 |
| **M4** 自绘与交互对齐 | `table.c/detail.c/wndproc.c` | ① `--selftest=ui` 打印 `DRAWITEM>=1 buttons=10/7 cols=10/9 gradient=1 dpi=144`；② 网络排序 7+筛选 3、机器排序 7+筛选 0；③ `WM_VSCROLL(SB_PAGEDOWN)` 与 `WM_MOUSEWHEEL(-120)` 各 +3 行且 ≤max；④ Esc 后 `sel=0`，Ctrl+C 首行以 `PID\t进程` 开头；⑤ 150% DPI 下框仍 216×36 逻辑像素 | GradientFill 失败退 FillRect；按钮子类失败退 `BS_PUSHBUTTON` |
| **M5** ETW 采集器原生化或桥接 | `etw.c` + `PulseBarEtw.exe` | ① `--selftest=etw --seconds=10` 打印 `events=<E> pids=<P>`，**E≥100 且 P≥1**；② totals schema 校验通过（读取命令见下）；③ 写 stop flag 后 ≤2s `enabled=false`；④ `pump_p95_ms≤100`；⑤ 回退 pyetwkit 时同格式 fixture 仍通过 | events<100 → **保留 pyetwkit helper，体积目标对回退路径豁免**（反证 3）；须含 schema 断言 + 已知大小文件下载误差 <1% + `(PID,创建时间)` 键（风险师 M4 纠错→M5） |
| **M6** 集成、提权、清理与体积 | 发布目录 + 压缩包 | ① `PulseBar.exe < 2.0MB`；② dist 内无 `python3.dll`/`clr.dll`/`LibreHardwareMonitor`（pyetwkit 回退豁免但不得有 `clr.dll`）；③ `typeperf "\Process(PulseBar)\Working Set - Private" -si 5 -sc 60` 最大 <40MB；④ 退出 ≤2s 两状态文件 `enabled=false`；**⑤ 菜单「停止精确流量统计」点击后 ≤1s 结束 ETW 进程（修复现有 flag bug，C 侧 `Flag_Create`/`Flag_Clear`）**；⑥ interval 改 2.0 重启后 config 仍为 2.0 且 tip 显示 `刷新 2s`；⑦ 连续 10min 无 `0xC0000005` | UAC/会话隔离冲突则拆三进程共用 state/flag；体积目标只约束 C exe |

> 编号对照：风险师说的"M4 ETW schema 断言"对应本表 M5；"M5 NativeAOT 错误"对应本表 M3；"M3 psutil 字段"对应本表 M3。

> **M5/M6 取证前置（2026-12-08 实测补充，不满足则数据全废）**：旧 Python 版 `dist\NetSpeedLite\NetSpeedLite.exe` 由开机自启常驻（Startup 目录 `NetSpeedLite.lnk`，12-08 08:37 启动），与本项目**共用** `%LOCALAPPDATA%\NetSpeedLite\`。两个方向都有污染：
> ① **写侧互踩**：它每秒重写 `etw_stats.json`/`etw_totals.json`，与本采集器的帧落在同一文件，单帧丢失与"累计倒退"都会被误判成新 bug；
> ② **反向杀进程**：它读到 `etw_stop.flag` 就退场（`etw_collector.py:40`），而本程序退出时必然写该 flag（`Pb_EtwShutdown`）→ 只要跑一次 `PulseBar.exe`，正在运行的旧采集器就被停掉。
> 唯一会话名不冲突（旧版 `NetSpeedLiteEtw` vs 新版 `PulseBarEtw`），冲突只在文件层。
> 故取证前必须 `taskkill /IM NetSpeedLite.exe /F`（连带 `NetSpeedLiteEtw.exe`/`NetSpeedLiteMachine.exe`）+ 删除 Startup 里的 `NetSpeedLite.lnk`；`dist\verify_m5.bat` 已内置这两步并开机自检管理员上下文。

## 六、资源测量命令（判过线用）

```powershell
Get-Process pulsebar,pulsebar-etw,pulsebar-hw -ErrorAction SilentlyContinue |
  Select-Object ProcessName,Id,
    @{n='PrivateMB';e={[math]::Round($_.PrivateMemorySize64/1MB,2)}},
    @{n='WS_MB';e={[math]::Round($_.WorkingSet64/1MB,2)}}

Get-CimInstance Win32_PerfFormattedData_PerfProc_Process |
  Where-Object { $_.Name -match '^pulsebar' } |
  Select-Object Name,IDProcess,PrivateBytes,WorkingSet

Get-Item .\PulseBar.exe | ForEach-Object { [math]::Round($_.Length/1KB,1) }
Get-ChildItem .\dist -Recurse -File | Measure-Object Length -Sum |
  ForEach-Object { [math]::Round($_.Sum/1MB,2) }
```

ETW totals schema 校验：
```bash
python -c "import json,os;p=os.path.join(os.environ['LOCALAPPDATA'],'NetSpeedLite','etw_totals.json');d=json.load(open(p));print(sorted(d),len(d['totals']),all(len(v)==2 for v in d['totals'].values()))"
```

## 七、明确不做 / 推迟

- **不在本轮写 C 代码**：本文是计划，落地需另开任务。
- **不默认走 NativeAOT**：本机无 SDK，官方前置 VS2022；新环境验证后再单列里程碑。
- **不碰 WinRing0/MSR**：Defender 报毒 + CVE，风险不可接受。
- **不外推 Win11 结论**：本机 Win10 22H2，Win11 任务栏需实机验证，否则走托盘浮窗备选。
- **不破坏既有 Python 版**：计划全程与现网 `netspeed-lite` 并行开发，回退路径保留 pyetwkit helper。

## 八、复检条件

计划是否合格，用第二节 4 条 bug + 第五节 M1~M6 的验收条件逐条判；任意一条给不出具体命令或数字，即为不合格计划，需回炉。

## 九、验收记录（2026-12-08 实测，逐条带证据坐标）

| 条 | 状态 | 证据（命令输出 / 文件 + 时间） |
|---|---|---|
| M2① | PASS | `selftest_net.txt` 16:34 `NET_OK p95_ms=0.74 rows=264` |
| **M2②** | PASS（差 0.0%） | 同秒对照：`psutil.net_connections(kind='inet')` = tcp4/157 tcp6/14 udp4/36 udp6/22 合计 **229**；本程序 `tables=tcp4/157 tcp6/14 udp4/36 udp6/22` 合计 **229**，四类逐项相等 |
| M2③ | PASS | 同文件 `fixture=on down=1000 up=2000` / `fixture=off ... rc=3` |
| M3① | PASS | `selftest_m3.txt` 16:35 `PROC_OK p95_ms=8.10 nproc=348` |
| M3③ | PASS | 同文件 `SENSOR_OK staleSec=6 cells=------` |
| M3④ | 部分 | `TOTALS_NA totals_skip=1 reason=missing`（selftest 走隔离 state 目录，故 N/A）；解析器本身由单测覆盖 `unit_good=1 unit_bad=1` |
| **M5②（新增断言）** | PASS | `selftest_net.txt` 16:34 `ifcheck=OK hw_rows=1 all_rows=17 dup_ratio=4.000 pred_bad=0` —— 4 个合成行判据 + 真实 `GetIfTable2` 交叉比对，同时把"只跳 loopback 全加虚高 4 倍"锁成可回归项 |
| M5①(生产) | **降级收口** | 四次实测，`Kernel-Network` 事件全零：① 生产路径 30s 逐秒 `cb=0`；② 实时矩阵 5 变体、192MB 自证流量、`bufs=0`；③ 文件模式 `F(EnableFlags=NETWORK_TCPIP)` 落盘 64KB / `G(kw=0x8000000000000010,lvl=4)` 落盘 5504KB，两者 `knEv=0 evNet=0`，回放仅 2 条 EventTrace 元事件；④ 同轮 `J(实时+SYSTEM_LOGGER)` 收到 **633** 条事件（`firstGuid=6a399ae0-4bc6…`）却不是该提供者 → **回调链路本身正常，是本机该提供者未投递**。证据 `%LOCALAPPDATA%\NetSpeedLite\matrix_out.txt` 17:07。**反例存在**：09:49 同一二进制曾收到 `events=1247 pids=8` → 定性为**间歇性**，非"永不发声"，故产品不做硬编码"不可用"，改为运行期判定（见下） |
| M5③ | PASS | stop flag → `enabled=false` 0.11s（12-08 早先实测） |
| M6① | PASS | `PulseBar.exe` 729,845 B < 2.0MB |
| M6② | PASS | dist 内无 `python3.dll`/`clr.dll`/`LibreHardwareMonitor` |
| M6③ | PASS | 主程序 14.7MB WS / 采集器 4.28MB，均 <40MB |
| **M6⑤** | PASS | `pbsend.exe <pid> 2` → 进程消失 **299ms**（阈值 ≤1s）；`TRAY WM_DESTROY` → `message loop exit` → `=== PulseBar exit clean ===` |
| **M6⑥** | PASS | `WM_COMMAND id=12 → interval set=2.00 timer_ms=2000`，`config.json` 落 `"interval": 2`；重启后 `cfg loaded ... interval=2.00 timer_ms=2000` |
| **M6⑦** | PASS | 16:32:55 启动 → 16:43:21 采样：`elapsed_s=625`，进程存活，`private_MB=5.32 ws_MB=16.52`；`CrashDumps` 无 `PulseBar*`，Application 日志 30 分钟内无 1000/1001 事件（无 `0xC0000005`） |
| **M6 发布包** | PASS | `dist/PulseBar-c-0.9.zip` 120,255 B，含 `PulseBar.exe` / `PulseBarEtw.exe` / `README.txt`（含"未做的事"三条） |
| M4⑤ dpi144 | 仍未验 | 需改 150% 缩放并注销重登 |
| **P0/P1 设置窗** | PASS | 托盘菜单「设置…」(id=6) → `PulseBar.Settings` 520x420；四档字号点击生效 |
| **P1 字号生效** | PASS | 点「特大」→ 设置窗 780x630、条子 324x54 封顶为 **240x40**（任务栏 40px）、`config.json font_scale=150`；点「标准」→ 回到 520x420 / 216x36 / `100` |
| **P2 开机自启** | PASS | 勾选 → `settings: autostart=1 rc=0`，`HKCU\...\Run\PulseBar` 存在；取消 → 值被删除（PS `Get-ItemProperty` 复核无此键） |
| M6⑤ 回归 | PASS | 设置窗打开状态下退出 **307ms**（阈值 1s），尾链 `TRAY WM_DESTROY → exit clean` |
| M4① 回归 | PASS | `--selftest=ui` 仍 `UI_OK ... dpi=96 vis=19/15`（216x36 逻辑尺寸断言未破） |

**M2① 的口径修正**：`ifcheck` 里 `all_rows=17 / hw_rows=1`，即旧口径把同一条物理链路重复计 4 次（`dup_ratio=4.000`）。任务栏网速数字在 2026-12-08 之前**一直虚高约 4 倍**，与 ETW 无关，已单独修复。

**P1 字号与 DPI 的关系（2026-12-08 19:20）**：`Pb_S` 现在是 `MulDiv(v * font_scale, dpi, 9600)`——字号档位与系统 DPI 是同一个乘法因子的两个输入。所以 150% 缩放不需要另做一套"适配版 UI"，它等价于 font_scale=150、dpi=144 的同一条路径。**唯一例外是条子**：任务栏只有 40px 高，36×1.5=54 会溢出屏幕底部（实测窗口 y=1400..1454，屏幕高 1440），故 `Pb_BarAttach` 按任务栏高度反算 `bar_scale`（150 → 111，240×40）。

**M5 降级的产品侧落点（2026-12-08 17:11）**：`state.c` 解析 `dbg[6]`（回调入口次数）→ `PbEtwSnap.calls`；`etw.c` 记录 `etwOnTick`；`detail.c` 状态行改为——`etwOn` 且 `calls<=0` 持续 >8s 时显示 **「ETW 已启用 · 本机未返回事件」**，否则仍显示「ETW 精确统计：运行中」。这样间歇性零事件时界面说的是事实，事件恢复后自动回到「运行中」；`Pb_NetSample`（任务栏条）不依赖 ETW，核心网速功能不受影响。

## 十、P3–P5 收口记录（2026-12-08 19:30–19:50）

### 10.1 改了什么

| 项 | 落点 | 内容 |
|---|---|---|
| **P3 防火墙跳转** | `settings.c:Pb_ShellOpenFirewall` + 托盘菜单 id=7 | `ShellExecuteW("wf.msc")`，失败退到 `control.exe /name Microsoft.WindowsFirewall`。只跳转、不代改规则；菜单与按钮文字均带「（需管理员权限）」 |
| **P4 进程右键** | `wndproc.c:Pb_RowMenuShow` + `table.c:Pb_TableRowPid` | 三项：打开文件所在位置 / 任务管理器 / 该进程防火墙规则。右键同时把该行加入选中态（Ctrl 保留多选） |
| **P5 设置页收口** | `settings.c` 重排（520×470） | 新增刷新间隔、温度阈值（暖/热/危，步进 5°C，强制递增）、ETW 开关、工具区（防火墙 / 清理日志 / 恢复默认）、动作结果回显行 |
| **托盘菜单去重** | `tray.c:Pb_MenuShow` | 删掉 4 个刷新档（与设置页重复），菜单变为：网络详情 / 机器监视器 / ETW / 防火墙 / 设置 / 退出 |
| 构建 | `build.bat` | 补回 `-Wall -Wextra`（此前被删），第 31 行中文注释改英文（GBK 代码页下会导致 cmd 误解析） |

新增/改动的公开接口：`Pb_ShellOpenFirewall`、`Pb_RowMenuShow`、`Pb_TableRowPid`、`Pb_Intervals[4]`（间隔档从 tray.c 的 static 提为公共真源）。

### 10.2 验收证据

| 条 | 结果 | 证据 |
|---|---|---|
| 设置页布局 | PASS | `setshot` 抓 `PulseBar.Settings` 514×441 客户区，六组分区无重叠；`--selftest=ui` 不受影响 |
| 温度步进 | PASS | 点暖 `+` → `config.json temp_warm=65`；边界强制 `warm<hot<crit` 各留 5°C |
| 间隔切换 | PASS | 点 `5 秒` → `"interval": 5` |
| 清理日志 | PASS | `app_run.log` `19:38:35 settings: log clean removed=1`（etw_run.log 被删；app_run.log 被本进程占用后自动重建） |
| 恢复默认 | PASS | 点按钮 → `temp 60/70/85 + interval 1 + font_scale 100`，状态行回显「已恢复默认（字号 / 间隔 / 温度）」 |
| P3 防火墙 | PASS | 点「防火墙规则…」→ `19:39:28 firewall: shell rc=42`；`mmc` 进程 62788 标题「高级安全 Windows Defender 防火墙」（由系统 autoElevate 提权启动） |
| 托盘菜单 | PASS | 截图 6 项：网络详情 / 机器监视器 / 〔分隔〕ETW / 〔分隔〕防火墙 / 设置 / 退出，**无 4 个刷新档** |
| 右键菜单 | PASS | `rowprobe` 发右键 → 弹出 292×101 菜单，三项文字与灰态正确（见下） |
| 标题兜底 | PASS | 首行 pid=14640（会话 0）标题显示 `steamcommunity_302.cli.exe · PID 14640 · 受保护进程`；此前只显示 `?` |
| 打开文件位置 | PASS | 微信行（pid 50756）→ `19:43:14 row menu open: pid=50756 hr=0x00000000`，`enumwin` 新增 `CabinetWClass` 窗口「Weixin」 |
| 任务管理器 | PASS | 同菜单点第二项 → `cmd=1002`，`Taskmgr` 新进程 67220（19:43:28） |

### 10.3 两个踩到的坑（留证）

1. **`explorer.exe /select,"path"` 静默失败**：`19:42:05 cmd=1001` 已执行、`ShellExecute` 返回值正常，但 `enumwin` 里没有任何新窗口。原因是该写法靠 DDE 通知已有 explorer 实例，跨完整性时不生效。改用 `ILCreateFromPathW + SHOpenFolderAndSelectItems`（返回 `hr=S_OK` 后窗口立现），`explorer /select` 只作为失败兜底。
2. **连接表里的进程名是 `"?"` 而不是空串**：`netmon.c:Pb_LookupName` 在 `ACCESS_DENIED` 时写 `L"?"`、找不到时写 `L"(已退出)"`。右键菜单原先只判 `name[0]==0`，所以兜底永不触发。现改为三种情况都重取：映像路径文件名 → ToolHelp 快照（`CreateToolhelp32Snapshot` 不打开目标进程，会话 0 也能读到）。

### 10.4 能力边界（不是 bug）

- **会话 0 / 提权进程取不到映像路径**：`OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION)` 返回 `err=5`。实测本机首屏 8 行里有 6 行是这种（steamcommunity_302、cpolar、svchost、System），菜单标题标「受保护进程」，「打开文件所在位置」相应灰掉，另两项仍可用。
- **wf.msc 打开即提权**：系统对 mmc 的管理单元有 autoElevate，普通权限关不掉（`Stop-Process` 被拒）。这是系统行为，程序不介入。
- **「该进程防火墙规则」只能跳到整机规则表**：Windows 防火墙没有"按 PID 定位规则行"的公开接口，wf.msc 打开后仍需用户自己找程序。

### 10.5 本次没做

- `--selftest=settings`（设置页自动化自检）未加；当前靠探针点击 + 截图验收。
- `--dpi-sim=144` 未加，150% 缩放仍走真机改缩放那条路。
- 托盘菜单的键盘唤起（VK_APPS）未接，只有鼠标右键。
- 旧 Python 版遗留的 `shell:startup\NetSpeedLite.lnk` 未删（等确认）。

## 十一、P5 遗留项收口（2026-12-08 20:00–20:15）→ v1.0

### 11.1 补掉的三项

| 项 | 落点 | 做法 |
|---|---|---|
| **`--dpi-sim=N`** | `bar.c:g_dpiSim` + `Pb_DpiInit` 末尾覆盖 | 只改 `app->dpi` 这个乘子，不动进程 DPI 感知。这样在 96dpi 机器上按 144 跑一遍，能验所有 `Pb_S` 几何与 `Pb_BarAttach` 的封顶分支 |
| **`--selftest=dpi`** | `main.c:Pb_DpiSelftest`（mode 10） | 输出条子物理尺寸、反算逻辑尺寸、`bar_scale`、是否被 clamp、设置窗期望尺寸、屏幕尺寸、是否溢出 |
| **`--selftest=settings`** | `settings.c:Pb_SettingsSelfCheck` + `main.c`（mode 11） | 四档字号各跑一遍：20 个控件是否都在客户区内、中心点是否 `SetHit` 命中自身 |
| **VK_APPS** | `wndproc.c` WM_KEYDOWN | 键盘唤起右键菜单：优先选中行 → 悬停行 → 首可见行 |

### 11.2 验收证据（全部 rc=0）

| 命令 | 输出 |
|---|---|
| `--selftest=settings` | `SETTINGS_OK dpi=96 client=514x441 rects=20 bad=0 hit=20/20`，四档 514×441 / 592×512 / 670×582 / 774×676 全 PASS |
| `--selftest=settings --dpi-sim=144` | `SETTINGS_OK dpi=144`，四档 774×676 / 891×782 / 1008×888 / 1164×1029 全 PASS |
| `--selftest=dpi` | `DPI_OK dpi=96 bar=216x36 logical=216x36 bar_scale=100 clamped=0 set=520x470 screen=2560x1440 overflow=0` |
| `--selftest=dpi --dpi-sim=144` | `DPI_OK dpi=144 bar=240x40 logical=160x27 bar_scale=74 clamped=1 set=780x705 overflow=0` |
| 字号 150 + `--dpi-sim=144`（1.5×1.5 极限） | `DPI_OK bar=240x40 clamped=1 set=1170x1058 overflow=0`——**双重放大下条子仍是 240×40 不越屏** |
| `--selftest=ui` / `--selftest=ui --dpi-sim=144` | 两个都 `UI_OK`，后者 `bar=240x40 client=1604x1029 dpi_sim=144` |
| `--selftest=m1` / `net` / `proc` | `M1_OK` / `NET_OK p95=0.71ms rows=233` / `PROC_OK p95=8.70ms nproc=342` |
| VK_APPS 实测 | `rowprobe apps` → 菜单 409×101 弹出，标题 `steamcommunity_302.cli.exe · PID 14640 · 受保护进程`，三项齐、打开位置灰 |

### 11.3 关键结论：条子尺寸的最终语义

`--dpi-sim=144` 把这件事量化了：

- 96dpi：`bar_scale=100` → 216×36，逻辑值 = 设计值。
- 144dpi：`bar_scale` 被压到 **74** → 240×40，反算逻辑值 160×27（不是 216×36）。
- 字号 150 + 144dpi：`bar_scale` 仍是 74 → 同样 240×40。

即**任务栏高度是硬约束，条子宽度随高度等比收缩**。所以 `ui` 自检在 sim 模式下取消了"逻辑值必须等于设计值"这条判据（改判"尺寸有效非零"），否则会把正确行为判成回归。

### 11.4 两个踩到的坑

1. **溢出判据用错了参照系**：首版用 `SPI_GETWORKAREA` 判 `rb.bottom > wa.bottom`，结果 96dpi 正常状态也报 `overflow=1`——因为任务栏不属于工作区，条子本来就在工作区外面。改用 `SM_CXSCREEN / SM_CYSCREEN`。
2. **`mode >= 6` 吞掉了新入口**：分发用的是 `if (mode >= 6) return Pb_EtwSelftest(mode);`，新加的 10/11 会被当成 ETW 自检跑。改成 `mode >= 6 && mode <= 9`。

### 11.5 本次仍没做

- **真机 150% 缩放观感验收**：`--dpi-sim` 只验乘子和 clamp，不验字体渲染、图标清晰度、任务栏激活态。要验必须改显示缩放并注销。
- 托盘菜单的键盘唤起（全局热键）未做；VK_APPS 只在详情窗里生效。
- 旧 Python 版 `shell:startup\NetSpeedLite.lnk` 未删（等确认）。

## 十二、v1.1：机器监视器补数值 + 防火墙规则定位（2026-12-08 20:19–20:40）

### 12.1 三个用户报告的根因

| 报告 | 根因 | 结论 |
|---|---|---|
| 机器监视器全 `-` | C 版只读 `machine_stats.json`，而该文件是 Python 版采集器写的，C 版没有采集器 → 永久无数据 | 真 bug（架构缺口），已改成本地采样 |
| 启动就自动开精确流量统计 | 代码里没有任何自动调用；`app_run.log` 20:14:46 有 `WM_COMMAND id=3`（菜单"启用"项） | 不是自启，是菜单命令触发 |
| 防火墙只跳到规则主界面 | `wf.msc` 没有"按程序定位"的命令行参数 | 自己用 COM 枚举，已实现 |

### 12.2 本地采样（`sensor.c`）

| 量 | 来源 | 备注 |
|---|---|---|
| CPU 负载 | `GetSystemTimes` 差分（kernel 已含 idle，不能再加） | 首次无基线 → 补一次 `Sleep(120)` 再采 |
| GPU 负载 | PDH `\GPU Engine(*)\Utilization Percentage` | 按 `engtype_` 分组求和取最大组，直接全加会 >100 |
| 内存 已用/总量 | `GlobalMemoryStatusEx` | **必须除 1073741824 转 GB**，契约是 GB |
| 温度 / 功率 / 显存 | `machine_stats.json`（有值才覆盖） | 需 Ring0 驱动，保持 `-` |

`Pb_SensorSample` 现在恒返回 0（本地数据永远可用），`sensorsValid` 不再依赖外部文件。
机器监视器状态行改成三态：`机器传感器未启用` / `负载为本地采样 · 本机无温度源（需驱动）` / `机器采集器运行中`。

条子（`bar.c`）显示语义随之调整：温度与功率都拿不到时不再画两格 `-`，直接把负载写在标签后 —— `CPU 12%` 而不是 `CPU - - 12%`。

### 12.3 防火墙规则定位（`fwrule.c`，新增）

- `INetFwPolicy2::get_Rules` → `_NewEnum` → 逐条 `INetFwRule::get_ApplicationName` 与目标 exe 比对。
- 匹配前规范化：去引号、`ExpandEnvironmentStringsW` 展开 `%SystemRoot%`、正反斜杠统一、`_wcsicmp` 大小写不敏感。
- 自绘窗口（`PulseBar.FwRule`，640×460）：路径 / `扫描 N 条规则，匹配 M 条` / 四列表格（方向·动作·状态·名称）/ 底部说明 + 两个按钮。
- 动作枚举是 **BLOCK=0 / ALLOW=1**（不是 1/2，首版按 1/2 写，四条规则全显示错）。
- 三种空态分开：`-2` 路径不可读（受保护进程）/ `<0` 读取失败 / `0` 没有规则。
- 菜单项去掉了「（需管理员权限）」——读规则不需要提权。

### 12.4 验收证据

```
FW_QUERY n=4 scanned=1646 path=C:/Users/YAMA/AppData/Local/Programs/WorkBuddy/versions/5.12.3/WorkBuddy-app.exe
FW_QUERY n=0 scanned=1646 path=...\dist\PulseBar.exe        ← 自身确实没有规则
fwdump: total=1646 distinct=24                              ← 枚举本身读到 1646 条
```

截图 `_probe/fwwin6.png`：4 行 = 入站/阻止/启用 ×2、入站/允许/启用 ×2，颜色红/绿正确。
截图 `_probe/mach3_top.png`：`负载 CPU/GPU 6% / 18%`、`内存 20.2 GB / 32.0 GB · 63%`。
截图 `_probe/bar2.png`：`↓126K ↑33K | CPU 12% | GPU 10%`。

### 12.5 顺带修掉的两个判据缺陷

1. **M1/UI 的条子尺寸判据用错函数**：原来比 `Pb_S(PB_BAR_W)`（dpi × 字号），实际条子走 `Pb_SB`（再加任务栏封顶）。字号 130 时 `Pb_S`=280 而实际 240 → 恒 FAIL。改比 `Pb_SB`。
2. **`Pb_FwQuery` 的 GUID 未实例化**：`netfw.h` 的 `DEFINE_GUID` 默认只是 extern，链接报 `undefined reference to CLSID_NetFwPolicy2`。在本 TU 里 `#define INITGUID` + `#include <initguid.h>` 解决，不引入 `-luuid` 依赖。

### 12.6 已知限制（如实）

- 受保护进程（会话 0 / 提权）读不到映像路径 → 规则窗显示「路径不可读」，无法按程序匹配。这是权限模型。
- 防火墙规则只读展示；新建/修改仍需跳 `wf.msc`（需管理员）。
- 温度/功率仍为空，需要 Ring0 驱动，按计划不做。
- 右键菜单第三项的真机点击链路由 `TrackPopupMenu` 返回 cmd 后分发，自动化脚本模拟的点击无法命中菜单项（菜单不建立鼠标捕获），只能验到"命令分发后能开窗"。
