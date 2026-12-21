#ifndef VITALS_H
#define VITALS_H

#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601   /* Win7+：QueryFullProcessImageNameW 需要 */
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x06010000  /* NDIS 6 / MIB_IF_TABLE2 需要 */
#endif
#include <winsock2.h>             /* AF_INET/AF_INET6，必须在 windows.h 前 */
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
/* mingw 8.1 的 shellapi.h 在本项目的宏组合下不声明它（BOOL 与 int 同宽，
   运行时无差异，这里显式补一条只为消掉 -Wimplicit-function-declaration） */
BOOL WINAPI IsUserAnAdmin(void);
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
#include <string.h>

/* 逻辑像素，必须与 Python 版 BAR_W/BAR_H 一致 */
#define PB_BAR_W   216
#define PB_BAR_H   36
#define PB_DETAIL_W 1080
#define PB_DETAIL_H 712

#define PB_CLASS_BAR    L"Vitals.Bar"
#define PB_CLASS_DETAIL L"Vitals.Detail"
#define PB_CLASS_SETTINGS L"Vitals.Settings"
#define PB_CLASS_FWRULE   L"Vitals.FwRule"

/* 设置窗（96dpi 逻辑像素，随 Pb_S 一起放大） */
#define PB_SET_W        520
#define PB_SET_H        510   /* P6 加高 40 给"机器温度"一节；含标题栏，客户区约 481 */
#define PB_FONT_SCALE_N 4

/* 详情窗布局（96dpi 逻辑像素，绘制前乘 dpi/96；全部来自 netspeed_lite.py :335-395） */
#define PB_TABLE_X      20
#define PB_TABLE_W      1040
#define PB_HEADER_H     16
#define PB_ROW_H        20
#define PB_ROW_NET      180
#define PB_ROW_MACH     180
/* v0.1 纵向节奏重排：4 主卡(72..136) → 指标带(148..174) → 工具行(180..206，搜索框与排序按钮)
   → 表格(212..632)。原先机器窗第二排 4 张等大卡占 236..300，一屏只放得下 15 行；
   压成一条指标带后，两窗表格都从 212 起，可视行数 19/15 → 20。 */
#define PB_TY_NET       214
#define PB_TH_NET       418
#define PB_TY_MACH      214
#define PB_TH_MACH      418
#define PB_STRIP_Y      148
#define PB_STRIP_H      26
#define PB_SORT_X       562
#define PB_SORT_W       66
#define PB_SORT_H       26
#define PB_SORT_GAP     6
#define PB_FILTER_W     54
#define PB_FILTER_X     357
#define PB_FILTER_SEP_X 549
#define PB_STATUS_Y     644
#define PB_STATUS_TY    653
#define PB_CARD_TOP1    72
#define PB_CARD_W       248
#define PB_CARD_H       64
#define PB_CARD_STEP    264

/* 卡片底部迷你曲线：最近 60 个采样点（默认 1s 一点 = 60 秒）。
   只存值、按窗口内最大值归一，历史不进磁盘。 */
#define PB_SPARK_N      60
typedef struct PbSpark {
    float v[PB_SPARK_N];
    int   n;        /* 已存样本数（<= PB_SPARK_N） */
    int   head;     /* 下一个写入槽 */
    float max;      /* 当前窗口最大值，绘图用 */
} PbSpark;

/* 卡片与曲线的对应关系（下标即 PbSpark 数组下标，-1 表示这条卡不带曲线） */
enum { PB_SPK_DOWN, PB_SPK_UP, PB_SPK_CPU, PB_SPK_GPU, PB_SPK_RAM, PB_SPK_COUNT };
void Pb_SparkPush(PbSpark *s, double v);

#define PB_ID_SEARCH      100
#define PB_ID_SORT_BASE   200
#define PB_ID_FILTER_BASE 220
#define PB_WM_PROCDATA    (WM_APP + 2)

/* netmon.c：M2 网络快照（须在 PbApp 之前定义） */
typedef struct PbCfg {
    double temp_warm, temp_hot, temp_crit;
    double interval;
    /* P1：字号档位百分比（100/115/130/150）。Pb_S 与字体高度都乘它，
       所以"字号变 → 整个界面跟着变大"，不另做一套 DPI 适配。 */
    int    font_scale;
    int    etw_auto;    /* 启动时自动拉起精确流量统计采集器（0/1，默认关） */
    int    bar_x, bar_y;/* 浮窗兜底模式的拖动记忆位置（屏幕物理坐标）；-1=未保存，自动贴右下角 */
    int    bar_mode;    /* 0=自动(Win11+ 停靠浮窗/旧系统嵌入) 1=强制嵌入 2=强制悬浮 */
} PbCfg;

typedef struct PbNet {
    uint64_t  inOctets, outOctets;
    double    down, up;
    double    peakDown, peakUp;
    uint64_t  totalDown, totalUp;
    ULONGLONG tick;
    int       ifCount;
    int       connRows;
    int       lastError;
} PbNet;

/* sensor.c：M3 传感器（NaN = null / 不可用） */
typedef struct PbSensors {
    double cpu_temp, cpu_power, cpu_load;
    double gpu_temp, gpu_power, gpu_load, gpu_mem_used;
    double ram_used, ram_total, ram_load;
    DWORD  ageMs;      /* 文件 mtime 年龄，仅诊断，不参与 stale 判定 */
    int    staleSec;   /* |now - JSON.updated| 秒，>5 失效 */
    BOOL   enabled, ok, admin;
} PbSensors;

/* proc.c：M3 进程快照（worker 产出，UI 只读） */
typedef struct PbProcRow {
    DWORD    pid;
    WCHAR    name[260];
    uint64_t ws, priv, ioR, ioW;   /* ws = WorkingSetSize（对齐 psutil rss） */
    uint64_t create;               /* CreationTime，与 PID 组成 prev 键 */
    double   cpu, rateR, rateW;
    BOOL     ioOK, timesOK;
} PbProcRow;
typedef struct PbProcSnap {
    PbProcRow *rows;
    int       n;
    int       openFail, wsZero;    /* 打不开的进程数 / ws=0 的行数 */
    int       firstOpenErr;        /* 首个 OpenProcess 失败码 */
    uint64_t  totalWs;
    double    elapsedMs;
    int       lastError;
} PbProcSnap;

/* netmon.c：M4 连接表按 PID 聚合（对齐 ConnWatcher.sample :752-822） */
#define PB_MAX_CONN 300
#define PB_MAX_PANE_ROWS 512
#define PB_SORT_N   7
#define PB_FILTER_N 3

typedef struct PbConnRow {
    DWORD    pid;
    WCHAR    name[260];
    int      n;          /* 连接数 */
    int      delta;      /* Δ连接 */
    int      ext;        /* 有公网远端 */
    int      isNew;      /* 出现新端点 */
    int      alive;
    WCHAR    ep[64];     /* 主要远端 */
    double   down, up;   /* ETW 速率：M5 前恒 0，单元格显示 '-' */
    uint64_t tdown, tup;
} PbConnRow;
typedef struct PbConnSnap {
    PbConnRow rows[PB_MAX_CONN];
    int n;
    int totalConn, totalPid;
    int lastError;
} PbConnSnap;

/* 表格列：(表头, 宽, 对齐 0=l/1=r, 键) */
typedef struct PbCol {
    const WCHAR *label;
    int          w;
    int          align;
    const char  *key;
} PbCol;

#define PB_KIND_NET 0
#define PB_KIND_MACH 1

typedef struct PbPane {
    int       kind;
    int       dpi;                 /* 创建时 DPI，用于重算缩放 */
    void     *app;                 /* PbApp*：窗口过程从 pane 反查 */
    HWND      hwnd, hSearch;
    HWND      sortBtn[PB_SORT_N], filterBtn[PB_FILTER_N];
    int       nSort, nFilter;
    int       view[PB_MAX_PANE_ROWS];
    int       viewN;
    unsigned char sel[PB_MAX_PANE_ROWS];
    int       selCount;
    int       scroll, hoverRow;
    int       sortKey, sortDesc, filterMode;  /* filterMode 0=全部 1=活跃(有名字且活着) 2=未识别(名字没解析出来) */
    DWORD     pidFilter;     /* 0=不筛；非 0 只看该 PID（右键「只看此进程」），比跳外部工具可靠 */
    WCHAR     search[128];
    WCHAR     statusLeft[160];
    BOOL      sampling, visible;
    int       btnState[PB_SORT_N + PB_FILTER_N];  /* 0 normal 1 hover 2 down */
    int       hoverBtn;
    int       charW;               /* Consolas 字符宽（96dpi 基准，绘制时再乘 scale） */
} PbPane;

/* ---- M5：ETW 采集器（独立提权进程）文件协议快照 ----
   与 Python 版 etw_stats.json 字段一一对应，主程序只读文件、从不直接收事件 */
typedef struct PbEtwRow {
    DWORD  pid;
    double down, up;          /* totals：累计字节 */
    double rateDown, rateUp;  /* rates：瞬时 B/s */
} PbEtwRow;

typedef struct PbEtwSnap {
    BOOL     enabled;
    WCHAR    updated[16];     /* HH:MM:SS（采集器本地时间，仅用于显示） */
    WCHAR    since[24];       /* 累计起点 */
    WCHAR    err[64];         /* 采集器自报的启动失败原因（start_rc=N） */
    PbEtwRow *rows;
    int      n, cap;
    long     calls;           /* dbg[6] = 回调入口次数；0 = 采集器一起事件都没收到 */
    int      srcEstats;       /* "src":"estats" —— 走的 ESTATS 备用源（仅 TCP，非 ETW） */
    ULONGLONG seenTick;       /* 主程序读到它的本机 tick：5s 过期判据用这个，不用 HH:MM:SS */
} PbEtwSnap;

/* 时延常量集中在这里：UI 里禁止出现字面量，否则调一处必然漏另一处 */
#define PB_ETW_WARN_MS   4000ULL   /* 失败强调段（带原因、ORANGE）时长 */
#define PB_ETW_BOOT_MS   8000ULL   /* 已授权后等待首帧的上限 */
#define PB_ETW_STALE_MS  5000ULL   /* 帧过期阈值，与 Python read_etw_state 口径一致 */

/* 字体/画刷编号（Pb_AppFont* / Pb_AppBrush*） */
#define PB_F_BAR    0
#define PB_F_TITLE  1
#define PB_F_NUM15  2
#define PB_F_NOTE   3
#define PB_F_TINY   4
#define PB_F_THEAD  5
#define PB_F_EMPTY  6
#define PB_F_ROW    7
#define PB_F_TABLE  8
#define PB_F_SEARCH 9
#define PB_F_COUNT  10

#define PB_BR_BG     0
#define PB_BR_CARD   1
#define PB_BR_CARD2  2
#define PB_BR_STROKE 3
#define PB_BR_GROUP  4
#define PB_BR_SEL    5
#define PB_BR_ACCENT 6
#define PB_BR_GREEN  7
#define PB_BR_ORANGE 8
#define PB_BR_BLUE   9
#define PB_BR_PURPLE 10
#define PB_BR_TEXT   11
#define PB_BR_COUNT  12

typedef struct PbApp {
    HINSTANCE hInst;
    PbNet     net;           /* M2 网络快照 */
    PbSensors sensors;       /* M3 传感器快照：worker 写，UI 只读 */
    PbSpark   spark[PB_SPK_COUNT];  /* 卡片迷你曲线（60 点滚动窗口） */
    BOOL      sensorsValid;  /* FALSE = 整帧失效，8 格全 '-' */
    PbCfg     cfg;           /* 温度阈值 60/70/85 */
    PbProcSnap proc;         /* M3 进程快照：worker 发布，UI 只读 */
    PbConnSnap conns;        /* M4 连接行聚合 */
    PbPane    panes[2];      /* 0=net 1=machine */
    HWND      hwndMsg;        /* message-only 窗口，承载托盘消息 */
    HWND      hwndBar;        /* 任务栏状态框（嵌入或浮动） */
    HWND      hwndDetailNet;  /* 网络详情窗（M4 填充） */
    HWND      hwndDetailMach; /* 机器详情窗（M4 填充） */
    HWND      hwndSettings;   /* 设置窗（P0，按需创建，关闭只隐藏） */
    NOTIFYICONDATAW nid;
    BOOL      trayAdded;
    BOOL      trayIconOwned;  /* TRUE=LoadImage 自建可销毁；FALSE=系统共享图标 */
    BOOL      attached;       /* TRUE = 成功嵌入任务栏；FALSE = 浮动 */
    BOOL      selftest;
    float     dpiScale;
    int       dpi;            /* 96 / 120 / 144 ... */
    int       bar_scale;      /* 条子自己的字号档位（%）：字号特大时按任务栏高度封顶 */
    int       barX;           /* 已定位时的 x（任务栏客户区坐标）；-1=未定位，供 Pb_BarFollow 复核 */

    /* 任务栏自愈 / 浮窗兜底 / 跟随去抖（2026-12-20） */
    BOOL      floating;       /* TRUE=当前为脱离任务栏的置顶浮窗；与 attached 互斥 */
    BOOL      dockFloat;      /* TRUE=用户/系统选择的常驻停靠浮窗，不自动回嵌（区别于 explorer 故障临时兜底） */
    ULONGLONG barRetryTick;   /* 上次尝试重连/重建任务栏窗口的时刻（GetTickCount64） */
    ULONGLONG barLostTick;    /* 首次检测到任务栏/父窗口丢失的时刻；0=正常 */
    int       followCandX;    /* 去抖中的候选 x */
    ULONGLONG followCandSince;/* 候选 x 首次出现的时刻；0=候选已稳定落地或无偏移 */
    ULONGLONG lastMoveTick;   /* 上次真正 SetWindowPos 移动的时刻，用于回弹抑制 */
    ULONGLONG lastDiagTick;   /* 托盘子窗口诊断日志限频 */
    BOOL      barDragging;    /* 浮窗正在被鼠标拖动 */
    BOOL      barDragMoved;   /* 本次按下后是否真的拖过（用于抑制松手时的点击） */
    POINT     barDragOff;     /* 拖动时光标相对窗口左上角的偏移 */

    /* M4：窗口级字体/画刷缓存（WM_CREATE 建、WM_DESTROY 毁、DPI 变更重建） */
    HFONT     fonts[PB_F_COUNT];
    HBRUSH    brushes[PB_BR_COUNT];
    HPEN      pens[3];        /* 0 stroke 1 text 2 null(stock) */

    /* M4：worker 线程（进程采样）+ 快照所有权转移 */
    HANDLE    hWorker;
    volatile LONG workerStop;
    BOOL      workerHung;     /* join 超时已强杀：CS/共享内存不可再释放 */
    CRITICAL_SECTION procLock;
    PbProcSnap procShared;    /* worker 写入、UI 取走后清空 rows */
    PbProcSnap procUi;        /* UI 私有副本，绘制只读这个 */
    LONG      workerTicks;    /* worker 完成轮数 */
    LONG      msg2Seen;       /* UI 收到 WM_APP+2 次数 */

    /* M5：ETW 精确流量（采集器独立提权进程，靠文件通信） */
    PbEtwSnap etw;            /* 最新快照；etwOn 由它派生 */
    BOOL      etwOn;          /* TRUE = 最近一次读取在 5s 内且 enabled */
    BOOL      etwRequested;   /* 已 ShellExecute runas，等待首次 enabled=true */
    BOOL      etwJustOn;      /* 刚转为运行中：状态行回执只活一帧，不许每 tick 重播 */
    BOOL      etwStopping;    /* 主动停止中：掉线不报"采集器已断开" */
    int       etwReason;      /* PB_ETW_R_*：失败原因；决定菜单是"可重试"还是"灰" */
    ULONGLONG etwReqTick;     /* 请求时刻：>8s 仍无 enabled 视为启动失败 */
    ULONGLONG etwOnTick;      /* 转成"运行中"的时刻：判"启用了却收不到事件"用 */
    WCHAR     etwMsg[64];     /* 0~4s 的告警短句（含错误码） */
    WCHAR     etwMsg2[64];    /* 4s 后的常驻灰句，用户不会错过 */
    ULONGLONG etwMsgTick;

    /* M4：selftest 真实事件计数 */
    LONG      drawItemCount;  /* 真实 WM_DRAWITEM 次数 */
    LONG      gradientOk, gradientFail;
    LONG      editChangeCount;
    uint64_t  physTotal;       /* GlobalMemoryStatusEx.ullTotalPhys，mem_pct 分母 */
    WCHAR     netUpdated[16];  /* HH:MM:SS */
    WCHAR     procUpdated[16];
    WCHAR     copyMsg[64];     /* 复制失败提示，2s 后自动清 */
    ULONGLONG copyMsgTick;
} PbApp;

/* netmon.c */
void  Pb_NetInit(PbNet *n);
BOOL  Pb_NetSample(PbNet *n);
int   Pb_ConnSample(PbNet *n);
int   Pb_NetSelftest(int iterations);
/* M4：按 PID 聚合连接行（名字/端点/活死/NEW/Δ），供表格消费 */
int   Pb_ConnRows(PbConnSnap *out);

/* state.c：M2 fixture 只读桥（生产路径永不读） */
#define PB_FIXTURE_REALPATH 1
#define PB_FIXTURE_BADJSON  2
#define PB_FIXTURE_MISSING  3
void  Pb_StateDir(WCHAR *dir, DWORD cch);
void  Pb_StateSetDir(const WCHAR *dir); /* --data-dir/VITALS_HOME：便携/灰度独立状态目录 */
BOOL  Pb_StateIsCustom(void);
/* v0.1 改名：%LOCALAPPDATA%\NetSpeedLite → \Vitals。启动最早调用一次，
   把旧目录里的状态文件搬过来（不覆盖新文件，搬空的旧目录才删除）。 */
void  Pb_StateMigrate(void);
int   Pb_FixtureRead(double *down, double *up, DWORD *ageMs);
void  Pb_StateSnapshot(void);
BOOL  Pb_StateUntouched(void);
int   Pb_StateWriters(void);   /* 诊断：测试期 CreationTime 变化的真文件数，不判罚 */

/* state.c：M5/M6 flag 协议 + etw_stats.json 只读解析 */
#define PB_ETW_OK       0
#define PB_ETW_MISSING  1
#define PB_ETW_BADJSON  2
#define PB_ETW_DISABLED 3
#define PB_ETW_STALE    4
BOOL  Pb_FlagPath(const WCHAR *name, WCHAR *out, DWORD cch);
BOOL  Pb_FlagWrite(const WCHAR *name);   /* 建/清空 flag（内容写一个 1） */
BOOL  Pb_FlagClear(const WCHAR *name);
BOOL  Pb_FlagExists(const WCHAR *name);

/* 采集器桥接目录（尾带反斜杠）。VitalsMachine.exe 是 PyInstaller 打的预编译包，
   内部路径写死 machine_collector.py:22 的 "NetSpeedLite"，改不了；主程序改名到
   Vitals 之后两边各看各的目录，温度因此恒 '-'。跨进程只走两个文件：
   machine_stats.json（采集器写、本程序读）与 machine_stop.flag（本程序写、采集器读），
   这两个就固定走桥接目录，其余状态仍在本程序自己的状态目录里。 */
void  Pb_MachineDir(WCHAR *dir, DWORD cch);
BOOL  Pb_FlagWriteIn(const WCHAR *dir, const WCHAR *name);
BOOL  Pb_FlagClearIn(const WCHAR *dir, const WCHAR *name);
int   Pb_EtwRead(PbEtwSnap *out);        /* 读 etw_stats.json；调用方负责 free(out->rows) */
void  Pb_EtwFree(PbEtwSnap *out);

/* etw.c：采集器启停与状态轮询（只碰文件，不直接收事件） */
#define PB_ETW_R_NONE         0   /* 无失败 */
#define PB_ETW_R_USER_CANCEL  1   /* UAC 点了"否"：可重试，不闪橙 */
#define PB_ETW_R_SHELL_FAIL   2   /* ShellExecute 返回其它错误码：可重试 */
#define PB_ETW_R_EXE_MISSING  3   /* 采集器 exe 不存在：菜单唯一允许 GRAYED */
#define PB_ETW_R_BOOT_TIMEOUT 4   /* 请求后 8s 没起来 */
/* 失败 = 派生，不留 sticky 布尔：两个真源必然不同步 */
#define Pb_EtwFailed(a) ((a)->etwReason == PB_ETW_R_SHELL_FAIL || \
                         (a)->etwReason == PB_ETW_R_BOOT_TIMEOUT)
BOOL  Pb_EtwRetryable(const PbApp *app);  /* reason ∈ {user_cancel, shell_fail, boot_timeout} */
int   Pb_EtwStart(PbApp *app);           /* 0=已请求；其它=ShellExecute 错误码 */
void  Pb_EtwStop(PbApp *app);            /* 写 stop flag，立即返回 */
void  Pb_EtwShutdown(PbApp *app);        /* M6④：退出帧 + stop flag，不等待 */
BOOL  Pb_EtwPoll(PbApp *app);            /* TRUE=状态变了，需要重绘 */
const PbEtwRow *Pb_EtwRowOf(const PbApp *app, DWORD pid);

/* 进程名是否解析出来了（PID:xxxx / (已退出) / ? 都算没解析出来）——筛选与自检共用 */
int      Pb_NameKnown(const WCHAR *n);
void  Pb_TipUpdate(PbApp *app);           /* 菜单/ tip 共用 Pb_IntervalLabel */

/* sensor.c */
void  Pb_SensorInit(PbSensors *s);
int   Pb_SensorReadFile(const WCHAR *path, PbSensors *out);
int   Pb_SensorSample(PbSensors *out);
int   Pb_TotalsCheck(char *detail, int cch);
/* M5②：解析器单测入口（0 通过 / 1 无数据 / 2 schema 坏） */
int   Pb_TotalsScan(const char *buf, int *entries, char *reason, int cch);

/* proc.c */
void  Pb_ProcInit(void);
int   Pb_ProcSample(PbProcSnap *out);
int   Pb_ProcSelftest(int iterations);
/* M4 worker：独占 Pb_ProcSample，快照经 procLock 转移给 UI */
BOOL  Pb_WorkerStart(PbApp *app);
void  Pb_WorkerStop(PbApp *app);
void  Pb_WorkerTake(PbApp *app);   /* UI：取走 procShared -> procUi */

/* main.c */
void  Pb_ConsoleInit(void);
int   Pb_Run(HINSTANCE hInst, BOOL selftest);

/* util.c */
void  Pb_RgbToColorref(void);
COLORREF Pb_TempColor4(double v, double warm, double hot, double crit);
COLORREF Pb_Color(int name);   /* 1..10 对应 B+ 色板，见 util.c */
int      Pb_DisplayWidth(const WCHAR *s);
int      Pb_WcsContainsI(const WCHAR *hay, const WCHAR *needle);
/* format_speed(:452) 与 speed_short(:463) 双实现，状态栏用 Bar 版 */
void     Pb_FormatSpeedFull(double bps, WCHAR *out, int cch);
void     Pb_FormatSpeedBar(double bps, WCHAR *out, int cch);
/* 网络数值唯一取数入口：0=网卡下载 1=网卡上传 2=进程归因 3=累计。
   任务栏与网络详情四格共用，保证同一屏两处总量逐字符一致。 */
void     Pb_NetCardValue(const PbApp *app, int idx, WCHAR *buf, int cch);
/* 整文件 SHA256（VirusTotal 用）；--hashfile= 自检也走它 */
BOOL     Pb_FileSha256(const WCHAR *path, WCHAR *hex, int cch);
/* 结束进程纯逻辑（不弹框）；--killtest 自检与右键菜单共用 */
BOOL     Pb_KillProcess(DWORD pid, WCHAR *msg, int cch);
void     Pb_IntervalLabel(double seconds, WCHAR *out, int cch);   /* 菜单与 tip 同源 */

/* 主程序生命周期日志 → %LOCALAPPDATA%\Vitals\app_run.log（每次启动覆盖）。
   存在的唯一理由：2026-12-08 出现"点了没反应、程序自己退出"，而事后无任何痕迹可查。 */
void     Pb_Trace(const WCHAR *fmt, ...);
void     Pb_TraceReset(void);
/* M3 机器三列格式化：NaN/null -> '-'；功率另加 v<0.5 -> '-' */
void     Pb_FmtTemp(double v, WCHAR *out, int cch);
void     Pb_FmtPow(double v, WCHAR *out, int cch);
void     Pb_FmtLoad(double v, WCHAR *out, int cch);
/* M4 表格：fmt_rate_c / fmt_bytes_c 十进制进位 */
void     Pb_FmtRateC(double bps, WCHAR *out, int cch);
void     Pb_FmtBytesC(uint64_t bytes, WCHAR *out, int cch);
void     Pb_TimeNow(WCHAR *out, int cch);

/* jsonlite.c */
int    Pb_JsonFieldInt(const char *json, const char *key, int fallback);
double Pb_JsonFieldDouble(const char *json, const char *key, double fallback);
int    Pb_JsonFieldBool(const char *json, const char *key, int fallback);
uint64_t Pb_JsonFieldU64(const char *json, const char *key, uint64_t fallback);

/* cfg.c */
void  Pb_CfgLoad(PbCfg *cfg);
void  Pb_CfgSave(const PbCfg *cfg);

/* bar.c */
ATOM  Pb_BarRegister(HINSTANCE hInst);
HWND  Pb_BarCreate(PbApp *app);
BOOL  Pb_BarAttach(PbApp *app);
void  Pb_BarDetach(PbApp *app);
void  Pb_BarFollow(PbApp *app);      /* 每次 UI tick 调用：通知区左缘变了就重定位条子 */
void  Pb_BarEnterFloat(PbApp *app, const WCHAR *why, BOOL persistent); /* 转置顶浮窗；persistent=常驻停靠不自动回嵌 */
void  Pb_BarApplyMode(PbApp *app);   /* 按 cfg.bar_mode 与系统版本决定嵌入还是停靠 */
void  Pb_BarToggleMode(PbApp *app);  /* 托盘菜单：嵌入(实验) ↔ 悬浮停靠 */
void  Pb_BarSetFloatTest(int on);   /* 维护用 --float-test */
int   Pb_BarFloatTest(void);
BOOL  Pb_IsWin11(void);             /* CurrentBuild >= 22000，注册表判定，不依赖 manifest */
int   Pb_BarX(const PbApp *app, int trayW, int notifyLeft, int w);  /* 纯计算，供自检 */
LRESULT CALLBACK Pb_BarWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
void  Pb_BarPaint(HWND hwnd, PbApp *app);

/* tray.c */
#define PB_INTERVAL_N 4
extern const double Pb_Intervals[PB_INTERVAL_N];   /* 0.5/1/2/5：菜单与设置页共用一份 */
BOOL  Pb_TrayRegister(PbApp *app);
void  Pb_TrayUnregister(PbApp *app);
LRESULT CALLBACK Pb_MsgWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

/* detail.c / wndproc.c */
ATOM  Pb_DetailRegister(HINSTANCE hInst);
HWND  Pb_DetailCreate(PbApp *app, BOOL machine);
LRESULT CALLBACK Pb_DetailWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
void  Pb_AttachButtonProc(PbApp *app, HWND btn);
void  Pb_DetailOpen(PbApp *app, int kind, BOOL show);
void  Pb_DetailToggle(PbApp *app, int kind);
void  Pb_DetailPaint(HWND hwnd, PbApp *app, PbPane *pane, HDC hdc);

/* M4 公共：字体/画刷缓存 + DPI 缩放 + 托盘菜单 */
BOOL  Pb_FontsCreate(PbApp *app, int dpi);
void  Pb_FontsDestroy(PbApp *app);
int   Pb_S(const PbApp *app, int logical);
int   Pb_SB(const PbApp *app, int logical);   /* 条子专用：乘 bar_scale 而不是 font_scale */

/* settings.c：设置窗（P0）+ 字号应用（P1）+ 开机自启（P2，HKCU Run 键）
   + P5 收口：间隔/温度阈值/恢复默认/日志清理 */
void  Pb_SettingsOpen(PbApp *app);
void  Pb_UiScaleApply(PbApp *app);        /* 改字号后：重建字体 + 条子 + 详情窗 + 设置窗 */
BOOL  Pb_AutostartGet(void);
BOOL  Pb_AutostartSet(BOOL on);           /* 真源＝注册表；返回 FALSE 表示写失败 */
const WCHAR *Pb_FontScaleLabel(int pct);  /* 100/115/130/150 -> 标准/中/大/特大 */
int   Pb_FontScaleNext(int pct, int dir); /* 在四档里取下一档（dir=±1），越界夹住 */
/* P3：跳转 Windows 防火墙（wf.msc 本身可看，改规则才要提权，故按钮后标「需管理员权限」） */
void  Pb_ShellOpenFirewall(void);
/* P6：机器温度采集器（复用 py 版已打包 VitalsMachine.exe，普通权限即可出温度）。
   开关状态持久化在 machine_enable.flag，不进 config.json；退出写 machine_stop.flag。 */
void  Pb_MachineAutoStart(void);
void  Pb_MachineWatch(void);    /* UI tick 里调：采集器崩了自动拉起 */
void  Pb_MachineShutdown(void);

/* fwrule.c：按程序路径枚举 Windows 防火墙规则（INetFwPolicy2，只读） */
typedef struct PbFwRule {
    WCHAR name[96];
    int   dir;       /* 1=入站 2=出站 */
    int   action;    /* 1=阻止 2=允许 */
    int   enabled;
    WCHAR proto[8];        /* TCP / UDP / ANY */
    WCHAR localPorts[64];  /* 本地端口，"-"=任意 */
    WCHAR remotePorts[64]; /* 远端端口 */
    WCHAR localAddr[96];   /* 本地地址 */
    WCHAR remoteAddr[96];  /* 远端地址 */
} PbFwRule;
int   Pb_FwQuery(const WCHAR *exePath, PbFwRule *out, int cap, int *scanned);  /* <0=读取失败 */
void  Pb_FwRuleOpen(PbApp *app, const WCHAR *exePath, const WCHAR *name);
/* P4：进程行右键——打开文件位置 / 任务管理器 / 该进程防火墙规则 */
void  Pb_RowMenuShow(PbApp *app, PbPane *pane, int viewRow, POINT pt);

/* detail.c：子控件重排（字号/DPI 变更后唯一允许改动布局的入口） */
void  Pb_DetailLayout(PbApp *app, PbPane *pane);
void  Pb_MenuShow(PbApp *app);
void  Pb_TickRefresh(PbApp *app);

/* table.c：自绘表格全部 */
const PbCol *Pb_TableCols(int kind, int *n);
const char  *Pb_SortKey(int kind, int idx);
const WCHAR *Pb_SortLabel(int kind, int idx);
void  Pb_IconPrefetch(PbApp *app, PbPane *pane);
void  Pb_IconsDestroy(void);
int   Pb_TableVisRows(int kind);
int   Pb_TableBuildView(PbApp *app, PbPane *pane);
void  Pb_TableDraw(PbApp *app, PbPane *pane, HDC hdc);
int   Pb_TableHitRow(PbApp *app, PbPane *pane, int y);
/* view 行号 -> PID（-1/越界返回 0）：右键菜单与图标缓存共用同一映射 */
DWORD Pb_TableRowPid(PbApp *app, PbPane *pane, int viewRow);
BOOL  Pb_TableRowRect(PbApp *app, PbPane *pane, int row, RECT *out);
void  Pb_TableClampScroll(PbApp *app, PbPane *pane);
void  Pb_TableCopy(PbApp *app, PbPane *pane);
void  Pb_PaneClearSel(PbPane *pane);
int   Pb_TableSortCheck(PbApp *app, PbPane *pane);
int   Pb_TableFilterCheck(PbApp *app, PbPane *pane);
void  Pb_IntervalSet(PbApp *app, int i);
void  Pb_DpiInit(PbApp *app);
/* --dpi-sim=N：在 96dpi 机器上把几何乘子按 N dpi 算（不改真实进程 DPI 感知）。
   只用于自动化自检验证 144dpi 的乘子与 clamp 分支，不能替代真机改缩放的观感验收。 */
void  Pb_DpiSimSet(int dpi);
int   Pb_DpiSimGet(void);
const WCHAR *Pb_CellText(PbApp *app, PbPane *pane, int row, const char *key, WCHAR *buf, int cch);
COLORREF Pb_CellColor(PbApp *app, PbPane *pane, int row, const char *key);

/* seltext.c：自绘文字选中层（拖选 + Ctrl+C 复制），四窗共用，按 HWND 存选区 */
void  Pb_SelBegin(HWND hwnd);                 /* WM_PAINT 开头：重置本帧 run 表 */
BOOL  Pb_SelText(HDC hdc, int x, int y, const WCHAR *str, int n); /* TextOutW 同签名包装 */
int   Pb_SelHit(HWND hwnd, int x, int y);      /* 鼠标点 -> 字符序号，-1=未命中 */
void  Pb_SelDown(HWND hwnd, int x, int y);
void  Pb_SelMove(HWND hwnd, int x, int y);
void  Pb_SelUp(HWND hwnd, int x, int y);
BOOL  Pb_SelHas(HWND hwnd);
void  Pb_SelClear(HWND hwnd);
BOOL  Pb_SelCopy(HWND hwnd);
int   Pb_SelSelfCheck(void);

/* selftest=ui */
int   Pb_UiSelftest(HINSTANCE hInst);
/* selftest=settings：设置页几何自检（控件是否全在客户区内、按钮中心能否命中自身） */
int   Pb_SettingsSelfCheck(PbApp *app, WCHAR *out, int cch);
int   Pb_SettingsSelftest(HINSTANCE hInst);
int   Pb_FwSelftest(HINSTANCE hInst);

#endif /* VITALS_H */
