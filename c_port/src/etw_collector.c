/* PulseBarEtw.exe —— ETW 每进程流量采集器（独立提权进程）
   与 Python 版 etw_collector.py 同协议：只写文件，主程序只读文件。

   关键设计（每一条都对应一次实测踩坑）：
   1. 普通用户态 session（不是 NT Kernel Logger）：pyetwkit 已验证普通 session 能收到
      Microsoft-Windows-Kernel-Network 的事件，走内核 logger 反而要独占 + 管理员更严。
   2. 【2026-12-08 真机实测推翻原假设】原先认为"Kernel-Network 大量事件 Keyword=0，
      ETW 默认丢弃，必须带 EVENT_ENABLE_PROPERTY_IGNORE_KEYWORD_0"——这是从 Python 版
      "三 API 全成功但收不到事件"的症状反推的假设，不是事实。管理员上下文实测：
        Version=2 + IGNORE_KEYWORD_0  → EnableTraceEx2 返回 87 ERROR_INVALID_PARAMETER
        Version=1 + 不设 EnableProperty → 15s 收到 1247 事件 / 8 个 pid / lost=0
      结论：本机 Keyword=0 并不会被丢，不需要 IGNORE_KEYWORD_0；那个 87 才是"启不起来"的真因。
      故常规路径走 V1，V2+prop 留作兜底（别的系统真丢 Keyword=0 时才用得上）。
      留证：不要因为看到"events=0"就把它改回 V2——先看 m5_selftest.log 的 enable_alt。
   3. 回调内零分配零 IO：只把 (pid,size) 写进固定哈希表。EVENT_RECORD 指针只在
      回调期间有效，存起来必然 use-after-free。
   4. 停止不能靠"主循环查 flag"：ProcessTrace 一次阻塞到底，空载时回调不触发，
      照字面写会变成"有流量能停、没流量永远停不掉"。控制线程每 200ms 查 flag，
      调 ControlTrace(STOP) 让 ProcessTrace 返回；BufferCallback 再兜一次。
   5. 启动前无条件 STOP 同名会话：被 taskkill /F 杀过的会话会停在 Running，
      下次 StartTrace 返回 183，表现为"界面运行中但四列全 0"。
   6. 命名互斥体防重复启动：两个采集器共写同一组文件会互相覆盖、累计倒退。
   7. 失败必须留阶段名：EtwStart 有 4 个可能返回错误码的调用，只打一个 rc 无法定位，
      实测因此白跑过一次管理员运行。失败行固定为 `ETW_FAIL stage=<名> rc=<码>` + 参数快照。
*/
#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>      /* 必须在 windows.h 之前，否则 iphlpapi 里 winsock 类型冲突 */
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <iphlpapi.h>      /* GetExtendedTcpTable：ESTATS 备用源的连接枚举 */
#include <tcpestats.h>     /* TCP_ESTATS_DATA_RW_v0 / ROD_v0 结构体 */
#include <stdio.h>
#include <stdlib.h>
#include <shellapi.h>
#include <psapi.h>      /* GetProcessMemoryInfo：M6③ 私有内存自报，免得非要提权去测别人 */
/* 同 pulsebar.h：mingw 此处不声明它，显式补一条消警告（BOOL 与 int 同宽） */
BOOL WINAPI IsUserAnAdmin(void);

#define SESSION      L"PulseBarEtw"
#define MUTEX_NAME   L"Local\\PulseBarEtw"
#define MAXBUF       (64u << 20)

static const GUID GUID_KERNEL_NETWORK =
    { 0x7dd42a49, 0x5329, 0x4832, { 0x8d, 0xfd, 0x43, 0xd9, 0x79, 0x15, 0x3a, 0x88 } };

#ifndef EVENT_ENABLE_PROPERTY_IGNORE_KEYWORD_0
#define EVENT_ENABLE_PROPERTY_IGNORE_KEYWORD_0 0x00000010
#endif
#ifndef ENABLE_TRACE_PARAMETERS_VERSION_2
#define ENABLE_TRACE_PARAMETERS_VERSION_2 2
#endif

/* 10/11 IPv4 TCP SEND/RECV，26/27 IPv6 TCP，42/43 IPv4 UDP，58/59 IPv6 UDP */
static int IdIsRecv(USHORT id) { return id == 11 || id == 27 || id == 43 || id == 59; }
static int IdIsSend(USHORT id) { return id == 10 || id == 26 || id == 42 || id == 58; }

/* ---------- 固定哈希表：回调里唯一允许写的数据结构 ---------- */
#define SLOTS 4096
typedef struct {
    DWORD     pid;
    ULONGLONG down, up;      /* 本次运行增量 */
    ULONGLONG evD, evU;
} Slot;
static Slot g_slot[SLOTS];
static LONG g_events = 0;
/* 回调被调用的总次数（含被过滤掉的）。存在的理由：g_events 只在通过
   ID/pid/size 全部校验后才 ++，所以"g_events=0"既可能是没收到事件、
   也可能是收到了全被过滤 —— 这两件事的处理方向完全相反，
   2026-12-08 生产路径 raw=0 卡了半天就是因为分不清。 */
static LONG g_cbCalls = 0;
static LONG g_netEvents = 0;
static ULONGLONG g_cbMaxUs = 0;
static LONG g_eventsLost = 0;
static LONG g_bufLost = 0;
static volatile LONG g_stop = 0;
static volatile LONG g_pumpDone = 0;
/* 日志：selftest 写 m5_selftest.log，生产路径写 %LOCALAPPDATA%\NetSpeedLite\etw_run.log。
   放在最前面，因为 EtwStart（失败定位）也要用。 */
static FILE *g_slog = NULL;
#define SLOG(...) do { printf(__VA_ARGS__); if (g_slog) { fprintf(g_slog, __VA_ARGS__); fflush(g_slog); } } while (0)
static int g_enableAlt = 0;      /* 1 = V1 被拒、走了 V2 + IGNORE_KEYWORD_0 兜底 */

/* ---- 启用参数的两套候选，运行期自己选 -------------------------------------
   这台机器上被证实"收到过事件"的配置只有两套，且互相矛盾：
     A 首选：props.EnableFlags=NETWORK_TCPIP + EnableTraceEx2(kw=0x8000000000000010, level=4)
             —— 来源 %LOCALAPPDATA%\NetSpeedLite\pyetw_diag.log（Python 版唯一成功的一次，
                keywords=9223372036854775824、level=4）。别处一直用的 kw=0 并不在
                `logman query providers` 给出的关键字表里（该表只有 0x10/0x20/Analytic）。
     B 备选：EnableFlags=0 + EnableTraceEx2(kw=0, level=5)
             —— 来源 2026-12-08 09:49 本机 events=1247/pids=8 那一次。
   两套都收不到才判定"这台机器此刻不产生该事件"，不再反复重建（见 RunCollector 看门狗）。 */
static int g_cfgAlt = 0;         /* 0 = A 首选，1 = B 备选 */
static int g_retried = 0;        /* 已换过一次参数，不再换 */
static int g_noEvLogged = 0;     /* "两套参数都收不到"只记一行，不刷屏 */
static int g_startExisting = 0;  /* 1 = 首次 StartTrace 拿到 183，清残留后重启过 */

static Slot *SlotOf(DWORD pid, int create)
{
    DWORD i = pid & (SLOTS - 1), n = 0;
    while (n++ < SLOTS) {
        if (g_slot[i].pid == pid) return &g_slot[i];
        if (g_slot[i].pid == 0) {
            if (!create) return NULL;
            g_slot[i].pid = pid;
            return &g_slot[i];
        }
        i = (i + 1) & (SLOTS - 1);
    }
    return NULL;
}

/* ---------- ESTATS 备用源：TCP 每连接字节计数 ----------
   背景（2026-12-08 真机实测）：本机 Kernel-Network 提供者全程零事件，ETW 路径
   拿不到任何每进程流量。GetPerTcpConnectionEStats 能直接读每条 TCP 连接的收发
   字节数，不依赖 ETW，是这台机器唯一能出真数的口子。
   代价与边界（必须写清，别当成 ETW 的等价替代）：
     - SetPerTcpConnectionEStats 需要管理员权限 → 只能放在这个提权采集器里；
     - 只覆盖 TCP，UDP/TCPv6 拿不到（GetExtendedTcpTable 只枚举 AF_INET）；
     - 字节数只在「统计开启后」才有值，连接建立前的流量不计；
     - 连接关闭后该连接的计数消失，所以按秒差分累加，关闭前的已计部分不丢。
   与 ETW 的互斥：一旦切到 ESTATS（g_srcMode=1），OnEvent 直接返回，绝不双计。 */
typedef struct {
    DWORD   la, ra;      /* 本地/远端地址 */
    WORD    lp, rp;      /* 本地/远端端口（网络序，原样比较即可） */
    DWORD   pid;
    ULONG64 in, out;     /* 上次读到的累计字节 */
    ULONGLONG tick;      /* 最后见到时刻，用于淘汰消失的连接 */
    int     enabled;     /* 已成功 Set 过（每连接只开一次，防重复 Set 重置累计） */
    int     baseline;    /* 首帧只记基线，不计增量 */
} EstConn;
#define EST_MAX 512
static EstConn g_est[EST_MAX];
static int     g_estN = 0;
static volatile LONG g_srcMode = 0;   /* 0=ETW  1=ESTATS 备用源 */
static LONG    g_estOk = 0, g_estSetFail = 0;   /* 累计成功/开统计失败次数，日志自证 */
/* 本机回环流量累计：只用于自证，不计入任何进程行。
   2026-12-08 实测：本机 ESTATS 字节里 87.9% 走 127.0.0.1，把它们算进进程行会让
   「进程合计」大于「网卡全流量」——物理上不可能的数字，用户第一眼就会觉得是假数据。 */
static ULONGLONG g_loopIn = 0, g_loopOut = 0;
static LONG      g_loopEvents = 0;     /* ETW 侧被剔除的回环事件数 */

/* MIB_TCPROW 的地址是网络序，首字节 127 即 127.0.0.0/8 */
static int EstIsLoop(DWORD a) { return (a & 0xFFu) == 127u; }

DWORD WINAPI SetPerTcpConnectionEStats(PMIB_TCPROW Row, TCP_ESTATS_TYPE EstatsType,
    PUCHAR Rw, ULONG RwVersion, ULONG RwSize, ULONG Offset);
DWORD WINAPI GetPerTcpConnectionEStats(PMIB_TCPROW Row, TCP_ESTATS_TYPE EstatsType,
    PUCHAR Rw, ULONG RwVersion, ULONG RwSize,
    PUCHAR Ros, ULONG RosVersion, ULONG RosSize,
    PUCHAR Rod, ULONG RodVersion, ULONG RodSize);

static void EstSample(void)
{
    DWORD sz = 0, i, n, pid;
    PMIB_TCPTABLE_OWNER_PID tab;
    ULONGLONG now = GetTickCount64();

    if (GetExtendedTcpTable(NULL, &sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0)
            != ERROR_INSUFFICIENT_BUFFER) return;
    tab = (PMIB_TCPTABLE_OWNER_PID)malloc(sz);
    if (!tab) return;
    if (GetExtendedTcpTable(tab, &sz, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0) != NO_ERROR) {
        free(tab); return;
    }

    n = tab->dwNumEntries;
    for (i = 0; i < n; ++i) {
        MIB_TCPROW row;
        TCP_ESTATS_DATA_RW_v0 rw;
        TCP_ESTATS_DATA_ROD_v0 rod;
        int j, found = -1, lp;

        pid = tab->table[i].dwOwningPid;
        if (pid == 0 || pid == 4) continue;      /* Idle / System 无意义 */

        /* ESTATS 只对已建立连接有意义。LISTEN / TIME_WAIT / SYN_SENT 上 Set 必然失败，
           若把这些失败也计进 g_estSetFail，就会出现「明明有管理员权限、只是恰好没有
           活跃连接」时被误判成「精确统计不可用 · 需管理员权限」——界面说谎比没数据更糟。 */
        if (tab->table[i].dwState != MIB_TCP_STATE_ESTAB) continue;

        /* 两端都是 127.x：本机回环，不经过网卡 */
        lp = EstIsLoop(tab->table[i].dwLocalAddr) && EstIsLoop(tab->table[i].dwRemoteAddr);

        row.dwState      = tab->table[i].dwState;
        row.dwLocalAddr  = tab->table[i].dwLocalAddr;
        row.dwLocalPort  = tab->table[i].dwLocalPort;
        row.dwRemoteAddr = tab->table[i].dwRemoteAddr;
        row.dwRemotePort = tab->table[i].dwRemotePort;

        for (j = 0; j < g_estN; ++j) {
            if (g_est[j].la == row.dwLocalAddr && g_est[j].ra == row.dwRemoteAddr &&
                g_est[j].lp == row.dwLocalPort && g_est[j].rp == row.dwRemotePort) {
                found = j; break;
            }
        }

        /* 每连接只开一次统计。反复 Set 有重置累计计数的风险（MSDN 未保证幂等），
           而且每秒对几百条连接重复调用纯属浪费。 */
        if (found < 0 || !g_est[found].enabled) {
            ZeroMemory(&rw, sizeof(rw));
            rw.EnableCollection = TRUE;
            if (SetPerTcpConnectionEStats(&row, TcpConnectionEstatsData,
                                          (PUCHAR)&rw, 0, sizeof(rw), 0) != NO_ERROR) {
                /* 【关键闸门】Set 失败时 Get 会返回 rc=0 但写栈上垃圾
                   （2026-12-08 实测：in=27PB，多个不同 PID 同一个值，76 条里 59 条垃圾）。
                   所以 Set 没成功绝不能往下读。 */
                ++g_estSetFail;
                continue;
            }
            if (found < 0) {
                if (g_estN >= EST_MAX) continue;
                found = g_estN++;
                g_est[found].la = row.dwLocalAddr; g_est[found].ra = row.dwRemoteAddr;
                g_est[found].lp = row.dwLocalPort; g_est[found].rp = row.dwRemotePort;
                g_est[found].pid = pid;
                g_est[found].in = 0; g_est[found].out = 0;
            }
            /* 4-tuple 在 Windows 上会被快速复用，同一对端口可能前后属于不同进程。
               命中旧条目时必须刷 pid，否则字节会记到上一个进程头上。 */
            g_est[found].pid = pid;
            g_est[found].enabled = 1;
            g_est[found].baseline = 1;   /* 本帧只取基线，不计增量（刚开启时值可能含历史） */
        }

        ZeroMemory(&rod, sizeof(rod));
        if (GetPerTcpConnectionEStats(&row, TcpConnectionEstatsData,
                                      NULL, 0, 0, NULL, 0, 0,
                                      (PUCHAR)&rod, 0, sizeof(rod)) != NO_ERROR) {
            ++g_estSetFail;
            continue;
        }
        /* 二重防垃圾：单连接累计收发不可能超 8TB（100Mbps 跑满一天才 ~1TB） */
        if (rod.DataBytesIn > 8000000000000ULL || rod.DataBytesOut > 8000000000000ULL)
            continue;
        ++g_estOk;

        if (g_est[found].baseline) {
            /* 首帧：只记基线，不把连接建立以来的历史量算进这一秒（否则列表首帧暴增） */
            g_est[found].baseline = 0;
        } else {
            ULONG64 di   = rod.DataBytesIn  > g_est[found].in  ? rod.DataBytesIn  - g_est[found].in  : 0;
            ULONG64 dout = rod.DataBytesOut > g_est[found].out ? rod.DataBytesOut - g_est[found].out : 0;
            if (di || dout) {
                /* 回环不进进程行（见 g_loopIn 注释）。本机程序互传的内网 IP 访问
                   （如 192.168.x.x 打自己）算真实网卡流量，不在此列。 */
                if (lp) {
                    g_loopIn += di;
                    g_loopOut += dout;
                } else {
                    Slot *s = SlotOf(pid, 1);    /* 与 ETW 共用同一张表，WriteStats 无需改 */
                    if (s) { s->down += di; s->up += dout; }
                }
            }
        }
        g_est[found].in = rod.DataBytesIn;
        g_est[found].out = rod.DataBytesOut;
        g_est[found].tick = now;
    }

    /* 淘汰 60s 没再出现的连接，防表被僵尸条目占满 */
    {
        int j, k = 0;
        for (j = 0; j < g_estN; ++j)
            if (now - g_est[j].tick < 60000) g_est[k++] = g_est[j];
        g_estN = k;
    }
    free(tab);
}

/* ---------- 回调：只做加法 ---------- */
static VOID WINAPI OnEvent(PEVENT_RECORD ev)
{
    LARGE_INTEGER t0, t1, f;
    USHORT id;
    DWORD pid = 0, size = 0;
    Slot *s;
    int recv, send;

    InterlockedIncrement(&g_cbCalls);   /* 真入口计数：任何 return 之前 */

    /* 已切到 ESTATS 备用源：ETW 这边即使漏进事件也不能再计，否则同一份流量双计 */
    if (g_srcMode) return;

    if (!ev || !ev->UserData || ev->UserDataLength < 8) return;
    id = ev->EventHeader.EventDescriptor.Id;
    recv = IdIsRecv(id);
    send = IdIsSend(id);
    if (!recv && !send) return;

    QueryPerformanceCounter(&t0);

    memcpy(&pid, (const BYTE *)ev->UserData + 0, 4);
    memcpy(&size, (const BYTE *)ev->UserData + 4, 4);
    if (pid == 0 || pid > 0x00FFFFFF || size == 0 || size > MAXBUF) return;

    /* 回环在这条路也要剔除，否则换到能收事件的机器上「进程合计 > 网卡全流量」会重现。
       Kernel-Network 的 TcpIp 事件负载：pid(4) size(4) daddr(4) saddr(4) dport(2) sport(2)。
       本机该提供者全程零事件，这段没有实跑验证过——布局按公开文档，长度不够就不判。 */
    if (ev->UserDataLength >= 16) {
        DWORD daddr, saddr;
        memcpy(&daddr, (const BYTE *)ev->UserData + 8, 4);
        memcpy(&saddr, (const BYTE *)ev->UserData + 12, 4);
        if (EstIsLoop(daddr) && EstIsLoop(saddr)) { ++g_loopEvents; return; }
    }

    s = SlotOf(pid, 1);
    if (s) {
        if (recv) { s->down += size; ++s->evD; }
        else      { s->up   += size; ++s->evU; }
    }
    InterlockedIncrement(&g_events);
    InterlockedIncrement(&g_netEvents);

    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t1);
    {
        ULONGLONG us = (ULONGLONG)((t1.QuadPart - t0.QuadPart) * 1000000ULL / (f.QuadPart ? f.QuadPart : 1));
        if (us > g_cbMaxUs) g_cbMaxUs = us;
    }
}

/* BufferCallback：每个缓冲来一次。这里查 flag 是第二停止点，
   覆盖"控制线程恰好没赶上"的边角。返回 FALSE 让 ProcessTrace 主动退出。 */
static ULONG WINAPI OnBuffer(PEVENT_TRACE_LOGFILEW lf)
{
    if (lf) { g_eventsLost = (LONG)lf->EventsLost; }
    return g_stop ? FALSE : TRUE;
}

/* ---------- 状态文件 ---------- */
static void StateDir(WCHAR *out, DWORD cch)
{
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", out, cch);
    if (n == 0 || n >= cch - 24) { out[0] = 0; return; }
    wcscat(out, L"\\NetSpeedLite\\");
    CreateDirectoryW(out, NULL);
}

static void NowStr(WCHAR *out, int cch)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    _snwprintf(out, cch, L"%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
}

/* 最小 JSON 读：只取 "totals":{"pid":[d,u],...} 与 boot/since */
typedef struct { DWORD pid; ULONGLONG down, up; } Base;
static Base g_base[SLOTS];
static int g_baseN = 0;
static ULONGLONG g_bootId = 0;
static WCHAR g_since[32];

/* 开机标识 = 当前时间 - 开机时长（秒）。重启必变，休眠不变。 */
static ULONGLONG BootIdReal(void)
{
    ULONGLONG up = GetTickCount64() / 1000ULL;
    FILETIME ft;
    ULARGE_INTEGER u;
    GetSystemTimeAsFileTime(&ft);
    u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
    return (u.QuadPart / 10000000ULL) - 1600000000ULL - up;
}

static char *ReadFileAll(const WCHAR *path, DWORD *outLen)
{
    HANDLE h;
    DWORD sz, n = 0;
    char *buf;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE || sz == 0 || sz > (1u << 20)) { CloseHandle(h); return NULL; }
    buf = (char *)malloc(sz + 1);
    if (!buf) { CloseHandle(h); return NULL; }
    if (!ReadFile(h, buf, sz, &n, NULL) || n == 0) { free(buf); CloseHandle(h); return NULL; }
    buf[n] = 0;
    CloseHandle(h);
    if (outLen) *outLen = n;
    return buf;
}

static const char *FindKey(const char *json, const char *key)
{
    char pat[48];
    const char *p;
    _snprintf(pat, sizeof(pat), "\"%s\"", key);
    p = strstr(json, pat);
    if (!p) return NULL;
    p = strchr(p, ':');
    return p ? p + 1 : NULL;
}

static void LoadTotals(const WCHAR *dir)
{
    WCHAR path[MAX_PATH];
    char *json;
    const char *p;
    /* 先给一个合法默认值：任何早退（文件不存在 / boot 不符 / 字段缺失）都不留空串。
       空串会被下面的引号解析读成一个孤零零的 ","，于是 "since":"," 会自我复制一整天
       —— 2026-12-08 生产路径实测就是这个（"" 的两个引号被跳过，逗号被当成内容）。 */
    NowStr(g_since, 32);
    _snwprintf(path, MAX_PATH, L"%s%s", dir, L"etw_totals.json");
    json = ReadFileAll(path, NULL);
    if (!json) return;

    p = FindKey(json, "boot");
    if (p) {
        ULONGLONG boot = _strtoui64(p, NULL, 10);
        if (boot != BootIdReal()) { NowStr(g_since, 32); free(json); return; }   /* 跨开机：丢弃基线，起点从现在算 */
    } else { free(json); return; }

    p = FindKey(json, "since");
    if (p) {
        WCHAR tmp[32];
        int i = 0;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '"') ++p;                       /* 只跳一个开引号 */
        while (*p && *p != '"' && i < 31) tmp[i++] = (WCHAR)(unsigned char)*p++;
        tmp[i] = 0;
        /* 长度不足 8 的一律当脏值丢弃（正常是 HH:MM:SS）：宁可显示"从本次起算"，
           也不要把 "," 这种自我复制的垃圾写回去 */
        if (i >= 8) wcscpy(g_since, tmp);
    }

    p = FindKey(json, "totals");
    if (p) {
        while (*p == ' ') ++p;
        if (*p == '{') {
            ++p;
            while (*p && g_baseN < SLOTS) {
                char *end = NULL;
                unsigned long pid;
                while (*p == ' ' || *p == ',' || *p == '\r' || *p == '\n') ++p;
                if (*p != '"') break;
                pid = strtoul(p + 1, &end, 10);
                if (end == p + 1 || *end != '"') break;
                p = end + 1;
                while (*p == ' ' || *p == ':') ++p;
                if (*p != '[') break;
                ++p;
                g_base[g_baseN].pid = (DWORD)pid;
                g_base[g_baseN].down = _strtoui64(p, &end, 10);
                if (end == p) break;
                p = end;
                while (*p == ' ' || *p == ',') ++p;
                g_base[g_baseN].up = _strtoui64(p, &end, 10);
                if (end == p) break;
                p = end;
                while (*p == ' ' || *p == ']') ++p;
                ++g_baseN;
            }
        }
    }
    free(json);
}

static ULONGLONG BaseOf(DWORD pid, int up)
{
    int i;
    for (i = 0; i < g_baseN; ++i)
        if (g_base[i].pid == pid) return up ? g_base[i].up : g_base[i].down;
    return 0;
}

/* 写盘：tmp + MoveFileEx 原子替换（主程序可能正在读） */
static void WriteAtomic(const WCHAR *path, const char *data, int len)
{
    WCHAR tmp[MAX_PATH];
    HANDLE h;
    DWORD wrote = 0;
    _snwprintf(tmp, MAX_PATH, L"%s.tmp", path);
    h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    if (!WriteFile(h, data, (DWORD)len, &wrote, NULL) || wrote != (DWORD)len) {
        CloseHandle(h); DeleteFileW(tmp); return;
    }
    CloseHandle(h);
    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp);
}

/* rates 需要上一帧，单独存 */
static ULONGLONG g_prevDown[SLOTS], g_prevUp[SLOTS];
static DWORD     g_prevPid[SLOTS];
static int       g_prevN = 0;

/* 主动切到 ESTATS：清空 ETW 残留表，从零开始按 ESTATS 差分累计。
   放在这里是因为要用到 g_prevN / g_since / NowStr，它们在上面才声明。 */
static void EstSwitch(void)
{
    ZeroMemory(g_slot, sizeof(g_slot));
    g_estN = 0;
    g_prevN = 0;
    NowStr(g_since, 32);
    InterlockedExchange(&g_srcMode, 1);
}

static ULONGLONG PrevOf(DWORD pid, int up, int *hit)
{
    int i;
    for (i = 0; i < g_prevN; ++i)
        if (g_prevPid[i] == pid) { *hit = 1; return up ? g_prevUp[i] : g_prevDown[i]; }
    *hit = 0;
    return 0;
}

static void WriteStats(const WCHAR *dir, double dt, int enabled, const WCHAR *err)
{
    WCHAR path[MAX_PATH], t[16];
    char *buf;
    size_t cap = (size_t)SLOTS * 96 + 512;
    int n = 0, i, first = 1, prevN = 0, rows = 0;

    buf = (char *)malloc(cap);
    if (!buf) return;
    NowStr(t, 16);

    n += _snprintf(buf + n, cap - n,
                   "{\"enabled\":%s,\"updated\":\"%ls\",\"since\":\"%ls\"",
                   enabled ? "true" : "false", t, g_since);
    if (err && err[0]) n += _snprintf(buf + n, cap - n, ",\"error\":\"%ls\"", err);

    n += _snprintf(buf + n, cap - n, ",\"totals\":{");
    for (i = 0; i < SLOTS; ++i) {
        if (!g_slot[i].pid) continue;
        n += _snprintf(buf + n, cap - n, "%s\"%lu\":[%llu,%llu]", first ? "" : ",",
                       (unsigned long)g_slot[i].pid,
                       g_slot[i].down + BaseOf(g_slot[i].pid, 0),
                       g_slot[i].up + BaseOf(g_slot[i].pid, 1));
        first = 0;
    }
    n += _snprintf(buf + n, cap - n, "},\"rates\":{");
    first = 1;
    for (i = 0; i < SLOTS; ++i) {
        ULONGLONG pd, pu, cd, cu;
        int hit;
        double rd = 0.0, ru = 0.0;
        if (!g_slot[i].pid) continue;
        cd = g_slot[i].down + BaseOf(g_slot[i].pid, 0);
        cu = g_slot[i].up + BaseOf(g_slot[i].pid, 1);
        pd = PrevOf(g_slot[i].pid, 0, &hit);
        pu = PrevOf(g_slot[i].pid, 1, &hit);
        if (hit && dt > 0.0) {
            rd = (cd > pd) ? (double)(cd - pd) / dt : 0.0;
            ru = (cu > pu) ? (double)(cu - pu) / dt : 0.0;
        }
        n += _snprintf(buf + n, cap - n, "%s\"%lu\":[%.0f,%.0f]", first ? "" : ",",
                       (unsigned long)g_slot[i].pid, rd, ru);
        first = 0;
    }
    n += _snprintf(buf + n, cap - n, "},\"events\":{");
    first = 1;
    for (i = 0; i < SLOTS; ++i) {
        if (!g_slot[i].pid) continue;
        n += _snprintf(buf + n, cap - n, "%s\"%lu\":[%llu,%llu]", first ? "" : ",",
                       (unsigned long)g_slot[i].pid, g_slot[i].evD, g_slot[i].evU);
        first = 0;
        ++rows;
    }
    /* dbg 是自证字段：raw=通过全部过滤的事件数（注意不是回调次数，回调次数看末位 cb），
       net=通过事件 ID 过滤的次数，rows=落表行数，pump=ProcessTrace 是否已返回。
       有它就不必再靠"用户复述现象"猜是哪种失败：
       cb=0 是回调根本没被调用（会话/OpenTrace 层）；
       cb>0 而 raw=0 是收到了但在回调里被过滤（事件 ID 判定错）。
       新字段一律追加在末尾，前 6 位位置不变，读侧按索引取不受影响。 */
    n += _snprintf(buf + n, cap - n, "},\"dbg\":[%ld,%ld,%d,%ld,%d,%d,%ld,%ld,%ld,%ld],\"loop\":[%llu,%llu],\"src\":\"%s\"}\n",
                   (long)g_events, (long)g_netEvents, rows, (long)g_pumpDone,
                   g_enableAlt, g_startExisting, (long)g_cbCalls,
                   (long)g_srcMode, (long)g_estOk, (long)g_estSetFail,
                   g_loopIn, g_loopOut,
                   g_srcMode ? "estats" : "etw");

    _snwprintf(path, MAX_PATH, L"%s%s", dir, L"etw_stats.json");
    WriteAtomic(path, buf, n);

    /* 存本帧作下一帧的 prev */
    for (i = 0; i < SLOTS && prevN < SLOTS; ++i) {
        if (!g_slot[i].pid) continue;
        g_prevPid[prevN] = g_slot[i].pid;
        g_prevDown[prevN] = g_slot[i].down + BaseOf(g_slot[i].pid, 0);
        g_prevUp[prevN] = g_slot[i].up + BaseOf(g_slot[i].pid, 1);
        ++prevN;
    }
    g_prevN = prevN;
    free(buf);
}

static void WriteTotals(const WCHAR *dir)
{
    WCHAR path[MAX_PATH];
    char *buf;
    size_t cap = (size_t)SLOTS * 64 + 256;
    int n = 0, i, first = 1, cnt = 0;

    buf = (char *)malloc(cap);
    if (!buf) return;
    for (i = 0; i < SLOTS; ++i) if (g_slot[i].pid) ++cnt;
    n += _snprintf(buf + n, cap - n,
                   "{\"boot\":%llu,\"since\":\"%ls\",\"totals\":{",
                   BootIdReal(), g_since);
    for (i = 0; i < SLOTS; ++i) {
        if (!g_slot[i].pid) continue;
        n += _snprintf(buf + n, cap - n, "%s\"%lu\":[%llu,%llu]", first ? "" : ",",
                       (unsigned long)g_slot[i].pid,
                       g_slot[i].down + BaseOf(g_slot[i].pid, 0),
                       g_slot[i].up + BaseOf(g_slot[i].pid, 1));
        first = 0;
    }
    n += _snprintf(buf + n, cap - n, "}}\n");
    _snwprintf(path, MAX_PATH, L"%s%s", dir, L"etw_totals.json");
    WriteAtomic(path, buf, n);
    free(buf);
    (void)cnt;
}

/* ---------- 采集会话 ---------- */
static EVENT_TRACE_PROPERTIES *MakeProps(void)
{
    const WCHAR *name = SESSION;
    size_t sz = sizeof(EVENT_TRACE_PROPERTIES) + (wcslen(name) + 1) * sizeof(WCHAR);
    EVENT_TRACE_PROPERTIES *p = (EVENT_TRACE_PROPERTIES *)calloc(1, sz);
    if (!p) return NULL;
    p->Wnode.BufferSize = (ULONG)sz;
    p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    p->Wnode.ClientContext = 1;
    p->BufferSize = 64;              /* KB */
    p->MinimumBuffers = 4;
    p->MaximumBuffers = 32;          /* 上限 2MB，别用默认值撑大私有内存 */
    p->FlushTimer = 1;
    p->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    /* 内核提供者的官方启用口是 EnableFlags；与 EnableTraceEx2 并不互斥，两条一起给
       （矩阵实测：带 EnableFlags 时 StartTrace 仍返回 0，不会因此建不出会话）。
       备选配置 B 用 0，回到 09:49 那次的样子。 */
    p->EnableFlags = g_cfgAlt ? 0 : EVENT_TRACE_FLAG_NETWORK_TCPIP;
    p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
    wcscpy((WCHAR *)((BYTE *)p + sizeof(EVENT_TRACE_PROPERTIES)), name);
    return p;
}

static DWORD WINAPI PumpThread(LPVOID lp)
{
    TRACEHANDLE h = (TRACEHANDLE)(ULONG_PTR)lp;
    ProcessTrace(&h, 1, NULL, NULL);
    CloseTrace(h);
    InterlockedExchange(&g_pumpDone, 1);
    return 0;
}

/* ---------- 失败定位：EtwStart 有 4 个可能返回错误码的调用，必须分清是谁 -------------
   2026-12-08 实测：管理员上下文下 EtwStart 返回 87 (ERROR_INVALID_PARAMETER)，
   但旧日志只打 "start_rc=87"，无法区分是 StartTrace / EnableTraceEx2 / OpenTrace 哪一个
   参数不合法 → 一次管理员运行白跑。现在每个阶段都留名，并把关键参数一并带出。 */
static const char *g_stage = "init";
static ULONG g_bs = 0, g_min = 0, g_max = 0, g_flush = 0, g_mode = 0;
static ULONG g_modeAfter = 0;   /* StartTrace 返回后会话实际的 LogFileMode（0 = 不是实时会话） */

/* M6③ 私有内存：采集器自报，避免为了测别人进程而再要一次提权 */
static ULONG PrivKB(void)
{
    PROCESS_MEMORY_COUNTERS_EX pmc;   /* mingw 8.1 的 _COUNTERS 没有 PrivateUsage，必须用 EX */
    ZeroMemory(&pmc, sizeof(pmc));
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc,
                              sizeof(pmc))) return 0;
    return (ULONG)(pmc.PrivateUsage / 1024);
}

/* 返回 0 成功；否则为 Windows 错误码（负值为内部错误） */
static int EtwStart(EVENT_TRACE_PROPERTIES **outProps, TRACEHANDLE *outSession, HANDLE *outThread)
{
    EVENT_TRACE_PROPERTIES *p = MakeProps();
    ULONG rc;
    ENABLE_TRACE_PARAMETERS etp;
    EVENT_TRACE_LOGFILEW lf;
    TRACEHANDLE hSession = 0, hTrace = 0;
    HANDLE th;

    if (!p) return -1;

    /* 重建会话（看门狗换参数）时必须把上一轮的停止标志和回调计数清干净，
       否则新会话的 BufCb 会因为 g_stop=1 立刻返回 FALSE，装出一副"又没事件"的样子。 */
    InterlockedExchange(&g_stop, 0);
    InterlockedExchange(&g_pumpDone, 0);
    g_enableAlt = 0;
    g_startExisting = 0;

    /* 无条件清同名残留（4201 = 本来就没有）。不清的话被 taskkill 过的会话
       会停在 Running，下次 StartTrace 返回 183，界面"运行中但全 0"。 */
    g_stage = "clear";
    ControlTraceW(0, SESSION, p, EVENT_TRACE_CONTROL_STOP);

    p->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    g_bs = p->BufferSize; g_min = p->MinimumBuffers;
    g_max = p->MaximumBuffers; g_flush = p->FlushTimer; g_mode = p->LogFileMode;

    g_stage = "start";
    rc = StartTraceW(&hSession, SESSION, p);
    if (rc == ERROR_ALREADY_EXISTS) {
        /* 183 = 同名会话还在（一般是上次被 taskkill /F 或异常退出留下的）。
           这时 StartTrace 返回的句柄**不可用**，却能让后面 Enable/OpenTrace 一路"成功"，
           表现为进程活着、文件每秒在写、但事件永远是 0 —— 2026-12-08 生产路径实测踩到。
           所以 183 绝不能当成功。STOP 之后会话释放是异步的，立刻重起还会再撞 183，
           故按 100ms 间隔重试最多 12 次（1.2s），每次都用全新的 properties：
           ControlTrace(STOP) 会把会话属性回写进同一个 buffer，复用它建新会话等于
           拿旧会话的属性去 StartTrace，是另一条会产生"半死会话"的路。 */
        int i;
        g_startExisting = 1;
        for (i = 0; i < 12 && rc == ERROR_ALREADY_EXISTS; ++i) {
            ControlTraceW(0, SESSION, p, EVENT_TRACE_CONTROL_STOP);
            Sleep(100);
            free(p);
            p = MakeProps();
            if (!p) return -1;
            p->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
            rc = StartTraceW(&hSession, SESSION, p);
            SLOG("  start_retry=%d rc=%d\n", i, rc);
            if (rc == ERROR_ALREADY_EXISTS) continue;
            break;
        }
    }
    if (rc != ERROR_SUCCESS) { free(p); return (int)rc; }

    /* 参数来历见 g_cfgAlt 的注释。首选 kw=0x8000000000000010 / level=4（pyetwkit 实测
       唯一收到事件的组合，且 0x10 正是 `logman query providers` 里 IPv4 的关键字位）；
       Version=2 + IGNORE_KEYWORD_0 在本机稳定返回 87，只作最后的兜底。 */
    ZeroMemory(&etp, sizeof(etp));
    etp.Version = 1;
    g_stage = "enable";
    rc = EnableTraceEx2(hSession, &GUID_KERNEL_NETWORK,
                        EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                        g_cfgAlt ? TRACE_LEVEL_VERBOSE : 4,
                        g_cfgAlt ? 0 : 0x8000000000000010ULL, 0, 0, &etp);
    if (rc != ERROR_SUCCESS) {
        g_stage = "enable_v2";
        ZeroMemory(&etp, sizeof(etp));
        etp.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
        etp.EnableProperty = EVENT_ENABLE_PROPERTY_IGNORE_KEYWORD_0;
        rc = EnableTraceEx2(hSession, &GUID_KERNEL_NETWORK,
                            EVENT_CONTROL_CODE_ENABLE_PROVIDER,
                            g_cfgAlt ? TRACE_LEVEL_VERBOSE : 4, 0, 0, 0, &etp);
        if (rc == ERROR_SUCCESS) g_enableAlt = 1;
    }
    if (rc != ERROR_SUCCESS) {
        g_stage = "enable";
        ControlTraceW(hSession, NULL, p, EVENT_TRACE_CONTROL_STOP);
        free(p);
        return (int)rc;
    }

    ZeroMemory(&lf, sizeof(lf));
    lf.LoggerName = (LPWSTR)SESSION;
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    lf.EventRecordCallback = OnEvent;
    lf.BufferCallback = OnBuffer;
    lf.Context = NULL;
    g_stage = "open";
    hTrace = OpenTraceW(&lf);
    if (hTrace == INVALID_PROCESSTRACE_HANDLE) {
        rc = GetLastError();
        ControlTraceW(hSession, NULL, p, EVENT_TRACE_CONTROL_STOP);
        free(p);
        return (int)(rc ? rc : ERROR_OPEN_FAILED);
    }

    g_stage = "thread";
    th = CreateThread(NULL, 0, PumpThread, (LPVOID)(ULONG_PTR)hTrace, 0, NULL);
    if (!th) {
        ControlTraceW(hSession, NULL, p, EVENT_TRACE_CONTROL_STOP);
        CloseTrace(hTrace);
        free(p);
        return -2;
    }
    SetThreadPriority(th, THREAD_PRIORITY_ABOVE_NORMAL);

    g_stage = "ok";
    g_modeAfter = p->LogFileMode;
    *outProps = p;
    *outSession = hSession;
    *outThread = th;
    return 0;
}

static void EtwStop(EVENT_TRACE_PROPERTIES *p, TRACEHANDLE hSession, HANDLE th)
{
    InterlockedExchange(&g_stop, 1);
    ControlTraceW(hSession, NULL, p, EVENT_TRACE_CONTROL_STOP);
    if (th) {
        if (WaitForSingleObject(th, 3000) == WAIT_TIMEOUT) {
            /* ProcessTrace 没返回：放掉线程，绝不 Terminate（会话已 STOP，进程退出即可） */
            InterlockedExchange(&g_stop, 1);
        }
        CloseHandle(th);
    }
    free(p);
}

static BOOL FlagExists(const WCHAR *dir, const WCHAR *name)
{
    WCHAR path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%s%s", dir, name);
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

static void FlagDelete(const WCHAR *dir, const WCHAR *name)
{
    WCHAR path[MAX_PATH];
    _snwprintf(path, MAX_PATH, L"%s%s", dir, name);
    DeleteFileW(path);
}

/* ---------- selftest：一条命令验完 M5①③④ ---------- */
static int Selftest(int seconds, int warm)
{
    EVENT_TRACE_PROPERTIES *p = NULL;
    TRACEHANDLE hSession = 0;
    HANDLE th = NULL;
    int rc, i;
    DWORD pids = 0;

    rc = EtwStart(&p, &hSession, &th);
    if (rc != 0) {
        SLOG("ETW_FAIL stage=%s rc=%d\n", g_stage, rc);
        SLOG("  props buffer_kb=%lu min=%lu max=%lu flush=%lu mode=0x%lx\n",
             g_bs, g_min, g_max, g_flush, g_mode);
        return 2;
    }
    SLOG("ETW_OK stage=%s enable_alt=%d start_existing=%d props buffer_kb=%lu min=%lu max=%lu flush=%lu mode=0x%lx\n",
         g_stage, g_enableAlt, g_startExisting, g_bs, g_min, g_max, g_flush, g_mode);
    SLOG("  after_start mode=0x%lx\n", g_modeAfter);
    /* M5① 的 E>=100 依赖真实流量：空载 10s 天然可能不够，selftest 只报数不造假 */
    (void)warm;
    for (i = 0; i < seconds; ++i) {
        Sleep(1000);
        SLOG("  t=%ds cb=%ld events=%ld net=%ld\n", i + 1,
             (long)g_cbCalls, (long)g_events, (long)g_netEvents);
    }
    for (i = 0; i < SLOTS; ++i) if (g_slot[i].pid) ++pids;
    SLOG("events=%ld pids=%lu cb_max_us=%llu priv_kb=%lu\n",
           (long)g_events, (unsigned long)pids, g_cbMaxUs, (unsigned long)PrivKB());
    EtwStop(p, hSession, th);
    SLOG("st_trace=0 pump_done=%ld lost=%ld buflost=%ld\n",
           (long)g_pumpDone, (long)g_eventsLost, (long)g_bufLost);
    return (g_netEvents > 0 && pids > 0) ? 0 : 3;
}

/* ---------- 主流程 ---------- */
static int RunCollector(void)
{
    WCHAR dir[MAX_PATH];
    WCHAR lp[MAX_PATH];
    EVENT_TRACE_PROPERTIES *p = NULL;
    TRACEHANDLE hSession = 0;
    HANDLE th = NULL, mutex;
    int rc;
    ULONGLONG lastWrite = 0, lastTotals = 0, lastReset = 0;
    LARGE_INTEGER f, t0, t1;
    double dt;
    ULONGLONG startTick;
    int secs = 0;

    mutex = CreateMutexW(NULL, TRUE, MUTEX_NAME);
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;                        /* 已有采集器在跑，静默退出 */
    }

    StateDir(dir, MAX_PATH);
    if (!dir[0]) { ReleaseMutex(mutex); CloseHandle(mutex); return 1; }

    /* 生产路径也要留日志：本程序由托盘以 runas 拉起、SW_HIDE、没有控制台，
       出问题用户只能复述"没反应"，而我这边一个字节的取证都拿不到。
       每次启动覆盖写，只留最近一次（几 KB）。 */
    _snwprintf(lp, MAX_PATH, L"%s%s", dir, L"etw_run.log");
    g_slog = _wfopen(lp, L"w");
    SLOG("=== collector run admin=%d ===\n", (int)IsUserAnAdmin());

    FlagDelete(dir, L"etw_stop.flag");
    LoadTotals(dir);

    rc = EtwStart(&p, &hSession, &th);
    if (rc != 0) {
        WCHAR err[128];
        SLOG("ETW_FAIL stage=%s rc=%d\n", g_stage, rc);
        SLOG("  props buffer_kb=%lu min=%lu max=%lu flush=%lu mode=0x%lx\n",
             g_bs, g_min, g_max, g_flush, g_mode);
        /* 带上阶段名：主程序只显示"采集器报错"，真正原因靠这个字段定位 */
        _snwprintf(err, 128, L"stage=%S rc=%d", g_stage, rc);
        WriteStats(dir, 0.0, 0, err);     /* 主程序靠 error 字段显示原因 */
        if (g_slog) { fclose(g_slog); g_slog = NULL; }
        ReleaseMutex(mutex); CloseHandle(mutex);
        return 1;
    }
    SLOG("ETW_OK stage=%s enable_alt=%d start_existing=%d props buffer_kb=%lu min=%lu max=%lu flush=%lu mode=0x%lx\n",
         g_stage, g_enableAlt, g_startExisting, g_bs, g_min, g_max, g_flush, g_mode);
    SLOG("  after_start mode=0x%lx (0 = 建的不是实时会话，ProcessTrace 会一直阻塞且收不到事件)\n",
         g_modeAfter);

    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    startTick = GetTickCount64();

    /* P3：启动即写首帧，不等第一个 1s 周期。
       否则主程序会先看到旧帧或缺失，把"已授权"拖成 1~2s 的假未启用。 */
    WriteStats(dir, 0.0, 1, NULL);

    for (;;) {
        Sleep(200);                      /* 控制线程：停止判据的时延上限 */
        if (FlagExists(dir, L"etw_stop.flag")) break;
        if (g_pumpDone) {
            /* ProcessTrace 自己返回了 = 会话已经没了（被外部停掉 / 起的时候拿到的是
               一个将死会话）。以前这里不查，进程会一直活着、每秒写"运行中"却永远 0 事件，
               是最难查的一类故障。现在明确降级：写 enabled=false + error，然后退出。 */
            ControlTraceW(hSession, NULL, p, EVENT_TRACE_CONTROL_STOP);
            SLOG("PUMP_DONE after %llus raw=%ld net=%ld —— 会话被外部停掉或起来就是个将死会话\n",
                 (unsigned long long)(GetTickCount64() - startTick),
                 (long)g_events, (long)g_netEvents);
            WriteStats(dir, 0.0, 0, L"pump_done");
            WriteTotals(dir);
            if (g_slog) { fclose(g_slog); g_slog = NULL; }
            ReleaseMutex(mutex);
            CloseHandle(mutex);
            return 1;
        }
        /* 看门狗：6 秒一次回调都没有 → 换成另一套启用参数重建一次（见 g_cfgAlt 注释）。
           两套都试过仍是 0 就不再重建 —— 那就是这台机器此刻不产生该事件，
           反复重建只会留下半死会话（183 那条老路上的坑）。 */
        if (!g_retried && g_cbCalls == 0 && GetTickCount64() - startTick > 6000) {
            g_retried = 1;
            SLOG("RETRY cb=0 at %I64ums -> switch to alt enable config\n",
                 (unsigned long long)(GetTickCount64() - startTick));
            EtwStop(p, hSession, th);
            g_cfgAlt = 1;
            rc = EtwStart(&p, &hSession, &th);
            if (rc != 0) {
                SLOG("RETRY_FAIL stage=%s rc=%d\n", g_stage, rc);
                WriteStats(dir, 0.0, 0, L"retry_fail");
                WriteTotals(dir);
                if (g_slog) { fclose(g_slog); g_slog = NULL; }
                ReleaseMutex(mutex);
                CloseHandle(mutex);
                return 2;
            }
            SLOG("RETRY_OK stage=%s enable_alt=%d flags=%d kw=0x%I64x lvl=%d\n",
                 g_stage, g_enableAlt, g_cfgAlt ? 0 : 1,
                 (unsigned long long)(g_cfgAlt ? 0 : 0x8000000000000010ULL),
                 g_cfgAlt ? TRACE_LEVEL_VERBOSE : 4);
            startTick = GetTickCount64();
        }
        /* 两套都试完仍无回调：留一行结论，别再让"运行中但全 0"无从解释。
           同一步切到 ESTATS 备用源 —— 本机 Kernel-Network 全程零事件，
           继续等 ETW 只会一直是 0；GetPerTcpConnectionEStats 能拿到真 TCP 字节数。
           切换点放在这里而不是启动时，是为了"能收事件的机器优先用 ETW（覆盖 UDP/v6）"，
           只有在确认 ETW 死掉之后才降级。 */
        if (g_retried && !g_noEvLogged && g_cbCalls == 0 &&
            GetTickCount64() - startTick > 6000) {
            g_noEvLogged = 1;
            SLOG("NO_EVENTS both configs tried, %I64us elapsed, cb=0 —— "
                 "会话可用但本机不产生 Kernel-Network 事件（不是过滤问题）\n",
                 (unsigned long long)(GetTickCount64() - startTick));
            EstSwitch();
            SLOG("ESTATS_ON fallback to GetPerTcpConnectionEStats (TCP only)\n");
        }
        if (FlagExists(dir, L"etw_reset.flag")) {            FlagDelete(dir, L"etw_reset.flag");
            ZeroMemory(g_slot, sizeof(g_slot));
            g_baseN = 0;
            g_prevN = 0;
            NowStr(g_since, 32);
        }
        QueryPerformanceCounter(&t1);
        dt = (double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart;
        if (dt >= 1.0) {
            t0 = t1;
            /* 切到 ESTATS 后每秒采一次：差分累加进同一张 g_slot，
               WriteStats 出来的 totals/rates 直接就是每进程 TCP 真流量。 */
            if (g_srcMode) {
                EstSample();
                /* ESTATS 也开不起来（连提权都 Set 失败）：必须如实报错，
                   不能让 UI 显示"TCP 统计中"却永远 0 —— 那是上一版挨骂的原因。 */
                if (g_estOk == 0 && g_estSetFail > 0)
                    WriteStats(dir, dt, 1, L"estats_set_failed");
                else
                    WriteStats(dir, dt, 1, NULL);
            } else {
                WriteStats(dir, dt, 1, NULL);
            }
            /* 头 30 秒逐秒留痕：够判断"从来没收过事件"和"收了但被过滤" */
            if (++secs <= 30) {
                int r = 0, k;
                for (k = 0; k < SLOTS; ++k) if (g_slot[k].pid) ++r;
                SLOG("  t=%ds cb=%ld raw=%ld net=%ld rows=%d pump=%ld src=%s "
                     "est_ok=%ld est_setfail=%ld up_ms=%llu\n",
                     secs, (long)g_cbCalls, (long)g_events, (long)g_netEvents, r,
                     (long)g_pumpDone, g_srcMode ? "estats" : "etw",
                     (long)g_estOk, (long)g_estSetFail,
                     (unsigned long long)(GetTickCount64() - startTick));
            }
            if (GetTickCount64() - lastTotals > 10000) {
                lastTotals = GetTickCount64();
                WriteTotals(dir);
            }
        }
        (void)lastWrite; (void)lastReset;
    }

    /* 停止顺序（体验侧裁决）：先让 ProcessTrace 返回并写完 totals，
       再写 enabled=false 帧。帧早于任何可能阻塞的等待。 */
    EtwStop(p, hSession, th);
    WriteTotals(dir);
    WriteStats(dir, 0.0, 0, NULL);
    SLOG("STOPPED raw=%ld net=%ld\n", (long)g_events, (long)g_netEvents);
    if (g_slog) { fclose(g_slog); g_slog = NULL; }

    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return 0;
}

int wmain(int argc, wchar_t **argv)
{
    int i, rc;
    int selftest = 0, seconds = 10;

    for (i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--selftest=etw")) selftest = 1;
        else if (!wcsncmp(argv[i], L"--seconds=", 10)) seconds = _wtoi(argv[i] + 10);
    }
    if (seconds <= 0 || seconds > 60) seconds = 10;

    if (selftest) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) AllocConsole();
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
        g_slog = fopen("m5_selftest.log", "w");
        SLOG("=== PulseBarEtw selftest admin=%d seconds=%d ===\n",
             (int)IsUserAnAdmin(), seconds);
        rc = Selftest(seconds, 1);
        SLOG("SELFTEST_DONE rc=%d\n", rc);
        if (g_slog) fclose(g_slog);
        return rc;
    }
    return RunCollector();
}
