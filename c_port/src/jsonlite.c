/* 字段级 JSON 读取：只取本程序写出的扁平 schema，不做完整解析器 */
#include "pulsebar.h"
#include <string.h>
#include <stdlib.h>
#include <errno.h>

static const char *Pb_FindKey(const char *json, const char *key)
{
    char pat[128];
    const char *p;
    if (!json || !key) return NULL;
    if (snprintf(pat, sizeof(pat), "\"%s\"", key) >= (int)sizeof(pat)) return NULL;
    p = strstr(json, pat);
    if (!p) return NULL;
    p = strchr(p, ':');
    return p ? p + 1 : NULL;
}

int Pb_JsonFieldInt(const char *json, const char *key, int fallback)
{
    const char *p = Pb_FindKey(json, key);
    long v;
    if (!p) return fallback;
    while (*p == ' ' || *p == '\t') ++p;
    v = strtol(p, NULL, 10);
    return (int)v;
}

double Pb_JsonFieldDouble(const char *json, const char *key, double fallback)
{
    const char *p = Pb_FindKey(json, key);
    double v;
    if (!p) return fallback;
    while (*p == ' ' || *p == '\t') ++p;
    v = strtod(p, NULL);
    return v;
}

int Pb_JsonFieldBool(const char *json, const char *key, int fallback)
{
    const char *p = Pb_FindKey(json, key);
    if (!p) return fallback;
    while (*p == ' ' || *p == '\t') ++p;
    if (!strncmp(p, "true", 4))  return 1;
    if (!strncmp(p, "false", 5)) return 0;
    return fallback;
}

uint64_t Pb_JsonFieldU64(const char *json, const char *key, uint64_t fallback)
{
    const char *p = Pb_FindKey(json, key);
    char *end = NULL;
    unsigned long long v;
    if (!p) return fallback;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '"' && *p != '0' && !(*p >= '1' && *p <= '9')) return fallback;
    errno = 0;
    v = strtoull(p, &end, 10);
    if (errno == ERANGE || end == p) return fallback;
    /* 允许数字后跟 , } 空白，拒绝残留垃圾（防 partial write 造数） */
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end != 0 && *end != ',' && *end != '}') return fallback;
    return (uint64_t)v;
}
