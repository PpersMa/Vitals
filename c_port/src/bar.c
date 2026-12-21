/* 任务栏状态框：216x36 逻辑像素（按 dpi 缩放），B+ 布局来自 netspeed_lite.py :333/:1201-1256 */
#include "vitals.h"
#include <shellapi.h>
#include <math.h>

#define PB_NET_SPLIT 88
#define PB_X_LABEL   94
#define PB_X_TEMP    116
#define PB_X_POW     146
#define PB_X_LOAD    178
#define PB_X_RIGHT   82
#define PB_X_NUM     18   /* 数字左缘：紧跟 ↓/↑ 字形（x=5，宽约 10） */

/* --dpi-sim=N 的落点：0=关闭（用真实 GetDeviceCaps） */
static int g_dpiSim = 0;

/* 维护用 --float-test：启动即浮窗且不自动重嵌，便于人工验证兜底窗与拖动。
   正常路径恒为 0，不影响自愈状态机。 */
static int g_floatTest = 0;
void Pb_BarSetFloatTest(int on) { g_floatTest = on ? 1 : 0; }
int  Pb_BarFloatTest(void)      { return g_floatTest; }

void Pb_DpiInit(PbApp *app)
{
    HMODULE h = LoadLibraryW(L"shcore.dll");
    HRESULT (WINAPI *p)(int) = NULL;
    HDC hdc;    if (h) {
        p = (HRESULT (WINAPI *)(int))GetProcAddress(h, "SetProcessDpiAwareness");
        if (p) p(2);                 /* PROCESS_PER_MONITOR_DPI_AWARE */
        FreeLibrary(h);
    }
    if (!p) {                        /* Win7 回退，动态取避免隐式声明 */
        HMODULE u = LoadLibraryW(L"user32.dll");
        BOOL (WINAPI *q)(void) = NULL;
        if (u) q = (BOOL (WINAPI *)(void))GetProcAddress(u, "SetProcessDPIAware");
        if (q) q();
        if (u) FreeLibrary(u);
    }
    hdc = GetDC(NULL);
    app->dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (!app->dpi) app->dpi = 96;
    if (g_dpiSim > 0) app->dpi = g_dpiSim;   /* --dpi-sim：仅覆盖乘子，不改进程 DPI 感知 */
    app->dpiScale = (float)app->dpi / 96.0f;
    if (hdc) ReleaseDC(NULL, hdc);
}

void Pb_DpiSimSet(int dpi) { g_dpiSim = (dpi > 0 && dpi < 1000) ? dpi : 0; }
int  Pb_DpiSimGet(void)    { return g_dpiSim; }

ATOM Pb_BarRegister(HINSTANCE hInst)
{
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc   = Pb_BarWndProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = PB_CLASS_BAR;
    wc.hCursor       = LoadCursorW(NULL, IDC_HAND);
    wc.hbrBackground = NULL;         /* 全自绘 */
    return RegisterClassExW(&wc);
}

HWND Pb_BarCreate(PbApp *app)
{
    HWND h = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        PB_CLASS_BAR, L"Vitals",
        WS_POPUP | WS_CLIPSIBLINGS,
        0, 0, Pb_SB(app, PB_BAR_W), Pb_SB(app, PB_BAR_H),
        NULL, NULL, app->hInst, app);
    if (h) ShowWindow(h, SW_SHOWNOACTIVATE);
    return h;
}

/* 位置基准是通知区域（TrayNotifyWnd）的左边缘。
   原来硬编码 rc.right - w - 48：48 是猜的，和图标数量 / DPI / 是否折叠无关，
   实测直接把音量图标盖住了（2026-12-08 用户报障）。通知区域的窗口位置由
   系统维护，"放到它左边"才是与图标数量无关的稳定语义。
   2026-12-14 补：这套算法必须同时供 attach（启动时一次）与 Pb_BarFollow
   （每次 tick 复核）使用，不能各算各的。故抽成纯函数，只吃数值、不碰窗口。 */
int Pb_BarX(const PbApp *app, int trayW, int notifyLeft, int w)
{
    int x = trayW - w - Pb_SB(app, 48);      /* 兜底：找不到通知区时退回老算法 */
    if (notifyLeft >= 0) {
        int nx = notifyLeft - w - Pb_SB(app, 6);
        if (nx >= 0 && nx + w <= trayW) x = nx;
    }
    if (x < 0) x = 0;
    return x;
}

/* TrayNotifyWnd 左缘相对任务栏窗口左缘（与 Pb_BarAttach 原有口径一致）；
   取不到返回 -1，让 Pb_BarX 走兜底。 */
static int Pb_BarNotifyLeft(HWND tray)
{
    HWND notify = FindWindowExW(tray, NULL, L"TrayNotifyWnd", NULL);
    RECT nr, tr;
    if (!notify) return -1;
    if (!GetWindowRect(notify, &nr) || !GetWindowRect(tray, &tr)) return -1;
    return (int)(nr.left - tr.left);
}

BOOL Pb_BarAttach(PbApp *app)
{
    HWND tray = FindWindowW(L"Shell_TrayWnd", NULL);
    DWORD pid = 0;
    HANDLE hp;
    WCHAR exe[MAX_PATH];
    DWORD len;
    RECT rc;
    int w = Pb_SB(app, PB_BAR_W), hgt = Pb_SB(app, PB_BAR_H);
    int x, y;

    if (!tray || !app->hwndBar) return FALSE;

    GetWindowThreadProcessId(tray, &pid);
    hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) return FALSE;
    len = MAX_PATH;
    if (!QueryFullProcessImageNameW(hp, 0, exe, &len) ||
        wcsstr(exe, L"explorer.exe") == NULL) {
        CloseHandle(hp);
        return FALSE;   /* 非 explorer 的 Shell_TrayWnd，不嵌入 */
    }
    CloseHandle(hp);

    /* 坐标必须取任务栏的**客户区**尺寸，不能取 GetWindowRect 的屏幕坐标。
       SetParent 之后窗口坐标是相对父客户区的，用屏幕 rect 算等于把任务栏 top
       再加一次：2560x1440 实测条子被放到 y=2802（屏幕外 1362px），
       进程活着、窗口 vis=1、任务栏里什么都看不见 —— 2026-12-08 用户报障的真因。 */
    if (!GetClientRect(tray, &rc)) return FALSE;
    /* 字号"特大"时条子会比任务栏还高（96dpi 下任务栏只有 40px，36×1.5=54 → 底部被屏幕裁掉）。
       以"装得下"为准反算条子自己的档位：先贴高度，宽度同比缩。 */
    if (!app->bar_scale) app->bar_scale = app->cfg.font_scale ? app->cfg.font_scale : 100;
    if (rc.bottom > 0 && hgt > rc.bottom) {
        app->bar_scale = MulDiv(app->bar_scale, rc.bottom, hgt);
        if (app->bar_scale < 60) app->bar_scale = 60;
        w   = Pb_SB(app, PB_BAR_W);
        hgt = Pb_SB(app, PB_BAR_H);
        Pb_Trace(L"bar clamp: tray_h=%ld bar_scale=%d w=%d h=%d",
                 (long)rc.bottom, app->bar_scale, w, hgt);
    }
    x = Pb_BarX(app, rc.right, Pb_BarNotifyLeft(tray), w);
    y = (rc.bottom - hgt) / 2;
    if (y < 0) y = 0;
    /* 先换父再定位：SetParent 会重置坐标，顺序反了会偏到左上角 */
    SetParent(app->hwndBar, tray);
    SetWindowPos(app->hwndBar, HWND_TOP, x, y, w, hgt,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    app->barX = x;              /* Pb_BarFollow 用它判断"这一步要不要动" */
    /* 附着判定不能用 GetParent：本窗口带 WS_POPUP，GetParent 返回的是 owner（恒 NULL），
       于是这函数以前**永远返回 FALSE** → attached=0 → WM_LBUTTONUP 被 gate 掉，
       条子点不动（只能靠双击）。GetAncestor(GA_PARENT) 拿的是真父窗口。 */
    if (GetAncestor(app->hwndBar, GA_PARENT) != tray) return FALSE;
    app->attached = TRUE;
    app->floating = FALSE;
    app->dockFloat = FALSE;
    app->barLostTick = 0;
    app->followCandX = x;
    app->followCandSince = 0;
    return TRUE;
}

void Pb_BarDetach(PbApp *app)
{
    if (app->hwndBar && app->attached) SetParent(app->hwndBar, NULL);
    app->attached = FALSE;
    app->floating = FALSE;
    app->dockFloat = FALSE;
    app->barX = -1;
}

/* ---- 任务栏自愈 / 浮窗兜底 / 跟随去抖（2026-12-20） ---- */
#define PB_BAR_RETRY_MS    3000   /* 任务栏丢失后重连/重建限频 */
#define PB_BAR_LOST_GRACE  8000   /* 任务栏持续不存在这么久就转浮窗 */
#define PB_FOLLOW_DWELL_MS 2500   /* 通知区新位置需稳定这么久才移动，过滤瞬态图标 */
#define PB_FOLLOW_SETTLE_MS 15000 /* 一次移动后这么久内进入"回弹观察" */
#define PB_FOLLOW_REVERSE_MS 8000 /* 回弹观察期内要求候选稳定更久，抑制 A↔B 来回追 */
#define PB_BAR_DIAG_MS    15000   /* 托盘子窗口诊断日志限频 */

static void Pb_BarClampToWork(int w, int hgt, int *x, int *y)
{
    RECT work;
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) return;
    if (*x < work.left) *x = work.left;
    if (*y < work.top)  *y = work.top;
    if (*x + w > work.right)  *x = work.right - w;
    if (*y + hgt > work.bottom) *y = work.bottom - hgt;
    if (*x < work.left) *x = work.left;
    if (*y < work.top)  *y = work.top;
}

/* 浮窗位置：优先用户拖动后保存的坐标，否则贴主显示器工作区右下角
   （工作区已排除任务栏，等价于旧 Python 版"任务栏上方 6px"）。 */
static void Pb_BarFloatPlace(PbApp *app)
{
    int w = Pb_SB(app, PB_BAR_W), hgt = Pb_SB(app, PB_BAR_H);
    int x, y;
    RECT work;

    if (app->cfg.bar_x >= 0 && app->cfg.bar_y >= 0) {
        x = app->cfg.bar_x;
        y = app->cfg.bar_y;
    } else if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
        x = work.right - w - Pb_SB(app, 6);
        y = work.bottom - hgt - Pb_SB(app, 6);
    } else {
        x = 100;
        y = 100;
    }
    Pb_BarClampToWork(w, hgt, &x, &y);
    SetWindowPos(app->hwndBar, HWND_TOPMOST, x, y, w, hgt,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    app->barX = -1;
}

void Pb_BarEnterFloat(PbApp *app, const WCHAR *why, BOOL persistent)
{
    if (!app || !app->hwndBar) return;
    /* explorer 重启会连带销毁作为子窗口的状态条，句柄失效时先重建为顶层窗 */
    if (!IsWindow(app->hwndBar)) {
        app->bar_scale = app->cfg.font_scale ? app->cfg.font_scale : 100;
        app->hwndBar = Pb_BarCreate(app);
        if (!app->hwndBar) return;
    }
    SetParent(app->hwndBar, NULL);
    Pb_BarFloatPlace(app);
    app->attached = FALSE;
    app->floating = TRUE;
    /* persistent=用户模式选择/Win11 默认停靠：看门狗不得自动回嵌（Win11 嵌入不可见）；
       FALSE=explorer 故障的临时兜底，任务栏恢复后仍应自动重连。 */
    app->dockFloat = persistent ? TRUE : FALSE;
    app->barLostTick = 0;
    app->followCandSince = 0;
    Pb_Trace(L"bar enter float (%s): %s",
             persistent ? L"dock" : L"temporary", why ? why : L"");
}

/* 尝试重新嵌入当前任务栏；任务栏在但旧子窗已被销毁时先重建窗口。 */
static BOOL Pb_BarReattach(PbApp *app)
{
    HWND tray = FindWindowW(L"Shell_TrayWnd", NULL);
    if (!tray) return FALSE;
    if (!IsWindow(app->hwndBar)) {
        app->bar_scale = app->cfg.font_scale ? app->cfg.font_scale : 100;
        app->hwndBar = Pb_BarCreate(app);
        if (!app->hwndBar) return FALSE;
        Pb_Trace(L"bar window recreated (taskbar restarted)");
    }
    if (!Pb_BarAttach(app)) return FALSE;   /* 成功时内部清 floating/dockFloat */
    Pb_Trace(L"bar reattached to Shell_TrayWnd");
    return TRUE;
}

/* 按配置与系统版本决定宿主形态。
   Win11（Build>=22000）的 XAML 任务栏不合成跨进程子窗口：句柄存在、命中测试与
   PrintWindow 都正常，但屏幕上不可见（2026-12-20 真机实测，运行时补 WS_CHILD
   也无效）。因此自动模式在 Win11 直接使用顶层停靠浮窗；Win10 仍嵌入任务栏。 */
void Pb_BarApplyMode(PbApp *app)
{
    int mode;
    BOOL wantEmbed;

    if (!app || !app->hwndBar) return;
    mode = app->cfg.bar_mode;
    wantEmbed = (mode == 1) || (mode == 0 && !Pb_IsWin11());

    if (wantEmbed) {
        app->dockFloat = FALSE;
        app->barRetryTick = 0;
        if (Pb_BarAttach(app)) {
            Pb_Trace(L"bar mode: embedded (bar_mode=%d win11=%d)",
                     mode, Pb_IsWin11() ? 1 : 0);
            return;
        }
        Pb_BarEnterFloat(app, L"embed unavailable at startup", FALSE);
        return;
    }

    Pb_BarEnterFloat(app,
                     mode == 2 ? L"bar_mode=2 forced dock"
                               : L"win11 xaml taskbar dock default",
                     TRUE);
}

/* 托盘菜单：嵌入(实验) ↔ 悬浮停靠，选择立即生效并落盘。 */
void Pb_BarToggleMode(PbApp *app)
{
    if (!app || !app->hwndBar) return;

    if (app->attached && !app->floating) {
        app->cfg.bar_mode = 2;
        Pb_CfgSave(&app->cfg);
        Pb_BarEnterFloat(app, L"user switched to dock float", TRUE);
        return;
    }

    app->cfg.bar_mode = 1;
    Pb_CfgSave(&app->cfg);
    app->dockFloat = FALSE;
    app->barRetryTick = 0;
    if (!Pb_BarReattach(app))
        Pb_BarEnterFloat(app, L"forced embed unavailable", FALSE);
}

/* 诊断：枚举 TrayNotifyWnd 直接子窗口，定位是哪个图标/指示器改变了左缘。 */
static void Pb_BarDiagNotify(HWND tray)
{
    HWND notify = FindWindowExW(tray, NULL, L"TrayNotifyWnd", NULL);
    HWND c;
    int n = 0;
    if (!notify) { Pb_Trace(L"bar diag: TrayNotifyWnd not found"); return; }
    for (c = FindWindowExW(notify, NULL, NULL, NULL);
         c && n < 12;
         c = FindWindowExW(notify, c, NULL, NULL), ++n) {
        WCHAR cls[64];
        RECT r;
        cls[0] = 0;
        GetClassNameW(c, cls, 64);
        if (GetWindowRect(c, &r))
            Pb_Trace(L"bar diag child[%d] %s %ld,%ld %ldx%ld",
                      n, cls, (long)r.left, (long)r.top,
                      (long)(r.right - r.left), (long)(r.bottom - r.top));
    }
}

/* 每个 UI tick 复核位置，同时承担任务栏看门狗职责：
   - 浮窗态：限频尝试重新嵌入；
   - 嵌入态发现父窗口/任务栏丢失：限频重连，持续丢失超过宽限则转浮窗；
   - 正常态：通知区左缘的新目标需稳定 PB_FOLLOW_DWELL_MS 才落地，
     过滤 Win11 输入法/折叠按钮等瞬态重排，避免状态条来回滑动。
   不依赖系统消息：Windows 不保证托盘重排或 explorer 重启时发统一通知。 */
void Pb_BarFollow(PbApp *app)
{
    HWND tray;
    RECT rc, wr;
    POINT org = { 0, 0 };
    int w, hgt, x, y, actual;
    ULONGLONG now;

    if (!app || !app->hwndBar) return;
    now = GetTickCount64();

    if (app->floating || !app->attached) {
        if (app->dockFloat) {
            /* 常驻停靠：不自动回嵌；仅在窗口意外销毁时原地重建顶层窗。 */
            if (!IsWindow(app->hwndBar))
                Pb_BarEnterFloat(app, L"dock window recreated", TRUE);
            return;
        }
        if (!g_floatTest && now - app->barRetryTick >= PB_BAR_RETRY_MS) {
            app->barRetryTick = now;
            Pb_BarReattach(app);
        }
        return;
    }

    tray = FindWindowW(L"Shell_TrayWnd", NULL);
    if (!tray || !IsWindow(app->hwndBar) ||
        GetAncestor(app->hwndBar, GA_PARENT) != tray) {
        if (!app->barLostTick) app->barLostTick = now;
        if (now - app->barRetryTick >= PB_BAR_RETRY_MS) {
            app->barRetryTick = now;
            if (Pb_BarReattach(app)) return;
        }
        /* explorer 长时间没起来：转浮窗，保证状态条仍在屏幕上 */
        if (now - app->barLostTick >= PB_BAR_LOST_GRACE)
            Pb_BarEnterFloat(app, L"taskbar unavailable beyond grace", FALSE);
        return;
    }
    app->barLostTick = 0;

    if (!GetClientRect(tray, &rc)) return;
    /* 比较「窗口实际在哪」而不是「自己上次设了什么」：既能跟上通知区左缘变化，
       也能纠正 explorer 或外部把子窗口挪走的情况。ClientToScreen 把客户区原点
       换到屏幕坐标，这样 actual 与 SetWindowPos 的 x 是同一套口径。 */
    if (!ClientToScreen(tray, &org) || !GetWindowRect(app->hwndBar, &wr)) return;
    actual = (int)(wr.left - org.x);
    w   = Pb_SB(app, PB_BAR_W);
    hgt = Pb_SB(app, PB_BAR_H);
    x   = Pb_BarX(app, rc.right, Pb_BarNotifyLeft(tray), w);

    if (x == actual) {
        app->followCandX = x;
        app->followCandSince = 0;
        return;
    }

    /* 首次出现新目标：开始计时并留一份托盘结构诊断（限频）。 */
    if (app->followCandX != x || !app->followCandSince) {
        app->followCandX = x;
        app->followCandSince = now;
        if (now - app->lastDiagTick >= PB_BAR_DIAG_MS) {
            app->lastDiagTick = now;
            Pb_Trace(L"bar target shift actual=%d -> candidate=%d (tray_w=%ld); notify children:",
                     actual, x, (long)rc.right);
            Pb_BarDiagNotify(tray);
        }
    }
    /* 刚移动过又出现反向候选时（托盘 A↔B 回弹），延长稳定观察时间，
       避免状态条追着瞬态布局反复滑动；持续不变的真实布局最终仍会落地。 */
    {
        DWORD dwell = PB_FOLLOW_DWELL_MS;
        if (app->lastMoveTick &&
            now - app->lastMoveTick < PB_FOLLOW_SETTLE_MS)
            dwell = PB_FOLLOW_REVERSE_MS;
        if (now - app->followCandSince < dwell) return;
    }

    y = (rc.bottom - hgt) / 2;
    if (y < 0) y = 0;
    SetWindowPos(app->hwndBar, HWND_TOP, x, y, w, hgt,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    Pb_Trace(L"bar follow: actual=%d -> target=%d (tray_w=%ld)",
             actual, x, (long)rc.right);
    app->barX = x;
    app->followCandSince = 0;
    app->lastMoveTick = now;
}

static void Pb_BarNum(HDC hdc, int xLeft, int y, const WCHAR *text, COLORREF color)
{
    SetTextColor(hdc, color);
    TextOutW(hdc, xLeft, y, text, (int)wcslen(text));
}

void Pb_BarPaint(HWND hwnd, PbApp *app)
{
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT r;
    HFONT hOld;
    int i, s;
    int split, xLabel, xTemp, xPow, xLoad;
    const WCHAR *labels[2] = { L"CPU", L"GPU" };

    if (!app) { EndPaint(hwnd, &ps); return; }
    s = Pb_SB(app, 1);
    GetClientRect(hwnd, &r);

    FillRect(hdc, &r, app->brushes[PB_BR_BG]);
    /* 必须显式置透明背景：TextOut 默认 OPAQUE 且 bk 色是白，
       每个数字/箭头后面都会垫一块纯白矩形（2026-12-08 截图实测：
       条子上 6 个白块把 216px 切成碎片）。detail/table 早就有这句，唯独 bar 漏了。 */
    SetBkMode(hdc, TRANSPARENT);

    split  = Pb_SB(app, PB_NET_SPLIT);
    xLabel = Pb_SB(app, PB_X_LABEL);
    xTemp  = Pb_SB(app, PB_X_TEMP);
    xPow   = Pb_SB(app, PB_X_POW);
    xLoad  = Pb_SB(app, PB_X_LOAD);

    /* 分隔线 1px（:1201 FillRect(88,5,89,31)），按 1 物理像素不缩放 */
    SetRect(&r, split, Pb_SB(app, 5), split + 1, Pb_SB(app, PB_BAR_H - 5));
    FillRect(hdc, &r, app->brushes[PB_BR_STROKE]);

    hOld = (HFONT)SelectObject(hdc, app->fonts[PB_F_BAR]);
    {
        WCHAR sDown[32], sUp[32];
        BOOL has = (app->net.tick && app->net.lastError == 0);
        if (has) {
            /* 与网络详情卡片共用 Pb_NetCardValue：两处显示必然逐字符相同。
               2026-12-09 之前两处各取各的（网卡 vs 进程求和），同一屏两个总量。 */
            Pb_NetCardValue(app, 0, sDown, 32);
            Pb_NetCardValue(app, 1, sUp, 32);
        } else {
            wcscpy(sDown, L"-");
            wcscpy(sUp, L"-");
        }
        /* 数字左对齐紧跟箭头（x=18）：原来是右对齐到 82，箭头在 5，
           中间空出 60px 的鸿沟，两行数字各自长短不一，箭头看着跟数字没关系。
           v0.1 改成「箭头 + 数字」一个整块，两行左缘对齐，读数顺序就是视线顺序。 */
        Pb_BarNum(hdc, Pb_SB(app, PB_X_NUM), Pb_SB(app, 1),  sDown, Pb_Color(7));
        Pb_BarNum(hdc, Pb_SB(app, PB_X_NUM), Pb_SB(app, 18), sUp,   Pb_Color(8));
    }

    /* 右半机器：两行，标签/温度/功率/负载四段 */
    SelectObject(hdc, app->fonts[PB_F_NOTE]);
    /* ↓/↑ 字形：源码 :1204-1207，x=5，y=2/19，note 12px，SUB */
    SetTextColor(hdc, Pb_Color(5));
    TextOutW(hdc, Pb_SB(app, 5), Pb_SB(app, 2),  L"\x2193", 1);
    TextOutW(hdc, Pb_SB(app, 5), Pb_SB(app, 19), L"\x2191", 1);
    for (i = 0; i < 2; ++i) {
        int y = Pb_SB(app, 3 + i * 16);
        double t, p, l;
        WCHAR st[24], sp[24], sl[24];
        BOOL valid = app->sensorsValid;

        t = i ? app->sensors.gpu_temp  : app->sensors.cpu_temp;
        p = i ? app->sensors.gpu_power : app->sensors.cpu_power;
        l = i ? app->sensors.gpu_load  : app->sensors.cpu_load;
        if (!valid) { t = p = l = NAN; }   /* 整帧失效：6 格全 '-' */

        Pb_FmtTemp(t, st, 24);
        Pb_FmtPow(p, sp, 24);
        Pb_FmtLoad(l, sl, 24);

        SetTextColor(hdc, Pb_Color(5));
        TextOutW(hdc, xLabel, y, labels[i], 3);
        if (isnan(t) && isnan(p) && !isnan(l)) {
            /* 没有温度/功率源（本机常态：需要 Ring0 驱动）时，别画两格 '-'，
               直接把负载写在标签后面 —— "CPU 12%" 比 "CPU - - 12%" 好读 */
            SetTextColor(hdc, Pb_Color(4));
            TextOutW(hdc, xTemp, y, sl, (int)wcslen(sl));
        } else {
            SetTextColor(hdc, Pb_TempColor4(t, app->cfg.temp_warm,
                                            app->cfg.temp_hot, app->cfg.temp_crit));
            TextOutW(hdc, xTemp, y, st, (int)wcslen(st));
            SetTextColor(hdc, Pb_Color(4));  /* 功率固定主文字，不随温度变色 */
            TextOutW(hdc, xPow, y, sp, (int)wcslen(sp));
            SetTextColor(hdc, Pb_Color(5));  /* 负载固定次文字 */
            TextOutW(hdc, xLoad, y, sl, (int)wcslen(sl));
        }
    }

    SelectObject(hdc, hOld);

    /* 便携灰度实例加橙色描边，避免与正式版浮窗混淆；默认通道不绘制。 */
    if (Pb_StateIsCustom()) {
        HPEN pen = CreatePen(PS_SOLID, Pb_SB(app, 2), RGB(255, 166, 0));
        HGDIOBJ oldPen = SelectObject(hdc, pen);
        HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        Rectangle(hdc, 1, 1, r.right - 1, r.bottom - 1);
        SelectObject(hdc, oldBrush);
        SelectObject(hdc, oldPen);
        DeleteObject(pen);
    }

    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK Pb_BarWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    PbApp *app = (PbApp *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
    case WM_CREATE:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
            (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        Pb_BarPaint(hwnd, app);
        return 0;
    case WM_LBUTTONDOWN:
        /* 浮窗态按住可拖动；嵌入态是任务栏子窗，不拦截按下事件 */
        if (app && app->floating) {
            POINT pt;
            RECT r;
            SetCapture(hwnd);
            app->barDragging = TRUE;
            app->barDragMoved = FALSE;
            GetCursorPos(&pt);
            if (GetWindowRect(hwnd, &r)) {
                app->barDragOff.x = pt.x - r.left;
                app->barDragOff.y = pt.y - r.top;
            }
            return 0;
        }
        break;

    case WM_MOUSEMOVE:
        if (app && app->barDragging && (wp & MK_LBUTTON)) {
            POINT pt;
            RECT r;
            int nx, ny, dx, dy, w, hgt;
            GetCursorPos(&pt);
            nx = pt.x - app->barDragOff.x;
            ny = pt.y - app->barDragOff.y;
            if (!app->barDragMoved && GetWindowRect(hwnd, &r)) {
                dx = nx - r.left; if (dx < 0) dx = -dx;
                dy = ny - r.top;  if (dy < 0) dy = -dy;
                if (dx > 3 || dy > 3) app->barDragMoved = TRUE;
            }
            if (app->barDragMoved) {
                w = Pb_SB(app, PB_BAR_W);
                hgt = Pb_SB(app, PB_BAR_H);
                Pb_BarClampToWork(w, hgt, &nx, &ny);
                SetWindowPos(hwnd, HWND_TOPMOST, nx, ny, 0, 0,
                             SWP_NOSIZE | SWP_NOACTIVATE);
            }
            return 0;
        }
        break;

    case WM_LBUTTONDBLCLK:
        if (app && !app->barDragMoved) {
            int x = (int)(short)LOWORD(lp);
            Pb_DetailToggle(app, x < Pb_SB(app, PB_NET_SPLIT) ? PB_KIND_NET : PB_KIND_MACH);
        }
        return 0;
    case WM_LBUTTONUP:
        if (app) {
            BOOL dragged = app->barDragMoved;
            if (app->barDragging) {
                ReleaseCapture();
                app->barDragging = FALSE;
                if (dragged) {
                    RECT r;
                    if (GetWindowRect(hwnd, &r)) {
                        app->cfg.bar_x = r.left;
                        app->cfg.bar_y = r.top;
                        Pb_CfgSave(&app->cfg);
                    }
                    app->barDragMoved = FALSE;
                    return 0;   /* 拖动收尾，不触发"点击展开详情" */
                }
            }
            app->barDragMoved = FALSE;
            /* 嵌入态与浮窗态都允许点击；旧代码只认 attached，浮窗点不动 */
            if (app->attached || app->floating) {
                int x = (int)(short)LOWORD(lp);
                Pb_DetailToggle(app, x < Pb_SB(app, PB_NET_SPLIT) ? PB_KIND_NET : PB_KIND_MACH);
            }
        }
        return 0;

    case WM_CAPTURECHANGED:
        if (app) {
            app->barDragging = FALSE;
            app->barDragMoved = FALSE;
        }
        break;
    case WM_RBUTTONUP:
        if (app) Pb_MenuShow(app);
        return 0;
    case WM_COMMAND:
        if (app) {
            int id = (int)LOWORD(wp);
            Pb_Trace(L"WM_COMMAND id=%d etwOn=%d requested=%d reason=%d",
                     id, app->etwOn ? 1 : 0, app->etwRequested ? 1 : 0, app->etwReason);
            if (id == 1)      Pb_DetailToggle(app, PB_KIND_NET);
            else if (id == 5) Pb_DetailToggle(app, PB_KIND_MACH);
            else if (id == 3) {
                /* 动作项：运行中点=停止，其余点=启用（失败态也是启用，作"重试"） */
                if (app->etwOn) Pb_EtwStop(app);
                else            Pb_EtwStart(app);
                /* 状态行画网络详情窗里：只重绘任务栏条会让"已授权等待"迟到
                   最多一个 interval（5s），8000ms 预算直接被吃掉 62% */
                InvalidateRect(app->hwndBar, NULL, FALSE);
                if (app->panes[PB_KIND_NET].hwnd)
                    InvalidateRect(app->panes[PB_KIND_NET].hwnd, NULL, FALSE);
            }
            else if (id == 6) Pb_SettingsOpen(app);
            else if (id == 8) Pb_BarToggleMode(app);
            else if (id == 7) Pb_ShellOpenFirewall();
            else if (id == 2) { Pb_EtwShutdown(app); PostQuitMessage(0); }
            else if (id >= 10 && id < 14) Pb_IntervalSet(app, id - 10);
        }
        return 0;
    case WM_DESTROY:
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}
