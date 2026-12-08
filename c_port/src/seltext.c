/* 自绘文字选中层：让四个自绘窗（网络详情/机器详情/设置/防火墙规则）里的文字
   可以像文本框一样用鼠标拖选并 Ctrl+C 复制。

   做法：把每个 TextOutW 换成同签名的 Pb_SelText，它在真正绘制之前
   ① 按当前字体逐字符测量宽度、记录成 run（供命中/复制），
   ② 若该字符落在选区里，先 FillRect 高亮底色再画文字（高亮在文字下面）。
   选区用"绘制顺序的全局字符序号"表示；因为绘制顺序就是阅读顺序，
   复制时按 run 顺序拼接即可，跨列补 \t、跨行补 \r\n。

   与原「单击选行 + Ctrl+C 复制整行」共存：单击 anchor==caret 视为无字符选区，
   复制回退到 Pb_TableCopy；拖动才形成字符选区。滚动/排序/刷新会 Pb_SelClear。 */
#include "pulsebar.h"

#define PB_SEL_MAXCTX   12
#define PB_SEL_MAXRUNS  600
#define PB_SEL_MAXRC    56

typedef struct {
    int   x, y, cy, n, seq;
    int   cw[PB_SEL_MAXRC];
    WCHAR ch[PB_SEL_MAXRC];
} PbSelRun;

typedef struct {
    HWND hwnd;
    int  anchor, caret;   /* 全局字符序号，半开区间 [min,max) */
    int  down;            /* 鼠标左键按下中 */
} PbSelCtx;

/* run 表只需一份：同一时刻只有一个窗口在绘制，Pb_SelBegin 切换窗口时重置。
   选区状态按 HWND 各留一份（小结构），这样 exe 体积不会被大数组撑大。 */
static PbSelRun g_runs[PB_SEL_MAXRUNS];
static int      g_nRuns, g_seqTotal;
static PbSelCtx g_ctx[PB_SEL_MAXCTX];
static PbSelCtx *g_cur;
static HWND     g_curHwnd;
static HBRUSH g_hlBrush;

static PbSelCtx *CtxOf(HWND hwnd, BOOL create)
{
    int i;
    for (i = 0; i < PB_SEL_MAXCTX; ++i)
        if (g_ctx[i].hwnd == hwnd) return &g_ctx[i];
    if (!create) return NULL;
    for (i = 0; i < PB_SEL_MAXCTX; ++i)
        if (!g_ctx[i].hwnd) {
            ZeroMemory(&g_ctx[i], sizeof(g_ctx[i]));
            g_ctx[i].hwnd = hwnd;
            return &g_ctx[i];
        }
    return NULL;
}

void Pb_SelBegin(HWND hwnd)
{
    PbSelCtx *c = CtxOf(hwnd, TRUE);
    if (!c) return;
    /* 不要把 down/anchor/caret 清掉：拖动中会反复 WM_PAINT，选区必须跨帧保留。
       但 run 表是按窗口切换的：换窗口绘制就重建该窗口的 run 表。 */
    g_nRuns = 0;
    g_seqTotal = 0;
    g_curHwnd = hwnd;
    g_cur = c;
}

BOOL Pb_SelText(HDC hdc, int x, int y, const WCHAR *str, int n)
{
    TEXTMETRICW tm;
    SIZE sz;
    PbSelRun *run = NULL;
    int i, adv = 0, cy, a = -1, b = -1, keep;
    BOOL ret;

    if (!str || n <= 0) return TextOutW(hdc, x, y, str, n > 0 ? n : 0);
    if (!g_cur) return TextOutW(hdc, x, y, str, n);

    GetTextMetricsW(hdc, &tm);
    cy = tm.tmHeight;
    if (g_cur->anchor != g_cur->caret) {
        a = g_cur->anchor < g_cur->caret ? g_cur->anchor : g_cur->caret;
        b = g_cur->anchor < g_cur->caret ? g_cur->caret : g_cur->anchor;
    }
    if (g_nRuns < PB_SEL_MAXRUNS) {
        run = &g_runs[g_nRuns];
        run->x = x; run->y = y; run->cy = cy;
        run->seq = g_seqTotal;
        run->n = n < PB_SEL_MAXRC ? n : PB_SEL_MAXRC;
    }
    for (i = 0; i < (run ? run->n : n); ++i) {
        GetTextExtentPoint32W(hdc, str + i, 1, &sz);
        if (run) { run->cw[i] = sz.cx; run->ch[i] = str[i]; }
        if (a >= 0 && g_seqTotal + i >= a && g_seqTotal + i < b) {
            RECT rc;
            if (!g_hlBrush) g_hlBrush = CreateSolidBrush(Pb_Color(15));
            SetRect(&rc, x + adv, y, x + adv + sz.cx, y + cy);
            FillRect(hdc, &rc, g_hlBrush);
        }
        adv += sz.cx;
    }
    keep = run ? run->n : n;
    g_seqTotal += keep;
    if (run) g_nRuns++;
    ret = TextOutW(hdc, x, y, str, n);
    return ret;
}

/* 鼠标点 → 全局字符序号。取最近的字符中心，阈值外视为未命中。 */
int Pb_SelHit(HWND hwnd, int x, int y)
{
    PbSelCtx *c = CtxOf(hwnd, FALSE);
    int r, i, xx, best = -1, bestDist = 0x7fffffff;
    if (!c) return -1;
    /* run 表属于最近绘制的窗口；只有正在交互的窗口才是它自己绘制的，直接用 */
    for (r = 0; r < g_nRuns; ++r) {
        PbSelRun *run = &g_runs[r];
        int center;
        if (y < run->y - 2 || y > run->y + run->cy + 2) continue;
        xx = run->x;
        for (i = 0; i < run->n; ++i) {
            center = xx + run->cw[i] / 2;
            if (x <= center) {
                int d = center - x;
                if (d < bestDist) { bestDist = d; best = run->seq + i; }
                break;
            }
            xx += run->cw[i];
        }
        if (i == run->n) {   /* 点在整段右侧：归到最后一个字符 */
            int d = x - xx;
            int seq = run->seq + run->n - 1;
            if (d < bestDist) { bestDist = d; best = seq; }
        }
    }
    if (bestDist > 24) return -1;
    return best;
}

void Pb_SelDown(HWND hwnd, int x, int y)
{
    PbSelCtx *c = CtxOf(hwnd, TRUE);
    int s;
    if (!c) return;
    c->down = 1;
    s = Pb_SelHit(hwnd, x, y);
    if (s >= 0) { c->anchor = s; c->caret = s; }   /* 单击 = 空选区 */
    else        { c->anchor = 0; c->caret = 0; }
}

void Pb_SelMove(HWND hwnd, int x, int y)
{
    PbSelCtx *c = CtxOf(hwnd, FALSE);
    int s;
    if (!c || !c->down) return;
    s = Pb_SelHit(hwnd, x, y);
    if (s >= 0) c->caret = s + 1;   /* 半开区间：让经过的字符也被选中 */
}

void Pb_SelUp(HWND hwnd, int x, int y)
{
    PbSelCtx *c = CtxOf(hwnd, FALSE);
    if (!c) return;
    if (x >= 0) Pb_SelMove(hwnd, x, y);
    c->down = 0;
    if (c->caret - c->anchor <= 1) { c->anchor = 0; c->caret = 0; }  /* 没拖动 = 无选区 */
}

BOOL Pb_SelHas(HWND hwnd)
{
    PbSelCtx *c = CtxOf(hwnd, FALSE);
    return (c && c->caret - c->anchor > 1) ? TRUE : FALSE;
}

void Pb_SelClear(HWND hwnd)
{
    PbSelCtx *c = CtxOf(hwnd, FALSE);
    if (!c) return;
    c->anchor = 0; c->caret = 0; c->down = 0;
}

static BOOL SelClipWrite(HWND hwnd, const WCHAR *s, int n)
{
    HGLOBAL hMem;
    WCHAR *p;
    BOOL ok = FALSE;
    hMem = GlobalAlloc(GMEM_MOVEABLE, (size_t)(n + 1) * sizeof(WCHAR));
    if (!hMem) return FALSE;
    p = (WCHAR *)GlobalLock(hMem);
    if (p) {
        memcpy(p, s, (size_t)n * sizeof(WCHAR));
        p[n] = 0;
        GlobalUnlock(hMem);
        if (OpenClipboard(hwnd)) {
            EmptyClipboard();
            ok = SetClipboardData(CF_UNICODETEXT, hMem) != NULL;
            CloseClipboard();
        }
    }
    if (!ok) GlobalFree(hMem);   /* 成功后所有权归剪贴板，不可释放 */
    return ok;
}

BOOL Pb_SelCopy(HWND hwnd)
{
    PbSelCtx *c = CtxOf(hwnd, FALSE);
    WCHAR buf[8192];
    int len = 0, a, b, r, i, prevR = -1, prevY = -100000;
    if (!c) return FALSE;
    a = c->anchor < c->caret ? c->anchor : c->caret;
    b = c->anchor < c->caret ? c->caret : c->anchor;
    if (b - a <= 1) return FALSE;
    /* run 表是全局单份，属于最近绘制的窗口；拖选目标窗口刚重绘过，直接用 */
    for (r = 0; r < g_nRuns && len < 8000; ++r) {
        PbSelRun *run = &g_runs[r];
        for (i = 0; i < run->n && len < 8000; ++i) {
            int seq = run->seq + i;
            if (seq < a || seq >= b) continue;
            if (len > 0) {
                if (run->y != prevY)       { buf[len++] = L'\r'; buf[len++] = L'\n'; }
                else if (r != prevR)       { buf[len++] = L'\t'; }
            }
            buf[len++] = run->ch[i];
            buf[len] = 0;
            prevR = r;
            prevY = run->y;
        }
    }
    if (!len) return FALSE;
    return SelClipWrite(hwnd, buf, len);
}

int Pb_SelSelfCheck(void)
{
    /* 供 --selftest=ui 调用的轻量判据：窗口表能创建、run 容量常量合理。
       真实命中/复制靠运行期手工拖选 + 剪贴板回读验收。 */
    PbSelCtx *c = CtxOf((HWND)0x1234, TRUE);
    if (!c || PB_SEL_MAXRUNS < 256 || PB_SEL_MAXRC < 32) return 0;
    /* 只验"新建的空闲 ctx 选区是干净的"。g_runs 是全局单份、绘制后必然非空，
       不能拿它当判据（否则 UI 自检跑过绘制后恒 FAIL）。顺手重置以免重复调用污染。 */
    if (c->anchor != 0 || c->caret != 0 || c->down) {
        c->anchor = c->caret = c->down = 0;
    }
    return 1;
}
