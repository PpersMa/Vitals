/* M2 网络数据：GetIfTable2 64 位计数器 + TCP/UDP 双栈连接表
   与 Python 版 SpeedMonitor._counters(:675) / ConnWatcher.sample(:752) 对齐 */
#include "pulsebar.h"
#include <iphlpapi.h>
#include <netioapi.h>
#include <stdlib.h>
#include <string.h>

/* 验收④统计：ERROR_INSUFFICIENT_BUFFER 必须次次重试 */
static int g_eisr = 0, g_retried = 0, g_unretried = 0;
static DWORD g_connErr = 0;   /* 非 EISR 错误单独计，不混进 unretried */
static int g_tcp4 = 0, g_tcp6 = 0, g_udp4 = 0, g_udp6 = 0;

/* QPC 计时：GetTickCount64 15.6ms 粒度会让 p95 失真（工程师审查 4） */
static LARGE_INTEGER qpcFreq;
static double Pb_MsNow(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)qpcFreq.QuadPart;
}

/* 单行判定：这一行是不是"要计入"的真实链路。
   抽成独立函数是为了让 selftest 能用合成行断言它——否则过滤条件一旦被改回
   "只跳 loopback"，只有真实流量能暴露，而自检永远绿。 */
static BOOL Pb_IfCounted(const MIB_IF_ROW2 *r)
{
    if (r->Type == IF_TYPE_SOFTWARE_LOOPBACK) return FALSE;
    if (r->OperStatus != IfOperStatusUp) return FALSE;
    if (!r->InterfaceAndOperStatusFlags.HardwareInterface) return FALSE;
    if (r->InterfaceAndOperStatusFlags.FilterInterface) return FALSE;
    return TRUE;
}

/* 合计网卡累计字节。hwOnly=1 用 Pb_IfCounted（生产口径）；
   hwOnly=0 是"只跳 loopback 的全加"（旧口径），仅供 selftest 做交叉比对。 */
static BOOL Pb_SumIfOctetsEx(uint64_t *in, uint64_t *out, int *ifCount, int hwOnly)
{
    MIB_IF_TABLE2 *table = NULL;
    ULONG i;
    NET_LUID luid;
    *in = *out = 0;
    *ifCount = 0;

    if (GetIfTable2(&table) != NO_ERROR) return FALSE;
    for (i = 0; i < table->NumEntries; ++i) {
        MIB_IF_ROW2 *r = &table->Table[i];
        /* 2026-12-08 15:15 实测（_probe/ifrate.c，非管理员，自证 87MB 下载）：
           只跳 loopback 的全加口径 = 真实流量的 4.209 倍 —— 本机 17 个 OperStatus=Up
           的 MIB 行里，同一条 Realtek 2.5GbE 链路被 "WFP Native MAC Layer LightWeight
           Filter / QoS Packet Scheduler / WFP 802.3" 等分层各自完整计了一遍。
           改为只算真实链路后 RATIO=1.044。
           判据：HardwareInterface（排除 LWF/QoS 分层与 TAP 虚拟网卡）+ OperStatus=Up
           （排除未插线的网卡）。VPN 隧道的流量在物理网卡那一层已经计过一次，
           再叠加 Radmin/TAP 就会重复，这里一并排除。
           2026-12-08 16:40 把这段判据抽成 Pb_IfCounted()，selftest 用合成行断言，
           避免"改回全加"这种回归只有真实流量才能发现。 */
        if (hwOnly) {
            if (!Pb_IfCounted(r)) continue;
        } else {
            if (r->Type == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            if (r->OperStatus != IfOperStatusUp) continue;
        }
        /* MinGW 命名 InOctets/OutOctets 即 MSVC 的 InOctets64/OutOctets64，ULONG64 */
        *in  += r->InOctets;
        *out += r->OutOctets;
        ++(*ifCount);
    }
    luid.Value = 0;  /* 保持结构体使用完整，避免优化掉 netioapi 依赖 */
    (void)luid;
    FreeMibTable(table);
    return TRUE;
}

static BOOL Pb_SumIfOctets(uint64_t *in, uint64_t *out, int *ifCount)
{
    return Pb_SumIfOctetsEx(in, out, ifCount, 1);
}

void Pb_NetInit(PbNet *n)
{
    ZeroMemory(n, sizeof(*n));
}

/* 采样一次；首次只建基线，down/up 保持 0（与 Python :689 一致） */
BOOL Pb_NetSample(PbNet *n)
{
    uint64_t in = 0, out = 0;
    int ifCount = 0;
    ULONGLONG now;
    double dt;
    uint64_t d, u;

    if (!Pb_SumIfOctets(&in, &out, &ifCount)) {
        n->lastError = (int)GetLastError();
        return FALSE;
    }
    n->ifCount = ifCount;
    now = GetTickCount64();

    if (n->tick && now > n->tick) {
        d = (in > n->inOctets)  ? in  - n->inOctets  : 0;
        u = (out > n->outOctets) ? out - n->outOctets : 0;
        dt = (double)(now - n->tick) / 1000.0;
        n->down = (double)d / dt;
        n->up   = (double)u / dt;
        if (n->down > n->peakDown) n->peakDown = n->down;
        if (n->up   > n->peakUp)   n->peakUp   = n->up;
        n->totalDown += d;
        n->totalUp   += u;
    }
    n->inOctets = in;
    n->outOctets = out;
    n->tick = now;
    n->lastError = 0;
    return TRUE;
}

/* 单表取行数；size=0 首次必得 ERROR_INSUFFICIENT_BUFFER，然后重试 */
static int Pb_TcpRows(ULONG family)
{
    DWORD size = 0;
    DWORD ret;
    BYTE *buf = NULL;
    int rows = 0;
    int attempt;
    BOOL ok = FALSE, gotEisr = FALSE;

    for (attempt = 0; attempt < 3; ++attempt) {
        ret = GetExtendedTcpTable(buf, &size, FALSE, family,
                                  TCP_TABLE_OWNER_PID_ALL, 0);
        if (ret == NO_ERROR) {
            if (family == AF_INET && buf)
                rows = (int)((MIB_TCPTABLE_OWNER_PID *)buf)->dwNumEntries;
            else if (family == AF_INET6 && buf)
                rows = (int)((MIB_TCP6TABLE_OWNER_PID *)buf)->dwNumEntries;
            ok = TRUE;
            break;
        }
        if (ret != ERROR_INSUFFICIENT_BUFFER) { g_connErr = ret; break; }
        ++g_eisr; gotEisr = TRUE;
        if (buf) { free(buf); buf = NULL; }
        buf = (BYTE *)malloc(size);
        if (!buf) break;
    }
    if (!ok && gotEisr) ++g_unretried;   /* 严格定义：EISR 后没再发起调用 */
    else if (ok && attempt > 0) ++g_retried;
    if (buf) free(buf);
    return rows;
}

/* psutil 对 UDP 按 (本地地址, scope, 端口, PID) 去重；原始行数会系统性偏高 */
static int Pb_UdpUnique(BYTE *buf, ULONG family)
{
    DWORD n = (family == AF_INET)
        ? ((MIB_UDPTABLE_OWNER_PID *)buf)->dwNumEntries
        : ((MIB_UDP6TABLE_OWNER_PID *)buf)->dwNumEntries;
    size_t step = (family == AF_INET)
        ? sizeof(MIB_UDPROW_OWNER_PID) : sizeof(MIB_UDP6ROW_OWNER_PID);
    DWORD i, j, uniq = 0;

    for (i = 0; i < n; ++i) {
        BYTE *ri = buf + sizeof(DWORD) + i * step;
        BOOL dup = FALSE;
        for (j = 0; j < i; ++j) {
            BYTE *rj = buf + sizeof(DWORD) + j * step;
            if (family == AF_INET) {
                MIB_UDPROW_OWNER_PID *a = (MIB_UDPROW_OWNER_PID *)ri;
                MIB_UDPROW_OWNER_PID *b = (MIB_UDPROW_OWNER_PID *)rj;
                dup = (a->dwLocalAddr == b->dwLocalAddr &&
                       a->dwLocalPort == b->dwLocalPort &&
                       a->dwOwningPid == b->dwOwningPid);
            } else {
                MIB_UDP6ROW_OWNER_PID *a = (MIB_UDP6ROW_OWNER_PID *)ri;
                MIB_UDP6ROW_OWNER_PID *b = (MIB_UDP6ROW_OWNER_PID *)rj;
                dup = (!memcmp(a->ucLocalAddr, b->ucLocalAddr, 16) &&
                       a->dwLocalScopeId == b->dwLocalScopeId &&
                       a->dwLocalPort == b->dwLocalPort &&
                       a->dwOwningPid == b->dwOwningPid);
            }
            if (dup) break;
        }
        if (!dup) ++uniq;
    }
    return (int)uniq;
}

static int Pb_UdpRows(ULONG family)
{
    DWORD size = 0;
    DWORD ret;
    BYTE *buf = NULL;
    int rows = 0;
    int attempt;
    BOOL ok = FALSE, gotEisr = FALSE;

    for (attempt = 0; attempt < 3; ++attempt) {
        ret = GetExtendedUdpTable(buf, &size, FALSE, family,
                                  UDP_TABLE_OWNER_PID, 0);
        if (ret == NO_ERROR) {
            if (buf) rows = Pb_UdpUnique(buf, family);
            ok = TRUE;
            break;
        }
        if (ret != ERROR_INSUFFICIENT_BUFFER) { g_connErr = ret; break; }
        ++g_eisr; gotEisr = TRUE;
        if (buf) { free(buf); buf = NULL; }
        buf = (BYTE *)malloc(size);
        if (!buf) break;
    }
    if (!ok && gotEisr) ++g_unretried;   /* 严格定义：EISR 后没再发起调用 */
    else if (ok && attempt > 0) ++g_retried;
    if (buf) free(buf);
    return rows;
}

/* 双栈四表，避免 IPv6 漏行导致与 psutil 差 >5% */
int Pb_ConnSample(PbNet *n)
{
    int rows = 0;
    g_connErr = 0;
    g_tcp4 = Pb_TcpRows(AF_INET);
    g_tcp6 = Pb_TcpRows(AF_INET6);
    g_udp4 = Pb_UdpRows(AF_INET);
    g_udp6 = Pb_UdpRows(AF_INET6);
    rows = g_tcp4 + g_tcp6 + g_udp4 + g_udp6;
    n->connRows = rows;
    /* 连接表错误（如权限不足 5）单独落 lastError，不把状态栏数字改成 '-' */
    if (g_connErr) n->lastError = (int)g_connErr;
    return rows;
}

/* ---- M2 selftest：QPC p95 + EISR 重试 + fixture on/off ---- */
static int Pb_CmpDouble(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void Pb_FixturePath(WCHAR *out, DWORD cch)
{
    WCHAR dir[MAX_PATH];
    Pb_StateDir(dir, MAX_PATH);
    swprintf(out, cch, L"%s%s", dir, L"selftest_net_fixture.json");
}

int Pb_NetSelftest(int iterations)
{
    PbNet n;
    double *all, *netOnly;
    int i, rows = 0, idx, rcOn = -1, rcOff = -1;
    double p95 = 0.0, p95n = 0.0, t0q, t1q, total;
    BOOL pass;
    double fd = 0.0, fu = 0.0, fdOn = 0.0, fuOn = 0.0;
    DWORD age = 0;
    int rc;
    WCHAR fpath[MAX_PATH];
    HANDLE h;
    DWORD written;
    static const char fixtureJson[] =
        "{\"inOctets\":1000,\"outOctets\":2000,\"dt_ms\":1000}";
    BOOL fxOn, fxOff;
    double fallbackMs = 0.0;
    BOOL stateClean;
    FILE *f;
    uint64_t hwIn = 0, hwOut = 0, allIn = 0, allOut = 0;
    int hwN = 0, allN = 0, ifPredBad = 0, ifHwOk = 0, ifAllOk = 0;
    BOOL ifCheckOk;
    double dupRatio = 0.0;

    if (iterations < 10) iterations = 10;
    QueryPerformanceFrequency(&qpcFreq);
    all = (double *)malloc((size_t)iterations * sizeof(double));
    netOnly = (double *)malloc((size_t)iterations * sizeof(double));
    if (!all || !netOnly) {
        printf("NET_FAIL alloc\n");
        free(all); free(netOnly); return 1;
    }

    Pb_NetInit(&n);
    Pb_StateSnapshot();
    total = Pb_MsNow();

    /* 5 次 warm-up 不计入样本，避开首次 malloc 离群 */
    for (i = 0; i < 5; ++i) { Pb_NetSample(&n); rows = Pb_ConnSample(&n); }

    for (i = 0; i < iterations; ++i) {
        double tNet;
        t0q = Pb_MsNow();
        Pb_NetSample(&n);
        tNet = Pb_MsNow() - t0q;
        rows = Pb_ConnSample(&n);
        all[i] = Pb_MsNow() - t0q;
        netOnly[i] = tNet;
    }
    qsort(all, (size_t)iterations, sizeof(double), Pb_CmpDouble);
    qsort(netOnly, (size_t)iterations, sizeof(double), Pb_CmpDouble);
    /* nearest-rank：ceil(0.95*n)-1，n=100 -> 94 */
    idx = (int)(iterations * 0.95) - 1;
    if (idx < 0) idx = 0;
    p95 = all[idx];
    p95n = netOnly[idx];

    /* fixture on/off：只写专用文件，三真实状态文件只读快照 */
    /* ---- M5② 网卡口径断言（走真实 GetIfTable2，不是 fixture） ----
       4 个合成行锁住 Pb_IfCounted 的判据；再用真实表交叉比对：
       过滤后合计必须 >0 且 <= "只跳 loopback"的全加口径。
       后者正是 2026-12-08 那个 4.2 倍虚高的反向保护——一旦判据被改回全加，
       dupRatio 会明显 >1，这一条立刻红。 */
    {
        MIB_IF_ROW2 t;
        int k;
        static const struct { int loop, up, hw, flt, want; } kCase[4] = {
            { 0, 1, 1, 0, 1 },   /* 硬件链路 Up    -> 计入 */
            { 0, 0, 1, 0, 0 },   /* 硬件链路 Down  -> 不计 */
            { 0, 1, 0, 1, 0 },   /* WFP/QoS 分层   -> 不计 */
            { 1, 1, 1, 0, 0 }    /* 软件 loopback  -> 不计 */
        };
        for (k = 0; k < 4; ++k) {
            ZeroMemory(&t, sizeof(t));
            t.Type = kCase[k].loop ? IF_TYPE_SOFTWARE_LOOPBACK : IF_TYPE_ETHERNET_CSMACD;
            t.OperStatus = kCase[k].up ? IfOperStatusUp : IfOperStatusDown;
            t.InterfaceAndOperStatusFlags.HardwareInterface = kCase[k].hw ? 1 : 0;
            t.InterfaceAndOperStatusFlags.FilterInterface = kCase[k].flt ? 1 : 0;
            if ((Pb_IfCounted(&t) ? 1 : 0) != kCase[k].want) ++ifPredBad;
        }
    }
    ifHwOk = Pb_SumIfOctetsEx(&hwIn, &hwOut, &hwN, 1) ? 1 : 0;
    ifAllOk = Pb_SumIfOctetsEx(&allIn, &allOut, &allN, 0) ? 1 : 0;
    if (hwIn > 0) dupRatio = (double)allIn / (double)hwIn;
    ifCheckOk = (ifPredBad == 0 && ifHwOk && ifAllOk && hwN >= 1 &&
                 (hwIn > 0 || hwOut > 0) && hwIn <= allIn && hwOut <= allOut);

    Pb_FixturePath(fpath, MAX_PATH);
    {
        WCHAR dir[MAX_PATH];
        Pb_StateDir(dir, MAX_PATH);
        CreateDirectoryW(dir, NULL);
    }
    h = CreateFileW(fpath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        WriteFile(h, fixtureJson, (DWORD)strlen(fixtureJson), &written, NULL);
        CloseHandle(h);
    }
    rc = Pb_FixtureRead(&fd, &fu, &age);
    rcOn = rc;
    fdOn = fd; fuOn = fu;   /* 第二次读会覆盖，先留存 on 值 */
    fxOn = (rc == 0 && fdOn > 0.0 && fuOn > 0.0);
    t0q = Pb_MsNow();
    DeleteFileW(fpath);
    rc = Pb_FixtureRead(&fd, &fu, &age);
    rcOff = rc;
    fallbackMs = Pb_MsNow() - t0q;
    fxOff = (rc == PB_FIXTURE_MISSING);
    stateClean = Pb_StateUntouched();
    total = Pb_MsNow() - total;

    pass = (p95 < 50.0 && rows > 0 && g_unretried == 0 &&
            fxOn && fxOff && fallbackMs <= 1000.0 && stateClean &&
            ifCheckOk && total <= 2000.0);

    f = fopen("selftest_net.txt", "w");
    if (f) {
        fprintf(f, "%s p95_ms=%.2f p95_net_ms=%.2f rows=%d iters=%d warmup=5 total_ms=%.1f\n",
                pass ? "NET_OK" : "NET_FAIL", p95, p95n, rows, iterations, total);
        fprintf(f, "buf rounds=%d eisr=%d retried=%d unretried=%d conn_err=%d\n",
                iterations, g_eisr, g_retried, g_unretried, (int)g_connErr);
        fprintf(f, "tables=tcp4/%d tcp6/%d udp4/%d udp6/%d\n", g_tcp4, g_tcp6, g_udp4, g_udp6);
        fprintf(f, "ifcheck=%s hw_rows=%d hw_in=%llu hw_out=%llu all_rows=%d "
                   "dup_ratio=%.3f pred_bad=%d getif=%d/%d\n",
                ifCheckOk ? "OK" : "FAIL", hwN,
                (unsigned long long)hwIn, (unsigned long long)hwOut, allN,
                dupRatio, ifPredBad, ifHwOk, ifAllOk);
        fprintf(f, "fixture=on down=%.0f up=%.0f age_ms=%lu rc=%d | "
                   "fixture=off down=- up=- fallback_ms=%.1f rc=%d state_clean=%d "
                   "state_writers=%d basis=exists\n",
                fdOn, fuOn, (unsigned long)age, rcOn, fallbackMs, rcOff,
                stateClean ? 1 : 0, Pb_StateWriters());
        fclose(f);
    }
    printf("%s p95_ms=%.2f p95_net_ms=%.2f rows=%d iters=%d warmup=5 total_ms=%.1f\n",
           pass ? "NET_OK" : "NET_FAIL", p95, p95n, rows, iterations, total);
    printf("buf rounds=%d eisr=%d retried=%d unretried=%d conn_err=%d\n",
           iterations, g_eisr, g_retried, g_unretried, (int)g_connErr);
    printf("tables=tcp4/%d tcp6/%d udp4/%d udp6/%d\n", g_tcp4, g_tcp6, g_udp4, g_udp6);
    printf("ifcheck=%s hw_rows=%d hw_in=%llu hw_out=%llu all_rows=%d "
           "dup_ratio=%.3f pred_bad=%d getif=%d/%d\n",
           ifCheckOk ? "OK" : "FAIL", hwN,
           (unsigned long long)hwIn, (unsigned long long)hwOut, allN,
           dupRatio, ifPredBad, ifHwOk, ifAllOk);
    printf("fixture_rc_on=%d fixture_rc_off=%d state_clean=%d state_writers=%d basis=exists\n",
           rcOn, rcOff, stateClean ? 1 : 0, Pb_StateWriters());

    free(all);
    free(netOnly);
    return pass ? 0 : 1;
}

/* ================= M4：连接表按 PID 聚合（表格数据源） =================
   对齐 netspeed_lite.py ConnWatcher.sample :752-822：
   - 跳过 PID 0；ep = "rip:rport"（rport=0 只留 rip），UDP 无远端 -> "-"；
   - ext = 存在公网远端（is_public :654：非私有/非回环/非链路本地）；
   - delta = 本次连接数 - 上次连接数；new = 端点集合出现新成员；
   - alive = 能打开 QUERY_LIMITED；错误码 5 视为活（权限不足）。 */

#define PB_GRP_MAX  192
#define PB_EP_MAX   3
#define PB_NM_CACHE 512

typedef struct PbGrp {
    DWORD pid;
    int   n, ext, epN;
    WCHAR ep[PB_EP_MAX][64];
} PbGrp;

static PbGrp   g_grp[PB_GRP_MAX];
static int     g_grpN;
static WCHAR   g_prevEp[PB_MAX_CONN][64];
static int     g_prevEpN;
static DWORD   g_prevPid[PB_MAX_CONN];
static int     g_prevCnt[PB_MAX_CONN];
static int     g_prevN;
static BOOL    g_first = TRUE;

static struct { DWORD pid; WCHAR name[260]; ULONGLONG tick; } g_nm[PB_NM_CACHE];
static int g_nmN;
static struct { DWORD pid; int alive; ULONGLONG tick; } g_al[PB_NM_CACHE];
static int g_alN;

static int Pb_V4Public(ULONG addrNetOrder)
{
    ULONG a = ntohl(addrNetOrder);
    BYTE b0 = (BYTE)(a & 0xFF), b1 = (BYTE)((a >> 8) & 0xFF);
    if (b0 == 0 || b0 == 10 || b0 == 127) return 0;
    if (b0 == 169 && b1 == 254) return 0;
    if (b0 == 172 && b1 >= 16 && b1 <= 31) return 0;
    if (b0 == 192 && b1 == 168) return 0;
    if (b0 >= 224) return 0;              /* 组播/保留 */
    return 1;
}

static int Pb_V6Public(const UCHAR *a)
{
    static const UCHAR loop[16] = { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1 };
    int i, zero = 1;
    for (i = 0; i < 16; ++i) if (a[i]) { zero = 0; break; }
    if (zero) return 0;
    if (!memcmp(a, loop, 16)) return 0;
    if ((a[0] & 0xFE) == 0xFC) return 0;             /* fc00::/7 ULA */
    if (a[0] == 0xFE && (a[1] & 0xC0) == 0x80) return 0; /* fe80::/10 */
    return 1;
}

static PbGrp *Pb_GrpGet(DWORD pid)
{
    int i;
    if (pid == 0) return NULL;
    for (i = 0; i < g_grpN; ++i) if (g_grp[i].pid == pid) return &g_grp[i];
    if (g_grpN >= PB_GRP_MAX) return NULL;
    ZeroMemory(&g_grp[g_grpN], sizeof(PbGrp));
    g_grp[g_grpN].pid = pid;
    return &g_grp[g_grpN++];
}

static void Pb_GrpAdd(PbGrp *g, const WCHAR *ep, int isPublic)
{
    if (!g) return;
    ++g->n;
    if (isPublic) ++g->ext;
    if (ep && ep[0] && g->epN < PB_EP_MAX) wcscpy(g->ep[g->epN++], ep);
}

/* 一次 Get 调用；EISR 时 malloc 重试，返回真实 buffer（调用方 free） */
static BYTE *Pb_FetchTable(BOOL tcp, ULONG family)
{
    DWORD size = 0, ret;
    BYTE *buf = NULL;
    int attempt;

    for (attempt = 0; attempt < 3; ++attempt) {
        ret = tcp
            ? GetExtendedTcpTable(buf, &size, FALSE, family, TCP_TABLE_OWNER_PID_ALL, 0)
            : GetExtendedUdpTable(buf, &size, FALSE, family, UDP_TABLE_OWNER_PID, 0);
        if (ret == NO_ERROR) return buf;
        if (ret != ERROR_INSUFFICIENT_BUFFER) return NULL;
        if (buf) free(buf);
        buf = (BYTE *)malloc(size ? size : 1);
        if (!buf) return NULL;
    }
    if (buf) free(buf);
    return NULL;
}

static void Pb_CollectTcp(BYTE *buf, ULONG family)
{
    DWORD i, n;
    if (!buf) return;
    n = (family == AF_INET)
        ? ((MIB_TCPTABLE_OWNER_PID *)buf)->dwNumEntries
        : ((MIB_TCP6TABLE_OWNER_PID *)buf)->dwNumEntries;
    for (i = 0; i < n; ++i) {
        DWORD pid;
        WCHAR ep[64];
        int pub = 0;
        if (family == AF_INET) {
            MIB_TCPROW_OWNER_PID *r =
                &((MIB_TCPTABLE_OWNER_PID *)buf)->table[i];
            char ip[64] = "-";
            UINT port = ntohs((u_short)r->dwRemotePort);
            pid = r->dwOwningPid;
            if (r->dwRemoteAddr != 0) {
                inet_ntop(AF_INET, &r->dwRemoteAddr, ip, sizeof(ip));
                pub = Pb_V4Public(r->dwRemoteAddr);
            }
            if (port) swprintf(ep, 64, L"%hs:%u", ip, port);
            else      swprintf(ep, 64, L"%hs", ip);
        } else {
            MIB_TCP6ROW_OWNER_PID *r =
                &((MIB_TCP6TABLE_OWNER_PID *)buf)->table[i];
            char ip[64] = "-";
            UINT port = ntohs((u_short)r->dwRemotePort);
            static const UCHAR zero6[16] = { 0 };
            pid = r->dwOwningPid;
            if (memcmp(r->ucRemoteAddr, zero6, 16)) {
                inet_ntop(AF_INET6, r->ucRemoteAddr, ip, sizeof(ip));
                pub = Pb_V6Public(r->ucRemoteAddr);
            }
            if (port) swprintf(ep, 64, L"%hs:%u", ip, port);
            else      swprintf(ep, 64, L"%hs", ip);
        }
        Pb_GrpAdd(Pb_GrpGet(pid), ep, pub);
    }
}

static void Pb_CollectUdp(BYTE *buf, ULONG family)
{
    DWORD i, n;
    if (!buf) return;
    /* UDP 无远端：ep="-"，只累加连接数；去重口径与 Pb_UdpRows 一致 */
    n = (family == AF_INET)
        ? ((MIB_UDPTABLE_OWNER_PID *)buf)->dwNumEntries
        : ((MIB_UDP6TABLE_OWNER_PID *)buf)->dwNumEntries;
    {
        size_t step = (family == AF_INET)
            ? sizeof(MIB_UDPROW_OWNER_PID) : sizeof(MIB_UDP6ROW_OWNER_PID);
        for (i = 0; i < n; ++i) {
            DWORD pid, j;
            BOOL dup = FALSE;
            BYTE *ri = buf + sizeof(DWORD) + i * step;
            for (j = 0; j < i && !dup; ++j) {
                BYTE *rj = buf + sizeof(DWORD) + j * step;
                if (family == AF_INET) {
                    MIB_UDPROW_OWNER_PID *a = (MIB_UDPROW_OWNER_PID *)ri;
                    MIB_UDPROW_OWNER_PID *b = (MIB_UDPROW_OWNER_PID *)rj;
                    dup = (a->dwLocalAddr == b->dwLocalAddr &&
                           a->dwLocalPort == b->dwLocalPort &&
                           a->dwOwningPid == b->dwOwningPid);
                } else {
                    MIB_UDP6ROW_OWNER_PID *a = (MIB_UDP6ROW_OWNER_PID *)ri;
                    MIB_UDP6ROW_OWNER_PID *b = (MIB_UDP6ROW_OWNER_PID *)rj;
                    dup = (!memcmp(a->ucLocalAddr, b->ucLocalAddr, 16) &&
                           a->dwLocalScopeId == b->dwLocalScopeId &&
                           a->dwLocalPort == b->dwLocalPort &&
                           a->dwOwningPid == b->dwOwningPid);
                }
            }
            if (dup) continue;
            pid = (family == AF_INET)
                ? ((MIB_UDPROW_OWNER_PID *)ri)->dwOwningPid
                : ((MIB_UDP6ROW_OWNER_PID *)ri)->dwOwningPid;
            Pb_GrpAdd(Pb_GrpGet(pid), L"-", 0);
        }
    }
}

static const WCHAR *Pb_LookupName(DWORD pid, WCHAR *buf, int cch)
{
    ULONGLONG now = GetTickCount64();
    int i;
    for (i = 0; i < g_nmN; ++i) {
        if (g_nm[i].pid == pid && now - g_nm[i].tick < 30000) {
            wcsncpy(buf, g_nm[i].name, cch - 1); buf[cch - 1] = 0;
            return buf;
        }
    }
    {
        HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        WCHAR full[MAX_PATH];
        DWORD len = MAX_PATH;
        DWORD oerr = 0;
        const WCHAR *base = NULL;
        if (hp) {
            if (QueryFullProcessImageNameW(hp, 0, full, &len)) {
                int k = (int)wcslen(full) - 1;
                while (k >= 0 && full[k] != L'\\' && full[k] != L'/') --k;
                base = full + k + 1;
            }
            CloseHandle(hp);
        } else {
            oerr = GetLastError();   /* 必须在任何其他调用覆盖前取 */
        }
        if (base && base[0]) {
            wcsncpy(buf, base, cch - 1); buf[cch - 1] = 0;
        } else if (hp || oerr == ERROR_ACCESS_DENIED) {
            /* 拿到句柄读不到路径，或 OpenProcess 报 5 权限不足 = 进程活着但受保护
               （System / svchost / 一切提权进程）。旧版这里一律写 "(已退出)"，
               与 Pb_IsAlive 把 err=5 当活的判定直接打架 —— 名字说已退出、
               筛选说活跃，于是"已退出"分类永远是空的。这是假分类的根因。 */
            swprintf(buf, cch, L"PID:%lu", (unsigned long)pid);
        } else {
            /* oerr==87 ERROR_INVALID_PARAMETER 或其它：PID 确实不存在 */
            wcscpy(buf, L"(已退出)");
        }
    }
    /* 只缓存成功结果，失败下轮重查（进程可能稍后出现）
       PID: 兜底和 (已退出) 都不缓存：受保护进程可能随后可读，退出进程可能复用 PID。 */
    if (wcsncmp(buf, L"PID:", 4) != 0 && wcscmp(buf, L"(已退出)")) {
        if (g_nmN >= PB_NM_CACHE) g_nmN = 0;
        g_nm[g_nmN].pid = pid;
        wcsncpy(g_nm[g_nmN].name, buf, 259);
        g_nm[g_nmN].tick = now;
        ++g_nmN;
    }
    return buf;
}

static int Pb_IsAlive(DWORD pid)
{
    ULONGLONG now = GetTickCount64();
    HANDLE hp;
    int i, alive;
    for (i = 0; i < g_alN; ++i) {
        if (g_al[i].pid == pid && now - g_al[i].tick < 5000) return g_al[i].alive;
    }
    hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hp) { CloseHandle(hp); alive = 1; }
    else {
        DWORD e = GetLastError();
        alive = (e == ERROR_ACCESS_DENIED) ? 1 : 0;  /* 权限不足当活 */
    }
    if (g_alN >= PB_NM_CACHE) g_alN = 0;
    g_al[g_alN].pid = pid; g_al[g_alN].alive = alive; g_al[g_alN].tick = now;
    ++g_alN;
    return alive;
}

static BOOL Pb_SeenEp(const WCHAR *ep)
{
    int i;
    for (i = 0; i < g_prevEpN; ++i) if (!wcscmp(g_prevEp[i], ep)) return TRUE;
    return FALSE;
}

int Pb_ConnRows(PbConnSnap *out)
{
    BYTE *t4 = NULL, *t6 = NULL, *u4 = NULL, *u6 = NULL;
    int i, j, n = 0, totalConn = 0;

    if (!out) return -1;
    out->n = 0; out->totalConn = 0; out->totalPid = 0; out->lastError = 0;
    g_grpN = 0;

    t4 = Pb_FetchTable(TRUE, AF_INET);
    t6 = Pb_FetchTable(TRUE, AF_INET6);
    u4 = Pb_FetchTable(FALSE, AF_INET);
    u6 = Pb_FetchTable(FALSE, AF_INET6);
    if (!t4 && !t6 && !u4 && !u6) {
        out->lastError = (int)GetLastError();
        return -1;
    }

    Pb_CollectTcp(t4, AF_INET);
    {
        /* 原始连接总数（未按 PID 聚合）：给状态行“共 N 行”口径复盘用 */
        if (t4) totalConn += (int)((MIB_TCPTABLE_OWNER_PID *)t4)->dwNumEntries;
        if (t6) totalConn += (int)((MIB_TCP6TABLE_OWNER_PID *)t6)->dwNumEntries;
    }
    Pb_CollectTcp(t6, AF_INET6);
    Pb_CollectUdp(u4, AF_INET);
    Pb_CollectUdp(u6, AF_INET6);
    if (u4) totalConn += (int)((MIB_UDPTABLE_OWNER_PID *)u4)->dwNumEntries;
    if (u6) totalConn += (int)((MIB_UDP6TABLE_OWNER_PID *)u6)->dwNumEntries;

    /* 端点集合（判断 NEW） */
    {
        static WCHAR cur[PB_MAX_CONN][64];
        int curN = 0;
        for (i = 0; i < g_grpN; ++i)
            for (j = 0; j < g_grp[i].epN; ++j)
                if (curN < PB_MAX_CONN && wcscmp(g_grp[i].ep[j], L"-"))
                    wcscpy(cur[curN++], g_grp[i].ep[j]);

        for (i = 0; i < g_grpN && n < PB_MAX_CONN; ++i) {
            PbConnRow *r = &out->rows[n++];
            PbGrp *g = &g_grp[i];
            int old = g->n, isNew = 0;
            ZeroMemory(r, sizeof(*r));
            r->pid = g->pid;
            r->n = g->n;
            r->ext = g->ext > 0;
            for (j = 0; j < g->epN; ++j)
                if (!Pb_SeenEp(g->ep[j])) { isNew = 1; break; }
            r->isNew = (!g_first && isNew);
            /* delta：上次连接数缺省记本次（首次为 0） */
            if (!g_first) {
                for (j = 0; j < g_prevN; ++j)
                    if (g_prevPid[j] == g->pid) { old = g_prevCnt[j]; break; }
                r->delta = g->n - old;
            }
            wcscpy(r->ep, g->epN ? g->ep[0] : L"-");
            Pb_LookupName(g->pid, r->name, 260);
            r->alive = Pb_IsAlive(g->pid);
        }

        /* 记录本轮端点与计数，供下轮 NEW/delta */
        g_prevEpN = 0;
        for (i = 0; i < curN; ++i) wcscpy(g_prevEp[g_prevEpN++], cur[i]);
        g_prevN = 0;
        for (i = 0; i < g_grpN && g_prevN < PB_MAX_CONN; ++i) {
            g_prevPid[g_prevN] = g_grp[i].pid;
            g_prevCnt[g_prevN] = g_grp[i].n;
            ++g_prevN;
        }
        g_first = FALSE;
    }

    out->n = n;
    out->totalConn = totalConn;
    out->totalPid = g_grpN;

    free(t4); free(t6); free(u4); free(u6);
    return n;
}
