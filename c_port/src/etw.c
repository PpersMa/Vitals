/* M5：ETW 采集器桥（主程序侧）
   采集器是独立提权进程 PulseBarEtw.exe，只通过文件通信：
     etw_stats.json  采集器写、主程序读（enabled/updated/since/totals/rates/names）
     etw_totals.json 累计持久化（采集器自己维护）
     etw_stop.flag   主程序写、采集器轮询后退出
     etw_reset.flag  主程序写、采集器清零累计
   Python 版 stop_etw_collector 只删 flag 从不创建（等于停止无效），M6 在此修正。 */
#include "pulsebar.h"
#include <shellapi.h>
#include <shlobj.h>

#define PB_ETW_EXE      L"PulseBarEtw.exe"
#define PB_ETW_STOP     L"etw_stop.flag"
#define PB_ETW_RESET    L"etw_reset.flag"

static void EtwMsg(PbApp *app, const WCHAR *warn, const WCHAR *persist)
{
    if (!app) return;
    if (warn) {
        wcsncpy(app->etwMsg, warn, 63);
        app->etwMsg[63] = 0;
    } else {
        app->etwMsg[0] = 0;
    }
    if (persist) {
        wcsncpy(app->etwMsg2, persist, 63);
        app->etwMsg2[63] = 0;
    } else {
        app->etwMsg2[0] = 0;
    }
    app->etwMsgTick = GetTickCount64();
}

BOOL Pb_EtwRetryable(const PbApp *app)
{
    if (!app) return FALSE;
    return (app->etwReason == PB_ETW_R_USER_CANCEL ||
            app->etwReason == PB_ETW_R_SHELL_FAIL ||
            app->etwReason == PB_ETW_R_BOOT_TIMEOUT);
}

static BOOL EtwExePath(WCHAR *out, DWORD cch)
{
    WCHAR dir[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    WCHAR *slash;
    if (n == 0 || n >= MAX_PATH) return FALSE;
    slash = wcsrchr(dir, L'\\');
    if (!slash) return FALSE;
    *(slash + 1) = 0;
    if (wcslen(dir) + wcslen(PB_ETW_EXE) + 1 > cch) return FALSE;
    wcscpy(out, dir);
    wcscat(out, PB_ETW_EXE);
    return TRUE;
}

/* 启动：ShellExecute runas。返回 0=已请求，其它=ShellExecute 错误码 */
int Pb_EtwStart(PbApp *app)
{
    WCHAR exe[MAX_PATH], dir[MAX_PATH];
    HINSTANCE ret;

    if (!app) return -1;
    /* 等待期再点一次会起第二个采集器，两个进程共享状态文件与 .tmp → 互相覆盖。
       进程侧已有命名互斥体兜底，这里省掉一次多余的 UAC。 */
    if (app->etwRequested) return -2;
    if (!EtwExePath(exe, MAX_PATH)) {
        app->etwReason = PB_ETW_R_EXE_MISSING;
        EtwMsg(app, NULL, L"ETW 未启用 \x00B7 缺少 PulseBarEtw.exe");
        return -1;
    }
    if (GetFileAttributesW(exe) == INVALID_FILE_ATTRIBUTES) {
        app->etwReason = PB_ETW_R_EXE_MISSING;
        EtwMsg(app, NULL, L"ETW 未启用 \x00B7 缺少 PulseBarEtw.exe");
        return -1;
    }

    /* 清掉遗留的停止标记，否则采集器一起来就退出 */
    Pb_FlagClear(PB_ETW_STOP);

    wcscpy(dir, exe);
    {
        WCHAR *slash = wcsrchr(dir, L'\\');
        if (slash) *slash = 0;
    }

    Pb_Trace(L"EtwStart: exe=%ls -> ShellExecuteW(runas)", exe);
    ret = ShellExecuteW(NULL, L"runas", exe, NULL, dir, SW_HIDE);
    Pb_Trace(L"EtwStart: ShellExecuteW ret=%ld (>32 才算请求成功)", (long)(INT_PTR)ret);
    if ((INT_PTR)ret <= 32) {
        int code = (int)(INT_PTR)ret;
        WCHAR warn[64];
        app->etwRequested = FALSE;
        if (code == ERROR_CANCELLED) {
            /* 用户拒绝不是错误：不闪橙，直接常驻灰句 */
            app->etwReason = PB_ETW_R_USER_CANCEL;
            EtwMsg(app, NULL, L"ETW 未启用 \x00B7 已取消授权");
        } else {
            app->etwReason = PB_ETW_R_SHELL_FAIL;
            swprintf(warn, 64, L"ETW 启动失败 \x00B7 错误码 %d", code);
            EtwMsg(app, warn, L"ETW 未启用 \x00B7 上次启动失败");
        }
        return code;
    }

    app->etwReason = PB_ETW_R_NONE;
    app->etwRequested = TRUE;
    app->etwReqTick = GetTickCount64();
    EtwMsg(app, NULL, NULL);
    return 0;
}

/* 停止：只写 flag，不等（M6 退出 ≤2s 的前提）。采集器 200ms 内轮询到并退出 */
void Pb_EtwStop(PbApp *app)
{
    if (!app) return;
    Pb_FlagWrite(PB_ETW_STOP);
    app->etwRequested = FALSE;
    app->etwReason = PB_ETW_R_NONE;
    app->etwStopping = TRUE;       /* 掉线是我们自己造成的，别报"采集器已断开" */
    EtwMsg(app, NULL, NULL);       /* 停止是静默的：不许"正在停止…"中间态 */
}

/* 轮询一次：刷新 etwOn / etw.rows。返回 TRUE 表示状态有变化（需要重绘） */
BOOL Pb_EtwPoll(PbApp *app)
{
    PbEtwSnap snap;
    BOOL was = app->etwOn;
    int rc;

    ZeroMemory(&snap, sizeof(snap));
    rc = Pb_EtwRead(&snap);
    app->etwJustOn = FALSE;              /* 回执只活一帧：上一 tick 的标记在这里失效 */

    if (rc == PB_ETW_OK && (GetTickCount64() - snap.seenTick) <= PB_ETW_STALE_MS) {
        Pb_EtwFree(&app->etw);
        app->etw = snap;                 /* 转移 rows 所有权 */
        if (!was) {
            app->etwJustOn = TRUE;   /* 这一帧显示"已启用"回执，下一 tick 自动消失 */
            app->etwOnTick = GetTickCount64();
        }
        app->etwOn = TRUE;
        app->etwRequested = FALSE;
        app->etwReason = PB_ETW_R_NONE;
        app->etwMsg[0] = 0;
        app->etwMsg2[0] = 0;
    } else if (rc == PB_ETW_DISABLED && app->etwRequested && snap.err[0]) {
        /* 采集器明确报错（启动失败会写 enabled:false + error 帧）：
           立即转失败，不白等 8 秒；错误串来自采集器自报，不拼错误码。 */
        Pb_EtwFree(&snap);
        app->etwOn = FALSE;
        app->etwOnTick = 0;
        app->etwRequested = FALSE;
        app->etwReason = PB_ETW_R_SHELL_FAIL;
        EtwMsg(app, snap.err, L"ETW 未启用 \x00B7 上次启动失败");
    } else {
        Pb_EtwFree(&snap);
        app->etwOn = FALSE;
        app->etwOnTick = 0;
        /* 曾运行过 → 现在读不到新鲜帧：是断开，不是"从未启用"。
           主动停止不算断开（用户自己点的，不该报错）。 */
        if (was) {
            if (app->etwStopping) {
                app->etwStopping = FALSE;
            } else {
                app->etwReason = PB_ETW_R_NONE;
                EtwMsg(app, NULL, L"ETW 未启用 \x00B7 采集器已断开");
            }
        }
        /* 请求后迟迟不起：判失败，让菜单出现"点此重试" */
        if (app->etwRequested && (GetTickCount64() - app->etwReqTick) > PB_ETW_BOOT_MS) {
            app->etwRequested = FALSE;
            app->etwReason = PB_ETW_R_BOOT_TIMEOUT;
            EtwMsg(app, L"ETW 启动失败 \x00B7 等待超时", L"ETW 未启用 \x00B7 上次启动失败");
        }
    }
    return (was != app->etwOn);
}

/* 按 PID 取累计行；没有返回 NULL（表格显示 '-'） */
const PbEtwRow *Pb_EtwRowOf(const PbApp *app, DWORD pid)
{
    int i;
    if (!app || !app->etwOn || !app->etw.rows) return NULL;
    for (i = 0; i < app->etw.n; ++i)
        if (app->etw.rows[i].pid == pid) return &app->etw.rows[i];
    return NULL;
}

/* M6④：主程序退出时自己写 enabled=false 帧，不等采集器。
   理由（体验侧反证）：用户上次 UAC 点了"否"时根本没有采集器进程，
   若把这一帧交给采集器，文件里会永远躺着上一次的 enabled=true，
   下次启动的前 5 秒会显示"运行中"和一屏陈旧数字。
   用原地覆写而不是 tmp+replace：CreationTime 会变，而 M2 的 state_clean 正是按它判。 */
void Pb_EtwShutdown(PbApp *app)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH], t[16];
    char buf[192];
    int n;
    HANDLE h;
    DWORD wrote = 0;

    if (!app) return;
    if (!Pb_FlagPath(L"etw_stats.json", path, MAX_PATH)) return;

    Pb_StateDir(dir, MAX_PATH);
    if (dir[0]) SHCreateDirectoryExW(NULL, dir, NULL);

    Pb_TimeNow(t, 16);
    n = snprintf(buf, sizeof(buf),
                 "{\"enabled\":false,\"reason\":\"host_exit\",\"updated\":\"%ls\"}", t);
    if (n <= 0 || n >= (int)sizeof(buf)) return;

    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        SetFilePointer(h, 0, NULL, FILE_BEGIN);
        WriteFile(h, buf, (DWORD)n, &wrote, NULL);
        SetEndOfFile(h);
        CloseHandle(h);
    }

    /* 再写停止标记：采集器 ≤1s 内自己收尾退出，主程序不等待 */
    Pb_FlagWrite(PB_ETW_STOP);
}
