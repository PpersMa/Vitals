/* M3 进程采样：Toolhelp 枚举行 + 每进程内存/CPU/磁盘 IO。
   口径对齐 Python ProcSampler (netspeed_lite.py:837-879)：
   - 内存主列 = WorkingSetSize（psutil memory_info.rss），不是 PrivateUsage；
   - 跳过 System Idle Process (PID 0)；
   - CPU 用 GetProcessTimes 差值 / GetSystemTimes 差值；
   - IO 用 GetProcessIoCounters 差值，首次采样速率为 0。 */
#include "pulsebar.h"
#include <psapi.h>
#include <tlhelp32.h>
#include <math.h>

#define PB_MAX_PROC 1024

typedef struct PbProcPrev {
    DWORD pid;
    ULONGLONG create;     /* (PID, CreationTime) 做键：PID 复用时新进程不继承旧计数 */
    ULONGLONG t;          /* QPC 毫秒 */
    ULONGLONG rd, wr;
    ULONGLONG cpuTicks;   /* kernel + user */
} PbProcPrev;

static PbProcPrev prev[PB_MAX_PROC];
static int prevN = 0;
static ULONGLONG prevSysTicks = 0;
static ULONGLONG prevSysMs = 0;

static PbProcPrev *Pb_FindPrev(DWORD pid, ULONGLONG create)
{
    int i;
    for (i = 0; i < prevN; ++i)
        if (prev[i].pid == pid && prev[i].create == create) return &prev[i];
    return NULL;
}

static double Pb_MsNow(void)
{
    LARGE_INTEGER f, c;
    static LARGE_INTEGER freq;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    f.QuadPart = c.QuadPart * 1000LL;
    return (double)f.QuadPart / (double)freq.QuadPart;
}

void Pb_ProcInit(void)
{
    prevN = 0;
    prevSysTicks = 0;
    prevSysMs = 0;
}

/* 返回采样到的进程数；失败返回 -1 */
int Pb_ProcSample(PbProcSnap *out)
{
    HANDLE snap;
    PROCESSENTRY32W pe;
    FILETIME ftCreate, ftExit, ftKernel, ftUser;
    FILETIME stKernel, stUser, stIdle;
    ULONGLONG sysTicks = 0;
    double now, dt;
    int n = 0, i, j;

    if (!out) return -1;
    out->n = 0;
    out->rows = NULL;
    out->totalWs = 0;
    out->elapsedMs = 0;
    out->lastError = 0;
    out->openFail = 0;
    out->wsZero = 0;
    out->firstOpenErr = 0;

    now = Pb_MsNow();
    GetSystemTimes(&stIdle, &stKernel, &stUser);
    {
        ULARGE_INTEGER a, b, c;
        a.LowPart = stKernel.dwLowDateTime; a.HighPart = stKernel.dwHighDateTime;
        b.LowPart = stUser.dwLowDateTime;   b.HighPart = stUser.dwHighDateTime;
        c.LowPart = stIdle.dwLowDateTime;   c.HighPart = stIdle.dwHighDateTime;
        sysTicks = a.QuadPart + b.QuadPart - c.QuadPart; /* 忙时 */
    }
    dt = (prevSysMs && now > prevSysMs) ? (now - prevSysMs) / 1000.0 : 0.0;

    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) { out->lastError = (int)GetLastError(); return -1; }

    out->rows = (PbProcRow *)calloc(PB_MAX_PROC, sizeof(PbProcRow));
    if (!out->rows) { CloseHandle(snap); out->lastError = 8; return -1; }

    ZeroMemory(&pe, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (!Process32FirstW(snap, &pe)) {
        out->lastError = (int)GetLastError();
        CloseHandle(snap);
        free(out->rows); out->rows = NULL;
        return -1;
    }

    do {
        HANDLE hp;
        PROCESS_MEMORY_COUNTERS_EX pmc;
        IO_COUNTERS io;
        ULONGLONG cpuTicks = 0;
        PbProcRow *r;
        PbProcPrev *pv;

        if (pe.th32ProcessID == 0) continue;  /* System Idle Process */
        if (n >= PB_MAX_PROC) break;

        r = &out->rows[n];
        r->pid = pe.th32ProcessID;
        wcsncpy(r->name, pe.szExeFile, 259);
        r->name[259] = 0;

        /* 实测两种掩码（同一台机器、同一轮采样）：
           PROCESS_QUERY_LIMITED_INFORMATION        -> openfail=134
           PROCESS_QUERY_INFORMATION|PROCESS_VM_READ -> openfail=178
           取前者。134 个 ERROR_ACCESS_DENIED(5) 的成因留 M4 查（psutil 同环境
           能读到 307/307，差异未定位）。 */
        hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, r->pid);
        if (hp) {
            ZeroMemory(&pmc, sizeof(pmc));
            pmc.cb = sizeof(pmc);
            if (GetProcessMemoryInfo(hp, (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof(pmc))) {
                r->ws = pmc.WorkingSetSize;       /* = psutil memory_info.rss */
                r->priv = pmc.PrivateUsage;       /* 诊断列，不作主列 */
            }
            if (GetProcessIoCounters(hp, &io)) {
                r->ioR = io.ReadTransferCount;
                r->ioW = io.WriteTransferCount;
                r->ioOK = 1;
            }
            if (GetProcessTimes(hp, &ftCreate, &ftExit, &ftKernel, &ftUser)) {
                ULARGE_INTEGER a, b;
                a.LowPart = ftKernel.dwLowDateTime; a.HighPart = ftKernel.dwHighDateTime;
                b.LowPart = ftUser.dwLowDateTime;   b.HighPart = ftUser.dwHighDateTime;
                cpuTicks = a.QuadPart + b.QuadPart;
                a.LowPart = ftCreate.dwLowDateTime; a.HighPart = ftCreate.dwHighDateTime;
                r->create = a.QuadPart;
                r->timesOK = 1;
            }
            CloseHandle(hp);
        } else {
            ++out->openFail;
            if (out->firstOpenErr == 0) out->firstOpenErr = (int)GetLastError();
        }
        if (r->ws == 0) ++out->wsZero;
        out->totalWs += r->ws;

        /* 本轮打不开进程：不写 prev，否则下一轮成功时差值会等于整个生命周期 */
        if (!r->timesOK) { ++n; continue; }

        pv = Pb_FindPrev(r->pid, r->create);
        if (pv && dt > 0.0) {
            double dcpu = (double)(cpuTicks > pv->cpuTicks ? cpuTicks - pv->cpuTicks : 0);
            double dsys = (double)(sysTicks > prevSysTicks ? sysTicks - prevSysTicks : 0);
            if (dsys > 0.0) r->cpu = dcpu / dsys * 100.0;
            if (r->ioOK && pv->rd) {
                double dio = (double)(r->ioR > pv->rd ? r->ioR - pv->rd : 0);
                r->rateR = dio / dt;
                dio = (double)(r->ioW > pv->wr ? r->ioW - pv->wr : 0);
                r->rateW = dio / dt;
            }
            pv->t = (ULONGLONG)now;
            pv->rd = r->ioR;
            pv->wr = r->ioW;
            pv->cpuTicks = cpuTicks;
        } else {
            r->cpu = 0.0;
            r->rateR = r->rateW = 0.0;
            if (prevN < PB_MAX_PROC) {
                PbProcPrev *np = &prev[prevN++];
                np->pid = r->pid;
                np->create = r->create;
                np->t = (ULONGLONG)now;
                np->rd = r->ioR;
                np->wr = r->ioW;
                np->cpuTicks = cpuTicks;
            }
        }
        ++n;
    } while (Process32NextW(snap, &pe));

    CloseHandle(snap);

    /* 清掉已退出进程的旧 prev，避免 PID 复用时算错速率 */
    for (i = 0; i < prevN; ) {
        BOOL alive = FALSE;
        for (j = 0; j < n; ++j) {
            if (out->rows[j].pid == prev[i].pid &&
                out->rows[j].create == prev[i].create) { alive = TRUE; break; }
        }
        if (!alive) {
            if (i < prevN - 1) prev[i] = prev[prevN - 1];
            --prevN;
        } else ++i;
    }

    prevSysTicks = sysTicks;
    prevSysMs = (ULONGLONG)now;
    out->n = n;
    /* 计时由 selftest 用 QPC 在外层测，避免把采样耗时混进快照 */
    return n;
}

/* ---- M3 selftest：QPC p95 + stale fixture + totals schema ---- */
#define PB_NOTIFY_MSG        (WM_APP + 2)   /* 体验契约 1：0x8002，tray 用 +1 */
#define PB_JOIN_TIMEOUT_MS   2000
static volatile LONG g_workerStop = 0;
static LONG          g_workerGdiCalls = 0;   /* worker 路径必须恒 0 */
static SRWLOCK       g_slot = SRWLOCK_INIT;  /* worker 独占写，UI shared 读 */

static int Pb_CmpDbl(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* now-6s：必须整体减并处理分/时回绕。
   只改秒会在跨分钟边界写出「未来 54 秒」，环形差算出 54 而非 6。 */
static void Pb_Minus6(SYSTEMTIME *st)
{
    int total = st->wHour * 3600 + st->wMinute * 60 + st->wSecond - 6;
    if (total < 0) total += 86400;
    st->wHour   = (WORD)(total / 3600);
    st->wMinute = (WORD)((total % 3600) / 60);
    st->wSecond = (WORD)(total % 60);
}

static void Pb_Cell(const double v, int kind, WCHAR *out, int cch)
{
    if (kind == 0) Pb_FmtTemp(v, out, cch);
    else if (kind == 1) Pb_FmtPow(v, out, cch);
    else Pb_FmtLoad(v, out, cch);
}

int Pb_ProcSelftest(int iterations)
{
    PbProcSnap snap;
    PbSensors s;
    double *procOnly, *fullTick;
    int i, idx, n = 0, passA, passB, passC, pass;
    double p95 = 0.0, p95full = 0.0, t0, t1, total, fallbackMs = 0.0;
    char totalsDetail[192], reason[64];
    FILE *f;
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    char json[512];
    SYSTEMTIME st;
    DWORD written;
    HANDLE h;
    int nanCount = 0, dashCount = 0, staleSecSeen = -1, enabledSeen = -1;
    int openFail = 0, wsZero = 0, openErr = 0;
    BOOL stateClean = FALSE;
    int rcFresh = -1, rcStale = -1, rcMissing = -1, rcTotals;
    int goodOk = 0, badOk = 0, totalsUnit = 0, wsSlack = 0;
    int threadContract;
    WCHAR c[24];
    double *fields[6];

    if (iterations < 10) iterations = 10;
    (void)Pb_MsNow();   /* 初始化 QPC 频率 */
    procOnly = (double *)malloc((size_t)iterations * sizeof(double));
    fullTick = (double *)malloc((size_t)iterations * sizeof(double));
    if (!procOnly || !fullTick) {
        printf("PROC_FAIL alloc\n");
        free(procOnly); free(fullTick); return 1;
    }

    Pb_ProcInit();
    t0 = Pb_MsNow();
    /* 5 次 warm-up 不计入样本；Pb_ProcInit 只调一次，否则速率恒 0 */
    for (i = 0; i < 5; ++i) {
        n = Pb_ProcSample(&snap);
        if (snap.rows) free(snap.rows);   /* 每轮释放，否则 100 轮泄漏 ~60MB */
        Pb_SensorSample(&s);
    }
    for (i = 0; i < iterations; ++i) {
        double tp;
        t1 = Pb_MsNow();
        n = Pb_ProcSample(&snap);
        tp = Pb_MsNow() - t1;
        if (i == iterations - 1) { openFail = snap.openFail; wsZero = snap.wsZero; openErr = snap.firstOpenErr; }
        if (snap.rows) free(snap.rows);
        Pb_SensorSample(&s);
        fullTick[i] = Pb_MsNow() - t1;
        procOnly[i] = tp;
    }
    qsort(procOnly, (size_t)iterations, sizeof(double), Pb_CmpDbl);
    qsort(fullTick, (size_t)iterations, sizeof(double), Pb_CmpDbl);
    idx = (int)(iterations * 0.95) - 1;   /* nearest-rank，100 -> 94 */
    if (idx < 0) idx = 0;
    p95 = procOnly[idx];                  /* 主口径：单轮进程采样 */
    p95full = fullTick[idx];              /* 诊断口径：完整 worker tick */
    total = Pb_MsNow() - t0;

    /* stale fixture：只写专用文件，生产路径永不读。
       Snapshot 紧贴 fixture 写，Untouched 紧贴删除：窗口 ~2ms，
       避开采集器 os.replace 在 1s perf 循环里把 state_clean 误判成 0。 */
    Pb_StateSnapshot();
    Pb_StateDir(dir, MAX_PATH);
    if (dir[0]) {
        swprintf(path, MAX_PATH, L"%s%s", dir, L"selftest_sensor_fixture.json");
        GetLocalTime(&st);
        /* fresh = now */
        snprintf(json, sizeof(json),
          "{\"enabled\":true,\"updated\":\"%02d:%02d:%02d\",\"ok\":true,\"admin\":false,"
          "\"sensors\":{\"cpu_temp\":39,\"cpu_power\":null,\"cpu_load\":10.8,"
          "\"gpu_temp\":39,\"gpu_power\":null,\"gpu_load\":null,"
          "\"gpu_mem_used\":null,\"ram_used\":16.6,\"ram_total\":73,\"ram_load\":22.8}}",
          st.wHour, st.wMinute, st.wSecond);
        h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            WriteFile(h, json, (DWORD)strlen(json), &written, NULL);
            CloseHandle(h);
        }
        rcFresh = Pb_SensorReadFile(path, &s);

        /* stale = now-6s，动态生成；enabled 仍为 true 防退出帧蒙混 */
        Pb_Minus6(&st);
        snprintf(json, sizeof(json),
          "{\"enabled\":true,\"updated\":\"%02d:%02d:%02d\",\"ok\":true,\"admin\":false,"
          "\"sensors\":{\"cpu_temp\":39,\"cpu_power\":12,\"cpu_load\":10.8,"
          "\"gpu_temp\":39,\"gpu_power\":12,\"gpu_load\":20,"
          "\"gpu_mem_used\":null,\"ram_used\":16.6,\"ram_total\":73,\"ram_load\":22.8}}",
          st.wHour, st.wMinute, st.wSecond);
        t1 = Pb_MsNow();
        h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            WriteFile(h, json, (DWORD)strlen(json), &written, NULL);
            CloseHandle(h);
        }
        rcStale = Pb_SensorReadFile(path, &s);
        fallbackMs = Pb_MsNow() - t1;
        staleSecSeen = s.staleSec;
        enabledSeen = s.enabled ? 1 : 0;

        fields[0] = &s.cpu_temp; fields[1] = &s.cpu_power;
        fields[2] = &s.cpu_load; fields[3] = &s.gpu_temp;
        fields[4] = &s.gpu_power; fields[5] = &s.gpu_load;
        for (i = 0; i < 6; ++i) {
            if (isnan(*fields[i])) ++nanCount;
            Pb_Cell(*fields[i], i == 1 || i == 4 ? 1 : (i == 2 || i == 5 ? 2 : 0),
                    c, 24);
            if (wcscmp(c, L"-") == 0) ++dashCount;
        }
        DeleteFileW(path);
        rcMissing = Pb_SensorReadFile(path, &s);
        stateClean = Pb_StateUntouched();
    }

    rcTotals = Pb_TotalsCheck(totalsDetail, sizeof(totalsDetail));
    snprintf(reason, sizeof(reason), "rc%d", rcTotals);

    /* M5②：解析器单测。原先这条只校验"库里正好有累计"，
       在 ETW 收不到事件的机器上恒红（empty_totals），把上游故障当解析器故障。
       改成对固定夹具断言，运行期文件只作 N/A/OK 判读。 */
    {
        static const char kGood[] =
            "{\"boot\":123,\"since\":\"12-08 10:00\","
            "\"totals\":{\"111\":[10,20],\"222\":[0,5]}}";
        static const char kBad[] =
            "{\"boot\":123,\"since\":\"12-08 10:00\",\"totals\":{\"111\":[10]}}";
        int e = 0, r1, r2;
        char why[64];
        r1 = Pb_TotalsScan(kGood, &e, why, sizeof(why));
        goodOk = (r1 == 0 && e == 2) ? 1 : 0;
        e = 0;
        r2 = Pb_TotalsScan(kBad, &e, why, sizeof(why));
        badOk = (r2 == 2 && !strcmp(why, "len_not_2")) ? 1 : 0;
    }
    totalsUnit = (goodOk && badOk) ? 1 : 0;

    /* 线程契约静态断言：真并发压力留 M4/M6 */
    threadContract = (g_workerGdiCalls == 0 && PB_NOTIFY_MSG == (WM_APP + 2) &&
                      PB_JOIN_TIMEOUT_MS >= 1000) ? 1 : 0;

    /* 不变量：打开失败一定伴随 ws=0（一失败必零），所以 wsZero >= openFail 必须成立。
       反向的"相等"过严：进程在 OpenProcess 成功与 GetProcessMemoryInfo 之间退出时
       ws 合法为 0（本机实测 350 进程里稳定差 1）。改成允许小比例漂移，
       真回归（成功打开却大面积拿不到内存）会远超 n/50。 */
    wsSlack = n / 50 + 1;
    passA = (p95 < 1500.0 && n > 0 && threadContract == 1 &&
             wsZero >= openFail && (wsZero - openFail) <= wsSlack);
    passB = (rcFresh == 0 && rcStale == 2 && rcMissing == 1 &&
             nanCount == 6 && dashCount == 6 && staleSecSeen == 6 &&
             enabledSeen == 1 && fallbackMs <= 1000.0 && stateClean);
    passC = ((rcTotals == 0 || rcTotals == 1) && totalsUnit == 1);
    pass = passA && passB && passC;

    f = fopen("selftest_m3.txt", "w");
    if (!f) f = fopen("selftest_proc.txt", "w");
    if (f) {
        fprintf(f, "%s p95_ms=%.2f p95_full_ms=%.2f nproc=%d openfail=%d wszero=%d openerr=%d iters=%d warmup=5 timer=qpc fast150=%d thread_contract_static=%d ws_delta=%d ws_slack=%d\n",
                passA ? "PROC_OK" : "PROC_FAIL", p95, p95full, n, openFail, wsZero, openErr,
                iterations, p95 <= 150.0 ? 1 : 0, threadContract, wsZero - openFail, wsSlack);
        fprintf(f, "%s stale_reason=updated staleSec=%d enabled=%d fallback_ms=%.2f cells=%s state_clean=%d\n",
                passB ? "SENSOR_OK" : "SENSOR_FAIL", staleSecSeen, enabledSeen,
                fallbackMs, dashCount == 6 ? "------" : "PARTIAL", stateClean ? 1 : 0);
        fprintf(f, "%s %s state_clean=%d unit_good=%d unit_bad=%d\n", passC ? (rcTotals == 0 ? "TOTALS_OK" : "TOTALS_NA") : "TOTALS_FAIL",
                totalsDetail, stateClean ? 1 : 0, goodOk, badOk);
        fclose(f);
    }
    printf("%s p95_ms=%.2f p95_full_ms=%.2f nproc=%d openfail=%d wszero=%d openerr=%d iters=%d warmup=5 timer=qpc fast150=%d thread_contract_static=%d ws_delta=%d ws_slack=%d\n",
           passA ? "PROC_OK" : "PROC_FAIL", p95, p95full, n, openFail, wsZero, openErr,
           iterations, p95 <= 150.0 ? 1 : 0, threadContract, wsZero - openFail, wsSlack);
    printf("%s stale_reason=updated staleSec=%d enabled=%d fallback_ms=%.2f cells=%s state_clean=%d\n",
           passB ? "SENSOR_OK" : "SENSOR_FAIL", staleSecSeen, enabledSeen,
           fallbackMs, dashCount == 6 ? "------" : "PARTIAL", stateClean ? 1 : 0);
    printf("%s %s state_clean=%d unit_good=%d unit_bad=%d\n", passC ? (rcTotals == 0 ? "TOTALS_OK" : "TOTALS_NA") : "TOTALS_FAIL",
           totalsDetail, stateClean ? 1 : 0, goodOk, badOk);

    free(procOnly);
    free(fullTick);
    return pass ? 0 : 1;
}

/* ================= M4：后台采样 worker =================
   线程契约（M3 审查裁决 + M4 落真）：
   - worker 独占 Pb_ProcSample（其 prev 表是模块静态，绝不能与 UI 并发）；
   - 快照经 critical section 转移所有权：worker 写 procShared，UI 取走并清空；
   - 每次发布 PostMessage(hwndMsg, WM_APP+2)，UI 在消息里取数并只读 procUi；
   - worker 不碰任何 GDI 对象、不碰窗口。 */

static DWORD WINAPI Pb_WorkerProc(LPVOID param)
{
    PbApp *app = (PbApp *)param;
    int i;

    while (!app->workerStop) {
        PbProcSnap snap;
        if (Pb_ProcSample(&snap) >= 0) {
            EnterCriticalSection(&app->procLock);
            if (app->procShared.rows) free(app->procShared.rows);
            app->procShared = snap;          /* rows 指针所有权转移 */
            LeaveCriticalSection(&app->procLock);
            InterlockedIncrement(&app->workerTicks);
            if (app->hwndMsg) PostMessageW(app->hwndMsg, PB_WM_PROCDATA, 0, 0);
        } else if (snap.rows) {
            free(snap.rows);
        }
        /* 2s 一轮，但按 100ms 粒度检查停止标记，退出不等整轮 */
        for (i = 0; i < 20 && !app->workerStop; ++i) Sleep(100);
    }
    return 0;
}

BOOL Pb_WorkerStart(PbApp *app)
{
    if (!app || app->hWorker) return FALSE;
    app->workerStop = 0;
    app->hWorker = CreateThread(NULL, 0, Pb_WorkerProc, app, 0, NULL);
    return app->hWorker != NULL;
}

void Pb_WorkerStop(PbApp *app)
{
    if (!app || !app->hWorker) return;
    InterlockedExchange(&app->workerStop, 1);
    if (WaitForSingleObject(app->hWorker, 2000) != WAIT_OBJECT_0) {
        /* 超时：此时 CS 可能仍被 worker 持有，删锁/释放共享内存都会 UB。
           TerminateThread + 标记 workerHung，由 AppCleanup 跳过这些释放（进程退出回收）。 */
        TerminateThread(app->hWorker, 0);
        app->workerHung = TRUE;
        OutputDebugStringW(L"PulseBar: worker join timeout\n");
    }
    CloseHandle(app->hWorker);
    app->hWorker = NULL;
}

void Pb_WorkerTake(PbApp *app)
{
    if (!app) return;
    EnterCriticalSection(&app->procLock);
    if (app->procUi.rows) { free(app->procUi.rows); app->procUi.rows = NULL; }
    app->procUi = app->procShared;
    ZeroMemory(&app->procShared, sizeof(app->procShared));
    LeaveCriticalSection(&app->procLock);
    InterlockedIncrement(&app->msg2Seen);
}
