/* 托盘：必须先于任务栏 attach 注册（实测顺序反了会卡 3~7s）
   菜单/1s tick/worker 通知都在这里汇合 */
#include "vitals.h"
#include <shellapi.h>
#include <math.h>      /* 本机移植补丁：GCC 14+ 不再隐式声明 isnan */

#define PB_TRAY_MSG (WM_APP + 1)
#define PB_TRAY_ID  1

/* 间隔档位唯一真源：托盘菜单已去掉这 4 项（P5 去重），设置页按这张表画 */
const double Pb_Intervals[PB_INTERVAL_N] = { 0.5, 1.0, 2.0, 5.0 };

/* tip 与菜单共用 Pb_IntervalLabel，杜绝两处各写格式串 */
void Pb_TipUpdate(PbApp *app)
{
    WCHAR label[24], tip[128];
    NOTIFYICONDATAW nid;

    if (!app) return;
    Pb_IntervalLabel(app->cfg.interval > 0.0 ? app->cfg.interval : 1.0, label, 24);
    swprintf(tip, 128,
             Pb_StateIsCustom() ? L"Vitals 灰度 · 刷新 %s" : L"Vitals · 刷新 %s",
             label);
    if (wcscmp(tip, app->nid.szTip) == 0) return;
    wcsncpy(app->nid.szTip, tip, 127);
    app->nid.szTip[127] = 0;
    if (!app->trayAdded) return;

    nid = app->nid;
    nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

BOOL Pb_TrayRegister(PbApp *app)
{
    NOTIFYICONDATAW *nid = &app->nid;
    HICON hIcon;

    if (!app->hwndMsg) return FALSE;

    ZeroMemory(nid, sizeof(*nid));
    nid->cbSize           = sizeof(*nid);
    nid->hWnd             = app->hwndMsg;
    nid->uID              = PB_TRAY_ID;
    nid->uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid->uCallbackMessage = PB_TRAY_MSG;

    hIcon = (HICON)LoadImageW(NULL, L"app.ico", IMAGE_ICON, 16, 16, LR_LOADFROMFILE);
    app->trayIconOwned = (hIcon != NULL);
    if (!hIcon) hIcon = LoadIconW(NULL, IDI_APPLICATION);   /* 系统共享，禁止 DestroyIcon */
    nid->hIcon = hIcon;
    nid->szTip[0] = 0;
    Pb_TipUpdate(app);      /* 此刻 trayAdded 仍为 FALSE，只填字符串不做 NIM_MODIFY */

    return Shell_NotifyIconW(NIM_ADD, nid) ? TRUE : FALSE;
}

void Pb_TrayUnregister(PbApp *app)
{
    if (!app->trayAdded) return;

    /* 本机实测 Shell_NotifyIconW(NIM_DELETE) 固定 7000ms RPC 超时。
       selftest 不等它：进程退出后 explorer 按 PID 自动回收托盘图标。
       正常退出路径 M6 改为 fire-and-forget 线程，避免退出 >2s。 */
    if (!app->selftest) {
        Shell_NotifyIconW(NIM_DELETE, &app->nid);
    }
    if (app->trayIconOwned && app->nid.hIcon) DestroyIcon(app->nid.hIcon);
    app->nid.hIcon = NULL;
    app->trayIconOwned = FALSE;
    app->trayAdded = FALSE;
}

void Pb_MenuShow(PbApp *app)
{
    HMENU menu = CreatePopupMenu();
    POINT pt;
    UINT cmd;

    if (!menu) return;
    AppendMenuW(menu, MF_STRING, 1, L"显示/隐藏网络详情");
    AppendMenuW(menu, MF_STRING, 5, L"显示/隐藏机器监视器");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    /* P5 去重：原来这里有 4 个刷新间隔档，与设置页同列表重复，
       且菜单每次要重排勾选态。间隔归设置页，菜单只留动作项。 */
    /* ETW 是动作项：不给 CHECKED（勾选语义与"停止"自相矛盾）。
       灰只留给 exe 缺失（点了确实没用）；失败档必须可点，且文案保留"需管理员"
       ——重试会再弹一次 UAC，丢掉这三个字就是一次点击惊喜。
       取消（用户自己的决定）不算失败：菜单回到"启用"，只有真失败才是"重试"。 */
    if (app->etwOn)
        AppendMenuW(menu, MF_STRING, 3, L"停止精确流量统计");
    else if (app->etwRequested)
        /* pending 的 8s 内确实不可并行（两个采集器共写同一组文件），
           文案自带"为什么点不动"，不违反"菜单只表达动作" */
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 3, L"正在启动精确流量统计\x2026");
    else if (app->etwReason == PB_ETW_R_EXE_MISSING)
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 3, L"精确流量统计不可用");
    else if (Pb_EtwFailed(app))
        AppendMenuW(menu, MF_STRING, 3, L"重试精确流量统计（需管理员）");
    else
        AppendMenuW(menu, MF_STRING, 3, L"启用精确流量统计（需管理员）");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    /* P3：只跳转，不代改规则。wf.msc 打开不需要提权，能看不能改。 */
    AppendMenuW(menu, MF_STRING, 7, L"Windows 防火墙规则\x2026（需管理员权限）");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    /* Win11 XAML 任务栏不合成跨进程嵌入子窗口：悬浮停靠是可见形态；
       嵌入项保留给 Win10 与愿意实验强制嵌入的用户，选择持久化到 bar_mode。 */
    AppendMenuW(menu, MF_STRING, 8,
                (app->attached && !app->floating)
                    ? L"切换为悬浮停靠（Win11 推荐）"
                    : L"切换为任务栏嵌入（实验）");
    AppendMenuW(menu, MF_STRING, 6, L"设置\x2026");
    AppendMenuW(menu, MF_STRING, 2, L"退出");

    GetCursorPos(&pt);
    if (app->hwndBar) SetForegroundWindow(app->hwndBar);
    cmd = (UINT)TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD,
                               pt.x, pt.y, 0, app->hwndBar, NULL);
    DestroyMenu(menu);
    if (cmd && app->hwndBar) PostMessageW(app->hwndBar, WM_COMMAND, cmd, 0);
}

/* 一次 UI 侧刷新：采样 + 重建可见面板 */
void Pb_TickRefresh(PbApp *app)
{
    BOOL etwChanged;

    Pb_BarFollow(app);              /* 托盘图标增减 / 折叠按钮出现时，条子跟着通知区左缘走 */
    Pb_NetSample(&app->net);
    app->sensorsValid = (Pb_SensorSample(&app->sensors) == 0);
    Pb_MachineWatch();              /* 采集器崩了在这里自愈 */
    Pb_TimeNow(app->netUpdated, 16);

    /* 卡片曲线：每个刷新周期一个点，单位与卡片一致（网速 B/s、负载 %、内存 %）。
       传感器无效时不推点——推 NaN 会把整条曲线画成断线，不如冻结上一帧好看。 */
    Pb_SparkPush(&app->spark[PB_SPK_DOWN], app->net.down);
    Pb_SparkPush(&app->spark[PB_SPK_UP],   app->net.up);
    if (app->sensorsValid) {
        if (!isnan(app->sensors.cpu_load)) Pb_SparkPush(&app->spark[PB_SPK_CPU], app->sensors.cpu_load);
        if (!isnan(app->sensors.gpu_load)) Pb_SparkPush(&app->spark[PB_SPK_GPU], app->sensors.gpu_load);
        if (!isnan(app->sensors.ram_load)) Pb_SparkPush(&app->spark[PB_SPK_RAM], app->sensors.ram_load);
    }

    /* ETW 只读文件：采集器死活由文件年龄判定，不靠进程句柄 */
    etwChanged = Pb_EtwPoll(app);

    /* 选中即冻结源数据：不刷新 conns，view 下标才指向同一进程（Python 冻结语义） */
    if (!app->panes[PB_KIND_NET].selCount &&
        !Pb_SelHas(app->panes[PB_KIND_NET].hwnd)) {
        Pb_ConnRows(&app->conns);
    }
    if (app->panes[PB_KIND_NET].visible) {
        if (!app->panes[PB_KIND_NET].selCount &&
            !Pb_SelHas(app->panes[PB_KIND_NET].hwnd)) {
            Pb_TableBuildView(app, &app->panes[PB_KIND_NET]);
            Pb_IconPrefetch(app, &app->panes[PB_KIND_NET]);
        }
        InvalidateRect(app->panes[PB_KIND_NET].hwnd, NULL, FALSE);
    }
    if (app->panes[PB_KIND_MACH].visible && !app->panes[PB_KIND_MACH].selCount &&
        !Pb_SelHas(app->panes[PB_KIND_MACH].hwnd)) {
        Pb_TableBuildView(app, &app->panes[PB_KIND_MACH]);
        Pb_IconPrefetch(app, &app->panes[PB_KIND_MACH]);
        InvalidateRect(app->panes[PB_KIND_MACH].hwnd, NULL, FALSE);
    }
    /* etw 状态翻转（运行中↔未启用）会改四列内容与状态行文字，必须整表重绘 */
    if (etwChanged) {
        if (app->panes[PB_KIND_NET].visible && !app->panes[PB_KIND_NET].selCount)
            Pb_TableBuildView(app, &app->panes[PB_KIND_NET]);
    }
    if (app->hwndBar) InvalidateRect(app->hwndBar, NULL, FALSE);
}

LRESULT CALLBACK Pb_MsgWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    PbApp *app = (PbApp *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
    case WM_TIMER:
        if (app) Pb_TickRefresh(app);
        return 0;

    case PB_WM_PROCDATA:
        if (app && !app->panes[PB_KIND_MACH].selCount &&
            !Pb_SelHas(app->panes[PB_KIND_MACH].hwnd)) {
            Pb_WorkerTake(app);
            Pb_TimeNow(app->procUpdated, 16);
            if (app->panes[PB_KIND_MACH].visible) {
                PbPane *p = &app->panes[PB_KIND_MACH];
                if (!p->selCount && !Pb_SelHas(p->hwnd)) Pb_TableBuildView(app, p);
                InvalidateRect(p->hwnd, NULL, FALSE);
            }
        }
        return 0;

    case PB_TRAY_MSG:
        if (app) {
            UINT ev = (UINT)LOWORD(lp);
            if (ev == WM_RBUTTONUP) Pb_MenuShow(app);
            else if (ev == WM_LBUTTONDBLCLK || ev == WM_LBUTTONUP)
                Pb_DetailToggle(app, PB_KIND_NET);
        }
        return 0;

    case WM_DESTROY:
        /* 全程序唯一会让"自己关掉"的路径。2026-12-08 出现过程序点完菜单自己消失，
           所以这里必须留名：谁销毁的、当时在哪一步。 */
        Pb_Trace(L"TRAY WM_DESTROY hwnd=%p -> PostQuitMessage", (void*)hwnd);
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void Pb_IntervalSet(PbApp *app, int i)
{
    if (!app || i < 0 || i >= PB_INTERVAL_N) return;
    app->cfg.interval = Pb_Intervals[i];
    Pb_CfgSave(&app->cfg);
    Pb_Trace(L"interval set=%.2f timer_ms=%lu", app->cfg.interval,
             (unsigned long)(app->cfg.interval * 1000.0));
    if (app->hwndMsg)
        SetTimer(app->hwndMsg, 1, (UINT)(app->cfg.interval * 1000.0), NULL);
    Pb_TipUpdate(app);      /* 改档后 tip 必须同步，否则要重启才更新 */
    if (app->panes[PB_KIND_NET].hwnd) InvalidateRect(app->panes[PB_KIND_NET].hwnd, NULL, TRUE);
    if (app->panes[PB_KIND_MACH].hwnd) InvalidateRect(app->panes[PB_KIND_MACH].hwnd, NULL, TRUE);
}
