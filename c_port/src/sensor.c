/* M3 传感器桥：只读 machine_stats.json（温度/功率来自外部采集器），
   负载与内存改由本进程直接采样——C 版没有 Python 那套采集器，
   以前整块依赖文件，文件只有 {"enabled":false} 时 8 格全 '-'。
   现在：负载/内存永远有值，温度/功率拿到才显示。
   selftest 用专用 fixture 路径注入。 */
#include "vitals.h"
#include <math.h>
#include <pdh.h>
#include <pdhmsg.h>

#define PB_MACHINE_FILE  L"machine_stats.json"
#define PB_SENSOR_FIXTURE L"selftest_sensor_fixture.json"
#define PB_STALE_MS      5000     /* Python machine_collector.py:8 的 5s 口径 */

/* jsonlite 的 Pb_JsonFieldDouble 对 "null"/字符串会用 strtod 造 0；
   这里只认真正的 JSON number，其余一律 NaN。 */
static double Pb_Num(const char *json, const char *key)
{
    const char pat[128];
    const char *p, *end;
    char buf[128];
    double v;

    if (snprintf((char *)pat, sizeof(pat), "\"%s\"", key) >= (int)sizeof(pat))
        return NAN;
    p = strstr(json, pat);
    if (!p) return NAN;
    p = strchr(p, ':');
    if (!p) return NAN;
    ++p;
    while (*p == ' ' || *p == '\t') ++p;
    if (!(*p == '-' || (*p >= '0' && *p <= '9') || *p == '.')) return NAN;

    /* 截到分隔符，杜绝尾随垃圾被 strtod 吞掉 */
    end = p;
    while (*end && *end != ',' && *end != '}' && *end != ' ' &&
           *end != '\t' && *end != '\r' && *end != '\n') ++end;
    if ((size_t)(end - p) >= sizeof(buf)) return NAN;
    memcpy(buf, p, (size_t)(end - p));
    buf[end - p] = 0;
    v = strtod(buf, NULL);
    return v;
}

/* Python read_machine_state(:599-615) 用 JSON 的 "updated" HH:MM:SS
   与本机当前时间比较，abs(Δ)>5s 才失效（Δ==5s 仍有效）。文件 mtime 不参与。 */
static void Pb_JsonStr(const char *json, const char *key, char *out, int cch)
{
    char pat[128];
    const char *p, *q;
    int n;
    out[0] = 0;
    if (snprintf(pat, sizeof(pat), "\"%s\"", key) >= (int)sizeof(pat)) return;
    p = strstr(json, pat);
    if (!p) return;
    p = strchr(p, ':');
    if (!p) return;
    ++p;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '"') return;
    q = ++p;
    while (*q && *q != '"') ++q;
    n = (int)(q - p);
    if (n >= cch) n = cch - 1;
    memcpy(out, p, (size_t)n);
    out[n] = 0;
}

static int Pb_SecOfDay(const char *s)
{
    int h, m, sec;
    if (!s || strlen(s) < 8 || s[2] != ':' || s[5] != ':') return -1;
    if (sscanf(s, "%2d:%2d:%2d", &h, &m, &sec) != 3) return -1;
    if (h < 0 || h > 23 || m < 0 || m > 59 || sec < 0 || sec > 59) return -1;
    return h * 3600 + m * 60 + sec;
}

static DWORD Pb_AgeMs(HANDLE h)
{
    FILETIME wt, now;
    ULARGE_INTEGER a, b;
    if (!GetFileTime(h, NULL, NULL, &wt)) return 0xFFFFFFFFUL;
    GetSystemTimeAsFileTime(&now);
    a.LowPart = wt.dwLowDateTime;  a.HighPart = wt.dwHighDateTime;
    b.LowPart = now.dwLowDateTime; b.HighPart = now.dwHighDateTime;
    if (b.QuadPart < a.QuadPart) return 0;
    return (DWORD)((b.QuadPart - a.QuadPart) / 10000ULL);
}

void Pb_SensorInit(PbSensors *s)
{
    if (!s) return;
    ZeroMemory(s, sizeof(*s));
    s->cpu_temp = s->cpu_power = s->cpu_load = NAN;
    s->gpu_temp = s->gpu_power = s->gpu_load = s->gpu_mem_used = NAN;
    s->ram_used = s->ram_total = s->ram_load = NAN;
    s->ageMs = 0xFFFFFFFFUL;
}

/* 读指定路径；返回 0=成功（字段可为 NaN），1=文件缺失，2=坏 JSON/stale */
int Pb_SensorReadFile(const WCHAR *path, PbSensors *out)
{
    char buf[16384];
    DWORD n = 0, k;
    HANDLE h;
    Pb_SensorInit(out);

    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 1;
    if (!ReadFile(h, buf, sizeof(buf) - 1, &n, NULL) || n == 0) {
        CloseHandle(h);
        return 2;
    }
    buf[n] = 0;
    out->ageMs = Pb_AgeMs(h);
    CloseHandle(h);

    /* partial write 防造数：必须右闭合，且 enabled / sensors 两个键齐全 */
    k = n;
    while (k > 0 && (buf[k-1]==' ' || buf[k-1]=='\t' ||
                     buf[k-1]=='\r' || buf[k-1]=='\n')) --k;
    if (k == 0 || buf[k-1] != '}') return 2;
    if (!strstr(buf, "\"enabled\"") || !strstr(buf, "\"sensors\"")) return 2;

    out->enabled = Pb_JsonFieldBool(buf, "enabled", 0);
    out->ok      = Pb_JsonFieldBool(buf, "ok", 0);
    out->admin   = Pb_JsonFieldBool(buf, "admin", 0);

    out->cpu_temp     = Pb_Num(buf, "cpu_temp");
    out->cpu_power    = Pb_Num(buf, "cpu_power");
    out->cpu_load     = Pb_Num(buf, "cpu_load");
    out->gpu_temp     = Pb_Num(buf, "gpu_temp");
    out->gpu_power    = Pb_Num(buf, "gpu_power");
    out->gpu_load     = Pb_Num(buf, "gpu_load");
    out->gpu_mem_used = Pb_Num(buf, "gpu_mem_used");
    out->ram_used     = Pb_Num(buf, "ram_used");
    out->ram_total    = Pb_Num(buf, "ram_total");
    out->ram_load     = Pb_Num(buf, "ram_load");

    /* 退出帧 {"enabled":false,...} 与 stale 都按整帧失效：
       8 个值格全置 NaN，UI 侧据此画 '-'（视觉成员 :1225 口径） */
    if (!out->enabled) { Pb_SensorInit(out); return 2; }
    {
        char upd[32];
        SYSTEMTIME st;
        int uSec, nSec, diff;
        Pb_JsonStr(buf, "updated", upd, sizeof(upd));
        uSec = Pb_SecOfDay(upd);
        GetLocalTime(&st);
        nSec = st.wHour * 3600 + st.wMinute * 60 + st.wSecond;
        if (uSec < 0) { Pb_SensorInit(out); return 2; }
        /* 环形差：23:59:59 -> 00:00:01 是 2s，不是 86398s。
           显示语义仍是「abs(Δ)>5s 失效」，只是跨午夜按最近时刻算。 */
        diff = nSec - uSec;
        if (diff >  43200) diff -= 86400;
        if (diff < -43200) diff += 86400;
        if (diff < 0) diff = -diff;
        out->staleSec = diff;
        if (diff > 5) {
            int keep = diff;
            BOOL keepEnabled = out->enabled, keepOk = out->ok, keepAdmin = out->admin;
            Pb_SensorInit(out);
            /* 保留帧标志：selftest 要能区分「updated 过期」与「退出帧 enabled=false」 */
            out->staleSec = keep;
            out->enabled = keepEnabled;
            out->ok = keepOk;
            out->admin = keepAdmin;
            return 2;               /* 严格大于，对齐 :606 */
        }
        /* 二级兜底：updated 只有 HH:MM:SS，跨整天或时钟整步进时无日期信息。
           ageMs>15s 且不是未来 mtime（Pb_AgeMs 对未来返回 0）则同样判失效。 */
        if (out->ageMs > 15000) {
            Pb_SensorInit(out);
            return 2;
        }
    }
    return 0;
}

/* ---------- 本地采样：CPU / GPU / 内存 ---------- */
/* GetSystemTimes 差分。返回值 0..100，-1 = 还拿不到（首次无基线 / 调用失败）。 */
static double Pb_CpuLoadLocal(void)
{
    static ULONGLONG pIdle, pKernel, pUser;
    static int base;
    FILETIME fi, fk, fu;
    ULONGLONG i, k, u, di, dk, du, total;

    if (!GetSystemTimes(&fi, &fk, &fu)) return -1.0;
    i = ((ULONGLONG)fi.dwHighDateTime << 32) | fi.dwLowDateTime;
    k = ((ULONGLONG)fk.dwHighDateTime << 32) | fk.dwLowDateTime;
    u = ((ULONGLONG)fu.dwHighDateTime << 32) | fu.dwLowDateTime;
    if (!base) { base = 1; pIdle = i; pKernel = k; pUser = u; return -1.0; }
    di = i - pIdle;
    dk = k - pKernel;
    du = u - pUser;
    pIdle = i; pKernel = k; pUser = u;
    total = dk + du;                    /* kernel 时间已含 idle，不能再加 idle */
    if (!total) return -1.0;
    {
        double busy = (double)(total - di) * 100.0 / (double)total;
        if (busy < 0.0) busy = 0.0;
        if (busy > 100.0) busy = 100.0;
        return busy;
    }
}

/* GPU：PDH 的 "\GPU Engine(*)\Utilization Percentage" 每个引擎一条实例。
   直接把所有实例相加会超过 100（同一帧被 3D/Copy/Video 各算一次），
   所以按 engtype 分组求和，取最大那一组——这才是"GPU 有多忙"。 */
static double Pb_GpuLoadLocal(void)
{
    static PDH_HQUERY  q;
    static PDH_HCOUNTER c;
    static int init;                    /* 0=未试 1=可用 -1=不可用 */
    struct Grp { WCHAR key[24]; int len; double sum; } g[8];
    PDH_FMT_COUNTERVALUE_ITEM_W *it;
    PDH_STATUS st;
    DWORD size = 0, count = 0, i;
    double best = 0.0;
    int ng = 0, j;

    if (!init) {
        init = -1;
        if (PdhOpenQueryW(NULL, 0, &q) == ERROR_SUCCESS) {
            st = PdhAddEnglishCounterW(q, L"\\GPU Engine(*)\\Utilization Percentage", 0, &c);
            if (st == ERROR_SUCCESS) {
                PdhCollectQueryData(q);
                init = 1;
            } else {
                PdhCloseQuery(q);
                q = NULL;
            }
        }
    }
    if (init != 1) return -1.0;
    if (PdhCollectQueryData(q) != ERROR_SUCCESS) return -1.0;

    st = PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &count, NULL);
    if (st != PDH_MORE_DATA || size == 0 || count == 0) return 0.0;  /* 无引擎实例 = 闲置 */
    it = (PDH_FMT_COUNTERVALUE_ITEM_W *)malloc(size);
    if (!it) return -1.0;
    st = PdhGetFormattedCounterArrayW(c, PDH_FMT_DOUBLE, &size, &count, it);
    if (st != ERROR_SUCCESS) { free(it); return -1.0; }

    for (i = 0; i < count; ++i) {
        const WCHAR *nm = it[i].szName, *k;
        int kl = 0, found = -1;
        if (it[i].FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
            it[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA) continue;
        k = wcsstr(nm, L"engtype_");
        if (!k) continue;
        k += 8;
        while (k[kl] && kl < 23) ++kl;
        for (j = 0; j < ng; ++j)
            if (g[j].len == kl && !wcsncmp(g[j].key, k, kl)) { found = j; break; }
        if (found < 0) {
            if (ng >= 8) continue;
            found = ng++;
            wcsncpy(g[found].key, k, 23);
            g[found].key[23] = 0;
            g[found].len = kl;
            g[found].sum = 0.0;
        }
        g[found].sum += it[i].FmtValue.doubleValue;
    }
    free(it);
    for (j = 0; j < ng; ++j) if (g[j].sum > best) best = g[j].sum;
    if (best < 0.0) best = 0.0;
    if (best > 100.0) best = 100.0;
    return best;
}

int Pb_SensorSample(PbSensors *out)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    PbSensors file;
    int rc = 1;

    if (!out) return 1;
    Pb_SensorInit(out);                 /* 全 NaN 起底：拿不到的字段保持 '-' */

    /* 采集器写的是桥接目录（它认旧名 NetSpeedLite），不是本程序的状态目录 */
    Pb_MachineDir(dir, MAX_PATH);
    if (dir[0]) {
        swprintf(path, MAX_PATH, L"%s%s", dir, PB_MACHINE_FILE);
        rc = Pb_SensorReadFile(path, &file);
    }

    /* 本地采样：不依赖任何外部进程，也不需要管理员 */
    {
        double c = Pb_CpuLoadLocal();
        double g = Pb_GpuLoadLocal();
        MEMORYSTATUSEX ms;
        if (c < 0.0) {
            /* 首次没有基线，差值算不出来。只在第一次补一个 120ms 的短间隔，
               否则启动后头一秒 CPU 恒 '-'（用户第一眼就看到空）。 */
            static int warmed;
            if (!warmed) { warmed = 1; Sleep(120); c = Pb_CpuLoadLocal(); }
        }
        if (c >= 0.0) { out->cpu_load = c; out->ok = TRUE; }
        if (g >= 0.0) { out->gpu_load = g; out->ok = TRUE; }
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms)) {
            /* 契约是 GB（machine_stats.json 里 Python 采集器就按 GB 写，
               detail.c 直接 "%.1f GB" 打印）。这里必须除，不能给字节数。 */
            out->ram_total = (double)ms.ullTotalPhys / 1073741824.0;
            out->ram_used  = (double)(ms.ullTotalPhys - ms.ullAvailPhys) / 1073741824.0;
            out->ram_load  = (double)ms.dwMemoryLoad;
            out->ok = TRUE;
        }
    }

    /* 外部文件只补本地拿不到的量（温度、功率、显存）；有值才覆盖。
       P6 白名单收紧（2026-12-08 20:50 实测）：
       - 采集器 ram_total 用 ram_used/(ram_load/100) 反推，实测 73 GB，
         与 GlobalMemoryStatusEx 的 32.0 GB 冲突；ram_* / *_load 一律不覆盖，
         否则会重演 v1.1 修过的"内存数字错"。负载也保持 C 版自家口径。
       - 非管理员下 LHM 把 cpu_power 报成 0.0 占位值（真功率要 MSR/Ring0），
         所以功率/显存仅在 file.admin 且是真值(>0.5)时才采信。 */
    if (rc == 0) {
        out->enabled  = file.enabled;
        out->admin    = file.admin;
        out->staleSec = file.staleSec;
        if (!isnan(file.cpu_temp))     out->cpu_temp = file.cpu_temp;
        if (!isnan(file.gpu_temp))     out->gpu_temp = file.gpu_temp;
        if (file.admin) {
            if (!isnan(file.cpu_power)    && file.cpu_power    > 0.5)
                out->cpu_power    = file.cpu_power;
            if (!isnan(file.gpu_power)    && file.gpu_power    > 0.5)
                out->gpu_power    = file.gpu_power;
            if (!isnan(file.gpu_mem_used) && file.gpu_mem_used > 0.0)
                out->gpu_mem_used = file.gpu_mem_used;
        }
    }
    return 0;                           /* 本地数据永远可用 */
}

/* M3 验收④：只读校验 etw_totals.json 的 boot/since/totals schema。
   按计划 :152 口径：totals 每个值必须是 [down,up] 二元组；
   boot 是 int、since 是字符串，不参与 len==2 断言（实机已核）。 */
/* 单次扫描：0=通过，1=文件缺失/无数据（N/A），2=schema 坏；reason 写具体失败点 */
int Pb_TotalsScan(const char *buf, int *entries, char *reason, int cch)
{
    const char *p;
    int bad = 0;
    *entries = 0;
    reason[0] = 0;

    if (!strstr(buf, "\"boot\"") || !strstr(buf, "\"since\"") ||
        !strstr(buf, "\"totals\"")) {
        snprintf(reason, cch, "missing_keys");
        return 2;
    }
    p = strstr(buf, "\"totals\"");
    p = strchr(p, '{');
    if (!p) { snprintf(reason, cch, "no_totals_obj"); return 2; }
    ++p;
    while (*p && *p != '}') {
        const char *lb, *rb, *q, *s, *comma = NULL;
        int commas = 0;
        if (*p != '"') { ++p; continue; }
        q = p + 1;
        while (*q && *q != '"') ++q;
        if (!*q) { snprintf(reason, cch, "unterminated_key"); return 2; }
        p = q + 1;
        while (*p == ' ' || *p == ':') ++p;
        if (*p != '[') { snprintf(reason, cch, "no_array"); return 2; }
        lb = p + 1;
        rb = strchr(lb, ']');
        if (!rb) { snprintf(reason, cch, "unterminated_array"); return 2; }
        for (s = lb; s < rb; ++s) if (*s == ',') { ++commas; comma = s; }
        if (commas != 1 || !comma) { snprintf(reason, cch, "len_not_2"); return 2; }
        for (s = lb; s < comma; ++s) {
            if (*s == ' ' || *s == '\t') continue;
            if (*s < '0' || *s > '9') { bad = 1; break; }
        }
        if (bad) { snprintf(reason, cch, "bad_first"); return 2; }
        for (s = comma + 1; s < rb; ++s) {
            if (*s == ' ' || *s == '\t') continue;
            if (*s < '0' || *s > '9') { bad = 1; break; }
        }
        if (bad) { snprintf(reason, cch, "bad_second"); return 2; }
        ++*entries;
        p = rb + 1;
    }
    /* "totals":{} 是契约内的合法状态（采集器活着但还没见到任何进程），
       结构没错、只是没数据。以前返 2 让 --selftest=proc 恒红，
       在"ETW 拿不到事件"的机器上等同于把上游故障伪装成解析器故障。 */
    if (*entries == 0) { snprintf(reason, cch, "empty_totals"); return 1; }
    return 0;
}

/* 只读校验；外部采集器可能正在重写，最多 3 次 ×100ms。
   返回 1=缺失（M3 按 N/A 处理），2=schema 坏，0=通过。 */
int Pb_TotalsCheck(char *detail, int cch)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    char buf[262144], reason[64];
    DWORD n = 0;
    HANDLE h;
    int attempt, entries = 0, rc = 2;

    if (detail && cch > 0) detail[0] = 0;
    Pb_StateDir(dir, MAX_PATH);
    if (!dir[0]) return 1;
    swprintf(path, MAX_PATH, L"%s%s", dir, L"etw_totals.json");

    for (attempt = 0; attempt < 3; ++attempt) {
        /* FILE_SHARE_DELETE：不挡住采集器的 os.replace；
           CreateFile 失败也重试——采集器持写句柄的瞬间正是 SHARING_VIOLATION 高发期 */
        h = CreateFileW(path, GENERIC_READ,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h == INVALID_HANDLE_VALUE) { rc = 1; Sleep(100); continue; }
        n = 0;
        if (!ReadFile(h, buf, sizeof(buf) - 1, &n, NULL) || n == 0) {
            CloseHandle(h);
            rc = 2;
            Sleep(100);
            continue;
        }
        buf[n] = 0;
        CloseHandle(h);
        rc = Pb_TotalsScan(buf, &entries, reason, sizeof(reason));
        if (rc == 0) break;
        if (attempt < 2) Sleep(100);
    }
    if (detail && cch > 0) {
        if (rc == 0)
            snprintf(detail, cch, "keys=boot,since,totals entries=%d all_len2=1 scope=totals_only", entries);
        else if (rc == 1)
            snprintf(detail, cch, "totals_skip=1 reason=missing");
        else
            snprintf(detail, cch, "totals_bad=%s entries=%d", reason, entries);
    }
    return rc;
}
