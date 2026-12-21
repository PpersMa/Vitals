/* 配置读取：与 Python 版 config.json 同 schema，缺省值见计划 v1
   M6：落盘位置改到 %LOCALAPPDATA%\Vitals\，与三个状态文件同目录。
   原先是 exe 同目录，装到 Program Files 后非提权 Pb_CfgSave 必 EACCES，
   表现为"改了设置、重启就没了"且零提示。exe 目录的旧文件仍会被读一次并迁移。 */
#include "vitals.h"
#include <shlobj.h>

static void Pb_CfgPathExe(WCHAR *out, DWORD cch)
{
    DWORD n = GetModuleFileNameW(NULL, out, cch);
    WCHAR *slash;
    if (n == 0 || n >= cch) { out[0] = 0; return; }
    slash = wcsrchr(out, L'\\');
    if (slash) wcscpy(slash + 1, L"config.json");
    else wcscpy(out, L"config.json");
}

static void Pb_CfgPathState(WCHAR *out, DWORD cch)
{
    WCHAR dir[MAX_PATH];
    Pb_StateDir(dir, MAX_PATH);
    if (!dir[0] || wcslen(dir) + 12 > cch) { out[0] = 0; return; }
    wcscpy(out, dir);
    wcscat(out, L"config.json");
}

/* 读一个 config.json；成功返回 TRUE */
static BOOL Pb_CfgReadFile(const WCHAR *path, PbCfg *cfg)
{
    char buf[8192];
    DWORD n = 0;
    HANDLE h;

    if (!path || !path[0]) return FALSE;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    if (!ReadFile(h, buf, sizeof(buf) - 1, &n, NULL) || n == 0) {
        CloseHandle(h);
        return FALSE;
    }
    CloseHandle(h);
    buf[n] = 0;

    cfg->temp_warm = Pb_JsonFieldDouble(buf, "temp_warm", cfg->temp_warm);
    cfg->temp_hot  = Pb_JsonFieldDouble(buf, "temp_hot",  cfg->temp_hot);
    cfg->temp_crit = Pb_JsonFieldDouble(buf, "temp_crit", cfg->temp_crit);
    cfg->interval  = Pb_JsonFieldDouble(buf, "interval",  cfg->interval);
    cfg->font_scale = Pb_JsonFieldInt(buf, "font_scale", cfg->font_scale);
    cfg->etw_auto   = Pb_JsonFieldInt(buf, "etw_auto", cfg->etw_auto) ? 1 : 0;
    cfg->bar_x      = Pb_JsonFieldInt(buf, "bar_x", cfg->bar_x);
    cfg->bar_y      = Pb_JsonFieldInt(buf, "bar_y", cfg->bar_y);
    {
        int bm = Pb_JsonFieldInt(buf, "bar_mode", 0);
        cfg->bar_mode = (bm == 1 || bm == 2) ? bm : 0;
    }
    return TRUE;
}

void Pb_CfgLoad(PbCfg *cfg)
{
    WCHAR state[MAX_PATH], exe[MAX_PATH];

    /* 与 netspeed_lite.py:load_config 默认值一致 */
    cfg->temp_warm = 60.0;
    cfg->temp_hot  = 70.0;
    cfg->temp_crit = 85.0;
    cfg->interval  = 1.0;
    cfg->font_scale = 100;
    cfg->etw_auto   = 0;   /* 默认关：不擅自弹 UAC */
    cfg->bar_x      = -1;  /* 浮窗位置未保存：自动贴工作区右下角 */
    cfg->bar_y      = -1;
    cfg->bar_mode   = 0;   /* 自动：Win11+ 停靠浮窗，旧系统任务栏嵌入 */

    Pb_CfgPathState(state, MAX_PATH);
    Pb_CfgPathExe(exe, MAX_PATH);

    if (Pb_CfgReadFile(state, cfg)) return;
    if (Pb_CfgReadFile(exe, cfg)) {
        /* 首次迁移：把 exe 目录的旧配置落到可写位置，之后以新位置为准 */
        Pb_CfgSave(cfg);
    }
}

void Pb_CfgSave(const PbCfg *cfg)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH], tmp[MAX_PATH];
    char buf[512];
    int n;
    HANDLE h;
    DWORD wrote = 0;

    if (!cfg) return;
    Pb_CfgPathState(path, MAX_PATH);
    if (!path[0]) return;
    if (wcslen(path) + 5 >= MAX_PATH) return;

    Pb_StateDir(dir, MAX_PATH);
    if (dir[0]) SHCreateDirectoryExW(NULL, dir, NULL);

    /* .tmp + MoveFileExW 原子替换：主程序与采集器都可能同时读，不能半截文件 */
    wcscpy(tmp, path);
    wcscat(tmp, L".tmp");

    n = snprintf(buf, sizeof(buf),
                 "{\n"
                 "  \"temp_warm\": %.10g,\n"
                 "  \"temp_hot\": %.10g,\n"
                 "  \"temp_crit\": %.10g,\n"
                 "  \"interval\": %.10g,\n"
                 "  \"font_scale\": %d,\n"
                 "  \"etw_auto\": %d,\n"
                 "  \"bar_x\": %d,\n"
                 "  \"bar_y\": %d,\n"
                 "  \"bar_mode\": %d\n"
                 "}\n",
                 cfg->temp_warm, cfg->temp_hot, cfg->temp_crit, cfg->interval,
                 cfg->font_scale ? cfg->font_scale : 100,
                 cfg->etw_auto ? 1 : 0,
                 cfg->bar_x, cfg->bar_y,
                 (cfg->bar_mode == 1 || cfg->bar_mode == 2) ? cfg->bar_mode : 0);
    if (n <= 0 || n >= (int)sizeof(buf)) return;

    h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    if (!WriteFile(h, buf, (DWORD)n, &wrote, NULL) || wrote != (DWORD)n) {
        CloseHandle(h);
        DeleteFileW(tmp);
        return;
    }
    CloseHandle(h);
    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp);
}
