/*
 * heap_tokx.c —— tokx 堆占用与分配次数验收（题面“峰值堆量不超过串长的
 * 一倍半”+ 背景里旧实现“串长 1.3 倍 / 每个词一块”的诊断）。
 *
 * 用 -Wl,--wrap 把本可执行文件内所有 malloc/realloc/free 重定向到本文件
 * 的插桩包装器（只插桩本程序，不碰 libc 内部），用静态开放寻址表记录每个
 * 存活块的请求字节数：
 *
 *   - tkx_cut_blob（Python 两次封送用的产品路径）一次切分只有 **1 次**
 *     malloc（头+偏移表+载荷+安全垫在同一块），峰值请求字节 / 输入串长
 *     在题面规模负载上 <= 1.5；释放后计数归零（无泄漏）；
 *   - tkx_index（性能闸门原语）使用调用方缓冲，切分期间 **0 次**堆分配；
 *   - 末尾用与旧 p3_tokenize 同构的逐词 malloc 路径做对照，复现
 *     “几百/几千个互不相邻小堆块、峰值约 1.3x L”的旧画像。
 *
 * 编译见 Makefile 的 heap_tokx 规则（带 --wrap；ASan 模式不构建本目标）。
 * 退出码：0 通过，非 0 有失败。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "tokx.h"
#include "perf3.h"

/* ---------------- 包装分配器 + 块表（与同族 heap_split 同口径） ---------------- */
extern void *__real_malloc(size_t n);
extern void *__real_realloc(void *p, size_t n);
extern void __real_free(void *p);

#define HS_CAP (1u << 20)
#define ST_EMPTY 0
#define ST_USED  1
#define ST_TOMB  2

typedef struct { void *p; size_t sz; int st; } Slot;
static Slot g_tab[HS_CAP]; /* 静态 BSS，约 24MiB，不经被插桩的 malloc */

static long g_live = 0;
static long g_peak_delta = 0;
static int  g_phase = 0;
static long g_malloc_calls = 0, g_realloc_calls = 0;
static long g_malloc_base = 0, g_realloc_base = 0;

static uint32_t hs_hash(void *p) {
    uintptr_t x = (uintptr_t)p;
    x ^= x >> 30; x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27; x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return (uint32_t)(x & (HS_CAP - 1));
}

static void tab_insert(void *p, size_t sz) {
    uint32_t h = hs_hash(p), tomb = HS_CAP;
    for (uint32_t k = 0; k < HS_CAP; ++k) {
        uint32_t i = (h + k) & (HS_CAP - 1);
        if (g_tab[i].st == ST_USED && g_tab[i].p == p) { g_tab[i].sz = sz; return; }
        if (g_tab[i].st == ST_EMPTY) {
            uint32_t j = (tomb != HS_CAP) ? tomb : i;
            g_tab[j].p = p; g_tab[j].sz = sz; g_tab[j].st = ST_USED;
            return;
        }
        if (g_tab[i].st == ST_TOMB && tomb == HS_CAP) tomb = i;
    }
}

static size_t tab_remove(void *p) {
    uint32_t h = hs_hash(p);
    for (uint32_t k = 0; k < HS_CAP; ++k) {
        uint32_t i = (h + k) & (HS_CAP - 1);
        if (g_tab[i].st == ST_EMPTY) return 0;
        if (g_tab[i].st == ST_USED && g_tab[i].p == p) {
            size_t s = g_tab[i].sz;
            g_tab[i].st = ST_TOMB; g_tab[i].p = NULL; g_tab[i].sz = 0;
            return s;
        }
    }
    return 0;
}

static size_t tab_size(void *p) {
    uint32_t h = hs_hash(p);
    for (uint32_t k = 0; k < HS_CAP; ++k) {
        uint32_t i = (h + k) & (HS_CAP - 1);
        if (g_tab[i].st == ST_EMPTY) return 0;
        if (g_tab[i].st == ST_USED && g_tab[i].p == p) return g_tab[i].sz;
    }
    return 0;
}

static void phase_update(void) {
    if (g_phase) { long d = g_live; if (d > g_peak_delta) g_peak_delta = d; }
}

void *__wrap_malloc(size_t n) {
    void *p = __real_malloc(n);
    if (p) { tab_insert(p, n); g_live += (long)n; g_malloc_calls++; phase_update(); }
    return p;
}
void __wrap_free(void *p) {
    if (!p) return;
    size_t s = tab_remove(p);
    if (s) g_live -= (long)s;
    __real_free(p);
}
void *__wrap_realloc(void *p, size_t n) {
    if (!p) return __wrap_malloc(n);
    if (n == 0) { __wrap_free(p); return NULL; }
    size_t old = tab_size(p);
    void *q = __real_realloc(p, n);
    if (q) {
        tab_remove(p); tab_insert(q, n);
        g_live += (long)n - (long)old;
        g_realloc_calls++;
        phase_update();
    }
    return q;
}

static void phase_begin(void) {
    memset(g_tab, 0, sizeof g_tab);
    g_live = 0; g_peak_delta = 0;
    g_malloc_base = g_malloc_calls; g_realloc_base = g_realloc_calls;
    g_phase = 1;
}
static long phase_mallocs(void) { return g_malloc_calls - g_malloc_base; }
static long phase_reallocs(void) { return g_realloc_calls - g_realloc_base; }

/* ---------------- 负载生成 ---------------- */

/* 题面开场负载：约 3600 字节，w%06u（7 字节/词），分隔符在 2 个集合字符
 * （',' 与 ' '）间轮转 —— 与基线探针复现“9 微秒”的同一构造。 */
static char *make_3600(size_t *out_L, const char *dset, size_t nd) {
    size_t cap = 4096;
    char *s = (char *)malloc(cap);
    size_t p = 0, di = 0;
    unsigned i = 0;
    while (p < 3600) {
        int w = snprintf(s + p, cap - p, "w%06u", i++);
        if ((size_t)w > cap - p) { memset(s + p, 'x', cap - p); p = cap; break; }
        p += (size_t)w;
        if (p < 3600) s[p++] = dset[di++ % nd];
    }
    s[p] = 0;
    *out_L = p;
    return s;
}

/* 50 万词规格负载：w%06zu（7 字节/词）+ 单空格，L ≈ 4.0MB。 */
static char *make_500k(size_t *out_L) {
    size_t N = 500000, cap = N * 8 + 64;
    char *s = (char *)malloc(cap);
    size_t p = 0;
    for (size_t i = 0; i < N; ++i) {
        p += (size_t)snprintf(s + p, cap - p, "w%06zu", i);
        if (i + 1 < N) s[p++] = ' ';
    }
    s[p] = 0;
    *out_L = p;
    return s;
}

/* 同族标准密度负载：N 个恰好 20 字节的 seg%017zu 词，逗号连接。 */
static char *make_20byte(size_t N, size_t *out_L) {
    size_t cap = N * 21 + 16;
    char *s = (char *)malloc(cap);
    size_t p = 0;
    for (size_t i = 0; i < N; ++i) {
        int w = snprintf(s + p, cap - p, "seg%017zu", i);
        p += (size_t)w;
        if (i + 1 < N) s[p++] = ',';
    }
    s[p] = 0;
    *out_L = p;
    return s;
}

static int g_fail = 0;

static void check_blob_gear(const char *name, const char *s, size_t L,
                           const char *d, size_t nd, double limit) {
    phase_begin();
    void *b = NULL; size_t bl = 0;
    int rc = tkx_cut_blob(s, L, d, nd, &b, &bl);
    long peak = g_peak_delta, nm = phase_mallocs(), nr = phase_reallocs();
    g_phase = 0;
    double rp = (double)peak / (double)L;
    printf("  BLOB %-14s L=%8zu w? rc=%d 峰值=%8ld B  峰/L=%.3f (限 %.2f)  malloc=%ld realloc=%ld bloblen=%zu\n",
           name, L, rc, peak, rp, limit, nm, nr, bl);
    if (rc != 0 || !b) { printf("    FAIL: cut_blob 失败 @%s\n", name); g_fail++; }
    if (rp > limit + 1e-9) { printf("    FAIL: 峰值堆 %.3f x L > %.2f @%s\n", rp, limit, name); g_fail++; }
    if (nm != 1) { printf("    FAIL: blob 路径分配次数 %ld != 1 @%s\n", nm, name); g_fail++; }
    if (nr != 0) { printf("    FAIL: blob 路径不应 realloc @%s\n", name); g_fail++; }
    tkx_blob_free(b);
    if (g_live != 0) { printf("    FAIL: 释放后仍有 %ld B 存活（泄漏）@%s\n", g_live, name); g_fail++; }
}

static void check_index_zero_alloc(const char *name, const char *s, size_t L,
                                  const char *d, size_t nd) {
    uint32_t *st = (uint32_t *)malloc((L + 2) * sizeof(uint32_t)); /* 阶段外分配 */
    phase_begin();
    size_t w = tkx_index(s, L, d, nd, st, L + 2);
    long peak = g_peak_delta, nm = phase_mallocs();
    g_phase = 0;
    printf("  IDX  %-14s L=%8zu w=%zu 阶段内峰值=%ld B malloc=%ld（应为 0）\n",
           name, L, w, peak, nm);
    if (w == (size_t)-1) { printf("    FAIL: index 返回 -1 @%s\n", name); g_fail++; }
    if (nm != 0 || peak != 0) { printf("    FAIL: 热索引路径发生堆分配 @%s\n", name); g_fail++; }
    free(st);
}

/* 旧 p3_tokenize 同构对照：每词一次 malloc（out 数组在阶段外分配）。 */
static void check_old_contrast(const char *name, const char *s, size_t L,
                               const char *d) {
    size_t cap = L + 16;
    char **out = (char **)malloc(cap * sizeof(char *));
    phase_begin();
    size_t got = p3_tokenize(s, d, out, cap);
    long peak = g_peak_delta, nm = phase_mallocs();
    g_phase = 0;
    double rp = (double)peak / (double)L;
    printf("  OLD  %-14s L=%8zu words=%6zu 峰值=%8ld B 峰/L=%.3f  malloc=%ld（~词数+1）\n",
           name, L, got, peak, rp, nm);
    for (size_t i = 0; i < got; ++i) free(out[i]);
    free(out);
}

int main(void) {
    setbuf(stdout, NULL);
    tkx_test_force_impl(0); /* 0 不被 setter 接受；保持运行时自动分发 */
    printf("heap_tokx（请求字节口径，--wrap 插桩；内核=%s）\n", tkx_impl());
    printf("硬指标：题面规模负载 blob 峰值/L <= 1.5；index 热路径 0 分配；无泄漏。\n\n");

    size_t L3600_2 = 0;
    char *s3600d2 = make_3600(&L3600_2, ", ", 2);
    check_blob_gear("3600/d2", s3600d2, L3600_2, ", ", 2, 1.5);
    check_index_zero_alloc("3600/d2", s3600d2, L3600_2, ", ", 2);
    check_old_contrast("3600/d2", s3600d2, L3600_2, ", ");
    free(s3600d2);

    size_t L3600_8 = 0;
    const char *d8 = ",;| \t\n\r:";
    char *s3600d8 = make_3600(&L3600_8, d8, 8);
    check_blob_gear("3600/d8", s3600d8, L3600_8, d8, 8, 1.5);
    check_index_zero_alloc("3600/d8", s3600d8, L3600_8, d8, 8);
    check_old_contrast("3600/d8", s3600d8, L3600_8, d8);
    free(s3600d8);

    size_t L500k = 0;
    char *s500k = make_500k(&L500k);
    check_blob_gear("500k/space", s500k, L500k, " ", 1, 1.5);
    check_index_zero_alloc("500k/space", s500k, L500k, " ", 1);
    free(s500k);

    size_t gears[] = {1000, 10000, 100000};
    for (size_t g = 0; g < sizeof(gears) / sizeof(gears[0]); ++g) {
        size_t L = 0;
        char *s = make_20byte(gears[g], &L);
        char nm[32]; snprintf(nm, sizeof nm, "20B/%zu", gears[g]);
        check_blob_gear(nm, s, L, ",", 1, 1.5);
        free(s);
    }

    printf("\nHEAP CHECK: %s\n", g_fail ? "FAILED" : "PASS");
    return g_fail ? 1 : 0;
}
