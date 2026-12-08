/* 自绘表格：列定义 / 视图构建（筛选+排序）/ 绘制 / 命中 / 复制
   全部口径来自 netspeed_lite.py :340-395、:1600-1809、:1857-1896 */
#include "pulsebar.h"
#include <math.h>
#include <stdlib.h>
#include <wctype.h>

/* 列定义原文（:340-362） */
static const PbCol g_netCols[] = {
    { L"PID",      44,  1, "pid" },
    { L"进程",     168, 0, "name" },
    { L"\x2193实时", 92, 1, "down" },
    { L"\x2191实时", 92, 1, "up" },
    { L"\x2193总量", 92, 1, "tdown" },
    { L"\x2191总量", 92, 1, "tup" },
    { L"连接",     44,  1, "n" },
    { L"\x0394",   40,  1, "delta" },
    { L"标记",     80,  0, "flags" },
    { L"主要远端", 296, 0, "ep" }
};
static const PbCol g_machCols[] = {
    { L"PID",    44,  1, "pid" },
    { L"进程",   304, 0, "name" },
    { L"内存",   92,  1, "mem" },
    { L"占比",   60,  1, "mem_pct" },
    { L"CPU%",   60,  1, "cpu" },
    { L"磁盘读", 110, 1, "rate_r" },
    { L"磁盘写", 110, 1, "rate_w" },
    { L"累计读", 130, 1, "io_rd" },
    { L"累计写", 130, 1, "io_wr" }
};

/* 排序键表：与 NET_SORT_KEYS/MACH_SORT_KEYS (:383-388) 一一对应。
   注意不能复用 g_netCols 的下标：列序是 PID/进程/↓实时…，键序是 ↓实时/…/PID。 */
static const char *g_netSortKeys[PB_SORT_N] =
    { "down", "up", "tdown", "tup", "n", "name", "pid" };
static const char *g_machSortKeys[PB_SORT_N] =
    { "mem", "mem_pct", "cpu", "rate_r", "rate_w", "name", "pid" };
static const WCHAR *g_netSortLabels[PB_SORT_N] =
    { L"\x2193实时", L"\x2191实时", L"\x2193总量", L"\x2191总量", L"连接", L"进程", L"PID" };
static const WCHAR *g_machSortLabels[PB_SORT_N] =
    { L"内存", L"占比", L"CPU%", L"磁盘读", L"磁盘写", L"进程", L"PID" };

const char *Pb_SortKey(int kind, int idx)
{
    if (idx < 0 || idx >= PB_SORT_N) return "pid";
    return (kind == PB_KIND_NET) ? g_netSortKeys[idx] : g_machSortKeys[idx];
}

const WCHAR *Pb_SortLabel(int kind, int idx)
{
    if (idx < 0 || idx >= PB_SORT_N) return L"";
    return (kind == PB_KIND_NET) ? g_netSortLabels[idx] : g_machSortLabels[idx];
}

const PbCol *Pb_TableCols(int kind, int *n)
{
    if (kind == PB_KIND_NET) { if (n) *n = 10; return g_netCols; }
    if (n) *n = 9;
    return g_machCols;
}

int Pb_TableVisRows(int kind)
{
    int th = (kind == PB_KIND_NET) ? PB_TH_NET : PB_TH_MACH;
    int vis = (th - PB_HEADER_H - 1) / PB_ROW_H;
    return vis < 1 ? 1 : vis;
}

static const PbConnRow *Pb_ConnAt(PbApp *app, int i)
{
    if (i < 0 || i >= app->conns.n) return NULL;
    return &app->conns.rows[i];
}

static const PbProcRow *Pb_ProcAt(PbApp *app, int i)
{
    if (!app->procUi.rows || i < 0 || i >= app->procUi.n) return NULL;
    return &app->procUi.rows[i];
}

static int Pb_SrcCount(PbApp *app, int kind)
{
    return (kind == PB_KIND_NET) ? app->conns.n : app->procUi.n;
}

/* ---------- 文本 ---------- */
static void Pb_Cat(WCHAR *dst, const WCHAR *src, int cch)
{
    int n = (int)wcslen(dst);
    if (n >= cch - 1) return;
    wcsncat(dst, src, (size_t)(cch - 1 - n));
}

static void Pb_MemPct(PbApp *app, uint64_t ws, double *out)
{
    *out = (ws && app->physTotal) ? (double)ws * 100.0 / (double)app->physTotal : NAN;
}

const WCHAR *Pb_CellText(PbApp *app, PbPane *pane, int row, const char *key,
                         WCHAR *buf, int cch)
{
    int kind = pane->kind;
    buf[0] = 0;
    if (!strcmp(key, "name")) {
        if (kind == PB_KIND_NET) {
            const PbConnRow *r = Pb_ConnAt(app, row);
            if (r) wcsncpy(buf, r->name, cch - 1);
        } else {
            const PbProcRow *r = Pb_ProcAt(app, row);
            if (r) wcsncpy(buf, r->name, cch - 1);
        }
        buf[cch - 1] = 0;
        return buf;
    }
    if (!strcmp(key, "ep")) {
        const PbConnRow *r = Pb_ConnAt(app, row);
        wcsncpy(buf, r ? r->ep : L"-", cch - 1);
        buf[cch - 1] = 0;
        return buf;
    }

    if (kind == PB_KIND_NET) {
        const PbConnRow *r = Pb_ConnAt(app, row);
        if (!r) return buf;
        if (!strcmp(key, "pid"))   { swprintf(buf, cch, L"%lu", (unsigned long)r->pid); return buf; }
        /* M5：四列改为查采集器快照（per-PID 真值），查不到才是 '-'。
           不能用 r->down/up —— 那是 M4 的占位字段，恒 0。 */
        if (!strcmp(key, "down") || !strcmp(key, "up") ||
            !strcmp(key, "tdown") || !strcmp(key, "tup")) {
            const PbEtwRow *e = Pb_EtwRowOf(app, r->pid);
            if (!e) {
                /* 已启用但该 PID 无流量 = 0，不是"不可得"；'-' 只留给未启用 */
                if (!app->etwOn) { wcscpy(buf, L"-"); return buf; }
                if (key[0] == 'd' || key[0] == 'u') Pb_FmtRateC(0.0, buf, cch);
                else                                Pb_FmtBytesC(0.0, buf, cch);
                return buf;
            }
            if (key[0] == 'd')      Pb_FmtRateC(e->rateDown, buf, cch);
            else if (key[0] == 'u') Pb_FmtRateC(e->rateUp, buf, cch);
            else if (key[0] == 't' && key[1] == 'd') Pb_FmtBytesC(e->down, buf, cch);
            else                    Pb_FmtBytesC(e->up, buf, cch);
            return buf;
        }
        if (!strcmp(key, "n"))     { swprintf(buf, cch, L"%d", r->n); return buf; }
        if (!strcmp(key, "delta")) {
            if (r->delta > 0)      swprintf(buf, cch, L"+%d", r->delta);
            else if (r->delta < 0) swprintf(buf, cch, L"%d", r->delta);
            else                   wcscpy(buf, L"\x00B7");
            return buf;
        }
        if (!strcmp(key, "flags")) {
            if (!r->alive) Pb_Cat(buf, L"DEAD ", cch);
            if (r->ext)    Pb_Cat(buf, L"EXT ", cch);
            if (r->isNew)  Pb_Cat(buf, L"NEW", cch);
            {
                int n = (int)wcslen(buf);
                while (n > 0 && buf[n - 1] == L' ') buf[--n] = 0;
            }
            return buf;
        }
        return buf;
    }

    /* machine */
    {
        const PbProcRow *r = Pb_ProcAt(app, row);
        double v;
        if (!r) return buf;
        if (!strcmp(key, "pid")) { swprintf(buf, cch, L"%lu", (unsigned long)r->pid); return buf; }
        if (!strcmp(key, "mem")) { Pb_FmtBytesC(r->ws, buf, cch); return buf; }
        if (!strcmp(key, "mem_pct")) {
            Pb_MemPct(app, r->ws, &v);
            if (isnan(v)) wcscpy(buf, L"-");
            else if (v < 10.0) swprintf(buf, cch, L"%.1f%%", v);
            else               swprintf(buf, cch, L"%.0f%%", v);
            return buf;
        }
        if (!strcmp(key, "cpu")) {
            if (isnan(r->cpu) || !r->timesOK) wcscpy(buf, L"-");
            else if (r->cpu < 10.0) swprintf(buf, cch, L"%.1f", r->cpu);
            else                    swprintf(buf, cch, L"%.0f", r->cpu);
            return buf;
        }
        if (!strcmp(key, "rate_r")) { if (!r->ioOK) wcscpy(buf, L"-"); else Pb_FmtRateC(r->rateR, buf, cch); return buf; }
        if (!strcmp(key, "rate_w")) { if (!r->ioOK) wcscpy(buf, L"-"); else Pb_FmtRateC(r->rateW, buf, cch); return buf; }
        if (!strcmp(key, "io_rd"))  { if (!r->ioOK) wcscpy(buf, L"-"); else Pb_FmtBytesC(r->ioR, buf, cch); return buf; }
        if (!strcmp(key, "io_wr"))  { if (!r->ioOK) wcscpy(buf, L"-"); else Pb_FmtBytesC(r->ioW, buf, cch); return buf; }
    }
    return buf;
}

COLORREF Pb_CellColor(PbApp *app, PbPane *pane, int row, const char *key)
{
    if (!strcmp(key, "delta")) {
        const PbConnRow *r = Pb_ConnAt(app, row);
        if (!r) return Pb_Color(5);
        if (r->delta > 0) return Pb_Color(7);
        if (r->delta < 0) return Pb_Color(14);
        return Pb_Color(13);           /* FAINT */
    }
    if (!strcmp(key, "mem_pct") || !strcmp(key, "cpu")) {
        double v = NAN;
        if (pane->kind == PB_KIND_NET) {
            /* net 无这两列，不进来 */
        } else {
            const PbProcRow *r = Pb_ProcAt(app, row);
            if (r) {
                if (!strcmp(key, "mem_pct")) Pb_MemPct(app, r->ws, &v);
                else v = (r->timesOK ? r->cpu : NAN);
            }
        }
        if (isnan(v)) return Pb_Color(5);
        if (v >= 85.0) return Pb_Color(14);
        if (v >= 50.0) return Pb_Color(8);
        return Pb_Color(5);
    }
    /* 四列在 ETW 未启用时画 '-'，必须是 FAINT：默认 TEXT 会让"-"看起来
       "有数据只是显示横线"，视觉上分不出"没开"与"为 0" */
    if (!strcmp(key, "down") || !strcmp(key, "up") ||
        !strcmp(key, "tdown") || !strcmp(key, "tup")) {
        if (pane->kind == PB_KIND_NET && !app->etwOn) return Pb_Color(13);
        return Pb_Color(4);
    }
    return Pb_Color(4);
}

/* ---------- 排序 ---------- */
static int Pb_LowerCmp(const WCHAR *a, const WCHAR *b)
{
    while (*a && *b) {
        wint_t x = towlower(*a), y = towlower(*b);
        if (x != y) return (x > y) ? 1 : -1;
        ++a; ++b;
    }
    if (*a == *b) return 0;
    return *a ? 1 : -1;
}

static const WCHAR *Pb_RowName(PbApp *app, int kind, int i)
{
    if (kind == PB_KIND_NET) { const PbConnRow *r = Pb_ConnAt(app, i); return r ? r->name : L""; }
    { const PbProcRow *r = Pb_ProcAt(app, i); return r ? r->name : L""; }
}

static double Pb_KeyNum(PbApp *app, int kind, int i, const char *key)
{
    if (kind == PB_KIND_NET) {
        const PbConnRow *r = Pb_ConnAt(app, i);
        if (!r) return 0.0;
        if (!strcmp(key, "down") || !strcmp(key, "up") ||
            !strcmp(key, "tdown") || !strcmp(key, "tup")) {
            const PbEtwRow *e = Pb_EtwRowOf(app, r->pid);
            if (!e) return 0.0;           /* 无数据按 0 参与排序，与 M4 未启用时一致 */
            if (key[0] == 'd')      return e->rateDown;
            if (key[0] == 'u')      return e->rateUp;
            if (key[1] == 'd')      return e->down;
            return e->up;
        }
        if (!strcmp(key, "n"))     return (double)r->n;
        if (!strcmp(key, "pid"))   return (double)r->pid;
        return 0.0;
    }
    {
        const PbProcRow *r = Pb_ProcAt(app, i);
        double v;
        if (!r) return 0.0;
        if (!strcmp(key, "mem")) return (double)r->ws;
        if (!strcmp(key, "mem_pct")) { Pb_MemPct(app, r->ws, &v); return isnan(v) ? 0.0 : v; }
        if (!strcmp(key, "cpu")) return (r->timesOK && !isnan(r->cpu)) ? r->cpu : 0.0;
        if (!strcmp(key, "rate_r")) return r->ioOK ? r->rateR : 0.0;
        if (!strcmp(key, "rate_w")) return r->ioOK ? r->rateW : 0.0;
        if (!strcmp(key, "pid")) return (double)r->pid;
        return 0.0;
    }
}

/* 排序上下文：比较器需要 app/pane，用静态槽（仅 UI 线程调用，不可重入） */
static PbApp *g_sortApp;
static PbPane *g_sortPane;

static int Pb_ViewCmp(const void *pa, const void *pb)
{
    int ia = *(const int *)pa, ib = *(const int *)pb;
    int kind = g_sortPane->kind;
    const char *key = Pb_SortKey(kind, g_sortPane->sortKey);
    int r;
    double da, db;

    if (!strcmp(key, "name")) {
        r = Pb_LowerCmp(Pb_RowName(g_sortApp, kind, ia), Pb_RowName(g_sortApp, kind, ib));
    } else {
        da = Pb_KeyNum(g_sortApp, kind, ia, key);
        db = Pb_KeyNum(g_sortApp, kind, ib, key);
        r = (da > db) - (da < db);
    }
    /* r 此时是升序比较；sortDesc=1 要降序 → 取反（Python reverse=True 同义） */
    if (g_sortPane->sortDesc) r = -r;
    if (r == 0) r = (ia > ib) - (ia < ib);   /* 稳定：同值按源序 */
    return r;
}

static int Pb_MatchSearch(PbApp *app, PbPane *pane, int i)
{
    const WCHAR *q = pane->search;
    WCHAR pidBuf[24];
    const WCHAR *name;
    if (!q[0]) return 1;
    name = Pb_RowName(app, pane->kind, i);
    if (Pb_WcsContainsI(name, q)) return 1;
    if (pane->kind == PB_KIND_NET) {
        const PbConnRow *r = Pb_ConnAt(app, i);
        swprintf(pidBuf, 24, L"%lu", (unsigned long)(r ? r->pid : 0));
        if (Pb_WcsContainsI(pidBuf, q)) return 1;
        if (r && Pb_WcsContainsI(r->ep, q)) return 1;
        return 0;
    }
    {
        const PbProcRow *r = Pb_ProcAt(app, i);
        swprintf(pidBuf, 24, L"%lu", (unsigned long)(r ? r->pid : 0));
        return Pb_WcsContainsI(pidBuf, q);
    }
}

void Pb_TableClampScroll(PbApp *app, PbPane *pane)
{
    int vis = Pb_TableVisRows(pane->kind);
    int maxs = pane->viewN - vis, s;
    SCROLLINFO si;
    if (maxs < 0) maxs = 0;
    if (pane->scroll > maxs) pane->scroll = maxs;
    if (pane->scroll < 0) pane->scroll = 0;
    s = Pb_S(app, 1);
    if (!pane->hwnd) return;
    ZeroMemory(&si, sizeof(si));
    si.cbSize = sizeof(si);
    si.fMask  = SIF_RANGE | SIF_POS | SIF_PAGE;
    si.nMin   = 0;
    si.nMax   = pane->viewN > 0 ? pane->viewN - 1 : 0;
    si.nPage  = (UINT)vis;
    si.nPos   = pane->scroll;
    (void)s;
    SetScrollInfo(pane->hwnd, SB_VERT, &si, TRUE);
}

int Pb_TableBuildView(PbApp *app, PbPane *pane)
{
    int i, n = 0, src;
    if (!app || !pane) return 0;
    if (pane->selCount) return pane->viewN;   /* 选中即冻结，防行号漂移 */

    src = Pb_SrcCount(app, pane->kind);
    for (i = 0; i < src && n < PB_MAX_PANE_ROWS; ++i) {
        if (!Pb_MatchSearch(app, pane, i)) continue;
        if (pane->kind == PB_KIND_NET) {
            const PbConnRow *r = Pb_ConnAt(app, i);
            if (!r) continue;
            if (pane->filterMode == 1 && (!r->alive || !Pb_NameKnown(r->name))) continue;
            if (pane->filterMode == 2 && Pb_NameKnown(r->name)) continue;
            if (pane->pidFilter && r->pid != pane->pidFilter) continue;
        }
        pane->view[n++] = i;
    }
    pane->viewN = n;
    if (n > 1) {
        g_sortApp = app; g_sortPane = pane;
        qsort(pane->view, (size_t)n, sizeof(int), Pb_ViewCmp);
    }
    pane->sampling = (pane->kind == PB_KIND_MACH && src == 0);
    /* 「只看此进程」时把状态写在状态栏，否则用户筛完过一会儿就忘了自己筛过 */
    if (pane->pidFilter)
        swprintf(pane->statusLeft, 160, L"只看 PID %lu \x00B7 %d 行 \x00B7 右键可恢复",
                 (unsigned long)pane->pidFilter, n);
    else
        swprintf(pane->statusLeft, 160, L"共 %d 行 \x00B7 筛选后 %d 行", src, n);
    Pb_TableClampScroll(app, pane);
    return n;
}

void Pb_PaneClearSel(PbPane *pane)
{
    ZeroMemory(pane->sel, sizeof(pane->sel));
    pane->selCount = 0;
}

/* ---------- 命中 ---------- */
static int Pb_RowsTop(int kind) { return (kind == PB_KIND_NET ? PB_TY_NET : PB_TY_MACH) + PB_HEADER_H + 1; }

int Pb_TableHitRow(PbApp *app, PbPane *pane, int y)
{
    int s = Pb_S(app, 1);
    int top = Pb_S(app, Pb_RowsTop(pane->kind));
    int rowH = Pb_S(app, PB_ROW_H);
    int vis = Pb_TableVisRows(pane->kind);
    int vi, ri;
    if (rowH <= 0) return -1;
    vi = (y - top) / rowH;
    if (vi < 0 || vi >= vis) return -1;
    ri = pane->scroll + vi;
    if (ri >= pane->viewN) return -1;
    return ri;
}

/* view 行号 -> PID：pane->view[] 是源数据下标，两种面板各查自己的快照 */
DWORD Pb_TableRowPid(PbApp *app, PbPane *pane, int viewRow)
{
    int si;
    if (!app || !pane || viewRow < 0 || viewRow >= pane->viewN) return 0;
    si = pane->view[viewRow];
    if (pane->kind == PB_KIND_NET) {
        const PbConnRow *r = Pb_ConnAt(app, si);
        return r ? r->pid : 0;
    }
    {
        const PbProcRow *r = Pb_ProcAt(app, si);
        return r ? r->pid : 0;
    }
}

BOOL Pb_TableRowRect(PbApp *app, PbPane *pane, int row, RECT *out)
{
    int s = Pb_S(app, 1);
    int vi = row - pane->scroll;
    int y;
    if (!out) return FALSE;
    if (vi < 0 || vi >= Pb_TableVisRows(pane->kind)) return FALSE;
    y = Pb_S(app, Pb_RowsTop(pane->kind)) + vi * Pb_S(app, PB_ROW_H);
    out->left   = Pb_S(app, PB_TABLE_X);
    out->right  = out->left + Pb_S(app, PB_TABLE_W);
    out->top    = y;
    out->bottom = y + Pb_S(app, PB_ROW_H);
    return TRUE;
}

/* ---------- 进程图标（环形缓存 192 条，只对可见行取） ----------
   旧版每轮只预取 2 个：30 行的列表要 15 秒才填满，看起来就是"一秒冒一个图标"。
   现在每轮 64 个（够一屏两表），且缓存扩到 192 槽，翻页/切排序基本全命中。
   缓存按 pid 记：同一 exe 的多个进程各占一槽，但 SHGetFileInfo 对相同路径走
   shell 缓存，代价可忽略；用路径做 key 要多一次 OpenProcess，反而更慢。 */
typedef struct PbIconSlot { DWORD pid; HICON icon; } PbIconSlot;
#define PB_ICON_MAX 192
static PbIconSlot g_icons[PB_ICON_MAX];
static int g_iconN, g_iconNext;

/* 已尝试过（含取不到图标的）也要认，否则无图标的进程每轮都会重新 OpenProcess */
static int Pb_IconKnown(DWORD pid)
{
    int i;
    if (!pid) return 0;
    for (i = 0; i < g_iconN; ++i)
        if (g_icons[i].pid == pid) return 1;
    return 0;
}

static HICON Pb_IconLookup(DWORD pid)
{
    int i;
    if (!pid) return NULL;
    for (i = 0; i < g_iconN; ++i)
        if (g_icons[i].pid == pid) return g_icons[i].icon;
    return NULL;
}

static HICON Pb_ProcIcon(DWORD pid)
{
    HANDLE hp;
    WCHAR path[MAX_PATH];
    DWORD len = MAX_PATH;
    HICON icon = NULL;
    int slot;

    if (!pid) return NULL;
    if (Pb_IconKnown(pid)) return Pb_IconLookup(pid);

    hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hp) {
        if (QueryFullProcessImageNameW(hp, 0, path, &len)) {
            SHFILEINFOW fi;
            ZeroMemory(&fi, sizeof(fi));
            if (SHGetFileInfoW(path, 0, &fi, sizeof(fi), SHGFI_ICON | SHGFI_SMALLICON))
                icon = fi.hIcon;
        }
        CloseHandle(hp);
    }

    /* 环形覆盖：顶掉旧槽前必须 DestroyIcon，否则长跑持续泄漏 GDI 句柄 */
    slot = g_iconNext;
    if (g_icons[slot].icon) { DestroyIcon(g_icons[slot].icon); g_icons[slot].icon = NULL; }
    g_icons[slot].pid   = pid;
    g_icons[slot].icon  = icon;
    g_iconNext = (slot + 1) % PB_ICON_MAX;
    if (g_iconN < PB_ICON_MAX) ++g_iconN;
    return icon;
}

/* tick 里按预算预取图标：放在刷新路径而不是 WM_PAINT，避免绘制时做 OpenProcess+shell IO */
void Pb_IconPrefetch(PbApp *app, PbPane *pane)
{
    int i, budget = 64;
    if (!pane || pane->viewN <= 0) return;
    for (i = 0; i < Pb_TableVisRows(pane->kind) && budget > 0; ++i) {
        int ri = pane->scroll + i;
        DWORD pid = 0;
        if (ri >= pane->viewN) break;
        if (pane->kind == PB_KIND_NET) { const PbConnRow *r = Pb_ConnAt(app, pane->view[ri]); pid = r ? r->pid : 0; }
        else                          { const PbProcRow *r = Pb_ProcAt(app, pane->view[ri]); pid = r ? r->pid : 0; }
        if (!pid || Pb_IconKnown(pid)) continue;
        Pb_ProcIcon(pid);
        --budget;
    }
}

void Pb_IconsDestroy(void)
{
    int i;
    for (i = 0; i < g_iconN; ++i) {
        if (g_icons[i].icon) { DestroyIcon(g_icons[i].icon); g_icons[i].icon = NULL; }
        g_icons[i].pid = 0;
    }
    g_iconN = 0;
    g_iconNext = 0;
}

/* ---------- 绘制 ---------- */
static void Pb_FitText(HDC hdc, const WCHAR *src, int maxw, WCHAR *out, int cch)
{
    SIZE sz;
    int n = (int)wcslen(src), lo, hi;
    out[0] = 0;
    if (maxw <= 4 || n <= 0) return;
    GetTextExtentPoint32W(hdc, src, n, &sz);
    if (sz.cx <= maxw) { wcsncpy(out, src, cch - 1); out[cch - 1] = 0; return; }
    {
        int ellw;
        GetTextExtentPoint32W(hdc, L"\x2026", 1, &sz);
        ellw = sz.cx;
        lo = 0; hi = n;
        while (lo < hi) {
            int mid = (lo + hi + 1) / 2;
            GetTextExtentPoint32W(hdc, src, mid, &sz);
            if (sz.cx + ellw <= maxw) lo = mid; else hi = mid - 1;
        }
        if (lo > cch - 2) lo = cch - 2;
        wcsncpy(out, src, (size_t)lo);
        out[lo] = 0;
        wcscat(out, L"\x2026");
    }
}

static void Pb_DrawEmpty(PbApp *app, PbPane *pane, HDC hdc, int tx, int tw, int rowsTop, int rowsH)
{
    WCHAR main[160], sub[192];
    SIZE sz;
    int cy, s = Pb_S(app, 1);
    if (pane->sampling) {
        wcscpy(main, L"正在采样");
        wcscat(main, L"...");
        wcscpy(sub, L"窗口已弹出，数据就绪后自动刷新");
    } else if (pane->search[0]) {
        swprintf(main, 160, L"无匹配 \"%s\"", pane->search);
        wcscpy(sub, L"试试更短的关键词，或点击「全部」清除筛选");
    } else {
        return;
    }
    cy = rowsTop + (rowsH / 2 - Pb_S(app, 20));
    SelectObject(hdc, app->fonts[PB_F_EMPTY]);
    SetTextColor(hdc, Pb_Color(4));
    GetTextExtentPoint32W(hdc, main, (int)wcslen(main), &sz);
    Pb_SelText(hdc, tx + (tw - sz.cx) / 2, cy, main, (int)wcslen(main));
    SelectObject(hdc, app->fonts[PB_F_NOTE]);
    SetTextColor(hdc, Pb_Color(5));
    GetTextExtentPoint32W(hdc, sub, (int)wcslen(sub), &sz);
    Pb_SelText(hdc, tx + (tw - sz.cx) / 2, cy + Pb_S(app, 24), sub, (int)wcslen(sub));
    (void)s;
}

/* 名字是否认出来了。PID:1234 / (已退出) / ? 都算没认出来。
   注意与"死活"是两件事：进程活着但读不到路径（受保护进程）同样叫未识别，
   所以筛选不能再用 alive 一刀切——那正是旧版"活跃里混一堆没名字的"的来源。 */
int Pb_NameKnown(const WCHAR *n)
{
    if (!n || !n[0]) return 0;
    if (!wcscmp(n, L"?")) return 0;
    if (!wcsncmp(n, L"PID:", 4)) return 0;
    if (!wcscmp(n, L"(已退出)")) return 0;
    return 1;
}

/* 静默分组：已退出 >=3 且连续成块，返回起始绝对行；否则 -1 */
static int Pb_DeadBoundary(PbApp *app, PbPane *pane, int *count)
{
    int i, first = -1, last = -1, n = 0;
    *count = 0;
    if (pane->kind != PB_KIND_NET) return -1;
    for (i = 0; i < pane->viewN; ++i) {
        const PbConnRow *r = Pb_ConnAt(app, pane->view[i]);
        if (r && !r->alive) {
            if (first < 0) first = i;
            last = i;
            ++n;
        }
    }
    if (n < 3 || first <= 0) return -1;
    if (last - first + 1 != n) return -1;
    *count = n;
    return first;
}

static void Pb_DrawCell(PbApp *app, PbPane *pane, HDC hdc, int viewRow, const PbCol *col,
                        int cl, int cr, int y, const WCHAR *q)
{
    WCHAR text[320], fit[320];
    const char *key = col->key;
    int s = Pb_S(app, 1);

    if (!strcmp(key, "name")) {
        DWORD pid = 0;
        if (pane->kind == PB_KIND_NET) { const PbConnRow *r = Pb_ConnAt(app, pane->view[viewRow]); pid = r ? r->pid : 0; }
        else                          { const PbProcRow *r = Pb_ProcAt(app, pane->view[viewRow]); pid = r ? r->pid : 0; }
        if (pid) {
            HICON icon = Pb_IconLookup(pid);
            if (icon) DrawIconEx(hdc, cl + Pb_S(app, 2), y + (Pb_S(app, PB_ROW_H) - 16) / 2,
                                 icon, 16, 16, 0, NULL, DI_NORMAL);
        }
        Pb_CellText(app, pane, pane->view[viewRow], key, text, 320);
        Pb_FitText(hdc, text, cr - cl - Pb_S(app, 26), fit, 320);
        if (q && q[0] && Pb_WcsContainsI(fit, q)) {
            /* 搜索命中：pre/hit/post 三段，按实测宽度推进（CJK 安全） */
            const WCHAR *hit = NULL;
            int i;
            for (i = 0; fit[i]; ++i) if (Pb_WcsContainsI(fit + i, q)) { hit = fit + i; break; }
            if (hit) {
                WCHAR pre[320];
                int nPre = (int)(hit - fit);
                int nHit = (int)wcslen(q);
                int x = cl + Pb_S(app, 22);
                SIZE sz;
                if (nPre > 0) {
                    wcsncpy(pre, fit, (size_t)nPre); pre[nPre] = 0;
                    SetTextColor(hdc, Pb_Color(4));
                    Pb_SelText(hdc, x, y + Pb_S(app, 3), pre, nPre);
                    GetTextExtentPoint32W(hdc, pre, nPre, &sz);
                    x += sz.cx;
                }
                SetTextColor(hdc, Pb_Color(9));   /* BLUE */
                Pb_SelText(hdc, x, y + Pb_S(app, 3), hit, nHit);
                GetTextExtentPoint32W(hdc, hit, nHit, &sz);
                x += sz.cx;
                if (hit[nHit]) {
                    SetTextColor(hdc, Pb_Color(4));
                    Pb_SelText(hdc, x, y + Pb_S(app, 3), hit + nHit, (int)wcslen(hit + nHit));
                }
                return;
            }
        }
        SetTextColor(hdc, Pb_Color(4));
        Pb_SelText(hdc, cl + Pb_S(app, 22), y + Pb_S(app, 3), fit, (int)wcslen(fit));
        return;
    }

    if (!strcmp(key, "ep")) {
        Pb_CellText(app, pane, pane->view[viewRow], key, text, 320);
        Pb_FitText(hdc, text, cr - cl - Pb_S(app, 8), fit, 320);
        SetTextColor(hdc, Pb_Color(5));
        Pb_SelText(hdc, cl, y + Pb_S(app, 3), fit, (int)wcslen(fit));
        return;
    }

    Pb_CellText(app, pane, pane->view[viewRow], key, text, 320);
    SetTextColor(hdc, Pb_CellColor(app, pane, pane->view[viewRow], key));
    {
        int x = cr - Pb_S(app, 8) - (int)wcslen(text) * pane->charW;
        Pb_SelText(hdc, x, y + Pb_S(app, 3), text, (int)wcslen(text));
    }
    (void)s;
}

void Pb_TableDraw(PbApp *app, PbPane *pane, HDC hdc)
{
    const PbCol *cols;
    int nCols, i, x, tx, tw, ty, th, rowsTop, vis, s;
    int boundary, deadCount = 0;
    const WCHAR *q = pane->search;

    cols = Pb_TableCols(pane->kind, &nCols);
    s   = Pb_S(app, 1);
    tx  = Pb_S(app, PB_TABLE_X);
    tw  = Pb_S(app, PB_TABLE_W);
    ty  = Pb_S(app, pane->kind == PB_KIND_NET ? PB_TY_NET : PB_TY_MACH);
    th  = Pb_S(app, pane->kind == PB_KIND_NET ? PB_TH_NET : PB_TH_MACH);
    vis = Pb_TableVisRows(pane->kind);

    SetBkMode(hdc, TRANSPARENT);

    /* 表头：thead/FAINT，右对齐按实测宽 */
    SelectObject(hdc, app->fonts[PB_F_THEAD]);
    SetTextColor(hdc, Pb_Color(13));
    x = tx;
    for (i = 0; i < nCols; ++i) {
        int w = Pb_S(app, cols[i].w);
        if (cols[i].align) {
            SIZE sz;
            GetTextExtentPoint32W(hdc, cols[i].label, (int)wcslen(cols[i].label), &sz);
            Pb_SelText(hdc, x + w - Pb_S(app, 8) - sz.cx, ty + Pb_S(app, 2),
                     cols[i].label, (int)wcslen(cols[i].label));
        } else {
            Pb_SelText(hdc, x, ty + Pb_S(app, 2), cols[i].label, (int)wcslen(cols[i].label));
        }
        x += w;
    }
    {   /* 表头底线 1px GROUP */
        RECT rr;
        HBRUSH hb = app->brushes[PB_BR_GROUP];
        SetRect(&rr, tx, ty + Pb_S(app, PB_HEADER_H), tx + tw, ty + Pb_S(app, PB_HEADER_H) + 1);
        FillRect(hdc, &rr, hb);
    }

    rowsTop = ty + Pb_S(app, PB_HEADER_H) + 1;
    if (pane->viewN == 0) {
        Pb_DrawEmpty(app, pane, hdc, tx, tw, rowsTop, th - Pb_S(app, PB_HEADER_H + 1));
        return;
    }

    SelectObject(hdc, app->fonts[PB_F_TABLE]);
    if (pane->charW <= 0) {
        SIZE sz;
        GetTextExtentPoint32W(hdc, L"0000", 4, &sz);
        pane->charW = sz.cx / 4;
        if (pane->charW < 1) pane->charW = 1;
    }
    boundary = Pb_DeadBoundary(app, pane, &deadCount);

    for (i = 0; i < vis; ++i) {
        int ri = pane->scroll + i;
        int y = rowsTop + i * Pb_S(app, PB_ROW_H);
        RECT rr;
        if (ri >= pane->viewN) break;
        SetRect(&rr, tx, y, tx + tw, y + Pb_S(app, PB_ROW_H));
        if (pane->sel[ri])            FillRect(hdc, &rr, app->brushes[PB_BR_SEL]);
        else if (ri == pane->hoverRow) FillRect(hdc, &rr, app->brushes[PB_BR_STROKE]);
        else if (i & 1)                FillRect(hdc, &rr, app->brushes[PB_BR_CARD2]);

        if (boundary >= 0 && ri == boundary) {
            RECT rl;
            WCHAR tag[64];
            SIZE sz;
            SetRect(&rl, tx, y, tx + tw, y + 1);
            FillRect(hdc, &rl, app->brushes[PB_BR_GROUP]);
            swprintf(tag, 64, L"\x2014 已退出进程 \x00B7 %d 条 \x2014", deadCount);
            SelectObject(hdc, app->fonts[PB_F_NOTE]);
            GetTextExtentPoint32W(hdc, tag, (int)wcslen(tag), &sz);
            SetRect(&rl, tx + Pb_S(app, 4), y - Pb_S(app, 17),
                    tx + Pb_S(app, 12) + sz.cx, y);
            FillRect(hdc, &rl, app->brushes[PB_BR_BG]);
            SetTextColor(hdc, Pb_Color(5));
            Pb_SelText(hdc, tx + Pb_S(app, 8), y - Pb_S(app, 15), tag, (int)wcslen(tag));
            SelectObject(hdc, app->fonts[PB_F_TABLE]);
        }

        x = tx;
        {
            int c;
            for (c = 0; c < nCols; ++c) {
                int w = Pb_S(app, cols[c].w);
                Pb_DrawCell(app, pane, hdc, ri, &cols[c], x, x + w, y, q);
                x += w;
            }
        }
    }
}

/* ---------- 复制（Ctrl+C） ---------- */
void Pb_TableCopy(PbApp *app, PbPane *pane)
{
    const PbCol *cols;
    int nCols, i, c, n = 0;
    WCHAR *buf;
    size_t cap = 1u << 19;          /* 512K WCHAR，足够 512 行 × 10 列 */
    HANDLE hMem;
    BOOL ok = FALSE;

    if (!pane || !pane->selCount) return;
    cols = Pb_TableCols(pane->kind, &nCols);
    buf = (WCHAR *)calloc(cap, sizeof(WCHAR));
    if (!buf) return;

    for (c = 0; c < nCols; ++c) {
        if (c) buf[n++] = L'\t';
        wcsncpy(buf + n, cols[c].label, 40);
        n += (int)wcslen(cols[c].label);
    }
    buf[n++] = L'\r'; buf[n++] = L'\n';

    for (i = 0; i < pane->viewN; ++i) {
        WCHAR cell[320];
        if (!pane->sel[i]) continue;
        if (n > (int)cap - 1024) break;
        for (c = 0; c < nCols; ++c) {
            Pb_CellText(app, pane, pane->view[i], cols[c].key, cell, 320);
            if (c) buf[n++] = L'\t';
            wcsncpy(buf + n, cell, 300);
            n += (int)wcslen(cell);
        }
        buf[n++] = L'\r'; buf[n++] = L'\n';
        if (n > (int)cap - 512) break;
    }
    buf[n] = 0;

    hMem = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)(n + 1) * sizeof(WCHAR));
    if (hMem) {
        WCHAR *p = (WCHAR *)GlobalLock(hMem);
        if (p) {
            memcpy(p, buf, (size_t)(n + 1) * sizeof(WCHAR));
            GlobalUnlock(hMem);
            for (i = 0; i < 5; ++i) {
                if (OpenClipboard(pane->hwnd)) {
                    EmptyClipboard();
                    ok = SetClipboardData(CF_UNICODETEXT, hMem) != NULL;
                    CloseClipboard();
                    if (ok) break;      /* 成功后所有权归剪贴板，不可 GlobalFree */
                }
                Sleep(20);
            }
            if (!ok) GlobalFree(hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    free(buf);

    if (!ok) {
        wcscpy(app->copyMsg, L"复制失败 \x00B7 剪贴板被占用");
        app->copyMsgTick = GetTickCount64();
        MessageBeep(MB_ICONWARNING);
    } else {
        app->copyMsg[0] = 0;
    }
}

/* ---------- selftest 用的口径检查（走真实 BuildView） ---------- */
int Pb_TableSortCheck(PbApp *app, PbPane *pane)
{
    int k, i, pass = 0;
    int savedKey = pane->sortKey, savedDesc = pane->sortDesc;
    Pb_PaneClearSel(pane);
    for (k = 0; k < pane->nSort; ++k) {
        pane->sortKey = k;
        pane->sortDesc = 1;
        Pb_TableBuildView(app, pane);
        g_sortApp = app; g_sortPane = pane;
        for (i = 0; i + 1 < pane->viewN; ++i)
            if (Pb_ViewCmp(&pane->view[i], &pane->view[i + 1]) > 0) break;
        if (i + 1 >= pane->viewN) ++pass;
    }
    pane->sortKey = savedKey;
    pane->sortDesc = savedDesc;
    Pb_TableBuildView(app, pane);
    return pass;
}

int Pb_TableFilterCheck(PbApp *app, PbPane *pane)
{
    int m, i, pass = 0;
    int saved = pane->filterMode;
    if (pane->nFilter == 0) return 0;
    for (m = 0; m < 3; ++m) {
        int ok = 1;
        pane->filterMode = m;
        Pb_TableBuildView(app, pane);
        for (i = 0; i < pane->viewN; ++i) {
            const PbConnRow *r = Pb_ConnAt(app, pane->view[i]);
            if (!r) { ok = 0; break; }
            if (m == 1 && !r->alive) { ok = 0; break; }
            if (m == 2 && r->alive)  { ok = 0; break; }
        }
        if (ok) ++pass;
    }
    pane->filterMode = saved;
    Pb_TableBuildView(app, pane);
    return pass;
}
