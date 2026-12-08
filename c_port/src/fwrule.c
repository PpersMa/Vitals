/* 该程序的防火墙规则：wf.msc 没有"按程序定位"的入口，只能自己枚举。
   这里用 INetFwPolicy2::Rules 的 _NewEnum 逐条比对 ApplicationName，
   命中的规则在自绘窗口里列出来——这是"指到该项"能做到的最准确形态。
   只读，不改任何规则；需要修改时给一个跳 wf.msc 的按钮。 */
#include "pulsebar.h"
/* netfw.h 用 DEFINE_GUID 声明 CLSID/IID，默认只是 extern；
   定义 INITGUID 让它在本 TU 里落成实体，省掉 -luuid 的依赖。 */
#define INITGUID
#include <initguid.h>
#include <netfw.h>
#include <wchar.h>
#include <stdio.h>

#define FW_MAX_ROWS 64
#define FW_W        980
#define FW_H        470   /* 加宽放端口/地址列，高度不变 */

static HWND    g_fwWnd;
static PbFwRule g_fwRows[FW_MAX_ROWS];
static int     g_fwN = -1;             /* -1 = 还没查过 */
static int     g_fwScanned;
static WCHAR   g_fwPath[MAX_PATH];
static WCHAR   g_fwName[96];

/* netfw.h: INetFwRule::get_Protocol 返回 LONG(6=TCP,17=UDP,256=ANY)；
   端口/地址是 BSTR，空串表示任意。失败一律填 "-" 占位，不编造。 */
static void FwStr(const WCHAR *src, WCHAR *dst, DWORD cch)
{
    if (src && src[0]) wcsncpy(dst, src, cch - 1);
    else wcscpy(dst, L"-");
    dst[cch - 1] = 0;
}
static const WCHAR *FwProtoText(LONG p)
{
    if (p == 6)   return L"TCP";
    if (p == 17)  return L"UDP";
    if (p == 256) return L"ANY";
    return L"?";
}

/* 规则里的 ApplicationName 可能带引号，也可能是 %SystemRoot%\... 形式，
   直接 _wcsicmp 会漏。先规范化再比。 */
static BOOL FwPathMatch(const WCHAR *ruleApp, const WCHAR *exe)
{
    WCHAR buf[MAX_PATH * 2];
    size_t n;
    const WCHAR *p = ruleApp;

    if (!ruleApp || !ruleApp[0]) return FALSE;
    if (*p == L'"') ++p;
    wcsncpy(buf, p, MAX_PATH * 2 - 1);
    buf[MAX_PATH * 2 - 1] = 0;
    n = wcslen(buf);
    if (n && buf[n - 1] == L'"') buf[n - 1] = 0;
    {   /* 规则里的路径也可能出现正斜杠；两边都归一化才比得准 */
        WCHAR *q;
        for (q = buf; *q; ++q) if (*q == L'/') *q = L'\\';
    }
    if (wcschr(buf, L'%')) {
        WCHAR ex[MAX_PATH * 2];
        if (ExpandEnvironmentStringsW(buf, ex, MAX_PATH * 2)) wcscpy(buf, ex);
    }
    return _wcsicmp(buf, exe) == 0;
}

int Pb_FwQuery(const WCHAR *exePath, PbFwRule *out, int cap, int *scanned)
{
    INetFwPolicy2 *pol = NULL;
    INetFwRules   *rules = NULL;
    IUnknown      *unk = NULL;
    IEnumVARIANT  *en = NULL;
    int n = 0;

    if (scanned) *scanned = 0;
    if (!exePath || !exePath[0] || !out || cap <= 0) return 0;
    if (FAILED(CoCreateInstance(&CLSID_NetFwPolicy2, NULL, CLSCTX_INPROC_SERVER,
                                &IID_INetFwPolicy2, (void **)&pol)) || !pol)
        return -1;
    if (FAILED(pol->lpVtbl->get_Rules(pol, &rules)) || !rules) {
        pol->lpVtbl->Release(pol);
        return -1;
    }
    if (SUCCEEDED(rules->lpVtbl->get__NewEnum(rules, &unk)) && unk) {
        if (SUCCEEDED(unk->lpVtbl->QueryInterface(unk, &IID_IEnumVARIANT, (void **)&en)) && en) {
            VARIANT v;
            VariantInit(&v);
            while (n < cap && en->lpVtbl->Next(en, 1, &v, NULL) == S_OK) {
                IDispatch *d = V_DISPATCH(&v);
                INetFwRule *r = NULL;
                if (d && SUCCEEDED(d->lpVtbl->QueryInterface(d, &IID_INetFwRule, (void **)&r)) && r) {
                    BSTR app = NULL, nm = NULL;
                    NET_FW_RULE_DIRECTION dir = NET_FW_RULE_DIR_IN;
                    NET_FW_ACTION act = NET_FW_ACTION_BLOCK;
                    VARIANT_BOOL on = VARIANT_FALSE;
                    r->lpVtbl->get_ApplicationName(r, &app);
                    /* ApplicationName 是完整路径；大小写不敏感比较 */
                    if (scanned) ++*scanned;
                    if (app && app[0] && FwPathMatch(app, exePath)) {
                        r->lpVtbl->get_Name(r, &nm);
                        r->lpVtbl->get_Direction(r, &dir);
                        r->lpVtbl->get_Action(r, &act);
                        r->lpVtbl->get_Enabled(r, &on);
                        {
                            LONG proto = 256;
                            BSTR lp = NULL, rp = NULL, la = NULL, ra = NULL;
                            r->lpVtbl->get_Protocol(r, &proto);
                            r->lpVtbl->get_LocalPorts(r, &lp);
                            r->lpVtbl->get_RemotePorts(r, &rp);
                            r->lpVtbl->get_LocalAddresses(r, &la);
                            r->lpVtbl->get_RemoteAddresses(r, &ra);
                            wcscpy(out[n].proto, FwProtoText(proto));
                            FwStr(lp, out[n].localPorts, 64);
                            FwStr(rp, out[n].remotePorts, 64);
                            FwStr(la, out[n].localAddr, 96);
                            FwStr(ra, out[n].remoteAddr, 96);
                            if (lp) SysFreeString(lp);
                            if (rp) SysFreeString(rp);
                            if (la) SysFreeString(la);
                            if (ra) SysFreeString(ra);
                        }
                        wcsncpy(out[n].name, (nm && nm[0]) ? nm : L"(未命名规则)", 95);
                        out[n].name[95] = 0;
                        out[n].dir     = (int)dir;
                        out[n].action  = (int)act;
                        out[n].enabled = (on == VARIANT_TRUE) ? 1 : 0;
                        ++n;
                    }
                    if (app) SysFreeString(app);
                    if (nm)  SysFreeString(nm);
                    r->lpVtbl->Release(r);
                }
                VariantClear(&v);
                VariantInit(&v);
            }
            VariantClear(&v);
            en->lpVtbl->Release(en);
        }
        if (unk) unk->lpVtbl->Release(unk);
    }
    rules->lpVtbl->Release(rules);
    pol->lpVtbl->Release(pol);
    return n;
}

/* ---------- 自绘窗口 ---------- */
static const WCHAR *FwDirText(int d)    { return d == 1 ? L"入站" : (d == 2 ? L"出站" : L"?"); }
/* NET_FW_ACTION 的枚举是 BLOCK=0 / ALLOW=1（不是 1/2） */
static const WCHAR *FwActText(int a)    { return a == 0 ? L"阻止" : (a == 1 ? L"允许" : L"?"); }

static void FwBtnRect(PbApp *app, HWND h, int which, RECT *out)
{
    RECT rc;
    int cw, ch;
    GetClientRect(h, &rc);
    cw = rc.right;
    ch = rc.bottom;
    if (which == 0) {   /* 打开高级防火墙 */
        SetRect(out, Pb_S(app, 24), ch - Pb_S(app, 22) - Pb_S(app, 30),
                Pb_S(app, 24) + Pb_S(app, 150), ch - Pb_S(app, 22));
    } else {            /* 关闭 */
        SetRect(out, cw - Pb_S(app, 24) - Pb_S(app, 88), ch - Pb_S(app, 22) - Pb_S(app, 30),
                cw - Pb_S(app, 24), ch - Pb_S(app, 22));
    }
}

static void FwDraw(PbApp *app, HWND h, HDC hdc)
{
    RECT rc, r;
    int cw, ch, i, y, rowH, shown;
    HBRUSH b;
    HFONT old = (HFONT)SelectObject(hdc, app->fonts[PB_F_NOTE]);

    GetClientRect(h, &rc);
    cw = rc.right;
    ch = rc.bottom;

    Pb_SelBegin(h);   /* 字符选中：本帧 run 表从这里开始 */
    b = CreateSolidBrush(Pb_Color(1));
    FillRect(hdc, &rc, b);
    DeleteObject(b);
    /* 全自绘窗口默认 OPAQUE 底是白色，不设 TRANSPARENT 会让每行文字都带白块 */
    SetBkMode(hdc, TRANSPARENT);

    /* 标题 */
    SelectObject(hdc, app->fonts[PB_F_TITLE]);
    SetTextColor(hdc, Pb_Color(6));
    Pb_SelText(hdc, Pb_S(app, 24), Pb_S(app, 18), g_fwName[0] ? g_fwName : L"该程序", 
             (int)wcslen(g_fwName[0] ? g_fwName : L"该程序"));

    SelectObject(hdc, app->fonts[PB_F_NOTE]);
    SetTextColor(hdc, Pb_Color(5));
    {
        WCHAR line[512];
        swprintf(line, 512, L"%s", g_fwPath);
        Pb_SelText(hdc, Pb_S(app, 24), Pb_S(app, 46), line, (int)wcslen(line));
    }
    {
        WCHAR line[128];
        if (g_fwN == -2)
            swprintf(line, 128, L"该进程路径不可读（受保护进程），无法按程序匹配规则");
        else if (g_fwN < 0)
            swprintf(line, 128, L"读取失败（防火墙服务不可用或权限不足）");
        else if (g_fwN == 0)
            swprintf(line, 128, L"该程序没有任何防火墙规则");
        else
            swprintf(line, 128, L"扫描 %d 条规则，匹配 %d 条（按程序路径比对）",
                     g_fwScanned, g_fwN);
        SetTextColor(hdc, g_fwN <= 0 ? Pb_Color(5) : Pb_Color(4));
        Pb_SelText(hdc, Pb_S(app, 24), Pb_S(app, 68), line, (int)wcslen(line));
    }

    /* 列表 */
    y = Pb_S(app, 96);
    rowH = Pb_S(app, 24);
    if (g_fwN <= 0) {
        SetTextColor(hdc, Pb_Color(5));
        {
            const WCHAR *hint = (g_fwN == -2)
                ? L"以管理员/系统身份运行的进程，普通权限取不到 exe 路径。"
                : (g_fwN < 0 ? L"可以打开高级安全防火墙手动查看。"
                             : L"这不代表没有网络访问——没有规则时走默认策略（通常允许出站）。");
            Pb_SelText(hdc, Pb_S(app, 24), y + Pb_S(app, 20), hint, (int)wcslen(hint));
        }
    } else {
        /* 表头 */
        SetTextColor(hdc, Pb_Color(5));
        Pb_SelText(hdc, Pb_S(app, 40),  y, L"方向", (int)wcslen(L"方向"));
        Pb_SelText(hdc, Pb_S(app, 100), y, L"动作", (int)wcslen(L"动作"));
        Pb_SelText(hdc, Pb_S(app, 160), y, L"协议", (int)wcslen(L"协议"));
        Pb_SelText(hdc, Pb_S(app, 210), y, L"本端口", (int)wcslen(L"本端口"));
        Pb_SelText(hdc, Pb_S(app, 350), y, L"远端口", (int)wcslen(L"远端口"));
        Pb_SelText(hdc, Pb_S(app, 490), y, L"规则名称", (int)wcslen(L"规则名称"));
        y += Pb_S(app, 18);
        SetRect(&r, Pb_S(app, 24), y - Pb_S(app, 4), cw - Pb_S(app, 24), y - Pb_S(app, 3));
        b = CreateSolidBrush(Pb_Color(3));
        FillRect(hdc, &r, b);
        DeleteObject(b);

        shown = (ch - y - Pb_S(app, 70)) / (rowH > 0 ? rowH : 1);
        if (shown > g_fwN) shown = g_fwN;
        for (i = 0; i < shown; ++i) {
            int ry = y + i * rowH;
            SelectObject(hdc, app->fonts[PB_F_ROW]);
            SetTextColor(hdc, Pb_Color(4));
            Pb_SelText(hdc, Pb_S(app, 40),  ry, FwDirText(g_fwRows[i].dir),
                     (int)wcslen(FwDirText(g_fwRows[i].dir)));
            SetTextColor(hdc, g_fwRows[i].action == 0 ? Pb_Color(14) : Pb_Color(7));
            Pb_SelText(hdc, Pb_S(app, 100), ry, FwActText(g_fwRows[i].action),
                     (int)wcslen(FwActText(g_fwRows[i].action)));
            SetTextColor(hdc, Pb_Color(9));
            Pb_SelText(hdc, Pb_S(app, 160), ry, g_fwRows[i].proto, (int)wcslen(g_fwRows[i].proto));
            SetTextColor(hdc, Pb_Color(4));
            Pb_SelText(hdc, Pb_S(app, 210), ry, g_fwRows[i].localPorts, (int)wcslen(g_fwRows[i].localPorts));
            Pb_SelText(hdc, Pb_S(app, 350), ry, g_fwRows[i].remotePorts, (int)wcslen(g_fwRows[i].remotePorts));
            SetTextColor(hdc, g_fwRows[i].enabled ? Pb_Color(4) : Pb_Color(5));
            {
                WCHAR nm[96];
                wcsncpy(nm, g_fwRows[i].name, 94);
                nm[94] = 0;
                if (wcslen(nm) > 34) { nm[32] = L'\x2026'; nm[33] = 0; }
                Pb_SelText(hdc, Pb_S(app, 490), ry, nm, (int)wcslen(nm));
            }
        }
        if (g_fwN > 0) {
            WCHAR ad[320];
            SetTextColor(hdc, Pb_Color(13));
            swprintf(ad, 320, L"\x2192 本地地址 %s  /  远端地址 %s",
                     g_fwRows[0].localAddr, g_fwRows[0].remoteAddr);
            Pb_SelText(hdc, Pb_S(app, 24), ch - Pb_S(app, 104), ad, (int)wcslen(ad));
        }
        if (shown < g_fwN) {
            SetTextColor(hdc, Pb_Color(5));
            Pb_SelText(hdc, Pb_S(app, 262), y + shown * rowH + Pb_S(app, 4),
                     L"（其余未显示）", (int)wcslen(L"（其余未显示）"));
        }
    }

    {
        const WCHAR *note = L"规则只读展示；新建或修改请打开高级安全防火墙（需管理员权限）。";
        SetTextColor(hdc, Pb_Color(5));
        Pb_SelText(hdc, Pb_S(app, 24), ch - Pb_S(app, 78), note, (int)wcslen(note));
    }

    /* 按钮 */
    for (i = 0; i < 2; ++i) {
        HBRUSH bb;
        HPEN   pen, open;
        COLORREF bc = (i == 0) ? Pb_Color(6) : Pb_Color(2);
        FwBtnRect(app, h, i, &r);
        bb = CreateSolidBrush(bc);
        pen = CreatePen(PS_SOLID, 1, Pb_Color(3));
        open = (HPEN)SelectObject(hdc, pen);
        SelectObject(hdc, bb);
        RoundRect(hdc, r.left, r.top, r.right, r.bottom, Pb_S(app, 10), Pb_S(app, 10));
        SelectObject(hdc, open);
        DeleteObject(pen);
        DeleteObject(bb);
        SetTextColor(hdc, i == 0 ? Pb_Color(1) : Pb_Color(4));
        {
            const WCHAR *t = (i == 0) ? L"打开高级防火墙" : L"关闭";
            SIZE sz;
            GetTextExtentPoint32W(hdc, t, (int)wcslen(t), &sz);
            Pb_SelText(hdc, r.left + ((r.right - r.left) - sz.cx) / 2,
                     r.top + ((r.bottom - r.top) - sz.cy) / 2, t, (int)wcslen(t));
        }
    }
    SelectObject(hdc, old);
}

static LRESULT CALLBACK FwProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    PbApp *app = (PbApp *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    (void)wp;

    switch (msg) {
    case WM_CREATE:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (app) FwDraw(app, hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
        Pb_SelDown(hwnd, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp));
        return 0;
    case WM_MOUSEMOVE:
        if (wp & MK_LBUTTON) {
            Pb_SelMove(hwnd, (int)(short)LOWORD(lp), (int)(short)HIWORD(lp));
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_LBUTTONUP: {
        POINT pt;
        RECT r;
        pt.x = (int)(short)LOWORD(lp);
        pt.y = (int)(short)HIWORD(lp);
        if (!app) return 0;
        FwBtnRect(app, hwnd, 0, &r);
        if (PtInRect(&r, pt)) { Pb_ShellOpenFirewall(); return 0; }
        FwBtnRect(app, hwnd, 1, &r);
        if (PtInRect(&r, pt)) { DestroyWindow(hwnd); return 0; }
        return 0;
    }
    case WM_SETCURSOR:
        return TRUE;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
        if ((wp == 'C' || wp == 'c') && (GetKeyState(VK_CONTROL) & 0x8000))
            Pb_SelCopy(hwnd);
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        g_fwWnd = NULL;
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return 0;
}

void Pb_FwRuleOpen(PbApp *app, const WCHAR *exePath, const WCHAR *name)
{
    static BOOL registered = FALSE;
    RECT wa;
    int x = 120, y = 120;

    if (!app) return;
    if (g_fwWnd && IsWindow(g_fwWnd)) { DestroyWindow(g_fwWnd); g_fwWnd = NULL; }

    wcsncpy(g_fwPath, exePath ? exePath : L"", MAX_PATH - 1);
    g_fwPath[MAX_PATH - 1] = 0;
    wcsncpy(g_fwName, (name && name[0]) ? name : L"该进程", 95);
    g_fwName[95] = 0;
    /* -2：受保护进程读不到映像路径，谈不上按程序匹配 */
    g_fwN = g_fwPath[0] ? Pb_FwQuery(g_fwPath, g_fwRows, FW_MAX_ROWS, &g_fwScanned) : -2;
    Pb_Trace(L"fw rule: path=%ls matched=%d", g_fwPath, g_fwN);

    if (!registered) {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = FwProc;
        wc.hInstance     = app->hInst;
        wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = PB_CLASS_FWRULE;
        RegisterClassExW(&wc);
        registered = TRUE;
    }
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
        x = wa.left + ((wa.right - wa.left) - Pb_S(app, FW_W)) / 2;
        y = wa.top + ((wa.bottom - wa.top) - Pb_S(app, FW_H)) / 2;
    }
    g_fwWnd = CreateWindowExW(
        0, PB_CLASS_FWRULE, L"PulseBar \x00B7 该程序的防火墙规则",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        x, y, Pb_S(app, FW_W), Pb_S(app, FW_H),
        NULL, NULL, app->hInst, app);
    if (g_fwWnd) {
        ShowWindow(g_fwWnd, SW_SHOW);
        SetForegroundWindow(g_fwWnd);
        InvalidateRect(g_fwWnd, NULL, TRUE);
    }
}
