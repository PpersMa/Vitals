/* 格式化与颜色工具：数值全部取自 netspeed_lite.py B+ 色板 :314-331 */
#include "vitals.h"
#include <math.h>
#include <stdlib.h>

/* COLORREF = 0x00BBGGRR */
#define PB_C_BG      0x261F1B
#define PB_C_CARD    0x312822
#define PB_C_CARD2   0x2D2520   /* 斑马纹 #20252D */
#define PB_C_STROKE  0x3E342C
#define PB_C_GROUP   0x50453A   /* #3A4550 */
#define PB_C_SEL     0x6B5233   /* #33526B 选中行底色 */
#define PB_C_TEXT    0xEEE6DF
#define PB_C_SUB     0xB0A197
#define PB_C_FAINT   0x87796E   /* #6E7987 */
#define PB_C_ACCENT  0xB88D5C
#define PB_C_GREEN   0x97CF6F
#define PB_C_ORANGE  0x58A4E0
#define PB_C_BLUE    0xDCA86E   /* #6EA8DC */
#define PB_C_PURPLE  0xC48F9A   /* #9A8FC4 */
#define PB_C_YELLOW  0x48C0E0
#define PB_C_RED     0x5D5DE8

void Pb_RgbToColorref(void)
{
    /* 占位：颜色常量已在头文件外定义，此函数保留给 M4 表格色板使用 */
}

COLORREF Pb_TempColor4(double v, double warm, double hot, double crit)
{
    /* 与 temp_color4() :428-443 一致：边界取 >=，None 传 NaN */
    if (v != v) return PB_C_TEXT;
    if (v >= crit) return PB_C_RED;
    if (v >= hot)  return PB_C_ORANGE;
    if (v >= warm) return PB_C_YELLOW;
    return PB_C_TEXT;
}

/* 1 BG 2 CARD 3 STROKE 4 TEXT 5 SUB 6 ACCENT 7 GREEN 8 ORANGE
   9 BLUE 10 PURPLE 11 CARD2 12 GROUP 13 FAINT 14 RED 15 SEL 16 YELLOW */
COLORREF Pb_Color(int name)
{
    switch (name) {
    case 1:  return PB_C_BG;
    case 2:  return PB_C_CARD;
    case 3:  return PB_C_STROKE;
    case 4:  return PB_C_TEXT;
    case 5:  return PB_C_SUB;
    case 6:  return PB_C_ACCENT;
    case 7:  return PB_C_GREEN;
    case 8:  return PB_C_ORANGE;
    case 9:  return PB_C_BLUE;
    case 10: return PB_C_PURPLE;
    case 11: return PB_C_CARD2;
    case 12: return PB_C_GROUP;
    case 13: return PB_C_FAINT;
    case 14: return PB_C_RED;
    case 15: return PB_C_SEL;
    case 16: return PB_C_YELLOW;
    default: return PB_C_TEXT;
    }
}

/* tchar 显示宽（CJK 算 2）、截断 */
int Pb_DisplayWidth(const WCHAR *s)
{
    int w = 0;
    for (; *s; ++s) w += (*s >= 0x2E80) ? 2 : 1;
    return w;
}

/* format_speed() netspeed_lite.py:452-460 —— 详情窗/表格用，到 TB/s */
void Pb_FormatSpeedFull(double bps, WCHAR *out, int cch)
{
    double v = bps < 0.0 ? 0.0 : bps;
    if (v < 1024.0) {
        swprintf(out, cch, L"%.0f B/s", v);
    } else if (v < 1024.0 * 1024.0) {
        v /= 1024.0;
        swprintf(out, cch, v < 10.0 ? L"%.2f KB/s" : L"%.1f KB/s", v);
    } else if (v < 1024.0 * 1024.0 * 1024.0) {
        v /= 1024.0 * 1024.0;
        swprintf(out, cch, v < 10.0 ? L"%.2f MB/s" : L"%.1f MB/s", v);
    } else if (v < 1024.0 * 1024.0 * 1024.0 * 1024.0) {
        v /= 1024.0 * 1024.0 * 1024.0;
        swprintf(out, cch, v < 10.0 ? L"%.2f GB/s" : L"%.1f GB/s", v);
    } else {
        v /= 1024.0 * 1024.0 * 1024.0 * 1024.0;
        swprintf(out, cch, v < 10.0 ? L"%.2f TB/s" : L"%.1f TB/s", v);
    }
}

/* speed_short() netspeed_lite.py:463-472 —— 状态栏用，饱和在 M，无 G/T。
   2026-12-08：按本人要求三档都补速率单位（B/s、K/s、M/s）。紧凑写法无空格，
   最长 7 字符（如 "512 B/s" / "1.23M/s"），在 88px 网络区右对齐不撞箭头/分隔线。 */
void Pb_FormatSpeedBar(double bps, WCHAR *out, int cch)
{
    double v = bps < 0.0 ? 0.0 : bps;
    if (v < 1024.0) {
        swprintf(out, cch, L"%.0f B/s", v);
    } else if (v < 1024.0 * 1024.0) {
        v /= 1024.0;
        swprintf(out, cch, v < 10.0 ? L"%.1fK/s" : L"%.0fK/s", v);
    } else {
        v /= 1024.0 * 1024.0;   /* 不再进 G/T，与 Python 一致 */
        swprintf(out, cch, v < 10.0 ? L"%.2fM/s" : L"%.1fM/s", v);
    }
}

/* fmt_rate_c(:484) / fmt_bytes_c(:494)：十进制 1000 进位，非 1024。
   表格专用：B/s 整数、其余一位小数；>=1000 才进位。 */
void Pb_FmtRateC(double bps, WCHAR *out, int cch)
{
    static const WCHAR *unit[] = { L"B/s", L"KB/s", L"MB/s", L"GB/s", L"TB/s" };
    double v = bps < 0.0 ? 0.0 : bps;
    int i;
    for (i = 0; i < 4 && v >= 1000.0; ++i) v /= 1000.0;
    if (i == 0) swprintf(out, cch, L"%.0f %s", v, unit[i]);
    else        swprintf(out, cch, L"%.1f %s", v, unit[i]);
}

void Pb_FmtBytesC(uint64_t bytes, WCHAR *out, int cch)
{
    static const WCHAR *unit[] = { L"B", L"KB", L"MB", L"GB", L"TB" };
    double v = (double)bytes;
    int i;
    for (i = 0; i < 4 && v >= 1000.0; ++i) v /= 1000.0;
    if (i == 0) swprintf(out, cch, L"%.0f %s", v, unit[i]);
    else        swprintf(out, cch, L"%.1f %s", v, unit[i]);
}

/* MinGW/msvcrt 的 "%.0f" 用 half-away-from-zero（12.5->13、0.5->1），
   Python f-string 用银行家舍入（12.5->12、0.5->0）。只在恰好 .5 时修正。 */
static double Pb_HalfEven(double v)
{
    double f = floor(v), frac = v - f;
    long long i;
    if (fabs(frac - 0.5) > 1e-9) return v;
    i = (long long)f;
    return ((i & 1LL) == 0) ? (double)i : (double)(i + 1);
}

/* M3 机器三列：逐字对齐 netspeed_lite.py:1227-1235。
   fmt_t: None -> "-" ; f"{v:.0f}°"（U+00B0，无 C 字母）
   fmt_p: None 或 v<0.5 -> "-" ; f"{v:.0f}W"
   fmt_l: None -> "-" ; f"{v:.0f}%" */
void Pb_FmtTemp(double v, WCHAR *out, int cch)
{
    if (isnan(v)) swprintf(out, cch, L"-");
    else          swprintf(out, cch, L"%.0f\x00B0", Pb_HalfEven(v));
}
void Pb_FmtPow(double v, WCHAR *out, int cch)
{
    if (isnan(v) || v < 0.5) swprintf(out, cch, L"-");
    else                     swprintf(out, cch, L"%.0fW", Pb_HalfEven(v));
}
void Pb_FmtLoad(double v, WCHAR *out, int cch)
{
    if (isnan(v)) swprintf(out, cch, L"-");
    else          swprintf(out, cch, L"%.0f%%", Pb_HalfEven(v));
}

/* 大小写不敏感子串查找（搜索框/命中高亮共用） */
int Pb_WcsContainsI(const WCHAR *hay, const WCHAR *needle)
{
    int i, j;
    if (!hay || !needle || !needle[0]) return 0;
    for (i = 0; hay[i]; ++i) {
        for (j = 0; needle[j]; ++j) {
            if (!hay[i + j]) return 0;
            if (towlower(hay[i + j]) != towlower(needle[j])) break;
        }
        if (!needle[j]) return 1;
    }
    return 0;
}

/* 逻辑像素 -> 物理像素（per-monitor DPI aware；1px 线不经过此函数） */
int Pb_S(const PbApp *app, int v)
{
    int dpi = app ? (app->dpi ? app->dpi : 96) : 96;
    int fs  = app ? app->cfg.font_scale : 0;
    if (fs <= 0) fs = 100;
    /* 一次乘两个因子：dpi（系统缩放）与字号档位（应用内放大）。
       于是"改字号"不需要另一套布局常量——所有位置/尺寸/行高同步放大。 */
    return MulDiv(v * fs, dpi, 96 * 100);
}

/* 任务栏条专用缩放：字号档位对条子不是无限生效的——条子高于任务栏就会被屏幕裁掉。
   Pb_BarAttach 会按任务栏高度把 bar_scale 反算下来，这里只负责乘。 */
int Pb_SB(const PbApp *app, int v)
{
    int dpi = app ? (app->dpi ? app->dpi : 96) : 96;
    int pct = app ? app->bar_scale : 0;
    if (pct <= 0) pct = (app && app->cfg.font_scale > 0) ? app->cfg.font_scale : 100;
    return MulDiv(v * pct, dpi, 96 * 100);
}

/* Win11 判定：不依赖应用 manifest，直接读注册表 CurrentBuild（内部版本号 >=22000）。
 * 仅用于选择宿主形态：Win11 XAML 任务栏不保证合成跨进程嵌入子窗口。 */
BOOL Pb_IsWin11(void)
{
    HKEY k = NULL;
    WCHAR buf[32] = {0};
    DWORD sz = sizeof(buf);
    LONG rc;
    int build = 0;

    rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                       L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                       0, KEY_READ | KEY_WOW64_64KEY, &k);
    if (rc != ERROR_SUCCESS) return FALSE;
    rc = RegQueryValueExW(k, L"CurrentBuild", NULL, NULL, (LPBYTE)buf, &sz);
    RegCloseKey(k);
    if (rc == ERROR_SUCCESS) build = _wtoi(buf);
    return build >= 22000;
}

/* HH:MM:SS（本地时间），状态行右端用 */
void Pb_TimeNow(WCHAR *out, int cch)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    swprintf(out, cch, L"%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
}

/* 间隔文案唯一来源：菜单项与托盘 tip 必须同源，禁止两处各写格式串。
   用 %g 而不是 %.1f：0.5 保留小数、2 不显示 .0 */
void Pb_IntervalLabel(double seconds, WCHAR *out, int cch)
{
    swprintf(out, cch, L"%g 秒", seconds);
}

/* 生命周期日志。每次进程启动由 Pb_TraceReset() 清空，之后 append。
   刻意写 UTF-8 而不是宽字符：出事时要在命令行/别的环境里直接读，不依赖代码页。 */
static WCHAR g_tracePath[MAX_PATH];

static const WCHAR *TracePath(void)
{
    WCHAR dir[MAX_PATH];
    if (g_tracePath[0]) return g_tracePath;
    /* 必须与配置/flag 共用 Pb_StateDir，否则 --data-dir 灰度实例仍会写、
       甚至 Pb_TraceReset 清空正式 %LOCALAPPDATA%\Vitals\app_run.log。 */
    Pb_StateDir(dir, MAX_PATH);
    if (!dir[0]) return NULL;
    CreateDirectoryW(dir, NULL);
    _snwprintf(g_tracePath, MAX_PATH, L"%sapp_run.log", dir);
    return g_tracePath;
}

void Pb_TraceReset(void)
{
    const WCHAR *p = TracePath();
    FILE *f;
    if (!p) return;
    f = _wfopen(p, L"w, ccs=UTF-8");
    if (f) fclose(f);
}

void Pb_Trace(const WCHAR *fmt, ...)
{
    const WCHAR *p = TracePath();
    WCHAR line[1024];
    SYSTEMTIME st;
    va_list ap;
    FILE *f;
    int n;

    if (!p) return;
    f = _wfopen(p, L"a, ccs=UTF-8");
    if (!f) return;

    GetLocalTime(&st);
    n = _snwprintf(line, 1020, L"%02d:%02d:%02d.%03d ",
                   st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_start(ap, fmt);
    n += _vsnwprintf(line + n, (size_t)(1020 - n), fmt, ap);
    va_end(ap);
    if (n > 0) {
        line[n] = L'\n';
        line[n + 1] = 0;
        fwprintf(f, L"%ls", line);
    }
    fclose(f);
}
