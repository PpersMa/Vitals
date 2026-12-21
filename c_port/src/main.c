/* Vitals C 版入口：M1 骨架 / net / proc / ui 四个 selftest
   计数一律 OS 反查或真实消息触发，不用创建时的局部 ++ */
#include "vitals.h"
#include <shellapi.h>
#include <objbase.h>   /* CoInitializeEx：ShellExecuteW(runas) 依赖 STA */
#include <math.h>      /* 本机移植补丁：GCC 14+ 不再隐式声明 isnan */
#include <stdlib.h>    /* _wgetenv：VITALS_HOME 灰度目录 */

void Pb_ConsoleInit(void)
{
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) {
        AllocConsole();
    }
    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);
    SetConsoleOutputCP(CP_UTF8);
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
}

static BOOL g_shot = FALSE;   /* --shot：把两个详情窗渲染成 BMP */

/* 未知 --selftest= 入口的原样值，只用于 entry_missing 报文 */
static WCHAR g_sfName[64];
/* --fw-path=<exe>：selftest=fw 用它代替自身路径，验证"能匹配到真实规则" */
static WCHAR g_fwPathArg[MAX_PATH];
/* --hashfile=<exe>：只算 SHA256 后退出，用于和 certutil 对账（VirusTotal 那项的真验证） */
static WCHAR g_hashFile[MAX_PATH];

/* 返回 0=正常启动，1=m1，2=net，3=proc，4=ui，5=real，6..9=etw 族，
   10=dpi，11=settings，-1=--selftest= 前缀命中但入口没注册（必须 SKIP 退 77，不能静默起 GUI） */
static int Pb_SelftestMode(int argc, LPWSTR *argv, int *iters)
{
    int i, mode = 0;
    *iters = 100;
    for (i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--selftest=m1") == 0) mode = 1;
        else if (wcscmp(argv[i], L"--selftest=net") == 0) mode = 2;
        else if (wcscmp(argv[i], L"--selftest=proc") == 0) mode = 3;
        else if (wcscmp(argv[i], L"--selftest=ui") == 0) mode = 4;
        else if (wcscmp(argv[i], L"--selftest=real") == 0) mode = 5;
        else if (wcscmp(argv[i], L"--selftest=etw") == 0) mode = 6;
        else if (wcscmp(argv[i], L"--selftest=etw-stop") == 0) mode = 7;
        else if (wcscmp(argv[i], L"--selftest=etw-cancel") == 0) mode = 8;
        else if (wcscmp(argv[i], L"--selftest=exit") == 0) mode = 9;
        else if (wcscmp(argv[i], L"--selftest=dpi") == 0) mode = 10;
        else if (wcscmp(argv[i], L"--selftest=settings") == 0) mode = 11;
        else if (wcscmp(argv[i], L"--selftest=fw") == 0) mode = 12;
        else if (wcscmp(argv[i], L"--selftest=etwauto") == 0) mode = 13;
        else if (wcsncmp(argv[i], L"--fw-path=", 10) == 0) {
            wcsncpy(g_fwPathArg, argv[i] + 10, MAX_PATH - 1);
            g_fwPathArg[MAX_PATH - 1] = 0;
        }
        else if (wcsncmp(argv[i], L"--hashfile=", 11) == 0) {
            wcsncpy(g_hashFile, argv[i] + 11, MAX_PATH - 1);
            g_hashFile[MAX_PATH - 1] = 0;
            mode = 14;
        }
        else if (wcscmp(argv[i], L"--killtest") == 0) mode = 15;
        else if (wcsncmp(argv[i], L"--dpi-sim=", 10) == 0)
            Pb_DpiSimSet(_wtoi(argv[i] + 10));
        else if (wcsncmp(argv[i], L"--selftest=", 11) == 0) {
            /* 走到这里说明入口未注册。以前是静默忽略 → mode=0 → 起完整 GUI 常驻，
               CI 会永久挂住（既不是 SKIP 也不是 FAIL）。现在一律转 SKIP 退 77。 */
            wcsncpy(g_sfName, argv[i] + 11, 63);
            g_sfName[63] = 0;
            return -1;
        }
        else if (wcsncmp(argv[i], L"--iterations=", 13) == 0)
            *iters = _wtoi(argv[i] + 13);
        else if (wcscmp(argv[i], L"--shot") == 0) g_shot = 1;
    }
    return mode;
}

static BOOL Pb_IsClass(HWND h, LPCWSTR cls)
{
    WCHAR buf[64];
    if (!IsWindow(h)) return FALSE;
    return GetClassNameW(h, buf, 64) > 0 && wcscmp(buf, cls) == 0;
}

static int Pb_VerifyClasses(HINSTANCE hInst)
{
    WNDCLASSEXW wc;
    int n = 0;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    if (GetClassInfoExW(hInst, PB_CLASS_BAR, &wc) &&
        wc.hInstance == hInst && wc.lpfnWndProc == Pb_BarWndProc) ++n;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    if (GetClassInfoExW(hInst, PB_CLASS_DETAIL, &wc) &&
        wc.hInstance == hInst && wc.lpfnWndProc == Pb_DetailWndProc) ++n;
    return n;
}

static int Pb_VerifyWindows(PbApp *app)
{
    int n = 0;
    if (Pb_IsClass(app->hwndMsg, L"Static"))            ++n;
    if (Pb_IsClass(app->hwndBar, PB_CLASS_BAR))         ++n;
    if (Pb_IsClass(app->hwndDetailNet, PB_CLASS_DETAIL)) ++n;
    if (Pb_IsClass(app->hwndDetailMach, PB_CLASS_DETAIL)) ++n;
    return n;
}

static int Pb_VerifyTray(PbApp *app)
{
    NOTIFYICONIDENTIFIER niid;
    RECT rc;
    if (!app->trayAdded || !IsWindow(app->hwndMsg)) return 0;
    ZeroMemory(&niid, sizeof(niid));
    niid.cbSize = sizeof(niid);
    niid.hWnd  = app->hwndMsg;
    niid.uID   = 1;
    if (SUCCEEDED(Shell_NotifyIconGetRect(&niid, &rc))) return 2;
    return 1;
}

/* ---------- 应用装配 ---------- */
typedef struct PbInit {
    ATOM clsBar, clsDetail;
} PbInit;

static BOOL Pb_AppInit(PbApp *app, HINSTANCE hInst, BOOL selftest, BOOL bothPanes, PbInit *ini)
{
    MEMORYSTATUSEX ms;

    ZeroMemory(app, sizeof(*app));
    app->hInst = hInst;
    app->selftest = selftest;
    /* 任务栏自愈/浮窗/去抖状态显式清零（不依赖调用方 ZeroMemory） */
    app->floating = FALSE;
    app->dockFloat = FALSE;
    app->barRetryTick = 0;
    app->barLostTick = 0;
    app->followCandX = 0;
    app->followCandSince = 0;
    app->lastMoveTick = 0;
    app->lastDiagTick = 0;
    app->barDragging = FALSE;
    app->barDragMoved = FALSE;
    Pb_DpiInit(app);
    /* 顺序敏感：字体高度与全部 Pb_S 尺寸都乘 font_scale，必须先读配置再建字体 */
    Pb_CfgLoad(&app->cfg);
    Pb_FontsCreate(app, app->dpi);
    if (!(app->cfg.interval > 0.0)) app->cfg.interval = 1.0;
    Pb_NetInit(&app->net);
    Pb_ProcInit();
    InitializeCriticalSection(&app->procLock);
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) app->physTotal = ms.ullTotalPhys;
    Pb_TimeNow(app->netUpdated, 16);
    Pb_TimeNow(app->procUpdated, 16);

    ini->clsBar    = Pb_BarRegister(hInst);
    ini->clsDetail = Pb_DetailRegister(hInst);

    app->hwndMsg = CreateWindowExW(0, L"STATIC", L"", 0,
                                   0, 0, 0, 0, HWND_MESSAGE, NULL, hInst, NULL);
    if (app->hwndMsg) {
        SetWindowLongPtrW(app->hwndMsg, GWLP_WNDPROC, (LONG_PTR)Pb_MsgWndProc);
        SetWindowLongPtrW(app->hwndMsg, GWLP_USERDATA, (LONG_PTR)app);
    }

    app->trayAdded = Pb_TrayRegister(app);
    app->hwndBar = Pb_BarCreate(app);
    Pb_BarApplyMode(app);

    app->hwndDetailNet = Pb_DetailCreate(app, FALSE);
    if (bothPanes) app->hwndDetailMach = Pb_DetailCreate(app, TRUE);
    return app->hwndMsg && app->hwndBar && app->hwndDetailNet;
}

static void Pb_AppCleanup(PbApp *app, PbInit *ini)
{
    if (app->hWorker) Pb_WorkerStop(app);
    if (app->hwndMsg) KillTimer(app->hwndMsg, 1);
    Pb_BarDetach(app);
    Pb_TrayUnregister(app);
    if (app->hwndDetailNet)  DestroyWindow(app->hwndDetailNet);
    if (app->hwndDetailMach) DestroyWindow(app->hwndDetailMach);
    if (app->hwndBar)        DestroyWindow(app->hwndBar);
    if (app->hwndMsg)        DestroyWindow(app->hwndMsg);
    if (ini->clsBar)    UnregisterClassW(PB_CLASS_BAR, app->hInst);
    if (ini->clsDetail) UnregisterClassW(PB_CLASS_DETAIL, app->hInst);
    Pb_FontsDestroy(app);
    Pb_IconsDestroy();
    if (!app->workerHung) {
        if (app->procUi.rows)     { free(app->procUi.rows); app->procUi.rows = NULL; }
        if (app->procShared.rows) { free(app->procShared.rows); app->procShared.rows = NULL; }
        DeleteCriticalSection(&app->procLock);
    }
}

/* ---------- M1 selftest ---------- */
static int Pb_M1Selftest(HINSTANCE hInst)
{
    PbApp app;
    PbInit ini;
    RECT rc;
    BOOL sizeOK;
    int vc, vw, vt, bw = 0, bh = 0;
    BOOL pass;
    DWORD t0 = GetTickCount64();
    DWORD tCreate, tVerify, tClean;
    FILE *f;

    ZeroMemory(&ini, sizeof(ini));
    if (!Pb_AppInit(&app, hInst, TRUE, FALSE, &ini)) {
        printf("M1_FAIL init\n");
        return 1;
    }
    tCreate = GetTickCount64() - t0;

    vc = Pb_VerifyClasses(hInst);
    vw = Pb_VerifyWindows(&app);      /* msg + bar + detailNet = 3 */
    vt = Pb_VerifyTray(&app);
    sizeOK = (app.hwndBar && GetWindowRect(app.hwndBar, &rc));
    if (sizeOK) {
        bw = (int)(rc.right - rc.left);
        bh = (int)(rc.bottom - rc.top);
    }
    /* 条子用的是 Pb_SB（dpi × bar_scale，含任务栏封顶），不是 Pb_S（dpi × 字号）。
       改成 Pb_SB 之后，字号 130/150 时判据才跟着实际封顶值走。 */
    pass = (vc == 2 && vw == 3 && vt >= 1 && sizeOK &&
            bw == Pb_SB(&app, PB_BAR_W) && bh == Pb_SB(&app, PB_BAR_H));
    tVerify = GetTickCount64() - t0;

    printf("%s classes=%d windows=%d tray=%d bar=%dx%d\n",
           pass ? "M1_OK" : "M1_FAIL", vc, vw, vt, bw, bh);
    printf("verify=classes%d/windows%d/tray%d attach=%d dpi=%d\n",
           vc, vw, vt, app.attached ? 1 : 0, app.dpi);

    f = fopen("selftest_m1.txt", "w");
    if (f) {
        fprintf(f, "%s classes=%d windows=%d tray=%d bar=%dx%d\n",
                pass ? "M1_OK" : "M1_FAIL", vc, vw, vt, bw, bh);
        fprintf(f, "verify=classes%d/windows%d/tray%d attach=%d dpi=%d\n",
                vc, vw, vt, app.attached ? 1 : 0, app.dpi);
        fclose(f);
    }

    Pb_AppCleanup(&app, &ini);
    tClean = GetTickCount64() - t0;
    f = fopen("selftest_m1.txt", "a");
    if (f) {
        fprintf(f, "timing=create%lu verify%lu cleanup_total%lu\n",
                tCreate, tVerify, tClean);
        fclose(f);
    }
    return pass ? 0 : 1;
}

/* ---------- M4 selftest=ui ---------- */
typedef struct PbBtnCount { int total; } PbBtnCount;

static BOOL CALLBACK Pb_EnumButtons(HWND h, LPARAM lp)
{
    WCHAR cls[32];
    PbBtnCount *c = (PbBtnCount *)lp;
    if (GetClassNameW(h, cls, 32) && !wcscmp(cls, L"Button") &&
        (GetWindowLongPtrW(h, GWL_STYLE) & BS_OWNERDRAW))
        ++c->total;
    return TRUE;
}

static void Pb_SynthNet(PbApp *app, int n)
{
    int i;
    ZeroMemory(&app->conns, sizeof(app->conns));
    for (i = 0; i < n && i < PB_MAX_CONN; ++i) {
        PbConnRow *r = &app->conns.rows[i];
        r->pid = 4000 + (DWORD)i;
        r->n = (i % 7) + 1;
        r->delta = (i % 3) - 1;
        r->ext = (i % 2);
        r->isNew = (i % 5 == 0);
        /* 三类都要有，否则「未识别」筛选永远是空的——上一版的假分类就是这么漏过去的：
           80..84 = 已退出（名字也认不出）；75..79 = 活着但读不到路径（PID:）；
           其余 = 正常具名。 */
        if (i >= 80 && i < 85) {
            r->alive = 0;
            wcscpy(r->name, L"(已退出)");
        } else if (i >= 75 && i < 80) {
            r->alive = 1;
            swprintf(r->name, 260, L"PID:%lu", (unsigned long)r->pid);
        } else {
            r->alive = 1;
            swprintf(r->name, 260, L"proc%02d.exe", i);
        }
        swprintf(r->ep, 64, L"93.184.%d.%d:%d", i % 250, (i * 7) % 250, 443);
        r->down = (double)(i * 1024);
        r->up   = (double)((100 - i) * 512);
        r->tdown = (uint64_t)i * 1024 * 1024;
        r->tup   = (uint64_t)(100 - i) * 2048 * 1024;
    }
    app->conns.n = n;
    app->conns.totalConn = n * 3;
    app->conns.totalPid = n;
}

static void Pb_SynthMach(PbApp *app, int n)
{
    int i;
    if (app->procUi.rows) free(app->procUi.rows);
    app->procUi.rows = (PbProcRow *)calloc((size_t)n, sizeof(PbProcRow));
    app->procUi.n = n;
    app->procUi.totalWs = 0;
    for (i = 0; i < n; ++i) {
        PbProcRow *r = &app->procUi.rows[i];
        r->pid = 5000 + (DWORD)i;
        swprintf(r->name, 260, L"mproc%02d.exe", i);
        r->ws = (uint64_t)(i + 1) * 1024 * 1024;
        r->cpu = (double)(i % 100);
        r->rateR = (double)(i * 1000);
        r->rateW = (double)((n - i) * 800);
        r->ioR = (uint64_t)i * 1000000;
        r->ioW = (uint64_t)(n - i) * 2000000;
        r->ioOK = 1;
        r->timesOK = 1;
        app->procUi.totalWs += r->ws;
    }
}

/* 把详情窗客户区渲染到 24bpp BMP（真实 Pb_DetailPaint 路径，供人工/工具比对视觉） */
static void Pb_SavePaneBmp(PbApp *app, PbPane *pane, const char *path)
{
    int w = Pb_S(app, PB_DETAIL_W), h = Pb_S(app, PB_DETAIL_H);
    BITMAPINFO bi;
    HDC mem, screen;
    void *bits = NULL;
    HBITMAP dib, old;
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    FILE *f;
    int stride = ((w * 3 + 3) / 4) * 4;
    unsigned char *row;
    int y;

    screen = GetDC(NULL);
    mem = CreateCompatibleDC(screen);
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;      /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    old = (HBITMAP)SelectObject(mem, dib);
    Pb_DetailPaint(pane->hwnd, app, pane, mem);
    /* 子控件（搜索框 / owner-draw 按钮）单独 WM_PRINT 到同一 DC */
    {
        HWND child = GetWindow(pane->hwnd, GW_CHILD);
        while (child) {
            RECT cr;
            POINT org;
            if (GetWindowRect(child, &cr)) {
                POINT pt;
                pt.x = cr.left; pt.y = cr.top;
                ScreenToClient(pane->hwnd, &pt);
                SetViewportOrgEx(mem, pt.x, pt.y, &org);
                SendMessageW(child, WM_PRINT, (WPARAM)mem,
                             PRF_CLIENT | PRF_ERASEBKGND | PRF_NONCLIENT);
                SetViewportOrgEx(mem, org.x, org.y, NULL);
            }
            child = GetWindow(child, GW_HWNDNEXT);
        }
    }
    SelectObject(mem, old);

    f = fopen(path, "wb");
    if (f && bits) {
        ZeroMemory(&fh, sizeof(fh));
        fh.bfType = 0x4D42;
        fh.bfOffBits = sizeof(fh) + sizeof(ih);
        fh.bfSize = fh.bfOffBits + (DWORD)stride * h;
        ZeroMemory(&ih, sizeof(ih));
        ih.biSize = sizeof(ih);
        ih.biWidth = w;
        ih.biHeight = -h;            /* top-down，与内存行序一致 */
        ih.biPlanes = 1;
        ih.biBitCount = 24;
        ih.biCompression = BI_RGB;
        ih.biSizeImage = (DWORD)stride * h;
        fwrite(&fh, sizeof(fh), 1, f);
        fwrite(&ih, sizeof(ih), 1, f);
        row = (unsigned char *)malloc((size_t)stride);
        for (y = 0; y < h && row; ++y) {
            unsigned char *src = (unsigned char *)bits + (size_t)y * w * 4;
            int x;
            memset(row, 0, (size_t)stride);
            for (x = 0; x < w; ++x) {
                row[x * 3 + 0] = src[x * 4 + 0];
                row[x * 3 + 1] = src[x * 4 + 1];
                row[x * 3 + 2] = src[x * 4 + 2];
            }
            fwrite(row, (size_t)stride, 1, f);
        }
        free(row);
        fclose(f);
    } else if (f) {
        fclose(f);
    }
    DeleteObject(dib);
    DeleteDC(mem);
    ReleaseDC(NULL, screen);
}

/* ---------- 独立排序/筛选校验 ----------
   不复用 table.c 的内部比较器：按键字符串在本文件里另写一份取值，
   再经真实 WM_COMMAND 点按钮，验证「按钮序号 -> 键 -> 排序结果」整条链路。 */
static const char *kExpectNet[PB_SORT_N]  = { "down", "up", "tdown", "tup", "n", "name", "pid" };
static const char *kExpectMach[PB_SORT_N] = { "mem", "mem_pct", "cpu", "rate_r", "rate_w", "name", "pid" };

static const WCHAR *Pb_RawName(PbApp *app, int kind, int i)
{
    if (kind == PB_KIND_NET) return app->conns.rows[i].name;
    return app->procUi.rows[i].name;
}

static double Pb_RawNum(PbApp *app, int kind, int i, const char *key)
{
    if (kind == PB_KIND_NET) {
        PbConnRow *r = &app->conns.rows[i];
        if (!strcmp(key, "down") || !strcmp(key, "up") ||
            !strcmp(key, "tdown") || !strcmp(key, "tup")) {
            const PbEtwRow *e = Pb_EtwRowOf(app, r->pid);
            if (!e) return 0.0;
            if (key[0] == 'd') return e->rateDown;
            if (key[0] == 'u') return e->rateUp;
            if (key[1] == 'd') return e->down;
            return e->up;
        }
        if (!strcmp(key, "n"))     return (double)r->n;
        if (!strcmp(key, "pid"))   return (double)r->pid;
        return 0.0;
    }
    {
        PbProcRow *r = &app->procUi.rows[i];
        if (!strcmp(key, "mem"))     return (double)r->ws;
        if (!strcmp(key, "mem_pct")) return app->physTotal ? (double)r->ws * 100.0 / (double)app->physTotal : 0.0;
        if (!strcmp(key, "cpu"))     return r->cpu;
        if (!strcmp(key, "rate_r"))  return r->rateR;
        if (!strcmp(key, "rate_w"))  return r->rateW;
        if (!strcmp(key, "pid"))     return (double)r->pid;
        return 0.0;
    }
}

/* 点第 idx 个排序按钮，校验视图按 label 对应键降序；再点一次校验升序 */
static int Pb_VerifyOneSort(PbApp *app, PbPane *pane, int idx, const char *key)
{
    int i, ok = 1;
    SendMessageW(pane->hwnd, WM_COMMAND,
                 MAKEWPARAM(PB_ID_SORT_BASE + idx, 0), (LPARAM)pane->sortBtn[idx]);
    for (i = 0; i + 1 < pane->viewN && ok; ++i) {
        int a = pane->view[i], b = pane->view[i + 1];
        if (!strcmp(key, "name")) {
            if (_wcsicmp(Pb_RawName(app, pane->kind, a), Pb_RawName(app, pane->kind, b)) < 0) ok = 0;
        } else if (Pb_RawNum(app, pane->kind, a, key) < Pb_RawNum(app, pane->kind, b, key)) {
            ok = 0;
        }
    }
    if (!ok) return 0;
    /* 同键再点：desc 翻转，必须变升序 */
    SendMessageW(pane->hwnd, WM_COMMAND,
                 MAKEWPARAM(PB_ID_SORT_BASE + idx, 0), (LPARAM)pane->sortBtn[idx]);
    for (i = 0; i + 1 < pane->viewN && ok; ++i) {
        int a = pane->view[i], b = pane->view[i + 1];
        if (!strcmp(key, "name")) {
            if (_wcsicmp(Pb_RawName(app, pane->kind, a), Pb_RawName(app, pane->kind, b)) > 0) ok = 0;
        } else if (Pb_RawNum(app, pane->kind, a, key) > Pb_RawNum(app, pane->kind, b, key)) {
            ok = 0;
        }
    }
    return ok ? 1 : 0;
}

static int Pb_VerifySortCommands(PbApp *app, PbPane *pane, const char *keys[PB_SORT_N])
{
    int i, pass = 0;
    Pb_PaneClearSel(pane);
    for (i = 0; i < pane->nSort; ++i) {
        /* 先换到另一个键：同一个键首点会翻转成升序（:1959-1962），
           这里要验证的是「换键默认降序 → 再点升序」 */
        pane->sortKey = (i + 1) % pane->nSort;
        pane->sortDesc = 1;
        if (Pb_VerifyOneSort(app, pane, i, keys[i])) ++pass;
    }
    return pass;
}

/* 真实点击筛选按钮：活跃 -> 活着且名字解析出来；未识别 -> 名字没解析出来；全部 -> 恢复全量。
   每个分类还要求非空——"分类永远是空的"正是用户报的假分类，光看行内容合格不够。 */
static int Pb_VerifyFilterCommands(PbApp *app, PbPane *pane)
{
    int pass = 0, i, m;
    Pb_PaneClearSel(pane);
    for (m = 0; m < pane->nFilter; ++m) {
        int ok = 1;
        SendMessageW(pane->hwnd, WM_COMMAND,
                     MAKEWPARAM(PB_ID_FILTER_BASE + m, 0), (LPARAM)pane->filterBtn[m]);
        if (m > 0 && pane->viewN == 0) ok = 0;
        for (i = 0; i < pane->viewN && ok; ++i) {
            PbConnRow *r = &app->conns.rows[pane->view[i]];
            if (m == 1 && (!r->alive || !Pb_NameKnown(r->name))) ok = 0;
            if (m == 2 && Pb_NameKnown(r->name)) ok = 0;
        }
        if (ok) ++pass;
    }
    /* 还原「全部」：否则后续滚动/复制用例只剩已退出的 5 行 */
    pane->filterMode = 0;
    Pb_TableBuildView(app, pane);
    return pass;
}

/* 曲线自检：60 点环形缓冲的三个边界——不超容量、最大值取自窗口内、旧点会被顶出。
   只验缓冲，不验像素：画线本身在 --shot 的 BMP 里肉眼可查。 */
static int Pb_VerifySpark(void)
{
    PbSpark t;
    int k, ok = 1;
    ZeroMemory(&t, sizeof(t));
    for (k = 1; k <= 80; ++k) Pb_SparkPush(&t, k);
    if (t.n != PB_SPARK_N) ok = 0;      /* 推了 80 次，只能留 60 个 */
    if (t.max != 80.0f) ok = 0;
    for (k = 0; k < PB_SPARK_N; ++k) Pb_SparkPush(&t, 0.0);  /* 把 80 顶出去 */
    if (t.n != PB_SPARK_N) ok = 0;
    if (t.max != 0.0f) ok = 0;
    return ok;
}

/* 条子跟随自检（2026-12-14）：通知区左缘左移 60px 时 x 必须等量左移，
   且「取不到通知区」要退回兜底算法。只验纯计算，不动真任务栏。 */
static int Pb_VerifyBarFollow(const PbApp *app)
{
    int w = 200;
    int x1 = Pb_BarX(app, 1920, 1700, w);   /* 通知区左缘 1700 */
    int x2 = Pb_BarX(app, 1920, 1640, w);   /* 折叠按钮出现，左缘被挤到 1640 */
    int x3 = Pb_BarX(app, 1920, -1, w);     /* 取不到通知区 */
    return (x2 == x1 - 60 && x3 != x1) ? 1 : 0;
}

/* 「只看此进程」自检：筛完只能剩该 PID 的行，且必须能恢复全量。
   加这条是因为「跳外部工具高亮」已确认做不到，这个功能成了唯一的"定位"手段，
   不能只写不验。 */
static int Pb_VerifyOnlyPid(PbApp *app, PbPane *pane)
{
    int i, ok = 0, total;
    DWORD pid;
    Pb_PaneClearSel(pane);
    pane->filterMode = 0;
    pane->pidFilter = 0;
    Pb_TableBuildView(app, pane);
    total = pane->viewN;
    if (total >= 3) {
        pid = app->conns.rows[pane->view[2]].pid;
        pane->pidFilter = pid;
        Pb_TableBuildView(app, pane);
        if (pane->viewN > 0 && pane->viewN <= total) {
            ok = 1;
            for (i = 0; i < pane->viewN; ++i) {
                if (app->conns.rows[pane->view[i]].pid != pid) { ok = 0; break; }
            }
        }
        pane->pidFilter = 0;
        Pb_TableBuildView(app, pane);
        if (pane->viewN != total) ok = 0;      /* 恢复不了也算失败 */
    }
    return ok;
}

/* 卡片 0/1 必须与任务栏同文本（2026-12-09 用户报「任务栏 860、卡片 407」）。
   任务栏 bar.c 现在调 Pb_NetCardValue(app,0/1)，与卡片同一函数；这里再设一组
   与进程合计刻意不同的网卡值，断言：
     ① 卡 0/1 == Pb_FormatSpeedBar(net.down/up)          —— 卡取的是网卡值
     ② 卡 0/1 == 任务栏取法（同函数再取一次）             —— 两处确实同源
     ③ 卡 0 != 进程合计                                  —— 不许再退回旧 bug 形态
   比完还原 net 字段。 */
static int Pb_VerifyCardSync(PbApp *app)
{
    WCHAR c0[64], c1[64], bar0[32], bar1[32], s0[32], s1[32], proc[32];
    double od = app->net.down, ou = app->net.up, sumD = 0.0;
    int i, ok;

    app->net.down = 3145728.0;             /* 3.00M/s，与几 KB 的进程合计明显不同 */
    app->net.up   = 1024.0;
    Pb_NetCardValue(app, 0, c0, 64);
    Pb_NetCardValue(app, 1, c1, 64);
    Pb_FormatSpeedBar(app->net.down, bar0, 32);
    Pb_FormatSpeedBar(app->net.up,   bar1, 32);
    Pb_NetCardValue(app, 0, s0, 32);        /* 任务栏那条路 */
    Pb_NetCardValue(app, 1, s1, 32);

    for (i = 0; i < app->etw.n; ++i) sumD += app->etw.rows[i].rateDown;
    Pb_FormatSpeedBar(sumD, proc, 32);

    ok = !wcscmp(c0, bar0) && !wcscmp(c1, bar1) &&
         !wcscmp(s0, c0)   && !wcscmp(s1, c1) &&
         wcscmp(c0, proc) != 0;

    app->net.down = od;
    app->net.up   = ou;
    return ok;
}

static int Pb_CountCopyLines(const WCHAR *s)
{
    int n = 0;
    for (; *s; ++s) if (*s == L'\r' && s[1] == L'\n') ++n;
    return n;
}

/* 读剪贴板文本；先清空，避免旧内容冒充本轮复制结果 */
static int Pb_ClipClear(HWND owner)
{
    int i;
    for (i = 0; i < 5; ++i) {
        if (OpenClipboard(owner)) { EmptyClipboard(); CloseClipboard(); return 1; }
        Sleep(20);
    }
    return 0;
}

static int Pb_ClipRead(HWND owner, WCHAR *out, int cch)
{
    int i, ok = 0;
    out[0] = 0;
    for (i = 0; i < 5; ++i) {
        if (OpenClipboard(owner)) {
            HANDLE h = GetClipboardData(CF_UNICODETEXT);
            if (h) {
                const WCHAR *p = (const WCHAR *)GlobalLock(h);
                if (p) {
                    wcsncpy(out, p, (size_t)(cch - 1));
                    out[cch - 1] = 0;
                    GlobalUnlock(h);
                    ok = 1;
                }
            }
            CloseClipboard();
            break;
        }
        Sleep(20);
    }
    return ok;
}

int Pb_UiSelftest(HINSTANCE hInst)
{
    PbApp app;
    PbInit ini;
    PbPane *netP, *machP;
    PbBtnCount bcNet, bcMach;
    WCHAR copyHead[8] = { 0 };
    WCHAR clip[256] = { 0 };
    int copyLines = 0, copyKey = 0, sel1 = 0, esc0 = 0;
    int sortNet = 0, filtNet = 0, sortMach = 0, filtMach = 0, onlyPid = 0, cardSync = 0;
    int sparkOk = 0, barFollow = 0;
    int colsNet = 0, colsMach = 0, spanNet = 0, spanMach = 0;
    int scrollPage = 0, scrollWheel = 0, scrollMax = 0;
    int visNet, visMach, barW = 0, barH = 0, barLogW = 0, barLogH = 0;
    int clientW = 0, clientH = 0, drawPath = 0;
    int workerOk = 0, msg2 = 0, ticks = 0, barSizeOk = 0;
    int i, pass;
    RECT rc;
    MSG msg;
    ULONGLONG t0;
    LONG drawBefore;
    FILE *f;

    ZeroMemory(&ini, sizeof(ini));
    if (!Pb_AppInit(&app, hInst, TRUE, TRUE, &ini)) {
        printf("UI_FAIL init\n");
        return 1;
    }
    netP  = &app.panes[PB_KIND_NET];
    machP = &app.panes[PB_KIND_MACH];

    Pb_SynthNet(&app, 100);
    Pb_SynthMach(&app, 100);

    /* 离屏显示并强制全窗重绘：owner-draw 按钮真实发 WM_DRAWITEM */
    /* 只挪位置不改尺寸：窗口宽度已含滚动条补偿，改回会重新裁掉末列 */
    SetWindowPos(netP->hwnd,  NULL, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(machP->hwnd, NULL, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    netP->visible = TRUE;
    machP->visible = TRUE;
    ShowWindow(netP->hwnd, SW_SHOWNOACTIVATE);
    ShowWindow(machP->hwnd, SW_SHOWNOACTIVATE);
    Pb_TableBuildView(&app, netP);
    Pb_TableBuildView(&app, machP);

    drawBefore = app.drawItemCount;
    RedrawWindow(netP->hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    RedrawWindow(machP->hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
    if (app.drawItemCount == drawBefore) {
        /* 回退：WM_PRINT 到内存 DC（子按钮同样经 WM_DRAWITEM 走父窗） */
        HDC hdc = CreateCompatibleDC(NULL);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, Pb_S(&app, PB_DETAIL_W), Pb_S(&app, PB_DETAIL_H));
        HGDIOBJ old = SelectObject(hdc, bmp);
        SendMessageW(netP->hwnd, WM_PRINT, (WPARAM)hdc, PRF_CLIENT | PRF_CHILDREN | PRF_ERASEBKGND);
        SendMessageW(machP->hwnd, WM_PRINT, (WPARAM)hdc, PRF_CLIENT | PRF_CHILDREN | PRF_ERASEBKGND);
        SelectObject(hdc, old);
        DeleteObject(bmp);
        DeleteDC(hdc);
        drawPath = 2;
    } else {
        drawPath = 1;
    }

    {
        PbBtnCount c;
        c.total = 0;
        EnumChildWindows(netP->hwnd, Pb_EnumButtons, (LPARAM)&c);
        bcNet = c;
        c.total = 0;
        EnumChildWindows(machP->hwnd, Pb_EnumButtons, (LPARAM)&c);
        bcMach = c;
    }

    /* 列数/列宽和 */
    {
        const PbCol *cols = Pb_TableCols(PB_KIND_NET, &colsNet);
        for (i = 0; i < colsNet; ++i) spanNet += cols[i].w;
        cols = Pb_TableCols(PB_KIND_MACH, &colsMach);
        for (i = 0; i < colsMach; ++i) spanMach += cols[i].w;
    }

    /* 排序/筛选：点真实按钮（WM_COMMAND），用本文件另写的一份取值独立校验。
       四列真值在 M5 起来自 ETW 快照，自检必须自己造一份确定性快照——
       只把 etwOn 置 1 而表是空的，四个键全是 0，排序断言会恒真（M4 的老坑）。 */
    {
        int n = app.conns.n;
        app.etw.rows = (PbEtwRow *)calloc((size_t)(n > 0 ? n : 1), sizeof(PbEtwRow));
        app.etw.n = 0;
        app.etw.cap = n;
        for (i = 0; i < n && app.etw.rows; ++i) {
            app.etw.rows[i].pid      = app.conns.rows[i].pid;
            app.etw.rows[i].rateDown = (double)((i * 37) % 101) * 1000.0;
            app.etw.rows[i].rateUp   = (double)((i * 53) % 97)  * 1000.0;
            app.etw.rows[i].down     = (double)((i * 13) % 89)  * 100000.0;
            app.etw.rows[i].up       = (double)((i * 7)  % 83)  * 100000.0;
            ++app.etw.n;
        }
    }
    app.etwOn = 1;
    sortNet  = Pb_VerifySortCommands(&app, netP, kExpectNet);
    filtNet  = Pb_VerifyFilterCommands(&app, netP);
    onlyPid  = Pb_VerifyOnlyPid(&app, netP);
    cardSync = Pb_VerifyCardSync(&app);
    sparkOk  = Pb_VerifySpark();
    barFollow = Pb_VerifyBarFollow(&app);
    sortMach = Pb_VerifySortCommands(&app, machP, kExpectMach);
    app.etwOn = 0;
    Pb_EtwFree(&app.etw);
    filtMach = 0;                       /* 机器窗 0 个筛选按钮（期望值见 pass 判据） */
    Pb_PaneClearSel(netP);
    Pb_TableBuildView(&app, netP);
    Pb_TableBuildView(&app, machP);

    /* 滚动：真实 WM_VSCROLL / WM_MOUSEWHEEL */
    netP->scroll = 0;
    Pb_TableClampScroll(&app, netP);
    scrollMax = netP->viewN - Pb_TableVisRows(PB_KIND_NET);
    SendMessageW(netP->hwnd, WM_VSCROLL, SB_PAGEDOWN, 0);
    scrollPage = netP->scroll;
    SendMessageW(netP->hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(-120)), 0);
    scrollWheel = netP->scroll - scrollPage;

    /* 选择 / Esc / Ctrl+C（剪贴板真实回读） */
    netP->scroll = 0;
    Pb_TableClampScroll(&app, netP);
    Pb_PaneClearSel(netP);
    SendMessageW(netP->hwnd, WM_LBUTTONDOWN, 0,
                 MAKELPARAM(120, Pb_S(&app, 241) + Pb_S(&app, 6)));
    sel1 = (netP->selCount == 1);
    /* 再选一行验证 Ctrl 多选，随后回到单选（复制只应包含 1 行数据） */
    SendMessageW(netP->hwnd, WM_LBUTTONDOWN, MK_CONTROL,
                 MAKELPARAM(120, Pb_S(&app, 241) + Pb_S(&app, 26)));
    {
        int two = (netP->selCount == 2);
        SendMessageW(netP->hwnd, WM_LBUTTONDOWN, 0,
                     MAKELPARAM(120, Pb_S(&app, 241) + Pb_S(&app, 26)));
        if (!two || netP->selCount != 1) sel1 = 0;
    }

    Pb_ClipClear(netP->hwnd);
    /* 合成 Ctrl：keybd_event 的键态要等线程处理输入才生效，这里用
       SetKeyboardState 直接置位本线程键盘状态，走真实 WM_KEYDOWN 分支 */
    {
        BYTE ks[256], saved;
        GetKeyboardState(ks);
        saved = ks[VK_CONTROL];
        ks[VK_CONTROL] |= 0x80;
        SetKeyboardState(ks);
        SendMessageW(netP->hwnd, WM_KEYDOWN, 'C', 0);
        ks[VK_CONTROL] = saved;
        SetKeyboardState(ks);
    }
    Pb_ClipRead(netP->hwnd, clip, 256);
    copyKey = (clip[0] == L'P' && clip[1] == L'I' && clip[2] == L'D') ? 1 : 0;
    if (!copyKey) {
        /* 合成按键可能拿不到 Ctrl 状态：直接走同一复制函数，但如实标 copy_key=0 */
        Pb_TableCopy(&app, netP);
        Pb_ClipRead(netP->hwnd, clip, 256);
    }
    wcsncpy(copyHead, clip, 7); copyHead[7] = 0;
    copyLines = Pb_CountCopyLines(clip);
    SendMessageW(netP->hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    esc0 = (netP->selCount == 0);

    /* worker 线程：真实跑一轮并观察 WM_APP+2 */
    Pb_WorkerStart(&app);
    t0 = GetTickCount64();
    while (GetTickCount64() - t0 < 8000 && app.msg2Seen == 0) {
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(20);
    }
    ticks = (int)app.workerTicks;
    msg2 = (int)app.msg2Seen;
    workerOk = (app.workerTicks > 0 && app.msg2Seen > 0) ? 1 : 0;
    Pb_WorkerStop(&app);

    /* 尺寸/DPI */
    visNet = Pb_TableVisRows(PB_KIND_NET);
    visMach = Pb_TableVisRows(PB_KIND_MACH);
    if (GetWindowRect(app.hwndBar, &rc)) {
        barW = (int)(rc.right - rc.left);
        barH = (int)(rc.bottom - rc.top);
    }
    barLogW = MulDiv(barW, 96, app.dpi);
    barLogH = MulDiv(barH, 96, app.dpi);
    if (GetClientRect(netP->hwnd, &rc)) {
        clientW = (int)(rc.right - rc.left);
        clientH = (int)(rc.bottom - rc.top);
    }

    /* 条子尺寸判据：真实 dpi 下逻辑值必须等于设计值；--dpi-sim 下条子会按任务栏高被 clamp，
       逻辑值必然小于设计值（这是正确行为），所以只验"尺寸有效且没被算成 0"。 */
    if (Pb_DpiSimGet() > 0)
        barSizeOk = (barW > 0 && barH > 0) ? 1 : 0;
    else
        barSizeOk = (barW == Pb_SB(&app, PB_BAR_W) && barH == Pb_SB(&app, PB_BAR_H)) ? 1 : 0;

    pass = (app.drawItemCount - drawBefore >= (bcNet.total + bcMach.total)) &&
           bcNet.total == 10 && bcMach.total == 7 &&
           colsNet == 10 && colsMach == 9 && spanNet == PB_TABLE_W && spanMach == PB_TABLE_W &&
           app.gradientOk >= 1 && app.gradientFail == 0 &&
           sortNet == 7 && filtNet == 3 && sortMach == 7 && filtMach == 0 &&
           onlyPid == 1 && cardSync == 1 && barFollow == 1 &&
           scrollPage == Pb_TableVisRows(PB_KIND_NET) && scrollWheel == 3 &&
           scrollPage <= scrollMax && sel1 && esc0 &&
           copyKey == 1 &&
           copyHead[0] == L'P' && copyHead[1] == L'I' && copyHead[2] == L'D' &&
           copyLines == 2 &&            /* 列名头行 + 1 行数据 */
           Pb_SelSelfCheck() &&         /* 字符选中层可用 */
           workerOk && barSizeOk;

    printf("%s DRAWITEM=%ld buttons=%d/%d cols=%d/%d span=%d/%d gradient=%ld gradFallback=%ld dpi=%d vis=%d/%d\n",
           pass ? "UI_OK" : "UI_FAIL",
           (long)(app.drawItemCount - drawBefore), bcNet.total, bcMach.total,
           colsNet, colsMach, spanNet, spanMach,
           (long)app.gradientOk, (long)app.gradientFail, app.dpi, visNet, visMach);
    printf("sort=%d/%d filter=%d/%d sort_mach=%d/%d filter_mach=%d only_pid=%d card_sync=%d spark=%d bar_follow=%d\n",
           sortNet, netP->nSort, filtNet, netP->nFilter, sortMach, machP->nSort, filtMach,
           onlyPid, cardSync, sparkOk, barFollow);
    printf("scroll pagedown=%d wheel=%d max=%d ok=%d/%d\n",
           scrollPage, scrollWheel, scrollMax,
           scrollPage == visNet ? 1 : 0, scrollWheel == 3 ? 1 : 0);
    printf("sel=%d esc=%d copy_key=%d copy_head=%d copy_lines=%d expect=%d\n",
           sel1, esc0, copyKey,
           (copyHead[0] == L'P' && copyHead[1] == L'I' && copyHead[2] == L'D') ? 1 : 0,
           copyLines, 2);
    printf("worker=%d msg2=%d ticks=%d draw_path=%d\n", workerOk, msg2, ticks, drawPath);
    printf("bar=%dx%d bar_logical=%dx%d client=%dx%d\n",
           barW, barH, barLogW, barLogH, clientW, clientH);
    if (Pb_DpiSimGet() > 0)
        printf("dpi144=SIMULATED sim=%d scope=geometry_only (visual check still needs real 150%%)\n",
               Pb_DpiSimGet());
    else
        printf("dpi144=UNVERIFIED reason=no_150pct_display hint=run --selftest=dpi --dpi-sim=144\n");

    if (g_shot) {
        /* 上图前补一次真实采样：自检主体用合成数据验几何，出图若也是合成数据，
           温度恒 '-'、网速恒 0，就分不清"没接上采集器"还是"布局正常"。 */
        app.sensorsValid = (Pb_SensorSample(&app.sensors) == 0);
        Pb_NetSample(&app.net);
        printf("shot_live sensors_valid=%d cpu=%s gpu=%s temp_cpu=%.1f temp_gpu=%.1f\n",
               app.sensorsValid,
               isnan(app.sensors.cpu_load) ? "nan" : "ok",
               isnan(app.sensors.gpu_load) ? "nan" : "ok",
               app.sensors.cpu_temp, app.sensors.gpu_temp);
        Pb_SavePaneBmp(&app, netP, "ui_net.bmp");
        Pb_SavePaneBmp(&app, machP, "ui_mach.bmp");
    }

    f = fopen("selftest_ui.txt", "w");
    if (f) {
        fprintf(f, "%s DRAWITEM=%ld buttons=%d/%d cols=%d/%d span=%d/%d gradient=%ld gradFallback=%ld dpi=%d vis=%d/%d\n",
                pass ? "UI_OK" : "UI_FAIL",
                (long)(app.drawItemCount - drawBefore), bcNet.total, bcMach.total,
                colsNet, colsMach, spanNet, spanMach,
                (long)app.gradientOk, (long)app.gradientFail, app.dpi, visNet, visMach);
        fprintf(f, "sort=%d/%d filter=%d/%d sort_mach=%d/%d filter_mach=%d only_pid=%d card_sync=%d spark=%d bar_follow=%d\n",
                sortNet, netP->nSort, filtNet, netP->nFilter, sortMach, machP->nSort, filtMach,
                onlyPid, cardSync, sparkOk, barFollow);
        fprintf(f, "scroll pagedown=%d wheel=%d max=%d\n", scrollPage, scrollWheel, scrollMax);
        fprintf(f, "sel=%d esc=%d copy_key=%d copy_lines=%d head_ok=%d\n",
                sel1, esc0, copyKey, copyLines,
                (copyHead[0] == L'P' && copyHead[1] == L'I' && copyHead[2] == L'D') ? 1 : 0);
        fprintf(f, "worker=%d msg2=%d ticks=%d draw_path=%d\n", workerOk, msg2, ticks, drawPath);
        fprintf(f, "bar=%dx%d bar_logical=%dx%d client=%dx%d dpi_sim=%d\n",
                barW, barH, barLogW, barLogH, clientW, clientH, Pb_DpiSimGet());
        fclose(f);
    }

    Pb_AppCleanup(&app, &ini);
    return pass ? 0 : 1;
}

/* ---------- 诊断：真实数据渲染（不显示窗口，直接画进 BMP） ---------- */
/* M5/M6 的 ETW 判据需要真采集器 + 管理员上下文。在采集器通过真机验证前，
   这里只报 SKIP 并退出 77 —— CI 必须把 77 计为"未完成"而不是"通过"，
   否则一个什么都没测的入口会被读成绿灯，比不报更糟。 */
static int Pb_EtwSelftest(int mode)
{
    /* 索引即 mode：0..5 非 ETW 族，6=etw 7=etw-stop 8=etw-cancel 9=exit */
    static const char *kName[] = { "", "", "", "", "", "",
                                   "etw", "etw-stop", "etw-cancel", "exit" };
    WCHAR exe[MAX_PATH];
    WCHAR *slash;
    BOOL hasExe;
    FILE *f;
    char unknown[64] = "";
    const char *name;
    const char *reason;

    if (mode < 0) {
        /* 入口未注册：把原样值打出来，避免"报了两条同名用例" */
        WideCharToMultiByte(CP_ACP, 0, g_sfName, -1, unknown, sizeof(unknown), NULL, NULL);
        name = unknown;
        reason = "entry_missing";
    } else if (mode == 9) {
        name = "exit";
        reason = "collector_unverified";
    } else {
        name = (mode >= 6 && mode <= 9) ? kName[mode] : "etw";
        reason = "collector_unverified";
    }

    if (g_fwPathArg[0]) wcsncpy(exe, g_fwPathArg, MAX_PATH - 1);
    else GetModuleFileNameW(NULL, exe, MAX_PATH);
    {   /* 命令行里可能传成正斜杠（shell/脚本常见），统一成反斜杠再比 */
        WCHAR *q;
        for (q = exe; *q; ++q) if (*q == L'/') *q = L'\\';
        exe[MAX_PATH - 1] = 0;
    }
    slash = wcsrchr(exe, L'\\');
    if (slash) wcscpy(slash + 1, L"VitalsEtw.exe");
    hasExe = (GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES);

    printf("ETW_SKIP entry=%s admin=%d exe=%d reason=%s\n",
           name, (int)IsUserAnAdmin(), hasExe ? 1 : 0, reason);
    f = fopen("selftest_etw.txt", "w");
    if (f) {
        fprintf(f, "ETW_SKIP entry=%s admin=%d exe=%d reason=%s\n",
                name, (int)IsUserAnAdmin(), hasExe ? 1 : 0, reason);
        fprintf(f, "note=entries are stubs until VitalsEtw passes real-machine verification\n");
        fclose(f);
    }
    return 77;
}

static int Pb_RealRender(HINSTANCE hInst)
{
    PbApp app;
    PbInit ini;
    int rc = 0;

    ZeroMemory(&ini, sizeof(ini));
    if (!Pb_AppInit(&app, hInst, TRUE, TRUE, &ini)) return 1;
    app.panes[PB_KIND_NET].visible = TRUE;
    app.panes[PB_KIND_MACH].visible = TRUE;

    Pb_ConnRows(&app.conns);
    if (Pb_ProcSample(&app.procUi) < 0) rc = 2;
    Pb_TableBuildView(&app, &app.panes[PB_KIND_NET]);
    Pb_TableBuildView(&app, &app.panes[PB_KIND_MACH]);
    Pb_IconPrefetch(&app, &app.panes[PB_KIND_NET]);
    Pb_IconPrefetch(&app, &app.panes[PB_KIND_MACH]);
    Pb_SavePaneBmp(&app, &app.panes[PB_KIND_NET], "real_net.bmp");
    Pb_SavePaneBmp(&app, &app.panes[PB_KIND_MACH], "real_mach.bmp");
    printf("REAL_RENDER conns=%d proc=%d\n", app.conns.n, app.procUi.n);

    Pb_AppCleanup(&app, &ini);
    return rc;
}

/* ---------- 生产路径 ---------- */
int Pb_Run(HINSTANCE hInst, BOOL selftest)
{
    PbApp app;
    PbInit ini;
    MSG msg;
    HRESULT hrCo;
    (void)selftest;

    Pb_TraceReset();
    Pb_Trace(L"=== Vitals start pid=%lu path=%ls ===",
             (unsigned long)GetCurrentProcessId(), L"Vitals.exe");

    /* ShellExecuteW(runas) 走 Shell 的 COM 接口。没有 STA 初始化时它会在
       某些系统上静默不工作 —— 表现为"点了启用、UAC 不弹、什么也没发生"，
       2026-12-08 实测踩到。这段必须在任何 Shell 调用之前。 */
    hrCo = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    Pb_Trace(L"CoInitializeEx hr=0x%08lx", (unsigned long)hrCo);

    ZeroMemory(&ini, sizeof(ini));
    if (!Pb_AppInit(&app, hInst, FALSE, FALSE, &ini)) {
        Pb_Trace(L"AppInit FAILED -> return 1");
        if (SUCCEEDED(hrCo)) CoUninitialize();
        return 1;
    }
    if (Pb_BarFloatTest()) Pb_BarEnterFloat(&app, L"--float-test", TRUE);
    app.hwndDetailMach = Pb_DetailCreate(&app, TRUE);
    Pb_Trace(L"AppInit ok msg=%p bar=%p netpane=%p attached=%d",
             (void*)app.hwndMsg, (void*)app.hwndBar,
             (void*)app.panes[PB_KIND_NET].hwnd, app.attached ? 1 : 0);
    /* M6⑥：持久化的客观证据——重启后这里必须等于上次写入的档位。
       必须放在 AppInit 之后：CfgLoad 在 AppInit 里，之前读到的还是零值。 */
    Pb_Trace(L"cfg loaded temp=%.1f/%.1f/%.1f interval=%.2f timer_ms=%lu",
             app.cfg.temp_warm, app.cfg.temp_hot, app.cfg.temp_crit,
             app.cfg.interval, (unsigned long)(app.cfg.interval * 1000.0));

    SetTimer(app.hwndMsg, 1, (UINT)(app.cfg.interval * 1000.0), NULL);
    Pb_TickRefresh(&app);
    Pb_WorkerStart(&app);
    Pb_MachineAutoStart();      /* P6：设置里开过温度采集 -> 重启后自动拉起 */
    if (app.cfg.etw_auto) {
        Pb_Trace(L"etw_auto: launch on startup");
        Pb_EtwStart(&app);          /* 设置里勾过"启动即统计" -> 弹一次 UAC 拉起采集器 */
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    Pb_Trace(L"message loop exit (WM_QUIT) -> cleanup");
    Pb_MachineShutdown();       /* P6：写 stop flag，不留孤儿采集器；enable flag 保留供下次自启 */
    Pb_AppCleanup(&app, &ini);
    Pb_Trace(L"=== Vitals exit clean ===");
    if (SUCCEEDED(hrCo)) CoUninitialize();
    return 0;
}

/* ---------- selftest=etwauto：ETW 启动自启开关的 config 往返 ----------
   只验证 Pb_CfgLoad/Save 对 etw_auto 字段的读写，不实际弹 UAC（那会卡住 CI）。
   读当前值 -> 写 1 读回 -> 写回原值，保证不改用户配置。 */
static int Pb_EtwAutoSelftest(void)
{
    PbCfg cfg;
    int orig, read1, read0, pass;
    FILE *f;

    Pb_CfgLoad(&cfg);
    orig = cfg.etw_auto ? 1 : 0;
    cfg.etw_auto = 1;  Pb_CfgSave(&cfg);
    { PbCfg t; Pb_CfgLoad(&t); read1 = t.etw_auto ? 1 : 0; }
    cfg.etw_auto = 0;  Pb_CfgSave(&cfg);
    { PbCfg t; Pb_CfgLoad(&t); read0 = t.etw_auto ? 1 : 0; }
    cfg.etw_auto = orig;  Pb_CfgSave(&cfg);   /* 还原 */
    pass = (read1 == 1 && read0 == 0);
    printf("%s ETW_AUTO orig=%d write1=%d write0=%d\n",
           pass ? "ETWAUTO_OK" : "ETWAUTO_FAIL", orig, read1, read0);
    f = fopen("selftest_etwauto.txt", "w");
    if (f) {
        fprintf(f, "%s ETW_AUTO orig=%d write1=%d write0=%d\n",
                pass ? "ETWAUTO_OK" : "ETWAUTO_FAIL", orig, read1, read0);
        fclose(f);
    }
    return pass ? 0 : 1;
}

/* ---------- selftest=dpi：几何乘子与任务栏封顶 ---------- */
/* 用 --dpi-sim=144 在 96dpi 机器上验证：条子按 144dpi 放大后是否被任务栏高封住、是否出屏、
   设置窗乘子是否按同一比例。它验的是乘子与 clamp 分支，**不是**真机 150% 的观感。 */
static int Pb_DpiSelftest(HINSTANCE hInst)
{
    PbApp app;
    PbInit ini;
    RECT rb;
    int barW, barH, logW, logH, over = 0, clamped, setW, setH, pass;
    int sw, sh;
    FILE *f;

    ZeroMemory(&ini, sizeof(ini));
    if (!Pb_AppInit(&app, hInst, TRUE, FALSE, &ini)) {
        printf("DPI_FAIL init\n");
        return 1;
    }
    GetWindowRect(app.hwndBar, &rb);
    barW = (int)(rb.right - rb.left);
    barH = (int)(rb.bottom - rb.top);
    logW = MulDiv(barW, 96, app.dpi);
    logH = MulDiv(barH, 96, app.dpi);
    /* 出屏判据必须用**屏幕**而不是工作区：条子本来就贴在任务栏里，
       任务栏不属于工作区，用 wa 会把正常状态判成溢出（20:05 首版踩到）。 */
    sw = GetSystemMetrics(SM_CXSCREEN);
    sh = GetSystemMetrics(SM_CYSCREEN);
    if (sw > 0 && sh > 0 &&
        (rb.bottom > sh || rb.right > sw || rb.left < 0 || rb.top < 0)) over = 1;
    setW = Pb_S(&app, PB_SET_W);
    setH = Pb_S(&app, PB_SET_H);
    clamped = (app.bar_scale != (app.cfg.font_scale ? app.cfg.font_scale : 100)) ? 1 : 0;

    pass = (!over) && barW > 0 && barH > 0 && (sw <= 0 || barW <= sw);

    printf("%s dpi=%d sim=%d bar=%dx%d logical=%dx%d bar_scale=%d clamped=%d set=%dx%d "
           "screen=%dx%d overflow=%d\n",
           pass ? "DPI_OK" : "DPI_FAIL", app.dpi, Pb_DpiSimGet(),
           barW, barH, logW, logH, app.bar_scale, clamped, setW, setH,
           sw, sh, over);

    f = fopen("selftest_dpi.txt", "w");
    if (f) {
        fprintf(f, "%s dpi=%d sim=%d bar=%dx%d logical=%dx%d bar_scale=%d clamped=%d "
                   "set=%dx%d screen=%dx%d overflow=%d\n",
                pass ? "DPI_OK" : "DPI_FAIL", app.dpi, Pb_DpiSimGet(),
                barW, barH, logW, logH, app.bar_scale, clamped, setW, setH, sw, sh, over);
        fclose(f);
    }
    Pb_AppCleanup(&app, &ini);
    return pass ? 0 : 1;
}

/* ---------- selftest=settings：设置页几何自检（四种字号档各跑一遍） ---------- */
int Pb_SettingsSelftest(HINSTANCE hInst)
{
    static const int scales[4] = { 100, 115, 130, 150 };
    PbApp app;
    PbInit ini;
    WCHAR line[192];
    int i, origFs, allOk = 1, ok;
    FILE *f;

    ZeroMemory(&ini, sizeof(ini));
    if (!Pb_AppInit(&app, hInst, TRUE, FALSE, &ini)) {
        printf("SETTINGS_FAIL init\n");
        return 1;
    }
    origFs = app.cfg.font_scale > 0 ? app.cfg.font_scale : 100;

    f = fopen("selftest_settings.txt", "w");
    for (i = 0; i < 4; ++i) {
        app.cfg.font_scale = scales[i];
        Pb_UiScaleApply(&app);
        ok = Pb_SettingsSelfCheck(&app, line, 192);
        printf("%ls\n", line);
        if (f) fprintf(f, "%ls\n", line);
        if (!ok) allOk = 0;
    }
    app.cfg.font_scale = origFs;
    Pb_UiScaleApply(&app);
    printf("SETTINGS_ORIG font_scale=%d rest_dpi=%d\n", app.cfg.font_scale, app.dpi);
    if (f) {
        fprintf(f, "SETTINGS_ORIG font_scale=%d\n", app.cfg.font_scale);
        fclose(f);
    }
    Pb_AppCleanup(&app, &ini);
    if (!allOk) printf("SETTINGS_FAIL 有档位不通过\n");
    return allOk ? 0 : 1;
}

/* ---------- selftest=fw：枚举自身 exe 的防火墙规则并开窗（留 6s 给外部截图） ---------- */
int Pb_FwSelftest(HINSTANCE hInst)
{
    PbApp app;
    PbInit ini;
    PbFwRule rows[8];
    WCHAR exe[MAX_PATH];
    int i, n, scanned = 0;

    ZeroMemory(&ini, sizeof(ini));
    if (!Pb_AppInit(&app, hInst, TRUE, FALSE, &ini)) {
        printf("FW_FAIL init\n");
        return 1;
    }
    if (g_fwPathArg[0]) wcsncpy(exe, g_fwPathArg, MAX_PATH - 1);
    else GetModuleFileNameW(NULL, exe, MAX_PATH);
    {   /* 命令行里可能传成正斜杠（shell/脚本常见），统一成反斜杠再比 */
        WCHAR *q;
        for (q = exe; *q; ++q) if (*q == L'/') *q = L'\\';
        exe[MAX_PATH - 1] = 0;
    }
    n = Pb_FwQuery(exe, rows, 8, &scanned);
    printf("FW_QUERY n=%d scanned=%d path=%ls\n", n, scanned, exe);
    for (i = 0; i < n && i < 8; ++i)
        printf("  rule[%d] dir=%d act=%d on=%d proto=%ls lport=%ls rport=%ls name=%ls\n",
               i, rows[i].dir, rows[i].action, rows[i].enabled,
               rows[i].proto, rows[i].localPorts, rows[i].remotePorts, rows[i].name);
    Pb_FwRuleOpen(&app, exe, L"Vitals.exe（自测）");
    {
        FILE *f = fopen("selftest_fw.txt", "w");
        if (f) {
            fprintf(f, "FW_QUERY n=%d scanned=%d path=%ls\n", n, scanned, exe);
            for (i = 0; i < n && i < 8; ++i)
                fprintf(f, "  rule[%d] dir=%d act=%d on=%d proto=%ls lport=%ls rport=%ls name=%ls\n",
                        i, rows[i].dir, rows[i].action, rows[i].enabled,
                        rows[i].proto, rows[i].localPorts,
                        rows[i].remotePorts, rows[i].name);
            fclose(f);
        }
    }
    /* 窗口靠消息循环才画得出来；留 6s 给外部 PrintWindow */
    for (i = 0; i < 60; ++i) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        Sleep(100);
    }
    Pb_AppCleanup(&app, &ini);
    return 0;
}

/* --hashfile=：只算 SHA256 后退出。用它与 certutil -hashfile 对账，
   证明 VirusTotal 那项打开的是"这个文件"而不是别的。 */
static int Pb_HashSelftest(void)
{
    WCHAR hex[80];
    BOOL ok = Pb_FileSha256(g_hashFile, hex, 80);
    FILE *f;

    printf("HASH %ls\n", ok ? hex : L"(fail)");
    /* GUI 子系统的 stdout 在管道里不一定拿得到，落一份文件才验得实 */
    f = _wfopen(L"hash_selftest.txt", L"w, ccs=UTF-8");
    if (f) {
        fwprintf(f, L"%s\n", ok ? hex : L"(fail)");
        fclose(f);
    }
    return ok ? 0 : 1;
}

/* --killtest：起一个无害 ping 子进程当靶子，走与右键菜单同一条 Pb_KillProcess，
   再确认它真的退出——「结束此进程」不能只凭编译通过就交货。 */
static int Pb_KillSelftest(void)
{
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    WCHAR msg[128], pmsg[128], line[220];
    WCHAR cmd[] = L"ping.exe -n 60 127.0.0.1";
    BOOL killed, gone, protectOk;
    DWORD waitRc;
    FILE *f;

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &si, &pi)) {
        printf("KILL fail create=%lu\n", (unsigned long)GetLastError());
        return 2;
    }
    Sleep(400);
    killed = Pb_KillProcess(pi.dwProcessId, msg, 128);
    waitRc = WaitForSingleObject(pi.hProcess, 3000);
    gone   = (waitRc == WAIT_OBJECT_0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    /* 反例：PID 4 必须被拒，证明这个入口不会连系统进程一起杀 */
    protectOk = !Pb_KillProcess(4, pmsg, 128);

    swprintf(line, 220, L"KILL pid=%lu killed=%d gone=%d protect=%d msg=%s",
             (unsigned long)pi.dwProcessId, killed ? 1 : 0, gone ? 1 : 0,
             protectOk ? 1 : 0, msg);
    printf("%ls\n", line);
    f = _wfopen(L"kill_selftest.txt", L"w, ccs=UTF-8");
    if (f) { fwprintf(f, L"%ls\n", line); fclose(f); }
    return (killed && gone && protectOk) ? 0 : 1;
}

/* 灰度/便携目录必须在 Pb_StateMigrate/Pb_CfgLoad 之前确定。
   优先级：--data-dir=... / --data-dir ... 高于 VITALS_HOME。 */
static void Pb_ApplyDataDirOverride(int argc, LPWSTR *argv)
{
    const WCHAR *env = _wgetenv(L"VITALS_HOME");
    int i;

    if (env && env[0]) Pb_StateSetDir(env);
    for (i = 1; i < argc; ++i) {
        WCHAR *a = argv[i];
        if (!a) continue;
        if (wcsncmp(a, L"--data-dir=", 11) == 0) {
            Pb_StateSetDir(a + 11);
        } else if (wcscmp(a, L"--data-dir") == 0 && i + 1 < argc) {
            Pb_StateSetDir(argv[++i]);
        }
    }
}

/* 同一便携数据目录禁止双开：两个 UI 会互写 config/位置并产生两个托盘图标。
   按目录路径哈希命名互斥量；正式默认目录不启用该限制，保持历史多开行为。 */
static HANDLE Pb_CanaryInstanceMutex(void)
{
    WCHAR dir[MAX_PATH], name[128];
    unsigned long long h = 1469598103934665603ULL;
    WCHAR *p;
    HANDLE m;

    if (!Pb_StateIsCustom()) return NULL;
    Pb_StateDir(dir, MAX_PATH);
    for (p = dir; *p; ++p) {
        WCHAR c = *p;
        if (c >= L'A' && c <= L'Z') c = (WCHAR)(c - L'A' + L'a');
        h ^= (unsigned long long)c;
        h *= 1099511628211ULL;
    }
    swprintf(name, 128, L"Local\\VitalsCanary-%016llx", h);
    m = CreateMutexW(NULL, FALSE, name);
    if (m && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(m);
        return INVALID_HANDLE_VALUE;
    }
    return m;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, PWSTR lpCmdLine, int nCmdShow)
{
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int iters = 100;
    int mode = Pb_SelftestMode(argc, argv, &iters);
    HANDLE canaryMutex;

    (void)hPrev;
    (void)nCmdShow;
    (void)lpCmdLine;

    Pb_ApplyDataDirOverride(argc, argv);

    /* 改名遗留：先把旧状态目录搬过来，之后所有读写才落到 %LOCALAPPDATA%\Vitals。
       自定义灰度目录在 Pb_StateMigrate 内直接跳过迁移。 */
    Pb_StateMigrate();

    {
        int fi;
        for (fi = 1; fi < argc; ++fi)
            if (wcsstr(argv[fi], L"--float-test")) Pb_BarSetFloatTest(1);
    }

    if (!mode) {
        canaryMutex = Pb_CanaryInstanceMutex();
        if (canaryMutex == INVALID_HANDLE_VALUE) return 0;
        return Pb_Run(hInst, FALSE);
    }
    Pb_ConsoleInit();
    if (mode < 0) return Pb_EtwSelftest(-1);   /* 未注册入口：SKIP 退 77，绝不起 GUI */
    if (mode == 2) return Pb_NetSelftest(iters);
    if (mode == 3) return Pb_ProcSelftest(iters);
    if (mode == 4) return Pb_UiSelftest(hInst);
    if (mode == 5) return Pb_RealRender(hInst);
    if (mode >= 6 && mode <= 9) return Pb_EtwSelftest(mode);
    if (mode == 10) return Pb_DpiSelftest(hInst);
    if (mode == 11) return Pb_SettingsSelftest(hInst);
    if (mode == 14) return Pb_HashSelftest();
    if (mode == 15) return Pb_KillSelftest();
    if (mode == 12) return Pb_FwSelftest(hInst);
    if (mode == 13) return Pb_EtwAutoSelftest();
    return Pb_M1Selftest(hInst);
}
