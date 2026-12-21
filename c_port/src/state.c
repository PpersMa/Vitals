/* M2 状态桥：selftest 专用 fixture 只读；生产路径永不读。
   真实状态文件只有 3 个（config.json 在程序目录，不在状态目录） */
#include "vitals.h"
#include <shlobj.h>

#define PB_SUBDIR L"\\Vitals\\"
#define PB_MACH_SUBDIR L"\\NetSpeedLite\\"   /* 采集器认的目录，见 Pb_MachineDir 注释 */
#define PB_FIXTURE L"selftest_net_fixture.json"

/* 灰度/便携通道：--data-dir 或 VITALS_HOME 指定独立状态目录。
   为空时保持历史行为：%LOCALAPPDATA%\Vitals。 */
static WCHAR g_stateOverride[MAX_PATH];
static BOOL  g_stateCustom = FALSE;

static const WCHAR *PB_REAL_FILES[3] = {
    L"etw_stats.json", L"etw_totals.json", L"machine_stats.json"
};
typedef struct PbFt3 {
    FILETIME c;
    LARGE_INTEGER size;
    BOOL exists;
} PbFt3;
static PbFt3 snap[3];
static BOOL snapValid = FALSE;

void Pb_StateSetDir(const WCHAR *dir)
{
    WCHAR full[MAX_PATH];
    size_t len;

    g_stateCustom = FALSE;
    g_stateOverride[0] = 0;
    if (!dir || !dir[0]) return;

    /* 相对路径按进程当前目录解析；启动脚本通常传绝对路径，这里兜底。 */
    if (!GetFullPathNameW(dir, MAX_PATH, full, NULL))
        wcsncpy(full, dir, MAX_PATH - 1);
    full[MAX_PATH - 1] = 0;

    len = wcslen(full);
    if (len > 0 && full[len - 1] != L'\\' && len + 1 < MAX_PATH) {
        full[len] = L'\\';
        full[len + 1] = 0;
    }

    if (SHCreateDirectoryExW(NULL, full, NULL) == ERROR_SUCCESS ||
        GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES) {
        wcsncpy(g_stateOverride, full, MAX_PATH - 1);
        g_stateOverride[MAX_PATH - 1] = 0;
        g_stateCustom = TRUE;
    }
}

BOOL Pb_StateIsCustom(void)
{
    return g_stateCustom;
}

void Pb_StateDir(WCHAR *dir, DWORD cch)
{
    DWORD n;

    if (g_stateCustom) {
        if (cch > 0) {
            wcsncpy(dir, g_stateOverride, cch - 1);
            dir[cch - 1] = 0;
        }
        return;
    }

    n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, cch);
    if (n == 0 || n >= cch) { dir[0] = 0; return; }
    if (wcslen(dir) + wcslen(PB_SUBDIR) + 1 >= cch) { dir[0] = 0; return; }
    wcscat(dir, PB_SUBDIR);
}

/* 采集器桥接目录：沿用旧名 NetSpeedLite，不是笔误。
   VitalsMachine.exe 是 PyInstaller 打的预编译包，machine_collector.py:22 把
   os.path.join(%LOCALAPPDATA%, "NetSpeedLite") 写死在字节码里，本程序无法改。
   v0.1 改名后主程序读 Vitals、采集器仍写 NetSpeedLite，两边对不上，
   读到的永远是启动那一刻迁移过来的旧帧，5 秒后判过期 → 温度恒 '-'。
   所以跨进程交换的两个文件固定走它认的目录，别的状态仍归 Vitals。 */
void Pb_MachineDir(WCHAR *dir, DWORD cch)
{
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, cch);
    if (n == 0 || n >= cch) { dir[0] = 0; return; }
    if (wcslen(dir) + wcslen(PB_MACH_SUBDIR) + 1 >= cch) { dir[0] = 0; return; }
    wcscat(dir, PB_MACH_SUBDIR);
    CreateDirectoryW(dir, NULL);   /* 旧目录被用户清掉也能自愈 */
}

/* v0.1 改名：状态目录 NetSpeedLite → Vitals。
   首次启动把旧目录里的状态文件搬过来，不复制、不覆盖：搬完旧目录自然变空，
   用户已有的累计流量与配置不会因为改名而归零。
   etw_stop.flag 故意不搬——那是"停止"信号，搬过去会让采集器一启动就自杀。 */
void Pb_StateMigrate(void)
{
    static const WCHAR *files[] = {
        L"config.json", L"etw_stats.json", L"etw_totals.json",
        L"etw_auto.flag", L"machine_enable.flag",
        L"app_run.log", L"etw_run.log"
    };
    WCHAR base[MAX_PATH], oldd[MAX_PATH], newd[MAX_PATH], o[MAX_PATH], n[MAX_PATH];
    DWORD i, len;

    /* 便携/灰度目录是独立环境，绝不搬移或清理正式 %LOCALAPPDATA% 数据。 */
    if (g_stateCustom) return;

    len = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;
    swprintf(newd, MAX_PATH, L"%s\\Vitals", base);

    /* 僵尸帧清理：machine_stats.json 不再随改名迁移——采集器只写它认的旧目录，
       搬到 Vitals 只会留一个永不更新的过期帧，5 秒后判失效、温度恒 '-'。
       v0.1 正好撞了这一枪，这里把已经搬过来的当场删掉，读路径见 Pb_MachineDir。 */
    {
        WCHAR stale[MAX_PATH];
        swprintf(stale, MAX_PATH, L"%s\\machine_stats.json", newd);
        if (GetFileAttributesW(stale) != INVALID_FILE_ATTRIBUTES) DeleteFileW(stale);
    }

    swprintf(oldd, MAX_PATH, L"%s\\NetSpeedLite", base);
    if (GetFileAttributesW(oldd) == INVALID_FILE_ATTRIBUTES) return;
    CreateDirectoryW(newd, NULL);

    for (i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        swprintf(o, MAX_PATH, L"%s\\%s", oldd, files[i]);
        swprintf(n, MAX_PATH, L"%s\\%s", newd, files[i]);
        if (GetFileAttributesW(o) == INVALID_FILE_ATTRIBUTES) continue;
        if (GetFileAttributesW(n) != INVALID_FILE_ATTRIBUTES) continue;
        MoveFileExW(o, n, MOVEFILE_COPY_ALLOWED);
    }
    /* 只删空目录；旧目录里若还有别的文件（诊断日志等）就整目录留着，不动用户数据 */
    RemoveDirectoryW(oldd);
}

static void Pb_NormLower(const WCHAR *in, WCHAR *out, DWORD cch)
{
    GetFullPathNameW(in, cch, out, NULL);
    CharLowerBuffW(out, (DWORD)wcslen(out));
}

static void Pb_BuildPath(const WCHAR *dir, const WCHAR *name, WCHAR *out, DWORD cch)
{
    swprintf(out, cch, L"%s%s", dir, name);
}

static DWORD Pb_FileAgeMs(HANDLE h)
{
    FILETIME wt, now;
    ULARGE_INTEGER a, b;
    if (!GetFileTime(h, NULL, NULL, &wt)) return 0;
    GetSystemTimeAsFileTime(&now);
    a.LowPart = wt.dwLowDateTime;  a.HighPart = wt.dwHighDateTime;
    b.LowPart = now.dwLowDateTime; b.HighPart = now.dwHighDateTime;
    if (b.QuadPart < a.QuadPart) return 0;
    return (DWORD)((b.QuadPart - a.QuadPart) / 10000ULL);
}

/* 返回 PB_FIXTURE_*；成功填 down/up/ageMs（ageMs = 文件真实年龄） */
int Pb_FixtureRead(double *down, double *up, DWORD *ageMs)
{
    WCHAR dir[MAX_PATH], fixture[MAX_PATH], normF[MAX_PATH], real[MAX_PATH], normR[MAX_PATH];
    char buf[4096];
    HANDLE h;
    DWORD n = 0, k;
    uint64_t in, out, dt64;
    DWORD dt;
    int i;

    *down = *up = 0.0;
    if (ageMs) *ageMs = 0;

    Pb_StateDir(dir, MAX_PATH);
    if (!dir[0]) return PB_FIXTURE_MISSING;
    Pb_BuildPath(dir, PB_FIXTURE, fixture, MAX_PATH);
    Pb_NormLower(fixture, normF, MAX_PATH);

    for (i = 0; i < 3; ++i) {
        Pb_BuildPath(dir, PB_REAL_FILES[i], real, MAX_PATH);
        Pb_NormLower(real, normR, MAX_PATH);
        if (wcscmp(normF, normR) == 0) return PB_FIXTURE_REALPATH;
    }

    h = CreateFileW(fixture, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return PB_FIXTURE_MISSING;
    if (!ReadFile(h, buf, sizeof(buf) - 1, &n, NULL) || n == 0) {
        CloseHandle(h);
        return PB_FIXTURE_BADJSON;
    }
    buf[n] = 0;
    if (ageMs) *ageMs = Pb_FileAgeMs(h);
    CloseHandle(h);

    /* partial write 防造数：必须右闭合 + 三字段齐全 */
    k = n;
    while (k > 0 && (buf[k-1]==' ' || buf[k-1]=='\t' ||
                     buf[k-1]=='\r' || buf[k-1]=='\n')) --k;
    if (k == 0 || buf[k-1] != '}') return PB_FIXTURE_BADJSON;
    if (!strstr(buf, "\"inOctets\"") || !strstr(buf, "\"outOctets\"") ||
        !strstr(buf, "\"dt_ms\"")) return PB_FIXTURE_BADJSON;

    in   = Pb_JsonFieldU64(buf, "inOctets", 0);
    out  = Pb_JsonFieldU64(buf, "outOctets", 0);
    dt64 = Pb_JsonFieldU64(buf, "dt_ms", 0);
    if (dt64 == 0 || dt64 > 0xFFFFFFFFULL) return PB_FIXTURE_BADJSON;
    dt = (DWORD)dt64;

    *down = (double)in  / ((double)dt / 1000.0);
    *up   = (double)out / ((double)dt / 1000.0);
    return 0;
}

/* 判据只取 CreationTime：本机有 4 个外部采集器持续写，LastWrite 与 Size
   都会抖动，唯一稳定且能抓"删除/重建"的是 CreationTime。 */
static BOOL Pb_Read3(const WCHAR *path, PbFt3 *out)
{
    WIN32_FILE_ATTRIBUTE_DATA fd;
    HANDLE h;
    out->exists = FALSE;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fd)) return FALSE;
    h = CreateFileW(path, FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    out->exists = GetFileTime(h, &out->c, NULL, NULL);
    CloseHandle(h);
    out->size.HighPart = (LONG)fd.nFileSizeHigh;
    out->size.LowPart  = fd.nFileSizeLow;
    return out->exists;
}

/* 文件不存在也记入基线，"不存在→仍不存在"视为未变 */
void Pb_StateSnapshot(void)
{
    WCHAR dir[MAX_PATH], real[MAX_PATH];
    int i;
    Pb_StateDir(dir, MAX_PATH);
    snapValid = FALSE;
    if (!dir[0]) return;
    for (i = 0; i < 3; ++i) {
        Pb_BuildPath(dir, PB_REAL_FILES[i], real, MAX_PATH);
        Pb_Read3(real, &snap[i]);
    }
    snapValid = TRUE;
}

/* M5 起三个状态文件都有常驻写者（采集器每秒 tmp+replace），CreationTime 不再是
   "是否被 selftest 写过"的有效代理。判据收窄为：selftest 不得创建/删除真文件；
   CreationTime 变化数只作诊断输出（state_writers），不判罚。 */
static int stateWriters = 0;

BOOL Pb_StateUntouched(void)
{
    WCHAR dir[MAX_PATH], real[MAX_PATH];
    PbFt3 now;
    int i;
    if (!snapValid) return FALSE;
    Pb_StateDir(dir, MAX_PATH);
    stateWriters = 0;
    for (i = 0; i < 3; ++i) {
        Pb_BuildPath(dir, PB_REAL_FILES[i], real, MAX_PATH);
        Pb_Read3(real, &now);
        if (!snap[i].exists && !now.exists) continue;
        if (!snap[i].exists || !now.exists) return FALSE;
        if (CompareFileTime(&snap[i].c, &now.c)) ++stateWriters;
    }
    return TRUE;
}

int Pb_StateWriters(void)
{
    return stateWriters;
}

/* ================= M5/M6：flag 协议 + etw_stats.json 解析 =================
   采集器是独立提权进程，主程序从不直接收 ETW 事件，只读写这几个文件。
   schema 与 Python 版 etw_collector.py 逐字段一致，不做"优化"。 */

BOOL Pb_FlagPath(const WCHAR *name, WCHAR *out, DWORD cch)
{
    WCHAR dir[MAX_PATH];
    Pb_StateDir(dir, MAX_PATH);
    if (!dir[0]) return FALSE;
    if (wcslen(dir) + wcslen(name) + 1 > cch) return FALSE;
    wcscpy(out, dir);
    wcscat(out, name);
    return TRUE;
}

/* 建/清空 flag：内容写一个 "1"（采集器只判存在，不看内容） */
BOOL Pb_FlagWrite(const WCHAR *name)
{
    WCHAR path[MAX_PATH];
    HANDLE h;
    DWORD n = 0;
    if (!Pb_FlagPath(name, path, MAX_PATH)) return FALSE;
    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    WriteFile(h, "1", 1, &n, NULL);
    CloseHandle(h);
    return TRUE;
}

BOOL Pb_FlagClear(const WCHAR *name)
{
    WCHAR path[MAX_PATH];
    if (!Pb_FlagPath(name, path, MAX_PATH)) return FALSE;
    if (DeleteFileW(path)) return TRUE;
    return GetLastError() == ERROR_FILE_NOT_FOUND;   /* 本来就没有也算清干净 */
}

BOOL Pb_FlagExists(const WCHAR *name)
{
    WCHAR path[MAX_PATH];
    DWORD a;
    if (!Pb_FlagPath(name, path, MAX_PATH)) return FALSE;
    a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES;
}

/* 指定目录的 flag 写/清：只有 machine_stop.flag 需要发到采集器认的目录，
   其余 flag 都是本程序私有的，继续走 Pb_StateDir。 */
BOOL Pb_FlagWriteIn(const WCHAR *dir, const WCHAR *name)
{
    WCHAR path[MAX_PATH];
    HANDLE h;
    DWORD n = 0;
    if (!dir || !dir[0] || wcslen(dir) + wcslen(name) + 1 > MAX_PATH) return FALSE;
    swprintf(path, MAX_PATH, L"%s%s", dir, name);
    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    WriteFile(h, "1", 1, &n, NULL);
    CloseHandle(h);
    return TRUE;
}

BOOL Pb_FlagClearIn(const WCHAR *dir, const WCHAR *name)
{
    WCHAR path[MAX_PATH];
    if (!dir || !dir[0] || wcslen(dir) + wcslen(name) + 1 > MAX_PATH) return FALSE;
    swprintf(path, MAX_PATH, L"%s%s", dir, name);
    if (DeleteFileW(path)) return TRUE;
    return GetLastError() == ERROR_FILE_NOT_FOUND;
}

/* 取 "key": 之后的值起点；局部实现，避免动 jsonlite 的 static 作用域 */
static const char *EtKey(const char *json, const char *key)
{
    char pat[64];
    const char *p;
    if (snprintf(pat, sizeof(pat), "\"%s\"", key) >= (int)sizeof(pat)) return NULL;
    p = strstr(json, pat);
    if (!p) return NULL;
    p = strchr(p, ':');
    return p ? p + 1 : NULL;
}

static void EtStr(const char *json, const char *key, WCHAR *out, int cch)
{
    const char *p = EtKey(json, key);
    int i = 0;
    out[0] = 0;
    if (!p) return;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '"') return;
    ++p;
    while (*p && *p != '"' && i < cch - 1) out[i++] = (WCHAR)(unsigned char)*p++;
    out[i] = 0;
}

/* 解析 "key":{"pid":[a,b],...}；isRate=TRUE 时填已有行，不新建 */
static int EtPairs(const char *json, const char *key, PbEtwRow **rows, int *n, int *cap, int isRate)
{
    const char *p = EtKey(json, key);
    int hit = 0;
    if (!p) return 0;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '{') return 0;
    ++p;
    for (;;) {
        char *end = NULL;
        unsigned long pid;
        double a, b;
        int i, found = -1;

        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') ++p;
        if (*p != '"') break;
        pid = strtoul(p + 1, &end, 10);
        if (end == p + 1 || *end != '"') break;
        p = end + 1;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != ':') break;
        ++p;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != '[') break;
        ++p;
        a = strtod(p, &end);
        if (end == p) break;
        p = end;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != ',') break;
        ++p;
        b = strtod(p, &end);
        if (end == p) break;
        p = end;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p != ']') break;
        ++p;

        if (isRate) {
            for (i = 0; i < *n; ++i)
                if ((*rows)[i].pid == (DWORD)pid) { found = i; break; }
            if (found < 0) continue;          /* rates 有而 totals 没有：丢弃，不造行 */
            (*rows)[found].rateDown = a;
            (*rows)[found].rateUp = b;
            ++hit;
            continue;
        }

        if (*n == *cap) {
            int nc = *cap ? *cap * 2 : 32;
            PbEtwRow *nr = (PbEtwRow *)realloc(*rows, (size_t)nc * sizeof(PbEtwRow));
            if (!nr) return hit;
            *rows = nr;
            *cap = nc;
        }
        (*rows)[*n].pid = (DWORD)pid;
        (*rows)[*n].down = a;
        (*rows)[*n].up = b;
        (*rows)[*n].rateDown = 0.0;
        (*rows)[*n].rateUp = 0.0;
        ++(*n);
        ++hit;
    }
    return hit;
}

void Pb_EtwFree(PbEtwSnap *out)
{
    if (!out) return;
    if (out->rows) { free(out->rows); out->rows = NULL; }
    out->n = 0;
    out->cap = 0;
}

/* 返回值见 PB_ETW_*；成功时 rows 由调用方 free */
int Pb_EtwRead(PbEtwSnap *out)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    char *buf;
    HANDLE h;
    DWORD n = 0, k;
    DWORD size;
    DWORD ageMs = 0;

    if (!out) return PB_ETW_MISSING;
    Pb_EtwFree(out);
    out->enabled = FALSE;
    out->updated[0] = 0;
    out->since[0] = 0;

    Pb_StateDir(dir, MAX_PATH);
    if (!dir[0]) return PB_ETW_MISSING;
    if (wcslen(dir) + 20 > MAX_PATH) return PB_ETW_MISSING;
    wcscpy(path, dir);
    wcscat(path, L"etw_stats.json");

    /* 必须共享 DELETE：采集器用 tmp + MoveFileEx 替换，replace 要删目标文件；
       读侧不共享删除会造成 SHARING_VIOLATION → 采集器静默丢帧（偶发 ageMs 翻倍） */
    h = CreateFileW(path, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return PB_ETW_MISSING;
    size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size == 0 || size > (256u << 10)) {
        CloseHandle(h);
        return PB_ETW_BADJSON;
    }
    buf = (char *)malloc(size + 1);
    if (!buf) { CloseHandle(h); return PB_ETW_BADJSON; }
    if (!ReadFile(h, buf, size, &n, NULL) || n == 0) {
        free(buf); CloseHandle(h);
        return PB_ETW_BADJSON;
    }
    buf[n] = 0;
    /* 新鲜度必须取文件 mtime 年龄，不能取"读到的时刻"：
       采集器被 kill 后文件还在，读到的时刻永远是 now，会一直假报"运行中"。
       updated 字段只有 HH:MM:SS，跨午夜会误判，故只作显示用。 */
    ageMs = Pb_FileAgeMs(h);
    CloseHandle(h);

    /* partial write 防造数：必须右闭合 + 关键字段齐全 */
    k = n;
    while (k > 0 && (buf[k-1]==' ' || buf[k-1]=='\t' || buf[k-1]=='\r' || buf[k-1]=='\n')) --k;
    if (k == 0 || buf[k-1] != '}' || !strstr(buf, "\"enabled\"")) {
        free(buf);
        return PB_ETW_BADJSON;
    }

    EtStr(buf, "updated", out->updated, 16);
    EtStr(buf, "error",   out->err, 64);
    EtStr(buf, "since", out->since, 24);
    /* dbg:[raw,net,rows,pump,enable_alt,start_existing,cb]，第 7 位是回调入口次数。
       采集器"启用了却一次事件都没收到"是真实存在的状态（2026-12-08 真机矩阵三次
       全零），UI 必须能说出这句，不能一律显示"运行中"。 */
    {
        const char *d = strstr(buf, "\"dbg\":[");
        if (d) {
            char *p = (char *)d + 7;
            int i;
            for (i = 0; i < 7; ++i) {
                long v = strtol(p, &p, 10);
                if (i == 6) { out->calls = v; break; }
                if (*p != ',') break;
                ++p;
            }
        }
    }
    out->enabled = Pb_JsonFieldBool(buf, "enabled", 0) ? TRUE : FALSE;
    /* "src":"estats" —— 采集器已从 ETW 降级到 GetPerTcpConnectionEStats（仅 TCP）。
       不解析这条，UI 会一边显示"未返回事件"一边又有数，自相矛盾。 */
    out->srcEstats = (strstr(buf, "\"src\":\"estats\"") != NULL);
    /* seenTick 语义 = "该帧的生成时刻"，由文件年龄反推，供调用方判 5s 过期 */
    out->seenTick = GetTickCount64() - (ULONGLONG)ageMs;
    if (!out->enabled) { free(buf); return PB_ETW_DISABLED; }

    EtPairs(buf, "totals", &out->rows, &out->n, &out->cap, 0);
    EtPairs(buf, "rates",  &out->rows, &out->n, &out->cap, 1);
    free(buf);
    return PB_ETW_OK;
}

