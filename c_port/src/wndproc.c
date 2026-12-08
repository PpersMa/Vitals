/* 详情窗消息分支：绘制/按钮四态/排序筛选/滚动/选择/复制
   行为逐条对齐 netspeed_lite.py :2049-2263 */
#include "pulsebar.h"
#include <commctrl.h>
#include <tlhelp32.h>
#include <shlobj.h>     /* ILCreateFromPathW / SHOpenFolderAndSelectItems */
#include <wincrypt.h>   /* SHA256：VirusTotal 查文件用（advapi32，已链接） */

#define PB_BTN_PROP L"PbBtnOld"

LRESULT CALLBACK Pb_BtnProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

static PbApp *Pb_AppOf(HWND hwnd)
{
    PbPane *p = (PbPane *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    return p ? (PbApp *)p->app : NULL;
}

static PbPane *Pb_PaneOf(PbApp *app, HWND hwnd)
{
    int i;
    if (!app) return NULL;
    for (i = 0; i < 2; ++i) if (app->panes[i].hwnd == hwnd) return &app->panes[i];
    return NULL;
}

/* ---------- owner-draw 按钮 ---------- */
void Pb_AttachButtonProc(PbApp *app, HWND btn)
{
    WNDPROC old = (WNDPROC)SetWindowLongPtrW(btn, GWLP_WNDPROC, (LONG_PTR)Pb_BtnProc);
    /* 不能把 app 塞进按钮的 GWLP_USERDATA：标准 Button 控件自己会用这个槽，
       实测 WM_PAINT 时读回来是垃圾指针（0xC000041D）。改从父窗口的 pane 反查。 */
    (void)app;
    if (old) SetPropW(btn, PB_BTN_PROP, (HANDLE)old);
}

static int Pb_BtnIndex(PbPane *pane, int ctlId)
{
    if (ctlId >= PB_ID_SORT_BASE && ctlId < PB_ID_SORT_BASE + PB_SORT_N)
        return ctlId - PB_ID_SORT_BASE;
    if (ctlId >= PB_ID_FILTER_BASE && ctlId < PB_ID_FILTER_BASE + PB_FILTER_N)
        return PB_SORT_N + (ctlId - PB_ID_FILTER_BASE);
    return -1;
}

LRESULT CALLBACK Pb_BtnProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WNDPROC old = (WNDPROC)GetPropW(hwnd, PB_BTN_PROP);
    PbPane *pane = (PbPane *)GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA);
    PbApp *app = (pane && pane->app) ? (PbApp *)pane->app : NULL;

    if (pane) {
        int id = GetDlgCtrlID(hwnd);
        int idx = Pb_BtnIndex(pane, id);
        if (idx >= 0) {
            switch (msg) {
            case WM_MOUSEMOVE:
                if (pane->btnState[idx] != 2 && pane->btnState[idx] != 1) {
                    pane->btnState[idx] = 1;
                    pane->hoverBtn = idx;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                {
                    TRACKMOUSEEVENT tme;
                    ZeroMemory(&tme, sizeof(tme));
                    tme.cbSize = sizeof(tme);
                    tme.dwFlags = TME_LEAVE;
                    tme.hwndTrack = hwnd;
                    TrackMouseEvent(&tme);
                }
                break;
            case WM_MOUSELEAVE:
                if (pane->btnState[idx] == 1) {
                    pane->btnState[idx] = 0;
                    if (pane->hoverBtn == idx) pane->hoverBtn = -1;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            case WM_LBUTTONDOWN:
                pane->btnState[idx] = 2;
                InvalidateRect(hwnd, NULL, FALSE);
                break;
            case WM_LBUTTONUP:
                pane->btnState[idx] = 1;
                InvalidateRect(hwnd, NULL, FALSE);
                break;
            default:
                break;
            }
        }
    }
    if (old) return CallWindowProcW(old, hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void Pb_DrawButton(PbApp *app, PbPane *pane, DRAWITEMSTRUCT *dis)
{
    int idx = Pb_BtnIndex(pane, (int)dis->CtlID);
    int state, selected = 0, desc = -1;
    int l, t, r, b, w, h;
    HBRUSH fill; COLORREF txt; HPEN pen;
    const WCHAR *label = L"";
    int s = Pb_S(app, 1);

    if (idx < 0) return;
    state = pane->btnState[idx];
    if (idx < PB_SORT_N) {
        /* 排序键标签与建按钮时同源（NET_SORT_KEYS / MACH_SORT_KEYS :383-388），
           不能拿表格列定义顶替：列序是 PID/进程/↓实时…，键序是 ↓实时/…/PID */
        label = Pb_SortLabel(pane->kind, idx);
        selected = (pane->sortKey == idx);
        if (selected) desc = pane->sortDesc;
    } else {
        static const WCHAR *filters[3] = { L"全部", L"活跃", L"未识别" };
        int f = idx - PB_SORT_N;
        label = filters[f];
        selected = (pane->filterMode == f);
    }

    if (state == 2)           { fill = app->brushes[PB_BR_GROUP];  txt = Pb_Color(4); pen = app->pens[2]; }
    else if (selected)        { fill = app->brushes[PB_BR_SEL];    txt = Pb_Color(4); pen = app->pens[2]; }
    else if (state == 1)      { fill = app->brushes[PB_BR_STROKE]; txt = Pb_Color(4); pen = app->pens[0]; }
    else                      { fill = app->brushes[PB_BR_CARD];   txt = Pb_Color(5); pen = app->pens[2]; }

    l = dis->rcItem.left; t = dis->rcItem.top;
    r = dis->rcItem.right; b = dis->rcItem.bottom;
    w = r - l; h = b - t;

    {
        HPEN op = (HPEN)SelectObject(dis->hDC, pen);
        HBRUSH ob = (HBRUSH)SelectObject(dis->hDC, fill);
        RoundRect(dis->hDC, l, t, r, b, Pb_S(app, 8), Pb_S(app, 8));
        SelectObject(dis->hDC, op);
        SelectObject(dis->hDC, ob);
    }

    SetBkMode(dis->hDC, TRANSPARENT);
    SelectObject(dis->hDC, app->fonts[PB_F_NOTE]);
    SetTextColor(dis->hDC, txt);
    {
        SIZE sz;
        int aw = (desc >= 0) ? Pb_S(app, 11) : 0;
        int x0, ty;
        GetTextExtentPoint32W(dis->hDC, label, (int)wcslen(label), &sz);
        x0 = l + (w - sz.cx - aw) / 2;
        ty = t + (h - sz.cy) / 2;
        TextOutW(dis->hDC, x0, ty, label, (int)wcslen(label));
        if (desc >= 0) {
            POINT pts[3];
            int ax = x0 + sz.cx + Pb_S(app, 4);
            int ay = t + (h - Pb_S(app, 5)) / 2;
            HPEN p0;
            HBRUSH b0;
            if (desc) {
                pts[0].x = ax;          pts[0].y = ay;
                pts[1].x = ax + Pb_S(app, 6); pts[1].y = ay;
                pts[2].x = ax + Pb_S(app, 3); pts[2].y = ay + Pb_S(app, 4);
            } else {
                pts[0].x = ax;          pts[0].y = ay + Pb_S(app, 4);
                pts[1].x = ax + Pb_S(app, 6); pts[1].y = ay + Pb_S(app, 4);
                pts[2].x = ax + Pb_S(app, 3); pts[2].y = ay;
            }
            p0 = (HPEN)SelectObject(dis->hDC, app->pens[2]);
            b0 = (HBRUSH)SelectObject(dis->hDC, app->brushes[PB_BR_TEXT]);
            Polygon(dis->hDC, pts, 3);
            SelectObject(dis->hDC, p0);
            SelectObject(dis->hDC, b0);
        }
    }
}

/* ---------- 状态变更 ---------- */
static void Pb_InvalidateButtons(PbPane *pane)
{
    int i;
    for (i = 0; i < pane->nSort; ++i) if (pane->sortBtn[i]) InvalidateRect(pane->sortBtn[i], NULL, FALSE);
    for (i = 0; i < pane->nFilter; ++i) if (pane->filterBtn[i]) InvalidateRect(pane->filterBtn[i], NULL, FALSE);
}

static void Pb_TableChanged(PbApp *app, PbPane *pane)
{
    Pb_PaneClearSel(pane);
    pane->hoverRow = -1;
    Pb_TableBuildView(app, pane);
    InvalidateRect(pane->hwnd, NULL, TRUE);
}

static void Pb_OnSort(PbApp *app, PbPane *pane, int i)
{
    if (i < 0 || i >= pane->nSort) return;
    if (i == pane->sortKey) pane->sortDesc = !pane->sortDesc;
    else { pane->sortKey = i; pane->sortDesc = 1; }
    Pb_InvalidateButtons(pane);
    Pb_TableChanged(app, pane);
}

static void Pb_OnFilter(PbApp *app, PbPane *pane, int i)
{
    if (i < 0 || i >= pane->nFilter) return;
    pane->filterMode = (pane->filterMode == i) ? 0 : i;
    Pb_InvalidateButtons(pane);
    Pb_TableChanged(app, pane);
}

/* ---------- P4：进程行右键 ----------
   三项都要落到"具体这一个进程"上，所以入口只认 PID；
   拿不到映像路径（受保护进程/已退出）时只灰掉"打开文件位置"，另两项照常可用。 */
#define PB_ROW_MENU_OPEN    1001
#define PB_ROW_MENU_TASKMGR 1002
#define PB_ROW_MENU_FW      1003
#define PB_ROW_MENU_ONLYPID 1004

static BOOL Pb_ProcImagePath(DWORD pid, WCHAR *out, DWORD cch)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    DWORD  n = cch;
    BOOL   ok;

    if (!h) {
        Pb_Trace(L"procpath: pid=%lu open_fail=%lu", (unsigned long)pid,
                 (unsigned long)GetLastError());
        return FALSE;
    }
    ok = QueryFullProcessImageNameW(h, 0, out, &n);
    if (!ok) {
        Pb_Trace(L"procpath: pid=%lu query_fail=%lu", (unsigned long)pid,
                 (unsigned long)GetLastError());
        out[0] = 0;
    }
    CloseHandle(h);
    return ok;
}

/* 受保护进程连 QUERY_LIMITED 都拒（实测 PID 14640 就是），但进程快照只读系统
   数据、不打开目标进程，能拿到 exe 名。菜单标题用它兜底，不显示"?"。 */
static BOOL Pb_ProcNameSnap(DWORD pid, WCHAR *out, DWORD cch)
{
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe;
    BOOL ok = FALSE;

    if (s == INVALID_HANDLE_VALUE) {
        Pb_Trace(L"procname: pid=%lu snap_fail=%lu", (unsigned long)pid,
                 (unsigned long)GetLastError());
        return FALSE;
    }
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(s, &pe)) {
        do {
            if (pe.th32ProcessID == pid) {
                wcsncpy(out, pe.szExeFile, cch - 1);
                out[cch - 1] = 0;
                ok = TRUE;
                break;
            }
        } while (Process32NextW(s, &pe));
    }
    CloseHandle(s);
    if (!ok) Pb_Trace(L"procname: pid=%lu not_found", (unsigned long)pid);
    return ok;
}

/* ---------- 方案 A：右键就是操作入口，不依赖外部工具 ----------
   2026-12-09 定案：Win10 没有可靠的「外部工具定位」路径——taskmgr 无 PID 参数
   也没有搜索框，procexp 的 /s: 与 Filter 框实测都不接受程序化输入。
   但用户真实诉求只有两件：「方便直接关」「查资料」，两件都不需要跳转。
   所以把动作放在自己的菜单里：结束进程 / 搜索 / VirusTotal / 文件属性 / 复制。
   全部本地 API，不依赖任何第三方程序行为，失败也一定看得见。 */

#define PB_ROW_MENU_COPYPID  1005
#define PB_ROW_MENU_COPYPATH 1006
#define PB_ROW_MENU_KILL     1007
#define PB_ROW_MENU_SEARCH   1008
#define PB_ROW_MENU_VT       1009
#define PB_ROW_MENU_PROPS    1010

#define PB_HASH_CHUNK (64 * 1024)

static BOOL Pb_CopyText(HWND owner, const WCHAR *s)
{
    size_t n = wcslen(s);
    HGLOBAL hm = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)(n + 1) * sizeof(WCHAR));
    BOOL ok = FALSE;

    if (!hm) return FALSE;
    {
        WCHAR *p = (WCHAR *)GlobalLock(hm);
        if (p) {
            memcpy(p, s, (n + 1) * sizeof(WCHAR));
            GlobalUnlock(hm);
            if (OpenClipboard(owner)) {
                EmptyClipboard();
                ok = SetClipboardData(CF_UNICODETEXT, hm) != NULL;
                CloseClipboard();
            }
        }
        if (!ok) GlobalFree(hm);
    }
    return ok;
}

/* UTF-8 百分号编码：搜索词里可能有空格或中文，直接拼 URL 会断 */
static void Pb_UrlEncode(const WCHAR *in, WCHAR *out, int cch)
{
    static const char *hexd = "0123456789ABCDEF";
    char u8[512];
    int n, i, o = 0;

    n = WideCharToMultiByte(CP_UTF8, 0, in, -1, u8, (int)sizeof(u8), NULL, NULL);
    if (n <= 1) {
        wcsncpy(out, in, (size_t)(cch - 1));
        out[cch - 1] = 0;
        return;
    }
    for (i = 0; i < n - 1 && o < cch - 4; ++i) {
        unsigned char c = (unsigned char)u8[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (WCHAR)c;
        } else {
            out[o++] = L'%';
            out[o++] = (WCHAR)hexd[c >> 4];
            out[o++] = (WCHAR)hexd[c & 15];
        }
    }
    out[o] = 0;
}

/* 整文件 SHA256。大文件要读满，必须放后台线程，否则界面卡住。
   同时对外开放：main.c 的 --hashfile= 用它自证（与 certutil 对账）。 */
BOOL Pb_FileSha256(const WCHAR *path, WCHAR *hex, int cch)
{
    HCRYPTPROV prov = 0;
    HCRYPTHASH hash = 0;
    HANDLE f = INVALID_HANDLE_VALUE;
    BYTE *buf = NULL;
    BYTE digest[32];
    DWORD rd = 0, dlen = 32;
    BOOL ok = FALSE, readOk = TRUE;
    int i;

    if (cch < 65) return FALSE;
    if (!CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT))
        return FALSE;
    if (!CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash)) {
        CryptReleaseContext(prov, 0);
        return FALSE;
    }
    f = CreateFileW(path, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) goto done;
    buf = (BYTE *)malloc(PB_HASH_CHUNK);
    if (!buf) goto done;
    for (;;) {
        if (!ReadFile(f, buf, PB_HASH_CHUNK, &rd, NULL)) { readOk = FALSE; break; }
        if (rd == 0) break;
        if (!CryptHashData(hash, buf, rd, 0)) { readOk = FALSE; break; }
    }
    if (readOk && CryptGetHashParam(hash, HP_HASHVAL, digest, &dlen, 0)) {
        for (i = 0; i < 32; ++i)
            swprintf(hex + i * 2, (size_t)(cch - i * 2), L"%02x", digest[i]);
        ok = TRUE;
    }
done:
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    free(buf);
    if (hash) CryptDestroyHash(hash);
    if (prov) CryptReleaseContext(prov, 0);
    return ok;
}

typedef struct { WCHAR path[MAX_PATH]; WCHAR name[260]; } PbHashJob;

/* 算完直接开浏览器。失败时退回搜索该文件名，不让用户点完什么也没发生。 */
static DWORD WINAPI Pb_HashThread(LPVOID param)
{
    PbHashJob *j = (PbHashJob *)param;
    WCHAR hex[80], url[320], enc[512];

    if (Pb_FileSha256(j->path, hex, 80)) {
        swprintf(url, 320, L"https://www.virustotal.com/gui/file/%s", hex);
        ShellExecuteW(NULL, L"open", url, NULL, NULL, SW_SHOWNORMAL);
    } else {
        Pb_UrlEncode(j->name, enc, 512);
        swprintf(url, 320, L"https://www.bing.com/search?q=%s", enc);
        ShellExecuteW(NULL, L"open", url, NULL, NULL, SW_SHOWNORMAL);
    }
    free(j);
    return 0;
}

/* 结束进程的纯逻辑：不弹框、不碰界面，便于自检直接调用。
   返回 TRUE=已发出终止；FALSE 时 msg 是可直接展示的原因。
   权限边界：同用户普通进程直接成功；System / 其他用户 / 受保护进程返回 5；
   PPL（csrss、services 等）即使管理员也拒绝——内核保护，只能如实报错。 */
BOOL Pb_KillProcess(DWORD pid, WCHAR *msg, int cch)
{
    HANDLE h;
    BOOL ok;
    DWORD err;

    if (pid == 0 || pid == 4) {
        wcsncpy(msg, L"空闲 / 系统进程不可结束", (size_t)(cch - 1));
        msg[cch - 1] = 0;
        return FALSE;
    }
    h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (!h) {
        err = GetLastError();
        swprintf(msg, (size_t)cch, L"结束失败 \x00B7 拒绝访问(%lu) \x00B7 受保护进程",
                 (unsigned long)err);
        return FALSE;
    }
    ok = TerminateProcess(h, 1);
    err = ok ? 0 : GetLastError();
    CloseHandle(h);
    if (ok) {
        swprintf(msg, (size_t)cch, L"已结束 PID %lu", (unsigned long)pid);
        return TRUE;
    }
    swprintf(msg, (size_t)cch, L"结束失败 \x00B7 错误码 %lu", (unsigned long)err);
    return FALSE;
}

/* 菜单入口：确认 → 执行 → 写状态栏。危险项必须二次确认，默认按钮为「否」。 */
static void Pb_KillProc(PbApp *app, HWND owner, DWORD pid, const WCHAR *name)
{
    WCHAR msg[360], res[64];
    BOOL ok;

    swprintf(msg, 360,
             L"结束 %s（PID %lu）？\n\n该进程未保存的数据会丢失。\n"
             L"系统保护的进程会拒绝操作。",
             (name && name[0]) ? name : L"该进程", (unsigned long)pid);
    if (MessageBoxW(owner, msg, L"确认结束进程",
                    MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES)
        return;

    ok = Pb_KillProcess(pid, res, 64);
    wcsncpy(app->copyMsg, res, 63);
    app->copyMsg[63] = 0;
    app->copyMsgTick = GetTickCount64();
    Pb_Trace(L"row menu kill: pid=%lu ok=%d msg=%s",
             (unsigned long)pid, ok ? 1 : 0, res);
}

void Pb_RowMenuShow(PbApp *app, PbPane *pane, int viewRow, POINT pt)
{
    HMENU menu;
    DWORD pid = Pb_TableRowPid(app, pane, viewRow);
    WCHAR name[260] = L"", path[MAX_PATH] = L"", title[320];
    UINT  cmd;

    if (!app || !pane || !pid) return;
    Pb_ProcImagePath(pid, path, MAX_PATH);
    Pb_CellText(app, pane, pane->view[viewRow], "name", name, 260);
    /* 连接行的 name 由 netmon 填，取不到时写的是 "?"（ACCESS_DENIED）或
       "(已退出)"——不是空串，所以不能只判 name[0]。这三种情况都重取：
       先用映像路径的文件名，再退到进程快照（快照不打开目标进程，会话 0 也读得到）。 */
    if (!name[0] || !wcscmp(name, L"?") || !wcscmp(name, L"(已退出)")) {
        WCHAR nm[260] = L"";
        name[0] = 0;
        if (path[0]) {
            const WCHAR *b = wcsrchr(path, L'\\');
            wcsncpy(name, b ? b + 1 : path, 259);
            name[259] = 0;
        }
        if (!name[0] && Pb_ProcNameSnap(pid, nm, 260)) {
            wcsncpy(name, nm, 259);
            name[259] = 0;
        }
        if (!name[0]) wcscpy(name, L"(未知进程)");
    }

    menu = CreatePopupMenu();
    if (!menu) return;
    /* 标题带上"受保护进程"：以管理员身份跑的进程（cpolar / steamcommunity_302 等）
       拒绝 PROCESS_QUERY_LIMITED，路径拿不到，"打开位置"只能灰掉。
       不写这一句用户只会以为功能坏了（19:37 实测整屏提权进程全是 err=5）。 */
    swprintf(title, 320, L"%s  ·  PID %lu%s", name[0] ? name : L"?", (unsigned long)pid,
             path[0] ? L"" : L"  ·  受保护进程");
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, title);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING | (path[0] ? 0U : MF_GRAYED),
                PB_ROW_MENU_OPEN, L"打开文件所在位置");
    AppendMenuW(menu, MF_STRING | (path[0] ? 0U : MF_GRAYED),
                PB_ROW_MENU_COPYPATH, L"复制完整路径");
    {
        WCHAR cpid[64];
        swprintf(cpid, 64, L"复制 PID \x00B7 %lu", (unsigned long)pid);
        AppendMenuW(menu, MF_STRING, PB_ROW_MENU_COPYPID, cpid);
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    /* 查资料：搜索 / VirusTotal / 属性，三项都不离开本程序即可发起 */
    {
        WCHAR s1[100];
        swprintf(s1, 100, L"在网上搜索 %s", name[0] ? name : L"此进程");
        AppendMenuW(menu, MF_STRING, PB_ROW_MENU_SEARCH, s1);
    }
    AppendMenuW(menu, MF_STRING | (path[0] ? 0U : MF_GRAYED),
                PB_ROW_MENU_VT, L"VirusTotal 查此文件（SHA256）");
    AppendMenuW(menu, MF_STRING | (path[0] ? 0U : MF_GRAYED),
                PB_ROW_MENU_PROPS, L"文件属性（签名 / 版本）");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    /* 「只看此进程」优先于跳外部工具：列表过滤在我们自己手里，一定生效。
       procexp 的 /s: 与 Filter 框实测都不接受程序化输入（2026-12-08 四次实验），
       所以真正的「定位」得由本程序自己完成。 */
    if (pane->kind == PB_KIND_NET) {
        if (pane->pidFilter == pid) {
            AppendMenuW(menu, MF_STRING, PB_ROW_MENU_ONLYPID, L"恢复显示全部进程");
        } else {
            WCHAR only[64];
            swprintf(only, 64, L"只看此进程 \x00B7 PID %lu", (unsigned long)pid);
            AppendMenuW(menu, MF_STRING, PB_ROW_MENU_ONLYPID, only);
        }
    }
    AppendMenuW(menu, MF_STRING, PB_ROW_MENU_TASKMGR, L"定位进程\x2026（Process Explorer / 任务管理器）");
    /* wf.msc 是整机规则表，没法定位到某一条；这项只是带着 pid 跳过去，
       文案里写清"需管理员权限"，不让用户以为能一步跳到该进程的规则行。 */
    AppendMenuW(menu, MF_STRING, PB_ROW_MENU_FW, L"该进程防火墙规则\x2026");
    /* 危险项固定放最下，且带 …（后面有确认框），避免顺手点错杀进程 */
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, PB_ROW_MENU_KILL, L"结束此进程\x2026");

    cmd = (UINT)TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD,
                               pt.x, pt.y, 0, pane->hwnd, NULL);
    DestroyMenu(menu);
    /* 不补这一条时菜单可能不消失（TrackPopupMenu 的已知要求） */
    PostMessageW(pane->hwnd, WM_NULL, 0, 0);

    if (cmd == PB_ROW_MENU_OPEN && path[0]) {
        /* 不用 explorer.exe /select,"path"：那条路靠 DDE 通知已有实例，
           实测 rc>32 但窗口没出现（19:42 用真实鼠标点过，enumwin 找不到新窗口）。
           ILCreateFromPathW + SHOpenFolderAndSelectItems 是官方做法，不依赖 DDE。 */
        {
            LPITEMIDLIST pidl = ILCreateFromPathW(path);
            HRESULT hr = E_FAIL;
            if (pidl) {
                hr = SHOpenFolderAndSelectItems(pidl, 0, NULL, 0);
                ILFree(pidl);
            }
            if (FAILED(hr)) {
                WCHAR arg[MAX_PATH + 16];
                swprintf(arg, MAX_PATH + 16, L"/select,\"%s\"", path);
                ShellExecuteW(NULL, L"open", L"explorer.exe", arg, NULL, SW_SHOWNORMAL);
            }
            Pb_Trace(L"row menu open: pid=%lu hr=0x%08lX", (unsigned long)pid,
                     (unsigned long)hr);
        }
    } else if (cmd == PB_ROW_MENU_COPYPID) {
        WCHAR num[24];
        swprintf(num, 24, L"%lu", (unsigned long)pid);
        if (Pb_CopyText(pane->hwnd, num))
            swprintf(app->copyMsg, 64, L"已复制 PID %lu", (unsigned long)pid);
        else
            wcscpy(app->copyMsg, L"复制 PID 失败 \x00B7 剪贴板被占用");
        app->copyMsgTick = GetTickCount64();
    } else if (cmd == PB_ROW_MENU_COPYPATH && path[0]) {
        if (Pb_CopyText(pane->hwnd, path)) wcscpy(app->copyMsg, L"已复制完整路径");
        else                               wcscpy(app->copyMsg, L"复制路径失败 \x00B7 剪贴板被占用");
        app->copyMsgTick = GetTickCount64();
    } else if (cmd == PB_ROW_MENU_SEARCH) {
        WCHAR enc[512], url[640];
        if (!name[0]) swprintf(name, 260, L"%lu", (unsigned long)pid);
        Pb_UrlEncode(name, enc, 512);
        swprintf(url, 640, L"https://www.bing.com/search?q=%s", enc);
        if ((INT_PTR)ShellExecuteW(NULL, L"open", url, NULL, NULL, SW_SHOWNORMAL) <= 32) {
            wcscpy(app->copyMsg, L"打不开浏览器 \x00B7 请检查默认浏览器");
            app->copyMsgTick = GetTickCount64();
        }
        Pb_Trace(L"row menu search: pid=%lu q=%s", (unsigned long)pid, name);
    } else if (cmd == PB_ROW_MENU_VT && path[0]) {
        /* 大文件读满才出哈希，必须后台算，否则点一下界面卡几秒 */
        PbHashJob *job = (PbHashJob *)malloc(sizeof(PbHashJob));
        if (job) {
            HANDLE th;
            wcsncpy(job->path, path, MAX_PATH - 1);
            job->path[MAX_PATH - 1] = 0;
            wcsncpy(job->name, name, 259);
            job->name[259] = 0;
            th = CreateThread(NULL, 0, Pb_HashThread, job, 0, NULL);
            if (th) {
                CloseHandle(th);
                wcscpy(app->copyMsg, L"正在计算 SHA256 \x00B7 完成后打开 VirusTotal");
            } else {
                free(job);
                wcscpy(app->copyMsg, L"无法启动计算线程");
            }
        } else {
            wcscpy(app->copyMsg, L"内存不足 \x00B7 无法计算哈希");
        }
        app->copyMsgTick = GetTickCount64();
    } else if (cmd == PB_ROW_MENU_PROPS && path[0]) {
        /* 打开文件属性页：签名者、版本、大小一次看全，比我们自己拼字段可信 */
        SHELLEXECUTEINFOW sei;
        ZeroMemory(&sei, sizeof(sei));
        sei.cbSize = sizeof(sei);
        sei.fMask  = SEE_MASK_INVOKEIDLIST;
        sei.lpVerb = L"properties";
        sei.lpFile = path;
        sei.nShow  = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&sei)) {
            wcscpy(app->copyMsg, L"打不开文件属性");
            app->copyMsgTick = GetTickCount64();
        }
        Pb_Trace(L"row menu props: pid=%lu", (unsigned long)pid);
    } else if (cmd == PB_ROW_MENU_KILL) {
        Pb_KillProc(app, pane->hwnd, pid, name);
    } else if (cmd == PB_ROW_MENU_ONLYPID) {
        /* 这是唯一 100% 生效的「定位」：过滤发生在自己的视图里，不依赖任何外部程序 */
        if (pane->pidFilter == pid) {
            pane->pidFilter = 0;
            wcscpy(app->copyMsg, L"已恢复显示全部进程");
        } else {
            pane->pidFilter = pid;
            swprintf(app->copyMsg, 64, L"只看 PID %lu \x00B7 右键可恢复全部",
                     (unsigned long)pid);
        }
        app->copyMsgTick = GetTickCount64();
        pane->scroll = 0;
        Pb_PaneClearSel(pane);
        Pb_TableBuildView(app, pane);
        InvalidateRect(pane->hwnd, NULL, FALSE);
        Pb_Trace(L"row menu only-pid: pid=%lu on=%d view=%d",
                 (unsigned long)pid, pane->pidFilter ? 1 : 0, pane->viewN);
    } else if (cmd == PB_ROW_MENU_TASKMGR) {
        /* 任务管理器定位：先认清能力边界（2026-12-08 实测这台 Win10 19045）：
           - taskmgr 没有任何命令行 PID 参数（微软从未提供）；
           - Win10 任务管理器也没有搜索框（搜索是 Win11 22H2 才加的）。
           所以"打开就精确选中该 PID"在 Win10 + 原版 taskmgr 上不存在可行路径。
           能做的最好两档：
             1) 装了 Process Explorer（Sysinternals）→ procexp /s:<pid> 真定位；
             2) 没装 → 把 PID 复制到剪贴板再打开任务管理器，用户 Ctrl+F 或按 PID 排序即到。
           不做 UI 自动化硬塞：Win10 taskmgr 是提权 + 自绘列表，模拟输入会被 UIPI 挡，
           且版本一变就坏，属于"看着高级实际不可靠"的路子。 */
        {
            WCHAR pe[8][MAX_PATH];
            int k, hit = 0, npe = 0;
            /* 优先同目录 tools\ —— 官方包随身带，用户不用另装 */
            {
                WCHAR self[MAX_PATH];
                DWORD n = GetModuleFileNameW(NULL, self, MAX_PATH);
                if (n > 0 && n < MAX_PATH) {
                    WCHAR *s = wcsrchr(self, L'\\');
                    if (s) {
                        *s = 0;
                        swprintf(pe[npe++], MAX_PATH, L"%s\\tools\\procexp64.exe", self);
                        swprintf(pe[npe++], MAX_PATH, L"%s\\procexp64.exe", self);
                        swprintf(pe[npe++], MAX_PATH, L"%s\\tools\\procexp.exe", self);
                        swprintf(pe[npe++], MAX_PATH, L"%s\\procexp.exe", self);
                    }
                }
            }
            wcscpy(pe[npe++], L"C:\\Program Files\\SysinternalsSuite\\procexp64.exe");
            wcscpy(pe[npe++], L"C:\\Program Files\\SysinternalsSuite\\procexp.exe");
            wcscpy(pe[npe++], L"C:\\Program Files (x86)\\SysinternalsSuite\\procexp.exe");
            wcscpy(pe[npe++], L"C:\\Windows\\procexp.exe");
            for (k = 0; k < npe; ++k) {
                if (GetFileAttributesW(pe[k]) == INVALID_FILE_ATTRIBUTES) continue;
                {
                    /* procexp 的选择参数是 /s:<PID>（不是 /select）。
                       写成 /select 会弹出 "Usage: Process Explorer ... /s:<PID>"
                       的用法框——2026-12-08 实测踩过。 */
                    WCHAR arg[64];
                    swprintf(arg, 64, L"/s:%lu", (unsigned long)pid);
                    ShellExecuteW(NULL, L"open", pe[k], arg, NULL, SW_SHOWNORMAL);
                    /* procexp 只能「选中并滚动到该行」，没有命令行填搜索框的能力。
                       状态栏把这点说清楚，否则用户会盯着空白的 Filter 框以为没生效。 */
                    swprintf(app->copyMsg, 64,
                             L"已定位 PID %lu \x00B7 Process Explorer 会滚动并高亮该行",
                             (unsigned long)pid);
                    app->copyMsgTick = GetTickCount64();
                }
                hit = 1;
                break;
            }
            if (!hit) {
                /* 复制 PID。Win10 任务管理器没有搜索框，只能按 PID 列排序人工找；
                   Win11 22H2 之后有搜索框，可以直接粘。文案不写死版本，两种都说。 */
                WCHAR num[24];
                int n = swprintf(num, 24, L"%lu", (unsigned long)pid);
                HGLOBAL hm = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)(n + 1) * sizeof(WCHAR));
                BOOL copied = FALSE;
                if (hm) {
                    WCHAR *p = (WCHAR *)GlobalLock(hm);
                    if (p) {
                        memcpy(p, num, (size_t)(n + 1) * sizeof(WCHAR));
                        GlobalUnlock(hm);
                        if (OpenClipboard(pane->hwnd)) {
                            EmptyClipboard();
                            copied = SetClipboardData(CF_UNICODETEXT, hm) != NULL;
                            CloseClipboard();
                        }
                        if (!copied) GlobalFree(hm);
                    } else GlobalFree(hm);
                }
                ShellExecuteW(NULL, L"open", L"taskmgr.exe", NULL, NULL, SW_SHOWNORMAL);
                wcscpy(app->copyMsg, copied
                       ? L"已复制 PID \x00B7 按 PID 列排序查找；Win11 可直接粘进搜索框"
                       : L"已打开任务管理器 \x00B7 请按 PID 列排序查找");
                app->copyMsgTick = GetTickCount64();
            }
            Pb_Trace(L"row menu taskmgr: pid=%lu via=%s", (unsigned long)pid,
                     hit ? L"procexp" : L"taskmgr+clip");
        }
    } else if (cmd == PB_ROW_MENU_FW) {
        /* 不再只跳 wf.msc 主界面：自己按 ApplicationName 枚举这个 exe 的规则。
           读规则不需要管理员；只有真正改规则才要。 */
        Pb_FwRuleOpen(app, path, name);
    }
    Pb_Trace(L"row menu: pid=%lu cmd=%u path=%s", (unsigned long)pid, cmd,
             path[0] ? path : L"(none)");
}

/* ---------- 窗口过程 ---------- */
LRESULT CALLBACK Pb_DetailWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    PbApp *app = Pb_AppOf(hwnd);
    PbPane *pane = Pb_PaneOf(app, hwnd);

    switch (msg) {
    case WM_CREATE:
        /* lpCreateParams 是稳定的 PbPane*（app->panes 成员），不能传栈上临时结构 */
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
            (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        if (app && pane) {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            Pb_DetailPaint(hwnd, app, pane, hdc);
            EndPaint(hwnd, &ps);
        } else {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
        }
        return 0;

    case WM_DRAWITEM:
        if (app && pane) {
            InterlockedIncrement(&app->drawItemCount);
            if (wp) Pb_DrawButton(app, pane, (DRAWITEMSTRUCT *)lp);
        }
        return 1;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
        SetBkColor((HDC)wp, Pb_Color(1));
        SetTextColor((HDC)wp, Pb_Color(4));
        return (LRESULT)app->brushes[PB_BR_BG];

    case WM_CTLCOLORBTN:
        SetBkColor((HDC)wp, Pb_Color(2));
        SetTextColor((HDC)wp, Pb_Color(4));
        return (LRESULT)app->brushes[PB_BR_CARD];

    case WM_COMMAND:
        if (!app || !pane) break;
        {
            int code = (int)((wp >> 16) & 0xFFFF);
            int id   = (int)(wp & 0xFFFF);
            if (code == EN_CHANGE && id == PB_ID_SEARCH) {
                WCHAR buf[128];
                int n = GetWindowTextW(pane->hSearch, buf, 128);
                if (n < 0) n = 0;
                buf[n] = 0;
                wcsncpy(pane->search, buf, 127);
                pane->search[127] = 0;
                InterlockedIncrement(&app->editChangeCount);
                Pb_TableChanged(app, pane);
                return 0;
            }
            if (id >= PB_ID_SORT_BASE && id < PB_ID_SORT_BASE + PB_SORT_N) {
                Pb_OnSort(app, pane, id - PB_ID_SORT_BASE);
                return 0;
            }
            if (id >= PB_ID_FILTER_BASE && id < PB_ID_FILTER_BASE + PB_FILTER_N) {
                Pb_OnFilter(app, pane, id - PB_ID_FILTER_BASE);
                return 0;
            }
        }
        break;

    case WM_VSCROLL:
        if (app && pane) {
            int code = (int)(wp & 0xFFFF);
            int vis = Pb_TableVisRows(pane->kind);
            int maxs = pane->viewN - vis;
            int pos = pane->scroll;
            if (maxs < 0) maxs = 0;
            if (code == SB_LINEUP)        pos -= 1;
            else if (code == SB_LINEDOWN) pos += 1;
            else if (code == SB_PAGEUP)   pos -= vis;
            else if (code == SB_PAGEDOWN) pos += vis;
            else if (code == SB_THUMBPOSITION || code == SB_THUMBTRACK)
                                          pos = (int)((wp >> 16) & 0xFFFF);
            else if (code == SB_TOP)      pos = 0;
            else if (code == SB_BOTTOM)   pos = maxs;
            if (pos < 0) pos = 0;
            if (pos > maxs) pos = maxs;
            if (pos != pane->scroll) {
                RECT rr;
                pane->scroll = pos;
                pane->hoverRow = -1;   /* 滚动后旧绝对行号失效 */
                Pb_TableClampScroll(app, pane);
                SetRect(&rr, Pb_S(app, PB_TABLE_X),
                        Pb_S(app, pane->kind == PB_KIND_NET ? PB_TY_NET : PB_TY_MACH),
                        Pb_S(app, PB_TABLE_X + PB_TABLE_W),
                        Pb_S(app, (pane->kind == PB_KIND_NET ? PB_TY_NET : PB_TY_MACH) +
                                  (pane->kind == PB_KIND_NET ? PB_TH_NET : PB_TH_MACH)));
                InvalidateRect(hwnd, &rr, FALSE);
            }
            return 0;
        }
        break;

    case WM_MOUSEWHEEL:
        if (app && pane) {
            int delta = (int)(short)HIWORD(wp);
            int maxs = pane->viewN - Pb_TableVisRows(pane->kind);
            int pos;
            if (maxs < 0) maxs = 0;
            pos = pane->scroll - (delta > 0 ? 3 : -3);
            if (pos < 0) pos = 0;
            if (pos > maxs) pos = maxs;
            if (pos != pane->scroll) {
                RECT rr;
                pane->scroll = pos;
                pane->hoverRow = -1;   /* 滚动后旧绝对行号失效 */
                Pb_TableClampScroll(app, pane);
                SetRect(&rr, Pb_S(app, PB_TABLE_X),
                        Pb_S(app, pane->kind == PB_KIND_NET ? PB_TY_NET : PB_TY_MACH),
                        Pb_S(app, PB_TABLE_X + PB_TABLE_W),
                        Pb_S(app, (pane->kind == PB_KIND_NET ? PB_TY_NET : PB_TY_MACH) +
                                  (pane->kind == PB_KIND_NET ? PB_TH_NET : PB_TH_MACH)));
                InvalidateRect(hwnd, &rr, FALSE);
            }
            return 0;
        }
        break;

    case WM_LBUTTONDOWN:
        if (app && pane) {
            int x = (int)(short)LOWORD(lp);
            int y = (int)(short)HIWORD(lp);
            int ri;
            SetFocus(hwnd);
            Pb_SelDown(hwnd, x, y);   /* 字符拖选起点；单击不产生选区 */
            ri = Pb_TableHitRow(app, pane, y);
            if (ri < 0) {
                if (pane->selCount) {
                    Pb_PaneClearSel(pane);
                    Pb_TableBuildView(app, pane);
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                return 0;
            }
            if (wp & MK_CONTROL) {
                if (pane->sel[ri]) { pane->sel[ri] = 0; --pane->selCount; }
                else               { pane->sel[ri] = 1; ++pane->selCount; }
            } else {
                Pb_PaneClearSel(pane);
                pane->sel[ri] = 1;
                pane->selCount = 1;
            }
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        break;

    case WM_LBUTTONUP:
        if (app && pane) {
            Pb_SelUp(hwnd, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp));
            return 0;
        }
        break;

    case WM_RBUTTONUP:
        if (app && pane) {
            int y  = (int)(short)HIWORD(lp);
            int ri = Pb_TableHitRow(app, pane, y);
            if (ri >= 0) {
                POINT pt;
                if (!pane->sel[ri]) {
                    if (!(GetKeyState(VK_CONTROL) & 0x8000)) Pb_PaneClearSel(pane);
                    pane->sel[ri] = 1;
                    ++pane->selCount;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
                pt.x = (int)(short)LOWORD(lp);
                pt.y = y;
                ClientToScreen(hwnd, &pt);
                SetForegroundWindow(hwnd);
                Pb_RowMenuShow(app, pane, ri, pt);
            }
            return 0;
        }
        break;

    case WM_KEYDOWN:
        if (app && pane) {
            if (wp == VK_ESCAPE && Pb_SelHas(hwnd)) {
                Pb_SelClear(hwnd);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (wp == VK_ESCAPE && pane->selCount) {
                Pb_PaneClearSel(pane);
                Pb_TableBuildView(app, pane);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
            if (wp == VK_APPS) {
                /* 键盘唤起右键菜单：优先选中行，其次悬停行，最后首可见行 */
                int ri = -1, i;
                for (i = 0; i < pane->viewN; ++i)
                    if (pane->sel[i]) { ri = i; break; }
                if (ri < 0 && pane->hoverRow >= 0) ri = pane->hoverRow;
                if (ri < 0 && pane->viewN > 0)     ri = pane->scroll;
                if (ri >= 0 && ri < pane->viewN) {
                    RECT rr;
                    POINT pt;
                    if (!Pb_TableRowRect(app, pane, ri, &rr)) {
                        rr.left = 0; rr.right = Pb_S(app, 160);
                        rr.top = 0;  rr.bottom = Pb_S(app, PB_ROW_H);
                    }
                    if (!pane->sel[ri]) {
                        Pb_PaneClearSel(pane);
                        pane->sel[ri] = 1;
                        ++pane->selCount;
                        InvalidateRect(hwnd, NULL, FALSE);
                    }
                    pt.x = rr.left + Pb_S(app, 24);
                    pt.y = (rr.top + rr.bottom) / 2;
                    ClientToScreen(hwnd, &pt);
                    SetForegroundWindow(hwnd);
                    Pb_RowMenuShow(app, pane, ri, pt);
                }
                return 0;
            }
            if ((wp == 'C' || wp == 'c') && (GetKeyState(VK_CONTROL) & 0x8000)) {
                if (Pb_SelHas(hwnd)) {
                    if (Pb_SelCopy(hwnd)) {
                        wcscpy(app->copyMsg, L"已复制选中文字");
                        app->copyMsgTick = GetTickCount64();
                    }
                } else {
                    Pb_TableCopy(app, pane);   /* 无字符选区：复制整行（原行为） */
                }
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            }
        }
        break;

    case WM_MOUSEMOVE:
        if (app && pane) {
            int x = (int)(short)LOWORD(lp);
            int y = (int)(short)HIWORD(lp);
            int ri;
            if (wp & MK_LBUTTON) {
                Pb_SelMove(hwnd, x, y);   /* 拖选：更新字符选区 */
                InvalidateRect(hwnd, NULL, FALSE);
            }
            ri = Pb_TableHitRow(app, pane, y);
            if (ri != pane->hoverRow) {
                int old = pane->hoverRow;
                pane->hoverRow = ri;
                if (old >= 0) {
                    RECT rr;
                    if (Pb_TableRowRect(app, pane, old, &rr)) InvalidateRect(hwnd, &rr, FALSE);
                }
                if (ri >= 0) {
                    RECT rr;
                    if (Pb_TableRowRect(app, pane, ri, &rr)) InvalidateRect(hwnd, &rr, FALSE);
                }
            }
            {
                TRACKMOUSEEVENT tme;
                ZeroMemory(&tme, sizeof(tme));
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
            }
            return 0;
        }
        break;

    case WM_MOUSELEAVE:
        if (app && pane && pane->hoverRow >= 0) {
            RECT rr;
            int old = pane->hoverRow;
            pane->hoverRow = -1;
            if (Pb_TableRowRect(app, pane, old, &rr)) InvalidateRect(hwnd, &rr, FALSE);
        }
        return 0;

    case WM_DPICHANGED:
        if (app) {
            RECT *pr = (RECT *)lp;
            app->dpi = HIWORD(wp);
            app->dpiScale = (float)app->dpi / 96.0f;
            Pb_FontsDestroy(app);
            Pb_FontsCreate(app, app->dpi);
            if (pane) {
                pane->charW = 0;
                pane->dpi = app->dpi;
            }
            SetWindowPos(hwnd, NULL, pr->left, pr->top,
                         pr->right - pr->left, pr->bottom - pr->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            if (app->hwndBar) InvalidateRect(app->hwndBar, NULL, TRUE);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        break;

    case WM_CLOSE:
        if (app && pane) {
            pane->visible = FALSE;
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        }
        break;

    case WM_DESTROY:
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
