/* 详情窗：创建（搜索框 + owner-draw 按钮）与绘制（标题/饰条/卡片/状态行/表格）
   视觉规格逐项取自 netspeed_lite.py :934-1064、:1258-1278、:1454-1540 */
#include "vitals.h"
#include <math.h>
#include <commctrl.h>

/* lpCreateParams 直接传 PbPane*（app->panes 成员，生命周期与 app 一致） */

/* ---------- 字体/画刷缓存 ---------- */
static HFONT Pb_MakeFont(int h, int weight, const WCHAR *face)
{
    return CreateFontW(h, 0, 0, 0, weight, 0, 0, 0,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

BOOL Pb_FontsCreate(PbApp *app, int dpi)
{
    int s = dpi ? dpi : 96;
    /* P1：字号档位也乘进字体高度。所以字号一改，文字与所有 Pb_S 尺寸同比例变化 */
    if (app && app->cfg.font_scale > 0) s = MulDiv(s, app->cfg.font_scale, 100);
    if (app->fonts[0]) return TRUE;   /* 已建：DPI 变更时先 Destroy */

    #define PB_FH(h) MulDiv((h), s, 96)
    app->fonts[PB_F_BAR]    = Pb_MakeFont(PB_FH(14), FW_BOLD,     L"Microsoft YaHei UI");
    app->fonts[PB_F_TITLE]  = Pb_MakeFont(PB_FH(15), FW_BOLD,     L"Microsoft YaHei UI");
    app->fonts[PB_F_NUM15]  = Pb_MakeFont(PB_FH(15), FW_BOLD,     L"Consolas");
    app->fonts[PB_F_NOTE]   = Pb_MakeFont(PB_FH(12), FW_NORMAL,   L"Microsoft YaHei UI");
    app->fonts[PB_F_TINY]   = Pb_MakeFont(PB_FH(10), FW_NORMAL,   L"Microsoft YaHei UI");
    app->fonts[PB_F_THEAD]  = Pb_MakeFont(PB_FH(9),  FW_SEMIBOLD, L"Microsoft YaHei UI");
    app->fonts[PB_F_EMPTY]  = Pb_MakeFont(PB_FH(14), FW_NORMAL,   L"Microsoft YaHei UI");
    app->fonts[PB_F_ROW]    = Pb_MakeFont(PB_FH(13), FW_NORMAL,   L"Microsoft YaHei UI");
    app->fonts[PB_F_TABLE]  = Pb_MakeFont(PB_FH(13), FW_NORMAL,   L"Consolas");
    app->fonts[PB_F_SEARCH] = Pb_MakeFont(PB_FH(13), FW_NORMAL,   L"Microsoft YaHei UI");
    #undef PB_FH

    app->brushes[PB_BR_BG]     = CreateSolidBrush(Pb_Color(1));
    app->brushes[PB_BR_CARD]   = CreateSolidBrush(Pb_Color(2));
    app->brushes[PB_BR_CARD2]  = CreateSolidBrush(Pb_Color(11));
    app->brushes[PB_BR_STROKE] = CreateSolidBrush(Pb_Color(3));
    app->brushes[PB_BR_GROUP]  = CreateSolidBrush(Pb_Color(12));
    app->brushes[PB_BR_SEL]    = CreateSolidBrush(Pb_Color(15));
    app->brushes[PB_BR_ACCENT] = CreateSolidBrush(Pb_Color(6));
    app->brushes[PB_BR_GREEN]  = CreateSolidBrush(Pb_Color(7));
    app->brushes[PB_BR_ORANGE] = CreateSolidBrush(Pb_Color(8));
    app->brushes[PB_BR_BLUE]   = CreateSolidBrush(Pb_Color(9));
    app->brushes[PB_BR_PURPLE] = CreateSolidBrush(Pb_Color(10));
    app->brushes[PB_BR_TEXT]   = CreateSolidBrush(Pb_Color(4));

    app->pens[0] = CreatePen(PS_SOLID, 1, Pb_Color(3));
    app->pens[1] = CreatePen(PS_SOLID, 1, Pb_Color(4));
    app->pens[2] = (HPEN)GetStockObject(NULL_PEN);
    return app->fonts[PB_F_BAR] != NULL;
}

void Pb_FontsDestroy(PbApp *app)
{
    int i;
    for (i = 0; i < PB_F_COUNT; ++i) { if (app->fonts[i]) DeleteObject(app->fonts[i]); app->fonts[i] = NULL; }
    for (i = 0; i < PB_BR_COUNT; ++i) {
        if (app->brushes[i]) DeleteObject(app->brushes[i]);
        app->brushes[i] = NULL;
    }
    for (i = 0; i < 2; ++i) { if (app->pens[i]) DeleteObject(app->pens[i]); app->pens[i] = NULL; }
    app->pens[2] = NULL;
}

/* ---------- 类注册 ---------- */
ATOM Pb_DetailRegister(HINSTANCE hInst)
{
    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc   = Pb_DetailWndProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = PB_CLASS_DETAIL;
    wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;          /* 全部自绘，禁系统刷底 */
    return RegisterClassExW(&wc);
}

/* ---------- 子控件 ---------- */
static void Pb_MakeControls(PbApp *app, PbPane *pane)
{
    static const WCHAR *netSort[7]  = { L"\x2193实时", L"\x2191实时", L"\x2193总量", L"\x2191总量", L"连接", L"进程", L"PID" };
    static const WCHAR *machSort[7] = { L"内存", L"占比", L"CPU%", L"磁盘读", L"磁盘写", L"进程", L"PID" };
    static const WCHAR *filters[3]  = { L"全部", L"活跃", L"未识别" };
    const WCHAR **labels = (pane->kind == PB_KIND_NET) ? netSort : machSort;
    int rowY = Pb_S(app, pane->kind == PB_KIND_NET ? PB_ROW_NET : PB_ROW_MACH);
    int i;

    pane->hSearch = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"Edit", L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
        Pb_S(app, 20), rowY, Pb_S(app, 336), Pb_S(app, 26),
        pane->hwnd, (HMENU)(INT_PTR)PB_ID_SEARCH, app->hInst, NULL);
    if (pane->hSearch) {
        HMODULE ux = LoadLibraryW(L"uxtheme.dll");
        if (ux) {
            HRESULT (WINAPI *swt)(HWND, LPCWSTR, LPCWSTR) =
                (HRESULT (WINAPI *)(HWND, LPCWSTR, LPCWSTR))GetProcAddress(ux, "SetWindowTheme");
            if (swt) swt(pane->hSearch, L"", L"");
            FreeLibrary(ux);
        }
        SendMessageW(pane->hSearch, EM_SETCUEBANNER, 1,
                     (LPARAM)(pane->kind == PB_KIND_NET ? L"搜索进程名 / PID / IP" : L"搜索进程名 / PID"));
        SendMessageW(pane->hSearch, WM_SETFONT, (WPARAM)app->fonts[PB_F_SEARCH], TRUE);
    }

    pane->nSort = 7;
    for (i = 0; i < pane->nSort; ++i) {
        pane->sortBtn[i] = CreateWindowExW(
            0, L"Button", labels[i], WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            Pb_S(app, PB_SORT_X) + i * Pb_S(app, PB_SORT_W + PB_SORT_GAP), rowY,
            Pb_S(app, PB_SORT_W), Pb_S(app, PB_SORT_H),
            pane->hwnd, (HMENU)(INT_PTR)(PB_ID_SORT_BASE + i), app->hInst, NULL);
        if (pane->sortBtn[i]) Pb_AttachButtonProc(app, pane->sortBtn[i]);
    }
    /* 筛选只对网络窗有意义（机器表里的进程都是活的） */
    pane->nFilter = (pane->kind == PB_KIND_NET) ? 3 : 0;
    for (i = 0; i < pane->nFilter; ++i) {
        pane->filterBtn[i] = CreateWindowExW(
            0, L"Button", filters[i], WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
            Pb_S(app, PB_FILTER_X) + i * Pb_S(app, PB_FILTER_W + PB_SORT_GAP), rowY,
            Pb_S(app, PB_FILTER_W), Pb_S(app, PB_SORT_H),
            pane->hwnd, (HMENU)(INT_PTR)(PB_ID_FILTER_BASE + i), app->hInst, NULL);
        if (pane->filterBtn[i]) Pb_AttachButtonProc(app, pane->filterBtn[i]);
    }
    Pb_DetailLayout(app, pane);   /* 唯一几何真源：创建期也用同一份公式 */
}

/* 子控件重排：字号档位或 DPI 变化后调用。坐标公式与上面创建期一致，
   但真源在这里——创建后立刻调一次，改档时再调一次，两处不会各写一套。 */
void Pb_DetailLayout(PbApp *app, PbPane *pane)
{
    int rowY = Pb_S(app, pane->kind == PB_KIND_NET ? PB_ROW_NET : PB_ROW_MACH);
    int i;

    if (pane->hSearch) {
        SetWindowPos(pane->hSearch, NULL, Pb_S(app, 20), rowY,
                     Pb_S(app, 336), Pb_S(app, 26), SWP_NOZORDER);
        SendMessageW(pane->hSearch, WM_SETFONT, (WPARAM)app->fonts[PB_F_SEARCH], TRUE);
    }
    for (i = 0; i < pane->nSort; ++i) {
        if (!pane->sortBtn[i]) continue;
        SetWindowPos(pane->sortBtn[i], NULL,
                     Pb_S(app, PB_SORT_X) + i * Pb_S(app, PB_SORT_W + PB_SORT_GAP), rowY,
                     Pb_S(app, PB_SORT_W), Pb_S(app, PB_SORT_H), SWP_NOZORDER);
    }
    for (i = 0; i < pane->nFilter; ++i) {
        if (!pane->filterBtn[i]) continue;
        SetWindowPos(pane->filterBtn[i], NULL,
                     Pb_S(app, PB_FILTER_X) + i * Pb_S(app, PB_FILTER_W + PB_SORT_GAP), rowY,
                     Pb_S(app, PB_FILTER_W), Pb_S(app, PB_SORT_H), SWP_NOZORDER);
    }
    pane->charW = 0;   /* 字符宽缓存按字号算的，必须失效 */
}

HWND Pb_DetailCreate(PbApp *app, BOOL machine)
{
    int kind = machine ? PB_KIND_MACH : PB_KIND_NET;
    PbPane *pane = &app->panes[kind];
    WCHAR title[64];
    HWND h;

    pane->app  = app;
    pane->kind = kind;
    pane->dpi  = app->dpi ? app->dpi : 96;
    /* net 默认按「连接」降序：本机 ETW 零事件时实时/总量四列全 0，
       按 ↓实时 排序会退化成进程枚举源序（问号/具名混排，看着像"乱"）。
       连接数来自 GetExtendedTcpTable、与 ETW 无关，始终有值且反映活跃度。
       mach 仍默认内存。用户点表头可随时切回 ↓实时。 */
    pane->sortKey = (kind == PB_KIND_NET) ? 4 : 0;   /* net=连接 / mach=内存 */
    pane->sortDesc = 1;
    pane->filterMode = 0;
    pane->hoverRow = -1;
    pane->hoverBtn = -1;

    wcscpy(title, machine ? L"Vitals \x00B7 机器监视器" : L"Vitals \x00B7 网络监视器");

    /* 外框 = 设计宽度 + 竖滚动条宽度：WS_VSCROLL 会吃掉 17px 客户区宽度，
       否则 20+1040=1060 的表格/按钮右端会被裁（Python 基线同缺陷） */
    h = CreateWindowExW(
        0, PB_CLASS_DETAIL, title, WS_OVERLAPPEDWINDOW | WS_VSCROLL,
        Pb_S(app, machine ? 240 : 180), Pb_S(app, machine ? 190 : 140),
        Pb_S(app, PB_DETAIL_W) + GetSystemMetrics(SM_CXVSCROLL), Pb_S(app, PB_DETAIL_H),
        NULL, NULL, app->hInst, pane);
    if (!h) return NULL;
    pane->hwnd = h;
    Pb_MakeControls(app, pane);
    Pb_TableBuildView(app, pane);
    ShowWindow(h, SW_HIDE);
    return h;
}

/* ---------- 卡片 ---------- */
static void Pb_Text(HDC hdc, PbApp *app, int x, int y, const WCHAR *s, COLORREF c, int font)
{
    SetTextColor(hdc, c);
    SelectObject(hdc, app->fonts[font]);
    Pb_SelText(hdc, x, y, s, (int)wcslen(s));
}

/* 右对齐：状态行五态宽度不等（83~103px），左锚会让右边缘在切态那两帧横跳 */
static void Pb_TextRight(HDC hdc, PbApp *app, int xRight, int y, const WCHAR *s,
                         COLORREF c, int font)
{
    SIZE sz;
    HFONT old = (HFONT)SelectObject(hdc, app->fonts[font]);
    GetTextExtentPoint32W(hdc, s, (int)wcslen(s), &sz);
    SelectObject(hdc, old);
    Pb_Text(hdc, app, xRight - sz.cx, y, s, c, font);
}

/* 四格按客户区实际宽度等分，不再用固定 PB_CARD_STEP。
   固定步长在放大字号/高 DPI 时会把第 3、4 格推出窗口（2026-12-08 实测：
   窗口 800px、缩放因子 1.36，四格需 1431px，第 3 格只剩 70px 可见）。 */
/* ---------- 卡片迷你曲线（最近 60 秒） ----------
   只做一件事：让「现在多少」和「刚才什么趋势」出现在同一个视觉单元里。
   历史上没有存盘，程序一关就清空——它不是统计，是给眼睛看的形状。 */
void Pb_SparkPush(PbSpark *s, double v)
{
    int i;
    s->v[s->head] = (float)(v > 0.0 ? v : 0.0);
    s->head = (s->head + 1) % PB_SPARK_N;
    if (s->n < PB_SPARK_N) ++s->n;
    s->max = 0.0f;
    for (i = 0; i < s->n; ++i)
        if (s->v[i] > s->max) s->max = s->v[i];
}

static COLORREF Pb_SparkColor(int idx)
{
    switch (idx) {
    case PB_SPK_DOWN: return Pb_Color(7);
    case PB_SPK_UP:   return Pb_Color(8);
    case PB_SPK_CPU:  return Pb_Color(9);
    case PB_SPK_GPU:  return Pb_Color(10);
    default:          return Pb_Color(6);
    }
}

/* 归一用窗口最大值，但设一个下限，否则闲置时 3 B/s 的抖动会被拉满整卡，
   看着像在跑满带宽。下限取 64 KB/s（网速）与 5%（负载）之外的通用做法：
   由调用方把「无意义的小值」先归零，这里只负责不许 0 除。 */
static void Pb_PaintSpark(PbApp *app, HDC hdc, int x, int y, int w, int h, int idx)
{
    const PbSpark *s;
    HPEN pen, old;
    POINT pt[PB_SPARK_N];
    float top;
    int i, n;

    if (idx < 0 || idx >= PB_SPK_COUNT || w < Pb_S(app, 12) || h < Pb_S(app, 6)) return;
    s = &app->spark[idx];
    if (s->n < 2) return;                 /* 一个点画不出趋势，宁可不画 */
    top = s->max;
    if (top < 1e-6f) return;              /* 全程为 0：留空比画一条贴着底边的线干净 */
    n = s->n;
    for (i = 0; i < n; ++i) {
        int slot = (s->head - n + i + PB_SPARK_N * 2) % PB_SPARK_N;
        pt[i].x = x + (i * (w - 1)) / (n - 1);
        pt[i].y = y + h - 1 - (int)((s->v[slot] / top) * (float)(h - 1));
        if (pt[i].y < y) pt[i].y = y;
        if (pt[i].y > y + h - 1) pt[i].y = y + h - 1;
    }
    pen = CreatePen(PS_SOLID, Pb_S(app, 1) > 1 ? Pb_S(app, 1) : 1, Pb_SparkColor(idx));
    old = (HPEN)SelectObject(hdc, pen);
    Polyline(hdc, pt, n);
    SelectObject(hdc, old);
    DeleteObject(pen);
}

static void Pb_PaintCards(PbApp *app, HWND hwnd, HDC hdc, int top, const WCHAR *labels[4],
                          const WCHAR *values[4], COLORREF colors[4], const int bars[4],
                          const int sparkIdx[4])
{
    RECT cr;
    int i, margin, gap, w;

    if (!GetClientRect(hwnd, &cr)) SetRect(&cr, 0, 0, Pb_S(app, 800), Pb_S(app, 600));
    margin = Pb_S(app, 20);
    gap    = Pb_S(app, 16);
    w      = (cr.right - cr.left - margin * 2 - gap * 3) / 4;
    /* 再窄也不能小于 150：低于这个宽度标签和数值会叠在一起，
       宁可让第 4 格被窗口裁掉，也不要糊成一团字。 */
    if (w < Pb_S(app, 110)) w = Pb_S(app, 110);

    for (i = 0; i < 4; ++i) {
        int x = margin + i * (w + gap);
        int h = Pb_S(app, PB_CARD_H);
        int t = Pb_S(app, top);
        RECT rr;
        SIZE sz;
        int tx;
        HPEN op = (HPEN)SelectObject(hdc, app->pens[2]);
        HBRUSH ob = (HBRUSH)SelectObject(hdc, app->brushes[PB_BR_CARD]);
        RoundRect(hdc, x, t, x + w, t + h, Pb_S(app, 8), Pb_S(app, 8));
        SelectObject(hdc, op);
        SelectObject(hdc, ob);
        SetRect(&rr, x, t, x + w, t + Pb_S(app, 2));
        FillRect(hdc, &rr, app->brushes[bars[i]]);

        Pb_Text(hdc, app, x + Pb_S(app, 12), t + Pb_S(app, 7), labels[i], Pb_Color(5), PB_F_NOTE);
        SelectObject(hdc, app->fonts[PB_F_NUM15]);
        SetTextColor(hdc, colors[i]);
        GetTextExtentPoint32W(hdc, values[i], (int)wcslen(values[i]), &sz);
        tx = x + w - Pb_S(app, 12) - sz.cx;
        /* 数值比卡片还宽时贴左边画，不许伸到隔壁卡上 */
        if (tx < x + Pb_S(app, 8)) tx = x + Pb_S(app, 8);
        Pb_SelText(hdc, tx, t + Pb_S(app, 21), values[i], (int)wcslen(values[i]));
        /* 底部让给曲线：原来的 11px 灰注解（"每秒刷新""立即采样"）已删——
           那种字既看不清、也不承担任何判断。 */
        Pb_PaintSpark(app, hdc, x + Pb_S(app, 12), t + Pb_S(app, 43),
                      w - Pb_S(app, 24), Pb_S(app, 14), sparkIdx[i]);
    }
}

/* 指标带：一条通栏细条，放"扫一眼就够"的 4 个数字。
   这些数原本是机器窗第二排 4 张等大卡（64px 高、每张只放一个数），
   压成 26px 一条，把纵向空间还给表格（可视行数 15 → 21）。 */
static void Pb_PaintStrip(PbApp *app, HDC hdc, int kind)
{
    WCHAR lab[5][24], val[5][48], tmp[48];
    int n = 0, i, margin, seg, x, y, w;
    HPEN op;
    HBRUSH ob;

    margin = Pb_S(app, 20);
    w      = Pb_S(app, PB_TABLE_W);
    y      = Pb_S(app, PB_STRIP_Y);

    if (kind == PB_KIND_NET) {
        int pids = 0, j;
        for (j = 0; j < app->conns.n; ++j) {
            int k, seen = 0;
            for (k = 0; k < j; ++k)
                if (app->conns.rows[k].pid == app->conns.rows[j].pid) { seen = 1; break; }
            if (!seen) ++pids;
        }
        wcscpy(lab[n], L"连接");   swprintf(val[n++], 48, L"%d", app->conns.n);
        wcscpy(lab[n], L"进程");   swprintf(val[n++], 48, L"%d", pids);
        wcscpy(lab[n], L"统计源");
        wcscpy(val[n++], app->etwOn ? L"每进程精确" : L"仅网卡总量");
        wcscpy(lab[n], L"刷新");
        swprintf(val[n++], 48, L"%.1f s", app->cfg.interval);
    } else {
        double sumR = 0.0, sumW = 0.0;
        WCHAR r1[40], w1[40];
        int j, hasIo = 0;
        for (j = 0; j < app->procUi.n; ++j) {
            PbProcRow *r = &app->procUi.rows[j];
            if (!r->ioOK) continue;
            sumR += r->rateR; sumW += r->rateW;
            hasIo = 1;
        }
        wcscpy(lab[n], L"进程");   swprintf(val[n++], 48, L"%d", app->procUi.n);
        wcscpy(lab[n], L"内存合计");
        Pb_FmtBytesC(app->procUi.totalWs, tmp, 48);
        if (!isnan(app->sensors.ram_load) && app->sensors.ram_load > 0.0)
            swprintf(val[n++], 48, L"%s \x00B7 %.0f%%", tmp, app->sensors.ram_load);
        else
            wcsncpy(val[n++], tmp, 47);
        {
            WCHAR pw1[24], pw2[24];
            Pb_FmtPow(app->sensors.cpu_power, pw1, 24);
            Pb_FmtPow(app->sensors.gpu_power, pw2, 24);
            wcscpy(lab[n], L"功率 CPU / GPU");
            swprintf(val[n++], 48, L"%s / %s", pw1, pw2);
        }
        wcscpy(lab[n], L"磁盘 读 / 写");
        if (hasIo) {
            Pb_FormatSpeedFull(sumR, r1, 40);
            Pb_FormatSpeedFull(sumW, w1, 40);
            swprintf(val[n++], 48, L"%s / %s", r1, w1);
        } else wcscpy(val[n++], L"—");
    }

    op = (HPEN)SelectObject(hdc, app->pens[2]);
    ob = (HBRUSH)SelectObject(hdc, app->brushes[PB_BR_CARD]);
    RoundRect(hdc, margin, y, margin + w, y + Pb_S(app, PB_STRIP_H), Pb_S(app, 6), Pb_S(app, 6));
    SelectObject(hdc, op);
    SelectObject(hdc, ob);

    seg = w / (n > 0 ? n : 1);
    SelectObject(hdc, app->fonts[PB_F_NOTE]);
    for (i = 0; i < n; ++i) {
        SIZE sz;
        x = margin + i * seg + Pb_S(app, 12);
        SetTextColor(hdc, Pb_Color(5));
        TextOutW(hdc, x, y + Pb_S(app, 6), lab[i], (int)wcslen(lab[i]));
        GetTextExtentPoint32W(hdc, lab[i], (int)wcslen(lab[i]), &sz);
        SetTextColor(hdc, Pb_Color(4));
        TextOutW(hdc, x + sz.cx + Pb_S(app, 6), y + Pb_S(app, 6),
                 val[i], (int)wcslen(val[i]));
    }
}

/* 网络数值的唯一取数入口：任务栏（bar.c）与网络详情四格共用这一个函数。
   2026-12-09 用户报「任务栏 860 B/s、卡片 407 B/s」——两处都写着总量，一个取
   网卡 GetIfTable2、一个取进程行求和（仅 TCP 不含回环），永远不可能相等。
   现在 idx 0/1 固定取 app->net.down/up 且两边都调本函数，结构上无法再分叉；
   进程归因退到 idx 2，标签明写「进程归因」，与 0/1 的差额即未归因部分。 */
void Pb_NetCardValue(const PbApp *app, int idx, WCHAR *buf, int cch)
{
    WCHAR a[40], b[40];
    double sumD = 0.0, sumU = 0.0, totD = 0.0, totU = 0.0;
    int i;

    for (i = 0; i < app->etw.n; ++i) {
        sumD += app->etw.rows[i].rateDown;
        sumU += app->etw.rows[i].rateUp;
        totD += app->etw.rows[i].down;
        totU += app->etw.rows[i].up;
    }
    switch (idx) {
    case 0:  Pb_FormatSpeedBar(app->net.down, buf, cch); break;
    case 1:  Pb_FormatSpeedBar(app->net.up,   buf, cch); break;
    case 2:
        if (app->etwOn && app->etw.n > 0) {
            Pb_FormatSpeedBar(sumD, a, 40);
            Pb_FormatSpeedBar(sumU, b, 40);
            swprintf(buf, cch, L"%s / %s", a, b);
        } else {
            /* 没开进程统计就明说没有，不拿网卡数顶上冒充分项 */
            wcscpy(buf, L"—");
        }
        break;
    default:
        if (app->etwOn && app->etw.n > 0) {
            Pb_FmtBytesC(totD, a, 40);
            Pb_FmtBytesC(totU, b, 40);
        } else {
            Pb_FmtBytesC(app->net.totalDown, a, 40);
            Pb_FmtBytesC(app->net.totalUp, b, 40);
        }
        swprintf(buf, cch, L"%s / %s", a, b);
        break;
    }
}

static void Pb_PaintNetCards(PbApp *app, PbPane *pane, HDC hdc)
{
    WCHAR labels[4][32], values[4][96];
    const WCHAR *lp[4], *vp[4];
    COLORREF colors[4];
    int bars[4] = { 0, 1, 2, 3 }, spark[4];
    int i;

    /* 四格口径固定，不随开关变文案——文案一变比数字对不上更让人怀疑数据。
       1/2 = 网卡实时下载 / 上传，与任务栏同一取数函数（Pb_NetCardValue 0/1），
             同源同格式，字符级必然一致；不再拿进程合计冒充总量。
       3   = 进程归因 D / U（下表逐行相加，仅 TCP 不含回环 UDP）
       4   = 累计（进程统计开启时取行累计之和，否则取网卡累计） */
    wcscpy(labels[0], L"网卡下载 \x00B7 实时");
    wcscpy(labels[1], L"网卡上传 \x00B7 实时");
    wcscpy(labels[2], L"进程归因 D / U");
    if (app->etwOn) wcscpy(labels[3], L"累计 D / U \x00B7 自授权");
    else            wcscpy(labels[3], L"累计 D / U \x00B7 本次运行");

    for (i = 0; i < 4; ++i) Pb_NetCardValue(app, i, values[i], 96);

    for (i = 0; i < 4; ++i) {
        lp[i] = labels[i];
        vp[i] = values[i];
        colors[i] = Pb_Color(4);
    }
    /* 只有卡 0/1 有"每秒"序列可画；归因与累计是另一套口径，画曲线会误导 */
    spark[0] = PB_SPK_DOWN; spark[1] = PB_SPK_UP; spark[2] = -1; spark[3] = -1;
    Pb_PaintCards(app, pane->hwnd, hdc, PB_CARD_TOP1, lp, vp, colors, bars, spark);
    Pb_PaintStrip(app, hdc, PB_KIND_NET);
    (void)pane;
}

/* 机器窗四张主卡：每张一个指标 + 自己的 60 秒曲线。
   原先 8 张等大卡（CPU 温/功率、GPU 温/功率、负载、内存 + 进程数/内存合计/磁盘读/写）
   一屏只有 8 个数字、每张卡一半是空白；现在 4 张卡承担"曲线 + 当前值"，
   剩下的汇总数字压进下面那条指标带。 */
static void Pb_PaintMachCards(PbApp *app, PbPane *pane, HDC hdc)
{
    PbSensors *s = &app->sensors;
    WCHAR labels[4][32], values[4][96];
    const WCHAR *lp[4], *vp[4];
    COLORREF colors[4];
    int bars[4] = { 0, 1, 2, 3 }, spark[4];
    WCHAR a[40], b[40], t1[24], t2[24];
    double cpuL = NAN, gpuL = NAN, ramUsed = NAN, ramLoad = NAN, tmax = NAN;
    int i;

    if (app->sensorsValid) {
        cpuL = s->cpu_load; gpuL = s->gpu_load;
        ramUsed = s->ram_used; ramLoad = s->ram_load;
        Pb_FmtLoad(cpuL, a, 40);
        Pb_FmtLoad(gpuL, b, 40);
        Pb_FmtTemp(s->cpu_temp, t1, 24);
        Pb_FmtTemp(s->gpu_temp, t2, 24);
        if (!isnan(s->cpu_temp) && !isnan(s->gpu_temp))
            tmax = (s->cpu_temp > s->gpu_temp) ? s->cpu_temp : s->gpu_temp;
        else if (!isnan(s->cpu_temp)) tmax = s->cpu_temp;
        else if (!isnan(s->gpu_temp)) tmax = s->gpu_temp;
    } else {
        wcscpy(a, L"—"); wcscpy(b, L"—");
        wcscpy(t1, L"—"); wcscpy(t2, L"—");
    }

    wcscpy(labels[0], L"CPU 负载");
    wcscpy(values[0], a);
    colors[0] = Pb_Color(4);
    wcscpy(labels[1], L"GPU 负载");
    wcscpy(values[1], b);
    colors[1] = Pb_Color(4);
    wcscpy(labels[2], L"内存 已用 / 总");
    if (isnan(ramUsed)) wcscpy(values[2], L"—");
    else if (!isnan(ramLoad) && ramLoad > 0.0)
        swprintf(values[2], 96, L"%.1f / %.1f GB", ramUsed, ramUsed / (ramLoad / 100.0));
    else swprintf(values[2], 96, L"%.1f GB", ramUsed);
    colors[2] = Pb_Color(4);
    /* 温度是唯一按阈值变色的卡：取 CPU/GPU 里更高的那个决定颜色 */
    wcscpy(labels[3], L"温度 CPU / GPU");
    swprintf(values[3], 96, L"%s / %s", t1, t2);
    colors[3] = Pb_TempColor4(tmax, app->cfg.temp_warm, app->cfg.temp_hot,
                              app->cfg.temp_crit);

    for (i = 0; i < 4; ++i) { lp[i] = labels[i]; vp[i] = values[i]; }
    spark[0] = PB_SPK_CPU; spark[1] = PB_SPK_GPU; spark[2] = PB_SPK_RAM; spark[3] = -1;
    Pb_PaintCards(app, pane->hwnd, hdc, PB_CARD_TOP1, lp, vp, colors, bars, spark);
    Pb_PaintStrip(app, hdc, PB_KIND_MACH);
    (void)pane;
}

/* ---------- 状态行 ---------- */
static void Pb_PaintStatus(PbApp *app, PbPane *pane, HDC hdc, int clientW)
{
    RECT rr;
    WCHAR left[192], right[96];
    SIZE sz;
    ULONGLONG age;

    SetRect(&rr, Pb_S(app, 20), Pb_S(app, PB_STATUS_Y),
            Pb_S(app, 20) + Pb_S(app, PB_TABLE_W), Pb_S(app, PB_STATUS_Y) + 1);
    FillRect(hdc, &rr, app->brushes[PB_BR_STROKE]);

    age = GetTickCount64() - app->copyMsgTick;
    if (app->copyMsg[0] && age < 2000) {
        wcscpy(left, app->copyMsg);
        Pb_Text(hdc, app, Pb_S(app, 20), Pb_S(app, PB_STATUS_TY), left, Pb_Color(8), PB_F_NOTE);
    } else {
        if (app->copyMsg[0] && age >= 2000) app->copyMsg[0] = 0;
        if (pane->selCount) {
            swprintf(left, 192, L"已暂停刷新 \x00B7 选中 %d 行", pane->selCount);
            Pb_Text(hdc, app, Pb_S(app, 20), Pb_S(app, PB_STATUS_TY), left, Pb_Color(8), PB_F_NOTE);
        } else if (pane->sampling) {
            Pb_Text(hdc, app, Pb_S(app, 20), Pb_S(app, PB_STATUS_TY),
                    L"正在采集系统数据\x2026", Pb_Color(8), PB_F_NOTE);
        } else {
            Pb_Text(hdc, app, Pb_S(app, 20), Pb_S(app, PB_STATUS_TY), pane->statusLeft,
                    Pb_Color(5), PB_F_NOTE);
        }
    }

    swprintf(right, 96, L"更新于 %s \x00B7 刷新 %gs",
             pane->kind == PB_KIND_NET ? app->netUpdated : app->procUpdated,
             app->cfg.interval > 0.0 ? app->cfg.interval : 1.0);
    SelectObject(hdc, app->fonts[PB_F_NOTE]);
    GetTextExtentPoint32W(hdc, right, (int)wcslen(right), &sz);
    {
        int xRight = Pb_S(app, 20) + Pb_S(app, PB_TABLE_W);
        /* 客户区可能比 1060 窄（滚动条吃掉宽度）：右端不越过 clientW-4 */
        if (xRight > clientW - Pb_S(app, 4)) xRight = clientW - Pb_S(app, 4);
        SetTextColor(hdc, Pb_Color(5));
        Pb_SelText(hdc, xRight - sz.cx, Pb_S(app, PB_STATUS_TY), right, (int)wcslen(right));
    }
}

/* ---------- 主绘制 ---------- */
void Pb_DetailPaint(HWND hwnd, PbApp *app, PbPane *pane, HDC hdc)
{
    RECT rc;
    HBRUSH ob;
    int clientW;

    Pb_SelBegin(hwnd);   /* 字符选中：本帧 run 表从这里开始 */
    GetClientRect(hwnd, &rc);
    clientW = rc.right - rc.left;
    ob = (HBRUSH)SelectObject(hdc, app->brushes[PB_BR_BG]);
    FillRect(hdc, &rc, app->brushes[PB_BR_BG]);
    SelectObject(hdc, ob);
    SetBkMode(hdc, TRANSPARENT);

    Pb_Text(hdc, app, Pb_S(app, 20), Pb_S(app, 16),
            pane->kind == PB_KIND_NET ? L"Vitals \x00B7 网络监视器"
                                      : L"Vitals \x00B7 机器监视器",
            Pb_Color(4), PB_F_TITLE);

    /* accent 40x3：青 #4FC8E8 -> 紫 #7A6CF0（565 顶点色），失败退实心 */
    {
        TRIVERTEX v[2];
        GRADIENT_RECT mesh;
        int x = Pb_S(app, 20), y = Pb_S(app, 36);
        ZeroMemory(v, sizeof(v));
        v[0].x = x;            v[0].y = y;
        v[0].Red = 0x4800; v[0].Green = 0x0640; v[0].Blue = 0x001D;
        v[1].x = x + Pb_S(app, 40); v[1].y = y + Pb_S(app, 3);
        v[1].Red = 0x7800; v[1].Green = 0x0360; v[1].Blue = 0x001E;
        mesh.UpperLeft = 0; mesh.LowerRight = 1;
        if (GradientFill(hdc, v, 2, &mesh, 1, GRADIENT_FILL_RECT_H)) {
            InterlockedIncrement(&app->gradientOk);
        } else {
            RECT rr;
            InterlockedIncrement(&app->gradientFail);
            SetRect(&rr, x, y, x + Pb_S(app, 40), y + Pb_S(app, 3));
            FillRect(hdc, &rr, app->brushes[PB_BR_ACCENT]);
        }
    }

    /* 右上角状态文字：ETW 五态的唯一主锚点（托盘菜单只承担动作）。
       3 稳态（未启用/运行中/不可用）+ 3 瞬态（已授权等待/已取消/启动失败）。
       失败分两段：0~4s 橙底告警句（含错误码），4s 后转常驻灰句，
       保证 interval=5s 时也不会整段错过。取消不闪橙：用户拒绝不是错误。 */
    {
        const WCHAR *txt;
        COLORREF col = Pb_Color(5);
        BOOL warn = FALSE;
        if (pane->kind != PB_KIND_NET) {
            if (!app->sensorsValid)
                txt = L"机器传感器未启用";
            else if (isnan(app->sensors.cpu_temp) && isnan(app->sensors.gpu_temp))
                txt = L"负载为本地采样 \x00B7 未开启温度采集（设置里开启）";
            else if (!app->sensors.admin)
                txt = L"温度采集中 \x00B7 功率/显存（需管理员权限）";
            else
                txt = L"机器采集器运行中 \x00B7 已提权";
        } else if (app->etwJustOn) {
            txt = L"ETW 精确统计已启用 \x00B7 累计从 0 起算";   /* 只亮一帧的回执 */
        } else if (app->etwOn && app->etw.err[0] == 0 && app->etw.srcEstats) {
            /* 采集器已判定 ETW 零事件，降级到 GetPerTcpConnectionEStats 取每连接字节。
               如实标注"仅 TCP"：这台机器 UDP/TCPv6 这条路拿不到，不能让用户以为全覆盖。 */
            txt = L"TCP 连接级统计 \x00B7 精确流量（不含 UDP）";
        } else if (app->etwOn && app->etw.srcEstats && app->etw.err[0]) {
            /* 降级到 ESTATS 后连 SetPerTcpConnectionEStats 都失败（实测无提权会返回 5，
               且此时 Get 会吐 27PB 垃圾值）。必须如实说"开不了"，不能装作在统计。 */
            txt = L"精确统计不可用 \x00B7 需管理员权限";
            warn = TRUE;
        } else if (app->etwOn) {
            /* "运行中"必须附带"确实收到了事件"。2026-12-08 真机实测：会话建得起、
               启用被接受，但 Kernel-Network 全程零事件（实时/文件/两种启用参数全零），
               同一秒另一提供者能实时收 633 条 → 回调链路是好的，是这台机器不发这个事件。
               这种状态说"运行中"就是撒谎。
               2026-12-08 二次修正：原判据要等 8s 宽限期才改口，但用户重新启用后
               立刻截图仍看到"运行中"（宽限期内），以为有数据。dbg[6]=0 是确定性证据，
               采集器日志也写了 NO_EVENTS，无需再等——只要拿到一帧且 calls=0 就如实说。 */
            if (app->etw.calls <= 0 && app->etwOnTick)
                txt = L"ETW 已启用 \x00B7 本机未返回事件";
            else
                txt = L"ETW 精确统计：运行中";
        } else if (app->etwMsg[0] &&
                   (GetTickCount64() - app->etwMsgTick) < PB_ETW_WARN_MS) {
            txt = app->etwMsg;
            warn = TRUE;
        } else if (app->etwRequested) {
            txt = L"ETW 已授权 \x00B7 等待采集器";   /* 写了 UAC 但首帧还没落盘 */
        } else if (app->etwMsg2[0]) {
            txt = app->etwMsg2;                     /* 常驻，不回退成"托盘菜单开启" */
        } else {
            txt = L"ETW 未启用 \x00B7 托盘菜单开启";
        }
        if (warn) col = Pb_Color(8);
        Pb_TextRight(hdc, app, Pb_S(app, 1060), Pb_S(app, 14), txt, col, PB_F_NOTE);
    }

    /* 标题下分隔线 2px（:1509 的 _rect(20,58,1060,60)） */
    {
        RECT rr;
        SetRect(&rr, Pb_S(app, 20), Pb_S(app, 58),
                Pb_S(app, 20) + Pb_S(app, PB_TABLE_W), Pb_S(app, 60));
        FillRect(hdc, &rr, app->brushes[PB_BR_STROKE]);
    }

    if (pane->kind == PB_KIND_NET) Pb_PaintNetCards(app, pane, hdc);
    else                           Pb_PaintMachCards(app, pane, hdc);

    /* 筛选组 | 排序组 1px 竖线 */
    {
        RECT rr;
        int rowY = Pb_S(app, pane->kind == PB_KIND_NET ? PB_ROW_NET : PB_ROW_MACH);
        SetRect(&rr, Pb_S(app, PB_FILTER_SEP_X), rowY + Pb_S(app, 6),
                Pb_S(app, PB_FILTER_SEP_X) + 1, rowY + Pb_S(app, PB_SORT_H) - Pb_S(app, 6));
        FillRect(hdc, &rr, app->brushes[PB_BR_STROKE]);
    }

    Pb_PaintStatus(app, pane, hdc, clientW);
    Pb_TableDraw(app, pane, hdc);
}

/* ---------- 显示/隐藏（:1999-2021） ---------- */
void Pb_DetailOpen(PbApp *app, int kind, BOOL show)
{
    PbPane *pane = &app->panes[kind];
    if (!pane->hwnd) return;
    if (!show) {
        pane->visible = FALSE;
        ShowWindow(pane->hwnd, SW_HIDE);
        return;
    }
    if (!pane->visible) {
        pane->visible = TRUE;
        ShowWindow(pane->hwnd, SW_SHOW);
        if (kind == PB_KIND_NET) {
            Pb_ConnRows(&app->conns);
            Pb_TableBuildView(app, pane);
        } else {
            Pb_TableBuildView(app, pane);   /* worker 下一轮 2s 内补数 */
        }
        SetForegroundWindow(pane->hwnd);
    }
    InvalidateRect(pane->hwnd, NULL, TRUE);
}

void Pb_DetailToggle(PbApp *app, int kind)
{
    Pb_DetailOpen(app, kind, !app->panes[kind].visible);
}
