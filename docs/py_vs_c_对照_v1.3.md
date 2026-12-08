# py 版 vs C 版功能对照清单（v1.3）

对照基准：`netspeed_lite.py`（105,057 B，12-04 13:15）与 C 版 `c_port/`（正式版 v1.3）。
行号为 py 版源文件坐标。结论分两类：**漏项**（py 有 C 没有）与**可复用**（C 已实现、或 py 现成资产 C 可直接用）。
本轮只出清单、不据此处改代码；要补哪几项由本人挑。
v1.3 已完成打包（见 `正式版_v1.3/`），表中标记的"漏项已补"三项（ETW 自启可选、字体可选中、规则端口列）均已落地并通过自检。

## 一、总览

| 领域 | py 实现 | C 版 v1.3 | 判定 |
|---|---|---|---|
| 网速采样（真接口口径） | `SpeedMonitor.sample :683` | `Pb_NetSample` / `Pb_IfCounted` | 可复用：已对齐 |
| 连接按 PID 聚合 | `ConnWatcher.sample :752` | `Pb_ConnRows` | 可复用：已对齐 |
| 公网/私网判断 | `is_public :654` | `Pb_V4Public/Pb_V6Public`（netmon.c:431/443） | 可复用：已对齐 |
| 进程名/图标/WorkingSet | `ProcSampler.sample :837`、`get_proc_icon :1286` | `Pb_ProcSample` + `Pb_IconPrefetch` | 可复用：已对齐 |
| ETW 精确流量（独立提权进程） | `etw_collector.py` + `:553/:581` | `PulseBarEtw.exe` + `Pb_EtwStart/Stop/Poll` | 可复用：已对齐 |
| 机器温度采集 | `machine_collector.py` + `:618/:645` | `NetSpeedLiteMachine.exe` + `Pb_Machine*` | 可复用：已对齐 |
| 自启精确流量 | `_auto_start_etw :2285`（**无条件拉起**） | `etw_auto` 开关（默认关，勾选才拉） | 漏项已补：C 版做成可选，更保守 |
| 字体可选中/复制 | `copy_selection :1811`（Ctrl+C 复制整行，非逐字） | `seltext.c` 字符级拖选，四窗共用 | 漏项已补：C 版更强（逐字） |
| 开机自启 | py 无 UI 开关 | 设置窗 `Pb_AutostartSet`（HKCU Run） | C 版独有 |
| 字号缩放 | py 无 | 四档 100/115/130/150 `Pb_UiScaleApply` | C 版独有 |
| 防火墙规则定位 | py 无 | `fwrule.c` 按程序路径枚举 + 端口/协议/地址（v1.3 扩展） | C 版独有 |

## 二、漏项（py 有，C 版没有或不同）

1. **快捷方式生成器** `make_shortcuts.py`（整文件，3,569 B）
   py 用 IShellLinkW 直接建 `.lnk`，指向打包 exe，带图标与工作目录。C 版没有等价物，也没有桌面/开始菜单快捷方式入口。
   影响：C 版安装后只能手动建快捷方式；开机自启走 HKCU Run，不依赖 .lnk（且会去重 Startup 下的旧 .lnk）。
   复用建议：低优先。`make_shortcuts.py` 是 py 打包期工具，不是运行时功能；C 版若要"创建桌面快捷方式"按钮，可参考其 COM 写法。

2. **托盘左键双击 = 打开网络详情** `wndproc :2049` 区（py `PB_TRAY_MSG` 处理 `WM_LBUTTONDBLCLK`）
   py：托盘图标**左键单击**切换网络详情，`WM_LBUTTONDBLCLK` 也进详情；C 版托盘只处理右键菜单（`Pb_MenuShow`），没有左键单击/双击直接开详情。
   影响：C 版用户必须右键→菜单才能开详情，步骤多一步。
   复用建议：中优先。C 版 `Pb_MsgWndProc :174-181` 已有 `PB_TRAY_MSG` 分支骨架，加 `WM_LBUTTONDBLCLK → Pb_DetailToggle(NET)` 即可，改动小。

3. **打包时资源随 exe 走** `netspeed_lite.py:25-30`（PyInstaller onedir，配置/图标放 exe 根目录）
   py 用 `BASE` 定位资源；C 版配置/状态已放 `%LOCALAPPDATA%\NetSpeedLite`（`Pb_StateDir`），但采集器 exe 需与 PulseBar.exe **同目录**（`MachineExePath`/`EtwExePath` 用 GetModuleFileName 同目录拼）。
   影响：C 版三个 exe 必须同目录，拆散会报"采集器 exe 不存在"。
   复用建议：已由打包清单（MANIFEST）保证，无需改代码。

4. **窗口位置记忆** py `create` 用固定 x/y（180/140、240/190），C 版也固定（detail.c `Pb_DetailCreate`）。两边都**没有**记忆上次位置/尺寸。此项非漏项，是两边共同缺口，列出以免误判。

## 三、可复用（py 现成、C 已接或可直接搬）

1. **temperature 卡片脚注口径** `Pb_CardFoot`（detail.c:222）逐条对应 py `_card_foot :422`；文案"跨重启连续累计/本次进程内累计"两边一致。已复用。
2. **格式化函数** `Pb_FormatSpeedFull/Bar`、`Pb_FmtRateC/Pb_FmtBytesC` 对应 py `format_speed :452`/`speed_short :463`/`fmt_rate_c :484`/`fmt_bytes_c :494`。已复用。
3. **托盘 tip 与菜单同源** `Pb_TipUpdate`（tray.c:13）对应 py 的 interval 文案；两边都用同一 label 函数，杜绝两处格式串。已复用。
4. **温度阈值配色** `Pb_TempColor4` 对应 py `temp_color4 :428`。已复用。
5. **进程快照字段口径** C 版 `PbProcRow.ws` 对齐 py psutil `rss`（内存笔记已记），`create` 与 PID 组成 prev 键。已复用。
6. **ETW 状态文件协议** `etw_stats.json` 字段（totals/rates/names/since）C 版 `Pb_EtwRead` 与 py `read_etw_state :533` 同 schema；flag 协议（stop/reset）同目录同命名。已复用。
7. **机器采集协议** `machine_stats.json` + `machine_stop.flag` C 版直接读 py 采集器产物（`sensor.c`），无重复造轮子。已复用。

## 四、C 版相对 py 的增强（反方向，避免误判为漏项）

- 设置窗 UI（字号/自启/间隔/温度阈值/ETW 自启/机器温度/防火墙/清理日志/恢复默认）：py 全无，C 版独有。
- 开机自启 HKCU Run + Startup .lnk 去重：py 无，C 版独有。
- 进程行右键三菜单（打开文件位置/任务管理器/该进程防火墙规则）：py 无，C 版独有。
- 字符级拖选复制 + 端口/协议/地址规则列：py 无（py 仅整行复制），C 版独有。
- 完整自检体系（m1/net/proc/ui/dpi/settings/fw/etwauto）：py 无，C 版独有。

## 五、结论与建议

- **真正值得补的漏项只有一个**：托盘左键双击开详情（第 2 项），改动小、体验提升明显。
- **其余漏项**（快捷方式生成器）属打包期工具，不是运行时功能，不建议在 C 版补。
- **所有核心运行逻辑 py→C 已全部对齐并复用**，无功能缺口；温度/功率的 Ring0 限制是硬件口径问题，两版一致，非迁移漏项。
