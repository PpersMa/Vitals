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
    return GetAncestor(app->hwndBar, GA_PARENT) == tray;
}

void Pb_BarDetach(PbApp *app)
{
    if (app->hwndBar && app->attached) SetParent(app->hwndBar, NULL);
    app->attached = FALSE;
    app->barX = -1;
}

/* 托盘区布局复核（2026-12-14 用户报障：托盘多出一个图标 / 折叠按钮出现时，
   通知区左缘被挤到左边，条子留在原位不动）。
   Pb_BarAttach 只在启动（和设置页改字号）时算一次 x，之后没有任何重定位路径。
   这里在每次 UI tick 调一次：用与 attach 完全相同的 Pb_BarX 重算，
   只有 x 真的变了才发一个 SetWindowPos。不碰 SetParent、不重算 bar_scale——
   那是 Pb_BarAttach 的职责，重复做会引入副作用。
   不依赖系统消息：Windows 不保证托盘重排时发 WM_SETTINGCHANGE 之类的通知，
   轮询是当前唯一可靠且成本可忽略的路子（一次 FindWindow + 两次 GetWindowRect）。 */
void Pb_BarFollow(PbApp *app)
{
    HWND tray;
    RECT rc, wr;
    POINT org = { 0, 0 };
    int w, hgt, x, y, actual;
    if (!app || !app->hwndBar || !app->attached) return;
    tray = FindWindowW(L"Shell_TrayWnd", NULL);
    if (!tray || !GetClientRect(tray, &rc)) return;
    /* 比较「窗口实际在哪」而不是「自己上次设了什么」：既能跟上通知区左缘变化，
       也能纠正 explorer 或外部把子窗口挪走的情况。ClientToScreen 把客户区原点
       换到屏幕坐标，这样 actual 与 SetWindowPos 的 x 是同一套口径。 */
    if (!ClientToScreen(tray, &org) || !GetWindowRect(app->hwndBar, &wr)) return;
    actual = (int)(wr.left - org.x);
    w   = Pb_SB(app, PB_BAR_W);
    hgt = Pb_SB(app, PB_BAR_H);
    x   = Pb_BarX(app, rc.right, Pb_BarNotifyLeft(tray), w);
    if (x == actual) return;                 /* 位置正确，一个 SetWindowPos 都不发 */
    y = (rc.bottom - hgt) / 2;
    if (y < 0) y = 0;
    SetWindowPos(app->hwndBar, HWND_TOP, x, y, w, hgt,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    Pb_Trace(L"bar follow: actual=%d -> target=%d (tray_w=%ld)",
             actual, x, (long)rc.right);
    app->barX = x;                          /* 留作调试可读，不参与判定 */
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
    case WM_LBUTTONDBLCLK:
        if (app) {
            int x = (int)(short)LOWORD(lp);
            Pb_DetailToggle(app, x < Pb_SB(app, PB_NET_SPLIT) ? PB_KIND_NET : PB_KIND_MACH);
        }
        return 0;
    case WM_LBUTTONUP:
        if (app && app->attached) {
            int x = (int)(short)LOWORD(lp);
            Pb_DetailToggle(app, x < Pb_SB(app, PB_NET_SPLIT) ? PB_KIND_NET : PB_KIND_MACH);
        }
        return 0;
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
