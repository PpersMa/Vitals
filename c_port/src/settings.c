/* 设置窗（P0 框架 / P1 字号 / P2 开机自启 / P3 防火墙跳转 / P5 收口）
   全自绘、零子控件：字号档位一变，所有几何都由 Pb_S 重算，子控件会各自
   记住旧尺寸（还要逐个 WM_SETFONT），自绘反而只有一处真源。
   自启的真源是注册表 HKCU\...\Run，界面每次绘制都去查，不留本地缓存。
   温度阈值/间隔的真源是 config.json，改完即 Pb_CfgSave，两侧同读一份 cfg。 */
#include "vitals.h"
#include <windowsx.h>   /* GET_X_LPARAM */
#include <shlobj.h>
#include <tlhelp32.h>

#define SET_RUNKEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define SET_RUNVAL L"Vitals"

/* ---------- P6：机器温度采集 ----------
   采集器 = py 版已打包的 VitalsMachine.exe（LibreHardwareMonitor 后端），
   它内部把路径写死在 %LOCALAPPDATA%\NetSpeedLite\（见 Pb_MachineDir），
   与本程序交换 machine_stats.json 与 machine_stop.flag 两个文件。
   2026-12-08 20:50 实测：admin=false 也能拿到 cpu_temp/gpu_temp=42.0，
   所以用 open 不用 runas —— 不弹 UAC；功率/显存要 MSR/Ring0，保持 '-'。
   开关状态用 flag 文件持久化（不进 config.json，避免动 cfg schema）。 */
#define SET_MACH_ENABLE L"machine_enable.flag"
#define SET_MACH_STOP   L"machine_stop.flag"
#define SET_MACH_EXE    L"VitalsMachine.exe"

static WCHAR g_setMsg[160];   /* 设置页底部提示；watchdog 也往这里写 */

static BOOL MachineExePath(WCHAR *out, DWORD cch)
{
    WCHAR self[MAX_PATH];
    WCHAR *slash;
    DWORD n = GetModuleFileNameW(NULL, self, MAX_PATH);
    if (!n || n >= MAX_PATH) return FALSE;
    slash = wcsrchr(self, L'\\');
    if (!slash) return FALSE;
    *(slash + 1) = 0;
    if (wcslen(self) + wcslen(SET_MACH_EXE) + 1 > cch) return FALSE;
    wcscat(self, SET_MACH_EXE);
    wcscpy(out, self);
    return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
}

static BOOL Pb_MachineOn(void)
{
    return Pb_FlagExists(SET_MACH_ENABLE);
}

/* 采集器进程是否真的活着。只看文件名，不看路径——用户从别处启动一份也能写帧。
   加这条是因为「帧新鲜」不等于「采集器在跑」：采集器刚被杀的 5 秒内，
   残留帧仍落在 staleness 阈值内，光看文件会误判"已在运行"而永不拉起。 */
static BOOL MachineProcAlive(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe;
    BOOL found = FALSE;

    if (snap == INVALID_HANDLE_VALUE) return TRUE;   /* 快照都拿不到就别乱拉 */
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, SET_MACH_EXE) == 0) { found = TRUE; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

/* 0=已拉起 1=exe 缺失 2=ShellExecute 失败 */
static int MachineLaunch(void)
{
    WCHAR exe[MAX_PATH], dir[MAX_PATH];
    INT_PTR rc;
    if (!MachineExePath(exe, MAX_PATH)) return 1;
    /* 停止标记必须写在采集器认的目录里，否则旧标记残留会让新实例一启动就自杀 */
    Pb_MachineDir(dir, MAX_PATH);
    Pb_FlagClearIn(dir, SET_MACH_STOP);
    rc = (INT_PTR)ShellExecuteW(NULL, L"open", exe, NULL,
                                dir[0] ? dir : NULL, SW_HIDE);
    Pb_Trace(L"machine: launch rc=%ld exe=%ls", (long)rc, exe);
    return (rc > 32) ? 0 : 2;
}

void Pb_MachineAutoStart(void)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    PbSensors s;
    if (!Pb_MachineOn()) return;
    /* 已有活实例（进程在 + 状态帧新鲜且 enabled）就不重复拉起，
       避免两个采集器同时写文件。两个条件都要：只看文件会被残留帧骗过去。 */
    Pb_MachineDir(dir, MAX_PATH);
    if (dir[0] && MachineProcAlive()) {
        swprintf(path, MAX_PATH, L"%s%s", dir, L"machine_stats.json");
        if (Pb_SensorReadFile(path, &s) == 0 && s.enabled) {
            Pb_Trace(L"machine: already running, skip launch");
            return;
        }
    }
    MachineLaunch();
}

void Pb_MachineShutdown(void)
{
    WCHAR dir[MAX_PATH];
    if (!Pb_MachineOn()) return;
    Pb_MachineDir(dir, MAX_PATH);
    Pb_FlagWriteIn(dir, SET_MACH_STOP);
    Pb_Trace(L"machine: shutdown -> stop flag");
}

/* 采集器自愈：它是独立进程（LibreHardwareMonitor 读 MSR 偶尔会崩），
   而 Pb_MachineAutoStart 只在启动时看一眼——启动那一刻残留帧可能还在 5 秒
   宽容窗口里，于是判"已在运行"直接跳过，从此再没有人管，温度永远 '-'
   （v0.1.1 实测撞到过：手动杀掉采集器，重启主程序，它照样说 already running）。
   这里在 UI tick 里盯着：开关开着、但超过 15 秒没见过新鲜帧，就重新拉起。
   15 秒是"每秒写一帧"契约的 15 倍容差，系统卡顿不至于误判；10 秒退避防抖，
   连续 3 次拉不起来就关掉开关并在设置页报明，不空转。 */
void Pb_MachineWatch(void)
{
    static ULONGLONG lastTry, lastFresh;
    static int fails;
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    PbSensors s;
    ULONGLONG now = GetTickCount64();

    if (!Pb_MachineOn()) { fails = 0; lastFresh = 0; return; }
    Pb_MachineDir(dir, MAX_PATH);
    if (!dir[0]) return;
    swprintf(path, MAX_PATH, L"%s%s", dir, L"machine_stats.json");

    if (Pb_SensorReadFile(path, &s) == 0 && s.enabled) {
        lastFresh = now;
        fails = 0;
        return;
    }
    if (!lastFresh) { lastFresh = now; return; }   /* 首帧基线，给启动留一轮 */
    if (now - lastFresh < 15000) return;

    if (lastTry && now - lastTry < 10000) return;
    lastTry = now;

    if (MachineLaunch() == 0) {
        Pb_Trace(L"machine: watchdog relaunch, stale=%lus",
                 (unsigned long)((now - lastFresh) / 1000));
        lastFresh = now;                            /* 重新计时，别立刻再拉一次 */
    } else if (++fails >= 3) {
        Pb_FlagClear(SET_MACH_ENABLE);
        wcscpy(g_setMsg, L"温度采集器反复启动失败，已关闭采集（可在设置里重试）");
        Pb_Trace(L"machine: watchdog give up fails=%d", fails);
        fails = 0;
    }
}

static const int     kScales[PB_FONT_SCALE_N]     = { 100, 115, 130, 150 };
static const WCHAR  *kScaleNames[PB_FONT_SCALE_N] = { L"标准", L"中", L"大", L"特大" };

const WCHAR *Pb_FontScaleLabel(int pct)
{
    int i;
    for (i = 0; i < PB_FONT_SCALE_N; ++i) if (kScales[i] == pct) return kScaleNames[i];
    return kScaleNames[0];
}

int Pb_FontScaleNext(int pct, int dir)
{
    int i, best = 0;
    for (i = 0; i < PB_FONT_SCALE_N; ++i) if (kScales[i] == pct) best = i;
    best += dir;
    if (best < 0) best = 0;
    if (best >= PB_FONT_SCALE_N) best = PB_FONT_SCALE_N - 1;
    return kScales[best];
}

/* ---------- 开机自启 ---------- */
BOOL Pb_AutostartGet(void)
{
    HKEY k;
    WCHAR buf[MAX_PATH + 4];
    DWORD cb = sizeof(buf), type = 0;
    LONG rc;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, SET_RUNKEY, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS)
        return FALSE;
    rc = RegQueryValueExW(k, SET_RUNVAL, NULL, &type, (BYTE *)buf, &cb);
    RegCloseKey(k);
    return (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) ? TRUE : FALSE;
}

/* Startup 文件夹里若还留着同名的 .lnk，会和 Run 键重复拉起两个实例。
   改名而不是删除：.lnk -> .lnk.disabled，随时可以改回来。 */
static void SetDedupeStartup(void)
{
    WCHAR dir[MAX_PATH], lnk[MAX_PATH], dst[MAX_PATH];
    if (SHGetFolderPathW(NULL, CSIDL_STARTUP, NULL, 0, dir) != S_OK) return;
    swprintf(lnk, MAX_PATH, L"%s\\Vitals.lnk", dir);
    if (GetFileAttributesW(lnk) == INVALID_FILE_ATTRIBUTES) return;
    swprintf(dst, MAX_PATH, L"%s.disabled", lnk);
    if (MoveFileExW(lnk, dst, MOVEFILE_REPLACE_EXISTING))
        Pb_Trace(L"settings: 去重 Startup\\Vitals.lnk -> .disabled");
}

BOOL Pb_AutostartSet(BOOL on)
{
    HKEY k;
    LONG rc;
    DWORD disp = 0;

    if (RegCreateKeyExW(HKEY_CURRENT_USER, SET_RUNKEY, 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &k, &disp) != ERROR_SUCCESS)
        return FALSE;
    if (on) {
        WCHAR exe[MAX_PATH], val[MAX_PATH + 4];
        DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) { RegCloseKey(k); return FALSE; }
        swprintf(val, MAX_PATH + 4, L"\"%s\"", exe);   /* 路径带空格必须加引号 */
        rc = RegSetValueExW(k, SET_RUNVAL, 0, REG_SZ, (const BYTE *)val,
                            (DWORD)((wcslen(val) + 1) * sizeof(WCHAR)));
        if (rc == ERROR_SUCCESS) SetDedupeStartup();
    } else {
        rc = RegDeleteValueW(k, SET_RUNVAL);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;   /* 本来就没有 = 已达成 */
    }
    RegCloseKey(k);
    Pb_Trace(L"settings: autostart=%d rc=%ld", on ? 1 : 0, (long)rc);
    return rc == ERROR_SUCCESS;
}

/* ---------- P3：防火墙跳转 ---------- */
/* wf.msc 打开本身不需要提权（只能看、改规则要点"以管理员身份运行"），
   所以这里不做 runas：跳一次弹一次 UAC 太吵。打不开（家用版精简 mmc 插件）
   再退到控制面板的防火墙页。 */
void Pb_ShellOpenFirewall(void)
{
    INT_PTR rc = (INT_PTR)ShellExecuteW(NULL, L"open", L"wf.msc", NULL, NULL, SW_SHOWNORMAL);
    if (rc <= 32)
        rc = (INT_PTR)ShellExecuteW(NULL, L"open", L"control.exe",
                                    L"/name Microsoft.WindowsFirewall", NULL, SW_SHOWNORMAL);
    Pb_Trace(L"firewall: shell rc=%ld", (long)rc);
}

/* ---------- P5：清理日志 ---------- */
/* 只删本目录下的诊断文本，不碰 config.json / etw_stats.json。
   app_run.log 正被本进程以追加方式打开，删除后下次 Pb_Trace 会重建，无害。 */
static int SetLogClean(void)
{
    static const WCHAR *names[] = { L"app_run.log", L"etw_run.log", L"m5_selftest.log" };
    WCHAR dir[MAX_PATH], p[MAX_PATH];
    int i, n = 0;

    Pb_StateDir(dir, MAX_PATH);
    if (!dir[0]) return 0;
    for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); ++i) {
        swprintf(p, MAX_PATH, L"%s%s", dir, names[i]);   /* Pb_StateDir 已带尾反斜杠 */
        if (DeleteFileW(p)) ++n;
    }
    Pb_Trace(L"settings: log clean removed=%d", n);
    return n;
}

/* ---------- 布局 ---------- */
typedef struct SetRects {
    RECT pill[PB_FONT_SCALE_N];   /* 字号档 */
    RECT chk;                     /* 开机自启勾选框 */
    RECT chkEtw;                  /* 启动时自动开始精确流量统计勾选框 */
    RECT iv[PB_INTERVAL_N];       /* 刷新间隔档 */
    RECT spin[3][2];              /* 温度：暖/热/危 × 减/加 */
    RECT btnEtw, btnMach, btnFw, btnLog, btnReset, btnClose;
} SetRects;

static void SetGeom(const PbApp *app, int cw, int ch, SetRects *r)
{
    int i;

    {
        int x = Pb_S(app, 104), y = Pb_S(app, 46), w = Pb_S(app, 58), h = Pb_S(app, 26);
        for (i = 0; i < PB_FONT_SCALE_N; ++i) {
            SetRect(&r->pill[i], x, y, x + w, y + h);
            x += w + Pb_S(app, 6);
        }
    }
    SetRect(&r->chk, Pb_S(app, 26), Pb_S(app, 112),
            Pb_S(app, 26) + Pb_S(app, 16), Pb_S(app, 112) + Pb_S(app, 16));
    /* 与开机自启同一行的右半边：不动窗口高度 */
    SetRect(&r->chkEtw, Pb_S(app, 270), Pb_S(app, 112),
            Pb_S(app, 270) + Pb_S(app, 16), Pb_S(app, 112) + Pb_S(app, 16));

    {
        int x = Pb_S(app, 104), y = Pb_S(app, 162), w = Pb_S(app, 54), h = Pb_S(app, 26);
        for (i = 0; i < PB_INTERVAL_N; ++i) {
            SetRect(&r->iv[i], x, y, x + w, y + h);
            x += w + Pb_S(app, 6);
        }
    }
    {
        /* 三组温度：值框 52 宽 + [- 18] + [+ 18]，组距 120。
           起点 130 而不是 104：左边要留出"温度阈值"四个字的位置，
           104 起会把标签挤在框边上（19:35 首版截图可见）。 */
        static const int gx[3] = { 130, 250, 370 };
        int y = Pb_S(app, 206), h = Pb_S(app, 24);
        for (i = 0; i < 3; ++i) {
            int x = Pb_S(app, gx[i]);
            SetRect(&r->spin[i][0], x + Pb_S(app, 56), y, x + Pb_S(app, 74), y + h);
            SetRect(&r->spin[i][1], x + Pb_S(app, 78), y, x + Pb_S(app, 96), y + h);
        }
    }
    SetRect(&r->btnEtw, Pb_S(app, 104), Pb_S(app, 276),
            Pb_S(app, 104) + Pb_S(app, 120), Pb_S(app, 276) + Pb_S(app, 26));
    /* P6：机器温度一节，插在精确流量(276)与工具(384)之间 */
    SetRect(&r->btnMach, Pb_S(app, 104), Pb_S(app, 322),
            Pb_S(app, 104) + Pb_S(app, 120), Pb_S(app, 322) + Pb_S(app, 26));
    SetRect(&r->btnFw, Pb_S(app, 24), Pb_S(app, 384),
            Pb_S(app, 24) + Pb_S(app, 128), Pb_S(app, 384) + Pb_S(app, 30));
    SetRect(&r->btnLog, Pb_S(app, 160), Pb_S(app, 384),
            Pb_S(app, 160) + Pb_S(app, 88), Pb_S(app, 384) + Pb_S(app, 30));
    SetRect(&r->btnReset, Pb_S(app, 256), Pb_S(app, 384),
            Pb_S(app, 256) + Pb_S(app, 88), Pb_S(app, 384) + Pb_S(app, 30));
    /* 按钮按**客户区**右下角定位：窗口高度含标题栏，用 PB_SET_H 会把按钮推出可视区
       （2026-12-08 首版实测：392 高时客户区只有 363，关闭按钮整块被裁掉） */
    SetRect(&r->btnClose, cw - Pb_S(app, 24) - Pb_S(app, 88), ch - Pb_S(app, 22) - Pb_S(app, 30),
            cw - Pb_S(app, 24), ch - Pb_S(app, 22));
}

static int SetHit(PbApp *app, HWND hwnd, int x, int y)
{
    SetRects r;
    POINT pt;
    RECT rc;
    int i;

    pt.x = x;
    pt.y = y;
    GetClientRect(hwnd, &rc);
    SetGeom(app, rc.right, rc.bottom, &r);
    for (i = 0; i < PB_FONT_SCALE_N; ++i)
        if (PtInRect(&r.pill[i], pt)) return 10 + i;
    if (PtInRect(&r.chk, pt)) return 3;
    if (PtInRect(&r.chkEtw, pt)) return 4;   /* ETW 启动自启勾选 */
    for (i = 0; i < PB_INTERVAL_N; ++i)
        if (PtInRect(&r.iv[i], pt)) return 20 + i;
    for (i = 0; i < 3; ++i) {
        if (PtInRect(&r.spin[i][0], pt)) return 40 + i * 2;
        if (PtInRect(&r.spin[i][1], pt)) return 41 + i * 2;
    }
    if (PtInRect(&r.btnEtw, pt))   return 50;
    if (PtInRect(&r.btnMach, pt))  return 54;
    if (PtInRect(&r.btnFw, pt))    return 51;
    if (PtInRect(&r.btnLog, pt))   return 52;
    if (PtInRect(&r.btnReset, pt)) return 53;
    if (PtInRect(&r.btnClose, pt)) return 1;
    return 0;
}

/* ---------- 绘制 ---------- */
static void SetTxt(HDC hdc, PbApp *app, int x, int y, const WCHAR *s, COLORREF c, int font)
{
    SetTextColor(hdc, c);
    SelectObject(hdc, app->fonts[font]);
    Pb_SelText(hdc, x, y, s, (int)wcslen(s));
}

static void SetPill(HDC hdc, PbApp *app, const RECT *rc, const WCHAR *label,
                    BOOL on, BOOL hover)
{
    HBRUSH b = on ? app->brushes[PB_BR_ACCENT]
                  : (hover ? app->brushes[PB_BR_SEL] : app->brushes[PB_BR_CARD]);
    HBRUSH old = (HBRUSH)SelectObject(hdc, b);
    HPEN   pen = CreatePen(PS_SOLID, 1, Pb_Color(on ? 6 : 3));
    HPEN   open = (HPEN)SelectObject(hdc, pen);
    SIZE   sz;
    int    ty;

    RoundRect(hdc, rc->left, rc->top, rc->right, rc->bottom,
              Pb_S(app, 12), Pb_S(app, 12));
    SelectObject(hdc, open);
    DeleteObject(pen);
    SelectObject(hdc, old);

    SetTextColor(hdc, on ? Pb_Color(1) : Pb_Color(4));
    SelectObject(hdc, app->fonts[PB_F_ROW]);
    GetTextExtentPoint32W(hdc, label, (int)wcslen(label), &sz);
    ty = rc->top + ((rc->bottom - rc->top) - sz.cy) / 2;
    Pb_SelText(hdc, rc->left + ((rc->right - rc->left) - sz.cx) / 2, ty,
               label, (int)wcslen(label));
}

/* 温度值框：白底 + 描边 + 居中数字，右侧 -/+ 用小方角按钮 */
static void SetNumBox(HDC hdc, PbApp *app, int x, int y, int w, int h, int v)
{
    HBRUSH ob = (HBRUSH)SelectObject(hdc, app->brushes[PB_BR_BG]);
    HPEN   op = (HPEN)SelectObject(hdc, app->pens[0]);
    WCHAR  num[16];
    SIZE   sz;
    int    ty;

    RoundRect(hdc, x, y, x + w, y + h, Pb_S(app, 6), Pb_S(app, 6));
    SelectObject(hdc, op);
    SelectObject(hdc, ob);

    swprintf(num, 16, L"%d", v);
    SetTextColor(hdc, Pb_Color(4));
    SelectObject(hdc, app->fonts[PB_F_ROW]);
    GetTextExtentPoint32W(hdc, num, (int)wcslen(num), &sz);
    ty = y + ((h - sz.cy) / 2);
    Pb_SelText(hdc, x + (w - sz.cx) / 2, ty, num, (int)wcslen(num));
}

/* 18×24 的小按钮不能用 SetPill：圆角 12 大于半宽，Windows 会把方框退化成椭圆，
   文字被裁成一个小点（19:35 实测 -/+ 就是两个圆点）。这里改用 4px 圆角 + 小字号。 */
static void SetMiniBtn(HDC hdc, PbApp *app, const RECT *rc, const WCHAR *label, BOOL hover)
{
    HBRUSH ob = (HBRUSH)SelectObject(hdc, hover ? app->brushes[PB_BR_SEL]
                                                : app->brushes[PB_BR_CARD]);
    HPEN   op = (HPEN)SelectObject(hdc, app->pens[0]);
    SIZE   sz;
    int    ty;

    RoundRect(hdc, rc->left, rc->top, rc->right, rc->bottom, Pb_S(app, 4), Pb_S(app, 4));
    SelectObject(hdc, op);
    SelectObject(hdc, ob);

    SetTextColor(hdc, Pb_Color(4));
    SelectObject(hdc, app->fonts[PB_F_NOTE]);
    GetTextExtentPoint32W(hdc, label, (int)wcslen(label), &sz);
    ty = rc->top + ((rc->bottom - rc->top) - sz.cy) / 2;
    Pb_SelText(hdc, rc->left + ((rc->right - rc->left) - sz.cx) / 2, ty,
               label, (int)wcslen(label));
}

/* 状态行必须裁到关闭按钮左边：文案长度随动作变化，不做裁剪时
   "已恢复默认：字号标准、间隔 1s、温度 60/70/85" 会直接压在按钮上。 */
static void SetTxtClip(HDC hdc, PbApp *app, int x, int y, int right,
                       const WCHAR *s, COLORREF c, int font)
{
    RECT rc;
    SetRect(&rc, x, y, right, y + Pb_S(app, 32));
    SetTextColor(hdc, c);
    SelectObject(hdc, app->fonts[font]);
    DrawTextW(hdc, s, -1, &rc, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
}

static void SetLine(HDC hdc, PbApp *app, int y){
    RECT ln;
    SetRect(&ln, Pb_S(app, 24), Pb_S(app, y), Pb_S(app, PB_SET_W) - Pb_S(app, 24),
            Pb_S(app, y) + 1);
    FillRect(hdc, &ln, app->brushes[PB_BR_STROKE]);
}

static void Pb_SettingsPaint(HWND hwnd, PbApp *app)
{
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    Pb_SelBegin(hwnd);   /* 字符选中：本帧 run 表从这里开始 */
    SetRects r;
    RECT rc;
    int i, fs, on;
    WCHAR buf[256];
    POINT cur;

    GetClientRect(hwnd, &rc);
    FillRect(hdc, &rc, app->brushes[PB_BR_BG]);
    SetBkMode(hdc, TRANSPARENT);
    SetGeom(app, rc.right, rc.bottom, &r);
    GetCursorPos(&cur);
    ScreenToClient(hwnd, &cur);

    SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 14), L"设置", Pb_Color(4), PB_F_TITLE);

    /* ---- 1 字号 ---- */
    fs = app->cfg.font_scale ? app->cfg.font_scale : 100;
    SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 52), L"字号", Pb_Color(5), PB_F_ROW);
    for (i = 0; i < PB_FONT_SCALE_N; ++i)
        SetPill(hdc, app, &r.pill[i], kScaleNames[i], kScales[i] == fs,
                PtInRect(&r.pill[i], cur) ? TRUE : FALSE);
    swprintf(buf, 256, L"当前 %d%% · 详情窗全量放大，条子按任务栏高度封顶", fs);
    SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 80), buf, Pb_Color(13), PB_F_NOTE);

    /* ---- 2 开机自启（真源＝注册表，每次绘制都查） ---- */
    on = Pb_AutostartGet();
    {
        HBRUSH b = on ? app->brushes[PB_BR_ACCENT] : app->brushes[PB_BR_CARD];
        HBRUSH ob = (HBRUSH)SelectObject(hdc, b);
        HPEN   pen = CreatePen(PS_SOLID, 1, Pb_Color(on ? 6 : 3));
        HPEN   op = (HPEN)SelectObject(hdc, pen);
        RoundRect(hdc, r.chk.left, r.chk.top, r.chk.right, r.chk.bottom,
                  Pb_S(app, 4), Pb_S(app, 4));
        SelectObject(hdc, op);
        DeleteObject(pen);
        SelectObject(hdc, ob);
    }
    if (on) {
        HPEN pen = CreatePen(PS_SOLID, Pb_S(app, 2), Pb_Color(1));
        HPEN op = (HPEN)SelectObject(hdc, pen);
        int x = r.chk.left + Pb_S(app, 3), y = r.chk.top + Pb_S(app, 8);
        MoveToEx(hdc, x, y, NULL);
        LineTo(hdc, x + Pb_S(app, 3), y + Pb_S(app, 4));
        LineTo(hdc, x + Pb_S(app, 10), y - Pb_S(app, 5));
        SelectObject(hdc, op);
        DeleteObject(pen);
    }
    /* ETW 启动自启勾框（与开机自启同一行右侧） */
    {
        int eon = app->cfg.etw_auto ? 1 : 0;
        HBRUSH eb = eon ? app->brushes[PB_BR_ACCENT] : app->brushes[PB_BR_CARD];
        HBRUSH eob = (HBRUSH)SelectObject(hdc, eb);
        HPEN   ep = CreatePen(PS_SOLID, 1, Pb_Color(eon ? 6 : 3));
        HPEN   eop = (HPEN)SelectObject(hdc, ep);
        RoundRect(hdc, r.chkEtw.left, r.chkEtw.top, r.chkEtw.right, r.chkEtw.bottom,
                  Pb_S(app, 4), Pb_S(app, 4));
        SelectObject(hdc, eop);
        DeleteObject(ep);
        SelectObject(hdc, eob);
        if (eon) {
            HPEN pen = CreatePen(PS_SOLID, Pb_S(app, 2), Pb_Color(1));
            HPEN op = (HPEN)SelectObject(hdc, pen);
            int x = r.chkEtw.left + Pb_S(app, 3), y = r.chkEtw.top + Pb_S(app, 8);
            MoveToEx(hdc, x, y, NULL);
            LineTo(hdc, x + Pb_S(app, 3), y + Pb_S(app, 4));
            LineTo(hdc, x + Pb_S(app, 10), y - Pb_S(app, 5));
            SelectObject(hdc, op);
            DeleteObject(pen);
        }
    }
    SetTxt(hdc, app, Pb_S(app, 52), Pb_S(app, 108), L"开机自启", Pb_Color(4), PB_F_ROW);
    SetTxt(hdc, app, Pb_S(app, 292), Pb_S(app, 108), L"启动即统计", Pb_Color(4), PB_F_ROW);
    SetTxt(hdc, app, Pb_S(app, 292), Pb_S(app, 130),
           L"勾上后每次启动自动开精确流量（弹 UAC）", Pb_Color(13), PB_F_TINY);
    SetTxt(hdc, app, Pb_S(app, 52), Pb_S(app, 130),
           L"写当前用户 Run 键，不需要管理员；关闭即删值", Pb_Color(13), PB_F_NOTE);

    SetLine(hdc, app, 158);

    /* ---- 3 刷新间隔（从托盘菜单搬来，菜单侧已去重） ---- */
    SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 168), L"刷新间隔", Pb_Color(5), PB_F_ROW);
    for (i = 0; i < PB_INTERVAL_N; ++i) {
        WCHAR lb[16];
        Pb_IntervalLabel(Pb_Intervals[i], lb, 16);
        SetPill(hdc, app, &r.iv[i], lb,
                (app->cfg.interval > 0.0 &&
                 app->cfg.interval == Pb_Intervals[i]) ? TRUE : FALSE,
                PtInRect(&r.iv[i], cur) ? TRUE : FALSE);
    }
    SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 196),
           L"只改采样节拍，不影响 ETW 采集器", Pb_Color(13), PB_F_NOTE);

    /* ---- 4 温度阈值 ---- */
    {
        static const WCHAR *names[3] = { L"暖", L"热", L"危" };
        int vals[3];
        vals[0] = (int)(app->cfg.temp_warm + 0.5);
        vals[1] = (int)(app->cfg.temp_hot + 0.5);
        vals[2] = (int)(app->cfg.temp_crit + 0.5);
        SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 212), L"温度阈值", Pb_Color(5), PB_F_ROW);
        for (i = 0; i < 3; ++i) {
            int bx = r.spin[i][0].left - Pb_S(app, 56);
            SetNumBox(hdc, app, bx, Pb_S(app, 206), Pb_S(app, 52), Pb_S(app, 24), vals[i]);
            SetMiniBtn(hdc, app, &r.spin[i][0], L"-",
                       PtInRect(&r.spin[i][0], cur) ? TRUE : FALSE);
            SetMiniBtn(hdc, app, &r.spin[i][1], L"+",
                       PtInRect(&r.spin[i][1], cur) ? TRUE : FALSE);
            SetTxt(hdc, app, bx + Pb_S(app, 2), Pb_S(app, 232), names[i], Pb_Color(13), PB_F_TINY);
        }
        SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 246),
               L"到达阈值改变温度颜色，步进 5°C，冷暖热危须递增", Pb_Color(13), PB_F_NOTE);
    }

    SetLine(hdc, app, 268);

    /* ---- 5 精确流量统计（开关） ---- */
    {
        const WCHAR *label = app->etwOn ? L"停止统计"
                           : (app->etwRequested ? L"启动中…" : L"启用统计");
        SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 282), L"精确流量", Pb_Color(5), PB_F_ROW);
        SetPill(hdc, app, &r.btnEtw, label, app->etwOn ? TRUE : FALSE,
                PtInRect(&r.btnEtw, cur) ? TRUE : FALSE);
        if (app->etwOn)           wcscpy(buf, L"运行中 · 采集器以管理员身份独立运行");
        else if (app->etwRequested) wcscpy(buf, L"已请求，等待采集器首帧（8s 超时）");
        else if (Pb_EtwFailed(app)) wcscpy(buf, L"上次启动失败，可再点一次（会弹 UAC）");
        else if (app->etwReason == PB_ETW_R_EXE_MISSING) wcscpy(buf, L"采集器 exe 不存在");
        else                      wcscpy(buf, L"未启用 · 需管理员权限");
        SetTxt(hdc, app, Pb_S(app, 236), Pb_S(app, 282), buf, Pb_Color(13), PB_F_NOTE);
    }

    SetLine(hdc, app, 316);

    /* ---- 6 机器温度采集（P6） ---- */
    {
        WCHAR t1[32], t2[32];
        BOOL on = Pb_MachineOn();
        SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 328), L"机器温度", Pb_Color(5), PB_F_ROW);
        SetPill(hdc, app, &r.btnMach, on ? L"停止采集" : L"开启采集",
                on ? TRUE : FALSE, PtInRect(&r.btnMach, cur) ? TRUE : FALSE);
        Pb_FmtTemp(app->sensors.cpu_temp, t1, 32);
        Pb_FmtTemp(app->sensors.gpu_temp, t2, 32);
        if (!on)
            wcscpy(buf, L"未开启 · 温度格显示 - · 功率/显存（需管理员权限）");
        else if (!app->sensors.enabled || app->sensors.staleSec > 5)
            wcscpy(buf, L"已开启 · 等待采集器首帧…");
        else
            swprintf(buf, 256, L"运行中 · CPU %s / GPU %s · 功率（需管理员权限）", t1, t2);
        SetTxtClip(hdc, app, Pb_S(app, 236), Pb_S(app, 328),
                   Pb_S(app, PB_SET_W) - Pb_S(app, 24), buf, Pb_Color(13), PB_F_NOTE);
    }

    SetLine(hdc, app, 356);

    /* ---- 7 工具 ---- */
    SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 368), L"工具", Pb_Color(5), PB_F_ROW);
    SetPill(hdc, app, &r.btnFw, L"防火墙规则…", FALSE,
            PtInRect(&r.btnFw, cur) ? TRUE : FALSE);
    SetPill(hdc, app, &r.btnLog, L"清理日志", FALSE,
            PtInRect(&r.btnLog, cur) ? TRUE : FALSE);
    SetPill(hdc, app, &r.btnReset, L"恢复默认", FALSE,
            PtInRect(&r.btnReset, cur) ? TRUE : FALSE);
    SetTxt(hdc, app, Pb_S(app, 356), Pb_S(app, 392),
           L"（需管理员权限）", Pb_Color(13), PB_F_TINY);

    if (g_setMsg[0])
        SetTxtClip(hdc, app, Pb_S(app, 24), Pb_S(app, 424), r.btnClose.left - Pb_S(app, 12),
                   g_setMsg, Pb_Color(5), PB_F_NOTE);
    else
        SetTxt(hdc, app, Pb_S(app, 24), Pb_S(app, 424),
               L"配置落在 %LOCALAPPDATA%\\Vitals\\config.json",
               Pb_Color(13), PB_F_TINY);

    SetPill(hdc, app, &r.btnClose, L"关闭", FALSE, PtInRect(&r.btnClose, cur) ? TRUE : FALSE);
    EndPaint(hwnd, &ps);
}

/* ---------- 温度步进：保持 暖 < 热 < 危，各留 5 度 ---- */
static void SetTempStep(PbApp *app, int which, int dir)
{
    int w = which;
    double v = (w == 0) ? app->cfg.temp_warm
             : (w == 1) ? app->cfg.temp_hot : app->cfg.temp_crit;
    v += dir * 5.0;
    if (v < 30.0) v = 30.0;
    if (v > 110.0) v = 110.0;

    if (w == 0) {
        app->cfg.temp_warm = v;
        if (app->cfg.temp_hot < v + 5.0)  app->cfg.temp_hot = v + 5.0;
        if (app->cfg.temp_crit < app->cfg.temp_hot + 5.0)
            app->cfg.temp_crit = app->cfg.temp_hot + 5.0;
    } else if (w == 1) {
        app->cfg.temp_hot = v;
        if (app->cfg.temp_warm > v - 5.0) app->cfg.temp_warm = v - 5.0;
        if (app->cfg.temp_crit < v + 5.0) app->cfg.temp_crit = v + 5.0;
    } else {
        app->cfg.temp_crit = v;
        if (app->cfg.temp_hot > v - 5.0) app->cfg.temp_hot = v - 5.0;
        if (app->cfg.temp_warm > app->cfg.temp_hot - 5.0)
            app->cfg.temp_warm = app->cfg.temp_hot - 5.0;
    }
    if (app->cfg.temp_warm < 30.0) app->cfg.temp_warm = 30.0;
    Pb_CfgSave(&app->cfg);
    Pb_Trace(L"settings: temp %.0f/%.0f/%.0f",
             app->cfg.temp_warm, app->cfg.temp_hot, app->cfg.temp_crit);
    if (app->hwndBar) InvalidateRect(app->hwndBar, NULL, FALSE);
    if (app->panes[PB_KIND_MACH].hwnd)
        InvalidateRect(app->panes[PB_KIND_MACH].hwnd, NULL, FALSE);
}

/* ---------- 应用字号 ---------- */
void Pb_UiScaleApply(PbApp *app)
{
    int i;

    if (!app) return;
    Pb_FontsDestroy(app);
    Pb_FontsCreate(app, app->dpi);

    /* 条子：尺寸与位置都由 Pb_BarAttach 重算（x 依赖通知区位置，不能只改尺寸）。
       先复位成字号档位，Attach 里再按任务栏高度封顶——否则上次封顶的旧值会粘住。 */
    app->bar_scale = app->cfg.font_scale ? app->cfg.font_scale : 100;
    if (app->hwndBar) {
        if (app->attached) Pb_BarAttach(app);
        else SetWindowPos(app->hwndBar, NULL, 0, 0,
                          Pb_S(app, PB_BAR_W), Pb_S(app, PB_BAR_H),
                          SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(app->hwndBar, NULL, TRUE);
    }

    for (i = 0; i < 2; ++i) {
        PbPane *p = &app->panes[i];
        if (!p->hwnd) continue;
        SetWindowPos(p->hwnd, NULL, 0, 0,
                     Pb_S(app, PB_DETAIL_W) + GetSystemMetrics(SM_CXVSCROLL),
                     Pb_S(app, PB_DETAIL_H),
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        Pb_DetailLayout(app, p);
        InvalidateRect(p->hwnd, NULL, TRUE);
    }

    if (app->hwndSettings) {
        SetWindowPos(app->hwndSettings, NULL, 0, 0,
                     Pb_S(app, PB_SET_W), Pb_S(app, PB_SET_H),
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(app->hwndSettings, NULL, TRUE);
    }
    Pb_Trace(L"ui scale apply: font_scale=%d dpi=%d",
             app->cfg.font_scale, app->dpi);
}

/* ---------- 窗口 ---------- */
static LRESULT CALLBACK Pb_SettingsProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    PbApp *app = (PbApp *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    (void)wp;
    switch (msg) {
    case WM_CREATE:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                          (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        return 0;

    case WM_PAINT:
        if (app) Pb_SettingsPaint(hwnd, app);
        else { PAINTSTRUCT ps; BeginPaint(hwnd, &ps); EndPaint(hwnd, &ps); }
        return 0;

    case WM_LBUTTONDOWN:
        Pb_SelDown(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;

    case WM_MOUSEMOVE: {
        static int lastHit = -2;
        if (app && (wp & MK_LBUTTON)) {
            Pb_SelMove(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        int hit = app ? SetHit(app, hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp)) : 0;
        if (hit != lastHit) {
            lastHit = hit;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        int hit;
        Pb_SelUp(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (!app) return 0;
        hit = SetHit(app, hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (hit == 1) { ShowWindow(hwnd, SW_HIDE); return 0; }
        if (hit == 3) {
            BOOL want = Pb_AutostartGet() ? FALSE : TRUE;
            if (!Pb_AutostartSet(want))
                Pb_Trace(L"settings: autostart 写注册表失败");
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        if (hit == 4) {
            app->cfg.etw_auto = app->cfg.etw_auto ? 0 : 1;
            Pb_CfgSave(&app->cfg);
            wcscpy(g_setMsg, app->cfg.etw_auto
                   ? L"已开启：下次启动自动开始精确流量统计（需管理员权限）"
                   : L"已关闭：启动时不再自动统计");
            Pb_Trace(L"settings: etw_auto=%d", app->cfg.etw_auto);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        if (hit >= 10 && hit < 10 + PB_FONT_SCALE_N) {
            int pct = kScales[hit - 10];
            if (pct != app->cfg.font_scale) {
                app->cfg.font_scale = pct;
                Pb_CfgSave(&app->cfg);
                Pb_UiScaleApply(app);
            }
            return 0;
        }
        if (hit >= 20 && hit < 20 + PB_INTERVAL_N) {
            Pb_IntervalSet(app, hit - 20);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        if (hit >= 40 && hit < 46) {
            int idx = hit - 40;
            SetTempStep(app, idx / 2, (idx % 2) ? +1 : -1);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        if (hit == 50) {
            if (app->etwOn) Pb_EtwStop(app);
            else if (!app->etwRequested) Pb_EtwStart(app);
            InvalidateRect(hwnd, NULL, TRUE);
            if (app->panes[PB_KIND_NET].hwnd)
                InvalidateRect(app->panes[PB_KIND_NET].hwnd, NULL, FALSE);
            return 0;
        }
        if (hit == 54) {
            if (Pb_MachineOn()) {
                WCHAR mdir[MAX_PATH];
                Pb_FlagClear(SET_MACH_ENABLE);
                Pb_MachineDir(mdir, MAX_PATH);
                Pb_FlagWriteIn(mdir, SET_MACH_STOP);
                wcscpy(g_setMsg, L"已停止机器温度采集，温度格回退 -");
            } else {
                int mrc = MachineLaunch();
                if (mrc == 0) {
                    Pb_FlagWrite(SET_MACH_ENABLE);
                    wcscpy(g_setMsg, L"已开启机器温度采集（温度无需提权）");
                } else if (mrc == 1) {
                    wcscpy(g_setMsg, L"缺少 VitalsMachine.exe，无法开启");
                } else {
                    wcscpy(g_setMsg, L"采集器启动失败，详见 app_run.log");
                }
            }
            InvalidateRect(hwnd, NULL, TRUE);
            if (app->panes[PB_KIND_MACH].hwnd)
                InvalidateRect(app->panes[PB_KIND_MACH].hwnd, NULL, FALSE);
            return 0;
        }
        if (hit == 51) {
            Pb_ShellOpenFirewall();
            wcscpy(g_setMsg, L"已打开 Windows 防火墙高级安全");
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        if (hit == 52) {
            int n = SetLogClean();
            swprintf(g_setMsg, 160, L"已删除 %d 个日志文件", n);
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        if (hit == 53) {
            app->cfg.temp_warm = 60.0;
            app->cfg.temp_hot  = 70.0;
            app->cfg.temp_crit = 85.0;
            app->cfg.interval  = 1.0;
            app->cfg.font_scale = 100;
            app->cfg.etw_auto = 0;
            Pb_CfgSave(&app->cfg);
            Pb_IntervalSet(app, 1);
            Pb_UiScaleApply(app);
            wcscpy(g_setMsg, L"已恢复默认（字号 / 间隔 / 温度）");
            InvalidateRect(hwnd, NULL, TRUE);
            return 0;
        }
        /* 每次动作都把结果回填到 g_setMsg：这是唯一能看到"点了有没有用"的地方 */
        if (g_setMsg[0]) {
            /* 保持上一次结果，不因鼠标乱点清空 */
        }
        return 0;
    }

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && Pb_SelHas(hwnd)) {
            Pb_SelClear(hwnd);
            InvalidateRect(hwnd, NULL, FALSE);
        } else if ((wp == 'C' || wp == 'c') && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if (Pb_SelCopy(hwnd)) {
                wcscpy(g_setMsg, L"已复制选中文字");
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;

    case WM_CLOSE:
        ShowWindow(hwnd, SW_HIDE);      /* 关窗不销毁：下次打开保留位置 */
        return 0;

    case WM_DESTROY:
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

void Pb_SettingsOpen(PbApp *app)
{
    static BOOL registered = FALSE;

    if (!app) return;
    if (!registered) {
        WNDCLASSEXW wc;
        ZeroMemory(&wc, sizeof(wc));
        wc.cbSize        = sizeof(wc);
        wc.style         = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc   = Pb_SettingsProc;
        wc.hInstance     = app->hInst;
        wc.hCursor       = LoadCursorW(NULL, IDC_ARROW);
        wc.lpszClassName = PB_CLASS_SETTINGS;
        RegisterClassExW(&wc);
        registered = TRUE;
    }
    if (!app->hwndSettings) {
        RECT wa;
        int x = 100, y = 100;
        if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
            x = wa.left + ((wa.right - wa.left) - Pb_S(app, PB_SET_W)) / 2;
            y = wa.top + ((wa.bottom - wa.top) - Pb_S(app, PB_SET_H)) / 2;
        }
        app->hwndSettings = CreateWindowExW(
            0, PB_CLASS_SETTINGS, L"Vitals \x00B7 设置",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
            x, y, Pb_S(app, PB_SET_W), Pb_S(app, PB_SET_H),
            NULL, NULL, app->hInst, app);
        Pb_Trace(L"settings: create hwnd=%p", (void *)app->hwndSettings);
    }
    if (app->hwndSettings) {
        ShowWindow(app->hwndSettings, SW_SHOW);
        SetForegroundWindow(app->hwndSettings);
        InvalidateRect(app->hwndSettings, NULL, TRUE);
    }
}

/* ---------- 几何自检（--selftest=settings） ---------- */
/* 判据：每个控件矩形 ①宽高>0 ②完全落在客户区内 ③中心点经 SetHit 命中自身 id。
   这条能自动抓到"按钮被裁到窗口外"和"两个控件盖在一起导致点错"两类回归。 */
int Pb_SettingsSelfCheck(PbApp *app, WCHAR *out, int cch)
{
    struct { RECT rc; int id; } item[24];
    SetRects r;
    RECT rc;
    int cw, ch, i, k = 0, bad = 0, hits = 0, total;

    if (!app || !out || cch <= 0) return 0;
    if (!app->hwndSettings) Pb_SettingsOpen(app);
    if (!app->hwndSettings) {
        swprintf(out, cch, L"SETTINGS_FAIL no_window");
        return 0;
    }
    GetClientRect(app->hwndSettings, &rc);
    cw = rc.right;
    ch = rc.bottom;
    SetGeom(app, cw, ch, &r);

    for (i = 0; i < PB_FONT_SCALE_N; ++i) { item[k].rc = r.pill[i]; item[k++].id = 10 + i; }
    item[k].rc = r.chk;      item[k++].id = 3;
    item[k].rc = r.chkEtw;   item[k++].id = 4;
    for (i = 0; i < PB_INTERVAL_N; ++i) { item[k].rc = r.iv[i]; item[k++].id = 20 + i; }
    for (i = 0; i < 3; ++i) { item[k].rc = r.spin[i][0]; item[k++].id = 40 + i * 2; }
    for (i = 0; i < 3; ++i) { item[k].rc = r.spin[i][1]; item[k++].id = 41 + i * 2; }
    item[k].rc = r.btnEtw;   item[k++].id = 50;
    item[k].rc = r.btnMach;  item[k++].id = 54;
    item[k].rc = r.btnFw;    item[k++].id = 51;
    item[k].rc = r.btnLog;   item[k++].id = 52;
    item[k].rc = r.btnReset; item[k++].id = 53;
    item[k].rc = r.btnClose; item[k++].id = 1;
    total = k;

    for (i = 0; i < total; ++i) {
        POINT c;
        RECT *q = &item[i].rc;
        if (q->right <= q->left || q->bottom <= q->top) { ++bad; continue; }
        if (q->left < 0 || q->top < 0 || q->right > cw || q->bottom > ch) { ++bad; continue; }
        c.x = (q->left + q->right) / 2;
        c.y = (q->top + q->bottom) / 2;
        if (SetHit(app, app->hwndSettings, c.x, c.y) == item[i].id) ++hits;
    }

    swprintf(out, cch, L"%s dpi=%d client=%dx%d rects=%d bad=%d hit=%d/%d",
             (bad == 0 && hits == total) ? L"SETTINGS_OK" : L"SETTINGS_FAIL",
             app->dpi, cw, ch, total, bad, hits, total);
    return (bad == 0 && hits == total) ? 1 : 0;
}
